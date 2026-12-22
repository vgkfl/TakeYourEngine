cmake_minimum_required(VERSION 3.22)
project(TyeStage2WorkbenchTests LANGUAGES CXX)

get_filename_component(TYE_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
add_executable(stage2_workbench_model_tests ProjectBuildPanelModelTests.cpp)
target_compile_features(stage2_workbench_model_tests PRIVATE cxx_std_20)
target_include_directories(stage2_workbench_model_tests PRIVATE
    "${TYE_ROOT}/tools/editor"
    "${TYE_ROOT}/engine/source"
    "${TYE_ROOT}/engine/sdk"
    "${TYE_ROOT}/modules/ordinary")
enable_testing()
add_test(NAME stage2_workbench_model COMMAND stage2_workbench_model_tests)

set(TYE_ENGINE_BUILD_DIR "" CACHE PATH
    "Optional existing offline TYE build tree for the real Host/ProjectManager test")
if(TYE_ENGINE_BUILD_DIR)
    file(GLOB _tye_local_tbb
        "${TYE_ENGINE_BUILD_DIR}/appleclang_*_debug/libtbb_debug.*.*.dylib")
    list(LENGTH _tye_local_tbb _tye_tbb_count)
    if(NOT _tye_tbb_count EQUAL 1)
        message(FATAL_ERROR "The selected TYE build tree needs one local debug oneTBB library")
    endif()
    add_executable(stage2_workbench_real_host_tests
        ProjectBuildPanelRealHostTests.cpp
        "${TYE_ROOT}/tools/editor/stage2_workbench/ProjectEditorScript.cpp"
        "${TYE_ROOT}/tools/editor/stage2_workbench/EditorUiBridge.cpp"
        "${TYE_ROOT}/engine/source/Bootstrapper/service/ProcessService.cpp"
        "${TYE_ROOT}/modules/ordinary/Editor/base/EditorWorld.cpp"
        "${TYE_ROOT}/modules/ordinary/Ui/base/UiWorld.cpp")
    target_compile_features(stage2_workbench_real_host_tests PRIVATE cxx_std_20)
    target_include_directories(stage2_workbench_real_host_tests PRIVATE
        "${TYE_ROOT}/tools/editor"
        "${TYE_ROOT}/engine/source"
        "${TYE_ROOT}/engine/sdk"
        "${TYE_ROOT}/modules/ordinary"
        "${TYE_ROOT}/modules/core"
        "${TYE_ROOT}/modules/launcher"
        "${TYE_ROOT}/tests")
    target_link_libraries(stage2_workbench_real_host_tests PRIVATE
        "${TYE_ENGINE_BUILD_DIR}/engine/source/Bootstrapper/libtye_default_startup_adapter.a"
        "${TYE_ENGINE_BUILD_DIR}/engine/source/Bootstrapper/libtye_bootstrapper.a"
        "${TYE_ENGINE_BUILD_DIR}/engine/source/RuntimeControl/libtye_runtime_control.a"
        "${TYE_ENGINE_BUILD_DIR}/libtye_core.a"
        "${_tye_local_tbb}"
        "${TYE_ENGINE_BUILD_DIR}/engine/source/common/libtye_native_library.a"
        "${TYE_ENGINE_BUILD_DIR}/engine/source/common/libtye_budget_support.a"
        "${TYE_ENGINE_BUILD_DIR}/module-sdk/lib/libtye_module_sdk.a")
    add_test(NAME stage2_workbench_real_host
        COMMAND stage2_workbench_real_host_tests
            "${TYE_ENGINE_BUILD_DIR}/bin/project_manager/tye_default_project_manager.dylib")
endif()

# The UI translation unit is opt-in until the reviewed local ImGui source and
# a Workbench frame/present owner are connected by the Host build.
set(TYE_LOCAL_IMGUI_INCLUDE_DIR "" CACHE PATH "Reviewed offline ImGui headers")
if(TYE_LOCAL_IMGUI_INCLUDE_DIR)
    add_library(stage2_workbench_panel OBJECT
        "${TYE_ROOT}/tools/editor/stage2_workbench/ProjectBuildPanel.cpp")
    target_compile_features(stage2_workbench_panel PRIVATE cxx_std_20)
    target_include_directories(stage2_workbench_panel PRIVATE
        "${TYE_ROOT}/tools/editor"
        "${TYE_ROOT}/engine/source"
        "${TYE_ROOT}/engine/sdk"
        "${TYE_ROOT}/modules/ordinary"
        "${TYE_LOCAL_IMGUI_INCLUDE_DIR}")
endif()
