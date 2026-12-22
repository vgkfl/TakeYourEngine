foreach(required CMAKE_COMMAND_PATH BUILD_DIR PREFIX_A PREFIX_B BUILD_CONFIG)
    if(NOT DEFINED ${required} OR "${${required}}" STREQUAL "")
        message(FATAL_ERROR "${required} is required")
    endif()
endforeach()

file(REMOVE_RECURSE "${PREFIX_A}" "${PREFIX_B}")
execute_process(
    COMMAND "${CMAKE_COMMAND_PATH}" --install "${BUILD_DIR}"
        --prefix "${PREFIX_A}" --component ModuleSdk --config "${BUILD_CONFIG}"
    RESULT_VARIABLE install_result
    OUTPUT_VARIABLE install_output
    ERROR_VARIABLE install_error)
if(NOT install_result EQUAL 0)
    message(FATAL_ERROR
        "Stage-nine ModuleSdk install failed: ${install_output}${install_error}")
endif()
file(RENAME "${PREFIX_A}" "${PREFIX_B}")

file(GLOB_RECURSE package_files "${PREFIX_B}/lib/cmake/*.cmake")
foreach(package_file IN LISTS package_files)
    file(READ "${package_file}" package_text)
    string(FIND "${package_text}" "${PREFIX_A}" stale_prefix)
    if(NOT stale_prefix EQUAL -1)
        message(FATAL_ERROR
            "Relocated stage-nine SDK retains prefix A: ${package_file}")
    endif()
endforeach()
