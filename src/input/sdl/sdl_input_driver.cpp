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
#include <chrono>
#include <filesystem>
#include <memory>

#include <rex/assert.h>
#include <rex/chrono/clock.h>
#include <rex/cvar.h>
#include <rex/input/flags.h>
#include <rex/input/pad_script.h>
#include <rex/input/sdl/sdl_fake_joysticks.h>
#include <rex/input/sdl/sdl_input_driver.h>
#include <rex/logging.h>
#include <rex/ui/virtual_key.h>

REXCVAR_DEFINE_STRING(hid_mappings_file, "gamecontrollerdb.txt", "Input",
                      "Path to SDL gamecontroller mappings file");

namespace rex::input::sdl {

#if REX_PLATFORM_MAC
namespace {

bool CanServiceInputRequest(bool sdl_events_initialized, bool sdl_gamepad_initialized) {
  // On macOS, the window close path tears SDL down on the UI thread before all
  // guest threads have necessarily stopped polling XInput. Treat that as a
  // disconnected controller instead of aborting during shutdown.
  return sdl_events_initialized && sdl_gamepad_initialized;
}

}  // namespace
#endif  // REX_PLATFORM_MAC

SDLInputDriver::SDLInputDriver(rex::ui::Window* window, size_t window_z_order)
    : InputDriver(window, window_z_order),
      sdl_events_initialized_(false),
      SDL_Gamepad_initialized_(false),
      sdl_events_unflushed_(0),
      sdl_pumpevents_queued_(false),
      controllers_(),
      controllers_mutex_(),
      keystroke_states_() {}

SDLInputDriver::~SDLInputDriver() {
  // Only if there is a thread: a title thread that was ended while it held the
  // lock must not stop a wheel-less player's teardown.
  if (wheel_watch_thread_.joinable()) {
    StopWheelWatch();
  }
}

X_STATUS SDLInputDriver::Setup() {
  if (!TestSDLVersion()) {
    return X_STATUS_UNSUCCESSFUL;
  }

  return X_STATUS_SUCCESS;
}

void SDLInputDriver::OnWindowAvailable(rex::ui::Window* window) {
  if (window && !attached_window_) {
    attached_window_ = window;
    window->AddListener(this);
    window->app_context().CallInUIThreadSynchronous([this]() {
      // Initialize SDL events subsystem
      if (!SDL_InitSubSystem(SDL_INIT_EVENTS)) {
        REXLOG_ERROR("SDL: Failed to init events subsystem: {}", SDL_GetError());
        return;
      }
      sdl_events_initialized_ = true;
      pending_events_.reserve(64);

      // With an event watch we will always get notified, even if the event queue
      // is full, which can happen if another subsystem does not clear its events.
      SDL_AddEventWatch(
          [](void* userdata, SDL_Event* event) -> bool {
            if (!userdata || !event) {
              assert_always();
              return false;
            }

            const auto type = event->type;
            if (type < SDL_EVENT_JOYSTICK_AXIS_MOTION || type >= SDL_EVENT_FINGER_DOWN) {
              return false;
            }

            // If another part of rex uses another SDL subsystem that generates
            // events, this may seem like a bad idea. They will however not
            // subscribe to controller events so we get away with that.
            const auto driver = static_cast<SDLInputDriver*>(userdata);
            driver->HandleEvent(*event);

            return false;
          },
          this);

      // Initialize game controller subsystem
      if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) {
        REXLOG_ERROR("SDL: Failed to init gamecontroller subsystem: {}", SDL_GetError());
        return;
      }
      SDL_Gamepad_initialized_ = true;

      // A test run's joysticks that are not there (REX_FAKE_JOYSTICKS).
      AttachFakeJoysticks();

      // Load custom controller mappings if available
      if (!REXCVAR_GET(hid_mappings_file).empty()) {
        std::filesystem::path mappings_path(REXCVAR_GET(hid_mappings_file));
        if (!std::filesystem::exists(mappings_path)) {
          REXLOG_WARN("SDL GameControllerDB: file '{}' does not exist.",
                      REXCVAR_GET(hid_mappings_file));
        } else {
          auto mappings_result =
              SDL_AddGamepadMappingsFromFile(REXCVAR_GET(hid_mappings_file).c_str());
          if (mappings_result < 0) {
            REXLOG_ERROR("SDL GameControllerDB: error loading file '{}': {}.",
                         REXCVAR_GET(hid_mappings_file), mappings_result);
          } else {
            REXLOG_INFO("SDL GameControllerDB: loaded {} mappings.", mappings_result);
          }
        }
      }
      REXLOG_INFO("SDL input driver initialized successfully");
    });
  }
}

void SDLInputDriver::OnClosing(rex::ui::UIEvent&) {
  if (attached_window_) {
    attached_window_->RemoveListener(this);
    if (sdl_pumpevents_queued_) {
      attached_window_->app_context().CallInUIThreadSynchronous(
          [this]() { attached_window_->app_context().ExecutePendingFunctionsFromUIThread(); });
    }
    for (size_t i = 0; i < controllers_.size(); i++) {
      if (controllers_.at(i).sdl) {
        SDL_CloseGamepad(controllers_.at(i).sdl);
        controllers_.at(i) = {};
      }
    }
    StopWheelWatch();
    {
      std::lock_guard<std::mutex> guard(controllers_mutex_);
      wheel_.Shutdown();  // stops any force still playing
    }
    if (SDL_Gamepad_initialized_) {
      DetachFakeJoysticks();
      SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
      SDL_Gamepad_initialized_ = false;
    }
    if (sdl_events_initialized_) {
      SDL_QuitSubSystem(SDL_INIT_EVENTS);
      sdl_events_initialized_ = false;
    }
    attached_window_ = nullptr;
  }
}

void SDLInputDriver::OnLostFocus(rex::ui::UISetupEvent&) {}

void SDLInputDriver::OnGotFocus(rex::ui::UISetupEvent&) {}

