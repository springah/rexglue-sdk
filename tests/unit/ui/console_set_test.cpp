/**
 * @file        tests/unit/ui/console_set_test.cpp
 * @brief       What the console says when a setting is typed with a value
 *
 * @license     BSD 3-Clause License
 */

#include <string>

#include <catch2/catch_test_macros.hpp>

#include <rex/cvar.h>

#include "ui/overlay/console_set.h"

REXCVAR_DEFINE_INT32(console_test_ranged, 5, "ConsoleTest", "Ranged").range(1, 10);
REXCVAR_DEFINE_STRING(console_test_locked, "initial", "ConsoleTest", "Init-only")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

using rex::ui::SetFromConsole;

TEST_CASE("console: a known setting is set", "[ui][console]") {
  rex::cvar::testing::ResetAllForTesting();

  const auto reply = SetFromConsole("console_test_ranged", "7");
  CHECK(reply.level == spdlog::level::info);
  CHECK(reply.text == "[console] console_test_ranged = 7");
  CHECK(REXCVAR_GET(console_test_ranged) == 7);

  rex::cvar::testing::ResetAllForTesting();
}

TEST_CASE("console: a known setting whose value is refused", "[ui][console]") {
  rex::cvar::testing::ResetAllForTesting();

  SECTION("out of range") {
    const auto reply = SetFromConsole("console_test_ranged", "99");
    CHECK(reply.level == spdlog::level::warn);
    CHECK(reply.text == "[console] value not accepted: console_test_ranged = 99");
    CHECK(REXCVAR_GET(console_test_ranged) == 5);
  }

  SECTION("locked after start") {
    rex::cvar::FinalizeInit();
    const auto reply = SetFromConsole("console_test_locked", "changed");
    CHECK(reply.level == spdlog::level::warn);
    CHECK(reply.text == "[console] value not accepted: console_test_locked = changed");
    CHECK(REXCVAR_GET(console_test_locked) == "initial");
  }

  rex::cvar::testing::ResetAllForTesting();
}

TEST_CASE("console: a name nobody has registered", "[ui][console]") {
  rex::cvar::testing::ResetAllForTesting();
  char argv0[] = "console_test";
  char* argv[] = {argv0};
  rex::cvar::Init(1, argv);

  const auto reply = SetFromConsole("console_test_late", "value");
  CHECK(reply.level == spdlog::level::warn);
  CHECK(reply.text ==
        "[console] unknown cvar: console_test_late (kept in case a module registers it)");
  CHECK(rex::cvar::GetFlagInfo("console_test_late") == nullptr);

  SECTION("gets the value when it registers, and is known from then on") {
    std::string value = "default";
    rex::cvar::FlagRegistrar registrar({
        .name = "console_test_late",
        .type = rex::cvar::FlagType::String,
        .category = "ConsoleTest",
        .description = "Late registered",
        .setter =
            [&value](std::string_view new_value) {
              value = new_value;
              return true;
            },
        .getter = [&value]() { return value; },
        .default_value = "default",
    });
    CHECK(value == "value");

    const auto again = SetFromConsole("console_test_late", "other");
    CHECK(again.level == spdlog::level::info);
    CHECK(again.text == "[console] console_test_late = other");
    CHECK(value == "other");
  }

  rex::cvar::testing::ResetAllForTesting();
}
