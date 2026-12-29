/**
 * @file        tests/unit/input/sdl_wheel_force_test.cpp
 * @brief       What a force-feedback wheel is sent, without one: the wheel code
 *              itself, on SDL's virtual joystick, with a device behind SDL's
 *              haptic calls that is made up here and a clock that does not run
 *              by itself.
 *
 * The device does what DirectInput does: an effect that is not playing takes an
 * update and answers with success, and nothing is felt.
 *
 * @license     BSD 3-Clause License
 */

#include <SDL3/SDL.h>

#include <cmath>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

namespace made_up {

struct Played {
  SDL_HapticEffect effect = {};
  bool playing = false;
  int starts = 0;
  int updates = 0;
  uint64_t started_ms = 0;
};
std::map<int, Played> effects;
int next_id = 0;
uint64_t clock_ms = 1000;
bool always_says_no = false;  // a driver whose status is of no use
int wrong_every = 0;          // one that says no by mistake at every n-th question
bool starts_do_nothing = false;
bool start_needs_force = false;  // a start at a size of nothing does nothing
bool has_status = true;          // it can be asked whether an effect plays
uint64_t ends_after_ms = 0;      // an effect made without an end has one all the same
int asked = 0;
uint64_t update_takes_ms = 0;  // a real wheel's update takes time

SDL_Haptic* const kDevice = reinterpret_cast<SDL_Haptic*>(&next_id);

Uint64 Ticks() {
  return clock_ms;
}
bool IsHaptic(SDL_Joystick*) {
  return true;
}
SDL_Haptic* Open(SDL_Joystick*) {
  return kDevice;
}
void Close(SDL_Haptic*) {
  effects.clear();
}
Uint32 Features(SDL_Haptic*) {
  return SDL_HAPTIC_CONSTANT | SDL_HAPTIC_SPRING | SDL_HAPTIC_DAMPER | SDL_HAPTIC_INERTIA |
         SDL_HAPTIC_FRICTION | SDL_HAPTIC_SINE | SDL_HAPTIC_GAIN |
         (has_status ? SDL_HAPTIC_STATUS : 0u);
}
int Room(SDL_Haptic*) {
  return 128;
}
int Create(SDL_Haptic*, const SDL_HapticEffect* effect) {
  effects[next_id].effect = *effect;
  return next_id++;
}
bool Update(SDL_Haptic*, int id, const SDL_HapticEffect* effect) {
  effects[id].effect = *effect;
  ++effects[id].updates;
  clock_ms += update_takes_ms;
  return true;
}
bool Run(SDL_Haptic*, int id, Uint32) {
  const SDL_HapticEffect& effect = effects[id].effect;
  const bool of_no_use =
      starts_do_nothing ||
      (start_needs_force && effect.type == SDL_HAPTIC_CONSTANT && effect.constant.level == 0);
  effects[id].playing = effects[id].playing || !of_no_use;
  effects[id].started_ms = clock_ms;
  ++effects[id].starts;
  return true;
}
bool Stop(SDL_Haptic*, int id) {
  effects[id].playing = false;
  return true;
}
void Destroy(SDL_Haptic*, int id) {
  effects.erase(id);
}
bool Status(SDL_Haptic*, int id) {
  ++asked;
  return has_status && effects[id].playing && !always_says_no &&
         (wrong_every == 0 || asked % wrong_every != 0);
}
bool Gain(SDL_Haptic*, int) {
  return true;
}

// Every type a title uses keeps it in the same place as these do.
Uint32 LengthOf(const SDL_HapticEffect& effect) {
  return effect.type == SDL_HAPTIC_CONSTANT ? effect.constant.length : effect.condition.length;
}
bool Plays(const Played& played) {
  return played.playing && (ends_after_ms == 0 || LengthOf(played.effect) != SDL_HAPTIC_INFINITY ||
                            clock_ms - played.started_ms < ends_after_ms);
}

// What the hands feel of constant forces now: -100 to 100, + = the rim to the
// left (a positive level, sdl_wheel.cpp, PushLevel).
int Felt() {
  int level = 0;
  for (const auto& [id, played] : effects) {
    if (Plays(played) && played.effect.type == SDL_HAPTIC_CONSTANT) {
      level += played.effect.constant.level;
    }
  }
  return static_cast<int>(std::lround(level / 327.67));
}

}  // namespace made_up

