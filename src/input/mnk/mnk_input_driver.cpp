/**
 * @file        input/mnk/mnk_input_driver.cpp
 * @brief       Keyboard/mouse input driver implementation.
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */
#include <rex/input/mnk/mnk_input_driver.h>

#include <rex/cvar.h>
#include <rex/input/input.h>
#include <rex/logging.h>
#include <rex/ui/keybinds.h>
#include <rex/ui/virtual_key.h>
#include <rex/ui/window.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#if REX_PLATFORM_WIN32
#include <Windows.h>
#endif

REXCVAR_DEFINE_BOOL(mnk_mode, true, "Input",
                    "Enable keyboard/mouse controller emulation (on by default)");
REXCVAR_DEFINE_INT32(mnk_user_index, 0, "Input", "Controller slot (0-3) for MnK").range(0, 3);
REXCVAR_DEFINE_DOUBLE(mnk_sensitivity, 1.0, "Input", "Mouse sensitivity for right stick")
    .range(0.01, 10.0);
REXCVAR_DEFINE_BOOL(mnk_mouse_capture, false, "Input",
                    "Capture/hide the mouse and map its motion to the right stick. Off by default "
                    "(keyboard-only play); enable per-game for titles that use mouse aim.");

REXCVAR_DEFINE_INT32(
    mnk_stick_ramp_ms, 0, "Input",
    "Time in milliseconds for a held left-stick key to reach full deflection, and to "
    "let go again (0 = at once). A short ramp makes keyboard steering less abrupt")
    .range(0, 1000);

REXCVAR_DEFINE_STRING(keybind_a, "Space", "Input/Keybinds/Controller", "A button");
REXCVAR_DEFINE_STRING(keybind_b, "Shift", "Input/Keybinds/Controller", "B button");
REXCVAR_DEFINE_STRING(keybind_x, "R", "Input/Keybinds/Controller", "X button");
REXCVAR_DEFINE_STRING(keybind_y, "E", "Input/Keybinds/Controller", "Y button");
REXCVAR_DEFINE_STRING(keybind_left_trigger, "RMB", "Input/Keybinds/Controller", "Left trigger");
REXCVAR_DEFINE_STRING(keybind_right_trigger, "LMB", "Input/Keybinds/Controller", "Right trigger");
REXCVAR_DEFINE_STRING(keybind_left_shoulder, "Q", "Input/Keybinds/Controller", "Left shoulder");
REXCVAR_DEFINE_STRING(keybind_right_shoulder, "F", "Input/Keybinds/Controller", "Right shoulder");
REXCVAR_DEFINE_STRING(keybind_lstick_up, "W", "Input/Keybinds/Controller", "Left stick up");
REXCVAR_DEFINE_STRING(keybind_lstick_down, "S", "Input/Keybinds/Controller", "Left stick down");
REXCVAR_DEFINE_STRING(keybind_lstick_left, "A", "Input/Keybinds/Controller", "Left stick left");
REXCVAR_DEFINE_STRING(keybind_lstick_right, "D", "Input/Keybinds/Controller", "Left stick right");
REXCVAR_DEFINE_STRING(keybind_lstick_press, "C", "Input/Keybinds/Controller", "Left stick press");
REXCVAR_DEFINE_STRING(keybind_rstick_press, "MMB", "Input/Keybinds/Controller",
                      "Right stick press");
