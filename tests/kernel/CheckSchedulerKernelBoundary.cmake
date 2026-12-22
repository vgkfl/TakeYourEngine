if(NOT DEFINED SCHEDULER_SOURCE)
    message(FATAL_ERROR "SCHEDULER_SOURCE is required")
endif()

set(TYE_BOUNDARY_SOURCE_EXTENSIONS
    c cc cpp cxx m mm h hh hpp hxx inl ipp tpp)
set(scheduler_control_sources)
foreach(scope IN ITEMS control service internal)
    foreach(extension IN LISTS TYE_BOUNDARY_SOURCE_EXTENSIONS)
        file(GLOB_RECURSE extension_sources LIST_DIRECTORIES FALSE
            "${SCHEDULER_SOURCE}/${scope}/*.${extension}")
        list(APPEND scheduler_control_sources ${extension_sources})
    endforeach()
endforeach()
list(REMOVE_DUPLICATES scheduler_control_sources)

foreach(source IN LISTS scheduler_control_sources)
    file(READ "${source}" contents)
    if(contents MATCHES
       "#[ \t]*include[ \t]*[<\"](ModuleManager|WorldManager)/control/")
        message(FATAL_ERROR
            "Scheduler runtime depends on a concrete kernel manager: ${source}")
    endif()
endforeach()
