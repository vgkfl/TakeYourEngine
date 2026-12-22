cmake_minimum_required(VERSION 3.20)

project(TyeRealModuleAcceptance LANGUAGES C CXX OBJCXX)

find_package(TyeModuleSdk 13.0.0 EXACT CONFIG REQUIRED)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_OBJCXX_STANDARD 20)
set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)
set(CMAKE_OBJCXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT MSVC)
    add_compile_options(-Wall -Wextra -Wpedantic)
endif()

if(NOT DEFINED TYE_REAL_MODULE_OUTPUT_DIRECTORY)
    set(TYE_REAL_MODULE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
endif()

# Owner-specific header contracts, test-only and never installed into ModuleSdk.
include("${CMAKE_CURRENT_SOURCE_DIR}/../../../cmake/modules/ClassifiedHeaders.cmake")
foreach(relative IN ITEMS core_modules/Foundation modules/Ecs modules/Gameplay launcher_modules/AppKitLauncher resources)
    get_filename_component(owner "${relative}" NAME)
    tye_owned_public_root("${CMAKE_CURRENT_SOURCE_DIR}/${relative}/include" ${owner}_HEADERS)
endforeach()
add_library(real_foundation_contract INTERFACE)
target_include_directories(real_foundation_contract INTERFACE "${Foundation_HEADERS}")
add_library(real_ecs_contract INTERFACE)
target_include_directories(real_ecs_contract INTERFACE "${Ecs_HEADERS}")
add_library(real_gameplay_contract INTERFACE)
target_include_directories(real_gameplay_contract INTERFACE "${Gameplay_HEADERS}")
add_library(real_launcher_contract INTERFACE)
target_include_directories(real_launcher_contract INTERFACE "${AppKitLauncher_HEADERS}")
add_library(real_scene_encoding_contract INTERFACE)
target_include_directories(real_scene_encoding_contract INTERFACE "${resources_HEADERS}")
target_link_libraries(real_scene_encoding_contract INTERFACE real_ecs_contract)
# Only Host/unit test translation units receive the complete facade.
add_library(real_test_contracts INTERFACE)
target_link_libraries(real_test_contracts INTERFACE real_foundation_contract real_ecs_contract real_gameplay_contract real_launcher_contract real_scene_encoding_contract)

function(tye_real_output target output_name)
    set_target_properties(${target} PROPERTIES
        PREFIX ""
        OUTPUT_NAME "${output_name}"
        CXX_VISIBILITY_PRESET hidden
        OBJCXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN YES
        LIBRARY_OUTPUT_DIRECTORY "${TYE_REAL_MODULE_OUTPUT_DIRECTORY}"
        RUNTIME_OUTPUT_DIRECTORY "${TYE_REAL_MODULE_OUTPUT_DIRECTORY}")
    foreach(config Debug Release RelWithDebInfo MinSizeRel)
        string(TOUPPER "${config}" config_upper)
        set_target_properties(${target} PROPERTIES
            LIBRARY_OUTPUT_DIRECTORY_${config_upper}
                "${TYE_REAL_MODULE_OUTPUT_DIRECTORY}"
            RUNTIME_OUTPUT_DIRECTORY_${config_upper}
                "${TYE_REAL_MODULE_OUTPUT_DIRECTORY}")
    endforeach()
endfunction()

function(tye_add_real_runtime_module target source output generation)
    add_library(${target} SHARED "${source}")
    if(source MATCHES "^core_modules/Foundation/")
        target_link_libraries(${target} PRIVATE real_foundation_contract)
    elseif(source MATCHES "^modules/Ecs/")
        target_link_libraries(${target} PRIVATE real_ecs_contract real_scene_encoding_contract)
    elseif(source MATCHES "^modules/Gameplay/")
        target_link_libraries(${target} PRIVATE real_gameplay_contract real_ecs_contract real_foundation_contract real_launcher_contract)
    elseif(source MATCHES "^launcher_modules/AppKitLauncher/")
        target_link_libraries(${target} PRIVATE real_launcher_contract)
    endif()
    target_link_libraries(${target} PRIVATE TYE::ModuleSdk)
    target_compile_definitions(${target} PRIVATE
        TYE_REAL_MODULE_GENERATION=${generation}
        TYE_RUNTIME_MODULE_BUILD_ID=${generation})
    tye_real_output(${target} "${output}")
    if(APPLE)
        target_link_options(${target} PRIVATE
            "-Wl,-exported_symbol,_TYE_LoadModuleBootstrap_v1")
    endif()
    if(source MATCHES "\\.mm$")
        set(author_source "${CMAKE_CURRENT_SOURCE_DIR}/../../fixtures/ModuleManifestAuthorMain.mm")
    else()
        set(author_source "${CMAKE_CURRENT_SOURCE_DIR}/../../fixtures/ModuleManifestAuthorMain.cpp")
    endif()
    add_executable(${target}_manifest "${author_source}")
    target_link_libraries(${target}_manifest PRIVATE "$<TARGET_PROPERTY:${target},LINK_LIBRARIES>")
    target_compile_definitions(${target}_manifest PRIVATE
        "$<TARGET_PROPERTY:${target},COMPILE_DEFINITIONS>"
        TYE_MANIFEST_MODULE_SOURCE="${CMAKE_CURRENT_SOURCE_DIR}/${source}")
    add_dependencies(${target} ${target}_manifest)
    set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS "$<TARGET_FILE:${target}_manifest>")
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND $<TARGET_FILE:${target}_manifest> $<TARGET_FILE:${target}>
            "$<TARGET_FILE:${target}>.manifest.json" VERBATIM)
endfunction()

