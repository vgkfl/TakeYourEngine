cmake_minimum_required(VERSION 3.22)
project(Stage2SceneDocument LANGUAGES CXX)
enable_testing()

set(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../..")
add_executable(stage2_scene_document_test
    Test.cpp
    "${ROOT}/packages/SceneDocument/Runtime/SceneDocument/base/SceneDocumentWorld.cpp")
target_compile_features(stage2_scene_document_test PRIVATE cxx_std_20)
target_include_directories(stage2_scene_document_test PRIVATE
    "${ROOT}/packages/SceneDocument/Runtime" "${ROOT}/modules/ordinary" "${ROOT}/engine/sdk")

add_library(stage2_scene_document_module_compile OBJECT
    "${ROOT}/packages/SceneDocument/Runtime/SceneDocument/module.cpp")
target_compile_features(stage2_scene_document_module_compile PRIVATE cxx_std_20)
target_include_directories(stage2_scene_document_module_compile PRIVATE
    "${ROOT}/packages/SceneDocument/Runtime" "${ROOT}/modules/ordinary" "${ROOT}/engine/sdk" "${ROOT}/engine/source"
    "${ROOT}/modules/core" "${ROOT}/resource_modules"
    "${ROOT}/modules/launcher" "${ROOT}/packages/SceneDocument/Runtime")

if(APPLE)
    target_compile_options(stage2_scene_document_test PRIVATE
        -Wall -Wextra -Wpedantic -Werror)
    target_compile_options(stage2_scene_document_module_compile PRIVATE
        -Wall -Wextra -Wpedantic -Werror)
endif()
add_test(NAME stage2_scene_document_domain COMMAND stage2_scene_document_test)

add_executable(stage2_content_text_test ContentTextTest.cpp)
target_compile_features(stage2_content_text_test PRIVATE cxx_std_20)
target_include_directories(stage2_content_text_test PRIVATE
    "${ROOT}/packages/SceneDocument/Runtime" "${ROOT}/modules/ordinary" "${ROOT}/engine/sdk" "${ROOT}/engine/source")
target_compile_options(stage2_content_text_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
add_test(NAME stage2_content_text COMMAND stage2_content_text_test)
set_tests_properties(stage2_content_text PROPERTIES TIMEOUT 15)

add_executable(stage2_world_document_test WorldDocumentTest.cpp)
target_compile_features(stage2_world_document_test PRIVATE cxx_std_20)
target_include_directories(stage2_world_document_test PRIVATE "${ROOT}/modules/ordinary" "${ROOT}/engine/sdk")
target_compile_options(stage2_world_document_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
add_test(NAME stage2_world_document COMMAND stage2_world_document_test)
set_tests_properties(stage2_world_document PROPERTIES TIMEOUT 15)
