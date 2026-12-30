/**
 * @file        tests/unit/input/sdl_driver_rumble_stop_test.cpp
 * @brief       The input driver's own stop of a pad's rumble at the exit, on a virtual
 *              pad of SDL's that keeps a value back as SDL's Switch driver does. The
 *              window is a stand-in: nothing is opened.
 *
 * @license     BSD 3-Clause License
 */

#include <chrono>
#include <memory>
#include <thread>

#include <catch2/catch_test_macros.hpp>

#include <SDL3/SDL.h>

#include <rex/cvar.h>
#include <rex/input/flags.h>
#include <rex/input/sdl/sdl_input_driver.h>
#include <rex/ui/window.h>
#include <rex/ui/windowed_app_context.h>

// Defined in input_system.cpp, which is not in this program.
REXCVAR_DEFINE_BOOL(guide_button, false, "Input", "Enable guide button pass-through");

// The little of a window that the driver needs, in place of window.cpp.
namespace rex::ui {
Window::Window(WindowedAppContext& app_context, const std::string_view title,
               uint32_t desired_logical_width, uint32_t desired_logical_height)
    : app_context_(app_context),
      title_(title),
      desired_logical_width_(desired_logical_width),
      desired_logical_height_(desired_logical_height) {}
Window::~Window() = default;
void Window::AddListener(WindowListener*) {}
void Window::RemoveListener(WindowListener*) {}
}  // namespace rex::ui

namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using rex::X_RESULT;  // for the error codes
using rex::input::sdl::kRumbleStopTime;
using rex::input::sdl::SDLInputDriver;

class Context final : public rex::ui::WindowedAppContext {
 public:
  void NotifyUILoopOfPendingFunctions() override {}
  void PlatformQuitFromUIThread() override {}
};

class NoWindow final : public rex::ui::Window {
 public:
  explicit NoWindow(rex::ui::WindowedAppContext& context) : Window(context, "", 1, 1) {}

 protected:
  bool OpenImpl() override { return false; }
  void RequestCloseImpl() override {}
  std::unique_ptr<rex::ui::Surface> CreateSurfaceImpl(rex::ui::Surface::TypeFlags) override {
    return nullptr;
  }
  void RequestPaintImpl() override {}
};

// Writes at most every 30 ms, and what it kept back only from an update. SDL calls both
// functions with its joystick lock held.
struct KeepsBack {
  int asked = 0;
  int written = 0;
  int writes = 0;
  int updates = 0;
  Clock::time_point last{};

  static void SDLCALL Update(void* self) {
    auto& pad = *static_cast<KeepsBack*>(self);
    ++pad.updates;
    pad.WriteIfDue();
  }
  static bool SDLCALL Rumble(void* self, Uint16 low, Uint16 high) {
    auto& pad = *static_cast<KeepsBack*>(self);
    pad.asked = low + high;
    pad.WriteIfDue();
    return true;
  }
  void WriteIfDue() {
    if (asked != written && Clock::now() - last >= 30ms) {
      written = asked;
      last = Clock::now();
      ++writes;
    }
  }
};

struct Rig {
  KeepsBack pad;
  SDL_JoystickID id = 0;
  // Never destroyed: SDL's event watch holds the driver, as it does at a real exit.
  SDLInputDriver* driver = nullptr;

  explicit Rig(bool can_rumble = true) {
    // Leaves the real pads and wheels of this machine alone.
    SDL_SetHint(SDL_HINT_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT, "0x1209/0x0001");
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    REQUIRE(rex::cvar::SetFlagByName("wheel", "false"));
    REQUIRE(rex::cvar::SetFlagByName("hid_mappings_file", ""));
    auto* context = new Context;
    auto* window = new NoWindow(*context);
    driver = new SDLInputDriver(window, 0);
    REQUIRE(driver->Setup() == 0);
    driver->OnWindowAvailable(window);

    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.vendor_id = 0x1209;
    desc.product_id = 0x0001;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    desc.name = "Made-up pad";
    desc.userdata = &pad;
    desc.Update = KeepsBack::Update;
    desc.Rumble = can_rumble ? KeepsBack::Rumble : nullptr;
    id = SDL_AttachVirtualJoystick(&desc);
    REQUIRE(id != 0);
    SDL_PumpEvents();
  }
  ~Rig() { SDL_DetachVirtualJoystick(id); }

