if(NOT DEFINED TYE_HOST OR NOT EXISTS "${TYE_HOST}" OR
   NOT DEFINED TYE_REPLACEMENT OR NOT EXISTS "${TYE_REPLACEMENT}")
    message(FATAL_ERROR
        "TYE_HOST and TYE_REPLACEMENT must name built files.")
endif()

set(isolated_directory
    "${CMAKE_CURRENT_BINARY_DIR}/missing_default_start_method")
file(REMOVE_RECURSE "${isolated_directory}")
file(MAKE_DIRECTORY "${isolated_directory}")
file(COPY "${TYE_HOST}" DESTINATION "${isolated_directory}")

get_filename_component(host_name "${TYE_HOST}" NAME)
execute_process(
    COMMAND "${isolated_directory}/${host_name}" --epochs 1
    RESULT_VARIABLE result
    OUTPUT_VARIABLE output
    ERROR_VARIABLE error)

if(result EQUAL 0)
    message(FATAL_ERROR
        "Host started without its required default start-method library.")
endif()

set(diagnostic "${output}${error}")
if(NOT diagnostic MATCHES "bootstrap.start_method_path_invalid")
    message(FATAL_ERROR
        "Missing default library failed without the expected diagnostic: ${diagnostic}")
endif()

execute_process(
    COMMAND "${isolated_directory}/${host_name}"
        --start-method "${TYE_REPLACEMENT}"
        --replacement-payload value
    RESULT_VARIABLE replacement_result
    OUTPUT_VARIABLE replacement_output
    ERROR_VARIABLE replacement_error)
if(NOT replacement_result EQUAL 0 OR
   NOT replacement_output MATCHES "method=tye.start.verification")
    message(FATAL_ERROR
        "Explicit replacement incorrectly required the default library: "
        "${replacement_output}${replacement_error}")
endif()
