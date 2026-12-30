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
#include <optional>
#include <string>

#include <catch2/catch_test_macros.hpp>

#include <rex/logging.h>
#include <rex/ppc/context.h>
#include <rex/runtime.h>
#include <rex/system/disc_error.h>
#include <rex/system/kernel_state.h>
#include <rex/system/thread_state.h>
#include <rex/system/xmemory.h>
#include <rex/system/xthread.h>

#include "test_temp_path.h"

extern "C" {
REX_FUNC(__imp__NtOpenFile);
REX_FUNC(__imp__NtReadFile);
REX_FUNC(rexcrt_CreateFileA);
REX_FUNC(rexcrt_ReadFile);
}

namespace fs = std::filesystem;
using namespace std::chrono_literals;
using rex::X_STATUS;
using rex::system::ChooseDiscErrorNotice;
using rex::system::DescribeDiscError;
using rex::system::DiscErrorNotice;
using rex::system::GameFileFailure;
using rex::system::GameFileName;
using rex::system::LastGameFileFailure;
using rex::system::NoteGameFileFailure;
using Kind = rex::system::GameFileFailure::Kind;

namespace {

constexpr uint32_t kGenericRead = 0x80000000;
constexpr uint32_t kSynchronous = 0x20;
constexpr uint32_t kOpenExisting = 3;
constexpr uint32_t kNoHandle = 0xFFFFFFFF;

// The title's side: a page of its memory, and its calls.
class Title {
 public:
  Title() {
    base_ = rex::system::kernel_state()->memory()->virtual_membase();
    page_ = rex::system::kernel_state()->memory()->SystemHeapAlloc(0x1000);
    std::memset(base_ + page_, 0, 0x1000);
  }

  // NtOpenFile; 0 when it fails.
  uint32_t NtOpen(const std::string& path) {
    PutPath(path);
    Put32(kAnsiString, uint32_t(path.size()) << 16 | uint32_t(path.size() + 1));
    Put32(kAnsiString + 4, page_ + kPath);
    Put32(kAttributes, 0);
    Put32(kAttributes + 4, page_ + kAnsiString);
    const uint32_t status = Call(
        __imp__NtOpenFile, {page_ + kHandle, kGenericRead, page_ + kAttributes, 0, kSynchronous});
    return status == 0 ? Get32(kHandle) : 0;
  }
  uint32_t NtRead(uint32_t handle, uint32_t length, uint32_t offset) {
    Put32(kOffset, 0);
    Put32(kOffset + 4, offset);
    return Call(__imp__NtReadFile,
                {handle, 0, 0, 0, page_ + kStatus, page_ + kBuffer, length, page_ + kOffset});
  }