  X_RESULT Answer(uint32_t user, uint16_t strength) {
    rex::input::X_INPUT_VIBRATION vibration{};
    vibration.left_motor_speed = strength;
    return driver->SetState(user, &vibration);
  }
  void Rumble(uint16_t strength) { REQUIRE(Answer(0, strength) == X_ERROR_SUCCESS); }
  // As the last thing before the process ends: how long it took.
  Clock::duration Stop() {
    const auto start = Clock::now();
    driver->StopForcesForExit();
    return Clock::now() - start;
  }
};

}  // namespace

TEST_CASE("driver rumble stop: a pad that rumbles at the exit", "[input][rumble]") {
  Rig rig;
  rig.Rumble(1000);
  REQUIRE(rig.pad.written == 1000);
  // The last write is fresh: the pad keeps the stop back, and only updates send it.
  const auto took = rig.Stop();
  CHECK(rig.pad.asked == 0);
  CHECK(rig.pad.written == 0);
  CHECK(took >= kRumbleStopTime);
}

TEST_CASE("driver rumble stop: the title's own stop, and no update since", "[input][rumble]") {
  Rig rig;
  rig.Rumble(1000);
  rig.pad.last = Clock::now() + 100ms;  // so that no update gets it out before the sleep
  rig.Rumble(0);
  std::this_thread::sleep_for(kRumbleStopTime + 50ms);
  REQUIRE(rig.pad.written == 1000);
  rig.Stop();
  CHECK(rig.pad.written == 0);
}

TEST_CASE("driver rumble stop: a pad that is still costs no wait", "[input][rumble]") {
  Rig rig;
  rig.Rumble(0);
  // By the updates, not by the clock: a busy machine may be slow without a wait.
  rig.pad.updates = 0;
  rig.Stop();
  CHECK(rig.pad.updates == 0);
  CHECK(rig.pad.writes == 0);
}

TEST_CASE("driver rumble answer: success for a connected pad", "[input][rumble]") {
  Rig rig;
  CHECK(rig.Answer(0, 1000) == X_ERROR_SUCCESS);
  CHECK(rig.pad.asked == 1000);
  CHECK(rig.Answer(0, 0) == X_ERROR_SUCCESS);
  CHECK(rig.pad.asked == 0);
}

TEST_CASE("driver rumble answer: success for a pad that cannot rumble", "[input][rumble]") {
  Rig rig(false);
  CHECK(rig.Answer(0, 1000) == X_ERROR_SUCCESS);
  CHECK(rig.Answer(0, 0) == X_ERROR_SUCCESS);
  // SDL took no rumble, so the exit has none to wait for.
  rig.pad.updates = 0;
  rig.Stop();
  CHECK(rig.pad.updates == 0);
}

TEST_CASE("driver rumble answer: not connected without a pad", "[input][rumble]") {
  Rig rig;
  CHECK(rig.Answer(1, 1000) == X_ERROR_DEVICE_NOT_CONNECTED);
  CHECK(rig.Answer(1, 0) == X_ERROR_DEVICE_NOT_CONNECTED);
  CHECK(rig.pad.asked == 0);

  // The first player's pad goes.
  CHECK(rig.Answer(0, 0) == X_ERROR_SUCCESS);
  SDL_DetachVirtualJoystick(rig.id);
  SDL_PumpEvents();
  CHECK(rig.Answer(0, 1000) == X_ERROR_DEVICE_NOT_CONNECTED);
}
