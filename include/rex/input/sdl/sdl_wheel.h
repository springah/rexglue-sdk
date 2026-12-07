/**
 * @file        input/sdl/sdl_wheel.h
 * @brief       A steering wheel found through SDL, for the SDL input driver
 *
 * One wheel, given to player 1 (rex::input::kWheelUserIndex). The SDL input
 * driver owns the object and calls it with its controller lock held; nothing
 * here locks.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include <rex/input/wheel.h>

#include <SDL3/SDL.h>

namespace rex::input::sdl {

class SDLWheel {
 public:
  SDLWheel() = default;
  ~SDLWheel();
  SDLWheel(const SDLWheel&) = delete;
  SDLWheel& operator=(const SDLWheel&) = delete;

  // A joystick appeared (SDL_EVENT_JOYSTICK_ADDED or SDL_EVENT_GAMEPAD_ADDED;
  // both may arrive for one device, in either order). True when this call took
  // it as the wheel.
  bool OnJoystickAdded(SDL_JoystickID id);
  // True when `id` was the wheel; it is closed.
  bool OnJoystickRemoved(SDL_JoystickID id);
  // `id` is the open wheel: the gamepad path must leave that device alone.
  bool Owns(SDL_JoystickID id) const { return joystick_ != nullptr && id == instance_id_; }
  void Close();
  // Close, and let go of SDL's haptic subsystem (before the driver quits SDL).
  void Shutdown();

  // Wheel mode is on and there is a wheel: a device, or the dry run.
  bool present() const;
  // Wheel mode is on and a device is open.
  bool has_device() const;
  // The XInputdFF* calls have somewhere to go.
  bool has_force_feedback() const;

  // False when there is no wheel. `out` may be null.
  bool GetState(WheelState* out);
  // The wheel's buttons as XInput gamepad button bits (menus, view change).
  uint16_t Buttons();

  // Force feedback, as a title sends it through XInputdFF* (rex/input/wheel.h).
  // Each is a no-op that returns false when has_force_feedback() is false. A
  // device that lacks an effect type, or refuses an effect, simply does not
  // play it: none of these can fail in a way that touches input.
  bool FFReset();
  bool FFSetEffects(const FFEffect* effects, size_t count);
  bool FFOperate(const FFOperation* operations, size_t count);
  bool FFSetGain(uint32_t gain);

 private:
  struct AxisSpec {
    bool automatic = true;
    int index = -1;
    int direction = 0;  // 0 not said, +1 as it is, -1 runs backwards
  };
  struct ButtonMap {
    // Joystick button numbers, -1 = none. Order of kButtonNames in the .cpp.
    std::array<int, 22> button;
    ButtonMap() { button.fill(-1); }
  };
  struct Inputs {
    uint16_t xbuttons = 0;
    bool shift_up = false;
    bool shift_down = false;
    uint8_t gear = 0;
  };

  void RefreshConfig();
  float ReadSteering() const;
  float ReadPedal(const AxisSpec& spec, int default_index, SDL_GamepadAxis mapped_axis) const;
  Inputs ReadInputs() const;
  bool RawButton(int number) const;
  void LogInputs(const WheelState& state, const Inputs& inputs);

  SDL_Joystick* joystick_ = nullptr;
  SDL_Gamepad* gamepad_ = nullptr;  // the same device, when SDL has a gamepad mapping for it
  SDL_JoystickID instance_id_ = 0;
  std::string name_;
  int num_axes_ = 0;
  int num_buttons_ = 0;
  int num_hats_ = 0;

  // The settings as last parsed, and the text they were parsed from.
  std::string steering_text_, accelerator_text_, brake_text_, buttons_text_;
  bool config_parsed_ = false;
  AxisSpec steering_spec_, accelerator_spec_, brake_spec_;
  bool buttons_automatic_ = true;
  ButtonMap button_map_;
  bool has_h_shifter_ = false;

  uint64_t last_log_ms_ = 0;
  std::string last_log_line_;

  // ── Force feedback ──
  struct Effect {
    FFEffect def;          // as the title defined it
    int sdl_id = -1;       // on the device; -1 = not there (type it lacks, refused, dry run)
    bool wanted = false;   // the title's last word: playing?
    bool running = false;  // what the device was last told
  };

  void OpenHaptic();
  void CloseHaptic();
  // The title's effect as an SDL effect at `scale` (0..1) of its strength.
  // False for a type that has no SDL counterpart. `what` gets a description.
  bool Translate(const FFEffect& def, float scale, SDL_HapticEffect* out, std::string* what) const;
  bool DeviceHasType(const SDL_HapticEffect& effect) const;
  // The title's gain times the player's strength setting, 0..1.
  float GainFraction() const;
  // Gain in the effects themselves (a device without a gain control): 0..1.
  float EffectScale() const;
  void ApplyGain();
  void CreateOnDevice(Effect& effect);
  void UpdateDeviceEffects();
  void StartStop(Effect& effect, bool run);
  // The player's settings may change while the game runs (the overlay).
  void FFTick();
  // May a force-feedback line be logged? `always` = worth a line in any log
  // (an effect as it is defined, a refusal); the rest only with wheel_log or
  // in the dry run. Counts the lines and stops them at a limit.
  bool FFSay(bool always);

  SDL_Haptic* haptic_ = nullptr;
  bool haptic_subsystem_ = false;  // this object holds a reference on SDL_INIT_HAPTIC
  uint32_t haptic_features_ = 0;
  std::vector<Effect> effects_;
  uint32_t gain_ = kFFGainMax;
  int device_gain_percent_ = -1;    // last SDL_SetHapticGain, -1 = none yet
  float applied_fraction_ = -1.0f;  // GainFraction() when gain was last applied
  bool applied_reverse_ = false;    // wheel_force_feedback_reverse when the effects were last built
  uint32_t ff_log_lines_ = 0;
};

}  // namespace rex::input::sdl
