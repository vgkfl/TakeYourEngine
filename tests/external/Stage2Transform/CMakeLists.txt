cmake_minimum_required(VERSION 3.22)
project(Stage2Transform LANGUAGES C CXX)
enable_testing()

if(NOT IS_ABSOLUTE "${ENTT_INPUT_DIR}" OR
   NOT EXISTS "${ENTT_INPUT_DIR}/entt.hpp")
    message(FATAL_ERROR "Set ENTT_INPUT_DIR to the reviewed local EnTT input")
endif()

set(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../..")
add_executable(stage2_transform_test
    Test.cpp
    "${ROOT}/modules/core/Ecs/control/EcsWorld.cpp"
    "${ROOT}/modules/ordinary/Transform/base/TransformWorld.cpp")
target_compile_features(stage2_transform_test PRIVATE cxx_std_20)
target_include_directories(stage2_transform_test PRIVATE
    "${ROOT}/modules/core" "${ROOT}/modules/ordinary" "${ROOT}/packages/TransformEcs/Runtime" "${ROOT}/engine/sdk" "${ROOT}/engine/source")
target_include_directories(stage2_transform_test SYSTEM PRIVATE
    "${ENTT_INPUT_DIR}")
if(APPLE)
    target_compile_options(stage2_transform_test PRIVATE
        -Wall -Wextra -Wpedantic -Werror)
endif()
add_test(NAME stage2_transform_domain COMMAND stage2_transform_test)

add_executable(stage2_transform_authoring_test AuthoringTest.cpp
    "${ROOT}/modules/core/Ecs/control/EcsWorld.cpp"
    "${ROOT}/modules/ordinary/Transform/base/TransformWorld.cpp")
target_compile_features(stage2_transform_authoring_test PRIVATE cxx_std_20)
target_include_directories(stage2_transform_authoring_test PRIVATE
    "${ROOT}/modules/core" "${ROOT}/modules/ordinary" "${ROOT}/packages/TransformEcs/Runtime" "${ROOT}/engine/sdk" "${ROOT}/engine/source")
target_include_directories(stage2_transform_authoring_test SYSTEM PRIVATE "${ENTT_INPUT_DIR}")
target_compile_options(stage2_transform_authoring_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
add_test(NAME stage2_transform_prepared_authoring COMMAND stage2_transform_authoring_test)
set_tests_properties(stage2_transform_prepared_authoring PROPERTIES TIMEOUT 15)

add_executable(stage2_transform_c_layout_test LayoutTest.c)
target_compile_features(stage2_transform_c_layout_test PRIVATE c_std_11)
set_target_properties(stage2_transform_c_layout_test PROPERTIES C_EXTENSIONS OFF)
target_include_directories(stage2_transform_c_layout_test PRIVATE
    "${ROOT}/modules/core" "${ROOT}/modules/ordinary")
if(APPLE)
    target_compile_options(stage2_transform_c_layout_test PRIVATE
        -Wall -Wextra -Wpedantic -Werror)
endif()
add_test(NAME stage2_transform_c_layout COMMAND stage2_transform_c_layout_test)
