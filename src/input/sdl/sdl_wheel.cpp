/**
 * @file        input/sdl/sdl_wheel.cpp
 * @brief       A steering wheel found through SDL, for the SDL input driver
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string_view>
#include <utility>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/input/input.h>
#include <rex/input/sdl/sdl_wheel.h>
#include <rex/logging.h>

REXCVAR_DEFINE_BOOL(wheel, true, "Input",
                    "Steering wheel: a wheel SDL finds is given to player 1 and reported to the "
                    "game as an Xbox 360 wheel. Off = it is left alone (read at start-up)");
REXCVAR_DEFINE_STRING(wheel_device, "", "Input",
                      "Part of a joystick's name: use that device as the wheel even when SDL "
                      "does not list it as one. Empty = only devices SDL knows to be wheels");
REXCVAR_DEFINE_STRING(wheel_steering_axis, "auto", "Input",
                      "Wheel: joystick axis that steers. auto, or an axis number as the log "
                      "lists them; add - when it runs backwards (0-)");
REXCVAR_DEFINE_STRING(wheel_accelerator_axis, "auto", "Input",
                      "Wheel: joystick axis of the accelerator. auto, or an axis number; add + "
                      "when the value rises as the pedal goes down, - when it falls; add half "
                      "for a pedal that rests at the centre of its range (1+half). A pedal on a "
                      "USB cable of its own: its vendor:product id first (1DD2:100C/1-)");
REXCVAR_DEFINE_STRING(wheel_brake_axis, "auto", "Input",
                      "Wheel: joystick axis of the brake. auto, or an axis number; add + when "
                      "the value rises as the pedal goes down, - when it falls; half and a "
                      "vendor:product id as for the accelerator");
REXCVAR_DEFINE_STRING(
    wheel_buttons, "auto", "Input",
    "Wheel: which joystick button is which, as name:number pairs. Names: a b x "
    "y start back lb rb ls rs up down left right shift_up shift_down gear1..gear6. A button "
    "on another device: name:vendor:product/number (shift_up:1DD2:100C/0). A name may be there up "
    "to four times: any of its buttons does it (gear1:12 gear1:14)");
REXCVAR_DEFINE_INT32(wheel_rotation, 270, "Input",
                     "Wheel: degrees of rotation, lock to lock, that the wheel is set to in its "
                     "own software. The game turns that into its own steering lock")
    .range(90, 1440);
REXCVAR_DEFINE_BOOL(wheel_log, false, "Input",
                    "Wheel: log the raw axes and buttons as they change (to find the numbers for "
                    "the settings above)");
REXCVAR_DEFINE_BOOL(wheel_force_feedback, true, "Input",
                    "Wheel: force feedback. Off = the wheel is reported without it (read when the "
                    "wheel is found); switched off while playing, the forces go quiet");
REXCVAR_DEFINE_INT32(wheel_force_feedback_strength, 100, "Input",
                     "Wheel: force feedback strength in percent of what the game asks for")
    .range(0, 400);
REXCVAR_DEFINE_INT32(wheel_force_feedback_centring, 100, "Input",
                     "Wheel: strength of the game's centring spring in percent, on top of the "
                     "overall strength (0 = no centring spring; collisions are not touched)")
    .range(0, 200);
REXCVAR_DEFINE_INT32(wheel_force_feedback_dead_zone, 0, "Input",
                     "Wheel: centre dead zone of the centring spring, in percent of the wheel's "
                     "travel either side of the centre, where the spring does not pull")
    .range(0, 25);
REXCVAR_DEFINE_BOOL(wheel_force_feedback_light_steering, true, "Input",
                    "Wheel: the lighter steering the game asks for while driving (an effect "
                    "that helps the rim along). Off = the wheel keeps its own weight, which may "
                    "calm a strong wheel that swings from side to side");
REXCVAR_DEFINE_BOOL(wheel_force_feedback_flip_push, false, "Input",
                    "Wheel: turn the sideways push of a collision around (for a wheel that pushes "
                    "toward the wall instead of away from it)");
// 0 until a port has checked what its game sends: the one title known to use the
// call (SEGA Rally Online Arcade) scrambles the value on its way there. Not in
// the general list of settings: a port that uses it gives it a row of its own.
REXCVAR_DEFINE_INT32(wheel_force_feedback_rumble, 0, "Input",
                     "Wheel: how much of the game's rumble (the road surface) is felt as a "
                     "vibration of the wheel, in percent of the wheel's force at full rumble, "
                     "before the overall strength. 0 = none")
    .range(0, 100)
    .debug_only();
// A property of the title, not of the wheel: a port sets it, a player has no use
// for it (the player's setting is the one above, applied after this one).
REXCVAR_DEFINE_BOOL(wheel_force_feedback_ignore_direction_flag, false, "Input",
                    "Set by a game's port: which way a sideways push goes. Off = the effect's "
                    "\"reversed\" flag turns it around, on top of the sign of its magnitude "
                    "(+ = to the right). On = the sign alone decides, for a game that sends "
                    "signed magnitudes and the flag on every push")
    .debug_only();
// Low on purpose: such a force is the game's whole steering force, its direction
// has only been measured on one wheel, and one that pushes the wrong way runs
// away from the player. A port raises it once a push test has confirmed the way.
REXCVAR_DEFINE_INT32(wheel_force_feedback_updated_limit, 25, "Input",
                     "Set by a game's port: the strongest sideways push, in percent of the wheel's "
                     "full force, for a game that sends a new force at every step of a race")
    .range(0, 100)
    .debug_only();
// Until 2026-12-14 the default push went the other way, and this setting turned
// it around; the first real wheel to report (a Thrustmaster T300RS) needed it
// on. The default is now what `true` gave, so the old setting is read and
// ignored (one line in the log when it is on): an old config with `true` gets
// the same push as before, one with `false` the corrected one.
REXCVAR_DEFINE_BOOL(wheel_force_feedback_reverse, false, "Input",
                    "Retired: ignored. The push now goes the way this setting's true sent it; "
                    "wheel_force_feedback_flip_push turns it around")
    .debug_only();
REXCVAR_DEFINE_BOOL(wheel_dry_run, false, "Input",
                    "Wheel test switch: report a wheel on player 1 with no device behind it")
    .debug_only();

namespace rex::input::sdl {

namespace {

// Order of SDLWheel::ButtonMap.
enum ButtonSlot : size_t {
  kSlotA,
  kSlotB,
  kSlotX,
  kSlotY,
  kSlotStart,
  kSlotBack,
  kSlotLB,
  kSlotRB,
  kSlotLS,
  kSlotRS,
  kSlotUp,
  kSlotDown,
  kSlotLeft,
  kSlotRight,
  kSlotShiftUp,
  kSlotShiftDown,
  kSlotGear1,
  kSlotGear2,
  kSlotGear3,
  kSlotGear4,
  kSlotGear5,
  kSlotGear6,
  kSlotCount,
};
constexpr const auto& kButtonNames = kWheelButtonNames;
static_assert(kWheelButtonNames.size() == kSlotCount);
// XInput bit of the first fourteen slots.
constexpr std::array<uint16_t, 14> kSlotXButton = {
    X_INPUT_GAMEPAD_A,
    X_INPUT_GAMEPAD_B,
    X_INPUT_GAMEPAD_X,
    X_INPUT_GAMEPAD_Y,
    X_INPUT_GAMEPAD_START,
    X_INPUT_GAMEPAD_BACK,
    X_INPUT_GAMEPAD_LEFT_SHOULDER,
    X_INPUT_GAMEPAD_RIGHT_SHOULDER,
    X_INPUT_GAMEPAD_LEFT_THUMB,
    X_INPUT_GAMEPAD_RIGHT_THUMB,
    X_INPUT_GAMEPAD_DPAD_UP,
    X_INPUT_GAMEPAD_DPAD_DOWN,
    X_INPUT_GAMEPAD_DPAD_LEFT,
    X_INPUT_GAMEPAD_DPAD_RIGHT,
};

// wheel_buttons = auto on a device SDL has no gamepad mapping for. This is the
// button order of the Logitech G29 / G920 family through DirectInput (face
// buttons 0..3, right paddle 4, left paddle 5); the d-pad comes from hat 0.
// No H-pattern gears: a shifter is opt-in, its button numbers differ by device.
constexpr std::string_view kDefaultRawButtons =
    "a:0 b:1 x:2 y:3 shift_up:4 shift_down:5 back:8 start:9";

// The same for a wheel whose button order a report has given. Add one here
// when its owner lists the numbers (the Steering wheel page shows them).
struct ButtonLayout {
  uint16_t vendor;
  uint16_t product;
  const char* make;
  std::string_view buttons;
};
constexpr ButtonLayout kButtonLayouts[] = {
    // A T300RS in its PS3 mode (044F:B66E), 2026-12-16: cross 5, circle 4,
    // square 3, triangle 2, right paddle 1, left paddle 0, Start 7, Select 6.
    {0x044F, 0xB66E, "a Thrustmaster T300RS",
     "a:5 b:4 x:3 y:2 shift_up:1 shift_down:0 back:6 start:7"},
};

// wheel_accelerator_axis / wheel_brake_axis = auto on a device SDL has no
// gamepad mapping for: which axis is which pedal, by the wheel's USB vendor.
// Anything not listed gets Logitech's order (accelerator 1, brake 2). Add a
// make here when a report shows its order.
struct PedalLayout {
  uint16_t vendor;
  const char* make;
  int accelerator;
  int brake;
  const char* source;  // where the numbers come from
};
constexpr PedalLayout kPedalLayouts[] = {
    // A T300RS with T3PA pedals (product B66E), 2026-12-14: brake axis 1,
    // accelerator axis 2, clutch axis 3, all resting at the top.
    {0x044F, "Thrustmaster", 2, 1, "a T300RS report"},
};

std::string Lower(std::string_view text) {
  std::string out(text);
  for (char& c : out)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

std::string_view Trim(std::string_view text) {
  while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front())))
    text.remove_prefix(1);
  while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back())))
    text.remove_suffix(1);
  return text;
}

// "12" -> 12; anything else -> -1.
int ParseNumber(std::string_view text) {
  text = Trim(text);
  if (text.empty() || text.size() > 3)
    return -1;
  int value = 0;
  for (char c : text) {
    if (c < '0' || c > '9')
      return -1;
    value = value * 10 + (c - '0');
  }
  return value;
}

// "1dd2:100c" -> 0x1DD2100C; anything else -> 0.
uint32_t ParseDeviceKey(std::string_view text) {
  text = Trim(text);
  const size_t colon = text.find(':');
  if (colon == std::string_view::npos || colon == 0 || colon > 4 || text.size() - colon - 1 == 0 ||
      text.size() - colon - 1 > 4) {
    return 0;
  }
  const auto hex = [](std::string_view digits, uint32_t* out) {
    uint32_t value = 0;
    for (char c : digits) {
      value <<= 4;
      if (c >= '0' && c <= '9')
        value |= static_cast<uint32_t>(c - '0');
      else if (c >= 'a' && c <= 'f')
        value |= static_cast<uint32_t>(c - 'a' + 10);
      else if (c >= 'A' && c <= 'F')
        value |= static_cast<uint32_t>(c - 'A' + 10);
      else
        return false;
    }
    *out = value;
    return true;
  };
  uint32_t vendor = 0, product = 0;
  if (!hex(text.substr(0, colon), &vendor) || !hex(text.substr(colon + 1), &product)) {
    return 0;
  }
  return (vendor << 16) | product;
}

std::string DeviceKeyText(uint32_t key) {
  return fmt::format("{:04X}:{:04X}", key >> 16, key & 0xFFFF);
}

// "1DD2:100C/3" -> device and the rest ("3"); "3" -> device 0 and "3". False
// for a device part that is not vendor:product.
bool SplitDevice(std::string_view text, uint32_t* device, std::string_view* rest) {
  const size_t slash = text.find('/');
  if (slash == std::string_view::npos) {
    *device = 0;
    *rest = text;
    return true;
  }
  *device = ParseDeviceKey(text.substr(0, slash));
  *rest = text.substr(slash + 1);
  return *device != 0;
}

// A pedal on auto: a first value within this of an end of the axis is a pedal
// resting at that end (ReadPedal).
constexpr Sint16 kRestsAtBottom = -32768 + 4000;
constexpr Sint16 kRestsAtTop = 32767 - 4000;

// An axis moved at least this far from where it rested counts as pressed (a
// quarter of its whole range, half of a centred pedal's travel).
constexpr int kCaptureThreshold = 16000;

}  // namespace

SDLWheel::~SDLWheel() {
  Close();
}

bool SDLWheel::present() const {
  if (!REXCVAR_GET(wheel))
    return false;
  return joystick_ != nullptr || REXCVAR_GET(wheel_dry_run);
}

bool SDLWheel::has_device() const {
  return REXCVAR_GET(wheel) && joystick_ != nullptr;
}

bool SDLWheel::has_force_feedback() const {
  if (!present())
    return false;
  // A wheel whose force feedback was lost to another program (RecoverHaptic)
  // still says yes: the title's calls must go on being recorded (which effects
  // it wants, its gain, a reset), or the device would come back with the
  // effects of the moment it was lost, a push among them that the title has
  // long since stopped. Nothing is sent while there is no device.
  if (joystick_)
    return haptic_ != nullptr || haptic_lost_;
  // The dry run says yes so a title issues its force-feedback calls.
  return REXCVAR_GET(wheel_force_feedback);
}

bool SDLWheel::OnJoystickAdded(SDL_JoystickID id) {
  if (!REXCVAR_GET(wheel) || joystick_ != nullptr) {
    return false;
  }
  const char* raw_name = SDL_GetJoystickNameForID(id);
  const std::string name = raw_name ? raw_name : "";
  bool wanted = SDL_GetJoystickTypeForID(id) == SDL_JOYSTICK_TYPE_WHEEL;
  const char* why = "SDL lists it as a wheel";
  if (!wanted) {
    const std::string pick = Lower(Trim(REXCVAR_GET(wheel_device)));
    if (!pick.empty() && Lower(name).find(pick) != std::string::npos) {
      wanted = true;
      why = "named by wheel_device";
    }
  }
  if (!wanted) {
    // The name to put in wheel_device, for a wheel SDL does not know as one.
    if (REXCVAR_GET(wheel_log)) {
      REXLOG_WARN(
          "wheel: SDL found \"{}\", which it does not list as a wheel (wheel_device = part "
          "of that name makes it the wheel)",
          name);
    }
    return false;
  }

  SDL_Joystick* joystick = SDL_OpenJoystick(id);
  if (!joystick) {
    REXLOG_WARN("wheel: could not open \"{}\": {}", name, SDL_GetError());
    return false;
  }
  joystick_ = joystick;
  instance_id_ = id;
  name_ = name;
  num_axes_ = SDL_GetNumJoystickAxes(joystick);
  num_buttons_ = SDL_GetNumJoystickButtons(joystick);
  num_hats_ = SDL_GetNumJoystickHats(joystick);
  // With a gamepad mapping SDL already knows which axis steers and which are
  // the pedals (an XInput wheel: left stick X and the two triggers).
  gamepad_ = SDL_IsGamepad(id) ? SDL_OpenGamepad(id) : nullptr;
  config_parsed_ = false;
  extras_dirty_ = true;
  centre_warned_ = 0;

  const uint16_t vendor = SDL_GetJoystickVendor(joystick);
  auto_accelerator_ = 1;
  auto_brake_ = 2;
  if (gamepad_) {
    auto_pedals_why_ = "pedals on auto: the triggers of that mapping";
  } else {
    auto_pedals_why_ =
        "pedals on auto: accelerator axis 1, brake axis 2 (Logitech's order, the "
        "rule for a make not known to differ)";
    for (const PedalLayout& layout : kPedalLayouts) {
      if (layout.vendor == vendor) {
        auto_accelerator_ = layout.accelerator;
        auto_brake_ = layout.brake;
        auto_pedals_why_ = fmt::format(
            "pedals on auto: accelerator axis {}, brake axis {} ({}'s order: vendor {:04X}, from "
            "{})",
            layout.accelerator, layout.brake, layout.make, layout.vendor, layout.source);
      }
    }
  }

  REXLOG_WARN(
      "wheel: \"{}\" (vendor {:04X}, product {:04X}) is player 1's steering wheel ({}): {} axes, "
      "{} buttons, {} hats, {}; {}",
      name_, vendor, SDL_GetJoystickProduct(joystick), why, num_axes_, num_buttons_, num_hats_,
      gamepad_ ? "read through SDL's gamepad mapping" : "read as a plain joystick",
      auto_pedals_why_);
  OpenHaptic();
  return true;
}

bool SDLWheel::OnJoystickRemoved(SDL_JoystickID id) {
  for (auto it = capture_.devices.begin(); it != capture_.devices.end(); ++it) {
    if (it->id == id && !Owns(id)) {
      if (it->opened)
        SDL_CloseJoystick(it->joystick);
      capture_.devices.erase(it);
      capture_.best_device = -1;
      capture_.best_axis = -1;
      capture_.best_peak = 0;
      capture_.crossed_ms = 0;
      break;
    }
  }
  for (auto it = extras_.begin(); it != extras_.end(); ++it) {
    if (it->id == id) {
      REXLOG_WARN("wheel: \"{}\" ({}) was unplugged", it->name, DeviceKeyText(it->key));
      SDL_CloseJoystick(it->joystick);
      extras_.erase(it);
      extras_dirty_ = true;
      break;
    }
  }
  if (!Owns(id)) {
    return false;
  }
  REXLOG_WARN("wheel: \"{}\" was unplugged", name_);
  Close();
  return true;
}

void SDLWheel::Close() {
  if (capture_.active) {
    CaptureFinish(WheelCaptureStatus::kCancelled);
  }
  for (Extra& extra : extras_) {
    SDL_CloseJoystick(extra.joystick);
  }
  extras_.clear();
  extras_dirty_ = true;
  missing_logged_.clear();
  CloseHaptic();  // before the joystick it was opened from
  // While the wheel is out the title's calls are not recorded, so what it
  // "wants" is frozen at this moment. A spring it was running is right to
  // start again when the wheel comes back; a sideways push (a collision, over
  // in a fraction of a second) is not: it would pull the rim to one side until
  // the next collision on that side stopped it.
  // A push the title updates all through a race is its whole steering force,
  // started once: it stays wanted, at no force until the next update
  // (CreateOnDevice).
  for (Effect& effect : effects_) {
    if (effect.def.type == kFFEffectConstant) {
      effect.wanted = effect.wanted && effect.streamed;
    }
  }
  rumble_.level = 0.0f;
  axis_first_real_.clear();
  update_recover_spent_ = false;
  // The reopening's counters are this device's: the next wheel starts afresh.
  haptic_recovered_ms_ = 0;
  haptic_recover_fruitless_ = 0;
  haptic_recover_total_ = 0;
  haptic_lost_ = false;
  haptic_retries_ = 0;
  if (gamepad_) {
    SDL_CloseGamepad(gamepad_);
    gamepad_ = nullptr;
  }
  if (joystick_) {
    SDL_CloseJoystick(joystick_);
    joystick_ = nullptr;
  }
  instance_id_ = 0;
  num_axes_ = num_buttons_ = num_hats_ = 0;
}

void SDLWheel::FFClose() {
  CloseHaptic();
  haptic_lost_ = false;  // not opened again
}

void SDLWheel::Shutdown() {
  Close();
  if (haptic_subsystem_) {
    SDL_QuitSubSystem(SDL_INIT_HAPTIC);
    haptic_subsystem_ = false;
  }
}

// The settings are plain text a player edits; they are parsed again whenever
// the text changes, so a change in the settings overlay takes effect at once.
void SDLWheel::RefreshConfig() {
  const std::string& steering = REXCVAR_GET(wheel_steering_axis);
  const std::string& accelerator = REXCVAR_GET(wheel_accelerator_axis);
  const std::string& brake = REXCVAR_GET(wheel_brake_axis);
  const std::string& buttons = REXCVAR_GET(wheel_buttons);
  if (config_parsed_ && steering == steering_text_ && accelerator == accelerator_text_ &&
      brake == brake_text_ && buttons == buttons_text_) {
    return;
  }
  steering_text_ = steering;
  accelerator_text_ = accelerator;
  brake_text_ = brake;
  buttons_text_ = buttons;
  config_parsed_ = true;

  const DeviceKey own_key = KeyOf(joystick_);
  const auto parse_axis = [this, own_key](const char* setting, const std::string& text) {
    AxisSpec spec;
    const std::string lowered = Lower(Trim(text));
    if (lowered.empty() || lowered == "auto") {
      return spec;
    }
    std::string_view rest;
    if (!SplitDevice(lowered, &spec.device, &rest)) {
      REXLOG_WARN("wheel: {} = {}: the part before / is not a vendor:product id; using auto",
                  setting, text);
      return AxisSpec{};
    }
    if (spec.device == own_key) {
      spec.device = 0;  // the wheel's own id: the wheel
    }
    std::string value(Trim(rest));
    if (value.size() > 4 && value.compare(value.size() - 4, 4, "half") == 0) {
      spec.half = true;
      value = std::string(Trim(std::string_view(value).substr(0, value.size() - 4)));
    }
    if (!value.empty() && (value.back() == '-' || value.back() == '+')) {
      spec.direction = value.back() == '-' ? -1 : 1;
      value.pop_back();
    }
    const int index = ParseNumber(value);
    if (spec.half && spec.direction == 0) {
      spec.direction = 1;
    }
    if (spec.device != 0) {
      // Checked against the device once it is open (Device()).
      if (index < 0) {
        REXLOG_WARN("wheel: {} = {} has no axis number after the device; using auto", setting,
                    text);
        return AxisSpec{};
      }
    } else if (index < 0 || index >= num_axes_) {
      REXLOG_WARN("wheel: {} = {} is not one of this wheel's {} axes (0..{}); using auto", setting,
                  text, num_axes_, num_axes_ - 1);
      return AxisSpec{};
    }
    spec.automatic = false;
    spec.index = index;
    return spec;
  };
  steering_spec_ = parse_axis("wheel_steering_axis", steering);
  accelerator_spec_ = parse_axis("wheel_accelerator_axis", accelerator);
  brake_spec_ = parse_axis("wheel_brake_axis", brake);

  const std::string wanted = Lower(Trim(buttons));
  buttons_automatic_ = wanted.empty() || wanted == "auto";
  button_map_ = ButtonMap{};
  std::string_view rest = wanted;
  if (buttons_automatic_) {
    rest = kDefaultRawButtons;
    // (A wheel SDL has a gamepad mapping for is read through that mapping, and
    // this map is not used at all: nothing to pick or to say then.)
    const uint16_t vendor = (joystick_ && !gamepad_) ? SDL_GetJoystickVendor(joystick_) : 0;
    const uint16_t product = (joystick_ && !gamepad_) ? SDL_GetJoystickProduct(joystick_) : 0;
    for (const ButtonLayout& layout : kButtonLayouts) {
      if (vendor != 0 && layout.vendor == vendor && layout.product == product) {
        rest = layout.buttons;
        if (!button_layout_said_) {
          button_layout_said_ = true;
          REXLOG_WARN("wheel: buttons on auto: the order of {} ({:04X}:{:04X}): {}", layout.make,
                      vendor, product, layout.buttons);
        }
      }
    }
  }
  while (!rest.empty()) {
    const size_t end = rest.find_first_of(" ,;\t");
    const std::string_view pair = rest.substr(0, end);
    rest = end == std::string_view::npos ? std::string_view{} : rest.substr(end + 1);
    if (pair.empty())
      continue;
    const size_t sep = pair.find_first_of(":=");
    const std::string_view key = sep == std::string_view::npos ? pair : pair.substr(0, sep);
    DeviceKey device = 0;
    std::string_view number_text;
    const bool device_ok =
        sep != std::string_view::npos && SplitDevice(pair.substr(sep + 1), &device, &number_text);
    const int number = device_ok ? ParseNumber(number_text) : -1;
    const auto slot = std::find(kButtonNames.begin(), kButtonNames.end(), key);
    if (slot == kButtonNames.end() || number < 0) {
      REXLOG_WARN(
          "wheel: wheel_buttons entry \"{}\" is not name:number (or name:vendor:product/number) "
          "with a known name",
          pair);
      continue;
    }
    const ButtonRef button{number, device == own_key ? 0 : device};
    std::vector<ButtonRef>& refs = button_map_[static_cast<size_t>(slot - kButtonNames.begin())];
    if (std::find(refs.begin(), refs.end(), button) != refs.end())
      continue;
    if (refs.size() >= kWheelButtonsPerName) {
      REXLOG_WARN("wheel: wheel_buttons entry \"{}\" is left out: {} buttons for a name at most",
                  pair, kWheelButtonsPerName);
      continue;
    }
    refs.push_back(button);
  }
  has_h_shifter_ = false;
  for (size_t slot = kSlotGear1; slot <= kSlotGear6; ++slot) {
    has_h_shifter_ = has_h_shifter_ || !button_map_[slot].empty();
    for (const ButtonRef& button : button_map_[slot]) {
      for (size_t lower = kSlotGear1; lower < slot; ++lower) {
        const std::vector<ButtonRef>& refs = button_map_[lower];
        if (std::find(refs.begin(), refs.end(), button) != refs.end()) {
          REXLOG_WARN("wheel: button {} is on {} and on {}: it gives the lower gear",
                      ButtonText(button), kButtonNames[lower], kButtonNames[slot]);
        }
      }
    }
  }
  extras_dirty_ = true;
  centre_warned_ = 0;
}

SDLWheel::DeviceKey SDLWheel::KeyOf(SDL_Joystick* joystick) const {
  if (!joystick)
    return 0;
  return (static_cast<DeviceKey>(SDL_GetJoystickVendor(joystick)) << 16) |
         SDL_GetJoystickProduct(joystick);
}

const SDLWheel::Extra* SDLWheel::FindExtra(DeviceKey key) const {
  for (const Extra& extra : extras_) {
    if (extra.key == key)
      return &extra;
  }
  return nullptr;
}

SDL_Joystick* SDLWheel::Device(DeviceKey key, int* axes, int* buttons) const {
  if (key == 0) {
    if (axes)
      *axes = num_axes_;
    if (buttons)
      *buttons = num_buttons_;
    return joystick_;
  }
  const Extra* extra = FindExtra(key);
  if (axes)
    *axes = extra ? extra->axes : 0;
  if (buttons)
    *buttons = extra ? extra->buttons : 0;
  return extra ? extra->joystick : nullptr;
}

// Pedals (or a shifter) on a USB cable of their own show up as a joystick of
// their own. The settings name such a device by its vendor:product id, which
// stays the same across restarts and plug orders; it is opened when it is
// connected and named, and let go when no setting names it any more.
void SDLWheel::SyncExtras() {
  if (!extras_dirty_ || !joystick_) {
    return;
  }
  extras_dirty_ = false;
  std::vector<DeviceKey> wanted;
  const auto want = [&wanted](DeviceKey key) {
    if (key != 0 && std::find(wanted.begin(), wanted.end(), key) == wanted.end())
      wanted.push_back(key);
  };
  for (const AxisSpec* spec : {&steering_spec_, &accelerator_spec_, &brake_spec_}) {
    if (!spec->automatic)
      want(spec->device);
  }
  for (const std::vector<ButtonRef>& refs : button_map_) {
    for (const ButtonRef& button : refs)
      want(button.device);
  }
  for (auto it = extras_.begin(); it != extras_.end();) {
    if (std::find(wanted.begin(), wanted.end(), it->key) == wanted.end()) {
      REXLOG_WARN("wheel: \"{}\" ({}) is no longer named by a setting; let go", it->name,
                  DeviceKeyText(it->key));
      SDL_CloseJoystick(it->joystick);
      it = extras_.erase(it);
    } else {
      ++it;
    }
  }
  if (wanted.empty()) {
    return;
  }
  int count = 0;
  SDL_JoystickID* ids = SDL_GetJoysticks(&count);
  for (DeviceKey key : wanted) {
    if (FindExtra(key)) {
      continue;
    }
    bool found = false;
    for (int i = 0; ids && i < count && !found; ++i) {
      const SDL_JoystickID id = ids[i];
      if (id == instance_id_ || SDL_IsGamepad(id)) {
        continue;
      }
      const DeviceKey candidate = (static_cast<DeviceKey>(SDL_GetJoystickVendorForID(id)) << 16) |
                                  SDL_GetJoystickProductForID(id);
      if (candidate != key) {
        continue;
      }
      found = true;
      SDL_Joystick* joystick = SDL_OpenJoystick(id);
      if (!joystick) {
        REXLOG_WARN("wheel: could not open \"{}\" ({}): {}", SDL_GetJoystickNameForID(id),
                    DeviceKeyText(key), SDL_GetError());
        break;
      }
      Extra extra;
      extra.key = key;
      extra.joystick = joystick;
      extra.id = id;
      const char* name = SDL_GetJoystickName(joystick);
      extra.name = name ? name : "";
      extra.axes = SDL_GetNumJoystickAxes(joystick);
      extra.buttons = SDL_GetNumJoystickButtons(joystick);
      REXLOG_WARN(
          "wheel: \"{}\" ({}) opened beside the wheel, as a setting names it: {} axes, {} buttons",
          extra.name, DeviceKeyText(key), extra.axes, extra.buttons);
      extras_.push_back(std::move(extra));
      missing_logged_.erase(std::remove(missing_logged_.begin(), missing_logged_.end(), key),
                            missing_logged_.end());
    }
    if (!found &&
        std::find(missing_logged_.begin(), missing_logged_.end(), key) == missing_logged_.end()) {
      missing_logged_.push_back(key);
      REXLOG_WARN(
          "wheel: a setting names device {}, which is not connected (or is a gamepad): what is "
          "set on it reads as released until it is plugged in",
          DeviceKeyText(key));
    }
  }
  SDL_free(ids);
}

float SDLWheel::ReadSteering() const {
  int value = 0;
  if (steering_spec_.automatic && gamepad_) {
    value = SDL_GetGamepadAxis(gamepad_, SDL_GAMEPAD_AXIS_LEFTX);
  } else {
    int axes = 0;
    SDL_Joystick* joystick =
        Device(steering_spec_.automatic ? 0 : steering_spec_.device, &axes, nullptr);
    const int index = steering_spec_.automatic ? 0 : steering_spec_.index;
    if (joystick && index < axes)
      value = SDL_GetJoystickAxis(joystick, index);
  }
  float steering = std::clamp(static_cast<float>(value) / 32767.0f, -1.0f, 1.0f);
  return steering_spec_.direction < 0 ? -steering : steering;
}

// A pedal as 0 (released) .. 1. Through a gamepad mapping it is a trigger,
// 0..32767. As a plain joystick axis it runs the whole -32768..32767 and most
// wheels rest at the TOP of that range, some at the bottom: unless the setting
// says which, the value the axis first reported decides (a pedal is released
// when the game starts), and until it has reported anything the pedal reads 0.
//
// A pedal that rests at the CENTRE of its range (a "half" setting: some pedal
// sets, and the two halves of a combined-pedals axis) is read from the centre
// toward the end the setting names. On auto nothing can tell such a pedal from
// one that was half pressed when the game started, so auto keeps the rule
// above and says once in the log which setting to change.
float SDLWheel::ReadPedal(const AxisSpec& spec, int default_index, SDL_GamepadAxis mapped_axis,
                          const char* setting) {
  if (spec.automatic && gamepad_) {
    return std::clamp(static_cast<float>(SDL_GetGamepadAxis(gamepad_, mapped_axis)) / 32767.0f,
                      0.0f, 1.0f);
  }
  int axes = 0;
  SDL_Joystick* joystick = Device(spec.automatic ? 0 : spec.device, &axes, nullptr);
  const int index = spec.automatic ? default_index : spec.index;
  if (!joystick || index < 0 || index >= axes) {
    return 0.0f;
  }
  const Sint16 raw = SDL_GetJoystickAxis(joystick, index);
  const float value = static_cast<float>(raw);
  if (spec.half) {
    const float pressed = spec.direction < 0 ? -value / 32768.0f : value / 32767.0f;
    return std::clamp(pressed, 0.0f, 1.0f);
  }
  // A plain 0 that has never been anything else is an axis the device has not
  // reported yet, not a pedal half way down: a T300RS's pedals read 0 for the
  // first quarter second after the game starts and then 32512 (at rest), and a
  // device that only reports changes reads 0 until its pedal is first touched.
  // Read as "rests at the top" that 0 was half throttle and half brake. Until
  // the axis has shown a real value the pedal is released; that first real
  // value is also what `auto` takes the resting end from (SDL's own "initial
  // state" is the 0).
  const uint64_t key = (static_cast<uint64_t>(SDL_GetJoystickID(joystick)) << 8) |
                       static_cast<uint64_t>(index & 0xFF);
  auto real = axis_first_real_.find(key);
  if (real == axis_first_real_.end()) {
    if (raw == 0) {
      return 0.0f;
    }
    real = axis_first_real_.emplace(key, raw).first;
  }
  int direction = spec.direction;
  if (direction == 0) {
    // "Rests at the bottom" only for a first value AT the bottom end. On a
    // device that reports nothing until a pedal moves, the first value is the
    // pedal on its way down, and a hard first press can be well past half way
    // by its first report: taken as the rest (as anything below the middle
    // used to be) it would turn a pedal that rests at the top upside down for
    // the rest of the run. Anything not at an end is read as resting at the
    // top, the common kind, and said once.
    const Sint16 first = real->second;
    direction = first <= kRestsAtBottom ? 1 : -1;
    if (first > kRestsAtBottom && first < kRestsAtTop && index < 32 &&
        !(centre_warned_ & (1u << index))) {
      centre_warned_ |= 1u << index;
      REXLOG_WARN(
          "wheel: {} {} and axis {} first reported {}, at neither end of its range. It is read "
          "as a pedal that rests at the top; if it rests elsewhere it reads wrong. Assign the "
          "pedal by "
          "pressing it in the settings (F4), or give the setting a direction: - (rests at the "
          "top), + (rests at the bottom) or +half (rests at the centre)",
          setting, spec.automatic ? "is on auto" : "names no direction", index, first);
    }
  }
  const float pressed =
      direction > 0 ? (value + 32768.0f) / 65535.0f : (32767.0f - value) / 65535.0f;
  return std::clamp(pressed, 0.0f, 1.0f);
}

bool SDLWheel::RawButton(const ButtonRef& button) const {
  int buttons = 0;
  SDL_Joystick* joystick = Device(button.device, nullptr, &buttons);
  return joystick && button.number < buttons && SDL_GetJoystickButton(joystick, button.number);
}

bool SDLWheel::SlotHeld(size_t slot) const {
  const std::vector<ButtonRef>& refs = button_map_[slot];
  return std::any_of(refs.begin(), refs.end(),
                     [this](const ButtonRef& button) { return RawButton(button); });
}

SDLWheel::Inputs SDLWheel::ReadInputs() const {
  Inputs inputs;
  if (buttons_automatic_ && gamepad_) {
    static constexpr std::array<std::pair<SDL_GamepadButton, uint16_t>, 14> kMapped = {{
        {SDL_GAMEPAD_BUTTON_SOUTH, X_INPUT_GAMEPAD_A},
        {SDL_GAMEPAD_BUTTON_EAST, X_INPUT_GAMEPAD_B},
        {SDL_GAMEPAD_BUTTON_WEST, X_INPUT_GAMEPAD_X},
        {SDL_GAMEPAD_BUTTON_NORTH, X_INPUT_GAMEPAD_Y},
        {SDL_GAMEPAD_BUTTON_START, X_INPUT_GAMEPAD_START},
        {SDL_GAMEPAD_BUTTON_BACK, X_INPUT_GAMEPAD_BACK},
        {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, X_INPUT_GAMEPAD_LEFT_SHOULDER},
        {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, X_INPUT_GAMEPAD_RIGHT_SHOULDER},
        {SDL_GAMEPAD_BUTTON_LEFT_STICK, X_INPUT_GAMEPAD_LEFT_THUMB},
        {SDL_GAMEPAD_BUTTON_RIGHT_STICK, X_INPUT_GAMEPAD_RIGHT_THUMB},
        {SDL_GAMEPAD_BUTTON_DPAD_UP, X_INPUT_GAMEPAD_DPAD_UP},
        {SDL_GAMEPAD_BUTTON_DPAD_DOWN, X_INPUT_GAMEPAD_DPAD_DOWN},
        {SDL_GAMEPAD_BUTTON_DPAD_LEFT, X_INPUT_GAMEPAD_DPAD_LEFT},
        {SDL_GAMEPAD_BUTTON_DPAD_RIGHT, X_INPUT_GAMEPAD_DPAD_RIGHT},
    }};
    for (const auto& [sdl_button, xbutton] : kMapped) {
      if (SDL_GetGamepadButton(gamepad_, sdl_button))
        inputs.xbuttons |= xbutton;
    }
    // The paddles of an Xbox wheel are its two shoulder buttons.
    inputs.shift_up = (inputs.xbuttons & X_INPUT_GAMEPAD_RIGHT_SHOULDER) != 0;
    inputs.shift_down = (inputs.xbuttons & X_INPUT_GAMEPAD_LEFT_SHOULDER) != 0;
    return inputs;
  }

  for (size_t slot = 0; slot < kSlotXButton.size(); ++slot) {
    if (SlotHeld(slot))
      inputs.xbuttons |= kSlotXButton[slot];
  }
  if (num_hats_ > 0) {
    const Uint8 hat = SDL_GetJoystickHat(joystick_, 0);
    if (hat & SDL_HAT_UP)
      inputs.xbuttons |= X_INPUT_GAMEPAD_DPAD_UP;
    if (hat & SDL_HAT_DOWN)
      inputs.xbuttons |= X_INPUT_GAMEPAD_DPAD_DOWN;
    if (hat & SDL_HAT_LEFT)
      inputs.xbuttons |= X_INPUT_GAMEPAD_DPAD_LEFT;
    if (hat & SDL_HAT_RIGHT)
      inputs.xbuttons |= X_INPUT_GAMEPAD_DPAD_RIGHT;
  }
  inputs.shift_up = SlotHeld(kSlotShiftUp);
  inputs.shift_down = SlotHeld(kSlotShiftDown);
  // Two gears held at once: the lower one.
  for (size_t slot = kSlotGear1; slot <= kSlotGear6; ++slot) {
    if (SlotHeld(slot)) {
      inputs.gear = static_cast<uint8_t>(slot - kSlotGear1 + 1);
      break;
    }
  }
  return inputs;
}

bool SDLWheel::GetState(WheelState* out) {
  if (!present()) {
    return false;
  }
  if (!out) {
    return true;
  }
  FFTick();
  *out = WheelState{};
  out->rotation_degrees = static_cast<float>(std::clamp(REXCVAR_GET(wheel_rotation), 90, 1440));
  out->force_feedback = has_force_feedback();
  if (!joystick_) {
    out->simulated = true;
    return true;
  }
  RefreshConfig();
  SyncExtras();
  out->steering = ReadSteering();
  out->accelerator = ReadPedal(accelerator_spec_, auto_accelerator_, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER,
                               "wheel_accelerator_axis");
  out->brake =
      ReadPedal(brake_spec_, auto_brake_, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, "wheel_brake_axis");
  const Inputs inputs = ReadInputs();
  out->shift_up = inputs.shift_up;
  out->shift_down = inputs.shift_down;
  out->gear = inputs.gear;
  out->has_h_shifter = has_h_shifter_ && !(buttons_automatic_ && gamepad_);
  if (REXCVAR_GET(wheel_log)) {
    LogInputs(*out, inputs);
  }
  return true;
}

uint16_t SDLWheel::Buttons() {
  if (!has_device()) {
    return 0;
  }
  RefreshConfig();
  SyncExtras();
  return ReadInputs().xbuttons;
}

// wheel_log: the raw numbers beside what they were turned into, on change and
// at most four times a second.
void SDLWheel::LogInputs(const WheelState& state, const Inputs& inputs) {
  const uint64_t now = SDL_GetTicks();
  if (now - last_log_ms_ < 250) {
    return;
  }
  std::string line = "axes";
  for (int axis = 0; axis < num_axes_; ++axis) {
    // Rounded so a noisy potentiometer does not make every line "a change".
    line += fmt::format(" {}:{}", axis, (SDL_GetJoystickAxis(joystick_, axis) / 256) * 256);
  }
  line += " buttons";
  for (int button = 0; button < num_buttons_; ++button) {
    if (SDL_GetJoystickButton(joystick_, button))
      line += fmt::format(" {}", button);
  }
  if (num_hats_ > 0)
    line += fmt::format(" hat {}", SDL_GetJoystickHat(joystick_, 0));
  for (const Extra& extra : extras_) {
    line += fmt::format(" | {} axes", DeviceKeyText(extra.key));
    for (int axis = 0; axis < extra.axes; ++axis) {
      line += fmt::format(" {}:{}", axis, (SDL_GetJoystickAxis(extra.joystick, axis) / 256) * 256);
    }
    line += " buttons";
    for (int button = 0; button < extra.buttons; ++button) {
      if (SDL_GetJoystickButton(extra.joystick, button))
        line += fmt::format(" {}", button);
    }
  }
  std::string gear_by;  // the button (or buttons) that gave the gear
  if (inputs.gear > 0) {
    for (const ButtonRef& button : button_map_[kSlotGear1 + inputs.gear - 1]) {
      if (RawButton(button))
        gear_by += (gear_by.empty() ? " by button " : ", ") + ButtonText(button);
    }
  }
  line += fmt::format(
      " -> steering {:+.2f} accelerator {:.2f} brake {:.2f} shift {} gear {}{} pad buttons {:04X}",
      state.steering, state.accelerator, state.brake,
      state.shift_up     ? "up"
      : state.shift_down ? "down"
                         : "-",
      state.gear, gear_by, inputs.xbuttons);
  if (line == last_log_line_) {
    return;
  }
  last_log_line_ = line;
  last_log_ms_ = now;
  REXLOG_WARN("wheel: {}", line);
}

// ── Setting the wheel up from a settings screen ─────────────────────────────

WheelAxisInfo SDLWheel::DescribeAxis(const AxisSpec& spec, int default_index, bool pedal) const {
  WheelAxisInfo info;
  info.automatic = spec.automatic;
  if (spec.automatic && gamepad_) {
    info.mapped = true;
    info.direction = 1;
    return info;
  }
  info.index = spec.automatic ? default_index : spec.index;
  info.half = spec.half;
  info.direction = spec.direction;
  info.on_wheel = spec.automatic || spec.device == 0;
  if (!info.on_wheel) {
    info.vendor = static_cast<uint16_t>(spec.device >> 16);
    info.product = static_cast<uint16_t>(spec.device & 0xFFFF);
    const Extra* extra = FindExtra(spec.device);
    info.device_connected = extra != nullptr;
    info.device_name = extra ? extra->name : std::string();
  }
  if (info.direction == 0) {
    if (!pedal) {
      info.direction = 1;
    } else {
      // As ReadPedal reads it: on the device the setting names, from the
      // axis's first real value; until there is one, "rests at the top" and no
      // guess to warn about.
      int axes = 0;
      SDL_Joystick* joystick = Device(spec.automatic ? 0 : spec.device, &axes, nullptr);
      if (joystick && info.index >= 0 && info.index < axes) {
        info.direction = -1;
        const uint64_t key = (static_cast<uint64_t>(SDL_GetJoystickID(joystick)) << 8) |
                             static_cast<uint64_t>(info.index & 0xFF);
        if (const auto real = axis_first_real_.find(key); real != axis_first_real_.end()) {
          const Sint16 first = real->second;
          info.direction = first <= kRestsAtBottom ? 1 : -1;
          info.centre_guess = first > kRestsAtBottom && first < kRestsAtTop;
        }
      }
    }
  }
  return info;
}

std::string SDLWheel::ButtonText(const ButtonRef& button) {
  return (button.device ? DeviceKeyText(button.device) + "/" : std::string()) +
         std::to_string(button.number);
}

std::string SDLWheel::HeldButtons() const {
  std::string text;
  if (buttons_automatic_ && gamepad_)
    return text;
  for (size_t slot = 0; slot < kSlotCount; ++slot) {
    for (const ButtonRef& button : button_map_[slot]) {
      if (RawButton(button))
        text +=
            fmt::format("{}{}:{}", text.empty() ? "" : " ", kButtonNames[slot], ButtonText(button));
    }
  }
  return text;
}

std::string SDLWheel::EffectiveButtons() const {
  ButtonMap map;
  if (buttons_automatic_ && gamepad_) {
    // SDL's gamepad mapping says which joystick button each named button is.
    static constexpr std::pair<SDL_GamepadButton, size_t> kMapped[] = {
        {SDL_GAMEPAD_BUTTON_SOUTH, kSlotA},          {SDL_GAMEPAD_BUTTON_EAST, kSlotB},
        {SDL_GAMEPAD_BUTTON_WEST, kSlotX},           {SDL_GAMEPAD_BUTTON_NORTH, kSlotY},
        {SDL_GAMEPAD_BUTTON_START, kSlotStart},      {SDL_GAMEPAD_BUTTON_BACK, kSlotBack},
        {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, kSlotLB}, {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, kSlotRB},
        {SDL_GAMEPAD_BUTTON_LEFT_STICK, kSlotLS},    {SDL_GAMEPAD_BUTTON_RIGHT_STICK, kSlotRS},
        {SDL_GAMEPAD_BUTTON_DPAD_UP, kSlotUp},       {SDL_GAMEPAD_BUTTON_DPAD_DOWN, kSlotDown},
        {SDL_GAMEPAD_BUTTON_DPAD_LEFT, kSlotLeft},   {SDL_GAMEPAD_BUTTON_DPAD_RIGHT, kSlotRight},
    };
    int count = 0;
    SDL_GamepadBinding** bindings = SDL_GetGamepadBindings(gamepad_, &count);
    for (int i = 0; bindings && i < count; ++i) {
      const SDL_GamepadBinding* binding = bindings[i];
      if (binding->input_type != SDL_GAMEPAD_BINDTYPE_BUTTON ||
          binding->output_type != SDL_GAMEPAD_BINDTYPE_BUTTON) {
        continue;
      }
      for (const auto& [button, slot] : kMapped) {
        if (binding->output.button == button)
          map[slot] = {ButtonRef{binding->input.button, 0}};
      }
    }
    SDL_free(bindings);
    // The paddles of an Xbox wheel are its shoulder buttons (ReadInputs).
    map[kSlotShiftUp] = map[kSlotRB];
    map[kSlotShiftDown] = map[kSlotLB];
  } else {
    map = button_map_;
  }
  std::string text;
  for (size_t slot = 0; slot < kSlotCount; ++slot) {
    for (const ButtonRef& button : map[slot]) {
      text +=
          fmt::format("{}{}:{}", text.empty() ? "" : " ", kButtonNames[slot], ButtonText(button));
    }
  }
  return text;
}

bool SDLWheel::GetSetupInfo(WheelSetupInfo* out) {
  if (!out || !has_device()) {
    return false;
  }
  *out = WheelSetupInfo{};
  out->enabled = true;
  out->has_device = true;
  RefreshConfig();
  SyncExtras();
  out->name = name_;
  out->vendor = SDL_GetJoystickVendor(joystick_);
  out->product = SDL_GetJoystickProduct(joystick_);
  out->axes = num_axes_;
  out->buttons = num_buttons_;
  out->gamepad_mapping = gamepad_ != nullptr;
  out->steering = ReadSteering();
  out->accelerator = ReadPedal(accelerator_spec_, auto_accelerator_, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER,
                               "wheel_accelerator_axis");
  out->brake =
      ReadPedal(brake_spec_, auto_brake_, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, "wheel_brake_axis");
  out->steering_axis = DescribeAxis(steering_spec_, 0, false);
  out->accelerator_axis = DescribeAxis(accelerator_spec_, auto_accelerator_, true);
  out->brake_axis = DescribeAxis(brake_spec_, auto_brake_, true);
  out->buttons_auto = buttons_automatic_;
  out->buttons_map = EffectiveButtons();
  out->buttons_held = HeldButtons();
  const Inputs inputs = ReadInputs();
  for (size_t slot = 0; slot < kSlotXButton.size(); ++slot) {
    if (inputs.xbuttons & kSlotXButton[slot])
      out->names_held |= 1u << slot;
  }
  if (inputs.shift_up)
    out->names_held |= 1u << kSlotShiftUp;
  if (inputs.shift_down)
    out->names_held |= 1u << kSlotShiftDown;
  if (inputs.gear > 0)
    out->names_held |= 1u << (kSlotGear1 + inputs.gear - 1);
  for (int button = 0; button < num_buttons_; ++button) {
    if (SDL_GetJoystickButton(joystick_, button)) {
      if (!out->raw_held.empty())
        out->raw_held += ' ';
      out->raw_held += std::to_string(button);
    }
  }
  int count = 0;
  SDL_JoystickID* ids = SDL_GetJoysticks(&count);
  for (int i = 0; ids && i < count; ++i) {
    if (ids[i] == instance_id_ || SDL_IsGamepad(ids[i]))
      continue;
    const char* name = SDL_GetJoystickNameForID(ids[i]);
    out->other_devices.push_back(fmt::format("{} ({:04X}:{:04X})", name ? name : "?",
                                             SDL_GetJoystickVendorForID(ids[i]),
                                             SDL_GetJoystickProductForID(ids[i])));
  }
  SDL_free(ids);
  return true;
}

void SDLWheel::CaptureFinish(WheelCaptureStatus status) {
  for (CaptureDevice& device : capture_.devices) {
    if (device.opened)
      SDL_CloseJoystick(device.joystick);
  }
  capture_.devices.clear();
  capture_.active = false;
  capture_.result.status = status;
  capture_.result.kind = capture_.kind;
  capture_.result_pending = true;
  if (status == WheelCaptureStatus::kTimedOut) {
    REXLOG_WARN("wheel: setup: nothing was pressed in {:.0f} s; given up", kWheelCaptureSeconds);
  } else if (status == WheelCaptureStatus::kCancelled) {
    REXLOG_WARN("wheel: setup: the wheel went away; given up");
  }
}

void SDLWheel::CaptureCancel() {
  if (!capture_.active) {
    return;
  }
  for (CaptureDevice& device : capture_.devices) {
    if (device.opened)
      SDL_CloseJoystick(device.joystick);
  }
  capture_.devices.clear();
  capture_.active = false;
  capture_.result_pending = false;
  REXLOG_WARN("wheel: setup: cancelled");
}

bool SDLWheel::CaptureStart(WheelCaptureKind kind) {
  if (!has_device()) {
    return false;
  }
  CaptureCancel();
  capture_ = Capture{};
  capture_.active = true;
  capture_.kind = kind;
  capture_.hat_at_start = (num_hats_ > 0 && joystick_) ? SDL_GetJoystickHat(joystick_, 0)
                                                       : static_cast<uint8_t>(SDL_HAT_CENTERED);
  capture_.start_ms = SDL_GetTicks();
  const auto add = [this](SDL_Joystick* joystick, SDL_JoystickID id, bool opened) {
    CaptureDevice device;
    device.joystick = joystick;
    device.opened = opened;
    device.id = id;
    device.vendor = SDL_GetJoystickVendor(joystick);
    device.product = SDL_GetJoystickProduct(joystick);
    device.key = joystick == joystick_ ? 0 : KeyOf(joystick);
    const char* name = SDL_GetJoystickName(joystick);
    device.name = name ? name : "";
    const int axes = std::max(SDL_GetNumJoystickAxes(joystick), 0);
    const int buttons = std::max(SDL_GetNumJoystickButtons(joystick), 0);
    for (int axis = 0; axis < axes; ++axis) {
      const int value = SDL_GetJoystickAxis(joystick, axis);
      device.rest.push_back(value);
      device.low.push_back(value);
      device.high.push_back(value);
      device.peak_value.push_back(value);
    }
    for (int button = 0; button < buttons; ++button) {
      device.held_at_start.push_back(SDL_GetJoystickButton(joystick, button) ? 1 : 0);
    }
    capture_.devices.push_back(std::move(device));
  };
  add(joystick_, instance_id_, false);
  int count = 0;
  SDL_JoystickID* ids = SDL_GetJoysticks(&count);
  for (int i = 0; ids && i < count; ++i) {
    if (ids[i] == instance_id_ || SDL_IsGamepad(ids[i]))
      continue;
    if (SDL_Joystick* joystick = SDL_OpenJoystick(ids[i])) {
      add(joystick, ids[i], true);
    }
  }
  SDL_free(ids);
  std::string names;
  for (const CaptureDevice& device : capture_.devices) {
    names += fmt::format("{}\"{}\" ({:04X}:{:04X}, {} axes, {} buttons)", names.empty() ? "" : ", ",
                         device.name, device.vendor, device.product, device.rest.size(),
                         device.held_at_start.size());
  }
  static constexpr const char* kWhat[] = {"steering (turn right)", "a pedal (press it down)",
                                          "a button"};
  REXLOG_WARN("wheel: setup: waiting for {} on {}", kWhat[static_cast<int>(kind)], names);
  return true;
}

// One look at the devices a capture watches.
void SDLWheel::CaptureStep() {
  const uint64_t now = SDL_GetTicks();
  const uint64_t elapsed = now - capture_.start_ms;
  if (elapsed >= static_cast<uint64_t>(kWheelCaptureSeconds * 1000.0f)) {
    CaptureFinish(WheelCaptureStatus::kTimedOut);
    return;
  }
  // A device opened for the capture may report its first values a moment
  // after it was opened: where it rests is read again until then.
  constexpr uint64_t kSettleMs = 300;
  const bool settling = elapsed < kSettleMs;
  WheelCaptureResult& result = capture_.result;
  result = WheelCaptureResult{};

  const auto finish = [&](const CaptureDevice& device, int index, int direction, bool half) {
    result.index = index;
    result.direction = direction;
    result.half = half;
    result.on_wheel = device.joystick == joystick_;
    result.vendor = device.vendor;
    result.product = device.product;
    result.device_name = device.name;
    const std::string prefix =
        result.on_wheel ? std::string() : DeviceKeyText(device.key) + std::string("/");
    switch (capture_.kind) {
      case WheelCaptureKind::kSteering:
        result.setting = fmt::format("{}{}{}", prefix, index, direction < 0 ? "-" : "");
        break;
      case WheelCaptureKind::kPedal:
        result.setting =
            fmt::format("{}{}{}{}", prefix, index, direction < 0 ? "-" : "+", half ? "half" : "");
        break;
      case WheelCaptureKind::kButton:
        result.setting = fmt::format("{}{}", prefix, index);
        break;
    }
    REXLOG_WARN("wheel: setup: {} {} on \"{}\" ({:04X}:{:04X}){} -> setting {}",
                capture_.kind == WheelCaptureKind::kButton ? "button" : "axis", index, device.name,
                device.vendor, device.product,
                capture_.kind == WheelCaptureKind::kButton
                    ? std::string()
                    : fmt::format(", rested at {}, moved {}{}", device.rest[index],
                                  direction > 0 ? "up" : "down", half ? " from the centre" : ""),
                result.setting);
    CaptureFinish(WheelCaptureStatus::kDone);
  };

  if (capture_.kind == WheelCaptureKind::kButton) {
    // The wheel's own d-pad is a hat, not buttons, and it is the d-pad already
    // (PollInputs): pressing it for a d-pad row has nothing to assign. Say so
    // instead of waiting out the eight seconds.
    // Only a d-pad that MOVED counts: a hat that does not rest in the middle
    // (or is held as the capture begins) must not end every button capture.
    const uint8_t hat = (num_hats_ > 0 && joystick_) ? SDL_GetJoystickHat(joystick_, 0)
                                                     : static_cast<uint8_t>(SDL_HAT_CENTERED);
    if (settling) {
      capture_.hat_at_start = hat;
    } else if (hat == SDL_HAT_CENTERED) {
      capture_.hat_at_start = hat;  // let go: the next press counts
    } else if (hat != capture_.hat_at_start) {
      REXLOG_WARN(
          "wheel: setup: the wheel's own d-pad was pressed; it is the d-pad already, "
          "nothing to assign");
      CaptureFinish(WheelCaptureStatus::kOwnDpad);
      return;
    }
    for (CaptureDevice& device : capture_.devices) {
      for (size_t button = 0; button < device.held_at_start.size(); ++button) {
        const bool down = SDL_GetJoystickButton(device.joystick, static_cast<int>(button));
        if (settling || device.held_at_start[button]) {
          // Held when the capture began: it counts once it has been let go.
          device.held_at_start[button] = down ? 1 : 0;
          continue;
        }
        if (down) {
          finish(device, static_cast<int>(button), 0, false);
          return;
        }
      }
    }
    return;
  }

  // An axis: the one that moved furthest from where it rested wins, once that
  // is far enough and the player has let go again (or held it a moment).
  const int threshold = capture_.kind == WheelCaptureKind::kSteering ? 3000 : kCaptureThreshold;
  for (size_t d = 0; d < capture_.devices.size(); ++d) {
    CaptureDevice& device = capture_.devices[d];
    for (size_t axis = 0; axis < device.rest.size(); ++axis) {
      const int value = SDL_GetJoystickAxis(device.joystick, static_cast<int>(axis));
      if (settling) {
        device.rest[axis] = device.low[axis] = device.high[axis] = device.peak_value[axis] = value;
        continue;
      }
      device.low[axis] = std::min(device.low[axis], value);
      device.high[axis] = std::max(device.high[axis], value);
      const int distance = std::abs(value - device.rest[axis]);
      if (distance > std::abs(device.peak_value[axis] - device.rest[axis])) {
        device.peak_value[axis] = value;
      }
      if (distance > capture_.best_peak) {
        capture_.best_peak = distance;
        capture_.best_device = static_cast<int>(d);
        capture_.best_axis = static_cast<int>(axis);
      }
    }
  }
  if (settling || capture_.best_device < 0 || capture_.best_peak < threshold) {
    return;
  }
  if (capture_.crossed_ms == 0) {
    capture_.crossed_ms = now;
  }
  const CaptureDevice& device = capture_.devices[capture_.best_device];
  const int axis = capture_.best_axis;
  const int now_distance = std::abs(SDL_GetJoystickAxis(device.joystick, axis) - device.rest[axis]);
  const bool away = now_distance * 10 > capture_.best_peak * 3;
  if (capture_.kind == WheelCaptureKind::kPedal) {
    // A pedal has to be pressed AND let go. One that was already held down as
    // the capture began looks, on release, exactly like a pedal being pressed
    // and held the other way: where it "rested" was the pressed end, and the
    // setting would come out upside down. So an axis that moves and does not
    // come back is not taken; after three seconds the page says to let go
    // first. (Steering is different: a wheel turned and held is the answer.)
    if (away) {
      if (now - capture_.crossed_ms < 3000) {
        return;
      }
      REXLOG_WARN(
          "wheel: setup: axis {} on \"{}\" moved and did not come back in 3 s (was the pedal held "
          "down when Assign was pressed?); nothing assigned",
          axis, device.name);
      CaptureFinish(WheelCaptureStatus::kNotReleased);
      return;
    }
  } else if (away && now - capture_.crossed_ms < 1500) {
    return;  // still turned: wait for it to be let go, or a moment more
  }
  const int rest = device.rest[axis];
  const int direction = device.peak_value[axis] > rest ? 1 : -1;
  // A pedal that rested near the centre and never went past it to the other
  // end is read from the centre (a pedal set that rests there, or half of a
  // combined-pedals axis). One whose rest was misread as the centre (a device
  // that had not reported yet) shows its real rest at the other end on release.
  bool half = false;
  if (capture_.kind == WheelCaptureKind::kPedal && rest >= -16384 && rest <= 16384) {
    half = direction > 0 ? device.low[axis] >= -16384 : device.high[axis] <= 16384;
  }
  finish(device, axis, direction, half);
}

bool SDLWheel::CapturePoll(WheelCaptureResult* out) {
  if (capture_.active) {
    if (!has_device()) {
      CaptureFinish(WheelCaptureStatus::kCancelled);
    } else {
      CaptureStep();
    }
  }
  if (capture_.result_pending) {
    capture_.result_pending = false;
    if (out)
      *out = capture_.result;
    return true;
  }
  if (!capture_.active) {
    return false;
  }
  if (out) {
    *out = WheelCaptureResult{};
    out->status = WheelCaptureStatus::kWaiting;
    out->kind = capture_.kind;
    out->seconds_left =
        std::max(0.0f, kWheelCaptureSeconds -
                           static_cast<float>(SDL_GetTicks() - capture_.start_ms) / 1000.0f);
  }
  return true;
}

// ── Force feedback ───────────────────────────────────────────────────────────
// A title defines a handful of effects once (FFSetEffects), then starts and
// stops them (FFOperate) and sets one overall gain (FFSetGain). Each effect
// becomes one SDL haptic effect on the steering axis, of unlimited length, made
// once and then run or stopped. The title's gain times the player's strength
// setting is scaled into every effect's level, coefficients and saturation
// here, and a device with a gain control is held at 100 %: a driver that does
// not apply its gain to a condition effect (a spring) would otherwise leave
// the strength setting doing nothing to it. A setting changed while the game
// runs updates the effects in place.

namespace {

// The effect types of SDL this file can make.
constexpr uint32_t kForceFeatures = SDL_HAPTIC_CONSTANT | SDL_HAPTIC_SPRING | SDL_HAPTIC_DAMPER |
                                    SDL_HAPTIC_INERTIA | SDL_HAPTIC_FRICTION;
constexpr uint32_t kMaxFFLogLines = 3000;

// How often a value the title streams (FFUpdateEffect) goes to the device. A
// change of at least kUpdateStep of the wheel's full force goes at once, but not
// within kUpdateMinMs of the last one (125 a second at most); a smaller one waits
// until kUpdateSmallMs after the last one, so noise of a step or two is not worth
// a message while a slow drift still arrives. Outside that limit: a change to "no
// force", and what a pause, the game's gain or a setting does. While a device
// refuses updates the effect is stopped on it, so there is no force to change.
constexpr uint64_t kUpdateMinMs = 8;
constexpr uint64_t kUpdateSmallMs = 100;
constexpr int kUpdateStep = 328;  // 1 % of 32767
// A force that is updated lasts only while updates come: after kWatchMs without
// one it fades out over kFadeOutMs. After any time without force it fades in over
// kFadeInMs, so that one that pushes the wrong way is not there all at once.
constexpr uint64_t kWatchMs = 250;
constexpr uint64_t kFadeOutMs = 150;
constexpr uint64_t kFadeInMs = 750;
// The rumble: at most 30 changes a second (a stop never waits); one of less than
// 2 % of the wheel's force waits longer. A refusal is tried again after a while.
constexpr uint64_t kRumbleMinMs = 33;
constexpr uint64_t kRumbleSmallMs = 250;
constexpr uint64_t kRumbleRefusedMs = 5000;
constexpr int kRumbleStep = 655;
constexpr Uint16 kRumblePeriodMs = 40;  // 25 a second: a buzz, not a shove
// After a refused update the effect is stopped; one try a second to go on.
constexpr uint64_t kUpdateRefusedMs = 1000;
// When the device is asked whether an updated force still plays: soon after its
// start, then once a second, and a "no" is asked about once more. It is started
// again at once, but with no "yes" in between only so many times in a row, then
// once in a while.
constexpr uint64_t kAskAfterStartMs = 300;
constexpr uint64_t kAskPlayingMs = 1000;
constexpr uint64_t kAskOnceMoreMs = 100;
constexpr uint32_t kRepairsInARow = 3;
constexpr uint64_t kRepairRestMs = 10000;

// SDL's code for Windows turns a length into microseconds in 32 bits: `length *
// 1000UL`. For SDL_HAPTIC_INFINITY that is 4,294,966,296, 71.6 minutes, and not
// DirectInput's INFINITE. A wheel that keeps milliseconds in 16 bits may make 35
// seconds of it. The SDK builds SDL with a patch that sends INFINITE, and defines
// REX_SDL_HAPTIC_ENDLESS with it (thirdparty/CMakeLists.txt).
#ifdef REX_SDL_HAPTIC_ENDLESS
constexpr bool kSdlSendsEndless = true;
#else
// (SDL's code for macOS has the same product; nothing is done about it here.)
constexpr bool kSdlSendsEndless = !REX_PLATFORM_WIN32 && !REX_PLATFORM_MAC;
#endif
// Only for a Windows build with an SDL that lacks the patch: an effect that has
// played for an hour is started again, which begins its time anew; one the title
// updates already after half an hour if there is no force on it just then, so
// that nothing can be felt.
constexpr bool kEndlessEnds = REX_PLATFORM_WIN32 && !kSdlSendsEndless;
constexpr uint64_t kPlayAgainMs = 60 * 60 * 1000;
constexpr uint64_t kPlayAgainQuietMs = 30 * 60 * 1000;

// The log of a streamed force: a line for a change of a quarter of the wheel's
// force (or to and from none), at most four a second, and a summary a second.
constexpr float kStreamLogStep = 0.25f;
constexpr uint64_t kStreamLogMs = 250;
constexpr uint64_t kStreamSummaryMs = 1000;

const char* EffectTypeName(uint32_t type) {
  switch (type) {
    case kFFEffectConstant:
      return "constant force";
    case kFFEffectSpring:
      return "spring";
    case kFFEffectDamper:
      return "damper";
    case kFFEffectInertia:
      return "inertia";
    case kFFEffectFriction:
      return "friction";
    default:
      return "unknown effect";
  }
}

std::string FeatureList(uint32_t features) {
  static constexpr std::pair<uint32_t, const char*> kNames[] = {
      {SDL_HAPTIC_CONSTANT, "constant force"},
      {SDL_HAPTIC_SPRING, "spring"},
      {SDL_HAPTIC_DAMPER, "damper"},
      {SDL_HAPTIC_INERTIA, "inertia"},
      {SDL_HAPTIC_FRICTION, "friction"},
      {SDL_HAPTIC_SINE, "sine"},
      {SDL_HAPTIC_SQUARE, "square"},
      {SDL_HAPTIC_TRIANGLE, "triangle"},
      {SDL_HAPTIC_SAWTOOTHUP, "sawtooth up"},
      {SDL_HAPTIC_SAWTOOTHDOWN, "sawtooth down"},
      {SDL_HAPTIC_RAMP, "ramp"},
      {SDL_HAPTIC_CUSTOM, "custom"},
      {SDL_HAPTIC_GAIN, "gain"},
      {SDL_HAPTIC_AUTOCENTER, "autocenter"},
      {SDL_HAPTIC_STATUS, "status"},
  };
  std::string out;
  for (const auto& [bit, name] : kNames) {
    if (features & bit) {
      if (!out.empty())
        out += ", ";
      out += name;
    }
  }
  return out.empty() ? "none" : out;
}

// -1..1 as SDL's signed 16-bit level.
Sint16 Level16(float unit) {
  return static_cast<Sint16>(std::lround(std::clamp(unit, -1.0f, 1.0f) * 32767.0f));
}

// 0..1 as SDL's unsigned 16-bit saturation.
Uint16 Saturation16(float unit) {
  return static_cast<Uint16>(std::lround(std::clamp(unit, 0.0f, 1.0f) * 65535.0f));
}

// wheel_force_feedback_dead_zone as SDL's condition dead band. SDL's 0xFFFF is
// the whole axis range, centre to each end being half of it (SDL's DirectInput
// and Logitech drivers take deadband / 2 either side of the centre), so N % of
// the travel either side of the centre is N % of 0xFFFF.
Uint16 DeadBand16() {
  const int percent = std::clamp(REXCVAR_GET(wheel_force_feedback_dead_zone), 0, 100);
  return static_cast<Uint16>(std::lround(static_cast<float>(percent) / 100.0f * 65535.0f));
}

// wheel_force_feedback_centring as a factor, 0..2.
float CentringFactor() {
  return static_cast<float>(std::clamp(REXCVAR_GET(wheel_force_feedback_centring), 0, 200)) /
         100.0f;
}

// A centring spring: one that pulls the rim back to the middle (coefficients
// not below 0). A title may also have an uncentring one (negative
// coefficients), which the centring strength leaves alone.
bool IsCentringSpring(const FFEffect& def) {
  return def.type == kFFEffectSpring && def.positive_coefficient >= 0 &&
         def.negative_coefficient >= 0 &&
         (def.positive_coefficient > 0 || def.negative_coefficient > 0);
}

// Why a title's effect is not played although the title runs it: a setting
// leaves it out. Null when it plays.
const char* MutedBy(const FFEffect& def) {
  if (IsCentringSpring(def) && REXCVAR_GET(wheel_force_feedback_centring) <= 0) {
    return "wheel_force_feedback_centring is 0";
  }
  // The inertia the title runs while driving has negative coefficients: it
  // pushes the rim along the way it already moves, which makes it feel light.
  if (def.type == kFFEffectInertia && !REXCVAR_GET(wheel_force_feedback_light_steering) &&
      (def.positive_coefficient < 0 || def.negative_coefficient < 0)) {
    return "wheel_force_feedback_light_steering is off";
  }
  return nullptr;
}

// wheel_force_feedback_reverse is retired (see its definition): said once.
void SayRetiredReverse(bool* said) {
  if (*said || !REXCVAR_GET(wheel_force_feedback_reverse)) {
    return;
  }
  *said = true;
  REXLOG_WARN(
      "wheel: wheel_force_feedback_reverse is retired and ignored: a collision now pushes the "
      "way it did with it set to true. wheel_force_feedback_flip_push turns the push around");
}

const char* TestName(WheelFFTestKind kind) {
  switch (kind) {
    case WheelFFTestKind::kSpring:
      return "Centring spring";
    case WheelFFTestKind::kPushLeft:
      return "Push left";
    case WheelFFTestKind::kPushRight:
      return "Push right";
    default:
      return "Stop";
  }
}

}  // namespace

bool SDLWheel::FFSay(bool always) {
  if (!always && !REXCVAR_GET(wheel_log) && joystick_ != nullptr) {
    return false;
  }
  if (ff_log_lines_ >= kMaxFFLogLines) {
    return false;
  }
  if (++ff_log_lines_ == kMaxFFLogLines) {
    REXLOG_WARN("wheel: force feedback: {} lines logged, saying no more", kMaxFFLogLines);
    return false;
  }
  return true;
}

void SDLWheel::OpenHaptic() {
  if (!joystick_ || haptic_) {
    return;
  }
  SayRetiredReverse(&retired_reverse_said_);
  if (!REXCVAR_GET(wheel_force_feedback)) {
    haptic_why_not_ =
        "Force feedback was switched off when the wheel was found. Switch it on and start the "
        "game again.";
    REXLOG_WARN("wheel: force feedback is switched off in the settings");
    return;
  }
  // SDL's haptic subsystem is started for a wheel only: a player with a gamepad
  // never loads it. Its start-up walks SDL's joystick list, so it runs with
  // that list locked.
  if (!haptic_subsystem_) {
    SDL_LockJoysticks();
    const bool started = SDL_InitSubSystem(SDL_INIT_HAPTIC);
    SDL_UnlockJoysticks();
    if (!started) {
      haptic_why_not_ = "SDL's force-feedback support did not start (see the log).";
      REXLOG_WARN("wheel: no force feedback: SDL's haptic subsystem did not start: {}",
                  SDL_GetError());
      return;
    }
    haptic_subsystem_ = true;
  }
  if (!SDL_IsJoystickHaptic(joystick_)) {
    haptic_why_not_ = "This wheel offers no force feedback that SDL can drive.";
    REXLOG_WARN(
        "wheel: no force feedback: \"{}\" offers none that SDL can drive (steering and "
        "pedals work without it)",
        name_);
    return;
  }
  SDL_Haptic* haptic = SDL_OpenHapticFromJoystick(joystick_);
  if (!haptic) {
    haptic_why_not_ = "The wheel's force feedback could not be opened (see the log).";
    REXLOG_WARN("wheel: no force feedback: could not open it on \"{}\": {}", name_, SDL_GetError());
    return;
  }
  const uint32_t features = SDL_GetHapticFeatures(haptic);
  if (!(features & kForceFeatures)) {
    haptic_why_not_ =
        "This wheel has none of the force-feedback effects a wheel game uses (it offers: " +
        FeatureList(features) + ").";
    REXLOG_WARN(
        "wheel: no force feedback: \"{}\" has none of the effects a wheel game uses (it "
        "offers: {})",
        name_, FeatureList(features));
    SDL_CloseHaptic(haptic);
    return;
  }
  haptic_ = haptic;
  haptic_features_ = features;
  haptic_why_not_.clear();
  device_gain_percent_ = -1;
  // The game supplies its own centring spring; the device's would add to it.
  if (features & SDL_HAPTIC_AUTOCENTER) {
    SDL_SetHapticAutocenter(haptic, 0);
  }
  REXLOG_WARN("wheel: force feedback on \"{}\": {} (room for {} effects); {}", name_,
              FeatureList(features), SDL_GetMaxHapticEffects(haptic),
              kSdlSendsEndless ? "a force without an end is sent as endless"
              : kEndlessEnds   ? "a force without an end is sent as one of 71.6 minutes (this "
                                 "build's SDL lacks the change) and started again after an hour"
                               : "a force without an end is sent as one of 71.6 minutes");
  haptic_lost_ = false;
  haptic_retries_ = 0;
  // A wheel plugged back in while the game runs: give it what the game last
  // asked for. No reopening (RecoverHaptic) from inside this loop: a nested
  // open would make every effect, and this loop would then make the rest of
  // them a second time, leaving the first copies playing with nothing that
  // knows their ids.
  haptic_opening_ = true;
  for (Effect& effect : effects_) {
    CreateOnDevice(effect);
    if (effect.wanted) {
      StartStop(effect, true);
    }
  }
  haptic_opening_ = false;
  applied_settings_ = CurrentFFSettings();
  ApplyGain();
}

// Another program can take the wheel away while this one runs: a wheel's own
// control panel does, to play its test forces. The device then refuses every
// new effect ("Unable to create effect": a T300RS owner met it after looking at
// his driver's settings mid-game) until its force feedback is opened again,
// which takes the wheel back. So a refusal gets one such reopening, not more
// often than every three seconds; the reopening makes the game's effects
// again and starts the ones it wants.
bool SDLWheel::RecoverHaptic(const char* what, bool by_player) {
  if (!joystick_ || !haptic_ || haptic_opening_ || !REXCVAR_GET(wheel_force_feedback)) {
    return false;
  }
  // A wheel that simply cannot play one of the effects would otherwise have its
  // force feedback closed and opened every three seconds for as long as the
  // game ran. Two reopenings in a row that did not help are the last for the
  // game's own effects, until one helps (RecoverResult). A test button is a
  // player's press, not a loop: it always gets one (three seconds apart).
  // And eight in all for one device, in case a driver's refusal is cured by
  // each reopening and comes straight back.
  if (!by_player && haptic_recover_total_ == 8) {
    haptic_recover_total_ = 9;  // said once
    REXLOG_WARN(
        "wheel: the force feedback was opened again eight times for the game's effects; not done "
        "again by itself (a force feedback test button that works starts the count afresh)");
  }
  if (!by_player && (haptic_recover_fruitless_ >= 2 || haptic_recover_total_ >= 8)) {
    return false;
  }
  const uint64_t now = SDL_GetTicks();
  if (haptic_recovered_ms_ != 0 && now - haptic_recovered_ms_ < 3000) {
    return false;
  }
  haptic_recovered_ms_ = now;  // first: the reopening starts effects, which can come back here
  if (haptic_recover_fruitless_ < 2) {
    ++haptic_recover_fruitless_;  // until told otherwise
  }
  if (!by_player) {
    ++haptic_recover_total_;
  }
  REXLOG_WARN(
      "wheel: {} was refused ({}); opening the wheel's force feedback again, in case another "
      "program took the wheel in the meantime",
      what, SDL_GetError());
  CloseHaptic();
  OpenHaptic();
  if (!haptic_) {
    // It would not open (the other program may still hold the wheel). Without
    // this the wheel would have no forces until it was plugged in again:
    // FFTick tries every ten seconds for two minutes, a test button at once.
    haptic_lost_ = true;
    haptic_retry_ms_ = now;
    haptic_retries_ = 0;
    REXLOG_WARN(
        "wheel: the force feedback could not be opened again; no forces until it can be. "
        "Trying every ten seconds for two minutes; a force feedback test button tries too");
  }
  return haptic_ != nullptr;
}

// What became of the thing a reopening was for.
void SDLWheel::RecoverResult(bool helped) {
  if (helped) {
    haptic_recover_fruitless_ = 0;
  } else if (haptic_recover_fruitless_ == 2) {
    haptic_recover_fruitless_ = 3;  // said once
    REXLOG_WARN(
        "wheel: opening the force feedback again did not help twice; not done again for the "
        "game's effects. If another program has the wheel (its own control panel?), close it, "
        "then press a force feedback test button or start the game again");
  }
}

void SDLWheel::CloseHaptic() {
  if (test_.active) {
    EndTest("the wheel's force feedback was closed");
  }
  if (haptic_) {
    for (Effect& effect : effects_) {
      if (effect.sdl_id >= 0) {
        SDL_StopHapticEffect(haptic_, effect.sdl_id);
        SDL_DestroyHapticEffect(haptic_, effect.sdl_id);
      }
    }
    if (rumble_.sdl_id >= 0) {
      SDL_StopHapticEffect(haptic_, rumble_.sdl_id);
      SDL_DestroyHapticEffect(haptic_, rumble_.sdl_id);
    }
    SDL_CloseHaptic(haptic_);
    haptic_ = nullptr;
  }
  const float rumble_level = rumble_.level;
  rumble_ = Rumble{};  // made again when it is next needed
  rumble_.level = rumble_level;
  // The definitions stay (the title sends them once); nothing is on a device.
  for (Effect& effect : effects_) {
    effect.sdl_id = -1;
    effect.running = false;
    effect.playing = false;
  }
  haptic_features_ = 0;
  status_said_yes_ = false;
  device_gain_percent_ = -1;
}

float SDLWheel::GainFraction() const {
  if (!REXCVAR_GET(wheel_force_feedback) || ff_held_ || ff_paused_ || !ff_actuators_on_) {
    return 0.0f;
  }
  const float title =
      static_cast<float>(std::min(gain_, kFFGainMax)) / static_cast<float>(kFFGainMax);
  const float player = static_cast<float>(REXCVAR_GET(wheel_force_feedback_strength)) / 100.0f;
  return std::clamp(title * player, 0.0f, 1.0f);
}

float SDLWheel::EffectScale() const {
  return GainFraction();
}

float SDLWheel::StreamFactor(const Effect& effect) const {
  if (!effect.streamed) {
    return 1.0f;
  }
  if (effect.waiting) {
    return 0.0f;
  }
  const uint64_t now = SDL_GetTicks();
  float factor = std::min(1.0f, static_cast<float>(now - effect.fade_in_ms) / kFadeInMs);
  const uint64_t age = now - effect.update_ms;
  if (age > kWatchMs) {
    factor *= std::max(0.0f, 1.0f - static_cast<float>(age - kWatchMs) / kFadeOutMs);
  }
  return factor;
}

bool SDLWheel::TranslateNow(const Effect& effect, SDL_HapticEffect* out, std::string* what) const {
  const float limit = effect.streamed
                          ? static_cast<float>(std::clamp(
                                REXCVAR_GET(wheel_force_feedback_updated_limit), 0, 100)) /
                                100.0f
                          : 1.0f;
  // The limit fades too, or a force well above it would reach it at once.
  const float factor = StreamFactor(effect);
  return Translate(effect.def, EffectScale() * factor, out, what, limit * factor);
}

void SDLWheel::SetAppliedFraction(float fraction) {
  if (applied_fraction_ <= 0.0f && fraction > 0.0f) {
    // What the title sent before the pause may be long out of date.
    for (Effect& effect : effects_) {
      effect.waiting = effect.streamed;
    }
  }
  applied_fraction_ = fraction;
}

bool SDLWheel::Translate(const FFEffect& def, float scale, SDL_HapticEffect* out, std::string* what,
                         float limit) const {
  // With no device (the dry run) every effect type counts as there.
  const uint32_t features = haptic_ ? haptic_features_ : ~uint32_t(0);
  SDL_HapticEffect effect;
  SDL_zero(effect);

  if (def.type == kFFEffectConstant) {
    // A sideways push. The title's effect without the "reversed" flag is a
    // push to the RIGHT, the flagged one a push to the left (the game has one
    // of each). Which is which was settled by a real wheel in two steps: see
    // PushLevel, which makes this SDL's level.
    float rightward = std::clamp(static_cast<float>(def.magnitude) / 127.0f, -1.0f, 1.0f) * scale;
    if ((def.flags & kFFEffectFlagReversed) &&
        !REXCVAR_GET(wheel_force_feedback_ignore_direction_flag))
      rightward = -rightward;
    rightward = std::clamp(rightward, -limit, limit);
    effect.type = SDL_HAPTIC_CONSTANT;
    effect.constant.direction.type = SDL_HAPTIC_STEERING_AXIS;
    effect.constant.length = def.duration_ms ? def.duration_ms : SDL_HAPTIC_INFINITY;
    effect.constant.level = PushLevel(rightward);
    if (def.attack_ms || def.fade_ms) {
      // SDL's envelope levels run to 32767, like a level.
      const auto envelope = [scale](uint32_t level) {
        return static_cast<Uint16>(Level16(static_cast<float>(level) / 255.0f * scale));
      };
      effect.constant.attack_length = static_cast<Uint16>(std::min(def.attack_ms, 0xFFFFu));
      effect.constant.attack_level = envelope(def.attack_level);
      effect.constant.fade_length = static_cast<Uint16>(std::min(def.fade_ms, 0xFFFFu));
      effect.constant.fade_level = envelope(def.fade_level);
    }
    if (what) {
      *what = fmt::format(
          "SDL constant force on the steering axis, level {:+} (meant to turn the rim to the "
          "{}{}) (scaled to {:.0f} %)",
          effect.constant.level, rightward >= 0 ? "right" : "left",
          REXCVAR_GET(wheel_force_feedback_flip_push)
              ? "; the sign turned around by wheel_force_feedback_flip_push"
              : "",
          scale * 100.0f);
    }
    *out = effect;
    return true;
  }

  uint32_t sdl_type = 0;
  const char* sdl_name = "";
  switch (def.type) {
    case kFFEffectSpring:
      sdl_type = SDL_HAPTIC_SPRING;
      sdl_name = "spring";
      break;
    case kFFEffectDamper:
      sdl_type = SDL_HAPTIC_DAMPER;
      sdl_name = "damper";
      break;
    case kFFEffectInertia:
      sdl_type = SDL_HAPTIC_INERTIA;
      sdl_name = "inertia";
      break;
    case kFFEffectFriction:
      sdl_type = SDL_HAPTIC_FRICTION;
      sdl_name = "friction";
      // The nearest thing on a wheel without friction.
      if (!(features & SDL_HAPTIC_FRICTION) && (features & SDL_HAPTIC_DAMPER)) {
        sdl_type = SDL_HAPTIC_DAMPER;
        sdl_name = "damper (this wheel has no friction effect)";
      }
      break;
    default:
      return false;
  }
  // A spring gets the centre dead zone; the centring spring also its own
  // strength setting on top.
  const bool spring = def.type == kFFEffectSpring;
  const bool centring = IsCentringSpring(def);
  if (centring) {
    scale *= CentringFactor();
  }
  effect.type = static_cast<SDL_HapticEffectType>(sdl_type);
  effect.condition.direction.type = SDL_HAPTIC_STEERING_AXIS;
  effect.condition.length = def.duration_ms ? def.duration_ms : SDL_HAPTIC_INFINITY;
  effect.condition.right_coeff[0] =
      Level16(static_cast<float>(def.positive_coefficient) / 127.0f * scale);
  effect.condition.left_coeff[0] =
      Level16(static_cast<float>(def.negative_coefficient) / 127.0f * scale);
  effect.condition.right_sat[0] =
      Saturation16(static_cast<float>(def.positive_saturation) / 255.0f * scale);
  effect.condition.left_sat[0] =
      Saturation16(static_cast<float>(def.negative_saturation) / 255.0f * scale);
  effect.condition.deadband[0] = spring ? DeadBand16() : 0;
  if (what) {
    *what = fmt::format(
        "SDL {} on the steering axis, coefficients {:+}/{:+}, saturation {}/{}, dead band {}{} "
        "(scaled to {:.0f} %{})",
        sdl_name, effect.condition.right_coeff[0], effect.condition.left_coeff[0],
        effect.condition.right_sat[0], effect.condition.left_sat[0], effect.condition.deadband[0],
        spring ? fmt::format(" ({} % either side of centre)",
                             REXCVAR_GET(wheel_force_feedback_dead_zone))
               : std::string(),
        scale * 100.0f,
        centring ? fmt::format(", centring {} %", REXCVAR_GET(wheel_force_feedback_centring))
                 : std::string());
  }
  *out = effect;
  return true;
}

// On SDL's steering axis a positive constant-force level turns the rim to the
// LEFT, so a push to the right is a negative level. From a real wheel, not
// from documentation, in two steps (a Thrustmaster T300RS on Windows):
//   * 2026-12-14: in a race a wall pushed the car toward it; with the levels
//     the game's two effects are sent at turned around, the push was right.
//     That settled the LEVELS of the game's effects, and they have not changed
//     since.
//   * 2026-12-16: the test buttons, which push a known way, turned the rim the
//     wrong way: "Push left" (then a negative level) turned it right. So it is
//     the meaning of the sign that was wrong, and with it the names of the
//     game's two effects: the unflagged one is the push to the right.
// (It fits DirectInput, where a force's direction is where it comes from.)
// wheel_force_feedback_flip_push turns it around for a wheel that disagrees.
Sint16 SDLWheel::PushLevel(float rightward) const {
  if (REXCVAR_GET(wheel_force_feedback_flip_push)) {
    rightward = -rightward;
  }
  return Level16(-rightward);
}

bool SDLWheel::DeviceHasType(const SDL_HapticEffect& effect) const {
  return haptic_ != nullptr && (haptic_features_ & effect.type) != 0;
}

void SDLWheel::CreateOnDevice(Effect& effect) {
  effect.sdl_id = -1;
  effect.update_refused = false;  // a new effect on the device: its first refusal is said
  effect.running = false;
  effect.playing = false;
  effect.sent_valid = false;
  effect.halted = false;
  effect.waiting = effect.streamed;
  const FFEffect& def = effect.def;
  std::string title_side;
  if (def.type == kFFEffectConstant) {
    title_side = fmt::format("{}, magnitude {}, flags {:X}", EffectTypeName(def.type),
                             def.magnitude, def.flags);
  } else {
    title_side =
        fmt::format("{}, coefficients {:+}/{:+}, saturation {}/{}", EffectTypeName(def.type),
                    def.positive_coefficient, def.negative_coefficient, def.positive_saturation,
                    def.negative_saturation);
  }

  SDL_HapticEffect sdl_effect;
  std::string what;
  std::string outcome;
  if (!TranslateNow(effect, &sdl_effect, &what)) {
    what = fmt::format("type {} has no SDL counterpart", def.type);
    outcome = "not played";
  } else if (!haptic_) {
    outcome = joystick_ ? "kept for when the wheel's force feedback is open again"
                        : "no device (dry run)";
    MarkSent(effect, sdl_effect);
  } else if (!DeviceHasType(sdl_effect)) {
    outcome = "this wheel has no such effect: not played";
  } else {
    const SDL_HapticEffectID id = SDL_CreateHapticEffect(haptic_, &sdl_effect);
    if (id < 0) {
      outcome = fmt::format("the wheel refused it ({}): not played", SDL_GetError());
      if (effect.streamed) {
        effect.halted = true;  // tried again (ResumeHalted)
        effect.refused_ms = SDL_GetTicks();
      }
    } else {
      effect.sdl_id = id;
      MarkSent(effect, sdl_effect);
      outcome = "loaded";
    }
  }
  if (const char* muted = MutedBy(def)) {
    outcome += fmt::format("; not played while {}", muted);
  }
  if (FFSay(true)) {
    REXLOG_WARN("wheel: force feedback effect {}: {} -> {}: {}", def.id, title_side, what, outcome);
  }
}

SDLWheel::FFSettings SDLWheel::CurrentFFSettings() const {
  FFSettings settings;
  settings.flip = REXCVAR_GET(wheel_force_feedback_flip_push);
  settings.centring = REXCVAR_GET(wheel_force_feedback_centring);
  settings.dead_zone = REXCVAR_GET(wheel_force_feedback_dead_zone);
  settings.light_steering = REXCVAR_GET(wheel_force_feedback_light_steering);
  settings.ignore_flag = REXCVAR_GET(wheel_force_feedback_ignore_direction_flag);
  settings.updated_limit = REXCVAR_GET(wheel_force_feedback_updated_limit);
  return settings;
}

// The effects again, at the strength, centring, dead zone and direction of
// now, updated in place on the device. Each is logged as it is sent (in the
// dry run too, where nothing is sent), with `why`: in any log when `always`
// (a player's setting), else only with wheel_log or in the dry run (the game's
// gain, which changes every few seconds while driving). A refusal is always
// logged.
void SDLWheel::UpdateDeviceEffects(const char* why, bool always) {
  applied_settings_ = CurrentFFSettings();
  for (Effect& effect : effects_) {
    if (effect.halted) {
      continue;  // stopped on the device: nothing to change until it goes on (ResumeHalted)
    }
    SDL_HapticEffect sdl_effect;
    std::string what;
    if (!TranslateNow(effect, &sdl_effect, &what)) {
      continue;
    }
    std::string outcome = joystick_ ? "kept for when the wheel's force feedback is open again"
                                    : "no device (dry run)";
    bool say = always;
    if (haptic_) {
      if (effect.sdl_id < 0) {
        continue;  // not on this wheel
      }
      outcome = "updated";
      if (!SDL_UpdateHapticEffect(haptic_, effect.sdl_id, &sdl_effect)) {
        const std::string error = SDL_GetError();
        // The old force must not stay for lack of a way to change it: not one
        // the title updates, and none at all through the title's own pause.
        const bool halt = effect.streamed || ff_paused_ || !ff_actuators_on_;
        if (halt) {
          Halt(effect);
          SDL_SetError("%s", error.c_str());
        }
        // Refused like a new effect is when another program has the wheel:
        // opening the force feedback again makes every effect afresh at the
        // strength and settings of now, which is the whole of this update.
        // Once: whether it helped can only be told by the NEXT update going
        // through, and the game's gain changes every second.
        if (!update_recover_spent_) {
          update_recover_spent_ = true;
          if (RecoverHaptic("updating one of the game's effects")) {
            RecoverResult(effect.sdl_id >= 0);
            return;
          }
          if (!haptic_) {
            return;  // the reopening failed: nothing left to update (FFTick tries again)
          }
        }
        outcome =
            fmt::format("could not be updated ({}){}", error, halt ? ": stopped, no force" : "");
        // Said the first time only: the game changes its gain every second.
        say = !effect.update_refused;
        effect.update_refused = true;
      } else {
        effect.update_refused = false;
        update_recover_spent_ = false;
        MarkSent(effect, sdl_effect);
      }
    } else {
      MarkSent(effect, sdl_effect);
    }
    if (const char* muted = MutedBy(effect.def)) {
      outcome += fmt::format("; not played while {}", muted);
    }
    if (FFSay(say)) {
      REXLOG_WARN("wheel: force feedback effect {} ({}, {}): -> {}: {}", effect.def.id,
                  EffectTypeName(effect.def.type), why, what, outcome);
    }
  }
}

// The title's gain and the strength setting go into the effects (EffectScale);
// a device with a gain control is set to 100 % once and left there.
void SDLWheel::ApplyGain(bool by_player) {
  const float fraction = GainFraction();
  const bool changed = fraction != applied_fraction_;
  SetAppliedFraction(fraction);
  if (haptic_ && (haptic_features_ & SDL_HAPTIC_GAIN) && device_gain_percent_ != 100) {
    device_gain_percent_ = 100;
    if (!SDL_SetHapticGain(haptic_, 100) && FFSay(true)) {
      REXLOG_WARN("wheel: force feedback gain 100 % was refused: {}", SDL_GetError());
    }
  }
  if (changed && !effects_.empty()) {
    UpdateDeviceEffects(by_player ? "strength setting changed" : "the game's gain changed",
                        by_player);
  }
}

// `run` is the title's word. An effect a setting leaves out (MutedBy) is kept
// stopped on the device while the title runs it.
void SDLWheel::StartStop(Effect& effect, bool run) {
  effect.running = run;
  if (effect.halted) {
    return;  // stopped already; a start waits until the device takes updates (ResumeHalted)
  }
  if (!haptic_ || effect.sdl_id < 0) {
    return;
  }
  const bool play = run && MutedBy(effect.def) == nullptr;
  if (run && !play && !effect.playing) {
    return;  // left out, and not playing
  }
  const bool ok = play ? SDL_RunHapticEffect(haptic_, effect.sdl_id, 1)
                       : SDL_StopHapticEffect(haptic_, effect.sdl_id);
  if (!ok && play) {
    const std::string error = SDL_GetError();
    if (RecoverHaptic("starting one of the game's effects")) {
      // Opened again: every effect the game wants was made and started there,
      // this one included (OpenHaptic), which says whether it helped.
      RecoverResult(effect.playing);
      return;
    }
    SDL_SetError("%s", error.c_str());
  }
  effect.playing = play && ok;
  if (effect.playing) {
    MarkStarted(effect, SDL_GetTicks());
  }
  if (!ok && FFSay(true)) {
    REXLOG_WARN("wheel: force feedback effect {} could not be {}: {}", effect.def.id,
                play ? "started" : "stopped", SDL_GetError());
  }
}

void SDLWheel::FFTick() {
  TestTick();
  if (haptic_lost_ && joystick_ && !haptic_ && haptic_retries_ < 12 &&
      REXCVAR_GET(wheel_force_feedback)) {
    const uint64_t now = SDL_GetTicks();
    if (now - haptic_retry_ms_ >= 10000) {
      haptic_retry_ms_ = now;
      ++haptic_retries_;
      OpenHaptic();  // clears haptic_lost_ when it opens
      if (haptic_) {
        REXLOG_WARN("wheel: the force feedback is open again");
      } else if (haptic_retries_ == 12) {
        REXLOG_WARN(
            "wheel: the force feedback did not open in two minutes; not tried again by itself. "
            "A force feedback test button tries, and so does plugging the wheel in again");
      }
    }
  }
  if (!has_force_feedback()) {
    return;
  }
  const FFSettings now = CurrentFFSettings();
  if (now != applied_settings_) {
    const FFSettings before = applied_settings_;
    std::string what;
    const auto add = [&what](std::string text) { what += (what.empty() ? "" : ", ") + text; };
    if (now.flip != before.flip)
      add(fmt::format("flip push {}", now.flip ? "on" : "off"));
    if (now.centring != before.centring)
      add(fmt::format("centring {} %", now.centring));
    if (now.dead_zone != before.dead_zone)
      add(fmt::format("dead zone {} %", now.dead_zone));
    if (now.light_steering != before.light_steering)
      add(fmt::format("light steering {}", now.light_steering ? "on" : "off"));
    if (now.ignore_flag != before.ignore_flag)
      add(fmt::format("direction flag {}", now.ignore_flag ? "ignored" : "used"));
    if (now.updated_limit != before.updated_limit)
      add(fmt::format("limit of an updated force {} %", now.updated_limit));
    UpdateDeviceEffects(what.c_str(), true);
    // An effect a setting now leaves out (or no longer does) is stopped or
    // started again where the title runs it.
    if (now.light_steering != before.light_steering ||
        (now.centring <= 0) != (before.centring <= 0)) {
      for (Effect& effect : effects_) {
        if (!effect.running) {
          continue;
        }
        // Only an effect whose "left out" changed: starting one that plays
        // already starts it over on the wheel. (One the wheel does not have
        // is not played either way.)
        const char* muted = MutedBy(effect.def);
        if ((haptic_ && effect.sdl_id < 0) || (muted == nullptr) == effect.playing) {
          continue;
        }
        StartStop(effect, true);
        if (FFSay(true)) {
          REXLOG_WARN("wheel: force feedback: {} (effect {}), which the game runs now: {}{}",
                      EffectTypeName(effect.def.type), effect.def.id,
                      muted ? "left out, " : "played", muted ? muted : "");
        }
      }
    }
  }
  if (GainFraction() != applied_fraction_) {
    ApplyGain(true);  // the game's own gain is applied as it is sent (FFSetGain)
  }
  FFWatch();
  KeepPlaying();
  SyncRumble();
}

bool SDLWheel::FFReset() {
  if (!has_force_feedback()) {
    return false;
  }
  if (haptic_) {
    for (Effect& effect : effects_) {
      if (effect.sdl_id >= 0) {
        SDL_StopHapticEffect(haptic_, effect.sdl_id);
        SDL_DestroyHapticEffect(haptic_, effect.sdl_id);
      }
    }
  }
  const size_t had = effects_.size();
  effects_.clear();
  gain_ = kFFGainMax;
  ff_paused_ = false;
  // (DirectInput's reset leaves the actuators off. Here they are on after one:
  // a title that sends a reset and never "actuators on" has its forces.)
  ff_actuators_on_ = true;
  rumble_.level = 0.0f;
  SyncRumble();
  ApplyGain();
  if (FFSay(false)) {
    REXLOG_WARN(
        "wheel: force feedback: device reset -> {} effects stopped and removed, gain back to full",
        had);
  }
  return true;
}

bool SDLWheel::FFSetEffects(const FFEffect* effects, size_t count) {
  if (!has_force_feedback()) {
    return false;
  }
  SayRetiredReverse(&retired_reverse_said_);  // the dry run has no OpenHaptic
  if (effects_.empty()) {
    applied_settings_ = CurrentFFSettings();  // what the effects are made with
  }
  for (size_t i = 0; i < count; ++i) {
    const FFEffect& def = effects[i];
    auto found = std::find_if(effects_.begin(), effects_.end(),
                              [&def](const Effect& effect) { return effect.def.id == def.id; });
    if (found == effects_.end()) {
      // A title has a handful; a list that keeps growing is a title gone wrong.
      if (effects_.size() >= 64) {
        continue;
      }
      effects_.emplace_back();
      found = effects_.end() - 1;
    } else if (haptic_ && found->sdl_id >= 0) {
      SDL_StopHapticEffect(haptic_, found->sdl_id);
      SDL_DestroyHapticEffect(haptic_, found->sdl_id);
    }
    const bool wanted = found->wanted;
    found->def = def;
    found->streamed = found->streamed && def.type == kFFEffectConstant;
    found->pending = false;
    CreateOnDevice(*found);
    if (wanted) {
      StartStop(*found, true);
    }
  }
  return true;
}

bool SDLWheel::FFOperate(const FFOperation* operations, size_t count) {
  if (!has_force_feedback()) {
    return false;
  }
  // A title may send "stop, start" for an effect that is to keep playing, every
  // few frames: only what the list comes to is passed on.
  for (size_t i = 0; i < count; ++i) {
    const FFOperation& operation = operations[i];
    const auto found =
        std::find_if(effects_.begin(), effects_.end(),
                     [&operation](const Effect& effect) { return effect.def.id == operation.id; });
    if (found == effects_.end()) {
      if (FFSay(true)) {
        REXLOG_WARN("wheel: force feedback: operation {} on effect {}, which was never defined",
                    operation.op, operation.id);
      }
      continue;
    }
    if (operation.op == kFFOperationStart) {
      found->wanted = true;
      // One with an end of its own may be over: this start is a new one.
      found->start_again = found->def.duration_ms != 0;
    } else if (operation.op == kFFOperationStop) {
      found->wanted = false;
    } else if (FFSay(true)) {
      REXLOG_WARN("wheel: force feedback: unknown operation {} on effect {}", operation.op,
                  operation.id);
    }
  }
  std::string changes;
  for (Effect& effect : effects_) {
    if (effect.wanted == effect.running && !(effect.wanted && effect.start_again)) {
      continue;
    }
    effect.start_again = false;
    if (effect.wanted && effect.streamed) {
      // Not from the force it was stopped with.
      effect.waiting = true;
      SendUpdate(effect, false);
    }
    StartStop(effect, effect.wanted);
    if (!changes.empty())
      changes += ", ";
    const char* muted = effect.wanted ? MutedBy(effect.def) : nullptr;
    changes += fmt::format("{} {} (effect {}{}{})", effect.wanted ? "start" : "stop",
                           EffectTypeName(effect.def.type), effect.def.id,
                           (haptic_ && effect.sdl_id < 0) ? ", not on this wheel" : "",
                           muted ? fmt::format(", left out: {}", muted) : std::string());
  }
  if (!changes.empty() && FFSay(false)) {
    REXLOG_WARN("wheel: force feedback: {}", changes);
  }
  return true;
}

void SDLWheel::MarkSent(Effect& effect, const SDL_HapticEffect& sdl_effect) {
  effect.sent = sdl_effect;
  effect.sent_valid = true;
  effect.sent_ms = SDL_GetTicks();
}

// A title that makes its whole steering force out of one constant force sends
// its new size here at every step of a race. No text is made and nothing is
// allocated on this path unless a log line is due.
bool SDLWheel::FFUpdateEffect(const FFEffect& def) {
  if (!has_force_feedback()) {
    return false;
  }
  const auto found = std::find_if(effects_.begin(), effects_.end(),
                                  [&def](const Effect& effect) { return effect.def.id == def.id; });
  if (found == effects_.end()) {
    if (!update_unknown_said_) {
      update_unknown_said_ = true;
      REXLOG_WARN(
          "wheel: force feedback: an update for effect {}, which was never defined (or went with a "
          "reset): nothing done (said once)",
          def.id);
    }
    return true;
  }
  if (found->def.type != def.type) {
    // Another kind of effect cannot be made of it in place. A push made this way
    // begins like any updated one, with no force.
    found->streamed = def.type == kFFEffectConstant;
    return FFSetEffects(&def, 1);
  }
  if (def.type != kFFEffectConstant) {
    // A spring or the like holds by itself: its new values are for good, and
    // there need not be another update.
    found->def = def;
    SendUpdate(*found, true);
    return true;
  }
  const uint64_t now = SDL_GetTicks();
  if (!found->streamed || found->waiting || now - found->update_ms > kWatchMs) {
    found->fade_in_ms = now;
    found->start_due = true;
    found->repairs = 0;
  }
  found->def = def;
  found->streamed = true;
  found->waiting = false;
  found->update_ms = now;
  if (stream_.updates == 0) {
    stream_.since_ms = now;
    stream_.sent = 0;
    stream_.low = stream_.high = def.magnitude;
    stream_.left = stream_.right = 0.0f;
  }
  ++stream_.updates;
  stream_.low = std::min(stream_.low, def.magnitude);
  stream_.high = std::max(stream_.high, def.magnitude);
  const uint64_t sent_before = found->sent_ms;
  SendUpdate(*found, true);
  KeepUpdatedPlaying(*found);
  if (EffectScale() > 0.0f) {
    tally_.low = tally_.updates == 0 ? def.magnitude : std::min(tally_.low, def.magnitude);
    tally_.high = tally_.updates == 0 ? def.magnitude : std::max(tally_.high, def.magnitude);
    ++tally_.updates;
    tally_.sent += found->sent_valid && found->sent_ms != sent_before ? 1 : 0;
    if (tally_.starts > 0) {
      // Not `now`: it may have been started since, a millisecond later or more.
      tally_.longest_ms = std::max(tally_.longest_ms, SDL_GetTicks() - found->started_ms);
    }
    if (found->sent_valid && found->sent.type == SDL_HAPTIC_CONSTANT) {
      // PushLevel: a positive level is a push to the left, unless flipped.
      const int level = found->sent.constant.level;
      int& side =
          (level > 0) != REXCVAR_GET(wheel_force_feedback_flip_push) ? tally_.left : tally_.right;
      side = std::max(side, std::abs(level));
    }
  }
  StreamSay(*found);
  StreamSummary(false);
  return true;
}

// DirectInput takes an update of an effect that is not playing, keeps it and
// answers with success: nothing is felt and nothing says so. An effect stops
// playing behind the title's back when the device is taken by another program or
// is lost for a moment, which SDL's polling of the joystick puts right without a
// word, effects not included. A title that starts and stops its effects all the
// time hardly notices. One that starts a single effect when the wheel is found
// and from then on only updates it (SEGA Rally Online Arcade) would have no force
// for the rest of the run. A T300RS owner's report fits that, tests felt and a
// race dead, but his log could not show it: hence the question and the line.
void SDLWheel::KeepUpdatedPlaying(Effect& effect) {
  if (!haptic_ || effect.sdl_id < 0 || effect.halted || !effect.playing || !effect.sent_valid ||
      effect.sent.constant.level == 0) {
    return;  // the start waits for a force: one at a size of nothing is worth little
  }
  const uint64_t now = SDL_GetTicks();
  if (effect.start_due) {
    // A start of an effect that does play begins its time anew and is not felt.
    if (!SDL_RunHapticEffect(haptic_, effect.sdl_id, 1)) {
      Refused(effect, true);
      return;
    }
    effect.start_due = false;
    MarkStarted(effect, now);
    effect.ask_ms = now + kAskAfterStartMs;
    effect.said_no = false;
    return;
  }
  if (now < effect.ask_ms || !(haptic_features_ & SDL_HAPTIC_STATUS)) {
    return;
  }
  effect.ask_ms = now + kAskPlayingMs;
  if (SDL_GetHapticEffectStatus(haptic_, effect.sdl_id)) {
    status_said_yes_ = true;
    effect.said_no = false;
    effect.repairs = 0;
    return;
  }
  // A driver may always say no, or now and then by mistake, and a start again
  // costs a force that does play a dip. So nothing is done on the word of a wheel
  // that has never said yes, and one "no" is asked about once more first.
  if (!status_said_yes_) {
    return;
  }
  if (!std::exchange(effect.said_no, true)) {
    effect.ask_ms = now + kAskOnceMoreMs;
    return;
  }
  effect.said_no = false;
  if (effect.repairs >= kRepairsInARow && now - effect.started_ms < kRepairRestMs) {
    return;  // the starts seem of no use: one now and then
  }
  ++effect.repairs;
  ++tally_.restarts;
  if (FFSay(true)) {
    REXLOG_WARN(
        "wheel: force feedback effect {} was not playing on the wheel any more, though nobody "
        "stopped it: started again",
        effect.def.id);
  }
  // The rim was free a moment ago: no force first, and the title's comes back
  // little by little, like every other force that begins (StreamFactor). The
  // start goes out with the first of it.
  effect.fade_in_ms = now;
  effect.start_due = true;
  SendUpdate(effect, true);
}

void SDLWheel::MarkStarted(Effect& effect, uint64_t now) {
  effect.started_ms = now;
  if (effect.streamed) {
    ++tally_.starts;
    tally_.last_start_ms = now;
  }
}

void SDLWheel::SayTally() {
  if (tally_.updates > 0 && FFSay(true)) {
    // A force that died in a race: was it started once, long before, or often?
    std::string starts;
    if (tally_.starts > 0) {
      starts = fmt::format(
          "; starts: {}, the last {:.1f} s ago, never more than {:.1f} s without one",
          tally_.starts, static_cast<float>(SDL_GetTicks() - tally_.last_start_ms) / 1000.0f,
          static_cast<float>(tally_.longest_ms) / 1000.0f);
    } else if (haptic_) {
      starts = "; starts: 0";
    }
    const auto percent = [](int level) { return static_cast<float>(level) / 327.67f; };
    REXLOG_WARN(
        "wheel: force feedback: the game's force while it was let through: {} updates, {} {}, "
        "magnitude {:+} to {:+} of 127; strongest left {:.0f} %, right {:.0f} % of the wheel's "
        "force (strength {} %, limit {} %); {}{}",
        tally_.updates, tally_.sent, haptic_ ? "sent to the wheel" : "would be sent", tally_.low,
        tally_.high, percent(tally_.left), percent(tally_.right),
        REXCVAR_GET(wheel_force_feedback_strength), REXCVAR_GET(wheel_force_feedback_updated_limit),
        status_said_yes_
            ? fmt::format("dropped by the wheel and started again {} times", tally_.restarts)
            : std::string("the wheel never said that it plays, so a drop would not be seen"),
        starts);
  }
  tally_ = Tally{};
}

void SDLWheel::SendUpdate(Effect& effect, bool may_reopen) {
  effect.pending = false;
  if (haptic_) {
    if (!effect.halted && effect.sdl_id >= 0 && effect.streamed && effect.wanted &&
        !effect.playing && effect.running && MutedBy(effect.def) == nullptr) {
      Halt(effect);  // its start was refused: tried again like an update
    }
    if (effect.halted) {
      ResumeHalted(effect, may_reopen);
      return;
    }
    if (effect.sdl_id < 0) {
      return;  // not on this wheel
    }
  }
  SDL_HapticEffect sdl_effect;
  if (!TranslateNow(effect, &sdl_effect, nullptr)) {
    return;
  }
  const bool constant = sdl_effect.type == SDL_HAPTIC_CONSTANT;
  if (effect.sent_valid) {
    if (std::memcmp(&sdl_effect, &effect.sent, sizeof(sdl_effect)) == 0) {
      return;
    }
    const uint64_t since = SDL_GetTicks() - effect.sent_ms;
    bool due = since >= kUpdateMinMs;
    if (constant) {
      const int level = sdl_effect.constant.level;
      if (level == 0 && effect.sent.constant.level != 0) {
        due = true;
      } else if (std::abs(level - effect.sent.constant.level) < kUpdateStep) {
        due = since >= kUpdateSmallMs;
      }
    }
    if (!due) {
      effect.pending = true;
      return;
    }
  }
  if (haptic_ && !SDL_UpdateHapticEffect(haptic_, effect.sdl_id, &sdl_effect)) {
    Refused(effect, may_reopen);
    return;
  }
  MarkSent(effect, sdl_effect);
  ++stream_.sent;
  // A device that takes only "no force" is not cured.
  if (haptic_ && (!constant || sdl_effect.constant.level != 0)) {
    effect.update_refused = false;
    update_recover_spent_ = false;
  }
}

void SDLWheel::Halt(Effect& effect) {
  effect.halted = true;
  effect.refused_ms = SDL_GetTicks();
  effect.playing = false;
  effect.sent_valid = false;
  if (haptic_ && effect.sdl_id >= 0 && !SDL_StopHapticEffect(haptic_, effect.sdl_id)) {
    // It will not even stop: taken off the device, and made again later.
    SDL_DestroyHapticEffect(haptic_, effect.sdl_id);
    effect.sdl_id = -1;
  }
}

void SDLWheel::Refused(Effect& effect, bool may_reopen) {
  const std::string error = SDL_GetError();
  Halt(effect);  // first of all: the force it was left with is an old one
  if (may_reopen && !update_recover_spent_) {
    // As in UpdateDeviceEffects: one reopening, in case another program took
    // the wheel, until an update goes through again. It makes the effect anew
    // with no force (CreateOnDevice), whatever the device then does with updates.
    update_recover_spent_ = true;
    SDL_SetError("%s", error.c_str());
    if (RecoverHaptic("updating the game's steering force")) {
      RecoverResult(effect.sdl_id >= 0);
      return;
    }
    if (!haptic_) {
      return;
    }
  }
  if (!effect.update_refused && FFSay(true)) {
    REXLOG_WARN(
        "wheel: force feedback effect {} could not be updated ({}): stopped, no force; tried again "
        "once a second (said once)",
        effect.def.id, error);
  }
  effect.update_refused = true;
}

// An effect Halt stopped goes on once the device takes an update (or a new
// effect) and a start. One the title updates begins again at no force.
void SDLWheel::ResumeHalted(Effect& effect, bool may_reopen) {
  const uint64_t now = SDL_GetTicks();
  if (!effect.wanted || EffectScale() <= 0.0f || MutedBy(effect.def) != nullptr ||
      now - effect.refused_ms < kUpdateRefusedMs) {
    return;
  }
  effect.fade_in_ms = now;
  SDL_HapticEffect sdl_effect;
  if (!TranslateNow(effect, &sdl_effect, nullptr) || !DeviceHasType(sdl_effect)) {
    return;
  }
  bool ok = false;
  if (effect.sdl_id >= 0) {
    ok = SDL_UpdateHapticEffect(haptic_, effect.sdl_id, &sdl_effect);
  } else {
    effect.sdl_id = SDL_CreateHapticEffect(haptic_, &sdl_effect);
    ok = effect.sdl_id >= 0;
  }
  if (!ok || !SDL_RunHapticEffect(haptic_, effect.sdl_id, 1)) {
    Refused(effect, may_reopen);
    return;
  }
  effect.halted = false;
  effect.running = true;
  effect.playing = true;
  MarkStarted(effect, now);
  MarkSent(effect, sdl_effect);
}

void SDLWheel::KeepPlaying() {
  if (!kEndlessEnds || !haptic_) {
    return;
  }
  const uint64_t now = SDL_GetTicks();
  for (Effect& effect : effects_) {
    if (!effect.playing || effect.sdl_id < 0 || effect.def.duration_ms != 0) {
      continue;
    }
    const uint64_t played = now - effect.started_ms;
    const bool quiet = effect.streamed && effect.sent_valid &&
                       effect.sent.type == SDL_HAPTIC_CONSTANT && effect.sent.constant.level == 0;
    if (played >= kPlayAgainMs || (quiet && played >= kPlayAgainQuietMs)) {
      StartStop(effect, true);
      if (!haptic_) {
        return;  // refused, and a reopening failed
      }
    }
  }
}

bool SDLWheel::FFWatch() {
  bool active = false;
  const uint64_t now = SDL_GetTicks();
  for (Effect& effect : effects_) {
    if (!effect.streamed && !effect.halted && !effect.pending) {
      continue;
    }
    if (effect.streamed && !effect.waiting && now - effect.update_ms >= kWatchMs + kFadeOutMs) {
      effect.waiting = true;
      rumble_.level = 0.0f;  // it comes from the same steps of the title
      if (StreamLogOn() && effect.wanted && EffectScale() > 0.0f) {
        StreamSummary(true);
        StreamLine(fmt::format("no update of effect {} for {} ms: no force until the next one",
                               effect.def.id, now - effect.update_ms));
      }
    }
    // Fading, or held back by the rate limit.
    SendUpdate(effect, false);
    active = active || effect.pending || (effect.streamed && !effect.waiting);
  }
  SyncRumble();
  StreamSummary(false);
  return active;
}

bool SDLWheel::StreamLogOn() const {
  return (REXCVAR_GET(wheel_log) || joystick_ == nullptr) && stream_.lines < kMaxFFLogLines;
}

// The streamed force has a line budget of its own: a long race must not use up
// the one the other force-feedback lines share.
void SDLWheel::StreamLine(const std::string& line) {
  if (++stream_.lines == kMaxFFLogLines) {
    REXLOG_WARN("wheel: force feedback: {} lines about the updated force, saying no more",
                kMaxFFLogLines);
    return;
  }
  REXLOG_WARN("wheel: force feedback: {}", line);
}

void SDLWheel::StreamSay(const Effect& effect) {
  if (!StreamLogOn() || effect.def.type != kFFEffectConstant) {
    return;
  }
  SDL_HapticEffect sdl_effect;
  if (!TranslateNow(effect, &sdl_effect, nullptr)) {
    return;
  }
  if (effect.halted) {
    sdl_effect.constant.level = 0;
  }
  // As meant for the rim: without the player's flip, which corrects the wheel.
  float push = -static_cast<float>(sdl_effect.constant.level) / 32767.0f;
  if (REXCVAR_GET(wheel_force_feedback_flip_push)) {
    push = -push;
  }
  push += 0.0f;  // a -0 becomes 0
  stream_.now = push;
  stream_.right = std::max(stream_.right, push);
  stream_.left = std::max(stream_.left, -push);
  const uint64_t now = SDL_GetTicks();
  const bool step = !stream_.said_any || std::fabs(push - stream_.said) >= kStreamLogStep ||
                    (push == 0.0f) != (stream_.said == 0.0f);
  if (!step || (stream_.said_any && now - stream_.said_ms < kStreamLogMs)) {
    return;
  }
  stream_.said_any = true;
  stream_.said = push;
  stream_.said_ms = now;
  StreamLine(fmt::format("effect {} updated: magnitude {:+}, flags {:X} -> {}{}", effect.def.id,
                         effect.def.magnitude, effect.def.flags,
                         push == 0.0f
                             ? std::string("no force")
                             : fmt::format("the rim to the {} at {:.0f} % (level {:+})",
                                           push > 0.0f ? "right" : "left", std::fabs(push) * 100.0f,
                                           sdl_effect.constant.level),
                         effect.wanted ? "" : ", but the effect is not started"));
}

void SDLWheel::StreamSummary(bool flush) {
  if (stream_.updates == 0) {
    return;
  }
  const uint64_t elapsed = SDL_GetTicks() - stream_.since_ms;
  if (!flush && elapsed < kStreamSummaryMs) {
    return;
  }
  if (StreamLogOn()) {
    StreamLine(fmt::format(
        "{} updates in {:.1f} s, {} {}, magnitude {:+} to {:+}; strongest left {:.0f} %, right "
        "{:.0f} %; now {:+.0f} % (+ = right)",
        stream_.updates, static_cast<float>(elapsed) / 1000.0f, stream_.sent,
        haptic_ ? "sent to the wheel" : "would be sent", stream_.low, stream_.high,
        stream_.left * 100.0f, stream_.right * 100.0f, stream_.now * 100.0f));
  }
  stream_.updates = 0;
  stream_.sent = 0;
}

// The pause and the actuator switch work like FFHold: the effects stay made and
// started, only their force goes to nothing in place (or they are stopped, if the
// device refuses that). "Continue" gives a spring its force back at once; one the
// title updates waits for the next update (SetAppliedFraction). A device
// is not told to pause itself: not every driver can, and a force test from the
// settings screen has to work while the title is paused.
bool SDLWheel::FFDeviceControl(uint32_t command) {
  if (!has_force_feedback()) {
    return false;
  }
  const char* what = nullptr;
  bool paused = ff_paused_;
  bool actuators_on = ff_actuators_on_;
  switch (command) {
    case kFFDeviceActuatorsOn:
      what = "actuators on";
      actuators_on = true;
      break;
    case kFFDeviceActuatorsOff:
      what = "actuators off: no force until they are on again";
      actuators_on = false;
      break;
    case kFFDeviceStopAll:
      what = "every effect stopped";
      paused = false;
      break;
    case kFFDevicePause:
      what = "paused: no force until the game continues";
      paused = true;
      break;
    case kFFDeviceContinue:
      what = "continued";
      paused = false;
      break;
    default:
      return true;
  }
  StreamSummary(true);
  if (FFSay(false)) {
    REXLOG_WARN(
        "wheel: force feedback: device command {} ({}){}", command, what,
        paused == ff_paused_ && actuators_on == ff_actuators_on_ && command != kFFDeviceStopAll
            ? ", as it was"
            : "");
  }
  if (command == kFFDeviceStopAll) {
    // Before a pause ends, so none of them is felt for a moment.
    for (Effect& effect : effects_) {
      effect.wanted = false;
      effect.start_again = false;
      if (effect.running) {
        StartStop(effect, false);
      }
    }
  }
  ff_paused_ = paused;
  ff_actuators_on_ = actuators_on;
  const float fraction = GainFraction();
  if (fraction != applied_fraction_) {
    SetAppliedFraction(fraction);
    if (!effects_.empty()) {
      UpdateDeviceEffects(what, false);
    }
  }
  if (command == kFFDeviceStopAll) {
    rumble_.level = 0.0f;
  }
  SyncRumble();
  return true;
}

bool SDLWheel::FFSetRumble(uint16_t left, uint16_t right) {
  if (!has_force_feedback()) {
    return false;
  }
  // One motor on a wheel: the stronger of the two.
  rumble_.level = static_cast<float>(std::max(left, right)) / 65535.0f;
  SyncRumble();
  return true;
}

void SDLWheel::SyncRumble() {
  SayRumble();
  const int percent = std::clamp(REXCVAR_GET(wheel_force_feedback_rumble), 0, 100);
  const Sint16 magnitude =
      Level16(rumble_.level * static_cast<float>(percent) / 100.0f * GainFraction());
  if (magnitude == rumble_.sent || (joystick_ && !haptic_)) {
    return;
  }
  const uint64_t now = SDL_GetTicks();
  const uint64_t since = now - rumble_.sent_ms;
  if (magnitude != 0 && rumble_.sent_ms != 0 &&
      (since < kRumbleMinMs || (rumble_.sent != 0 && since < kRumbleSmallMs &&
                                std::abs(magnitude - rumble_.sent) < kRumbleStep))) {
    return;  // the next call or tick looks again
  }
  if (haptic_) {
    if (rumble_.refused && now - rumble_.refused_ms >= kRumbleRefusedMs) {
      rumble_.refused = false;
    }
    if (rumble_.refused || !(haptic_features_ & SDL_HAPTIC_SINE)) {
      if (!rumble_.said_dropped && FFSay(false)) {
        rumble_.said_dropped = true;
        REXLOG_WARN("wheel: force feedback: the game's rumble is left out: {}",
                    rumble_.refused ? "the wheel refused it" : "this wheel has no sine effect");
      }
      return;
    }
    SDL_HapticEffect effect;
    SDL_zero(effect);
    effect.type = SDL_HAPTIC_SINE;
    effect.periodic.direction.type = SDL_HAPTIC_STEERING_AXIS;
    effect.periodic.length = SDL_HAPTIC_INFINITY;
    effect.periodic.period = kRumblePeriodMs;
    effect.periodic.magnitude = magnitude;
    // No reopening of the device for a refusal here (RecoverHaptic): the forces
    // that matter do that for themselves.
    bool ok = true;
    if (magnitude == 0) {
      if (rumble_.running) {
        ok = SDL_StopHapticEffect(haptic_, rumble_.sdl_id);
        rumble_.running = false;
      }
    } else {
      if (rumble_.sdl_id < 0) {
        rumble_.sdl_id = SDL_CreateHapticEffect(haptic_, &effect);
        ok = rumble_.sdl_id >= 0;
      } else {
        ok = SDL_UpdateHapticEffect(haptic_, rumble_.sdl_id, &effect);
      }
      if (ok && !rumble_.running) {
        ok = SDL_RunHapticEffect(haptic_, rumble_.sdl_id, 1);
        rumble_.running = ok;
      }
    }
    if (!ok) {
      // Nothing may be left shaking with a value that can no longer be changed.
      if (rumble_.sdl_id >= 0) {
        SDL_StopHapticEffect(haptic_, rumble_.sdl_id);
        SDL_DestroyHapticEffect(haptic_, rumble_.sdl_id);
        rumble_.sdl_id = -1;
      }
      rumble_.running = false;
      rumble_.refused = true;
      rumble_.refused_ms = now;
      rumble_.sent = 0;
      return;
    }
  }
  rumble_.sent = magnitude;
  rumble_.sent_ms = now;
  SayRumble();
}

// That the rumble started or stopped, at most once a second.
void SDLWheel::SayRumble() {
  const bool playing = rumble_.sent != 0;
  const uint64_t now = SDL_GetTicks();
  if (rumble_.said_playing == playing || !StreamLogOn() ||
      (rumble_.said_ms != 0 && now - rumble_.said_ms < kStreamSummaryMs)) {
    return;
  }
  rumble_.said_playing = playing;
  rumble_.said_ms = now;
  StreamLine(playing ? fmt::format("the game's rumble started: {:.0f} % asked for -> SDL sine on "
                                   "the steering axis, magnitude {}, {} ms{}",
                                   rumble_.level * 100.0f, rumble_.sent, kRumblePeriodMs,
                                   haptic_ ? "" : " (dry run)")
                     : std::string("the game's rumble stopped"));
}

void SDLWheel::FFHold(bool held) {
  if (held == ff_held_) {
    return;
  }
  if (held) {
    SayTally();
  }
  ff_held_ = held;
  // The same in-place update as a change of the game's gain (ApplyGain): the
  // effects stay made and keep their running state, only their force goes to
  // nothing and comes back.
  SetAppliedFraction(GainFraction());
  if (has_force_feedback()) {
    SyncRumble();
  }
  if (has_force_feedback() && !effects_.empty()) {
    UpdateDeviceEffects(held ? "the game is held still (no force)" : "the game carries on", true);
  }
}

bool SDLWheel::FFSetGain(uint32_t gain) {
  if (!has_force_feedback()) {
    return false;
  }
  gain = std::min(gain, kFFGainMax);
  if (gain == gain_) {
    return true;
  }
  gain_ = gain;
  ApplyGain();
  if (FFSay(false)) {
    const int percent = static_cast<int>(std::lround(GainFraction() * 100.0f));
    REXLOG_WARN(
        "wheel: force feedback: gain {} of {} (strength setting {} %) -> effects scaled to {} %{}",
        gain, kFFGainMax, REXCVAR_GET(wheel_force_feedback_strength), percent,
        (haptic_ && (haptic_features_ & SDL_HAPTIC_GAIN)) ? ", the wheel's own gain held at 100 %"
                                                          : "");
  }
  return true;
}

// ── Force-feedback tests from a settings screen ──────────────────────────────
// One known force at a time, made as an effect of its own beside the title's
// (which are not touched), with a length of its own so the wheel stops it even
// if nothing else runs, and removed when its time is up. The wheel's own gain
// is held at 100 % (as always, ApplyGain) and the player's strength setting is
// in the effect, so a test is the wheel's full force at strength 100 whatever
// the title asked for. The spring test also takes the centring strength and the
// dead zone, as the title's spring does.

bool SDLWheel::GetFFTestInfo(WheelFFTestInfo* out) {
  if (!out || !present()) {
    return false;
  }
  TestTick();
  *out = WheelFFTestInfo{};
  out->dry_run = joystick_ == nullptr;
  out->enabled = REXCVAR_GET(wheel_force_feedback);
  out->flip_push = REXCVAR_GET(wheel_force_feedback_flip_push);
  out->strength_percent = REXCVAR_GET(wheel_force_feedback_strength);
  if (haptic_) {
    out->available = true;
    out->effects = fmt::format("{} (room for {} effects)", FeatureList(haptic_features_),
                               SDL_GetMaxHapticEffects(haptic_));
  } else if (out->dry_run) {
    out->available = true;
    out->effects = "every type (dry run: no device)";
  } else {
    out->why_not =
        haptic_why_not_.empty() ? "This wheel has no force feedback here." : haptic_why_not_;
  }
  out->playing = test_.active;
  out->playing_kind = test_.kind;
  if (test_.active) {
    const uint64_t now = SDL_GetTicks();
    out->seconds_left =
        test_.end_ms > now ? static_cast<float>(test_.end_ms - now) / 1000.0f : 0.0f;
  }
  out->last = test_last_;
  return true;
}

bool SDLWheel::FFTest(WheelFFTestKind kind) {
  if (!present()) {
    return false;
  }
  TestTick();
  const char* name = TestName(kind);
  if (kind == WheelFFTestKind::kStop) {
    if (test_.active) {
      EndTest("Stop pressed");
      test_last_ = "Stopped.";
    } else {
      test_last_ = "Nothing was playing.";
    }
    return true;
  }
  if (!REXCVAR_GET(wheel_force_feedback)) {
    test_last_ = fmt::format("{}: not sent, force feedback is switched off.", name);
    REXLOG_WARN("wheel: force feedback test {}: not sent, wheel_force_feedback is off", name);
    return false;
  }
  if (joystick_ && !haptic_ && haptic_lost_) {
    OpenHaptic();  // lost to another program earlier: a press tries to take it back
    if (!haptic_) {
      test_last_ = fmt::format(
          "{}: not sent. The wheel's force feedback was lost and will not open again yet. If "
          "the wheel's own control panel or another game is open, close it and press this again.",
          name);
      REXLOG_WARN(
          "wheel: force feedback test {}: not sent, the wheel's force feedback is still lost",
          name);
      return false;
    }
  }
  if (joystick_ && !haptic_) {
    test_last_ = fmt::format("{}: not sent, this wheel has no force feedback here.", name);
    REXLOG_WARN("wheel: force feedback test {}: not sent, the wheel has no force feedback open",
                name);
    return false;
  }
  if (test_.active) {
    EndTest("another test started");
  }

  const int strength = REXCVAR_GET(wheel_force_feedback_strength);
  const float unit = std::clamp(static_cast<float>(strength) / 100.0f, 0.0f, 1.0f);
  const bool spring = kind == WheelFFTestKind::kSpring;
  const uint32_t length_ms = static_cast<uint32_t>(
      std::lround((spring ? kWheelFFTestSpringSeconds : kWheelFFTestPushSeconds) * 1000.0f));
  SDL_HapticEffect effect;
  SDL_zero(effect);
  std::string what;
  if (spring) {
    // As the game's spring: the centring strength on top, and the dead zone.
    const float spring_unit = unit * CentringFactor();
    effect.type = SDL_HAPTIC_SPRING;
    effect.condition.direction.type = SDL_HAPTIC_STEERING_AXIS;
    effect.condition.length = length_ms;
    effect.condition.right_coeff[0] = effect.condition.left_coeff[0] = Level16(spring_unit);
    effect.condition.right_sat[0] = effect.condition.left_sat[0] = Saturation16(spring_unit);
    effect.condition.deadband[0] = DeadBand16();
    what = fmt::format(
        "SDL spring on the steering axis, coefficients {:+}/{:+}, saturation {}/{}, centre 0, "
        "dead band {} ({} % either side of centre), centring {} %, {} ms",
        effect.condition.right_coeff[0], effect.condition.left_coeff[0],
        effect.condition.right_sat[0], effect.condition.left_sat[0], effect.condition.deadband[0],
        REXCVAR_GET(wheel_force_feedback_dead_zone), REXCVAR_GET(wheel_force_feedback_centring),
        length_ms);
  } else {
    const bool right = kind == WheelFFTestKind::kPushRight;
    effect.type = SDL_HAPTIC_CONSTANT;
    effect.constant.direction.type = SDL_HAPTIC_STEERING_AXIS;
    effect.constant.length = length_ms;
    effect.constant.level = PushLevel(right ? unit : -unit);
    what = fmt::format(
        "SDL constant force on the steering axis, level {:+} (meant to turn the rim to the {}{}), "
        "{} ms",
        effect.constant.level, right ? "right" : "left",
        REXCVAR_GET(wheel_force_feedback_flip_push)
            ? "; the sign turned around by wheel_force_feedback_flip_push"
            : "",
        length_ms);
  }

  std::string playing;
  for (const Effect& game_effect : effects_) {
    if (game_effect.running) {
      playing += fmt::format("{}{} (effect {})", playing.empty() ? "" : ", ",
                             EffectTypeName(game_effect.def.type), game_effect.def.id);
    }
  }

  bool sent = false;
  std::string outcome;
  std::string page;
  const bool dry_run = joystick_ == nullptr;  // decided now: a reopening below may fail
  if (!haptic_) {
    outcome = "no device (dry run): not sent";
    page = fmt::format("{}: dry run, written to the log only.", name);
  } else if (!DeviceHasType(effect)) {
    outcome =
        fmt::format("this wheel has no {} effect: not sent", spring ? "spring" : "constant force");
    page = fmt::format("{}: not sent, this wheel has no {} effect.", name,
                       spring ? "spring" : "constant force");
  } else {
    ApplyGain();  // the wheel's own gain at 100 %, as for the game's effects
    const std::string gain_note = (haptic_features_ & SDL_HAPTIC_GAIN)
                                      ? "the wheel's own gain held at 100 %"
                                      : "the wheel has no gain control";
    SDL_HapticEffectID id = SDL_CreateHapticEffect(haptic_, &effect);
    // The refusal's own words, kept: a reopening below leaves SDL's error as its own.
    std::string refusal = id < 0 ? SDL_GetError() : "";
    bool reopened = false;
    if (id < 0 && RecoverHaptic("a test effect", true)) {
      reopened = true;
      id = SDL_CreateHapticEffect(haptic_, &effect);
      if (id < 0) {
        refusal = SDL_GetError();
      } else {
        haptic_recover_total_ = 0;  // a player's press got it back: the game's count starts afresh
      }
      RecoverResult(id >= 0);
    }
    if (!haptic_) {
      outcome = fmt::format(
          "the wheel refused it ({}) and its force feedback could not be opened again: not "
          "played; another program may be holding the wheel (its own control panel?)",
          refusal);
      page = fmt::format(
          "{}: the wheel refused it ({}), and its force feedback would not open again. If the "
          "wheel's own control panel or another game is open, close it and press this again.",
          name, refusal);
    } else if (id < 0) {
      outcome = fmt::format(
          "the wheel refused it ({}): not played{}; another program may be holding the wheel "
          "(its own control panel?); {}",
          refusal, reopened ? ", also after its force feedback was opened again" : "", gain_note);
      page = fmt::format(
          "{}: the wheel refused it ({}). If the wheel's own control panel or another game is "
          "open, close it and try again.",
          name, refusal);
    } else if (!SDL_RunHapticEffect(haptic_, id, 1)) {
      outcome = fmt::format("loaded, but the wheel refused to start it ({}): not played; {}",
                            SDL_GetError(), gain_note);
      page = fmt::format("{}: the wheel refused to start it ({}).", name, SDL_GetError());
      SDL_DestroyHapticEffect(haptic_, id);
    } else {
      test_.sdl_id = id;
      sent = true;
      outcome = "the wheel accepted it and was told to play it; " + gain_note;
      page = fmt::format("{}: sent, the wheel accepted it.", name);
    }
  }
  REXLOG_WARN(
      "wheel: force feedback test {}: {} at strength {} %{} -> {} (the game's effects playing now: "
      "{})",
      name, what, strength, strength > 100 ? " (sent at the wheel's full force)" : "", outcome,
      playing.empty() ? "none" : playing);
  test_last_ = page;
  if (sent || dry_run) {
    test_.active = true;
    test_.kind = kind;
    test_.end_ms = SDL_GetTicks() + length_ms + 100;
  }
  return sent || dry_run;
}

void SDLWheel::EndTest(const char* why) {
  if (!test_.active) {
    return;
  }
  test_.active = false;
  if (haptic_ && test_.sdl_id >= 0) {
    SDL_StopHapticEffect(haptic_, test_.sdl_id);
    SDL_DestroyHapticEffect(haptic_, test_.sdl_id);
  }
  const bool had_device_effect = test_.sdl_id >= 0;
  test_.sdl_id = -1;
  REXLOG_WARN("wheel: force feedback test {} ended ({}){}", TestName(test_.kind), why,
              had_device_effect ? ": its effect was removed" : "");
}

void SDLWheel::TestTick() {
  if (test_.active && SDL_GetTicks() >= test_.end_ms) {
    EndTest("its time was up");
  }
}

}  // namespace rex::input::sdl
