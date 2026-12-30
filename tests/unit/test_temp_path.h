/**
 * @file        tests/unit/test_temp_path.h
 * @brief       A temporary path no other test uses
 *
 * @license     BSD 3-Clause License
 */

#pragma once

#include <filesystem>
#include <random>
#include <string>

// "<temp>/<tag>_<random>". ctest runs each test case in a process of its own, several
// at a time: with a fixed name one test would delete the files of another.
inline std::filesystem::path UniqueTempPath(const std::string& tag) {
  std::random_device random;
  return std::filesystem::temp_directory_path() /
         (tag + "_" + std::to_string(random()) + "_" + std::to_string(random()));
}
