cmake_minimum_required(VERSION 3.22)
project(Stage2EcsScript LANGUAGES CXX)
enable_testing()
find_package(Python3 3.9 REQUIRED COMPONENTS Interpreter)

if(NOT IS_ABSOLUTE "${ENTT_INPUT_DIR}" OR
   NOT EXISTS "${ENTT_INPUT_DIR}/entt.hpp")
    message(FATAL_ERROR "Set ENTT_INPUT_DIR to the reviewed local EnTT input")
endif()

set(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../..")
function(stage2_target target)
    target_compile_features(${target} PRIVATE cxx_std_20)
    target_include_directories(${target} PRIVATE
        "${ROOT}/modules/core" "${ROOT}/modules/ordinary" "${ROOT}/engine/sdk" "${ROOT}/packages/EcsScript/Runtime")
    if(APPLE)
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
endfunction()

add_executable(stage2_script_prepared_authoring_test PreparedAuthoringTest.cpp
    "${ROOT}/modules/core/Ecs/control/EcsWorld.cpp"
    "${ROOT}/packages/EcsScript/Runtime/EcsScript/base/EcsScriptWorld.cpp"
    "${ROOT}/packages/EcsScript/Runtime/EcsScript/base/EcsScriptAuthoring.cpp")
stage2_target(stage2_script_prepared_authoring_test)
target_include_directories(stage2_script_prepared_authoring_test SYSTEM PRIVATE "${ENTT_INPUT_DIR}")
add_test(NAME stage2_script_prepared_authoring COMMAND stage2_script_prepared_authoring_test)
set_tests_properties(stage2_script_prepared_authoring PROPERTIES TIMEOUT 15)

add_library(stage2_ecs_script_domain SHARED
    TestBridge.cpp
    "${ROOT}/modules/core/Ecs/control/EcsWorld.cpp"
    "${ROOT}/packages/EcsScript/Runtime/EcsScript/base/EcsScriptWorld.cpp")
stage2_target(stage2_ecs_script_domain)
target_sources(stage2_ecs_script_domain PRIVATE "${ROOT}/packages/EcsScript/Runtime/EcsScript/base/EcsScriptAuthoring.cpp")
target_include_directories(stage2_ecs_script_domain SYSTEM PRIVATE
    "${ENTT_INPUT_DIR}")

add_library(stage2_ecs_script_owner SHARED ScriptOwner.cpp)
stage2_target(stage2_ecs_script_owner)

set(reference_metadata "${CMAKE_CURRENT_BINARY_DIR}/ScriptReferences.generated.hpp")
add_custom_command(OUTPUT "${reference_metadata}"
    COMMAND "${Python3_EXECUTABLE}" "${ROOT}/tools/codegen/generate_script_data.py"
        --manifest "${CMAKE_CURRENT_SOURCE_DIR}/References.manifest.json"
        --output "${reference_metadata}" --compiler "${CMAKE_CXX_COMPILER}"
        --source-root "${ROOT}"
        --include-directory "${ROOT}/modules/ordinary" --include-directory "${ROOT}/modules/core"
        --include-directory "${ROOT}/engine/sdk" --include-directory "${ROOT}/engine/source"
        --include-directory "${ROOT}/packages/EcsScript/Runtime"
    DEPENDS References.manifest.json ReferenceScripts.hpp
        "${ROOT}/tools/codegen/generate_script_data.py" "${ROOT}/tools/codegen/generate_resource_data.py"
        "${ROOT}/tools/codegen/data_field_model.py"
    VERBATIM)
add_library(stage2_ecs_script_reference_owner SHARED ReferenceOwner.cpp "${reference_metadata}")
stage2_target(stage2_ecs_script_reference_owner)
target_include_directories(stage2_ecs_script_reference_owner PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}" "${ROOT}/engine/source")

add_executable(stage2_ecs_script_test Test.cpp)
stage2_target(stage2_ecs_script_test)
target_link_libraries(stage2_ecs_script_test PRIVATE ${CMAKE_DL_LIBS})
add_test(NAME stage2_ecs_script_dso
    COMMAND stage2_ecs_script_test
        $<TARGET_FILE:stage2_ecs_script_domain>
        $<TARGET_FILE:stage2_ecs_script_owner>
        $<TARGET_FILE:stage2_ecs_script_reference_owner>)
