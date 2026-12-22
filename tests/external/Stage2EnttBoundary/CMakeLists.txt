cmake_minimum_required(VERSION 3.20)
project(Stage2EnttBoundary LANGUAGES CXX)

if(NOT IS_ABSOLUTE "${ENTT_INPUT_DIR}")
    message(FATAL_ERROR "Set ENTT_INPUT_DIR to the reviewed local EnTT 3.15.0 directory")
endif()
foreach(input entt.hpp LICENSE)
    if(NOT EXISTS "${ENTT_INPUT_DIR}/${input}")
        message(FATAL_ERROR "Local EnTT input missing: ${input}; no download fallback")
    endif()
endforeach()
file(SHA256 "${ENTT_INPUT_DIR}/entt.hpp" entt_hash)
file(SHA256 "${ENTT_INPUT_DIR}/LICENSE" license_hash)
if(NOT entt_hash STREQUAL "0c764ba30306173ed0b12b5bee1250541a64a6e2a863bbf25ea1828d2d200a53" OR
   NOT license_hash STREQUAL "3e006921bc500b1284f13e5f880b7b5c3654d71f28f7cfab25a4553e343eec5b")
    message(FATAL_ERROR "Only the reviewed local EnTT 3.15.0 inputs are accepted")
endif()

function(add_component_owner name definition)
    add_library(${name} SHARED ComponentOwner.cpp)
    target_include_directories(${name} SYSTEM PRIVATE "${ENTT_INPUT_DIR}")
    target_compile_definitions(${name} PRIVATE ${definition})
    target_compile_features(${name} PRIVATE cxx_std_20)
    set_target_properties(${name} PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES)
    if(NOT MSVC)
        target_compile_options(${name} PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
endfunction()

add_component_owner(stage2_position_owner STAGE2_POSITION)
add_component_owner(stage2_velocity_owner STAGE2_VELOCITY)
add_component_owner(stage2_position_owner_v2 STAGE2_POSITION_LAYOUT_V2)
target_compile_definitions(stage2_position_owner_v2 PRIVATE STAGE2_POSITION)

add_executable(stage2_entt_boundary_test BoundaryTest.cpp)
target_compile_features(stage2_entt_boundary_test PRIVATE cxx_std_20)
target_link_libraries(stage2_entt_boundary_test PRIVATE ${CMAKE_DL_LIBS})
if(NOT MSVC)
    target_compile_options(stage2_entt_boundary_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

enable_testing()
add_test(NAME stage2_entt_boundary
    COMMAND stage2_entt_boundary_test
        $<TARGET_FILE:stage2_position_owner>
        $<TARGET_FILE:stage2_velocity_owner>
        $<TARGET_FILE:stage2_position_owner_v2>)
