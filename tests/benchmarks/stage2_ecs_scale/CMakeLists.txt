cmake_minimum_required(VERSION 3.22)
project(Stage2EcsScaleBenchmark LANGUAGES CXX)

if(NOT IS_ABSOLUTE "${ENTT_INPUT_DIR}" OR
   NOT EXISTS "${ENTT_INPUT_DIR}/entt.hpp" OR
   NOT EXISTS "${ENTT_INPUT_DIR}/LICENSE")
    message(FATAL_ERROR "Set ENTT_INPUT_DIR to the reviewed local EnTT input")
endif()
file(SHA256 "${ENTT_INPUT_DIR}/entt.hpp" entt_hash)
file(SHA256 "${ENTT_INPUT_DIR}/LICENSE" license_hash)
if(NOT entt_hash STREQUAL "0c764ba30306173ed0b12b5bee1250541a64a6e2a863bbf25ea1828d2d200a53" OR
   NOT license_hash STREQUAL "3e006921bc500b1284f13e5f880b7b5c3654d71f28f7cfab25a4553e343eec5b")
    message(FATAL_ERROR "Stage 2 scale probe requires reviewed local EnTT 3.15.0 inputs")
endif()

get_filename_component(TYE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
add_executable(stage2_ecs_scale
    Benchmark.cpp
    "${TYE_ROOT}/modules/core/Ecs/control/EcsWorld.cpp"
    "${TYE_ROOT}/modules/ordinary/Transform/base/TransformWorld.cpp")
target_compile_features(stage2_ecs_scale PRIVATE cxx_std_20)
target_include_directories(stage2_ecs_scale PRIVATE
    "${TYE_ROOT}/modules/core" "${TYE_ROOT}/modules/ordinary" "${TYE_ROOT}/engine/sdk"
    "${TYE_ROOT}/packages/TransformEcs/Runtime")
target_include_directories(stage2_ecs_scale SYSTEM PRIVATE "${ENTT_INPUT_DIR}")
if(NOT MSVC)
    target_compile_options(stage2_ecs_scale PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

add_executable(stage2_transform_memory
    MemoryFootprint.cpp
    "${TYE_ROOT}/modules/core/Ecs/control/EcsWorld.cpp"
    "${TYE_ROOT}/modules/ordinary/Transform/base/TransformWorld.cpp")
target_compile_features(stage2_transform_memory PRIVATE cxx_std_20)
target_include_directories(stage2_transform_memory PRIVATE
    "${TYE_ROOT}/modules/core" "${TYE_ROOT}/modules/ordinary" "${TYE_ROOT}/engine/sdk"
    "${TYE_ROOT}/packages/TransformEcs/Runtime")
target_include_directories(stage2_transform_memory SYSTEM PRIVATE "${ENTT_INPUT_DIR}")
if(NOT MSVC)
    target_compile_options(stage2_transform_memory PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

add_executable(stage2_component_query_comparison ComponentQueryComparison.cpp)
target_compile_features(stage2_component_query_comparison PRIVATE cxx_std_20)
target_include_directories(stage2_component_query_comparison SYSTEM PRIVATE "${ENTT_INPUT_DIR}")
if(NOT MSVC)
    target_compile_options(stage2_component_query_comparison PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

if(UNIX)
    add_library(stage2_ecs_consumer_dso SHARED ConsumerDso.cpp)
    target_compile_features(stage2_ecs_consumer_dso PRIVATE cxx_std_20)
    target_link_libraries(stage2_component_query_comparison PRIVATE ${CMAKE_DL_LIBS})
    add_dependencies(stage2_component_query_comparison stage2_ecs_consumer_dso)
    set_target_properties(stage2_ecs_consumer_dso stage2_component_query_comparison
        PROPERTIES INTERPROCEDURAL_OPTIMIZATION FALSE)
    if(NOT MSVC)
        target_compile_options(stage2_ecs_consumer_dso PRIVATE -Wall -Wextra -Wpedantic -Werror -fno-lto)
        target_compile_options(stage2_component_query_comparison PRIVATE -fno-lto)
    endif()
endif()
