#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <rex/filesystem.h>
#include <rex/filesystem/devices/host_path_device.h>
#include <rex/filesystem/devices/host_path_entry.h>
#include <rex/filesystem/entry.h>
#include <rex/filesystem/vfs.h>
#include <rex/platform.h>
#include <rex/system/xam/content_manager.h>

#if REX_PLATFORM_WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

using rex::X_RESULT;
using rex::X_STATUS;
using rex::filesystem::FileAccess;
using rex::filesystem::FileAction;
using rex::filesystem::FileDisposition;
using rex::filesystem::HostPathDevice;
using rex::filesystem::HostPathEntry;
using rex::filesystem::VirtualFileSystem;

namespace {

constexpr std::string_view kMountPath = "\\TestStore";
constexpr std::string_view kSymlink = "test:";
constexpr std::string_view kGuestPath = "test:\\savegame.dat";
constexpr std::string_view kOriginal = "AAAA";

class ScopedStore {
 public:
  explicit ScopedStore(std::chrono::hours age = std::chrono::hours(0),
                       std::string_view contents = kOriginal) {
    // By the process: ctest may run several of these tests at a time, each in one of its own.
#if REX_PLATFORM_WIN32
    const auto process = std::to_string(::GetCurrentProcessId());
#else
    const auto process = std::to_string(::getpid());
#endif
    root_ = std::filesystem::temp_directory_path() /
            ("rexglue_vfs_overwrite_" + process + "_" + std::to_string(counter_++));
    std::error_code ec;
    std::filesystem::remove_all(root_, ec);
    std::filesystem::create_directories(root_, ec);

    FILE* file = rex::filesystem::OpenFile(host_path(), "wb");
    REQUIRE(file != nullptr);
    fwrite(contents.data(), 1, contents.size(), file);
    fclose(file);
    if (age.count()) {
      std::filesystem::last_write_time(host_path(),
                                       std::filesystem::file_time_type::clock::now() - age);
    }

    auto device = std::make_unique<HostPathDevice>(kMountPath, root_, false, true);
    REQUIRE(device->Initialize());
    REQUIRE(vfs_.RegisterDevice(std::move(device)));
    REQUIRE(vfs_.RegisterSymbolicLink(kSymlink, kMountPath));
  }

  ~ScopedStore() {
    std::error_code ec;
    std::filesystem::remove_all(root_, ec);
  }

  VirtualFileSystem& vfs() { return vfs_; }

  std::filesystem::path host_path() const { return root_ / "savegame.dat"; }

 private:
  static int counter_;
  std::filesystem::path root_;
  VirtualFileSystem vfs_;
};

int ScopedStore::counter_ = 0;

}  // namespace

TEST_CASE("VFS overwrite truncates in place instead of deleting", "[filesystem][vfs]") {
  ScopedStore store;

  rex::filesystem::File* reader = nullptr;
  FileAction action = FileAction::kDoesNotExist;
  REQUIRE(store.vfs().OpenFile(nullptr, kGuestPath, FileDisposition::kOpen,
                               FileAccess::kGenericRead, false, true, &reader,
                               &action) == X_STATUS_SUCCESS);
  REQUIRE(reader != nullptr);
  CHECK(action == FileAction::kOpened);

  rex::filesystem::File* writer = nullptr;
  REQUIRE(store.vfs().OpenFile(nullptr, kGuestPath, FileDisposition::kOverwriteIf,
                               FileAccess::kGenericWrite, false, true, &writer,
                               &action) == X_STATUS_SUCCESS);
  REQUIRE(writer != nullptr);
  CHECK(action == FileAction::kOverwritten);
  CHECK(std::filesystem::file_size(store.host_path()) == 0);

  const std::array<uint8_t, 1> payload{'B'};
  size_t written = 0;
  REQUIRE(writer->WriteSync(std::span<const uint8_t>(payload), 0, &written) == X_STATUS_SUCCESS);
  CHECK(written == payload.size());

  std::array<uint8_t, 8> buffer{};
  size_t read = 0;
  CHECK(reader->ReadSync(std::span<uint8_t>(buffer), 0, &read) == X_STATUS_SUCCESS);
  CHECK(read == payload.size());
  CHECK(buffer[0] == 'B');

  writer->Destroy();
  reader->Destroy();

  CHECK(std::filesystem::exists(store.host_path()));
  CHECK(std::filesystem::file_size(store.host_path()) == payload.size());
}

