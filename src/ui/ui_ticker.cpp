/**
 * @file        ui/ui_ticker.cpp
 * @brief       A tick on the UI thread at regular times, one at a time
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <rex/ui/ui_ticker.h>

#include <algorithm>
#include <condition_variable>
#include <mutex>
#include <utility>

#include <rex/ui/windowed_app_context.h>

namespace rex {
namespace ui {

namespace {
using Clock = std::chrono::steady_clock;
}  // namespace

// Shared by the ticker, its thread and the function that stands in the UI
// thread's queue, which may be the last to let go of it.
struct UiTicker::State {
  std::mutex mutex;
  std::condition_variable changed;
  std::function<void()> tick;
  // All below: under the mutex.
  bool stop = false;
  // A tick is asked for or running.
  bool queued = false;
  // The ticker's thread has ended.
  bool done = false;
  Clock::time_point ended = Clock::time_point::min();
};

UiTicker::UiTicker() = default;

UiTicker::~UiTicker() {
  Stop();
}

bool UiTicker::Start(WindowedAppContext& context, std::function<void()> tick,
                     std::chrono::milliseconds period, std::chrono::milliseconds rest) {
  if (thread_.joinable()) {
    return false;
  }
  state_ = std::make_shared<State>();
  state_->tick = std::move(tick);
  thread_ = std::thread([state = state_, &context, period, rest] {
    std::unique_lock<std::mutex> lock(state->mutex);
    Clock::time_point asked = Clock::time_point::min();
    while (!state->stop) {
      if (state->queued) {
        // Not before the last one has ended.
        state->changed.wait(lock, [&state] { return state->stop || !state->queued; });
        continue;
      }
      const Clock::time_point now = Clock::now();
      Clock::time_point due = now;
      if (asked != Clock::time_point::min()) {
        due = std::max(asked + period, state->ended + rest);
      }
      if (now < due) {
        state->changed.wait_until(lock, due, [&state] { return state->stop; });
        continue;
      }
      state->queued = true;
      asked = now;
      // Unlocked: the context takes its own lock and wakes the loop.
      lock.unlock();
      const bool taken = context.CallInUIThreadDeferred([state] {
        {
          std::lock_guard<std::mutex> tick_lock(state->mutex);
          if (state->stop) {
            // Stopped while this stood in the queue: the tick is not called.
            state->queued = false;
            state->changed.notify_all();
            return;
          }
        }
        state->tick();
        {
          std::lock_guard<std::mutex> tick_lock(state->mutex);
          state->ended = Clock::now();
          state->queued = false;
        }
        state->changed.notify_all();
      });
      lock.lock();
      if (!taken) {
        // The loop has quit and takes no more functions.
        state->queued = false;
        break;
      }
    }
    state->done = true;
  });
  return true;
}

void UiTicker::Stop() {
  if (!thread_.joinable()) {
    return;
  }
  {
    std::lock_guard<std::mutex> lock(state_->mutex);
    state_->stop = true;
  }
  state_->changed.notify_all();
  // The thread does not wait for a tick or for the queue to be run (it only
  // queues, and wakes the loop), so this is safe from the UI thread and from
  // inside the tick. See the header for the one place it is not.
  thread_.join();
  state_.reset();
}

bool UiTicker::IsTicking() const {
  if (!state_) {
    return false;
  }
  std::lock_guard<std::mutex> lock(state_->mutex);
  return !state_->stop && !state_->done;
}

}  // namespace ui
}  // namespace rex
