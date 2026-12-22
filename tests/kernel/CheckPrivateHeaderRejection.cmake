foreach(required CXX_COMPILER TEST_ROOT SDK_INCLUDE PROJECT_INCLUDE)
    if(NOT DEFINED ${required} OR "${${required}}" STREQUAL "")
        message(FATAL_ERROR "${required} is required")
    endif()
endforeach()

file(REMOVE_RECURSE "${TEST_ROOT}")
file(MAKE_DIRECTORY "${TEST_ROOT}")

function(expect_compile_failure name include_line include_project)
    set(source "${TEST_ROOT}/${name}.cpp")
    file(WRITE "${source}" "${include_line}\nint main() { return 0; }\n")
    set(command "${CXX_COMPILER}" -std=c++20 -fsyntax-only
        -I "${SDK_INCLUDE}")
    if(include_project)
        list(APPEND command -I "${PROJECT_INCLUDE}")
    endif()
    if(DEFINED OSX_SYSROOT AND NOT "${OSX_SYSROOT}" STREQUAL "")
        list(APPEND command -isysroot "${OSX_SYSROOT}")
    endif()
    list(APPEND command "${source}")
    execute_process(
        COMMAND ${command}
        RESULT_VARIABLE result
        OUTPUT_QUIET
        ERROR_QUIET)
    if(result EQUAL 0)
        message(FATAL_ERROR
            "Forbidden private include unexpectedly compiled: ${name}")
    endif()
endfunction()

expect_compile_failure(
    core_only "#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>" TRUE)
expect_compile_failure(
    old_public "#include <tye/resource/ResourceViewCApi.h>" TRUE)
expect_compile_failure(
    old_classified "#include <Interface/tye/resource/ResourceViewCApi.h>" TRUE)
expect_compile_failure(
    private_control "#include <ResourceManager/control/ResourceManager.hpp>" TRUE)
expect_compile_failure(
    project_without_contract "#include <ProjectManager/include/Interface/tye/project/ProjectManagerApi.hpp>" FALSE)
expect_compile_failure(
    module_root "#include <module.cpp>" TRUE)

message(STATUS "Forbidden private and module-root includes are rejected.")
