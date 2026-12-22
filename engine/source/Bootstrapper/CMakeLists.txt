add_library(tye_bootstrapper_internal_contract INTERFACE)
target_include_directories(tye_bootstrapper_internal_contract INTERFACE
    "${TYE_Bootstrapper_CORE_HEADER_ROOT}")
target_link_libraries(tye_bootstrapper_internal_contract INTERFACE
    tye_common_internal_contract
    TYE::ModuleSdk)

add_library(tye_default_startup_adapter STATIC
    default/service/ProjectSession.cpp
    default/service/RuntimeConfigurationLoader.cpp)
set_target_properties(tye_default_startup_adapter PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN YES)
target_include_directories(tye_default_startup_adapter PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_features(tye_default_startup_adapter PUBLIC cxx_std_20)
target_link_libraries(tye_default_startup_adapter
    PUBLIC
        tye_runtime_control
        TYE::ProjectManagerContract
    PRIVATE
        tye_bootstrapper_internal_contract
        tye_module_internal_contract
        tye_runtime_internal_contract)

add_library(tye_bootstrapper STATIC
    control/Bootstrapper.cpp
    service/DynamicLibrary.cpp
    service/HostLocationAssembly.cpp
    service/ProcessService.cpp
    service/RetainedHostRootRegistry.cpp
    service/StartMethodLibrary.cpp)
target_include_directories(tye_bootstrapper PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_features(tye_bootstrapper PUBLIC cxx_std_20)
target_link_libraries(tye_bootstrapper
    PUBLIC
        Threads::Threads
        ${CMAKE_DL_LIBS}
        TYE::ModuleSdk
    PRIVATE
        tye_bootstrapper_internal_contract
        tye_native_library
        tye_budget_support)
get_target_property(tye_bootstrapper_link_libraries
    tye_bootstrapper LINK_LIBRARIES)
if("tye_core" IN_LIST tye_bootstrapper_link_libraries)
    message(FATAL_ERROR "tye_bootstrapper must not link tye_core")
endif()
target_compile_definitions(tye_bootstrapper PRIVATE
    TYE_DEFAULT_START_METHOD_FILENAME="$<TARGET_FILE_NAME:tye_default_start_method>")

add_library(tye_default_start_method_objects OBJECT
    base/DefaultStartMethod.cpp)
set_target_properties(tye_default_start_method_objects PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN YES)
target_include_directories(tye_default_start_method_objects PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_features(tye_default_start_method_objects PRIVATE cxx_std_20)
target_compile_definitions(tye_default_start_method_objects PRIVATE
    TYE_PROJECT_CMAKE_PATH="${CMAKE_COMMAND}"
    TYE_START_METHOD_BUILD_ID="default-validation")
if(TYE_KERNEL_PACKAGE_ONLY)
    set_property(TARGET tye_default_start_method_objects PROPERTY COMPILE_DEFINITIONS
        TYE_PROJECT_CMAKE_PATH="${CMAKE_COMMAND}"
        TYE_START_METHOD_BUILD_ID="kernel-${TYE_KERNEL_PROFILE_SHA256}")
endif()
target_link_libraries(tye_default_start_method_objects PRIVATE
    tye_default_startup_adapter
    tye_bootstrapper
    tye_bootstrapper_internal_contract
    tye_executor_internal_contract
    tye_module_internal_contract
    tye_resource_internal_contract
    tye_runtime_internal_contract
    tye_scheduler_internal_contract
    tye_world_internal_contract)
add_library(tye_default_start_method SHARED
    $<TARGET_OBJECTS:tye_default_start_method_objects>)
get_target_property(_default_start_dependencies
    tye_default_start_method_objects LINK_LIBRARIES)
target_link_libraries(tye_default_start_method PRIVATE ${_default_start_dependencies})
set_target_properties(tye_default_start_method PROPERTIES
    PREFIX ""
    OUTPUT_NAME "tye_default_start_method"
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN YES
    LIBRARY_OUTPUT_DIRECTORY "${TYE_START_METHOD_OUTPUT_DIRECTORY}"
    RUNTIME_OUTPUT_DIRECTORY "${TYE_START_METHOD_OUTPUT_DIRECTORY}")
foreach(config Debug Release RelWithDebInfo MinSizeRel)
    string(TOUPPER "${config}" config_upper)
    set_target_properties(tye_default_start_method PROPERTIES
        LIBRARY_OUTPUT_DIRECTORY_${config_upper}
            "${TYE_START_METHOD_OUTPUT_DIRECTORY}"
        RUNTIME_OUTPUT_DIRECTORY_${config_upper}
            "${TYE_START_METHOD_OUTPUT_DIRECTORY}")
endforeach()
if(APPLE)
    target_link_options(tye_default_start_method PRIVATE
        "-Wl,-exported_symbol,_TYE_GetStartMethodInterface_v4")
endif()

add_executable(tye_host main.cpp)
target_link_libraries(tye_host PRIVATE
    tye_bootstrapper
    tye_bootstrapper_internal_contract)
add_dependencies(tye_host tye_default_start_method)
