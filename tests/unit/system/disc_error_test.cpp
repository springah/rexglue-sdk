/**
 * @file        tests/unit/system/disc_error_test.cpp
 * @brief       What is said when the title cannot read its disc, and which file is named.
 *              No box is shown here, and the title's call itself is not made: it ends the
 *              process.
 *
 * @license     BSD 3-Clause License
 */

#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>

#include <catch2/catch_test_macros.hpp>

#include <rex/filesystem/devices/host_path_device.h>
#include <rex/filesystem/vfs.h>
#include <rex/logging.h>
#include <rex/platform.h>
#include <rex/ppc/context.h>
#include <rex/runtime.h>
#include <rex/system/disc_error.h>
#include <rex/system/kernel_state.h>
#include <rex/system/thread_state.h>
#include <rex/system/xmemory.h>
#include <rex/system/xthread.h>

#include "test_temp_path.h"

#if REX_PLATFORM_WIN32
#include <windows.h>
#endif

extern "C" {
REX_FUNC(__imp__NtOpenFile);
REX_FUNC(__imp__NtReadFile);
REX_FUNC(__imp__NtWriteFile);
REX_FUNC(rexcrt_CreateFileA);
REX_FUNC(rexcrt_ReadFile);
}

namespace fs = std::filesystem;
using namespace std::chrono_literals;
using rex::X_STATUS;
using rex::system::ChooseDiscErrorNotice;
using rex::system::DescribeDiscError;
using rex::system::DiscErrorNotice;
using rex::system::FileNote;
using rex::system::FileNotes;
using rex::system::GameFileName;
using rex::system::JudgeRead;
using rex::system::JudgeWrite;
using rex::system::LastFileNotes;
using rex::system::NoteFile;
using Kind = rex::system::FileNote::Kind;

namespace {

constexpr uint32_t kReadAccess = 0x80000000;
constexpr uint32_t kWriteAccess = 0x40000000;
constexpr uint32_t kSynchronous = 0x20;
constexpr uint32_t kOpenExisting = 3;
constexpr uint32_t kNoHandle = 0xFFFFFFFF;

// The title's side: a page of its memory, and its calls.
class Title {
 public:
  explicit Title(fs::path folder) : root(std::move(folder)) {
    base_ = rex::system::kernel_state()->memory()->virtual_membase();
    page_ = rex::system::kernel_state()->memory()->SystemHeapAlloc(0x1000);
    std::memset(base_ + page_, 0, 0x1000);
  }

  // NtOpenFile; 0 when it fails.
  uint32_t NtOpen(const std::string& path, uint32_t access = kReadAccess) {
    PutPath(path);
    Put32(kAnsiString, uint32_t(path.size()) << 16 | uint32_t(path.size() + 1));
    Put32(kAnsiString + 4, page_ + kPath);
    Put32(kAttributes, 0);
    Put32(kAttributes + 4, page_ + kAnsiString);
    const uint32_t status =
        Call(__imp__NtOpenFile, {page_ + kHandle, access, page_ + kAttributes, 0, kSynchronous});
    return status == 0 ? Get32(kHandle) : 0;
  }
  uint32_t NtRead(uint32_t handle, uint32_t length, uint32_t offset) {
    return Transfer(__imp__NtReadFile, handle, length, offset);
  }
  uint32_t NtWrite(uint32_t handle, uint32_t length, uint32_t offset) {
    return Transfer(__imp__NtWriteFile, handle, length, offset);
  }

  uint32_t CrtOpen(const std::string& path) {
    PutPath(path);
    return Call(rexcrt_CreateFileA, {page_ + kPath, kReadAccess, 0, 0, kOpenExisting, 0, 0});
  }
  uint32_t CrtRead(uint32_t handle, uint32_t length) {
    return Call(rexcrt_ReadFile, {handle, page_ + kBuffer, length, page_ + kStatus, 0});
  }

  const fs::path root;  // the game's folder

 private:
  static constexpr uint32_t kPath = 0x000, kAnsiString = 0x200, kAttributes = 0x210,
                            kHandle = 0x220, kStatus = 0x230, kOffset = 0x240, kBuffer = 0x800;

