/**
 * @file        system/disc_error.cpp
 * @brief       What the player is told when the title says that it cannot read its disc.
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <rex/system/disc_error.h>

#include <mutex>
#include <utility>

#include <fmt/format.h>

#include <rex/string/utf8.h>

namespace rex::system {

namespace {

std::mutex g_last_mutex;
std::optional<GameFileFailure> g_last;

const char* Undone(GameFileFailure::Kind kind) {
  return kind == GameFileFailure::Kind::kOpen ? "opened" : "read";
}

}  // namespace

std::optional<std::string> GameFileName(std::string_view guest_path) {
  const std::string path = rex::string::utf8_canonicalize_path(
      rex::string::utf8_fix_path_separators(guest_path, U'/'), U'/');
  // As Runtime::SetupVfs mounts the game's folder.
  for (const std::string_view root : {"game:/", "d:/", "/Device/Harddisk0/Partition1/"}) {
    if (path.size() > root.size() && rex::string::utf8_starts_with_case(path, root)) {
      return path.substr(root.size());
    }
  }
  return std::nullopt;
}

void NoteGameFileFailure(GameFileFailure::Kind kind, std::string_view guest_path, X_STATUS status) {
  std::optional<std::string> file = GameFileName(guest_path);
  if (!file) {
    return;
  }
  GameFileFailure failure{kind, std::move(*file), status, std::chrono::steady_clock::now()};
  std::lock_guard<std::mutex> lock(g_last_mutex);
  g_last = std::move(failure);
}

std::optional<GameFileFailure> LastGameFileFailure() {
  std::lock_guard<std::mutex> lock(g_last_mutex);
  return g_last;
}

DiscErrorText DescribeDiscError(const std::optional<GameFileFailure>& last,
                                std::chrono::steady_clock::time_point now) {
  DiscErrorText text;
  // The lines are broken by hand: the drawn box does not wrap them.
  text.box = "The game could not read one of its files and will now close.\n\n";
  if (last && now - last->when <= kDiscErrorFileMaxAge) {
    text.box +=
        fmt::format("The last file that could not be {}:\n{}\n\n", Undone(last->kind), last->file);
  } else {
    text.box += "The game does not say which file it was.\n\n";
  }
  text.box +=
      "A game file may be missing or damaged, or the drive it is on\n"
      "may not respond. If this happens again, set the game up again\n"
      "from your own copy. The log has the details.";

  if (last) {
    const auto before = std::chrono::duration_cast<std::chrono::milliseconds>(now - last->when);
    text.log =
        fmt::format("The last game file that could not be {}: {} (status {:08X}, {} ms before)",
                    Undone(last->kind), last->file, last->status, before.count());
  } else {
    text.log = "No game file is known that could not be opened or read";
  }
  return text;
}

DiscErrorNotice ChooseDiscErrorNotice(bool boxes_off, bool sdk_draws) {
  if (boxes_off) {
    return DiscErrorNotice::kLogOnly;
  }
  return sdk_draws ? DiscErrorNotice::kDrawn : DiscErrorNotice::kSystemBox;
}

}  // namespace rex::system
