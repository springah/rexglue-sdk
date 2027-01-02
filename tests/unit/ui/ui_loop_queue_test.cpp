/**
 * @file        tests/unit/ui/ui_loop_queue_test.cpp
 * @brief       The queue of functions for the UI thread: what one turn of the
 *              platform's loop runs, and what the flush runs. The loop is made
 *              up here, so that no window and no SDL is needed.
 *
 * @license     BSD 3-Clause License
 */

#include <atomic>
#include <chrono>
#include <functional>
#include <string>
#include <thread>

#include <catch2/catch_test_macros.hpp>

#include <rex/ui/windowed_app_context.h>

namespace {

class LoopContext final : public rex::ui::WindowedAppContext {
 public:
  // What the platform's loop does when it has been woken for pending functions.
  void Turn() { ExecuteQueuedFunctionsFromUILoop(); }

  std::atomic<int> wake_ups{0};

 protected:
  void NotifyUILoopOfPendingFunctions() override { ++wake_ups; }
  void PlatformQuitFromUIThread() override {}
};

}  // namespace

TEST_CASE("ui loop queue: a turn runs what was queued, in order", "[ui]") {
  LoopContext context;
  std::string ran;
  for (const char* name : {"a", "b", "c"}) {
    REQUIRE(context.CallInUIThreadDeferred([&ran, name] { ran += name; }));
  }
  CHECK(context.wake_ups == 3);
  context.Turn();
  CHECK(ran == "abc");
  context.Turn();
  CHECK(ran == "abc");
}

// The fault this guards against: a frame tick that is queued again each time
// the previous one has started. A loop that ran until the queue was empty never
// came back from it, and the window stopped answering.
TEST_CASE("ui loop queue: a function that queues itself again gets one run a turn", "[ui]") {
  LoopContext context;
  int ran = 0;
  bool again = true;
  std::function<void()> tick = [&] {
    ++ran;
    // The limit is for a loop that runs until the queue is empty: the test
    // then fails by its count instead of never ending.
    if (again && ran < 100) {
      context.CallInUIThreadDeferred(tick);
    }
  };
  context.CallInUIThreadDeferred(tick);

  context.Turn();
  CHECK(ran == 1);
  // The one it queued has asked for a turn of its own.
  CHECK(context.wake_ups == 2);
  context.Turn();
  CHECK(ran == 2);
  again = false;
  context.Turn();
  CHECK(ran == 3);
  context.Turn();
  CHECK(ran == 3);
}

TEST_CASE("ui loop queue: what another thread queues during a turn waits for the next", "[ui]") {
  LoopContext context;
  std::string ran;
  context.CallInUIThreadDeferred([&] {
    ran += "a";
    std::thread([&] { context.CallInUIThreadDeferred([&ran] { ran += "b"; }); }).join();
  });
  context.Turn();
  CHECK(ran == "a");
  CHECK(context.wake_ups == 2);
  context.Turn();
  CHECK(ran == "ab");
}

TEST_CASE("ui loop queue: the flush runs what is queued meanwhile too", "[ui]") {
  LoopContext context;
  std::string ran;
  context.CallInUIThreadDeferred([&] {
    ran += "a";
    context.CallInUIThreadDeferred([&] {
      ran += "b";
      context.CallInUIThreadDeferred([&ran] { ran += "c"; });
    });
  });
  context.ExecutePendingFunctionsFromUIThread();
  CHECK(ran == "abc");
}

// A queued function may flush the queue itself (a wait before something is
// destroyed, a dialog with its own message loop). It takes the rest of the
// turn's functions with it; the turn must then stop at the empty queue.
TEST_CASE("ui loop queue: a function that flushes inside a turn", "[ui]") {
  LoopContext context;
  std::string ran;
  context.CallInUIThreadDeferred([&] {
    ran += "a";
    context.ExecutePendingFunctionsFromUIThread();
    ran += "A";
    context.CallInUIThreadDeferred([&ran] { ran += "e"; });
  });
  context.CallInUIThreadDeferred([&ran] { ran += "b"; });
  context.CallInUIThreadDeferred([&] {
    ran += "c";
    context.CallInUIThreadDeferred([&ran] { ran += "d"; });
  });

  context.Turn();
  // "e" was queued after the flush inside "a": by the count of the turn (three
  // at its start, two of them taken by the flush) it still belongs to it.
  CHECK(ran == "abcdAe");
  context.Turn();
  CHECK(ran == "abcdAe");
}