  void PutPath(const std::string& path) {
    std::memcpy(base_ + page_ + kPath, path.c_str(), path.size() + 1);
  }
  void Put32(uint32_t offset, uint32_t value) {
    for (int i = 0; i < 4; ++i) {
      base_[page_ + offset + i] = uint8_t(value >> (24 - 8 * i));
    }
  }
  uint32_t Get32(uint32_t offset) const {
    const uint8_t* b = base_ + page_ + offset;
    return uint32_t(b[0]) << 24 | uint32_t(b[1]) << 16 | uint32_t(b[2]) << 8 | b[3];
  }
  uint32_t Transfer(PPCFunc* function, uint32_t handle, uint32_t length, uint32_t offset) {
    Put32(kOffset, 0);
    Put32(kOffset + 4, offset);
    return Call(function,
                {handle, 0, 0, 0, page_ + kStatus, page_ + kBuffer, length, page_ + kOffset});
  }
  uint32_t Call(PPCFunc* function, std::initializer_list<uint32_t> args) {
    PPCContext ctx = *rex::runtime::ThreadState::Get()->context();
    ctx.r1.u32 -= 0x100;
    PPCRegister* const registers[8] = {&ctx.r3, &ctx.r4, &ctx.r5, &ctx.r6,
                                       &ctx.r7, &ctx.r8, &ctx.r9, &ctx.r10};
    size_t i = 0;
    for (const uint32_t value : args) {
      registers[i++]->u64 = value;
    }
    function(ctx, base_);
    return ctx.r3.u32;
  }

  uint8_t* base_ = nullptr;
  uint32_t page_ = 0;
};

// A title whose game folder holds "media/four.bin", four bytes long. The notes start with a
// failure and an everyday one of their own, to see what takes whose place.
void WithTitle(const std::function<void(Title&)>& body) {
  static bool logging = (rex::InitLogging(), true);
  (void)logging;
  const fs::path root = UniqueTempPath("rexglue_disc_error");
  fs::create_directories(root / "media");
  std::ofstream(root / "media" / "four.bin", std::ios::binary) << "four";
  {
    rex::Runtime runtime{root};
    rex::RuntimeConfig config;
    config.tool_mode = true;
    REQUIRE(runtime.Setup(std::move(config)) == 0);
    auto thread = rex::system::object_ref<rex::system::XHostThread>(
        new rex::system::XHostThread(rex::system::kernel_state(), 128 * 1024, 0, [&]() {
          NoteFile(Kind::kOpen, "game:\\first failure", X_STATUS_NO_SUCH_FILE);
          NoteFile(Kind::kMissing, "game:\\first everyday", X_STATUS_NO_SUCH_FILE);
          Title title(root);
          body(title);
          return 0;
        }));
    REQUIRE(thread->Create() == 0);
    REQUIRE(thread->Wait(0, 0, 0, nullptr) == 0);
  }
  std::error_code ec;
  fs::remove_all(root, ec);
}

void CheckFailure(Kind kind, const std::string& file) {
  const auto note = LastFileNotes().failure;
  REQUIRE(note);
  CHECK(note->kind == kind);
  CHECK(note->file == file);
}
void CheckEveryday(Kind kind, const std::string& file) {
  const auto note = LastFileNotes().everyday;
  REQUIRE(note);
  CHECK(note->kind == kind);
  CHECK(note->file == file);
}

}  // namespace

TEST_CASE("disc error: a box, or none for a run nobody watches", "[system][disc_error]") {
  CHECK(ChooseDiscErrorNotice(false, true) == DiscErrorNotice::kDrawn);
  CHECK(ChooseDiscErrorNotice(false, false) == DiscErrorNotice::kSystemBox);
  CHECK(ChooseDiscErrorNotice(true, true) == DiscErrorNotice::kLogOnly);
  CHECK(ChooseDiscErrorNotice(true, false) == DiscErrorNotice::kLogOnly);
}

TEST_CASE("disc error: the exit code stays what the ports' texts are written for",
          "[system][disc_error]") {
  CHECK(rex::system::kDiscErrorExitCode == 24);
}

