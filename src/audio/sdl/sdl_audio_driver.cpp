/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2020 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include <algorithm>
#include <array>
#include <cstring>

#include <rex/assert.h>
#include <rex/audio/conversion.h>
#include <rex/audio/flags.h>
#include <rex/audio/sdl/sdl_audio_driver.h>
#include <rex/cvar.h>
#include <rex/dbg.h>
#include <rex/logging.h>
#include <rex/platform.h>
#include <rex/perf/counter.h>
#include <SDL3/SDL.h>

REXCVAR_DEFINE_BOOL(audio_mute, false, "Audio", "Mute audio output");

namespace rex::audio::sdl {

SDLAudioDriver::SDLAudioDriver(memory::Memory* memory, rex::thread::Semaphore* semaphore)
    : AudioDriver(memory), semaphore_(semaphore) {}

SDLAudioDriver::~SDLAudioDriver() {
  assert_true(frames_queued_.empty());
  assert_true(frames_unused_.empty());
}

bool SDLAudioDriver::Initialize() {
  // Prevent SDL from interfering with timer resolution (causes FPS drops)
  SDL_SetHintWithPriority(SDL_HINT_TIMER_RESOLUTION, "0", SDL_HINT_OVERRIDE);

  // Set audio category for proper OS audio handling
  SDL_SetHint(SDL_HINT_AUDIO_CATEGORY, "playback");

  // Set app name for audio device identification
  SDL_SetAppMetadataProperty(SDL_PROP_APP_METADATA_NAME_STRING, "rexglue");

#if !REX_PLATFORM_WIN32
  // The device's buffer: two of the title's frames (a frame is 256 samples,
  // 5.3 ms), not SDL's own choice of 1024 samples at 48 kHz.
  //
  // The device takes a whole buffer at a time, and every frame it takes is
  // asked of the title again at once. With 1024 samples that is four requests
  // back to back and then nothing for 21 ms, and a title's mixer is written
  // for a console that asks for one frame every 5.3 ms: it had one frame
  // ready, not four, and handed over empty ones. On a Steam Deck (PipeWire)
  // that was 12 to 28 holes of one frame in the first 100 s of one title,
  // every one at the start of a new sound, heard as crackle; with a buffer of
  // 256 or 512 samples it was 1, in four runs out of four (2026-12-18). Windows
  // never had them: its audio system takes about 10 ms at a time whatever is
  // asked for. Default priority, so SDL_AUDIO_DEVICE_SAMPLE_FRAMES in the
  // environment still decides for someone whose system needs a larger one.
  SDL_SetHintWithPriority(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, "512", SDL_HINT_DEFAULT);
#endif

  if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
    REXAPU_ERROR("SDL_InitSubSystem(SDL_INIT_AUDIO) failed: {}", SDL_GetError());
    return false;
  }
  sdl_initialized_ = true;