#define SDL_GetTicks made_up::Ticks
#define SDL_IsJoystickHaptic made_up::IsHaptic
#define SDL_OpenHapticFromJoystick made_up::Open
#define SDL_CloseHaptic made_up::Close
#define SDL_GetHapticFeatures made_up::Features
#define SDL_GetMaxHapticEffects made_up::Room
#define SDL_CreateHapticEffect made_up::Create
#define SDL_UpdateHapticEffect made_up::Update
#define SDL_RunHapticEffect made_up::Run
#define SDL_StopHapticEffect made_up::Stop
#define SDL_DestroyHapticEffect made_up::Destroy
#define SDL_GetHapticEffectStatus made_up::Status
#define SDL_SetHapticGain made_up::Gain
#define SDL_SetHapticAutocenter made_up::Gain
#include "../../../src/input/sdl/sdl_wheel.cpp"

#include <catch2/catch_test_macros.hpp>
#include <spdlog/sinks/callback_sink.h>

using rex::input::FFEffect;
using rex::input::FFOperation;
using rex::input::sdl::kEndlessEnds;
using rex::input::sdl::kSdlSendsEndless;
using rex::input::sdl::SDLWheel;

namespace {

// A wheel in use, with the settings a test changes back to what they are in a game.
struct Rig {
  SDLWheel wheel;
  SDL_JoystickID id = 0;

  Rig() {
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    REQUIRE(SDL_InitSubSystem(SDL_INIT_JOYSTICK | SDL_INIT_GAMEPAD));
    made_up::effects.clear();
    made_up::always_says_no = false;
    made_up::wrong_every = 0;
    made_up::starts_do_nothing = false;
    made_up::start_needs_force = false;
    made_up::has_status = true;
    // What DirectInput gets for an endless length from an SDL without the patch.
    made_up::ends_after_ms = kEndlessEnds ? 4294966 : 0;
    made_up::asked = 0;
    Set("wheel_force_feedback_strength", "100");
    Set("wheel_force_feedback_updated_limit", "100");
    Set("wheel_force_feedback_ignore_direction_flag", "false");
    Set("wheel_force_feedback_flip_push", "false");
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_WHEEL;
    desc.vendor_id = 0x346E;
    desc.product_id = 0x0004;
    desc.naxes = 3;
    desc.nbuttons = 14;
    desc.name = "Made-up wheel";
    id = SDL_AttachVirtualJoystick(&desc);
    REQUIRE(id != 0);
    REQUIRE(wheel.OnJoystickAdded(id));
    REQUIRE(wheel.has_force_feedback());
  }
  ~Rig() {
    wheel.OnJoystickRemoved(id);
    SDL_DetachVirtualJoystick(id);
  }
  static void Set(const char* name, const char* value) {
    REQUIRE(rex::cvar::SetFlagByName(name, value));
  }

  static FFEffect Push(int magnitude, uint32_t flags) {
    FFEffect push;
    push.id = 1;
    push.type = rex::input::kFFEffectConstant;
    push.flags = flags;
    push.magnitude = magnitude;
    return push;
  }

  // SEGA Rally Online Arcade: one constant force, made and started when the wheel
  // is found; from then on a new magnitude (flags 0xC) at each 16 ms step.
  void RallyConnects() {
    Set("wheel_force_feedback_ignore_direction_flag", "true");
    const FFEffect made = Push(0, 0x4);
    const FFOperation start{1, rex::input::kFFOperationStart};
    REQUIRE(wheel.FFSetEffects(&made, 1));
    REQUIRE(wheel.FFOperate(&start, 1));
  }
  void RallySteps(int magnitude, int steps) {
    for (int i = 0; i < steps; ++i) {
      made_up::clock_ms += 16;
      REQUIRE(wheel.FFUpdateEffect(Push(magnitude, 0xC)));
      wheel.FFWatch();
    }
  }
  static made_up::Played& TheEffect() {
    REQUIRE(made_up::effects.size() == 1);
    return made_up::effects.begin()->second;
  }
};

constexpr int kSecond = 63;  // steps

}  // namespace

