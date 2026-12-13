/**
 * @file        rex/input/pad_script.h
 *
 * @brief       Developer switch for unattended runs: buttons pressed on a gamepad that is not
 *              there.
 *
 * REX_PAD_SCRIPT="38:Start 46:A 60:Start+Back 62:Down 64:LDown 70:Start+Back:3500" holds each
 * named button (or several, joined with +) from that many seconds after the script was first
 * read, for 150 ms or the given number of milliseconds. The buttons are added where a real pad's
 * are read:
 *
 *  - the SDL input driver, as player 1's pad (who then answers as connected), behind the same
 *    "is the title allowed to see the pad" rule as a real pad;
 *  - the ImGui drawer's gamepad navigation (a dialog that is navigated with the pad).
 *
 * So one script shows both halves: the title reacting to the pad, and a dialog taking the pad
 * while the title sees nothing. Nothing is sent to any window. Names: Up Down Left Right Start
 * Back LB RB A B X Y, and LUp LDown LLeft LRight for the left stick pushed all the way. Each
 * press is logged once.
 *
 * Header-only (the UI and the input code both read it; they share one copy of the state inside
 * one binary).
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

#include <rex/logging.h>

namespace rex::input {

// What the script holds right now: XInput's button bits and the left stick (XInput's range and
// directions: +x right, +y up).
struct PadScriptState {
  uint16_t buttons = 0;
  int16_t thumb_lx = 0;
  int16_t thumb_ly = 0;
};

namespace pad_script_detail {

struct Name {
  std::string_view name;
  uint16_t mask;  // XInput's button bit, or 0 for a stick direction
  int8_t stick_x;
  int8_t stick_y;
};
inline constexpr Name kNames[] = {
    {"Up", 0x0001, 0, 0},    {"Down", 0x0002, 0, 0},  {"Left", 0x0004, 0, 0},
    {"Right", 0x0008, 0, 0}, {"Start", 0x0010, 0, 0}, {"Back", 0x0020, 0, 0},
    {"LB", 0x0100, 0, 0},    {"RB", 0x0200, 0, 0},    {"A", 0x1000, 0, 0},
    {"B", 0x2000, 0, 0},     {"X", 0x4000, 0, 0},     {"Y", 0x8000, 0, 0},
    {"LUp", 0, 0, 1},        {"LDown", 0, 0, -1},     {"LLeft", 0, -1, 0},
    {"LRight", 0, 1, 0},
};

struct Step {
  double at;
  double hold;
  std::string names;  // as written, for the log
  uint16_t buttons;
  int8_t stick_x;
  int8_t stick_y;
};

struct Script {
  std::vector<Step> steps;
  std::chrono::steady_clock::time_point t0;
};

inline bool ParseNames(std::string_view text, Step* step) {
  bool any = false;
  while (!text.empty()) {
    const size_t plus = text.find('+');
    const std::string_view one = text.substr(0, plus);
    text = plus == std::string_view::npos ? std::string_view{} : text.substr(plus + 1);
    bool known = false;
    for (const Name& n : kNames) {
      if (n.name == one) {
        step->buttons |= n.mask;
        if (n.stick_x != 0) {
          step->stick_x = n.stick_x;
        }
        if (n.stick_y != 0) {
          step->stick_y = n.stick_y;
        }
        known = true;
      }
    }
    if (!known) {
      REXLOG_WARN("pad script: REX_PAD_SCRIPT has no button named {}", one);
    }
    any = any || known;
  }
  return any;
}

inline const Script& Get() {
  static const Script script = [] {
    Script s;
    s.t0 = std::chrono::steady_clock::now();
    const char* env = std::getenv("REX_PAD_SCRIPT");
    if (env == nullptr || *env == '\0') {
      return s;
    }
    std::string_view all(env);
    while (!all.empty()) {
      const size_t space = all.find(' ');
      const std::string_view item = all.substr(0, space);
      all = space == std::string_view::npos ? std::string_view{} : all.substr(space + 1);
      const size_t c1 = item.find(':');
      if (c1 == std::string_view::npos) {
        continue;
      }
      const size_t c2 = item.find(':', c1 + 1);
      const std::string_view names =
          item.substr(c1 + 1, c2 == std::string_view::npos ? std::string_view::npos : c2 - c1 - 1);
      const double hold_ms = c2 == std::string_view::npos
                                 ? 150.0
                                 : std::atof(std::string(item.substr(c2 + 1)).c_str());
      Step step = {};
      step.at = std::atof(std::string(item.substr(0, c1)).c_str());
      step.hold = hold_ms / 1000.0;
      step.names = std::string(names);
      if (ParseNames(names, &step)) {
        s.steps.push_back(std::move(step));
      }
    }
    REXLOG_WARN("pad script: {} scripted presses from REX_PAD_SCRIPT", s.steps.size());
    return s;
  }();
  return script;
}

}  // namespace pad_script_detail

// The moment the script's seconds count from (its first read). Other scripted
// test inputs (REX_FAKE_JOYSTICK_SCRIPT) count from it too, so one timeline
// lines up with the other.
inline std::chrono::steady_clock::time_point PadScriptClockStart() {
  return pad_script_detail::Get().t0;
}

// A script was given: player 1 has a (scripted) pad.
inline bool PadScriptOn() {
  return !pad_script_detail::Get().steps.empty();
}

// What the script holds right now. Nothing without a script.
inline PadScriptState ReadPadScript() {
  PadScriptState state;
  const pad_script_detail::Script& script = pad_script_detail::Get();
  if (script.steps.empty()) {
    return state;
  }
  const double t =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - script.t0).count();
  static std::atomic<const pad_script_detail::Step*> last_logged{nullptr};
  for (const pad_script_detail::Step& step : script.steps) {
    if (t >= step.at && t < step.at + step.hold) {
      state.buttons |= step.buttons;
      if (step.stick_x != 0) {
        state.thumb_lx = step.stick_x > 0 ? INT16_MAX : INT16_MIN;
      }
      if (step.stick_y != 0) {
        state.thumb_ly = step.stick_y > 0 ? INT16_MAX : INT16_MIN;
      }
      if (last_logged.exchange(&step) != &step) {
        REXLOG_WARN("pad script: {} at {:.1f} s", step.names, t);
      }
    }
  }
  return state;
}

// Only the buttons, as XInput button bits. 0 without a script.
inline uint16_t PadScriptButtons() {
  return ReadPadScript().buttons;
}

}  // namespace rex::input
