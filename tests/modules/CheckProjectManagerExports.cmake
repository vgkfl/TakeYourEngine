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

string(REGEX MATCHALL "TYE_[A-Za-z0-9_]+" tye_symbols "${symbols}")
list(REMOVE_DUPLICATES tye_symbols)
list(LENGTH tye_symbols symbol_count)
if(NOT symbol_count EQUAL 1 OR NOT symbols MATCHES "TYE_LoadModuleBootstrap_v1")
    message(FATAL_ERROR
        "ProjectManager exported unexpected TYE symbols: ${tye_symbols}")
endif()
