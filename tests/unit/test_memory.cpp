/**
 * @file        test_memory.cpp
 * @brief       Single shared guest Memory instance for the unit test binary
 *
 * @copyright   Copyright (c) 2026 Tom Clay
 * @license     BSD 3-Clause License
 */

#include "test_memory.h"

#include <memory>

#include <catch2/catch_test_macros.hpp>
#include <catch2/reporters/catch_reporter_event_listener.hpp>
#include <catch2/reporters/catch_reporter_registrars.hpp>

#include <rex/logging.h>

namespace rex::testing {

namespace {

std::unique_ptr<rex::memory::Memory> g_memory;

class ReleaseTestMemory : public Catch::EventListenerBase {
 public:
  using Catch::EventListenerBase::EventListenerBase;
  void testCaseEnded(const Catch::TestCaseStats&) override { g_memory.reset(); }
};
CATCH_REGISTER_LISTENER(ReleaseTestMemory)

}  // namespace

rex::memory::Memory& GetTestMemory() {
  if (!g_memory) {
    static const bool logging = (rex::InitLogging(), true);
    (void)logging;
    g_memory = std::make_unique<rex::memory::Memory>();
    const bool initialized = g_memory->Initialize();
    if (!initialized) {
      g_memory.reset();
    }
    REQUIRE(initialized);
  }
  return *g_memory;
}

}  // namespace rex::testing
