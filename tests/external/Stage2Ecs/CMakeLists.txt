cmake_minimum_required(VERSION 3.20)
project(Stage2ProductionEcsTest LANGUAGES CXX)

if(NOT IS_ABSOLUTE "${ENTT_INPUT_DIR}" OR
   NOT EXISTS "${ENTT_INPUT_DIR}/entt.hpp" OR
   NOT EXISTS "${ENTT_INPUT_DIR}/LICENSE")
    message(FATAL_ERROR "Set ENTT_INPUT_DIR to reviewed local EnTT 3.15.0")
endif()
file(SHA256 "${ENTT_INPUT_DIR}/entt.hpp" entt_hash)
file(SHA256 "${ENTT_INPUT_DIR}/LICENSE" license_hash)
if(NOT entt_hash STREQUAL "0c764ba30306173ed0b12b5bee1250541a64a6e2a863bbf25ea1828d2d200a53" OR
   NOT license_hash STREQUAL "3e006921bc500b1284f13e5f880b7b5c3654d71f28f7cfab25a4553e343eec5b")
    message(FATAL_ERROR "Stage 2 ECS requires reviewed local EnTT 3.15.0 inputs")
endif()
get_filename_component(TYE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)

function(stage2_target target)
    target_include_directories(${target} PRIVATE "${TYE_ROOT}/modules/core")
    target_include_directories(${target} PRIVATE "${TYE_ROOT}/engine/sdk")
    target_include_directories(${target} SYSTEM PRIVATE "${ENTT_INPUT_DIR}")
    target_compile_features(${target} PRIVATE cxx_std_20)
    set_target_properties(${target} PROPERTIES
        CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES)
    if(NOT MSVC)
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
endfunction()

add_library(stage2_ecs_domain SHARED
    TestBridge.cpp TestComponentCatalog.cpp
    "${TYE_ROOT}/modules/core/Ecs/control/EcsWorld.cpp")
stage2_target(stage2_ecs_domain)
foreach(variant position velocity position_v2)
    add_library(stage2_ecs_${variant} SHARED Owner.cpp)
    stage2_target(stage2_ecs_${variant})
endforeach()
target_compile_definitions(stage2_ecs_position PRIVATE STAGE2_ECS_POSITION)
target_compile_definitions(stage2_ecs_velocity PRIVATE STAGE2_ECS_VELOCITY)
target_compile_definitions(stage2_ecs_position_v2 PRIVATE
    STAGE2_ECS_POSITION STAGE2_ECS_LAYOUT_V2)

add_executable(stage2_ecs_test Test.cpp)
stage2_target(stage2_ecs_test)
target_link_libraries(stage2_ecs_test PRIVATE ${CMAKE_DL_LIBS})
enable_testing()
add_executable(stage2_ecs_authoring_test AuthoringTest.cpp
    "${TYE_ROOT}/modules/core/Ecs/control/EcsWorld.cpp")
stage2_target(stage2_ecs_authoring_test)
add_test(NAME stage2_ecs_prepared_authoring COMMAND stage2_ecs_authoring_test)
set_tests_properties(stage2_ecs_prepared_authoring PROPERTIES TIMEOUT 15)
add_test(NAME stage2_ecs_world_dso
    COMMAND stage2_ecs_test
        $<TARGET_FILE:stage2_ecs_domain>
        $<TARGET_FILE:stage2_ecs_position>
        $<TARGET_FILE:stage2_ecs_velocity>
        $<TARGET_FILE:stage2_ecs_position_v2>)

add_library(stage2_ecs_project_runtime SHARED
    ProjectCatalogProbe.cpp ProjectCatalogFixture.cpp
    "${TYE_ROOT}/modules/core/Ecs/control/EcsWorld.cpp")
stage2_target(stage2_ecs_project_runtime)
target_include_directories(stage2_ecs_project_runtime PRIVATE
    "${TYE_ROOT}/modules/core/Ecs/base")
set_target_properties(stage2_ecs_project_runtime PROPERTIES
    PREFIX "" OUTPUT_NAME "tye_ecs_project_catalog_fixture")
add_executable(stage2_ecs_project_catalog_test ProjectCatalogTest.cpp)
stage2_target(stage2_ecs_project_catalog_test)
target_link_libraries(stage2_ecs_project_catalog_test PRIVATE ${CMAKE_DL_LIBS})
add_test(NAME stage2_ecs_project_catalog_dso
    COMMAND stage2_ecs_project_catalog_test
        $<TARGET_FILE:stage2_ecs_project_runtime>)
