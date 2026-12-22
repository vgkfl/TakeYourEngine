cmake_minimum_required(VERSION 3.20)
project(Stage2WindowSDL3Test LANGUAGES CXX OBJCXX)

if(NOT APPLE)
    message(FATAL_ERROR "Stage2WindowSDL3 requires macOS")
endif()

find_package(SDL3 3.4.16 EXACT CONFIG REQUIRED)
get_filename_component(TYE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)

add_executable(stage2_window_sdl3_test
    ServiceTest.cpp
    "${TYE_ROOT}/modules/launcher/WindowSDL3/base/WindowService.cpp"
    "${TYE_ROOT}/modules/launcher/WindowSDL3/base/EmbeddedMetalView.mm")
target_compile_features(stage2_window_sdl3_test PRIVATE cxx_std_20)
target_compile_options(stage2_window_sdl3_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
target_include_directories(stage2_window_sdl3_test PRIVATE
    "${TYE_ROOT}/modules/launcher" "${TYE_ROOT}/engine/sdk" "${TYE_ROOT}/engine/source")
target_link_libraries(stage2_window_sdl3_test PRIVATE SDL3::SDL3
    "-framework AppKit" "-framework QuartzCore")

get_target_property(_sdl3_binary SDL3::SDL3 IMPORTED_LOCATION)
get_filename_component(_sdl3_framework "${_sdl3_binary}" DIRECTORY)
get_filename_component(_sdl3_framework_parent "${_sdl3_framework}" DIRECTORY)
set_target_properties(stage2_window_sdl3_test PROPERTIES
    BUILD_RPATH "${_sdl3_framework_parent}")

enable_testing()
add_test(NAME stage2_window_sdl3_service COMMAND stage2_window_sdl3_test)

add_executable(stage2_window_ui_viewport_test
    UiViewportTest.cpp
    "${TYE_ROOT}/modules/ordinary/Input/base/InputWorld.cpp"
    "${TYE_ROOT}/modules/launcher/WindowSDL3/base/WindowService.cpp"
    "${TYE_ROOT}/modules/launcher/WindowSDL3/base/EmbeddedMetalView.mm")
target_compile_features(stage2_window_ui_viewport_test PRIVATE cxx_std_20)
target_compile_options(stage2_window_ui_viewport_test PRIVATE
    -Wall -Wextra -Wpedantic -Werror)
target_include_directories(stage2_window_ui_viewport_test PRIVATE
    "${TYE_ROOT}/modules/launcher" "${TYE_ROOT}/engine/sdk" "${TYE_ROOT}/engine/source" "${TYE_ROOT}/modules/ordinary"
    "${TYE_ROOT}/packages/InputWindow/Runtime")
target_link_libraries(stage2_window_ui_viewport_test PRIVATE SDL3::SDL3
    "-framework AppKit" "-framework QuartzCore")
set_target_properties(stage2_window_ui_viewport_test PROPERTIES
    BUILD_RPATH "${_sdl3_framework_parent}")
add_test(NAME stage2_window_ui_viewport COMMAND stage2_window_ui_viewport_test)

add_executable(stage2_window_embedded_layer_order_test
    EmbeddedLayerOrderTest.mm
    "${TYE_ROOT}/modules/launcher/WindowSDL3/base/EmbeddedMetalView.mm")
target_compile_features(stage2_window_embedded_layer_order_test PRIVATE cxx_std_20)
target_compile_options(stage2_window_embedded_layer_order_test PRIVATE
    -Wall -Wextra -Wpedantic -Werror)
target_link_libraries(stage2_window_embedded_layer_order_test PRIVATE SDL3::SDL3
    "-framework AppKit" "-framework QuartzCore")
set_target_properties(stage2_window_embedded_layer_order_test PROPERTIES
    BUILD_RPATH "${_sdl3_framework_parent}")
target_link_options(stage2_window_embedded_layer_order_test PRIVATE
    "-Wl,-rpath,${_sdl3_framework_parent}")
add_test(NAME stage2_window_embedded_layer_order
    COMMAND stage2_window_embedded_layer_order_test)

add_executable(stage2_window_pointer_journal_test PointerJournalTest.cpp)
target_compile_features(stage2_window_pointer_journal_test PRIVATE cxx_std_20)
target_compile_options(stage2_window_pointer_journal_test PRIVATE
    -Wall -Wextra -Wpedantic -Werror)
target_include_directories(stage2_window_pointer_journal_test PRIVATE
    "${TYE_ROOT}/modules/launcher" "${TYE_ROOT}/engine/sdk")
add_test(NAME stage2_window_pointer_journal
    COMMAND stage2_window_pointer_journal_test)
include("${TYE_ROOT}/cmake/kernel/TestLaunchPolicy.cmake")
tye_configure_test_launch_policy()