TEST_CASE("wheel: an updated force has the size and side the title asks for", "[wheel]") {
  Rig rig;
  rig.RallyConnects();
  // Seen in races: -114 to 114 of 127; -95 is the first of a real player's race.
  rig.RallySteps(-95, kSecond);
  CHECK(made_up::Felt() == 75);
  rig.RallySteps(114, kSecond);
  CHECK(made_up::Felt() == -90);
  rig.RallySteps(-114, kSecond);
  CHECK(made_up::Felt() == 90);
  rig.RallySteps(0, 1);
  CHECK(made_up::Felt() == 0);

  SECTION("at half strength") {
    Rig::Set("wheel_force_feedback_strength", "50");
    rig.RallySteps(-95, kSecond);
    CHECK(made_up::Felt() == 37);
  }
  SECTION("no more than the limit, whatever the strength") {
    Rig::Set("wheel_force_feedback_updated_limit", "25");
    for (const char* strength : {"100", "400"}) {
      Rig::Set("wheel_force_feedback_strength", strength);
      rig.RallySteps(-95, kSecond);
      CHECK(made_up::Felt() == 25);
      rig.RallySteps(95, kSecond);
      CHECK(made_up::Felt() == -25);
    }
  }
  SECTION("the player's switch turns it around") {
    Rig::Set("wheel_force_feedback_flip_push", "true");
    rig.RallySteps(-95, kSecond);
    CHECK(made_up::Felt() == -75);
  }
}

TEST_CASE("wheel: an updated force that was stopped behind the title's back comes back",
          "[wheel]") {
  Rig rig;
  rig.RallyConnects();

  SECTION("before the race") {
    Rig::TheEffect().playing = false;  // in the menus, long after the title's one start
    made_up::clock_ms += 60000;
    rig.RallySteps(-95, kSecond);
    CHECK(made_up::Felt() == 75);
  }
  SECTION("in the race, within a second or so, and little by little") {
    rig.RallySteps(-114, 3 * kSecond);
    CHECK(made_up::Felt() == 90);
    for (int times = 0; times < 2; ++times) {
      Rig::TheEffect().playing = false;
      CHECK(made_up::Felt() == 0);
      int step = 0, before = 0, half = 0;
      for (int i = 1; i <= 2 * kSecond; ++i) {
        rig.RallySteps(-114, 1);
        const int now = made_up::Felt();
        step = std::max(step, std::abs(now - before));
        if (half == 0 && now >= 45)
          half = i;
        before = now;
      }
      CHECK(before == 90);
      CHECK(step <= 5);  // percent of the wheel's force, in 16 ms
      CHECK(half >= 20);
    }
  }
  SECTION("also after a time in which starts did nothing") {
    rig.RallySteps(-95, 5 * kSecond);
    made_up::starts_do_nothing = true;
    Rig::TheEffect().playing = false;
    rig.RallySteps(-95, 20 * kSecond);
    CHECK(made_up::Felt() == 0);
    made_up::starts_do_nothing = false;
    SECTION("without a pause") {
      rig.RallySteps(-95, 13 * kSecond);
      CHECK(made_up::Felt() == 75);
    }
    rig.wheel.FFHold(true);
    rig.wheel.FFHold(false);
    rig.RallySteps(-95, 2 * kSecond);
    CHECK(made_up::Felt() == 75);
    Rig::TheEffect().playing = false;
    rig.RallySteps(-95, 3 * kSecond);
    CHECK(made_up::Felt() == 75);
  }
  SECTION("however often and whenever it happens") {
    std::srand(7);
    for (int run = 0; run < 60; ++run) {
      // Two seconds, in which the wheel is found to say that it plays.
      rig.RallySteps(-95, 2 * kSecond);
      for (int i = 0; i < 20 * kSecond; ++i) {
        if (std::rand() % 40 == 0) {
          Rig::TheEffect().playing = false;
        }
        rig.RallySteps(std::rand() % 229 - 114, 1);
        REQUIRE(std::abs(made_up::Felt()) <= 90);
      }
      rig.RallySteps(-95, 13 * kSecond);  // and no pause
      REQUIRE(made_up::Felt() == 75);
    }
  }
  SECTION("while the app holds the title still") {
    rig.RallySteps(-95, kSecond);
    rig.wheel.FFHold(true);
    CHECK(made_up::Felt() == 0);
    Rig::TheEffect().playing = false;
    made_up::clock_ms += 5000;
    rig.wheel.FFHold(false);
    CHECK(made_up::Felt() == 0);
    rig.RallySteps(95, kSecond);
    CHECK(made_up::Felt() == -75);
  }
}

