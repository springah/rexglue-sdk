/**
 * @file        tests/unit/core/message_boxes_off_test.cpp
 * @brief       When the program may put a message box on the screen. No box is shown here.
 *
 * @license     BSD 3-Clause License
 */

#include <optional>
#include <string>

#include <catch2/catch_test_macros.hpp>

#include <rex/platform/env.h>
#include <rex/system.h>

TEST_CASE("message boxes: which values of the variable turn them off", "[system][boxes]") {
  CHECK_FALSE(rex::MessageBoxesOff(std::nullopt));
  CHECK_FALSE(rex::MessageBoxesOff(""));
  CHECK_FALSE(rex::MessageBoxesOff("0"));
  CHECK(rex::MessageBoxesOff("1"));
  CHECK(rex::MessageBoxesOff("yes"));
  CHECK(rex::MessageBoxesOff("00"));
}

TEST_CASE("message boxes: the variable is read each time", "[system][boxes]") {
  namespace env = rex::platform::env;
  const std::optional<std::string> before = env::get("RECOMP_NO_BOXES");

  env::unset("RECOMP_NO_BOXES");
  CHECK_FALSE(rex::MessageBoxesOff());
  env::set("RECOMP_NO_BOXES", "1");
  CHECK(rex::MessageBoxesOff());
  env::set("RECOMP_NO_BOXES", "0");
  CHECK_FALSE(rex::MessageBoxesOff());

  if (before) {
    env::set("RECOMP_NO_BOXES", *before);
  } else {
    env::unset("RECOMP_NO_BOXES");
  }
}
