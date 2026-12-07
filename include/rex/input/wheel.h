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

#include <cstdint>

namespace rex::input {

// The one user a host wheel is given to: player 1.
inline constexpr uint32_t kWheelUserIndex = 0;

struct WheelState {
  float steering = 0.0f;     // -1 (full left) .. +1 (full right), over the whole rotation
  float accelerator = 0.0f;  // 0 (released) .. 1
  float brake = 0.0f;        // 0 (released) .. 1
  bool shift_up = false;     // sequential shifter / paddle, held
  bool shift_down = false;
  uint8_t gear = 0;          // H-pattern shifter position 1..6; 0 = neutral or no shifter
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

// XInputdFFSetDeviceGain takes 0..kFFGainMax.
inline constexpr uint32_t kFFGainMax = 31;

}  // namespace rex::input
