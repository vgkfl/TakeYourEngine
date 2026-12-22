foreach(required CMAKE_COMMAND_PATH CHECKER TEST_ROOT)
    if(NOT DEFINED ${required} OR "${${required}}" STREQUAL "")
        message(FATAL_ERROR "${required} is required")
    endif()
endforeach()

set(extensions c cc cpp cxx m mm h hh hpp hxx inl ipp tpp)
file(REMOVE_RECURSE "${TEST_ROOT}")
file(MAKE_DIRECTORY "${TEST_ROOT}")

if(APPLE)
    set(fixture_shared_suffix ".dylib")
else()
    set(fixture_shared_suffix ".so")
endif()

foreach(extension IN LISTS extensions)
    set(case_root "${TEST_ROOT}/${extension}")
    set(source_root "${case_root}/engine/source")
    set(module_root "${source_root}/modules/ordinary/Fixture")
    set(sdk_root "${case_root}/sdk")
    set(build_public_root "${case_root}/build-public")
    file(MAKE_DIRECTORY
        "${module_root}/include/Interface/tye/fixture"
        "${sdk_root}/tye"
        "${build_public_root}/tye")
    file(WRITE "${module_root}/include/Interface/tye/fixture/Api.hpp"
        "#pragma once\nnamespace fixture { inline int Value() { return 1; } }\n")
    file(WRITE "${module_root}/module.cpp"
        "#include <Fixture/include/Interface/tye/fixture/Api.hpp>\nextern \"C\" int fixture_value() { return fixture::Value(); }\n")
    # This file is intentionally outside the public facade.  The source
    # scanner must still inspect every supported implementation/header suffix.
    file(WRITE "${module_root}/private.${extension}"
        "#include <coreOnly/tye/forbidden.hpp>\n")
    file(WRITE "${module_root}/module.json"
        "{\"schemaVersion\":5,\"id\":\"test.fixture\",\"name\":\"Fixture\",\"version\":\"1.0.0\",\"kind\":\"ordinary\",\"generationPolicy\":\"multi_generation\",\"binary\":\"fixture${fixture_shared_suffix}\"}\n")

    set(registry_file "${case_root}/registry.cmake")
    file(WRITE "${registry_file}"
        "set(TYE_RUNTIME_MODULE_REGISTRY_COUNT 1)\n"
        "set(TYE_RUNTIME_MODULE_1_TARGET [==[fixture]==])\n"
        "set(TYE_RUNTIME_MODULE_1_ROOT [==[${module_root}]==])\n"
        "set(TYE_RUNTIME_MODULE_1_MANIFEST [==[${module_root}/module.json]==])\n"
        "set(TYE_RUNTIME_MODULE_1_KIND [==[ordinary]==])\n"
        "set(TYE_RUNTIME_MODULE_1_PUBLIC_ROOT [==[${module_root}/include]==])\n"
        "set(TYE_RUNTIME_MODULE_1_BUILD_PUBLIC_ROOT [==[${build_public_root}]==])\n"
        "set(TYE_RUNTIME_MODULE_1_BINARY [==[fixture${fixture_shared_suffix}]==])\n"
        "set(TYE_RUNTIME_MODULE_1_OUTPUT_RELATIVE [==[fixture${fixture_shared_suffix}]==])\n"
        "set(TYE_RUNTIME_MODULE_1_ALLOWED_INCLUDE_ROOTS [==[${sdk_root}]==])\n")
    set(compile_commands "${case_root}/compile_commands.json")
    # Give implementation fixtures a real compile_commands entry as well.
    # Otherwise the checker could pass this negative test merely because an
    # implementation command is missing, without proving that the extension
    # was scanned for a private include.
    set(compile_entries
        "  {\n    \"command\": \"clang++ -I${sdk_root} -I${build_public_root}\",\n    \"file\": \"${module_root}/module.cpp\"\n  }")
    if(extension MATCHES "^(c|cc|cpp|cxx|m|mm)$")
        list(APPEND compile_entries
            "  {\n    \"command\": \"clang++ -I${sdk_root} -I${build_public_root}\",\n    \"file\": \"${module_root}/private.${extension}\"\n  }")
    endif()
    string(JOIN ",\n" compile_json ${compile_entries})
    file(WRITE "${compile_commands}" "[\n${compile_json}\n]\n")

    execute_process(
        COMMAND "${CMAKE_COMMAND_PATH}"
            "-DSOURCE_ROOT=${source_root}"
            "-DCOMPILE_COMMANDS=${compile_commands}"
            "-DMODULE_SDK_BUILD_ROOT=${sdk_root}"
            "-DRUNTIME_MODULE_REGISTRY_FILE=${registry_file}"
            "-DRUNTIME_MODULE_LIBRARY_COUNT=0"
            -DSKIP_DSO_CHECK=TRUE
            -P "${CHECKER}"
        RESULT_VARIABLE checker_result
        OUTPUT_VARIABLE checker_output
        ERROR_VARIABLE checker_error)
    if(checker_result EQUAL 0)
        message(FATAL_ERROR
            "Include boundary checker failed to reject private .${extension} fixture.")
    endif()