  SDL_AudioSpec desired_spec = {};
  SDL_AudioSpec obtained_spec = {};
  desired_spec.freq = frame_frequency_;
  desired_spec.format = SDL_AUDIO_F32LE;
  desired_spec.channels = frame_channels_;
  sdl_device_channels_ = frame_channels_;
  sdl_stream_ = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &desired_spec,
                                          SDLCallback, this);
  if (!sdl_stream_) {
    REXAPU_ERROR("SDL_OpenAudioDeviceStream() failed: {}", SDL_GetError());
    return false;
  }

  SDL_AudioDeviceID sdl_device = SDL_GetAudioStreamDevice(sdl_stream_);
  if (!sdl_device) {
    REXAPU_ERROR("SDL_GetAudioStreamDevice() failed: {}", SDL_GetError());
    return false;
  }

  if (!SDL_GetAudioDeviceFormat(sdl_device, &obtained_spec, NULL)) {
    REXAPU_WARN("SDL_GetAudioDeviceFormat() failed: {}", SDL_GetError());
    obtained_spec = desired_spec;
  }

  if (obtained_spec.channels == 2) {
    SDL_DestroyAudioStream(sdl_stream_);
    sdl_stream_ = nullptr;
    desired_spec.channels = 2;
    sdl_device_channels_ = 2;
    sdl_stream_ = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &desired_spec,
                                            SDLCallback, this);
    if (!sdl_stream_) {
      REXAPU_ERROR("SDL_OpenAudioDeviceStream() stereo fallback failed: {}", SDL_GetError());
      return false;
    }
    sdl_device = SDL_GetAudioStreamDevice(sdl_stream_);
    if (!sdl_device) {
      REXAPU_ERROR("SDL_GetAudioStreamDevice() failed after stereo fallback: {}", SDL_GetError());
      return false;
    }
  }

  // How much the device takes at once, in the title's frames (rounded up), for
  // the audio worker's pacing (2026-12-18): the hint above is only a request,
  // and the system may give a bigger buffer (Bluetooth, another program).
  {
    SDL_AudioSpec device_spec = {};
    int device_sample_frames = 0;
    if (SDL_GetAudioDeviceFormat(sdl_device, &device_spec, &device_sample_frames) &&
        device_sample_frames > 0) {
      uint64_t at_title_rate = static_cast<uint64_t>(device_sample_frames);
      if (device_spec.freq > 0 && static_cast<uint32_t>(device_spec.freq) != frame_frequency_) {
        at_title_rate = at_title_rate * frame_frequency_ / static_cast<uint32_t>(device_spec.freq);
      }
      device_buffer_frames_ =
          static_cast<uint32_t>((at_title_rate + channel_samples_ - 1) / channel_samples_);
    }
    REXAPU_DEBUG("SDLAudioDriver: device buffer {} sample frames at {} Hz = {} title frame(s)",
                 device_sample_frames, device_spec.freq, device_buffer_frames_);
  }

  if (!SDL_ResumeAudioDevice(sdl_device)) {
    REXAPU_ERROR("SDL_ResumeAudioDevice() failed: {}", SDL_GetError());
    return false;
  }

  return true;
}

void SDLAudioDriver::SubmitFrame(uint32_t frame_ptr) {
  const auto input_frame = memory_->TranslateVirtual<float*>(frame_ptr);
  float* output_frame;
  {
    std::unique_lock<std::mutex> guard(frames_mutex_);
    if (frames_unused_.empty()) {
      output_frame = new float[frame_samples_];
    } else {
      output_frame = frames_unused_.top();
      frames_unused_.pop();
    }
  }

  std::memcpy(output_frame, input_frame, frame_samples_ * sizeof(float));

  // Is this frame silence to the ear? The title's samples are big-endian floats;
  // anything under -80 dB counts as nothing (a mix at rest is rarely exact zero).
  bool has_sound = false;
  {
    const uint32_t* bits = reinterpret_cast<const uint32_t*>(output_frame);
    for (uint32_t i = 0; i < frame_samples_; ++i) {
      const uint32_t b = bits[i];
      const uint32_t host = (b >> 24) | ((b >> 8) & 0xFF00u) | ((b << 8) & 0xFF0000u) | (b << 24);
      float sample;
      std::memcpy(&sample, &host, sizeof(sample));
      if (sample > 1e-4f || sample < -1e-4f) {
        has_sound = true;
        break;
      }
    }
  }

  static uint32_t sdl_submit_count = 0;
  if (sdl_submit_count < 10) {
    REXAPU_DEBUG("SDLAudioDriver::SubmitFrame: frame_ptr={:08X} queued_count={}", frame_ptr,
                 frames_queued_.size() + 1);
    sdl_submit_count++;
  }

  uint64_t silent_new = 0;
  uint64_t holes_new = 0;
  double gap_ms = 0.0;
  size_t depth = 0;
  {
    std::unique_lock<std::mutex> guard(frames_mutex_);
    const auto now = std::chrono::steady_clock::now();
    if (has_sound) {
      if (frame_before_had_sound_ && empty_run_ >= 1 && empty_run_ <= 4) {
        title_holes_ += empty_run_;
      }
      frame_before_had_sound_ = true;
      empty_run_ = 0;
    } else if (frame_before_had_sound_) {
      if (++empty_run_ > 4) {
        frame_before_had_sound_ = false;  // a real silence, not a hole
      }
    }
    if (last_submit_.time_since_epoch().count() != 0) {
      longest_gap_ms_ = std::max(
          longest_gap_ms_, std::chrono::duration<double, std::milli>(now - last_submit_).count());
    }
    last_submit_ = now;
    ++submitted_frames_;
    frames_queued_.push(output_frame);
    depth = frames_queued_.size();
    PROFILE_BUFFER_QUEUE_DEPTH(static_cast<int64_t>(frames_queued_.size()));
    // At most one line a second, and forty in all: enough to see when and how
    // often, without a bad system filling the log.
    if ((silent_frames_ != silent_frames_said_ || title_holes_ != title_holes_said_) &&
        silent_lines_ < 40 && now - silent_said_at_ >= std::chrono::seconds(1)) {
      // (Only an under-run counts towards the forty lines: the other line is debug.)
      if (silent_frames_ == silent_frames_said_)
        --silent_lines_;
      silent_new = silent_frames_ - silent_frames_said_;
      holes_new = title_holes_ - title_holes_said_;
      title_holes_said_ = title_holes_;
      silent_frames_said_ = silent_frames_;
      silent_said_at_ = now;
      ++silent_lines_;
      gap_ms = longest_gap_ms_;
      longest_gap_ms_ = 0.0;
    }
  }
  if (holes_new != 0) {
    // At debug level: a title's own sounds have such gaps too (two sounds a few
    // frames apart), so this is a clue for a crackle hunt, not a fault by itself.
    REXAPU_DEBUG(
        "Audio: the title handed over {} empty frame(s) with sound before and after (a hole in "
        "its own mix if it was not meant; none was missing here).",
        holes_new);
  }
  if (silent_new != 0) {
    REXAPU_WARN(
        "Audio: {} frame(s) of silence were played because the title had none ready (an "
        "under-run, heard as a tick). The longest wait for a frame from the title since the "
        "last such line was {:.0f} ms; {} frame(s) are queued now.",
        silent_new, gap_ms, depth);
  }
}

