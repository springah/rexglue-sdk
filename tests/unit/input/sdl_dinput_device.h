/**
 * @file        tests/unit/input/sdl_dinput_device.h
 * @brief       A made-up DirectInput wheel behind SDL's own DirectInput code
 *              (the library's, as it was built), for sdl_dinput_length_test.cpp.
 *
 * @license     BSD 3-Clause License
 */

#pragma once

#include <SDL3/SDL.h>

#ifdef __cplusplus
extern "C" {
#endif

// What DirectInput was handed. All of its lengths are microseconds.
typedef struct DInputSaw {
  bool ok;  // every call went through
  Uint32 made_duration;
  Uint32 updated_duration;
  bool update_has_duration;  // DIEP_DURATION: the update tells the wheel a length
  Uint32 updated_attack, updated_fade, updated_delay;
  Uint32 iterations;  // of the start
} DInputSaw;

// `made` is made on the device and started once, then updated to `updated`.
DInputSaw DInputSees(const SDL_HapticEffect* made, const SDL_HapticEffect* updated);

#ifdef __cplusplus
}
#endif