TEST_CASE("wheel: a force that plays is left alone", "[wheel]") {
  Rig rig;
  rig.RallyConnects();
  rig.RallySteps(-95, kSecond);
  const int starts = Rig::TheEffect().starts;
  rig.RallySteps(-60, 20 * kSecond);
  CHECK(Rig::TheEffect().starts == starts);
  CHECK(made_up::asked <= 22);  // once a second

  SECTION("a driver that says no from now on is not believed for ever") {
    made_up::always_says_no = true;
    rig.RallySteps(-60, 30 * kSecond);
    CHECK(Rig::TheEffect().starts <= starts + 3 + 3);  // three, then one in ten seconds
  }
  SECTION("one that has never said yes changes nothing") {
    Rig other;
    made_up::always_says_no = true;
    other.RallyConnects();
    for (int race = 0; race < 3; ++race) {
      other.RallySteps(-60, kSecond);
      int least = 100;
      for (int i = 0; i < 10 * kSecond; ++i) {
        other.RallySteps(-60, 1);
        least = std::min(least, made_up::Felt());
      }
      CHECK(least == 47);
      other.wheel.FFHold(true);
      other.wheel.FFHold(false);
    }
  }
  SECTION("nor does one that is wrong now and then") {
    for (const int every : {2, 3, 7}) {
      made_up::wrong_every = every;
      for (int i = 0; i < 60 * kSecond; ++i) {
        rig.RallySteps(-60, 1);
        REQUIRE(made_up::Felt() == 47);
      }
    }
    CHECK(Rig::TheEffect().starts == starts);
  }
  SECTION("a title that stops its force has it stopped") {
    const FFOperation stop{1, rex::input::kFFOperationStop};
    REQUIRE(rig.wheel.FFOperate(&stop, 1));
    rig.RallySteps(-95, 3 * kSecond);
    CHECK(made_up::Felt() == 0);
    CHECK(Rig::TheEffect().starts == starts);
  }
  SECTION("no force once the updates stop") {
    for (int i = 0; i < 40; ++i) {
      made_up::clock_ms += 16;
      rig.wheel.FFWatch();
    }
    CHECK(made_up::Felt() == 0);
  }
}

