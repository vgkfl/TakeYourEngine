foreach(required
        RUNTIME_CONTROL_SOURCE
        PROJECT_MANAGER_SOURCE
        RESOURCE_MANAGER_SOURCE)
    if(NOT DEFINED ${required})
        message(FATAL_ERROR "${required} is required")
    endif()
endforeach()

set(TYE_BOUNDARY_SOURCE_EXTENSIONS
    c cc cpp cxx m mm h hh hpp hxx inl ipp tpp)
function(glob_boundary_sources root output)
    set(sources)
    foreach(extension IN LISTS TYE_BOUNDARY_SOURCE_EXTENSIONS)
        file(GLOB_RECURSE extension_sources LIST_DIRECTORIES FALSE
            "${root}/*.${extension}")
        list(APPEND sources ${extension_sources})
    endforeach()
    list(REMOVE_DUPLICATES sources)
    set(${output} "${sources}" PARENT_SCOPE)
endfunction()

glob_boundary_sources("${RUNTIME_CONTROL_SOURCE}" runtime_control_sources)
foreach(source IN LISTS runtime_control_sources)
    file(READ "${source}" contents)
    if(contents MATCHES
       "ProjectManagerApi|ProjectSession|ProjectOpenRequest|RuntimeProjectManagerConfiguration")
        message(FATAL_ERROR
            "RuntimeControl contains a ProjectManager dependency: ${source}")
    endif()
endforeach()

glob_boundary_sources("${PROJECT_MANAGER_SOURCE}" project_manager_sources)
foreach(source IN LISTS project_manager_sources)
    file(READ "${source}" contents)
    if(contents MATCHES
       "#include[ \t]*[<\"](ModuleManager|ResourceManager|RuntimeControl|Scheduler|WorldManager)/control/")
        message(FATAL_ERROR
            "ProjectManager contains a Core control dependency: ${source}")
    endif()
endforeach()

glob_boundary_sources("${RESOURCE_MANAGER_SOURCE}" resource_manager_sources)
foreach(source IN LISTS resource_manager_sources)
    file(READ "${source}" contents)
    if(contents MATCHES
       "ProjectManager|ProjectSession|ProjectOpenRequest|RuntimeProjectManagerConfiguration")
        message(FATAL_ERROR
            "ResourceManager contains a project configuration dependency: ${source}")
    endif()
endforeach()