endforeach()

# An arbitrary external include root is not implicitly trusted merely because
# it is outside the known kernel/module trees. Every explicit compiler search
# root must be present in the registry whitelist.
set(unlisted_case "${TEST_ROOT}/unlisted-include")
set(unlisted_source_root "${unlisted_case}/engine/source")
set(unlisted_module_root
    "${unlisted_source_root}/modules/ordinary/Fixture")
set(unlisted_sdk_root "${unlisted_case}/sdk")
set(unlisted_build_root "${unlisted_case}/build-public")
set(unlisted_extra_root "${unlisted_case}/unlisted")
file(MAKE_DIRECTORY
    "${unlisted_module_root}/include/Interface/tye/fixture"
    "${unlisted_sdk_root}/tye"
    "${unlisted_build_root}/tye"
    "${unlisted_extra_root}")
file(WRITE "${unlisted_module_root}/include/Interface/tye/fixture/Api.hpp"
    "#pragma once\n")
file(WRITE "${unlisted_module_root}/module.cpp"
    "#include <Fixture/include/Interface/tye/fixture/Api.hpp>\nextern \"C\" int fixture_value() { return 1; }\n")
file(WRITE "${unlisted_case}/compile_commands.json"
    "[{\"command\":\"clang++ -I${unlisted_sdk_root} -I${unlisted_build_root} -I${unlisted_extra_root}\",\"file\":\"${unlisted_module_root}/module.cpp\"}]\n")
file(WRITE "${unlisted_case}/registry.cmake"
    "set(TYE_RUNTIME_MODULE_REGISTRY_COUNT 1)\n"
    "set(TYE_RUNTIME_MODULE_1_TARGET [==[fixture]==])\n"
    "set(TYE_RUNTIME_MODULE_1_ROOT [==[${unlisted_module_root}]==])\n"
    "set(TYE_RUNTIME_MODULE_1_PUBLIC_ROOT [==[${unlisted_module_root}/include]==])\n"
    "set(TYE_RUNTIME_MODULE_1_BUILD_PUBLIC_ROOT [==[${unlisted_build_root}]==])\n"
    "set(TYE_RUNTIME_MODULE_1_KIND [==[ordinary]==])\n"
    "set(TYE_RUNTIME_MODULE_1_BINARY [==[fixture${fixture_shared_suffix}]==])\n")
execute_process(
    COMMAND "${CMAKE_COMMAND_PATH}"
        "-DSOURCE_ROOT=${unlisted_source_root}"
        "-DCOMPILE_COMMANDS=${unlisted_case}/compile_commands.json"
        "-DMODULE_SDK_BUILD_ROOT=${unlisted_sdk_root}"
        "-DRUNTIME_MODULE_REGISTRY_FILE=${unlisted_case}/registry.cmake"
        -DRUNTIME_MODULE_LIBRARY_COUNT=0
        -DSKIP_DSO_CHECK=TRUE
        -P "${CHECKER}"
    RESULT_VARIABLE unlisted_include_result)
if(unlisted_include_result EQUAL 0)
    message(FATAL_ERROR
        "Include boundary checker accepted an undeclared external search root.")
endif()