// Daytona USA: a push each way, a spring, a damper, made once, then started and
// stopped; no updates.
TEST_CASE("wheel: a title that starts and stops its effects is sent what it was sent before",
          "[wheel]") {
  Rig rig;
  FFEffect made[3];
  made[0] = Rig::Push(127, 0x4);
  made[1] = Rig::Push(127, 0x4 | rex::input::kFFEffectFlagReversed);
  made[1].id = 2;
  made[2].id = 4;
  made[2].type = rex::input::kFFEffectSpring;
  made[2].positive_coefficient = made[2].negative_coefficient = 127;
  made[2].positive_saturation = made[2].negative_saturation = 255;
  REQUIRE(rig.wheel.FFSetEffects(made, 3));
  // The limit for updated forces is not for these.
  Rig::Set("wheel_force_feedback_updated_limit", "25");
  const FFOperation go[] = {{4, rex::input::kFFOperationStart}, {1, rex::input::kFFOperationStart}};
  REQUIRE(rig.wheel.FFOperate(go, 2));
  CHECK(made_up::Felt() == -100);
  const FFOperation other[] = {{1, rex::input::kFFOperationStop},
                               {2, rex::input::kFFOperationStart}};
  REQUIRE(rig.wheel.FFOperate(other, 2));
  CHECK(made_up::Felt() == 100);
  for (int i = 0; i < 10 * kSecond; ++i) {
    made_up::clock_ms += 16;
    rig.wheel.FFWatch();
  }
  CHECK(made_up::Felt() == 100);
  CHECK(made_up::asked == 0);
  for (const auto& [id, played] : made_up::effects)
    CHECK(played.starts <= 1);
}

// The order of things in a T300RS owner's second log (Rally v0.1.2, no force in
// the race): the force made and started while the app holds forces off, test
// pushes, the player's yes, the race. Times are seconds since the wheel was
// found, 14:44:05 there.
TEST_CASE("wheel: a force that was started while forces were held off is there in the race",
          "[wheel]") {
  Rig rig;
  const uint64_t found_ms = made_up::clock_ms;
  // Time goes by as in the app: a look at the wheel at each step.
  const auto until = [&](double seconds) {
    while (made_up::clock_ms < found_ms + static_cast<uint64_t>(seconds * 1000.0)) {
      made_up::clock_ms += 16;
      rex::input::WheelState state;
      REQUIRE(rig.wheel.GetState(&state));
    }
  };
  // SECTION runs once for each of these.
  bool stops_in_menu = false, stops_in_race = false;
  SECTION("a wheel that does what it is told") {}
  SECTION("one that cannot be asked") {
    made_up::has_status = false;
  }
  SECTION("one that cannot be asked, and drops the force in the menu") {
    made_up::has_status = false;
    stops_in_menu = true;
  }
  SECTION("one that cannot be asked, and takes no start at a size of nothing") {
    made_up::has_status = false;
    made_up::start_needs_force = true;
  }
  SECTION("one that drops the force in the menu and in the race") {
    stops_in_menu = stops_in_race = true;
  }
  rig.wheel.OnJoystickRemoved(rig.id);  // found again, as the wheel it is now
  REQUIRE(rig.wheel.OnJoystickAdded(rig.id));

  Rig::Set("wheel_force_feedback_updated_limit", "25");
  rig.wheel.FFHold(true);
  until(84);
  rig.RallyConnects();
  CHECK(made_up::Felt() == 0);
  until(248);
  Rig::Set("wheel_force_feedback_flip_push", "true");
  until(256);
  REQUIRE(rig.wheel.FFTest(rex::input::WheelFFTestKind::kPushLeft));
  CHECK(made_up::Felt() == -100);
  until(269);
  Rig::Set("wheel_force_feedback_flip_push", "false");
  until(271);
  REQUIRE(rig.wheel.FFTest(rex::input::WheelFFTestKind::kPushLeft));
  CHECK(made_up::Felt() == 100);
  until(273.2);
  REQUIRE(rig.wheel.FFTest(rex::input::WheelFFTestKind::kPushRight));
  CHECK(made_up::Felt() == -100);
  until(290);
  if (stops_in_menu) {
    Rig::TheEffect().playing = false;
  }
  until(303);
  Rig::Set("wheel_force_feedback_updated_limit", "100");
  until(354);
  Rig::Set("wheel_force_feedback_strength", "400");
  until(412.5);
  rig.wheel.FFHold(false);
  until(415.7);
  CHECK(made_up::Felt() == 0);
  rig.RallySteps(95, kSecond);
  CHECK(made_up::Felt() == -75);
  rig.RallySteps(95, 10 * kSecond);
  if (stops_in_race) {
    Rig::TheEffect().playing = false;
  }
  rig.RallySteps(95, 16 * kSecond);
  CHECK(made_up::Felt() == -75);
  // F4 in the race, and on.
  rig.wheel.FFHold(true);
  CHECK(made_up::Felt() == 0);
  until(458.5);
  rig.wheel.FFHold(false);
  rig.RallySteps(-95, kSecond);
  CHECK(made_up::Felt() == 75);
}

