# Unit Tests for ReXGlue core components

add_executable(unit_tests
    test_memory.cpp
    memory/heap_allocation_test.cpp
    kernel/object_table_test.cpp
    kernel/net_socket_test.cpp
    core/cvar_test.cpp
    core/fiber_test.cpp
    core/sha256_test.cpp
    core/stream_test.cpp
    core/byte_order_test.cpp
    core/chrono_test.cpp
    core/message_boxes_off_test.cpp
    core/message_box_title_test.cpp
    codegen/config_test.cpp
    codegen/template_registry_test.cpp
    ppc/import_function_test.cpp
    ppc/stack_test.cpp
    input/sdl_rumble_stop_test.cpp
    system/guest_path_test.cpp
    system/disc_error_test.cpp
    system/achievement_manager_test.cpp
    system/lan_test.cpp
    system/function_dispatcher_test.cpp
    codegen/manifest_test.cpp
    rexglue/migration_scan_test.cpp
    rexglue/ui_test.cpp
    ui/console_set_test.cpp
)

target_sources(unit_tests PRIVATE
    ${PROJECT_SOURCE_DIR}/src/rexglue/commands/migration_scan.cpp
    ${PROJECT_SOURCE_DIR}/src/rexglue/ui/ui.cpp
    ${PROJECT_SOURCE_DIR}/src/rexglue/ui/progress.cpp
)

