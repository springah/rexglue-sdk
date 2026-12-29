/**
 * @file        tests/unit/core/process_exit_test.cpp
 * @brief       A close that hangs ends all the same. This program starts itself again
 *              as the one that closes, so that a process can really end or hang.
 *
 * @license     BSD 3-Clause License
 */

#include <rex/logging.h>
#include <rex/platform.h>
#include <rex/process_exit.h>
#include <rex/thread/mutex.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#include <catch2/catch_session.hpp>
#include <catch2/catch_test_macros.hpp>

#if REX_PLATFORM_WIN32
#include <windows.h>
#else
#include <csignal>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

constexpr int kCode = 7;
constexpr auto kLimit = 700ms;
std::filesystem::path g_self;

// The other side: closes in the way `how` says.
int Child(const std::string& how, const char* log) {
  if (how == "log") {
    REXCVAR_SET(log_test_write_delay_ms, 1000);
  }
  rex::InitLogging(log, spdlog::level::info);
  REXLOG_INFO("the first line");
#if REX_PLATFORM_WIN32
  if (how == "dll" || how == "dll, std::_Exit") {
    if (!::LoadLibraryA(STUCK_DLL)) {
      return 99;
    }
  }
#endif
  const bool lock = how == "lock" || how == "lock, no watch";
  if (lock) {
    std::atomic<bool> held{false};
    std::thread([&held] {
      auto global_lock = rex::thread::global_critical_region::AcquireDirect();
      held = true;
      std::this_thread::sleep_for(1h);
    }).detach();
    while (!held) {
      std::this_thread::sleep_for(1ms);
    }
  }
#if REX_PLATFORM_WIN32
  if (how == "idle" || how == "idle, std::_Exit") {
    // Threads as a graphics driver has them, on a PC without a free core.
    for (int i = 0; i < 6; ++i) {
      std::thread([] { std::this_thread::sleep_for(1h); }).detach();
      std::thread([] {
        ::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_IDLE);
        std::this_thread::sleep_for(1h);
      }).detach();
    }
    std::this_thread::sleep_for(500ms);
  }
#endif
  if (how != "lock, no watch") {
    rex::BeginExitWatch(kCode, kLimit);
    rex::BeginExitWatch(kCode + 1, kLimit / 10);  // does not count
  }
  if (lock) {
    rex::SetExitStep("the kernel's lock");
    auto global_lock = rex::thread::global_critical_region::AcquireDirect();
  }
  if (how == "log") {
    for (int i = 0; i < 20; ++i) {
      REXLOG_INFO("a line that takes a second");
    }
    rex::SetExitStep("the disk");
    std::this_thread::sleep_for(1h);
  }
  REXLOG_INFO("the last line");
  rex::FlushLogging();
  if (how == "dll, std::_Exit" || how == "idle, std::_Exit") {
    std::_Exit(kCode);
  }
  rex::FlushAndEndProcess(kCode);
}

struct Outcome {
  bool ended = false;  // by itself
  int code = -1;
  std::chrono::milliseconds took{};
  std::string log;
};