// Right stick on keys as well as on the captured mouse: titles with stick
// prompts (Asura's Wrath: push both sticks) are otherwise unplayable on a
// keyboard.
REXCVAR_DEFINE_STRING(keybind_rstick_up, "I", "Input/Keybinds/Controller", "Right stick up");
REXCVAR_DEFINE_STRING(keybind_rstick_down, "K", "Input/Keybinds/Controller", "Right stick down");
REXCVAR_DEFINE_STRING(keybind_rstick_left, "J", "Input/Keybinds/Controller", "Right stick left");
REXCVAR_DEFINE_STRING(keybind_rstick_right, "L", "Input/Keybinds/Controller", "Right stick right");
REXCVAR_DEFINE_STRING(keybind_dpad_up, "Up", "Input/Keybinds/Controller", "D-pad up");
REXCVAR_DEFINE_STRING(keybind_dpad_down, "Down", "Input/Keybinds/Controller", "D-pad down");
REXCVAR_DEFINE_STRING(keybind_dpad_left, "Left", "Input/Keybinds/Controller", "D-pad left");
REXCVAR_DEFINE_STRING(keybind_dpad_right, "Right", "Input/Keybinds/Controller", "D-pad right");
REXCVAR_DEFINE_STRING(keybind_back, "Tab", "Input/Keybinds/Controller", "Back button");
REXCVAR_DEFINE_STRING(keybind_start, "Return", "Input/Keybinds/Controller", "Start button");
REXCVAR_DEFINE_STRING(keybind_guide, "", "Input/Keybinds/Controller", "Guide button");

