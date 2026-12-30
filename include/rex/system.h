/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2020 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

#include <rex/platform.h>
#include <rex/string.h>

namespace rex {

#if REX_PLATFORM_ANDROID
bool InitializeAndroidSystemForApplicationContext();
void ShutdownAndroidSystem();
#endif

// The URL must include the protocol.
void LaunchWebBrowser(const std::string_view url);
void LaunchFileExplorer(const std::filesystem::path& path);

enum class SimpleMessageBoxType {
  Help,
  Warning,
  Error,
};

// True for a run nobody watches: a box would wait there for ever. That is, by the ports'
// own rule, one with either of these in the environment:
//   RECOMP_NO_BOXES         with any value but "0"
//   RECOMP_UPDATE_TEST_URL  with any value: a test of a port's updater
// An empty value counts as not set.
bool MessageBoxesOff();
// The same for given values of the two; nullopt: not set.
bool MessageBoxesOff(std::optional<std::string_view> no_boxes,
                     std::optional<std::string_view> update_test_url);

// The name a player knows the program by: on Windows the ProductName in its version
// information. "" without one, and on other systems.
std::string ProgramName();

// What a message box is titled: the program's name, else the window's title, else "ReXGlue".
std::string MessageBoxTitle(std::string_view program_name, std::string_view window_title = {});

// Titled with the program's name.
// This is expected to block the caller until the message box is closed. On Windows, with
// MessageBoxesOff(), there is no box and the text goes to the log. Elsewhere there never
// is one: the text goes to the error output.
void ShowSimpleMessageBox(SimpleMessageBoxType type, std::string_view message);

}  // namespace rex
