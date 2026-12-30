/**
 * @file        ui/overlay/console_set.h
 *
 * @brief       "name value" typed into the console: sets the cvar and says what
 *              to print. Apart from the dialog so that it can be tested.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */
#pragma once
#include <spdlog/common.h>
#include <string>

namespace rex::ui {

struct ConsoleReply {
  spdlog::level::level_enum level;
  std::string text;
};

ConsoleReply SetFromConsole(const std::string& name, const std::string& value);

}  // namespace rex::ui