namespace rex::input::mnk {

using rex::ui::VirtualKey;

MnkInputDriver::MnkInputDriver(rex::ui::Window* window, size_t window_z_order)
    : InputDriver(window, window_z_order) {}

MnkInputDriver::~MnkInputDriver() {
  // Detach handled by OnClosing; if window outlives the driver, clean up here.
  if (attached_window_) {
    attached_window_->RemoveInputListener(this);
    attached_window_->RemoveListener(this);
    attached_window_ = nullptr;
  }
}

X_STATUS MnkInputDriver::Setup() {
  REXLOG_INFO("MnK input driver initialized");
  return X_STATUS_SUCCESS;
}

void MnkInputDriver::OnWindowAvailable(rex::ui::Window* window) {
  if (window) {
    attached_window_ = window;
    window->AddInputListener(this, window_z_order());
    window->AddListener(this);
  }
}

void MnkInputDriver::OnClosing(rex::ui::UIEvent&) {
  if (attached_window_) {
    if (mouse_captured_) {
      mouse_captured_ = false;
      attached_window_->SetCursorVisibility(precapture_cursor_visibility_);
      attached_window_->ReleaseMouse();
    }
    attached_window_->RemoveInputListener(this);
    attached_window_->RemoveListener(this);
    attached_window_ = nullptr;
  }
}

uint32_t MnkInputDriver::UserIndex() const {
  return static_cast<uint32_t>(REXCVAR_GET(mnk_user_index));
}

bool MnkInputDriver::IsEnabled() const {
  return REXCVAR_GET(mnk_mode);
}

// A bind names one key ("Space") or several, separated by commas ("Up, W"):
// any of them counts. Calls fn with each key of the bind that parses.
template <typename Fn>
static void ForEachBindKey(const std::string& bind, Fn&& fn) {
  size_t at = 0;
  while (at <= bind.size()) {
    size_t end = bind.find(',', at);
    if (end == std::string::npos)
      end = bind.size();
    size_t first = at;
    size_t last = end;
    while (first < last && bind[first] == ' ')
      ++first;
    while (last > first && bind[last - 1] == ' ')
      --last;
    if (last > first) {
      const VirtualKey vk = rex::ui::ParseVirtualKey(bind.substr(first, last - first));
      if (vk != VirtualKey::kNone)
        fn(vk);
    }
    at = end + 1;
  }
}

// Developer switch for unattended runs: MNK_KEY_SCRIPT="38:Return 46:Space 92:Up:7000"
// holds each named key from that many seconds after the driver's first state
// read, for 150 ms or the given number of milliseconds, as if it were pressed
// on the keyboard. It goes through the binds like a real key, and the driver
// then answers without the window having to be in front. Nothing is typed into
// any window.
struct ScriptedKey {
  double at;
  double hold;
  uint16_t vk;
};

static const std::vector<ScriptedKey>& KeyScript() {
  static const std::vector<ScriptedKey> script = [] {
    std::vector<ScriptedKey> keys;
    const char* text = std::getenv("MNK_KEY_SCRIPT");
    if (text == nullptr) {
      return keys;
    }
    std::string all(text);
    size_t at = 0;
    while (at < all.size()) {
      size_t end = all.find(' ', at);
      if (end == std::string::npos)
        end = all.size();
      const std::string item = all.substr(at, end - at);
      at = end + 1;
      const size_t c1 = item.find(':');
      if (c1 == std::string::npos)
        continue;
      const size_t c2 = item.find(':', c1 + 1);
      const std::string name =
          item.substr(c1 + 1, c2 == std::string::npos ? std::string::npos : c2 - c1 - 1);
      const VirtualKey vk = rex::ui::ParseVirtualKey(name);
      if (vk == VirtualKey::kNone || static_cast<uint16_t>(vk) >= 256)
        continue;
      const double hold_ms = c2 == std::string::npos ? 150.0 : std::atof(item.c_str() + c2 + 1);
      keys.push_back({std::atof(item.c_str()), hold_ms / 1000.0, static_cast<uint16_t>(vk)});
    }
    REXLOG_WARN("mnk: {} scripted key presses from MNK_KEY_SCRIPT", keys.size());
    return keys;
  }();
  return script;
}

static bool IsBindPressed(const bool (&key_down)[256], const std::string& cvar_val) {
  bool pressed = false;
  ForEachBindKey(cvar_val, [&](VirtualKey vk) {
    const uint16_t idx = static_cast<uint16_t>(vk);
    pressed = pressed || (idx < 256 && key_down[idx]);
  });
  return pressed;
}

X_RESULT MnkInputDriver::GetCapabilities(uint32_t user_index, uint32_t flags,
                                         X_INPUT_CAPABILITIES* out_caps) {
  if (!IsEnabled() || user_index != UserIndex()) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  if (out_caps) {
    std::memset(out_caps, 0, sizeof(*out_caps));
    out_caps->type = 0x01;
    out_caps->sub_type = 0x01;
    out_caps->flags = 0;
    out_caps->gamepad.buttons = 0xFFFF;
    out_caps->gamepad.left_trigger = 0xFF;
    out_caps->gamepad.right_trigger = 0xFF;
    out_caps->gamepad.thumb_lx = static_cast<int16_t>(0x7FFF);
    out_caps->gamepad.thumb_ly = static_cast<int16_t>(0x7FFF);
    out_caps->gamepad.thumb_rx = static_cast<int16_t>(0x7FFF);
    out_caps->gamepad.thumb_ry = static_cast<int16_t>(0x7FFF);
    out_caps->vibration.left_motor_speed = 0xFFFF;
    out_caps->vibration.right_motor_speed = 0xFFFF;
  }
  return X_ERROR_SUCCESS;
}

// Below: the pad a set of held keys makes, by the keybind_* settings.
static uint16_t ButtonsFromKeys(const bool (&keys)[256]);
static void LeftStickFromKeys(const bool (&keys)[256], int32_t* lx, int32_t* ly);
static void RightStickKeys(const bool (&keys)[256], int32_t* rx, int32_t* ry);

X_RESULT MnkInputDriver::GetState(uint32_t user_index, X_INPUT_STATE* out_state) {
  if (!IsEnabled() || user_index != UserIndex()) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }

  UpdateMouseCapture();

  const std::vector<ScriptedKey>& script = KeyScript();
  // Asked before the lock: the callbacks are the app's.
  const bool active = is_active();
  const bool claimed = keyboard_claimed();

  std::lock_guard lock(state_mutex_);

  bool keys[256];
  KeysHeldLocked(keys);

  // The app gave the keyboard back (set_keyboard_claimed_callback): a key still
  // held then (the one that closed its menu, or one held through it) stays
  // hidden from the title until it is let go. Latched on the claim only, as the
  // gamepad drivers do, never on the active callback.
  if (!claimed && was_claimed_) {
    std::memcpy(held_at_release_, keys, sizeof(keys));
  }
  was_claimed_ = claimed;
  for (size_t i = 0; i < 256; ++i) {
    held_at_release_[i] = held_at_release_[i] && keys[i];
    if (held_at_release_[i]) {
      keys[i] = false;
    }
  }

