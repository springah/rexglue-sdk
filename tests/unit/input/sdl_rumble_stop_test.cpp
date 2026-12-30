/**
 * @file        tests/unit/input/sdl_rumble_stop_test.cpp
 * @brief       The exit waits for a pad's rumble only when a stop may be on its way.
 *
 * @license     BSD 3-Clause License
 */

#include <chrono>

#include <catch2/catch_test_macros.hpp>

#include <rex/input/sdl/sdl_rumble_stop.h>

using namespace std::chrono_literals;
using rex::input::sdl::kRumbleStopRecent;
using rex::input::sdl::kRumbleStopTime;
using rex::input::sdl::PadRumble;
using rex::input::sdl::WaitForRumbleStop;

namespace {

constexpr auto kNone = PadRumble::Clock::duration::zero();
const PadRumble::Clock::time_point kStart{1h};

}  // namespace

TEST_CASE("rumble stop: nothing to wait for with a pad that was still", "[input][rumble]") {
  PadRumble pad;
  CHECK(pad.StopTime(kStart) == kNone);
  // The stop at the exit, and a title that says "none" in every frame.
  pad.Sent(false, kStart);
  pad.Sent(false, kStart + 1ms);
  CHECK(pad.StopTime(kStart + 1ms) == kNone);
}

TEST_CASE("rumble stop: the whole time after the stop of a rumble", "[input][rumble]") {
  PadRumble pad;
  pad.Sent(true, kStart);
  pad.Sent(true, kStart + 10ms);
  // No stop was given, or SDL refused it: waiting would change nothing.
  CHECK(pad.StopTime(kStart + 10ms) == kNone);
  pad.Sent(false, kStart + 20ms);
  CHECK(pad.StopTime(kStart + 20ms) == kRumbleStopTime);
}

TEST_CASE("rumble stop: the title's own stop a moment before the exit counts", "[input][rumble]") {
  PadRumble pad;
  pad.Sent(true, kStart);
  pad.Sent(false, kStart);
  // The whole time, not what is left of it: nobody may have updated the pads since.
  CHECK(pad.StopTime(kStart + kRumbleStopTime) == kRumbleStopTime);
  CHECK(pad.StopTime(kStart + kRumbleStopRecent - 1ms) == kRumbleStopTime);
  // The exit's stop is a second one, for which SDL sends nothing: it does not count.
  pad.Sent(false, kStart + kRumbleStopRecent);
  CHECK(pad.StopTime(kStart + kRumbleStopRecent) == kNone);
  CHECK(pad.StopTime(kStart + 1h) == kNone);

  pad.Sent(true, kStart + 1h);
  CHECK(pad.StopTime(kStart + 1h) == kNone);
}

TEST_CASE("rumble stop: the wait updates the pads, and is none when there is nothing",
          "[input][rumble]") {
  int updates = 0;
  WaitForRumbleStop(kNone, [&] { ++updates; });
  CHECK(updates == 0);

  const auto start = PadRumble::Clock::now();
  auto last = start;
  WaitForRumbleStop(kRumbleStopTime, [&] {
    ++updates;
    last = PadRumble::Clock::now();
  });
  // More than one: the first may still be too early for the pad's driver. The last one
  // comes when the time is over, however long the sleeps between them took.
  CHECK(updates > 1);
  CHECK(last - start >= kRumbleStopTime);
}