TEST_CASE("ui loop queue: a quit inside a turn runs everything that is left", "[ui]") {
  LoopContext context;
  std::string ran;
  context.CallInUIThreadDeferred([&] {
    ran += "a";
    context.CallInUIThreadDeferred([&ran] { ran += "c"; });
    context.QuitFromUIThread();
    ran += "A";
  });
  context.CallInUIThreadDeferred([&ran] { ran += "b"; });

  context.Turn();
  CHECK(ran == "abcA");
  CHECK(context.HasQuitFromUIThread());
  CHECK_FALSE(context.CallInUIThreadDeferred([&ran] { ran += "x"; }));
  context.Turn();
  CHECK(ran == "abcA");
}

// A quit runs the queue to its end. A function that is queued again every time
// it runs kept the quit in there for good, with the window already closing.
TEST_CASE("ui loop queue: a quit ends although a function keeps queuing itself", "[ui]") {
  LoopContext context;
  int ran = 0;
  int refused = 0;
  std::function<void()> tick = [&] {
    ++ran;
    // The limit is for a quit that runs until the queue is empty: the test then
    // fails by its count instead of never ending.
    if (ran < 1000 && !context.CallInUIThreadDeferred(tick)) {
      ++refused;
    }
  };
  context.CallInUIThreadDeferred(tick);

  context.QuitFromUIThread();
  CHECK(ran < 100);
  CHECK(refused == 1);
  CHECK(context.HasQuitFromUIThread());
  CHECK_FALSE(context.CallInUIThreadDeferred([] {}));
}

TEST_CASE("ui loop queue: a quit still runs what its functions queue", "[ui]") {
  LoopContext context;
  std::string ran;
  bool all_taken = true;
  std::function<void(int)> step = [&](int n) {
    ran += static_cast<char>('a' + n);
    if (n < 5) {
      all_taken = context.CallInUIThreadDeferred([&step, n] { step(n + 1); }) && all_taken;
    }
  };
  context.CallInUIThreadDeferred([&step] { step(0); });

  context.QuitFromUIThread();
  CHECK(ran == "abcdef");
  CHECK(all_taken);
}

TEST_CASE("ui loop queue: the context ends although a function keeps queuing itself", "[ui]") {
  int ran = 0;
  {
    // Before the context: the context runs the queued copies as it ends, and
    // each of them copies this one.
    std::function<void()> tick;
    LoopContext context;
    tick = [&] {
      ++ran;
      if (ran < 1000) {
        context.CallInUIThreadDeferred(tick);
      }
    };
    context.CallInUIThreadDeferred(tick);
  }
  CHECK(ran < 100);
}

// The shape of the fault as an app has it: another thread queues a tick
// whenever none is queued, the tick gives that up at its start, and it takes
// longer than the other thread waits. How much longer is not left to the clock:
// each tick lasts until the next one is queued, or refused. So the queue is
// never found empty before the quit refuses, however busy the machine is.
TEST_CASE("ui loop queue: a quit ends although another thread keeps queuing a tick", "[ui]") {
  using namespace std::chrono_literals;
  LoopContext context;
  std::atomic<bool> queued{false};
  std::atomic<bool> poster_ended{false};
  std::atomic<int> asked{0};
  std::atomic<int> ticks{0};
  const std::function<void()> tick = [&] {
    const int this_one = ++ticks;
    queued = false;
    while (asked <= this_one && !poster_ended) {
      std::this_thread::yield();
    }
  };
  std::thread poster([&] {
    // The limit is for a quit that never ends: the test then fails by its count.
    while (ticks < 400) {
      if (!queued.exchange(true)) {
        const bool taken = context.CallInUIThreadDeferred(tick);
        ++asked;
        if (!taken) {
          break;
        }
      }
      std::this_thread::yield();
    }
    poster_ended = true;
  });
  while (context.wake_ups == 0) {
    std::this_thread::sleep_for(1ms);
  }

  context.QuitFromUIThread();
  const int ticks_at_quit = ticks;
  // It ends by itself: it is refused, as the quit takes no more functions.
  poster.join();
  CHECK(ticks_at_quit >= 2);
  CHECK(ticks_at_quit < 100);
  CHECK_FALSE(context.CallInUIThreadDeferred([] {}));
}