# A registered lexical path is still rejected when its canonical target is a
# private kernel tree.
set(symlink_case "${TEST_ROOT}/symlink-private-include")
set(symlink_source_root "${symlink_case}/engine/source")
set(symlink_module_root "${symlink_source_root}/modules/ordinary/Fixture")
set(symlink_private_root
    "${symlink_source_root}/engine/source/Scheduler/include/coreOnly")
set(symlink_sdk_root "${symlink_case}/sdk")
set(symlink_build_root "${symlink_case}/build-public")
set(symlink_allowed_root "${symlink_case}/approved-contract")
file(MAKE_DIRECTORY
    "${symlink_module_root}/include/Interface/tye/fixture"
    "${symlink_private_root}/tye/scheduler"
    "${symlink_sdk_root}/tye"
    "${symlink_build_root}/tye")
file(WRITE "${symlink_module_root}/include/Interface/tye/fixture/Api.hpp"
    "#pragma once\n")
file(WRITE "${symlink_module_root}/module.cpp"
    "#include <Fixture/include/Interface/tye/fixture/Api.hpp>\nextern \"C\" int fixture_value() { return 1; }\n")
file(CREATE_LINK "${symlink_private_root}" "${symlink_allowed_root}"
    SYMBOLIC RESULT private_link_result)
if(NOT private_link_result STREQUAL "0")
    message(FATAL_ERROR
        "Could not create private include symlink fixture: ${private_link_result}")
endif()
file(WRITE "${symlink_case}/compile_commands.json"
    "[{\"command\":\"clang++ -I${symlink_sdk_root} -I${symlink_build_root} -I${symlink_allowed_root}\",\"file\":\"${symlink_module_root}/module.cpp\"}]\n")
file(WRITE "${symlink_case}/registry.cmake"
    "set(TYE_RUNTIME_MODULE_REGISTRY_COUNT 1)\n"
    "set(TYE_RUNTIME_MODULE_1_TARGET [==[fixture]==])\n"
    "set(TYE_RUNTIME_MODULE_1_ROOT [==[${symlink_module_root}]==])\n"
    "set(TYE_RUNTIME_MODULE_1_PUBLIC_ROOT [==[${symlink_module_root}/include]==])\n"
    "set(TYE_RUNTIME_MODULE_1_BUILD_PUBLIC_ROOT [==[${symlink_build_root}]==])\n"
    "set(TYE_RUNTIME_MODULE_1_KIND [==[ordinary]==])\n"
    "set(TYE_RUNTIME_MODULE_1_BINARY [==[fixture${fixture_shared_suffix}]==])\n"
    "set(TYE_RUNTIME_MODULE_1_ALLOWED_INCLUDE_ROOTS [==[${symlink_allowed_root}]==])\n")
execute_process(
    COMMAND "${CMAKE_COMMAND_PATH}"
        "-DSOURCE_ROOT=${symlink_source_root}"
        "-DCOMPILE_COMMANDS=${symlink_case}/compile_commands.json"
        "-DMODULE_SDK_BUILD_ROOT=${symlink_sdk_root}"
        "-DRUNTIME_MODULE_REGISTRY_FILE=${symlink_case}/registry.cmake"
        -DRUNTIME_MODULE_LIBRARY_COUNT=0
        -DSKIP_DSO_CHECK=TRUE
        -P "${CHECKER}"
    RESULT_VARIABLE symlink_include_result)
if(symlink_include_result EQUAL 0)
    message(FATAL_ERROR
        "Include boundary checker accepted an allowed-root symlink to a private tree.")
endif()

 # A non-empty DSO list with an empty registry is an orphan runtime binary and
 # must fail the bidirectional count check.  Use an existing dummy file so the
 # assertion cannot pass merely because the path itself is missing.
set(empty_registry_root "${TEST_ROOT}/empty-registry")
file(MAKE_DIRECTORY "${empty_registry_root}/engine/source"
    "${empty_registry_root}/sdk")
file(WRITE "${empty_registry_root}/registry.cmake"
    "set(TYE_RUNTIME_MODULE_REGISTRY_COUNT 0)\n")
