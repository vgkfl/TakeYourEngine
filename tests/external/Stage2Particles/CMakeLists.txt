cmake_minimum_required(VERSION 3.22)
project(Stage2Particles LANGUAGES CXX)
enable_testing()

set(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../..")
add_executable(stage2_particles_test
    Test.cpp
    "${ROOT}/modules/ordinary/Particles/base/ParticlesWorld.cpp")
target_compile_features(stage2_particles_test PRIVATE cxx_std_20)
target_include_directories(stage2_particles_test PRIVATE
    "${ROOT}/modules/ordinary" "${ROOT}/engine/sdk")

# Compile the ordinary-module ABI descriptor without integrating it into the
# default host profile.
add_library(stage2_particles_module_compile OBJECT
    "${ROOT}/modules/ordinary/Particles/module.cpp")
target_compile_features(stage2_particles_module_compile PRIVATE cxx_std_20)
target_include_directories(stage2_particles_module_compile PRIVATE
    "${ROOT}/modules/ordinary" "${ROOT}/engine/sdk" "${ROOT}/engine/source"
    "${ROOT}/modules/core" "${ROOT}/resource_modules"
    "${ROOT}/modules/launcher")

if(APPLE)
    target_compile_options(stage2_particles_test PRIVATE
        -Wall -Wextra -Wpedantic -Werror)
    target_compile_options(stage2_particles_module_compile PRIVATE
        -Wall -Wextra -Wpedantic -Werror)
endif()
add_test(NAME stage2_particles_domain COMMAND stage2_particles_test)
