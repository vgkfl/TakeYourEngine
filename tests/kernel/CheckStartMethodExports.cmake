if(NOT DEFINED NM OR NOT DEFINED LIBRARY)
    message(FATAL_ERROR "NM and LIBRARY are required")
endif()

execute_process(
    COMMAND "${NM}" -gU "${LIBRARY}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE symbols
    ERROR_VARIABLE diagnostic)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "nm failed: ${diagnostic}")
endif()

string(REGEX MATCHALL
    "[0-9A-Fa-f]+ [A-Za-z] [^\n]+"
    exported_symbols
    "${symbols}")
list(LENGTH exported_symbols symbol_count)
if(NOT symbol_count EQUAL 1 OR
   NOT symbols MATCHES "TYE_GetStartMethodInterface_v4[\r\n]*$")
    message(FATAL_ERROR
        "StartMethod exported unexpected symbols: ${exported_symbols}")
endif()