file(WRITE "${empty_registry_root}/compile_commands.json" "[]\n")
file(WRITE "${empty_registry_root}/orphan.dylib" "fixture\n")
execute_process(
    COMMAND "${CMAKE_COMMAND_PATH}"
        "-DSOURCE_ROOT=${empty_registry_root}/engine/source"
        "-DCOMPILE_COMMANDS=${empty_registry_root}/compile_commands.json"
        "-DMODULE_SDK_BUILD_ROOT=${empty_registry_root}/sdk"
        "-DRUNTIME_MODULE_REGISTRY_FILE=${empty_registry_root}/registry.cmake"
        "-DRUNTIME_MODULE_LIBRARY_COUNT=1"
        "-DRUNTIME_MODULE_LIBRARY_1=${empty_registry_root}/orphan.dylib"
        -P "${CHECKER}"
    RESULT_VARIABLE orphan_dso_result)
if(orphan_dso_result EQUAL 0)
    message(FATAL_ERROR
        "Include boundary checker accepted a DSO without a registry entry.")
endif()

# Positive control for shell quoting: every required root lives under a path
# containing spaces, and the command uses concatenated, separated and `=`
# forms for the three supported include options.  The checker must parse these
# as paths rather than treating the command as raw text.
set(quoted_case "${TEST_ROOT}/quoted path")
set(quoted_source_root "${quoted_case}/engine/source")
set(quoted_module_root "${quoted_source_root}/modules/ordinary/Fixture")
set(quoted_sdk_root "${quoted_case}/sdk contract")
set(quoted_build_root "${quoted_case}/build public")
set(quoted_extra_root "${quoted_case}/external contract")
file(MAKE_DIRECTORY
    "${quoted_module_root}/include/Interface/tye/fixture"
    "${quoted_sdk_root}/tye"
    "${quoted_build_root}/tye"
    "${quoted_extra_root}/tye")
file(WRITE "${quoted_module_root}/include/Interface/tye/fixture/Api.hpp"
    "#pragma once\nnamespace fixture { inline int Value() { return 7; } }\n")
file(WRITE "${quoted_module_root}/module.cpp"
    "# include <Fixture/include/Interface/tye/fixture/Api.hpp>\n# include <ResourceManager/include/Support/tye/resource/ResourceCatalogAuthor.hpp>\n#\tinclude \"core/Owned.hpp\"\nextern \"C\" int fixture_value() { return fixture::Value(); }\n")
file(MAKE_DIRECTORY "${quoted_module_root}/core")
file(WRITE "${quoted_module_root}/core/Owned.hpp" "// same-owner private header\n")
file(WRITE "${quoted_module_root}/module.json"
    "{\"schemaVersion\":5,\"id\":\"test.quoted\",\"name\":\"Quoted\",\"version\":\"1.0.0\",\"kind\":\"ordinary\",\"generationPolicy\":\"multi_generation\",\"binary\":\"fixture${fixture_shared_suffix}\"}\n")
set(quoted_command
    "clang++ -I\"${quoted_sdk_root}\" -isystem \"${quoted_build_root}\" -iquote=\"${quoted_extra_root}\"")
string(REPLACE "\\" "\\\\" quoted_command_json "${quoted_command}")
string(REPLACE "\"" "\\\"" quoted_command_json "${quoted_command_json}")
set(quoted_file_json "${quoted_module_root}/module.cpp")
string(REPLACE "\\" "\\\\" quoted_file_json "${quoted_file_json}")
string(REPLACE "\"" "\\\"" quoted_file_json "${quoted_file_json}")
file(WRITE "${quoted_case}/compile_commands.json"
    "[{\"command\":\"${quoted_command_json}\",\"file\":\"${quoted_file_json}\"}]\n")
file(WRITE "${quoted_case}/registry.cmake"
    "set(TYE_RUNTIME_MODULE_REGISTRY_COUNT 1)\n"
    "set(TYE_RUNTIME_MODULE_1_TARGET [==[fixture]==])\n"
    "set(TYE_RUNTIME_MODULE_1_ROOT [==[${quoted_module_root}]==])\n"
    "set(TYE_RUNTIME_MODULE_1_PUBLIC_ROOT [==[${quoted_module_root}/include]==])\n"
    "set(TYE_RUNTIME_MODULE_1_BUILD_PUBLIC_ROOT [==[${quoted_build_root}]==])\n"
    "set(TYE_RUNTIME_MODULE_1_KIND [==[ordinary]==])\n"
    "set(TYE_RUNTIME_MODULE_1_BINARY [==[fixture${fixture_shared_suffix}]==])\n"
    "set(TYE_RUNTIME_MODULE_1_ALLOWED_INCLUDE_ROOTS [==[${quoted_extra_root}]==])\n"
    "set(TYE_RUNTIME_MODULE_1_ALLOWED_PLATFORM_LIBRARIES [==[libapproved.dylib]==])\n")
