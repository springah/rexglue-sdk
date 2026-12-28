#pragma once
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

#include <cstddef>
#include <functional>

#include <rex/input/input.h>
#include <rex/input/wheel.h>
#include <rex/kernel.h>
#include <rex/ui/window.h>

namespace rex::ui {
class Window;
}

namespace rex::input {

class InputSystem;

class InputDriver {
 public:
  virtual ~InputDriver() = default;

  virtual X_STATUS Setup() = 0;

  virtual X_RESULT GetCapabilities(uint32_t user_index, uint32_t flags,
                                   X_INPUT_CAPABILITIES* out_caps) = 0;
  virtual X_RESULT GetState(uint32_t user_index, X_INPUT_STATE* out_state) = 0;
  // What is held on the device right now, whether or not the title is allowed
  // to see it (the callbacks below), and without touching what the title sees
  // next (packet numbers). For the app's own shortcuts, such as a button chord
  // that opens and closes an overlay which has taken the gamepads. A driver
  // that never hides anything answers with GetState.
  virtual X_RESULT GetRawState(uint32_t user_index, X_INPUT_STATE* out_state) {
    return GetState(user_index, out_state);
  }
  virtual X_RESULT SetState(uint32_t user_index, X_INPUT_VIBRATION* vibration) = 0;
  virtual X_RESULT GetKeystroke(uint32_t user_index, uint32_t flags,
                                X_INPUT_KEYSTROKE* out_keystroke) = 0;

  // Steering wheel (see rex/input/wheel.h). A driver without one answers
  // "not connected" to all of these, which is the default.
  //
  // GetWheelState: X_ERROR_SUCCESS when `user_index` holds a wheel; `out_state`
  // may be null to only ask.
  virtual X_RESULT GetWheelState(uint32_t /*user_index*/, WheelState* /*out_state*/) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  // Force feedback: forget every effect and stop the motor.
  virtual X_RESULT WheelFFReset(uint32_t /*user_index*/) { return X_ERROR_DEVICE_NOT_CONNECTED; }
  // Force feedback: define (or redefine) effects by id.
  virtual X_RESULT WheelFFSetEffects(uint32_t /*user_index*/, const FFEffect* /*effects*/,
                                     size_t /*count*/) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  // Force feedback: start / stop effects, in list order.
  virtual X_RESULT WheelFFOperate(uint32_t /*user_index*/, const FFOperation* /*operations*/,
                                  size_t /*count*/) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  // Force feedback: change an effect that is defined, playing or not, in place.
  // Made for a title that sends a new value at every step of a race.
  virtual X_RESULT WheelFFUpdateEffect(uint32_t /*user_index*/, const FFEffect& /*effect*/) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  // Force feedback: a device command other than the reset (FFDeviceCommand).
  virtual X_RESULT WheelFFDeviceControl(uint32_t /*user_index*/, uint32_t /*command*/) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  // Force feedback: the two rumble motors a title would drive on a gamepad,
  // 0..65535, felt as a vibration of the wheel. A wheel that cannot play one
  // answers success all the same.
  virtual X_RESULT WheelFFSetRumble(uint32_t /*user_index*/, uint16_t /*left*/,
                                    uint16_t /*right*/) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  // Force feedback: overall strength, 0..kFFGainMax.
  virtual X_RESULT WheelFFSetGain(uint32_t /*user_index*/, uint32_t /*gain*/) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  // Force feedback: no force at all while the app holds the title still (true),
  // the title's own again after (false). The title's effects and gain are kept.
  virtual void WheelFFHold(uint32_t /*user_index*/, bool /*held*/) {}

  // The process is about to end without tearing anything down (rex::EndProcess): take
  // every force off the wheel, let go of its force feedback and stop the pads' rumble. Returns
  // within half a second even if something hangs. From any thread; nothing but the exit may follow.
  virtual void StopForcesForExit() {}

