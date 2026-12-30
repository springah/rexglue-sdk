/**
 * @file        test_memory.h
 * @brief       Single shared guest Memory instance for the unit test binary
 *
 * Memory::Initialize reserves a 4.5GB page-file backed mapping. Two instances
 * in one process do not both survive, so every test must share this one. It is
 * released when the test case ends: a rex::Runtime makes a Memory of its own.
 *
 * @copyright   Copyright (c) 2026 Tom Clay
 * @license     BSD 3-Clause License
 */

#pragma once

#include <rex/system/xmemory.h>

namespace rex::testing {

/// Returns the process-wide guest Memory, initializing it on first use in a test
/// case. The reference is good until that test case ends.
/// Fails the calling assertion if initialization did not succeed.
rex::memory::Memory& GetTestMemory();

}  // namespace rex::testing
