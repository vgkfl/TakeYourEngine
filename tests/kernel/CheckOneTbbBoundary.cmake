if(NOT DEFINED COMPILE_COMMANDS OR NOT DEFINED SOURCE_ROOT)
    message(FATAL_ERROR "COMPILE_COMMANDS and SOURCE_ROOT are required")
endif()

file(READ "${COMPILE_COMMANDS}" commands)
string(JSON command_count LENGTH "${commands}")
if(command_count GREATER 0)
    math(EXPR command_last "${command_count} - 1")
    foreach(index RANGE 0 ${command_last})
        string(JSON source GET "${commands}" ${index} file)
        if(NOT source MATCHES
           "^${SOURCE_ROOT}/engine/source/(Scheduler|Executor)/.*\\.(c|cc|cpp|cxx|m|mm)$")
            continue()
        endif()
        string(JSON command GET "${commands}" ${index} command)
        if(command MATCHES "onetbb-src/.*/include" AND
           NOT source MATCHES
               "(OneTbbExecutionBackend|AsyncTaskGroupRuntime)\\.cpp$")
            message(FATAL_ERROR
                "A Core translation unit outside the registered Executor oneTBB backend received oneTBB headers: ${source}: ${command}")
        endif()
    endforeach()
endif()

file(GLOB_RECURSE scheduler_sources
    "${SOURCE_ROOT}/engine/source/Scheduler/*"
    "${SOURCE_ROOT}/engine/source/Executor/*")
foreach(source IN LISTS scheduler_sources)
    if(source MATCHES
       "(OneTbbExecutionBackend|AsyncTaskGroupRuntime)\\.cpp$")
        continue()
    endif()
    file(READ "${source}" contents)
    if(contents MATCHES "#[ \t]*include[ \t]*[<\"]((oneapi/)?tbb)")
        message(FATAL_ERROR
            "oneTBB may be included only by the registered Executor backend sources: ${source}")
    endif()
endforeach()
