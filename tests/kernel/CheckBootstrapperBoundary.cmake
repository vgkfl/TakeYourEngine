if(NOT DEFINED BOOTSTRAPPER_SOURCE)
    message(FATAL_ERROR "BOOTSTRAPPER_SOURCE is required")
endif()

set(TYE_BOUNDARY_SOURCE_EXTENSIONS
    c cc cpp cxx m mm h hh hpp hxx inl ipp tpp)
set(bootstrapper_sources)
foreach(scope IN ITEMS control service)
    foreach(extension IN LISTS TYE_BOUNDARY_SOURCE_EXTENSIONS)
        file(GLOB_RECURSE extension_sources LIST_DIRECTORIES FALSE
            "${BOOTSTRAPPER_SOURCE}/${scope}/*.${extension}")
        list(APPEND bootstrapper_sources ${extension_sources})
    endforeach()
endforeach()
list(REMOVE_DUPLICATES bootstrapper_sources)

foreach(source IN LISTS bootstrapper_sources)
    file(READ "${source}" contents)
    # The location C contract is a public ModuleSdk interface, not a Core implementation dependency.
    string(REPLACE
        "#include <ModuleManager/include/Interface/tye/module/ExecutionLocationCApi.h>"
        "" contents "${contents}")
    if(contents MATCHES
       "(Executor|ModuleManager|ResourceManager|Scheduler|WorldManager)/")
        message(FATAL_ERROR
            "Bootstrapper implementation contains a Core dependency: ${source}")
    endif()
endforeach()
