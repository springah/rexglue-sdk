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

// True for a run nobody watches: a box would wait there for ever. That is one with
// RECOMP_NO_BOXES in the environment, whatever its value, unless that is empty or "0".
bool MessageBoxesOff();
// The same for a given value of that variable; nullopt: it is not set.
bool MessageBoxesOff(std::optional<std::string_view> value);

// This is expected to block the caller until the message box is closed. With
// MessageBoxesOff() there is no box: the text goes to the log instead.
void ShowSimpleMessageBox(SimpleMessageBoxType type, std::string_view message);

}  // namespace rex
