/**
 * @file        tests/unit/input/sdl_rumble_stop_test.cpp
 * @brief       The exit waits for a pad's rumble only when a stop is on its way.
 *
 * @license     BSD 3-Clause License
 */

#include <chrono>

#include <catch2/catch_test_macros.hpp>

#include <rex/input/sdl/sdl_rumble_stop.h>

using namespace std::chrono_literals;
using rex::input::sdl::kRumbleStopTime;
using rex::input::sdl::PadRumble;
using rex::input::sdl::WaitForRumbleStop;

namespace {

constexpr auto kNone = PadRumble::Clock::duration::zero();
const PadRumble::Clock::time_point kStart{1h};

}  // namespace

TEST_CASE("rumble stop: nothing to wait for with a pad that was still", "[input][rumble]") {
  PadRumble pad;
  CHECK(pad.StopLeft(kStart) == kNone);
  // The stop at the exit, and a title that says "none" in every frame.
  pad.Sent(false, kStart);
  pad.Sent(false, kStart + 1ms);
  CHECK(pad.StopLeft(kStart + 1ms) == kNone);
}

TEST_CASE("rumble stop: the whole time after the stop of a rumble", "[input][rumble]") {
  PadRumble pad;
  pad.Sent(true, kStart);
  pad.Sent(true, kStart + 10ms);
  // No stop was given, or SDL refused it: waiting would change nothing.
  CHECK(pad.StopLeft(kStart + 10ms) == kNone);
  pad.Sent(false, kStart + 20ms);
  CHECK(pad.StopLeft(kStart + 20ms) == kRumbleStopTime);
}

TEST_CASE("rumble stop: the title's own stop just before the exit counts", "[input][rumble]") {
  PadRumble pad;
  pad.Sent(true, kStart);
  pad.Sent(false, kStart + 1ms);
  // The exit's stop is a second one, for which SDL sends nothing: no new time.
  pad.Sent(false, kStart + 31ms);
  CHECK(pad.StopLeft(kStart + 31ms) == kRumbleStopTime - 30ms);
  CHECK(pad.StopLeft(kStart + 1ms + kRumbleStopTime) == kNone);
  CHECK(pad.StopLeft(kStart + 1h) == kNone);

  pad.Sent(true, kStart + 32ms);
  CHECK(pad.StopLeft(kStart + 32ms) == kNone);
}

TEST_CASE("rumble stop: the wait updates the pads, and is none when there is nothing",
          "[input][rumble]") {
  int updates = 0;
  WaitForRumbleStop(kNone, [&] { ++updates; });
  CHECK(updates == 0);

  const auto start = PadRumble::Clock::now();
  WaitForRumbleStop(kRumbleStopTime, [&] { ++updates; });
  const auto took = PadRumble::Clock::now() - start;
  // More than one: the first may still be too early for the pad's driver.
  CHECK(updates > 1);
  CHECK(took >= kRumbleStopTime);
}
