cmake_minimum_required(VERSION 3.22)
project(TyeStage2ProjectBuildTests LANGUAGES CXX)

get_filename_component(TYE_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
add_executable(stage2_project_build_tests ProjectBuildTests.cpp)
target_compile_features(stage2_project_build_tests PRIVATE cxx_std_20)
target_include_directories(stage2_project_build_tests PRIVATE
    "${TYE_ROOT}/engine/source"
    "${TYE_ROOT}/engine/sdk"
    "${TYE_ROOT}/modules/ordinary")
enable_testing()
add_test(NAME stage2_project_build_plan_state COMMAND stage2_project_build_tests)

find_package(Threads REQUIRED)
add_executable(stage2_process_capture_tests
    ProcessCaptureTests.cpp
    "${TYE_ROOT}/engine/source/Bootstrapper/service/ProcessService.cpp")
target_compile_features(stage2_process_capture_tests PRIVATE cxx_std_20)
target_include_directories(stage2_process_capture_tests PRIVATE
    "${TYE_ROOT}/engine/source"
    "${TYE_ROOT}/engine/sdk"
    "${TYE_ROOT}/modules/ordinary")
target_link_libraries(stage2_process_capture_tests PRIVATE Threads::Threads)
add_test(NAME stage2_process_capture COMMAND stage2_process_capture_tests)

set(TYE_ENGINE_BUILD_DIR "" CACHE PATH
    "Optional existing offline TYE build tree for the real DSO runner test")
if(TYE_ENGINE_BUILD_DIR)
    file(GLOB _tye_local_tbb
        "${TYE_ENGINE_BUILD_DIR}/appleclang_*_debug/libtbb_debug.*.*.dylib")
    list(LENGTH _tye_local_tbb _tye_tbb_count)
    if(NOT _tye_tbb_count EQUAL 1)
        message(FATAL_ERROR "The selected TYE build tree needs one local debug oneTBB library")
    endif()
    add_executable(stage2_project_build_runner_tests
        ProjectBuildRunnerTests.cpp)
    target_compile_features(stage2_project_build_runner_tests PRIVATE cxx_std_20)
    target_include_directories(stage2_project_build_runner_tests PRIVATE
        "${TYE_ROOT}/engine/source"
        "${TYE_ROOT}/engine/sdk"
        "${TYE_ROOT}/modules/ordinary"
        "${TYE_ROOT}/tests")
    target_link_libraries(stage2_project_build_runner_tests PRIVATE
        "${TYE_ENGINE_BUILD_DIR}/engine/source/Bootstrapper/libtye_default_startup_adapter.a"
        "${TYE_ENGINE_BUILD_DIR}/engine/source/Bootstrapper/libtye_bootstrapper.a"
        "${TYE_ENGINE_BUILD_DIR}/engine/source/RuntimeControl/libtye_runtime_control.a"
        "${TYE_ENGINE_BUILD_DIR}/libtye_core.a"
        "${_tye_local_tbb}"
        "${TYE_ENGINE_BUILD_DIR}/engine/source/common/libtye_native_library.a"
        "${TYE_ENGINE_BUILD_DIR}/engine/source/common/libtye_budget_support.a"
        "${TYE_ENGINE_BUILD_DIR}/module-sdk/lib/libtye_module_sdk.a")
    add_test(NAME stage2_project_build_real_dso
        COMMAND stage2_project_build_runner_tests
            "${TYE_ENGINE_BUILD_DIR}/bin/project_manager/tye_default_project_manager.dylib")
endif()
