# ReXGlue Tests
# Test infrastructure for PPC instruction validation and unit tests

# Unit tests for core components.
# unit_tests must take rexcore from rexruntime only. With a second copy of its own,
# on Linux rexcore's cvars are registered twice, and the [error] lines about it spoil
# the list of tests Catch2 reads while building, so the build stops.
option(REXGLUE_BUILD_UNIT_TESTS "Build core unit_tests" ON)
if(REXGLUE_BUILD_UNIT_TESTS)
    add_subdirectory(unit)
endif()

# PPC instruction tests — the high-value suite (recompiler instruction semantics)
add_subdirectory(ppc)
