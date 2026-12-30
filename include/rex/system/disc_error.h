/**
 * @file        rex/system/disc_error.h
 * @brief       What the player is told when the title says that it cannot read its disc.
 *
 * The title's call (XamShowDirtyDiscErrorUI) does not say which file it is about, and
 * some titles make it after a failed write too. The runtime notes what went wrong with
 * the title's files. Only what no healthy title sees counts as a failure, and only that
 * is named to the player: no name is better than a wrong one.
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include <rex/system/xtypes.h>

namespace rex::filesystem {
class VirtualFileSystem;
}

namespace rex::system {

// The program's exit code after a disc error. The ports use 20 to 23 for what can stop
// a start.
inline constexpr int kDiscErrorExitCode = 24;

// A failure older than this is in the log only. The title makes its call right after
// what went wrong.
inline constexpr std::chrono::seconds kDiscErrorMaxAge{5};

struct FileNote {
  enum class Kind {
    // Failures. The host refused what has to work:
    kOpen,   // to open a file that is there
    kRead,   // to read a part that the file has
    kWrite,  // to write
    // Everyday for a healthy title, though a missing or cut-off file looks the same:
    kMissing,  // it asked for a file that is not there
    kEnd,      // it read on at the end of a file
  };
  Kind kind = Kind::kOpen;
  std::string file;  // in the game's folder, as in "media/song.bin"; elsewhere the title's path
  X_STATUS status = 0;
  std::chrono::steady_clock::time_point when{};
};

// The last of each sort: an everyday one never takes the place of a failure.
struct FileNotes {
  std::optional<FileNote> failure;
  std::optional<FileNote> everyday;
};

// `guest_path` as a name in the game's folder; nullopt when it is not in there (a save,
// the cache, ...).
std::optional<std::string> GameFileName(std::string_view guest_path);

// Which kind a finished read or write is, if any. At the end of a file the host's reads
// fail on Windows and give nothing elsewhere; here both are the same. A refusal of the
// runtime's own (a bad buffer, a handle that is not for this) says nothing about the drive.
std::optional<FileNote::Kind> JudgeRead(X_STATUS status, uint64_t file_size, uint64_t offset,
                                        size_t length, size_t bytes_read);
std::optional<FileNote::Kind> JudgeWrite(X_STATUS status);

// Keeps it, in place of the last one of its sort. Outside the game's folder only a write
// is kept.
void NoteFile(FileNote::Kind kind, std::string_view guest_path, X_STATUS status);
// The same for an open that failed with `status`, by whether the file is there.
void NoteFailedOpen(rex::filesystem::VirtualFileSystem& file_system, std::string_view guest_path,
                    X_STATUS status);
FileNotes LastFileNotes();

struct DiscErrorText {
  std::string box;  // for the player
  std::string log;  // the files, in one line
};
DiscErrorText DescribeDiscError(const FileNotes& notes, std::chrono::steady_clock::time_point now);

enum class DiscErrorNotice {
  kLogOnly,    // nobody is there to answer a box
  kDrawn,      // a box the SDK draws in the title's picture; a pad answers it
  kSystemBox,  // ShowSimpleMessageBox: the title's picture is not the SDK's to draw in
};
DiscErrorNotice ChooseDiscErrorNotice(bool boxes_off, bool sdk_draws);

}  // namespace rex::system
