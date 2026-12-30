/**
 * A title creates a save where there is one already (XamContentCreateEx, called the way
 * recompiled code calls it), with the old one in use by another program or not.
 */

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <thread>

#include <catch2/catch_test_macros.hpp>

#include <rex/filesystem/vfs.h>
#include <rex/logging.h>
#include <rex/platform.h>
#include <rex/ppc/context.h>
#include <rex/runtime.h>
#include <rex/system/kernel_state.h>
#include <rex/system/thread_state.h>
#include <rex/system/user_module.h>
#include <rex/system/xam/content_manager.h>
#include <rex/system/xam/user_profile.h>
#include <rex/system/xfile.h>
#include <rex/system/xmemory.h>
#include <rex/system/xthread.h>
#include <rex/thread/mutex.h>

#if REX_PLATFORM_WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

extern "C" {
REX_FUNC(__imp__XamContentCreateEx);
REX_FUNC(__imp__XamContentClose);
}

namespace fs = std::filesystem;
using rex::X_RESULT;
using rex::system::kernel_state;
using rex::system::xam::XCONTENT_AGGREGATE_DATA;
using rex::system::xam::XCONTENT_DATA;

namespace {

constexpr uint32_t kCreateNew = 1;
constexpr uint32_t kCreateAlways = 2;
constexpr uint32_t kOpenExisting = 3;
constexpr uint32_t kTruncateExisting = 5;
constexpr uint32_t kCreated = 1;
constexpr uint32_t kOpened = 2;

// The smallest program the kernel takes for a title: an ELF header with an entry point and
// nothing to load. Its title id is 0.
std::array<uint8_t, 84> TinyTitle() {
  std::array<uint8_t, 84> elf{0x7F, 'E', 'L', 'F', 1, 2, 1};
  elf[17] = 2;     // executable
  elf[19] = 20;    // PowerPC
  elf[24] = 0x82;  // entry point
  elf[31] = 52;    // program headers, of which there are none
  elf[41] = 52;    // size of this header
  elf[43] = 32;    // size of a program header
  return elf;
}

class Title {
 public:
  explicit Title(fs::path root) : root_(std::move(root)) {
    base_ = kernel_state()->memory()->virtual_membase();
    page_ = kernel_state()->memory()->SystemHeapAlloc(0x1000);
    std::memset(base_ + page_, 0, 0x1000);
    auto* content = new (base_ + page_) XCONTENT_DATA();
    content->device_id = 1;
    content->content_type = rex::system::XContentType::kSavedGame;
    content->set_display_name(u"Save");
    content->set_file_name("save");
  }

  // Returns the result; `disposition` is what the title is told was done.
  uint32_t Create(const char* root_name, uint32_t flags) {
    PutName(root_name);
    std::memset(base_ + page_ + kDisposition, 0, 4);
    const uint32_t result =
        Call(__imp__XamContentCreateEx,
             {0, page_ + kName, page_, flags, page_ + kDisposition, 0, 0, 0}, 0);
    disposition = base_[page_ + kDisposition + 3];
    return result;
  }

  uint32_t Close(const char* root_name) {
    PutName(root_name);
    return Call(__imp__XamContentClose, {page_ + kName, 0, 0, 0, 0, 0, 0, 0}, 0);
  }

  const fs::path& root() const { return root_; }
  uint64_t xuid() const { return kernel_state()->user_profile()->xuid(); }
  fs::path parent() const {
    char xuid[17];
    std::snprintf(xuid, sizeof(xuid), "%016llX",
                  static_cast<unsigned long long>(kernel_state()->user_profile()->xuid()));
    return root_ / xuid / "00000000";
  }
  fs::path save() const { return parent() / "00000001" / "save"; }

  size_t listed() const {
    return kernel_state()
        ->content_manager()
        ->ListContent(1, kernel_state()->user_profile()->xuid(),
                      rex::system::XContentType::kSavedGame)
        .size();
  }

  uint32_t disposition = 0;

 private:
  static constexpr uint32_t kName = 0x400;
  static constexpr uint32_t kDisposition = 0x500;