  // Scripted keys need no focus (an unattended run), but they obey the same
  // "is the title allowed to see the keyboard" rule as real ones.
  if (!active || (script.empty() && !has_focus_)) {
    if (out_state) {
      std::memset(out_state, 0, sizeof(*out_state));
      out_state->packet_number = packet_number_;
    }
    return X_ERROR_SUCCESS;
  }

  uint16_t buttons = ButtonsFromKeys(keys);

  uint8_t lt = IsBindPressed(keys, REXCVAR_GET(keybind_left_trigger)) ? 0xFF : 0;
  uint8_t rt = IsBindPressed(keys, REXCVAR_GET(keybind_right_trigger)) ? 0xFF : 0;

  int32_t lx = 0;
  int32_t ly = 0;
  LeftStickFromKeys(keys, &lx, &ly);
  // mnk_stick_ramp_ms: the keys only say "all the way" or "not at all"; move
  // the stick toward that over the ramp time instead of jumping there. Going
  // through the centre (left held, then right) covers twice the distance.
  if (const int32_t ramp_ms = REXCVAR_GET(mnk_stick_ramp_ms); ramp_ms > 0) {
    static double level_x = 0.0, level_y = 0.0;
    static auto last = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    const double step =
        std::min(1.0, std::chrono::duration<double, std::milli>(now - last).count() / ramp_ms);
    last = now;
    const auto approach = [step](double level, int32_t target) {
      const double want = target > 0 ? 1.0 : target < 0 ? -1.0 : 0.0;
      return want > level ? std::min(want, level + step) : std::max(want, level - step);
    };
    level_x = approach(level_x, lx);
    level_y = approach(level_y, ly);
    lx = static_cast<int32_t>(std::lround(level_x * INT16_MAX));
    ly = static_cast<int32_t>(std::lround(level_y * INT16_MAX));
  }

  // Right stick from mouse motion — only when mouse capture is on; otherwise
  // the cursor moves freely and its deltas would be meaningless/jittery.
  int32_t rx = 0;
  int32_t ry = 0;
  if (REXCVAR_GET(mnk_mouse_capture)) {
    double sensitivity = REXCVAR_GET(mnk_sensitivity);
    constexpr double kBaseScale = 200.0;
    rx = static_cast<int32_t>(mouse_dx_ * sensitivity * kBaseScale);
    ry = static_cast<int32_t>(-mouse_dy_ * sensitivity * kBaseScale);
  }
  mouse_dx_ = 0;
  mouse_dy_ = 0;
  // Right stick keys add to the mouse deflection (clamped below).
  RightStickKeys(keys, &rx, &ry);

  auto clamp16 = [](int32_t v) -> int16_t {
    return static_cast<int16_t>(std::clamp(v, (int32_t)INT16_MIN, (int32_t)INT16_MAX));
  };

  packet_number_++;

  if (out_state) {
    out_state->packet_number = packet_number_;
    out_state->gamepad.buttons = buttons;
    out_state->gamepad.left_trigger = lt;
    out_state->gamepad.right_trigger = rt;
    out_state->gamepad.thumb_lx = clamp16(lx);
    out_state->gamepad.thumb_ly = clamp16(ly);
    out_state->gamepad.thumb_rx = clamp16(rx);
    out_state->gamepad.thumb_ry = clamp16(ry);
  }
  return X_ERROR_SUCCESS;
}

