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

#include <algorithm>
#include <cmath>

#include <rex/dbg.h>
#include <rex/input/flags.h>
#include <rex/input/input_driver.h>
#include <rex/input/input_system.h>
#include <rex/input/mnk/mnk_input_driver.h>
#include <rex/input/nop/nop_input_driver.h>
#include <rex/input/pad_script.h>
#include <rex/input/sdl/sdl_input_driver.h>
#include <rex/input/xinput/xinput_input_driver.h>
#include <rex/logging.h>

REXCVAR_DEFINE_STRING(input_backend, "sdl", "Input", "Input backend: sdl, xinput")
    .allowed({"sdl", "xinput"});

REXCVAR_DEFINE_BOOL(guide_button, false, "Input", "Enable guide button pass-through");
namespace rex::input {

InputSystem::InputSystem(rex::ui::Window* window) : window_(window) {}

InputSystem::~InputSystem() = default;

X_STATUS InputSystem::Setup() {
  return X_STATUS_SUCCESS;
}

void InputSystem::Shutdown() {
  drivers_.clear();
}

void InputSystem::AddDriver(std::unique_ptr<InputDriver> driver) {
  drivers_.push_back(std::move(driver));
}

void InputSystem::AttachWindow(rex::ui::Window* window) {
  window_ = window;
  for (auto& driver : drivers_) {
    driver->OnWindowAvailable(window);
  }
}

void InputSystem::SetActiveCallback(std::function<bool()> callback) {
  for (auto& driver : drivers_) {
    driver->set_is_active_callback(callback);
  }
}

X_RESULT InputSystem::GetCapabilities(uint32_t user_index, uint32_t flags,
                                      X_INPUT_CAPABILITIES* out_caps) {
  SCOPE_profile_cpu_f("hid");

  bool any_connected = false;
  for (auto& driver : drivers_) {
    X_RESULT result = driver->GetCapabilities(user_index, flags, out_caps);
    if (result != X_ERROR_DEVICE_NOT_CONNECTED) {
      any_connected = true;
    }
    if (result == X_ERROR_SUCCESS) {
      // A user who holds a steering wheel is a wheel to the title, whichever
      // driver answered for the gamepad side (rex/input/wheel.h).
      WheelState wheel;
      if (out_caps && GetWheelState(user_index, &wheel) == X_ERROR_SUCCESS) {
        out_caps->sub_type = 0x02;  // XINPUT_DEVSUBTYPE_WHEEL
        if (wheel.force_feedback) {
          out_caps->flags = static_cast<uint16_t>(out_caps->flags) | X_INPUT_CAPS_FFB_SUPPORTED;
        }
      }
      return result;
    }
  }
  return any_connected ? X_ERROR_EMPTY : X_ERROR_DEVICE_NOT_CONNECTED;
}

void InputSystem::SetGamepadsClaimedCallback(std::function<bool()> callback) {
  gamepads_claimed_ = callback;
  for (auto& driver : drivers_) {
    driver->set_gamepads_claimed_callback(callback);
  }
}

void InputSystem::SetKeyboardClaimedCallback(std::function<bool()> callback) {
  for (auto& driver : drivers_) {
    driver->set_keyboard_claimed_callback(callback);
  }
}

X_RESULT InputSystem::GetState(uint32_t user_index, X_INPUT_STATE* out_state) {
  return MergeState(user_index, out_state, false);
}

void InputSystem::ReserveChord(uint16_t buttons, std::chrono::milliseconds hold_back) {
  std::lock_guard<std::mutex> lock(chord_mutex_);
  chord_buttons_ = buttons;
  chord_hold_back_ = hold_back;
  for (ChordUser& user : chord_users_) {
    user = ChordUser{};
  }
}

// See ReserveChord. `state` is what the title is about to be told; the chord's
// buttons in it are replaced by what the title may see of them.
void InputSystem::HoldBackChord(uint32_t user_index, X_INPUT_STATE* state) {
  // A dialog has just taken the gamepads (the chord opened it, or a key did):
  // the drivers answer "nothing held" from now on, which must not be read as
  // "let go". A button that was still being held back is the app's, not a tap.
  const bool claimed = gamepads_claimed_ && gamepads_claimed_();
  std::lock_guard<std::mutex> lock(chord_mutex_);
  if (chord_buttons_ == 0 || user_index >= 4) {
    return;
  }
  ChordUser& user = chord_users_[user_index];
  const uint16_t down = static_cast<uint16_t>(state->gamepad.buttons);
  const bool chord_down = (down & chord_buttons_) == chord_buttons_;
  const auto now = std::chrono::steady_clock::now();
  const auto ms_since = [&now](std::chrono::steady_clock::time_point then) {
    return std::chrono::duration<double, std::milli>(now - then).count();
  };
  // Only a test run's scripted pad makes the lone presses talk (the delay is
  // measured from these lines); a kept chord is rare and always logged.
  const bool verbose = PadScriptOn();
  uint16_t shown = 0;
  bool kept_now = false;
  for (int bit = 0; bit < 16; ++bit) {
    const uint16_t mask = static_cast<uint16_t>(1u << bit);
    if ((chord_buttons_ & mask) == 0) {
      continue;
    }
    ChordButton& b = user.button[bit];
    const bool is_down = (down & mask) != 0;
    switch (b.phase) {
      case ChordPhase::kUp:
        if (is_down) {
          b.phase = ChordPhase::kPending;
          b.since = now;
          b.reads = 0;
        }
        break;
      case ChordPhase::kPending:
        ++b.reads;
        if (claimed) {
          b.phase = ChordPhase::kKept;
        } else if (!is_down) {
          // A tap shorter than the hold-back: the title gets it now, as long as it was.
          b.phase = ChordPhase::kTap;
          b.until =
              now + std::max(now - b.since,
                             std::chrono::steady_clock::duration(std::chrono::milliseconds(34)));
          if (verbose) {
            REXLOG_WARN(
                "input: chord hold-back: user {} button {:04X} was tapped for {:.0f} ms; the title "
                "sees it now",
                user_index, mask, ms_since(b.since));
          }
        } else if (chord_down) {
          b.phase = ChordPhase::kKept;
          kept_now = true;
        } else if (now - b.since >= chord_hold_back_) {
          b.phase = ChordPhase::kPassing;
          if (verbose) {
            REXLOG_WARN(
                "input: chord hold-back: user {} button {:04X} reaches the title {:.1f} ms ({} "
                "reads) after it "
                "was first read",
                user_index, mask, ms_since(b.since), b.reads);
          }
        }
        break;
      case ChordPhase::kPassing:
      case ChordPhase::kKept:
        if (!is_down) {
          b.phase = ChordPhase::kUp;
        }
        break;
      case ChordPhase::kTap:
        if (now >= b.until) {
          b.phase = ChordPhase::kUp;
        }
        break;
    }
    if (b.phase == ChordPhase::kPassing || b.phase == ChordPhase::kTap) {
      shown |= mask;
    }
  }
  if (kept_now) {
    // One line a chord: when the last of its buttons has been settled.
    bool pending = false;
    for (int bit = 0; bit < 16; ++bit) {
      pending = pending || user.button[bit].phase == ChordPhase::kPending;
    }
    if (!pending) {
      REXLOG_WARN(
          "input: the reserved chord {:04X} was pressed (user {}); the title is not told of the "
          "buttons that came with it",
          chord_buttons_, user_index);
    }
  }
  if (shown != user.shown) {
    user.shown = shown;
    ++user.changes;
  }
  state->gamepad.buttons = static_cast<uint16_t>((down & ~chord_buttons_) | shown);
  state->packet_number = static_cast<uint32_t>(state->packet_number) + user.changes;
}

X_RESULT InputSystem::GetRawState(uint32_t user_index, X_INPUT_STATE* out_state) {
  return MergeState(user_index, out_state, true);
}

X_RESULT InputSystem::MergeState(uint32_t user_index, X_INPUT_STATE* out_state, bool raw) {
  SCOPE_profile_cpu_f("hid");

  bool any_connected = false;
  bool first_result = true;
  X_INPUT_STATE merged = {};
  uint32_t packet_sum = 0;

  for (auto& driver : drivers_) {
    X_INPUT_STATE state = {};
    X_RESULT result =
        raw ? driver->GetRawState(user_index, &state) : driver->GetState(user_index, &state);
    if (result != X_ERROR_DEVICE_NOT_CONNECTED) {
      any_connected = true;
    }
    if (result == X_ERROR_SUCCESS) {
      packet_sum += static_cast<uint32_t>(state.packet_number);
      if (first_result) {
        merged = state;
        first_result = false;
      } else {
        // Merge: OR buttons, max triggers, max-magnitude sticks
        merged.gamepad.buttons = static_cast<uint16_t>(merged.gamepad.buttons) |
                                 static_cast<uint16_t>(state.gamepad.buttons);
        merged.gamepad.left_trigger =
            std::max(merged.gamepad.left_trigger, state.gamepad.left_trigger);
        merged.gamepad.right_trigger =
            std::max(merged.gamepad.right_trigger, state.gamepad.right_trigger);

        auto merge_axis = [](int16_t a, int16_t b) -> int16_t {
          return (std::abs(static_cast<int>(a)) >= std::abs(static_cast<int>(b))) ? a : b;
        };
        merged.gamepad.thumb_lx = merge_axis(merged.gamepad.thumb_lx, state.gamepad.thumb_lx);
        merged.gamepad.thumb_ly = merge_axis(merged.gamepad.thumb_ly, state.gamepad.thumb_ly);
        merged.gamepad.thumb_rx = merge_axis(merged.gamepad.thumb_rx, state.gamepad.thumb_rx);
        merged.gamepad.thumb_ry = merge_axis(merged.gamepad.thumb_ry, state.gamepad.thumb_ry);

        if (static_cast<uint32_t>(state.packet_number) >
            static_cast<uint32_t>(merged.packet_number)) {
          merged.packet_number = state.packet_number;
        }
      }
    }
  }

  if (first_result) {
    return any_connected ? X_ERROR_EMPTY : X_ERROR_DEVICE_NOT_CONNECTED;
  }

  // A test run's scripted pad (rex/input/pad_script.h) is read with the window
  // not in front. The keyboard driver's packet number then stands still and is
  // usually the largest, so the largest number would hide the scripted pad's
  // changes from a title that only looks at a state whose number changed. The
  // sum moves with every driver.
  if (PadScriptOn()) {
    merged.packet_number = packet_sum;
  }

  // What the title sees of a chord the app keeps for itself (ReserveChord).
  if (!raw) {
    HoldBackChord(user_index, &merged);
  }

  if (out_state) {
    *out_state = merged;
  }
  return X_ERROR_SUCCESS;
}

X_RESULT InputSystem::SetState(uint32_t user_index, X_INPUT_VIBRATION* vibration) {
  SCOPE_profile_cpu_f("hid");

  bool any_connected = false;
  for (auto& driver : drivers_) {
    X_RESULT result = driver->SetState(user_index, vibration);
    if (result != X_ERROR_DEVICE_NOT_CONNECTED) {
      any_connected = true;
    }
    if (result == X_ERROR_SUCCESS) {
      return result;
    }
  }
  return any_connected ? X_ERROR_EMPTY : X_ERROR_DEVICE_NOT_CONNECTED;
}

X_RESULT InputSystem::GetKeystroke(uint32_t user_index, uint32_t flags,
                                   X_INPUT_KEYSTROKE* out_keystroke) {
  SCOPE_profile_cpu_f("hid");

  bool any_connected = false;
  for (auto& driver : drivers_) {
    X_RESULT result = driver->GetKeystroke(user_index, flags, out_keystroke);
    if (result != X_ERROR_DEVICE_NOT_CONNECTED) {
      any_connected = true;
    }
    if (result == X_ERROR_SUCCESS || result == X_ERROR_EMPTY) {
      return result;
    }
  }
  return any_connected ? X_ERROR_EMPTY : X_ERROR_DEVICE_NOT_CONNECTED;
}

X_RESULT InputSystem::GetWheelState(uint32_t user_index, WheelState* out_state) {
  for (auto& driver : drivers_) {
    if (driver->GetWheelState(user_index, out_state) == X_ERROR_SUCCESS) {
      return X_ERROR_SUCCESS;
    }
  }
  return X_ERROR_DEVICE_NOT_CONNECTED;
}

X_RESULT InputSystem::WheelFFReset(uint32_t user_index) {
  for (auto& driver : drivers_) {
    if (driver->WheelFFReset(user_index) == X_ERROR_SUCCESS) {
      return X_ERROR_SUCCESS;
    }
  }
  return X_ERROR_DEVICE_NOT_CONNECTED;
}

X_RESULT InputSystem::WheelFFSetEffects(uint32_t user_index, const FFEffect* effects,
                                        size_t count) {
  for (auto& driver : drivers_) {
    if (driver->WheelFFSetEffects(user_index, effects, count) == X_ERROR_SUCCESS) {
      return X_ERROR_SUCCESS;
    }
  }
  return X_ERROR_DEVICE_NOT_CONNECTED;
}

X_RESULT InputSystem::WheelFFOperate(uint32_t user_index, const FFOperation* operations,
                                     size_t count) {
  for (auto& driver : drivers_) {
    if (driver->WheelFFOperate(user_index, operations, count) == X_ERROR_SUCCESS) {
      return X_ERROR_SUCCESS;
    }
  }
  return X_ERROR_DEVICE_NOT_CONNECTED;
}

X_RESULT InputSystem::WheelFFUpdateEffect(uint32_t user_index, const FFEffect& effect) {
  for (auto& driver : drivers_) {
    if (driver->WheelFFUpdateEffect(user_index, effect) == X_ERROR_SUCCESS) {
      return X_ERROR_SUCCESS;
    }
  }
  return X_ERROR_DEVICE_NOT_CONNECTED;
}

X_RESULT InputSystem::WheelFFDeviceControl(uint32_t user_index, uint32_t command) {
  for (auto& driver : drivers_) {
    if (driver->WheelFFDeviceControl(user_index, command) == X_ERROR_SUCCESS) {
      return X_ERROR_SUCCESS;
    }
  }
  return X_ERROR_DEVICE_NOT_CONNECTED;
}

X_RESULT InputSystem::WheelFFSetRumble(uint32_t user_index, uint16_t left, uint16_t right) {
  for (auto& driver : drivers_) {
    if (driver->WheelFFSetRumble(user_index, left, right) == X_ERROR_SUCCESS) {
      return X_ERROR_SUCCESS;
    }
  }
  return X_ERROR_DEVICE_NOT_CONNECTED;
}

X_RESULT InputSystem::WheelFFSetGain(uint32_t user_index, uint32_t gain) {
  for (auto& driver : drivers_) {
    if (driver->WheelFFSetGain(user_index, gain) == X_ERROR_SUCCESS) {
      return X_ERROR_SUCCESS;
    }
  }
  return X_ERROR_DEVICE_NOT_CONNECTED;
}

void InputSystem::WheelFFHold(uint32_t user_index, bool held) {
  for (auto& driver : drivers_) {
    driver->WheelFFHold(user_index, held);
  }
}

void InputSystem::StopForcesForExit() {
  for (auto& driver : drivers_) {
    driver->StopForcesForExit();
  }
}

bool InputSystem::GetWheelSetupInfo(uint32_t user_index, WheelSetupInfo* out) {
  for (auto& driver : drivers_) {
    if (driver->GetWheelSetupInfo(user_index, out)) {
      return true;
    }
  }
  return false;
}

bool InputSystem::WheelCaptureStart(uint32_t user_index, WheelCaptureKind kind) {
  for (auto& driver : drivers_) {
    if (driver->WheelCaptureStart(user_index, kind)) {
      return true;
    }
  }
  return false;
}

bool InputSystem::WheelCapturePoll(uint32_t user_index, WheelCaptureResult* out) {
  for (auto& driver : drivers_) {
    if (driver->WheelCapturePoll(user_index, out)) {
      return true;
    }
  }
  if (out) {
    *out = WheelCaptureResult{};
  }
  return false;
}

void InputSystem::WheelCaptureCancel(uint32_t user_index) {
  for (auto& driver : drivers_) {
    driver->WheelCaptureCancel(user_index);
  }
}

bool InputSystem::GetWheelFFTestInfo(uint32_t user_index, WheelFFTestInfo* out) {
  for (auto& driver : drivers_) {
    if (driver->GetWheelFFTestInfo(user_index, out)) {
      return true;
    }
  }
  return false;
}

bool InputSystem::WheelFFTest(uint32_t user_index, WheelFFTestKind kind) {
  for (auto& driver : drivers_) {
    if (driver->WheelFFTest(user_index, kind)) {
      return true;
    }
  }
  return false;
}

std::unique_ptr<InputSystem> CreateDefaultInputSystem(bool tool_mode) {
  auto input = std::make_unique<InputSystem>(nullptr);

  if (!tool_mode) {
#if REX_PLATFORM_WIN32
    if (REXCVAR_GET(input_backend) == "xinput") {
      auto xinput_driver = std::make_unique<xinput::XinputInputDriver>(nullptr, 0);
      if (xinput_driver->Setup() == X_STATUS_SUCCESS) {
        input->AddDriver(std::move(xinput_driver));
      }
    }
#endif

    if (REXCVAR_GET(input_backend) == "sdl") {
      auto sdl_driver = std::make_unique<sdl::SDLInputDriver>(nullptr, 0);
      if (sdl_driver->Setup() == X_STATUS_SUCCESS) {
        input->AddDriver(std::move(sdl_driver));
      }
    }

    // MnK driver (keyboard/mouse -> controller emulation)
    auto mnk_driver = std::make_unique<mnk::MnkInputDriver>(nullptr, 0);
    if (mnk_driver->Setup() == X_STATUS_SUCCESS) {
      input->AddDriver(std::move(mnk_driver));
    }
  }

  // NOP driver (primary in tool mode, fallback otherwise)
  uint8_t nop_index = tool_mode ? 0 : 1;
  input->AddDriver(std::make_unique<nop::NopInputDriver>(nullptr, nop_index));
  return input;
}

}  // namespace rex::input