void SDLAudioDriver::SetPaused(bool paused) {
  std::unique_lock<std::mutex> guard(frames_mutex_);
  if (paused) {
    if (pause_state_ == PauseState::kRunning) {
      REXAPU_INFO("Audio: paused; the {} frame(s) queued play out, then silence",
                  frames_queued_.size());
      faded_out_ = false;
    }
    pause_state_ = PauseState::kPaused;
    return;
  }
  if (pause_state_ == PauseState::kRunning) {
    return;
  }
  const bool stopped = faded_out_ || paused_silent_frames_ > 0;
  REXAPU_INFO("Audio: resumed after {} frame(s) of silence for the pause{}", paused_silent_frames_,
              stopped ? "" : " (the sound never stopped: carried on as it was)");
  paused_silent_frames_ = 0;
  // A pause shorter than the queue: the sound never stopped, so it carries on
  // as it is, with no wait and no fade in (nothing was faded out).
  pause_state_ = stopped ? PauseState::kStarting : PauseState::kRunning;
  starting_since_ = std::chrono::steady_clock::now();
  // The time paused is no wait for the title (the under-run line's "longest wait").
  last_submit_ = {};
  longest_gap_ms_ = 0.0;
}

int32_t SDLAudioDriver::queued_frame_count() {
  std::unique_lock<std::mutex> guard(frames_mutex_);
  return static_cast<int32_t>(frames_queued_.size());
}

void SDLAudioDriver::Shutdown() {
  if (sdl_stream_) {
    SDL_DestroyAudioStream(sdl_stream_);
    sdl_stream_ = nullptr;
  }
  if (sdl_initialized_) {
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    sdl_initialized_ = false;
  }
  std::unique_lock<std::mutex> guard(frames_mutex_);
  while (!frames_unused_.empty()) {
    delete[] frames_unused_.top();
    frames_unused_.pop();
  }
  while (!frames_queued_.empty()) {
    delete[] frames_queued_.front();
    frames_queued_.pop();
  }
}

