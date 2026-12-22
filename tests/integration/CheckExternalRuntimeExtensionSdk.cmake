if(NOT EXISTS "${COMPILE_COMMANDS}")
    message(FATAL_ERROR "Standalone extension compile_commands.json is missing.")
endif()

file(READ "${COMPILE_COMMANDS}" commands)
string(FIND "${commands}" "-I${SOURCE_ROOT}/engine/source" source_include)
string(FIND "${commands}" "-I${SOURCE_ROOT} " root_include)
if(NOT source_include EQUAL -1 OR NOT root_include EQUAL -1)
    message(FATAL_ERROR
        "The standalone extension inherited the repository or Core source include root.")
endif()
string(FIND "${commands}" "-I${SDK_ROOT}" sdk_include)
string(FIND "${commands}" "-isystem ${SDK_ROOT}" sdk_system_include)
if(sdk_include EQUAL -1 AND sdk_system_include EQUAL -1)
    message(FATAL_ERROR "The standalone extension did not compile against ModuleSdk.")
endif()

foreach(library IN LISTS LIBRARIES)
    if(NOT EXISTS "${library}")
        message(FATAL_ERROR "Standalone extension library is missing: ${library}")
    endif()
    execute_process(
        COMMAND "${NM}" -gU "${library}"
        RESULT_VARIABLE export_result
        OUTPUT_VARIABLE exports
        ERROR_VARIABLE export_error)
    if(NOT export_result EQUAL 0)
        message(FATAL_ERROR "Could not inspect extension exports: ${export_error}")
    endif()
    string(REGEX MATCHALL "[^\n]* [A-Za-z] (_?[^\n ]+)" export_lines "${exports}")
    foreach(line IN LISTS export_lines)
        if(NOT line MATCHES "_TYE_LoadModuleBootstrap_v1$")
            message(FATAL_ERROR "Unexpected external module export: ${line}")
        endif()
    endforeach()
    if(NOT exports MATCHES "_TYE_LoadModuleBootstrap_v1")
        message(FATAL_ERROR "External module does not export TYE_LoadModuleBootstrap_v1.")
    endif()

    execute_process(
        COMMAND "${NM}" -u -C "${library}"
        RESULT_VARIABLE undefined_result
        OUTPUT_VARIABLE undefined_symbols
        ERROR_VARIABLE undefined_error)
    if(NOT undefined_result EQUAL 0)
        message(FATAL_ERROR "Could not inspect undefined symbols: ${undefined_error}")
    endif()
    foreach(forbidden RuntimeControl ResourceManager ModuleManager WorldManager "tbb::")
        string(FIND "${undefined_symbols}" "${forbidden}" position)
        if(NOT position EQUAL -1)
            message(FATAL_ERROR
                "External module references forbidden private symbol '${forbidden}'.")
        endif()
    endforeach()

    execute_process(
        COMMAND "${OTool}" -L "${library}"
        RESULT_VARIABLE dependency_result
        OUTPUT_VARIABLE dependencies
        ERROR_VARIABLE dependency_error)
    if(NOT dependency_result EQUAL 0)
        message(FATAL_ERROR "Could not inspect dynamic dependencies: ${dependency_error}")
    endif()
    foreach(forbidden tye_core RuntimeControl TBB tbb)
        string(FIND "${dependencies}" "${forbidden}" position)
        if(NOT position EQUAL -1)
            message(FATAL_ERROR
                "External module has forbidden dynamic dependency '${forbidden}'.")
        endif()
    endforeach()
endforeach()

message(STATUS "Standalone ModuleSdk extension boundary is valid.")