// What is held on the keyboard now (real and scripted keys), whether or not the
// title may see it: for the app's own readers (a list navigated with the
// keyboard while the title is held, the Start+Back chord). No mouse movement is
// consumed, no stick ramp, and the title's packet number does not move.
X_RESULT MnkInputDriver::GetRawState(uint32_t user_index, X_INPUT_STATE* out_state) {
  if (!IsEnabled() || user_index != UserIndex()) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  std::lock_guard lock(state_mutex_);
  bool keys[256];
  KeysHeldLocked(keys);
  if (out_state) {
    std::memset(out_state, 0, sizeof(*out_state));
    int32_t lx = 0, ly = 0, rx = 0, ry = 0;
    LeftStickFromKeys(keys, &lx, &ly);
    RightStickKeys(keys, &rx, &ry);
    auto clamp16 = [](int32_t v) -> int16_t {
      return static_cast<int16_t>(std::clamp(v, (int32_t)INT16_MIN, (int32_t)INT16_MAX));
    };
    out_state->packet_number = packet_number_;
    out_state->gamepad.buttons = ButtonsFromKeys(keys);
    out_state->gamepad.left_trigger =
        IsBindPressed(keys, REXCVAR_GET(keybind_left_trigger)) ? 0xFF : 0;
    out_state->gamepad.right_trigger =
        IsBindPressed(keys, REXCVAR_GET(keybind_right_trigger)) ? 0xFF : 0;
    out_state->gamepad.thumb_lx = clamp16(lx);
    out_state->gamepad.thumb_ly = clamp16(ly);
    out_state->gamepad.thumb_rx = clamp16(rx);
    out_state->gamepad.thumb_ry = clamp16(ry);
  }
  return X_ERROR_SUCCESS;
}

// The keys held now: the real ones, plus the scripted ones of a test run
// (MNK_KEY_SCRIPT, timed from the first read of either kind).
void MnkInputDriver::KeysHeldLocked(bool (&keys)[256]) {
  std::memcpy(keys, key_down_, sizeof(key_down_));
  const std::vector<ScriptedKey>& script = KeyScript();
  if (!script.empty()) {
    static const auto t0 = std::chrono::steady_clock::now();
    const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    for (const ScriptedKey& key : script) {
      if (t >= key.at && t < key.at + key.hold) {
        keys[key.vk] = true;
      }
    }
  }
}

static void LeftStickFromKeys(const bool (&keys)[256], int32_t* lx, int32_t* ly) {
  if (IsBindPressed(keys, REXCVAR_GET(keybind_lstick_left)))
    *lx -= INT16_MAX;
  if (IsBindPressed(keys, REXCVAR_GET(keybind_lstick_right)))
    *lx += INT16_MAX;
  if (IsBindPressed(keys, REXCVAR_GET(keybind_lstick_up)))
    *ly += INT16_MAX;
  if (IsBindPressed(keys, REXCVAR_GET(keybind_lstick_down)))
    *ly -= INT16_MAX;
}

static void RightStickKeys(const bool (&keys)[256], int32_t* rx, int32_t* ry) {
  if (IsBindPressed(keys, REXCVAR_GET(keybind_rstick_left)))
    *rx -= INT16_MAX;
  if (IsBindPressed(keys, REXCVAR_GET(keybind_rstick_right)))
    *rx += INT16_MAX;
  if (IsBindPressed(keys, REXCVAR_GET(keybind_rstick_up)))
    *ry += INT16_MAX;
  if (IsBindPressed(keys, REXCVAR_GET(keybind_rstick_down)))
    *ry -= INT16_MAX;
}