TEST_CASE("VFS overwrite of a file held open by a reader keeps the file", "[filesystem][vfs]") {
  ScopedStore store;

  rex::filesystem::File* reader = nullptr;
  FileAction action = FileAction::kDoesNotExist;
  REQUIRE(store.vfs().OpenFile(nullptr, kGuestPath, FileDisposition::kOpen,
                               FileAccess::kGenericRead, false, true, &reader,
                               &action) == X_STATUS_SUCCESS);

  rex::filesystem::File* writer = nullptr;
  REQUIRE(store.vfs().OpenFile(nullptr, kGuestPath, FileDisposition::kSuperscede,
                               FileAccess::kGenericWrite, false, true, &writer,
                               &action) == X_STATUS_SUCCESS);
  CHECK(action == FileAction::kSuperseded);

  writer->Destroy();
  reader->Destroy();

  CHECK(std::filesystem::exists(store.host_path()));
}

TEST_CASE("VFS overwrite gives the file fresh dates", "[filesystem][vfs]") {
  // Written to long ago; one that was empty already gets them too.
  const std::string_view contents = GENERATE(kOriginal, std::string_view());
  ScopedStore store(std::chrono::hours(24 * 365), contents);
  auto* entry = store.vfs().ResolvePath(kGuestPath);
  REQUIRE(entry != nullptr);
  const uint64_t before = entry->write_timestamp();

  rex::filesystem::File* writer = nullptr;
  FileAction action = FileAction::kDoesNotExist;
  REQUIRE(store.vfs().OpenFile(nullptr, kGuestPath, FileDisposition::kOverwriteIf,
                               FileAccess::kGenericWrite, false, true, &writer,
                               &action) == X_STATUS_SUCCESS);
  writer->Destroy();

  entry = store.vfs().ResolvePath(kGuestPath);
  REQUIRE(entry != nullptr);
  CHECK(entry->size() == 0);
  // 100 ns units; more than 300 days.
  CHECK(entry->write_timestamp() > before + 300ull * 24 * 3600 * 10'000'000);
}

TEST_CASE("VFS overwrite does not empty a file put in place of the title's", "[filesystem][vfs]") {
  ScopedStore store;
  const auto own = store.host_path().parent_path() / "own.dat";
  FILE* file = rex::filesystem::OpenFile(own, "wb");
  REQUIRE(file != nullptr);
  fwrite("mine", 1, 4, file);
  fclose(file);
  auto* entry = dynamic_cast<HostPathEntry*>(store.vfs().ResolvePath(kGuestPath));
  REQUIRE(entry != nullptr);
  REQUIRE(entry->RedirectToHostFile(own));

  rex::filesystem::File* writer = nullptr;
  FileAction action = FileAction::kDoesNotExist;
  REQUIRE(store.vfs().OpenFile(nullptr, kGuestPath, FileDisposition::kOverwriteIf,
                               FileAccess::kGenericWrite, false, true, &writer,
                               &action) == X_STATUS_SUCCESS);
  CHECK(action == FileAction::kOverwritten);
  writer->Destroy();

  CHECK(std::filesystem::file_size(own) == 4);
  CHECK(std::filesystem::file_size(store.host_path()) == 0);
}

#if REX_PLATFORM_WIN32
// Elsewhere an open file can be deleted.
TEST_CASE("Saved content that cannot be deleted is reported as such", "[filesystem][content]") {
  ScopedStore store;
  rex::system::xam::XCONTENT_AGGREGATE_DATA data{};
  data.content_type = rex::system::XContentType::kSavedGame;
  data.set_file_name("save");
  data.title_id = 0x12345678;
  const auto root = store.host_path().parent_path();
  rex::system::xam::ContentManager manager(nullptr, root);
  const auto package = root / "0000000000000001" / "12345678" / "00000001" / "save";
  REQUIRE(std::filesystem::create_directories(package));
  REQUIRE(manager.ContentExists(1, data));

  FILE* held = rex::filesystem::OpenFile(package / "data", "wb");
  REQUIRE(held != nullptr);
  CHECK(manager.DeleteContent(1, data) == X_ERROR_ACCESS_DENIED);
  CHECK(manager.ContentExists(1, data));
  fclose(held);
  CHECK(manager.DeleteContent(1, data) == X_ERROR_SUCCESS);
  CHECK_FALSE(manager.ContentExists(1, data));
}
#endif