X_RESULT SDLInputDriver::GetCapabilities(uint32_t user_index, uint32_t flags,
                                         X_INPUT_CAPABILITIES* out_caps) {
#if REX_PLATFORM_MAC
  if (!CanServiceInputRequest(sdl_events_initialized_, SDL_Gamepad_initialized_)) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
#else
  assert(sdl_events_initialized_ && SDL_Gamepad_initialized_);
#endif
  if (user_index >= HID_SDL_USER_COUNT || !out_caps) {
    return X_ERROR_BAD_ARGUMENTS;
  }

  QueueControllerUpdate();

  auto guard = DrainAndLock();

  auto controller = GetControllerState(user_index);
  if (!controller) {
    if (!HasExtraButtons(user_index)) {
      return X_ERROR_DEVICE_NOT_CONNECTED;
    }
    // Player 1 holds a steering wheel and no gamepad: the wheel is the "pad".
    // (The input system turns the SubType into a wheel's for every driver.)
    // A test run's scripted pad is a plain gamepad.
    std::memset(out_caps, 0, sizeof(*out_caps));
    out_caps->type = 0x01;                                   // XINPUT_DEVTYPE_GAMEPAD
    out_caps->sub_type = wheel_.has_device() ? 0x02 : 0x01;  // XINPUT_DEVSUBTYPE_WHEEL / _GAMEPAD
    out_caps->gamepad.buttons = 0xF3FF;
    out_caps->gamepad.left_trigger = 0xFF;
    out_caps->gamepad.right_trigger = 0xFF;
    out_caps->gamepad.thumb_lx = static_cast<int16_t>(0xFFFFu);
    return X_ERROR_SUCCESS;
  }

  // Unfortunately drivers can't present all information immediately (e.g.
  // battery information) so this needs to be refreshed every time.
  UpdateXCapabilities(*controller);

  std::memcpy(out_caps, &controller->caps, sizeof(*out_caps));

  return X_ERROR_SUCCESS;
}

X_RESULT SDLInputDriver::GetWheelState(uint32_t user_index, WheelState* out_state) {
  if (user_index != kWheelUserIndex) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  // Before the window exists (and after it closed) there is no SDL to ask.
  if (!sdl_events_initialized_ || !SDL_Gamepad_initialized_ || !attached_window_) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  QueueControllerUpdate();
  auto guard = DrainAndLock();
  return wheel_.GetState(out_state) ? X_ERROR_SUCCESS : X_ERROR_DEVICE_NOT_CONNECTED;
}

// Force feedback for the wheel. Each answers "not connected" when there is no
// wheel with force feedback, so the caller can tell the title "not supported".
bool SDLInputDriver::WheelReachable(uint32_t user_index) const {
  return user_index == kWheelUserIndex && sdl_events_initialized_ && SDL_Gamepad_initialized_ &&
         attached_window_;
}

X_RESULT SDLInputDriver::WheelFFReset(uint32_t user_index) {
  if (!WheelReachable(user_index)) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  auto guard = DrainAndLock();
  return wheel_.FFReset() ? X_ERROR_SUCCESS : X_ERROR_DEVICE_NOT_CONNECTED;
}

X_RESULT SDLInputDriver::WheelFFSetEffects(uint32_t user_index, const FFEffect* effects,
                                           size_t count) {
  if (!WheelReachable(user_index)) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  auto guard = DrainAndLock();
  return wheel_.FFSetEffects(effects, count) ? X_ERROR_SUCCESS : X_ERROR_DEVICE_NOT_CONNECTED;
}

X_RESULT SDLInputDriver::WheelFFOperate(uint32_t user_index, const FFOperation* operations,
                                        size_t count) {
  if (!WheelReachable(user_index)) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  auto guard = DrainAndLock();
  return wheel_.FFOperate(operations, count) ? X_ERROR_SUCCESS : X_ERROR_DEVICE_NOT_CONNECTED;
}

void SDLInputDriver::WheelFFHold(uint32_t user_index, bool held) {
  if (!WheelReachable(user_index)) {
    return;
  }
  auto guard = DrainAndLock();
  wheel_.FFHold(held);
}

X_RESULT SDLInputDriver::WheelFFUpdateEffect(uint32_t user_index, const FFEffect& effect) {
  if (!WheelReachable(user_index)) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  auto guard = DrainAndLock();
  if (!wheel_.FFUpdateEffect(effect)) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  if (!wheel_watch_active_ && !wheel_watch_quit_) {
    wheel_watch_active_ = true;
    if (wheel_watch_thread_.joinable()) {
      wheel_watch_wake_.notify_one();
    } else {
      wheel_watch_thread_ = std::thread([this]() { WheelWatchThread(); });
    }
  }
  return X_ERROR_SUCCESS;
}

void SDLInputDriver::WheelWatchThread() {
  std::unique_lock<std::mutex> guard(controllers_mutex_);
  while (!wheel_watch_quit_) {
    if (!wheel_watch_active_) {
      wheel_watch_wake_.wait(guard);
      continue;
    }
    wheel_watch_wake_.wait_for(guard, std::chrono::milliseconds(25));
    if (!wheel_watch_quit_) {
      wheel_watch_active_ = wheel_.FFWatch();
    }
  }
}

void SDLInputDriver::StopWheelWatch() {
  {
    std::lock_guard<std::mutex> guard(controllers_mutex_);
    wheel_watch_quit_ = true;
  }
  wheel_watch_wake_.notify_all();
  if (wheel_watch_thread_.joinable()) {
    wheel_watch_thread_.join();
  }
}

X_RESULT SDLInputDriver::WheelFFDeviceControl(uint32_t user_index, uint32_t command) {
  if (!WheelReachable(user_index)) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  auto guard = DrainAndLock();
  return wheel_.FFDeviceControl(command) ? X_ERROR_SUCCESS : X_ERROR_DEVICE_NOT_CONNECTED;
}

X_RESULT SDLInputDriver::WheelFFSetRumble(uint32_t user_index, uint16_t left, uint16_t right) {
  if (!WheelReachable(user_index)) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  auto guard = DrainAndLock();
  return wheel_.FFSetRumble(left, right) ? X_ERROR_SUCCESS : X_ERROR_DEVICE_NOT_CONNECTED;
}

