/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2013 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#pragma once

#include <rex/kernel.h>
#include <rex/memory.h>

namespace rex::audio {

class AudioDriver {
 public:
  explicit AudioDriver(memory::Memory* memory);
  virtual ~AudioDriver();

  virtual void SubmitFrame(uint32_t samples_ptr) = 0;

  // For the audio worker's pacing of the title's callbacks (2026-12-18, see
  // AudioSystem::WorkerLoopPaced): how many frames wait for the device now (-1
  // if the driver cannot say), and how many frames the device takes at once
  // (0 if it cannot say). A frame is the title's 256 samples.
  virtual int32_t queued_frame_count() { return -1; }
  virtual uint32_t device_buffer_frames() const { return 0; }

  // AudioSystem::Pause / Resume (the title held still by the app): no frame
  // comes from the title until Resume. A driver keeps its device running and
  // plays silence meanwhile, which is not an under-run. Called after the audio
  // worker has stopped (paused = true) and before it starts again (false).
  virtual void SetPaused(bool /*paused*/) {}

 protected:
  inline uint8_t* TranslatePhysical(uint32_t guest_address) const {
    return memory_->TranslatePhysical(guest_address);
  }

  memory::Memory* memory_ = nullptr;
};

}  // namespace rex::audio
