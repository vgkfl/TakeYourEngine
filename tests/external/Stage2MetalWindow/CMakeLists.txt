cmake_minimum_required(VERSION 3.20)
project(TyeStage2MetalWindowSmoke LANGUAGES CXX OBJCXX)

if(NOT APPLE)
    message(FATAL_ERROR "Stage2MetalWindow requires macOS")
endif()

find_package(SDL3 3.4.16 CONFIG REQUIRED)

add_executable(stage2_metal_window_smoke main.mm)
target_compile_features(stage2_metal_window_smoke PRIVATE cxx_std_20)
target_compile_options(stage2_metal_window_smoke PRIVATE -Wall -Wextra -Wpedantic)
target_link_libraries(stage2_metal_window_smoke PRIVATE
    SDL3::SDL3 "-framework Metal" "-framework QuartzCore" "-framework AppKit")

# The SDL xcframework package does not supply a build-tree framework rpath.
get_target_property(_sdl3_binary SDL3::SDL3 IMPORTED_LOCATION)
get_filename_component(_sdl3_framework "${_sdl3_binary}" DIRECTORY)
get_filename_component(_sdl3_framework_parent "${_sdl3_framework}" DIRECTORY)
set_target_properties(stage2_metal_window_smoke PROPERTIES
    BUILD_RPATH "${_sdl3_framework_parent}")