static uint16_t ButtonsFromKeys(const bool (&keys)[256]) {
  uint16_t buttons = 0;
  if (IsBindPressed(keys, REXCVAR_GET(keybind_a)))
    buttons |= X_INPUT_GAMEPAD_A;
  if (IsBindPressed(keys, REXCVAR_GET(keybind_b)))
    buttons |= X_INPUT_GAMEPAD_B;
  if (IsBindPressed(keys, REXCVAR_GET(keybind_x)))
    buttons |= X_INPUT_GAMEPAD_X;
  if (IsBindPressed(keys, REXCVAR_GET(keybind_y)))
    buttons |= X_INPUT_GAMEPAD_Y;
  if (IsBindPressed(keys, REXCVAR_GET(keybind_left_shoulder)))
    buttons |= X_INPUT_GAMEPAD_LEFT_SHOULDER;
  if (IsBindPressed(keys, REXCVAR_GET(keybind_right_shoulder)))
    buttons |= X_INPUT_GAMEPAD_RIGHT_SHOULDER;
  if (IsBindPressed(keys, REXCVAR_GET(keybind_lstick_press)))
    buttons |= X_INPUT_GAMEPAD_LEFT_THUMB;
  if (IsBindPressed(keys, REXCVAR_GET(keybind_rstick_press)))
    buttons |= X_INPUT_GAMEPAD_RIGHT_THUMB;
  if (IsBindPressed(keys, REXCVAR_GET(keybind_back)))
    buttons |= X_INPUT_GAMEPAD_BACK;
  if (IsBindPressed(keys, REXCVAR_GET(keybind_start)))
    buttons |= X_INPUT_GAMEPAD_START;
  if (IsBindPressed(keys, REXCVAR_GET(keybind_guide)))
    buttons |= X_INPUT_GAMEPAD_GUIDE;
  if (IsBindPressed(keys, REXCVAR_GET(keybind_dpad_up)))
    buttons |= X_INPUT_GAMEPAD_DPAD_UP;
  if (IsBindPressed(keys, REXCVAR_GET(keybind_dpad_down)))
    buttons |= X_INPUT_GAMEPAD_DPAD_DOWN;
  if (IsBindPressed(keys, REXCVAR_GET(keybind_dpad_left)))
    buttons |= X_INPUT_GAMEPAD_DPAD_LEFT;
  if (IsBindPressed(keys, REXCVAR_GET(keybind_dpad_right)))
    buttons |= X_INPUT_GAMEPAD_DPAD_RIGHT;
  return buttons;
}

X_RESULT MnkInputDriver::SetState(uint32_t user_index, X_INPUT_VIBRATION* vibration) {
  if (!IsEnabled() || user_index != UserIndex()) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  return X_ERROR_SUCCESS;
}

X_RESULT MnkInputDriver::GetKeystroke(uint32_t user_index, uint32_t flags,
                                      X_INPUT_KEYSTROKE* out_keystroke) {
  if (!IsEnabled() || user_index != UserIndex()) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  std::lock_guard lock(state_mutex_);
  if (!is_active()) {
    // Same rule as GetState: while an overlay or a system UI owns the input,
    // the title sees none. Drop what was typed meanwhile so it isn't replayed
    // into the title afterwards.
    keystroke_queue_ = {};
    return X_ERROR_EMPTY;
  }
  if (keystroke_queue_.empty()) {
    return X_ERROR_EMPTY;
  }
  if (out_keystroke) {
    *out_keystroke = keystroke_queue_.front();
  }
  keystroke_queue_.pop();
  return X_ERROR_SUCCESS;
}

void MnkInputDriver::EnqueueKeystroke(uint16_t vk_pad, bool down) {
  X_INPUT_KEYSTROKE ks = {};
  ks.virtual_key = vk_pad;
  ks.unicode = 0;
  ks.flags = down ? X_INPUT_KEYSTROKE_KEYDOWN : X_INPUT_KEYSTROKE_KEYUP;
  ks.user_index = static_cast<uint8_t>(UserIndex());
  ks.hid_code = 0;
  // Bound the queue: titles only drain it via XInputGetKeystroke (menus). If a
  // title polls GetState (gameplay) instead, untouched keystrokes would
  // otherwise accumulate forever. Drop the oldest beyond a small cap.
  constexpr size_t kMaxKeystrokes = 32;
  while (keystroke_queue_.size() >= kMaxKeystrokes) {
    keystroke_queue_.pop();
  }
  keystroke_queue_.push(ks);
}

