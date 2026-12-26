/**
 * @file        input/wheel.h
 * @brief       Steering wheel state and force-feedback commands
 *
 * The Xbox 360 reports a racing wheel as a gamepad whose capabilities say
 * SubType 2 (XINPUT_DEVSUBTYPE_WHEEL). A game then reads the wheel through the
 * raw-state calls and drives force feedback through the kernel's XInputdFF*
 * functions. These are the host-side shapes of both: what a driver knows about
 * a wheel, and the force-feedback commands a title sends it.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace rex::input {

// The one user a host wheel is given to: player 1.
inline constexpr uint32_t kWheelUserIndex = 0;

// The names a wheel_buttons setting gives the wheel's buttons, in its order.
inline constexpr std::array<std::string_view, 22> kWheelButtonNames = {
    "a",     "b",     "x",     "y",     "start", "back",  "lb",       "rb",
    "ls",    "rs",    "up",    "down",  "left",  "right", "shift_up", "shift_down",
    "gear1", "gear2", "gear3", "gear4", "gear5", "gear6",
};
// A name may be in wheel_buttons more than once, up to this often: it is held
// while any of its buttons is.
inline constexpr size_t kWheelButtonsPerName = 4;

// ── Setting a wheel up by pressing (a settings screen) ──
// A capture watches the wheel and every other joystick that is not a gamepad
// (pedals on a cable of their own) for the next axis that moves well away from
// where it rested, or the next button that goes down. It ends by itself after
// kWheelCaptureSeconds. See InputSystem::WheelCaptureStart.
inline constexpr float kWheelCaptureSeconds = 8.0f;

enum class WheelCaptureKind : uint8_t {
  kSteering,  // turn the wheel to the right
  kPedal,     // press a pedal all the way down
  kButton,    // press a button
};

enum class WheelCaptureStatus : uint8_t {
  kNone,         // no capture
  kWaiting,      // still watching
  kDone,         // found one: the fields below say what
  kTimedOut,     // nothing moved in time
  kCancelled,    // the wheel went away
  kNotReleased,  // a pedal was asked for and the axis that moved did not come back
  kOwnDpad,      // a button was asked for and the wheel's own d-pad was pressed: it is the d-pad
                 // already
};

struct WheelCaptureResult {
  WheelCaptureStatus status = WheelCaptureStatus::kNone;
  WheelCaptureKind kind = WheelCaptureKind::kPedal;
  float seconds_left = 0.0f;  // kWaiting
  // kDone:
  int index = -1;        // axis or button number on its device
  int direction = 0;     // an axis: +1 its value rose, -1 it fell
  bool half = false;     // a pedal that rested at the centre of its range
  bool on_wheel = true;  // false: a device of its own (below)
  uint16_t vendor = 0;
  uint16_t product = 0;
  std::string device_name;
  // The value for the setting, in its own format: wheel_steering_axis /
  // wheel_accelerator_axis / wheel_brake_axis ("2-", "1+half",
  // "1DD2:100C/1+"), or a button's number in wheel_buttons ("3", "1DD2:100C/3").
  std::string setting;
};

// What one axis setting comes to on the connected devices.
struct WheelAxisInfo {
  bool automatic = true;      // the setting says auto
  bool mapped = false;        // auto through SDL's gamepad mapping (no axis number)
  int index = -1;             // the axis read
  int direction = 0;          // +1 as it is, -1 reversed, 0 not known yet (auto, nothing reported)
  bool half = false;          // read from the centre of its range
  bool centre_guess = false;  // auto, and it first reported near the middle: a guess
  bool on_wheel = true;
  bool device_connected = true;  // false: the device the setting names is not plugged in
  uint16_t vendor = 0;
  uint16_t product = 0;
  std::string device_name;
};

// The wheel as a settings screen shows it.
struct WheelSetupInfo {
  bool enabled = false;     // the wheel setting is on
  bool has_device = false;  // a wheel is open (not the dry run)
  std::string name;
  uint16_t vendor = 0;
  uint16_t product = 0;
  int axes = 0;
  int buttons = 0;
  bool gamepad_mapping = false;
  // What the game reads now: -1..1, 0..1, 0..1.
  float steering = 0.0f;
  float accelerator = 0.0f;
  float brake = 0.0f;
  WheelAxisInfo steering_axis, accelerator_axis, brake_axis;
  // The button map in force as name:number pairs, "auto" spelled out. A name
  // with several buttons is there once for each, one after the other.
  std::string buttons_map;
  bool buttons_auto = true;
  // Bit n: kWheelButtonNames[n] is held now, through the map in force.
  uint32_t names_held = 0;
  // The pairs of buttons_map whose button is held now, in its form and order.
  // Empty when a gamepad mapping is read (buttons_auto and gamepad_mapping).
  std::string buttons_held;
  // Raw button numbers held now on the wheel, as "3 7".
  std::string raw_held;
  // Other joysticks that are not gamepads (a capture watches them too).
  std::vector<std::string> other_devices;
};

// ── Force-feedback tests (a settings screen) ──
// A player presses a button and the wheel plays one known force, so a report
// can say what the wheel really did. A test makes an effect of its own (the
// title's effects are left as they are) and removes it when it is over. See
// InputSystem::WheelFFTest.
enum class WheelFFTestKind : uint8_t {
  kSpring,     // centring spring at full strength, about 3 seconds
  kPushLeft,   // a constant force that should turn the rim to the left, about 1 second
  kPushRight,  // the same to the right
  kStop,       // end a test now
};
inline constexpr float kWheelFFTestSpringSeconds = 3.0f;
inline constexpr float kWheelFFTestPushSeconds = 1.0f;

struct WheelFFTestInfo {
  // A test can be sent: a wheel with force feedback that could be opened, or
  // the dry run (wheel_dry_run), where a test is logged and nothing is sent.
  bool available = false;
  bool dry_run = false;
  std::string why_not;         // !available: why, in a sentence
  std::string effects;         // the effect types the wheel offers, "constant force, spring, ..."
  bool enabled = true;         // wheel_force_feedback is on (off: a test sends nothing)
  bool flip_push = false;      // wheel_force_feedback_flip_push: the pushes are turned around
  int strength_percent = 100;  // wheel_force_feedback_strength
  bool playing = false;        // a test is running
  WheelFFTestKind playing_kind = WheelFFTestKind::kStop;
  float seconds_left = 0.0f;
  std::string last;  // what the last test sent and what the wheel answered
};

struct WheelState {
  float steering = 0.0f;     // -1 (full left) .. +1 (full right), over the whole rotation
  float accelerator = 0.0f;  // 0 (released) .. 1
  float brake = 0.0f;        // 0 (released) .. 1
  bool shift_up = false;     // sequential shifter / paddle, held
  bool shift_down = false;
  uint8_t gear = 0;  // H-pattern shifter position 1..6; 0 = neutral or no shifter
  bool has_h_shifter = false;
  float rotation_degrees = 270.0f;  // lock to lock, as the wheel is set up
  bool force_feedback = false;      // the XInputdFF* calls reach a device (or the dry run)
  bool simulated = false;           // no device: the dry run (wheel_dry_run)
};

// Effect types of XInputdFFSetEffect. The numbers are the USB PID effect list.
enum FFEffectType : uint32_t {
  kFFEffectConstant = 1,
  kFFEffectSpring = 8,
  kFFEffectDamper = 9,
  kFFEffectInertia = 10,
  kFFEffectFriction = 11,
};

// Bit of FFEffect::flags seen on one of a pair of otherwise equal constant
// forces: the force acts the other way.
inline constexpr uint32_t kFFEffectFlagReversed = 0x8;

// One effect of XInputdFFSetEffect, in host byte order. The guest structure is
// 116 bytes; these are the fields titles have been seen to fill.
struct FFEffect {
  uint32_t id = 0;
  uint32_t type = 0;
  uint32_t flags = 0;
  int32_t magnitude = 0;             // constant force, 0..127
  int32_t positive_coefficient = 0;  // conditions, -127..127
  int32_t negative_coefficient = 0;
  uint32_t positive_saturation = 0;  // conditions, 0..255
  uint32_t negative_saturation = 0;
  // Filled from XInputdFFUpdateEffect only (WheelFFUpdateEffect); an effect
  // that was only ever defined plays endless and without an envelope. All 0 in
  // the updates seen so far.
  uint32_t duration_ms = 0;   // 0 = endless
  uint32_t attack_level = 0;  // constant force: envelope levels 0..255, lengths in ms
  uint32_t attack_ms = 0;
  uint32_t fade_level = 0;
  uint32_t fade_ms = 0;
};

// One entry of XInputdFFEffectOperation.
enum FFOperationCode : uint32_t {
  kFFOperationStop = 1,
  kFFOperationStart = 2,
};
struct FFOperation {
  uint32_t id = 0;
  uint32_t op = 0;
};

// The command of XInputdFFDeviceControl. Not from a console document: the
// numbers are read as the "device control" list of the USB PID usage page
// (0x97 enable actuators, 0x98 disable, 0x99 stop all, 0x9A reset, 0x9B pause,
// 0x9C continue), counted from 1. The effect types (above) are that page's list
// counted from 1 as well, and Linux's hid-pidff.c has both lists in this order.
// Titles' use fits 1, 4, 5 and 6; 2 and 3 rest on the order alone. What each
// does is DirectInput's SendForceFeedbackCommand, whose own numbers are flags:
// DISFFC_RESET 0x1, STOPALL 0x2, PAUSE 0x4, CONTINUE 0x8, SETACTUATORSON 0x10,
// SETACTUATORSOFF 0x20 (dinput.h).
enum FFDeviceCommand : uint32_t {
  kFFDeviceActuatorsOn = 1,   // forces are felt (also the state after a reset)
  kFFDeviceActuatorsOff = 2,  // effects go on, but no force is felt
  kFFDeviceStopAll = 3,       // every effect stopped, still defined; ends a pause
  kFFDeviceReset = 4,         // every effect removed (WheelFFReset)
  kFFDevicePause = 5,         // no force until "continue"; the effects are kept
                              // (one the title updates: until the next update after it)
  kFFDeviceContinue = 6,
};

// XInputdFFSetDeviceGain takes 0..kFFGainMax.
inline constexpr uint32_t kFFGainMax = 31;

}  // namespace rex::input
