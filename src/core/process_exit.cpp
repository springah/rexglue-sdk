/**
 * @file        core/process_exit.cpp
 * @brief       The last steps of a program that is closing: they always end.
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <rex/process_exit.h>

#include <atomic>
#include <cstdlib>
#include <system_error>
#include <thread>

#include <rex/logging.h>
#include <rex/platform.h>

#if REX_PLATFORM_WIN32
#include "platform_win.h"
#endif

namespace rex {

namespace {

// For the line in the log: FlushLogging itself waits two seconds at most.
constexpr std::chrono::milliseconds kLastWordsLimit{2500};

std::atomic<bool> g_watching{false};
std::atomic<bool> g_said{false};
std::atomic<const char*> g_step{"the beginning"};

}  // namespace

void BeginExitWatch(int exit_code, std::chrono::milliseconds limit) {
  if (g_watching.exchange(true)) {
    return;
  }
  // Two threads, both started now: a new one may not get to run once something is
  // stuck, and the one that ends the process must not wait for a lock, so not for the
  // log either.
  try {
    std::thread([exit_code, limit] {
      std::this_thread::sleep_for(limit);
      const auto until = std::chrono::steady_clock::now() + kLastWordsLimit;
      while (!g_said.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < until) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
      EndProcess(exit_code);
    }).detach();
    std::thread([exit_code, limit] {
      std::this_thread::sleep_for(limit);
      REXLOG_WARN(
          "exit: the close did not end within {} ms and is stuck at: {}. Ending the process, code "
          "{}",
          limit.count(), g_step.load(std::memory_order_acquire), exit_code);
      FlushLogging();
      g_said.store(true, std::memory_order_release);
    }).detach();
  } catch (const std::system_error&) {
    // No thread to be had: the close goes on without the watch.
  }
}

void SetExitStep(const char* step) {
  g_step.store(step, std::memory_order_release);
}

void EndProcess(int exit_code) {
#if REX_PLATFORM_WIN32
  ::TerminateProcess(::GetCurrentProcess(), static_cast<UINT>(exit_code));
#endif
  std::_Exit(exit_code);
}

}  // namespace rex
