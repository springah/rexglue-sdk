/**
 * @file        tests/unit/ui/sdl_ui_loop_test.cpp
 * @brief       The SDL3 loop itself (Windows, Linux), on SDL's offscreen video driver:
 *              it opens no window and needs no display. ui_loop_queue_test.cpp has
 *              the queue on a loop that is made up; here the real one runs it.
 *
 * @license     BSD 3-Clause License
 */

#include <cstdint>
#include <cstdlib>
#include <functional>
#include <memory>
#include <string>

#include <catch2/catch_test_macros.hpp>

#include <SDL3/SDL.h>
#include <spdlog/sinks/callback_sink.h>

#include <rex/logging.h>
#include <rex/ui/window_sdl.h>
#include <rex/ui/windowed_app_context_sdl.h>

// The loop hands the events of a window to it. There is none here, so these are
// never called; the window's own file would bring in the whole drawing code.
namespace rex::ui {
void WindowSDL::HandleWindowEvent(SDL_Event&) {}
void WindowSDL::HandleKeyEvent(SDL_Event&) {}
void WindowSDL::HandleTextInputEvent(SDL_Event&) {}
void WindowSDL::HandleMouseEvent(SDL_Event&) {}
void WindowSDL::HandleDropEvent(SDL_Event&) {}
void WindowSDL::HandlePaintEvent() {}
}  // namespace rex::ui

namespace {

// Before the context asks for a driver. With this priority it stands against the
// context's own choice of one and against the environment. (SDL's "dummy" driver
// would do as well, but the SDK builds its SDL without it.)
bool InitializeWithoutDisplay(rex::ui::SDLWindowedAppContext& context) {
  return SDL_SetHintWithPriority(SDL_HINT_VIDEO_DRIVER, "offscreen", SDL_HINT_OVERRIDE) &&
         context.Initialize() && std::string(SDL_GetCurrentVideoDriver()) == "offscreen";
}

}  // namespace

// A loop that ran the queue until it is empty would run all five in one go, with
// every event still unread.
TEST_CASE("sdl ui loop: events are read between two runs of a function that queues itself",
          "[ui]") {
  int ran = 0;
  int found_unread = 0;
  bool all_taken = true;
  std::function<void()> tick;
  rex::ui::SDLWindowedAppContext context;
  REQUIRE(InitializeWithoutDisplay(context));
  const uint32_t marker = SDL_RegisterEvents(1);
  REQUIRE(marker != 0);
  tick = [&] {
    ++ran;
    // The event the run before this one pushed, ahead of this one's wake-up.
    if (SDL_HasEvent(marker)) {
      ++found_unread;
    }
    if (ran == 5) {
      context.QuitFromUIThread();
      return;
    }
    SDL_Event event{};
    event.type = marker;
    all_taken = SDL_PushEvent(&event) && context.CallInUIThreadDeferred(tick) && all_taken;
  };
  REQUIRE(context.CallInUIThreadDeferred(tick));

  CHECK(context.RunMainMessageLoop() == EXIT_SUCCESS);
  CHECK(all_taken);
  CHECK(ran == 5);
  CHECK(found_unread == 0);
}

TEST_CASE("sdl ui loop: a wake-up that SDL refuses is logged once, and its function still runs",
          "[ui]") {
  std::string ran;
  rex::ui::SDLWindowedAppContext context;
  REQUIRE(InitializeWithoutDisplay(context));
  rex::InitLogging();
  int lines = 0;
  const auto sink = std::make_shared<spdlog::sinks::callback_sink_st>(
      [&lines](const spdlog::details::log_msg& message) {
        const std::string text(message.payload.data(), message.payload.size());
        lines += text.find("SDL took no wake-up event") != std::string::npos;
      });
  rex::AddSink(sink);

  SDL_SetEventFilter([](void*, SDL_Event*) { return false; }, nullptr);
  CHECK(context.CallInUIThreadDeferred([&ran] { ran += "a"; }));
  CHECK(context.CallInUIThreadDeferred([&ran] { ran += "b"; }));
  SDL_SetEventFilter(nullptr, nullptr);
  CHECK(lines == 1);

  // The next one that gets through takes the others along.
  context.RequestDeferredQuit();
  CHECK(context.RunMainMessageLoop() == EXIT_SUCCESS);
  CHECK(ran == "ab");
  CHECK(lines == 1);
  rex::RemoveSink(sink);
}
