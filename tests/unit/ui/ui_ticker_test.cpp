/**
 * @file        tests/unit/ui/ui_ticker_test.cpp
 * @brief       UiTicker on a loop that is made up here: one tick at a time,
 *              what Stop promises, and that a flush of the queue ends although
 *              every tick is slower than the time between two of them.
 *
 * @license     BSD 3-Clause License
 */

#include <atomic>
#include <chrono>
#include <thread>

#include <catch2/catch_test_macros.hpp>

#include <rex/ui/ui_ticker.h>
#include <rex/ui/windowed_app_context.h>

namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

class LoopContext final : public rex::ui::WindowedAppContext {
 public:
  // What the platform's loop does when it has been woken for pending functions.
  void Turn() { ExecuteQueuedFunctionsFromUILoop(); }

  std::atomic<int> wake_ups{0};

 protected:
  void NotifyUILoopOfPendingFunctions() override { ++wake_ups; }
  void PlatformQuitFromUIThread() override {}
};

// Turns the loop until `done` says so. False if that took longer than `limit`.
template <typename Done>
bool TurnUntil(LoopContext& context, Done done, std::chrono::milliseconds limit = 5s) {
  const auto end = Clock::now() + limit;
  while (!done()) {
    if (Clock::now() > end) {
      return false;
    }
    context.Turn();
    std::this_thread::sleep_for(1ms);
  }
  return true;
}

// Waits, without turning the loop, until `done` says so.
template <typename Done>
bool WaitUntil(Done done, std::chrono::milliseconds limit = 5s) {
  const auto end = Clock::now() + limit;
  while (!done()) {
    if (Clock::now() > end) {
      return false;
    }
    std::this_thread::sleep_for(1ms);
  }
  return true;
}

}  // namespace

TEST_CASE("ui ticker: ticks come one after another, each asked for once", "[ui]") {
  LoopContext context;
  std::atomic<int> ticks{0};
  rex::ui::UiTicker ticker;
  REQUIRE(ticker.Start(context, [&ticks] { ++ticks; }, 2ms, 1ms));
  CHECK(ticker.IsTicking());
  // A second start changes nothing.
  CHECK_FALSE(ticker.Start(context, [&ticks] { ticks += 1000; }, 2ms, 1ms));

  REQUIRE(TurnUntil(context, [&ticks] { return ticks >= 5; }));
  ticker.Stop();
  CHECK_FALSE(ticker.IsTicking());
  // Never more than one asked for and not yet run.
  CHECK(context.wake_ups <= ticks + 1);
  CHECK(ticks < 1000);
}

TEST_CASE("ui ticker: a tick that was asked for is not called after Stop", "[ui]") {
  LoopContext context;
  std::atomic<int> ticks{0};
  rex::ui::UiTicker ticker;
  REQUIRE(ticker.Start(context, [&ticks] { ++ticks; }, 2ms, 1ms));
  // The first one stands in the queue: the loop has not turned yet.
  REQUIRE(WaitUntil([&context] { return context.wake_ups >= 1; }));

  ticker.Stop();
  context.Turn();
  context.Turn();
  CHECK(ticks == 0);
  CHECK(context.wake_ups == 1);
}

TEST_CASE("ui ticker: Stop from inside the tick", "[ui]") {
  LoopContext context;
  std::atomic<int> ticks{0};
  rex::ui::UiTicker ticker;
  REQUIRE(ticker.Start(
      context,
      [&] {
        if (++ticks == 3) {
          ticker.Stop();
        }
      },
      2ms, 1ms));

  REQUIRE(TurnUntil(context, [&ticks] { return ticks >= 3; }));
  CHECK_FALSE(ticker.IsTicking());
  const auto end = Clock::now() + 60ms;
  while (Clock::now() < end) {
    context.Turn();
    std::this_thread::sleep_for(1ms);
  }
  CHECK(ticks == 3);
}

TEST_CASE("ui ticker: while a tick runs no other is asked for", "[ui]") {
  LoopContext context;
  std::atomic<int> ticks{0};
  std::atomic<bool> release{false};
  std::atomic<int> asked_while_running{-1};
  rex::ui::UiTicker ticker;
  REQUIRE(ticker.Start(
      context,
      [&] {
        if (++ticks == 1) {
          // Many periods long.
          while (!release) {
            std::this_thread::sleep_for(1ms);
          }
        }
      },
      1ms, 1ms));
  std::thread watcher([&] {
    WaitUntil([&ticks] { return ticks >= 1; });
    std::this_thread::sleep_for(80ms);
    asked_while_running = context.wake_ups.load();
    release = true;
  });

  // Not REQUIRE: the watcher has to be joined whatever comes out.
  CHECK(TurnUntil(context, [&ticks] { return ticks >= 1; }));
  watcher.join();
  ticker.Stop();
  CHECK(asked_while_running == 1);
}

// A flush before something is destroyed runs the queue until it is empty. With a
// tick that is asked for again as soon as the last one has started, and that
// takes longer than the time between two, the queue never is.
//
// How slow a tick is: it lasts until the next one is asked for, which a ticker
// that keeps the rule never does, or else 100 ms. That is the time a ticker that
// breaks the rule has to show it, with waits of 1 and 2 ms: six steps of a
// system timer of 15.6 ms. One such tick is enough for the test to fail.
TEST_CASE("ui ticker: a flush of the queue ends although every tick is slow", "[ui]") {
  LoopContext context;
  std::atomic<int> ticks{0};
  std::atomic<int> asked_while_running{0};
  rex::ui::UiTicker ticker;
  REQUIRE(ticker.Start(
      context,
      [&] {
        const int this_one = ++ticks;
        if (WaitUntil([&] { return context.wake_ups > this_one; }, 100ms)) {
          ++asked_while_running;
        }
        // The limit is for a ticker that breaks the rule: the flush then ends
        // by this and the test fails by its counts, instead of never ending.
        if (this_one >= 50) {
          ticker.Stop();
        }
      },
      1ms, 2ms));
  REQUIRE(WaitUntil([&context] { return context.wake_ups >= 1; }));

  context.ExecutePendingFunctionsFromUIThread();
  const int ticks_in_flush = ticks;
  ticker.Stop();
  CHECK(asked_while_running == 0);
  // One; a few on a machine so busy that this thread is held off for the whole
  // rest of 2 ms between the end of a tick and the look at the queue.
  CHECK(ticks_in_flush >= 1);
  CHECK(ticks_in_flush < 10);
}

TEST_CASE("ui ticker: a quit ends with the ticker running, and the ticker ends by itself", "[ui]") {
  LoopContext context;
  std::atomic<int> ticks{0};
  rex::ui::UiTicker ticker;
  REQUIRE(ticker.Start(
      context,
      [&ticks] {
        ++ticks;
        std::this_thread::sleep_for(4ms);
      },
      1ms, 1ms));
  REQUIRE(TurnUntil(context, [&ticks] { return ticks >= 2; }));

  context.QuitFromUIThread();
  const int ticks_at_quit = ticks;
  // The loop takes no more functions: the ticker's thread finds out and ends.
  CHECK(WaitUntil([&ticker] { return !ticker.IsTicking(); }));
  ticker.Stop();
  CHECK(ticks == ticks_at_quit);
  CHECK(ticks_at_quit < 100);
}