  void PutName(const char* name) {
    std::memcpy(base_ + page_ + kName, name, std::strlen(name) + 1);
  }

  uint32_t Call(PPCFunc* function, const std::array<uint32_t, 8>& args, uint32_t overlapped) {
    PPCContext ctx = *rex::runtime::ThreadState::Get()->context();
    ctx.r1.u32 -= 0x100;
    PPCRegister* const registers[8] = {&ctx.r3, &ctx.r4, &ctx.r5, &ctx.r6,
                                       &ctx.r7, &ctx.r8, &ctx.r9, &ctx.r10};
    for (size_t i = 0; i < args.size(); ++i) {
      registers[i]->u64 = args[i];
    }
    std::memcpy(base_ + ctx.r1.u32 + 84, &overlapped, 4);
    function(ctx, base_);
    return ctx.r3.u32;
  }

  fs::path root_;
  uint8_t* base_ = nullptr;
  uint32_t page_ = 0;
};

// The title's save, for the content manager's own calls.
XCONTENT_AGGREGATE_DATA SaveData() {
  XCONTENT_AGGREGATE_DATA data{};
  data.content_type = rex::system::XContentType::kSavedGame;
  data.set_file_name("save");
  data.title_id = 0;
  return data;
}

void Put(const fs::path& file, const std::string& text) {
  std::ofstream(file, std::ios::binary) << text;
}

std::string Get(const fs::path& file) {
  std::ifstream in(file, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), {}};
}

// A title with a save of three files, "one", "two" and "three", not mounted.
void WithOldSave(const std::function<void(Title&)>& body) {
  static bool logging = (rex::InitLogging(), true);
  (void)logging;
#if REX_PLATFORM_WIN32
  const auto process = std::to_string(::GetCurrentProcessId());
#else
  const auto process = std::to_string(::getpid());
#endif
  static int counter = 0;
  const fs::path root = fs::temp_directory_path() /
                        ("rexglue_content_create_" + process + "_" + std::to_string(counter++));
  fs::create_directories(root);
  {
    rex::Runtime runtime{fs::path{}, root};
    rex::RuntimeConfig config;
    config.tool_mode = true;
    REQUIRE(runtime.Setup(std::move(config)) == 0);
    auto module = rex::system::object_ref<rex::system::UserModule>(
        new rex::system::UserModule(kernel_state()));
    const auto elf = TinyTitle();
    REQUIRE(module->LoadFromMemory(elf.data(), elf.size()) == 0);
    kernel_state()->SetExecutableModule(module);

    auto thread = rex::system::object_ref<rex::system::XHostThread>(
        new rex::system::XHostThread(kernel_state(), 128 * 1024, 0, [&]() {
          Title title(root);
          CHECK(title.Create("save", kCreateNew) == X_ERROR_SUCCESS);
          CHECK(title.disposition == kCreated);
          for (const char* name : {"one", "two", "three"}) {
            Put(title.save() / name, std::string("old ") + name);
          }
          CHECK(title.Close("save") == X_ERROR_SUCCESS);
          body(title);
          return 0;
        }));
    REQUIRE(thread->Create() == 0);
    REQUIRE(thread->Wait(0, 0, 0, nullptr) == 0);
  }
  std::error_code ec;
  fs::remove_all(root, ec);
}

#if REX_PLATFORM_WIN32
// Another program that reads a file and lets others do what `share` says.
HANDLE Hold(const fs::path& file, DWORD share) {
  const HANDLE handle =
      ::CreateFileW(file.c_str(), GENERIC_READ, share, nullptr, OPEN_EXISTING, 0, nullptr);
  REQUIRE(handle != INVALID_HANDLE_VALUE);
  return handle;
}
#endif

void CheckOldSaveIsWhole(const Title& title) {
  for (const char* name : {"one", "two", "three"}) {
    CHECK(Get(title.save() / name) == std::string("old ") + name);
  }
}

}  // namespace