execute_process(
    COMMAND "${CMAKE_COMMAND_PATH}"
        "-DSOURCE_ROOT=${quoted_source_root}"
        "-DCOMPILE_COMMANDS=${quoted_case}/compile_commands.json"
        "-DMODULE_SDK_BUILD_ROOT=${quoted_sdk_root}"
        "-DRUNTIME_MODULE_REGISTRY_FILE=${quoted_case}/registry.cmake"
        -DRUNTIME_MODULE_LIBRARY_COUNT=0
        -DSKIP_DSO_CHECK=TRUE
        -P "${CHECKER}"
    RESULT_VARIABLE quoted_checker_result
    OUTPUT_VARIABLE quoted_checker_output
    ERROR_VARIABLE quoted_checker_error)
if(NOT quoted_checker_result EQUAL 0)
    message(FATAL_ERROR
        "Include boundary checker rejected a valid quoted-path command:\n"
        "${quoted_checker_output}${quoted_checker_error}")
endif()

file(WRITE "${quoted_module_root}/module.cpp"
    "#include <Fixture/include/source/Private.hpp>\nextern \"C\" int fixture_value() { return 1; }\n")
execute_process(
    COMMAND "${CMAKE_COMMAND_PATH}"
        "-DSOURCE_ROOT=${quoted_source_root}"
        "-DCOMPILE_COMMANDS=${quoted_case}/compile_commands.json"
        "-DMODULE_SDK_BUILD_ROOT=${quoted_sdk_root}"
        "-DRUNTIME_MODULE_REGISTRY_FILE=${quoted_case}/registry.cmake"
        -DRUNTIME_MODULE_LIBRARY_COUNT=0
        -DSKIP_DSO_CHECK=TRUE
        -P "${CHECKER}"
    RESULT_VARIABLE private_segment_result
    OUTPUT_VARIABLE private_segment_output
    ERROR_VARIABLE private_segment_error)
if(private_segment_result EQUAL 0 OR NOT
   "${private_segment_output}${private_segment_error}" MATCHES
   "Runtime module includes a private kernel path")
    message(FATAL_ERROR
        "Include boundary checker did not reject a real source/ path segment:\n"
        "${private_segment_output}${private_segment_error}")
endif()
file(WRITE "${quoted_module_root}/module.cpp"
    "# include <Fixture/include/Interface/tye/fixture/Api.hpp>\n# include <ResourceManager/include/Support/tye/resource/ResourceCatalogAuthor.hpp>\n#\tinclude \"core/Owned.hpp\"\nextern \"C\" int fixture_value() { return fixture::Value(); }\n")