void SDLInputDriver::StopForcesForExit() {
  if (!WheelReachable(kWheelUserIndex)) {
    return;
  }
  // From here on the title starts no pad's rumble again (SetState).
  exiting_.store(true, std::memory_order_release);
  if (std::unique_lock<std::mutex> guard(controllers_mutex_, std::try_to_lock);
      guard.owns_lock() && !wheel_.has_device() &&
      std::none_of(controllers_.begin(), controllers_.end(),
                   [](const ControllerState& controller) { return controller.sdl != nullptr; })) {
    return;
  }
  // On a thread of its own, and not waited for without end: a title thread may
  // have been ended while it held the lock, and a driver may take its time.
  struct Done {
    std::mutex mutex;
    std::condition_variable wake;
    bool done = false;
  };
  const auto done = std::make_shared<Done>();
  std::thread([this, done]() {
    PadRumble::Clock::duration stop_time{};
    for (int i = 0; i < 40; ++i) {
      if (std::unique_lock<std::mutex> guard(controllers_mutex_, std::try_to_lock);
          guard.owns_lock()) {
        wheel_.FFClose();
        // The title's rumble has no end of its own, and a pad may go on with it when
        // the process is gone. SDL sends nothing to a pad that is still.
        for (ControllerState& controller : controllers_) {
          if (controller.sdl) {
            const bool taken = SDL_RumbleGamepad(controller.sdl, 0, 0, 0);
            const auto now = PadRumble::Clock::now();
            if (taken) {
              controller.rumble.Sent(false, now);
            }
            stop_time = std::max(stop_time, controller.rumble.StopTime(now));
          }
        }
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    // Without the lock, and within the half second below like all of this.
    WaitForRumbleStop(stop_time, SDL_UpdateGamepads);
    std::lock_guard<std::mutex> lock(done->mutex);
    done->done = true;
    done->wake.notify_all();
  }).detach();
  std::unique_lock<std::mutex> lock(done->mutex);
  if (!done->wake.wait_for(lock, std::chrono::milliseconds(500), [&] { return done->done; })) {
    REXLOG_WARN("input: rumble and force feedback could not be stopped in time before the exit");
  }
}

X_RESULT SDLInputDriver::WheelFFSetGain(uint32_t user_index, uint32_t gain) {
  if (!WheelReachable(user_index)) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  auto guard = DrainAndLock();
  return wheel_.FFSetGain(gain) ? X_ERROR_SUCCESS : X_ERROR_DEVICE_NOT_CONNECTED;
}

// A settings screen setting the wheel up. Called from the UI's render thread;
// the wheel is only touched under the controllers lock, as everywhere else.
bool SDLInputDriver::GetWheelSetupInfo(uint32_t user_index, WheelSetupInfo* out) {
  if (!WheelReachable(user_index)) {
    return false;
  }
  QueueControllerUpdate();
  auto guard = DrainAndLock();
  return wheel_.GetSetupInfo(out);
}

bool SDLInputDriver::WheelCaptureStart(uint32_t user_index, WheelCaptureKind kind) {
  if (!WheelReachable(user_index)) {
    return false;
  }
  QueueControllerUpdate();
  auto guard = DrainAndLock();
  return wheel_.CaptureStart(kind);
}

bool SDLInputDriver::WheelCapturePoll(uint32_t user_index, WheelCaptureResult* out) {
  if (!WheelReachable(user_index)) {
    return false;
  }
  QueueControllerUpdate();
  auto guard = DrainAndLock();
  return wheel_.CapturePoll(out);
}

void SDLInputDriver::WheelCaptureCancel(uint32_t user_index) {
  if (!WheelReachable(user_index)) {
    return;
  }
  auto guard = DrainAndLock();
  wheel_.CaptureCancel();
}

// Force-feedback tests from a settings screen: the render thread, under the
// same lock as the title's force-feedback calls.
bool SDLInputDriver::GetWheelFFTestInfo(uint32_t user_index, WheelFFTestInfo* out) {
  if (!WheelReachable(user_index)) {
    return false;
  }
  auto guard = DrainAndLock();
  return wheel_.GetFFTestInfo(out);
}

bool SDLInputDriver::WheelFFTest(uint32_t user_index, WheelFFTestKind kind) {
  if (!WheelReachable(user_index)) {
    return false;
  }
  auto guard = DrainAndLock();
  return wheel_.FFTest(kind);
}

X_RESULT SDLInputDriver::GetState(uint32_t user_index, X_INPUT_STATE* out_state) {
#if REX_PLATFORM_MAC
  if (!CanServiceInputRequest(sdl_events_initialized_, SDL_Gamepad_initialized_)) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
#else
  assert(sdl_events_initialized_ && SDL_Gamepad_initialized_);
#endif
  if (user_index >= HID_SDL_USER_COUNT) {
    return X_ERROR_BAD_ARGUMENTS;
  }

  auto is_active = this->is_active();

  if (is_active) {
    QueueControllerUpdate();
  }

  auto guard = DrainAndLock();

  auto controller = GetControllerState(user_index);
  // REX_PAD_SENSOR_PROBE=1 (see OnControllerDeviceAddedLocked): forty readings
  // of the pad's motion sensors, one every 120 calls.
  if (controller && controller->sdl) {
    static const bool probe = [] {
      const char* p = std::getenv("REX_PAD_SENSOR_PROBE");
      return p != nullptr && p[0] == '1';
    }();
    static uint32_t calls = 0;
    static uint32_t said = 0;
    if (probe && said < 40 && (++calls % 120) == 0) {
      float g[3] = {}, a[3] = {};
      const bool got_g = SDL_GetGamepadSensorData(controller->sdl, SDL_SENSOR_GYRO, g, 3);
      const bool got_a = SDL_GetGamepadSensorData(controller->sdl, SDL_SENSOR_ACCEL, a, 3);
      ++said;
      REXLOG_WARN(
          "pad sensor probe: player {} gyro {} ({:+.3f} {:+.3f} {:+.3f}) accelerometer {} "
          "({:+.2f} {:+.2f} {:+.2f})",
          user_index + 1, got_g ? "read" : "no data", g[0], g[1], g[2], got_a ? "read" : "no data",
          a[0], a[1], a[2]);
    }
  }
  // A steering wheel's buttons (and its d-pad) are player 1's, beside whatever
  // gamepad that player also holds. Its axes are not: a title reads those
  // through GetWheelState. A test run's scripted buttons are player 1's too.
  if (!controller && !HasExtraButtons(user_index)) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  const uint16_t buttons = TitleButtonsLocked(user_index, controller, is_active);
  // The scripted pad's left stick, pushed all the way or not at all.
  PadScriptState script = {};
  if (is_active && user_index == kWheelUserIndex && PadScriptOn()) {
    script = ReadPadScript();
  }
  const uint32_t reported =
      buttons | (script.thumb_lx < 0 ? 0x10000u : 0u) | (script.thumb_lx > 0 ? 0x20000u : 0u) |
      (script.thumb_ly < 0 ? 0x40000u : 0u) | (script.thumb_ly > 0 ? 0x80000u : 0u);
  const bool buttons_changed = reported != buttons_reported_[user_index];
  buttons_reported_[user_index] = reported;
  if (!controller) {
    if (buttons_changed) {
      ++wheel_packet_number_;
    }
    if (out_state) {
      std::memset(out_state, 0, sizeof(*out_state));
      out_state->packet_number = wheel_packet_number_;
      out_state->gamepad.buttons = buttons;
      out_state->gamepad.thumb_lx = script.thumb_lx;
      out_state->gamepad.thumb_ly = script.thumb_ly;
    }
    return X_ERROR_SUCCESS;
  }

  // Make sure packet_number is only incremented by 1, even if there have been
  // multiple updates between GetState calls. Also track `is_active` to
  // increment the packet number if it changed.
  if ((is_active != controller->is_active) || (is_active && controller->state_changed) ||
      buttons_changed) {
    controller->state.packet_number++;
    controller->is_active = is_active;
    controller->state_changed = false;
  }
  std::memcpy(out_state, &controller->state, sizeof(*out_state));
  if (!is_active) {
    // Simulate an "untouched" controller. When we become active again the
    // sticks and triggers aren't lost and will be visible again; a button that
    // is still held then stays hidden until it is let go (TitleButtonsLocked).
    std::memset(&out_state->gamepad, 0, sizeof(out_state->gamepad));
  }
  out_state->gamepad.buttons = buttons;
  if (script.thumb_lx != 0) {
    out_state->gamepad.thumb_lx = script.thumb_lx;
  }
  if (script.thumb_ly != 0) {
    out_state->gamepad.thumb_ly = script.thumb_ly;
  }
  return X_ERROR_SUCCESS;
}

X_RESULT SDLInputDriver::GetRawState(uint32_t user_index, X_INPUT_STATE* out_state) {
  if (!sdl_events_initialized_ || !SDL_Gamepad_initialized_ || !attached_window_) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  if (user_index >= HID_SDL_USER_COUNT) {
    return X_ERROR_BAD_ARGUMENTS;
  }
  QueueControllerUpdate();
  auto guard = DrainAndLock();
  auto controller = GetControllerState(user_index);
  const bool extra = HasExtraButtons(user_index);
  if (!controller && !extra) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  if (out_state) {
    if (controller) {
      std::memcpy(out_state, &controller->state, sizeof(*out_state));
    } else {
      std::memset(out_state, 0, sizeof(*out_state));
      out_state->packet_number = wheel_packet_number_;
    }
    if (extra) {
      uint16_t buttons = static_cast<uint16_t>(out_state->gamepad.buttons);
      if (wheel_.has_device()) {
        buttons |= wheel_.Buttons();
      }
      const PadScriptState script = ReadPadScript();
      buttons |= script.buttons;
      out_state->gamepad.buttons = buttons;
      if (script.thumb_lx != 0) {
        out_state->gamepad.thumb_lx = script.thumb_lx;
      }
      if (script.thumb_ly != 0) {
        out_state->gamepad.thumb_ly = script.thumb_ly;
      }
    }
  }
  return X_ERROR_SUCCESS;
}

bool SDLInputDriver::HasExtraButtons(uint32_t user_index) const {
  return user_index == kWheelUserIndex && (wheel_.has_device() || PadScriptOn());
}

uint16_t SDLInputDriver::TitleButtonsLocked(uint32_t user_index, const ControllerState* controller,
                                            bool is_active) {
  uint16_t buttons = 0;
  if (controller) {
    buttons |= static_cast<uint16_t>(controller->state.gamepad.buttons);
  }
  if (HasExtraButtons(user_index)) {
    if (wheel_.has_device()) {
      buttons |= wheel_.Buttons();
    }
    buttons |= PadScriptButtons();
  }
  const bool claimed = gamepads_claimed();
  uint16_t& held = held_at_resume_[user_index];
  if (!claimed && was_claimed_[user_index]) {
    held = buttons;
  }
  was_claimed_[user_index] = claimed;
  held &= buttons;
  return is_active ? static_cast<uint16_t>(buttons & ~held) : uint16_t(0);
}

X_RESULT SDLInputDriver::SetState(uint32_t user_index, X_INPUT_VIBRATION* vibration) {
#if REX_PLATFORM_MAC
  if (!CanServiceInputRequest(sdl_events_initialized_, SDL_Gamepad_initialized_)) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
#else
  assert(sdl_events_initialized_ && SDL_Gamepad_initialized_);
#endif
  if (user_index >= HID_SDL_USER_COUNT) {
    return X_ERROR_BAD_ARGUMENTS;
  }

  QueueControllerUpdate();

  auto guard = DrainAndLock();

  auto controller = GetControllerState(user_index);
  if (!controller) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }

  if (exiting_.load(std::memory_order_acquire)) {
    return X_ERROR_SUCCESS;  // StopForcesForExit has stopped it
  }

#if SDL_VERSION_ATLEAST(2, 0, 9)
  if (SDL_RumbleGamepad(controller->sdl, vibration->left_motor_speed, vibration->right_motor_speed,
                        0)) {
    controller->rumble.Sent(vibration->left_motor_speed != 0 || vibration->right_motor_speed != 0,
                            PadRumble::Clock::now());
  }
#endif
  // Also when SDL refused: a pad that cannot rumble is connected all the same, and this
  // driver says no only for a player without a pad.
  return X_ERROR_SUCCESS;
}

X_RESULT SDLInputDriver::GetKeystroke(uint32_t users, uint32_t flags,
                                      X_INPUT_KEYSTROKE* out_keystroke) {
  // TODO(JoelLinn): Figure out the flags
  // https://github.com/evilC/UCR/blob/0489929e2a8e39caa3484c67f3993d3fba39e46f/Libraries/XInput.ahk#L85-L98
#if REX_PLATFORM_MAC
  if (!CanServiceInputRequest(sdl_events_initialized_, SDL_Gamepad_initialized_)) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
#else
  assert(sdl_events_initialized_ && SDL_Gamepad_initialized_);
#endif
  bool user_any = users == 0xFF;
  if (users >= HID_SDL_USER_COUNT && !user_any) {
    return X_ERROR_BAD_ARGUMENTS;
  }
  if (!out_keystroke) {
    return X_ERROR_BAD_ARGUMENTS;
  }

  // The order of this list is also the order in which events are send if
  // multiple buttons change at once.
  static_assert(sizeof(X_INPUT_GAMEPAD::buttons) == 2);
  static constexpr std::array<rex::ui::VirtualKey, 34> kVkLookup = {
      // 00 - True buttons from xinput button field
      rex::ui::VirtualKey::kXInputPadDpadUp,
      rex::ui::VirtualKey::kXInputPadDpadDown,
      rex::ui::VirtualKey::kXInputPadDpadLeft,
      rex::ui::VirtualKey::kXInputPadDpadRight,
      rex::ui::VirtualKey::kXInputPadStart,
      rex::ui::VirtualKey::kXInputPadBack,
      rex::ui::VirtualKey::kXInputPadLThumbPress,
      rex::ui::VirtualKey::kXInputPadRThumbPress,
      rex::ui::VirtualKey::kXInputPadLShoulder,
      rex::ui::VirtualKey::kXInputPadRShoulder,
      rex::ui::VirtualKey::kNone, /* Guide has no VK */
      rex::ui::VirtualKey::kNone, /* Unknown */
      rex::ui::VirtualKey::kXInputPadA,
      rex::ui::VirtualKey::kXInputPadB,
      rex::ui::VirtualKey::kXInputPadX,
      rex::ui::VirtualKey::kXInputPadY,
      // 16 - Fake buttons generated from analog inputs
      rex::ui::VirtualKey::kXInputPadLTrigger,
      rex::ui::VirtualKey::kXInputPadRTrigger,
      // 18
      rex::ui::VirtualKey::kXInputPadLThumbUp,
      rex::ui::VirtualKey::kXInputPadLThumbDown,
      rex::ui::VirtualKey::kXInputPadLThumbRight,
      rex::ui::VirtualKey::kXInputPadLThumbLeft,
      rex::ui::VirtualKey::kXInputPadLThumbUpLeft,
      rex::ui::VirtualKey::kXInputPadLThumbUpRight,
      rex::ui::VirtualKey::kXInputPadLThumbDownRight,
      rex::ui::VirtualKey::kXInputPadLThumbDownLeft,
      // 26
      rex::ui::VirtualKey::kXInputPadRThumbUp,
      rex::ui::VirtualKey::kXInputPadRThumbDown,
      rex::ui::VirtualKey::kXInputPadRThumbRight,
      rex::ui::VirtualKey::kXInputPadRThumbLeft,
      rex::ui::VirtualKey::kXInputPadRThumbUpLeft,
      rex::ui::VirtualKey::kXInputPadRThumbUpRight,
      rex::ui::VirtualKey::kXInputPadRThumbDownRight,
      rex::ui::VirtualKey::kXInputPadRThumbDownLeft,
  };

  auto is_active = this->is_active();

  if (is_active) {
    QueueControllerUpdate();
  }

  auto guard = DrainAndLock();

  for (uint32_t user_index = (user_any ? 0 : users);
       user_index < (user_any ? HID_SDL_USER_COUNT : users + 1); user_index++) {
    auto controller = GetControllerState(user_index);
    if (!controller) {
      if (user_any) {
        continue;
      } else {
        return X_ERROR_DEVICE_NOT_CONNECTED;
      }
    }

    // If input is not active (e.g. due to a dialog overlay), force buttons to
    // "unpressed". The algorithm will automatically send UP events when
    // `is_active()` goes low and DOWN events when it goes high again.
    // A button that was already held when the title got the pad back (the one
    // that closed a dialog) is no DOWN event either: see TitleButtonsLocked.
    TitleButtonsLocked(user_index, controller, is_active);
    const uint16_t pad_butts = static_cast<uint16_t>(controller->state.gamepad.buttons) &
                               static_cast<uint16_t>(~held_at_resume_[user_index]);
    const uint64_t curr_butts =
        is_active ? (pad_butts | AnalogToKeyfield(controller->state.gamepad)) : uint64_t(0);
    KeystrokeState& last = keystroke_states_.at(user_index);

    // Handle repeating
    auto guest_now = rex::chrono::Clock::QueryGuestUptimeMillis();
    static_assert(HID_SDL_REPEAT_DELAY >= HID_SDL_REPEAT_RATE);
    if (last.repeat_state == RepeatState::Waiting &&
        (last.repeat_time + HID_SDL_REPEAT_DELAY < guest_now)) {
      last.repeat_state = RepeatState::Repeating;
    }
    if (last.repeat_state == RepeatState::Repeating &&
        (last.repeat_time + HID_SDL_REPEAT_RATE < guest_now)) {
      last.repeat_time = guest_now;
      rex::ui::VirtualKey vk = kVkLookup.at(last.repeat_butt_idx);
      assert_true(vk != rex::ui::VirtualKey::kNone);
      out_keystroke->virtual_key = uint16_t(vk);
      out_keystroke->unicode = 0;
      out_keystroke->user_index = user_index;
      out_keystroke->hid_code = 0;
      out_keystroke->flags = X_INPUT_KEYSTROKE_KEYDOWN | X_INPUT_KEYSTROKE_REPEAT;
      return X_ERROR_SUCCESS;
    }

    auto butts_changed = curr_butts ^ last.buttons;
    if (!butts_changed) {
      continue;
    }

    // First try to clear buttons with up events. This is to match xinput
    // behaviour when transitioning thumb sticks, e.g. so that THUMB_UPLEFT is
    // up before THUMB_LEFT is down.
    for (auto [clear_pass, i] = std::tuple{true, 0}; i < 2; clear_pass = false, i++) {
      for (uint8_t i = 0; i < uint8_t(std::size(kVkLookup)); i++) {
        auto fbutton = uint64_t(1) << i;
        if (!(butts_changed & fbutton)) {
          continue;
        }
        rex::ui::VirtualKey vk = kVkLookup.at(i);
        if (vk == rex::ui::VirtualKey::kNone) {
          continue;
        }

        out_keystroke->virtual_key = uint16_t(vk);
        out_keystroke->unicode = 0;
        out_keystroke->user_index = user_index;
        out_keystroke->hid_code = 0;

        bool is_pressed = curr_butts & fbutton;
        if (clear_pass && !is_pressed) {
          // up
          out_keystroke->flags = X_INPUT_KEYSTROKE_KEYUP;
          last.buttons &= ~fbutton;
          last.repeat_state = RepeatState::Idle;
          return X_ERROR_SUCCESS;
        }
        if (!clear_pass && is_pressed) {
          // down
          out_keystroke->flags = X_INPUT_KEYSTROKE_KEYDOWN;
          last.buttons |= fbutton;
          last.repeat_state = RepeatState::Waiting;
          last.repeat_butt_idx = i;
          last.repeat_time = guest_now;
          return X_ERROR_SUCCESS;
        }
      }
    }
  }
  return X_ERROR_EMPTY;
}

void SDLInputDriver::HandleEvent(const SDL_Event& event) {
  // This callback will likely run on the thread that posts the event, which
  // may be a dedicated thread SDL has created for the joystick subsystem.

  // Event queue should never be (this) full
  assert(SDL_PeepEvents(nullptr, 0, SDL_PEEKEVENT, SDL_EVENT_FIRST, SDL_EVENT_LAST) < 0xFFFF);

  // The queue could grow up to 3.5MB since it is never polled.
  if (++sdl_events_unflushed_ > 64) {
    SDL_FlushEvents(SDL_EVENT_JOYSTICK_AXIS_MOTION, SDL_EVENT_FINGER_DOWN - 1);
    sdl_events_unflushed_ = 0;
  }

  // Buffer only - no controllers_mutex_ acquisition here.
  // This breaks the lock ordering inversion between controllers_mutex_ and
  // SDL's internal joystick lock that caused deadlocks.
  std::lock_guard<std::mutex> guard(event_queue_mutex_);
  pending_events_.push_back(event);
}

std::unique_lock<std::mutex> SDLInputDriver::DrainAndLock() {
  std::vector<SDL_Event> events;
  {
    std::lock_guard<std::mutex> guard(event_queue_mutex_);
    events.swap(pending_events_);
  }
  std::unique_lock<std::mutex> guard(controllers_mutex_);
  for (const auto& event : events) {
    ProcessEventLocked(event);
  }
  return guard;
}

void SDLInputDriver::ProcessEventLocked(const SDL_Event& event) {
  switch (event.type) {
    case SDL_EVENT_JOYSTICK_ADDED:
      // A steering wheel is taken here, as a joystick: many have no gamepad
      // mapping and never raise SDL_EVENT_GAMEPAD_ADDED.
      if (wheel_.OnJoystickAdded(event.jdevice.which)) {
        // If its gamepad event came first it sits in a gamepad slot: free it.
        if (auto idx = GetControllerIndexFromInstanceID(event.jdevice.which)) {
          SDL_CloseGamepad(controllers_.at(*idx).sdl);
          controllers_.at(*idx) = {};
          keystroke_states_.at(*idx) = {};
        }
      } else {
        // Perhaps pedals on a cable of their own that a setting names.
        wheel_.OnOtherJoystickAdded(event.jdevice.which);
      }
      break;
    case SDL_EVENT_JOYSTICK_REMOVED:
      // (What GetState last reported for the player is compared again at the
      // next read, so buttons that went with the wheel count as a change.)
      wheel_.OnJoystickRemoved(event.jdevice.which);
      break;
    case SDL_EVENT_GAMEPAD_ADDED:
      OnControllerDeviceAddedLocked(event);
      break;
    case SDL_EVENT_GAMEPAD_REMOVED:
      OnControllerDeviceRemovedLocked(event);
      break;
    case SDL_EVENT_GAMEPAD_AXIS_MOTION:
      OnControllerDeviceAxisMotionLocked(event);
      break;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP:
      OnControllerDeviceButtonChangedLocked(event);
      break;
    default:
      break;
  }
}

void SDLInputDriver::OnControllerDeviceAddedLocked(const SDL_Event& event) {
  // A steering wheel with a gamepad mapping is the wheel, not a gamepad in a
  // slot of its own (whichever of its two "added" events came first).
  if (wheel_.OnJoystickAdded(event.gdevice.which) || wheel_.Owns(event.gdevice.which)) {
    return;
  }
  // Open the controller.
  const auto controller = SDL_OpenGamepad(event.cdevice.which);
  if (!controller) {
    assert_always();
    return;
  }
  REXLOG_INFO(
      "SDL OnControllerDeviceAdded: \"{}\", "
      "JoystickType({}), "
      "GameControllerType({}), "
      "VendorID(0x{:04X}), "
      "ProductID(0x{:04X})",
      SDL_GetGamepadName(controller),
      static_cast<int>(SDL_GetJoystickType(SDL_GetGamepadJoystick(controller))),
      static_cast<int>(SDL_GetGamepadType(controller)), SDL_GetGamepadVendor(controller),
      SDL_GetGamepadProduct(controller));
  // Developer switch REX_PAD_SENSOR_PROBE=1: say whether this pad has motion
  // sensors as SDL sees it (a pad behind Steam Input may not), and switch them
  // on so that GetState can log a few readings. For deciding whether tilt
  // steering is possible on a given set-up; nothing reads the sensors otherwise.
  if (const char* probe = std::getenv("REX_PAD_SENSOR_PROBE");
      probe != nullptr && probe[0] == '1') {
    const bool gyro = SDL_GamepadHasSensor(controller, SDL_SENSOR_GYRO);
    const bool accel = SDL_GamepadHasSensor(controller, SDL_SENSOR_ACCEL);
    const bool gyro_on = gyro && SDL_SetGamepadSensorEnabled(controller, SDL_SENSOR_GYRO, true);
    const bool accel_on = accel && SDL_SetGamepadSensorEnabled(controller, SDL_SENSOR_ACCEL, true);
    REXLOG_WARN(
        "pad sensor probe: \"{}\" type {} {:04X}:{:04X} steam handle {:X} -- gyro {}{}, "
        "accelerometer {}{}",
        SDL_GetGamepadName(controller) ? SDL_GetGamepadName(controller) : "?",
        static_cast<int>(SDL_GetGamepadType(controller)), SDL_GetGamepadVendor(controller),
        SDL_GetGamepadProduct(controller),
        static_cast<uint64_t>(SDL_GetGamepadSteamHandle(controller)), gyro ? "yes" : "no",
        gyro ? (gyro_on ? " (switched on)" : " (would not switch on)") : "", accel ? "yes" : "no",
        accel ? (accel_on ? " (switched on)" : " (would not switch on)") : "");
  }
  int user_id = -1;
  // Check if the controller has a player index LED.
  user_id = SDL_GetGamepadPlayerIndex(controller);
  // Is that id already taken?
  if (user_id < 0 || user_id >= static_cast<int>(controllers_.size()) ||
      controllers_.at(user_id).sdl) {
    user_id = -1;
  }
  // No player index or already taken, just take the first free slot.
  if (user_id < 0) {
    for (size_t i = 0; i < controllers_.size(); i++) {
      if (!controllers_.at(i).sdl) {
        user_id = static_cast<int>(i);
#if SDL_VERSION_ATLEAST(2, 0, 12)
        SDL_SetGamepadPlayerIndex(controller, user_id);
#endif
        break;
      }
    }
  }
  if (user_id >= 0) {
    auto& state = controllers_.at(user_id);
    state = {controller, {}};
    // XInput seems to start with packet_number = 1 .
    state.state_changed = true;
    UpdateXCapabilities(state);

    REXLOG_INFO("SDL OnControllerDeviceAdded: Added at index {}.", user_id);
  } else {
    // No more controllers needed, close it.
    SDL_CloseGamepad(controller);
    REXLOG_WARN("SDL OnControllerDeviceAdded: Ignored. No free slots.");
  }
}

void SDLInputDriver::OnControllerDeviceRemovedLocked(const SDL_Event& event) {
  if (wheel_.Owns(event.gdevice.which)) {
    return;  // the wheel: its joystick "removed" event closes it
  }
  // Find the disconnected gamecontroller and close it.
  auto idx = GetControllerIndexFromInstanceID(event.cdevice.which);
  if (idx) {
    SDL_CloseGamepad(controllers_.at(*idx).sdl);
    controllers_.at(*idx) = {};
    keystroke_states_.at(*idx) = {};
    REXLOG_INFO("SDL OnControllerDeviceRemoved: Removed at player index {}.", *idx);
  } else {
    // Can happen in case all slots where full previously.
    REXLOG_WARN("SDL OnControllerDeviceRemoved: Ignored. Unused device.");
  }
}

void SDLInputDriver::OnControllerDeviceAxisMotionLocked(const SDL_Event& event) {
  auto idx = GetControllerIndexFromInstanceID(event.gaxis.which);
  if (!idx) {
    // Not in a slot: the steering wheel's own gamepad handle, which is polled.
    assert(wheel_.Owns(event.gaxis.which));
    return;
  }
  auto& pad = controllers_.at(*idx).state.gamepad;
  switch (event.gaxis.axis) {
    case SDL_GAMEPAD_AXIS_LEFTX:
      pad.thumb_lx = event.gaxis.value;
      break;
    case SDL_GAMEPAD_AXIS_LEFTY:
      pad.thumb_ly = ~event.gaxis.value;
      break;
    case SDL_GAMEPAD_AXIS_RIGHTX:
      pad.thumb_rx = event.gaxis.value;
      break;
    case SDL_GAMEPAD_AXIS_RIGHTY:
      pad.thumb_ry = ~event.gaxis.value;
      break;
    case SDL_GAMEPAD_AXIS_LEFT_TRIGGER:
      pad.left_trigger = static_cast<uint8_t>(event.gaxis.value >> 7);
      break;
    case SDL_GAMEPAD_AXIS_RIGHT_TRIGGER:
      pad.right_trigger = static_cast<uint8_t>(event.gaxis.value >> 7);
      break;
    default:
      assert_always();
      break;
  }
  controllers_.at(*idx).state_changed = true;
}

void SDLInputDriver::OnControllerDeviceButtonChangedLocked(const SDL_Event& event) {
  // Define a lookup table to map between SDL and XInput button codes.
  // These need to be in the order of the SDL_GamepadButton enum.
  static constexpr std::array<std::underlying_type<X_INPUT_GAMEPAD_BUTTON>::type, 21>
      xbutton_lookup = {
          // Standard buttons:
          X_INPUT_GAMEPAD_A,
          X_INPUT_GAMEPAD_B,
          X_INPUT_GAMEPAD_X,
          X_INPUT_GAMEPAD_Y,
          X_INPUT_GAMEPAD_BACK,
          X_INPUT_GAMEPAD_GUIDE,
          X_INPUT_GAMEPAD_START,
          X_INPUT_GAMEPAD_LEFT_THUMB,
          X_INPUT_GAMEPAD_RIGHT_THUMB,
          X_INPUT_GAMEPAD_LEFT_SHOULDER,
          X_INPUT_GAMEPAD_RIGHT_SHOULDER,
          X_INPUT_GAMEPAD_DPAD_UP,
          X_INPUT_GAMEPAD_DPAD_DOWN,
          X_INPUT_GAMEPAD_DPAD_LEFT,
          X_INPUT_GAMEPAD_DPAD_RIGHT,
          // There are additional buttons only available on some controllers.
          // For now just assign sensible defaults
          // Misc:
          X_INPUT_GAMEPAD_GUIDE,
          // Xbox Elite paddles:
          X_INPUT_GAMEPAD_Y,
          X_INPUT_GAMEPAD_B,
          X_INPUT_GAMEPAD_X,
          X_INPUT_GAMEPAD_A,
          // PS touchpad button
          X_INPUT_GAMEPAD_GUIDE,
      };
  static_assert(SDL_GAMEPAD_BUTTON_SOUTH == 0);
  static_assert(SDL_GAMEPAD_BUTTON_DPAD_RIGHT == 14);

  auto idx = GetControllerIndexFromInstanceID(event.gdevice.which);
  if (!idx) {
    // Not in a slot: the steering wheel's own gamepad handle, which is polled.
    assert(wheel_.Owns(event.gdevice.which));
    return;
  }
  auto& controller = controllers_.at(*idx);

  uint16_t xbuttons = controller.state.gamepad.buttons;
  // Lookup the XInput button code.
  if (event.gbutton.button >= xbutton_lookup.size()) {
    // A newer SDL Version may have added new buttons.
    REXLOG_INFO("SDL HID: Unknown button was pressed: {}.", event.gbutton.button);
    return;
  }
  auto xbutton = xbutton_lookup.at(event.gbutton.button);
  // Pressed or released?
  if (event.gbutton.down) {
    if (xbutton == X_INPUT_GAMEPAD_GUIDE && !REXCVAR_GET(guide_button)) {
      return;
    }
    xbuttons |= xbutton;
  } else {
    xbuttons &= ~xbutton;
  }
  controller.state.gamepad.buttons = xbuttons;
  controller.state_changed = true;
}

std::optional<size_t> SDLInputDriver::GetControllerIndexFromInstanceID(SDL_JoystickID instance_id) {
  // Loop through our controllers and try to match the given ID.
  for (size_t i = 0; i < controllers_.size(); i++) {
    auto controller = controllers_.at(i).sdl;
    if (!controller) {
      continue;
    }
    auto joystick = SDL_GetGamepadJoystick(controller);
    assert(joystick);
    auto joy_instance_id = SDL_GetJoystickID(joystick);
    assert(joy_instance_id >= 0);
    if (joy_instance_id == instance_id) {
      return i;
    }
  }
  return std::nullopt;
}

SDLInputDriver::ControllerState* SDLInputDriver::GetControllerState(uint32_t user_index) {
  if (user_index >= controllers_.size()) {
    return nullptr;
  }
  auto controller = &controllers_.at(user_index);
  if (!controller->sdl) {
    return nullptr;
  }
  return controller;
}

bool SDLInputDriver::TestSDLVersion() const {
  REXLOG_INFO("SDL: Using version {}.{}.{}", SDL_MAJOR_VERSION, SDL_MINOR_VERSION,
              SDL_MICRO_VERSION);
  return true;
}

void SDLInputDriver::UpdateXCapabilities(ControllerState& state) {
  assert(state.sdl);
  uint16_t cap_flags = 0x0;

  // The RAWINPUT driver combines and enhances input from different APIs. For
  // details, see `SDL_rawinputjoystick.c`. This correlation however has latency
  // which might confuse games calling `GetCapabilities()` (The power level is
  // only available after the controller has been "touched"). Generally that
  // should not be a problem, when in doubt disable the RAWINPUT driver via hint
  // (env var).

  if (SDL_GetJoystickConnectionState(SDL_GetGamepadJoystick(state.sdl)) ==
      SDL_JOYSTICK_CONNECTION_WIRELESS) {
    cap_flags |= X_INPUT_CAPS_WIRELESS;
  }

  // Check if all navigational buttons are present
  static constexpr std::array<SDL_GamepadButton, 6> nav_buttons = {
      SDL_GAMEPAD_BUTTON_START,     SDL_GAMEPAD_BUTTON_BACK,      SDL_GAMEPAD_BUTTON_DPAD_UP,
      SDL_GAMEPAD_BUTTON_DPAD_DOWN, SDL_GAMEPAD_BUTTON_DPAD_LEFT, SDL_GAMEPAD_BUTTON_DPAD_RIGHT,
  };
  for (auto it = nav_buttons.begin(); it < nav_buttons.end(); it++) {
    if (!SDL_GamepadHasButton(state.sdl, *it)) {
      cap_flags |= X_INPUT_CAPS_NO_NAVIGATION;
      break;
    }
  }

  auto& c = state.caps;
  c.type = 0x01;      // XINPUT_DEVTYPE_GAMEPAD
  c.sub_type = 0x01;  // XINPUT_DEVSUBTYPE_GAMEPAD
  c.flags = cap_flags;
  c.gamepad.buttons = 0xF3FF | (REXCVAR_GET(guide_button) ? X_INPUT_GAMEPAD_GUIDE : 0x0);
  c.gamepad.left_trigger = 0xFF;
  c.gamepad.right_trigger = 0xFF;
  c.gamepad.thumb_lx = static_cast<int16_t>(0xFFFFu);
  c.gamepad.thumb_ly = static_cast<int16_t>(0xFFFFu);
  c.gamepad.thumb_rx = static_cast<int16_t>(0xFFFFu);
  c.gamepad.thumb_ry = static_cast<int16_t>(0xFFFFu);
  c.vibration.left_motor_speed = 0xFFFFu;
  c.vibration.right_motor_speed = 0xFFFFu;
}

void SDLInputDriver::QueueControllerUpdate() {
  // Pump SDL events to ensure controller state is up to date.
  bool is_queued = false;
  sdl_pumpevents_queued_.compare_exchange_strong(is_queued, true);
  if (!is_queued) {
    attached_window_->app_context().CallInUIThread([this]() {
      SDL_PumpEvents();
      sdl_pumpevents_queued_ = false;
    });
  }
}

// Check if the analog inputs exceed their thresholds to become a button press
// and build the bitfield.
inline uint64_t SDLInputDriver::AnalogToKeyfield(const X_INPUT_GAMEPAD& gamepad) const {
  uint64_t f = 0;

  f |= static_cast<uint64_t>(gamepad.left_trigger > HID_SDL_TRIGG_THRES) << 16;
  f |= static_cast<uint64_t>(gamepad.right_trigger > HID_SDL_TRIGG_THRES) << 17;

  auto thumb_x = static_cast<int16_t>(gamepad.thumb_lx);
  auto thumb_y = static_cast<int16_t>(gamepad.thumb_ly);
  for (size_t i = 0; i <= 8; i = i + 8) {
    uint64_t u = thumb_y > HID_SDL_THUMB_THRES;
    uint64_t d = thumb_y < ~HID_SDL_THUMB_THRES;
    uint64_t r = thumb_x > HID_SDL_THUMB_THRES;
    uint64_t l = thumb_x < ~HID_SDL_THUMB_THRES;
    if (u && l) {
      u = l = 0;
      f |= uint64_t(1) << (22 + i);
    }
    if (u && r) {
      u = r = 0;
      f |= uint64_t(1) << (23 + i);
    }
    if (d && r) {
      d = r = 0;
      f |= uint64_t(1) << (24 + i);
    }
    if (d && l) {
      d = l = 0;
      f |= uint64_t(1) << (25 + i);
    }
    f |= u << (18 + i);
    f |= d << (19 + i);
    f |= r << (20 + i);
    f |= l << (21 + i);

    thumb_x = static_cast<int16_t>(gamepad.thumb_rx);
    thumb_y = static_cast<int16_t>(gamepad.thumb_ry);
  }
  return f;
}

}  // namespace rex::input::sdl
