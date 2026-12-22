cmake_minimum_required(VERSION 3.20)

foreach(required LAYOUT_MODULE TEST_ROOT)
    if(NOT DEFINED ${required} OR "${${required}}" STREQUAL "")
        message(FATAL_ERROR "${required} is required")
    endif()
endforeach()

include("${LAYOUT_MODULE}")
file(REMOVE_RECURSE "${TEST_ROOT}")
file(MAKE_DIRECTORY
    "${TEST_ROOT}/core/ValidCore"
    "${TEST_ROOT}/launcher/ValidLauncher"
    "${TEST_ROOT}/modules/ValidOrdinary"
    "${TEST_ROOT}/modules/MissingSource"
    "${TEST_ROOT}/modules/WrongKind"
    "${TEST_ROOT}/modules/InvalidKind")

function(write_module directory kind write_source)
    file(WRITE "${directory}/module.json"
        "{\"schemaVersion\":5,\"kind\":\"${kind}\",\"generationPolicy\":\"multi_generation\",\"binary\":\"module.dylib\"}\n")
    if(write_source)
        file(WRITE "${directory}/module.cpp" "// layout fixture\n")
    endif()
endfunction()

write_module("${TEST_ROOT}/core/ValidCore" core TRUE)
write_module("${TEST_ROOT}/launcher/ValidLauncher" launcher TRUE)
write_module("${TEST_ROOT}/modules/ValidOrdinary" ordinary TRUE)
write_module("${TEST_ROOT}/modules/MissingSource" ordinary FALSE)
write_module("${TEST_ROOT}/modules/WrongKind" launcher TRUE)
write_module("${TEST_ROOT}/modules/InvalidKind" invalid TRUE)

foreach(case
        "core/ValidCore|core|TRUE"
        "launcher/ValidLauncher|launcher|TRUE"
        "modules/ValidOrdinary|ordinary|TRUE"
        "modules/MissingSource|ordinary|FALSE"
        "modules/WrongKind|ordinary|FALSE"
        "modules/InvalidKind|ordinary|FALSE")
    string(REPLACE "|" ";" fields "${case}")
    list(GET fields 0 relative_directory)
    list(GET fields 1 expected_kind)
    list(GET fields 2 expected_result)
    tye_check_runtime_module_directory(
        "${TEST_ROOT}/${relative_directory}" "${expected_kind}"
        actual_result error_message)
    if(NOT actual_result STREQUAL expected_result)
        message(FATAL_ERROR
            "Unexpected layout result for ${relative_directory}: "
            "${actual_result}, ${error_message}")
    endif()
endforeach()

file(REMOVE_RECURSE "${TEST_ROOT}/modules/MissingSource")
file(REMOVE_RECURSE "${TEST_ROOT}/modules/WrongKind")
file(REMOVE_RECURSE "${TEST_ROOT}/modules/InvalidKind")
tye_validate_runtime_module_tree("${TEST_ROOT}/core" core)
tye_validate_runtime_module_tree("${TEST_ROOT}/launcher" launcher)
tye_validate_runtime_module_tree("${TEST_ROOT}/modules/ordinary" ordinary)

# Classified facades keep one logical spelling and cannot expose private data
# through an alias. These are real files, not runtime fault probes.
foreach(case IN ITEMS valid duplicate unclassified private-alias)
    set(root "${TEST_ROOT}/facade-${case}/include")
    file(MAKE_DIRECTORY "${root}/Interface/tye/fixture")
    file(WRITE "${root}/Interface/tye/fixture/Api.hpp" "// contract\n")
    if(case STREQUAL "duplicate")
        file(MAKE_DIRECTORY "${root}/Support/tye/fixture")
        file(WRITE "${root}/Support/tye/fixture/Api.hpp" "// duplicate\n")
    elseif(case STREQUAL "unclassified")
        file(WRITE "${root}/Outside.hpp" "// unclassified\n")
    elseif(case STREQUAL "private-alias")
        file(WRITE "${TEST_ROOT}/Private.hpp" "// private\n")
        file(CREATE_LINK "${TEST_ROOT}/Private.hpp" "${root}/Interface/tye/fixture/Alias.hpp" SYMBOLIC)
    else()
        file(MAKE_DIRECTORY "${root}/Data/tye/fixture" "${root}/Support/tye/fixture")
        file(WRITE "${root}/Data/tye/fixture/Value.hpp" "// serialized type\n")
        file(WRITE "${root}/Support/tye/fixture/Helper.hpp" "// author helper\n")
    endif()
    tye_validate_runtime_module_public_facade("${root}" valid error)
    if(case STREQUAL "valid" AND NOT valid)
        message(FATAL_ERROR "Classified facade rejected: ${error}")
    elseif(NOT case STREQUAL "valid" AND valid)
        message(FATAL_ERROR "Invalid classified facade accepted: ${case}")
    endif()
endforeach()