if(UNIX)
    # A real DSO is unnecessary for this boundary check: the fake otool emits
    # deterministic dependency records while the checker still validates that
    # the assigned image exists and has the registered basename.
    set(fake_otool "${quoted_case}/fake otool.sh")
    set(quoted_library "${quoted_case}/fixture${fixture_shared_suffix}")
    file(WRITE "${quoted_library}" "fixture\n")
    file(WRITE "${fake_otool}"
        "#!/bin/sh\nprintf '%s:\\n\\t/opt/approved/libapproved.dylib (compatibility version 1.0.0, current version 1.0.0)\\n' \"$2\"\n")
    file(CHMOD "${fake_otool}"
        FILE_PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE)
    execute_process(
        COMMAND "${CMAKE_COMMAND_PATH}"
            "-DSOURCE_ROOT=${quoted_source_root}"
            "-DCOMPILE_COMMANDS=${quoted_case}/compile_commands.json"
            "-DMODULE_SDK_BUILD_ROOT=${quoted_sdk_root}"
            "-DRUNTIME_MODULE_REGISTRY_FILE=${quoted_case}/registry.cmake"
            -DRUNTIME_MODULE_LIBRARY_COUNT=1
            "-DRUNTIME_MODULE_LIBRARY_1=${quoted_library}"
            "-DOTOOL=${fake_otool}"
            -P "${CHECKER}"
        RESULT_VARIABLE approved_dependency_result
        OUTPUT_VARIABLE approved_dependency_output
        ERROR_VARIABLE approved_dependency_error)
    if(NOT approved_dependency_result EQUAL 0)
        message(FATAL_ERROR
            "Include boundary checker rejected an explicitly approved platform dependency:\n"
            "${approved_dependency_output}${approved_dependency_error}")
    endif()

    file(WRITE "${fake_otool}"
        "#!/bin/sh\nprintf '%s:\\n\\t@rpath/libclang_rt.asan_osx_dynamic.dylib (compatibility version 1.0.0, current version 1.0.0)\\n' \"$2\"\n")
    file(CHMOD "${fake_otool}"
        FILE_PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE)
    execute_process(
        COMMAND "${CMAKE_COMMAND_PATH}"
            "-DSOURCE_ROOT=${quoted_source_root}"
            "-DCOMPILE_COMMANDS=${quoted_case}/compile_commands.json"
            "-DMODULE_SDK_BUILD_ROOT=${quoted_sdk_root}"
            "-DRUNTIME_MODULE_REGISTRY_FILE=${quoted_case}/registry.cmake"
            -DRUNTIME_MODULE_LIBRARY_COUNT=1
            "-DRUNTIME_MODULE_LIBRARY_1=${quoted_library}"
            "-DOTOOL=${fake_otool}"
            -P "${CHECKER}"
        RESULT_VARIABLE sanitizer_dependency_result
        OUTPUT_VARIABLE sanitizer_dependency_output
        ERROR_VARIABLE sanitizer_dependency_error)
    if(NOT sanitizer_dependency_result EQUAL 0)
        message(FATAL_ERROR
            "Include boundary checker rejected the AppleClang sanitizer runtime:\n"
            "${sanitizer_dependency_output}${sanitizer_dependency_error}")
    endif()

    file(WRITE "${fake_otool}"
        "#!/bin/sh\nprintf '%s:\\n\\t/opt/unapproved/libunapproved.dylib (compatibility version 1.0.0, current version 1.0.0)\\n' \"$2\"\n")
    file(CHMOD "${fake_otool}"
        FILE_PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE)
    execute_process(
        COMMAND "${CMAKE_COMMAND_PATH}"
            "-DSOURCE_ROOT=${quoted_source_root}"
            "-DCOMPILE_COMMANDS=${quoted_case}/compile_commands.json"
            "-DMODULE_SDK_BUILD_ROOT=${quoted_sdk_root}"
            "-DRUNTIME_MODULE_REGISTRY_FILE=${quoted_case}/registry.cmake"
            -DRUNTIME_MODULE_LIBRARY_COUNT=1
            "-DRUNTIME_MODULE_LIBRARY_1=${quoted_library}"
            "-DOTOOL=${fake_otool}"
            -P "${CHECKER}"
        RESULT_VARIABLE unapproved_dependency_result)
    if(unapproved_dependency_result EQUAL 0)
        message(FATAL_ERROR
            "Include boundary checker accepted an undeclared external platform dependency.")
    endif()
endif()

# A configured module can replace an implementation file with a reviewed
# external translation unit. Inactive local files still receive text scanning,
# while compile-command checks follow the target's active source list.
set(active_case "${TEST_ROOT}/active-source")
set(active_source_root "${active_case}/engine/source")
set(active_module_root "${active_source_root}/modules/ordinary/Fixture")
set(active_external_source "${active_case}/ExternalCatalog.cpp")
set(active_sdk_root "${active_case}/sdk")
set(active_build_root "${active_case}/build-public")
file(MAKE_DIRECTORY
    "${active_module_root}/include/Interface/tye/fixture"
    "${active_sdk_root}/tye"
    "${active_build_root}/tye")
file(WRITE "${active_module_root}/include/Interface/tye/fixture/Api.hpp"
    "#pragma once\n")
file(WRITE "${active_module_root}/module.cpp" "int fixture_entry() { return 1; }\n")
file(WRITE "${active_module_root}/InactiveCatalog.cpp" "int inactive_catalog() { return 1; }\n")
file(WRITE "${active_external_source}"
    "#if 0\n#include \"../unavailable/forbidden.hpp\"\n#endif\nint active_catalog() { return 1; }\n")
