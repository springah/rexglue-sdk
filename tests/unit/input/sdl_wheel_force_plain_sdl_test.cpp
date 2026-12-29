/**
 * @file        tests/unit/input/sdl_wheel_force_plain_sdl_test.cpp
 * @brief       The tests of sdl_wheel_force_test.cpp once more, with the wheel
 *              code as it is built with an SDL that turns an endless length into
 *              one of 71.6 minutes on Windows (no REX_SDL_HAPTIC_ENDLESS).
 *
 * @license     BSD 3-Clause License
 */

#undef REX_SDL_HAPTIC_ENDLESS
#define WHEEL_TEST_PLAIN_SDL 1
#include "sdl_wheel_force_test.cpp"
