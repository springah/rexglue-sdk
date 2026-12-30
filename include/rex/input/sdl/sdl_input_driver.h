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

#include <array>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

#include <rex/input/input_driver.h>
#include <rex/input/sdl/sdl_rumble_stop.h>
#include <rex/input/sdl/sdl_wheel.h>

#include <SDL3/SDL.h>

#define HID_SDL_USER_COUNT 4
#define HID_SDL_THUMB_THRES 0x4E00
#define HID_SDL_TRIGG_THRES 0x1F
#define HID_SDL_REPEAT_DELAY 400
#define HID_SDL_REPEAT_RATE 100

namespace rex::input::sdl {

class SDLInputDriver final : public InputDriver, public rex::ui::WindowListener {
 public:
  explicit SDLInputDriver(rex::ui::Window* window, size_t window_z_order);
  ~SDLInputDriver() override;

  X_STATUS Setup() override;

  X_RESULT GetCapabilities(uint32_t user_index, uint32_t flags,
                           X_INPUT_CAPABILITIES* out_caps) override;
  X_RESULT GetState(uint32_t user_index, X_INPUT_STATE* out_state) override;
  X_RESULT GetRawState(uint32_t user_index, X_INPUT_STATE* out_state) override;
  X_RESULT SetState(uint32_t user_index, X_INPUT_VIBRATION* vibration) override;
  X_RESULT GetKeystroke(uint32_t user_index, uint32_t flags,
                        X_INPUT_KEYSTROKE* out_keystroke) override;
  void OnWindowAvailable(rex::ui::Window* window) override;

  X_RESULT GetWheelState(uint32_t user_index, WheelState* out_state) override;
  X_RESULT WheelFFReset(uint32_t user_index) override;
  X_RESULT WheelFFSetEffects(uint32_t user_index, const FFEffect* effects, size_t count) override;
  X_RESULT WheelFFOperate(uint32_t user_index, const FFOperation* operations,
                          size_t count) override;
  X_RESULT WheelFFUpdateEffect(uint32_t user_index, const FFEffect& effect) override;
  X_RESULT WheelFFDeviceControl(uint32_t user_index, uint32_t command) override;
  X_RESULT WheelFFSetRumble(uint32_t user_index, uint16_t left, uint16_t right) override;
  X_RESULT WheelFFSetGain(uint32_t user_index, uint32_t gain) override;
  void WheelFFHold(uint32_t user_index, bool held) override;
  void StopForcesForExit() override;

  bool GetWheelSetupInfo(uint32_t user_index, WheelSetupInfo* out) override;
  bool WheelCaptureStart(uint32_t user_index, WheelCaptureKind kind) override;
  bool WheelCapturePoll(uint32_t user_index, WheelCaptureResult* out) override;
  void WheelCaptureCancel(uint32_t user_index) override;
  bool GetWheelFFTestInfo(uint32_t user_index, WheelFFTestInfo* out) override;
  bool WheelFFTest(uint32_t user_index, WheelFFTestKind kind) override;

 private:
  struct ControllerState {
    SDL_Gamepad* sdl;
    X_INPUT_CAPABILITIES caps;
    X_INPUT_STATE state;
    bool state_changed;
    bool is_active;
    PadRumble rumble;
  };

  enum class RepeatState {
    Idle,       // no buttons pressed or repeating has ended
    Waiting,    // a button is held and the delay is awaited
    Repeating,  // actively repeating at a rate
  };
  struct KeystrokeState {
    uint64_t buttons;
    RepeatState repeat_state;
    // the button number that was pressed last:
    uint8_t repeat_butt_idx;
    // the last time (ms) a down (and/or repeat) event for that button was send:
    uint32_t repeat_time;
  };

  // WindowListener
  void OnClosing(rex::ui::UIEvent& e) override;
  void OnLostFocus(rex::ui::UISetupEvent& e) override;
  void OnGotFocus(rex::ui::UISetupEvent& e) override;

  void HandleEvent(const SDL_Event& event);
  std::unique_lock<std::mutex> DrainAndLock();
  void ProcessEventLocked(const SDL_Event& event);
  void OnControllerDeviceAddedLocked(const SDL_Event& event);
  void OnControllerDeviceRemovedLocked(const SDL_Event& event);
  void OnControllerDeviceAxisMotionLocked(const SDL_Event& event);
  void OnControllerDeviceButtonChangedLocked(const SDL_Event& event);

  inline uint64_t AnalogToKeyfield(const X_INPUT_GAMEPAD& gamepad) const;
  std::optional<size_t> GetControllerIndexFromInstanceID(SDL_JoystickID instance_id);
  ControllerState* GetControllerState(uint32_t user_index);
  // `user_index` is the wheel's player and SDL is up (the window exists).
  bool WheelReachable(uint32_t user_index) const;
  bool TestSDLVersion() const;
  void UpdateXCapabilities(ControllerState& state);
  void QueueControllerUpdate();
  // Player `user_index` has buttons that are not a gamepad's: the steering
  // wheel's, or a test run's scripted pad (rex/input/pad_script.h).
  bool HasExtraButtons(uint32_t user_index) const;
  // The buttons the title sees for the user: the gamepad's, the wheel's and the
  // script's, none while the caller is not allowed to see the pad, and without
  // the ones that were already held when a dialog that had claimed the gamepads
  // gave them back (the press that closed it is not also a press in the title).
  // Only the claim does that: the active callback may answer differently on
  // different threads (a title thread and a dialog polling in turns), and a
  // latch on it would hide every button from both. Call with controllers_mutex_
  // held.
  uint16_t TitleButtonsLocked(uint32_t user_index, const ControllerState* controller,
                              bool is_active);

  rex::ui::Window* attached_window_ = nullptr;
  bool sdl_events_initialized_;
  bool SDL_Gamepad_initialized_;
  std::atomic<int> sdl_events_unflushed_;
  std::atomic<bool> sdl_pumpevents_queued_;
  std::array<ControllerState, HID_SDL_USER_COUNT> controllers_;
  std::atomic<bool> exiting_{false};  // set by StopForcesForExit
  std::mutex controllers_mutex_;
  std::mutex event_queue_mutex_;
  std::vector<SDL_Event> pending_events_;
  std::array<KeystrokeState, HID_SDL_USER_COUNT> keystroke_states_;

  // Watches a force the title updates (SDLWheel::FFWatch), so that it ends even
  // if the title's own threads hang. Started with the first such update; the
  // state below is guarded by controllers_mutex_.
  void WheelWatchThread();
  void StopWheelWatch();
  std::thread wheel_watch_thread_;
  std::condition_variable wheel_watch_wake_;
  bool wheel_watch_active_ = false;
  bool wheel_watch_quit_ = false;

  // A steering wheel, when there is one: player 1's, beside (not in) the
  // gamepad slots. Guarded by controllers_mutex_.
  SDLWheel wheel_;
  // The packet number of a player 1 who has a wheel (or a scripted pad) and no
  // gamepad.
  uint32_t wheel_packet_number_ = 1;

  // Per user, for TitleButtonsLocked: whether the gamepads were claimed at the
  // last read, the buttons still held from before they were given back, and the
  // buttons GetState last reported (with a scripted pad's stick directions in
  // the bits above them).
  std::array<bool, HID_SDL_USER_COUNT> was_claimed_ = {};
  std::array<uint16_t, HID_SDL_USER_COUNT> held_at_resume_ = {};
  std::array<uint32_t, HID_SDL_USER_COUNT> buttons_reported_ = {};
};

}  // namespace rex::input::sdl
