/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2022 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include <algorithm>
#include <chrono>
#include <limits>

#include <rex/assert.h>
#include <rex/audio/audio_driver.h>
#include <rex/audio/audio_system.h>
#include <rex/audio/flags.h>
#include <rex/audio/xma/decoder.h>
#include <rex/dbg.h>
#include <rex/logging.h>
#include <rex/math.h>
#include <rex/memory/ring_buffer.h>
#include <rex/platform.h>
#include <rex/stream.h>
#include <rex/string/buffer.h>
#include <rex/system/thread_state.h>
#include <rex/thread.h>
#include <rex/cvar.h>

REXCVAR_DEFINE_INT32(
    audio_maxqframes, 8, "Audio",
    "Max buffered audio frames (range 4-64). Lower reduces latency but may cause stuttering.");

// 2026-12-18: on Linux the device takes several of the title's frames at once
// (SDL's 1024 samples = 4 frames, more over Bluetooth), and the worker asked
// the title for all of them back to back; a title's mixer is written for one
// frame every 5.3 ms and handed over empty frames when a sound had just
// started, heard as crackle. Pacing spreads the requests out (see
// WorkerLoopPaced). Off elsewhere: Windows takes about 10 ms at a time and
// never had the fault, and its millisecond wait is too coarse for this.
REXCVAR_DEFINE_BOOL(audio_pace_callbacks, REX_PLATFORM_LINUX ? true : false, "Audio",
                    "Ask the title for audio frames evenly spaced in time (about one every 4.8 "
                    "ms) instead of as many at once as the device took. On by default on Linux.");

// As with normal Microsoft, there are like twelve different ways to access
// the audio APIs. Early games use XMA*() methods almost exclusively to touch
// decoders. Later games use XAudio*() and direct memory writes to the XMA
// structures (as opposed to the XMA* calls), meaning that we have to support
// both.
//
// For ease of implementation, most audio related processing is handled in
// AudioSystem, and the functions here call off to it.
// The XMA*() functions just manipulate the audio system in the guest context
// and let the normal AudioSystem handling take it, to prevent duplicate
// implementations. They can be found in xboxkrnl_audio_xma.cc

