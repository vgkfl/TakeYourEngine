cmake_minimum_required(VERSION 3.20)

if(POLICY CMP0205)
    cmake_policy(SET CMP0205 NEW)
endif()

project(TYE LANGUAGES C CXX)
if(APPLE)
    enable_language(OBJCXX)
endif()

find_package(Threads REQUIRED)
find_package(Python3 3.9 REQUIRED COMPONENTS Interpreter)
include(cmake/kernel/KernelProfile.cmake)
add_test(NAME local_staging_transaction
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/TestStageLocalTransaction.py")
set_tests_properties(local_staging_transaction PROPERTIES TIMEOUT 30)
include(CMakePackageConfigHelpers)
include(ExternalProject)
include(cmake/modules/RuntimeModuleLayout.cmake)
set(TBB_TEST OFF CACHE BOOL "" FORCE)
set(TBB_STRICT OFF CACHE BOOL "" FORCE)
set(TBB_INSTALL OFF CACHE BOOL "" FORCE)
set(TYE_ONETBB_REQUIRED_VERSION "2023.1.0")
set(TYE_ONETBB_SOURCE_DIR
    "${CMAKE_CURRENT_SOURCE_DIR}/build/_deps/onetbb-src"
    CACHE PATH
    "Local oneTBB source tree used when an installed TBB package is unavailable")
find_package(TBB ${TYE_ONETBB_REQUIRED_VERSION} EXACT CONFIG QUIET)
if(NOT TARGET TBB::tbb)
    if(EXISTS "${TYE_ONETBB_SOURCE_DIR}/CMakeLists.txt")
        set(_tye_onetbb_version_header
            "${TYE_ONETBB_SOURCE_DIR}/include/oneapi/tbb/version.h")
        if(NOT EXISTS "${_tye_onetbb_version_header}")
            message(FATAL_ERROR
                "The local oneTBB source tree has no version header: "
                "${_tye_onetbb_version_header}")
        endif()
        file(READ "${_tye_onetbb_version_header}" _tye_onetbb_version_text)
        foreach(_tye_component MAJOR MINOR PATCH)
            string(REGEX MATCH
                "#define TBB_VERSION_${_tye_component}[ \t]+([0-9]+)"
                _tye_onetbb_version_match
                "${_tye_onetbb_version_text}")
            if(NOT _tye_onetbb_version_match)
                message(FATAL_ERROR
                    "Could not read TBB_VERSION_${_tye_component} from "
                    "${_tye_onetbb_version_header}")
            endif()
            set(_tye_onetbb_version_${_tye_component} "${CMAKE_MATCH_1}")
        endforeach()
        set(_tye_onetbb_source_version
            "${_tye_onetbb_version_MAJOR}.${_tye_onetbb_version_MINOR}.${_tye_onetbb_version_PATCH}")
        if(NOT _tye_onetbb_source_version VERSION_EQUAL
               TYE_ONETBB_REQUIRED_VERSION)
            message(FATAL_ERROR
                "Unsupported local oneTBB version ${_tye_onetbb_source_version}; "
                "TYE requires ${TYE_ONETBB_REQUIRED_VERSION}.")
        endif()
        add_subdirectory(
            "${TYE_ONETBB_SOURCE_DIR}"
            "${CMAKE_BINARY_DIR}/_deps/onetbb-build")
    else()
        message(FATAL_ERROR
            "oneTBB ${TYE_ONETBB_REQUIRED_VERSION} is required. Install an "
            "exact-version TBB package or configure "
            "-DTYE_ONETBB_SOURCE_DIR=/absolute/path/to/oneTBB-${TYE_ONETBB_REQUIRED_VERSION}. "
            "TYE never downloads dependencies during configuration.")
    endif()
endif()

option(TYE_BUILD_SANITIZER_DIAGNOSTICS
    "Build isolated third-party sanitizer diagnostic reproducers" OFF)
if(TYE_BUILD_SANITIZER_DIAGNOSTICS)
    add_executable(onetbb_flow_graph_asan_reproducer
        tests/diagnostics/OneTbbFlowGraphAsanReproducer.cpp)
    target_compile_features(onetbb_flow_graph_asan_reproducer PRIVATE cxx_std_20)
    target_link_libraries(onetbb_flow_graph_asan_reproducer PRIVATE TBB::tbb)
    set_target_properties(onetbb_flow_graph_asan_reproducer PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/diagnostics")
    add_custom_target(run_onetbb_asan_diagnostic
        COMMAND "${CMAKE_COMMAND}"
            "-DDIAGNOSTIC_EXECUTABLE=$<TARGET_FILE:onetbb_flow_graph_asan_reproducer>"
            "-DOUTPUT_LOG=${CMAKE_BINARY_DIR}/Testing/Diagnostics/asan-oneTBB-container-overflow.log"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/diagnostics/RunOneTbbAsanDiagnostic.cmake"
        DEPENDS onetbb_flow_graph_asan_reproducer
        VERBATIM)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Xcode 16's Apple libc++ ships the C++20 stop-token and jthread
# implementation as an experimental library.  Probe the actual standard
# library instead of keying this on an Xcode version: newer toolchains expose
# the standard types normally, while older Apple runners need the opt-in at
# both compile and link time.
include(CheckCXXSourceCompiles)
check_cxx_source_compiles("#include <stop_token>
#include <thread>
int main() {
    std::jthread worker([](std::stop_token stop) {
        return stop.stop_requested() ? 0 : 0;
    });
    worker.request_stop();
    return 0;
}" TYE_HAVE_STD_JTHREAD)
if(APPLE AND CMAKE_CXX_COMPILER_ID STREQUAL "AppleClang" AND NOT TYE_HAVE_STD_JTHREAD)
    message(STATUS "Apple libc++ has no default std::jthread; enabling -fexperimental-library")
    add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:-fexperimental-library>")
    add_link_options("$<$<LINK_LANGUAGE:CXX>:-fexperimental-library>")
endif()

tye_validate_runtime_module_tree(
    "${CMAKE_CURRENT_SOURCE_DIR}/modules/core" core)
tye_validate_runtime_module_tree(
    "${CMAKE_CURRENT_SOURCE_DIR}/modules/launcher" launcher)
tye_validate_runtime_module_tree(
    "${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary" ordinary)

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(TYE_START_METHOD_OUTPUT_DIRECTORY
    "${CMAKE_BINARY_DIR}/bin/start_methods")

foreach(config Debug Release RelWithDebInfo MinSizeRel)
    string(TOUPPER "${config}" config_upper)
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_${config_upper}
        "${CMAKE_BINARY_DIR}/bin")
    set(CMAKE_LIBRARY_OUTPUT_DIRECTORY_${config_upper}
        "${CMAKE_BINARY_DIR}/bin")
endforeach()

set(TYE_MODULE_SDK_HEADER_ROOT
    "${CMAKE_CURRENT_SOURCE_DIR}/engine/sdk/ModuleSdk/include")
set(TYE_MATH_HEADER_ROOT
    "${CMAKE_CURRENT_SOURCE_DIR}/packages/Math/Runtime/Math/include")
set(TYE_RESOURCE_CONTRACT_HEADER_ROOT
    "${CMAKE_CURRENT_SOURCE_DIR}/engine/source/ResourceManager/include")
set(TYE_PROJECT_MANAGER_CONTRACT_HEADER_ROOT
    "${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary/ProjectManager/include")
set(TYE_MODULE_MANAGER_CONTRACT_HEADER_ROOT
    "${CMAKE_CURRENT_SOURCE_DIR}/engine/source/ModuleManager/include")
set(TYE_SCHEDULER_CONTRACT_HEADER_ROOT
    "${CMAKE_CURRENT_SOURCE_DIR}/engine/source/Scheduler/include")
set(TYE_WORLD_MANAGER_CONTRACT_HEADER_ROOT
    "${CMAKE_CURRENT_SOURCE_DIR}/engine/source/WorldManager/include")
set(TYE_MODULE_SDK_BUILD_HEADER_ROOT
    "${CMAKE_BINARY_DIR}/module-sdk/include")
set(TYE_PROJECT_MANAGER_BUILD_HEADER_ROOT
    "${CMAKE_BINARY_DIR}/project-manager-contract/include")

enable_testing()

add_test(NAME project_compiler_warnings
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/diagnostics/CheckCompilerWarnings.py"
        "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_BINARY_DIR}/compile_commands.json")
set_tests_properties(project_compiler_warnings PROPERTIES TIMEOUT 30)

# In-tree runtime modules consume the same public-only shape as an installed
# SDK. Canonical definitions remain owned by their subsystem include trees.
file(REMOVE_RECURSE
    "${TYE_MODULE_SDK_BUILD_HEADER_ROOT}"
    "${TYE_PROJECT_MANAGER_BUILD_HEADER_ROOT}")
include(cmake/modules/ClassifiedHeaders.cmake)
tye_owned_public_root("${CMAKE_CURRENT_SOURCE_DIR}/packages/TransformEcs/Runtime/TransformEcs/include" TYE_TRANSFORM_ECS_BUILD_HEADER_ROOT)
tye_owned_public_root("${CMAKE_CURRENT_SOURCE_DIR}/packages/RenderEcs/Runtime/RenderEcs/include" TYE_RENDER_ECS_BUILD_HEADER_ROOT)
tye_owned_public_root("${CMAKE_CURRENT_SOURCE_DIR}/packages/RenderAssets/Runtime/RenderAssets/include" TYE_RENDER_ASSETS_BUILD_HEADER_ROOT)
tye_owned_public_root("${CMAKE_CURRENT_SOURCE_DIR}/packages/RenderPipeline/Runtime/RenderPipeline/include" TYE_RENDER_PIPELINE_BUILD_HEADER_ROOT)
tye_owned_public_root("${CMAKE_CURRENT_SOURCE_DIR}/packages/InputWindow/Runtime/InputWindow/include" TYE_INPUT_WINDOW_BUILD_HEADER_ROOT)
# Remove only the two obsolete generated aliases, never the canonical source.
foreach(_former_adapter_leaf
    "${CMAKE_BINARY_DIR}/owned-headers/public-Transform/Transform/include/Support/tye/transform/TransformDataBinding.hpp"
    "${CMAKE_BINARY_DIR}/owned-headers/public-Render/Render/include/Data/tye/render/MeshRenderer.hpp")
    if(IS_SYMLINK "${_former_adapter_leaf}")
        file(REMOVE "${_former_adapter_leaf}")
    endif()
endforeach()
set(TYE_RESOURCE_PACKAGE_HEADER_ROOT "${CMAKE_BINARY_DIR}/resource-package-headers")
foreach(_package_contract IN ITEMS Fbx/Runtime/FBX Image/Runtime/Image Wav/Runtime/WAV)
    tye_stage_classified_headers("${CMAKE_CURRENT_SOURCE_DIR}/packages/${_package_contract}/include" "${TYE_RESOURCE_PACKAGE_HEADER_ROOT}")
endforeach()
foreach(root IN ITEMS TYE_MODULE_SDK_HEADER_ROOT TYE_MODULE_MANAGER_CONTRACT_HEADER_ROOT
        TYE_SCHEDULER_CONTRACT_HEADER_ROOT TYE_WORLD_MANAGER_CONTRACT_HEADER_ROOT
        TYE_RESOURCE_CONTRACT_HEADER_ROOT)
    tye_stage_classified_headers("${${root}}" "${TYE_MODULE_SDK_BUILD_HEADER_ROOT}")
endforeach()
tye_stage_classified_headers("${TYE_PROJECT_MANAGER_CONTRACT_HEADER_ROOT}"
    "${TYE_PROJECT_MANAGER_BUILD_HEADER_ROOT}")
set(TYE_MODULE_SDK_BUILD_INCLUDE_ROOTS
    "${TYE_MODULE_SDK_BUILD_HEADER_ROOT}")
set(TYE_PROJECT_MANAGER_BUILD_INCLUDE_ROOTS "${TYE_PROJECT_MANAGER_BUILD_HEADER_ROOT}")
tye_owned_public_root("${TYE_MATH_HEADER_ROOT}" TYE_MATH_BUILD_HEADER_ROOT)
set(TYE_GAME_UI_ADAPTER_HEADER_ROOT "${CMAKE_BINARY_DIR}/owned-headers/package-GameUi")
tye_stage_classified_headers("${CMAKE_CURRENT_SOURCE_DIR}/packages/GameUi/Runtime/Ui/include" "${TYE_GAME_UI_ADAPTER_HEADER_ROOT}")
# Retire only these former generated facade leaves after their canonical owner
# moved to the adapter package. The Ui capability facade remains independent.
foreach(_moved_ui_header Data/tye/ui/Components.hpp Support/tye/ui/ComponentSchema.hpp
        Support/tye/ui/EcsUiScene.hpp Support/tye/ui/EcsUiRuntime.hpp Support/tye/ui/WindowInput.hpp)
    set(_former_ui_leaf "${CMAKE_BINARY_DIR}/owned-headers/public-Ui/Ui/include/${_moved_ui_header}")
    if(IS_SYMLINK "${_former_ui_leaf}")
        file(REMOVE "${_former_ui_leaf}")
    endif()
endforeach()
tye_owned_public_root("${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/resource_plugins/FakeFBX/include"
    TYE_FakeFBX_BUILD_HEADER_ROOT)
set(TYE_KERNEL_CORE_ONLY_HEADER_ROOTS)
foreach(owner IN ITEMS common Executor Scheduler ModuleManager WorldManager ResourceManager RuntimeControl Bootstrapper)
    set(TYE_${owner}_CORE_HEADER_ROOT "${CMAKE_BINARY_DIR}/owned-headers/${owner}")
    if(owner STREQUAL "Executor")
        tye_stage_owned_headers("${CMAKE_CURRENT_SOURCE_DIR}/engine/source/Executor/include"
            "${TYE_Executor_CORE_HEADER_ROOT}" coreOnly "/tye/executor/")
        set(TYE_EXECUTION_CORE_HEADER_ROOT "${CMAKE_BINARY_DIR}/owned-headers/ExecutionContracts")
        tye_stage_owned_headers("${CMAKE_CURRENT_SOURCE_DIR}/engine/source/Executor/include"
            "${TYE_EXECUTION_CORE_HEADER_ROOT}" coreOnly "/tye/execution/")
        list(APPEND TYE_KERNEL_CORE_ONLY_HEADER_ROOTS "${TYE_EXECUTION_CORE_HEADER_ROOT}")
    else()
        tye_stage_owned_headers("${CMAKE_CURRENT_SOURCE_DIR}/engine/source/${owner}/include"
            "${TYE_${owner}_CORE_HEADER_ROOT}" coreOnly)
    endif()
    list(APPEND TYE_KERNEL_CORE_ONLY_HEADER_ROOTS "${TYE_${owner}_CORE_HEADER_ROOT}")
endforeach()
foreach(relative IN ITEMS core_modules/Foundation modules/Ecs modules/Gameplay launcher_modules/AppKitLauncher resources)
    get_filename_component(owner "${relative}" NAME)
    tye_owned_public_root("${CMAKE_CURRENT_SOURCE_DIR}/tests/external/RealModules/${relative}/include"
        TYE_${owner}_BUILD_HEADER_ROOT)
endforeach()

add_library(tye_kernel_core_only_contracts INTERFACE)
target_include_directories(tye_kernel_core_only_contracts INTERFACE
    ${TYE_KERNEL_CORE_ONLY_HEADER_ROOTS})

add_library(tye_math INTERFACE)
add_library(TYE::Math ALIAS tye_math)
set_target_properties(tye_math PROPERTIES EXPORT_NAME Math)
target_include_directories(tye_math INTERFACE
    "$<BUILD_INTERFACE:${TYE_MATH_BUILD_HEADER_ROOT}>"
    "$<INSTALL_INTERFACE:include>")
target_compile_features(tye_math INTERFACE cxx_std_20)

add_library(tye_module_sdk STATIC
    engine/sdk/ModuleSdk/source/SystemHost.cpp)
add_library(TYE::ModuleSdk ALIAS tye_module_sdk)
set_target_properties(tye_module_sdk PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    TYE_RUNTIME_MODULE_APPROVED_SDK_LIBRARY TRUE
    EXPORT_NAME ModuleSdk
    OUTPUT_NAME tye_module_sdk
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/module-sdk/lib")
target_compile_features(tye_module_sdk PUBLIC cxx_std_20)
target_include_directories(tye_module_sdk
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/engine/sdk/ModuleSdk/source"
    PUBLIC
        "$<BUILD_INTERFACE:${TYE_MODULE_SDK_BUILD_HEADER_ROOT}>"
        "$<INSTALL_INTERFACE:include>")

foreach(public_contract IN ITEMS Module System World)
    string(TOLOWER "${public_contract}" public_contract_lower)
    add_library(tye_${public_contract_lower}_contracts INTERFACE)
    add_library(TYE::${public_contract}Contracts ALIAS
        tye_${public_contract_lower}_contracts)
    set_target_properties(tye_${public_contract_lower}_contracts PROPERTIES
        EXPORT_NAME ${public_contract}Contracts)
    target_include_directories(tye_${public_contract_lower}_contracts INTERFACE
        "$<BUILD_INTERFACE:${TYE_MODULE_SDK_BUILD_HEADER_ROOT}>"
        "$<INSTALL_INTERFACE:include>")
    target_compile_features(tye_${public_contract_lower}_contracts INTERFACE
        cxx_std_20)
    target_link_libraries(tye_${public_contract_lower}_contracts INTERFACE
        TYE::ModuleSdk)
endforeach()

add_library(tye_resource_contracts INTERFACE)
add_library(TYE::ResourceContracts ALIAS tye_resource_contracts)
set_target_properties(tye_resource_contracts PROPERTIES
    EXPORT_NAME ResourceContracts)
target_include_directories(tye_resource_contracts INTERFACE
    "$<BUILD_INTERFACE:${TYE_MODULE_SDK_BUILD_HEADER_ROOT}>"
    "$<INSTALL_INTERFACE:include>")
target_compile_features(tye_resource_contracts INTERFACE cxx_std_20)
target_link_libraries(tye_resource_contracts INTERFACE TYE::ModuleSdk)

add_library(tye_project_manager_contract INTERFACE)
add_library(TYE::ProjectManagerContract ALIAS tye_project_manager_contract)
set_target_properties(tye_project_manager_contract PROPERTIES
    EXPORT_NAME ProjectManagerContract)
target_include_directories(tye_project_manager_contract INTERFACE
    "$<BUILD_INTERFACE:${TYE_PROJECT_MANAGER_BUILD_HEADER_ROOT}>"
    "$<INSTALL_INTERFACE:include>")
target_compile_features(tye_project_manager_contract INTERFACE cxx_std_20)
target_link_libraries(tye_project_manager_contract INTERFACE TYE::ModuleSdk)

add_subdirectory(engine/source/common)
add_subdirectory(engine/source/ResourceManager)
add_subdirectory(engine/source/ModuleManager)
add_subdirectory(engine/source/Executor)
add_subdirectory(engine/source/Scheduler)
add_subdirectory(engine/source/WorldManager)

set(TYE_KERNEL_IMPLEMENTATION_TARGETS
    tye_common_objects
    tye_resource_manager_objects
    tye_module_manager_objects
    tye_executor_objects
    tye_executor_onetbb
    tye_scheduler_objects
    tye_world_manager_objects)
foreach(target IN LISTS TYE_KERNEL_IMPLEMENTATION_TARGETS)
    set_target_properties(${target} PROPERTIES POSITION_INDEPENDENT_CODE ON)
endforeach()

# These owners share private helpers across translation units. Visibility must
# be set on the OBJECT targets that compile them, not only on the archive.
set_target_properties(
    tye_resource_manager_objects
    tye_scheduler_objects
    tye_world_manager_objects
    PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES)

add_library(tye_core STATIC
    $<TARGET_OBJECTS:tye_common_objects>
    $<TARGET_OBJECTS:tye_resource_manager_objects>
    $<TARGET_OBJECTS:tye_module_manager_objects>
    $<TARGET_OBJECTS:tye_executor_objects>
    $<TARGET_OBJECTS:tye_executor_onetbb>
    $<TARGET_OBJECTS:tye_scheduler_objects>
    $<TARGET_OBJECTS:tye_world_manager_objects>)
set_target_properties(tye_core PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN YES)

target_compile_features(tye_core PUBLIC cxx_std_20)
target_link_libraries(tye_core
    PUBLIC TYE::ModuleSdk TYE::ResourceContracts ${CMAKE_DL_LIBS})
target_link_libraries(tye_core INTERFACE "$<LINK_ONLY:TBB::tbb>")
target_link_libraries(tye_core PRIVATE tye_native_library tye_budget_support)

add_subdirectory(engine/source/RuntimeControl)

set(TYE_MODULE_SDK_PACKAGE_DIR
    "${CMAKE_BINARY_DIR}/module-sdk/lib/cmake/TyeModuleSdk")
file(MAKE_DIRECTORY "${TYE_MODULE_SDK_PACKAGE_DIR}")
set(TYE_MODULE_SDK_LIBRARY
    "${CMAKE_BINARY_DIR}/module-sdk/lib/${CMAKE_STATIC_LIBRARY_PREFIX}tye_module_sdk${CMAKE_STATIC_LIBRARY_SUFFIX}")
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/install/TyeModuleSdkBuildConfig.cmake.in"
    "${TYE_MODULE_SDK_PACKAGE_DIR}/TyeModuleSdkConfig.cmake"
    @ONLY)
write_basic_package_version_file(
    "${TYE_MODULE_SDK_PACKAGE_DIR}/TyeModuleSdkConfigVersion.cmake"
    VERSION 13.0.0
    COMPATIBILITY SameMajorVersion)

install(TARGETS tye_module_sdk EXPORT TyeModuleSdkTargets
    ARCHIVE DESTINATION lib
    COMPONENT ModuleSdk)
install(TARGETS tye_math EXPORT TyeModuleSdkTargets
    COMPONENT ModuleSdk)
install(TARGETS tye_resource_contracts EXPORT TyeModuleSdkTargets
    COMPONENT ModuleSdk)
install(TARGETS
    tye_module_contracts
    tye_system_contracts
    tye_world_contracts
    EXPORT TyeModuleSdkTargets
    COMPONENT ModuleSdk)
foreach(root IN ITEMS TYE_MODULE_SDK_HEADER_ROOT TYE_MATH_HEADER_ROOT
        TYE_MODULE_MANAGER_CONTRACT_HEADER_ROOT TYE_SCHEDULER_CONTRACT_HEADER_ROOT
        TYE_WORLD_MANAGER_CONTRACT_HEADER_ROOT TYE_RESOURCE_CONTRACT_HEADER_ROOT)
    tye_install_classified_headers("${${root}}" ModuleSdk)
endforeach()
install(EXPORT TyeModuleSdkTargets
    FILE TyeModuleSdkTargets.cmake
    NAMESPACE TYE::
    DESTINATION lib/cmake/TyeModuleSdk
    COMPONENT ModuleSdk)
configure_package_config_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/install/TyeModuleSdkInstallConfig.cmake.in"
    "${CMAKE_BINARY_DIR}/module-sdk/TyeModuleSdkConfig.cmake"
    INSTALL_DESTINATION lib/cmake/TyeModuleSdk)
install(FILES
    "${CMAKE_BINARY_DIR}/module-sdk/TyeModuleSdkConfig.cmake"
    "${TYE_MODULE_SDK_PACKAGE_DIR}/TyeModuleSdkConfigVersion.cmake"
    DESTINATION lib/cmake/TyeModuleSdk
    COMPONENT ModuleSdk)

set(TYE_PROJECT_MANAGER_CONTRACT_PACKAGE_DIR
    "${CMAKE_BINARY_DIR}/project-manager-contract/lib/cmake/TyeProjectManagerContract")
file(MAKE_DIRECTORY "${TYE_PROJECT_MANAGER_CONTRACT_PACKAGE_DIR}")
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/install/TyeProjectManagerContractBuildConfig.cmake.in"
    "${TYE_PROJECT_MANAGER_CONTRACT_PACKAGE_DIR}/TyeProjectManagerContractConfig.cmake"
    @ONLY)
write_basic_package_version_file(
    "${TYE_PROJECT_MANAGER_CONTRACT_PACKAGE_DIR}/TyeProjectManagerContractConfigVersion.cmake"
    VERSION 5.0.0
    COMPATIBILITY SameMajorVersion)
install(TARGETS tye_project_manager_contract
    EXPORT TyeProjectManagerContractTargets
    COMPONENT ProjectManagerContract)
tye_install_classified_headers("${TYE_PROJECT_MANAGER_CONTRACT_HEADER_ROOT}" ProjectManagerContract)
install(EXPORT TyeProjectManagerContractTargets
    FILE TyeProjectManagerContractTargets.cmake
    NAMESPACE TYE::
    DESTINATION lib/cmake/TyeProjectManagerContract
    COMPONENT ProjectManagerContract)
configure_package_config_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/install/TyeProjectManagerContractInstallConfig.cmake.in"
    "${CMAKE_BINARY_DIR}/project-manager-contract/TyeProjectManagerContractConfig.cmake"
    INSTALL_DESTINATION lib/cmake/TyeProjectManagerContract)
install(FILES
    "${CMAKE_BINARY_DIR}/project-manager-contract/TyeProjectManagerContractConfig.cmake"
    "${TYE_PROJECT_MANAGER_CONTRACT_PACKAGE_DIR}/TyeProjectManagerContractConfigVersion.cmake"
    DESTINATION lib/cmake/TyeProjectManagerContract
    COMPONENT ProjectManagerContract)

add_subdirectory(engine/source/Bootstrapper)

# The default Host needs only these existing Editor contracts, not an Editor
# implementation. Keep the facade available to kernel-only configuration too.
set(TYE_DEFAULT_START_EDITOR_HEADER_ROOT
    "${CMAKE_BINARY_DIR}/default-start-editor-contract/include")
file(REMOVE_RECURSE "${TYE_DEFAULT_START_EDITOR_HEADER_ROOT}")
tye_stage_owned_headers("${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary/Editor/include"
    "${TYE_DEFAULT_START_EDITOR_HEADER_ROOT}" public
    "^Editor/include/Interface/tye/editor/Editor(DirectoryPanel|ProjectBuildPanel|ConsolePanel|Simulation|PlaybackHost)Api[.]hpp$")
target_include_directories(tye_default_start_method_objects PRIVATE
    "${TYE_DEFAULT_START_EDITOR_HEADER_ROOT}")

# The project author bridge consumes only fixed public owner interfaces and
# portable document/file helpers. No runtime package implementation enters Core.
set(TYE_DEFAULT_START_CONTENT_HEADER_ROOT "${CMAKE_BINARY_DIR}/default-start-content-contract/include")
file(REMOVE_RECURSE "${TYE_DEFAULT_START_CONTENT_HEADER_ROOT}")
tye_stage_owned_headers("${CMAKE_CURRENT_SOURCE_DIR}/packages/SceneContent/Runtime/SceneContent/include"
    "${TYE_DEFAULT_START_CONTENT_HEADER_ROOT}" public
    "^SceneContent/include/(Interface/tye/scene_content/(ContentPublishApi|SceneContentControlApi|ContentValidationApi|ContentResourcePrepareApi)|Support/tye/scene_content/(ContentFiles|ContentSource|WorldContent))[.]hpp$")
tye_stage_owned_headers("${CMAKE_CURRENT_SOURCE_DIR}/packages/SceneDocument/Runtime/SceneDocument/include"
    "${TYE_DEFAULT_START_CONTENT_HEADER_ROOT}" public
    "^SceneDocument/include/(Interface/tye/scene_document/SceneDocumentControlApi|Support/tye/scene_document/(ContentJson|ContentDocument|ContentOverrides|PrefabComposition))[.]hpp$")
tye_stage_owned_headers("${CMAKE_CURRENT_SOURCE_DIR}/modules/core/Ecs/include"
    "${TYE_DEFAULT_START_CONTENT_HEADER_ROOT}" public
    "^Ecs/include/Interface/tye/ecs/(EcsControlApi[.]hpp|Ecs(WorldApi|EntityRefApi|AuthoringApi)[.]h)$")
tye_stage_owned_headers("${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary/Transform/include"
    "${TYE_DEFAULT_START_CONTENT_HEADER_ROOT}" public
    "^Transform/include/Interface/tye/transform/(TransformControlApi[.]hpp|Transform(Api|AuthoringApi)[.]h)$")
tye_stage_owned_headers("${CMAKE_CURRENT_SOURCE_DIR}/packages/EcsScript/Runtime/EcsScript/include"
    "${TYE_DEFAULT_START_CONTENT_HEADER_ROOT}" public
    "^EcsScript/include/Interface/tye/ecs_script/(EcsScriptControlApi[.]hpp|EcsScript(Api|AuthoringApi)[.]h)$")
target_include_directories(tye_default_start_method_objects PRIVATE "${TYE_DEFAULT_START_CONTENT_HEADER_ROOT}")

set(TYE_KERNEL_BOUNDARY_TARGETS
    tye_common_internal_contract
    tye_common_objects
    tye_native_library
    tye_budget_support
    tye_resource_internal_contract
    tye_resource_manager_objects
    tye_module_generation_contract
    tye_module_internal_contract
    tye_module_manager_objects
    tye_execution_internal_contract
    tye_executor_internal_contract
    tye_executor_objects
    tye_executor_onetbb
    tye_scheduler_integration_contract
    tye_scheduler_internal_contract
    tye_scheduler_objects
    tye_world_internal_contract
    tye_world_manager_objects
    tye_core
    tye_runtime_internal_contract
    tye_runtime_control
    tye_bootstrapper_internal_contract
    tye_bootstrapper
    tye_default_startup_adapter
    tye_default_start_method_objects
    tye_default_start_method
    tye_host)

function(tye_enable_project_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8)
        target_compile_definitions(${target} PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endfunction()

# Set diagnostics on the targets that compile the sources, including OBJECT
# libraries, before the kernel-only configuration returns below.
foreach(_warning_target IN LISTS TYE_KERNEL_BOUNDARY_TARGETS ITEMS tye_module_sdk)
    get_target_property(_warning_target_type ${_warning_target} TYPE)
    if(NOT _warning_target_type STREQUAL "INTERFACE_LIBRARY")
        tye_enable_project_warnings(${_warning_target})
    endif()
endforeach()

set(TYE_KERNEL_TARGET_REGISTRY
    "${CMAKE_BINARY_DIR}/kernel-subsystem-targets.cmake")
file(WRITE "${TYE_KERNEL_TARGET_REGISTRY}"
    "set(TYE_KERNEL_BOUNDARY_TARGETS \"${TYE_KERNEL_BOUNDARY_TARGETS}\")\n")
get_property(_kernel_excluded_sources GLOBAL PROPERTY TYE_KERNEL_EXCLUDED_SOURCES)
file(APPEND "${TYE_KERNEL_TARGET_REGISTRY}"
    "set(TYE_KERNEL_EXCLUDED_SOURCES \"${_kernel_excluded_sources}\")\n")
foreach(_kernel_target IN LISTS TYE_KERNEL_BOUNDARY_TARGETS)
    set(_kernel_dependencies)
    foreach(_property LINK_LIBRARIES INTERFACE_LINK_LIBRARIES)
        get_target_property(_property_value ${_kernel_target} ${_property})
        if(NOT _property_value OR _property_value MATCHES "-NOTFOUND$")
            continue()
        endif()
        foreach(_dependency IN LISTS _property_value)
            if(TARGET "${_dependency}" AND _dependency MATCHES "^tye_")
                list(APPEND _kernel_dependencies "${_dependency}")
            endif()
        endforeach()
    endforeach()
    get_target_property(_target_sources ${_kernel_target} SOURCES)
    if(_target_sources AND NOT _target_sources MATCHES "-NOTFOUND$")
        foreach(_source IN LISTS _target_sources)
            if(_source MATCHES "^\\$<TARGET_OBJECTS:([^>]+)>$")
                set(_object_target "${CMAKE_MATCH_1}")
                if(TARGET "${_object_target}" AND
                   _object_target MATCHES "^tye_")
                    list(APPEND _kernel_dependencies "${_object_target}")
                endif()
            endif()
        endforeach()
    endif()
    list(REMOVE_DUPLICATES _kernel_dependencies)
    file(APPEND "${TYE_KERNEL_TARGET_REGISTRY}"
        "set(TYE_KERNEL_TARGET_${_kernel_target}_DEPENDENCIES \"${_kernel_dependencies}\")\n")
endforeach()

set(TYE_GENERATED_DIRECTORY "${CMAKE_BINARY_DIR}/generated")

add_test(NAME kernel_profile_configuration
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/kernel/TestKernelProfile.py")
set_tests_properties(kernel_profile_configuration PROPERTIES TIMEOUT 30)
if(TYE_KERNEL_PACKAGE_ONLY)
    include(cmake/kernel/KernelPackage.cmake)
    return()
endif()

function(add_resource_data_catalog target manifest output_name)
    set(generated_source
        "${TYE_GENERATED_DIRECTORY}/${target}.generated.cpp")
    add_custom_command(
        OUTPUT "${generated_source}"
        COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/codegen/generate_resource_data.py"
            --manifest "${manifest}"
            --output "${generated_source}"
            --compiler "${CMAKE_CXX_COMPILER}"
            --source-root "${CMAKE_CURRENT_SOURCE_DIR}"
            --include-directory "${TYE_MODULE_SDK_BUILD_HEADER_ROOT}"
        DEPENDS
            "${manifest}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/codegen/generate_resource_data.py"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/resource_plugins/FakeFBX/include/Data/tye/fake_fbx/FakeFbxData.hpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/resource_plugins/FakeFBX/core/FakeAnimationResourceData.hpp"
        VERBATIM)
    add_library(${target} SHARED "${generated_source}")
    target_include_directories(${target} PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}" "${TYE_FakeFBX_BUILD_HEADER_ROOT}")
    target_link_libraries(${target} PRIVATE TYE::ResourceContracts)
    target_compile_features(${target} PRIVATE cxx_std_20)
    set_target_properties(${target} PROPERTIES
        PREFIX ""
        OUTPUT_NAME "${output_name}"
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN YES
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/resource_catalogs"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/resource_catalogs")
    foreach(config Debug Release RelWithDebInfo MinSizeRel)
        string(TOUPPER "${config}" config_upper)
        set_target_properties(${target} PROPERTIES
            LIBRARY_OUTPUT_DIRECTORY_${config_upper}
                "${CMAKE_BINARY_DIR}/bin/resource_catalogs"
            RUNTIME_OUTPUT_DIRECTORY_${config_upper}
                "${CMAKE_BINARY_DIR}/bin/resource_catalogs")
    endforeach()
    if(APPLE)
        target_link_options(${target} PRIVATE
            "-Wl,-exported_symbol,_TYE_GetResourceCatalogV1")
    endif()
endfunction()

add_resource_data_catalog(
    tye_fake_primary_data_catalog
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/resource_plugins/FakeFBX/core/FakePrimaryDataCatalog.json"
    tye_fake_primary_data_catalog)
add_resource_data_catalog(
    tye_fake_secondary_data_catalog
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/resource_plugins/FakeFBX/core/FakeSecondaryDataCatalog.json"
    tye_fake_secondary_data_catalog)

function(add_collision_catalog target kind)
    add_library(${target} SHARED
        tests/fixtures/CollisionCatalog.cpp)
    target_include_directories(${target} PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}" "${TYE_FakeFBX_BUILD_HEADER_ROOT}")
    target_link_libraries(${target} PRIVATE TYE::ResourceContracts)
    target_compile_features(${target} PRIVATE cxx_std_20)
    target_compile_definitions(${target} PRIVATE
        TYE_COLLISION_KIND=${kind})
    set_target_properties(${target} PROPERTIES
        PREFIX ""
        OUTPUT_NAME "${target}"
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN YES
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/resource_catalogs"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/resource_catalogs")
    foreach(config Debug Release RelWithDebInfo MinSizeRel)
        string(TOUPPER "${config}" config_upper)
        set_target_properties(${target} PROPERTIES
            LIBRARY_OUTPUT_DIRECTORY_${config_upper}
                "${CMAKE_BINARY_DIR}/bin/resource_catalogs"
            RUNTIME_OUTPUT_DIRECTORY_${config_upper}
                "${CMAKE_BINARY_DIR}/bin/resource_catalogs")
    endforeach()
    if(APPLE)
        target_link_options(${target} PRIVATE
            "-Wl,-exported_symbol,_TYE_GetResourceCatalogV1")
    endif()
endfunction()

add_collision_catalog(tye_runtime_type_collision_catalog 1)
add_collision_catalog(tye_stable_type_collision_catalog 2)

set(TYE_FAKE_IMPORT_AUTHOR "${TYE_GENERATED_DIRECTORY}/FakeImportAuthor.generated.hpp")
add_custom_command(
    OUTPUT "${TYE_FAKE_IMPORT_AUTHOR}"
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/codegen/generate_resource_data.py"
        --author-only
        --manifest "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/resource_plugins/FakeFBX/core/FakePrimaryDataCatalog.json"
        --output "${TYE_FAKE_IMPORT_AUTHOR}"
        --compiler "${CMAKE_CXX_COMPILER}"
        --source-root "${CMAKE_CURRENT_SOURCE_DIR}"
        --include-directory "${TYE_MODULE_SDK_BUILD_HEADER_ROOT}"
        --include-directory "${TYE_FakeFBX_BUILD_HEADER_ROOT}"
    DEPENDS tools/codegen/generate_resource_data.py
        tests/fixtures/resource_plugins/FakeFBX/core/FakePrimaryDataCatalog.json
        tests/fixtures/resource_plugins/FakeFBX/include/Data/tye/fake_fbx/FakeFbxData.hpp
    VERBATIM)
add_library(tye_fake_fbx_resource SHARED
    "${TYE_FAKE_IMPORT_AUTHOR}"
    tests/fixtures/resource_plugins/FakeFBX/FakeFbxResourceModule.cpp)
target_include_directories(tye_fake_fbx_resource PRIVATE
    "${TYE_GENERATED_DIRECTORY}"
    "${TYE_FakeFBX_BUILD_HEADER_ROOT}"
    "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(tye_fake_fbx_resource PRIVATE TYE::ResourceContracts)
target_compile_features(tye_fake_fbx_resource PRIVATE cxx_std_20)
set_target_properties(tye_fake_fbx_resource PROPERTIES
    PREFIX ""
    OUTPUT_NAME "tye_fake_fbx_resource"
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN YES
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/resource_modules"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/resource_modules")
foreach(config Debug Release RelWithDebInfo MinSizeRel)
    string(TOUPPER "${config}" config_upper)
    set_target_properties(tye_fake_fbx_resource PROPERTIES
        LIBRARY_OUTPUT_DIRECTORY_${config_upper}
            "${CMAKE_BINARY_DIR}/bin/resource_modules"
        RUNTIME_OUTPUT_DIRECTORY_${config_upper}
            "${CMAKE_BINARY_DIR}/bin/resource_modules")
endforeach()
if(APPLE)
    target_link_options(tye_fake_fbx_resource PRIVATE
        "-Wl,-exported_symbol,_TYE_GetResourceImporterV1")
endif()

add_library(tye_default_project_manager SHARED
    modules/ordinary/ProjectManager/module.cpp)
add_executable(tye_project_sources tools/project/project_sources/Main.cpp)
add_executable(tye_project_packages tools/project/project_packages/main.cpp)
target_link_libraries(tye_project_packages PRIVATE TYE::ProjectManagerContract)
target_compile_features(tye_project_packages PRIVATE cxx_std_20)
target_compile_definitions(tye_project_packages PRIVATE TYE_RUNTIME_MODULE_BUILD_ID=1ULL TYE_PROJECT_MANAGER_MODULE_SOURCE="${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary/ProjectManager/module.cpp")
target_link_libraries(tye_project_sources PRIVATE TYE::ProjectManagerContract)
target_compile_features(tye_project_sources PRIVATE cxx_std_20)
target_compile_definitions(tye_project_sources PRIVATE TYE_RUNTIME_MODULE_BUILD_ID=1ULL
    TYE_PROJECT_MANAGER_MODULE_SOURCE="${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary/ProjectManager/module.cpp")
add_test(NAME project_discovery_pipeline
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/modules/CheckProjectDiscovery.py"
        --source-root "${CMAKE_CURRENT_SOURCE_DIR}" --planner $<TARGET_FILE:tye_project_sources>
        --compiler "${CMAKE_CXX_COMPILER}" --cmake "${CMAKE_COMMAND}")
set_tests_properties(project_discovery_pipeline PROPERTIES TIMEOUT 180)
target_compile_features(tye_default_project_manager PRIVATE cxx_std_20)
target_link_libraries(tye_default_project_manager PRIVATE
    TYE::ProjectManagerContract)
target_compile_definitions(tye_default_project_manager PRIVATE
    TYE_RUNTIME_MODULE_BUILD_ID=1ULL)
add_executable(tye_default_project_manager_manifest
    tests/fixtures/ModuleManifestAuthorMain.cpp)
target_link_libraries(tye_default_project_manager_manifest PRIVATE TYE::ProjectManagerContract)
target_compile_definitions(tye_default_project_manager_manifest PRIVATE
    TYE_RUNTIME_MODULE_BUILD_ID=1ULL TYE_MANIFEST_GENERATION_POLICY=1
    TYE_MANIFEST_MODULE_SOURCE="${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary/ProjectManager/module.cpp")
add_dependencies(tye_default_project_manager tye_default_project_manager_manifest)
set_property(TARGET tye_default_project_manager APPEND PROPERTY LINK_DEPENDS "$<TARGET_FILE:tye_default_project_manager_manifest>")
add_custom_command(TARGET tye_default_project_manager POST_BUILD
    COMMAND $<TARGET_FILE:tye_default_project_manager_manifest>
        $<TARGET_FILE:tye_default_project_manager>
        "$<TARGET_FILE:tye_default_project_manager>.manifest.json"
    VERBATIM)
get_target_property(_tye_project_manager_links
    tye_default_project_manager LINK_LIBRARIES)
if(NOT _tye_project_manager_links STREQUAL "TYE::ProjectManagerContract")
    message(FATAL_ERROR
        "tye_default_project_manager must link only its public contract target")
endif()
set_target_properties(tye_default_project_manager PROPERTIES
    PREFIX ""
    OUTPUT_NAME "tye_default_project_manager"
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN YES
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/project_manager"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/project_manager")
foreach(config Debug Release RelWithDebInfo MinSizeRel)
    string(TOUPPER "${config}" config_upper)
    set_target_properties(tye_default_project_manager PROPERTIES
        LIBRARY_OUTPUT_DIRECTORY_${config_upper}
            "${CMAKE_BINARY_DIR}/bin/project_manager"
        RUNTIME_OUTPUT_DIRECTORY_${config_upper}
            "${CMAKE_BINARY_DIR}/bin/project_manager")
endforeach()
if(APPLE)
    target_link_options(tye_default_project_manager PRIVATE
        "-Wl,-exported_symbol,_TYE_LoadModuleBootstrap_v1")
endif()

# Keep the runtime-module identity in one registry.  The registry is consumed
# by the configure-time bidirectional audit and by the source/DSO boundary
# test; it deliberately records only public contract roots and never grants a
# module access to the kernel source tree.
tye_register_runtime_module(
    tye_default_project_manager
    "${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary/ProjectManager"
    ordinary
    PUBLIC_INCLUDE_ROOT
        "${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary/ProjectManager/include"
    BUILD_PUBLIC_INCLUDE_ROOT
        "${TYE_PROJECT_MANAGER_BUILD_HEADER_ROOT}"
    ALLOWED_INCLUDE_ROOTS
        ${TYE_MODULE_SDK_BUILD_INCLUDE_ROOTS}
        ${TYE_PROJECT_MANAGER_BUILD_INCLUDE_ROOTS}
    ALLOWED_EXTERNAL_CONTRACTS
        TYE::ProjectManagerContract)

tye_owned_public_root("${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary/Animation/include"
    TYE_ANIMATION_BUILD_HEADER_ROOT)
add_executable(animation_pose_pipeline_tests tests/modules/AnimationPosePipelineTests.cpp)
target_compile_features(animation_pose_pipeline_tests PRIVATE cxx_std_20)
target_include_directories(animation_pose_pipeline_tests PRIVATE "${TYE_ANIMATION_BUILD_HEADER_ROOT}")
target_link_libraries(animation_pose_pipeline_tests PRIVATE TYE::ModuleSdk)
add_test(NAME animation_pose_pipeline COMMAND animation_pose_pipeline_tests)
set_tests_properties(animation_pose_pipeline PROPERTIES TIMEOUT 15)
add_library(tye_animation SHARED
    modules/ordinary/Animation/module.cpp
    modules/ordinary/Animation/core/ClipSampler.cpp)
target_include_directories(tye_animation PRIVATE
    "${TYE_ANIMATION_BUILD_HEADER_ROOT}")
target_link_libraries(tye_animation PRIVATE TYE::ModuleSdk)
target_compile_features(tye_animation PRIVATE cxx_std_20)
target_compile_definitions(tye_animation PRIVATE
    TYE_RUNTIME_MODULE_BUILD_ID=1ULL)
set_target_properties(tye_animation PROPERTIES
    PREFIX "" OUTPUT_NAME "tye_animation"
    CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/modules")
if(APPLE)
    target_link_options(tye_animation PRIVATE
        "-Wl,-exported_symbol,_TYE_LoadModuleBootstrap_v1")
endif()
add_executable(tye_animation_manifest
    tests/fixtures/ModuleManifestAuthorMain.cpp
    modules/ordinary/Animation/core/ClipSampler.cpp)
target_include_directories(tye_animation_manifest PRIVATE
    "${TYE_ANIMATION_BUILD_HEADER_ROOT}")
target_link_libraries(tye_animation_manifest PRIVATE TYE::ModuleSdk)
target_compile_definitions(tye_animation_manifest PRIVATE
    TYE_RUNTIME_MODULE_BUILD_ID=1ULL TYE_MANIFEST_GENERATION_POLICY=0
    TYE_MANIFEST_MODULE_SOURCE="${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary/Animation/module.cpp")
add_dependencies(tye_animation tye_animation_manifest)
set_property(TARGET tye_animation APPEND PROPERTY LINK_DEPENDS
    "$<TARGET_FILE:tye_animation_manifest>")
add_custom_command(TARGET tye_animation POST_BUILD
    COMMAND $<TARGET_FILE:tye_animation_manifest>
        $<TARGET_FILE:tye_animation>
        "$<TARGET_FILE:tye_animation>.manifest.json"
    VERBATIM)
tye_register_runtime_module(
    tye_animation "${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary/Animation" ordinary
    PUBLIC_INCLUDE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary/Animation/include"
    BUILD_PUBLIC_INCLUDE_ROOT "${TYE_ANIMATION_BUILD_HEADER_ROOT}"
    ALLOWED_INCLUDE_ROOTS
        ${TYE_MODULE_SDK_BUILD_INCLUDE_ROOTS}
        "${TYE_ANIMATION_BUILD_HEADER_ROOT}"
    ALLOWED_EXTERNAL_CONTRACTS TYE::ModuleSdk)

option(TYE_BUILD_STAGE2_WINDOW_SDL3
    "Build the Stage 2 SDL3 launcher from a reviewed local SDK" OFF)
tye_owned_public_root(
    "${CMAKE_CURRENT_SOURCE_DIR}/modules/launcher/WindowSDL3/include"
    TYE_WINDOW_SDL3_BUILD_HEADER_ROOT)
tye_owned_public_root(
    "${CMAKE_CURRENT_SOURCE_DIR}/modules/core/Render/include"
    TYE_RENDER_BUILD_HEADER_ROOT)
tye_owned_public_root(
    "${CMAKE_CURRENT_SOURCE_DIR}/modules/core/Ecs/include"
    TYE_STAGE2_ECS_BUILD_HEADER_ROOT)
add_library(tye_render_contracts INTERFACE)
add_library(TYE::RenderContracts ALIAS tye_render_contracts)
target_include_directories(tye_render_contracts INTERFACE "${TYE_RENDER_BUILD_HEADER_ROOT}")
target_link_libraries(tye_render_contracts INTERFACE TYE::ModuleSdk)
add_library(tye_ecs_contracts INTERFACE)
add_library(TYE::EcsContracts ALIAS tye_ecs_contracts)
target_include_directories(tye_ecs_contracts INTERFACE "${TYE_STAGE2_ECS_BUILD_HEADER_ROOT}")
target_link_libraries(tye_ecs_contracts INTERFACE
    TYE::ModuleSdk TYE::SystemContracts TYE::WorldContracts)
add_library(tye_window_sdl3 SHARED
    modules/launcher/WindowSDL3/module.cpp
    modules/launcher/WindowSDL3/base/WindowService.cpp
    modules/launcher/WindowSDL3/base/EmbeddedMetalView.mm)
target_link_libraries(tye_window_sdl3 PRIVATE TYE::ModuleSdk)
target_include_directories(tye_window_sdl3 PRIVATE
    "${TYE_WINDOW_SDL3_BUILD_HEADER_ROOT}")
target_compile_features(tye_window_sdl3 PRIVATE cxx_std_20)
target_compile_definitions(tye_window_sdl3 PRIVATE
    TYE_RUNTIME_MODULE_BUILD_ID=1ULL)
set_target_properties(tye_window_sdl3 PROPERTIES
    PREFIX "" OUTPUT_NAME "tye_window_sdl3"
    CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/launcher_modules")
if(APPLE)
    target_link_options(tye_window_sdl3 PRIVATE
        "-Wl,-exported_symbol,_TYE_LoadModuleBootstrap_v1")
endif()
add_executable(tye_window_sdl3_manifest
    tests/fixtures/ModuleManifestAuthorMain.cpp
    modules/launcher/WindowSDL3/base/WindowService.cpp
    modules/launcher/WindowSDL3/base/EmbeddedMetalView.mm)
target_link_libraries(tye_window_sdl3_manifest PRIVATE TYE::ModuleSdk)
if(APPLE)
    target_link_libraries(tye_window_sdl3 PRIVATE TYE::RenderContracts
        "-framework AppKit" "-framework QuartzCore")
    target_link_libraries(tye_window_sdl3_manifest PRIVATE TYE::RenderContracts
        "-framework AppKit" "-framework QuartzCore")
endif()
target_include_directories(tye_window_sdl3_manifest PRIVATE
    "${TYE_WINDOW_SDL3_BUILD_HEADER_ROOT}")
target_compile_features(tye_window_sdl3_manifest PRIVATE cxx_std_20)
target_compile_definitions(tye_window_sdl3_manifest PRIVATE
    TYE_RUNTIME_MODULE_BUILD_ID=1ULL TYE_MANIFEST_GENERATION_POLICY=1
    TYE_MANIFEST_MODULE_SOURCE="${CMAKE_CURRENT_SOURCE_DIR}/modules/launcher/WindowSDL3/module.cpp")
add_dependencies(tye_window_sdl3 tye_window_sdl3_manifest)
set_property(TARGET tye_window_sdl3 APPEND PROPERTY LINK_DEPENDS
    "$<TARGET_FILE:tye_window_sdl3_manifest>")
add_custom_command(TARGET tye_window_sdl3 POST_BUILD
    COMMAND $<TARGET_FILE:tye_window_sdl3_manifest>
        $<TARGET_FILE:tye_window_sdl3>
        "$<TARGET_FILE:tye_window_sdl3>.manifest.json"
        window sdl3
    VERBATIM)
if(TYE_BUILD_STAGE2_WINDOW_SDL3)
    if(NOT APPLE)
        message(FATAL_ERROR "Stage 2 WindowSDL3 currently requires macOS")
    endif()
    find_package(SDL3 3.4.16 EXACT CONFIG REQUIRED)
    target_link_libraries(tye_window_sdl3 PRIVATE SDL3::SDL3)
    target_link_libraries(tye_window_sdl3_manifest PRIVATE SDL3::SDL3)
else()
    set_target_properties(tye_window_sdl3 tye_window_sdl3_manifest PROPERTIES
        EXCLUDE_FROM_ALL TRUE)
endif()
set(_tye_window_platform_libraries)
if(APPLE)
    list(APPEND _tye_window_platform_libraries
        "-framework AppKit" "-framework QuartzCore")
endif()
if(TYE_BUILD_STAGE2_WINDOW_SDL3)
    list(APPEND _tye_window_platform_libraries SDL3::SDL3)
endif()
tye_register_runtime_module(
    tye_window_sdl3
    "${CMAKE_CURRENT_SOURCE_DIR}/modules/launcher/WindowSDL3" launcher
    PUBLIC_INCLUDE_ROOT
        "${CMAKE_CURRENT_SOURCE_DIR}/modules/launcher/WindowSDL3/include"
    BUILD_PUBLIC_INCLUDE_ROOT "${TYE_WINDOW_SDL3_BUILD_HEADER_ROOT}"
    ALLOWED_INCLUDE_ROOTS
        ${TYE_MODULE_SDK_BUILD_INCLUDE_ROOTS}
        "${TYE_WINDOW_SDL3_BUILD_HEADER_ROOT}"
        "${TYE_RENDER_BUILD_HEADER_ROOT}"
    ALLOWED_EXTERNAL_CONTRACTS TYE::ModuleSdk TYE::RenderContracts
    ALLOWED_PLATFORM_LIBRARIES ${_tye_window_platform_libraries})

add_executable(window_pointer_journal_test
    tests/external/Stage2WindowSDL3/PointerJournalTest.cpp)
target_compile_features(window_pointer_journal_test PRIVATE cxx_std_20)
target_include_directories(window_pointer_journal_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/modules/launcher")
target_link_libraries(window_pointer_journal_test PRIVATE TYE::ModuleSdk)
add_test(NAME window_pointer_journal COMMAND window_pointer_journal_test)
set_tests_properties(window_pointer_journal PROPERTIES TIMEOUT 15)

tye_owned_public_root(
    "${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary/Input/include"
    TYE_INPUT_BUILD_HEADER_ROOT)
add_library(tye_input SHARED
    modules/ordinary/Input/module.cpp
    modules/ordinary/Input/base/InputWorld.cpp)
target_link_libraries(tye_input PRIVATE TYE::ModuleSdk)
target_include_directories(tye_input PRIVATE
    "${TYE_INPUT_BUILD_HEADER_ROOT}")
target_compile_features(tye_input PRIVATE cxx_std_20)
target_compile_definitions(tye_input PRIVATE
    TYE_RUNTIME_MODULE_BUILD_ID=1ULL)
set_target_properties(tye_input PROPERTIES
    PREFIX "" OUTPUT_NAME "tye_input"
    CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/modules")
if(APPLE)
    target_link_options(tye_input PRIVATE
        "-Wl,-exported_symbol,_TYE_LoadModuleBootstrap_v1")
endif()
add_executable(tye_input_manifest
    tests/fixtures/ModuleManifestAuthorMain.cpp
    modules/ordinary/Input/base/InputWorld.cpp)
target_link_libraries(tye_input_manifest PRIVATE TYE::ModuleSdk)
target_include_directories(tye_input_manifest PRIVATE
    "${TYE_INPUT_BUILD_HEADER_ROOT}")
target_compile_features(tye_input_manifest PRIVATE cxx_std_20)
target_compile_definitions(tye_input_manifest PRIVATE
    TYE_RUNTIME_MODULE_BUILD_ID=1ULL TYE_MANIFEST_GENERATION_POLICY=0
    TYE_MANIFEST_MODULE_SOURCE="${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary/Input/module.cpp")
add_dependencies(tye_input tye_input_manifest)
set_property(TARGET tye_input APPEND PROPERTY LINK_DEPENDS
    "$<TARGET_FILE:tye_input_manifest>")
add_custom_command(TARGET tye_input POST_BUILD
    COMMAND $<TARGET_FILE:tye_input_manifest>
        $<TARGET_FILE:tye_input>
        "$<TARGET_FILE:tye_input>.manifest.json"
    VERBATIM)
tye_register_runtime_module(
    tye_input "${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary/Input" ordinary
    PUBLIC_INCLUDE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary/Input/include"
    BUILD_PUBLIC_INCLUDE_ROOT "${TYE_INPUT_BUILD_HEADER_ROOT}"
    ALLOWED_INCLUDE_ROOTS
        ${TYE_MODULE_SDK_BUILD_INCLUDE_ROOTS}
        "${TYE_INPUT_BUILD_HEADER_ROOT}"
    ALLOWED_EXTERNAL_CONTRACTS TYE::ModuleSdk)

tye_owned_public_root(
    "${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary/Particles/include"
    TYE_PARTICLES_BUILD_HEADER_ROOT)
add_library(tye_particles SHARED
    modules/ordinary/Particles/module.cpp
    modules/ordinary/Particles/base/ParticlesWorld.cpp)
target_link_libraries(tye_particles PRIVATE TYE::ModuleSdk)
target_include_directories(tye_particles PRIVATE
    "${TYE_PARTICLES_BUILD_HEADER_ROOT}")
target_compile_features(tye_particles PRIVATE cxx_std_20)
target_compile_definitions(tye_particles PRIVATE
    TYE_RUNTIME_MODULE_BUILD_ID=1ULL)
set_target_properties(tye_particles PROPERTIES
    PREFIX "" OUTPUT_NAME "tye_particles"
    CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/modules")
if(APPLE)
    target_link_options(tye_particles PRIVATE
        "-Wl,-exported_symbol,_TYE_LoadModuleBootstrap_v1")
endif()
add_executable(tye_particles_manifest
    tests/fixtures/ModuleManifestAuthorMain.cpp
    modules/ordinary/Particles/base/ParticlesWorld.cpp)
target_link_libraries(tye_particles_manifest PRIVATE TYE::ModuleSdk)
target_include_directories(tye_particles_manifest PRIVATE
    "${TYE_PARTICLES_BUILD_HEADER_ROOT}")
target_compile_features(tye_particles_manifest PRIVATE cxx_std_20)
target_compile_definitions(tye_particles_manifest PRIVATE
    TYE_RUNTIME_MODULE_BUILD_ID=1ULL TYE_MANIFEST_GENERATION_POLICY=0
    TYE_MANIFEST_MODULE_SOURCE="${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary/Particles/module.cpp")
add_dependencies(tye_particles tye_particles_manifest)
set_property(TARGET tye_particles APPEND PROPERTY LINK_DEPENDS
    "$<TARGET_FILE:tye_particles_manifest>")
add_custom_command(TARGET tye_particles POST_BUILD
    COMMAND $<TARGET_FILE:tye_particles_manifest>
        $<TARGET_FILE:tye_particles>
        "$<TARGET_FILE:tye_particles>.manifest.json"
    VERBATIM)
tye_register_runtime_module(
    tye_particles "${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary/Particles" ordinary
    PUBLIC_INCLUDE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary/Particles/include"
    BUILD_PUBLIC_INCLUDE_ROOT "${TYE_PARTICLES_BUILD_HEADER_ROOT}"
    ALLOWED_INCLUDE_ROOTS
        ${TYE_MODULE_SDK_BUILD_INCLUDE_ROOTS}
        "${TYE_PARTICLES_BUILD_HEADER_ROOT}"
    ALLOWED_EXTERNAL_CONTRACTS TYE::ModuleSdk)

add_executable(stage2_particles_test
    tests/external/Stage2Particles/Test.cpp
    modules/ordinary/Particles/base/ParticlesWorld.cpp)
target_compile_features(stage2_particles_test PRIVATE cxx_std_20)
target_include_directories(stage2_particles_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary")
target_link_libraries(stage2_particles_test PRIVATE TYE::ModuleSdk)
add_test(NAME stage2_particles_domain COMMAND stage2_particles_test)
set_tests_properties(stage2_particles_domain PROPERTIES TIMEOUT 15)
add_executable(stage2_particles_module_admission
    tests/external/Stage2Particles/ModuleAdmissionTest.cpp)
target_include_directories(stage2_particles_module_admission PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/engine/source"
    "${CMAKE_CURRENT_SOURCE_DIR}/engine/sdk"
    "${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary")
target_link_libraries(stage2_particles_module_admission PRIVATE
    tye_runtime_control)
add_dependencies(stage2_particles_module_admission tye_particles)
add_test(NAME stage2_particles_module_admission
    COMMAND stage2_particles_module_admission
        $<TARGET_FILE:tye_particles>
        "$<TARGET_FILE:tye_particles>.manifest.json"
        "${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary/Particles/module.json")
set_tests_properties(stage2_particles_module_admission PROPERTIES TIMEOUT 30)

# Stage-two candidate modules are buildable for isolated admission, but no
# default project profile installs them.
include(cmake/dependencies/JoltPhysics.cmake)
include(cmake/dependencies/RmlUi.cmake)
function(tye_add_stage2_candidate_module owner stem domain_source)
    set(module_root "${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary/${owner}")
    if(owner STREQUAL "SceneDocument")
        set(module_root "${CMAKE_CURRENT_SOURCE_DIR}/packages/SceneDocument/Runtime/SceneDocument")
    endif()
    set(test_root "${CMAKE_CURRENT_SOURCE_DIR}/tests/external/Stage2${owner}")
    set(target "tye_${stem}")
    tye_owned_public_root("${module_root}/include" public_root)
    add_library(${target} SHARED
        "${module_root}/module.cpp" "${module_root}/${domain_source}")
    target_link_libraries(${target} PRIVATE TYE::ModuleSdk)
    target_include_directories(${target} PRIVATE "${public_root}")
    target_compile_features(${target} PRIVATE cxx_std_20)
    target_compile_definitions(${target} PRIVATE
        TYE_RUNTIME_MODULE_BUILD_ID=1ULL)
    set_target_properties(${target} PROPERTIES
        PREFIX "" OUTPUT_NAME "${target}"
        CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/modules")
    if(APPLE)
        target_link_options(${target} PRIVATE
            "-Wl,-exported_symbol,_TYE_LoadModuleBootstrap_v1")
    endif()
    add_executable(${target}_manifest
        tests/fixtures/ModuleManifestAuthorMain.cpp
        "${module_root}/${domain_source}")
    target_link_libraries(${target}_manifest PRIVATE TYE::ModuleSdk)
    target_include_directories(${target}_manifest PRIVATE "${public_root}")
    target_compile_features(${target}_manifest PRIVATE cxx_std_20)
    target_compile_definitions(${target}_manifest PRIVATE
        TYE_RUNTIME_MODULE_BUILD_ID=1ULL TYE_MANIFEST_GENERATION_POLICY=0
        TYE_MANIFEST_MODULE_SOURCE="${module_root}/module.cpp")
    add_dependencies(${target} ${target}_manifest)
    set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS
        "$<TARGET_FILE:${target}_manifest>")
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND $<TARGET_FILE:${target}_manifest>
            $<TARGET_FILE:${target}>
            "$<TARGET_FILE:${target}>.manifest.json"
        VERBATIM)
    set(candidate_allowed_roots
        ${TYE_MODULE_SDK_BUILD_INCLUDE_ROOTS} "${public_root}")
    set(candidate_platform_libraries)
    set(candidate_allowed_sources)
    set(candidate_contracts TYE::ModuleSdk)
    if(owner STREQUAL "Physics")
        list(APPEND candidate_allowed_roots "${TYE_JOLT_SOURCE_DIR}")
        list(APPEND candidate_platform_libraries Jolt)
        target_link_libraries(${target} PRIVATE Jolt)
        target_link_libraries(${target}_manifest PRIVATE Jolt)
    elseif(owner STREQUAL "SceneDocument")
        target_link_libraries(${target} PRIVATE TYE::ResourceContracts TYE::ProjectManagerContract)
        target_link_libraries(${target}_manifest PRIVATE TYE::ResourceContracts TYE::ProjectManagerContract)
        list(APPEND candidate_allowed_roots "${TYE_MODULE_SDK_BUILD_HEADER_ROOT}" "${TYE_PROJECT_MANAGER_BUILD_HEADER_ROOT}")
        if(APPLE)
            target_link_options(${target} PRIVATE "-Wl,-exported_symbol,_TYE_GetResourceCatalogV1" "-Wl,-exported_symbol,_TYE_GetResourceImporterV1")
        endif()
        list(APPEND candidate_contracts TYE::ResourceContracts TYE::ProjectManagerContract)
    elseif(owner STREQUAL "Ui")
        target_sources(${target} PRIVATE "${module_root}/base/GameUiWorld.cpp")
        target_sources(${target}_manifest PRIVATE "${module_root}/base/GameUiWorld.cpp")
        target_link_libraries(${target} PRIVATE RmlUi::Core TYE::RenderContracts)
        target_link_libraries(${target}_manifest PRIVATE RmlUi::Core TYE::RenderContracts)
        target_include_directories(${target} PRIVATE "${TYE_UI_GENERATED_DIR}")
        target_include_directories(${target}_manifest PRIVATE "${TYE_UI_GENERATED_DIR}")
        list(APPEND candidate_allowed_roots "${TYE_RMLUI_SOURCE_DIR}/Include" "${TYE_RENDER_BUILD_HEADER_ROOT}" "${TYE_UI_GENERATED_DIR}")
        list(APPEND candidate_platform_libraries RmlUi::Core freetype)
        list(APPEND candidate_contracts TYE::RenderContracts)
    elseif(owner STREQUAL "Audio" AND TARGET SDL3::SDL3)
        list(APPEND candidate_platform_libraries SDL3::SDL3)
        target_link_libraries(${target} PRIVATE SDL3::SDL3)
        target_link_libraries(${target}_manifest PRIVATE SDL3::SDL3)
        target_compile_definitions(${target} PRIVATE TYE_AUDIO_SDL3=1)
        target_compile_definitions(${target}_manifest PRIVATE TYE_AUDIO_SDL3=1)
    endif()
    if(owner STREQUAL "Editor" AND APPLE AND TARGET SDL3::SDL3)
        file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/generated/editor")
        list(APPEND candidate_allowed_roots
            "${TYE_WINDOW_SDL3_BUILD_HEADER_ROOT}"
            "${TYE_RENDER_BUILD_HEADER_ROOT}"
            "${CMAKE_CURRENT_BINARY_DIR}/generated/editor"
            "${_tye_editor_imgui}" "${TYE_EDITOR_WINDOWS_HEADER_ROOT}")
        list(APPEND candidate_platform_libraries SDL3::SDL3
            "-framework Metal" "-framework QuartzCore"
            "-framework Foundation" "-framework AppKit"
            "-framework ImageIO" "-framework CoreGraphics")
        list(APPEND candidate_allowed_sources
            ${_tye_editor_imgui_vendor_sources})
        list(APPEND candidate_contracts TYE::RenderContracts)
    endif()
    tye_register_runtime_module(
        ${target} "${module_root}" ordinary
        PUBLIC_INCLUDE_ROOT "${module_root}/include"
        BUILD_PUBLIC_INCLUDE_ROOT "${public_root}"
        ALLOWED_INCLUDE_ROOTS ${candidate_allowed_roots}
        ALLOWED_EXTERNAL_CONTRACTS ${candidate_contracts}
        ALLOWED_SOURCE_FILES ${candidate_allowed_sources}
        ALLOWED_PLATFORM_LIBRARIES ${candidate_platform_libraries})

    add_executable(stage2_${stem}_test
        "${test_root}/Test.cpp" "${module_root}/${domain_source}")
    target_compile_features(stage2_${stem}_test PRIVATE cxx_std_20)
    target_include_directories(stage2_${stem}_test PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary")
    if(owner STREQUAL "SceneDocument")
        target_include_directories(stage2_${stem}_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/packages/SceneDocument/Runtime")
    endif()
    target_link_libraries(stage2_${stem}_test PRIVATE TYE::ModuleSdk)
    if(owner STREQUAL "Physics")
        target_link_libraries(stage2_${stem}_test PRIVATE Jolt)
    elseif(owner STREQUAL "Audio" AND TARGET SDL3::SDL3)
        target_link_libraries(stage2_${stem}_test PRIVATE SDL3::SDL3)
        target_compile_definitions(stage2_${stem}_test PRIVATE TYE_AUDIO_SDL3=1)
    endif()
    add_test(NAME stage2_${stem}_domain COMMAND stage2_${stem}_test)
    set_tests_properties(stage2_${stem}_domain PROPERTIES TIMEOUT 15)

    add_executable(stage2_${stem}_module_admission
        "${test_root}/ModuleAdmissionTest.cpp")
    target_include_directories(stage2_${stem}_module_admission PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/engine/source"
        "${CMAKE_CURRENT_SOURCE_DIR}/engine/sdk"
        "${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary")
    if(owner STREQUAL "SceneDocument")
        target_include_directories(stage2_${stem}_module_admission PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/packages/SceneDocument/Runtime")
    endif()
    target_link_libraries(stage2_${stem}_module_admission PRIVATE
        tye_runtime_control)
    add_dependencies(stage2_${stem}_module_admission ${target})
    add_test(NAME stage2_${stem}_module_admission
        COMMAND stage2_${stem}_module_admission
            $<TARGET_FILE:${target}>
            "$<TARGET_FILE:${target}>.manifest.json"
            "${module_root}/module.json")
    set_tests_properties(stage2_${stem}_module_admission PROPERTIES
        TIMEOUT 30)
endfunction()

tye_add_stage2_candidate_module(
    SceneDocument scene_document base/SceneDocumentWorld.cpp)
add_executable(stage2_content_text_test tests/external/Stage2SceneDocument/ContentTextTest.cpp)
target_compile_features(stage2_content_text_test PRIVATE cxx_std_20)
target_include_directories(stage2_content_text_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/packages/SceneDocument/Runtime")
target_include_directories(stage2_content_text_test PRIVATE "${TYE_PROJECT_MANAGER_BUILD_HEADER_ROOT}")
target_link_libraries(stage2_content_text_test PRIVATE TYE::ModuleSdk)
add_test(NAME stage2_content_text COMMAND stage2_content_text_test)
set_tests_properties(stage2_content_text PROPERTIES TIMEOUT 15)
add_executable(stage2_world_document_test tests/external/Stage2SceneDocument/WorldDocumentTest.cpp)
target_compile_features(stage2_world_document_test PRIVATE cxx_std_20)
target_include_directories(stage2_world_document_test PRIVATE "${TYE_PROJECT_MANAGER_BUILD_HEADER_ROOT}")
target_link_libraries(stage2_world_document_test PRIVATE TYE::ModuleSdk)
add_test(NAME stage2_world_document COMMAND stage2_world_document_test)
set_tests_properties(stage2_world_document PROPERTIES TIMEOUT 15)
add_executable(data_asset_resource_host_tests tests/integration/DataAssetResourceHostTests.cpp)
add_executable(prefab_composition_tests tests/packages/PrefabCompositionTests.cpp)
target_compile_features(prefab_composition_tests PRIVATE cxx_std_20)
target_link_libraries(prefab_composition_tests PRIVATE TYE::ModuleSdk TYE::ProjectManagerContract)
target_include_directories(prefab_composition_tests PRIVATE "${TYE_RESOURCE_PACKAGE_HEADER_ROOT}" "${CMAKE_CURRENT_SOURCE_DIR}/packages/SceneDocument/Runtime")
add_test(NAME prefab_composition COMMAND prefab_composition_tests)
set_tests_properties(prefab_composition PROPERTIES TIMEOUT 15)
target_compile_features(data_asset_resource_host_tests PRIVATE cxx_std_20)
target_include_directories(data_asset_resource_host_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/engine/source" "${CMAKE_CURRENT_SOURCE_DIR}/packages/SceneDocument/Runtime" "${TYE_PROJECT_MANAGER_BUILD_HEADER_ROOT}")
target_link_libraries(data_asset_resource_host_tests PRIVATE tye_core TYE::ResourceContracts TYE::ProjectManagerContract)
add_dependencies(data_asset_resource_host_tests tye_scene_document)
add_test(NAME data_asset_resource_host COMMAND data_asset_resource_host_tests $<TARGET_FILE:tye_scene_document> "$<TARGET_FILE:tye_scene_document>.manifest.json")
set_tests_properties(data_asset_resource_host PROPERTIES TIMEOUT 30)
tye_add_stage2_candidate_module(
    Physics physics base/PhysicsWorld.cpp)
tye_add_stage2_candidate_module(
    Audio audio base/AudioWorld.cpp)
foreach(_world_service IN ITEMS Physics Audio)
    tye_install_classified_headers("${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary/${_world_service}/include" WorldServices)
endforeach()
tye_install_classified_headers("${CMAKE_CURRENT_SOURCE_DIR}/packages/Wav/Runtime/WAV/include" WorldServices)
install(FILES modules/ordinary/Physics/JOLT-LICENSE.txt modules/ordinary/Audio/THIRD_PARTY_NOTICES.md
    DESTINATION share/licenses/tye-world-services COMPONENT WorldServices)
tye_install_classified_headers("${CMAKE_CURRENT_SOURCE_DIR}/packages/GameUi/Runtime/Ui/include" GameUi)
if(TARGET SDL3::SDL3)
    add_executable(stage2_audio_device_test tests/external/Stage2Audio/DeviceTest.cpp modules/ordinary/Audio/base/AudioWorld.cpp)
    target_compile_features(stage2_audio_device_test PRIVATE cxx_std_20)
    target_include_directories(stage2_audio_device_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary")
    target_link_libraries(stage2_audio_device_test PRIVATE TYE::ModuleSdk SDL3::SDL3)
    target_compile_definitions(stage2_audio_device_test PRIVATE TYE_AUDIO_SDL3=1)
    add_test(NAME stage2_audio_device COMMAND stage2_audio_device_test)
    set_tests_properties(stage2_audio_device PROPERTIES ENVIRONMENT "SDL_AUDIO_DRIVER=dummy" TIMEOUT 10)
    add_test(NAME stage2_audio_device_unavailable COMMAND stage2_audio_device_test --unavailable)
    set_tests_properties(stage2_audio_device_unavailable PROPERTIES ENVIRONMENT "SDL_AUDIO_DRIVER=tye-nonexistent" TIMEOUT 10)
endif()
tye_add_stage2_candidate_module(
    Ui ui base/UiWorld.cpp)
target_link_libraries(stage2_ui_module_admission PRIVATE TYE::RenderContracts)
add_executable(stage2_game_ui_test tests/external/Stage2Ui/GameUiTest.cpp modules/ordinary/Ui/base/GameUiWorld.cpp)
target_compile_features(stage2_game_ui_test PRIVATE cxx_std_20)
target_include_directories(stage2_game_ui_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary")
target_link_libraries(stage2_game_ui_test PRIVATE TYE::ModuleSdk TYE::RenderContracts RmlUi::Core)
target_include_directories(stage2_game_ui_test PRIVATE "${TYE_UI_GENERATED_DIR}")
target_compile_definitions(stage2_game_ui_test PRIVATE TYE_UI_FONT="${TYE_RMLUI_SOURCE_DIR}/Samples/assets/LatoLatin-Regular.ttf")
add_test(NAME stage2_game_ui_documents COMMAND stage2_game_ui_test)
set_tests_properties(stage2_game_ui_documents PROPERTIES TIMEOUT 30)
tye_install_classified_headers("${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary/Ui/include" GameUi)
tye_install_classified_headers("${CMAKE_CURRENT_SOURCE_DIR}/modules/core/Render/include" GameUi)
tye_install_classified_headers("${CMAKE_CURRENT_SOURCE_DIR}/modules/core/Ecs/include" GameUi)
tye_install_classified_headers("${CMAKE_CURRENT_SOURCE_DIR}/modules/launcher/WindowSDL3/include" GameUi)
install(FILES "${TYE_RMLUI_SOURCE_DIR}/LICENSE.txt"
    DESTINATION share/licenses/tye-game-ui RENAME RmlUi-MIT.txt COMPONENT GameUi)
install(FILES "${TYE_RMLUI_SOURCE_DIR}/Include/RmlUi/Core/Containers/LICENSE.txt"
    DESTINATION share/licenses/tye-game-ui RENAME RmlUi-Containers-MIT.txt COMPONENT GameUi)
install(FILES "${TYE_FREETYPE_SOURCE_DIR}/docs/FTL.TXT"
    DESTINATION share/licenses/tye-game-ui RENAME FreeType-FTL.txt COMPONENT GameUi)
install(FILES modules/ordinary/Ui/THIRD_PARTY_NOTICES.md DESTINATION share/licenses/tye-game-ui COMPONENT GameUi)
install(FILES "${TYE_RMLUI_SOURCE_DIR}/Samples/assets/LICENSE.txt"
    DESTINATION share/licenses/tye-game-ui RENAME Lato-OFL.txt COMPONENT GameUi)
tye_owned_public_root(
    "${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary/Editor/include"
    TYE_EDITOR_BUILD_HEADER_ROOT)
tye_owned_public_root(
    "${CMAKE_CURRENT_SOURCE_DIR}/packages/EditorWindows/Runtime/EditorWindows/include"
    TYE_EDITOR_WINDOWS_HEADER_ROOT)
tye_install_classified_headers("${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary/Editor/include" EditorContracts)
set(_tye_editor_imgui
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/editor/stage2_workbench/vendor/imgui")
set(_tye_editor_imgui_vendor_sources
    "${_tye_editor_imgui}/imgui.cpp"
    "${_tye_editor_imgui}/imgui_draw.cpp"
    "${_tye_editor_imgui}/imgui_tables.cpp"
    "${_tye_editor_imgui}/imgui_widgets.cpp"
    "${_tye_editor_imgui}/imgui_impl_sdlgpu3.cpp")
tye_add_stage2_candidate_module(
    Editor editor base/EditorWorld.cpp)
if(APPLE AND TARGET SDL3::SDL3)
    set(_tye_editor_icon_header
        "${CMAKE_CURRENT_BINARY_DIR}/generated/editor/EditorIconData.hpp")
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/generated/editor")
    file(WRITE "${_tye_editor_icon_header}"
        "#pragma once\nnamespace project_icon_data {\n")
    set(_tye_editor_file_icon_dir
        "${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary/Editor/assets/tye-file-icons")
    foreach(_tye_editor_icon folder file texture model text readme audio font script
            material cpp-source cpp-header c-source c-header world)
        set(_tye_editor_icon_path
            "${_tye_editor_file_icon_dir}/${_tye_editor_icon}.png")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
            "${_tye_editor_icon_path}")
        file(READ "${_tye_editor_icon_path}" _tye_editor_icon_hex HEX)
        string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1,"
            _tye_editor_icon_bytes "${_tye_editor_icon_hex}")
        string(REPLACE "-" "_" _tye_editor_icon_symbol "${_tye_editor_icon}")
        file(APPEND "${_tye_editor_icon_header}"
            "inline constexpr unsigned char ${_tye_editor_icon_symbol}[] = {${_tye_editor_icon_bytes}};\n")
    endforeach()
    set(_tye_editor_logo_path
        "${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary/Editor/assets/tye-logo.png")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${_tye_editor_logo_path}")
    file(READ "${_tye_editor_logo_path}" _tye_editor_logo_hex HEX)
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1,"
        _tye_editor_logo_bytes "${_tye_editor_logo_hex}")
    file(APPEND "${_tye_editor_icon_header}"
        "inline constexpr unsigned char tye_logo[] = {${_tye_editor_logo_bytes}};\n")
    set(_tye_editor_app_icon_svg
        "${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary/Editor/assets/tye-app-icon-v4-transparent-keyline.svg")
    set(_tye_editor_app_icon_path
        "${CMAKE_CURRENT_BINARY_DIR}/generated/editor/tye-app-icon.png")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${_tye_editor_app_icon_svg}")
    execute_process(COMMAND /usr/bin/sips -s format png
        "${_tye_editor_app_icon_svg}" --out "${_tye_editor_app_icon_path}"
        OUTPUT_QUIET ERROR_VARIABLE _tye_editor_app_icon_error
        RESULT_VARIABLE _tye_editor_app_icon_result)
    if(NOT _tye_editor_app_icon_result EQUAL 0)
        message(FATAL_ERROR
            "Could not rasterize Editor application icon: ${_tye_editor_app_icon_error}")
    endif()
    file(READ "${_tye_editor_app_icon_path}" _tye_editor_app_icon_hex HEX)
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1,"
        _tye_editor_app_icon_bytes "${_tye_editor_app_icon_hex}")
    file(APPEND "${_tye_editor_icon_header}"
        "inline constexpr unsigned char tye_app_icon[] = {${_tye_editor_app_icon_bytes}};\n")
    file(APPEND "${_tye_editor_icon_header}" "}\n")
    target_compile_definitions(stage2_editor_module_admission PRIVATE
        TYE_EDITOR_LIVE_UI_ENABLED=1)
    target_include_directories(stage2_editor_module_admission PRIVATE
        "${TYE_WINDOW_SDL3_BUILD_HEADER_ROOT}")
    set(_tye_editor_live_sources
        modules/ordinary/Editor/base/EditorUiService.cpp
        modules/ordinary/Editor/base/EditorTheme.cpp
        modules/ordinary/Editor/base/EditorPlatformWindows.cpp
        modules/ordinary/Editor/base/EditorProjectPreview.mm
        modules/ordinary/Editor/base/LiveProjectPreview.cpp
        modules/ordinary/Editor/base/LiveImGuiHost.cpp
        modules/ordinary/Editor/base/EditorTitlebar.mm
        modules/ordinary/Editor/base/ConsolePanelRenderer.cpp
        modules/ordinary/Editor/base/ProjectIconCache.cpp
        modules/ordinary/Editor/base/FileIconPreferences.cpp
        modules/ordinary/Editor/base/FileIconPreferences.mm
        modules/ordinary/Editor/base/FileIconSettingsPanel.cpp
        modules/ordinary/Editor/base/ProjectIconTypes.cpp
        modules/ordinary/Editor/base/ProjectPanelRenderer.cpp
        ${_tye_editor_imgui_vendor_sources})
    add_executable(stage2_editor_project_preview_test
        tests/external/Stage2Editor/ProjectPreviewTest.mm
        modules/ordinary/Editor/base/EditorProjectPreview.mm)
    target_compile_features(stage2_editor_project_preview_test PRIVATE cxx_std_20)
    target_compile_options(stage2_editor_project_preview_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
    target_include_directories(stage2_editor_project_preview_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary")
    target_link_libraries(stage2_editor_project_preview_test PRIVATE
        "-framework Foundation" "-framework ImageIO" "-framework CoreGraphics")
    add_test(NAME stage2_editor_project_preview COMMAND stage2_editor_project_preview_test)
    add_executable(stage2_editor_source_preview_cache_test
        tests/external/Stage2Editor/SourcePreviewCacheTest.cpp
        modules/ordinary/Editor/base/ProjectIconCache.cpp)
    target_compile_features(stage2_editor_source_preview_cache_test PRIVATE cxx_std_20)
    target_compile_options(stage2_editor_source_preview_cache_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
    target_include_directories(stage2_editor_source_preview_cache_test PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/generated/editor"
        "${TYE_EDITOR_BUILD_HEADER_ROOT}")
    target_link_libraries(stage2_editor_source_preview_cache_test PRIVATE
        TYE::RenderContracts SDL3::SDL3 "-framework Foundation" "-framework ImageIO" "-framework CoreGraphics")
    add_test(NAME stage2_editor_source_preview_cache COMMAND stage2_editor_source_preview_cache_test)
    set_tests_properties(stage2_editor_source_preview_cache PROPERTIES TIMEOUT 30 SKIP_RETURN_CODE 77)
    foreach(_tye_editor_target tye_editor tye_editor_manifest)
        target_sources(${_tye_editor_target} PRIVATE ${_tye_editor_live_sources})
        target_compile_definitions(${_tye_editor_target} PRIVATE
            TYE_EDITOR_LIVE_UI_ENABLED=1)
        target_include_directories(${_tye_editor_target} PRIVATE
            "${TYE_EDITOR_WINDOWS_HEADER_ROOT}"
            "${_tye_editor_imgui}"
            "${CMAKE_CURRENT_BINARY_DIR}/generated/editor"
            "${TYE_WINDOW_SDL3_BUILD_HEADER_ROOT}")
        target_link_libraries(${_tye_editor_target} PRIVATE
            TYE::RenderContracts SDL3::SDL3 "-framework Metal" "-framework QuartzCore"
            "-framework Foundation" "-framework AppKit"
            "-framework ImageIO" "-framework CoreGraphics")
    endforeach()
endif()

add_executable(stage2_editor_workspace_script_test
    tests/external/Stage2Editor/WorkspaceEditorScriptTest.cpp
    modules/ordinary/Editor/base/EditorWorld.cpp)
target_compile_features(stage2_editor_workspace_script_test PRIVATE cxx_std_20)
target_include_directories(stage2_editor_workspace_script_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary")
target_link_libraries(stage2_editor_workspace_script_test PRIVATE
    TYE::ModuleSdk)
add_test(NAME stage2_editor_workspace_script
    COMMAND stage2_editor_workspace_script_test)
set_tests_properties(stage2_editor_workspace_script PROPERTIES TIMEOUT 15)

add_executable(stage2_editor_ui_service_test
    tests/external/Stage2Editor/UiServiceTest.cpp
    modules/ordinary/Editor/base/EditorUiService.cpp
    modules/ordinary/Editor/base/ProjectIconTypes.cpp
    modules/ordinary/Editor/base/EditorWorld.cpp)
target_compile_features(stage2_editor_ui_service_test PRIVATE cxx_std_20)
target_include_directories(stage2_editor_ui_service_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary")
target_link_libraries(stage2_editor_ui_service_test PRIVATE TYE::ModuleSdk)
add_test(NAME stage2_editor_ui_service COMMAND stage2_editor_ui_service_test)
set_tests_properties(stage2_editor_ui_service PROPERTIES TIMEOUT 15)

if(APPLE)
    add_executable(stage2_editor_file_icons_test
        tests/external/Stage2Editor/FileIconPreferencesTest.cpp
        modules/ordinary/Editor/base/FileIconPreferences.cpp
        modules/ordinary/Editor/base/FileIconPreferences.mm
        modules/ordinary/Editor/base/ProjectIconTypes.cpp)
    target_compile_features(stage2_editor_file_icons_test PRIVATE cxx_std_20)
    target_include_directories(stage2_editor_file_icons_test PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary")
    target_compile_definitions(stage2_editor_file_icons_test PRIVATE
        TYE_EDITOR_ICON_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary/Editor/assets/tye-file-icons/material.png")
    target_link_libraries(stage2_editor_file_icons_test PRIVATE TYE::ModuleSdk
        "-framework Foundation" "-framework CoreGraphics" "-framework ImageIO")
    add_test(NAME stage2_editor_file_icons COMMAND stage2_editor_file_icons_test)
    set_tests_properties(stage2_editor_file_icons PROPERTIES TIMEOUT 15)
endif()

add_executable(stage2_editor_ui_bridge_test
    tests/external/Stage2Editor/UiBridgeTest.cpp
    tools/editor/stage2_workbench/EditorUiBridge.cpp
    modules/ordinary/Editor/base/EditorWorld.cpp
    modules/ordinary/Ui/base/UiWorld.cpp)
target_compile_features(stage2_editor_ui_bridge_test PRIVATE cxx_std_20)
target_include_directories(stage2_editor_ui_bridge_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary"
    "${CMAKE_CURRENT_SOURCE_DIR}/modules/core"
    "${CMAKE_CURRENT_SOURCE_DIR}/modules/launcher"
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/editor")
target_link_libraries(stage2_editor_ui_bridge_test PRIVATE TYE::ModuleSdk)
add_test(NAME stage2_editor_ui_bridge COMMAND stage2_editor_ui_bridge_test)
set_tests_properties(stage2_editor_ui_bridge PROPERTIES TIMEOUT 15)

if(APPLE AND TARGET SDL3::SDL3)
    set(_tye_workbench_imgui
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/editor/stage2_workbench/vendor/imgui")
    add_executable(stage2_editor_workbench_preview MACOSX_BUNDLE EXCLUDE_FROM_ALL
        tests/external/Stage2Editor/WorkbenchImGuiPreview.mm
        "${_tye_workbench_imgui}/imgui.cpp"
        "${_tye_workbench_imgui}/imgui_draw.cpp"
        "${_tye_workbench_imgui}/imgui_tables.cpp"
        "${_tye_workbench_imgui}/imgui_widgets.cpp"
        "${_tye_workbench_imgui}/imgui_impl_sdl3.cpp"
        "${_tye_workbench_imgui}/imgui_impl_sdlgpu3.cpp")
    target_compile_features(stage2_editor_workbench_preview PRIVATE cxx_std_20)
    target_include_directories(stage2_editor_workbench_preview PRIVATE
        "${_tye_workbench_imgui}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/editor"
        "${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary"
        "${CMAKE_CURRENT_SOURCE_DIR}/modules/launcher"
        "${CMAKE_CURRENT_SOURCE_DIR}/modules/core"
        "${CMAKE_CURRENT_SOURCE_DIR}/engine/source"
        "${CMAKE_CURRENT_SOURCE_DIR}/engine/sdk")
    target_link_libraries(stage2_editor_workbench_preview PRIVATE
        TYE::ModuleSdk SDL3::SDL3
        "-framework Metal" "-framework QuartzCore"
        "-framework Foundation" "-framework AppKit")
    get_target_property(_tye_preview_sdl_binary SDL3::SDL3 IMPORTED_LOCATION)
    get_filename_component(_tye_preview_sdl_framework
        "${_tye_preview_sdl_binary}" DIRECTORY)
    get_filename_component(_tye_preview_sdl_parent
        "${_tye_preview_sdl_framework}" DIRECTORY)
    set_target_properties(stage2_editor_workbench_preview PROPERTIES
        MACOSX_BUNDLE_INFO_PLIST
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/external/Stage2Editor/PreviewInfo.plist.in"
        MACOSX_BUNDLE_GUI_IDENTIFIER "com.tye.stage2.workbench-preview"
        MACOSX_BUNDLE_BUNDLE_NAME "TYE Workbench Preview"
        MACOSX_BUNDLE_BUNDLE_VERSION "1"
        MACOSX_BUNDLE_SHORT_VERSION_STRING "0.1"
        BUILD_RPATH "${_tye_preview_sdl_parent}")
endif()

add_executable(stage2_project_editor_script_test
    tests/external/Stage2Editor/ProjectEditorScriptTest.cpp
    tools/editor/stage2_workbench/ProjectEditorScript.cpp
    modules/ordinary/Editor/base/EditorWorld.cpp)
target_compile_features(stage2_project_editor_script_test PRIVATE cxx_std_20)
target_include_directories(stage2_project_editor_script_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/editor"
    "${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary"
    "${CMAKE_CURRENT_SOURCE_DIR}/engine/source"
    "${CMAKE_CURRENT_SOURCE_DIR}/engine/sdk")
target_link_libraries(stage2_project_editor_script_test PRIVATE TYE::ModuleSdk)
add_test(NAME stage2_project_editor_script
    COMMAND stage2_project_editor_script_test)
set_tests_properties(stage2_project_editor_script PROPERTIES TIMEOUT 15)

add_library(tye_editor_headless_fixture SHARED
    tests/external/Stage2Editor/HeadlessModule.cpp
    modules/ordinary/Editor/base/EditorWorld.cpp)
target_link_libraries(tye_editor_headless_fixture PRIVATE TYE::ModuleSdk)
target_include_directories(tye_editor_headless_fixture PRIVATE
    "${TYE_EDITOR_BUILD_HEADER_ROOT}")
target_compile_features(tye_editor_headless_fixture PRIVATE cxx_std_20)
target_compile_definitions(tye_editor_headless_fixture PRIVATE
    TYE_RUNTIME_MODULE_BUILD_ID=1ULL)
set_target_properties(tye_editor_headless_fixture PROPERTIES
    PREFIX "" OUTPUT_NAME "tye_editor_headless_fixture"
    CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/modules")
if(APPLE)
    target_link_options(tye_editor_headless_fixture PRIVATE
        "-Wl,-exported_symbol,_TYE_LoadModuleBootstrap_v1")
endif()
add_executable(tye_editor_headless_fixture_manifest
    tests/fixtures/ModuleManifestAuthorMain.cpp
    modules/ordinary/Editor/base/EditorWorld.cpp)
target_link_libraries(tye_editor_headless_fixture_manifest PRIVATE TYE::ModuleSdk)
target_include_directories(tye_editor_headless_fixture_manifest PRIVATE
    "${TYE_EDITOR_BUILD_HEADER_ROOT}")
target_compile_features(tye_editor_headless_fixture_manifest PRIVATE cxx_std_20)
target_compile_definitions(tye_editor_headless_fixture_manifest PRIVATE
    TYE_RUNTIME_MODULE_BUILD_ID=1ULL TYE_MANIFEST_GENERATION_POLICY=0
    TYE_MANIFEST_MODULE_SOURCE="${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary/Editor/module.cpp")
add_dependencies(tye_editor_headless_fixture
    tye_editor_headless_fixture_manifest)
set_property(TARGET tye_editor_headless_fixture APPEND PROPERTY LINK_DEPENDS
    "$<TARGET_FILE:tye_editor_headless_fixture_manifest>")
add_custom_command(TARGET tye_editor_headless_fixture POST_BUILD
    COMMAND $<TARGET_FILE:tye_editor_headless_fixture_manifest>
        $<TARGET_FILE:tye_editor_headless_fixture>
        "$<TARGET_FILE:tye_editor_headless_fixture>.manifest.json"
    VERBATIM)

add_executable(stage2_editor_host_install
    tests/external/Stage2Editor/HostInstallTest.cpp)
target_compile_features(stage2_editor_host_install PRIVATE cxx_std_20)
target_include_directories(stage2_editor_host_install PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/engine/source"
    "${CMAKE_CURRENT_SOURCE_DIR}/engine/sdk"
    "${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary")
target_link_libraries(stage2_editor_host_install PRIVATE
    tye_runtime_control)
add_dependencies(stage2_editor_host_install tye_editor_headless_fixture)
add_test(NAME stage2_editor_host_install
    COMMAND stage2_editor_host_install
        "$<TARGET_FILE:tye_editor_headless_fixture>.manifest.json")
set_tests_properties(stage2_editor_host_install PROPERTIES TIMEOUT 30)

add_executable(stage2_candidate_world_install
    tests/external/Stage2CandidateModules/HostInstallTest.cpp)
target_include_directories(stage2_candidate_world_install PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/engine/source"
    "${CMAKE_CURRENT_SOURCE_DIR}/engine/sdk"
    "${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary")
target_link_libraries(stage2_candidate_world_install PRIVATE
    tye_runtime_control TYE::RenderContracts)
add_dependencies(stage2_candidate_world_install
    tye_scene_document tye_physics tye_audio tye_particles tye_ui)
add_test(NAME stage2_candidate_world_install
    COMMAND stage2_candidate_world_install
        "$<TARGET_FILE:tye_scene_document>.manifest.json"
        "$<TARGET_FILE:tye_physics>.manifest.json"
        "$<TARGET_FILE:tye_audio>.manifest.json"
        "$<TARGET_FILE:tye_particles>.manifest.json"
        "$<TARGET_FILE:tye_ui>.manifest.json")
set_tests_properties(stage2_candidate_world_install PROPERTIES TIMEOUT 90)
if(TARGET SDL3::SDL3)
    target_compile_definitions(stage2_candidate_world_install PRIVATE TYE_TEST_AUDIO_DEVICE=1)
    set_tests_properties(stage2_candidate_world_install PROPERTIES ENVIRONMENT "SDL_AUDIO_DRIVER=dummy")
endif()

add_library(tye_stage2_candidate_command SHARED
    tests/external/Stage2CandidateModules/CommandProbeModule.cpp)
target_include_directories(tye_stage2_candidate_command PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/engine/source"
    "${CMAKE_CURRENT_SOURCE_DIR}/engine/sdk"
    "${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary")
target_link_libraries(tye_stage2_candidate_command PRIVATE TYE::ModuleSdk)
target_compile_features(tye_stage2_candidate_command PRIVATE cxx_std_20)
target_compile_definitions(tye_stage2_candidate_command PRIVATE
    TYE_RUNTIME_MODULE_BUILD_ID=1ULL)
set_target_properties(tye_stage2_candidate_command PROPERTIES
    PREFIX "" OUTPUT_NAME "tye_stage2_candidate_command"
    CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/tests")
if(APPLE)
    target_link_options(tye_stage2_candidate_command PRIVATE
        "-Wl,-exported_symbol,_TYE_LoadModuleBootstrap_v1")
endif()
add_executable(tye_stage2_candidate_command_manifest
    tests/fixtures/ModuleManifestAuthorMain.cpp)
target_include_directories(tye_stage2_candidate_command_manifest PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/engine/source"
    "${CMAKE_CURRENT_SOURCE_DIR}/engine/sdk"
    "${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary")
target_link_libraries(tye_stage2_candidate_command_manifest PRIVATE
    TYE::ModuleSdk)
target_compile_features(tye_stage2_candidate_command_manifest PRIVATE cxx_std_20)
target_compile_definitions(tye_stage2_candidate_command_manifest PRIVATE
    TYE_RUNTIME_MODULE_BUILD_ID=1ULL TYE_MANIFEST_GENERATION_POLICY=0
    TYE_MANIFEST_MODULE_SOURCE="${CMAKE_CURRENT_SOURCE_DIR}/tests/external/Stage2CandidateModules/CommandProbeModule.cpp")
add_dependencies(tye_stage2_candidate_command
    tye_stage2_candidate_command_manifest)
set_property(TARGET tye_stage2_candidate_command APPEND PROPERTY LINK_DEPENDS
    "$<TARGET_FILE:tye_stage2_candidate_command_manifest>")
add_custom_command(TARGET tye_stage2_candidate_command POST_BUILD
    COMMAND $<TARGET_FILE:tye_stage2_candidate_command_manifest>
        $<TARGET_FILE:tye_stage2_candidate_command>
        "$<TARGET_FILE:tye_stage2_candidate_command>.manifest.json"
    VERBATIM)

add_executable(stage2_candidate_command_host
    tests/external/Stage2CandidateModules/CommandProbeHostTest.cpp)
target_include_directories(stage2_candidate_command_host PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/engine/source"
    "${CMAKE_CURRENT_SOURCE_DIR}/engine/sdk"
    "${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary")
target_link_libraries(stage2_candidate_command_host PRIVATE
    tye_runtime_control)
add_dependencies(stage2_candidate_command_host
    tye_scene_document tye_physics tye_audio tye_particles tye_ui
    tye_stage2_candidate_command)
add_test(NAME stage2_candidate_command_host
    COMMAND stage2_candidate_command_host
        "$<TARGET_FILE:tye_scene_document>.manifest.json"
        "$<TARGET_FILE:tye_physics>.manifest.json"
        "$<TARGET_FILE:tye_audio>.manifest.json"
        "$<TARGET_FILE:tye_particles>.manifest.json"
        "$<TARGET_FILE:tye_ui>.manifest.json"
        "$<TARGET_FILE:tye_stage2_candidate_command>.manifest.json")
set_tests_properties(stage2_candidate_command_host PROPERTIES TIMEOUT 90)

add_executable(stage2_input_test
    tests/external/Stage2Input/Test.cpp
    modules/ordinary/Input/base/InputWorld.cpp)
target_compile_features(stage2_input_test PRIVATE cxx_std_20)
target_include_directories(stage2_input_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary"
    "${TYE_INPUT_BUILD_HEADER_ROOT}"
    "${TYE_WINDOW_SDL3_BUILD_HEADER_ROOT}")
target_link_libraries(stage2_input_test PRIVATE TYE::ModuleSdk)
add_test(NAME stage2_input_action_frame COMMAND stage2_input_test)
set_tests_properties(stage2_input_action_frame PROPERTIES TIMEOUT 15)

if(TYE_BUILD_STAGE2_WINDOW_SDL3)
    add_executable(stage2_window_sdl3_module_admission
        tests/external/Stage2WindowSDL3/ModuleAdmissionTest.cpp)
    target_include_directories(stage2_window_sdl3_module_admission PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/engine/source"
        "${TYE_WINDOW_SDL3_BUILD_HEADER_ROOT}")
    target_link_libraries(stage2_window_sdl3_module_admission PRIVATE
        tye_runtime_control)
    add_dependencies(stage2_window_sdl3_module_admission tye_window_sdl3)
    add_test(NAME stage2_window_sdl3_module_admission
        COMMAND stage2_window_sdl3_module_admission
            $<TARGET_FILE:tye_window_sdl3>
            "$<TARGET_FILE:tye_window_sdl3>.manifest.json"
            "${CMAKE_CURRENT_SOURCE_DIR}/modules/launcher/WindowSDL3/module.json")
    set_tests_properties(stage2_window_sdl3_module_admission PROPERTIES
        TIMEOUT 30)
    add_dependencies(tye_host tye_default_project_manager tye_window_sdl3
        tye_input tye_input_window)
    add_test(NAME stage2_process_main_window
        COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/external/Stage2ProcessMain/CheckProcessMainWindow.py"
            $<TARGET_FILE:tye_host>
            $<TARGET_FILE:tye_default_project_manager>
            $<TARGET_FILE:tye_window_sdl3>)
    set_tests_properties(stage2_process_main_window PROPERTIES TIMEOUT 30)

    add_executable(stage2_module_admission
        tests/external/Stage2ModuleAdmission/Test.cpp)
    target_include_directories(stage2_module_admission PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/engine/source"
        "${CMAKE_CURRENT_SOURCE_DIR}/engine/sdk")
    target_link_libraries(stage2_module_admission PRIVATE tye_runtime_control TYE::RenderContracts)
    add_dependencies(stage2_module_admission
        tye_render tye_input tye_input_window tye_window_sdl3)
    add_test(NAME stage2_input_render_module_admission
        COMMAND stage2_module_admission
            $<TARGET_FILE:tye_render>
            "$<TARGET_FILE:tye_render>.manifest.json"
            "${CMAKE_CURRENT_SOURCE_DIR}/modules/core/Render/module.json"
            $<TARGET_FILE:tye_input>
            "$<TARGET_FILE:tye_input>.manifest.json"
            "${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary/Input/module.json"
            $<TARGET_FILE:tye_window_sdl3>
            "$<TARGET_FILE:tye_window_sdl3>.manifest.json"
            "${CMAKE_CURRENT_SOURCE_DIR}/modules/launcher/WindowSDL3/module.json"
            $<TARGET_FILE:tye_input_window>
            "$<TARGET_FILE:tye_input_window>.manifest.json"
            "${CMAKE_CURRENT_SOURCE_DIR}/packages/InputWindow/Runtime/InputWindow/module.json")
    set_tests_properties(stage2_input_render_module_admission PROPERTIES
        TIMEOUT 30)
    add_test(NAME stage2_input_default_host
        COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/external/Stage2InputHost/CheckInputHost.py"
            $<TARGET_FILE:tye_host>
            $<TARGET_FILE:tye_default_project_manager>
            $<TARGET_FILE:tye_window_sdl3>
            $<TARGET_FILE:tye_input> $<TARGET_FILE:tye_input_window>)
    set_tests_properties(stage2_input_default_host PROPERTIES TIMEOUT 30)
endif()

if(APPLE)
    tye_owned_public_root(
        "${CMAKE_CURRENT_SOURCE_DIR}/modules/core/Render/include"
        TYE_RENDER_BUILD_HEADER_ROOT)
    set(_tye_render_platform_libraries
        "-framework Metal" "-framework QuartzCore" "-framework CoreGraphics"
        "-framework Foundation")
    add_library(tye_render SHARED
        modules/core/Render/module.cpp
        modules/core/Render/base/AssetResources.cpp
        modules/core/Render/control/SceneRenderer.cpp
        modules/core/Render/Metal/base/PassGraph.cpp
        modules/core/Render/Metal/control/MetalRenderer.mm)
    target_link_libraries(tye_render PRIVATE
        TYE::RenderContracts TYE::ResourceContracts ${_tye_render_platform_libraries})
    target_compile_features(tye_render PRIVATE cxx_std_20)
    target_compile_definitions(tye_render PRIVATE
        TYE_RUNTIME_MODULE_BUILD_ID=1ULL)
    set_target_properties(tye_render PROPERTIES
        PREFIX "" OUTPUT_NAME "tye_render"
        CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/core_modules")
    target_link_options(tye_render PRIVATE
        "-Wl,-exported_symbol,_TYE_LoadModuleBootstrap_v1"
        "-Wl,-exported_symbol,_TYE_GetResourceCatalogV1"
        "-Wl,-exported_symbol,_TYE_GetResourceImporterV1")
    add_executable(tye_render_manifest
        tests/fixtures/ModuleManifestAuthorMain.cpp
        modules/core/Render/base/AssetResources.cpp
        modules/core/Render/control/SceneRenderer.cpp
        modules/core/Render/Metal/base/PassGraph.cpp
        modules/core/Render/Metal/control/MetalRenderer.mm)
    target_link_libraries(tye_render_manifest PRIVATE
        TYE::RenderContracts TYE::ResourceContracts ${_tye_render_platform_libraries})
    target_compile_features(tye_render_manifest PRIVATE cxx_std_20)
    target_compile_definitions(tye_render_manifest PRIVATE
        TYE_RUNTIME_MODULE_BUILD_ID=1ULL TYE_MANIFEST_GENERATION_POLICY=0
        TYE_MANIFEST_MODULE_SOURCE="${CMAKE_CURRENT_SOURCE_DIR}/modules/core/Render/module.cpp")
    add_dependencies(tye_render tye_render_manifest)
    set_property(TARGET tye_render APPEND PROPERTY LINK_DEPENDS
        "$<TARGET_FILE:tye_render_manifest>")
    add_custom_command(TARGET tye_render POST_BUILD
        COMMAND $<TARGET_FILE:tye_render_manifest>
            $<TARGET_FILE:tye_render>
            "$<TARGET_FILE:tye_render>.manifest.json"
        VERBATIM)
    tye_register_runtime_module(
        tye_render "${CMAKE_CURRENT_SOURCE_DIR}/modules/core/Render" core
        PUBLIC_INCLUDE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/modules/core/Render/include"
        BUILD_PUBLIC_INCLUDE_ROOT "${TYE_RENDER_BUILD_HEADER_ROOT}"
        ALLOWED_INCLUDE_ROOTS
            ${TYE_MODULE_SDK_BUILD_INCLUDE_ROOTS}
            "${TYE_RENDER_BUILD_HEADER_ROOT}"
        ALLOWED_EXTERNAL_CONTRACTS TYE::RenderContracts TYE::ResourceContracts
        ALLOWED_PLATFORM_LIBRARIES ${_tye_render_platform_libraries})
endif()

add_subdirectory(packages/Fbx/Runtime/FBX)
add_subdirectory(packages/Wav/Runtime/WAV)
add_executable(stage2_wav_codec_test tests/external/Stage2Audio/WavCodecTest.cpp
    packages/Wav/Runtime/WAV/PcmDataCatalog.cpp packages/Wav/Runtime/WAV/WavResourceImporter.cpp)
target_compile_features(stage2_wav_codec_test PRIVATE cxx_std_20)
target_include_directories(stage2_wav_codec_test PRIVATE "${TYE_RESOURCE_PACKAGE_HEADER_ROOT}")
target_link_libraries(stage2_wav_codec_test PRIVATE TYE::ResourceContracts)
add_test(NAME stage2_wav_codec COMMAND stage2_wav_codec_test)
add_executable(stage2_wav_resource_test tests/external/Stage2Audio/WavResourceTest.cpp
    packages/Wav/Runtime/WAV/PcmDataCatalog.cpp modules/ordinary/Audio/base/AudioWorld.cpp)
target_compile_features(stage2_wav_resource_test PRIVATE cxx_std_20)
target_include_directories(stage2_wav_resource_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/engine/source"
    "${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary" "${TYE_RESOURCE_PACKAGE_HEADER_ROOT}")
target_link_libraries(stage2_wav_resource_test PRIVATE tye_core tye_wav_resource TYE::ResourceContracts)
add_test(NAME stage2_wav_resource COMMAND stage2_wav_resource_test $<TARGET_FILE:tye_wav_resource>)
set_tests_properties(stage2_wav_resource PROPERTIES TIMEOUT 20)
add_executable(tye_render_asset_author tools/editor/RenderAssetAuthor.cpp)
target_compile_features(tye_render_asset_author PRIVATE cxx_std_20)
target_include_directories(tye_render_asset_author PRIVATE "${TYE_RENDER_BUILD_HEADER_ROOT}")
target_link_libraries(tye_render_asset_author PRIVATE TYE::ResourceContracts)
if(APPLE)
    add_subdirectory(packages/Image/Runtime/Image)
    add_executable(render_material_resource_host_tests tests/integration/RenderMaterialResourceHostTests.cpp)
    target_compile_features(render_material_resource_host_tests PRIVATE cxx_std_20)
    target_include_directories(render_material_resource_host_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/engine/source" "${CMAKE_CURRENT_SOURCE_DIR}/modules/core")
    target_link_libraries(render_material_resource_host_tests PRIVATE tye_core TYE::RenderContracts TYE::ResourceContracts)
    add_dependencies(render_material_resource_host_tests tye_render)
    add_test(NAME render_material_resource_host COMMAND render_material_resource_host_tests
        $<TARGET_FILE:tye_render> "$<TARGET_FILE:tye_render>.manifest.json")
    set_tests_properties(render_material_resource_host PROPERTIES TIMEOUT 30)
endif()

include(packages/Fbx/CMakeLists.txt)
include(packages/Wav/CMakeLists.txt)

if(APPLE)
    tye_owned_public_root(
        "${CMAKE_CURRENT_SOURCE_DIR}/packages/Image/Runtime/ImageView/include"
        TYE_IMAGE_VIEW_BUILD_HEADER_ROOT)
    add_library(tye_image_view SHARED
        packages/Image/Runtime/ImageView/module.cpp
        packages/Image/Runtime/ImageView/base/ImageViewCodec.cpp
        packages/Image/Runtime/ImageView/base/ImageCatalogCodec.cpp)
    add_executable(stage2_image_view_codec_test
        tests/external/Stage2ImageResource/ImageViewCodecTest.cpp
        packages/Image/Runtime/ImageView/base/ImageViewCodec.cpp
        packages/Image/Runtime/ImageView/base/ImageCatalogCodec.cpp)
    target_compile_features(stage2_image_view_codec_test PRIVATE cxx_std_20)
    target_include_directories(stage2_image_view_codec_test PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}" "${TYE_RESOURCE_PACKAGE_HEADER_ROOT}"
        "${TYE_IMAGE_VIEW_BUILD_HEADER_ROOT}")
    target_link_libraries(stage2_image_view_codec_test PRIVATE TYE::ModuleSdk TYE::ResourceContracts)
    add_test(NAME stage2_image_view_codec COMMAND stage2_image_view_codec_test)
    target_compile_features(tye_image_view PRIVATE cxx_std_20)
    target_compile_definitions(tye_image_view PRIVATE
        TYE_RUNTIME_MODULE_BUILD_ID=1ULL)
    target_include_directories(tye_image_view PRIVATE
        "${TYE_IMAGE_VIEW_BUILD_HEADER_ROOT}"
        "${TYE_RESOURCE_PACKAGE_HEADER_ROOT}")
    target_link_libraries(tye_image_view PRIVATE
        TYE::ModuleSdk TYE::ResourceContracts)
    set_target_properties(tye_image_view PROPERTIES
        PREFIX "" OUTPUT_NAME "tye_image_view"
        CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/modules")
    target_link_options(tye_image_view PRIVATE
        "-Wl,-exported_symbol,_TYE_LoadModuleBootstrap_v1")
    add_executable(tye_image_view_manifest
        tests/fixtures/ModuleManifestAuthorMain.cpp
        packages/Image/Runtime/ImageView/base/ImageViewCodec.cpp
        packages/Image/Runtime/ImageView/base/ImageCatalogCodec.cpp)
    target_link_libraries(tye_image_view_manifest PRIVATE
        TYE::ModuleSdk TYE::ResourceContracts)
    target_include_directories(tye_image_view_manifest PRIVATE
        "${TYE_IMAGE_VIEW_BUILD_HEADER_ROOT}"
        "${TYE_RESOURCE_PACKAGE_HEADER_ROOT}")
    target_compile_features(tye_image_view_manifest PRIVATE cxx_std_20)
    target_compile_definitions(tye_image_view_manifest PRIVATE
        TYE_RUNTIME_MODULE_BUILD_ID=1ULL TYE_MANIFEST_GENERATION_POLICY=1
        TYE_MANIFEST_MODULE_SOURCE="${CMAKE_CURRENT_SOURCE_DIR}/packages/Image/Runtime/ImageView/module.cpp")
    add_dependencies(tye_image_view tye_image_view_manifest)
    set_property(TARGET tye_image_view APPEND PROPERTY LINK_DEPENDS
        "$<TARGET_FILE:tye_image_view_manifest>")
    add_custom_command(TARGET tye_image_view POST_BUILD
        COMMAND $<TARGET_FILE:tye_image_view_manifest>
            $<TARGET_FILE:tye_image_view>
            "$<TARGET_FILE:tye_image_view>.manifest.json"
            image resource-view texture
        VERBATIM)
    tye_register_runtime_module(
        tye_image_view
        "${CMAKE_CURRENT_SOURCE_DIR}/packages/Image/Runtime/ImageView" ordinary
        PUBLIC_INCLUDE_ROOT
            "${CMAKE_CURRENT_SOURCE_DIR}/packages/Image/Runtime/ImageView/include"
        BUILD_PUBLIC_INCLUDE_ROOT "${TYE_IMAGE_VIEW_BUILD_HEADER_ROOT}"
        ALLOWED_INCLUDE_ROOTS
            ${TYE_MODULE_SDK_BUILD_INCLUDE_ROOTS}
            "${TYE_IMAGE_VIEW_BUILD_HEADER_ROOT}"
            "${TYE_RESOURCE_PACKAGE_HEADER_ROOT}"
        ALLOWED_EXTERNAL_CONTRACTS TYE::ModuleSdk TYE::ResourceContracts)
endif()

option(TYE_BUILD_STAGE2_ECS "Build the Stage 2 production EnTT ECS core module" OFF)
set(TYE_ECS_PROJECT_CATALOG_SOURCE "" CACHE FILEPATH
    "Absolute path to the project ECS component catalog translation unit")
if(TYE_ECS_PROJECT_CATALOG_SOURCE)
    if(NOT IS_ABSOLUTE "${TYE_ECS_PROJECT_CATALOG_SOURCE}" OR
       NOT EXISTS "${TYE_ECS_PROJECT_CATALOG_SOURCE}" OR
       IS_DIRECTORY "${TYE_ECS_PROJECT_CATALOG_SOURCE}" OR
       NOT TYE_ECS_PROJECT_CATALOG_SOURCE MATCHES "\\.(cpp|cc|cxx)$")
        message(FATAL_ERROR
            "TYE_ECS_PROJECT_CATALOG_SOURCE must name an existing absolute C++ source file")
    endif()
    set(_tye_ecs_catalog_source "${TYE_ECS_PROJECT_CATALOG_SOURCE}")
else()
    set(_tye_ecs_catalog_source
        "${CMAKE_CURRENT_SOURCE_DIR}/modules/core/Ecs/base/EcsProjectCatalog.cpp")
endif()
if(TYE_BUILD_STAGE2_ECS)
    if(NOT IS_ABSOLUTE "${TYE_ENTT_INPUT_DIR}" OR
       NOT EXISTS "${TYE_ENTT_INPUT_DIR}/entt.hpp" OR
       NOT EXISTS "${TYE_ENTT_INPUT_DIR}/LICENSE")
        message(FATAL_ERROR "Stage 2 ECS requires reviewed local EnTT 3.15.0 in TYE_ENTT_INPUT_DIR")
    endif()
    file(SHA256 "${TYE_ENTT_INPUT_DIR}/entt.hpp" _tye_stage2_entt_hash)
    file(SHA256 "${TYE_ENTT_INPUT_DIR}/LICENSE" _tye_stage2_entt_license_hash)
    if(NOT _tye_stage2_entt_hash STREQUAL "0c764ba30306173ed0b12b5bee1250541a64a6e2a863bbf25ea1828d2d200a53" OR
       NOT _tye_stage2_entt_license_hash STREQUAL "3e006921bc500b1284f13e5f880b7b5c3654d71f28f7cfab25a4553e343eec5b")
        message(FATAL_ERROR "Stage 2 ECS requires the reviewed local EnTT 3.15.0 inputs")
    endif()
endif()
tye_owned_public_root("${CMAKE_CURRENT_SOURCE_DIR}/modules/core/Ecs/include"
        TYE_STAGE2_ECS_BUILD_HEADER_ROOT)
    # Project catalogs instantiate their own typed pools; the generic ECS
    # implementation is compiled once and reused by project builds.
    add_library(tye_ecs_runtime STATIC
        modules/core/Ecs/control/EcsControl.cpp
        modules/core/Ecs/control/EcsWorld.cpp)
    target_link_libraries(tye_ecs_runtime PUBLIC TYE::EcsContracts)
    target_include_directories(tye_ecs_runtime PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/modules/core/Ecs/base")
    if(TYE_BUILD_STAGE2_ECS)
        target_include_directories(tye_ecs_runtime SYSTEM PRIVATE "${TYE_ENTT_INPUT_DIR}")
    endif()
    target_compile_features(tye_ecs_runtime PRIVATE cxx_std_20)
    set_target_properties(tye_ecs_runtime PROPERTIES POSITION_INDEPENDENT_CODE ON
        CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES
        TYE_RUNTIME_MODULE_APPROVED_SDK_LIBRARY TRUE
        ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/project-sdk/lib")
    if(NOT TYE_BUILD_STAGE2_ECS)
        set_target_properties(tye_ecs_runtime PROPERTIES EXCLUDE_FROM_ALL TRUE)
    endif()
    add_library(tye_ecs SHARED
        modules/core/Ecs/module.cpp
        "${_tye_ecs_catalog_source}")
    target_link_libraries(tye_ecs PRIVATE TYE::EcsContracts tye_ecs_runtime)
    target_include_directories(tye_ecs PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/modules/core/Ecs/base")
    if(TYE_BUILD_STAGE2_ECS)
        target_include_directories(tye_ecs SYSTEM PRIVATE "${TYE_ENTT_INPUT_DIR}")
    endif()
    target_compile_features(tye_ecs PRIVATE cxx_std_20)
    target_compile_definitions(tye_ecs PRIVATE TYE_RUNTIME_MODULE_BUILD_ID=1ULL)
    set_target_properties(tye_ecs PROPERTIES
        PREFIX "" OUTPUT_NAME "tye_ecs"
        CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/core_modules")
    if(APPLE)
        target_link_options(tye_ecs PRIVATE
            "-Wl,-exported_symbol,_TYE_LoadModuleBootstrap_v1")
    endif()
    add_executable(tye_ecs_manifest
        tests/fixtures/ModuleManifestAuthorMain.cpp
        "${_tye_ecs_catalog_source}")
    target_link_libraries(tye_ecs_manifest PRIVATE TYE::EcsContracts tye_ecs_runtime)
    target_include_directories(tye_ecs_manifest PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/modules/core/Ecs/base")
    if(TYE_BUILD_STAGE2_ECS)
        target_include_directories(tye_ecs_manifest SYSTEM PRIVATE "${TYE_ENTT_INPUT_DIR}")
    endif()
    target_compile_definitions(tye_ecs_manifest PRIVATE
        TYE_RUNTIME_MODULE_BUILD_ID=1ULL TYE_MANIFEST_GENERATION_POLICY=0
        TYE_MANIFEST_MODULE_SOURCE="${CMAKE_CURRENT_SOURCE_DIR}/modules/core/Ecs/module.cpp")
    add_dependencies(tye_ecs tye_ecs_manifest)
    set_property(TARGET tye_ecs APPEND PROPERTY LINK_DEPENDS
        "$<TARGET_FILE:tye_ecs_manifest>")
    add_custom_command(TARGET tye_ecs POST_BUILD
        COMMAND $<TARGET_FILE:tye_ecs_manifest>
            $<TARGET_FILE:tye_ecs>
            "$<TARGET_FILE:tye_ecs>.manifest.json"
        VERBATIM)
    if(NOT TYE_BUILD_STAGE2_ECS)
        set_target_properties(tye_ecs tye_ecs_manifest PROPERTIES
            EXCLUDE_FROM_ALL TRUE)
    endif()
    set(_tye_ecs_include_roots
        ${TYE_MODULE_SDK_BUILD_INCLUDE_ROOTS}
        ${TYE_STAGE2_ECS_BUILD_HEADER_ROOT}
        "${CMAKE_CURRENT_SOURCE_DIR}/modules/core/Ecs/base")
    if(TYE_BUILD_STAGE2_ECS)
        list(APPEND _tye_ecs_include_roots "${TYE_ENTT_INPUT_DIR}")
    endif()
    tye_register_runtime_module(
        tye_ecs "${CMAKE_CURRENT_SOURCE_DIR}/modules/core/Ecs" core
        PUBLIC_INCLUDE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/modules/core/Ecs/include"
        BUILD_PUBLIC_INCLUDE_ROOT "${TYE_STAGE2_ECS_BUILD_HEADER_ROOT}"
        ALLOWED_SOURCE_FILES "${_tye_ecs_catalog_source}"
        ALLOWED_INCLUDE_ROOTS ${_tye_ecs_include_roots}
        ALLOWED_EXTERNAL_CONTRACTS TYE::EcsContracts tye_ecs_runtime)
    if(TYE_BUILD_STAGE2_ECS)
        add_executable(stage2_ecs_batch_command_test
            tests/external/Stage2Gameplay/EcsBatchCommandTest.cpp
            tests/external/Stage2Gameplay/EcsJobSurfaceCompile.cpp)
        target_include_directories(stage2_ecs_batch_command_test PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/engine/source")
        target_link_libraries(stage2_ecs_batch_command_test PRIVATE
            tye_core TYE::EcsContracts)
        add_test(NAME stage2_ecs_batch_command
            COMMAND stage2_ecs_batch_command_test)
        add_executable(stage2_ecs_system_host_test
            tests/external/Stage2Gameplay/EcsSystemHostTest.cpp)
        target_include_directories(stage2_ecs_system_host_test PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/engine/source")
        target_link_libraries(stage2_ecs_system_host_test PRIVATE
            tye_core TYE::EcsContracts)
        add_test(NAME stage2_ecs_system_host
            COMMAND stage2_ecs_system_host_test)
        set(_tye_marker_fixture "${CMAKE_CURRENT_SOURCE_DIR}/tests/external/Stage2Ecs")
        set(_tye_marker_generated "${CMAKE_CURRENT_BINARY_DIR}/generated/ecs-markers")
        add_custom_command(
            OUTPUT "${_tye_marker_generated}/ProjectComponents.generated.hpp"
                "${_tye_marker_generated}/ProjectComponentTraits.generated.hpp"
            COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/codegen/generate_component_data.py"
                --manifest "${_tye_marker_fixture}/Markers.manifest.json"
                --lock "${_tye_marker_fixture}/Markers.schema.lock.json"
                --output "${_tye_marker_generated}/ProjectComponents.generated.hpp"
                --traits-output "${_tye_marker_generated}/ProjectComponentTraits.generated.hpp"
                --compiler "${CMAKE_CXX_COMPILER}"
                --source-root "${CMAKE_CURRENT_SOURCE_DIR}"
            DEPENDS tools/codegen/generate_component_data.py tools/codegen/generate_resource_data.py tools/codegen/data_field_model.py
                "${_tye_marker_fixture}/MarkerComponents.hpp"
                "${_tye_marker_fixture}/Markers.manifest.json"
                "${_tye_marker_fixture}/Markers.schema.lock.json"
            VERBATIM)
        add_executable(stage2_ecs_marker_test
            "${_tye_marker_fixture}/MarkerTest.cpp"
            "${_tye_marker_fixture}/MarkerApiCompile.c"
            modules/core/Ecs/control/EcsWorld.cpp
            "${_tye_marker_generated}/ProjectComponents.generated.hpp"
            "${_tye_marker_generated}/ProjectComponentTraits.generated.hpp")
        target_compile_features(stage2_ecs_marker_test PRIVATE cxx_std_20)
        target_link_libraries(stage2_ecs_marker_test PRIVATE tye_core TYE::EcsContracts)
        target_include_directories(stage2_ecs_marker_test PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/modules/core/Ecs/control"
            "${CMAKE_CURRENT_SOURCE_DIR}/modules/core/Ecs/base"
            "${CMAKE_CURRENT_SOURCE_DIR}/engine/source" "${_tye_marker_generated}")
        target_include_directories(stage2_ecs_marker_test SYSTEM PRIVATE "${TYE_ENTT_INPUT_DIR}")
        add_test(NAME stage2_ecs_markers COMMAND stage2_ecs_marker_test)
    endif()

tye_owned_public_root("${CMAKE_CURRENT_SOURCE_DIR}/packages/EcsScript/Runtime/EcsScript/include"
    TYE_ECS_SCRIPT_BUILD_HEADER_ROOT)
add_library(tye_ecs_script SHARED
    packages/EcsScript/Runtime/EcsScript/module.cpp
    packages/EcsScript/Runtime/EcsScript/base/EcsScriptAuthoring.cpp
    packages/EcsScript/Runtime/EcsScript/base/EcsScriptWorld.cpp)
target_link_libraries(tye_ecs_script PRIVATE TYE::ModuleSdk)
if(TARGET tye_ecs_contracts)
    target_link_libraries(tye_ecs_script PRIVATE TYE::EcsContracts)
endif()
target_include_directories(tye_ecs_script PRIVATE
    "${TYE_ECS_SCRIPT_BUILD_HEADER_ROOT}" "${TYE_EDITOR_BUILD_HEADER_ROOT}")
target_compile_features(tye_ecs_script PRIVATE cxx_std_20)
target_compile_definitions(tye_ecs_script PRIVATE
    TYE_RUNTIME_MODULE_BUILD_ID=1ULL)
set_target_properties(tye_ecs_script PROPERTIES
    PREFIX "" OUTPUT_NAME "tye_ecs_script"
    CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/modules")
if(APPLE)
    target_link_options(tye_ecs_script PRIVATE
        "-Wl,-exported_symbol,_TYE_LoadModuleBootstrap_v1")
endif()
add_executable(tye_ecs_script_manifest
    tests/fixtures/ModuleManifestAuthorMain.cpp
    packages/EcsScript/Runtime/EcsScript/base/EcsScriptAuthoring.cpp
    packages/EcsScript/Runtime/EcsScript/base/EcsScriptWorld.cpp)
target_link_libraries(tye_ecs_script_manifest PRIVATE TYE::ModuleSdk)
if(TARGET tye_ecs_contracts)
    target_link_libraries(tye_ecs_script_manifest PRIVATE TYE::EcsContracts)
endif()
target_include_directories(tye_ecs_script_manifest PRIVATE
    "${TYE_ECS_SCRIPT_BUILD_HEADER_ROOT}" "${TYE_EDITOR_BUILD_HEADER_ROOT}")
target_compile_features(tye_ecs_script_manifest PRIVATE cxx_std_20)
target_compile_definitions(tye_ecs_script_manifest PRIVATE
    TYE_RUNTIME_MODULE_BUILD_ID=1ULL TYE_MANIFEST_GENERATION_POLICY=0
    TYE_MANIFEST_MODULE_SOURCE="${CMAKE_CURRENT_SOURCE_DIR}/packages/EcsScript/Runtime/EcsScript/module.cpp")
add_dependencies(tye_ecs_script tye_ecs_script_manifest)
set_property(TARGET tye_ecs_script APPEND PROPERTY LINK_DEPENDS
    "$<TARGET_FILE:tye_ecs_script_manifest>")
add_custom_command(TARGET tye_ecs_script POST_BUILD
    COMMAND $<TARGET_FILE:tye_ecs_script_manifest>
        $<TARGET_FILE:tye_ecs_script>
        "$<TARGET_FILE:tye_ecs_script>.manifest.json"
    VERBATIM)
if(NOT TYE_BUILD_STAGE2_ECS)
    set_target_properties(tye_ecs_script tye_ecs_script_manifest PROPERTIES
        EXCLUDE_FROM_ALL TRUE)
endif()
set(_tye_ecs_script_contracts TYE::ModuleSdk)
set(_tye_ecs_script_include_roots ${TYE_MODULE_SDK_BUILD_INCLUDE_ROOTS} "${TYE_EDITOR_BUILD_HEADER_ROOT}"
    "${TYE_ECS_SCRIPT_BUILD_HEADER_ROOT}")
if(TARGET tye_ecs_contracts)
    list(APPEND _tye_ecs_script_contracts TYE::EcsContracts)
    list(APPEND _tye_ecs_script_include_roots
        "${TYE_STAGE2_ECS_BUILD_HEADER_ROOT}")
endif()
tye_register_runtime_module(
    tye_ecs_script "${CMAKE_CURRENT_SOURCE_DIR}/packages/EcsScript/Runtime/EcsScript" ordinary
    PUBLIC_INCLUDE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/packages/EcsScript/Runtime/EcsScript/include"
    BUILD_PUBLIC_INCLUDE_ROOT "${TYE_ECS_SCRIPT_BUILD_HEADER_ROOT}"
    ALLOWED_INCLUDE_ROOTS ${_tye_ecs_script_include_roots}
    ALLOWED_EXTERNAL_CONTRACTS ${_tye_ecs_script_contracts})

tye_owned_public_root("${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary/Transform/include"
    TYE_TRANSFORM_BUILD_HEADER_ROOT)
set(_tye_trs_layout_check "${CMAKE_CURRENT_BINARY_DIR}/generated/transform-layout.checked")
add_custom_command(OUTPUT "${_tye_trs_layout_check}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/generated"
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/packages/DataContractAuthoring/Source/DataContracts.py"
        --declaration "${CMAKE_CURRENT_SOURCE_DIR}/packages/DataContractAuthoring/Declarations/TransformTrs.hpp"
        --source-root "${CMAKE_CURRENT_SOURCE_DIR}" --compiler "${CMAKE_CXX_COMPILER}"
        --include-directory "${TYE_TRANSFORM_BUILD_HEADER_ROOT}"
        --include-directory "${TYE_MODULE_SDK_BUILD_HEADER_ROOT}"
        --include-directory "${TYE_STAGE2_ECS_BUILD_HEADER_ROOT}"
        --public-include Transform/include/Interface/tye/transform/TransformApi.h
        --catalog-name TransformTrsCatalog
        --check "${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary/Transform/include/Support/tye/transform/TrsDataLayout.generated.hpp"
    COMMAND "${CMAKE_COMMAND}" -E touch "${_tye_trs_layout_check}"
    DEPENDS packages/DataContractAuthoring/Source/DataContracts.py
        packages/DataContractAuthoring/Source/DataDeclaration.hpp
        packages/DataContractAuthoring/Declarations/TransformTrs.hpp
        tools/codegen/tagged_declarations.py tools/codegen/data_field_model.py tools/codegen/generate_resource_data.py
        modules/ordinary/Transform/include/Interface/tye/transform/TransformApi.h
        modules/ordinary/Transform/include/Support/tye/transform/TrsDataLayout.generated.hpp
    VERBATIM)
add_custom_target(tye_transform_data_layout_check DEPENDS "${_tye_trs_layout_check}")
add_library(tye_transform SHARED
    modules/ordinary/Transform/module.cpp
    modules/ordinary/Transform/base/TransformWorld.cpp)
target_link_libraries(tye_transform PRIVATE TYE::ModuleSdk)
target_include_directories(tye_transform PRIVATE
    "${TYE_TRANSFORM_BUILD_HEADER_ROOT}")
target_compile_features(tye_transform PRIVATE cxx_std_20)
target_compile_definitions(tye_transform PRIVATE
    TYE_RUNTIME_MODULE_BUILD_ID=1ULL)
set_target_properties(tye_transform PROPERTIES
    PREFIX "" OUTPUT_NAME "tye_transform"
    CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/modules")
if(APPLE)
    target_link_options(tye_transform PRIVATE
        "-Wl,-exported_symbol,_TYE_LoadModuleBootstrap_v1")
endif()
add_executable(tye_transform_manifest
    tests/fixtures/ModuleManifestAuthorMain.cpp
    modules/ordinary/Transform/base/TransformWorld.cpp)
target_link_libraries(tye_transform_manifest PRIVATE TYE::ModuleSdk)
target_include_directories(tye_transform_manifest PRIVATE
    "${TYE_TRANSFORM_BUILD_HEADER_ROOT}")
target_compile_features(tye_transform_manifest PRIVATE cxx_std_20)
target_compile_definitions(tye_transform_manifest PRIVATE
    TYE_RUNTIME_MODULE_BUILD_ID=1ULL TYE_MANIFEST_GENERATION_POLICY=0
    TYE_MANIFEST_MODULE_SOURCE="${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary/Transform/module.cpp")
add_dependencies(tye_transform tye_transform_manifest)
add_dependencies(tye_transform_manifest tye_transform_data_layout_check)
set_property(TARGET tye_transform APPEND PROPERTY LINK_DEPENDS
    "$<TARGET_FILE:tye_transform_manifest>")
add_custom_command(TARGET tye_transform POST_BUILD
    COMMAND $<TARGET_FILE:tye_transform_manifest>
        $<TARGET_FILE:tye_transform>
        "$<TARGET_FILE:tye_transform>.manifest.json"
    VERBATIM)
if(NOT TYE_BUILD_STAGE2_ECS)
    set_target_properties(tye_transform tye_transform_manifest PROPERTIES
        EXCLUDE_FROM_ALL TRUE)
endif()
tye_register_runtime_module(
    tye_transform "${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary/Transform" ordinary
    PUBLIC_INCLUDE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary/Transform/include"
    BUILD_PUBLIC_INCLUDE_ROOT "${TYE_TRANSFORM_BUILD_HEADER_ROOT}"
    ALLOWED_INCLUDE_ROOTS
        ${TYE_MODULE_SDK_BUILD_INCLUDE_ROOTS}
        "${TYE_TRANSFORM_BUILD_HEADER_ROOT}"
    ALLOWED_EXTERNAL_CONTRACTS TYE::ModuleSdk)

add_executable(trs_data_layout_test tests/external/TrsDataContract/LayoutTest.cpp)
target_compile_features(trs_data_layout_test PRIVATE cxx_std_20)
target_include_directories(trs_data_layout_test PRIVATE "${TYE_TRANSFORM_BUILD_HEADER_ROOT}")
target_link_libraries(trs_data_layout_test PRIVATE TYE::EcsContracts)
add_dependencies(trs_data_layout_test tye_transform_data_layout_check)
add_test(NAME trs_data_layout_contract COMMAND trs_data_layout_test)
add_executable(trs_data_layout_c_test tests/external/TrsDataContract/LayoutTest.c)
target_link_libraries(trs_data_layout_c_test PRIVATE TYE::ModuleContracts)
set_target_properties(trs_data_layout_c_test PROPERTIES C_STANDARD 11 C_EXTENSIONS OFF LINKER_LANGUAGE CXX)
add_test(NAME trs_data_layout_c_contract COMMAND trs_data_layout_c_test)
tye_install_classified_headers("${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary/Transform/include" DataContracts)
tye_install_classified_headers("${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary/Input/include" DataContracts)
tye_install_classified_headers("${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary/Animation/include" DataContracts)
tye_install_classified_headers("${CMAKE_CURRENT_SOURCE_DIR}/modules/core/Ecs/include" DataContracts)

if(TYE_BUILD_STAGE2_ECS)
    function(tye_add_trs_contract_fixture target entry output_dir build_id)
        add_library(${target} SHARED "${entry}" ${ARGN})
        add_executable(${target}_manifest tests/fixtures/ModuleManifestAuthorMain.cpp ${ARGN})
        foreach(_t IN ITEMS ${target} ${target}_manifest)
            target_link_libraries(${_t} PRIVATE TYE::EcsContracts)
            target_compile_features(${_t} PRIVATE cxx_std_20)
            target_include_directories(${_t} PRIVATE "${TYE_TRANSFORM_BUILD_HEADER_ROOT}")
            target_compile_definitions(${_t} PRIVATE TYE_RUNTIME_MODULE_BUILD_ID=${build_id}ULL)
        endforeach()
        target_compile_definitions(${target}_manifest PRIVATE TYE_MANIFEST_GENERATION_POLICY=0
            TYE_MANIFEST_MODULE_SOURCE="${CMAKE_CURRENT_SOURCE_DIR}/${entry}")
        set_target_properties(${target} PROPERTIES PREFIX "" OUTPUT_NAME "${target}"
            CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES
            LIBRARY_OUTPUT_DIRECTORY "${output_dir}")
        foreach(_config Debug Release RelWithDebInfo MinSizeRel)
            string(TOUPPER "${_config}" _upper)
            set_target_properties(${target} PROPERTIES LIBRARY_OUTPUT_DIRECTORY_${_upper} "${output_dir}")
        endforeach()
        if(APPLE)
            target_link_options(${target} PRIVATE "-Wl,-exported_symbol,_TYE_LoadModuleBootstrap_v1")
        endif()
        add_dependencies(${target}_manifest tye_transform_data_layout_check)
        add_dependencies(${target} ${target}_manifest)
        set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS "$<TARGET_FILE:${target}_manifest>")
        add_custom_command(TARGET ${target} POST_BUILD COMMAND $<TARGET_FILE:${target}_manifest>
            $<TARGET_FILE:${target}> "$<TARGET_FILE:${target}>.manifest.json" VERBATIM)
    endfunction()
    foreach(_variant IN ITEMS v1 v2 bad)
        if(_variant STREQUAL v1)
            set(_id 1)
        elseif(_variant STREQUAL v2)
            set(_id 2)
        else()
            set(_id 3)
        endif()
        tye_add_trs_contract_fixture(tye_trs_provider_${_variant}
            tests/external/TrsDataContract/Provider.cpp "${CMAKE_BINARY_DIR}/trs-fixtures/${_variant}" ${_id}
            modules/ordinary/Transform/base/TransformWorld.cpp)
        set_target_properties(tye_trs_provider_${_variant} PROPERTIES OUTPUT_NAME tye_transform_layout_provider)
    endforeach()
    target_compile_definitions(tye_trs_provider_bad PRIVATE TYE_TEST_BAD_TRS_SEMANTICS=1)
    target_compile_definitions(tye_trs_provider_bad_manifest PRIVATE TYE_TEST_BAD_TRS_SEMANTICS=1)
    tye_add_trs_contract_fixture(tye_trs_consumer tests/external/TrsDataContract/Consumer.cpp
        "${CMAKE_BINARY_DIR}/trs-fixtures/consumer" 1)
    foreach(_trs_consumer tye_trs_consumer tye_trs_consumer_manifest)
        target_include_directories(${_trs_consumer} PRIVATE "${TYE_TRANSFORM_ECS_BUILD_HEADER_ROOT}")
    endforeach()
    add_executable(trs_data_layout_host_test tests/external/TrsDataContract/HostTest.cpp)
    target_compile_features(trs_data_layout_host_test PRIVATE cxx_std_20)
    target_include_directories(trs_data_layout_host_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/engine/source" "${TYE_TRANSFORM_BUILD_HEADER_ROOT}")
    target_link_libraries(trs_data_layout_host_test PRIVATE tye_runtime_control TYE::EcsContracts)
    add_dependencies(trs_data_layout_host_test tye_ecs tye_transform_ecs tye_trs_provider_v1 tye_trs_provider_v2 tye_trs_provider_bad tye_trs_consumer)
    add_test(NAME trs_data_layout_host COMMAND trs_data_layout_host_test
        "$<TARGET_FILE:tye_ecs>.manifest.json" $<TARGET_FILE:tye_trs_provider_v1>
        $<TARGET_FILE:tye_trs_provider_v2> $<TARGET_FILE:tye_trs_provider_bad>
        "$<TARGET_FILE:tye_trs_consumer>.manifest.json" "$<TARGET_FILE:tye_transform_ecs>.manifest.json")
    set_tests_properties(trs_data_layout_host PROPERTIES TIMEOUT 45)
endif()

if(TYE_BUILD_STAGE2_ECS)
    add_executable(ecs_generation_exhaustion_tests tests/modules/EcsGenerationExhaustionTests.cpp)
    add_executable(stage2_ecs_authoring_test tests/external/Stage2Ecs/AuthoringTest.cpp)
    target_compile_features(stage2_ecs_authoring_test PRIVATE cxx_std_20)
    target_include_directories(stage2_ecs_authoring_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/modules/core")
    target_include_directories(stage2_ecs_authoring_test SYSTEM PRIVATE "${TYE_ENTT_INPUT_DIR}")
    target_link_libraries(stage2_ecs_authoring_test PRIVATE tye_ecs_runtime TYE::ModuleSdk)
    add_test(NAME stage2_ecs_prepared_authoring COMMAND stage2_ecs_authoring_test)
    set_tests_properties(stage2_ecs_prepared_authoring PROPERTIES TIMEOUT 15)
    add_library(stage2_content_authoring_owners STATIC
        modules/ordinary/Transform/base/TransformWorld.cpp
        packages/EcsScript/Runtime/EcsScript/base/EcsScriptWorld.cpp
        packages/EcsScript/Runtime/EcsScript/base/EcsScriptAuthoring.cpp)
    target_compile_features(stage2_content_authoring_owners PUBLIC cxx_std_20)
    target_include_directories(stage2_content_authoring_owners PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/modules/core" "${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary"
        "${CMAKE_CURRENT_SOURCE_DIR}/packages/EcsScript/Runtime"
        "${CMAKE_CURRENT_SOURCE_DIR}/packages/TransformEcs/Runtime"
        "${CMAKE_CURRENT_SOURCE_DIR}/packages/SceneContent/Runtime"
        "${CMAKE_CURRENT_SOURCE_DIR}/packages/SceneDocument/Runtime"
        "${CMAKE_CURRENT_SOURCE_DIR}/engine/source")
    target_include_directories(stage2_content_authoring_owners SYSTEM PUBLIC "${TYE_ENTT_INPUT_DIR}")
    target_link_libraries(stage2_content_authoring_owners PUBLIC tye_ecs_runtime TYE::ModuleSdk TYE::ProjectManagerContract)
    add_executable(stage2_transform_prepared_authoring_test tests/external/Stage2Transform/AuthoringTest.cpp)
    add_executable(stage2_script_prepared_authoring_test tests/external/Stage2EcsScript/PreparedAuthoringTest.cpp)
    add_executable(stage2_scene_content_test tests/external/Stage2SceneContent/Test.cpp)
    foreach(_content_test transform_prepared_authoring script_prepared_authoring scene_content)
        target_link_libraries(stage2_${_content_test}_test PRIVATE stage2_content_authoring_owners)
        add_test(NAME stage2_${_content_test} COMMAND stage2_${_content_test}_test)
        set_tests_properties(stage2_${_content_test} PROPERTIES TIMEOUT 30)
    endforeach()
    target_compile_features(ecs_generation_exhaustion_tests PRIVATE cxx_std_20)
    target_include_directories(ecs_generation_exhaustion_tests SYSTEM PRIVATE "${TYE_ENTT_INPUT_DIR}")
    target_link_libraries(ecs_generation_exhaustion_tests PRIVATE tye_ecs_runtime TYE::ModuleSdk)
    add_test(NAME ecs_generation_exhaustion COMMAND ecs_generation_exhaustion_tests)

    add_executable(stage2_transform_domain_test
        tests/external/Stage2Transform/Test.cpp modules/ordinary/Transform/base/TransformWorld.cpp)
    target_compile_features(stage2_transform_domain_test PRIVATE cxx_std_20)
    target_include_directories(stage2_transform_domain_test PRIVATE "${TYE_TRANSFORM_BUILD_HEADER_ROOT}")
    target_include_directories(stage2_transform_domain_test SYSTEM PRIVATE "${TYE_ENTT_INPUT_DIR}")
    target_link_libraries(stage2_transform_domain_test PRIVATE tye_ecs_runtime TYE::ModuleSdk)
    add_test(NAME stage2_transform_domain COMMAND stage2_transform_domain_test)

    add_executable(stage2_ecs_graph_test
        tests/external/Stage2EcsScript/GraphTest.cpp)
    target_include_directories(stage2_ecs_graph_test PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/engine/source"
        "${TYE_ECS_SCRIPT_BUILD_HEADER_ROOT}")
    target_link_libraries(stage2_ecs_graph_test PRIVATE
        tye_runtime_control TYE::EcsContracts)
    add_dependencies(stage2_ecs_graph_test tye_ecs tye_ecs_script)
    add_test(NAME stage2_ecs_graph
        COMMAND stage2_ecs_graph_test
            "$<TARGET_FILE:tye_ecs>.manifest.json"
            "$<TARGET_FILE:tye_ecs_script>.manifest.json")
    set_tests_properties(stage2_ecs_graph PROPERTIES
        TIMEOUT 45)
endif()

set(TYE_RUNTIME_MODULE_REGISTRY_FILE
    "${CMAKE_BINARY_DIR}/runtime-module-registry.cmake")

add_library(tye_legacy_project_manager_fixture SHARED
    tests/fixtures/LegacyProjectManagerFixture.cpp)
target_include_directories(tye_legacy_project_manager_fixture PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/engine/source"
    ${TYE_MODULE_SDK_BUILD_INCLUDE_ROOTS})
target_compile_features(tye_legacy_project_manager_fixture PRIVATE cxx_std_20)
add_executable(tye_legacy_project_manager_manifest tests/fixtures/ModuleManifestAuthorMain.cpp)
target_link_libraries(tye_legacy_project_manager_manifest PRIVATE TYE::ModuleSdk)
target_compile_definitions(tye_legacy_project_manager_manifest PRIVATE
    TYE_MANIFEST_GENERATION_POLICY=1
    TYE_MANIFEST_MODULE_SOURCE="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/LegacyProjectManagerFixture.cpp")
add_dependencies(tye_legacy_project_manager_fixture tye_legacy_project_manager_manifest)
set_property(TARGET tye_legacy_project_manager_fixture APPEND PROPERTY LINK_DEPENDS "$<TARGET_FILE:tye_legacy_project_manager_manifest>")
add_custom_command(TARGET tye_legacy_project_manager_fixture POST_BUILD
    COMMAND $<TARGET_FILE:tye_legacy_project_manager_manifest>
        $<TARGET_FILE:tye_legacy_project_manager_fixture>
        "$<TARGET_FILE:tye_legacy_project_manager_fixture>.manifest.json" VERBATIM)
if(CMAKE_CXX_FLAGS MATCHES "-fsanitize")
    target_compile_options(tye_legacy_project_manager_fixture PRIVATE
        -fno-sanitize=all)
    target_link_options(tye_legacy_project_manager_fixture PRIVATE
        -fno-sanitize=all)
endif()
set_target_properties(tye_legacy_project_manager_fixture PROPERTIES
    PREFIX ""
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN YES
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/project_manager")
if(APPLE)
    target_link_options(tye_legacy_project_manager_fixture PRIVATE
        "-Wl,-exported_symbol,_TYE_LoadModuleBootstrap_v1")
endif()

foreach(target
        tye_fake_fbx_resource
        tye_fake_primary_data_catalog
        tye_fake_secondary_data_catalog
        tye_runtime_type_collision_catalog
        tye_stable_type_collision_catalog)
    tye_enable_project_warnings(${target})
endforeach()

file(GLOB start_method_build_files CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/start_methods/*/CMakeLists.txt")
foreach(start_method_build_file IN LISTS start_method_build_files)
    get_filename_component(start_method_directory
        "${start_method_build_file}" DIRECTORY)
    get_filename_component(start_method_name
        "${start_method_directory}" NAME)
    add_subdirectory(
        "${start_method_directory}"
        "dynamic_start_methods/${start_method_name}")
endforeach()

# Freeze the complete runtime-module registry before any test command is
# generated.  Registration after this point is rejected by the layout helper,
# so the generated metadata and per-target DSO arguments cannot become stale.
include(cmake/packages/PackageBundles.cmake)
tye_write_runtime_module_registry("${TYE_RUNTIME_MODULE_REGISTRY_FILE}")
set_property(GLOBAL PROPERTY TYE_RUNTIME_MODULE_REGISTRY_FINALIZED TRUE)
get_property(_tye_runtime_module_registry_count GLOBAL PROPERTY
    TYE_RUNTIME_MODULE_REGISTRY_COUNT)
if(NOT _tye_runtime_module_registry_count)
    set(_tye_runtime_module_registry_count 0)
endif()
set(TYE_RUNTIME_MODULE_LIBRARY_ARGS
    "-DRUNTIME_MODULE_LIBRARY_COUNT=${_tye_runtime_module_registry_count}")
add_custom_target(tye_kernel_boundary_modules)
set(TYE_RUNTIME_MODULE_NM_ARG)
if(DEFINED CMAKE_NM AND NOT "${CMAKE_NM}" STREQUAL "" AND
   NOT "${CMAKE_NM}" MATCHES "-NOTFOUND$" AND EXISTS "${CMAKE_NM}")
    set(TYE_RUNTIME_MODULE_NM_ARG "-DNM=${CMAKE_NM}")
endif()
if(_tye_runtime_module_registry_count GREATER 0)
    foreach(_tye_runtime_module_registry_index RANGE 1
            ${_tye_runtime_module_registry_count})
        get_property(_tye_runtime_module_registry_target GLOBAL PROPERTY
            TYE_RUNTIME_MODULE_${_tye_runtime_module_registry_index}_TARGET)
        get_target_property(_tye_excluded ${_tye_runtime_module_registry_target} EXCLUDE_FROM_ALL)
        if(_tye_excluded)
            # Disabled optional modules retain their source/include checks.
            list(APPEND TYE_RUNTIME_MODULE_LIBRARY_ARGS
                "-DRUNTIME_MODULE_EXCLUDED_${_tye_runtime_module_registry_index}=TRUE")
        else()
            add_dependencies(tye_kernel_boundary_modules ${_tye_runtime_module_registry_target})
        endif()
        list(APPEND TYE_RUNTIME_MODULE_LIBRARY_ARGS
            "-DRUNTIME_MODULE_LIBRARY_${_tye_runtime_module_registry_index}=$<TARGET_FILE:${_tye_runtime_module_registry_target}>")
    endforeach()
endif()

add_executable(scheduler_tests tests/kernel/SchedulerTests.cpp)
target_include_directories(scheduler_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/engine/source"
    "${CMAKE_CURRENT_SOURCE_DIR}/engine/sdk/ModuleSdk/source")
target_link_libraries(scheduler_tests PRIVATE tye_core)
if(MSVC)
    target_compile_options(scheduler_tests PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(scheduler_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME scheduler_persistent_graph COMMAND scheduler_tests)
add_executable(scheduler_scope_capture_tests tests/kernel/SchedulerScopeCaptureTests.cpp)
target_link_libraries(scheduler_scope_capture_tests PRIVATE tye_core tye_kernel_core_only_contracts)
add_test(NAME scheduler_scope_capture COMMAND scheduler_scope_capture_tests)
set_tests_properties(scheduler_scope_capture PROPERTIES TIMEOUT 15)
add_test(NAME world_generation_metadata_lifetime COMMAND scheduler_tests --generation-metadata)
set_tests_properties(world_generation_metadata_lifetime PROPERTIES TIMEOUT 30)
add_test(NAME scheduler_strict_compile COMMAND scheduler_tests --strict-compile)
add_test(NAME scheduler_access_policy_contract COMMAND scheduler_tests --access-policy-contract)
set_tests_properties(scheduler_access_policy_contract PROPERTIES TIMEOUT 15)
add_test(NAME scheduler_host_slot_exhaustion COMMAND scheduler_tests --host-slot-exhaustion)
set_tests_properties(scheduler_host_slot_exhaustion PROPERTIES TIMEOUT 15)
add_test(NAME scheduler_host_identity_exhaustion COMMAND scheduler_tests --host-identity-exhaustion)
set_tests_properties(scheduler_host_identity_exhaustion PROPERTIES TIMEOUT 15)
add_test(NAME scheduler_plan_retirement_reentry COMMAND scheduler_tests --plan-retirement-reentry)
set_tests_properties(scheduler_plan_retirement_reentry PROPERTIES TIMEOUT 15)
add_test(NAME sdk_abi_plan_retirement_reentry COMMAND scheduler_tests --abi-plan-retirement-reentry)
set_tests_properties(sdk_abi_plan_retirement_reentry PROPERTIES TIMEOUT 15)
add_test(NAME world_module_mode_validation COMMAND scheduler_tests --world-module-mode-validation)
set_tests_properties(world_module_mode_validation PROPERTIES TIMEOUT 15)
add_test(NAME scheduler_edge_baseline COMMAND scheduler_tests --edge-baseline)
add_test(NAME scheduler_compiled_diagnostics COMMAND scheduler_tests --compiled-diagnostics)
add_test(NAME scheduler_execution_trace COMMAND scheduler_tests --execution-trace)
foreach(_diagnostic_identity_case graph window worker)
    foreach(_diagnostic_identity_mode parallel strict)
        add_test(NAME diagnostic_identity_${_diagnostic_identity_case}_${_diagnostic_identity_mode}
            COMMAND scheduler_tests --diagnostic-identity ${_diagnostic_identity_case} ${_diagnostic_identity_mode})
        set_tests_properties(diagnostic_identity_${_diagnostic_identity_case}_${_diagnostic_identity_mode}
            PROPERTIES TIMEOUT 15)
    endforeach()
endforeach()
add_executable(epoch_owner_wake_tests tests/kernel/EpochOwnerWakeTests.cpp)
target_compile_features(epoch_owner_wake_tests PRIVATE cxx_std_20)
target_link_libraries(epoch_owner_wake_tests PRIVATE
    tye_executor_internal_contract Threads::Threads)
add_test(NAME executor_epoch_owner_wake COMMAND epoch_owner_wake_tests)
set_tests_properties(executor_epoch_owner_wake PROPERTIES TIMEOUT 10)
add_test(NAME scheduler_compiled_publication COMMAND scheduler_tests --compiled-publication)
set_tests_properties(scheduler_compiled_publication PROPERTIES TIMEOUT 30)
add_test(NAME scheduler_publication_batch_cleanup COMMAND scheduler_tests --publication-batch-cleanup)
set_tests_properties(scheduler_publication_batch_cleanup PROPERTIES TIMEOUT 15)
add_test(NAME async_execution_trace COMMAND async_runtime_tests --execution-trace "${CMAKE_BINARY_DIR}/async-execution-trace")
set_tests_properties(async_execution_trace PROPERTIES TIMEOUT 30 FIXTURES_SETUP execution_diagnostic_async_artifact)
add_test(NAME async_execution_diagnostic_json
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/diagnostics/CheckExecutionDiagnostics.py"
        --input "${CMAKE_BINARY_DIR}/async-execution-trace" --async-trace)
set_tests_properties(async_execution_diagnostic_json PROPERTIES TIMEOUT 10 FIXTURES_REQUIRED execution_diagnostic_async_artifact)
set_tests_properties(scheduler_execution_trace PROPERTIES TIMEOUT 30)
set_tests_properties(scheduler_compiled_diagnostics PROPERTIES TIMEOUT 30)
add_test(NAME scheduler_graph_budget_lifetime COMMAND scheduler_tests --graph-budget-lifetime)
foreach(baseline_variant IN ITEMS reject active)
    foreach(worker_state IN ITEMS contended quiesced)
        add_test(NAME scheduler_initial_budget_${baseline_variant}_${worker_state}
            COMMAND scheduler_tests --initial-budget-interleave ${baseline_variant} ${worker_state})
        set_tests_properties(scheduler_initial_budget_${baseline_variant}_${worker_state}
            PROPERTIES TIMEOUT 30)
    endforeach()
endforeach()
add_test(NAME scheduler_edge_budget COMMAND scheduler_tests --edge-budget)
add_test(NAME scheduler_path_baseline COMMAND scheduler_tests --path-baseline)
add_test(NAME async_path_baseline COMMAND async_runtime_tests --path-baseline)
set_tests_properties(scheduler_path_baseline async_path_baseline PROPERTIES TIMEOUT 30)
set_tests_properties(scheduler_edge_budget PROPERTIES TIMEOUT 30)
set_tests_properties(scheduler_graph_budget_lifetime PROPERTIES TIMEOUT 30)
set_tests_properties(scheduler_edge_baseline PROPERTIES TIMEOUT 30)
set_tests_properties(scheduler_strict_compile PROPERTIES TIMEOUT 30)
add_test(NAME scheduler_strict_execution COMMAND scheduler_tests --strict-execution)
set_tests_properties(scheduler_strict_execution PROPERTIES TIMEOUT 30)
foreach(_executor_identity_case compile prepare publication direct scheduler epoch arena)
    foreach(_executor_identity_mode parallel strict)
        add_test(NAME executor_identity_${_executor_identity_case}_${_executor_identity_mode}
            COMMAND scheduler_tests --identity-boundary ${_executor_identity_case} ${_executor_identity_mode})
        set_tests_properties(executor_identity_${_executor_identity_case}_${_executor_identity_mode}
            PROPERTIES TIMEOUT 15)
    endforeach()
endforeach()
add_test(NAME world_plan_build_diagnostics COMMAND scheduler_tests --plan-build-diagnostics)
set_tests_properties(world_plan_build_diagnostics PROPERTIES TIMEOUT 30)
set_tests_properties(scheduler_persistent_graph PROPERTIES TIMEOUT 30)

add_library(tye_frozen_abi13_async_v1_consumer SHARED
    tests/fixtures/FrozenAbi13AsyncV1Consumer.c)
set_target_properties(tye_frozen_abi13_async_v1_consumer PROPERTIES
    C_VISIBILITY_PRESET hidden)
if(MSVC)
    target_compile_options(tye_frozen_abi13_async_v1_consumer PRIVATE /W4 /WX)
else()
    target_compile_options(tye_frozen_abi13_async_v1_consumer PRIVATE
        -Wall -Wextra -Wpedantic -Werror)
endif()

add_library(tye_work_lifecycle_c_consumer SHARED tests/fixtures/WorkLifecycleConsumer.c)
target_include_directories(tye_work_lifecycle_c_consumer PRIVATE
    "${CMAKE_BINARY_DIR}/real-module-sdk/prefix-b/include")
target_link_libraries(tye_work_lifecycle_c_consumer PRIVATE Threads::Threads)
# The profiles configure C++ sanitizers. Instrument this standalone C consumer
# with the same sanitizer selection without changing the cached profile flags.
separate_arguments(_tye_lifecycle_profile_flags NATIVE_COMMAND "${CMAKE_CXX_FLAGS}")
foreach(_tye_lifecycle_flag IN LISTS _tye_lifecycle_profile_flags)
    if(_tye_lifecycle_flag MATCHES "^-fsanitize=" OR
       _tye_lifecycle_flag MATCHES "^-fno-sanitize-recover=" OR
       _tye_lifecycle_flag STREQUAL "-fno-omit-frame-pointer")
        target_compile_options(tye_work_lifecycle_c_consumer PRIVATE "${_tye_lifecycle_flag}")
        target_link_options(tye_work_lifecycle_c_consumer PRIVATE "${_tye_lifecycle_flag}")
    endif()
endforeach()
if(NOT MSVC)
    target_compile_options(tye_work_lifecycle_c_consumer PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
add_executable(work_lifecycle_c_abi_tests tests/kernel/WorkLifecycleCAbiTests.cpp)
target_include_directories(work_lifecycle_c_abi_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/engine/source" ${TYE_KERNEL_CORE_ONLY_HEADER_ROOTS})
target_link_libraries(work_lifecycle_c_abi_tests PRIVATE tye_core Threads::Threads)
add_dependencies(work_lifecycle_c_abi_tests tye_work_lifecycle_c_consumer)
add_test(NAME work_lifecycle_c_abi COMMAND work_lifecycle_c_abi_tests $<TARGET_FILE:tye_work_lifecycle_c_consumer>)
add_test(NAME work_lifecycle_c_failed_source COMMAND work_lifecycle_c_abi_tests $<TARGET_FILE:tye_work_lifecycle_c_consumer> --failed)
add_test(NAME internal_task_c_cancellation_context COMMAND work_lifecycle_c_abi_tests $<TARGET_FILE:tye_work_lifecycle_c_consumer> --internal-task)
set_tests_properties(internal_task_c_cancellation_context PROPERTIES TIMEOUT 20)
set_tests_properties(work_lifecycle_c_abi work_lifecycle_c_failed_source PROPERTIES TIMEOUT 20)

add_executable(native_library_tests tests/integration/NativeLibraryTests.cpp)
target_include_directories(native_library_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/engine/source")
target_link_libraries(native_library_tests PRIVATE tye_core tye_bootstrapper tye_native_library)
add_dependencies(native_library_tests tye_work_lifecycle_c_consumer)
add_test(NAME native_library_lifetime COMMAND native_library_tests $<TARGET_FILE:tye_work_lifecycle_c_consumer>)
set_tests_properties(native_library_lifetime PROPERTIES TIMEOUT 10)
if(APPLE)
    add_test(NAME module_shadow_cache_facility
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/diagnostics/CheckFatalAllocation.py"
            "$<TARGET_FILE:native_library_tests>" --diagnostic "Host module shadow cache synchronization failed"
            "$<TARGET_FILE:tye_work_lifecycle_c_consumer>" facility)
    set_tests_properties(module_shadow_cache_facility PROPERTIES TIMEOUT 12)
    add_test(NAME module_shadow_cache_normal
        COMMAND native_library_tests "$<TARGET_FILE:tye_work_lifecycle_c_consumer>" cache-normal)
    set_tests_properties(module_shadow_cache_normal PROPERTIES TIMEOUT 15)
endif()

add_executable(result_tests tests/kernel/ResultTests.cpp)
target_link_libraries(result_tests PRIVATE tye_module_sdk)
add_test(NAME fixed_error_recovery COMMAND result_tests)
add_test(NAME exception_boundary_checker
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/diagnostics/CheckExceptionBoundaryTool.py"
        "${CMAKE_CXX_COMPILER}" "${CMAKE_OSX_SYSROOT}")
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    add_test(NAME async_join_exception_boundary
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/diagnostics/CheckExceptionBoundaries.py"
            --compile-commands "${CMAKE_BINARY_DIR}/compile_commands.json"
            --source "${CMAKE_CURRENT_SOURCE_DIR}/engine/source/Executor/AsyncCommandContext.cpp"
            --filter "AsyncCommandContext::Join")
    add_test(NAME async_validator_exception_boundary
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/diagnostics/CheckExceptionBoundaries.py"
            --compile-commands "${CMAKE_BINARY_DIR}/compile_commands.json"
            --source "${CMAKE_CURRENT_SOURCE_DIR}/engine/source/Executor/AsyncCAbiValidation.cpp"
            --filter "AsyncCAbiValidator"
            --reviewed-members "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/ValidatorExceptionMembers.json")
endif()
if(UNIX)
    add_test(NAME fatal_host_allocation_boundary
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/diagnostics/CheckFatalAllocation.py"
            "$<TARGET_FILE:result_tests>")
    add_test(NAME executor_backend_allocation_boundary
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/diagnostics/CheckFatalAllocation.py"
            "$<TARGET_FILE:scheduler_tests>" --backend-fatal-oom)
    set_tests_properties(executor_backend_allocation_boundary PROPERTIES TIMEOUT 12)
    add_test(NAME executor_backend_synchronization_boundary
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/diagnostics/CheckFatalAllocation.py"
            "$<TARGET_FILE:scheduler_tests>" --diagnostic "Host backend synchronization failed" --backend-fatal-sync)
    set_tests_properties(executor_backend_synchronization_boundary PROPERTIES TIMEOUT 12)
endif()

add_executable(async_runtime_tests tests/kernel/AsyncRuntimeTests.cpp)
if(UNIX)
    add_test(NAME async_task_group_facility_c_begin
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/diagnostics/CheckFatalAllocation.py"
            "$<TARGET_FILE:async_runtime_tests>" --diagnostic "Host TaskGroup synchronization failed" --task-group-facility arena)
    set_tests_properties(async_task_group_facility_c_begin PROPERTIES TIMEOUT 12)
    add_test(NAME async_admission_facility_c_begin
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/diagnostics/CheckFatalAllocation.py"
            "$<TARGET_FILE:async_runtime_tests>" --diagnostic "Host async admission synchronization failed" --task-group-facility admission)
    set_tests_properties(async_admission_facility_c_begin PROPERTIES TIMEOUT 12)
    foreach(_extension_query_route command resource codec access)
        add_test(NAME async_extension_short_record_${_extension_query_route}
            COMMAND async_runtime_tests --extension-short-record ${_extension_query_route})
        set_tests_properties(async_extension_short_record_${_extension_query_route} PROPERTIES TIMEOUT 15)
    endforeach()
endif()
add_test(NAME async_c_join_error_noalloc COMMAND async_runtime_tests --e07-runtime-boundary join)
add_test(NAME async_legacy_lane_wakeup COMMAND async_runtime_tests --legacy-lane-wakeup)
set_tests_properties(async_legacy_lane_wakeup PROPERTIES TIMEOUT 15)
foreach(_join_lifecycle success failed cancelled timeout capacity)
    add_test(NAME async_structured_join_${_join_lifecycle}
        COMMAND async_runtime_tests --structured-join-lifecycle ${_join_lifecycle})
    set_tests_properties(async_structured_join_${_join_lifecycle} PROPERTIES TIMEOUT 15)
endforeach()
add_test(NAME async_source_callback_retirement COMMAND async_runtime_tests --source-callback-retirement)
foreach(_join_deadline_path join retirement shutdown)
    foreach(_join_deadline_budget normal signed unsigned)
        add_test(NAME async_join_deadline_${_join_deadline_path}_${_join_deadline_budget}
            COMMAND async_runtime_tests --join-deadline ${_join_deadline_path} ${_join_deadline_budget})
        set_tests_properties(async_join_deadline_${_join_deadline_path}_${_join_deadline_budget} PROPERTIES TIMEOUT 15)
    endforeach()
endforeach()
add_test(NAME async_join_deadline_host_cap COMMAND async_runtime_tests --join-deadline cap unsigned)
set_tests_properties(async_join_deadline_host_cap PROPERTIES TIMEOUT 15)
foreach(_error_validation_case execution work local partition access vector group task claim cancel result bridge)
    add_test(NAME async_c_error_validation_${_error_validation_case}
        COMMAND async_runtime_tests --e07-validation-noalloc ${_error_validation_case})
endforeach()
foreach(_error_runtime_case work local task)
    add_test(NAME async_c_error_boundary_${_error_runtime_case}
        COMMAND async_runtime_tests --e07-runtime-boundary ${_error_runtime_case})
endforeach()
add_test(NAME async_completion_preparation_unwind COMMAND async_runtime_tests --e07-completion-unwind)
foreach(_prepared_completion_failure abort payload owner-oom)
    add_test(NAME async_completion_prepared_${_prepared_completion_failure}
        COMMAND async_runtime_tests --prepared-completion-abort ${_prepared_completion_failure})
    set_tests_properties(async_completion_prepared_${_prepared_completion_failure} PROPERTIES TIMEOUT 15)
endforeach()
foreach(_committed_completion_finish abort commit)
    add_test(NAME async_completion_committed_${_committed_completion_finish}
        COMMAND async_runtime_tests --work-completion-owner quiesce ${_committed_completion_finish})
    set_tests_properties(async_completion_committed_${_committed_completion_finish} PROPERTIES TIMEOUT 15)
endforeach()
add_test(NAME async_result_budget_lifetime COMMAND async_runtime_tests --result-budget-lifetime)
add_test(NAME async_result_borrow_direct_release COMMAND async_runtime_tests --result-direct-release)
set_tests_properties(async_result_budget_lifetime async_result_borrow_direct_release PROPERTIES TIMEOUT 15)
foreach(_trigger_owner_allocation 0 1)
    add_test(NAME async_trigger_owner_unwind_${_trigger_owner_allocation}
        COMMAND async_runtime_tests --trigger-register-owner-return ${_trigger_owner_allocation})
endforeach()
add_library(tye_structured_task_c_consumer SHARED tests/fixtures/StructuredTaskConsumer.c)
target_include_directories(tye_structured_task_c_consumer PRIVATE ${TYE_MODULE_SDK_BUILD_INCLUDE_ROOTS})
set_target_properties(tye_structured_task_c_consumer PROPERTIES C_VISIBILITY_PRESET hidden)
add_dependencies(async_runtime_tests tye_structured_task_c_consumer)
target_compile_definitions(async_runtime_tests PRIVATE
    TYE_STRUCTURED_TASK_C_CONSUMER_PATH="$<TARGET_FILE:tye_structured_task_c_consumer>")
add_test(NAME async_structured_c_private COMMAND async_runtime_tests --structured-c-private)
set_tests_properties(async_structured_c_private PROPERTIES TIMEOUT 20)
add_executable(access_registry_tests tests/kernel/AccessRegistryTests.cpp)
add_dependencies(access_registry_tests tye_structured_task_c_consumer)
target_compile_definitions(access_registry_tests PRIVATE
    TYE_STRUCTURED_TASK_C_CONSUMER_PATH="$<TARGET_FILE:tye_structured_task_c_consumer>")
target_include_directories(access_registry_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/engine/source" ${TYE_KERNEL_CORE_ONLY_HEADER_ROOTS})
target_link_libraries(access_registry_tests PRIVATE tye_core tye_runtime_control)
add_test(NAME access_registry_canonical COMMAND access_registry_tests)
set_tests_properties(access_registry_canonical PROPERTIES TIMEOUT 10)
add_test(NAME access_directory_storage_budget COMMAND access_registry_tests --directory-storage-budget)
set_tests_properties(access_directory_storage_budget PROPERTIES TIMEOUT 15)
add_test(NAME access_backing_storage_budget COMMAND access_registry_tests --backing-storage-budget)
set_tests_properties(access_backing_storage_budget PROPERTIES TIMEOUT 15)
add_test(NAME access_grant_storage_budget COMMAND access_registry_tests --grant-storage-budget)
set_tests_properties(access_grant_storage_budget PROPERTIES TIMEOUT 15)
add_test(NAME access_provider_static_exit COMMAND access_registry_tests --provider-static-exit)
set_tests_properties(access_provider_static_exit PROPERTIES TIMEOUT 10
    PASS_REGULAR_EXPRESSION "provider static route retired")
add_executable(world_object_lifetime_retirement_tests tests/kernel/WorldObjectLifetimeRetirementTests.cpp)
target_include_directories(world_object_lifetime_retirement_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/engine/source")
target_link_libraries(world_object_lifetime_retirement_tests PRIVATE tye_core tye_execution_internal_contract Threads::Threads)
add_test(NAME world_object_lifetime_retirement COMMAND world_object_lifetime_retirement_tests)
set_tests_properties(world_object_lifetime_retirement PROPERTIES TIMEOUT 10)
add_test(NAME world_capability_node_storage_budget COMMAND world_object_lifetime_retirement_tests --capability-node-storage)
set_tests_properties(world_capability_node_storage_budget PROPERTIES TIMEOUT 15)
add_test(NAME world_scope_provider_exhaustion COMMAND world_object_lifetime_retirement_tests --scope-provider-exhaustion)
set_tests_properties(world_scope_provider_exhaustion PROPERTIES TIMEOUT 10)
add_dependencies(async_runtime_tests tye_work_lifecycle_c_consumer)
target_compile_definitions(async_runtime_tests PRIVATE
    TYE_WORK_LIFECYCLE_C_CONSUMER_PATH="$<TARGET_FILE:tye_work_lifecycle_c_consumer>")
target_include_directories(async_runtime_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/engine/source"
    ${TYE_KERNEL_CORE_ONLY_HEADER_ROOTS})
target_link_libraries(async_runtime_tests PRIVATE
    tye_core
    tye_runtime_control
    tye_frozen_abi13_async_v1_consumer
    TBB::tbb
    Threads::Threads)
if(MSVC)
    target_compile_options(async_runtime_tests PRIVATE
        /W4 /permissive- /utf-8)
else()
    target_compile_options(async_runtime_tests PRIVATE
        -Wall -Wextra -Wpedantic)
endif()
add_test(NAME async_runtime_state_machine COMMAND async_runtime_tests)
add_test(NAME async_admission_ledger COMMAND async_runtime_tests --admission-ledger)
add_test(NAME async_admission_reservation_reentry COMMAND async_runtime_tests --reservation-reentry)
set_tests_properties(async_admission_reservation_reentry PROPERTIES TIMEOUT 10)
add_test(NAME async_owned_task_payload COMMAND async_runtime_tests --owned-task-payload)
set_tests_properties(async_owned_task_payload PROPERTIES TIMEOUT 15)
set_tests_properties(async_admission_ledger PROPERTIES TIMEOUT 15)
add_test(NAME async_task_pin_retirement COMMAND async_runtime_tests --task-pin-retirement)
set_tests_properties(async_task_pin_retirement PROPERTIES TIMEOUT 15)
add_test(NAME scheduler_async_retirement_allocation
    COMMAND async_runtime_tests --scheduler-retirement-allocation)
set_tests_properties(scheduler_async_retirement_allocation PROPERTIES TIMEOUT 15)
add_test(NAME world_quiesce_preparation_allocation
    COMMAND async_runtime_tests --world-quiesce-preparation-allocation)
set_tests_properties(world_quiesce_preparation_allocation PROPERTIES TIMEOUT 15)
add_test(NAME async_quiesce_preparation_allocation
    COMMAND async_runtime_tests --quiesce-preparation-allocation)
set_tests_properties(async_quiesce_preparation_allocation PROPERTIES TIMEOUT 15)
add_test(NAME runtime_stop_quiesce_retry
    COMMAND async_runtime_tests --runtime-stop-quiesce-retry)
set_tests_properties(runtime_stop_quiesce_retry PROPERTIES TIMEOUT 15)
add_test(NAME runtime_stop_coordinator_handoff
    COMMAND async_runtime_tests --runtime-stop-coordinator-handoff)
set_tests_properties(runtime_stop_coordinator_handoff PROPERTIES TIMEOUT 15)
add_test(NAME async_partition_scan_reference COMMAND async_runtime_tests
    --partition-scan-reference "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/PartitionScanReference.txt")
set_tests_properties(async_partition_scan_reference PROPERTIES TIMEOUT 15)
set_tests_properties(async_runtime_state_machine PROPERTIES TIMEOUT 15)
add_test(NAME host_failure_diagnostics COMMAND async_runtime_tests --failure-diagnostics)
add_test(NAME task_group_parallelism COMMAND async_runtime_tests --task-parallelism)
set_tests_properties(task_group_parallelism PROPERTIES TIMEOUT 30)
add_test(NAME async_strict_execution COMMAND async_runtime_tests --strict-execution)
set_tests_properties(async_strict_execution PROPERTIES TIMEOUT 30)
set_tests_properties(host_failure_diagnostics PROPERTIES TIMEOUT 20)
add_test(NAME async_retained_static_fallback
    COMMAND async_runtime_tests --retained-static-fallback)
set_tests_properties(async_retained_static_fallback PROPERTIES TIMEOUT 5)

add_executable(scheduler_ownership_tests
    tests/kernel/SchedulerOwnershipTests.cpp)
target_include_directories(scheduler_ownership_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/engine/source")
target_link_libraries(scheduler_ownership_tests PRIVATE tye_core)
if(MSVC)
    target_compile_options(scheduler_ownership_tests PRIVATE
        /W4 /permissive- /utf-8)
else()
    target_compile_options(scheduler_ownership_tests PRIVATE
        -Wall -Wextra -Wpedantic)
endif()
add_test(NAME scheduler_publication_ownership
    COMMAND scheduler_ownership_tests)
set_tests_properties(scheduler_publication_ownership PROPERTIES TIMEOUT 10)
add_test(NAME scheduler_cold_start_lock_regression COMMAND scheduler_ownership_tests --cold-start-lock)
set_tests_properties(scheduler_cold_start_lock_regression PROPERTIES TIMEOUT 15)
add_test(NAME scheduler_boundary_lock_contention COMMAND scheduler_ownership_tests --boundary-lock)
set_tests_properties(scheduler_boundary_lock_contention PROPERTIES TIMEOUT 10)

add_executable(event_log_tests
    tests/diagnostics/EventLogTests.cpp)
target_include_directories(event_log_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/engine/source"
    ${TYE_MODULE_SDK_BUILD_INCLUDE_ROOTS})
target_link_libraries(event_log_tests PRIVATE tye_core Threads::Threads)
add_test(NAME common_event_log_bounded
    COMMAND event_log_tests)
set_tests_properties(common_event_log_bounded PROPERTIES TIMEOUT 10)

add_executable(generational_slot_map_tests tests/kernel/GenerationalSlotMapTests.cpp)
target_link_libraries(generational_slot_map_tests PRIVATE tye_core)
add_test(NAME common_generational_slot_map COMMAND generational_slot_map_tests)
set_tests_properties(common_generational_slot_map PROPERTIES TIMEOUT 10)

add_executable(work_lifecycle_tests tests/kernel/WorkLifecycleTests.cpp)
target_link_libraries(work_lifecycle_tests PRIVATE tye_core Threads::Threads)
add_test(NAME common_work_lifecycle COMMAND work_lifecycle_tests)
set_tests_properties(common_work_lifecycle PROPERTIES TIMEOUT 10)

add_executable(budget_ledger_tests
    tests/kernel/BudgetLedgerTests.cpp)
target_include_directories(budget_ledger_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/engine/source"
    ${TYE_MODULE_SDK_BUILD_INCLUDE_ROOTS})
target_link_libraries(budget_ledger_tests PRIVATE tye_core Threads::Threads)
add_test(NAME common_budget_ledger
    COMMAND budget_ledger_tests)
set_tests_properties(common_budget_ledger PROPERTIES TIMEOUT 10)
if(UNIX)
    foreach(_budget_sync_route reserve resize reset snapshot cabi)
        add_test(NAME budget_facility_failure_${_budget_sync_route}
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/diagnostics/CheckFatalAllocation.py"
                "$<TARGET_FILE:budget_ledger_tests>" --diagnostic "Host budget synchronization failed"
                --fatal-budget-sync ${_budget_sync_route})
        set_tests_properties(budget_facility_failure_${_budget_sync_route} PROPERTIES TIMEOUT 12)
    endforeach()
endif()

add_executable(diagnostic_tests tests/diagnostics/DiagnosticTests.cpp)
target_include_directories(diagnostic_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/engine/source"
    ${TYE_MODULE_SDK_BUILD_INCLUDE_ROOTS})
target_compile_features(diagnostic_tests PRIVATE cxx_std_20)
target_link_libraries(diagnostic_tests PRIVATE tye_core)
if(MSVC)
    target_compile_options(diagnostic_tests PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(diagnostic_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME common_trusted_diagnostics COMMAND diagnostic_tests)
set_tests_properties(common_trusted_diagnostics PROPERTIES TIMEOUT 10)
if(UNIX)
    foreach(_diagnostic_sync_route kernel critical cabi read stats)
        add_test(NAME diagnostic_facility_failure_${_diagnostic_sync_route}
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/diagnostics/CheckFatalAllocation.py"
                "$<TARGET_FILE:diagnostic_tests>" --diagnostic "Host diagnostic synchronization failed"
                --fatal-diagnostic-lock ${_diagnostic_sync_route})
        set_tests_properties(diagnostic_facility_failure_${_diagnostic_sync_route} PROPERTIES TIMEOUT 12)
    endforeach()
endif()

# The smoke gate uses broad ceilings to catch broken measurement or major
# regressions without treating workstation noise as a release benchmark.
add_executable(system_host_benchmark
    tests/benchmarks/SystemHostBenchmark.cpp)
target_include_directories(system_host_benchmark PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/engine/source"
    "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(system_host_benchmark PRIVATE tye_core TBB::tbb)
find_package(Git QUIET)
set(_tye_benchmark_metadata_header
    "${CMAKE_CURRENT_BINARY_DIR}/generated/SystemHostBenchmarkBuildMetadata.hpp")
add_custom_target(system_host_benchmark_metadata
    COMMAND "${CMAKE_COMMAND}"
        -DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}
        -DOUTPUT_FILE=${_tye_benchmark_metadata_header}
        -DGIT_EXECUTABLE=${GIT_EXECUTABLE}
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/kernel/GenerateSystemHostBenchmarkMetadata.cmake"
    BYPRODUCTS "${_tye_benchmark_metadata_header}"
    VERBATIM)
add_dependencies(system_host_benchmark system_host_benchmark_metadata)
target_compile_definitions(system_host_benchmark PRIVATE
    "TYE_BENCHMARK_BUILD_CONFIG=\"$<CONFIG>\""
    "TYE_BENCHMARK_COMPILER_ID=\"${CMAKE_CXX_COMPILER_ID}\""
    "TYE_BENCHMARK_COMPILER_VERSION=\"${CMAKE_CXX_COMPILER_VERSION}\"")
if(MSVC)
    target_compile_options(system_host_benchmark PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(system_host_benchmark PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME system_host_benchmark_smoke
    COMMAND "${CMAKE_COMMAND}"
        -DBENCHMARK=$<TARGET_FILE:system_host_benchmark>
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/benchmarks/CheckSystemHostBenchmark.cmake")
set_tests_properties(system_host_benchmark_smoke PROPERTIES
    TIMEOUT 60)
add_test(NAME system_host_benchmark_cli
    COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/benchmarks/CheckSystemHostBenchmarkCli.py"
        $<TARGET_FILE:system_host_benchmark>)
set_tests_properties(system_host_benchmark_cli PROPERTIES TIMEOUT 60)
if(Git_FOUND)
    add_test(NAME sdk_path_case_collisions
        COMMAND "${CMAKE_COMMAND}"
            -DGIT_EXECUTABLE=${GIT_EXECUTABLE}
            -DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}
            -DMODULE_SDK_ROOT=${TYE_MODULE_SDK_HEADER_ROOT}
            -DMATH_SDK_ROOT=${TYE_MATH_HEADER_ROOT}
            -DRESOURCE_CONTRACT_ROOT=${TYE_RESOURCE_CONTRACT_HEADER_ROOT}
            -DPROJECT_MANAGER_CONTRACT_ROOT=${TYE_PROJECT_MANAGER_CONTRACT_HEADER_ROOT}
            -DMODULE_MANAGER_CONTRACT_ROOT=${TYE_MODULE_MANAGER_CONTRACT_HEADER_ROOT}
            -DSCHEDULER_CONTRACT_ROOT=${TYE_SCHEDULER_CONTRACT_HEADER_ROOT}
            -DWORLD_MANAGER_CONTRACT_ROOT=${TYE_WORLD_MANAGER_CONTRACT_HEADER_ROOT}
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/kernel/CheckPathCaseCollisions.cmake")
endif()
add_test(NAME scheduler_onetbb_include_boundary
    COMMAND "${CMAKE_COMMAND}"
        -DCOMPILE_COMMANDS=${CMAKE_BINARY_DIR}/compile_commands.json
        -DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/kernel/CheckOneTbbBoundary.cmake")
if(UNIX AND CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU" AND CMAKE_NM)
    add_test(NAME kernel_private_symbol_visibility
        COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/kernel/CheckKernelPrivateSymbolVisibility.py"
            "${CMAKE_BINARY_DIR}/compile_commands.json"
            "$<TARGET_FILE:tye_default_start_method>"
            "${CMAKE_SYSTEM_NAME}" "${CMAKE_NM}")
    set_tests_properties(kernel_private_symbol_visibility PROPERTIES TIMEOUT 30)
endif()
add_test(NAME scheduler_executor_scope_boundary
    COMMAND "${CMAKE_COMMAND}"
        -DEXECUTOR_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}/engine/source/Executor
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/kernel/CheckExecutorScopeBoundary.cmake")
add_test(NAME scheduler_kernel_dependency_boundary
    COMMAND "${CMAKE_COMMAND}"
        -DSCHEDULER_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}/engine/source/Scheduler
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/kernel/CheckSchedulerKernelBoundary.cmake")
add_test(NAME kernel_subsystem_dependency_boundaries
    COMMAND "${CMAKE_COMMAND}"
        -DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}
        -DCOMPILE_COMMANDS=${CMAKE_BINARY_DIR}/compile_commands.json
        -DMODULE_SDK_BUILD_ROOT=${TYE_MODULE_SDK_BUILD_HEADER_ROOT}
        -DPROJECT_CONTRACT_BUILD_ROOT=${TYE_PROJECT_MANAGER_BUILD_HEADER_ROOT}
        -DTBB_SOURCE_ROOT=${TYE_ONETBB_SOURCE_DIR}
        -DTARGET_REGISTRY=${TYE_KERNEL_TARGET_REGISTRY}
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/kernel/CheckKernelSubsystemBoundaries.cmake")
add_test(NAME header_owner_access_boundaries
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/kernel/CheckHeaderOwnership.py"
        --source-root "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME header_owner_access_rejection
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/kernel/HeaderOwnershipTests.py")
add_test(NAME owned_header_facade_inventory
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/kernel/CheckOwnedHeaderFacades.py"
        --source-root "${CMAKE_CURRENT_SOURCE_DIR}" --build-root "${CMAKE_BINARY_DIR}")
add_test(NAME kernel_subsystem_boundary_rejection
    COMMAND "${CMAKE_COMMAND}"
        -DCMAKE_COMMAND_PATH=${CMAKE_COMMAND}
        -DCHECKER=${CMAKE_CURRENT_SOURCE_DIR}/tests/kernel/CheckKernelSubsystemBoundaries.cmake
        -DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}
        -DTEST_ROOT=${CMAKE_BINARY_DIR}/Testing/Tmp/kernel-boundary-rejection
        -DMODULE_SDK_BUILD_ROOT=${TYE_MODULE_SDK_BUILD_HEADER_ROOT}
        -DTARGET_REGISTRY=${TYE_KERNEL_TARGET_REGISTRY}
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/kernel/CheckKernelSubsystemBoundaryRejection.cmake")

function(add_runtime_module_fixture target value build_id)
    add_library(${target} SHARED
        tests/fixtures/RuntimeModuleFixture.cpp)
    target_link_libraries(${target} PRIVATE TYE::ModuleSdk)
    target_include_directories(${target} PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        ${TYE_MODULE_SDK_BUILD_INCLUDE_ROOTS})
    target_compile_features(${target} PRIVATE cxx_std_20)
    target_compile_definitions(${target} PRIVATE
        TYE_RUNTIME_FIXTURE_VALUE=${value}
        TYE_RUNTIME_MODULE_BUILD_ID=${build_id})
    add_executable(${target}_manifest tests/fixtures/RuntimeModuleFixtureManifest.cpp)
    target_compile_definitions(${target}_manifest PRIVATE
        "$<TARGET_PROPERTY:${target},COMPILE_DEFINITIONS>")
    target_include_directories(${target}_manifest PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}" ${TYE_MODULE_SDK_BUILD_INCLUDE_ROOTS})
    target_link_libraries(${target}_manifest PRIVATE TYE::ModuleSdk)
    add_dependencies(${target} ${target}_manifest)
    set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS "$<TARGET_FILE:${target}_manifest>")
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND $<TARGET_FILE:${target}_manifest>
            $<TARGET_FILE:${target}> "$<TARGET_FILE:${target}>.manifest.json"
        VERBATIM)
    set_target_properties(${target} PROPERTIES
        PREFIX ""
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN YES
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/module_fixtures"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/module_fixtures")
    if(APPLE)
        target_link_options(${target} PRIVATE
            "-Wl,-exported_symbol,_TYE_LoadModuleBootstrap_v1")
    endif()
endfunction()

add_runtime_module_fixture(tye_runtime_module_fixture_v1 1 101)
add_runtime_module_fixture(tye_runtime_module_fixture_v2 2 202)
add_runtime_module_fixture(tye_runtime_module_fixture_grant 1 203)
target_compile_definitions(tye_runtime_module_fixture_grant PRIVATE TYE_RUNTIME_FIXTURE_GRANT=1)
add_runtime_module_fixture(tye_runtime_module_fixture_other 3 303)
target_compile_definitions(tye_runtime_module_fixture_other PRIVATE
    TYE_RUNTIME_FIXTURE_ID="test.runtime.fixture.other"
    TYE_RUNTIME_FIXTURE_NO_CAPABILITY=1)
add_runtime_module_fixture(tye_runtime_module_fixture_isolated_v1 1 401)
target_compile_definitions(tye_runtime_module_fixture_isolated_v1 PRIVATE
    TYE_RUNTIME_FIXTURE_ID="test.runtime.fixture.isolated"
    TYE_RUNTIME_FIXTURE_NO_CAPABILITY=1)
add_runtime_module_fixture(tye_runtime_module_fixture_isolated_v2 2 402)
target_compile_definitions(tye_runtime_module_fixture_isolated_v2 PRIVATE
    TYE_RUNTIME_FIXTURE_ID="test.runtime.fixture.isolated"
    TYE_RUNTIME_FIXTURE_NO_CAPABILITY=1)
add_runtime_module_fixture(tye_runtime_module_fixture_control_v1 1 501)
target_compile_definitions(tye_runtime_module_fixture_control_v1 PRIVATE
    TYE_RUNTIME_FIXTURE_ID="test.runtime.fixture.control"
    TYE_RUNTIME_FIXTURE_TYPED_CONTROL=1
    TYE_RUNTIME_FIXTURE_NO_CAPABILITY=1)
add_runtime_module_fixture(tye_runtime_module_fixture_control_v2 2 502)
target_compile_definitions(tye_runtime_module_fixture_control_v2 PRIVATE
    TYE_RUNTIME_FIXTURE_ID="test.runtime.fixture.control"
    TYE_RUNTIME_FIXTURE_TYPED_CONTROL=1
    TYE_RUNTIME_FIXTURE_NO_CAPABILITY=1)
add_runtime_module_fixture(tye_runtime_module_fixture_malformed 1 601)
target_compile_definitions(tye_runtime_module_fixture_malformed PRIVATE
    TYE_RUNTIME_FIXTURE_ID="test.runtime.fixture.malformed"
    TYE_RUNTIME_FIXTURE_INVALID_CONSTRUCTION=1
    TYE_RUNTIME_FIXTURE_NO_CAPABILITY=1)
add_runtime_module_fixture(tye_runtime_module_fixture_state_v1 11 701)
target_compile_definitions(tye_runtime_module_fixture_state_v1 PRIVATE
    TYE_RUNTIME_FIXTURE_ID="test.runtime.fixture.state"
    TYE_RUNTIME_FIXTURE_STATEFUL=1
    TYE_RUNTIME_FIXTURE_NO_CAPABILITY=1)
add_runtime_module_fixture(tye_runtime_module_fixture_state_v2 22 702)
target_compile_definitions(tye_runtime_module_fixture_state_v2 PRIVATE
    TYE_RUNTIME_FIXTURE_ID="test.runtime.fixture.state"
    TYE_RUNTIME_FIXTURE_STATEFUL=1
    TYE_RUNTIME_FIXTURE_NO_CAPABILITY=1)

add_library(tye_runtime_module_fixture_abi11 SHARED
    tests/fixtures/Abi11RuntimeModule.cpp)
target_compile_features(tye_runtime_module_fixture_abi11 PRIVATE cxx_std_20)
set_target_properties(tye_runtime_module_fixture_abi11 PROPERTIES
    PREFIX ""
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN YES
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/module_fixtures"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/module_fixtures")
if(APPLE)
    target_link_options(tye_runtime_module_fixture_abi11 PRIVATE
        "-Wl,-exported_symbol,_TYE_LoadModule")
endif()

set(TYE_EXTERNAL_CONSUMER_BINARY_DIR
    "${CMAKE_BINARY_DIR}/external-runtime-consumer")
set(TYE_EXTERNAL_OUTPUT_DIR
    "${CMAKE_BINARY_DIR}/bin/external_runtime")
ExternalProject_Add(tye_external_runtime_extension_consumer
    SOURCE_DIR
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/external/RuntimeExtension"
    BINARY_DIR "${TYE_EXTERNAL_CONSUMER_BINARY_DIR}"
    CMAKE_ARGS
        "-DTyeModuleSdk_DIR=${TYE_MODULE_SDK_PACKAGE_DIR}"
        "-DTyeProjectManagerContract_DIR=${TYE_PROJECT_MANAGER_CONTRACT_PACKAGE_DIR}"
        "-DTYE_EXTERNAL_OUTPUT_DIRECTORY=${TYE_EXTERNAL_OUTPUT_DIR}"
        "-DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
        "-DCMAKE_BUILD_TYPE=${CMAKE_BUILD_TYPE}"
        "-DCMAKE_CXX_FLAGS=${CMAKE_CXX_FLAGS}"
        "-DCMAKE_SHARED_LINKER_FLAGS=${CMAKE_SHARED_LINKER_FLAGS}"
        "-DCMAKE_OSX_ARCHITECTURES=${CMAKE_OSX_ARCHITECTURES}"
        "-DCMAKE_OSX_DEPLOYMENT_TARGET=${CMAKE_OSX_DEPLOYMENT_TARGET}"
    BUILD_ALWAYS TRUE
    INSTALL_COMMAND ""
    DEPENDS tye_module_sdk)

# Stage nine deliberately builds the representative modules against a moved
# install tree, even during an ordinary in-tree build. This keeps source and
# coreOnly include roots out of every runtime DSO compile command.
set(TYE_REAL_MODULE_SDK_STAGE_ROOT
    "${CMAKE_BINARY_DIR}/real-module-sdk")
set(TYE_REAL_MODULE_SDK_PREFIX_A
    "${TYE_REAL_MODULE_SDK_STAGE_ROOT}/prefix-a")
set(TYE_REAL_MODULE_SDK_PREFIX_B
    "${TYE_REAL_MODULE_SDK_STAGE_ROOT}/prefix-b")
set(TYE_REAL_MODULE_SDK_STAMP
    "${TYE_REAL_MODULE_SDK_STAGE_ROOT}/installed.stamp")
set(TYE_INSTALLED_SDK_HEADER_DEPENDENCIES)
foreach(root IN ITEMS TYE_MODULE_SDK_HEADER_ROOT TYE_MATH_HEADER_ROOT
        TYE_MODULE_MANAGER_CONTRACT_HEADER_ROOT TYE_SCHEDULER_CONTRACT_HEADER_ROOT
        TYE_WORLD_MANAGER_CONTRACT_HEADER_ROOT TYE_RESOURCE_CONTRACT_HEADER_ROOT)
    tye_owned_header_entries("${${root}}" public entries)
    foreach(entry IN LISTS entries)
        string(REPLACE "|" ";" pair "${entry}")
        list(GET pair 0 canonical)
        list(APPEND TYE_INSTALLED_SDK_HEADER_DEPENDENCIES "${canonical}")
    endforeach()
endforeach()
add_custom_command(
    OUTPUT "${TYE_REAL_MODULE_SDK_STAMP}"
    COMMAND "${CMAKE_COMMAND}"
        -DCMAKE_COMMAND_PATH=${CMAKE_COMMAND}
        -DBUILD_DIR=${CMAKE_BINARY_DIR}
        -DPREFIX_A=${TYE_REAL_MODULE_SDK_PREFIX_A}
        -DPREFIX_B=${TYE_REAL_MODULE_SDK_PREFIX_B}
        -DBUILD_CONFIG=$<CONFIG>
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/install/PrepareStage9InstalledSdk.cmake"
    COMMAND "${CMAKE_COMMAND}" -E touch "${TYE_REAL_MODULE_SDK_STAMP}"
    DEPENDS
        tye_module_sdk
        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/install/PrepareStage9InstalledSdk.cmake"
        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/modules/ClassifiedHeaders.cmake"
        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/modules/OwnedHeaderMap.json"
        ${TYE_INSTALLED_SDK_HEADER_DEPENDENCIES}
    VERBATIM)
add_custom_target(tye_real_module_installed_sdk
    DEPENDS "${TYE_REAL_MODULE_SDK_STAMP}")
add_dependencies(tye_work_lifecycle_c_consumer tye_real_module_installed_sdk)

set(TYE_REAL_MODULE_BINARY_DIR
    "${CMAKE_BINARY_DIR}/real-module-extension")
set(TYE_REAL_MODULE_OUTPUT_DIR
    "${CMAKE_BINARY_DIR}/bin/real_modules")
ExternalProject_Add(tye_real_module_extension
    SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/tests/external/RealModules"
    BINARY_DIR "${TYE_REAL_MODULE_BINARY_DIR}"
    CMAKE_ARGS
        "-DCMAKE_PREFIX_PATH=${TYE_REAL_MODULE_SDK_PREFIX_B}"
        "-DTYE_REAL_MODULE_OUTPUT_DIRECTORY=${TYE_REAL_MODULE_OUTPUT_DIR}"
        "-DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
        "-DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}"
        "-DCMAKE_OBJCXX_COMPILER=${CMAKE_CXX_COMPILER}"
        "-DCMAKE_BUILD_TYPE=${CMAKE_BUILD_TYPE}"
        "-DCMAKE_CXX_FLAGS=${CMAKE_CXX_FLAGS}"
        "-DCMAKE_C_FLAGS=${CMAKE_C_FLAGS}"
        "-DCMAKE_OBJCXX_FLAGS=${CMAKE_CXX_FLAGS}"
        "-DCMAKE_SHARED_LINKER_FLAGS=${CMAKE_SHARED_LINKER_FLAGS}"
        "-DCMAKE_EXE_LINKER_FLAGS=${CMAKE_EXE_LINKER_FLAGS}"
        "-DCMAKE_OSX_ARCHITECTURES=${CMAKE_OSX_ARCHITECTURES}"
        "-DCMAKE_OSX_SYSROOT=${CMAKE_OSX_SYSROOT}"
        "-DCMAKE_OSX_DEPLOYMENT_TARGET=${CMAKE_OSX_DEPLOYMENT_TARGET}"
    BUILD_ALWAYS TRUE
    INSTALL_COMMAND ""
    DEPENDS tye_real_module_installed_sdk)

foreach(generation RANGE 1 2)
    set(TYE_REAL_FOUNDATION_V${generation}
        "${TYE_REAL_MODULE_OUTPUT_DIR}/tye_real_foundation_v${generation}${CMAKE_SHARED_LIBRARY_SUFFIX}")
    set(TYE_REAL_LAUNCHER_V${generation}
        "${TYE_REAL_MODULE_OUTPUT_DIR}/tye_real_appkit_launcher_v${generation}${CMAKE_SHARED_LIBRARY_SUFFIX}")
    set(TYE_REAL_ECS_V${generation}
        "${TYE_REAL_MODULE_OUTPUT_DIR}/tye_real_ecs_v${generation}${CMAKE_SHARED_LIBRARY_SUFFIX}")
    set(TYE_REAL_GAMEPLAY_V${generation}
        "${TYE_REAL_MODULE_OUTPUT_DIR}/tye_real_gameplay_v${generation}${CMAKE_SHARED_LIBRARY_SUFFIX}")
    set(TYE_REAL_FAULT_V${generation}
        "${TYE_REAL_MODULE_OUTPUT_DIR}/tye_real_fault_v${generation}${CMAKE_SHARED_LIBRARY_SUFFIX}")
endforeach()
set(TYE_REAL_SCENE_CATALOG_V1
    "${TYE_REAL_MODULE_OUTPUT_DIR}/tye_real_scene_catalog_v1${CMAKE_SHARED_LIBRARY_SUFFIX}")
set(TYE_REAL_SCENE_CATALOG_V2
    "${TYE_REAL_MODULE_OUTPUT_DIR}/tye_real_scene_catalog_v2${CMAKE_SHARED_LIBRARY_SUFFIX}")
set(TYE_REAL_SCENE_IMPORTER
    "${TYE_REAL_MODULE_OUTPUT_DIR}/tye_real_scene_importer${CMAKE_SHARED_LIBRARY_SUFFIX}")
set(TYE_REAL_DIAGNOSTIC_CONSUMER
    "${TYE_REAL_MODULE_OUTPUT_DIR}/tye_real_diagnostic_consumer")
set(TYE_EXTERNAL_V1
    "${TYE_EXTERNAL_OUTPUT_DIR}/tye_external_runtime_extension_v1${CMAKE_SHARED_LIBRARY_SUFFIX}")
set(TYE_EXTERNAL_V2
    "${TYE_EXTERNAL_OUTPUT_DIR}/tye_external_runtime_extension_v2${CMAKE_SHARED_LIBRARY_SUFFIX}")
set(TYE_EXTERNAL_BAD
    "${TYE_EXTERNAL_OUTPUT_DIR}/tye_external_runtime_extension_bad${CMAKE_SHARED_LIBRARY_SUFFIX}")
set(TYE_EXTERNAL_LAUNCHER_V1
    "${TYE_EXTERNAL_OUTPUT_DIR}/tye_external_runtime_launcher_v1${CMAKE_SHARED_LIBRARY_SUFFIX}")
set(TYE_EXTERNAL_LAUNCHER_V2
    "${TYE_EXTERNAL_OUTPUT_DIR}/tye_external_runtime_launcher_v2${CMAKE_SHARED_LIBRARY_SUFFIX}")
add_executable(module_manager_tests tests/kernel/ModuleManagerTests.cpp)
target_include_directories(module_manager_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/engine/source")
target_link_libraries(module_manager_tests PRIVATE tye_runtime_control)
add_dependencies(module_manager_tests
    tye_runtime_module_fixture_v1
    tye_runtime_module_fixture_v2
    tye_runtime_module_fixture_abi11
    tye_runtime_module_fixture_other
    tye_runtime_module_fixture_malformed
    tye_runtime_module_fixture_state_v1
    tye_runtime_module_fixture_state_v2
    tye_runtime_module_fixture_abi13_c
    tye_runtime_module_fixture_diagnostic_c)
if(MSVC)
    target_compile_options(module_manager_tests PRIVATE
        /W4 /permissive- /utf-8)
else()
    target_compile_options(module_manager_tests PRIVATE
        -Wall -Wextra -Wpedantic)
endif()
add_test(NAME module_manager_candidate_generation
    COMMAND module_manager_tests
        $<TARGET_FILE:tye_runtime_module_fixture_v1>
        $<TARGET_FILE:tye_runtime_module_fixture_v2>
        $<TARGET_FILE:tye_runtime_module_fixture_abi11>
        $<TARGET_FILE:tye_runtime_module_fixture_other>
        $<TARGET_FILE:tye_runtime_module_fixture_malformed>
        $<TARGET_FILE:tye_runtime_module_fixture_state_v1>
        $<TARGET_FILE:tye_runtime_module_fixture_state_v2>
        $<TARGET_FILE:tye_runtime_module_fixture_diagnostic_c>)
set_tests_properties(module_manager_candidate_generation PROPERTIES TIMEOUT 90)
if(UNIX)
    add_test(NAME sdk_control_request_header COMMAND module_manager_tests --sdk-control-request-header)
    set_tests_properties(sdk_control_request_header PROPERTIES TIMEOUT 15)
endif()
add_test(NAME module_replacement_dependency_graph COMMAND module_manager_tests --replacement-dependencies)
add_test(NAME module_source_observation COMMAND module_manager_tests --source-observation
    $<TARGET_FILE:tye_runtime_module_fixture_v1> $<TARGET_FILE:tye_runtime_module_fixture_v2>)
set_tests_properties(module_replacement_dependency_graph module_source_observation PROPERTIES TIMEOUT 20)
add_test(NAME module_manager_location_load_failures
    COMMAND module_manager_tests --location-load-failures
        $<TARGET_FILE:tye_runtime_module_fixture_abi13_c>)
set_tests_properties(module_manager_location_load_failures PROPERTIES TIMEOUT 30)
add_test(NAME runtime_resource_preflight_busy
    COMMAND module_manager_tests --preflight-busy
        $<TARGET_FILE:tye_runtime_module_fixture_state_v1>
        $<TARGET_FILE:tye_runtime_module_fixture_state_v2>)
set_tests_properties(runtime_resource_preflight_busy PROPERTIES TIMEOUT 30)
add_test(NAME module_manager_lifecycle_closure
    COMMAND module_manager_tests --lifecycle-closure
        $<TARGET_FILE:tye_runtime_module_fixture_v1>
        $<TARGET_FILE:tye_runtime_module_fixture_state_v1>
        $<TARGET_FILE:tye_runtime_module_fixture_state_v2>)
set_tests_properties(module_manager_lifecycle_closure PROPERTIES TIMEOUT 30)
add_test(NAME module_generation_budget_value_lifetime
    COMMAND module_manager_tests --generation-budget-lifetime $<TARGET_FILE:tye_runtime_module_fixture_v1>)
set_tests_properties(module_generation_budget_value_lifetime PROPERTIES TIMEOUT 15)
add_test(NAME module_manager_cleanup_capacity
    COMMAND module_manager_tests --cleanup-capacity
        $<TARGET_FILE:tye_runtime_module_fixture_v1>)
set_tests_properties(module_manager_cleanup_capacity PROPERTIES TIMEOUT 30)
add_library(tye_abi13_rejected_module SHARED tests/fixtures/Abi13RejectedModule.c)
set_target_properties(tye_abi13_rejected_module PROPERTIES C_VISIBILITY_PRESET hidden)
add_dependencies(module_manager_tests tye_abi13_rejected_module)
add_test(NAME abi14_foundation_rejection
    COMMAND module_manager_tests --abi14-foundation $<TARGET_FILE:tye_abi13_rejected_module>)
set_tests_properties(abi14_foundation_rejection PROPERTIES TIMEOUT 20)

add_executable(module_bootstrap_contract_tests
    tests/modules/ModuleBootstrapContract.c tests/modules/ModuleBootstrapContract.cpp)
target_link_libraries(module_bootstrap_contract_tests PRIVATE TYE::ModuleSdk)
add_test(NAME module_bootstrap_contract COMMAND module_bootstrap_contract_tests)

add_executable(execution_location_contract_tests
    tests/kernel/ExecutionLocationContract.c tests/kernel/ExecutionLocationContract.cpp)
target_link_libraries(execution_location_contract_tests PRIVATE TYE::ModuleSdk)
target_include_directories(execution_location_contract_tests PRIVATE "${TYE_Bootstrapper_CORE_HEADER_ROOT}")
set_target_properties(execution_location_contract_tests PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED YES)
add_test(NAME execution_location_contract COMMAND execution_location_contract_tests)

add_executable(location_directory_tests tests/kernel/LocationDirectoryTests.cpp)
target_link_libraries(location_directory_tests PRIVATE tye_core tye_execution_internal_contract Threads::Threads)
add_test(NAME location_directory_lifecycle COMMAND location_directory_tests)
add_test(NAME location_work_tickets COMMAND location_directory_tests work-tickets)
set_tests_properties(location_work_tickets PROPERTIES TIMEOUT 20)
add_test(NAME location_wait_deadline COMMAND location_directory_tests wait-deadline)
set_tests_properties(location_wait_deadline PROPERTIES TIMEOUT 15)
add_test(NAME location_directory_abandoned_owner COMMAND location_directory_tests abandoned-owner)
set_tests_properties(location_directory_abandoned_owner PROPERTIES TIMEOUT 20)
add_test(NAME location_directory_abandoned_exited_owner COMMAND location_directory_tests abandoned-exited-owner)
set_tests_properties(location_directory_abandoned_exited_owner PROPERTIES TIMEOUT 20)
set_tests_properties(location_directory_lifecycle PROPERTIES TIMEOUT 20)
add_library(location_host_fixture SHARED tests/fixtures/LocationHostFixture.cpp)
target_link_libraries(location_host_fixture PRIVATE tye_core tye_execution_internal_contract Threads::Threads)
add_library(location_service_fixture SHARED tests/fixtures/LocationServiceFixture.cpp)
target_link_libraries(location_service_fixture PRIVATE TYE::ModuleSdk)
add_executable(location_host_bridge_tests tests/kernel/LocationHostBridgeTests.cpp)
target_link_libraries(location_host_bridge_tests PRIVATE tye_core tye_execution_internal_contract Threads::Threads)
add_dependencies(location_host_bridge_tests location_host_fixture location_service_fixture)
add_test(NAME location_host_c_bridge COMMAND location_host_bridge_tests
    $<TARGET_FILE:location_host_fixture> $<TARGET_FILE:location_service_fixture>)
set_tests_properties(location_host_c_bridge PROPERTIES TIMEOUT 20)
if(UNIX)
    foreach(_location_sync_route adapter directory wait)
        add_test(NAME location_facility_${_location_sync_route}
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/diagnostics/CheckFatalAllocation.py"
                "$<TARGET_FILE:location_host_bridge_tests>" --diagnostic "Host Location synchronization failed"
                "$<TARGET_FILE:location_host_fixture>" "$<TARGET_FILE:location_service_fixture>" ${_location_sync_route})
        set_tests_properties(location_facility_${_location_sync_route} PROPERTIES TIMEOUT 12)
    endforeach()
endif()
add_executable(location_root_tests tests/kernel/LocationRootTests.cpp)
target_include_directories(location_root_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/engine/source")
target_link_libraries(location_root_tests PRIVATE tye_core tye_execution_internal_contract tye_bootstrapper Threads::Threads)
add_dependencies(location_root_tests location_service_fixture)
add_test(NAME location_root_lifecycle COMMAND location_root_tests $<TARGET_FILE:location_service_fixture>)
set_tests_properties(location_root_lifecycle PROPERTIES TIMEOUT 20)
add_library(location_object_fixture SHARED tests/fixtures/LocationObjectFixture.cpp)
target_link_libraries(location_object_fixture PRIVATE TYE::ModuleSdk)
add_executable(location_object_construction_tests tests/kernel/LocationObjectConstructionTests.cpp)
target_include_directories(location_object_construction_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/engine/source")
target_link_libraries(location_object_construction_tests PRIVATE tye_core tye_execution_internal_contract tye_bootstrapper Threads::Threads)
add_dependencies(location_object_construction_tests location_service_fixture location_object_fixture)
add_test(NAME location_object_construction COMMAND location_object_construction_tests
    $<TARGET_FILE:location_service_fixture> $<TARGET_FILE:location_object_fixture>)
set_tests_properties(location_object_construction PROPERTIES TIMEOUT 20)
add_library(location_source_fixture SHARED tests/fixtures/LocationSourceFixture.c)
target_link_libraries(location_source_fixture PRIVATE TYE::ModuleSdk)
set_target_properties(location_source_fixture PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED YES)
add_executable(location_preparation_allocation_tests tests/kernel/LocationPreparationAllocationTests.cpp)
target_include_directories(location_preparation_allocation_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/engine/source")
target_link_libraries(location_preparation_allocation_tests PRIVATE tye_core tye_execution_internal_contract Threads::Threads)
add_dependencies(location_preparation_allocation_tests location_service_fixture)
add_test(NAME location_preparation_allocation COMMAND location_preparation_allocation_tests $<TARGET_FILE:location_service_fixture>)
set_tests_properties(location_preparation_allocation PROPERTIES TIMEOUT 20)
add_executable(location_source_preparation_tests tests/kernel/LocationSourcePreparationTests.cpp tests/fixtures/LocalResourceCodecs.cpp "${TYE_FAKE_IMPORT_AUTHOR}")
target_include_directories(location_source_preparation_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/engine/source"
    "${CMAKE_CURRENT_SOURCE_DIR}" "${TYE_FakeFBX_BUILD_HEADER_ROOT}" "${TYE_GENERATED_DIRECTORY}")
target_link_libraries(location_source_preparation_tests PRIVATE tye_core tye_execution_internal_contract tye_runtime_control Threads::Threads TBB::tbb)
set(TYE_W4_COST_O3 0)
if(CMAKE_BUILD_TYPE STREQUAL "Release" AND CMAKE_CXX_FLAGS_RELEASE MATCHES "(^| )-O3( |$)")
    set(TYE_W4_COST_O3 1)
endif()
target_compile_definitions(location_source_preparation_tests PRIVATE
    TYE_W4_CMAKE_VERSION="${CMAKE_VERSION}"
    TYE_W4_COMPILER_ID="${CMAKE_CXX_COMPILER_ID}"
    TYE_W4_COMPILER_VERSION="${CMAKE_CXX_COMPILER_VERSION}"
    TYE_W4_O3=${TYE_W4_COST_O3})
add_dependencies(location_source_preparation_tests location_source_fixture location_service_fixture)
add_test(NAME source_binding_instance_lifetime COMMAND location_source_preparation_tests binding-instance-lifetime)
set_tests_properties(source_binding_instance_lifetime PROPERTIES TIMEOUT 15)
add_test(NAME location_two_owner_execution COMMAND location_source_preparation_tests
    $<TARGET_FILE:location_service_fixture> $<TARGET_FILE:location_source_fixture> two-owners)
set_tests_properties(location_two_owner_execution PROPERTIES TIMEOUT 30)
add_test(NAME location_mixed_generation COMMAND location_source_preparation_tests
    $<TARGET_FILE:location_service_fixture> $<TARGET_FILE:location_source_fixture> mixed-generation)
set_tests_properties(location_mixed_generation PROPERTIES TIMEOUT 30)
foreach(w4_mode IN ITEMS parallel strict-stable)
    add_test(NAME location_mixed_cost_smoke_${w4_mode} COMMAND location_source_preparation_tests
        $<TARGET_FILE:location_service_fixture> $<TARGET_FILE:location_source_fixture>
        w4-mixed-smoke ${w4_mode})
    set_tests_properties(location_mixed_cost_smoke_${w4_mode} PROPERTIES TIMEOUT 30)
endforeach()
add_test(NAME location_source_preparation COMMAND location_source_preparation_tests
    $<TARGET_FILE:location_service_fixture> $<TARGET_FILE:location_source_fixture>)
add_test(NAME location_sdk_loaded_source COMMAND location_source_preparation_tests
    $<TARGET_FILE:location_service_fixture> $<TARGET_FILE:location_sdk_source_fixture> loaded-sdk)
add_test(NAME location_loaded_scoped_adoption COMMAND location_source_preparation_tests
    $<TARGET_FILE:location_service_fixture> $<TARGET_FILE:location_source_fixture> loaded-scoped)
set_tests_properties(location_loaded_scoped_adoption PROPERTIES TIMEOUT 30)
foreach(_language IN ITEMS c sdk)
    if(_language STREQUAL "c")
        set(_named_fixture location_source_fixture)
    else()
        set(_named_fixture location_sdk_source_fixture)
    endif()
    foreach(_mode IN ITEMS parallel strict-stable)
        string(REPLACE "-" "_" _mode_name "${_mode}")
        set(_named_json "${CMAKE_BINARY_DIR}/Testing/Tmp/location-${_language}-named-${_mode}.json")
        set(_named_test "location_${_language}_named_diagnostic_${_mode_name}")
        add_test(NAME ${_named_test} COMMAND location_source_preparation_tests
            $<TARGET_FILE:location_service_fixture> $<TARGET_FILE:${_named_fixture}>
            loaded-named-json ${_mode} "${_named_json}")
        set_tests_properties(${_named_test} PROPERTIES TIMEOUT 30
            FIXTURES_SETUP ${_named_test}_artifact)
        add_test(NAME ${_named_test}_json COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/diagnostics/CheckExecutionDiagnostics.py"
            --input "${_named_json}" --named-mode ${_mode_name})
        set_tests_properties(${_named_test}_json PROPERTIES TIMEOUT 10
            FIXTURES_REQUIRED ${_named_test}_artifact)
    endforeach()
endforeach()
add_test(NAME location_loaded_remote_owner COMMAND location_source_preparation_tests
    $<TARGET_FILE:location_service_fixture> $<TARGET_FILE:location_source_fixture> loaded-remote)
set_tests_properties(location_source_preparation PROPERTIES TIMEOUT 30)
add_test(NAME location_launcher_source_preparation COMMAND location_source_preparation_tests
    $<TARGET_FILE:location_service_fixture> $<TARGET_FILE:location_source_fixture> launcher)
set_tests_properties(location_launcher_source_preparation PROPERTIES TIMEOUT 30)
add_library(location_sdk_source_fixture SHARED tests/fixtures/LocationSdkSourceFixture.cpp)
target_link_libraries(location_sdk_source_fixture PRIVATE TYE::ModuleSdk)
add_dependencies(location_source_preparation_tests location_sdk_source_fixture)
add_dependencies(location_source_preparation_tests tye_fake_fbx_resource tye_fake_primary_data_catalog tye_fake_secondary_data_catalog)
foreach(_language c sdk)
    if(_language STREQUAL "c")
        set(_location_resource_fixture location_source_fixture)
    else()
        set(_location_resource_fixture location_sdk_source_fixture)
    endif()
    add_test(NAME location_${_language}_resource_bind COMMAND location_source_preparation_tests
        $<TARGET_FILE:location_service_fixture> $<TARGET_FILE:${_location_resource_fixture}> resource-bind
        $<TARGET_FILE:tye_fake_fbx_resource> $<TARGET_FILE:tye_fake_primary_data_catalog> $<TARGET_FILE:tye_fake_secondary_data_catalog>)
    set_tests_properties(location_${_language}_resource_bind PROPERTIES TIMEOUT 30)
endforeach()
add_test(NAME location_sdk_source_execution COMMAND location_source_preparation_tests
    $<TARGET_FILE:location_service_fixture> $<TARGET_FILE:location_sdk_source_fixture> sdk)
set_tests_properties(location_sdk_source_execution PROPERTIES TIMEOUT 30)
add_test(NAME location_sdk_launcher_execution COMMAND location_source_preparation_tests
    $<TARGET_FILE:location_service_fixture> $<TARGET_FILE:location_sdk_source_fixture> sdk-launcher)
set_tests_properties(location_sdk_launcher_execution PROPERTIES TIMEOUT 30)
add_test(NAME location_candidate_restore COMMAND location_source_preparation_tests
    $<TARGET_FILE:location_service_fixture> $<TARGET_FILE:location_source_fixture> restore)
add_test(NAME location_sdk_candidate_restore COMMAND location_source_preparation_tests
    $<TARGET_FILE:location_service_fixture> $<TARGET_FILE:location_sdk_source_fixture> sdk-restore)
set_tests_properties(location_candidate_restore location_sdk_candidate_restore PROPERTIES TIMEOUT 30)
add_test(NAME location_candidate_topology COMMAND location_source_preparation_tests
    $<TARGET_FILE:location_service_fixture> $<TARGET_FILE:location_source_fixture> topology)
add_test(NAME location_sdk_candidate_topology COMMAND location_source_preparation_tests
    $<TARGET_FILE:location_service_fixture> $<TARGET_FILE:location_sdk_source_fixture> topology)
set_tests_properties(location_candidate_topology location_sdk_candidate_topology PROPERTIES TIMEOUT 30)
add_test(NAME location_candidate_storage_budget COMMAND location_source_preparation_tests
    $<TARGET_FILE:location_service_fixture> $<TARGET_FILE:location_source_fixture> storage-budget)
set_tests_properties(location_candidate_storage_budget PROPERTIES TIMEOUT 30)
add_test(NAME location_preparation_storage_budget COMMAND location_source_preparation_tests
    $<TARGET_FILE:location_service_fixture> $<TARGET_FILE:location_source_fixture> preparation-storage-budget)
set_tests_properties(location_preparation_storage_budget PROPERTIES TIMEOUT 30)
add_test(NAME world_state_capture_storage_budget COMMAND location_source_preparation_tests state-capture-storage-budget)
set_tests_properties(world_state_capture_storage_budget PROPERTIES TIMEOUT 15)
add_test(NAME world_quiesce_storage_budget COMMAND location_source_preparation_tests
    $<TARGET_FILE:location_service_fixture> $<TARGET_FILE:location_source_fixture> quiesce-storage-budget)
set_tests_properties(world_quiesce_storage_budget PROPERTIES TIMEOUT 30)
add_test(NAME source_capture_storage_budget COMMAND location_source_preparation_tests capture-storage-budget)
set_tests_properties(source_capture_storage_budget PROPERTIES TIMEOUT 15)
add_test(NAME source_plan_host_storage_budget COMMAND location_source_preparation_tests plan-host-storage-budget)
set_tests_properties(source_plan_host_storage_budget PROPERTIES TIMEOUT 15)
add_test(NAME source_plan_package_storage_budget COMMAND location_source_preparation_tests plan-package-storage-budget)
set_tests_properties(source_plan_package_storage_budget PROPERTIES TIMEOUT 15)
add_test(NAME source_command_record_storage_budget COMMAND location_source_preparation_tests command-record-storage-budget)
set_tests_properties(source_command_record_storage_budget PROPERTIES TIMEOUT 15)
add_test(NAME source_host_plan_storage_budget COMMAND location_source_preparation_tests host-plan-storage-budget)
set_tests_properties(source_host_plan_storage_budget PROPERTIES TIMEOUT 15)
add_test(NAME location_failed_storage_budget COMMAND location_source_preparation_tests
    $<TARGET_FILE:location_service_fixture> $<TARGET_FILE:location_source_fixture> failed-storage-budget)
set_tests_properties(location_failed_storage_budget PROPERTIES TIMEOUT 30)
add_test(NAME location_controller_storage_budget COMMAND location_source_preparation_tests
    $<TARGET_FILE:location_service_fixture> controller-storage-budget)
set_tests_properties(location_controller_storage_budget PROPERTIES TIMEOUT 15)
add_test(NAME location_index_storage_budget COMMAND location_source_preparation_tests
    $<TARGET_FILE:location_service_fixture> index-storage-budget)
set_tests_properties(location_index_storage_budget PROPERTIES TIMEOUT 15)
add_test(NAME location_control_borrow COMMAND location_source_preparation_tests
    $<TARGET_FILE:location_service_fixture> $<TARGET_FILE:location_source_fixture> control)
add_test(NAME location_sdk_control_borrow COMMAND location_source_preparation_tests
    $<TARGET_FILE:location_service_fixture> $<TARGET_FILE:location_sdk_source_fixture> control)
set_tests_properties(location_control_borrow location_sdk_control_borrow PROPERTIES TIMEOUT 30)
add_test(NAME location_quiesce_capture COMMAND location_source_preparation_tests
    $<TARGET_FILE:location_service_fixture> $<TARGET_FILE:location_source_fixture> quiesce)
add_test(NAME location_sdk_quiesce_capture COMMAND location_source_preparation_tests
    $<TARGET_FILE:location_service_fixture> $<TARGET_FILE:location_sdk_source_fixture> sdk-quiesce)
set_tests_properties(location_quiesce_capture location_sdk_quiesce_capture PROPERTIES TIMEOUT 30)
add_executable(location_sdk_author_tests tests/kernel/LocationSdkAuthorTests.cpp)
target_link_libraries(location_sdk_author_tests PRIVATE TYE::ModuleSdk)
add_test(NAME location_sdk_author_selection COMMAND location_sdk_author_tests)
add_executable(runtime_module_export_mixed_source_tests
    tests/modules/RuntimeModuleExportMixedSourceTests.cpp)
target_include_directories(runtime_module_export_mixed_source_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/engine/source")
target_link_libraries(runtime_module_export_mixed_source_tests PRIVATE tye_core)
add_test(NAME runtime_module_export_mixed_source
    COMMAND runtime_module_export_mixed_source_tests)
add_test(NAME location_sdk_install_tree COMMAND "${CMAKE_COMMAND}"
    -DBUILD_DIR=${CMAKE_BINARY_DIR} -DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}
    -DCONSUMER_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/external/LocationSource
    -DRUNNER=$<TARGET_FILE:location_source_preparation_tests>
    -DSERVICE=$<TARGET_FILE:location_service_fixture>
    -DCXX_COMPILER=${CMAKE_CXX_COMPILER} -DSHARED_SUFFIX=${CMAKE_SHARED_LIBRARY_SUFFIX}
    "-DCONSUMER_BUILD_TYPE=${CMAKE_BUILD_TYPE}"
    "-DCONSUMER_CXX_FLAGS=${CMAKE_CXX_FLAGS}"
    "-DCONSUMER_SHARED_LINKER_FLAGS=${CMAKE_SHARED_LINKER_FLAGS}"
    "-DCONSUMER_OSX_SYSROOT=${CMAKE_OSX_SYSROOT}"
    "-DCONSUMER_OSX_ARCHITECTURES=${CMAKE_OSX_ARCHITECTURES}"
    "-DCONSUMER_OSX_DEPLOYMENT_TARGET=${CMAKE_OSX_DEPLOYMENT_TARGET}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/CheckLocationSdkInstallTree.cmake")
set_tests_properties(location_sdk_install_tree PROPERTIES TIMEOUT 120)

add_executable(module_metadata_manifest_tests tests/modules/ModuleMetadataManifestTests.cpp)
target_link_libraries(module_metadata_manifest_tests PRIVATE tye_core)
add_test(NAME module_metadata_manifest_contract COMMAND module_metadata_manifest_tests)
if(UNIX)
add_test(NAME revision_exhaustion_fatal COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/diagnostics/CheckFatalAllocation.py" $<TARGET_FILE:module_metadata_manifest_tests>
    --diagnostic "Host revision exhausted" --revision-fatal)
set_tests_properties(revision_exhaustion_fatal PROPERTIES TIMEOUT 12)
endif()

add_executable(module_declaration_identity_c tests/modules/ModuleDeclarationIdentityTests.c)
target_link_libraries(module_declaration_identity_c PRIVATE TYE::ModuleSdk)
add_test(NAME module_declaration_identity_c COMMAND module_declaration_identity_c)
add_executable(module_declaration_identity_cpp tests/modules/ModuleDeclarationIdentityTests.cpp)
target_link_libraries(module_declaration_identity_cpp PRIVATE TYE::ModuleSdk)
add_test(NAME module_declaration_identity_cpp COMMAND module_declaration_identity_cpp)

add_executable(abi15_module_layout_tests
    tests/kernel/Abi13ModuleLayoutTests.cpp)
target_link_libraries(abi15_module_layout_tests PRIVATE TYE::ModuleSdk)
if(MSVC)
    target_compile_options(abi15_module_layout_tests PRIVATE
        /W4 /permissive- /utf-8)
else()
    target_compile_options(abi15_module_layout_tests PRIVATE
        -Wall -Wextra -Wpedantic)
endif()
add_test(NAME abi15_module_layout_contract
    COMMAND abi15_module_layout_tests)
add_library(tye_runtime_module_fixture_abi13_c SHARED
    tests/fixtures/Abi13CRuntimeModule.c)
target_include_directories(tye_runtime_module_fixture_abi13_c PRIVATE
    "${TYE_MODULE_SDK_BUILD_HEADER_ROOT}"
    "${TYE_MODULE_SDK_BUILD_HEADER_ROOT}")
set_target_properties(tye_runtime_module_fixture_abi13_c PROPERTIES
    C_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN YES)
if(MSVC)
    target_compile_options(tye_runtime_module_fixture_abi13_c PRIVATE
        /W4 /WX)
else()
    target_compile_options(tye_runtime_module_fixture_abi13_c PRIVATE
        -Wall -Wextra -Wpedantic -Werror)
endif()
add_executable(abi15_c_module_tests tests/kernel/Abi13CModuleTests.c)
add_library(tye_runtime_module_fixture_diagnostic_c SHARED
    tests/fixtures/Abi13CRuntimeModule.c)
target_compile_definitions(tye_runtime_module_fixture_diagnostic_c PRIVATE
    TYE_DIAGNOSTIC_ONLY_FIXTURE=1)
target_include_directories(tye_runtime_module_fixture_diagnostic_c PRIVATE
    ${TYE_MODULE_SDK_BUILD_INCLUDE_ROOTS})
set_target_properties(tye_runtime_module_fixture_diagnostic_c PROPERTIES
    C_VISIBILITY_PRESET hidden C_STANDARD 11 C_STANDARD_REQUIRED YES)
if(MSVC)
    target_compile_options(tye_runtime_module_fixture_diagnostic_c PRIVATE /W4 /WX)
else()
    target_compile_options(tye_runtime_module_fixture_diagnostic_c PRIVATE
        -Wall -Wextra -Wpedantic -Werror)
endif()
add_library(tye_resource_load_fixture_c SHARED
    tests/fixtures/Abi13CRuntimeModule.c)
target_compile_definitions(tye_resource_load_fixture_c PRIVATE
    TYE_RESOURCE_LOAD_FIXTURE=1)
target_include_directories(tye_resource_load_fixture_c PRIVATE
    ${TYE_MODULE_SDK_BUILD_INCLUDE_ROOTS})
set_target_properties(tye_resource_load_fixture_c PROPERTIES
    C_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES)
if(MSVC)
    target_compile_options(tye_resource_load_fixture_c PRIVATE /W4 /WX)
else()
    target_compile_options(tye_resource_load_fixture_c PRIVATE
        -Wall -Wextra -Wpedantic -Werror)
endif()
target_include_directories(abi15_c_module_tests PRIVATE
    "${TYE_MODULE_SDK_BUILD_HEADER_ROOT}"
    "${TYE_MODULE_SDK_BUILD_HEADER_ROOT}")
target_link_libraries(abi15_c_module_tests PRIVATE
    ${CMAKE_DL_LIBS}
    Threads::Threads)
if(MSVC)
    target_compile_options(abi15_c_module_tests PRIVATE /W4 /WX)
else()
    target_compile_options(abi15_c_module_tests PRIVATE
        -Wall -Wextra -Wpedantic -Werror)
endif()
add_test(NAME abi15_pure_c_module_boundary
    COMMAND abi15_c_module_tests
        $<TARGET_FILE:tye_runtime_module_fixture_abi13_c>)
add_test(NAME abi15_c_task_module_admission
    COMMAND module_manager_tests --c-task-admission
        $<TARGET_FILE:tye_runtime_module_fixture_abi13_c>)
set_tests_properties(abi15_c_task_module_admission PROPERTIES TIMEOUT 20)
add_test(NAME abi15_c_plan_module_admission
    COMMAND module_manager_tests --c-plan-admission
        $<TARGET_FILE:tye_resource_load_fixture_c>)
set_tests_properties(abi15_c_plan_module_admission PROPERTIES TIMEOUT 20)
add_test(NAME module_source_preparation
    COMMAND module_manager_tests --source-preparation $<TARGET_FILE:tye_resource_load_fixture_c>)
set_tests_properties(module_source_preparation PROPERTIES TIMEOUT 20)
foreach(scoped_mode RANGE 20 33)
    add_test(NAME abi15_scoped_plan_${scoped_mode}
        COMMAND module_manager_tests --scoped-plan
            $<TARGET_FILE:tye_resource_load_fixture_c> ${scoped_mode})
    set_tests_properties(abi15_scoped_plan_${scoped_mode} PROPERTIES TIMEOUT 20)
endforeach()
foreach(trigger_mode RANGE 34 44)
    if(trigger_mode EQUAL 43)
        set(trigger_fixture tye_resource_load_fixture_c)
    else()
        set(trigger_fixture tye_runtime_module_fixture_abi13_c)
    endif()
    add_test(NAME abi15_trigger_plan_${trigger_mode}
        COMMAND module_manager_tests --scoped-plan $<TARGET_FILE:${trigger_fixture}> ${trigger_mode})
    set_tests_properties(abi15_trigger_plan_${trigger_mode} PROPERTIES TIMEOUT 20)
endforeach()
add_test(NAME runtime_module_layout_identity
    COMMAND "${CMAKE_COMMAND}"
        -DLAYOUT_MODULE=${CMAKE_CURRENT_SOURCE_DIR}/cmake/modules/RuntimeModuleLayout.cmake
        -DTEST_ROOT=${CMAKE_BINARY_DIR}/Testing/Tmp/runtime-module-layout
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/modules/CheckRuntimeModuleLayout.cmake")
add_test(NAME ecs_project_catalog_source_boundary
    COMMAND "${CMAKE_COMMAND}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/modules/CheckEcsProjectCatalogSourceBoundary.cmake")
add_test(NAME runtime_module_registry_identity
    COMMAND "${CMAKE_COMMAND}"
        -DCMAKE_COMMAND_PATH=${CMAKE_COMMAND}
        -DPROJECT_ROOT=${CMAKE_CURRENT_SOURCE_DIR}
        -DTEST_ROOT=${CMAKE_BINARY_DIR}/Testing/Tmp/runtime-module-registry
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/modules/CheckRuntimeModuleRegistry.cmake")

add_executable(runtime_extension_tests
    tests/external/RuntimeExtension/RuntimeExtensionTests.cpp)
target_include_directories(runtime_extension_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/engine/source")
target_link_libraries(runtime_extension_tests PRIVATE tye_runtime_control)
add_dependencies(runtime_extension_tests
    tye_external_runtime_extension_consumer)
target_include_directories(runtime_extension_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/external/RuntimeExtension")
if(MSVC)
    target_compile_options(runtime_extension_tests PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(runtime_extension_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME external_runtime_module_lifecycle
    COMMAND runtime_extension_tests
        "${TYE_EXTERNAL_V1}"
        "${TYE_EXTERNAL_V2}"
        "${TYE_EXTERNAL_BAD}"
        "${TYE_EXTERNAL_LAUNCHER_V1}"
        "${TYE_EXTERNAL_LAUNCHER_V2}")
set_tests_properties(external_runtime_module_lifecycle PROPERTIES TIMEOUT 60)
add_test(NAME external_runtime_module_dependency_boundary
    COMMAND "${CMAKE_COMMAND}"
        -DCOMPILE_COMMANDS=${TYE_EXTERNAL_CONSUMER_BINARY_DIR}/compile_commands.json
        -DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}
        -DSDK_ROOT=${TYE_MODULE_SDK_BUILD_HEADER_ROOT}
        ${TYE_RUNTIME_MODULE_NM_ARG}
        -DOTool=/usr/bin/otool
        -DLIBRARIES=${TYE_EXTERNAL_V1}\;${TYE_EXTERNAL_V2}\;${TYE_EXTERNAL_BAD}\;${TYE_EXTERNAL_LAUNCHER_V1}\;${TYE_EXTERNAL_LAUNCHER_V2}
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/CheckExternalRuntimeExtensionSdk.cmake")
set(TYE_MODULE_SDK_INSTALL_TEST_ROOT
    "${CMAKE_BINARY_DIR}/module-sdk-install-test")
add_test(NAME external_runtime_module_install_tree
    COMMAND "${CMAKE_COMMAND}"
        -DCMAKE_COMMAND_PATH=${CMAKE_COMMAND}
        -DREPOSITORY_ROOT=${CMAKE_CURRENT_SOURCE_DIR}
        -DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/external/RuntimeExtension
        -DBUILD_DIR=${CMAKE_BINARY_DIR}
        -DINSTALL_ROOT=${TYE_MODULE_SDK_INSTALL_TEST_ROOT}/prefix
        -DCONSUMER_BUILD=${TYE_MODULE_SDK_INSTALL_TEST_ROOT}/consumer
        -DOUTPUT_DIR=${TYE_MODULE_SDK_INSTALL_TEST_ROOT}/bin
        -DRUNTIME_EXTENSION_TESTS=$<TARGET_FILE:runtime_extension_tests>
        -DSDK_CHECK=${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/CheckExternalRuntimeExtensionSdk.cmake
        -DNM=${CMAKE_NM}
        -DOTOOL=/usr/bin/otool
        -DSHARED_LIBRARY_SUFFIX=${CMAKE_SHARED_LIBRARY_SUFFIX}
        -DGENERATOR=${CMAKE_GENERATOR}
        "-DGENERATOR_PLATFORM=${CMAKE_GENERATOR_PLATFORM}"
        "-DGENERATOR_TOOLSET=${CMAKE_GENERATOR_TOOLSET}"
        -DCXX_COMPILER=${CMAKE_CXX_COMPILER}
        -DBUILD_CONFIG=${CMAKE_BUILD_TYPE}
        "-DPARENT_CXX_FLAGS=${CMAKE_CXX_FLAGS}"
        "-DPARENT_SHARED_LINKER_FLAGS=${CMAKE_SHARED_LINKER_FLAGS}"
        "-DPARENT_OSX_ARCHITECTURES=${CMAKE_OSX_ARCHITECTURES}"
        "-DPARENT_OSX_SYSROOT=${CMAKE_OSX_SYSROOT}"
        "-DPARENT_OSX_DEPLOYMENT_TARGET=${CMAKE_OSX_DEPLOYMENT_TARGET}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/CheckModuleSdkInstallTree.cmake")
set_tests_properties(external_runtime_module_install_tree PROPERTIES
    TIMEOUT 120)

add_executable(real_module_acceptance_tests
    tests/modules/RealModuleAcceptanceTests.cpp)
target_include_directories(real_module_acceptance_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/engine/source"
    ${TYE_KERNEL_CORE_ONLY_HEADER_ROOTS}
    ${TYE_MODULE_SDK_BUILD_INCLUDE_ROOTS}
    "${TYE_Foundation_BUILD_HEADER_ROOT}"
    "${TYE_Ecs_BUILD_HEADER_ROOT}"
    "${TYE_Gameplay_BUILD_HEADER_ROOT}"
    "${TYE_AppKitLauncher_BUILD_HEADER_ROOT}")
target_link_libraries(real_module_acceptance_tests PRIVATE
    tye_runtime_control tye_default_startup_adapter)
add_dependencies(real_module_acceptance_tests
    tye_real_module_extension tye_default_project_manager)
if(APPLE)
    add_executable(launcher_execution_location_tests tests/integration/LauncherExecutionLocationTests.cpp)
    target_include_directories(launcher_execution_location_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/engine/source")
    target_link_libraries(launcher_execution_location_tests PRIVATE tye_runtime_control)
    add_dependencies(launcher_execution_location_tests tye_real_module_extension)
    foreach(mode main embedded embedded-gui gui)
        add_test(NAME launcher_execution_location_${mode}
            COMMAND launcher_execution_location_tests
                "${TYE_REAL_MODULE_OUTPUT_DIR}/tye_g2_launcher${CMAKE_SHARED_LIBRARY_SUFFIX}.manifest.json"
                "${CMAKE_BINARY_DIR}/Testing/G2/${mode}" ${mode})
        set_tests_properties(launcher_execution_location_${mode} PROPERTIES TIMEOUT 25)
    endforeach()
    add_dependencies(launcher_execution_location_tests tye_host tye_default_project_manager)
    add_test(NAME launcher_execution_location_default_host
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/RunLauncherDefaultHost.py"
            $<TARGET_FILE:tye_host> $<TARGET_FILE:tye_default_project_manager>
            "${TYE_REAL_MODULE_OUTPUT_DIR}/tye_g2_process_main${CMAKE_SHARED_LIBRARY_SUFFIX}"
            "${CMAKE_BINARY_DIR}/Testing/G2/default-host")
    set_tests_properties(launcher_execution_location_default_host PROPERTIES TIMEOUT 30)
endif()
add_executable(real_module_legacy_scene_tests tests/fixtures/LegacyRealModuleAcceptance.cpp)
target_include_directories(real_module_legacy_scene_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/tests" ${TYE_KERNEL_CORE_ONLY_HEADER_ROOTS}
    ${TYE_MODULE_SDK_BUILD_INCLUDE_ROOTS} "${TYE_Foundation_BUILD_HEADER_ROOT}"
    "${TYE_Ecs_BUILD_HEADER_ROOT}"
    "${TYE_Gameplay_BUILD_HEADER_ROOT}"
    "${TYE_AppKitLauncher_BUILD_HEADER_ROOT}")
target_link_libraries(real_module_legacy_scene_tests PRIVATE tye_runtime_control)
add_dependencies(real_module_legacy_scene_tests tye_real_module_extension)
if(MSVC)
    target_compile_options(real_module_acceptance_tests PRIVATE
        /W4 /permissive- /utf-8)
else()
    target_compile_options(real_module_acceptance_tests PRIVATE
        -Wall -Wextra -Wpedantic)
endif()
separate_arguments(TYE_IMPORTER_C_PARENT_FLAGS NATIVE_COMMAND "${CMAKE_CXX_FLAGS}")
foreach(importer_kind RANGE 0 3)
    add_library(tye_resource_importer_c_${importer_kind} SHARED tests/fixtures/ResourceImporterC.c)
    target_include_directories(tye_resource_importer_c_${importer_kind} PRIVATE
        "${TYE_REAL_MODULE_SDK_PREFIX_B}/include")
    foreach(importer_flag IN LISTS TYE_IMPORTER_C_PARENT_FLAGS)
        if(importer_flag MATCHES "^-fsanitize=" OR importer_flag STREQUAL "-fno-omit-frame-pointer")
            target_compile_options(tye_resource_importer_c_${importer_kind} PRIVATE "${importer_flag}")
            target_link_options(tye_resource_importer_c_${importer_kind} PRIVATE "${importer_flag}")
        endif()
    endforeach()
    target_compile_definitions(tye_resource_importer_c_${importer_kind} PRIVATE
        TYE_IMPORTER_FIXTURE_KIND=${importer_kind})
    set_target_properties(tye_resource_importer_c_${importer_kind} PROPERTIES
        C_STANDARD 11 C_STANDARD_REQUIRED YES C_VISIBILITY_PRESET hidden)
    add_dependencies(tye_resource_importer_c_${importer_kind} tye_real_module_installed_sdk)
endforeach()
foreach(catalog_kind IN ITEMS current old)
    add_library(tye_catalog_c_${catalog_kind} SHARED tests/fixtures/ResourceCatalogC.c)
    target_include_directories(tye_catalog_c_${catalog_kind} PRIVATE "${TYE_REAL_MODULE_SDK_PREFIX_B}/include")
    set_target_properties(tye_catalog_c_${catalog_kind} PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED YES C_VISIBILITY_PRESET hidden)
    foreach(catalog_flag IN LISTS TYE_IMPORTER_C_PARENT_FLAGS)
        if(catalog_flag MATCHES "^-fsanitize=" OR catalog_flag STREQUAL "-fno-omit-frame-pointer")
            target_compile_options(tye_catalog_c_${catalog_kind} PRIVATE "${catalog_flag}")
            target_link_options(tye_catalog_c_${catalog_kind} PRIVATE "${catalog_flag}")
        endif()
    endforeach()
    add_dependencies(tye_catalog_c_${catalog_kind} tye_real_module_installed_sdk)
endforeach()
target_compile_definitions(tye_catalog_c_old PRIVATE TYE_CATALOG_OLD_ENTRY=1)
add_executable(resource_catalog_host_tests tests/modules/ResourceCatalogHostTests.cpp)
target_include_directories(resource_catalog_host_tests PRIVATE
    ${TYE_KERNEL_CORE_ONLY_HEADER_ROOTS}
    "${TYE_Foundation_BUILD_HEADER_ROOT}"
    "${TYE_Ecs_BUILD_HEADER_ROOT}"
    "${TYE_Gameplay_BUILD_HEADER_ROOT}"
    "${TYE_AppKitLauncher_BUILD_HEADER_ROOT}"
    "${TYE_REAL_MODULE_SDK_PREFIX_B}/include")
target_link_libraries(resource_catalog_host_tests PRIVATE tye_core)
add_dependencies(resource_catalog_host_tests tye_catalog_c_current tye_catalog_c_old tye_resource_importer_c_0 tye_real_module_extension)
add_test(NAME resource_catalog_host_contract COMMAND resource_catalog_host_tests
    $<TARGET_FILE:tye_catalog_c_current> $<TARGET_FILE:tye_catalog_c_old> $<TARGET_FILE:tye_resource_importer_c_0>)
set_tests_properties(resource_catalog_host_contract PROPERTIES TIMEOUT 30)

add_executable(resource_catalog_c_abi_tests tests/modules/ResourceCatalogCAbiTests.c)
target_include_directories(resource_catalog_c_abi_tests PRIVATE "${TYE_REAL_MODULE_SDK_PREFIX_B}/include")
set_target_properties(resource_catalog_c_abi_tests PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED YES)
foreach(catalog_flag IN LISTS TYE_IMPORTER_C_PARENT_FLAGS)
    if(catalog_flag MATCHES "^-fsanitize=" OR catalog_flag STREQUAL "-fno-omit-frame-pointer")
        target_compile_options(resource_catalog_c_abi_tests PRIVATE "${catalog_flag}")
        target_link_options(resource_catalog_c_abi_tests PRIVATE "${catalog_flag}")
    endif()
endforeach()
target_link_libraries(resource_catalog_c_abi_tests PRIVATE ${CMAKE_DL_LIBS})
add_dependencies(resource_catalog_c_abi_tests tye_real_module_extension)
add_test(NAME resource_catalog_c_abi COMMAND resource_catalog_c_abi_tests
    "${TYE_REAL_SCENE_CATALOG_V1}" "${TYE_REAL_SCENE_CATALOG_V2}")
set_tests_properties(resource_catalog_c_abi PROPERTIES TIMEOUT 30)

add_executable(resource_importer_c_abi_tests tests/modules/ResourceImporterCAbiTests.cpp)
target_include_directories(resource_importer_c_abi_tests PRIVATE
    ${TYE_KERNEL_CORE_ONLY_HEADER_ROOTS}
    "${TYE_Foundation_BUILD_HEADER_ROOT}"
    "${TYE_Ecs_BUILD_HEADER_ROOT}"
    "${TYE_Gameplay_BUILD_HEADER_ROOT}"
    "${TYE_AppKitLauncher_BUILD_HEADER_ROOT}")
target_link_libraries(resource_importer_c_abi_tests PRIVATE tye_core)
add_dependencies(resource_importer_c_abi_tests tye_real_module_extension
    tye_resource_importer_c_0 tye_resource_importer_c_1 tye_resource_importer_c_2 tye_resource_importer_c_3)
add_test(NAME resource_importer_c_abi
    COMMAND resource_importer_c_abi_tests "${TYE_REAL_SCENE_CATALOG_V1}"
        $<TARGET_FILE:tye_resource_importer_c_0>
        $<TARGET_FILE:tye_resource_importer_c_1>
        $<TARGET_FILE:tye_resource_importer_c_2>
        $<TARGET_FILE:tye_resource_importer_c_3>)
set_tests_properties(resource_importer_c_abi PROPERTIES TIMEOUT 30)

set(TYE_REAL_DIAGNOSTIC_JSON
    "${CMAKE_BINARY_DIR}/Testing/Tmp/f3-real-module-diagnostic.json")
add_test(NAME real_module_extension_acceptance
    COMMAND real_module_acceptance_tests
        "${TYE_REAL_FOUNDATION_V1}"
        "${TYE_REAL_FOUNDATION_V2}"
        "${TYE_REAL_LAUNCHER_V1}"
        "${TYE_REAL_LAUNCHER_V2}"
        "${TYE_REAL_ECS_V1}"
        "${TYE_REAL_ECS_V2}"
        "${TYE_REAL_GAMEPLAY_V1}"
        "${TYE_REAL_GAMEPLAY_V2}"
        "${TYE_REAL_FAULT_V1}"
        "${TYE_REAL_FAULT_V2}"
        "${TYE_REAL_SCENE_CATALOG_V1}"
        "${TYE_REAL_SCENE_CATALOG_V2}"
        "${TYE_REAL_SCENE_IMPORTER}"
        "${TYE_REAL_DIAGNOSTIC_CONSUMER}"
        "${TYE_REAL_DIAGNOSTIC_JSON}"
        $<TARGET_FILE:tye_default_project_manager>)
set_tests_properties(real_module_extension_acceptance PROPERTIES
    TIMEOUT 120 RUN_SERIAL TRUE FIXTURES_SETUP execution_diagnostic_real_artifact)
add_test(NAME real_execution_diagnostic_json
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/diagnostics/CheckExecutionDiagnostics.py"
        --input "${TYE_REAL_DIAGNOSTIC_JSON}" --real)
set_tests_properties(real_execution_diagnostic_json PROPERTIES TIMEOUT 10 FIXTURES_REQUIRED execution_diagnostic_real_artifact)
add_test(NAME real_scene_view_c_contract COMMAND "${TYE_REAL_MODULE_OUTPUT_DIR}/real_scene_view_c_contract")
foreach(scene_schema RANGE 1 2)
    add_test(NAME real_scene_codec_owner_v${scene_schema} COMMAND "${TYE_REAL_MODULE_OUTPUT_DIR}/real_scene_codec_contract_v${scene_schema}")
endforeach()
add_test(NAME real_scene_catalog_native_layout COMMAND real_module_acceptance_tests
    "${TYE_REAL_FOUNDATION_V1}" "${TYE_REAL_FOUNDATION_V2}"
    "${TYE_REAL_LAUNCHER_V1}" "${TYE_REAL_LAUNCHER_V2}"
    "${TYE_REAL_ECS_V1}" "${TYE_REAL_ECS_V2}"
    "${TYE_REAL_GAMEPLAY_V1}" "${TYE_REAL_GAMEPLAY_V2}"
    "${TYE_REAL_FAULT_V1}" "${TYE_REAL_FAULT_V2}"
    "${TYE_REAL_SCENE_CATALOG_V1}" "${TYE_REAL_SCENE_CATALOG_V2}"
    "${TYE_REAL_SCENE_IMPORTER}" "${TYE_REAL_DIAGNOSTIC_CONSUMER}" "${TYE_REAL_DIAGNOSTIC_JSON}"
    $<TARGET_FILE:tye_default_project_manager> --catalog-only)
set_tests_properties(real_scene_catalog_native_layout PROPERTIES TIMEOUT 30 RUN_SERIAL TRUE)
add_test(NAME real_scene_owner_registration_failure COMMAND real_module_acceptance_tests
    "${TYE_REAL_FOUNDATION_V1}" "${TYE_REAL_FOUNDATION_V2}"
    "${TYE_REAL_LAUNCHER_V1}" "${TYE_REAL_LAUNCHER_V2}"
    "${TYE_REAL_ECS_V1}" "${TYE_REAL_ECS_V2}"
    "${TYE_REAL_GAMEPLAY_V1}" "${TYE_REAL_GAMEPLAY_V2}"
    "${TYE_REAL_FAULT_V1}" "${TYE_REAL_FAULT_V2}"
    "${TYE_REAL_SCENE_CATALOG_V1}" "${TYE_REAL_SCENE_CATALOG_V2}"
    "${TYE_REAL_SCENE_IMPORTER}" "${TYE_REAL_DIAGNOSTIC_CONSUMER}" "${TYE_REAL_DIAGNOSTIC_JSON}"
    $<TARGET_FILE:tye_default_project_manager> --owner-failure)
set_tests_properties(real_scene_owner_registration_failure PROPERTIES TIMEOUT 30 RUN_SERIAL TRUE)
add_test(NAME real_scene_read_admission_diagnostic COMMAND real_module_acceptance_tests
    "${TYE_REAL_FOUNDATION_V1}" "${TYE_REAL_FOUNDATION_V2}"
    "${TYE_REAL_LAUNCHER_V1}" "${TYE_REAL_LAUNCHER_V2}"
    "${TYE_REAL_ECS_V1}" "${TYE_REAL_ECS_V2}"
    "${TYE_REAL_GAMEPLAY_V1}" "${TYE_REAL_GAMEPLAY_V2}"
    "${TYE_REAL_FAULT_V1}" "${TYE_REAL_FAULT_V2}"
    "${TYE_REAL_SCENE_CATALOG_V1}" "${TYE_REAL_SCENE_CATALOG_V2}"
    "${TYE_REAL_SCENE_IMPORTER}" "${TYE_REAL_DIAGNOSTIC_CONSUMER}" "${TYE_REAL_DIAGNOSTIC_JSON}"
    $<TARGET_FILE:tye_default_project_manager> --admission-diagnostic)
set_tests_properties(real_scene_read_admission_diagnostic PROPERTIES TIMEOUT 20 RUN_SERIAL TRUE)
# Preserve the original runnable native/managed Scene scenario, including its
# post-CoreFatal diagnostics. New F3 passes cannot close its historical failure.
add_test(NAME real_module_legacy_native_scene COMMAND real_module_legacy_scene_tests
    "${TYE_REAL_FOUNDATION_V1}" "${TYE_REAL_FOUNDATION_V2}"
    "${TYE_REAL_LAUNCHER_V1}" "${TYE_REAL_LAUNCHER_V2}"
    "${TYE_REAL_MODULE_OUTPUT_DIR}/tye_real_ecs_legacy_v1${CMAKE_SHARED_LIBRARY_SUFFIX}"
    "${TYE_REAL_MODULE_OUTPUT_DIR}/tye_real_ecs_legacy_v2${CMAKE_SHARED_LIBRARY_SUFFIX}"
    "${TYE_REAL_MODULE_OUTPUT_DIR}/tye_real_gameplay_legacy_v1${CMAKE_SHARED_LIBRARY_SUFFIX}"
    "${TYE_REAL_MODULE_OUTPUT_DIR}/tye_real_gameplay_legacy_v2${CMAKE_SHARED_LIBRARY_SUFFIX}"
    "${TYE_REAL_FAULT_V1}" "${TYE_REAL_FAULT_V2}"
    "${TYE_REAL_SCENE_CATALOG_V1}" "${TYE_REAL_SCENE_CATALOG_V2}"
    "${TYE_REAL_SCENE_IMPORTER}" "${TYE_REAL_DIAGNOSTIC_CONSUMER}"
    "${CMAKE_BINARY_DIR}/Testing/Tmp/legacy-scene-diagnostic.json")
set_tests_properties(real_module_legacy_native_scene PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE LABELS "legacy-corefatal")
add_test(NAME real_module_diagnostic_consumer
    COMMAND "${TYE_REAL_DIAGNOSTIC_CONSUMER}"
        "${TYE_REAL_DIAGNOSTIC_JSON}")
set_tests_properties(real_module_diagnostic_consumer PROPERTIES
    DEPENDS real_module_extension_acceptance TIMEOUT 10 RUN_SERIAL TRUE)
set(TYE_REAL_RUNTIME_LIBRARIES
    "${TYE_REAL_FOUNDATION_V1};${TYE_REAL_FOUNDATION_V2};${TYE_REAL_LAUNCHER_V1};${TYE_REAL_LAUNCHER_V2};${TYE_REAL_ECS_V1};${TYE_REAL_ECS_V2};${TYE_REAL_GAMEPLAY_V1};${TYE_REAL_GAMEPLAY_V2};${TYE_REAL_FAULT_V1};${TYE_REAL_FAULT_V2}")
list(APPEND TYE_REAL_RUNTIME_LIBRARIES "${TYE_REAL_MODULE_OUTPUT_DIR}/tye_g2_launcher${CMAKE_SHARED_LIBRARY_SUFFIX}")
list(APPEND TYE_REAL_RUNTIME_LIBRARIES "${TYE_REAL_MODULE_OUTPUT_DIR}/tye_g2_process_main${CMAKE_SHARED_LIBRARY_SUFFIX}")
add_test(NAME real_module_install_dependency_boundary
    COMMAND "${CMAKE_COMMAND}"
        -DCOMPILE_COMMANDS=${TYE_REAL_MODULE_BINARY_DIR}/compile_commands.json
        -DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}
        -DSDK_PREFIX=${TYE_REAL_MODULE_SDK_PREFIX_B}
        -DCONTRACT_ROOT=${CMAKE_CURRENT_SOURCE_DIR}/tests/external/RealModules
        -DMODULE_SOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}/tests/external/RealModules
        -DSHARED_LIBRARY_SUFFIX=${CMAKE_SHARED_LIBRARY_SUFFIX}
        -DNM=${CMAKE_NM}
        -DOTOOL=/usr/bin/otool
        "-DRUNTIME_LIBRARIES=${TYE_REAL_RUNTIME_LIBRARIES}"
        "-DCATALOG_LIBRARIES=${TYE_REAL_SCENE_CATALOG_V1};${TYE_REAL_SCENE_CATALOG_V2}"
        -DIMPORTER_LIBRARY=${TYE_REAL_SCENE_IMPORTER}
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/modules/CheckRealModuleAcceptanceBoundary.cmake")
set_tests_properties(real_module_install_dependency_boundary PROPERTIES
    DEPENDS real_module_extension_acceptance TIMEOUT 30 RUN_SERIAL TRUE)

add_executable(runtime_configuration_tests
    tests/integration/RuntimeConfigurationTests.cpp)
target_include_directories(runtime_configuration_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/engine/source")
target_link_libraries(runtime_configuration_tests PRIVATE
    tye_default_startup_adapter)
add_dependencies(runtime_configuration_tests
    tye_default_project_manager
    tye_legacy_project_manager_fixture
    tye_runtime_module_fixture_v1)
add_test(NAME runtime_configuration_startup
    COMMAND runtime_configuration_tests
        $<TARGET_FILE:tye_default_project_manager>
        $<TARGET_FILE:tye_runtime_module_fixture_v1>
        $<TARGET_FILE:tye_legacy_project_manager_fixture>)

add_executable(json_input_limits_tests tests/kernel/JsonInputLimitsTests.cpp)
target_include_directories(json_input_limits_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/engine/source")
target_link_libraries(json_input_limits_tests PRIVATE tye_default_startup_adapter tye_kernel_core_only_contracts)
foreach(json_limit_kind depth bytes string_bytes container_entries nodes)
    add_test(NAME json_input_limit_${json_limit_kind}
        COMMAND json_input_limits_tests ${json_limit_kind})
    set_tests_properties(json_input_limit_${json_limit_kind} PROPERTIES TIMEOUT 10)
endforeach()

add_executable(project_manager_session_tests
    tests/modules/ProjectManagerSessionTests.cpp)
target_include_directories(project_manager_session_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/engine/source"
    ${TYE_MODULE_SDK_BUILD_INCLUDE_ROOTS})
target_link_libraries(project_manager_session_tests PRIVATE
    tye_runtime_control
    TYE::ProjectManagerContract)
add_dependencies(project_manager_session_tests
    tye_default_project_manager)
add_test(NAME project_manager_session_lifecycle
    COMMAND project_manager_session_tests
        $<TARGET_FILE:tye_default_project_manager>)

add_executable(default_project_monitor_tests tests/kernel/DefaultProjectMonitorTests.cpp)
target_compile_features(default_project_monitor_tests PRIVATE cxx_std_20)
target_compile_definitions(default_project_monitor_tests PRIVATE
    TYE_PROJECT_CMAKE_PATH="${CMAKE_COMMAND}")
target_include_directories(default_project_monitor_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/engine/source"
    "${TYE_DEFAULT_START_CONTENT_HEADER_ROOT}"
    "${TYE_EDITOR_BUILD_HEADER_ROOT}")
target_link_libraries(default_project_monitor_tests PRIVATE
    tye_default_startup_adapter
    tye_bootstrapper
    tye_bootstrapper_internal_contract
    tye_executor_internal_contract
    tye_module_internal_contract
    tye_resource_internal_contract
    tye_runtime_internal_contract
    tye_scheduler_internal_contract
    tye_world_internal_contract)
foreach(_project_monitor_case scope exception explicit)
    add_test(NAME default_project_monitor_${_project_monitor_case}
        COMMAND default_project_monitor_tests ${_project_monitor_case})
    set_tests_properties(default_project_monitor_${_project_monitor_case} PROPERTIES TIMEOUT 10)
endforeach()

add_executable(project_world_open_cleanup_tests tests/modules/ProjectWorldOpenCleanupTests.cpp)
target_compile_features(project_world_open_cleanup_tests PRIVATE cxx_std_20)
target_include_directories(project_world_open_cleanup_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/engine/source" "${TYE_EDITOR_BUILD_HEADER_ROOT}")
target_link_libraries(project_world_open_cleanup_tests PRIVATE tye_default_startup_adapter)
foreach(_world_open_cleanup_case full-queue cancelled-cleanup queued-activation published-paused failure-storage)
    add_test(NAME project_world_open_cleanup_${_world_open_cleanup_case}
        COMMAND project_world_open_cleanup_tests ${_world_open_cleanup_case})
    set_tests_properties(project_world_open_cleanup_${_world_open_cleanup_case} PROPERTIES TIMEOUT 15)
endforeach()

add_executable(project_action_failure_tests tests/modules/ProjectActionFailureTests.cpp)
if(TYE_BUILD_STAGE2_WINDOW_SDL3)
    add_executable(project_workspace_draft_tests tests/modules/ProjectWorkspaceDraftTests.cpp)
    target_compile_features(project_workspace_draft_tests PRIVATE cxx_std_20)
    target_include_directories(project_workspace_draft_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/engine/source")
    target_link_libraries(project_workspace_draft_tests PRIVATE tye_default_startup_adapter)
    add_dependencies(project_workspace_draft_tests tye_default_project_manager tye_window_sdl3)
    add_test(NAME project_workspace_draft_recovery COMMAND project_workspace_draft_tests
        "$<TARGET_FILE:tye_default_project_manager>.manifest.json" $<TARGET_FILE:tye_window_sdl3>)
    set_tests_properties(project_workspace_draft_recovery PROPERTIES TIMEOUT 20)
endif()
target_compile_features(project_action_failure_tests PRIVATE cxx_std_20)
target_compile_definitions(project_action_failure_tests PRIVATE
    TYE_PROJECT_CMAKE_PATH="${CMAKE_COMMAND}")
target_include_directories(project_action_failure_tests PRIVATE
    "${TYE_DEFAULT_START_CONTENT_HEADER_ROOT}"
    "${CMAKE_CURRENT_SOURCE_DIR}/engine/source" "${TYE_EDITOR_BUILD_HEADER_ROOT}")
target_link_libraries(project_action_failure_tests PRIVATE
    tye_default_startup_adapter
    tye_bootstrapper
    tye_bootstrapper_internal_contract
    tye_executor_internal_contract
    tye_module_internal_contract
    tye_resource_internal_contract
    tye_runtime_internal_contract
    tye_scheduler_internal_contract
    tye_world_internal_contract)
foreach(_project_action_failure_case workspace directory)
    add_test(NAME project_action_failure_${_project_action_failure_case}
        COMMAND project_action_failure_tests ${_project_action_failure_case})
    set_tests_properties(project_action_failure_${_project_action_failure_case} PROPERTIES TIMEOUT 15)
endforeach()

add_executable(project_manager_identity_tests tests/modules/ProjectManagerIdentityTests.cpp)
add_executable(project_world_authority_tests tests/modules/ProjectWorldAuthorityTests.cpp)
add_executable(project_author_file_tests tests/modules/ProjectAuthorFileTests.cpp)
add_executable(project_author_batch_tests tests/modules/ProjectAuthorBatchTests.cpp)
target_compile_features(project_author_batch_tests PRIVATE cxx_std_20)
target_link_libraries(project_author_batch_tests PRIVATE TYE::ProjectManagerContract)
target_compile_definitions(project_author_batch_tests PRIVATE TYE_RUNTIME_MODULE_BUILD_ID=1ULL)
add_test(NAME project_author_batch COMMAND project_author_batch_tests)
set_tests_properties(project_author_batch PROPERTIES TIMEOUT 30)
add_executable(project_asset_identity_tests tests/modules/ProjectAssetIdentityTests.cpp)
add_executable(project_content_file_tests tests/modules/ProjectContentFilesTests.cpp)
target_compile_features(project_content_file_tests PRIVATE cxx_std_20)
target_link_libraries(project_content_file_tests PRIVATE TYE::ProjectManagerContract TYE::EcsContracts)
target_include_directories(project_content_file_tests PRIVATE "${TYE_EDITOR_BUILD_HEADER_ROOT}")
target_include_directories(project_content_file_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/packages/SceneContent/Runtime" "${CMAKE_CURRENT_SOURCE_DIR}/packages/SceneDocument/Runtime")
target_compile_definitions(project_content_file_tests PRIVATE TYE_RUNTIME_MODULE_BUILD_ID=1ULL)
add_executable(project_material_author_tests tests/packages/ProjectMaterialAuthorTests.cpp)
target_compile_features(project_material_author_tests PRIVATE cxx_std_20)
target_link_libraries(project_material_author_tests PRIVATE TYE::ProjectManagerContract TYE::EcsContracts TYE::RenderContracts)
function(tye_material_author_fixture)
    set(TYE_RENDER_SOURCE_ROWS "    SourceAsset{\"Test.pipeline.json\",\"{}\"},")
    set(TYE_RENDER_PIPELINE_ROWS "    PipelineAsset{\"Test.pipeline.json\",1,1},")
    configure_file(templates/EmptyProject/Source/Assets/Rendering/DefaultPipeline.hpp.in
        "${CMAKE_CURRENT_BINARY_DIR}/material-fixture/DefaultPipeline.hpp" @ONLY)
endfunction()
tye_material_author_fixture()
target_include_directories(project_material_author_tests PRIVATE "${TYE_EDITOR_BUILD_HEADER_ROOT}"
    "${CMAKE_CURRENT_BINARY_DIR}/material-fixture" "${TYE_RENDER_PIPELINE_BUILD_HEADER_ROOT}" "${TYE_RENDER_ASSETS_BUILD_HEADER_ROOT}"
    "${CMAKE_CURRENT_SOURCE_DIR}/packages/SceneContent/Runtime" "${CMAKE_CURRENT_SOURCE_DIR}/packages/SceneDocument/Runtime")
target_compile_definitions(project_material_author_tests PRIVATE TYE_RUNTIME_MODULE_BUILD_ID=1ULL)
add_test(NAME project_material_author COMMAND project_material_author_tests)
set_tests_properties(project_material_author PROPERTIES TIMEOUT 30)
add_test(NAME project_content_file COMMAND project_content_file_tests)
set_tests_properties(project_content_file PROPERTIES TIMEOUT 30)
if(TYE_BUILD_STAGE2_ECS)
    add_executable(project_content_lifecycle_tests tests/modules/ProjectContentLifecycleTests.cpp)
    target_link_libraries(project_content_lifecycle_tests PRIVATE stage2_content_authoring_owners)
    target_compile_definitions(project_content_lifecycle_tests PRIVATE TYE_RUNTIME_MODULE_BUILD_ID=1ULL)
    add_test(NAME project_content_lifecycle COMMAND project_content_lifecycle_tests)
    set_tests_properties(project_content_lifecycle PROPERTIES TIMEOUT 30)
endif()
target_compile_features(project_asset_identity_tests PRIVATE cxx_std_20)
target_link_libraries(project_asset_identity_tests PRIVATE TYE::ProjectManagerContract)
target_compile_definitions(project_asset_identity_tests PRIVATE TYE_RUNTIME_MODULE_BUILD_ID=1ULL)
add_test(NAME project_asset_identity COMMAND project_asset_identity_tests)
set_tests_properties(project_asset_identity PROPERTIES TIMEOUT 20)
target_compile_features(project_author_file_tests PRIVATE cxx_std_20)
target_link_libraries(project_author_file_tests PRIVATE TYE::ProjectManagerContract)
target_compile_definitions(project_author_file_tests PRIVATE TYE_RUNTIME_MODULE_BUILD_ID=1ULL)
add_test(NAME project_author_file COMMAND project_author_file_tests)
set_tests_properties(project_author_file PROPERTIES TIMEOUT 20)
target_compile_features(project_world_authority_tests PRIVATE cxx_std_20)
target_link_libraries(project_world_authority_tests PRIVATE TYE::ProjectManagerContract)
target_compile_definitions(project_world_authority_tests PRIVATE TYE_RUNTIME_MODULE_BUILD_ID=1ULL)
add_test(NAME project_world_authority COMMAND project_world_authority_tests)
set_tests_properties(project_world_authority PROPERTIES TIMEOUT 20)
target_compile_features(project_manager_identity_tests PRIVATE cxx_std_20)
target_link_libraries(project_manager_identity_tests PRIVATE TYE::ProjectManagerContract)
target_compile_definitions(project_manager_identity_tests PRIVATE TYE_RUNTIME_MODULE_BUILD_ID=1ULL)
foreach(_project_identity_case session candidate generation edit_begin edit_prepare revision artifact)
    add_test(NAME project_manager_identity_${_project_identity_case}
        COMMAND project_manager_identity_tests ${_project_identity_case})
    set_tests_properties(project_manager_identity_${_project_identity_case} PROPERTIES TIMEOUT 20)
endforeach()
add_executable(project_manager_refresh_tests tests/modules/ProjectManagerRefreshTests.cpp)
target_compile_features(project_manager_refresh_tests PRIVATE cxx_std_20)
target_link_libraries(project_manager_refresh_tests PRIVATE TYE::ProjectManagerContract)
target_compile_definitions(project_manager_refresh_tests PRIVATE TYE_RUNTIME_MODULE_BUILD_ID=1ULL)
foreach(_project_refresh_case manifest profile world missing_profile open_manifest open_profile open_world preserved_timestamp plugin_overlap temporary_sink)
    add_test(NAME project_manager_refresh_${_project_refresh_case}
        COMMAND project_manager_refresh_tests ${_project_refresh_case})
    set_tests_properties(project_manager_refresh_${_project_refresh_case} PROPERTIES TIMEOUT 20)
endforeach()
add_executable(project_manager_build_publication_tests tests/modules/ProjectManagerBuildPublicationTests.cpp)
target_compile_features(project_manager_build_publication_tests PRIVATE cxx_std_20)
target_link_libraries(project_manager_build_publication_tests PRIVATE TYE::ProjectManagerContract)
target_compile_definitions(project_manager_build_publication_tests PRIVATE TYE_RUNTIME_MODULE_BUILD_ID=1ULL)
add_test(NAME project_manager_build_publication COMMAND project_manager_build_publication_tests)
set_tests_properties(project_manager_build_publication PROPERTIES TIMEOUT 20)
add_executable(project_manager_plugin_input_tests tests/modules/ProjectManagerPluginInputTests.cpp)
target_compile_features(project_manager_plugin_input_tests PRIVATE cxx_std_20)
target_link_libraries(project_manager_plugin_input_tests PRIVATE TYE::ProjectManagerContract)
target_compile_definitions(project_manager_plugin_input_tests PRIVATE TYE_RUNTIME_MODULE_BUILD_ID=1ULL)
foreach(_project_plugin_input_case
        open_catalog open_plugin open_module
        refresh_catalog refresh_plugin refresh_module refresh_unselected
        commit_catalog commit_plugin commit_module
        missing_catalog missing_plugin missing_module)
    add_test(NAME project_manager_plugin_input_${_project_plugin_input_case}
        COMMAND project_manager_plugin_input_tests ${_project_plugin_input_case})
    set_tests_properties(project_manager_plugin_input_${_project_plugin_input_case} PROPERTIES TIMEOUT 20)
endforeach()
add_executable(project_manager_edit_input_tests tests/modules/ProjectManagerEditInputTests.cpp)
target_compile_features(project_manager_edit_input_tests PRIVATE cxx_std_20)
target_link_libraries(project_manager_edit_input_tests PRIVATE TYE::ProjectManagerContract)
target_compile_definitions(project_manager_edit_input_tests PRIVATE TYE_RUNTIME_MODULE_BUILD_ID=1ULL)
foreach(_project_edit_input_case
        begin_project begin_world begin_catalog begin_plugin begin_module
        prepare_project prepare_world prepare_catalog prepare_plugin prepare_module
        apply_world apply_world_changed apply_world_module apply_world_module_changed)
    add_test(NAME project_manager_edit_input_${_project_edit_input_case}
        COMMAND project_manager_edit_input_tests ${_project_edit_input_case})
    set_tests_properties(project_manager_edit_input_${_project_edit_input_case} PROPERTIES TIMEOUT 20)
endforeach()
add_executable(project_manager_atomic_write_tests tests/modules/ProjectManagerAtomicWriteTests.cpp)
target_compile_features(project_manager_atomic_write_tests PRIVATE cxx_std_20)
target_link_libraries(project_manager_atomic_write_tests PRIVATE TYE::ProjectManagerContract)
target_compile_definitions(project_manager_atomic_write_tests PRIVATE TYE_RUNTIME_MODULE_BUILD_ID=1ULL)
add_test(NAME project_manager_atomic_write COMMAND project_manager_atomic_write_tests)
set_tests_properties(project_manager_atomic_write PROPERTIES TIMEOUT 20)
add_executable(project_manager_build_cleanup_tests tests/modules/ProjectManagerBuildCleanupTests.cpp)
target_compile_features(project_manager_build_cleanup_tests PRIVATE cxx_std_20)
target_link_libraries(project_manager_build_cleanup_tests PRIVATE TYE::ProjectManagerContract)
target_compile_definitions(project_manager_build_cleanup_tests PRIVATE TYE_RUNTIME_MODULE_BUILD_ID=1ULL)
add_test(NAME project_manager_build_cleanup COMMAND project_manager_build_cleanup_tests)
set_tests_properties(project_manager_build_cleanup PROPERTIES TIMEOUT 20)
add_executable(project_manager_build_input_tests tests/modules/ProjectManagerBuildInputTests.cpp)
target_compile_features(project_manager_build_input_tests PRIVATE cxx_std_20)
target_link_libraries(project_manager_build_input_tests PRIVATE TYE::ProjectManagerContract)
target_compile_definitions(project_manager_build_input_tests PRIVATE TYE_RUNTIME_MODULE_BUILD_ID=1ULL)
add_test(NAME project_manager_build_input COMMAND project_manager_build_input_tests)
set_tests_properties(project_manager_build_input PROPERTIES TIMEOUT 20)
add_executable(project_manager_plugin_rollback_tests tests/modules/ProjectManagerPluginRollbackTests.cpp)
target_compile_features(project_manager_plugin_rollback_tests PRIVATE cxx_std_20)
target_link_libraries(project_manager_plugin_rollback_tests PRIVATE TYE::ProjectManagerContract)
target_compile_definitions(project_manager_plugin_rollback_tests PRIVATE TYE_RUNTIME_MODULE_BUILD_ID=1ULL)
foreach(_plugin_rollback_case IN ITEMS created renamed catalog catalog_read committed provider_path shared_path cleanup retire)
    add_test(NAME project_manager_plugin_rollback_${_plugin_rollback_case}
        COMMAND project_manager_plugin_rollback_tests ${_plugin_rollback_case})
    set_tests_properties(project_manager_plugin_rollback_${_plugin_rollback_case} PROPERTIES TIMEOUT 20)
endforeach()

add_executable(stage2_project_workbench_integration_test
    tests/external/Stage2Workbench/ProjectBuildPanelRealHostTests.cpp
    tools/editor/stage2_workbench/ProjectEditorScript.cpp
    tools/editor/stage2_workbench/EditorUiBridge.cpp
    modules/ordinary/Editor/base/EditorWorld.cpp
    modules/ordinary/Ui/base/UiWorld.cpp)
target_compile_features(stage2_project_workbench_integration_test PRIVATE cxx_std_20)
target_include_directories(stage2_project_workbench_integration_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/engine/source"
    "${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary"
    "${CMAKE_CURRENT_SOURCE_DIR}/modules/core"
    "${CMAKE_CURRENT_SOURCE_DIR}/modules/launcher"
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/editor"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests")
target_link_libraries(stage2_project_workbench_integration_test PRIVATE
    tye_default_startup_adapter
    tye_bootstrapper)
add_dependencies(stage2_project_workbench_integration_test
    tye_default_project_manager)
add_test(NAME stage2_project_workbench_integration
    COMMAND stage2_project_workbench_integration_test
        $<TARGET_FILE:tye_default_project_manager>)
set_tests_properties(stage2_project_workbench_integration PROPERTIES TIMEOUT 30)
add_test(NAME bootstrapper_runtime_configuration
    COMMAND "${CMAKE_COMMAND}"
        -DHOST=$<TARGET_FILE:tye_host>
        -DPROJECT_MANAGER=$<TARGET_FILE:tye_default_project_manager>
        -DMODULE_FIXTURE=$<TARGET_FILE:tye_runtime_module_fixture_v1>
        -DTEST_ROOT=${CMAKE_BINARY_DIR}/configured-host-test
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/RunConfiguredHost.cmake")

add_executable(project_manager_api_compile
    tests/modules/ProjectManagerApiCompile.cpp)
target_compile_features(project_manager_api_compile PRIVATE cxx_std_20)
target_link_libraries(project_manager_api_compile PRIVATE
    TYE::ProjectManagerContract)
add_test(NAME project_manager_api_contract
    COMMAND project_manager_api_compile)

add_executable(path_contract_tests tests/kernel/PathContractTests.cpp)
target_compile_features(path_contract_tests PRIVATE cxx_std_20)
target_link_libraries(path_contract_tests PRIVATE TYE::ModuleSdk)
add_test(NAME project_path_contract
    COMMAND path_contract_tests)

add_test(NAME project_runtime_dependency_boundaries
    COMMAND "${CMAKE_COMMAND}"
        -DRUNTIME_CONTROL_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}/engine/source/RuntimeControl
        -DPROJECT_MANAGER_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary/ProjectManager
        -DRESOURCE_MANAGER_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}/engine/source/ResourceManager
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/modules/CheckProjectRuntimeBoundaries.cmake")

add_test(NAME kernel_include_contract_boundaries
    COMMAND "${CMAKE_COMMAND}"
        -DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}
        -DCOMPILE_COMMANDS=${CMAKE_BINARY_DIR}/compile_commands.json
        -DMODULE_SDK_BUILD_ROOT=${TYE_MODULE_SDK_BUILD_HEADER_ROOT}
        -DRUNTIME_MODULE_REGISTRY_FILE=${TYE_RUNTIME_MODULE_REGISTRY_FILE}
        ${TYE_RUNTIME_MODULE_LIBRARY_ARGS}
        ${TYE_RUNTIME_MODULE_NM_ARG}
        -DOTOOL=/usr/bin/otool
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/kernel/CheckIncludeContractBoundaries.cmake")

add_test(NAME runtime_module_include_extension_rejection
    COMMAND "${CMAKE_COMMAND}"
        -DCMAKE_COMMAND_PATH=${CMAKE_COMMAND}
        -DCHECKER=${CMAKE_CURRENT_SOURCE_DIR}/tests/kernel/CheckIncludeContractBoundaries.cmake
        -DTEST_ROOT=${CMAKE_BINARY_DIR}/Testing/Tmp/runtime-module-include-extensions
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/kernel/CheckIncludeContractExtensions.cmake")

add_test(NAME private_include_contract_rejection
    COMMAND "${CMAKE_COMMAND}"
        -DCXX_COMPILER=${CMAKE_CXX_COMPILER}
        -DTEST_ROOT=${CMAKE_BINARY_DIR}/Testing/Tmp/private-include-rejection
        -DSDK_INCLUDE=${TYE_MODULE_SDK_BUILD_HEADER_ROOT}
        -DPROJECT_INCLUDE=${TYE_PROJECT_MANAGER_BUILD_HEADER_ROOT}
        -DOSX_SYSROOT=${CMAKE_OSX_SYSROOT}
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/kernel/CheckPrivateHeaderRejection.cmake")

if(APPLE)
    add_test(NAME project_manager_single_export
        COMMAND "${CMAKE_COMMAND}"
            -DNM=${CMAKE_NM}
            -DLIBRARY=$<TARGET_FILE:tye_default_project_manager>
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/modules/CheckProjectManagerExports.cmake")
endif()

add_executable(runtime_control_tests
    tests/integration/RuntimeControlTests.cpp)
target_include_directories(runtime_control_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/engine/source"
    ${TYE_MODULE_SDK_BUILD_INCLUDE_ROOTS})
target_link_libraries(runtime_control_tests PRIVATE
    tye_default_startup_adapter)
add_dependencies(runtime_control_tests
    tye_runtime_module_fixture_grant
    tye_default_project_manager
    tye_runtime_module_fixture_v1
    tye_runtime_module_fixture_v2
    tye_runtime_module_fixture_other
    tye_runtime_module_fixture_isolated_v1
    tye_runtime_module_fixture_isolated_v2
    tye_runtime_module_fixture_control_v1
    tye_runtime_module_fixture_control_v2)
add_test(NAME runtime_control_transactions
    COMMAND runtime_control_tests
        $<TARGET_FILE:tye_default_project_manager>
        $<TARGET_FILE:tye_runtime_module_fixture_v1>
        $<TARGET_FILE:tye_runtime_module_fixture_v2>
        $<TARGET_FILE:tye_runtime_module_fixture_other>
        $<TARGET_FILE:tye_runtime_module_fixture_isolated_v1>
        $<TARGET_FILE:tye_runtime_module_fixture_isolated_v2>
        $<TARGET_FILE:tye_runtime_module_fixture_control_v1>
        $<TARGET_FILE:tye_runtime_module_fixture_control_v2>
        $<TARGET_FILE:tye_runtime_module_fixture_grant>)
set_tests_properties(runtime_control_transactions PROPERTIES TIMEOUT 30)
add_test(NAME runtime_ticket_history_failure COMMAND runtime_control_tests --ticket-history-failure)
set_tests_properties(runtime_ticket_history_failure PROPERTIES TIMEOUT 15)
add_test(NAME runtime_public_ticket_identities COMMAND runtime_control_tests --public-ticket-identities)
set_tests_properties(runtime_public_ticket_identities PROPERTIES TIMEOUT 15)
add_executable(runtime_request_dispatch_allocation_tests tests/integration/RuntimeRequestDispatchAllocationTests.cpp)
target_compile_definitions(runtime_request_dispatch_allocation_tests PRIVATE TYE_START_METHOD_TESTING=1)
target_include_directories(runtime_request_dispatch_allocation_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/engine/source" "${CMAKE_CURRENT_SOURCE_DIR}/engine/sdk/ModuleSdk/source")
target_link_libraries(runtime_request_dispatch_allocation_tests PRIVATE tye_runtime_control tye_runtime_internal_contract Threads::Threads)
add_dependencies(runtime_request_dispatch_allocation_tests tye_runtime_module_fixture_v1)
add_test(NAME sdk_abi_snapshot_preparation_abort
    COMMAND runtime_request_dispatch_allocation_tests abi-snapshot-abort)
set_tests_properties(sdk_abi_snapshot_preparation_abort PROPERTIES TIMEOUT 15)
add_test(NAME sdk_abi_registry_recovery COMMAND runtime_request_dispatch_allocation_tests abi-registry recovery)
set_tests_properties(sdk_abi_registry_recovery PROPERTIES TIMEOUT 15)
add_test(NAME sdk_work_error_noalloc COMMAND runtime_request_dispatch_allocation_tests sdk-work-error)
set_tests_properties(sdk_work_error_noalloc PROPERTIES TIMEOUT 15)
if(UNIX)
    foreach(_adapter_mutex_route resource-register resource-acquire resource-unregister
            object-add object-find object-take object-reap
            source-export source-snapshot source-release source-detach resource-mint)
        string(REPLACE "-" "_" _adapter_mutex_test ${_adapter_mutex_route})
        add_test(NAME sdk_adapter_facility_${_adapter_mutex_test}
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/diagnostics/CheckFatalAllocation.py"
                "$<TARGET_FILE:runtime_request_dispatch_allocation_tests>" --diagnostic "Host SystemHost synchronization failed"
                abi-registry ${_adapter_mutex_route})
        set_tests_properties(sdk_adapter_facility_${_adapter_mutex_test} PROPERTIES TIMEOUT 12)
    endforeach()
    add_test(NAME diagnostic_facility_failure_runtime
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/diagnostics/CheckFatalAllocation.py"
            "$<TARGET_FILE:runtime_request_dispatch_allocation_tests>" --diagnostic "Host diagnostic synchronization failed"
            fatal-diagnostic-read)
    set_tests_properties(diagnostic_facility_failure_runtime PROPERTIES TIMEOUT 12)
    foreach(_control_mutex_route capture-state capture-watch capture-request capture-coordinator capture-tickets snapshot-state)
        string(REPLACE "-" "_" _control_mutex_test ${_control_mutex_route})
        add_test(NAME runtime_control_facility_${_control_mutex_test}
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/diagnostics/CheckFatalAllocation.py"
                "$<TARGET_FILE:runtime_request_dispatch_allocation_tests>" --diagnostic "Host runtime control synchronization failed"
                fatal-control-mutex ${_control_mutex_route})
        set_tests_properties(runtime_control_facility_${_control_mutex_test} PROPERTIES TIMEOUT 12)
    endforeach()
    foreach(_resource_mutex_route snapshot-provider snapshot-metadata snapshot-lease snapshot-registry host-registry metadata-allocate global-metadata-allocate rollback-relock retired-rollback-provider retired-cleanup-provider)
        string(REPLACE "-" "_" _resource_mutex_test ${_resource_mutex_route})
        add_test(NAME resource_facility_${_resource_mutex_test}
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/diagnostics/CheckFatalAllocation.py"
                "$<TARGET_FILE:runtime_request_dispatch_allocation_tests>" --diagnostic "Host resource synchronization failed"
                fatal-resource-mutex ${_resource_mutex_route})
        set_tests_properties(resource_facility_${_resource_mutex_test} PROPERTIES TIMEOUT 12)
    endforeach()
    foreach(_visibility_facility_route runtime scheduler module world try)
        add_test(NAME publication_visibility_facility_${_visibility_facility_route}
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/diagnostics/CheckFatalAllocation.py"
                "$<TARGET_FILE:runtime_request_dispatch_allocation_tests>" --diagnostic "Host publication visibility synchronization failed"
                visibility-gate ${_visibility_facility_route})
        set_tests_properties(publication_visibility_facility_${_visibility_facility_route} PROPERTIES TIMEOUT 12)
    endforeach()
    foreach(_module_facility_route cleanup preferred resident query)
        add_test(NAME module_facility_${_module_facility_route}
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/diagnostics/CheckFatalAllocation.py"
                "$<TARGET_FILE:runtime_request_dispatch_allocation_tests>" --diagnostic "Host module synchronization failed"
                module-mutex ${_module_facility_route} $<TARGET_FILE:tye_runtime_module_fixture_v1>)
        set_tests_properties(module_facility_${_module_facility_route} PROPERTIES TIMEOUT 12)
    endforeach()
    foreach(_progress_facility_route signal-lock executor-lock executor-wait)
        string(REPLACE "-" "_" _progress_facility_test ${_progress_facility_route})
        add_test(NAME async_progress_facility_${_progress_facility_test}
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/diagnostics/CheckFatalAllocation.py"
                "$<TARGET_FILE:runtime_request_dispatch_allocation_tests>" --diagnostic "Host async progress synchronization failed"
                progress-wait ${_progress_facility_route})
        set_tests_properties(async_progress_facility_${_progress_facility_test} PROPERTIES TIMEOUT 12)
    endforeach()
    foreach(_trace_facility_route start adapter stop graph)
        add_test(NAME execution_trace_facility_${_trace_facility_route}
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/diagnostics/CheckFatalAllocation.py"
                "$<TARGET_FILE:runtime_request_dispatch_allocation_tests>" --diagnostic "Host execution trace synchronization failed"
                trace-mutex ${_trace_facility_route})
        set_tests_properties(execution_trace_facility_${_trace_facility_route} PROPERTIES TIMEOUT 12)
    endforeach()
    foreach(_host_facility_route diagnostic-state diagnostic-binding runtime-state runtime-binding plan bind-relock)
        string(REPLACE "-" "_" _host_facility_test ${_host_facility_route})
        add_test(NAME system_host_facility_${_host_facility_test}
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/diagnostics/CheckFatalAllocation.py"
                "$<TARGET_FILE:runtime_request_dispatch_allocation_tests>" --diagnostic "Host SystemHost synchronization failed"
                system-host-mutex ${_host_facility_route})
        set_tests_properties(system_host_facility_${_host_facility_test} PROPERTIES TIMEOUT 12)
    endforeach()
    foreach(_scheduler_facility_route diagnostic runtime snapshot relock)
        add_test(NAME scheduler_registry_facility_${_scheduler_facility_route}
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/diagnostics/CheckFatalAllocation.py"
                "$<TARGET_FILE:runtime_request_dispatch_allocation_tests>" --diagnostic "Host scheduler registry synchronization failed"
                scheduler-registry ${_scheduler_facility_route})
        set_tests_properties(scheduler_registry_facility_${_scheduler_facility_route} PROPERTIES TIMEOUT 12)
    endforeach()
endif()
add_test(NAME async_progress_wait_normal COMMAND runtime_request_dispatch_allocation_tests progress-wait normal)
set_tests_properties(async_progress_wait_normal PROPERTIES TIMEOUT 15)
add_test(NAME execution_trace_synchronization_recovery COMMAND runtime_request_dispatch_allocation_tests trace-mutex recovery)
set_tests_properties(execution_trace_synchronization_recovery PROPERTIES TIMEOUT 15)
add_test(NAME system_host_diagnostic_recovery COMMAND runtime_request_dispatch_allocation_tests system-host-mutex recovery)
set_tests_properties(system_host_diagnostic_recovery PROPERTIES TIMEOUT 15)
add_test(NAME scheduler_registry_diagnostic_recovery COMMAND runtime_request_dispatch_allocation_tests scheduler-registry recovery)
set_tests_properties(scheduler_registry_diagnostic_recovery PROPERTIES TIMEOUT 15)
add_test(NAME module_diagnostic_allocation_recovery COMMAND runtime_request_dispatch_allocation_tests
    module-mutex allocation $<TARGET_FILE:tye_runtime_module_fixture_v1>)
set_tests_properties(module_diagnostic_allocation_recovery PROPERTIES TIMEOUT 15)
add_test(NAME publication_visibility_real_contention COMMAND runtime_request_dispatch_allocation_tests visibility-gate contention)
set_tests_properties(publication_visibility_real_contention PROPERTIES TIMEOUT 15)
add_test(NAME resource_diagnostic_real_contention COMMAND runtime_request_dispatch_allocation_tests resource-diagnostic-contention)
set_tests_properties(resource_diagnostic_real_contention PROPERTIES TIMEOUT 15)
add_test(NAME resource_release_owner_interleave
    COMMAND runtime_request_dispatch_allocation_tests resource-release-owner)
set_tests_properties(resource_release_owner_interleave PROPERTIES TIMEOUT 15)
add_test(NAME resource_cleanup_owner_interleave
    COMMAND runtime_request_dispatch_allocation_tests resource-cleanup-owner)
set_tests_properties(resource_cleanup_owner_interleave PROPERTIES TIMEOUT 15)
if(UNIX)
    add_test(NAME resource_provider_wait_facility
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/diagnostics/CheckFatalAllocation.py"
            "$<TARGET_FILE:runtime_request_dispatch_allocation_tests>" --diagnostic "Host resource synchronization failed"
            provider-shutdown-wait fatal)
    set_tests_properties(resource_provider_wait_facility PROPERTIES TIMEOUT 12)
    add_test(NAME resource_provider_wait_drain
        COMMAND runtime_request_dispatch_allocation_tests provider-shutdown-wait normal)
    set_tests_properties(resource_provider_wait_drain PROPERTIES TIMEOUT 15)
endif()
add_test(NAME runtime_diagnostic_snapshot_identity COMMAND runtime_request_dispatch_allocation_tests diagnostic-snapshot)
set_tests_properties(runtime_diagnostic_snapshot_identity PROPERTIES TIMEOUT 15)
add_test(NAME runtime_pending_budget_value_lifetime COMMAND runtime_request_dispatch_allocation_tests pending-budget
    $<TARGET_FILE:tye_runtime_module_fixture_v1>)
set_tests_properties(runtime_pending_budget_value_lifetime PROPERTIES TIMEOUT 15)
add_test(NAME world_shutdown_error_noalloc COMMAND runtime_request_dispatch_allocation_tests world-shutdown-error)
set_tests_properties(world_shutdown_error_noalloc PROPERTIES TIMEOUT 15)
foreach(_runtime_stop_preparation_route failure stop)
    add_test(NAME runtime_stop_run_preparation_${_runtime_stop_preparation_route}
        COMMAND runtime_request_dispatch_allocation_tests stop-preparation ${_runtime_stop_preparation_route})
    set_tests_properties(runtime_stop_run_preparation_${_runtime_stop_preparation_route} PROPERTIES TIMEOUT 15)
endforeach()
add_test(NAME scheduler_empty_quiesce_allocation COMMAND runtime_request_dispatch_allocation_tests empty-quiesce)
set_tests_properties(scheduler_empty_quiesce_allocation PROPERTIES TIMEOUT 15)
add_test(NAME runtime_preparation_snapshot_allocation COMMAND runtime_request_dispatch_allocation_tests prepare)
set_tests_properties(runtime_preparation_snapshot_allocation PROPERTIES TIMEOUT 15)
foreach(_runtime_unload_route direct deferred)
    add_test(NAME runtime_unload_observation_${_runtime_unload_route}
        COMMAND runtime_request_dispatch_allocation_tests unload ${_runtime_unload_route} $<TARGET_FILE:tye_runtime_module_fixture_v1>)
    set_tests_properties(runtime_unload_observation_${_runtime_unload_route} PROPERTIES TIMEOUT 15)
endforeach()
add_test(NAME runtime_dispatch_stable_order COMMAND runtime_request_dispatch_allocation_tests order)
set_tests_properties(runtime_dispatch_stable_order PROPERTIES TIMEOUT 15)
foreach(_runtime_dispatch_route direct deferred)
    foreach(_runtime_dispatch_domain selection submission)
        add_test(NAME runtime_dispatch_allocation_${_runtime_dispatch_route}_${_runtime_dispatch_domain}
            COMMAND runtime_request_dispatch_allocation_tests ${_runtime_dispatch_route} ${_runtime_dispatch_domain})
        set_tests_properties(runtime_dispatch_allocation_${_runtime_dispatch_route}_${_runtime_dispatch_domain} PROPERTIES TIMEOUT 15)
    endforeach()
endforeach()
add_test(NAME runtime_static_uninstall_async_scope COMMAND runtime_control_tests --static-uninstall-async
    $<TARGET_FILE:tye_runtime_module_fixture_v1>)
set_tests_properties(runtime_static_uninstall_async_scope PROPERTIES TIMEOUT 15)
add_test(NAME runtime_request_identity_exhaustion COMMAND runtime_control_tests --request-identity-exhaustion
    $<TARGET_FILE:tye_runtime_module_fixture_v1>)
set_tests_properties(runtime_request_identity_exhaustion PROPERTIES TIMEOUT 15)
add_test(NAME runtime_module_source_watch COMMAND runtime_control_tests --source-watch
    $<TARGET_FILE:tye_runtime_module_fixture_v1>
    $<TARGET_FILE:tye_runtime_module_fixture_v2>)
set_tests_properties(runtime_module_source_watch PROPERTIES TIMEOUT 15)

add_executable(host_diagnostic_snapshot_fixture
    tests/fixtures/HostDiagnosticSnapshotJsonFixture.cpp)
target_include_directories(host_diagnostic_snapshot_fixture PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/engine/source"
    ${TYE_MODULE_SDK_BUILD_INCLUDE_ROOTS})
target_link_libraries(host_diagnostic_snapshot_fixture PRIVATE
    tye_runtime_control)
add_test(NAME host_diagnostic_snapshot_json_contract
    COMMAND "${CMAKE_COMMAND}"
        -DFIXTURE=$<TARGET_FILE:host_diagnostic_snapshot_fixture>
        -DOUTPUT=${CMAKE_BINARY_DIR}/Testing/Tmp/host-diagnostic-snapshot.json
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/diagnostics/CheckHostDiagnosticSnapshotJson.cmake")
set_tests_properties(host_diagnostic_snapshot_json_contract PROPERTIES
    TIMEOUT 10)
add_test(NAME execution_diagnostic_json_contract
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/diagnostics/CheckExecutionDiagnostics.py"
        --fixture $<TARGET_FILE:host_diagnostic_snapshot_fixture>
        --input "${CMAKE_BINARY_DIR}/Testing/Tmp/execution-diagnostic-exact.json")
set_tests_properties(execution_diagnostic_json_contract PROPERTIES TIMEOUT 15)

if(APPLE)
    add_executable(runtime_restart_tests
        tests/integration/RuntimeRestartTests.cpp)
    target_include_directories(runtime_restart_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/engine/source"
        ${TYE_MODULE_SDK_BUILD_INCLUDE_ROOTS})
    target_link_libraries(runtime_restart_tests PRIVATE tye_bootstrapper)
    add_dependencies(runtime_restart_tests
        tye_host
        tye_default_project_manager)
    add_test(NAME runtime_project_input_restart
        COMMAND runtime_restart_tests
            $<TARGET_FILE:tye_host>
            $<TARGET_FILE:tye_default_project_manager>)
    set_tests_properties(runtime_project_input_restart PROPERTIES TIMEOUT 15)
    set_tests_properties(runtime_project_input_restart PROPERTIES RUN_SERIAL TRUE)
endif()

add_executable(resource_manager_tests
    tests/kernel/ResourceManagerTests.cpp
    tests/fixtures/LocalResourceCodecs.cpp
    "${TYE_FAKE_IMPORT_AUTHOR}")
add_dependencies(resource_manager_tests
    tye_fake_fbx_resource
    tye_fake_primary_data_catalog
    tye_fake_secondary_data_catalog
    tye_runtime_type_collision_catalog
    tye_stable_type_collision_catalog)
target_include_directories(resource_manager_tests PRIVATE
    "${TYE_FakeFBX_BUILD_HEADER_ROOT}"
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/engine/source"
    "${TYE_GENERATED_DIRECTORY}")
target_link_libraries(resource_manager_tests PRIVATE tye_core tye_runtime_control tye_runtime_internal_contract)
if(MSVC)
    target_compile_options(resource_manager_tests PRIVATE
        /W4 /permissive- /utf-8)
else()
    target_compile_options(resource_manager_tests PRIVATE
        -Wall -Wextra -Wpedantic)
endif()
add_test(NAME resource_manager_interface_import
    COMMAND resource_manager_tests
        $<TARGET_FILE:tye_fake_fbx_resource>
        $<TARGET_FILE:tye_fake_primary_data_catalog>
        $<TARGET_FILE:tye_fake_secondary_data_catalog>
        $<TARGET_FILE:tye_runtime_type_collision_catalog>
        $<TARGET_FILE:tye_stable_type_collision_catalog>)
set_tests_properties(resource_manager_interface_import PROPERTIES TIMEOUT 30)
add_test(NAME resource_hub_preimported_asset COMMAND resource_manager_tests --hub-preimported-asset
    $<TARGET_FILE:tye_fake_fbx_resource> $<TARGET_FILE:tye_fake_primary_data_catalog>
    $<TARGET_FILE:tye_fake_secondary_data_catalog>)
set_tests_properties(resource_hub_preimported_asset PROPERTIES TIMEOUT 15)
add_test(NAME resource_payload_storage_budget COMMAND resource_manager_tests --payload-storage-budget
    $<TARGET_FILE:tye_fake_fbx_resource> $<TARGET_FILE:tye_fake_primary_data_catalog>
    $<TARGET_FILE:tye_fake_secondary_data_catalog>)
set_tests_properties(resource_payload_storage_budget PROPERTIES TIMEOUT 20)
add_test(NAME resource_codec_storage_budget COMMAND resource_manager_tests --codec-storage-budget
    $<TARGET_FILE:tye_fake_fbx_resource> $<TARGET_FILE:tye_fake_primary_data_catalog>
    $<TARGET_FILE:tye_fake_secondary_data_catalog>)
set_tests_properties(resource_codec_storage_budget PROPERTIES TIMEOUT 20)
add_test(NAME resource_lease_metadata_budget COMMAND resource_manager_tests --lease-metadata-budget
    $<TARGET_FILE:tye_fake_fbx_resource> $<TARGET_FILE:tye_fake_primary_data_catalog>
    $<TARGET_FILE:tye_fake_secondary_data_catalog>)
set_tests_properties(resource_lease_metadata_budget PROPERTIES TIMEOUT 20)
add_test(NAME resource_reload_base_storage COMMAND resource_manager_tests --reload-base-storage)
set_tests_properties(resource_reload_base_storage PROPERTIES TIMEOUT 20)
if(UNIX)
    foreach(_payload_facility_route borrow-read borrow-write wait-read wait-write)
        string(REPLACE "-" "_" _payload_facility_test ${_payload_facility_route})
        add_test(NAME resource_payload_facility_${_payload_facility_test}
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/diagnostics/CheckFatalAllocation.py"
                "$<TARGET_FILE:resource_manager_tests>" --diagnostic "Host resource synchronization failed"
                --payload-facility ${_payload_facility_route}
                $<TARGET_FILE:tye_fake_fbx_resource> $<TARGET_FILE:tye_fake_primary_data_catalog>
                $<TARGET_FILE:tye_fake_secondary_data_catalog>)
        set_tests_properties(resource_payload_facility_${_payload_facility_test} PROPERTIES TIMEOUT 12)
    endforeach()
endif()
add_test(NAME runtime_resource_update_publication COMMAND resource_manager_tests --runtime-publication
    $<TARGET_FILE:tye_fake_fbx_resource>
    $<TARGET_FILE:tye_fake_primary_data_catalog>
    $<TARGET_FILE:tye_fake_secondary_data_catalog>)
set_tests_properties(runtime_resource_update_publication PROPERTIES TIMEOUT 15)
add_test(NAME resource_import_output_budget COMMAND resource_manager_tests --import-output-budget
    $<TARGET_FILE:tye_fake_fbx_resource>
    $<TARGET_FILE:tye_fake_primary_data_catalog>
    $<TARGET_FILE:tye_fake_secondary_data_catalog>)
add_test(NAME resource_candidate_cleanup_backpressure COMMAND resource_manager_tests --candidate-cleanup-backpressure
    $<TARGET_FILE:tye_fake_fbx_resource>
    $<TARGET_FILE:tye_fake_primary_data_catalog>
    $<TARGET_FILE:tye_fake_secondary_data_catalog>)
set_tests_properties(resource_import_output_budget resource_candidate_cleanup_backpressure PROPERTIES TIMEOUT 10)
add_test(NAME resource_source_failure_policy COMMAND resource_manager_tests --source-failure-policy
    $<TARGET_FILE:tye_fake_fbx_resource>
    $<TARGET_FILE:tye_fake_primary_data_catalog>
    $<TARGET_FILE:tye_fake_secondary_data_catalog>)
add_test(NAME resource_prepare_concurrency COMMAND resource_manager_tests --source-preparation-quota
    $<TARGET_FILE:tye_fake_fbx_resource>
    $<TARGET_FILE:tye_fake_primary_data_catalog>
    $<TARGET_FILE:tye_fake_secondary_data_catalog>)
set_tests_properties(resource_source_failure_policy resource_prepare_concurrency PROPERTIES TIMEOUT 15)
add_test(NAME resource_pipeline_identity_exhaustion COMMAND resource_manager_tests --pipeline-identities
    $<TARGET_FILE:tye_fake_fbx_resource>
    $<TARGET_FILE:tye_fake_primary_data_catalog>
    $<TARGET_FILE:tye_fake_secondary_data_catalog>)
set_tests_properties(resource_pipeline_identity_exhaustion PROPERTIES TIMEOUT 15)
add_test(NAME resource_configuration_path_contract COMMAND resource_manager_tests --configuration-paths
    $<TARGET_FILE:tye_fake_fbx_resource>
    $<TARGET_FILE:tye_fake_primary_data_catalog>
    $<TARGET_FILE:tye_fake_secondary_data_catalog>)
set_tests_properties(resource_configuration_path_contract PROPERTIES TIMEOUT 15)
add_test(NAME resource_import_final_hash COMMAND resource_manager_tests --import-final-hash
    $<TARGET_FILE:tye_fake_fbx_resource>
    $<TARGET_FILE:tye_fake_primary_data_catalog>
    $<TARGET_FILE:tye_fake_secondary_data_catalog>)
set_tests_properties(resource_import_final_hash PROPERTIES TIMEOUT 15)
add_test(NAME resource_cache_layout_recovery COMMAND resource_manager_tests --cache-layout-recovery
    $<TARGET_FILE:tye_fake_fbx_resource>
    $<TARGET_FILE:tye_fake_primary_data_catalog>
    $<TARGET_FILE:tye_fake_secondary_data_catalog>)
set_tests_properties(resource_cache_layout_recovery PROPERTIES TIMEOUT 15)

add_test(NAME resource_import_sink_outputs COMMAND resource_manager_tests --import-sink-outputs)
add_test(NAME resource_payload_identity_exhaustion COMMAND resource_manager_tests --payload-identities
    $<TARGET_FILE:tye_fake_fbx_resource>
    $<TARGET_FILE:tye_fake_primary_data_catalog>
    $<TARGET_FILE:tye_fake_secondary_data_catalog>)
set_tests_properties(resource_payload_identity_exhaustion PROPERTIES TIMEOUT 15)
add_test(NAME resource_layered_token_width COMMAND resource_manager_tests --layered-token-width
    $<TARGET_FILE:tye_fake_fbx_resource>
    $<TARGET_FILE:tye_fake_primary_data_catalog>
    $<TARGET_FILE:tye_fake_secondary_data_catalog>)
set_tests_properties(resource_layered_token_width PROPERTIES TIMEOUT 15)
if(UNIX)
    foreach(request_route IN ITEMS world sdk)
        add_test(NAME resource_request_header_${request_route} COMMAND resource_manager_tests --request-header ${request_route}
            $<TARGET_FILE:tye_fake_fbx_resource>
            $<TARGET_FILE:tye_fake_primary_data_catalog>
            $<TARGET_FILE:tye_fake_secondary_data_catalog>)
        set_tests_properties(resource_request_header_${request_route} PROPERTIES TIMEOUT 15)
    endforeach()
endif()
add_test(NAME resource_load_scope_identity_exhaustion COMMAND resource_manager_tests --scope-identities
    $<TARGET_FILE:tye_fake_fbx_resource>
    $<TARGET_FILE:tye_fake_primary_data_catalog>
    $<TARGET_FILE:tye_fake_secondary_data_catalog>)
set_tests_properties(resource_load_scope_identity_exhaustion PROPERTIES TIMEOUT 15)
add_test(NAME resource_load_scope_identity_allocation COMMAND resource_manager_tests --scope-identity-allocation
    $<TARGET_FILE:tye_fake_fbx_resource>
    $<TARGET_FILE:tye_fake_primary_data_catalog>
    $<TARGET_FILE:tye_fake_secondary_data_catalog>)
set_tests_properties(resource_load_scope_identity_allocation PROPERTIES TIMEOUT 15)
set_tests_properties(resource_import_sink_outputs PROPERTIES TIMEOUT 10)
add_executable(resource_package_boundary_tests tests/packages/ResourcePackageBoundaryTests.cpp)
target_link_libraries(resource_package_boundary_tests PRIVATE tye_core tye_kernel_core_only_contracts)
add_test(NAME resource_package_allocation_boundaries COMMAND resource_package_boundary_tests)
set_tests_properties(resource_package_allocation_boundaries PROPERTIES TIMEOUT 10)
add_executable(resource_value_lifetime_tests tests/kernel/ResourceValueLifetimeTests.cpp)
target_link_libraries(resource_value_lifetime_tests PRIVATE tye_core tye_kernel_core_only_contracts)
add_test(NAME resource_value_lifetime_reentry COMMAND resource_value_lifetime_tests)
set_tests_properties(resource_value_lifetime_reentry PROPERTIES TIMEOUT 10)

add_executable(stage2_fbx_clip_view_codec_test
    tests/external/Stage2FbxClipView/CodecTest.cpp
    packages/Fbx/Runtime/FbxViews/base/ClipViewCodec.cpp
    packages/Fbx/Runtime/FbxViews/base/FbxCatalogCodec.cpp)
target_compile_features(stage2_fbx_clip_view_codec_test PRIVATE cxx_std_20)
target_include_directories(stage2_fbx_clip_view_codec_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}" "${TYE_RESOURCE_PACKAGE_HEADER_ROOT}"
    "${TYE_FBX_CLIP_VIEW_BUILD_HEADER_ROOT}")
target_link_libraries(stage2_fbx_clip_view_codec_test PRIVATE TYE::ModuleSdk TYE::ResourceContracts)
add_test(NAME stage2_fbx_clip_view_codec COMMAND stage2_fbx_clip_view_codec_test)
set_tests_properties(stage2_fbx_clip_view_codec PROPERTIES TIMEOUT 15)

add_executable(resource_load_module_tests
    tests/modules/ResourceLoadModuleTests.cpp tests/fixtures/LocalResourceCodecs.cpp
    "${TYE_FAKE_IMPORT_AUTHOR}")
target_compile_definitions(resource_load_module_tests PRIVATE
    "TYE_RESOURCE_TEST_BUILD_CONFIG=\"$<CONFIG>\"")
add_library(tye_resource_codec_fixture_base OBJECT tests/fixtures/Abi13CRuntimeModule.c)
target_compile_definitions(tye_resource_codec_fixture_base PRIVATE
    TYE_RESOURCE_LOAD_FIXTURE=1 TYE_RESOURCE_CODEC_PROVIDER_FIXTURE=1 TYE_LoadModuleBootstrap_v1=ResourceCodecBaseLoad)
target_include_directories(tye_resource_codec_fixture_base PRIVATE ${TYE_MODULE_SDK_BUILD_INCLUDE_ROOTS})
set_target_properties(tye_resource_codec_fixture_base PROPERTIES
    POSITION_INDEPENDENT_CODE YES C_VISIBILITY_PRESET hidden C_STANDARD 11 C_STANDARD_REQUIRED YES)
foreach(codec_c_flag IN LISTS TYE_IMPORTER_C_PARENT_FLAGS)
    if(codec_c_flag MATCHES "^-fsanitize=" OR codec_c_flag STREQUAL "-fno-omit-frame-pointer")
        target_compile_options(tye_resource_codec_fixture_base PRIVATE "${codec_c_flag}")
    endif()
endforeach()
add_library(tye_resource_codec_fixture SHARED tests/fixtures/ResourceCodecProviderModule.cpp
    "${TYE_FAKE_IMPORT_AUTHOR}" $<TARGET_OBJECTS:tye_resource_codec_fixture_base>)
target_link_libraries(tye_resource_codec_fixture PRIVATE TYE::ModuleSdk)
target_include_directories(tye_resource_codec_fixture PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${TYE_GENERATED_DIRECTORY}" "${TYE_FakeFBX_BUILD_HEADER_ROOT}")
set_target_properties(tye_resource_codec_fixture PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES)
add_library(tye_resource_view_consumer_c SHARED tests/fixtures/Abi13CRuntimeModule.c)
target_compile_definitions(tye_resource_view_consumer_c PRIVATE TYE_RESOURCE_LOAD_FIXTURE=1 TYE_RESOURCE_VIEW_CONSUMER_FIXTURE=1)
target_include_directories(tye_resource_view_consumer_c PRIVATE ${TYE_MODULE_SDK_BUILD_INCLUDE_ROOTS})
set_target_properties(tye_resource_view_consumer_c PROPERTIES C_VISIBILITY_PRESET hidden C_STANDARD 11 C_STANDARD_REQUIRED YES)
foreach(view_c_flag IN LISTS TYE_IMPORTER_C_PARENT_FLAGS)
    if(view_c_flag MATCHES "^-fsanitize=" OR view_c_flag STREQUAL "-fno-omit-frame-pointer")
        target_compile_options(tye_resource_view_consumer_c PRIVATE "${view_c_flag}")
        target_link_options(tye_resource_view_consumer_c PRIVATE "${view_c_flag}")
    endif()
endforeach()
add_library(resource_load_sdk_compile OBJECT tests/modules/ResourceLoadSdkCompile.cpp)
target_link_libraries(resource_load_sdk_compile PRIVATE TYE::ModuleSdk)
add_dependencies(resource_load_module_tests resource_load_sdk_compile)
target_include_directories(resource_load_module_tests PRIVATE
    "${TYE_FakeFBX_BUILD_HEADER_ROOT}"
    "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/engine/source"
    "${TYE_GENERATED_DIRECTORY}")
target_link_libraries(resource_load_module_tests PRIVATE tye_core tye_runtime_control tye_runtime_internal_contract tye_default_startup_adapter)
add_dependencies(resource_load_module_tests tye_resource_load_fixture_c tye_resource_codec_fixture tye_resource_view_consumer_c
    tye_fake_fbx_resource tye_fake_primary_data_catalog tye_fake_secondary_data_catalog)

# A separate C-only project consumes the relocated, installed SDK, never the
# build-tree header facade used by the existing fixture above.
set(TYE_INSTALLED_VIEW_BUILD "${CMAKE_BINARY_DIR}/installed-resource-view-consumer")
set(TYE_INSTALLED_VIEW_LIBRARY
    "${TYE_INSTALLED_VIEW_BUILD}/output/${CMAKE_SHARED_LIBRARY_PREFIX}tye_installed_resource_view_consumer${CMAKE_SHARED_LIBRARY_SUFFIX}")
set(TYE_INSTALLED_VIEW_C_FLAGS "${CMAKE_C_FLAGS}")
foreach(view_profile_flag IN LISTS TYE_IMPORTER_C_PARENT_FLAGS)
    if(view_profile_flag MATCHES "^-fsanitize=" OR view_profile_flag MATCHES "^-fno-sanitize-recover=" OR
       view_profile_flag STREQUAL "-fno-omit-frame-pointer")
        string(APPEND TYE_INSTALLED_VIEW_C_FLAGS " ${view_profile_flag}")
    endif()
endforeach()
ExternalProject_Add(tye_installed_resource_view
    SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/tests/external/ResourceViewConsumer"
    BINARY_DIR "${TYE_INSTALLED_VIEW_BUILD}"
    CMAKE_GENERATOR "Unix Makefiles"
    CMAKE_ARGS
        "-DSDK_PREFIX=${TYE_REAL_MODULE_SDK_PREFIX_B}"
        "-DFIXTURE_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/Abi13CRuntimeModule.c"
        "-DOUTPUT_DIRECTORY=${TYE_INSTALLED_VIEW_BUILD}/output"
        "-DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}"
        "-DCMAKE_BUILD_TYPE=${CMAKE_BUILD_TYPE}"
        "-DCMAKE_C_FLAGS=${TYE_INSTALLED_VIEW_C_FLAGS}"
        "-DCMAKE_SHARED_LINKER_FLAGS=${CMAKE_SHARED_LINKER_FLAGS}"
        "-DCMAKE_OSX_ARCHITECTURES=${CMAKE_OSX_ARCHITECTURES}"
        "-DCMAKE_OSX_SYSROOT=${CMAKE_OSX_SYSROOT}"
        "-DCMAKE_OSX_DEPLOYMENT_TARGET=${CMAKE_OSX_DEPLOYMENT_TARGET}"
    BUILD_ALWAYS TRUE INSTALL_COMMAND ""
    DEPENDS tye_real_module_installed_sdk)
add_dependencies(resource_load_module_tests tye_installed_resource_view)
set(TYE_INSTALLED_VIEW_CHECK
    "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/CheckInstalledResourceView.py"
    --repository "${CMAKE_CURRENT_SOURCE_DIR}" --prefix "${TYE_REAL_MODULE_SDK_PREFIX_B}"
    --build "${TYE_INSTALLED_VIEW_BUILD}" --library "${TYE_INSTALLED_VIEW_LIBRARY}"
    --compiler "${CMAKE_C_COMPILER}" "--profile-flags=${TYE_INSTALLED_VIEW_C_FLAGS}")
add_test(NAME resource_view_install_dependency_boundary COMMAND ${TYE_INSTALLED_VIEW_CHECK})
set_tests_properties(resource_view_install_dependency_boundary PROPERTIES
    TIMEOUT 40 FIXTURES_SETUP installed_view_c)

# Validate each installed consumer once per CTest invocation. A standalone
# case still pulls in its exact installation check through FIXTURES_REQUIRED.
function(tye_installed_view_case name consumer mode)
    if(consumer STREQUAL "c")
        set(library "${TYE_INSTALLED_VIEW_LIBRARY}")
    elseif(consumer STREQUAL "cpp")
        set(library "${TYE_INSTALLED_VIEW_CPP_LIBRARY}")
    else()
        message(FATAL_ERROR "Unknown resource view consumer ${consumer}")
    endif()
    add_test(NAME ${name} COMMAND resource_load_module_tests
        $<TARGET_FILE:tye_resource_codec_fixture> $<TARGET_FILE:tye_fake_fbx_resource>
        $<TARGET_FILE:tye_fake_primary_data_catalog> $<TARGET_FILE:tye_fake_secondary_data_catalog>
        ${ARGN} ${mode} "${library}")
    set_tests_properties(${name} PROPERTIES TIMEOUT 40 FIXTURES_REQUIRED installed_view_${consumer})
endfunction()
tye_installed_view_case(resource_view_installed_module_lifecycle c --stable-view)

# Slice 1 uses the installed public C contract and the real World/Scheduler.
# The module is intentionally not linked to the kernel or its C++ SDK library.
set(TYE_GENERIC_PROBE_BUILD "${CMAKE_BINARY_DIR}/installed-generic-probe")
set(TYE_GENERIC_PROBE_LIBRARY "${TYE_GENERIC_PROBE_BUILD}/output/${CMAKE_SHARED_LIBRARY_PREFIX}tye_generic_probe${CMAKE_SHARED_LIBRARY_SUFFIX}")
ExternalProject_Add(tye_installed_generic_probe
    SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/tests/external/GenericCapabilityProbe"
    BINARY_DIR "${TYE_GENERIC_PROBE_BUILD}" CMAKE_GENERATOR "Unix Makefiles"
    CMAKE_ARGS
        "-DSDK_PREFIX=${TYE_REAL_MODULE_SDK_PREFIX_B}"
        "-DFIXTURE_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/Abi13CRuntimeModule.c"
        "-DOUTPUT_DIRECTORY=${TYE_GENERIC_PROBE_BUILD}/output"
        "-DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}"
        "-DCMAKE_BUILD_TYPE=${CMAKE_BUILD_TYPE}"
        "-DCMAKE_C_FLAGS=${TYE_INSTALLED_VIEW_C_FLAGS}"
        "-DCMAKE_SHARED_LINKER_FLAGS=${CMAKE_SHARED_LINKER_FLAGS}"
        "-DCMAKE_OSX_ARCHITECTURES=${CMAKE_OSX_ARCHITECTURES}"
        "-DCMAKE_OSX_SYSROOT=${CMAKE_OSX_SYSROOT}"
        "-DCMAKE_OSX_DEPLOYMENT_TARGET=${CMAKE_OSX_DEPLOYMENT_TARGET}"
    BUILD_ALWAYS TRUE INSTALL_COMMAND "" DEPENDS tye_real_module_installed_sdk)
add_executable(generic_capability_probe_tests tests/kernel/GenericCapabilityProbeTests.cpp)
target_include_directories(generic_capability_probe_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/engine/source")
target_link_libraries(generic_capability_probe_tests PRIVATE tye_core tye_runtime_control)
add_dependencies(generic_capability_probe_tests tye_installed_generic_probe)
add_test(NAME generic_installed_capability_probe
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/CheckInstalledGenericProbe.py"
        --repository "${CMAKE_CURRENT_SOURCE_DIR}" --prefix "${TYE_REAL_MODULE_SDK_PREFIX_B}"
        --build "${TYE_GENERIC_PROBE_BUILD}" --library "${TYE_GENERIC_PROBE_LIBRARY}"
        --runner $<TARGET_FILE:generic_capability_probe_tests>)
set_tests_properties(generic_installed_capability_probe PROPERTIES TIMEOUT 30)

# C++ author helpers are legal installed SDK dependencies. Keep the F1 pure-C
# project above separate; this consumer exercises the normal C++ Bind/Run adapter.
set(TYE_INSTALLED_VIEW_CPP_BUILD "${CMAKE_BINARY_DIR}/installed-resource-view-cpp")
set(TYE_INSTALLED_VIEW_CPP_LIBRARY
    "${TYE_INSTALLED_VIEW_CPP_BUILD}/output/${CMAKE_SHARED_LIBRARY_PREFIX}tye_installed_resource_view_cpp${CMAKE_SHARED_LIBRARY_SUFFIX}")
ExternalProject_Add(tye_installed_resource_view_cpp
    SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/tests/external/ResourceViewCppConsumer"
    BINARY_DIR "${TYE_INSTALLED_VIEW_CPP_BUILD}"
    CMAKE_GENERATOR "Unix Makefiles"
    CMAKE_ARGS
        "-DSDK_PREFIX=${TYE_REAL_MODULE_SDK_PREFIX_B}"
        "-DDOMAIN_AUTHOR=${TYE_FAKE_IMPORT_AUTHOR}"
        "-DDOMAIN_DATA=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/resource_plugins/FakeFBX/include/Data/tye/fake_fbx/FakeFbxData.hpp"
        "-DOUTPUT_DIRECTORY=${TYE_INSTALLED_VIEW_CPP_BUILD}/output"
        "-DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
        "-DCMAKE_BUILD_TYPE=${CMAKE_BUILD_TYPE}"
        "-DCMAKE_CXX_FLAGS=${CMAKE_CXX_FLAGS}"
        "-DCMAKE_SHARED_LINKER_FLAGS=${CMAKE_SHARED_LINKER_FLAGS}"
        "-DCMAKE_OSX_ARCHITECTURES=${CMAKE_OSX_ARCHITECTURES}"
        "-DCMAKE_OSX_SYSROOT=${CMAKE_OSX_SYSROOT}"
        "-DCMAKE_OSX_DEPLOYMENT_TARGET=${CMAKE_OSX_DEPLOYMENT_TARGET}"
    BUILD_ALWAYS TRUE INSTALL_COMMAND ""
    DEPENDS tye_real_module_installed_sdk)
add_dependencies(resource_load_module_tests tye_installed_resource_view_cpp tye_default_project_manager)
set(TYE_INSTALLED_VIEW_CPP_CHECK
    "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/CheckInstalledResourceViewCpp.py"
    --repository "${CMAKE_CURRENT_SOURCE_DIR}" --prefix "${TYE_REAL_MODULE_SDK_PREFIX_B}"
    --build "${TYE_INSTALLED_VIEW_CPP_BUILD}" --library "${TYE_INSTALLED_VIEW_CPP_LIBRARY}"
    --compiler "${CMAKE_CXX_COMPILER}" --sdk-library "$<TARGET_FILE:tye_module_sdk>"
    --archiver "${CMAKE_AR}"
    "--profile-flags=${CMAKE_CXX_FLAGS}")
add_test(NAME resource_view_cpp_install_dependency_boundary COMMAND ${TYE_INSTALLED_VIEW_CPP_CHECK})
set_tests_properties(resource_view_cpp_install_dependency_boundary PROPERTIES
    TIMEOUT 40 FIXTURES_SETUP installed_view_cpp)
tye_installed_view_case(resource_view_cpp_installed_module_lifecycle cpp --sdk-view)
tye_installed_view_case(access_resource_load_view_installed cpp --access-load-view)
tye_installed_view_case(resource_typed_binding_task_installed cpp --typed-resource)
tye_installed_view_case(resource_handle_view_cross_owner_installed cpp --handle-view)
tye_installed_view_case(resource_typed_task_lifecycle_installed cpp --typed-lifecycle)
tye_installed_view_case(resource_typed_reload_installed cpp --typed-reload)
tye_installed_view_case(resource_typed_cost_installed cpp --typed-cost)
set_tests_properties(resource_typed_cost_installed PROPERTIES LABELS "bounded-cost")
add_test(NAME resource_host_admission_close COMMAND resource_load_module_tests
    $<TARGET_FILE:tye_resource_codec_fixture> $<TARGET_FILE:tye_fake_fbx_resource>
    $<TARGET_FILE:tye_fake_primary_data_catalog> $<TARGET_FILE:tye_fake_secondary_data_catalog>
    --admission-drain "${TYE_INSTALLED_VIEW_LIBRARY}")
set_tests_properties(resource_host_admission_close PROPERTIES TIMEOUT 30)
if(UNIX)
    foreach(_admission_facility_route create submit)
        add_test(NAME host_admission_facility_${_admission_facility_route}
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/diagnostics/CheckFatalAllocation.py"
                "$<TARGET_FILE:resource_load_module_tests>" --diagnostic "Host admission synchronization failed"
                $<TARGET_FILE:tye_resource_codec_fixture> $<TARGET_FILE:tye_fake_fbx_resource>
                $<TARGET_FILE:tye_fake_primary_data_catalog> $<TARGET_FILE:tye_fake_secondary_data_catalog>
                --admission-facility-${_admission_facility_route} "${TYE_INSTALLED_VIEW_LIBRARY}")
        set_tests_properties(host_admission_facility_${_admission_facility_route} PROPERTIES TIMEOUT 12)
    endforeach()
endif()

# The typed private-payload task consumer uses only the relocated public SDK.
set(TYE_INSTALLED_TASK_BUILD "${CMAKE_BINARY_DIR}/installed-structured-task")
set(TYE_INSTALLED_TASK_LIBRARY
    "${TYE_INSTALLED_TASK_BUILD}/output/${CMAKE_SHARED_LIBRARY_PREFIX}tye_installed_structured_task${CMAKE_SHARED_LIBRARY_SUFFIX}")
ExternalProject_Add(tye_installed_structured_task
    SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/tests/external/StructuredTaskConsumer"
    BINARY_DIR "${TYE_INSTALLED_TASK_BUILD}" CMAKE_GENERATOR "Unix Makefiles"
    CMAKE_ARGS
        "-DSDK_PREFIX=${TYE_REAL_MODULE_SDK_PREFIX_B}"
        "-DOUTPUT_DIRECTORY=${TYE_INSTALLED_TASK_BUILD}/output"
        "-DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
        "-DCMAKE_BUILD_TYPE=${CMAKE_BUILD_TYPE}"
        "-DCMAKE_CXX_FLAGS=${CMAKE_CXX_FLAGS}"
        "-DCMAKE_SHARED_LINKER_FLAGS=${CMAKE_SHARED_LINKER_FLAGS}"
        "-DCMAKE_OSX_ARCHITECTURES=${CMAKE_OSX_ARCHITECTURES}"
        "-DCMAKE_OSX_SYSROOT=${CMAKE_OSX_SYSROOT}"
        "-DCMAKE_OSX_DEPLOYMENT_TARGET=${CMAKE_OSX_DEPLOYMENT_TARGET}"
    BUILD_ALWAYS TRUE INSTALL_COMMAND "" DEPENDS tye_real_module_installed_sdk)
add_executable(structured_task_sdk_tests tests/kernel/StructuredTaskSdkTests.cpp)
target_include_directories(structured_task_sdk_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/engine/source")
target_link_libraries(structured_task_sdk_tests PRIVATE tye_core tye_runtime_control)
add_dependencies(structured_task_sdk_tests tye_installed_structured_task)
add_test(NAME structured_task_sdk_install_dependency_boundary
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/CheckInstalledResourceViewCpp.py"
        --consumer structured-task
        --repository "${CMAKE_CURRENT_SOURCE_DIR}" --prefix "${TYE_REAL_MODULE_SDK_PREFIX_B}"
        --build "${TYE_INSTALLED_TASK_BUILD}" --library "${TYE_INSTALLED_TASK_LIBRARY}"
        --compiler "${CMAKE_CXX_COMPILER}" --sdk-library "$<TARGET_FILE:tye_module_sdk>"
        --archiver "${CMAKE_AR}" "--profile-flags=${CMAKE_CXX_FLAGS}")
set_tests_properties(structured_task_sdk_install_dependency_boundary PROPERTIES
    TIMEOUT 40 FIXTURES_SETUP installed_structured_task)
function(tye_installed_task_case name)
    add_test(NAME ${name} COMMAND structured_task_sdk_tests ${ARGN} "${TYE_INSTALLED_TASK_LIBRARY}")
    set_tests_properties(${name} PROPERTIES TIMEOUT 40 FIXTURES_REQUIRED installed_structured_task)
endfunction()
tye_installed_task_case(structured_task_sdk_installed_lifecycle)

# Both consumers build exclusively against the relocated local install tree.
set(TYE_INSTALLED_TRIGGER_BUILD "${CMAKE_BINARY_DIR}/installed-trigger")
ExternalProject_Add(tye_installed_trigger
    SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/tests/external/TriggerConsumer"
    BINARY_DIR "${TYE_INSTALLED_TRIGGER_BUILD}" CMAKE_GENERATOR "Unix Makefiles"
    CMAKE_ARGS
        "-DSDK_PREFIX=${TYE_REAL_MODULE_SDK_PREFIX_B}"
        "-DOUTPUT_DIRECTORY=${TYE_INSTALLED_TRIGGER_BUILD}/output"
        "-DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}" "-DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
        "-DCMAKE_BUILD_TYPE=${CMAKE_BUILD_TYPE}" "-DCMAKE_C_FLAGS=${TYE_INSTALLED_VIEW_C_FLAGS}"
        "-DCMAKE_CXX_FLAGS=${CMAKE_CXX_FLAGS}" "-DCMAKE_SHARED_LINKER_FLAGS=${CMAKE_SHARED_LINKER_FLAGS}"
        "-DCMAKE_OSX_ARCHITECTURES=${CMAKE_OSX_ARCHITECTURES}" "-DCMAKE_OSX_SYSROOT=${CMAKE_OSX_SYSROOT}"
        "-DCMAKE_OSX_DEPLOYMENT_TARGET=${CMAKE_OSX_DEPLOYMENT_TARGET}"
    BUILD_ALWAYS TRUE INSTALL_COMMAND "" DEPENDS tye_real_module_installed_sdk)
add_executable(trigger_installed_tests tests/integration/TriggerInstalledTests.cpp)
target_include_directories(trigger_installed_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/engine/source")
target_link_libraries(trigger_installed_tests PRIVATE tye_core tye_runtime_control)
add_dependencies(trigger_installed_tests tye_installed_trigger)
if(APPLE)
add_executable(snapshot_installed_tests tests/integration/SnapshotInstalledTests.cpp)
target_include_directories(snapshot_installed_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/engine/source")
target_link_libraries(snapshot_installed_tests PRIVATE tye_core tye_runtime_control)
add_dependencies(snapshot_installed_tests tye_installed_trigger)
foreach(mode normal cancel late-exit admission-launch-failure)
    add_test(NAME snapshot_installed_${mode} COMMAND snapshot_installed_tests
        "${TYE_INSTALLED_TRIGGER_BUILD}/output/${CMAKE_SHARED_LIBRARY_PREFIX}tye_installed_snapshot${CMAKE_SHARED_LIBRARY_SUFFIX}"
        "${CMAKE_BINARY_DIR}/Testing/Snapshot/${mode}" ${mode})
    set_tests_properties(snapshot_installed_${mode} PROPERTIES TIMEOUT 40)
endforeach()
endif()
add_test(NAME trigger_installed_dependency_boundary
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/CheckTriggerInstalledBoundary.py"
        "${TYE_INSTALLED_TRIGGER_BUILD}" "${TYE_REAL_MODULE_SDK_PREFIX_B}" "${CMAKE_CURRENT_SOURCE_DIR}")
foreach(language c sdk)
    foreach(terminal success failure cancel)
        add_test(NAME trigger_installed_${language}_${terminal}
            COMMAND trigger_installed_tests
                "${TYE_INSTALLED_TRIGGER_BUILD}/output/${CMAKE_SHARED_LIBRARY_PREFIX}tye_installed_trigger_${language}${CMAKE_SHARED_LIBRARY_SUFFIX}"
                "${CMAKE_BINARY_DIR}/Testing/Trigger/${language}-${terminal}" ${terminal})
        set_tests_properties(trigger_installed_${language}_${terminal} PROPERTIES TIMEOUT 25)
    endforeach()
endforeach()
foreach(access_mode required optional undeclared unknown-required unknown-optional access-only numeric-single numeric-multi numeric-cancel)
    tye_installed_task_case(access_installed_${access_mode} ${access_mode})
endforeach()
option(TYE_BUILD_ENTT_FIXTURE "Build the offline installed EnTT validation module" OFF)
set(TYE_ENTT_INPUT_DIR "" CACHE PATH "Explicit reviewed local EnTT 3.15.0 directory (entt.hpp and LICENSE)")
if(TYE_BUILD_ENTT_FIXTURE)
    if(NOT IS_ABSOLUTE "${TYE_ENTT_INPUT_DIR}" OR NOT EXISTS "${TYE_ENTT_INPUT_DIR}/entt.hpp" OR NOT EXISTS "${TYE_ENTT_INPUT_DIR}/LICENSE")
        message(FATAL_ERROR "Local EnTT input missing; set TYE_ENTT_INPUT_DIR explicitly. No download fallback.")
    endif()
    set(TYE_INSTALLED_ENTT_BUILD "${CMAKE_BINARY_DIR}/installed-entt")
    set(TYE_INSTALLED_ENTT_LIBRARY "${TYE_INSTALLED_ENTT_BUILD}/output/${CMAKE_SHARED_LIBRARY_PREFIX}tye_installed_entt${CMAKE_SHARED_LIBRARY_SUFFIX}")
    ExternalProject_Add(tye_installed_entt
        SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/tests/external/EnttConsumer"
        BINARY_DIR "${TYE_INSTALLED_ENTT_BUILD}" CMAKE_GENERATOR "Unix Makefiles"
        CMAKE_ARGS
            "-DSDK_PREFIX=${TYE_REAL_MODULE_SDK_PREFIX_B}" "-DENTT_INPUT_DIR=${TYE_ENTT_INPUT_DIR}"
            "-DOUTPUT_DIRECTORY=${TYE_INSTALLED_ENTT_BUILD}/output"
            "-DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}" "-DCMAKE_BUILD_TYPE=${CMAKE_BUILD_TYPE}"
            "-DCMAKE_CXX_FLAGS=${CMAKE_CXX_FLAGS}" "-DCMAKE_SHARED_LINKER_FLAGS=${CMAKE_SHARED_LINKER_FLAGS}"
            "-DCMAKE_OSX_ARCHITECTURES=${CMAKE_OSX_ARCHITECTURES}" "-DCMAKE_OSX_SYSROOT=${CMAKE_OSX_SYSROOT}"
            "-DCMAKE_OSX_DEPLOYMENT_TARGET=${CMAKE_OSX_DEPLOYMENT_TARGET}"
        BUILD_ALWAYS TRUE INSTALL_COMMAND "" DEPENDS tye_real_module_installed_sdk)
    add_custom_target(entt_installed_validation DEPENDS tye_installed_entt structured_task_sdk_tests)
    foreach(entt_mode entt-normal entt-cancel entt-reload)
        add_test(NAME access_installed_${entt_mode}
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/CheckInstalledResourceViewCpp.py"
                --consumer entt --entt-input "${TYE_ENTT_INPUT_DIR}"
                --repository "${CMAKE_CURRENT_SOURCE_DIR}" --prefix "${TYE_REAL_MODULE_SDK_PREFIX_B}"
                --build "${TYE_INSTALLED_ENTT_BUILD}" --library "${TYE_INSTALLED_ENTT_LIBRARY}"
                --compiler "${CMAKE_CXX_COMPILER}" --sdk-library "$<TARGET_FILE:tye_module_sdk>"
                --archiver "${CMAKE_AR}" "--profile-flags=${CMAKE_CXX_FLAGS}"
                --run $<TARGET_FILE:structured_task_sdk_tests> ${entt_mode})
        set_tests_properties(access_installed_${entt_mode} PROPERTIES TIMEOUT 40)
    endforeach()
else()
    message(STATUS "EnTT installation fixture disabled; enable TYE_BUILD_ENTT_FIXTURE with reviewed local inputs")
endif()
add_test(NAME resource_view_g_c COMMAND resource_load_module_tests
    $<TARGET_FILE:tye_resource_codec_fixture> $<TARGET_FILE:tye_fake_fbx_resource>
    $<TARGET_FILE:tye_fake_primary_data_catalog> $<TARGET_FILE:tye_fake_secondary_data_catalog>
    --g-view-c "${TYE_INSTALLED_VIEW_LIBRARY}")
add_test(NAME resource_view_g_cpp COMMAND resource_load_module_tests
    $<TARGET_FILE:tye_resource_codec_fixture> $<TARGET_FILE:tye_fake_fbx_resource>
    $<TARGET_FILE:tye_fake_primary_data_catalog> $<TARGET_FILE:tye_fake_secondary_data_catalog>
    --g-view-cpp "${TYE_INSTALLED_VIEW_CPP_LIBRARY}")
set_tests_properties(resource_view_g_c resource_view_g_cpp PROPERTIES TIMEOUT 30 RUN_SERIAL TRUE)
if(CMAKE_BUILD_TYPE STREQUAL "Release")
    foreach(language IN ITEMS c cpp)
        if(language STREQUAL "c")
            set(view_benchmark_consumer "${TYE_INSTALLED_VIEW_LIBRARY}")
        else()
            set(view_benchmark_consumer "${TYE_INSTALLED_VIEW_CPP_LIBRARY}")
        endif()
        add_test(NAME resource_view_h_${language} COMMAND resource_load_module_tests
            $<TARGET_FILE:tye_resource_codec_fixture> $<TARGET_FILE:tye_fake_fbx_resource>
            $<TARGET_FILE:tye_fake_primary_data_catalog> $<TARGET_FILE:tye_fake_secondary_data_catalog>
            --h-view-${language} "${view_benchmark_consumer}")
        set_tests_properties(resource_view_h_${language} PROPERTIES TIMEOUT 90 RUN_SERIAL TRUE)
    endforeach()
endif()
tye_installed_view_case(runtime_project_resource_cold_start cpp --sdk-cold-start
    $<TARGET_FILE:tye_default_project_manager>)
tye_installed_view_case(runtime_stop_final_resource_publication cpp --sdk-cold-stop-resource
    $<TARGET_FILE:tye_default_project_manager>)
set(TYE_DEFAULT_HOST_RESOURCE_COMMAND
    "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/RunDefaultResourceHost.py"
        --host $<TARGET_FILE:tye_host>
        --scene-author $<TARGET_FILE:real_module_acceptance_tests>
        --scene-inputs "${TYE_REAL_FOUNDATION_V1}" "${TYE_REAL_FOUNDATION_V2}"
        "${TYE_REAL_LAUNCHER_V1}" "${TYE_REAL_LAUNCHER_V2}" "${TYE_REAL_ECS_V1}" "${TYE_REAL_ECS_V2}"
        "${TYE_REAL_GAMEPLAY_V1}" "${TYE_REAL_GAMEPLAY_V2}" "${TYE_REAL_FAULT_V1}" "${TYE_REAL_FAULT_V2}"
        "${TYE_REAL_SCENE_CATALOG_V1}" "${TYE_REAL_SCENE_CATALOG_V2}" "${TYE_REAL_SCENE_IMPORTER}"
        "${TYE_REAL_DIAGNOSTIC_CONSUMER}" "${TYE_REAL_DIAGNOSTIC_JSON}" $<TARGET_FILE:tye_default_project_manager>
        --scope-author $<TARGET_FILE:resource_load_module_tests>
        --scope-inputs $<TARGET_FILE:tye_resource_codec_fixture> $<TARGET_FILE:tye_fake_fbx_resource>
        $<TARGET_FILE:tye_fake_primary_data_catalog> $<TARGET_FILE:tye_fake_secondary_data_catalog>
        $<TARGET_FILE:tye_default_project_manager> "${TYE_INSTALLED_VIEW_CPP_LIBRARY}"
        --evidence-root "${CMAKE_BINARY_DIR}/Testing/DefaultResourceHost")
add_test(NAME default_host_resource_project COMMAND ${TYE_DEFAULT_HOST_RESOURCE_COMMAND})
set_tests_properties(default_host_resource_project PROPERTIES TIMEOUT 150 RUN_SERIAL TRUE)
add_test(NAME bootstrapper_strict_execution COMMAND ${TYE_DEFAULT_HOST_RESOURCE_COMMAND}
    --case static-and-worlds --execution-mode strictStable)
set_tests_properties(bootstrapper_strict_execution PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE)
add_test(NAME default_host_import_diagnostic_contract
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/DefaultResourceHostDiagnosticTests.py")
set_tests_properties(default_host_import_diagnostic_contract PROPERTIES TIMEOUT 10)
add_test(NAME resource_load_c_module_lifecycle COMMAND resource_load_module_tests
    $<TARGET_FILE:tye_resource_load_fixture_c>
    $<TARGET_FILE:tye_fake_fbx_resource>
    $<TARGET_FILE:tye_fake_primary_data_catalog>
    $<TARGET_FILE:tye_fake_secondary_data_catalog>)
add_test(NAME resource_codec_module_lifecycle COMMAND resource_load_module_tests
    $<TARGET_FILE:tye_resource_codec_fixture>
    $<TARGET_FILE:tye_fake_fbx_resource>
    $<TARGET_FILE:tye_fake_primary_data_catalog>
    $<TARGET_FILE:tye_fake_secondary_data_catalog> --module-codec)
set_tests_properties(resource_codec_module_lifecycle PROPERTIES TIMEOUT 30)
add_test(NAME resource_occupation_identity_exhaustion COMMAND resource_load_module_tests
    $<TARGET_FILE:tye_resource_codec_fixture>
    $<TARGET_FILE:tye_fake_fbx_resource>
    $<TARGET_FILE:tye_fake_primary_data_catalog>
    $<TARGET_FILE:tye_fake_secondary_data_catalog> --occupation-identities)
set_tests_properties(resource_occupation_identity_exhaustion PROPERTIES TIMEOUT 15)
add_test(NAME runtime_cold_start_transaction COMMAND resource_load_module_tests
    $<TARGET_FILE:tye_resource_codec_fixture>
    $<TARGET_FILE:tye_fake_fbx_resource>
    $<TARGET_FILE:tye_fake_primary_data_catalog>
    $<TARGET_FILE:tye_fake_secondary_data_catalog> --cold-start)
set_tests_properties(runtime_cold_start_transaction PROPERTIES TIMEOUT 40)
add_test(NAME resource_stable_view_module_lifecycle COMMAND resource_load_module_tests
    $<TARGET_FILE:tye_resource_codec_fixture>
    $<TARGET_FILE:tye_fake_fbx_resource>
    $<TARGET_FILE:tye_fake_primary_data_catalog>
    $<TARGET_FILE:tye_fake_secondary_data_catalog> --stable-view $<TARGET_FILE:tye_resource_view_consumer_c>)
set_tests_properties(resource_stable_view_module_lifecycle PROPERTIES TIMEOUT 30)
add_test(NAME resource_view_read_admission_diagnostic COMMAND resource_load_module_tests
    $<TARGET_FILE:tye_resource_codec_fixture>
    $<TARGET_FILE:tye_fake_fbx_resource>
    $<TARGET_FILE:tye_fake_primary_data_catalog>
    $<TARGET_FILE:tye_fake_secondary_data_catalog> --admission-diagnostic $<TARGET_FILE:tye_resource_view_consumer_c>)
set_tests_properties(resource_view_read_admission_diagnostic PROPERTIES TIMEOUT 20)
if(UNIX)
    foreach(_scope_facility_route source-live binding-live prepare-serial cancel-data binding-serial binding-relock binding-rollback acquisition-prepare capture-binding cancel-attach cancel-request)
        string(REPLACE "-" "_" _scope_facility_test ${_scope_facility_route})
        add_test(NAME resource_scope_facility_${_scope_facility_test}
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/diagnostics/CheckFatalAllocation.py"
                "$<TARGET_FILE:resource_load_module_tests>" --diagnostic "Host resource synchronization failed"
                $<TARGET_FILE:tye_resource_codec_fixture>
                $<TARGET_FILE:tye_fake_fbx_resource>
                $<TARGET_FILE:tye_fake_primary_data_catalog>
                $<TARGET_FILE:tye_fake_secondary_data_catalog> --scope-facility
                $<TARGET_FILE:tye_resource_view_consumer_c> ${_scope_facility_route})
        set_tests_properties(resource_scope_facility_${_scope_facility_test} PROPERTIES TIMEOUT 12)
    endforeach()
endif()
add_test(NAME resource_stable_view_shapes_module_lifecycle COMMAND resource_load_module_tests
    $<TARGET_FILE:tye_resource_codec_fixture>
    $<TARGET_FILE:tye_fake_fbx_resource>
    $<TARGET_FILE:tye_fake_primary_data_catalog>
    $<TARGET_FILE:tye_fake_secondary_data_catalog> --stable-view $<TARGET_FILE:tye_resource_view_consumer_c>)
set_tests_properties(resource_stable_view_shapes_module_lifecycle PROPERTIES
    TIMEOUT 30 ENVIRONMENT "TYE_TEST_VIEW_SHAPE=1")
set_tests_properties(resource_load_c_module_lifecycle PROPERTIES TIMEOUT 30)
add_executable(resource_memory_accounting_tests
    tests/kernel/ResourceMemoryAccountingTests.cpp)
target_include_directories(resource_memory_accounting_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/engine/source"
    ${TYE_MODULE_SDK_BUILD_INCLUDE_ROOTS})
target_compile_features(resource_memory_accounting_tests PRIVATE cxx_std_20)
target_link_libraries(resource_memory_accounting_tests PRIVATE tye_core)
if(MSVC)
    target_compile_options(resource_memory_accounting_tests PRIVATE
        /W4 /permissive- /utf-8)
else()
    target_compile_options(resource_memory_accounting_tests PRIVATE
        -Wall -Wextra -Wpedantic)
endif()
add_test(NAME resource_memory_accounting_contract
    COMMAND resource_memory_accounting_tests)

add_executable(resource_plain_data_header
    tests/kernel/PlainDataHeaderCompile.cpp)
target_include_directories(resource_plain_data_header PRIVATE
    "${TYE_FakeFBX_BUILD_HEADER_ROOT}")
target_compile_features(resource_plain_data_header PRIVATE cxx_std_20)
add_test(NAME resource_plain_data_header_compiles
    COMMAND resource_plain_data_header)

add_test(NAME resource_data_rejects_unsupported_field
    COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/codegen/generate_resource_data.py"
        --manifest "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/UnsupportedResourceData.json"
        --output "${CMAKE_BINARY_DIR}/unsupported.generated.cpp"
        --compiler "${CMAKE_CXX_COMPILER}"
        --source-root "${CMAKE_CURRENT_SOURCE_DIR}")
set_tests_properties(resource_data_rejects_unsupported_field PROPERTIES
    WILL_FAIL TRUE)

add_test(NAME resource_core_business_header_boundary
    COMMAND "${CMAKE_COMMAND}"
        -DCOMPILE_COMMANDS=${CMAKE_BINARY_DIR}/compile_commands.json
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/kernel/CheckResourceCoreBoundary.cmake")

add_test(NAME bootstrapper_core_dependency_boundary
    COMMAND "${CMAKE_COMMAND}"
        -DBOOTSTRAPPER_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}/engine/source/Bootstrapper
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/kernel/CheckBootstrapperBoundary.cmake")

if(APPLE)
    add_test(NAME resource_importer_single_export
        COMMAND "${CMAKE_COMMAND}"
            -DNM=${CMAKE_NM}
            -DLIBRARY=$<TARGET_FILE:tye_fake_fbx_resource>
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/modules/CheckResourceModuleExports.cmake")
    add_test(NAME resource_consumers_exclude_adapters
        COMMAND "${CMAKE_COMMAND}"
            -DNM=${CMAKE_NM}
            -DIMPORTER=$<TARGET_FILE:tye_fake_fbx_resource>
            -DCONSUMER=$<TARGET_FILE:resource_catalog_c_abi_tests>
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/kernel/CheckResourceConsumerSymbols.cmake")
    foreach(catalog_target
            tye_fake_primary_data_catalog
            tye_fake_secondary_data_catalog)
        add_test(NAME ${catalog_target}_single_export
            COMMAND "${CMAKE_COMMAND}"
                -DNM=${CMAKE_NM}
                -DLIBRARY=$<TARGET_FILE:${catalog_target}>
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/modules/CheckResourceCatalogExports.cmake")
    endforeach()
endif()

if(APPLE)
    function(add_start_method_fixture target kind output_name)
        add_library(${target} SHARED
            tests/fixtures/StartMethodFixture.cpp)
        target_include_directories(${target} PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/engine/source"
            ${TYE_MODULE_SDK_BUILD_INCLUDE_ROOTS})
        target_compile_features(${target} PRIVATE cxx_std_20)
        target_link_libraries(${target} PRIVATE
            tye_kernel_core_only_contracts)
        target_compile_definitions(${target} PRIVATE
            TYE_START_METHOD_FIXTURE_KIND=${kind})
        target_compile_options(${target} PRIVATE
            -Wall -Wextra -Wpedantic)
        set_target_properties(${target} PROPERTIES
            PREFIX ""
            OUTPUT_NAME "${output_name}"
            CXX_VISIBILITY_PRESET hidden
            VISIBILITY_INLINES_HIDDEN YES
            LIBRARY_OUTPUT_DIRECTORY
                "${CMAKE_BINARY_DIR}/bin/start_method_fixtures")
        foreach(config Debug Release RelWithDebInfo MinSizeRel)
            string(TOUPPER "${config}" config_upper)
            set_target_properties(${target} PROPERTIES
                LIBRARY_OUTPUT_DIRECTORY_${config_upper}
                    "${CMAKE_BINARY_DIR}/bin/start_method_fixtures")
        endforeach()
    endfunction()

    add_start_method_fixture(
        tye_start_method_fixture 0 tye_start_method_fixture)
    add_start_method_fixture(
        tye_start_method_null_fixture 1 tye_start_method_null_fixture)
    add_start_method_fixture(
        tye_start_method_invalid_fixture 2 tye_start_method_invalid_fixture)
    add_start_method_fixture(
        tye_start_method_entry_failure_fixture 3
        tye_start_method_entry_failure_fixture)
    add_start_method_fixture(
        tye_start_method_legacy_fixture 4 tye_start_method_legacy_fixture)
    add_start_method_fixture(
        tye_start_method_v1_fixture 5 tye_start_method_v1_fixture)
    add_start_method_fixture(
        tye_start_method_v2_fixture 6 tye_start_method_v2_fixture)

    add_executable(start_method_load_ownership_tests
        tests/kernel/StartMethodLoadOwnershipTests.cpp)
    target_include_directories(start_method_load_ownership_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/engine/source")
    target_link_libraries(start_method_load_ownership_tests PRIVATE tye_bootstrapper)
    target_compile_options(start_method_load_ownership_tests PRIVATE
        -Wall -Wextra -Wpedantic)
    add_dependencies(start_method_load_ownership_tests tye_start_method_fixture)
    add_test(NAME start_method_load_ownership
        COMMAND start_method_load_ownership_tests $<TARGET_FILE:tye_start_method_fixture>)
    set_tests_properties(start_method_load_ownership PROPERTIES TIMEOUT 15)

    add_library(default_start_options_allocation_fixture SHARED
        $<TARGET_OBJECTS:tye_default_start_method_objects>
        tests/fixtures/DefaultStartOptionsAllocation.cpp)
    target_compile_features(default_start_options_allocation_fixture PRIVATE cxx_std_20)
    get_target_property(_default_start_dependencies
        tye_default_start_method_objects LINK_LIBRARIES)
    target_link_libraries(default_start_options_allocation_fixture PRIVATE
        ${_default_start_dependencies})
    set_target_properties(default_start_options_allocation_fixture PROPERTIES
        PREFIX "" CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/start_method_fixtures")
    target_link_options(default_start_options_allocation_fixture PRIVATE
        "-Wl,-exported_symbol,_TYE_GetStartMethodInterface_v4"
        "-Wl,-exported_symbol,_TYE_TestConfigureDefaultStartOptionsProbe")
    add_executable(default_start_options_allocation_tests tests/kernel/DefaultStartOptionsAllocationTests.cpp)
    target_include_directories(default_start_options_allocation_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/engine/source")
    target_link_libraries(default_start_options_allocation_tests PRIVATE tye_bootstrapper)
    target_compile_options(default_start_options_allocation_tests PRIVATE -Wall -Wextra -Wpedantic)
    add_dependencies(default_start_options_allocation_tests default_start_options_allocation_fixture)
    add_test(NAME default_start_options_allocation COMMAND "${CMAKE_COMMAND}"
        -DTEST_EXECUTABLE=$<TARGET_FILE:default_start_options_allocation_tests>
        -DFIXTURE=$<TARGET_FILE:default_start_options_allocation_fixture>
        -DCONFIGURATION=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/runtime.empty.json
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/kernel/CheckDefaultStartOptionsAllocation.cmake")
    set_tests_properties(default_start_options_allocation PROPERTIES TIMEOUT 35)

    add_executable(host_location_assembly_tests tests/integration/HostLocationAssemblyTests.cpp)
    target_include_directories(host_location_assembly_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/engine/source")
    target_link_libraries(host_location_assembly_tests PRIVATE
        tye_bootstrapper tye_common_internal_contract TBB::tbb)
    target_compile_definitions(host_location_assembly_tests PRIVATE
        TYE_W4_CMAKE_VERSION="${CMAKE_VERSION}"
        TYE_W4_COMPILER_ID="${CMAKE_CXX_COMPILER_ID}"
        TYE_W4_COMPILER_VERSION="${CMAKE_CXX_COMPILER_VERSION}"
        TYE_W4_O3=${TYE_W4_COST_O3})
    add_dependencies(host_location_assembly_tests tye_default_start_method)
    add_test(NAME host_location_assembly COMMAND host_location_assembly_tests)
    add_test(NAME host_location_owner_storage_budget COMMAND host_location_assembly_tests storage-budget)
    set_tests_properties(host_location_owner_storage_budget PROPERTIES TIMEOUT 15)
    if(APPLE)
        foreach(w4_services IN ITEMS zero default)
            add_test(NAME host_location_cost_smoke_${w4_services} COMMAND host_location_assembly_tests
                w4-c1-smoke ${w4_services} $<TARGET_FILE:tye_default_start_method>)
            set_tests_properties(host_location_cost_smoke_${w4_services} PROPERTIES TIMEOUT 30)
        endforeach()
    endif()
    add_test(NAME w4_cost_preflight_contract COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/benchmarks/TestW4CostPreflight.py")
    if(APPLE)
        add_test(NAME w4_cost_direct_sample_reject COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/benchmarks/TestW4CostPreflight.py"
            $<TARGET_FILE:location_source_preparation_tests>
            $<TARGET_FILE:host_location_assembly_tests>)
        set_tests_properties(w4_cost_direct_sample_reject PROPERTIES TIMEOUT 15)
    endif()

    add_executable(embedded_start_method_location_tests tests/integration/EmbeddedStartMethodLocationTests.cpp)
    target_include_directories(embedded_start_method_location_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/engine/source")
    target_link_libraries(embedded_start_method_location_tests PRIVATE
        tye_core tye_bootstrapper tye_executor_internal_contract)
    add_dependencies(embedded_start_method_location_tests tye_default_start_method location_service_fixture)
    add_test(NAME embedded_start_method_location COMMAND embedded_start_method_location_tests
        $<TARGET_FILE:location_service_fixture> $<TARGET_FILE:tye_default_start_method>)

    add_executable(start_method_location_project_tests
        tests/integration/StartMethodLocationProjectTests.cpp)
    target_include_directories(start_method_location_project_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/engine/source" "${CMAKE_CURRENT_SOURCE_DIR}/tests")
    target_link_libraries(start_method_location_project_tests PRIVATE
        tye_core tye_bootstrapper tye_executor_internal_contract)
    add_dependencies(start_method_location_project_tests
        tye_default_start_method tye_default_project_manager
        location_source_fixture location_sdk_source_fixture location_service_fixture)
    foreach(module_kind c sdk)
        if(module_kind STREQUAL "c")
            set(location_project_module location_source_fixture)
        else()
            set(location_project_module location_sdk_source_fixture)
        endif()
        foreach(location_input default embedded)
            add_test(NAME start_method_location_project_${module_kind}_${location_input}
                COMMAND start_method_location_project_tests
                    $<TARGET_FILE:tye_default_start_method>
                    $<TARGET_FILE:tye_default_project_manager>
                    $<TARGET_FILE:${location_project_module}>
                    $<TARGET_FILE:location_service_fixture>
                    ${location_input})
            set_tests_properties(start_method_location_project_${module_kind}_${location_input}
                PROPERTIES TIMEOUT 30)
        endforeach()
    endforeach()
    add_test(NAME start_method_location_project_c_remote_default
        COMMAND start_method_location_project_tests
            $<TARGET_FILE:tye_default_start_method>
            $<TARGET_FILE:tye_default_project_manager>
            $<TARGET_FILE:location_source_fixture>
            $<TARGET_FILE:location_service_fixture>
            remote-default)
    set_tests_properties(start_method_location_project_c_remote_default
        PROPERTIES TIMEOUT 30)
    add_test(NAME start_method_location_project_dual_embedded
        COMMAND start_method_location_project_tests
            $<TARGET_FILE:tye_default_start_method>
            $<TARGET_FILE:tye_default_project_manager>
            $<TARGET_FILE:location_sdk_source_fixture>
            $<TARGET_FILE:location_service_fixture>
            dual-embedded
            $<TARGET_FILE:location_source_fixture>)
    set_tests_properties(start_method_location_project_dual_embedded
        PROPERTIES TIMEOUT 30)
    add_test(NAME start_method_location_project_cross_embedded
        COMMAND start_method_location_project_tests
            $<TARGET_FILE:tye_default_start_method>
            $<TARGET_FILE:tye_default_project_manager>
            $<TARGET_FILE:location_sdk_source_fixture>
            $<TARGET_FILE:location_service_fixture>
            cross-embedded
            $<TARGET_FILE:location_source_fixture>)
    set_tests_properties(start_method_location_project_cross_embedded
        PROPERTIES TIMEOUT 30)
    add_test(NAME start_method_location_project_cross_static_embedded
        COMMAND start_method_location_project_tests
            $<TARGET_FILE:tye_default_start_method>
            $<TARGET_FILE:tye_default_project_manager>
            $<TARGET_FILE:location_sdk_source_fixture>
            $<TARGET_FILE:location_service_fixture>
            cross-static-embedded
            $<TARGET_FILE:location_source_fixture>)
    set_tests_properties(start_method_location_project_cross_static_embedded
        PROPERTIES TIMEOUT 30)
    add_test(NAME start_method_location_project_cross_static_read_embedded
        COMMAND start_method_location_project_tests
            $<TARGET_FILE:tye_default_start_method>
            $<TARGET_FILE:tye_default_project_manager>
            $<TARGET_FILE:location_sdk_source_fixture>
            $<TARGET_FILE:location_service_fixture>
            cross-static-read-embedded
            $<TARGET_FILE:location_source_fixture>)
    set_tests_properties(start_method_location_project_cross_static_read_embedded
        PROPERTIES TIMEOUT 30)
    foreach(denied_mode wrong-location wrong-world)
        add_test(NAME start_method_location_project_cross_${denied_mode}_embedded
            COMMAND start_method_location_project_tests
                $<TARGET_FILE:tye_default_start_method>
                $<TARGET_FILE:tye_default_project_manager>
                $<TARGET_FILE:location_sdk_source_fixture>
                $<TARGET_FILE:location_service_fixture>
                cross-${denied_mode}-embedded
                $<TARGET_FILE:location_source_fixture>)
        set_tests_properties(start_method_location_project_cross_${denied_mode}_embedded
            PROPERTIES TIMEOUT 30)
    endforeach()
    add_test(NAME start_method_location_project_cross_wrong_world_fatal_embedded
        COMMAND start_method_location_project_tests
            $<TARGET_FILE:tye_default_start_method>
            $<TARGET_FILE:tye_default_project_manager>
            $<TARGET_FILE:location_sdk_source_fixture>
            $<TARGET_FILE:location_service_fixture>
            cross-wrong-world-fatal-embedded
            $<TARGET_FILE:location_source_fixture>)
    set_tests_properties(start_method_location_project_cross_wrong_world_fatal_embedded
        PROPERTIES TIMEOUT 30)
    foreach(location_input default embedded)
        add_test(NAME start_method_location_project_sdk_mixed_${location_input}
            COMMAND start_method_location_project_tests
                $<TARGET_FILE:tye_default_start_method>
                $<TARGET_FILE:tye_default_project_manager>
                $<TARGET_FILE:location_sdk_source_fixture>
                $<TARGET_FILE:location_service_fixture>
                mixed-${location_input})
        set_tests_properties(start_method_location_project_sdk_mixed_${location_input}
            PROPERTIES TIMEOUT 30)
    endforeach()

    add_executable(bootstrapper_start_method_tests
        tests/kernel/BootstrapperStartMethodTests.cpp)
    target_compile_definitions(tye_default_start_method_objects PRIVATE
        TYE_START_METHOD_TESTING=1)
    target_include_directories(bootstrapper_start_method_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/engine/source")
    target_compile_definitions(bootstrapper_start_method_tests PRIVATE
        TYE_TEST_PROJECT_MANAGER_PATH="$<TARGET_FILE:tye_default_project_manager>"
        TYE_TEST_CORE_GRAPH_JSON="${CMAKE_BINARY_DIR}/Testing/Tmp/default-core-export.json")
    target_link_libraries(bootstrapper_start_method_tests PRIVATE
        tye_bootstrapper)
    target_compile_options(bootstrapper_start_method_tests PRIVATE
        -Wall -Wextra -Wpedantic)
    add_dependencies(
        bootstrapper_start_method_tests
        tye_host
        tye_default_start_method
        tye_default_project_manager
        tye_verification_start_method
        tye_start_method_fixture
        tye_start_method_null_fixture
        tye_start_method_invalid_fixture
        tye_start_method_entry_failure_fixture
        tye_start_method_legacy_fixture
        tye_start_method_v1_fixture
        tye_start_method_v2_fixture)
    add_test(NAME default_host_import_failure_root
        COMMAND ${TYE_DEFAULT_HOST_RESOURCE_COMMAND} --case import-failure
            --root-observer $<TARGET_FILE:bootstrapper_start_method_tests>
            --default-method $<TARGET_FILE:tye_default_start_method>)
    set_tests_properties(default_host_import_failure_root PROPERTIES TIMEOUT 90 RUN_SERIAL TRUE)
    foreach(start_method_test_mode
            success
            selection-errors
            null-interface
            invalid-description
            entry-failure
            legacy-entry
            lifecycle-success
            lifecycle-failure
            lifecycle-blocked
            lifecycle-root-retained
            retained-noncooperative
            default-root-retirement
            default-graph-export
            default-root-cold-cleanup
            default-root-project-open-cleanup
            default-root-failed-load-custody
            default-root-implementation-owner-failure
            default-root-early-custody)
        string(REPLACE "-" "_" start_method_test_name
            "${start_method_test_mode}")
        add_test(NAME bootstrapper_start_method_${start_method_test_name}
            COMMAND bootstrapper_start_method_tests
                ${start_method_test_mode}
                $<TARGET_FILE:tye_host>
                $<TARGET_FILE:tye_default_start_method>
                $<TARGET_FILE:tye_verification_start_method>
                $<TARGET_FILE:tye_start_method_fixture>
                $<TARGET_FILE:tye_start_method_null_fixture>
                $<TARGET_FILE:tye_start_method_invalid_fixture>
                $<TARGET_FILE:tye_start_method_entry_failure_fixture>
                $<TARGET_FILE:tye_start_method_legacy_fixture>)
        set_tests_properties(
            bootstrapper_start_method_${start_method_test_name}
            PROPERTIES TIMEOUT 30)
    endforeach()

    set_tests_properties(bootstrapper_start_method_default_graph_export PROPERTIES
        FIXTURES_SETUP execution_diagnostic_default_host_artifact)
    add_test(NAME default_host_execution_diagnostic_json
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/diagnostics/CheckExecutionDiagnostics.py"
            --input "${CMAKE_BINARY_DIR}/Testing/Tmp/default-core-export.json" --core-host)
    set_tests_properties(default_host_execution_diagnostic_json PROPERTIES
        TIMEOUT 10 FIXTURES_REQUIRED execution_diagnostic_default_host_artifact)

    add_test(NAME bootstrapper_start_method_v1_rejected
        COMMAND bootstrapper_start_method_tests legacy-entry
            $<TARGET_FILE:tye_host> $<TARGET_FILE:tye_default_start_method>
            $<TARGET_FILE:tye_verification_start_method> $<TARGET_FILE:tye_start_method_fixture>
            $<TARGET_FILE:tye_start_method_null_fixture> $<TARGET_FILE:tye_start_method_invalid_fixture>
            $<TARGET_FILE:tye_start_method_entry_failure_fixture> $<TARGET_FILE:tye_start_method_v1_fixture>)
    set_tests_properties(bootstrapper_start_method_v1_rejected PROPERTIES TIMEOUT 30)

    add_test(NAME bootstrapper_start_method_v2_rejected
        COMMAND bootstrapper_start_method_tests legacy-entry
            $<TARGET_FILE:tye_host> $<TARGET_FILE:tye_default_start_method>
            $<TARGET_FILE:tye_verification_start_method> $<TARGET_FILE:tye_start_method_fixture>
            $<TARGET_FILE:tye_start_method_null_fixture> $<TARGET_FILE:tye_start_method_invalid_fixture>
            $<TARGET_FILE:tye_start_method_entry_failure_fixture> $<TARGET_FILE:tye_start_method_v2_fixture>)
    set_tests_properties(bootstrapper_start_method_v2_rejected PROPERTIES TIMEOUT 30)

    foreach(start_method_target
            tye_default_start_method
            tye_verification_start_method)
        add_test(NAME ${start_method_target}_single_export
            COMMAND "${CMAKE_COMMAND}"
                -DNM=${CMAKE_NM}
                -DLIBRARY=$<TARGET_FILE:${start_method_target}>
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/kernel/CheckStartMethodExports.cmake")
    endforeach()

    add_executable(process_probe tests/fixtures/ProcessProbe.cpp)
    add_executable(process_service_tests tests/kernel/ProcessServiceTests.cpp)
    target_include_directories(process_service_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/engine/source")
    target_link_libraries(process_service_tests PRIVATE tye_bootstrapper)
    add_dependencies(
        process_service_tests
        process_probe
        tye_host
        tye_verification_start_method)
    foreach(target process_probe process_service_tests)
        target_compile_options(${target} PRIVATE
            -Wall -Wextra -Wpedantic)
    endforeach()
    add_test(NAME bootstrapper_process_service
        COMMAND process_service_tests
            $<TARGET_FILE:process_probe>
            $<TARGET_FILE:tye_host>
            $<TARGET_FILE:tye_verification_start_method>)
    set_tests_properties(bootstrapper_process_service PROPERTIES
        TIMEOUT 30)
    add_test(NAME bootstrapper_process_generation_exhaustion
        COMMAND process_service_tests
            $<TARGET_FILE:process_probe>
            $<TARGET_FILE:tye_host>
            $<TARGET_FILE:tye_verification_start_method> --generation-exhaustion)
    set_tests_properties(bootstrapper_process_generation_exhaustion PROPERTIES TIMEOUT 30)

    add_executable(stage2_project_build_runner_tests
        tests/external/Stage2ProjectBuild/ProjectBuildRunnerTests.cpp)
    target_include_directories(stage2_project_build_runner_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/engine/source"
        "${CMAKE_CURRENT_SOURCE_DIR}/engine/sdk"
        "${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests")
    target_link_libraries(stage2_project_build_runner_tests PRIVATE
        tye_default_startup_adapter tye_bootstrapper tye_core)
    add_dependencies(stage2_project_build_runner_tests
        tye_default_project_manager)
    add_test(NAME stage2_project_build_real_dso
        COMMAND stage2_project_build_runner_tests
            $<TARGET_FILE:tye_default_project_manager>)
    set_tests_properties(stage2_project_build_real_dso PROPERTIES TIMEOUT 30)
    add_executable(stage2_project_cmake_build_tests
        tests/external/Stage2ProjectBuild/ProjectCmakeBuildTests.cpp)
    target_include_directories(stage2_project_cmake_build_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/engine/source" "${CMAKE_CURRENT_SOURCE_DIR}/engine/sdk"
        "${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary" "${CMAKE_CURRENT_SOURCE_DIR}/tests")
    target_link_libraries(stage2_project_cmake_build_tests PRIVATE
        tye_default_startup_adapter tye_bootstrapper tye_core)
    add_dependencies(stage2_project_cmake_build_tests tye_default_project_manager)
    add_test(NAME stage2_project_cmake_build
        COMMAND stage2_project_cmake_build_tests $<TARGET_FILE:tye_default_project_manager> "${CMAKE_COMMAND}")
    set_tests_properties(stage2_project_cmake_build PROPERTIES TIMEOUT 120)
endif()

add_test(NAME bootstrapper_default_dynamic_method
    COMMAND tye_host --epochs 3)
set_tests_properties(bootstrapper_default_dynamic_method PROPERTIES
    PASS_REGULAR_EXPRESSION
        "method=tye.start.default build=default-validation")

add_test(NAME bootstrapper_dynamic_replacement
    COMMAND tye_host
        --start-method $<TARGET_FILE:tye_verification_start_method>)
set_tests_properties(bootstrapper_dynamic_replacement PROPERTIES
    PASS_REGULAR_EXPRESSION
        "method=tye.start.verification build=verification-validation")

add_test(NAME bootstrapper_rejects_missing_dynamic_method
    COMMAND tye_host
        --start-method
        "${CMAKE_BINARY_DIR}/bin/start_methods/does_not_exist${CMAKE_SHARED_LIBRARY_SUFFIX}")
set_tests_properties(bootstrapper_rejects_missing_dynamic_method PROPERTIES
    WILL_FAIL TRUE)

add_test(NAME bootstrapper_rejects_missing_dynamic_method_path
    COMMAND tye_host --start-method)
set_tests_properties(
    bootstrapper_rejects_missing_dynamic_method_path PROPERTIES
    WILL_FAIL TRUE)

add_test(NAME bootstrapper_requires_default_dynamic_method
    COMMAND "${CMAKE_COMMAND}"
        -DTYE_HOST=$<TARGET_FILE:tye_host>
        -DTYE_REPLACEMENT=$<TARGET_FILE:tye_verification_start_method>
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/kernel/RequireDefaultStartMethod.cmake")

foreach(kernel_test_target
        generational_slot_map_tests
        scheduler_tests
        scheduler_ownership_tests
        event_log_tests
        budget_ledger_tests
        work_lifecycle_tests
        diagnostic_tests
        system_host_benchmark
        module_manager_tests
        module_metadata_manifest_tests
        runtime_extension_tests
        runtime_configuration_tests
        project_manager_session_tests
        runtime_control_tests
        host_diagnostic_snapshot_fixture
        runtime_restart_tests
        resource_manager_tests
        resource_load_module_tests
        resource_memory_accounting_tests
        bootstrapper_start_method_tests
        process_service_tests)
    if(TARGET ${kernel_test_target})
        target_link_libraries(${kernel_test_target} PRIVATE
            tye_kernel_core_only_contracts)
    endif()
endforeach()

# Workspace-owned Hub entry. It is not an engine module and is built only when
# an explicit project source is supplied by an offline project build.
set(TYE_HUB_PROJECT_SOURCE_DIR "" CACHE PATH
    "Hub project-owned source directory")
if(TYE_HUB_PROJECT_SOURCE_DIR)
    set(_tye_workspace_entry "${CMAKE_CURRENT_SOURCE_DIR}/templates/EmptyProject/Source/Engine/Modules/Project/module.cpp")
    add_library(tye_project_workspace SHARED "${_tye_workspace_entry}")
    add_executable(tye_project_workspace_manifest tests/fixtures/ModuleManifestAuthorMain.cpp)
    foreach(target IN ITEMS tye_project_workspace tye_project_workspace_manifest)
        target_compile_features(${target} PRIVATE cxx_std_20)
        target_link_libraries(${target} PRIVATE TYE::ModuleSdk)
        target_compile_definitions(${target} PRIVATE TYE_RUNTIME_MODULE_BUILD_ID=1ULL)
    endforeach()
    target_compile_definitions(tye_project_workspace_manifest PRIVATE
        TYE_MANIFEST_GENERATION_POLICY=0 TYE_MANIFEST_MODULE_SOURCE="${_tye_workspace_entry}")
    set_target_properties(tye_project_workspace PROPERTIES PREFIX ""
        CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
    if(APPLE)
        target_link_options(tye_project_workspace PRIVATE "-Wl,-exported_symbol,_TYE_LoadModuleBootstrap_v1")
    endif()
    add_dependencies(tye_project_workspace tye_project_workspace_manifest)
    set_property(TARGET tye_project_workspace APPEND PROPERTY LINK_DEPENDS
        "$<TARGET_FILE:tye_project_workspace_manifest>")
    add_custom_command(TARGET tye_project_workspace POST_BUILD
        COMMAND $<TARGET_FILE:tye_project_workspace_manifest>
            $<TARGET_FILE:tye_project_workspace> "$<TARGET_FILE:tye_project_workspace>.manifest.json" VERBATIM)
    file(REAL_PATH "${TYE_HUB_PROJECT_SOURCE_DIR}" _tye_hub_source)
    if(APPLE)
        # Only the desktop Hub build publishes by default. A development
        # build can explicitly join the same store or use an isolated one.
        get_filename_component(_tye_hub_root "${_tye_hub_source}" DIRECTORY)
        set(_tye_default_store "")
        if(CMAKE_BINARY_DIR STREQUAL "${_tye_hub_root}/.build")
            set(_tye_default_store "${_tye_hub_root}/.tye/Build/EngineStore")
        endif()
        set(TYE_HUB_ENGINE_STORE "${_tye_default_store}" CACHE PATH
            "Refresh common modules in this initialized Hub store after linking (empty disables)")
        if(TYE_HUB_ENGINE_STORE)
            foreach(_module tye_default_project_manager tye_window_sdl3 tye_editor
                            tye_transform tye_render tye_ui)
                if(TARGET ${_module})
                    # Appended after the module's manifest generation command.
                    add_custom_command(TARGET ${_module} POST_BUILD
                        COMMAND "${Python3_EXECUTABLE}" -B "${_tye_hub_root}/tools/publish_engine.py"
                            --build "${CMAKE_BINARY_DIR}" --store "${TYE_HUB_ENGINE_STORE}"
                            --refresh-module "${_module}"
                        VERBATIM)
                endif()
            endforeach()
        endif()
    endif()
    set(_tye_workspace_editor_entry "${CMAKE_CURRENT_SOURCE_DIR}/templates/EmptyProject/Source/Engine/Modules/ProjectEditor/module.cpp")
    set(_tye_workspace_editor_logic "${CMAKE_CURRENT_SOURCE_DIR}/templates/EmptyProject/Source/Assets/Editor/WorldEditor.cpp")
    set(_tye_workspace_editor_control "${CMAKE_CURRENT_SOURCE_DIR}/templates/EmptyProject/Source/Engine/Modules/ProjectEditor/control/WorldEditorControl.cpp")
    add_library(tye_project_workspace_editor SHARED "${_tye_workspace_editor_entry}" "${_tye_workspace_editor_logic}" "${_tye_workspace_editor_control}")
    add_executable(tye_project_workspace_editor_manifest tests/fixtures/ModuleManifestAuthorMain.cpp "${_tye_workspace_editor_logic}" "${_tye_workspace_editor_control}")
    foreach(target IN ITEMS tye_project_workspace_editor tye_project_workspace_editor_manifest)
        target_compile_features(${target} PRIVATE cxx_std_20)
        target_link_libraries(${target} PRIVATE TYE::ModuleSdk)
        target_include_directories(${target} PRIVATE "${TYE_EDITOR_BUILD_HEADER_ROOT}"
            "${TYE_STAGE2_ECS_BUILD_HEADER_ROOT}" "${TYE_TRANSFORM_BUILD_HEADER_ROOT}" "${TYE_RENDER_BUILD_HEADER_ROOT}")
        target_compile_definitions(${target} PRIVATE TYE_RUNTIME_MODULE_BUILD_ID=1ULL)
    endforeach()
    target_compile_definitions(tye_project_workspace_editor_manifest PRIVATE
        TYE_MANIFEST_GENERATION_POLICY=0 TYE_MANIFEST_MODULE_SOURCE="${_tye_workspace_editor_entry}")
    set_target_properties(tye_project_workspace_editor PROPERTIES PREFIX ""
        CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
    if(APPLE)
        target_link_options(tye_project_workspace_editor PRIVATE "-Wl,-exported_symbol,_TYE_LoadModuleBootstrap_v1")
    endif()
    add_dependencies(tye_project_workspace_editor tye_project_workspace_editor_manifest)
    set_property(TARGET tye_project_workspace_editor APPEND PROPERTY LINK_DEPENDS
        "$<TARGET_FILE:tye_project_workspace_editor_manifest>")
    add_custom_command(TARGET tye_project_workspace_editor POST_BUILD
        COMMAND $<TARGET_FILE:tye_project_workspace_editor_manifest>
            $<TARGET_FILE:tye_project_workspace_editor> "$<TARGET_FILE:tye_project_workspace_editor>.manifest.json" VERBATIM)
    set(_tye_hub_entry "${_tye_hub_source}/HubModule.cpp")
    set(_tye_hub_data "${_tye_hub_source}/HubProjectData.mm")
    if(NOT EXISTS "${_tye_hub_entry}")
        message(FATAL_ERROR "Hub project source is missing HubModule.cpp")
    endif()
    add_library(tye_hub_project SHARED "${_tye_hub_entry}" "${_tye_hub_data}")
    target_compile_features(tye_hub_project PRIVATE cxx_std_20)
    target_compile_definitions(tye_hub_project PRIVATE
        TYE_RUNTIME_MODULE_BUILD_ID=1ULL)
    target_include_directories(tye_hub_project PRIVATE
        "${TYE_EDITOR_BUILD_HEADER_ROOT}"
        "${TYE_PROJECT_MANAGER_BUILD_HEADER_ROOT}")
    target_link_libraries(tye_hub_project PRIVATE TYE::ModuleSdk
        "-framework Foundation")
    set_target_properties(tye_hub_project PROPERTIES
        PREFIX "" OUTPUT_NAME "tye_hub_project"
        CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
    if(APPLE)
        target_link_options(tye_hub_project PRIVATE
            "-Wl,-exported_symbol,_TYE_LoadModuleBootstrap_v1")
    endif()
    add_executable(tye_hub_project_manifest
        tests/fixtures/ModuleManifestAuthorMain.cpp "${_tye_hub_data}")
    target_compile_features(tye_hub_project_manifest PRIVATE cxx_std_20)
    target_compile_definitions(tye_hub_project_manifest PRIVATE
        TYE_RUNTIME_MODULE_BUILD_ID=1ULL TYE_MANIFEST_GENERATION_POLICY=0
        TYE_MANIFEST_MODULE_SOURCE="${_tye_hub_entry}")
    target_include_directories(tye_hub_project_manifest PRIVATE
        "${TYE_EDITOR_BUILD_HEADER_ROOT}"
        "${TYE_PROJECT_MANAGER_BUILD_HEADER_ROOT}")
    target_link_libraries(tye_hub_project_manifest PRIVATE TYE::ModuleSdk
        "-framework Foundation")
    add_dependencies(tye_hub_project tye_hub_project_manifest tye_project_sdk)
    set_property(TARGET tye_hub_project APPEND PROPERTY LINK_DEPENDS
        "$<TARGET_FILE:tye_hub_project_manifest>")
    add_custom_command(TARGET tye_hub_project POST_BUILD
        COMMAND $<TARGET_FILE:tye_hub_project_manifest>
            $<TARGET_FILE:tye_hub_project>
            "$<TARGET_FILE:tye_hub_project>.manifest.json"
        VERBATIM)
    add_executable(tye_hub_project_state_tests
        "${_tye_hub_source}/../tests/HubStateTests.cpp" "${_tye_hub_data}"
        tests/fixtures/HubPackageService.cpp)
    target_compile_features(tye_hub_project_state_tests PRIVATE cxx_std_20)
    target_compile_definitions(tye_hub_project_state_tests PRIVATE
        TYE_RUNTIME_MODULE_BUILD_ID=1ULL TYE_TEST_PACKAGE_BUNDLES="${CMAKE_BINARY_DIR}/package-bundles")
    add_dependencies(tye_hub_project_state_tests tye_package_bundles)
    target_include_directories(tye_hub_project_state_tests PRIVATE
        "${TYE_EDITOR_BUILD_HEADER_ROOT}"
        "${TYE_PROJECT_MANAGER_BUILD_HEADER_ROOT}")
    target_link_libraries(tye_hub_project_state_tests PRIVATE TYE::ModuleSdk
        "-framework Foundation")
    add_test(NAME tye_hub_project_state COMMAND tye_hub_project_state_tests)
    set_tests_properties(tye_hub_project_state PROPERTIES TIMEOUT 15)
    add_test(NAME new_package_project_bootstrap COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/packages/CheckNewPackageProject.py"
        --source-root "${CMAKE_CURRENT_SOURCE_DIR}" --probe $<TARGET_FILE:tye_hub_project_state_tests>
        --bins "${CMAKE_BINARY_DIR}/bin" --sdk "${CMAKE_BINARY_DIR}/project-sdk"
        --host $<TARGET_FILE:tye_host> --cmake "${CMAKE_COMMAND}" --compiler "${CMAKE_CXX_COMPILER}")
    set_tests_properties(new_package_project_bootstrap PROPERTIES TIMEOUT 720 RUN_SERIAL TRUE)
    add_test(NAME new_package_world_host_authoring COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/packages/CheckNewPackageProject.py"
        --world-host-authoring-only
        --source-root "${CMAKE_CURRENT_SOURCE_DIR}" --probe $<TARGET_FILE:tye_hub_project_state_tests>
        --bins "${CMAKE_BINARY_DIR}/bin" --sdk "${CMAKE_BINARY_DIR}/project-sdk"
        --host $<TARGET_FILE:tye_host> --cmake "${CMAKE_COMMAND}" --compiler "${CMAKE_CXX_COMPILER}")
    set_tests_properties(new_package_world_host_authoring PROPERTIES TIMEOUT 720 RUN_SERIAL TRUE)
    add_test(NAME tye_empty_project_world_host
        COMMAND "${Python3_EXECUTABLE}"
            "${_tye_hub_source}/../tests/CheckDefaultWorldHost.py"
            --skeleton "${CMAKE_CURRENT_SOURCE_DIR}/templates/EmptyProject"
            --packages "${CMAKE_BINARY_DIR}/bin"
            --manager $<TARGET_FILE:tye_default_project_manager>
            --host $<TARGET_FILE:tye_host>)
    set_tests_properties(tye_empty_project_world_host PROPERTIES TIMEOUT 75 RUN_SERIAL TRUE)
endif()

# This is intentionally last: every runtime DSO target must have been
# registered before the configure-time one-to-one audit runs.
if(TYE_BUILD_STAGE2_ECS)
    add_executable(standard_project_entity_panels_tests
        tests/packages/StandardProjectEntityPanelsTests.cpp modules/ordinary/Transform/base/TransformWorld.cpp
        modules/ordinary/Editor/base/EditorWorld.cpp)
    target_compile_features(standard_project_entity_panels_tests PRIVATE cxx_std_20)
    target_link_libraries(standard_project_entity_panels_tests PRIVATE tye_ecs_runtime TYE::ModuleSdk)
    target_include_directories(standard_project_entity_panels_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary"
        "${TYE_EDITOR_BUILD_HEADER_ROOT}" "${TYE_STAGE2_ECS_BUILD_HEADER_ROOT}"
        "${TYE_TRANSFORM_BUILD_HEADER_ROOT}" "${TYE_RENDER_BUILD_HEADER_ROOT}" "${TYE_SCENE_CONTENT_HEADER_ROOT}")
    target_include_directories(standard_project_entity_panels_tests SYSTEM PRIVATE "${TYE_ENTT_INPUT_DIR}")
    add_test(NAME standard_project_entity_panels COMMAND standard_project_entity_panels_tests)
    set_tests_properties(standard_project_entity_panels PROPERTIES TIMEOUT 15)
endif()
include(cmake/install/ProjectSdk.cmake)
if(TARGET tye_project_sdk)
    add_dependencies(tye_project_sdk tye_package_bundles)
endif()
if(TYE_HUB_PROJECT_SOURCE_DIR AND TYE_BUILD_STAGE2_ECS)
    add_library(TYE::EcsRuntime ALIAS tye_ecs_runtime)
    set(TYE_PROJECT_SDK_AUTHOR_SOURCE "${TYE_PROJECT_SDK_ROOT}/tools/ModuleManifestAuthorMain.cpp")
    set(TYE_PROJECT_SDK_ECS_ENTRY "${TYE_PROJECT_SDK_ROOT}/adapter/Ecs/module.cpp")
    set(TYE_PROJECT_SDK_ECS_ADAPTER_ROOT "${TYE_PROJECT_SDK_ROOT}/adapter/Ecs/base")
    set(TYE_PROJECT_SDK_ENTT_ROOT "${TYE_ENTT_INPUT_DIR}")
    include(templates/EmptyProject/Source/Engine/Build/DefaultWorldTargets.cmake)
    # The default project owns a different ECS catalog from the generic engine
    # module. Both packages keep their runtime filename, in separate directories.
    set(_default_sdk_contracts "${TYE_PROJECT_SDK_INCLUDE_ROOTS}")
    # The embedded template explicitly selects these two adapter packages;
    # the basic project SDK continues to expose only capability contracts.
    list(APPEND TYE_PROJECT_SDK_INCLUDE_ROOTS "${TYE_ECS_SCRIPT_BUILD_HEADER_ROOT}" "${TYE_GAME_UI_ADAPTER_HEADER_ROOT}" "${TYE_RENDER_ECS_BUILD_HEADER_ROOT}" "${TYE_TRANSFORM_ECS_BUILD_HEADER_ROOT}" "${TYE_SCENE_CONTENT_HEADER_ROOT}" "${_scene_document_contract_root}")
    list(APPEND TYE_PROJECT_SDK_INCLUDE_ROOTS "${TYE_RENDER_ASSETS_BUILD_HEADER_ROOT}" "${TYE_RENDER_PIPELINE_BUILD_HEADER_ROOT}")
    tye_add_default_world_targets(tye_project_default_world tye_default_project_ecs "${CMAKE_BINARY_DIR}/bin/default-project")
    set(TYE_PROJECT_SDK_INCLUDE_ROOTS "${_default_sdk_contracts}")
    add_test(NAME tye_default_world_lighting_host
        COMMAND "${Python3_EXECUTABLE}" "${_tye_hub_source}/../tests/CheckDefaultWorldHost.py"
            --skeleton "${CMAKE_CURRENT_SOURCE_DIR}/templates/EmptyProject"
            --packages "${CMAKE_BINARY_DIR}/bin"
            --manager $<TARGET_FILE:tye_default_project_manager>
            --host $<TARGET_FILE:tye_host> --default-scene)
    set_tests_properties(tye_default_world_lighting_host PROPERTIES TIMEOUT 90 RUN_SERIAL TRUE)
endif()
# These project/test consumers assemble concrete ECS adapters explicitly.
# Capability module targets retain their public domain contracts only.
foreach(_adapter_consumer standard_project_entity_panels_tests
    tye_project_workspace_editor tye_project_workspace_editor_manifest
    stage2_transform_domain_test trs_data_layout_host_test)
    if(TARGET ${_adapter_consumer})
        target_include_directories(${_adapter_consumer} PRIVATE
            "${TYE_RENDER_ECS_BUILD_HEADER_ROOT}" "${TYE_TRANSFORM_ECS_BUILD_HEADER_ROOT}")
    endif()
endforeach()
if(TARGET standard_project_entity_panels_tests)
    target_include_directories(standard_project_entity_panels_tests PRIVATE "${TYE_GAME_UI_ADAPTER_HEADER_ROOT}" "${TYE_EDITOR_WINDOWS_HEADER_ROOT}")
endif()
foreach(_game_ui_consumer tye_project_workspace_editor tye_project_workspace_editor_manifest)
    if(TARGET ${_game_ui_consumer})
        target_include_directories(${_game_ui_consumer} PRIVATE
            "${TYE_EDITOR_WINDOWS_HEADER_ROOT}" "${CMAKE_CURRENT_BINARY_DIR}/render-default"
            "${TYE_RENDER_PIPELINE_BUILD_HEADER_ROOT}" "${TYE_RENDER_ASSETS_BUILD_HEADER_ROOT}"
            "${TYE_GAME_UI_ADAPTER_HEADER_ROOT}" "${TYE_SCENE_CONTENT_HEADER_ROOT}" "${_scene_document_contract_root}" "${TYE_ECS_SCRIPT_BUILD_HEADER_ROOT}" "${TYE_RENDER_ECS_BUILD_HEADER_ROOT}" "${TYE_TRANSFORM_ECS_BUILD_HEADER_ROOT}" "${TYE_PROJECT_MANAGER_BUILD_HEADER_ROOT}")
        if(TYE_IMAGE_VIEW_BUILD_HEADER_ROOT)
            target_include_directories(${_game_ui_consumer} PRIVATE "${TYE_IMAGE_VIEW_BUILD_HEADER_ROOT}")
        endif()
    endif()
endforeach()
foreach(_input_consumer stage2_input_test stage2_action_trajectory_test)
    if(TARGET ${_input_consumer})
        target_include_directories(${_input_consumer} PRIVATE "${TYE_INPUT_WINDOW_BUILD_HEADER_ROOT}")
    endif()
endforeach()
tye_validate_runtime_module_registry()
add_test(NAME package_layout_migration COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/packages/TestPackageLayoutMigration.py")
set_tests_properties(package_layout_migration PROPERTIES TIMEOUT 30)
include(cmake/kernel/TestLaunchPolicy.cmake)
tye_configure_test_launch_policy()
