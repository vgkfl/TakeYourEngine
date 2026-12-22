cmake_minimum_required(VERSION 3.20)

project(TyeExternalRuntimeExtension LANGUAGES CXX)

find_package(TyeModuleSdk 13.0.0 EXACT CONFIG REQUIRED)
find_package(TyeProjectManagerContract 5.0.0 EXACT CONFIG REQUIRED)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT DEFINED TYE_EXTERNAL_OUTPUT_DIRECTORY)
    set(TYE_EXTERNAL_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
endif()

function(add_external_runtime_extension target value capability_version)
    add_library(${target} SHARED RuntimeExtensionModule.cpp)
    target_compile_definitions(${target} PRIVATE
        TYE_EXTERNAL_EXTENSION_VALUE=${value}
        TYE_EXTERNAL_EXTENSION_CAPABILITY_VERSION=${capability_version})
    target_link_libraries(${target} PRIVATE TYE::ModuleSdk)
    set_target_properties(${target} PROPERTIES
        PREFIX ""
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN YES
        LIBRARY_OUTPUT_DIRECTORY "${TYE_EXTERNAL_OUTPUT_DIRECTORY}"
        RUNTIME_OUTPUT_DIRECTORY "${TYE_EXTERNAL_OUTPUT_DIRECTORY}")
    foreach(config Debug Release RelWithDebInfo MinSizeRel)
        string(TOUPPER "${config}" config_upper)
        set_target_properties(${target} PROPERTIES
            LIBRARY_OUTPUT_DIRECTORY_${config_upper}
                "${TYE_EXTERNAL_OUTPUT_DIRECTORY}"
            RUNTIME_OUTPUT_DIRECTORY_${config_upper}
                "${TYE_EXTERNAL_OUTPUT_DIRECTORY}")
    endforeach()
    if(APPLE)
        target_link_options(${target} PRIVATE
            "-Wl,-exported_symbol,_TYE_LoadModuleBootstrap_v1")
    endif()
    add_executable(${target}_manifest ../../fixtures/ModuleManifestAuthorMain.cpp)
    target_link_libraries(${target}_manifest PRIVATE TYE::ModuleSdk)
    target_compile_definitions(${target}_manifest PRIVATE
        "$<TARGET_PROPERTY:${target},COMPILE_DEFINITIONS>"
        TYE_MANIFEST_MODULE_SOURCE="${CMAKE_CURRENT_SOURCE_DIR}/RuntimeExtensionModule.cpp")
    add_dependencies(${target} ${target}_manifest)
    set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS "$<TARGET_FILE:${target}_manifest>")
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND $<TARGET_FILE:${target}_manifest> $<TARGET_FILE:${target}>
            "$<TARGET_FILE:${target}>.manifest.json" VERBATIM)
endfunction()

add_executable(tye_project_manager_api_consumer
    ProjectManagerApiConsumer.cpp)
target_link_libraries(tye_project_manager_api_consumer PRIVATE
    TYE::ProjectManagerContract)

add_executable(tye_resource_contract_consumer
    ResourceContractConsumer.cpp)
target_link_libraries(tye_resource_contract_consumer PRIVATE
    TYE::ResourceContracts)

add_external_runtime_extension(tye_external_runtime_extension_v1 1 1)
add_external_runtime_extension(tye_external_runtime_extension_v2 2 1)
add_external_runtime_extension(tye_external_runtime_extension_bad 9 2)
target_compile_definitions(tye_external_runtime_extension_bad PRIVATE
    TYE_EXTERNAL_EXTENSION_CAPABILITY_HASH=0xdeadbeefULL)
add_external_runtime_extension(tye_external_runtime_launcher_v1 1 1)
target_compile_definitions(tye_external_runtime_launcher_v1 PRIVATE
    TYE_EXTERNAL_EXTENSION_LAUNCHER=1
    TYE_EXTERNAL_EXTENSION_MODULE_ID="test.external.runtime.launcher")
add_external_runtime_extension(tye_external_runtime_launcher_v2 2 1)
target_compile_definitions(tye_external_runtime_launcher_v2 PRIVATE
    TYE_EXTERNAL_EXTENSION_LAUNCHER=1
    TYE_EXTERNAL_EXTENSION_MODULE_ID="test.external.runtime.launcher")
