get_filename_component(tye_root "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
include("${tye_root}/cmake/modules/RuntimeModuleLayout.cmake")

set(module_root "${tye_root}/modules/core/Ecs")
set(project_source
    "${tye_root}/tests/external/Stage2Ecs/ProjectCatalogFixture.cpp")
set(unrelated_source
    "${tye_root}/tests/external/Stage2Ecs/TestBridge.cpp")

tye_runtime_module_source_is_owned_or_allowed(
    "${project_source}" "${module_root}" "${project_source}" accepted)
if(NOT accepted)
    message(FATAL_ERROR "Registered project catalog source was rejected")
endif()
tye_runtime_module_source_is_owned_or_allowed(
    "${unrelated_source}" "${module_root}" "${project_source}" accepted)
if(accepted)
    message(FATAL_ERROR "Unrelated external source bypassed the exact-file boundary")
endif()
tye_runtime_module_source_is_owned_or_allowed(
    "${module_root}/module.cpp" "${module_root}" "${project_source}" accepted)
if(NOT accepted)
    message(FATAL_ERROR "Ordinary ECS-owned source was rejected")
endif()

foreach(control_source EcsControl.hpp EcsControl.cpp EcsWorld.hpp EcsWorld.cpp)
    if(NOT EXISTS "${module_root}/control/${control_source}")
        message(FATAL_ERROR "ECS Control source must live in control/: ${control_source}")
    endif()
    if(EXISTS "${module_root}/base/${control_source}")
        message(FATAL_ERROR "ECS Control source must not remain in base/: ${control_source}")
    endif()
endforeach()
file(READ "${module_root}/module.cpp" module_source)
if(module_source MATCHES "(class|struct)[ \t\r\n]+EcsControl([ \t\r\n]|final)" OR
   module_source MATCHES "(class|struct)[ \t\r\n]+StructuralCommitCommand")
    message(FATAL_ERROR "ECS Control implementation must not live in module.cpp")
endif()
tye_runtime_module_source_is_owned_or_allowed(
    "${module_root}/control/EcsControl.cpp" "${module_root}" "${project_source}" accepted)
if(NOT accepted)
    message(FATAL_ERROR "ECS-owned Control source was rejected")
endif()