TEST_CASE("disc error: what is said", "[system][disc_error]") {
  const auto now = std::chrono::steady_clock::now();
  const std::string read_advice =
      "It may be damaged or in use by another program, or the drive\n"
      "may not respond. If this happens again, set the game up again\n"
      "from your own copy. The log has the details.";
  const std::string not_known =
      "The game had trouble with one of its files and will now close.\n\n"
      "It does not say which file. One may be missing or damaged, or\n"
      "the drive may be full or not respond. The log has the details.";
  FileNotes notes;

  SECTION("a file that is there could not be opened") {
    notes.failure = FileNote{Kind::kOpen, "media/song.bin", X_STATUS_NO_SUCH_FILE, now - 12ms};
    const auto text = DescribeDiscError(notes, now);
    CHECK(text.box ==
          "The game could not read one of its files and will now close.\n\n"
          "This file could not be opened:\nmedia/song.bin\n\n" +
              read_advice);
    CHECK(text.log ==
          "Last failure: media/song.bin could not be opened (status C000000F, 12 ms before)");
  }
  SECTION("a file could not be read") {
    notes.failure = FileNote{Kind::kRead, "media/song.bin", X_STATUS_END_OF_FILE, now};
    const auto text = DescribeDiscError(notes, now);
    CHECK(text.box ==
          "The game could not read one of its files and will now close.\n\n"
          "This file could not be read:\nmedia/song.bin\n\n" +
              read_advice);
    CHECK(text.log ==
          "Last failure: media/song.bin could not be read (status C0000011, 0 ms before)");
  }
  SECTION("a file could not be written: nothing of reading, or of setting up again") {
    notes.failure = FileNote{Kind::kWrite, "cache:\\song.bin", X_STATUS_END_OF_FILE, now};
    const auto text = DescribeDiscError(notes, now);
    CHECK(text.box ==
          "The game could not write one of its files and will now close.\n\n"
          "The drive may be full or write-protected, or may not respond.\n"
          "The log has the details.");
    CHECK(text.log ==
          "Last failure: cache:\\song.bin could not be written (status C0000011, 0 ms before)");
  }
  SECTION("a failure is named for five seconds, and stays in the log") {
    notes.failure = FileNote{Kind::kRead, "media/song.bin", X_STATUS_END_OF_FILE, now - 5s};
    CHECK(DescribeDiscError(notes, now).box != not_known);
    notes.failure->when = now - 5001ms;
    const auto text = DescribeDiscError(notes, now);
    CHECK(text.box == not_known);
    CHECK(text.log ==
          "Last failure: media/song.bin could not be read (status C0000011, 5001 ms before)");
  }
  SECTION("what a healthy title does too is in the log only") {
    notes.everyday = FileNote{Kind::kMissing, "media/song.bin", X_STATUS_NO_SUCH_FILE, now};
    auto text = DescribeDiscError(notes, now);
    CHECK(text.box == not_known);
    CHECK(text.log ==
          "No failure with a file was seen. Also seen, often harmless: media/song.bin is not there "
          "(status C000000F, 0 ms before)");

    notes.everyday->kind = Kind::kEnd;
    notes.failure = FileNote{Kind::kRead, "media/other.bin", X_STATUS_END_OF_FILE, now - 1s};
    text = DescribeDiscError(notes, now);
    CHECK(text.box.find("media/other.bin") != std::string::npos);
    CHECK(text.box.find("media/song.bin") == std::string::npos);
  }
  SECTION("nothing is known") {
    const auto text = DescribeDiscError(notes, now);
    CHECK(text.box == not_known);
    CHECK(text.log == "No failure with a file was seen");
  }
}

TEST_CASE("disc error: which paths are in the game's folder", "[system][disc_error]") {
  CHECK(GameFileName("game:\\media\\Song.bin") == "media/Song.bin");
  CHECK(GameFileName("GAME:\\media/Song.bin") == "media/Song.bin");
  CHECK(GameFileName("d:\\media\\..\\Song.bin") == "Song.bin");
  CHECK(GameFileName("\\Device\\Harddisk0\\Partition1\\media\\Song.bin") == "media/Song.bin");

  CHECK_FALSE(GameFileName(""));
  CHECK_FALSE(GameFileName("game:"));
  CHECK_FALSE(GameFileName("game:\\"));
  CHECK_FALSE(GameFileName("save:\\Song.bin"));
  CHECK_FALSE(GameFileName("cache:\\Song.bin"));
  CHECK_FALSE(GameFileName("update:\\Song.bin"));
  CHECK_FALSE(GameFileName("\\Device\\Harddisk0\\Partition0"));
  CHECK_FALSE(GameFileName("\\Device\\Harddisk0\\PartitionUpdate\\Song.bin"));
}