file(WRITE "${active_case}/registry.cmake"
    "set(TYE_RUNTIME_MODULE_REGISTRY_COUNT 1)\n"
    "set(TYE_RUNTIME_MODULE_1_TARGET [==[fixture]==])\n"
    "set(TYE_RUNTIME_MODULE_1_ROOT [==[${active_module_root}]==])\n"
    "set(TYE_RUNTIME_MODULE_1_PUBLIC_ROOT [==[${active_module_root}/include]==])\n"
    "set(TYE_RUNTIME_MODULE_1_BUILD_PUBLIC_ROOT [==[${active_build_root}]==])\n"
    "set(TYE_RUNTIME_MODULE_1_KIND [==[ordinary]==])\n"
    "set(TYE_RUNTIME_MODULE_1_BINARY [==[fixture${fixture_shared_suffix}]==])\n"
    "set(TYE_RUNTIME_MODULE_1_ACTIVE_SOURCE_FILES [==[${active_module_root}/module.cpp;${active_external_source}]==])\n"
    "set(TYE_RUNTIME_MODULE_1_ALLOWED_INCLUDE_ROOTS [==[${active_sdk_root}]==])\n")
file(WRITE "${active_case}/compile_commands.json"
    "[{\"command\":\"clang++ -I${active_case}/unapproved -o CMakeFiles/other.dir/module.cpp.o\",\"file\":\"${active_module_root}/module.cpp\"},"
    "{\"command\":\"clang++ -I${active_sdk_root} -I${active_build_root} -o CMakeFiles/fixture.dir/module.cpp.o\",\"file\":\"${active_module_root}/module.cpp\"},"
    "{\"command\":\"clang++ -I${active_sdk_root} -I${active_build_root} -o CMakeFiles/fixture.dir/ExternalCatalog.cpp.o\",\"file\":\"${active_external_source}\"}]\n")
set(active_checker_args
    "-DSOURCE_ROOT=${active_source_root}"
    "-DCOMPILE_COMMANDS=${active_case}/compile_commands.json"
    "-DMODULE_SDK_BUILD_ROOT=${active_sdk_root}"
    "-DRUNTIME_MODULE_REGISTRY_FILE=${active_case}/registry.cmake"
    -DRUNTIME_MODULE_LIBRARY_COUNT=0
    -DSKIP_DSO_CHECK=TRUE
    -P "${CHECKER}")
execute_process(COMMAND "${CMAKE_COMMAND_PATH}" ${active_checker_args}
    RESULT_VARIABLE active_result OUTPUT_VARIABLE active_output
    ERROR_VARIABLE active_error)
if(NOT active_result EQUAL 0)
    message(FATAL_ERROR
        "Include boundary checker rejected an inactive alternate source: ${active_error}")
endif()
file(WRITE "${active_external_source}"
    "#include <coreOnly/tye/forbidden.hpp>\n")
execute_process(COMMAND "${CMAKE_COMMAND_PATH}" ${active_checker_args}
    RESULT_VARIABLE external_result OUTPUT_VARIABLE external_output
    ERROR_VARIABLE external_error)
if(external_result EQUAL 0 OR
   NOT external_error MATCHES "Runtime module includes a private kernel")
    message(FATAL_ERROR
        "Include boundary checker did not scan the active external source: ${external_error}")
endif()
file(WRITE "${active_external_source}" "int active_catalog() { return 1; }\n")
file(WRITE "${active_module_root}/InactiveCatalog.cpp"
    "#include <coreOnly/tye/forbidden.hpp>\n")
execute_process(COMMAND "${CMAKE_COMMAND_PATH}" ${active_checker_args}
    RESULT_VARIABLE inactive_result OUTPUT_VARIABLE inactive_output
    ERROR_VARIABLE inactive_error)
if(inactive_result EQUAL 0 OR
   NOT inactive_error MATCHES "Runtime module includes a private kernel")
    message(FATAL_ERROR
        "Include boundary checker did not scan the inactive local source: ${inactive_error}")
endif()

message(STATUS "All supported source/header suffixes are covered by include boundary rejection fixtures.")
