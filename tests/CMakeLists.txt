# ReXGlue Tests
# Test infrastructure for PPC instruction validation and unit tests

# Unit tests for core components.
# OFF by default: they build and pass on Windows and on a local Linux (set
# -DREXGLUE_BUILD_UNIT_TESTS=ON), but not yet in GitHub's Tests run. There
# rexcore's logging cvars are registered twice in unit_tests ("duplicate
# registration of 'log_level'"), and the [error] lines about it spoil the list
# of tests Catch2 reads while building, so the build stops. unit_tests must take
# rexcore from rexruntime only; where the second copy comes from on that machine
# is not found yet.
option(REXGLUE_BUILD_UNIT_TESTS "Build core unit_tests (not yet in GitHub's Linux run; see comment)" OFF)
if(REXGLUE_BUILD_UNIT_TESTS)
    add_subdirectory(unit)
endif()

# PPC instruction tests — the high-value suite (recompiler instruction semantics)
add_subdirectory(ppc)