TEST_CASE("disc error: which reads and writes failed", "[system][disc_error]") {
  // (status, size of the file, offset, length, bytes that came)
  CHECK_FALSE(JudgeRead(X_STATUS_SUCCESS, 100, 0, 50, 50));
  CHECK_FALSE(JudgeRead(X_STATUS_SUCCESS, 100, 90, 50, 10));
  CHECK_FALSE(JudgeRead(X_STATUS_SUCCESS, 100, 0, 0, 0));
  // The end, as Windows and as other systems tell it; an empty file is all end.
  CHECK(JudgeRead(X_STATUS_END_OF_FILE, 100, 100, 50, 0) == Kind::kEnd);
  CHECK(JudgeRead(X_STATUS_SUCCESS, 100, 100, 50, 0) == Kind::kEnd);
  CHECK(JudgeRead(X_STATUS_END_OF_FILE, 0, 0, 50, 0) == Kind::kEnd);
  // Nothing where the file has something.
  CHECK(JudgeRead(X_STATUS_END_OF_FILE, 100, 99, 50, 0) == Kind::kRead);
  CHECK(JudgeRead(X_STATUS_SUCCESS, 100, 99, 50, 0) == Kind::kRead);
  // Not the drive's doing.
  CHECK_FALSE(JudgeRead(X_STATUS_ACCESS_VIOLATION, 100, 0, 50, 0));
  CHECK_FALSE(JudgeRead(X_STATUS_ACCESS_DENIED, 100, 0, 50, 0));

  CHECK_FALSE(JudgeWrite(X_STATUS_SUCCESS));
  CHECK_FALSE(JudgeWrite(X_STATUS_ACCESS_DENIED));
  CHECK(JudgeWrite(X_STATUS_END_OF_FILE) == Kind::kWrite);
}

TEST_CASE("disc error: an everyday note never takes the place of a failure",
          "[system][disc_error]") {
  NoteFile(Kind::kOpen, "game:\\one.bin", X_STATUS_NO_SUCH_FILE);
  NoteFile(Kind::kRead, "game:\\two.bin", X_STATUS_END_OF_FILE);
  CheckFailure(Kind::kRead, "two.bin");

  NoteFile(Kind::kEnd, "game:\\three.bin", X_STATUS_END_OF_FILE);
  NoteFile(Kind::kMissing, "game:\\four.bin", X_STATUS_NO_SUCH_FILE);
  CheckFailure(Kind::kRead, "two.bin");
  CheckEveryday(Kind::kMissing, "four.bin");

  // Only a write counts outside the game's folder.
  NoteFile(Kind::kRead, "save:\\five.bin", X_STATUS_END_OF_FILE);
  NoteFile(Kind::kMissing, "save:\\five.bin", X_STATUS_NO_SUCH_FILE);
  CheckFailure(Kind::kRead, "two.bin");
  CheckEveryday(Kind::kMissing, "four.bin");
  NoteFile(Kind::kWrite, "save:\\five.bin", X_STATUS_END_OF_FILE);
  CheckFailure(Kind::kWrite, "save:\\five.bin");
}

TEST_CASE("disc error: a healthy title's calls note no failure", "[system][disc_error]") {
  WithTitle([](Title& title) {
#if REX_PLATFORM_WIN32
    constexpr uint32_t kNtAtEnd = X_STATUS_END_OF_FILE;
    constexpr uint32_t kCrtAtEnd = 0;
#else
    constexpr uint32_t kNtAtEnd = X_STATUS_SUCCESS;
    constexpr uint32_t kCrtAtEnd = 1;
#endif
    SECTION("NtOpenFile and NtReadFile") {
      // Files that need not be there, and folders.
      CHECK(title.NtOpen("game:\\media\\missing.bin") == 0);
      CheckEveryday(Kind::kMissing, "media/missing.bin");
      CHECK(title.NtOpen("game:\\nowhere\\missing.bin") == 0);
      CheckEveryday(Kind::kMissing, "nowhere/missing.bin");
      CHECK(title.NtOpen("save:\\missing.bin") == 0);
      CheckEveryday(Kind::kMissing, "nowhere/missing.bin");
      title.NtOpen("game:\\media");

      const uint32_t file = title.NtOpen("game:\\media\\four.bin");
      REQUIRE(file != 0);
      CHECK(title.NtRead(file, 4, 0) == 0);
      CHECK(title.NtRead(file, 8, 2) == 0);
      CheckEveryday(Kind::kMissing, "nowhere/missing.bin");
      CHECK(title.NtRead(file, 4, 4) == kNtAtEnd);
      CheckEveryday(Kind::kEnd, "media/four.bin");
    }
    SECTION("the C library's, where a port replaces those") {
      CHECK(title.CrtOpen("game:\\media\\missing.bin") == kNoHandle);
      CheckEveryday(Kind::kMissing, "media/missing.bin");

      const uint32_t file = title.CrtOpen("d:\\media\\four.bin");
      REQUIRE(file != kNoHandle);
      CHECK(title.CrtRead(file, 4) == 1);
      CheckEveryday(Kind::kMissing, "media/missing.bin");
      CHECK(title.CrtRead(file, 4) == kCrtAtEnd);
      CheckEveryday(Kind::kEnd, "media/four.bin");
    }
    CheckFailure(Kind::kOpen, "first failure");
  });
}

