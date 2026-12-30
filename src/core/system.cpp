/**
 * @file        core/system.cpp
 * @brief       The part of rex/system.h that is the same on every platform.
 *
 * @copyright   Copyright (c) 2026 Tom Clay
 * @license     BSD 3-Clause License
 */

#include <string>

#include <rex/platform/env.h>
#include <rex/system.h>

namespace rex {

bool MessageBoxesOff(std::optional<std::string_view> value) {
  return value && !value->empty() && *value != "0";
}

bool MessageBoxesOff() {
  const std::optional<std::string> value = rex::platform::env::get("RECOMP_NO_BOXES");
  return MessageBoxesOff(value ? std::optional<std::string_view>(*value) : std::nullopt);
}

}  // namespace rex
