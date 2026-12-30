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
#include <thread>

namespace rex::input::sdl {

// The longest known way of a stop: SDL's Switch driver writes at most every 30 ms, and
// sends a strength it had kept back before the stop. That makes 60 ms, and the write.
inline constexpr std::chrono::milliseconds kRumbleStopTime{80};

// What SDL was last told about one pad.
class PadRumble {
 public:
  using Clock = std::chrono::steady_clock;

  // SDL took this strength: `on` when it is not zero.
  void Sent(bool on, Clock::time_point now) {
    if (on_ && !on) {
      stop_sent_until_ = now + kRumbleStopTime;
    }
    on_ = on;
  }

  // How long a stop that SDL was given may still be on its way. Nothing for a pad that
  // was still all along, or while it rumbles (no stop was given).
  Clock::duration StopLeft(Clock::time_point now) const {
    return on_ || now >= stop_sent_until_ ? Clock::duration::zero() : stop_sent_until_ - now;
  }

 private:
  bool on_ = false;
  Clock::time_point stop_sent_until_{};
};

// Waits that long and calls `update` (SDL_UpdateGamepads) meanwhile: it is what sends a
// stop that was kept back. Without anything to wait for it does neither.
template <typename Update>
void WaitForRumbleStop(PadRumble::Clock::duration time, Update&& update) {
  const auto until = PadRumble::Clock::now() + time;
  while (PadRumble::Clock::now() < until) {
    update();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
}

}  // namespace rex::input::sdl