TEST_CASE("xam content: creating over a save replaces it", "[xam][content]") {
  for (const uint32_t flags : {kCreateAlways, kTruncateExisting}) {
    WithOldSave([flags](Title& title) {
      CHECK(title.Create("save", flags) == X_ERROR_SUCCESS);
      CHECK(title.disposition == kCreated);
      CHECK(fs::is_directory(title.save()));
      CHECK(fs::is_empty(title.save()));
      CHECK(title.listed() == 1);
      CHECK(title.Close("save") == X_ERROR_SUCCESS);
    });
  }
}

TEST_CASE("xam content: files the title left open do not keep the old save", "[xam][content]") {
  WithOldSave([](Title& title) {
    REQUIRE(title.Create("save", 3) == X_ERROR_SUCCESS);
    rex::filesystem::File* file = nullptr;
    auto action = rex::filesystem::FileAction::kDoesNotExist;
    REQUIRE(kernel_state()->file_system()->OpenFile(
                nullptr, "save:\\two", rex::filesystem::FileDisposition::kOpen,
                rex::filesystem::FileAccess::kGenericRead, false, true, &file, &action) == 0);
    // Only the title's handle holds it.
    rex::system::object_ref<rex::system::XFile>(new rex::system::XFile(kernel_state(), file, true));

    CHECK(title.Create("save", kCreateAlways) == X_ERROR_SUCCESS);
    CHECK(title.disposition == kCreated);
    CHECK(fs::is_empty(title.save()));
    CHECK(title.Close("save") == X_ERROR_SUCCESS);
  });
}

TEST_CASE("xam content: a save set aside comes back, or is deleted", "[xam][content]") {
  WithOldSave([](Title& title) {
    auto& manager = *kernel_state()->content_manager();
    const uint64_t xuid = title.xuid();
    const XCONTENT_AGGREGATE_DATA data = SaveData();
    const fs::path replaced = title.parent() / "Replaced";

    // The new one could not be made.
    REQUIRE(manager.SetContentAside(xuid, data));
    CHECK_FALSE(fs::exists(title.save()));
    CHECK(title.listed() == 0);
    manager.RestoreContentSetAside(xuid, data);
    CheckOldSaveIsWhole(title);
    CHECK(title.listed() == 1);

    // One that could not be deleted last time goes with the next.
    fs::create_directories(replaced / "Deleted" / "00000001" / "save" / "1");
    Put(replaced / "Deleted" / "00000001" / "save" / "1" / "older", "older");
    CHECK(title.Create("save", kCreateAlways) == X_ERROR_SUCCESS);
    CHECK(title.disposition == kCreated);
    CHECK(fs::is_empty(title.save()));
    CHECK_FALSE(fs::exists(replaced));
    CHECK(title.Close("save") == X_ERROR_SUCCESS);
  });
}

