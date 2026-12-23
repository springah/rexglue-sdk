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

#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

#include <rex/input/input.h>
#include <rex/input/input_driver.h>
#include <rex/system/interfaces/input.h>

namespace rex::ui {
class Window;
}

namespace rex::input {

class InputSystem : public system::IInputSystem {
 public:
  explicit InputSystem(rex::ui::Window* window);
  ~InputSystem() override;

  rex::ui::Window* window() const { return window_; }

  X_STATUS Setup() override;
  void Shutdown() override;

  void AddDriver(std::unique_ptr<InputDriver> driver);
  void AttachWindow(rex::ui::Window* window);
  void SetActiveCallback(std::function<bool()> callback);
  // For the gamepad drivers only (InputDriver::set_gamepads_claimed_callback):
  // true while a dialog navigated with the pad has the gamepads.
  void SetGamepadsClaimedCallback(std::function<bool()> callback);
  // For the keyboard and mouse driver only (InputDriver::set_keyboard_claimed_callback):
  // true while the app has the keyboard and mouse (a menu that holds the title still).
  void SetKeyboardClaimedCallback(std::function<bool()> callback);

  // A chord of buttons the app keeps for itself (Start+Back to open its
  // settings, say), read by the app through GetRawState. The title must not act
  // on a press that turns out to be half of the chord, and two buttons never go
  // down in the same instant, so each button of the chord reaches the title
  // (GetState) only once it has been held alone for `hold_back`:
  //
  //  - the rest of the chord goes down within that time: the whole press is kept
  //    from the title until each button is let go;
  //  - it is let go within that time (a short tap): the title sees it then, for
  //    as long as it was held (two reads at least);
  //  - it is still held alone after that time: the title sees it from then on.
  //
  // So a lone press of a chord button is `hold_back` late and no shorter, and
  // every other button, the sticks and the triggers are untouched. A button
  // that was already passed on when the rest of the chord arrives stays passed
  // on (it was a press of its own). `buttons` = 0 turns it off (the default).
  void ReserveChord(uint16_t buttons, std::chrono::milliseconds hold_back);

  X_RESULT GetCapabilities(uint32_t user_index, uint32_t flags, X_INPUT_CAPABILITIES* out_caps);
  X_RESULT GetState(uint32_t user_index, X_INPUT_STATE* out_state);
  // The same merge over InputDriver::GetRawState: what is held, whatever the
  // title is allowed to see.
  X_RESULT GetRawState(uint32_t user_index, X_INPUT_STATE* out_state);
  X_RESULT SetState(uint32_t user_index, X_INPUT_VIBRATION* vibration);
  X_RESULT GetKeystroke(uint32_t user_index, uint32_t flags, X_INPUT_KEYSTROKE* out_keystroke);

  // Steering wheel and its force feedback (rex/input/wheel.h): the first driver
  // that holds a wheel for the user answers. X_ERROR_DEVICE_NOT_CONNECTED when
  // none does.
  X_RESULT GetWheelState(uint32_t user_index, WheelState* out_state);
  X_RESULT WheelFFReset(uint32_t user_index);
  X_RESULT WheelFFSetEffects(uint32_t user_index, const FFEffect* effects, size_t count);
  X_RESULT WheelFFOperate(uint32_t user_index, const FFOperation* operations, size_t count);
  X_RESULT WheelFFUpdateEffect(uint32_t user_index, const FFEffect& effect);
  X_RESULT WheelFFDeviceControl(uint32_t user_index, uint32_t command);
  X_RESULT WheelFFSetRumble(uint32_t user_index, uint16_t left, uint16_t right);
  X_RESULT WheelFFSetGain(uint32_t user_index, uint32_t gain);
  // No wheel force while the app holds the title still (InputDriver::WheelFFHold).
  void WheelFFHold(uint32_t user_index, bool held);
  // Before a hard exit (InputDriver::StopForcesForExit). ReXApp calls it on its
  // own exits; an app that calls std::_Exit itself should too.
  void StopForcesForExit();

  // Setting the wheel up from a settings screen (InputDriver::GetWheelSetupInfo
  // and the WheelCapture* calls): the first driver that holds a wheel answers.
  // Callable from the UI's render thread.
  bool GetWheelSetupInfo(uint32_t user_index, WheelSetupInfo* out);
  bool WheelCaptureStart(uint32_t user_index, WheelCaptureKind kind);
  // False (and `out` kNone) when no driver has a capture to report.
  bool WheelCapturePoll(uint32_t user_index, WheelCaptureResult* out);
  void WheelCaptureCancel(uint32_t user_index);
  // Force-feedback tests (InputDriver::GetWheelFFTestInfo / WheelFFTest), from
  // the UI's render thread too.
  bool GetWheelFFTestInfo(uint32_t user_index, WheelFFTestInfo* out);
  bool WheelFFTest(uint32_t user_index, WheelFFTestKind kind);

 private:
  X_RESULT MergeState(uint32_t user_index, X_INPUT_STATE* out_state, bool raw);
  void HoldBackChord(uint32_t user_index, X_INPUT_STATE* state);

  // ReserveChord's state: per user, per button of the chord.
  enum class ChordPhase : uint8_t { kUp, kPending, kPassing, kKept, kTap };
  struct ChordButton {
    ChordPhase phase = ChordPhase::kUp;
    std::chrono::steady_clock::time_point since;  // kPending: first read that saw it down
    std::chrono::steady_clock::time_point until;  // kTap: shown to the title until then
    uint32_t reads = 0;                           // kPending: reads since then
  };
  struct ChordUser {
    ChordButton button[16];
    uint16_t shown = 0;  // the chord buttons the title was last told are down
    uint32_t changes =
        0;  // added to the packet number: the title looks at a state whose number changed
  };
  std::mutex chord_mutex_;
  // SetGamepadsClaimedCallback's, kept for HoldBackChord.
  std::function<bool()> gamepads_claimed_;
  uint16_t chord_buttons_ = 0;
  std::chrono::milliseconds chord_hold_back_{0};
  ChordUser chord_users_[4];

  rex::ui::Window* window_ = nullptr;

  std::vector<std::unique_ptr<InputDriver>> drivers_;
};

/// Create a default InputSystem with SDL + NOP drivers.
/// In tool mode, only the NOP driver is added.
std::unique_ptr<InputSystem> CreateDefaultInputSystem(bool tool_mode);

}  // namespace rex::input
