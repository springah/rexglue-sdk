/**
 * @file        input/sdl/sdl_fake_joysticks.cpp
 * @brief       Developer switch for unattended runs: joysticks that are not there
 *
 * See sdl_fake_joysticks.h.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <rex/input/sdl/sdl_fake_joysticks.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

#include <rex/input/pad_script.h>
#include <rex/logging.h>

#include <SDL3/SDL.h>

namespace rex::input::sdl {

namespace {

struct FakeDevice {
  std::string name;
  SDL_JoystickID id = 0;
  SDL_Joystick* joystick = nullptr;
  int axes = 0;
  int buttons = 0;
  std::vector<int> axis_value;
};

struct FakeStep {
  double at = 0.0;
  double glide = 0.0;
  size_t device = 0;
  bool axis = true;
  int index = 0;
  int value = 0;
  std::string text;  // as written, for the log
  bool started = false;
  bool done = false;
  int from = 0;
};

// Read and changed only under SDL's joystick lock (Update runs inside
// SDL_UpdateJoysticks), or before any device is attached / after all are gone.
std::vector<FakeDevice> g_devices;
std::vector<FakeStep> g_steps;

std::vector<std::string_view> Split(std::string_view text, char separator) {
  std::vector<std::string_view> parts;
  while (true) {
    const size_t at = text.find(separator);
    parts.push_back(text.substr(0, at));
    if (at == std::string_view::npos)
      break;
    text = text.substr(at + 1);
  }
  return parts;
}

std::string_view Trim(std::string_view text) {
  while (!text.empty() && (text.front() == ' ' || text.front() == '\t'))
    text.remove_prefix(1);
  while (!text.empty() && (text.back() == ' ' || text.back() == '\t'))
    text.remove_suffix(1);
  return text;
}

int ToInt(std::string_view text) {
  return std::atoi(std::string(Trim(text)).c_str());
}

void SDLCALL Update(void* userdata) {
  const size_t device_index = reinterpret_cast<size_t>(userdata);
  if (device_index >= g_devices.size()) {
    return;
  }
  FakeDevice& device = g_devices[device_index];
  if (!device.joystick) {
    return;
  }
  const double t =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - PadScriptClockStart())
          .count();
  for (FakeStep& step : g_steps) {
    if (step.done || step.device != device_index || t < step.at) {
      continue;
    }
    if (!step.axis) {
      if (step.index < device.buttons) {
        SDL_SetJoystickVirtualButton(device.joystick, step.index, step.value != 0);
      }
      step.done = true;
      REXLOG_WARN("fake joystick: \"{}\" {} at {:.1f} s", device.name, step.text, t);
      continue;
    }
    if (step.index >= device.axes) {
      step.done = true;
      continue;
    }
    if (!step.started) {
      step.started = true;
      step.from = device.axis_value[step.index];
      REXLOG_WARN("fake joystick: \"{}\" {} at {:.1f} s", device.name, step.text, t);
    }
    const double fraction = step.glide > 0.0 ? std::min(1.0, (t - step.at) / step.glide) : 1.0;
    const int value = step.from + static_cast<int>((step.value - step.from) * fraction);
    device.axis_value[step.index] = value;
    SDL_SetJoystickVirtualAxis(device.joystick, step.index, static_cast<Sint16>(value));
    step.done = fraction >= 1.0;
  }
}

}  // namespace

int AttachFakeJoysticks() {
  const char* spec = std::getenv("REX_FAKE_JOYSTICKS");
  if (spec == nullptr || *spec == '\0' || !g_devices.empty()) {
    return 0;
  }
  // A test run's window is not in front, and SDL drops joystick movement then.
  SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");

  std::vector<FakeDevice> devices;
  for (std::string_view item : Split(spec, ';')) {
    const std::vector<std::string_view> f = Split(item, '|');
    if (f.size() < 5) {
      REXLOG_WARN("fake joystick: \"{}\" is not name|vendor:product|type|axes|buttons[|rest]",
                  item);
      continue;
    }
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    const std::string_view type = Trim(f[2]);
    desc.type = static_cast<Uint16>(type == "wheel"      ? SDL_JOYSTICK_TYPE_WHEEL
                                    : type == "throttle" ? SDL_JOYSTICK_TYPE_THROTTLE
                                                         : SDL_JOYSTICK_TYPE_UNKNOWN);
    const std::vector<std::string_view> ids = Split(Trim(f[1]), ':');
    if (ids.size() == 2) {
      desc.vendor_id = static_cast<Uint16>(std::strtoul(std::string(ids[0]).c_str(), nullptr, 16));
      desc.product_id = static_cast<Uint16>(std::strtoul(std::string(ids[1]).c_str(), nullptr, 16));
    }
    desc.naxes = static_cast<Uint16>(std::clamp(ToInt(f[3]), 0, 16));
    desc.nbuttons = static_cast<Uint16>(std::clamp(ToInt(f[4]), 0, 32));
    FakeDevice device;
    device.name = std::string(Trim(f[0]));
    device.axes = desc.naxes;
    device.buttons = desc.nbuttons;
    device.axis_value.assign(device.axes, 0);
    if (f.size() > 5) {
      const std::vector<std::string_view> rest = Split(f[5], ',');
      for (size_t i = 0; i < rest.size() && i < device.axis_value.size(); ++i) {
        device.axis_value[i] = std::clamp(ToInt(rest[i]), -32768, 32767);
      }
    }
    desc.name = device.name.c_str();  // copied by SDL
    desc.userdata = reinterpret_cast<void*>(devices.size());
    desc.Update = &Update;
    device.id = SDL_AttachVirtualJoystick(&desc);
    if (device.id == 0) {
      REXLOG_WARN("fake joystick: could not attach \"{}\": {}", device.name, SDL_GetError());
      continue;
    }
    devices.push_back(std::move(device));
  }

  // The script, before any device can be updated.
  if (const char* script = std::getenv("REX_FAKE_JOYSTICK_SCRIPT"); script && *script) {
    for (std::string_view item : Split(script, ' ')) {
      if (Trim(item).empty())
        continue;
      const std::vector<std::string_view> f = Split(item, ':');
      if (f.size() != 3) {
        REXLOG_WARN("fake joystick: script item \"{}\" is not seconds:device:change", item);
        continue;
      }
      for (std::string_view change : Split(f[2], ',')) {
        FakeStep step;
        step.at = std::atof(std::string(f[0]).c_str());
        step.device = static_cast<size_t>(std::max(ToInt(f[1]), 0));
        const size_t eq = change.find('=');
        if (change.size() < 3 || (change[0] != 'a' && change[0] != 'b') ||
            eq == std::string_view::npos || step.device >= devices.size()) {
          REXLOG_WARN("fake joystick: script change \"{}\" is not a<n>=v or b<n>=v on a device",
                      change);
          continue;
        }
        step.axis = change[0] == 'a';
        step.index = ToInt(change.substr(1, eq - 1));
        std::string_view value = change.substr(eq + 1);
        if (const size_t slash = value.find('/'); slash != std::string_view::npos) {
          step.glide = std::atof(std::string(value.substr(slash + 1)).c_str());
          value = value.substr(0, slash);
        }
        step.value = std::clamp(ToInt(value), -32768, 32767);
        step.text = std::string(change);
        g_steps.push_back(std::move(step));
      }
    }
  }

  // Opened here and kept open, so SDL updates them (and calls the script) from
  // the start; resting values set before the first update, so they are the
  // first values the device "reports".
  SDL_LockJoysticks();
  g_devices = std::move(devices);
  for (FakeDevice& device : g_devices) {
    device.joystick = SDL_OpenJoystick(device.id);
    for (int axis = 0; device.joystick && axis < device.axes; ++axis) {
      SDL_SetJoystickVirtualAxis(device.joystick, axis,
                                 static_cast<Sint16>(device.axis_value[axis]));
    }
    REXLOG_WARN("fake joystick: \"{}\" attached ({} axes, {} buttons){}", device.name, device.axes,
                device.buttons, device.joystick ? "" : ", but could not be opened");
  }
  SDL_UnlockJoysticks();
  REXLOG_WARN("fake joystick: {} attached from REX_FAKE_JOYSTICKS, {} scripted changes",
              g_devices.size(), g_steps.size());
  return static_cast<int>(g_devices.size());
}

void DetachFakeJoysticks() {
  if (g_devices.empty()) {
    return;
  }
  SDL_LockJoysticks();
  std::vector<FakeDevice> devices = std::move(g_devices);
  g_devices.clear();
  g_steps.clear();
  for (FakeDevice& device : devices) {
    if (device.joystick)
      SDL_CloseJoystick(device.joystick);
    SDL_DetachVirtualJoystick(device.id);
  }
  SDL_UnlockJoysticks();
}

}  // namespace rex::input::sdl
