/**
 * @file        tests/unit/core/message_box_title_test.cpp
 * @brief       What a message box is titled. No box is shown here.
 *
 * @license     BSD 3-Clause License
 */

#include <string>

#include <catch2/catch_test_macros.hpp>

#include <rex/platform.h>
#include <rex/system.h>

#if REX_PLATFORM_WIN32
#include <windows.h>

#include "core/product_name.h"
#endif

TEST_CASE("message boxes: the title", "[system][boxes]") {
  CHECK(rex::MessageBoxTitle("A Game") == "A Game");
  CHECK(rex::MessageBoxTitle("A Game", "A Game v1.0") == "A Game");
  // No name, or an empty one.
  CHECK(rex::MessageBoxTitle("", "A Game v1.0") == "A Game v1.0");
  CHECK(rex::MessageBoxTitle("  ", "A Game v1.0") == "A Game v1.0");
  // Nothing known: before there is a window.
  CHECK(rex::MessageBoxTitle("") == "ReXGlue");
  CHECK(rex::MessageBoxTitle("", " ") == "ReXGlue");
}

TEST_CASE("message boxes: a program without version information has no name", "[system][boxes]") {
  // As this one.
  CHECK(rex::ProgramName() == "");
  CHECK(rex::MessageBoxTitle(rex::ProgramName()) == "ReXGlue");
}

#if REX_PLATFORM_WIN32
TEST_CASE("message boxes: the name comes from the version information", "[system][boxes]") {
  // A module that has some, and is always loaded.
  const std::string name = rex::ProductNameOf(::GetModuleHandleW(L"kernel32.dll"));
  INFO(name);
  CHECK(name.find("Windows") != std::string::npos);
  CHECK(name.find('\0') == std::string::npos);
}
#endif