// The wheel code of this program is built with the SDK's own SDL, which sends an
// endless length on Windows (REX_SDL_HAPTIC_ENDLESS). The other program,
// sdl_wheel_force_plain_sdl_test.cpp, is built as with an SDL that does not.
TEST_CASE("wheel: which SDL this is", "[wheel]") {
#if defined(WHEEL_TEST_PLAIN_SDL)
  CHECK(kEndlessEnds == bool(REX_PLATFORM_WIN32));
#else
  CHECK(!kEndlessEnds);
#endif
  CHECK((!REX_PLATFORM_LINUX || kSdlSendsEndless));
}

// Daytona USA, as its six effects are: a push each way, friction, a spring, an
// inertia, an uncentring spring. All endless, made once. While driving the spring
// and the inertia play until a push, and the game sends "stop, start" for them
// every other step.
TEST_CASE("wheel: the endless effects of a title that starts and stops them stay for hours",
          "[wheel]") {
  Rig rig;
  const auto condition = [](uint32_t id, uint32_t type, int coefficient) {
    FFEffect effect;
    effect.id = id;
    effect.type = type;
    effect.positive_coefficient = effect.negative_coefficient = coefficient;
    effect.positive_saturation = effect.negative_saturation = 255;
    return effect;
  };
  FFEffect made[] = {Rig::Push(127, 0xC),
                     Rig::Push(127, 0x4),
                     condition(3, rex::input::kFFEffectFriction, 127),
                     condition(4, rex::input::kFFEffectSpring, 127),
                     condition(5, rex::input::kFFEffectInertia, -127),
                     condition(6, rex::input::kFFEffectSpring, -127)};
  made[1].id = 2;
  REQUIRE(rig.wheel.FFSetEffects(made, 6));
  REQUIRE(made_up::effects.size() == 6);
  const int first = made_up::effects.begin()->first;
  const auto effect = [first](int id) -> const made_up::Played& {
    return made_up::effects.at(first + id - 1);
  };
  const auto all_endless = [&effect] {
    for (int id = 1; id <= 6; ++id) {
      if (made_up::LengthOf(effect(id).effect) != SDL_HAPTIC_INFINITY)
        return false;
    }
    return true;
  };
  CHECK(all_endless());

  constexpr int kStart = rex::input::kFFOperationStart, kStop = rex::input::kFFOperationStop;
  const FFOperation drive[] = {{4, kStop}, {5, kStop}, {4, kStart}, {5, kStart}};
  const FFOperation push[] = {{4, kStop}, {5, kStop}, {2, kStart}};
  const FFOperation on[] = {{2, kStop}, {4, kStart}, {5, kStart}};

  // Nearly three hours without touching anything, the gain changing as it does.
  constexpr int kHour = 36000;  // steps of 100 ms
  for (int i = 0; i < 3 * kHour - 100; ++i) {
    made_up::clock_ms += 100;
    REQUIRE(rig.wheel.FFOperate(drive, 4));
    if (i % 10 == 0)
      REQUIRE(rig.wheel.FFSetGain(10 + i / 10 % 3));
    rex::input::WheelState state;
    rig.wheel.GetState(&state);
    REQUIRE(made_up::Plays(effect(4)));
    REQUIRE(made_up::Plays(effect(5)));
  }
  CHECK(all_endless());                      // the updates for the gain as well
  const int by_hour = kEndlessEnds ? 2 : 0;  // the start after an hour
  CHECK(effect(4).starts == 1 + by_hour);
  CHECK(effect(5).starts == 1 + by_hour);
  CHECK(effect(4).updates > 1000);

  REQUIRE(rig.wheel.FFOperate(push, 3));
  CHECK(!made_up::Plays(effect(4)));
  CHECK(made_up::Plays(effect(2)));
  REQUIRE(rig.wheel.FFOperate(on, 3));
  CHECK(effect(2).starts == 1);
  CHECK(effect(4).starts == 2 + by_hour);
  CHECK(effect(5).starts == 2 + by_hour);
  for (const int id : {1, 3, 6})
    CHECK(effect(id).starts == 0);
  CHECK(made_up::asked == 0);
}

