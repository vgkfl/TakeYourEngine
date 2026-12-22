cmake_minimum_required(VERSION 3.20)
project(Stage2Animation LANGUAGES C CXX)

get_filename_component(TYE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)

add_executable(stage2_animation_test
    ClipSamplerTest.cpp
    "${TYE_ROOT}/modules/ordinary/Animation/core/ClipSampler.cpp")
target_include_directories(stage2_animation_test PRIVATE
    "${TYE_ROOT}/modules/ordinary"
    "${TYE_ROOT}/packages/Fbx/Runtime")
target_compile_features(stage2_animation_test PRIVATE cxx_std_20)
if(NOT MSVC)
    target_compile_options(stage2_animation_test PRIVATE
        -Wall -Wextra -Wpedantic -Werror)
endif()

enable_testing()
add_test(NAME stage2_animation COMMAND stage2_animation_test)
