cmake_minimum_required(VERSION 3.20)
project(TyeWorkspace LANGUAGES CXX)
if(APPLE)
    enable_language(OBJCXX)
endif()
find_package(TyeProjectSdk CONFIG REQUIRED)
tye_project_package_headers(_template_packages EcsScript GameUi RenderEcs RenderAssets RenderPipeline TransformEcs SceneDocument SceneContent)
list(APPEND TYE_PROJECT_SDK_INCLUDE_ROOTS ${_template_packages} "${CMAKE_CURRENT_BINARY_DIR}/render-default")
include(DefaultWorldTargets.cmake)
get_filename_component(TYE_WORKSPACE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(TYE_PROJECT_MODULE_OUTPUT_DIR "${TYE_WORKSPACE_ROOT}/.tye/Build/Modules" CACHE PATH
    "Project module output; use an isolated directory for validation")
tye_add_default_world_targets(tye_project_default_world tye_project_ecs "${TYE_PROJECT_MODULE_OUTPUT_DIR}")
set(_entry "${CMAKE_CURRENT_SOURCE_DIR}/../Modules/Project/module.cpp")
add_library(tye_project_workspace SHARED "${_entry}")
add_executable(tye_project_workspace_manifest "${TYE_PROJECT_SDK_AUTHOR_SOURCE}")
foreach(target IN ITEMS tye_project_workspace tye_project_workspace_manifest)
    target_compile_features(${target} PRIVATE cxx_std_20)
    target_link_libraries(${target} PRIVATE TYE::ModuleSdk)
    target_include_directories(${target} PRIVATE ${TYE_PROJECT_SDK_INCLUDE_ROOTS})
    target_compile_definitions(${target} PRIVATE TYE_RUNTIME_MODULE_BUILD_ID=1ULL)
endforeach()
target_compile_definitions(tye_project_workspace_manifest PRIVATE
    TYE_MANIFEST_GENERATION_POLICY=0 TYE_MANIFEST_MODULE_SOURCE="${_entry}")
set_target_properties(tye_project_workspace PROPERTIES PREFIX ""
    CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES
    LIBRARY_OUTPUT_DIRECTORY "${TYE_PROJECT_MODULE_OUTPUT_DIR}")
if(APPLE)
    target_link_options(tye_project_workspace PRIVATE "-Wl,-exported_symbol,_TYE_LoadModuleBootstrap_v1")
endif()
add_dependencies(tye_project_workspace tye_project_workspace_manifest)
set_property(TARGET tye_project_workspace APPEND PROPERTY LINK_DEPENDS
    "$<TARGET_FILE:tye_project_workspace_manifest>")
add_custom_command(TARGET tye_project_workspace POST_BUILD
    COMMAND $<TARGET_FILE:tye_project_workspace_manifest>
        $<TARGET_FILE:tye_project_workspace> "$<TARGET_FILE:tye_project_workspace>.manifest.json"
    VERBATIM)

# Concrete editor logic belongs to Assets/Editor and has its own binary.
set(_editor_entry "${CMAKE_CURRENT_SOURCE_DIR}/../Modules/ProjectEditor/module.cpp")
set(_editor_logic "${TYE_WORKSPACE_ROOT}/Source/Assets/Editor/WorldEditor.cpp")
set(_editor_control "${CMAKE_CURRENT_SOURCE_DIR}/../Modules/ProjectEditor/control/WorldEditorControl.cpp")
add_library(tye_project_workspace_editor SHARED "${_editor_entry}" "${_editor_logic}" "${_editor_control}")
add_executable(tye_project_workspace_editor_manifest "${TYE_PROJECT_SDK_AUTHOR_SOURCE}" "${_editor_logic}" "${_editor_control}")
tye_project_package_headers(_editor_packages EditorWindows)
foreach(target IN ITEMS tye_project_workspace_editor tye_project_workspace_editor_manifest)
    target_include_directories(${target} PRIVATE ${_editor_packages})
    target_compile_features(${target} PRIVATE cxx_std_20)
    target_link_libraries(${target} PRIVATE TYE::ModuleSdk)
    target_include_directories(${target} PRIVATE ${TYE_PROJECT_SDK_INCLUDE_ROOTS})
    target_compile_definitions(${target} PRIVATE TYE_RUNTIME_MODULE_BUILD_ID=1ULL)
endforeach()
if(TYE_DEFAULT_WORLD_DISCOVERY)
    # Author tools use the same locked project catalog and selected package
    # headers as their World consumer, including optional importer Views.
    tye_attach_project_discovery("${TYE_DEFAULT_WORLD_DISCOVERY}" editor
        tye_project_workspace_editor tye_project_workspace_editor_manifest)
endif()
target_compile_definitions(tye_project_workspace_editor_manifest PRIVATE
    TYE_MANIFEST_GENERATION_POLICY=0 TYE_MANIFEST_MODULE_SOURCE="${_editor_entry}")
set_target_properties(tye_project_workspace_editor PROPERTIES PREFIX ""
    CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES
    LIBRARY_OUTPUT_DIRECTORY "${TYE_PROJECT_MODULE_OUTPUT_DIR}")
if(APPLE)
    target_link_options(tye_project_workspace_editor PRIVATE "-Wl,-exported_symbol,_TYE_LoadModuleBootstrap_v1")
endif()
add_dependencies(tye_project_workspace_editor tye_project_workspace_editor_manifest)
set_property(TARGET tye_project_workspace_editor APPEND PROPERTY LINK_DEPENDS
    "$<TARGET_FILE:tye_project_workspace_editor_manifest>")
add_custom_command(TARGET tye_project_workspace_editor POST_BUILD
    COMMAND $<TARGET_FILE:tye_project_workspace_editor_manifest>
        $<TARGET_FILE:tye_project_workspace_editor> "$<TARGET_FILE:tye_project_workspace_editor>.manifest.json"
    VERBATIM)
