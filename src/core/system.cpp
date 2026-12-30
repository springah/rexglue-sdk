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

bool MessageBoxesOff(std::optional<std::string_view> no_boxes,
                     std::optional<std::string_view> update_test_url) {
  return (no_boxes && !no_boxes->empty() && *no_boxes != "0") ||
         (update_test_url && !update_test_url->empty());
}

bool MessageBoxesOff() {
  const std::optional<std::string> no_boxes = rex::platform::env::get("RECOMP_NO_BOXES");
  const std::optional<std::string> test_url = rex::platform::env::get("RECOMP_UPDATE_TEST_URL");
  return MessageBoxesOff(no_boxes, test_url);
}

}  // namespace rex
