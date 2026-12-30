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

namespace {

// Not set while it lives; then as it was before.
class ScopedVariable {
 public:
  explicit ScopedVariable(const char* name) : name_(name), before_(rex::platform::env::get(name)) {
    rex::platform::env::unset(name_);
  }
  ~ScopedVariable() {
    if (before_) {
      set(*before_);
    } else {
      rex::platform::env::unset(name_);
    }
  }
  void set(const std::string& value) { rex::platform::env::set(name_, value); }

 private:
  const char* name_;
  std::optional<std::string> before_;
};

}  // namespace

TEST_CASE("message boxes: which values of the variables turn them off", "[system][boxes]") {
  CHECK_FALSE(rex::MessageBoxesOff(std::nullopt, std::nullopt));
  CHECK_FALSE(rex::MessageBoxesOff("", std::nullopt));
  CHECK_FALSE(rex::MessageBoxesOff("0", std::nullopt));
  CHECK(rex::MessageBoxesOff("1", std::nullopt));
  CHECK(rex::MessageBoxesOff("yes", std::nullopt));
  CHECK(rex::MessageBoxesOff("00", std::nullopt));

  CHECK_FALSE(rex::MessageBoxesOff(std::nullopt, ""));
  CHECK(rex::MessageBoxesOff(std::nullopt, "http://127.0.0.1:8000"));
  // Rightly spelled or not, and whatever the other one says.
  CHECK(rex::MessageBoxesOff(std::nullopt, "0"));
  CHECK(rex::MessageBoxesOff("0", "http://127.0.0.1:8000"));
}

TEST_CASE("message boxes: the variables are read each time", "[system][boxes]") {
  ScopedVariable no_boxes("RECOMP_NO_BOXES");
  ScopedVariable test_url("RECOMP_UPDATE_TEST_URL");

  CHECK_FALSE(rex::MessageBoxesOff());
  no_boxes.set("1");
  CHECK(rex::MessageBoxesOff());
  no_boxes.set("0");
  CHECK_FALSE(rex::MessageBoxesOff());
  test_url.set("http://127.0.0.1:8000");
  CHECK(rex::MessageBoxesOff());
}
