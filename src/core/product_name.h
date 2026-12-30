/**
 * @file        core/product_name.h
 * @brief       The name in a Windows program's version information. Apart from
 *              ProgramName so that it can be tested with another module.
 *
 * @copyright   Copyright (c) 2026 Tom Clay
 * @license     BSD 3-Clause License
 */

#pragma once

#include <string>

namespace rex {

// The ProductName of a loaded module (an HMODULE; null: the program itself), in the first
// language it is given in; "" without one. Read from memory: no file is opened.
std::string ProductNameOf(void* module);

}  // namespace rex
