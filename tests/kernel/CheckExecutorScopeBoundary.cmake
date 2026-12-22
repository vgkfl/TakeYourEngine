if(NOT DEFINED EXECUTOR_SOURCE)
    message(FATAL_ERROR "EXECUTOR_SOURCE is required")
endif()

set(TYE_BOUNDARY_SOURCE_EXTENSIONS
    c cc cpp cxx m mm h hh hpp hxx inl ipp tpp)
set(executor_sources)
foreach(extension IN LISTS TYE_BOUNDARY_SOURCE_EXTENSIONS)
    file(GLOB_RECURSE extension_sources LIST_DIRECTORIES FALSE
        "${EXECUTOR_SOURCE}/*.${extension}")
    list(APPEND executor_sources ${extension_sources})
endforeach()
list(REMOVE_DUPLICATES executor_sources)

foreach(source IN LISTS executor_sources)
    # Shared identity contracts retain their neutral owner after co-location.
    # They are separately constrained by CheckKernelSubsystemBoundaries.
    file(REAL_PATH "${source}" canonical_source)
    if(canonical_source MATCHES "/include/coreOnly/tye/execution/[^/]+[.]hpp$")
        continue()
    endif()
    file(READ "${source}" contents)
    if(contents MATCHES
       "WorldManager|WorldContext|WorldHandle|tye/world/")
        message(FATAL_ERROR
            "Executor contains a World-specific dependency: ${source}")
    endif()
endforeach()
