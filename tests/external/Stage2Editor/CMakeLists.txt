cmake_minimum_required(VERSION 3.22)
project(Stage2Editor LANGUAGES CXX)
enable_testing()

set(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../..")
add_executable(stage2_editor_test
    Test.cpp
    "${ROOT}/modules/ordinary/Editor/base/EditorWorld.cpp")
target_compile_features(stage2_editor_test PRIVATE cxx_std_20)
target_include_directories(stage2_editor_test PRIVATE "${ROOT}/modules/ordinary" "${ROOT}/engine/sdk")

add_library(stage2_editor_module_compile OBJECT "${ROOT}/modules/ordinary/Editor/module.cpp")
target_compile_features(stage2_editor_module_compile PRIVATE cxx_std_20)
target_include_directories(stage2_editor_module_compile PRIVATE
    "${ROOT}/modules/ordinary" "${ROOT}/engine/sdk" "${ROOT}/engine/source"
    "${ROOT}/modules/core" "${ROOT}/resource_modules"
    "${ROOT}/modules/launcher")

if(APPLE)
    target_compile_options(stage2_editor_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
    target_compile_options(stage2_editor_module_compile PRIVATE
        -Wall -Wextra -Wpedantic -Werror)
endif()
add_test(NAME stage2_editor_domain COMMAND stage2_editor_test)
add_executable(stage2_project_author_test ProjectAuthorTest.cpp "${ROOT}/modules/ordinary/Editor/base/EditorWorld.cpp")
target_compile_features(stage2_project_author_test PRIVATE cxx_std_20)
target_include_directories(stage2_project_author_test PRIVATE "${ROOT}/modules/ordinary" "${ROOT}/engine/sdk")
target_compile_options(stage2_project_author_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
add_test(NAME stage2_project_author COMMAND stage2_project_author_test)
set_tests_properties(stage2_project_author PROPERTIES TIMEOUT 15)