TEST_CASE("disc error: a file that is shorter than it was counts as a failure",
          "[system][disc_error]") {
  WithTitle([](Title& title) {
    const uint32_t file = title.NtOpen("game:\\media\\four.bin");
    REQUIRE(file != 0);
    fs::resize_file(title.root / "media" / "four.bin", 1);
    title.NtRead(file, 2, 2);
    CheckFailure(Kind::kRead, "media/four.bin");
    CheckEveryday(Kind::kMissing, "first everyday");
  });
}

#if REX_PLATFORM_WIN32
// Another program that keeps the file to itself. Elsewhere there is no such thing.
TEST_CASE("disc error: what the host refuses counts as a failure", "[system][disc_error]") {
  WithTitle([](Title& title) {
    const auto hold = [](const fs::path& file, DWORD share) {
      const HANDLE handle = ::CreateFileW(file.c_str(), GENERIC_READ | GENERIC_WRITE, share,
                                          nullptr, OPEN_EXISTING, 0, nullptr);
      REQUIRE(handle != INVALID_HANDLE_VALUE);
      return handle;
    };
    SECTION("to open") {
      const HANDLE held = hold(title.root / "media" / "four.bin", 0);
      CHECK(title.NtOpen("game:\\media\\four.bin") == 0);
      CheckFailure(Kind::kOpen, "media/four.bin");
      NoteFile(Kind::kOpen, "game:\\first failure", X_STATUS_NO_SUCH_FILE);
      CHECK(title.CrtOpen("game:\\media\\four.bin") == kNoHandle);
      CheckFailure(Kind::kOpen, "media/four.bin");
      ::CloseHandle(held);
    }
    SECTION("to read") {
      const uint32_t file = title.NtOpen("game:\\media\\four.bin");
      REQUIRE(file != 0);
      const HANDLE held =
          hold(title.root / "media" / "four.bin", FILE_SHARE_READ | FILE_SHARE_WRITE);
      REQUIRE(::LockFile(held, 0, 0, 4, 0));
      CHECK(title.NtRead(file, 4, 0) != 0);
      CheckFailure(Kind::kRead, "media/four.bin");
      ::CloseHandle(held);
    }
    SECTION("to write") {
      const fs::path folder = title.root / "cache";
      fs::create_directories(folder);
      std::ofstream(folder / "five.bin", std::ios::binary) << "five.";
      auto device = std::make_unique<rex::filesystem::HostPathDevice>("\\TestCache", folder, false);
      REQUIRE(device->Initialize());
      auto* files = rex::system::kernel_state()->file_system();
      REQUIRE(files->RegisterDevice(std::move(device)));

      const uint32_t file = title.NtOpen("\\TestCache\\five.bin", kReadAccess | kWriteAccess);
      REQUIRE(file != 0);
      CHECK(title.NtWrite(file, 4, 0) == 0);
      CheckFailure(Kind::kOpen, "first failure");
      const HANDLE held = hold(folder / "five.bin", FILE_SHARE_READ | FILE_SHARE_WRITE);
      REQUIRE(::LockFile(held, 0, 0, 5, 0));
      CHECK(title.NtWrite(file, 4, 0) != 0);
      CheckFailure(Kind::kWrite, "\\TestCache\\five.bin");
      ::CloseHandle(held);
    }
    CheckEveryday(Kind::kMissing, "first everyday");
  });
}
#endif