// SEGA Rally Online Arcade: one force, and nothing but updates.
TEST_CASE("wheel: an endless force that is only updated stays for hours", "[wheel]") {
  Rig rig;
  rig.RallyConnects();
  CHECK(made_up::LengthOf(Rig::TheEffect().effect) == SDL_HAPTIC_INFINITY);
  rig.RallySteps(-95, kSecond);
  const int starts = Rig::TheEffect().starts;
  constexpr int kHour = 36000;  // steps of 100 ms
  for (int i = 0; i < 3 * kHour - 100; ++i) {
    made_up::clock_ms += 100;
    REQUIRE(rig.wheel.FFUpdateEffect(Rig::Push(i % 2 ? -95 : -90, 0xC)));
    rex::input::WheelState state;
    rig.wheel.GetState(&state);
    REQUIRE(made_up::Felt() >= 70);
  }
  CHECK(Rig::TheEffect().starts == starts + (kEndlessEnds ? 2 : 0));
  CHECK(made_up::LengthOf(Rig::TheEffect().effect) == SDL_HAPTIC_INFINITY);
}

TEST_CASE("wheel: the log says how an endless force is sent and how often one was started",
          "[wheel]") {
  rex::InitLogging();
  std::vector<std::string> lines;
  const auto sink = std::make_shared<spdlog::sinks::callback_sink_st>(
      [&lines](const spdlog::details::log_msg& message) {
        lines.emplace_back(message.payload.data(), message.payload.size());
      });
  rex::AddSink(sink);
  const auto count = [&lines](const std::string& text) {
    return std::count_if(lines.begin(), lines.end(), [&text](const std::string& line) {
      return line.find(text) != std::string::npos;
    });
  };
  {
    Rig rig;
    CHECK(count("a force without an end is sent as") == 1);
    CHECK(count("is sent as endless") == (kSdlSendsEndless ? 1 : 0));
    CHECK(count("started again after an hour") == (kEndlessEnds ? 1 : 0));

    rig.RallyConnects();
    rig.RallySteps(-95, 130 * 1000 / 16);
    CHECK(count("; starts: ") == 0);
    rig.wheel.FFHold(true);
    CHECK(count("; starts: 1, the last 130.0 s ago, never more than 130.0 s without one") == 1);
    rig.wheel.FFHold(false);

    // Dropped after 40 of 60 seconds: one start more.
    rig.RallySteps(-95, 40 * 1000 / 16);
    Rig::TheEffect().playing = false;
    rig.RallySteps(-95, 20 * 1000 / 16);
    rig.wheel.FFHold(true);
    CHECK(count("; starts: 2, the last ") == 1);
    CHECK(count("; starts: ") == 2);
    rig.wheel.FFHold(false);

    // The clock goes on while the wheel takes the update before the start.
    made_up::update_takes_ms = 1;
    rig.RallySteps(-95, kSecond);
    made_up::update_takes_ms = 0;
    rig.wheel.FFHold(true);
    CHECK(count("; starts: 1, the last 1.0 s ago, never more than 1.0 s without one") == 1);
  }
  for (const std::string& line : lines) {
    if (line.find("starts: ") != std::string::npos ||
        line.find("without an end") != std::string::npos)
      UNSCOPED_INFO(line);
  }
  CHECK(!lines.empty());
  rex::RemoveSink(sink);
}
