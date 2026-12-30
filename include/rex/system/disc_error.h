/**
 * @file        rex/system/disc_error.h
 * @brief       What the player is told when the title says that it cannot read its disc.
 *
 * The title's call (XamShowDirtyDiscErrorUI) does not say which file it is about. The
 * runtime notes each of the title's own files that could not be opened or read, and the
 * last of them is named. That need not be the one the title means, so the words say
 * what was seen and no more.
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <chrono>
#include <optional>
#include <string>
#include <string_view>

#include <rex/system/xtypes.h>

namespace rex::system {

// The program's exit code after a disc error. The ports use 20 to 23 for what can stop
// a start.
inline constexpr int kDiscErrorExitCode = 24;

// A failure older than this is in the log only: a title may look for files that need
// not be there, and one of those says nothing about an error much later.
inline constexpr std::chrono::seconds kDiscErrorFileMaxAge{60};

struct GameFileFailure {
  enum class Kind { kOpen, kRead };
  Kind kind = Kind::kOpen;
  std::string file;  // in the game's folder, as in "media/song.bin"
  X_STATUS status = 0;
  std::chrono::steady_clock::time_point when{};
};

// `guest_path` as a name in the game's folder; nullopt when it is not in there (a save,
// the cache, ...).
std::optional<std::string> GameFileName(std::string_view guest_path);

// Called by the runtime where a file could not be opened or read. Keeps the last one of
// the game's own files. A read at the end of a file counts: that is how a file that was
// cut short shows.
void NoteGameFileFailure(GameFileFailure::Kind kind, std::string_view guest_path, X_STATUS status);
std::optional<GameFileFailure> LastGameFileFailure();

struct DiscErrorText {
  std::string box;  // for the player
  std::string log;  // the file, in one sentence
};
DiscErrorText DescribeDiscError(const std::optional<GameFileFailure>& last,
                                std::chrono::steady_clock::time_point now);

enum class DiscErrorNotice {
  kLogOnly,    // nobody is there to answer a box
  kDrawn,      // a box the SDK draws in the title's picture; a pad answers it
  kSystemBox,  // ShowSimpleMessageBox: the title's picture is not the SDK's to draw in
};
DiscErrorNotice ChooseDiscErrorNotice(bool boxes_off, bool sdk_draws);

}  // namespace rex::system
