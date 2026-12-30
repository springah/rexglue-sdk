/**
 * @file        tests/unit/ui/windowed_app_end_test.cpp
 * @brief       How the entry point ends an app whose message loop returned: the entry
 *              point itself, with a message loop that is made up here, so that no window
 *              and no SDL is needed. This program starts itself again as the app.
 *
 * @license     BSD 3-Clause License
 */

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <thread>

#include <catch2/catch_session.hpp>
#include <catch2/catch_test_macros.hpp>

#include <rex/logging.h>
#include <rex/platform.h>
#include <rex/process_exit.h>
#include <rex/ui/windowed_app.h>
#include <rex/ui/windowed_app_context_sdl.h>

#if REX_PLATFORM_WIN32
#include <process.h>
#else
#include <sys/wait.h>
#endif

// Its main is called from the one below. (On Windows it is wWinMain.)
#define main EntryMain
#include "../../../src/ui/windowed_app_main_sdl.cpp"
#undef main

namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

constexpr int kLoopCode = 5;
constexpr int kProbeCode = 42;
constexpr const char* kHow = "REX_TEST_APP_END";
constexpr const char* kNotes = "REX_TEST_APP_END_NOTES";
std::filesystem::path g_self;

std::string Env(const char* name) {
  const char* value = std::getenv(name);
  return value ? value : "";
}

void SetEnv(const char* name, const std::string& value) {
#if REX_PLATFORM_WIN32
  _putenv_s(name, value.c_str());
#else
  ::setenv(name, value.c_str(), 1);
#endif
}

bool How(const char* word) {
  return Env(kHow).find(word) != std::string::npos;
}

void Note(const char* text) {
  std::ofstream(Env(kNotes), std::ios::app) << text << "\n";
}

struct StaticObject {
  ~StaticObject() {
    if (!Env(kHow).empty()) {
      Note("static destructor");
    }
  }
} g_static_object;

class App final : public rex::ui::WindowedApp {
 public:
  explicit App(rex::ui::WindowedAppContext& context) : WindowedApp(context, "app") {}
  static std::unique_ptr<WindowedApp> Create(rex::ui::WindowedAppContext& context) {
    return std::make_unique<App>(context);
  }

  bool OnInitialize() override {
    std::atexit([] { Note("atexit"); });
    rex::InitLogging((Env(kNotes) + ".log").c_str(), spdlog::level::info);
    return !How("failed");
  }
  bool EndsProcessItself() const override { return How("itself"); }

 protected:
  void OnDestroy() override {
    Note("destroyed");
    if (How("probe")) {
      // Only the first watch counts: this one ends the process if there was none.
      rex::BeginExitWatch(kProbeCode, 50ms);
      std::this_thread::sleep_for(4s);
    }
    if (How("stuck")) {
      std::this_thread::sleep_for(20s);
    }
  }
};

struct Outcome {
  int code = -1;
  std::chrono::milliseconds took{};
  std::string notes;
  std::string log;
};

std::string Take(const std::filesystem::path& path) {
  std::string text;
  {
    std::ifstream in(path);
    text.assign(std::istreambuf_iterator<char>(in), {});
  }
  std::error_code ec;
  std::filesystem::remove(path, ec);
  return text;
}

Outcome Run(const std::string& how) {
  // By the time too: ctest may run several of these tests at once.
  const auto notes =
      std::filesystem::temp_directory_path() /
      ("rex_app_end_test_" + std::to_string(Clock::now().time_since_epoch().count()));
  SetEnv(kHow, how);
  SetEnv(kNotes, notes.string());
  Outcome out;
  const auto start = Clock::now();
#if REX_PLATFORM_WIN32
  const std::wstring quoted = L"\"" + g_self.wstring() + L"\"";
  out.code = static_cast<int>(::_wspawnl(_P_WAIT, g_self.c_str(), quoted.c_str(), nullptr));
#else
  const int status = std::system(("\"" + g_self.string() + "\"").c_str());
  out.code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
#endif
  out.took = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start);
  SetEnv(kHow, "");
  out.notes = Take(notes);
  out.log = Take(notes.string() + ".log");
  return out;
}

bool Has(const std::string& text, const char* part) {
  return text.find(part) != std::string::npos;
}

}  // namespace

REX_DEFINE_APP(app, App::Create)

// The message loop: it returns at once.
namespace rex::ui {
SDLWindowedAppContext::~SDLWindowedAppContext() = default;
bool SDLWindowedAppContext::Initialize() {
  return true;
}
void SDLWindowedAppContext::NotifyUILoopOfPendingFunctions() {}
void SDLWindowedAppContext::PlatformQuitFromUIThread() {}
int SDLWindowedAppContext::RunMainMessageLoop() {
  return kLoopCode;
}
}  // namespace rex::ui

TEST_CASE("app end: a plain app returns from main", "[exit]") {
  const Outcome out = Run("plain");
  INFO(out.notes << out.log);
  CHECK(out.code == kLoopCode);
  CHECK(Has(out.notes, "destroyed"));
  CHECK(Has(out.notes, "atexit"));
  CHECK(Has(out.notes, "static destructor"));
}

TEST_CASE("app end: a plain app's teardown has no time limit", "[exit]") {
  CHECK(Run("plain, probe").code == kProbeCode);
}

TEST_CASE("app end: an app that ends the process itself, as ReXApp", "[exit]") {
  const Outcome out = Run("itself");
  INFO(out.notes << out.log);
  CHECK(out.code == kLoopCode);
  CHECK(Has(out.notes, "destroyed"));
  CHECK_FALSE(Has(out.notes, "atexit"));
  CHECK_FALSE(Has(out.notes, "static destructor"));

  CHECK(Run("itself, probe").code == kLoopCode);
}

TEST_CASE("app end: a start that failed, of either kind", "[exit]") {
  for (const char* how : {"failed", "failed, itself"}) {
    const Outcome out = Run(how);
    INFO(how << "\n" << out.notes << out.log);
    CHECK(out.code == EXIT_FAILURE);
    CHECK(Has(out.notes, "destroyed"));
    CHECK_FALSE(Has(out.notes, "atexit"));
    CHECK_FALSE(Has(out.notes, "static destructor"));
  }
  CHECK(Run("failed, probe").code == EXIT_FAILURE);
}

TEST_CASE("app end: the line of a teardown that is stuck", "[exit]") {
  const Outcome out = Run("itself, stuck");
  INFO(out.took.count() << " ms\n" << out.log);
  CHECK(out.code == kLoopCode);
  CHECK(out.took >= rex::kExitWatchLimit);
  CHECK(out.took < 15s);
  CHECK(Has(out.log,
            "did not end within 6000 ms and is stuck at: taking the app down after its start "
            "failed. Ending the process, code 5"));
}

int main(int argc, char** argv) {
  if (!Env(kHow).empty()) {
#if REX_PLATFORM_WIN32
    return wWinMain(nullptr, nullptr, nullptr, 0);
#else
    return EntryMain(argc, argv);
#endif
  }
  g_self = std::filesystem::absolute(argv[0]);
#if REX_PLATFORM_WIN32
  wchar_t self[MAX_PATH];
  if (const DWORD n = ::GetModuleFileNameW(nullptr, self, MAX_PATH); n != 0 && n < MAX_PATH) {
    g_self = self;
  }
#endif
  return Catch::Session().run(argc, argv);
}
