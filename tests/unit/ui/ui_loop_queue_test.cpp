/**
 * @file        tests/unit/ui/ui_loop_queue_test.cpp
 * @brief       The queue of functions for the UI thread: what one turn of the
 *              platform's loop runs, and what the flush runs. The loop is made
 *              up here, so that no window and no SDL is needed.
 *
 * @license     BSD 3-Clause License
 */

#include <atomic>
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
