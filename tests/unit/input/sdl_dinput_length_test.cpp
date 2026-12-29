/**
 * @file        tests/unit/input/sdl_dinput_length_test.cpp
 * @brief       How long a force is to last, as SDL tells DirectInput: the SDL
 *              library the SDK is built with (its patch included), with a
 *              made-up device behind it.
 *
 * @license     BSD 3-Clause License
 */

#include <catch2/catch_test_macros.hpp>

#include "sdl_dinput_device.h"

namespace {

constexpr Uint32 kInfinite = 0xFFFFFFFF;  // DirectInput's INFINITE

constexpr SDL_HapticEffectType kTypes[] = {
    SDL_HAPTIC_CONSTANT,   SDL_HAPTIC_SINE,         SDL_HAPTIC_SQUARE,   SDL_HAPTIC_TRIANGLE,
    SDL_HAPTIC_SAWTOOTHUP, SDL_HAPTIC_SAWTOOTHDOWN, SDL_HAPTIC_RAMP,     SDL_HAPTIC_SPRING,
    SDL_HAPTIC_DAMPER,     SDL_HAPTIC_INERTIA,      SDL_HAPTIC_FRICTION, SDL_HAPTIC_CUSTOM};

// Neither SDL nor DirectInput has a ramp without an end.
bool CanBeEndless(SDL_HapticEffectType type) {
  return type != SDL_HAPTIC_RAMP;
}

// `strength` only so that two effects of one length can differ.
SDL_HapticEffect Make(SDL_HapticEffectType type, Uint32 length, Sint16 strength = 1000) {
  static Uint16 samples[4] = {1, 2, 3, 4};
  SDL_HapticEffect effect;
  SDL_zero(effect);
  effect.type = type;
  effect.constant.direction.type = SDL_HAPTIC_STEERING_AXIS;
  if (type == SDL_HAPTIC_CONSTANT) {
    effect.constant.length = length;
    effect.constant.level = strength;
  } else if (type == SDL_HAPTIC_RAMP) {
    effect.ramp.length = length;
    effect.ramp.start = strength;
  } else if (type == SDL_HAPTIC_CUSTOM) {
    effect.custom.length = length;
    effect.custom.channels = 1;
    effect.custom.period = 10;
    effect.custom.samples = 4;
    samples[0] = static_cast<Uint16>(strength);
    effect.custom.data = samples;
  } else if (type == SDL_HAPTIC_SPRING || type == SDL_HAPTIC_DAMPER || type == SDL_HAPTIC_INERTIA ||
             type == SDL_HAPTIC_FRICTION) {
    effect.condition.length = length;
    effect.condition.right_coeff[0] = effect.condition.left_coeff[0] = strength;
  } else {
    effect.periodic.length = length;
    effect.periodic.period = 40;
    effect.periodic.magnitude = strength;
  }
  return effect;
}

}  // namespace

TEST_CASE("sdl: DirectInput is told that an endless force is endless", "[wheel][sdl]") {
  for (const SDL_HapticEffectType type : kTypes) {
    if (!CanBeEndless(type))
      continue;
    CAPTURE(type);
    const SDL_HapticEffect made = Make(type, SDL_HAPTIC_INFINITY);
    const SDL_HapticEffect stronger = Make(type, SDL_HAPTIC_INFINITY, 9000);
    const DInputSaw saw = DInputSees(&made, &stronger);
    REQUIRE(saw.ok);
    CHECK(saw.made_duration == kInfinite);
    CHECK(saw.updated_duration == kInfinite);
    CHECK(!saw.update_has_duration);  // the length has not changed: not sent again
    CHECK(saw.iterations == 1);
  }
}

TEST_CASE("sdl: DirectInput is told any other length in microseconds", "[wheel][sdl]") {
  for (const SDL_HapticEffectType type : kTypes) {
    for (const Uint32 length : {0u, 1u, 16u, 5000u, 35126u, 65535u, 4294967u}) {
      CAPTURE(type, length);
      const SDL_HapticEffect made = Make(type, length);
      const SDL_HapticEffect stronger = Make(type, length, 9000);
      const DInputSaw saw = DInputSees(&made, &stronger);
      REQUIRE(saw.ok);
      CHECK(saw.made_duration == length * 1000);
      CHECK(saw.updated_duration == length * 1000);
      CHECK(!saw.update_has_duration);
    }
  }
}

TEST_CASE("sdl: an update from or to an endless length tells DirectInput", "[wheel][sdl]") {
  for (const SDL_HapticEffectType type : kTypes) {
    if (!CanBeEndless(type))
      continue;
    CAPTURE(type);
    const SDL_HapticEffect endless = Make(type, SDL_HAPTIC_INFINITY);
    const SDL_HapticEffect second = Make(type, 1000);
    DInputSaw saw = DInputSees(&endless, &second);
    REQUIRE(saw.ok);
    CHECK(saw.update_has_duration);
    CHECK(saw.updated_duration == 1000000);
    saw = DInputSees(&second, &endless);
    REQUIRE(saw.ok);
    CHECK(saw.update_has_duration);
    CHECK(saw.updated_duration == kInfinite);
  }
}

TEST_CASE("sdl: the other times of an endless force are as they were", "[wheel][sdl]") {
  const SDL_HapticEffect made = Make(SDL_HAPTIC_CONSTANT, SDL_HAPTIC_INFINITY);
  SDL_HapticEffect shaped = made;
  shaped.constant.attack_length = 100;
  shaped.constant.fade_length = 200;
  shaped.constant.delay = 65535;
  const DInputSaw saw = DInputSees(&made, &shaped);
  REQUIRE(saw.ok);
  CHECK(saw.updated_attack == 100000);
  CHECK(saw.updated_fade == 200000);
  CHECK(saw.updated_delay == 65535000);
}

TEST_CASE("sdl: a ramp is never INFINITE, which DirectInput does not take", "[wheel][sdl]") {
  const SDL_HapticEffect ramp = Make(SDL_HAPTIC_RAMP, SDL_HAPTIC_INFINITY);
  const DInputSaw saw = DInputSees(&ramp, &ramp);
  REQUIRE(saw.ok);
  CHECK(saw.made_duration == 4294966296u);  // as SDL has always sent it
}