foreach(generation RANGE 1 2)
    add_executable(real_scene_codec_contract_v${generation} SceneCodecContract.cpp)
    target_link_libraries(real_scene_codec_contract_v${generation} PRIVATE real_ecs_contract real_scene_encoding_contract)
    target_link_libraries(real_scene_codec_contract_v${generation} PRIVATE TYE::ModuleSdk)
    target_compile_definitions(real_scene_codec_contract_v${generation} PRIVATE TYE_REAL_MODULE_GENERATION=${generation})
    set_target_properties(real_scene_codec_contract_v${generation} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${TYE_REAL_MODULE_OUTPUT_DIRECTORY}")
    # Native lease and CoreFatal regression, independent of the Scene view.
    tye_add_real_runtime_module(tye_real_ecs_legacy_v${generation}
        modules/Ecs/LegacyNativeScene.cpp tye_real_ecs_legacy_v${generation} ${generation})
    tye_add_real_runtime_module(tye_real_gameplay_legacy_v${generation}
        modules/Gameplay/LegacyNativeScene.cpp tye_real_gameplay_legacy_v${generation} ${generation})
    target_link_libraries(tye_real_gameplay_legacy_v${generation} PRIVATE real_scene_encoding_contract)
    tye_add_real_runtime_module(
        tye_real_foundation_v${generation}
        core_modules/Foundation/module.cpp
        tye_real_foundation_v${generation}
        ${generation})
    tye_add_real_runtime_module(
        tye_real_ecs_v${generation}
        modules/Ecs/module.cpp
        tye_real_ecs_v${generation}
        ${generation})
    tye_add_real_runtime_module(
        tye_real_gameplay_v${generation}
        modules/Gameplay/module.cpp
        tye_real_gameplay_v${generation}
        ${generation})
    tye_add_real_runtime_module(
        tye_real_appkit_launcher_v${generation}
        launcher_modules/AppKitLauncher/module.mm
        tye_real_appkit_launcher_v${generation}
        ${generation})
    tye_add_real_runtime_module(
        tye_real_fault_v${generation}
        modules/Fault/module.cpp
        tye_real_fault_v${generation}
        ${generation})
    target_link_libraries(
        tye_real_appkit_launcher_v${generation} PRIVATE "-framework AppKit")
endforeach()

tye_add_real_runtime_module(tye_g2_launcher
    launcher_modules/AppKitLauncher/ExecutionLocationPrototype.mm tye_g2_launcher 1)
target_link_libraries(tye_g2_launcher PRIVATE "-framework AppKit")
tye_add_real_runtime_module(tye_g2_process_main
    launcher_modules/AppKitLauncher/ExecutionLocationPrototype.mm tye_g2_process_main 1)
target_compile_definitions(tye_g2_process_main PRIVATE TYE_G2_PROCESS_MAIN=1)
target_link_libraries(tye_g2_process_main PRIVATE "-framework AppKit")

foreach(layout_version RANGE 1 2)
    add_library(tye_real_scene_catalog_v${layout_version} SHARED
        resources/SceneResourceCatalog.cpp)
    target_link_libraries(tye_real_scene_catalog_v${layout_version} PRIVATE real_scene_encoding_contract)
    target_link_libraries(
        tye_real_scene_catalog_v${layout_version} PRIVATE
        TYE::ResourceContracts)
    target_compile_definitions(
        tye_real_scene_catalog_v${layout_version} PRIVATE
        TYE_REAL_RESOURCE_LAYOUT_VERSION=${layout_version})
    tye_real_output(
        tye_real_scene_catalog_v${layout_version}
        "tye_real_scene_catalog_v${layout_version}")
    if(APPLE)
        target_link_options(tye_real_scene_catalog_v${layout_version} PRIVATE
            "-Wl,-exported_symbol,_TYE_GetResourceCatalogV1")
    endif()
endforeach()

add_library(tye_real_scene_importer SHARED resources/SceneResourceImporter.cpp)
target_link_libraries(tye_real_scene_importer PRIVATE real_scene_encoding_contract)
target_link_libraries(tye_real_scene_importer PRIVATE TYE::ResourceContracts)
tye_real_output(tye_real_scene_importer "tye_real_scene_importer")
if(APPLE)
    target_link_options(tye_real_scene_importer PRIVATE
        "-Wl,-exported_symbol,_TYE_GetResourceImporterV1")
endif()

add_executable(tye_real_diagnostic_consumer DiagnosticConsumer.cpp)
set_target_properties(tye_real_diagnostic_consumer PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${TYE_REAL_MODULE_OUTPUT_DIRECTORY}")

foreach(header
        Foundation/include/Interface/tye/foundation/FoundationApi.hpp
        Ecs/include/Interface/tye/ecs/EcsApi.hpp
        Gameplay/include/Interface/tye/gameplay/GameplayApi.hpp
        AppKitLauncher/include/Interface/tye/launcher/AppKitLauncherApi.hpp)
    string(MAKE_C_IDENTIFIER "${header}" header_id)
    set(header_source "${CMAKE_CURRENT_BINARY_DIR}/${header_id}.cpp")
    file(WRITE "${header_source}"
        "#include <${header}>\nint main() { return 0; }\n")
    add_executable("real_header_${header_id}" "${header_source}")
    target_link_libraries("real_header_${header_id}" PRIVATE real_test_contracts)
    target_link_libraries("real_header_${header_id}" PRIVATE TYE::ModuleSdk)
endforeach()

add_executable(real_scene_view_c_contract SceneViewContract.c)
target_link_libraries(real_scene_view_c_contract PRIVATE real_ecs_contract)
set_target_properties(real_scene_view_c_contract PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED YES
    RUNTIME_OUTPUT_DIRECTORY "${TYE_REAL_MODULE_OUTPUT_DIRECTORY}")
