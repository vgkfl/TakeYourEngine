if(NOT DEFINED DIAGNOSTIC_EXECUTABLE OR
   NOT EXISTS "${DIAGNOSTIC_EXECUTABLE}")
    message(FATAL_ERROR
        "DIAGNOSTIC_EXECUTABLE must name the built oneTBB reproducer.")
endif()
if(NOT DEFINED OUTPUT_LOG OR OUTPUT_LOG STREQUAL "")
    message(FATAL_ERROR "OUTPUT_LOG must name the diagnostic log file.")
endif()

get_filename_component(output_directory "${OUTPUT_LOG}" DIRECTORY)
file(MAKE_DIRECTORY "${output_directory}")
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env --unset=ASAN_OPTIONS
        "${DIAGNOSTIC_EXECUTABLE}"
    RESULT_VARIABLE diagnostic_result
    OUTPUT_VARIABLE diagnostic_output
    ERROR_VARIABLE diagnostic_error)
set(diagnostic_log
    "${diagnostic_output}${diagnostic_error}")
file(WRITE "${OUTPUT_LOG}" "${diagnostic_log}")

if(NOT diagnostic_log MATCHES
       "ERROR: AddressSanitizer: container-overflow")
    message(FATAL_ERROR
        "The isolated oneTBB run did not reproduce the expected ASan container-overflow; see ${OUTPUT_LOG} (exit ${diagnostic_result}).")
endif()
if(NOT diagnostic_log MATCHES "libtbbmalloc_debug")
    message(FATAL_ERROR
        "The ASan report did not originate in libtbbmalloc_debug; see ${OUTPUT_LOG}.")
endif()

message(STATUS
    "Confirmed isolated oneTBB allocator report in ${OUTPUT_LOG}")