target_include_directories(unit_tests PRIVATE
    ${PROJECT_SOURCE_DIR}/include
    ${PROJECT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(unit_tests PRIVATE
    # Do NOT link the rexcore OBJECT lib directly: it is already baked into
    # librexruntime.so. A direct link compiles a 2nd copy of its globals here ->
    # static initializers run twice -> cvar double-registration -> startup segfault.
    # Resolve rexcore symbols via rexruntime instead. (rexcodegen is a separate
    # STATIC lib that genuinely provides the codegen symbols the tests need.)
    rexcodegen
    rexruntime
    Catch2::Catch2WithMain
    # net_socket_test.cpp calls Winsock itself.
    $<$<BOOL:${WIN32}>:ws2_32>
)

# ReXApp is shipped as source for recomp projects, rather than compiled into
# rexui. Keep its SDK-consumer compilation path covered by the test build.
add_library(rexapp_compile_test OBJECT
    ${PROJECT_SOURCE_DIR}/src/ui/rex_app.cpp
)
target_link_libraries(rexapp_compile_test PRIVATE
    rexruntime
    rexui
    rexinput
    rexaudio
    # (No rexgraphics: the Xenos GPU emulation is now the runtime-loaded
    # rexgpu-xenos plugin and the old rexgraphics target no longer exists.
    # rex_app.cpp only needs the graphics headers, which come via rexruntime.)
)
add_dependencies(unit_tests rexapp_compile_test)

# Strip Tracy/profiling instrumentation from test targets
target_compile_options(unit_tests PRIVATE
    -UTRACY_ENABLE -UREXGLUE_ENABLE_PROFILING
    -UREXGLUE_ENABLE_PERF_COUNTERS -UREXGLUE_PROFILE_GUEST_FUNCTIONS
)

set_target_properties(unit_tests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY $<TARGET_FILE_DIR:rexruntime>
)
if(UNIX AND NOT APPLE)
    set_target_properties(unit_tests PROPERTIES
        INSTALL_RPATH "$ORIGIN"
        BUILD_WITH_INSTALL_RPATH ON
    )
endif()

# Discover tests
include(Catch)
catch_discover_tests(unit_tests
    TEST_PREFIX "unit."
    PROPERTIES
        LABELS "unit"
        TIMEOUT 60
)

# The end of a close that hangs. A program of its own, which starts itself again as
# the one that closes; on Windows with a DLL whose exit code never returns.
add_executable(process_exit_tests core/process_exit_test.cpp)
target_include_directories(process_exit_tests PRIVATE ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(process_exit_tests PRIVATE rexcore SDL3::SDL3 Catch2::Catch2
    $<$<BOOL:${WIN32}>:ws2_32>)
if(WIN32)
    add_library(process_exit_stuck_dll MODULE core/process_exit_stuck_dll.cpp)
    add_dependencies(process_exit_tests process_exit_stuck_dll)
    target_compile_definitions(process_exit_tests PRIVATE
        STUCK_DLL="$<TARGET_FILE:process_exit_stuck_dll>")
endif()
catch_discover_tests(process_exit_tests
    TEST_PREFIX "unit."
    PROPERTIES
        LABELS "unit"
        TIMEOUT 120
)

# The queue of functions for the UI thread: one turn of the platform's loop runs
# what was queued at its start; and UiTicker, which asks for one tick at a time.
# A program of its own, with a loop that is made up: it opens no window.
add_executable(ui_loop_queue_tests ui/ui_loop_queue_test.cpp ui/ui_ticker_test.cpp
    ${PROJECT_SOURCE_DIR}/src/ui/windowed_app_context.cpp
    ${PROJECT_SOURCE_DIR}/src/ui/ui_ticker.cpp)
target_include_directories(ui_loop_queue_tests PRIVATE ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(ui_loop_queue_tests PRIVATE rexcore SDL3::SDL3 Catch2::Catch2WithMain
    $<$<BOOL:${WIN32}>:ws2_32>)
catch_discover_tests(ui_loop_queue_tests
    TEST_PREFIX "unit."
    PROPERTIES
        LABELS "unit"
        TIMEOUT 60
)

# The SDL3 loop itself, on SDL's offscreen video driver: it opens no window. Not for
# macOS, whose loop is another one (windowed_app_context_mac.cpp) and is not tested.
if(NOT APPLE)
    add_executable(sdl_ui_loop_tests ui/sdl_ui_loop_test.cpp
        ${PROJECT_SOURCE_DIR}/src/ui/windowed_app_context.cpp
        ${PROJECT_SOURCE_DIR}/src/ui/windowed_app_context_sdl.cpp)
    target_include_directories(sdl_ui_loop_tests PRIVATE ${PROJECT_SOURCE_DIR}/include)
    target_link_libraries(sdl_ui_loop_tests PRIVATE rexcore SDL3::SDL3
        Catch2::Catch2WithMain $<$<BOOL:${WIN32}>:ws2_32>)
    catch_discover_tests(sdl_ui_loop_tests
        TEST_PREFIX "unit."
        PROPERTIES
            LABELS "unit"
            TIMEOUT 60
    )
endif()

# How the SDL3 entry point ends an app. A program of its own: the test takes in
# windowed_app_main_sdl.cpp whole, with a message loop that is made up, and starts
# itself again as the app. It opens no window.
add_executable(windowed_app_end_tests ui/windowed_app_end_test.cpp
    ${PROJECT_SOURCE_DIR}/src/ui/windowed_app_context.cpp)
target_include_directories(windowed_app_end_tests PRIVATE ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(windowed_app_end_tests PRIVATE rexcore SDL3::SDL3 Catch2::Catch2
    $<$<BOOL:${WIN32}>:ws2_32>)
catch_discover_tests(windowed_app_end_tests
    TEST_PREFIX "unit."
    PROPERTIES
        LABELS "unit"
        TIMEOUT 60
)

# The input driver's stop of a pad's rumble at the exit, on a virtual pad. A program of
# its own: it needs the driver and SDL in one place, and a window that is none.
add_executable(sdl_driver_rumble_stop_tests input/sdl_driver_rumble_stop_test.cpp
    ${PROJECT_SOURCE_DIR}/src/input/sdl/sdl_input_driver.cpp
    ${PROJECT_SOURCE_DIR}/src/input/sdl/sdl_wheel.cpp
    ${PROJECT_SOURCE_DIR}/src/input/sdl/sdl_fake_joysticks.cpp
    ${PROJECT_SOURCE_DIR}/src/ui/windowed_app_context.cpp)
target_include_directories(sdl_driver_rumble_stop_tests PRIVATE ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(sdl_driver_rumble_stop_tests PRIVATE rexcore SDL3::SDL3
    Catch2::Catch2WithMain $<$<BOOL:${WIN32}>:ws2_32>)
catch_discover_tests(sdl_driver_rumble_stop_tests
    TEST_PREFIX "unit."
    PROPERTIES
        LABELS "unit"
        TIMEOUT 60
)

# The wheel's forces, on a made-up device. A program of its own: the test takes
# in sdl_wheel.cpp whole, with SDL's haptic calls and clock replaced, and so
# links rexcore itself and no runtime that has a second copy of both.
add_executable(wheel_force_tests input/sdl_wheel_force_test.cpp)
target_include_directories(wheel_force_tests PRIVATE ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(wheel_force_tests PRIVATE rexcore SDL3::SDL3 Catch2::Catch2WithMain
    $<$<BOOL:${WIN32}>:ws2_32>)
catch_discover_tests(wheel_force_tests
    TEST_PREFIX "unit."
    PROPERTIES
        LABELS "unit"
        TIMEOUT 60
)

# The same as with an SDL that has no word for "endless" on Windows (the work-round
# in sdl_wheel.cpp), and what the SDL the SDK is built with tells DirectInput.
add_executable(wheel_force_plain_sdl_tests input/sdl_wheel_force_plain_sdl_test.cpp)
target_include_directories(wheel_force_plain_sdl_tests PRIVATE ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(wheel_force_plain_sdl_tests PRIVATE rexcore SDL3::SDL3
    Catch2::Catch2WithMain $<$<BOOL:${WIN32}>:ws2_32>)
catch_discover_tests(wheel_force_plain_sdl_tests
    TEST_PREFIX "unit.plain_sdl."
    PROPERTIES
        LABELS "unit"
        TIMEOUT 60
)
if(WIN32)
    add_executable(sdl_dinput_length_tests
        input/sdl_dinput_length_test.cpp input/sdl_dinput_device.c)
    # SDL's internal headers, for the C file.
    target_include_directories(sdl_dinput_length_tests PRIVATE
        $<TARGET_PROPERTY:SDL3-static,INCLUDE_DIRECTORIES>)
    target_link_libraries(sdl_dinput_length_tests PRIVATE SDL3::SDL3 Catch2::Catch2WithMain)
    catch_discover_tests(sdl_dinput_length_tests
        TEST_PREFIX "unit."
        PROPERTIES
            LABELS "unit"
            TIMEOUT 60
    )
endif()

# Tests that came with fixes from the original SDK.
target_sources(unit_tests PRIVATE
    core/filesystem_test.cpp
    core/vfs_overwrite_test.cpp
    kernel/content_create_test.cpp
)
# A program of its own: it needs a guest memory, and FFmpeg to compare with.
add_executable(xma_context_tests audio/xma_context_test.cpp)
target_include_directories(xma_context_tests PRIVATE ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(xma_context_tests PRIVATE rexruntime libavcodec libavutil
    Catch2::Catch2WithMain)
set_target_properties(xma_context_tests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY $<TARGET_FILE_DIR:rexruntime>
)
if(UNIX AND NOT APPLE)
    set_target_properties(xma_context_tests PROPERTIES
        INSTALL_RPATH "$ORIGIN"
        BUILD_WITH_INSTALL_RPATH ON
    )
endif()
catch_discover_tests(xma_context_tests
    TEST_PREFIX "unit."
    PROPERTIES
        LABELS "unit"
        TIMEOUT 60
)
