cmake_minimum_required(VERSION 3.22)
project(Stage2Physics LANGUAGES CXX)
enable_testing()

set(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../..")
include("${ROOT}/cmake/dependencies/JoltPhysics.cmake")
add_executable(stage2_physics_test
    Test.cpp
    "${ROOT}/modules/ordinary/Physics/base/PhysicsWorld.cpp")
target_compile_features(stage2_physics_test PRIVATE cxx_std_20)
target_link_libraries(stage2_physics_test PRIVATE Jolt)
target_include_directories(stage2_physics_test PRIVATE
    "${ROOT}/modules/ordinary" "${ROOT}/engine/sdk")

add_library(stage2_physics_module_compile OBJECT
    "${ROOT}/modules/ordinary/Physics/module.cpp")
target_compile_features(stage2_physics_module_compile PRIVATE cxx_std_20)
target_include_directories(stage2_physics_module_compile PRIVATE
    "${ROOT}/modules/ordinary" "${ROOT}/engine/sdk" "${ROOT}/engine/source"
    "${ROOT}/modules/core" "${ROOT}/resource_modules"
    "${ROOT}/modules/launcher")

if(APPLE)
    target_compile_options(stage2_physics_test PRIVATE
        -Wall -Wextra -Wpedantic -Werror)
    target_compile_options(stage2_physics_module_compile PRIVATE
        -Wall -Wextra -Wpedantic -Werror)
endif()
add_test(NAME stage2_physics_domain COMMAND stage2_physics_test)