  uint32_t CrtOpen(const std::string& path) {
    PutPath(path);
    return Call(rexcrt_CreateFileA, {page_ + kPath, kGenericRead, 0, 0, kOpenExisting, 0, 0});
  }
  uint32_t CrtRead(uint32_t handle, uint32_t length) {
    return Call(rexcrt_ReadFile, {handle, page_ + kBuffer, length, page_ + kStatus, 0});
  }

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

// A title whose game folder holds "media/short.bin", four bytes long.
void WithTitle(const std::function<void(Title&)>& body) {
  static bool logging = (rex::InitLogging(), true);
  (void)logging;
  const fs::path root = UniqueTempPath("rexglue_disc_error");
  fs::create_directories(root / "media");
  std::ofstream(root / "media" / "short.bin", std::ios::binary) << "four";
  {
    rex::Runtime runtime{root};
    rex::RuntimeConfig config;
    config.tool_mode = true;
    REQUIRE(runtime.Setup(std::move(config)) == 0);
    auto thread = rex::system::object_ref<rex::system::XHostThread>(
        new rex::system::XHostThread(rex::system::kernel_state(), 128 * 1024, 0, [&body]() {
          Title title;
          body(title);
          return 0;
        }));
    REQUIRE(thread->Create() == 0);
    REQUIRE(thread->Wait(0, 0, 0, nullptr) == 0);
  }
  std::error_code ec;
  fs::remove_all(root, ec);
}

void CheckLast(Kind kind, const std::string& file, X_STATUS status) {
  const auto last = LastGameFileFailure();
  REQUIRE(last);
  CHECK(last->kind == kind);
  CHECK(last->file == file);
  CHECK(last->status == status);
}

}  // namespace

TEST_CASE("disc error: a box, or none for a run nobody watches", "[system][disc_error]") {
  CHECK(ChooseDiscErrorNotice(false, true) == DiscErrorNotice::kDrawn);
  CHECK(ChooseDiscErrorNotice(false, false) == DiscErrorNotice::kSystemBox);
  CHECK(ChooseDiscErrorNotice(true, true) == DiscErrorNotice::kLogOnly);
  CHECK(ChooseDiscErrorNotice(true, false) == DiscErrorNotice::kLogOnly);
}

TEST_CASE("disc error: its exit code is no other's", "[system][disc_error]") {
  // 0 and 1 are the usual ones; a port's own are 20 to 23, and 77 and up in tests.
  CHECK(rex::system::kDiscErrorExitCode == 24);
}

TEST_CASE("disc error: what is said", "[system][disc_error]") {
  const auto now = std::chrono::steady_clock::now();
  const std::string advice =
      "A game file may be missing or damaged, or the drive it is on\n"
      "may not respond. If this happens again, set the game up again\n"
      "from your own copy. The log has the details.";

  SECTION("a file could not be opened") {
    const auto text = DescribeDiscError(
        GameFileFailure{Kind::kOpen, "media/song.bin", X_STATUS_NO_SUCH_FILE, now - 12ms}, now);
    CHECK(text.box ==
          "The game could not read one of its files and will now close.\n\n"
          "The last file that could not be opened:\nmedia/song.bin\n\n" +
              advice);
    CHECK(text.log ==
          "The last game file that could not be opened: media/song.bin (status C000000F, 12 ms "
          "before)");
  }
  SECTION("a file could not be read") {
    const auto text = DescribeDiscError(
        GameFileFailure{Kind::kRead, "media/song.bin", X_STATUS_END_OF_FILE, now}, now);
    CHECK(text.box ==
          "The game could not read one of its files and will now close.\n\n"
          "The last file that could not be read:\nmedia/song.bin\n\n" +
              advice);
    CHECK(text.log ==
          "The last game file that could not be read: media/song.bin (status C0000011, 0 ms "
          "before)");
  }
  SECTION("a failure from long ago is in the log only") {
    const auto text = DescribeDiscError(
        GameFileFailure{Kind::kOpen, "media/song.bin", X_STATUS_NO_SUCH_FILE, now - 61s}, now);
    CHECK(text.box ==
          "The game could not read one of its files and will now close.\n\n"
          "The game does not say which file it was.\n\n" +
              advice);
    CHECK(text.log ==
          "The last game file that could not be opened: media/song.bin (status C000000F, 61000 ms "
          "before)");
  }
  SECTION("no file is known") {
    const auto text = DescribeDiscError(std::nullopt, now);
    CHECK(text.box ==
          "The game could not read one of its files and will now close.\n\n"
          "The game does not say which file it was.\n\n" +
              advice);
    CHECK(text.log == "No game file is known that could not be opened or read");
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

TEST_CASE("disc error: the last of the game's own files is kept", "[system][disc_error]") {
  NoteGameFileFailure(Kind::kOpen, "game:\\one.bin", X_STATUS_NO_SUCH_FILE);
  NoteGameFileFailure(Kind::kRead, "game:\\two.bin", X_STATUS_END_OF_FILE);
  CheckLast(Kind::kRead, "two.bin", X_STATUS_END_OF_FILE);

  NoteGameFileFailure(Kind::kOpen, "save:\\none.bin", X_STATUS_NO_SUCH_FILE);
  CheckLast(Kind::kRead, "two.bin", X_STATUS_END_OF_FILE);
}

TEST_CASE("disc error: the title's own calls note the file", "[system][disc_error]") {
  WithTitle([](Title& title) {
    SECTION("NtOpenFile and NtReadFile") {
      CHECK(title.NtOpen("game:\\media\\missing.bin") == 0);
      CheckLast(Kind::kOpen, "media/missing.bin", X_STATUS_NO_SUCH_FILE);

      // What works is not noted.
      const uint32_t file = title.NtOpen("game:\\media\\short.bin");
      REQUIRE(file != 0);
      CHECK(title.NtRead(file, 4, 0) == 0);
      CheckLast(Kind::kOpen, "media/missing.bin", X_STATUS_NO_SUCH_FILE);

      // The file ends sooner than the title thinks.
      CHECK(title.NtRead(file, 4, 4) == X_STATUS_END_OF_FILE);
      CheckLast(Kind::kRead, "media/short.bin", X_STATUS_END_OF_FILE);
    }
    SECTION("the C library's, where a port replaces those") {
      CHECK(title.CrtOpen("game:\\media\\missing.bin") == kNoHandle);
      CheckLast(Kind::kOpen, "media/missing.bin", X_STATUS_NO_SUCH_FILE);

      const uint32_t file = title.CrtOpen("d:\\media\\short.bin");
      REQUIRE(file != kNoHandle);
      CHECK(title.CrtRead(file, 4) == 1);
      CheckLast(Kind::kOpen, "media/missing.bin", X_STATUS_NO_SUCH_FILE);
      CHECK(title.CrtRead(file, 4) == 0);
      CheckLast(Kind::kRead, "media/short.bin", X_STATUS_END_OF_FILE);
    }
  });
}
