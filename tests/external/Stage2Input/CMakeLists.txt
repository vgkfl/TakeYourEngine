cmake_minimum_required(VERSION 3.22)
project(Stage2Input LANGUAGES CXX)
enable_testing()

set(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../..")
add_executable(stage2_input_test
    Test.cpp
    "${ROOT}/modules/ordinary/Input/base/InputWorld.cpp")
target_compile_features(stage2_input_test PRIVATE cxx_std_20)
target_include_directories(stage2_input_test PRIVATE
    "${ROOT}/modules/ordinary" "${ROOT}/modules/launcher" "${ROOT}/engine/sdk" "${ROOT}/engine/source" "${ROOT}/packages/InputWindow/Runtime")
if(APPLE)
    target_compile_options(stage2_input_test PRIVATE
        -Wall -Wextra -Wpedantic -Werror)
endif()
add_test(NAME stage2_input_action_frame COMMAND stage2_input_test)