  // Setting the wheel up from a settings screen (rex/input/wheel.h). Safe to
  // call from any thread (a UI's render thread); a driver without a wheel
  // answers false, which is the default.
  //
  // GetWheelSetupInfo: what the wheel is and what each setting comes to.
  virtual bool GetWheelSetupInfo(uint32_t /*user_index*/, WheelSetupInfo* /*out*/) { return false; }
  // Start watching for an axis or button (a capture running is replaced).
  // False when there is no wheel device to watch.
  virtual bool WheelCaptureStart(uint32_t /*user_index*/, WheelCaptureKind /*kind*/) {
    return false;
  }
  // Where the capture is. A finished one is reported once, then kNone.
  virtual bool WheelCapturePoll(uint32_t /*user_index*/, WheelCaptureResult* /*out*/) {
    return false;
  }
  virtual void WheelCaptureCancel(uint32_t /*user_index*/) {}
  // Force-feedback tests. GetWheelFFTestInfo: false when there is no wheel at
  // all; true with out->available false for a wheel without force feedback.
  virtual bool GetWheelFFTestInfo(uint32_t /*user_index*/, WheelFFTestInfo* /*out*/) {
    return false;
  }
  // Start a test (one running is ended first), or kStop. False when nothing
  // was sent; GetWheelFFTestInfo's `last` says why.
  virtual bool WheelFFTest(uint32_t /*user_index*/, WheelFFTestKind /*kind*/) { return false; }

  virtual void OnWindowAvailable(rex::ui::Window* /*window*/) {}

  void set_is_active_callback(std::function<bool()> is_active_callback) {
    is_active_callback_ = is_active_callback;
  }

  // True from the callback while something that is not the title is using the
  // gamepads (a dialog navigated with the pad, ImGuiDrawer::HasGamepadNavigation):
  // a driver that reads gamepads then answers the title as when it is not
  // active. The keyboard and mouse driver is not asked, so the keyboard keeps
  // playing. Called from the threads the title reads its input on.
  void set_gamepads_claimed_callback(std::function<bool()> gamepads_claimed_callback) {
    gamepads_claimed_callback_ = gamepads_claimed_callback;
  }

  // The keyboard and mouse counterpart: true from the callback while something
  // that is not the title has them (an app's menu that holds the title still).
  // A driver that reads the keyboard and mouse then answers the title as when it
  // is not active, and a key still held when the claim ends stays hidden from
  // the title until it is let go, as a gamepad button does after a claim.
  // Called from the threads the title reads its input on.
  void set_keyboard_claimed_callback(std::function<bool()> keyboard_claimed_callback) {
    keyboard_claimed_callback_ = keyboard_claimed_callback;
  }

  // Whether this driver's buttons and sticks come from gamepads (as opposed to
  // the keyboard and mouse).
  virtual bool ReadsGamepads() const { return true; }

 protected:
  explicit InputDriver(rex::ui::Window* window, size_t window_z_order)
      : window_(window), window_z_order_(window_z_order) {}

  rex::ui::Window* window() const { return window_; }
  size_t window_z_order() const { return window_z_order_; }

  // Whether something that is not the title has this driver's gamepads now.
  bool gamepads_claimed() const {
    return gamepads_claimed_callback_ && ReadsGamepads() && gamepads_claimed_callback_();
  }

  // Whether something that is not the title has this driver's keyboard and mouse now.
  bool keyboard_claimed() const {
    return keyboard_claimed_callback_ && !ReadsGamepads() && keyboard_claimed_callback_();
  }

  bool is_active() const {
    if (is_active_callback_ && !is_active_callback_()) {
      return false;
    }
    return !gamepads_claimed() && !keyboard_claimed();
  }

 private:
  rex::ui::Window* window_;
  size_t window_z_order_;
  std::function<bool()> is_active_callback_ = nullptr;
  std::function<bool()> gamepads_claimed_callback_ = nullptr;
  std::function<bool()> keyboard_claimed_callback_ = nullptr;
};

}  // namespace rex::input
