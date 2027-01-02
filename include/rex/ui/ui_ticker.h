#pragma once
/**
 * @file        rex/ui/ui_ticker.h
 * @brief       A tick on the UI thread at regular times, one at a time
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <chrono>
#include <functional>
#include <memory>
#include <thread>

namespace rex {
namespace ui {

class WindowedAppContext;

// Calls a function on the UI thread at regular times, for an app that has to
// show frames of its own before anything else presents: a set-up window, a
// progress window. A thread of the ticker's asks for each tick with
// WindowedAppContext::CallInUIThreadDeferred.
//
// The rule it keeps: ONE tick at a time. The next one is asked for only when
// the last one has ENDED, and not before the window has had `rest` to itself.
// A tick asked for while one still runs stands in the queue when that one
// returns, so where a tick takes as long as the time between two of them (a
// display the driver makes every present wait for, a slow or busy machine)
// the queue is never empty. ExecutePendingFunctionsFromUIThread, which runs
// the queue until it is empty, then never ends; a quit is held up until its
// limit; and before the loop's turn was limited to what was queued at its
// start the window took no input at all.
//
// The rule is each ticker's own: two tickers on one context, both slower than
// their period, can still keep the queue from ever being empty.
//
// Start, Stop and IsTicking are to be called from one thread at a time, normally
// the UI thread. The context must outlive the ticker, or Stop must have been called
// before the context is destroyed.
class UiTicker {
 public:
  UiTicker();
  ~UiTicker();
  UiTicker(const UiTicker&) = delete;
  UiTicker& operator=(const UiTicker&) = delete;

  // Begins to call `tick` on the context's UI thread: the first one is asked for
  // at once, the next no sooner than `period` after the last was asked for, nor
  // than `rest` after it returned. Returns false, and changes nothing, if the
  // ticker was started and Stop has not been called since (also when the UI loop
  // has quit meanwhile and no tick comes any more). On a loop that has quit
  // already it returns true, but no tick comes and IsTicking soon says so.
  //
  // Stop and then Start from inside the tick works, with one exception to the
  // rule above: the new run does not know of the tick that is still running and
  // asks for its first one meanwhile. That one tick stands in the queue when the
  // running one returns, and if the running one goes on to flush the queue, or
  // runs a message loop of its own, it is called from in there.
  bool Start(WindowedAppContext& context, std::function<void()> tick,
             std::chrono::milliseconds period = std::chrono::milliseconds(16),
             std::chrono::milliseconds rest = std::chrono::milliseconds(4));

  // Ends the ticks. May be called from inside the tick. Not to be called from
  // a place where the platform's event queue is locked against new events (an
  // SDL event watch or filter): the ticker's thread may be waking the loop
  // just then, and Stop waits for that thread.
  // - From the UI thread: no tick is called after this returns, not even one
  //   that was asked for already.
  // - From another thread: a tick that is running on the UI thread at that
  //   moment, or just about to, runs to its end, possibly after this returns
  //   (so what it uses must not be destroyed yet); no other one is called.
  // The function given to Start is kept until the tick that was asked for, if
  // there was one, has left the UI thread's queue.
  void Stop();

  // Whether ticks are still being asked for. False before Start, after Stop,
  // and once the UI loop has quit (it takes no more functions then, and the
  // ticker's thread ends by itself).
  bool IsTicking() const;

 private:
  struct State;
  std::shared_ptr<State> state_;
  std::thread thread_;
};

}  // namespace ui
}  // namespace rex
