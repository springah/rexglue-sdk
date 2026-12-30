/**
 * @file        rex/input/sdl/sdl_rumble_stop.h
 * @brief       How long the exit has to wait until a pad's rumble has really stopped.
 *
 * SDL_RumbleGamepad only asks. For a pad that SDL drives itself (PlayStation, Switch)
 * the packet is written later, by a thread of SDL's; and some of those drivers keep the
 * value back while the last packet is too fresh, and send it from a later
 * SDL_UpdateGamepads. A process that ends right after the call sends neither. SDL's
 * public calls do not tell when the packet is out, so there is a time for it.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <chrono>
#include <optional>
#include <thread>

namespace rex::input::sdl {

// The longest ways of a stop, by SDL's drivers. WaitForRumbleStop updates the pads about
// every 5 ms, so up to 6 ms are lost each time that a driver keeps a value back. All
// pads share one writing thread, which pauses 10 ms after each packet.
//  - A Switch pad gets a packet every 30 ms at most, and a strength that was kept back
//    goes out before the stop: 30 + 6 + 30 + 6 = 72 ms, then the write.
//  - A pair of Joy-Cons is two such pads: 72 ms, a write, the pause of 10 ms and the
//    second write: 82 ms and two writes. If a write takes more than 8 ms, the stops
//    wait for the two packets before them: 66 ms and four writes, so there is room for
//    writes of about 13 ms each.
//  - An Xbox One pad over Bluetooth, if SDL drives it, gets nothing for 50 ms after the
//    last write: that write, 50 + 6 = 56 ms, then the stop's.
// Other drivers keep a value back for less (Xbox One pads on a cable 10 ms, Switch 2
// pads 12 or 24 ms) or not at all (PlayStation pads: the pause only). What is left is
// for the writes. It does not cover everything: three or four Switch pads that all
// rumble at the exit need 10 ms and a write more for each packet.
inline constexpr std::chrono::milliseconds kRumbleStopTime{120};

// A stop that is not older than this may still be kept back: only an update of the pads
// sends it, and the thread that makes them may have been blocked since.
inline constexpr std::chrono::milliseconds kRumbleStopRecent{1000};

// What SDL was last told about one pad.
class PadRumble {
 public:
  using Clock = std::chrono::steady_clock;

  // SDL took this strength: `on` when it is not zero.
  void Sent(bool on, Clock::time_point now) {
    if (on_ && !on) {
      stopped_ = now;
    }
    on_ = on;
  }

  // How long to wait for the stop that SDL was given. Nothing for a pad that has been
  // still for a while, or while it rumbles (no stop was given).
  Clock::duration StopTime(Clock::time_point now) const {
    const bool recent = !on_ && stopped_ && now - *stopped_ < kRumbleStopRecent;
    return recent ? Clock::duration(kRumbleStopTime) : Clock::duration::zero();
  }

 private:
  bool on_ = false;
  std::optional<Clock::time_point> stopped_;
};

// Waits that long and calls `update` (SDL_UpdateGamepads) meanwhile: it is what sends a
// stop that was kept back. Without anything to wait for it does neither.
template <typename Update>
void WaitForRumbleStop(PadRumble::Clock::duration time, Update&& update) {
  if (time <= PadRumble::Clock::duration::zero()) {
    return;
  }
  const auto until = PadRumble::Clock::now() + time;
  update();
  while (PadRumble::Clock::now() < until) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    // Also after the last sleep: on a busy machine that one may have been a long one.
    update();
  }
}

}  // namespace rex::input::sdl
