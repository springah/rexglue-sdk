/**
 * @file        rex/process_exit.h
 * @brief       The last steps of a program that is closing: they always end.
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <chrono>

namespace rex {

// Longer than all the waits of a close that have a limit of their own, one after
// the other: the wheel 0.5 s, the title's threads 0.2 s, the log 2 s.
inline constexpr std::chrono::milliseconds kExitWatchLimit{6000};

// Call this when the program has begun to close for good. If it is still there after
// `limit`, a line in the log says at which step, and the process ends with
// `exit_code`: at most three seconds later, even when that line cannot be written. A
// close that ends by itself notices nothing. Only the first call counts.
void BeginExitWatch(int exit_code, std::chrono::milliseconds limit = kExitWatchLimit);

// What the close does now, for that line. The text is kept by its address: a literal.
void SetExitStep(const char* step);

// Ends the process at once. In place of std::_Exit, which on Windows ends all other
// threads (a watching one too) and then runs the exit code of every DLL, the graphics
// driver's among them: a thread that ended inside one of them can leave that waiting
// for ever. Nothing is flushed or closed here: FlushLogging comes first.
[[noreturn]] void EndProcess(int exit_code);

// The way out for a program that has nothing left to do, where it used to flush the log
// and call std::_Exit: under the watch (begun here if it was not yet), the log and the
// console written out, then EndProcess.
[[noreturn]] void FlushAndEndProcess(int exit_code);

}  // namespace rex