Outcome Run(const std::string& how, std::chrono::milliseconds patience) {
  // By the process: ctest may run several of these tests at a time, each in one of its own.
#if REX_PLATFORM_WIN32
  const auto id = std::to_string(::GetCurrentProcessId());
#else
  const auto id = std::to_string(::getpid());
#endif
  const auto log =
      std::filesystem::temp_directory_path() / ("rex_process_exit_test_" + id + ".log");
  std::error_code ec;
  std::filesystem::remove(log, ec);
  Outcome out;
  const auto start = Clock::now();
#if REX_PLATFORM_WIN32
  std::string line = "\"" + g_self.string() + "\" --close \"" + how + "\" \"" + log.string() + "\"";
  STARTUPINFOA si{};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi{};
  REQUIRE(::CreateProcessA(nullptr, line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                           nullptr, &si, &pi));
  out.ended = ::WaitForSingleObject(pi.hProcess, DWORD(patience.count())) == WAIT_OBJECT_0;
  if (!out.ended) {
    ::TerminateProcess(pi.hProcess, 98);
    ::WaitForSingleObject(pi.hProcess, 5000);
  }
  DWORD code = 0;
  ::GetExitCodeProcess(pi.hProcess, &code);
  out.code = int(code);
  ::CloseHandle(pi.hThread);
  ::CloseHandle(pi.hProcess);
#else
  const pid_t pid = ::fork();
  REQUIRE(pid >= 0);
  if (pid == 0) {
    ::execl(g_self.c_str(), g_self.c_str(), "--close", how.c_str(), log.c_str(), nullptr);
    ::_exit(97);
  }
  int status = 0;
  while (!(out.ended = ::waitpid(pid, &status, WNOHANG) == pid) &&
         Clock::now() - start < patience) {
    std::this_thread::sleep_for(2ms);
  }
  if (!out.ended) {
    ::kill(pid, SIGKILL);
    ::waitpid(pid, &status, 0);
  }
  out.code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
#endif
  out.took = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start);
  std::ifstream in(log);
  out.log.assign(std::istreambuf_iterator<char>(in), {});
  in.close();
  std::filesystem::remove(log, ec);
  INFO(how << ": " << out.took.count() << " ms, code " << out.code << "\n" << out.log);
  CHECK(out.log.find("the first line") != std::string::npos);
  return out;
}

bool Has(const Outcome& out, const char* text) {
  return out.log.find(text) != std::string::npos;
}

}  // namespace

TEST_CASE("exit: a close without trouble is not touched by the watch", "[exit]") {
  const Outcome out = Run("well", 20s);
  CHECK(out.ended);
  CHECK(out.code == kCode);
  CHECK(Has(out, "the last line"));
  CHECK_FALSE(Has(out, "did not end"));
}

TEST_CASE("exit: a close that waits for the kernel's lock for ever", "[exit]") {
  CHECK_FALSE(Run("lock, no watch", 5s).ended);

  const Outcome out = Run("lock", 20s);
  CHECK(out.ended);
  CHECK(out.code == kCode);
  CHECK(out.took >= kLimit);
  CHECK(Has(out, "did not end within 700 ms and is stuck at: the kernel's lock"));
}

#if REX_PLATFORM_WIN32
TEST_CASE("exit: threads of the lowest priority, and no core free", "[exit]") {
  std::atomic<bool> stop{false};
  std::vector<std::thread> busy;
  for (unsigned i = 0; i < std::thread::hardware_concurrency(); ++i) {
    busy.emplace_back([&stop] {
      while (!stop) {}
    });
  }
  const Outcome out = Run("idle", 30s);
  // For the reader of -s only: how long depends on Windows and on what else runs.
  const Outcome old = Run("idle, std::_Exit", 30s);
  stop = true;
  for (std::thread& thread : busy) {
    thread.join();
  }
  INFO("this way " << out.took.count() << " ms, std::_Exit " << old.took.count() << " ms");
  CHECK(out.ended);
  CHECK(out.code == kCode);
  CHECK(out.took < 4s);
}

TEST_CASE("exit: a DLL whose exit code never returns", "[exit]") {
  // The watch is on in both: std::_Exit has ended its threads by then.
  CHECK_FALSE(Run("dll, std::_Exit", 8s).ended);

  const Outcome out = Run("dll", 20s);
  CHECK(out.ended);
  CHECK(out.code == kCode);
  CHECK(Has(out, "the last line"));
  CHECK_FALSE(Has(out, "did not end"));
}
#endif

TEST_CASE("exit: the log's last line cannot be written in time", "[exit]") {
  const Outcome out = Run("log", 20s);
  CHECK(out.ended);
  CHECK(out.code == kCode);
  CHECK(out.took < 10s);
}

int main(int argc, char** argv) {
  if (argc == 4 && std::string(argv[1]) == "--close") {
    return Child(argv[2], argv[3]);
  }
  g_self = std::filesystem::absolute(argv[0]);
#if REX_PLATFORM_WIN32
  char self[MAX_PATH];
  if (const DWORD n = ::GetModuleFileNameA(nullptr, self, MAX_PATH); n != 0 && n < MAX_PATH) {
    g_self = self;
  }
#endif
  return Catch::Session().run(argc, argv);
}
