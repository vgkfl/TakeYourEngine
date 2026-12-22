foreach(required CMAKE_COMMAND_PATH PROJECT_ROOT TEST_ROOT)
    if(NOT DEFINED ${required} OR "${${required}}" STREQUAL "")
        message(FATAL_ERROR "${required} is required")
    endif()
endforeach()

file(REMOVE_RECURSE "${TEST_ROOT}")
file(MAKE_DIRECTORY "${TEST_ROOT}")

if(APPLE)
    set(_fixture_shared_suffix ".dylib")
else()
    set(_fixture_shared_suffix ".so")
endif()

function(run_registry_case case_name should_configure)
    set(case_root "${TEST_ROOT}/${case_name}")
    set(case_build "${case_root}/build")
    set(module_root "${case_root}/modules/ordinary/Fixture")
    file(MAKE_DIRECTORY "${module_root}/include/Interface/tye/fixture")
    file(WRITE "${module_root}/include/Interface/tye/fixture/Api.hpp"
        "#pragma once\nnamespace fixture { inline int Value() { return 1; } }\n")
    file(WRITE "${module_root}/module.cpp"
        "#include <Fixture/include/Interface/tye/fixture/Api.hpp>\nextern \"C\" int fixture_value() { return fixture::Value(); }\n")
    set(target_source "${module_root}/module.cpp")
    if(case_name STREQUAL "entrypoint_missing")
        file(WRITE "${module_root}/not_module.cpp"
            "extern \"C\" int fixture_value() { return 1; }\n")
        set(target_source "${module_root}/not_module.cpp")
    endif()
    if(case_name STREQUAL "nested_manifest")
        file(MAKE_DIRECTORY "${module_root}/hidden")
        file(WRITE "${module_root}/hidden/module.json"
            "{\"schemaVersion\":5,\"kind\":\"ordinary\",\"generationPolicy\":\"multi_generation\",\"binary\":\"hidden.dylib\"}\n")
    endif()
    if(case_name STREQUAL "public_header_outside_tye")
        file(WRITE "${module_root}/include/Bypass.hpp"
            "#pragma once\ninline int Bypass() { return 0; }\n")
    endif()
    if(case_name STREQUAL "public_symlink_outside_tye")
        file(CREATE_LINK
            "${module_root}/include/Interface/tye/fixture/Api.hpp"
            "${module_root}/include/Outside.hpp"
            SYMBOLIC RESULT public_symlink_result)
        if(NOT public_symlink_result STREQUAL "0")
            message(FATAL_ERROR
                "Could not create public-facade symlink fixture: ${public_symlink_result}")
        endif()
    endif()

    set(extra_cmake "")
    set(extra_target_cmake "")
    if(case_name STREQUAL "orphan_directory")
        set(extra_cmake
            "tye_validate_runtime_module_registry()")
    elseif(case_name STREQUAL "orphan_target")
        # Keep one valid registration but add a second shared target compiling
        # the same physical module entry point.  The reverse registry audit
        # must reject this target even though the module directory itself has
        # one otherwise valid registration.
        string(CONCAT extra_target_cmake
            "add_library(orphan SHARED \"${module_root}/module.cpp\")\n"
            "set_target_properties(orphan PROPERTIES PREFIX \"\" OUTPUT_NAME \"orphan\")\n")
        set(extra_cmake
            "tye_register_runtime_module(fixture \"${module_root}\" ordinary)\n"
            "tye_validate_runtime_module_registry()")
    elseif(case_name STREQUAL "platform_target")
        # Imported platform targets are resolved to their concrete basename in
        # the generated registry, so the DSO checker can compare otool output
        # without depending on a build-tree target name.  Link it as well so
        # the direct target allowlist is exercised by this positive fixture.
        string(CONCAT extra_target_cmake
            "add_library(approved_platform SHARED IMPORTED)\n"
            "set_target_properties(approved_platform PROPERTIES IMPORTED_LOCATION \"/opt/platform/libapproved.dylib\")\n"
            "target_link_libraries(fixture PRIVATE approved_platform)\n")
        set(registry_output "${case_build}/registry.cmake")
        string(CONCAT extra_cmake
            "tye_register_runtime_module(fixture \"${module_root}\" ordinary ALLOWED_PLATFORM_LIBRARIES approved_platform)\n"
            "tye_write_runtime_module_registry(\"${registry_output}\")\n"
            "tye_validate_runtime_module_registry()")
    elseif(case_name STREQUAL "static_platform_target" OR case_name STREQUAL "unmarked_static_platform_target")
        file(WRITE "${module_root}/helper.cpp" "int helper() { return 1; }\n")
        string(CONCAT extra_target_cmake
            "add_library(approved_static STATIC \"${module_root}/helper.cpp\")\n"
            "target_link_libraries(fixture PRIVATE approved_static)\n")
        if(case_name STREQUAL "static_platform_target")
            string(APPEND extra_target_cmake "set_target_properties(approved_static PROPERTIES TYE_PLATFORM_LIBRARY TRUE)\n")
        endif()
        string(CONCAT extra_cmake
            "tye_register_runtime_module(fixture \"${module_root}\" ordinary ALLOWED_PLATFORM_LIBRARIES approved_static)\n"
            "tye_validate_runtime_module_registry()")
    elseif(case_name STREQUAL "undeclared_contract_link")
        string(CONCAT extra_target_cmake
            "add_library(unapproved_contract INTERFACE)\n"
            "target_link_libraries(fixture PRIVATE unapproved_contract)\n")
        string(CONCAT extra_cmake
            "tye_register_runtime_module(fixture \"${module_root}\" ordinary)\n"
            "tye_validate_runtime_module_registry()")
    elseif(case_name STREQUAL "declared_contract_link")
        string(CONCAT extra_target_cmake
            "add_library(approved_contract INTERFACE)\n"
            "target_link_libraries(fixture PRIVATE approved_contract)\n")
        string(CONCAT extra_cmake
            "tye_register_runtime_module(fixture \"${module_root}\" ordinary ALLOWED_EXTERNAL_CONTRACTS approved_contract)\n"
            "tye_validate_runtime_module_registry()")
    elseif(case_name STREQUAL "approved_sdk_contract")
        file(WRITE "${module_root}/sdk.cpp" "int sdk_value() { return 1; }\n")
        string(CONCAT extra_target_cmake
            "add_library(approved_sdk STATIC \"${module_root}/sdk.cpp\")\n"
            "set_target_properties(approved_sdk PROPERTIES TYE_RUNTIME_MODULE_APPROVED_SDK_LIBRARY TRUE)\n"
            "add_library(approved_contract INTERFACE)\n"
            "target_link_libraries(approved_contract INTERFACE approved_sdk)\n"
            "target_link_libraries(fixture PRIVATE approved_contract)\n")
        string(CONCAT extra_cmake
            "tye_register_runtime_module(fixture \"${module_root}\" ordinary ALLOWED_EXTERNAL_CONTRACTS approved_contract)\n"
            "tye_validate_runtime_module_registry()")
    elseif(case_name STREQUAL "declared_static_contract")
        file(WRITE "${module_root}/contract.cpp"
            "int contract_value() { return 1; }\n")
        string(CONCAT extra_target_cmake
            "add_library(approved_contract STATIC \"${module_root}/contract.cpp\")\n"
            "target_link_libraries(fixture PRIVATE approved_contract)\n")
        string(CONCAT extra_cmake
            "tye_register_runtime_module(fixture \"${module_root}\" ordinary ALLOWED_EXTERNAL_CONTRACTS approved_contract)\n"
            "tye_validate_runtime_module_registry()")
    elseif(case_name STREQUAL "declared_object_contract")
        file(WRITE "${module_root}/contract.cpp"
            "int contract_value() { return 1; }\n")
        string(CONCAT extra_target_cmake
            "add_library(approved_contract OBJECT \"${module_root}/contract.cpp\")\n"
            "target_link_libraries(fixture PRIVATE approved_contract)\n")
        string(CONCAT extra_cmake
            "tye_register_runtime_module(fixture \"${module_root}\" ordinary ALLOWED_EXTERNAL_CONTRACTS approved_contract)\n"
            "tye_validate_runtime_module_registry()")
    elseif(case_name STREQUAL "transitive_static_contract")
        file(WRITE "${module_root}/contract.cpp"
            "int contract_value() { return 1; }\n")
        string(CONCAT extra_target_cmake
            "add_library(contract_implementation STATIC \"${module_root}/contract.cpp\")\n"
            "add_library(approved_contract INTERFACE)\n"
            "target_link_libraries(approved_contract INTERFACE contract_implementation)\n"
            "target_link_libraries(fixture PRIVATE approved_contract)\n")
        string(CONCAT extra_cmake
            "tye_register_runtime_module(fixture \"${module_root}\" ordinary ALLOWED_EXTERNAL_CONTRACTS approved_contract)\n"
            "tye_validate_runtime_module_registry()")
    elseif(case_name STREQUAL "transitive_contract_source")
        file(WRITE "${module_root}/contract.cpp"
            "int contract_value() { return 1; }\n")
        string(CONCAT extra_target_cmake
            "add_library(approved_contract INTERFACE)\n"
            "target_sources(approved_contract INTERFACE \"${module_root}/contract.cpp\")\n"
            "target_link_libraries(fixture PRIVATE approved_contract)\n")
        string(CONCAT extra_cmake
            "tye_register_runtime_module(fixture \"${module_root}\" ordinary ALLOWED_EXTERNAL_CONTRACTS approved_contract)\n"
            "tye_validate_runtime_module_registry()")
    elseif(case_name STREQUAL "outside_module_source")
        file(WRITE "${case_root}/outside.cpp"
            "int outside_value() { return 1; }\n")
        string(CONCAT extra_target_cmake
            "target_sources(fixture PRIVATE \"${case_root}/outside.cpp\")\n")
        string(CONCAT extra_cmake
            "tye_register_runtime_module(fixture \"${module_root}\" ordinary)\n"
            "tye_validate_runtime_module_registry()")
    elseif(case_name STREQUAL "generator_expression_source")
        file(WRITE "${module_root}/generated.cpp"
            "int generated_value() { return 1; }\n")
        string(CONCAT extra_target_cmake
            "target_sources(fixture PRIVATE \"$<$<BOOL:1>:${module_root}/generated.cpp>\")\n")
        string(CONCAT extra_cmake
            "tye_register_runtime_module(fixture \"${module_root}\" ordinary)\n"
            "tye_validate_runtime_module_registry()")
    elseif(case_name STREQUAL "undeclared_platform_link")
        string(CONCAT extra_target_cmake
            "add_library(unapproved_platform SHARED IMPORTED)\n"
            "set_target_properties(unapproved_platform PROPERTIES IMPORTED_LOCATION \"/opt/platform/libunapproved.dylib\")\n"
            "target_link_libraries(fixture PRIVATE unapproved_platform)\n")
        string(CONCAT extra_cmake
            "tye_register_runtime_module(fixture \"${module_root}\" ordinary)\n"
            "tye_validate_runtime_module_registry()")
    elseif(case_name STREQUAL "undeclared_static_link")
        file(WRITE "${module_root}/helper.cpp"
            "int helper() { return 0; }\n")
        string(CONCAT extra_target_cmake
            "add_library(unapproved_static STATIC \"${module_root}/helper.cpp\")\n"
            "target_link_libraries(fixture PRIVATE unapproved_static)\n")
        string(CONCAT extra_cmake
            "tye_register_runtime_module(fixture \"${module_root}\" ordinary)\n"
            "tye_validate_runtime_module_registry()")
    elseif(case_name STREQUAL "system_threads_link")
        string(CONCAT extra_target_cmake
            "find_package(Threads REQUIRED)\n"
            "target_link_libraries(fixture PRIVATE Threads::Threads)\n")
        string(CONCAT extra_cmake
            "tye_register_runtime_module(fixture \"${module_root}\" ordinary)\n"
            "tye_validate_runtime_module_registry()")
    elseif(case_name STREQUAL "binary_mismatch")
        string(CONCAT extra_cmake
            "tye_register_runtime_module(fixture \"${module_root}\" ordinary)\n"
            "tye_validate_runtime_module_registry()")
    elseif(case_name STREQUAL "outside_root")
        # The module is deliberately outside the three approved roots.
        set(outside_root "${case_root}/outside/Fixture")
        file(MAKE_DIRECTORY "${outside_root}/include/Interface/tye/fixture")
        file(COPY "${module_root}/include/" DESTINATION "${outside_root}/include")
        file(COPY "${module_root}/module.cpp" DESTINATION "${outside_root}")
        set(module_root "${outside_root}")
        string(CONCAT extra_cmake
            "tye_register_runtime_module(fixture \"${module_root}\" ordinary)\n"
            "tye_validate_runtime_module_registry()")
    elseif(case_name STREQUAL "duplicate_registration")
        string(CONCAT extra_cmake
            "tye_register_runtime_module(fixture \"${module_root}\" ordinary)\n"
            "tye_register_runtime_module(fixture \"${module_root}\" ordinary)\n"
            "tye_validate_runtime_module_registry()")
    elseif(case_name STREQUAL "wrong_root_kind")
        string(CONCAT extra_cmake
            "tye_register_runtime_module(fixture \"${module_root}\" core)\n"
            "tye_validate_runtime_module_registry()")
    elseif(case_name STREQUAL "duplicate_physical_root")
        file(MAKE_DIRECTORY "${case_root}/modules/core")
        file(CREATE_LINK "${module_root}" "${case_root}/modules/core/Alias"
            SYMBOLIC RESULT symlink_result)
        if(NOT symlink_result STREQUAL "0")
            message(FATAL_ERROR
                "Could not create duplicate physical-root fixture: ${symlink_result}")
        endif()
        string(CONCAT extra_cmake
            "tye_register_runtime_module(fixture \"${module_root}\" ordinary)\n"
            "tye_validate_runtime_module_registry()")
    elseif(case_name STREQUAL "late_registration")
        string(CONCAT extra_cmake
            "set_property(GLOBAL PROPERTY TYE_RUNTIME_MODULE_REGISTRY_FINALIZED TRUE)\n"
            "tye_register_runtime_module(fixture \"${module_root}\" ordinary)\n")
    elseif(case_name STREQUAL "nested_manifest")
        string(CONCAT extra_cmake
            "tye_register_runtime_module(fixture \"${module_root}\" ordinary)\n"
            "tye_validate_runtime_module_registry()")
    else()
        string(CONCAT extra_cmake
            "tye_register_runtime_module(fixture \"${module_root}\" ordinary)\n"
            "tye_validate_runtime_module_registry()")
    endif()

    set(manifest_binary "fixture${_fixture_shared_suffix}")
    if(case_name STREQUAL "binary_mismatch")
        set(manifest_binary "different${_fixture_shared_suffix}")
    elseif(case_name STREQUAL "nested_binary")
        set(manifest_binary "nested/fixture${_fixture_shared_suffix}")
    endif()
    file(WRITE "${module_root}/module.json"
        "{\"schemaVersion\":5,\"id\":\"test.fixture\",\"name\":\"Fixture\",\"version\":\"1.0.0\",\"kind\":\"ordinary\",\"generationPolicy\":\"multi_generation\",\"binary\":\"${manifest_binary}\"}\n")

    # `string(CONFIGURE ... @ONLY)` resolves uppercase placeholders from the
    # local scope explicitly; the fixture is invoked once per case function.
    set(MODULE_ROOT "${module_root}")
    set(TARGET_SOURCE "${target_source}")
    set(EXTRA_TARGET_CMAKE "${extra_target_cmake}")
    set(EXTRA_CMAKE "${extra_cmake}")
    set(project_file [=[
cmake_minimum_required(VERSION 3.20)
project(RuntimeModuleRegistryFixture LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
include("@PROJECT_ROOT@/cmake/modules/RuntimeModuleLayout.cmake")
add_library(fixture SHARED "@TARGET_SOURCE@")
set_target_properties(fixture PROPERTIES PREFIX "" OUTPUT_NAME "fixture")
target_include_directories(fixture PRIVATE "@MODULE_ROOT@/include")
@EXTRA_TARGET_CMAKE@
@EXTRA_CMAKE@
]=])
    string(CONFIGURE "${project_file}" configured_project @ONLY)
    file(WRITE "${case_root}/CMakeLists.txt" "${configured_project}")

    execute_process(
        COMMAND "${CMAKE_COMMAND_PATH}" -S "${case_root}" -B "${case_build}"
            -DCMAKE_BUILD_TYPE=Debug
        RESULT_VARIABLE configure_result
        OUTPUT_VARIABLE configure_output
        ERROR_VARIABLE configure_error)
    if(should_configure)
        if(NOT configure_result EQUAL 0)
            message(FATAL_ERROR
                "Registry valid case '${case_name}' did not configure:\n"
                "${configure_output}\n${configure_error}")
        endif()
        if(case_name STREQUAL "platform_target")
            file(READ "${case_build}/registry.cmake" platform_registry)
            if(NOT platform_registry MATCHES
               "TYE_RUNTIME_MODULE_1_ALLOWED_PLATFORM_LIBRARIES.*libapproved[.]dylib")
                message(FATAL_ERROR
                    "Imported platform target was not resolved to its dynamic-library basename.")
            endif()
        endif()
    elseif(configure_result EQUAL 0)
        message(FATAL_ERROR
            "Registry invalid case '${case_name}' unexpectedly configured successfully.")
    endif()
endfunction()

run_registry_case(valid TRUE)
run_registry_case(orphan_directory FALSE)
run_registry_case(orphan_target FALSE)
run_registry_case(platform_target TRUE)
run_registry_case(static_platform_target TRUE)
run_registry_case(unmarked_static_platform_target FALSE)
run_registry_case(declared_contract_link TRUE)
run_registry_case(approved_sdk_contract TRUE)
run_registry_case(public_header_outside_tye FALSE)
run_registry_case(public_symlink_outside_tye FALSE)
run_registry_case(undeclared_contract_link FALSE)
run_registry_case(undeclared_static_link FALSE)
run_registry_case(declared_static_contract FALSE)
run_registry_case(declared_object_contract FALSE)
run_registry_case(transitive_static_contract FALSE)
run_registry_case(transitive_contract_source FALSE)
run_registry_case(outside_module_source FALSE)
run_registry_case(generator_expression_source FALSE)
run_registry_case(undeclared_platform_link FALSE)
run_registry_case(system_threads_link TRUE)
run_registry_case(binary_mismatch FALSE)
run_registry_case(nested_binary FALSE)
run_registry_case(outside_root FALSE)
run_registry_case(duplicate_registration FALSE)
run_registry_case(wrong_root_kind FALSE)
run_registry_case(duplicate_physical_root FALSE)
run_registry_case(entrypoint_missing FALSE)
run_registry_case(late_registration FALSE)
run_registry_case(nested_manifest FALSE)

message(STATUS "Runtime module directory/target registry rejects orphan and identity mismatches.")