void MnkInputDriver::EnqueueKeystrokesForKey(uint16_t vk, bool down) {
  using VK = rex::ui::VirtualKey;
  auto match = [&](const std::string& bind, VK pad) {
    bool hit = false;
    ForEachBindKey(bind, [&](VK key) { hit = hit || static_cast<uint16_t>(key) == vk; });
    if (hit)
      EnqueueKeystroke(static_cast<uint16_t>(pad), down);
  };
  match(REXCVAR_GET(keybind_a), VK::kXInputPadA);
  match(REXCVAR_GET(keybind_b), VK::kXInputPadB);
  match(REXCVAR_GET(keybind_x), VK::kXInputPadX);
  match(REXCVAR_GET(keybind_y), VK::kXInputPadY);
  match(REXCVAR_GET(keybind_left_shoulder), VK::kXInputPadLShoulder);
  match(REXCVAR_GET(keybind_right_shoulder), VK::kXInputPadRShoulder);
  match(REXCVAR_GET(keybind_left_trigger), VK::kXInputPadLTrigger);
  match(REXCVAR_GET(keybind_right_trigger), VK::kXInputPadRTrigger);
  match(REXCVAR_GET(keybind_lstick_press), VK::kXInputPadLThumbPress);
  match(REXCVAR_GET(keybind_rstick_press), VK::kXInputPadRThumbPress);
  match(REXCVAR_GET(keybind_back), VK::kXInputPadBack);
  match(REXCVAR_GET(keybind_start), VK::kXInputPadStart);
  match(REXCVAR_GET(keybind_dpad_up), VK::kXInputPadDpadUp);
  match(REXCVAR_GET(keybind_dpad_down), VK::kXInputPadDpadDown);
  match(REXCVAR_GET(keybind_dpad_left), VK::kXInputPadDpadLeft);
  match(REXCVAR_GET(keybind_dpad_right), VK::kXInputPadDpadRight);
  match(REXCVAR_GET(keybind_lstick_up), VK::kXInputPadLThumbUp);
  match(REXCVAR_GET(keybind_lstick_down), VK::kXInputPadLThumbDown);
  match(REXCVAR_GET(keybind_lstick_left), VK::kXInputPadLThumbLeft);
  match(REXCVAR_GET(keybind_lstick_right), VK::kXInputPadLThumbRight);
  match(REXCVAR_GET(keybind_rstick_up), VK::kXInputPadRThumbUp);
  match(REXCVAR_GET(keybind_rstick_down), VK::kXInputPadRThumbDown);
  match(REXCVAR_GET(keybind_rstick_left), VK::kXInputPadRThumbLeft);
  match(REXCVAR_GET(keybind_rstick_right), VK::kXInputPadRThumbRight);
}

void MnkInputDriver::CenterCursor() {
  if (!attached_window_)
    return;
  int32_t cx = static_cast<int32_t>(attached_window_->GetActualLogicalWidth() / 2);
  int32_t cy = static_cast<int32_t>(attached_window_->GetActualLogicalHeight() / 2);
  prev_mouse_x_ = cx;
  prev_mouse_y_ = cy;
#if REX_PLATFORM_WIN32
  HWND hwnd = static_cast<HWND>(attached_window_->GetNativeWindowHandle());
  if (hwnd) {
    POINT pt = {static_cast<LONG>(cx), static_cast<LONG>(cy)};
    ClientToScreen(hwnd, &pt);
    SetCursorPos(pt.x, pt.y);
  }
#endif
}

void MnkInputDriver::UpdateMouseCapture() {
  if (!attached_window_)
    return;

  bool should_capture = REXCVAR_GET(mnk_mouse_capture) && IsEnabled() && has_focus_ && is_active();

  if (should_capture && !mouse_captured_) {
    mouse_captured_ = true;
    precapture_cursor_visibility_ = attached_window_->GetCursorVisibility();
    attached_window_->SetCursorVisibility(rex::ui::Window::CursorVisibility::kHidden);
    attached_window_->CaptureMouse();
    // Reset deltas to avoid a spike on capture start
    mouse_dx_ = 0;
    mouse_dy_ = 0;
  } else if (!should_capture && mouse_captured_) {
    mouse_captured_ = false;
    attached_window_->SetCursorVisibility(precapture_cursor_visibility_);
    attached_window_->ReleaseMouse();
  }

  // Re-center cursor each frame while captured to prevent edge clamping
  if (mouse_captured_) {
    CenterCursor();
  }
}

