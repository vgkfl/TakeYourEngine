if(NOT DEFINED SOURCE_ROOT OR NOT DEFINED OUTPUT_FILE)
    message(FATAL_ERROR
        "SOURCE_ROOT and OUTPUT_FILE are required for benchmark metadata.")
endif()

set(git_commit "unknown")
set(source_dirty 0)
if(DEFINED GIT_EXECUTABLE AND EXISTS "${GIT_EXECUTABLE}")
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" rev-parse --verify HEAD
        WORKING_DIRECTORY "${SOURCE_ROOT}"
        RESULT_VARIABLE git_result
        OUTPUT_VARIABLE git_output
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET)
    if(git_result EQUAL 0 AND NOT git_output STREQUAL "")
        set(git_commit "${git_output}")
    endif()
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" status --porcelain --untracked-files=normal
        WORKING_DIRECTORY "${SOURCE_ROOT}"
        RESULT_VARIABLE status_result
        OUTPUT_VARIABLE status_output
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET)
    if(status_result EQUAL 0 AND NOT status_output STREQUAL "")
        set(source_dirty 1)
    endif()
endif()

get_filename_component(output_directory "${OUTPUT_FILE}" DIRECTORY)
file(MAKE_DIRECTORY "${output_directory}")
set(temporary_file "${OUTPUT_FILE}.tmp")
file(WRITE "${temporary_file}"
    "#ifndef TYE_SYSTEM_HOST_BENCHMARK_BUILD_METADATA_HPP\n"
    "#define TYE_SYSTEM_HOST_BENCHMARK_BUILD_METADATA_HPP\n\n"
    "#define TYE_BENCHMARK_GIT_COMMIT \"${git_commit}\"\n"
    "#define TYE_BENCHMARK_SOURCE_DIRTY ${source_dirty}\n\n"
    "#endif  // TYE_SYSTEM_HOST_BENCHMARK_BUILD_METADATA_HPP\n")
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "${temporary_file}" "${OUTPUT_FILE}"
    RESULT_VARIABLE copy_result)
file(REMOVE "${temporary_file}")
if(NOT copy_result EQUAL 0)
    message(FATAL_ERROR "Could not update benchmark build metadata.")
endif()