namespace rex::audio {

AudioSystem::AudioSystem(runtime::FunctionDispatcher* function_dispatcher)
    : memory_(function_dispatcher->memory()),
      function_dispatcher_(function_dispatcher),
      worker_running_(false) {
  std::memset(clients_, 0, sizeof(clients_));

  queued_frames_ = std::min(
      static_cast<uint32_t>(kMaximumQueuedFrames),
      std::max(static_cast<uint32_t>(REXCVAR_GET(audio_maxqframes)), static_cast<uint32_t>(4)));

  for (size_t i = 0; i < kMaximumClientCount; ++i) {
    client_semaphores_[i] = rex::thread::Semaphore::Create(0, queued_frames_);
    assert_not_null(client_semaphores_[i]);
    wait_handles_[i] = client_semaphores_[i].get();
  }
  shutdown_event_ = rex::thread::Event::CreateAutoResetEvent(false);
  assert_not_null(shutdown_event_);
  wait_handles_[kMaximumClientCount] = shutdown_event_.get();

  xma_decoder_ = std::make_unique<rex::audio::XmaDecoder>(function_dispatcher_);

  resume_event_ = rex::thread::Event::CreateAutoResetEvent(false);
  assert_not_null(resume_event_);
}

AudioSystem::~AudioSystem() {
  if (xma_decoder_) {
    xma_decoder_->Shutdown();
  }
}

X_STATUS AudioSystem::Setup(system::KernelState* kernel_state) {
  X_STATUS result = xma_decoder_->Setup(kernel_state);
  if (result) {
    return result;
  }

  worker_running_ = true;
  worker_thread_ = system::object_ref<system::XHostThread>(
      new system::XHostThread(kernel_state, 128 * 1024, 0, [this]() {
        WorkerThreadMain();
        return 0;
      }));

  worker_thread_->set_name("Audio Worker");
  worker_thread_->Create();

  return X_STATUS_SUCCESS;
}

void AudioSystem::WorkerThreadMain() {
  // Initialize driver and ringbuffer.
  Initialize();

  // Read once: a change while running takes effect at the next start.
  if (REXCVAR_GET(audio_pace_callbacks)) {
    WorkerLoopPaced();
    worker_running_ = false;
    return;
  }

  // Main run loop.
  uint32_t diag_pump_count = 0;
  while (worker_running_) {
    // These handles signify the number of submitted samples. Once we reach
    // 64 samples, we wait until our audio backend releases a semaphore
    // (signaling a sample has finished playing)
    auto result = rex::thread::WaitAny(wait_handles_, rex::countof(wait_handles_), true,
                                       std::chrono::milliseconds(500));
    if (result.first == rex::thread::WaitResult::kFailed) {
      REXAPU_WARN("AudioWorker: WaitAny failed");
      continue;
    }

    if (result.first == rex::thread::WaitResult::kTimeout) {
      if (diag_pump_count < 5) {
        REXAPU_NOISY_DEBUG("AudioWorker: WaitAny timed out (no semaphore signals)");
      }
    }

    if (result.first == thread::WaitResult::kSuccess && result.second == kMaximumClientCount) {
      // Shutdown event signaled.
      if (paused_) {
        pause_fence_.Signal();
        thread::Wait(resume_event_.get(), false);
      }

      continue;
    }

    // Number of clients pumped
    bool pumped = false;
    if (result.first == rex::thread::WaitResult::kSuccess) {
      auto index = result.second;

      auto global_lock = global_critical_region_.Acquire();
      uint32_t client_callback = clients_[index].callback;
      uint32_t client_callback_arg = clients_[index].wrapped_callback_arg;
      global_lock.unlock();

      if (client_callback) {
        if (diag_pump_count < 10) {
          REXAPU_DEBUG("AudioWorker: dispatching callback {:08X} with arg {:08X} for client {}",
                       client_callback, client_callback_arg, index);
        }
        SCOPE_profile_cpu_i("apu", "rex::audio::AudioSystem->client_callback");
        uint64_t args[] = {client_callback_arg};
        function_dispatcher_->Execute(worker_thread_->thread_state(), client_callback, args,
                                      rex::countof(args));
        if (diag_pump_count < 10) {
          REXAPU_DEBUG("AudioWorker: callback returned for client {}", index);
        }
        diag_pump_count++;
      } else {
        REXAPU_DEBUG("AudioWorker: semaphore signaled for client {} but callback is 0", index);
      }

      pumped = true;
    }

    if (!worker_running_) {
      break;
    }

    if (!pumped) {
      SCOPE_profile_cpu_i("apu", "Sleep");
      rex::thread::Sleep(std::chrono::milliseconds(500));
    }
  }
  worker_running_ = false;

  // TODO(benvanik): call module API to kill?
}

// The worker loop with pacing (audio_pace_callbacks; 2026-12-18).
//
// Every count the driver releases on a client's semaphore is a frame the
// device has taken. The plain loop above asks the title for a new frame at
// once for every count, so a device that takes four frames at a time gets four
// requests back to back; a title's mixer is written for one request every
// 5.3 ms, and frames mixed back to back catch a sound that has just started
// with nothing decoded yet: empty frames, heard as crackle (a Steam Deck with
// SDL's 1024-sample buffer: 12 to 28 per 100 s). Here a count only adds to what
// the client is owed, and the owed frames are asked for one at a time, on a
// schedule of one every kPace: 0.9 of a frame, so the worker still gets ahead
// of the device (four frames in 19.2 ms against the 21.3 ms that four frames
// last). Two rules keep it from making anything worse:
//  - never run dry: when fewer frames are queued than a low-water mark, the
//    next one is asked for at once, due or not;
//  - catch up, but not in a burst: the schedule moves on by kPace from where
//    it was, so a wake a millisecond late is made up on the next one (the
//    posix multi-wait only sleeps in whole milliseconds), but never to less
//    than kMinGap after this request, so a long wait does not become a run of
//    requests back to back. (The study's floor of now - kPace allowed three
//    back to back after every pause in the device's pulls.)
void AudioSystem::WorkerLoopPaced() {
  using clock = std::chrono::steady_clock;
  constexpr auto kPace = std::chrono::microseconds(4800);
  constexpr auto kMinGap = kPace / 2;
  constexpr auto kIdleTimeout = std::chrono::milliseconds(500);
  constexpr auto kStatsPeriod = std::chrono::seconds(10);

  uint32_t owed[kMaximumClientCount] = {};
  clock::time_point next_due[kMaximumClientCount] = {};
  uint32_t generation_seen[kMaximumClientCount] = {};
  // Under global_critical_region_: a slot registered, unregistered or restored
  // since the last look starts again with nothing owed.
  auto sync_client = [&](size_t i, clock::time_point now) {
    if (generation_seen[i] != client_generation_[i]) {
      generation_seen[i] = client_generation_[i];
      owed[i] = 0;
      next_due[i] = now;
    }
  };

  // Debug counters, said at most once every kStatsPeriod.
  clock::time_point stats_since = clock::now();
  clock::time_point last_dispatch = {};
  clock::duration min_gap = clock::duration::max();
  int32_t min_depth = std::numeric_limits<int32_t>::max();
  uint32_t dispatches = 0;
  uint32_t forced = 0;
  uint32_t device_frames_seen = 0;
  uint32_t low_water_seen = 0;
  uint32_t stats_reports = 0;

  uint32_t diag_pump_count = 0;
  while (worker_running_) {
    // One frame for each client that is owed one, if it is due or its queue is low.
    for (size_t i = 0; i < kMaximumClientCount && worker_running_; ++i) {
      if (!owed[i]) {
        continue;
      }
      auto global_lock = global_critical_region_.Acquire();
      sync_client(i, clock::now());
      if (!owed[i]) {
        continue;
      }
      const uint32_t client_callback = clients_[i].callback;
      const uint32_t client_callback_arg = clients_[i].wrapped_callback_arg;
      AudioDriver* driver = clients_[i].driver;
      const int32_t depth = driver ? driver->queued_frame_count() : -1;
      const uint32_t device_frames = driver ? driver->device_buffer_frames() : 0;
      global_lock.unlock();

      if (!client_callback) {
        REXAPU_DEBUG("AudioWorker: semaphore signaled for client {} but callback is 0", i);
        owed[i] = 0;
        continue;
      }

      // The device's buffer, but at most what can be queued above it: right
      // after the device took its buffer the queue holds no more than
      // audio_maxqframes less that, and a mark above it would ask for every
      // frame at once, as the plain loop does.
      const uint32_t headroom = queued_frames_ > device_frames ? queued_frames_ - device_frames : 0;
      const uint32_t low_water = std::max<uint32_t>(2, std::min(device_frames, headroom));
      const bool low = depth >= 0 && static_cast<uint32_t>(depth) < low_water;
      const auto now = clock::now();
      if (now < next_due[i] && !low) {
        continue;
      }

      if (now < next_due[i]) {
        ++forced;
      }
      if (last_dispatch.time_since_epoch().count() != 0) {
        min_gap = std::min(min_gap, now - last_dispatch);
      }
      last_dispatch = now;
      if (depth >= 0) {
        min_depth = std::min(min_depth, depth);
      }
      ++dispatches;
      device_frames_seen = device_frames;
      low_water_seen = low_water;

      if (diag_pump_count < 10) {
        REXAPU_DEBUG("AudioWorker: dispatching callback {:08X} with arg {:08X} for client {}",
                     client_callback, client_callback_arg, i);
      }
      {
        SCOPE_profile_cpu_i("apu", "rex::audio::AudioSystem->client_callback");
        uint64_t args[] = {client_callback_arg};
        function_dispatcher_->Execute(worker_thread_->thread_state(), client_callback, args,
                                      rex::countof(args));
      }
      if (diag_pump_count < 10) {
        REXAPU_DEBUG("AudioWorker: callback returned for client {}", i);
      }
      diag_pump_count++;

      --owed[i];
      next_due[i] = std::max(next_due[i] + kPace, now + kMinGap);
    }
    if (!worker_running_) {
      break;
    }

    // Wait for the device to take a frame, or until the next owed frame is due.
    auto timeout = std::chrono::milliseconds(kIdleTimeout);
    {
      const auto now = clock::now();
      for (size_t i = 0; i < kMaximumClientCount; ++i) {
        if (owed[i]) {
          const auto wait = next_due[i] - now;
          timeout = std::min(timeout, wait <= clock::duration::zero()
                                          ? std::chrono::milliseconds(0)
                                          : std::chrono::ceil<std::chrono::milliseconds>(wait));
        }
      }
    }
    auto result =
        rex::thread::WaitAny(wait_handles_, rex::countof(wait_handles_), true, timeout);
    if (result.first == rex::thread::WaitResult::kFailed) {
      REXAPU_WARN("AudioWorker: WaitAny failed");
      continue;
    }

    if (result.first == thread::WaitResult::kSuccess && result.second == kMaximumClientCount) {
      // Shutdown event signaled.
      if (paused_) {
        pause_fence_.Signal();
        thread::Wait(resume_event_.get(), false);
        // Resumed: no catching up on the time spent paused.
        const auto now = clock::now();
        for (size_t i = 0; i < kMaximumClientCount; ++i) {
          next_due[i] = now;
        }
      }
      continue;
    }

    if (result.first == rex::thread::WaitResult::kSuccess) {
      const size_t index = result.second;
      auto global_lock = global_critical_region_.Acquire();
      sync_client(index, clock::now());
      ++owed[index];
    }

    const auto now = clock::now();
    if (now - stats_since >= kStatsPeriod) {
      // The first three reports, then one in thirty (every five minutes): enough
      // to see in a player's log how the device behaves without filling it.
      const bool say = stats_reports < 3 || (stats_reports % 30) == 0;
      ++stats_reports;
      if (dispatches && say) {
        REXAPU_WARN(
            "Audio pacing, last {:.0f} s: {} frame(s) asked for, shortest gap {:.2f} ms, fewest "
            "queued at a request {}, {} asked for early because fewer than {} were queued; device "
            "buffer {} frame(s).",
            std::chrono::duration<double>(now - stats_since).count(), dispatches,
            std::chrono::duration<double, std::milli>(min_gap).count(), min_depth, forced,
            low_water_seen, device_frames_seen);
      }
      stats_since = now;
      min_gap = clock::duration::max();
      min_depth = std::numeric_limits<int32_t>::max();
      dispatches = 0;
      forced = 0;
    }
  }
}

int AudioSystem::FindFreeClient() {
  for (size_t i = 0; i < kMaximumClientCount; i++) {
    auto& client = clients_[i];
    if (!client.in_use) {
      return i;
    }
  }

  return -1;
}

void AudioSystem::Initialize() {}

void AudioSystem::Shutdown() {
  if (!worker_running_) {
    return;
  }

  // Shut down XMA decoder first - its worker can stall in FFmpeg
  if (xma_decoder_) {
    xma_decoder_->Shutdown();
  }

  worker_running_ = false;
  shutdown_event_->Set();
  if (worker_thread_) {
    // The worker may be stuck inside a guest callback that is itself blocked
    // on guest objects (e.g. KeWaitForMultipleObjects).
    // Terminate the thread to break the deadlock.
    worker_thread_->Terminate(0);
    worker_thread_.reset();
  }

  // Destroy all active client drivers (closes SDL audio devices, stopping
  // callback threads) before the semaphores they reference are destroyed.
  for (size_t i = 0; i < kMaximumClientCount; i++) {
    if (clients_[i].in_use) {
      DestroyDriver(clients_[i].driver);
      if (clients_[i].wrapped_callback_arg) {
        memory()->SystemHeapFree(clients_[i].wrapped_callback_arg);
      }
      clients_[i] = {nullptr, 0, 0, 0, false};
    }
  }
}

X_STATUS AudioSystem::RegisterClient(uint32_t callback, uint32_t callback_arg, size_t* out_index) {
  REXAPU_DEBUG("AudioSystem::RegisterClient: callback={:08X} callback_arg={:08X}", callback,
               callback_arg);
  auto global_lock = global_critical_region_.Acquire();

  auto index = FindFreeClient();
  assert_true(index >= 0);
  REXAPU_DEBUG("AudioSystem::RegisterClient: using client index={} queued_frames={}", index,
               queued_frames_);

  auto client_semaphore = client_semaphores_[index].get();
  auto ret = client_semaphore->Release(queued_frames_, nullptr);
  assert_true(ret);

  AudioDriver* driver;
  auto result = CreateDriver(index, client_semaphore, &driver);
  if (XFAILED(result)) {
    return result;
  }
  assert_not_null(driver);

  uint32_t ptr = memory()->SystemHeapAlloc(0x4);
  memory::store_and_swap<uint32_t>(memory()->TranslateVirtual(ptr), callback_arg);

  clients_[index] = {driver, callback, callback_arg, ptr, true};
  ++client_generation_[index];  // the paced worker starts this slot afresh

  if (out_index) {
    *out_index = index;
  }

  return X_STATUS_SUCCESS;
}

void AudioSystem::SubmitFrame(size_t index, uint32_t samples_ptr) {
  SCOPE_profile_cpu_f("apu");

  static uint32_t submit_count = 0;
  if (submit_count < 10) {
    REXAPU_DEBUG("AudioSystem::SubmitFrame called: index={} samples_ptr={:08X}", index,
                 samples_ptr);
    submit_count++;
  }

  auto global_lock = global_critical_region_.Acquire();
  assert_true(index < kMaximumClientCount);
  assert_true(clients_[index].driver != NULL);
  (clients_[index].driver)->SubmitFrame(samples_ptr);
}

void AudioSystem::UnregisterClient(size_t index) {
  SCOPE_profile_cpu_f("apu");

  auto global_lock = global_critical_region_.Acquire();
  assert_true(index < kMaximumClientCount);
  DestroyDriver(clients_[index].driver);
  memory()->SystemHeapFree(clients_[index].wrapped_callback_arg);
  clients_[index] = {nullptr, 0, 0, 0, false};
  ++client_generation_[index];  // the paced worker drops what it owed this slot

  // Drain the semaphore of its count.
  auto client_semaphore = client_semaphores_[index].get();
  rex::thread::WaitResult wait_result;
  do {
    wait_result = rex::thread::Wait(client_semaphore, false, std::chrono::milliseconds(0));
  } while (wait_result == rex::thread::WaitResult::kSuccess);
  assert_true(wait_result == rex::thread::WaitResult::kTimeout);
}

bool AudioSystem::Save(stream::ByteStream* stream) {
  stream->Write(kAudioSaveSignature);

  // Count the number of used clients first.
  // Any gaps should be handled gracefully.
  uint32_t used_clients = 0;
  for (size_t i = 0; i < kMaximumClientCount; i++) {
    if (clients_[i].in_use) {
      used_clients++;
    }
  }

  stream->Write(used_clients);
  for (uint32_t i = 0; i < kMaximumClientCount; i++) {
    auto& client = clients_[i];
    if (!client.in_use) {
      continue;
    }

    stream->Write(i);
    stream->Write(client.callback);
    stream->Write(client.callback_arg);
    stream->Write(client.wrapped_callback_arg);
  }

  return true;
}

bool AudioSystem::Restore(stream::ByteStream* stream) {
  if (stream->Read<uint32_t>() != kAudioSaveSignature) {
    REXAPU_ERROR("AudioSystem::Restore - Invalid magic value!");
    return false;
  }

  uint32_t num_clients = stream->Read<uint32_t>();
  for (uint32_t i = 0; i < num_clients; i++) {
    auto id = stream->Read<uint32_t>();
    assert_true(id < kMaximumClientCount);

    auto& client = clients_[id];

    // Reset the semaphore and recreate the driver ourselves.
    if (client.driver) {
      UnregisterClient(id);
    }

    client.callback = stream->Read<uint32_t>();
    client.callback_arg = stream->Read<uint32_t>();
    client.wrapped_callback_arg = stream->Read<uint32_t>();

    client.in_use = true;

    auto client_semaphore = client_semaphores_[id].get();
    auto ret = client_semaphore->Release(queued_frames_, nullptr);
    assert_true(ret);

    AudioDriver* driver = nullptr;
    auto status = CreateDriver(id, client_semaphore, &driver);
    if (XFAILED(status)) {
      REXAPU_ERROR(
          "AudioSystem::Restore - Call to CreateDriver failed with status "
          "{:08X}",
          status);
      return false;
    }

    assert_not_null(driver);
    client.driver = driver;
    {
      auto global_lock = global_critical_region_.Acquire();
      ++client_generation_[id];  // the paced worker starts this slot afresh
    }
  }

  return true;
}

void AudioSystem::Pause() {
  if (paused_) {
    return;
  }
  paused_ = true;

  // Kind of a hack, but it works.
  shutdown_event_->Set();
  pause_fence_.Wait();

  xma_decoder_->Pause();

  // The worker is parked: no frame comes from the title now. The drivers keep
  // their devices running on silence that is not an under-run.
  SetDriversPaused(true);
}

void AudioSystem::SetDriversPaused(bool paused) {
  auto global_lock = global_critical_region_.Acquire();
  for (size_t i = 0; i < kMaximumClientCount; ++i) {
    if (clients_[i].in_use && clients_[i].driver) {
      clients_[i].driver->SetPaused(paused);
    }
  }
}

void AudioSystem::Resume() {
  if (!paused_) {
    return;
  }
  paused_ = false;

  // Before the worker asks the title for frames again.
  SetDriversPaused(false);

  resume_event_->Set();

  xma_decoder_->Resume();
}

}  // namespace rex::audio
