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

#pragma once

#include <chrono>
#include <mutex>
#include <queue>
#include <stack>

#include <rex/audio/audio_driver.h>
#include <rex/thread.h>

#include <SDL3/SDL.h>

namespace rex::audio::sdl {

class SDLAudioDriver : public AudioDriver {
 public:
  SDLAudioDriver(memory::Memory* memory, rex::thread::Semaphore* semaphore);
  ~SDLAudioDriver() override;

  bool Initialize();
  void SubmitFrame(uint32_t frame_ptr) override;
  void Shutdown();

  int32_t queued_frame_count() override;
  uint32_t device_buffer_frames() const override { return device_buffer_frames_; }
  void SetPaused(bool paused) override;

 protected:
  static void SDLCallback(void* userdata, SDL_AudioStream* stream, int additional_amount,
                          int total_amount);

  rex::thread::Semaphore* semaphore_ = nullptr;

  SDL_AudioStream* sdl_stream_ = nullptr;
  bool sdl_initialized_ = false;
  uint8_t sdl_device_channels_ = 0;
  // The device's buffer in the title's frames, rounded up; 0 if SDL did not
  // say. Set once in Initialize (2026-12-18, for the audio worker's pacing).
  uint32_t device_buffer_frames_ = 0;

  static const uint32_t frame_frequency_ = 48000;
  static const uint32_t frame_channels_ = 6;
  static const uint32_t channel_samples_ = 256;
  static const uint32_t frame_samples_ = frame_channels_ * channel_samples_;
  static const uint32_t frame_size_ = sizeof(float) * frame_samples_;
  std::queue<float*> frames_queued_ = {};
  std::stack<float*> frames_unused_ = {};
  std::mutex frames_mutex_ = {};

  // Frames of silence played because none was ready (the callback found the
  // queue empty), and what SubmitFrame has said about them so far. An
  // under-run is audible as a tick or a crackle; the log is the only place
  // that says one happened. Guarded by frames_mutex_.
  uint64_t submitted_frames_ = 0;
  uint64_t silent_frames_ = 0;
  uint64_t silent_frames_said_ = 0;
  uint32_t silent_lines_ = 0;
  std::chrono::steady_clock::time_point silent_said_at_{};
  std::chrono::steady_clock::time_point last_submit_{};
  double longest_gap_ms_ = 0.0;  // between two frames from the title, since the last line

  // Frames the title itself handed over empty, one to four in a row with sound
  // before and after: a hole in the title's own mix, not an under-run here.
  // Counted to tell the two apart when a crackle is reported (SubmitFrame).
  bool frame_before_had_sound_ = false;
  uint32_t empty_run_ = 0;
  uint64_t title_holes_ = 0;
  uint64_t title_holes_said_ = 0;

  // SetPaused (the title held still by the app). Guarded by frames_mutex_.
  // kPaused: the frames already queued play out, the last one faded to
  // nothing, then silence that is not an under-run. kStarting (after Resume):
  // silence until the title has queued the device's buffer and two frames more
  // (at least kStartFrames) again (or kStartWait has
  // passed with at least one), then the first frame fades in, so the device
  // neither under-runs nor clicks at either end.
  enum class PauseState { kRunning, kPaused, kStarting };
  PauseState pause_state_ = PauseState::kRunning;
  std::chrono::steady_clock::time_point starting_since_{};
  uint64_t paused_silent_frames_ = 0;  // silence played while paused or starting
  bool faded_out_ = false;             // this pause faded the title's last frame out
  static constexpr size_t kStartFrames = 2;
  static constexpr auto kStartWait = std::chrono::milliseconds(30);
};

}  // namespace rex::audio::sdl