void SDLAudioDriver::SDLCallback(void* userdata, SDL_AudioStream* stream, int additional_amount,
                                 [[maybe_unused]] int total_amount) {
  SCOPE_profile_cpu_f("apu");
  if (!userdata || !stream) {
    REXAPU_ERROR("SDLAudioDriver::SDLCallback called with nullptr.");
    return;
  }
  const auto driver = static_cast<SDLAudioDriver*>(userdata);
  const int sample_count =
      static_cast<int>(channel_samples_ * std::max<uint8_t>(driver->sdl_device_channels_, 1));
  const int len = static_cast<int>(sizeof(float) * sample_count);
  float* data = SDL_stack_alloc(float, sample_count);
  if (!data) {
    REXAPU_ERROR("SDLAudioDriver::SDLCallback failed to allocate {} samples", sample_count);
    return;
  }
  const int channels = std::max<int>(driver->sdl_device_channels_, 1);
  // A frame faded in or out over its 256 samples (SetPaused): no click where
  // the title's sound stops for a pause or starts again after one.
  const auto ramp = [&](bool in) {
    for (uint32_t s = 0; s < channel_samples_; ++s) {
      const float t = (static_cast<float>(s) + 0.5f) / static_cast<float>(channel_samples_);
      const float gain = in ? t : 1.0f - t;
      for (int c = 0; c < channels; ++c) {
        data[s * channels + c] *= gain;
      }
    }
  };
  while (additional_amount > 0) {
    static uint32_t sdl_callback_count = 0;
    std::unique_lock<std::mutex> guard(driver->frames_mutex_);
    bool fade_in = false;
    if (driver->pause_state_ == PauseState::kStarting) {
      const size_t queued = driver->frames_queued_.size();
      // The device's whole buffer and two more: a device that takes its buffer at once
      // (two frames on Linux) found the queue empty right after a start of only two
      // (one under-run frame, seen once in WSL, 2026-12-22).
      const size_t start_frames =
          std::max<size_t>(kStartFrames, static_cast<size_t>(driver->device_buffer_frames_) + 2);
      if (queued >= start_frames ||
          (queued >= 1 &&
           std::chrono::steady_clock::now() - driver->starting_since_ >= kStartWait)) {
        driver->pause_state_ = PauseState::kRunning;
        fade_in = true;
      }
    }
    const bool held = driver->pause_state_ != PauseState::kRunning;
    if (driver->frames_queued_.empty() || driver->pause_state_ == PauseState::kStarting) {
      // Not while the title is only starting: the device runs before the title
      // does, and the queue is empty until its first frames have come. Nor
      // while the title is held still: that silence is the pause, not a fault.
      if (held) {
        ++driver->paused_silent_frames_;
      } else if (driver->submitted_frames_ >= 32) {
        ++driver->silent_frames_;
      }
      if (sdl_callback_count < 10) {
        REXAPU_DEBUG("SDLCallback: no frames queued (silence)");
        sdl_callback_count++;
      }
      std::memset(data, 0, len);
      if (!SDL_PutAudioStreamData(stream, data, len)) {
        REXAPU_ERROR("SDL_PutAudioStreamData() failed while filling silence: {}", SDL_GetError());
        break;
      }
      additional_amount -= len;
    } else {
      auto buffer = driver->frames_queued_.front();
      driver->frames_queued_.pop();
      // The last frame the title made before a pause.
      const bool fade_out =
          driver->pause_state_ == PauseState::kPaused && driver->frames_queued_.empty();
      if (REXCVAR_GET(audio_mute)) {
        std::memset(data, 0, len);
      } else {
        switch (driver->sdl_device_channels_) {
          case 2:
            conversion::sequential_6_BE_to_interleaved_2_LE(data, buffer, channel_samples_);
            break;
          case 6:
            conversion::sequential_6_BE_to_interleaved_6_LE(data, buffer, channel_samples_);
            break;
          default:
            assert_unhandled_case(driver->sdl_device_channels_);
            break;
        }
        if (fade_in || fade_out) {
          ramp(fade_in);
        }
        if (fade_out) {
          driver->faded_out_ = true;
        }
      }
      if (!SDL_PutAudioStreamData(stream, data, len)) {
        REXAPU_ERROR("SDL_PutAudioStreamData() failed: {}", SDL_GetError());
        driver->frames_unused_.push(buffer);
        break;
      }
      driver->frames_unused_.push(buffer);

      auto ret = driver->semaphore_->Release(1, nullptr);
      assert_true(ret);
      additional_amount -= len;
    }
  }
  SDL_stack_free(data);
}

}  // namespace rex::audio::sdl
