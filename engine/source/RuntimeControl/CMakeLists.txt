add_library(tye_runtime_internal_contract INTERFACE)
target_include_directories(tye_runtime_internal_contract INTERFACE
    "${TYE_RuntimeControl_CORE_HEADER_ROOT}")
target_link_libraries(tye_runtime_internal_contract INTERFACE
    tye_common_internal_contract
    tye_module_internal_contract
    tye_resource_internal_contract
    tye_world_internal_contract
    tye_scheduler_internal_contract
    TYE::ModuleSdk)

add_library(tye_runtime_control STATIC
    control/RuntimeChangeCoordinator.cpp
    control/RuntimeControl.cpp
    control/RuntimeStartupComposer.cpp)
if(TYE_KERNEL_EXECUTION_DIAGNOSTICS)
    target_sources(tye_runtime_control PRIVATE
        control/RuntimeDiagnosticJson.cpp control/RuntimeDiagnosticSnapshot.cpp)
    set_property(GLOBAL APPEND PROPERTY TYE_KERNEL_EXCLUDED_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/control/RuntimeDiagnosticDisabled.cpp")
else()
    target_sources(tye_runtime_control PRIVATE control/RuntimeDiagnosticDisabled.cpp)
    set_property(GLOBAL APPEND PROPERTY TYE_KERNEL_EXCLUDED_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/control/RuntimeDiagnosticJson.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/control/RuntimeDiagnosticSnapshot.cpp")
endif()
set_target_properties(tye_runtime_control PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN YES)
target_compile_features(tye_runtime_control PUBLIC cxx_std_20)
target_link_libraries(tye_runtime_control
    PUBLIC tye_core
    PRIVATE tye_runtime_internal_contract)
