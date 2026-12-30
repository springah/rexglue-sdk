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

#include <rex/filesystem/entry.h>
#include <rex/filesystem/vfs.h>
#include <rex/string/utf8.h>

namespace rex::system {

namespace {

std::mutex g_notes_mutex;
FileNotes g_notes;

const char* InWords(FileNote::Kind kind) {
  switch (kind) {
    case FileNote::Kind::kOpen:
      return "could not be opened";
    case FileNote::Kind::kRead:
      return "could not be read";
    case FileNote::Kind::kWrite:
      return "could not be written";
    case FileNote::Kind::kMissing:
      return "is not there";
    case FileNote::Kind::kEnd:
      return "was read on at its end";
  }
  return "";
}

std::string ForLog(const FileNote& note, std::chrono::steady_clock::time_point now) {
  const auto before = std::chrono::duration_cast<std::chrono::milliseconds>(now - note.when);
  return fmt::format("{} {} (status {:08X}, {} ms before)", note.file, InWords(note.kind),
                     note.status, before.count());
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

std::optional<FileNote::Kind> JudgeRead(X_STATUS status, uint64_t file_size, uint64_t offset,
                                        size_t length, size_t bytes_read) {
  // "End of file" is also what the file devices say to any read the host refused.
  const bool nothing_came = length != 0 && bytes_read == 0 &&
                            (status == X_STATUS_SUCCESS || status == X_STATUS_END_OF_FILE);
  if (!nothing_came) {
    return std::nullopt;
  }
  return offset < file_size ? FileNote::Kind::kRead : FileNote::Kind::kEnd;
}

std::optional<FileNote::Kind> JudgeWrite(X_STATUS status) {
  // What the file devices say to a write the host refused.
  return status == X_STATUS_END_OF_FILE ? std::optional(FileNote::Kind::kWrite) : std::nullopt;
}

void NoteFile(FileNote::Kind kind, std::string_view guest_path, X_STATUS status) {
  std::optional<std::string> file = GameFileName(guest_path);
  if (!file) {
    if (kind != FileNote::Kind::kWrite) {
      return;
    }
    file = std::string(guest_path);
  }
  const bool everyday = kind == FileNote::Kind::kMissing || kind == FileNote::Kind::kEnd;
  FileNote note{kind, std::move(*file), status, std::chrono::steady_clock::now()};
  std::lock_guard<std::mutex> lock(g_notes_mutex);
  (everyday ? g_notes.everyday : g_notes.failure) = std::move(note);
}

void NoteFailedOpen(rex::filesystem::VirtualFileSystem& file_system, std::string_view guest_path,
                    X_STATUS status) {
  // The one status for "not there" and for "the host does not open it". Any other is the
  // runtime's own answer to what was asked: a folder, a file that must not exist yet, a
  // write to the disc.
  if (status != X_STATUS_NO_SUCH_FILE || !GameFileName(guest_path)) {
    return;
  }
  // As VirtualFileSystem::OpenFile looks for it. (ResolvePath for the whole path would list
  // the folder again.)
  const std::string path = rex::string::utf8_fix_path_separators(guest_path, U'\\');
  auto* folder = file_system.ResolvePath(rex::string::utf8_find_base_guest_path(path));
  auto* entry =
      folder ? folder->GetChild(rex::string::utf8_find_name_from_guest_path(path)) : nullptr;
  if (!entry) {
    NoteFile(FileNote::Kind::kMissing, guest_path, status);
  } else if (!(entry->attributes() & rex::filesystem::kFileAttributeDirectory)) {
    NoteFile(FileNote::Kind::kOpen, guest_path, status);
  }
}

FileNotes LastFileNotes() {
  std::lock_guard<std::mutex> lock(g_notes_mutex);
  return g_notes;
}

DiscErrorText DescribeDiscError(const FileNotes& notes, std::chrono::steady_clock::time_point now) {
  DiscErrorText text;
  // The lines are broken by hand: the drawn box does not wrap them.
  const bool known = notes.failure && now - notes.failure->when <= kDiscErrorMaxAge;
  if (known && notes.failure->kind == FileNote::Kind::kWrite) {
    text.box =
        "The game could not write one of its files and will now close.\n\n"
        "The drive may be full or write-protected, or may not respond.\n"
        "The log has the details.";
  } else if (known) {
    text.box = fmt::format(
        "The game could not read one of its files and will now close.\n\n"
        "This file {}:\n{}\n\n"
        "It may be damaged or in use by another program, or the drive\n"
        "may not respond. If this happens again, set the game up again\n"
        "from your own copy. The log has the details.",
        InWords(notes.failure->kind), notes.failure->file);
  } else {
    text.box =
        "The game had trouble with one of its files and will now close.\n\n"
        "It does not say which file. One may be missing or damaged, or\n"
        "the drive may be full or not respond. The log has the details.";
  }

  text.log = notes.failure ? "Last failure: " + ForLog(*notes.failure, now)
                           : std::string("No failure with a file was seen");
  if (notes.everyday) {
    text.log += ". Also seen, often harmless: " + ForLog(*notes.everyday, now);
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
