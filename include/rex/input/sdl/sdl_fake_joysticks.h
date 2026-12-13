/**
 * @file        input/sdl/sdl_fake_joysticks.h
 * @brief       Developer switch for unattended runs: joysticks that are not there
 *
 * REX_FAKE_JOYSTICKS describes one or more joysticks, separated by ';', each as
 *
 *     name|vendor:product|type|axes|buttons|rest values
 *
 * for example "Fake Wheel|346E:0004|wheel|3|12|0,32767,32767;Fake
 * Pedals|1DD2:100C|other|3|2|-32768,0,32767". type is wheel (SDL lists it as a wheel, so it becomes
 * the steering wheel), throttle or other; the rest values (one per axis, -32768..32767) are where
 * the axes sit until the script moves them. Each is attached to SDL as a virtual joystick, so
 * everything after that (device found, opened, its axes and buttons read) is SDL's and the input
 * driver's own code, as for a real device.
 *
 * REX_FAKE_JOYSTICK_SCRIPT moves them: items separated by spaces, each
 *
 *     seconds:device:change[,change...]
 *
 * where device is the joystick's place in REX_FAKE_JOYSTICKS (0 = first) and a
 * change is a<axis>=<value> (optionally /<seconds> to glide there from where it
 * is) or b<button>=<0|1>. Seconds count from the same moment as REX_PAD_SCRIPT's
 * (rex/input/pad_script.h), so a scripted pad can press a settings button and a
 * fake pedal can then be pressed. Each change is logged once.
 *
 * With REX_FAKE_JOYSTICKS set SDL is also told to pass on joystick events while
 * the window is not in front (a test run's window never is). Nothing changes
 * without it.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

namespace rex::input::sdl {

// Attaches the joysticks REX_FAKE_JOYSTICKS describes. Call once SDL's joystick
// subsystem is up. Returns how many were attached (0 without the variable).
int AttachFakeJoysticks();
// Lets them go again, before SDL's joystick subsystem goes.
void DetachFakeJoysticks();

}  // namespace rex::input::sdl