void MnkInputDriver::SetKeyState(uint16_t vk, bool down) {
  if (vk < 256) {
    key_down_[vk] = down;
  }
}

void MnkInputDriver::OnKeyDown(rex::ui::KeyEvent& e) {
  if (!IsEnabled() || !has_focus_)
    return;
  // A key typed while the app has the keyboard is the app's: not queued for the
  // title, which may not ask for keystrokes until long after (a held title).
  const bool claimed = keyboard_claimed();
  std::lock_guard lock(state_mutex_);
  uint16_t vk = static_cast<uint16_t>(e.virtual_key());
  bool was_down = (vk < 256) && key_down_[vk];
  SetKeyState(vk, true);
  // Feed XInputGetKeystroke (the menu input path) once per physical press,
  // not on OS auto-repeat, so keyboard can drive Xbox-360-style menus.
  if (!was_down && !claimed)
    EnqueueKeystrokesForKey(vk, true);
}

void MnkInputDriver::OnKeyUp(rex::ui::KeyEvent& e) {
  if (!IsEnabled())
    return;
  const bool claimed = keyboard_claimed();
  std::lock_guard lock(state_mutex_);
  uint16_t vk = static_cast<uint16_t>(e.virtual_key());
  SetKeyState(vk, false);
  if (!claimed)
    EnqueueKeystrokesForKey(vk, false);
}

void MnkInputDriver::OnMouseDown(rex::ui::MouseEvent& e) {
  if (!IsEnabled() || !has_focus_)
    return;
  std::lock_guard lock(state_mutex_);
  switch (e.button()) {
    case rex::ui::MouseEvent::Button::kLeft:
      SetKeyState(static_cast<uint16_t>(VirtualKey::kLButton), true);
      break;
    case rex::ui::MouseEvent::Button::kRight:
      SetKeyState(static_cast<uint16_t>(VirtualKey::kRButton), true);
      break;
    case rex::ui::MouseEvent::Button::kMiddle:
      SetKeyState(static_cast<uint16_t>(VirtualKey::kMButton), true);
      break;
    default:
      break;
  }
}

void MnkInputDriver::OnMouseUp(rex::ui::MouseEvent& e) {
  if (!IsEnabled())
    return;
  std::lock_guard lock(state_mutex_);
  switch (e.button()) {
    case rex::ui::MouseEvent::Button::kLeft:
      SetKeyState(static_cast<uint16_t>(VirtualKey::kLButton), false);
      break;
    case rex::ui::MouseEvent::Button::kRight:
      SetKeyState(static_cast<uint16_t>(VirtualKey::kRButton), false);
      break;
    case rex::ui::MouseEvent::Button::kMiddle:
      SetKeyState(static_cast<uint16_t>(VirtualKey::kMButton), false);
      break;
    default:
      break;
  }
}

void MnkInputDriver::OnMouseMove(rex::ui::MouseEvent& e) {
  if (!IsEnabled() || !has_focus_)
    return;
  std::lock_guard lock(state_mutex_);
  int32_t x = e.x();
  int32_t y = e.y();
  mouse_dx_ += x - prev_mouse_x_;
  mouse_dy_ += y - prev_mouse_y_;
  prev_mouse_x_ = x;
  prev_mouse_y_ = y;
}

void MnkInputDriver::OnLostFocus(rex::ui::UISetupEvent&) {
  std::lock_guard lock(state_mutex_);
  has_focus_ = false;
  std::memset(key_down_, 0, sizeof(key_down_));
  mouse_dx_ = 0;
  mouse_dy_ = 0;
  if (mouse_captured_ && attached_window_) {
    mouse_captured_ = false;
    attached_window_->SetCursorVisibility(precapture_cursor_visibility_);
    attached_window_->ReleaseMouse();
  }
}

void MnkInputDriver::OnGotFocus(rex::ui::UISetupEvent&) {
  std::lock_guard lock(state_mutex_);
  has_focus_ = true;
}

}  // namespace rex::input::mnk