TEST_CASE("xam content: a save that was set aside when the title ended comes back",
          "[xam][content]") {
  // The title ends without warning: whoever set the save aside is gone, and with it what it knew.
  const auto set_aside_and_end = [](const Title& title) {
    rex::system::xam::ContentManager before(kernel_state(), title.root());
    REQUIRE(before.SetContentAside(title.xuid(), SaveData()));
    REQUIRE_FALSE(fs::exists(title.save()));
  };
  SECTION("no save is in its place, and the title lists its saves") {
    WithOldSave([&](Title& title) {
      set_aside_and_end(title);
      CHECK(title.listed() == 1);
      CheckOldSaveIsWhole(title);
      CHECK_FALSE(fs::exists(title.parent() / "Replaced"));
    });
  }
  SECTION("no save is in its place, and the title opens it") {
    WithOldSave([&](Title& title) {
      set_aside_and_end(title);
      CHECK(title.Create("save", kOpenExisting) == X_ERROR_SUCCESS);
      CHECK(title.disposition == kOpened);
      CheckOldSaveIsWhole(title);
      CHECK(title.Close("save") == X_ERROR_SUCCESS);
    });
  }
  SECTION("the new folder was made, and nothing written to it") {
    WithOldSave([&](Title& title) {
      set_aside_and_end(title);
      fs::create_directories(title.save());
      CHECK(title.listed() == 1);
      CheckOldSaveIsWhole(title);
    });
  }
  SECTION("a new save is in its place") {
    WithOldSave([&](Title& title) {
      set_aside_and_end(title);
      fs::create_directories(title.save());
      Put(title.save() / "one", "new one");
      const fs::path waiting = title.parent() / "Replaced" / "Waiting" / "00000001" / "save" / "1";
      const auto old_save_waits = [&] {
        CHECK(Get(waiting / "one") == "old one");
        CHECK(Get(waiting / "two") == "old two");
        CHECK(Get(waiting / "three") == "old three");
      };

      // It is not put over it.
      CHECK(title.listed() == 1);
      CHECK(Get(title.save() / "one") == "new one");
      CHECK_FALSE(fs::exists(title.save() / "two"));
      old_save_waits();

      // Nor deleted when the new one is replaced in its turn.
      CHECK(title.Create("save", kCreateAlways) == X_ERROR_SUCCESS);
      CHECK(title.disposition == kCreated);
      CHECK(title.listed() == 1);
      CHECK(fs::is_empty(title.save()));
      CHECK(title.Close("save") == X_ERROR_SUCCESS);
      old_save_waits();
      CHECK_FALSE(fs::exists(waiting.parent_path() / "2"));
      CHECK_FALSE(fs::exists(title.parent() / "Replaced" / "Deleted"));
    });
  }
}

#if REX_PLATFORM_WIN32
// Elsewhere a file in use can be deleted, and its folder moved.
TEST_CASE("xam content: a save with a file in use is not lost, and can be saved to",
          "[xam][content]") {
  // Held by a program that does not let others delete it.
  for (const uint32_t flags : {kCreateAlways, kTruncateExisting}) {
    WithOldSave([flags](Title& title) {
      const HANDLE held = Hold(title.save() / "two", FILE_SHARE_READ | FILE_SHARE_WRITE);
      CHECK(title.Create("save", flags) == X_ERROR_SUCCESS);
      CHECK(title.disposition == kOpened);
      CheckOldSaveIsWhole(title);
      CHECK_FALSE(fs::exists(title.parent() / "Replaced"));
      // The title can write its new save.
      Put(title.save() / "two", "new two");
      CHECK(Get(title.save() / "two") == "new two");
      CHECK(title.listed() == 1);
      ::CloseHandle(held);
      CHECK(title.Close("save") == X_ERROR_SUCCESS);

      // The next one replaces it.
      CHECK(title.Create("save", flags) == X_ERROR_SUCCESS);
      CHECK(title.disposition == kCreated);
      CHECK(fs::is_empty(title.save()));
      CHECK(title.Close("save") == X_ERROR_SUCCESS);
    });
  }
}

TEST_CASE("xam content: a file in use that may be deleted does not keep the old save",
          "[xam][content]") {
  // The folder cannot be moved, but everything in it can be deleted.
  for (const uint32_t flags : {kCreateAlways, kTruncateExisting}) {
    WithOldSave([flags](Title& title) {
      const HANDLE held =
          Hold(title.save() / "two", FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE);
      CHECK(title.Create("save", flags) == X_ERROR_SUCCESS);
      CHECK(title.disposition == kCreated);
      CHECK(fs::is_empty(title.save()));
      CHECK(title.listed() == 1);
      CHECK(title.Close("save") == X_ERROR_SUCCESS);
      ::CloseHandle(held);
      CHECK_FALSE(fs::exists(title.parent() / "Replaced"));
    });
  }
}

TEST_CASE("xam content: a save that could not be moved back comes back later", "[xam][content]") {
  WithOldSave([](Title& title) {
    auto& manager = *kernel_state()->content_manager();
    REQUIRE(manager.SetContentAside(title.xuid(), SaveData()));
    // The new folder cannot be cleared away.
    fs::create_directories(title.save());
    Put(title.save() / "stray", "stray");
    const HANDLE held = Hold(title.save() / "stray", FILE_SHARE_READ | FILE_SHARE_WRITE);
    manager.RestoreContentSetAside(title.xuid(), SaveData());
    CHECK_FALSE(fs::exists(title.save() / "one"));

    ::CloseHandle(held);
    fs::remove_all(title.save());
    CHECK(title.listed() == 1);
    CheckOldSaveIsWhole(title);
  });
}

TEST_CASE("xam content: a file in use for a moment does not keep the old save", "[xam][content]") {
  WithOldSave([](Title& title) {
    const HANDLE held = Hold(title.save() / "two", FILE_SHARE_READ | FILE_SHARE_WRITE);
    const auto start = std::chrono::steady_clock::now();
    std::chrono::steady_clock::duration held_for{};
    std::thread lets_go([&] {
      std::this_thread::sleep_for(std::chrono::milliseconds(30));
      ::CloseHandle(held);
      held_for = std::chrono::steady_clock::now() - start;
    });
    CHECK(title.Create("save", kCreateAlways) == X_ERROR_SUCCESS);
    lets_go.join();
    if (held_for < std::chrono::milliseconds(100)) {
      CHECK(title.disposition == kCreated);
      CHECK(fs::is_empty(title.save()));
    } else {
      WARN("the PC is too busy: the file was held for longer than a moment");
    }
    CHECK(title.Close("save") == X_ERROR_SUCCESS);
  });
}
#endif

TEST_CASE("xam content: a save that can never be moved is replaced all the same",
          "[xam][content]") {
  // Stands in for saves on another drive where there is none: the move fails each time, though for
  // another reason, and deleting works.
  WithOldSave([](Title& title) {
    Put(title.parent() / "Replaced", "not a folder");
    CHECK(title.Create("save", kCreateAlways) == X_ERROR_SUCCESS);
    CHECK(title.disposition == kCreated);
    CHECK(fs::is_empty(title.save()));
    CHECK(title.Close("save") == X_ERROR_SUCCESS);
    CHECK(Get(title.parent() / "Replaced") == "not a folder");
  });
}

TEST_CASE("xam content: a save on another drive is replaced all the same", "[xam][content]") {
  const char* other_drive = std::getenv("REX_TEST_OTHER_DRIVE");
  if (!other_drive) {
    SKIP("needs REX_TEST_OTHER_DRIVE, a folder on another drive than the temp folder");
  }
  WithOldSave([other_drive](Title& title) {
    const fs::path type = title.save().parent_path();
    const fs::path other = fs::path(other_drive) / "rexglue_content_create_other_drive";
    fs::copy(type, other, fs::copy_options::recursive);
    fs::remove_all(type);
    fs::create_directory_symlink(other, type);
    CheckOldSaveIsWhole(title);
    std::error_code ec;
    fs::rename(title.save(), title.parent() / "moved", ec);
    CHECK(ec);

    CHECK(title.Create("save", kCreateAlways) == X_ERROR_SUCCESS);
    CHECK(title.disposition == kCreated);
    CHECK(fs::is_empty(title.save()));
    CHECK(title.Close("save") == X_ERROR_SUCCESS);
    fs::remove(type);
    fs::remove_all(other);
  });
}

TEST_CASE("xam content: whether a save is open is asked under the lock", "[xam][content]") {
  WithOldSave([](Title&) {
    std::atomic<bool> answered = false;
    std::thread asks;
    {
      const auto lock = rex::thread::global_critical_region::AcquireDirect();
      asks = std::thread([&] {
        XCONTENT_AGGREGATE_DATA data{};
        kernel_state()->content_manager()->IsContentOpen(data);
        answered = true;
      });
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
      CHECK_FALSE(answered);
    }
    asks.join();
    CHECK(answered);
  });
}

TEST_CASE("xam content: a save that is open under another name is left alone", "[xam][content]") {
  WithOldSave([](Title& title) {
    REQUIRE(title.Create("first", 3) == X_ERROR_SUCCESS);
    CHECK(title.Create("second", kCreateAlways) == X_ERROR_ACCESS_DENIED);
    CheckOldSaveIsWhole(title);
    CHECK(title.Close("first") == X_ERROR_SUCCESS);
  });
}
