cmake_minimum_required(VERSION 3.22)
project(Stage2Render LANGUAGES CXX OBJCXX)
enable_testing()

if(NOT APPLE)
    message(FATAL_ERROR "Stage2Render Metal test requires macOS")
endif()

get_filename_component(TYE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(RENDER_ROOT "${TYE_ROOT}/modules/core/Render")
add_executable(stage2_render_shader_material ShaderMaterialTest.cpp
    "${RENDER_ROOT}/base/AssetResources.cpp" "${RENDER_ROOT}/control/SceneRenderer.cpp"
    "${RENDER_ROOT}/Metal/base/PassGraph.cpp" "${RENDER_ROOT}/Metal/control/MetalRenderer.mm")
target_compile_features(stage2_render_shader_material PRIVATE cxx_std_20)
target_compile_options(stage2_render_shader_material PRIVATE -Wall -Wextra -Wpedantic -Werror)
target_include_directories(stage2_render_shader_material PRIVATE "${TYE_ROOT}/modules/core" "${TYE_ROOT}/engine/source" "${TYE_ROOT}/engine/sdk")
target_link_libraries(stage2_render_shader_material PRIVATE "-framework Metal" "-framework QuartzCore" "-framework Foundation" "-framework CoreGraphics")
add_test(NAME stage2_render_shader_material COMMAND stage2_render_shader_material)
set_tests_properties(stage2_render_shader_material PROPERTIES TIMEOUT 30)

add_executable(stage2_render_test
    Test.cpp
    "${RENDER_ROOT}/Metal/base/PassGraph.cpp"
    "${RENDER_ROOT}/Metal/control/MetalRenderer.mm")
target_compile_features(stage2_render_test PRIVATE cxx_std_20)
target_compile_options(stage2_render_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
target_include_directories(stage2_render_test PRIVATE
    "${TYE_ROOT}/modules/core" "${TYE_ROOT}/engine/sdk" "${TYE_ROOT}/engine/source")
target_link_libraries(stage2_render_test PRIVATE
    "-framework Metal" "-framework QuartzCore" "-framework Foundation"
    "-framework CoreGraphics")
add_test(NAME stage2_render_metal_offscreen COMMAND stage2_render_test)

add_executable(stage2_render_scene_test
    SceneTest.cpp
    "${RENDER_ROOT}/control/SceneRenderer.cpp"
    "${RENDER_ROOT}/Metal/base/PassGraph.cpp"
    "${RENDER_ROOT}/Metal/control/MetalRenderer.mm")
set_source_files_properties(SceneTest.cpp PROPERTIES LANGUAGE OBJCXX)
target_compile_features(stage2_render_scene_test PRIVATE cxx_std_20)
target_compile_options(stage2_render_scene_test PRIVATE
    -Wall -Wextra -Wpedantic -Werror)
target_include_directories(stage2_render_scene_test PRIVATE
    "${TYE_ROOT}/modules/core" "${TYE_ROOT}/engine/source" "${TYE_ROOT}/engine/sdk"
    "${TYE_ROOT}/packages/RenderAssets/Runtime" "${TYE_ROOT}/packages/RenderPipeline/Runtime")
target_compile_definitions(stage2_render_scene_test PRIVATE
    TYE_RENDER_PIPELINE_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/PipelineAssets")
target_link_libraries(stage2_render_scene_test PRIVATE
    "-framework Metal" "-framework QuartzCore" "-framework Foundation"
    "-framework CoreGraphics")
add_test(NAME stage2_render_scene_lifecycle COMMAND stage2_render_scene_test)
set_tests_properties(stage2_render_scene_lifecycle PROPERTIES
    SKIP_RETURN_CODE 77 TIMEOUT 30)

set(TYE_TEST_DXC "" CACHE FILEPATH "DXC executable for the offline fullscreen shader regression")
set(TYE_TEST_SPIRV_CROSS "" CACHE FILEPATH "SPIRV-Cross executable for the offline fullscreen shader regression")
if(TYE_TEST_DXC OR TYE_TEST_SPIRV_CROSS)
    if(NOT TYE_TEST_DXC OR NOT TYE_TEST_SPIRV_CROSS)
        message(FATAL_ERROR "The offline shader regression requires both DXC and SPIRV-Cross")
    endif()
    find_package(Python3 3.9 REQUIRED COMPONENTS Interpreter)
    set(_hlsl_artifact "${CMAKE_CURRENT_BINARY_DIR}/Grayscale.metalbin.json")
    add_test(NAME stage2_render_compile_hlsl
        COMMAND "${Python3_EXECUTABLE}" "${TYE_ROOT}/tools/codegen/compile_render_shader.py"
            "${CMAKE_CURRENT_SOURCE_DIR}/PipelineAssets/Grayscale.shader.json" "${_hlsl_artifact}"
            --dxc "${TYE_TEST_DXC}" --spirv-cross "${TYE_TEST_SPIRV_CROSS}")
    set_tests_properties(stage2_render_compile_hlsl PROPERTIES FIXTURES_SETUP render_hlsl_artifact TIMEOUT 30)
    set_tests_properties(stage2_render_scene_lifecycle PROPERTIES
        FIXTURES_REQUIRED render_hlsl_artifact
        ENVIRONMENT "TYE_TEST_RENDER_HLSL_ARTIFACT=${_hlsl_artifact}")
endif()

add_executable(stage2_render_graph_test Test.cpp
    "${RENDER_ROOT}/Metal/base/PassGraph.cpp")
target_compile_features(stage2_render_graph_test PRIVATE cxx_std_20)
target_compile_options(stage2_render_graph_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
target_compile_definitions(stage2_render_graph_test PRIVATE TYE_RENDER_GRAPH_ONLY=1)
target_include_directories(stage2_render_graph_test PRIVATE
    "${TYE_ROOT}/modules/core" "${TYE_ROOT}/engine/sdk")
add_test(NAME stage2_render_pass_graph COMMAND stage2_render_graph_test)

add_executable(stage2_render_camera_math CameraMathTest.cpp)
target_compile_features(stage2_render_camera_math PRIVATE cxx_std_20)
target_compile_options(stage2_render_camera_math PRIVATE -Wall -Wextra -Wpedantic -Werror)
target_include_directories(stage2_render_camera_math PRIVATE "${TYE_ROOT}/modules/core")
add_test(NAME stage2_render_camera_math COMMAND stage2_render_camera_math)

add_executable(stage2_render_gpu_graph GpuGraphTest.cpp
    "${RENDER_ROOT}/Metal/base/PassGraph.cpp" "${RENDER_ROOT}/Metal/control/MetalRenderer.mm")
target_compile_features(stage2_render_gpu_graph PRIVATE cxx_std_20)
target_compile_options(stage2_render_gpu_graph PRIVATE -Wall -Wextra -Wpedantic -Werror)
target_include_directories(stage2_render_gpu_graph PRIVATE "${TYE_ROOT}/modules/core" "${TYE_ROOT}/engine/sdk" "${TYE_ROOT}/engine/source")
target_link_libraries(stage2_render_gpu_graph PRIVATE "-framework Metal" "-framework QuartzCore"
    "-framework Foundation" "-framework CoreGraphics")
add_test(NAME stage2_render_gpu_graph_shadow COMMAND stage2_render_gpu_graph)
set_tests_properties(stage2_render_gpu_graph_shadow PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)

add_executable(stage2_render_benchmark Benchmark.cpp
    "${RENDER_ROOT}/Metal/base/PassGraph.cpp"
    "${RENDER_ROOT}/Metal/control/MetalRenderer.mm")
target_compile_features(stage2_render_benchmark PRIVATE cxx_std_20)
target_compile_options(stage2_render_benchmark PRIVATE -Wall -Wextra -Wpedantic -Werror)
target_include_directories(stage2_render_benchmark PRIVATE
    "${TYE_ROOT}/modules/core" "${TYE_ROOT}/engine/sdk" "${TYE_ROOT}/engine/source")
target_link_libraries(stage2_render_benchmark PRIVATE
    "-framework Metal" "-framework QuartzCore" "-framework Foundation"
    "-framework CoreGraphics")

add_library(stage2_render_descriptor OBJECT "${RENDER_ROOT}/module.cpp")
target_sources(stage2_render_descriptor PRIVATE "${RENDER_ROOT}/base/AssetResources.cpp")
target_compile_features(stage2_render_descriptor PRIVATE cxx_std_20)
target_compile_options(stage2_render_descriptor PRIVATE -Wall -Wextra -Wpedantic -Werror)
target_include_directories(stage2_render_descriptor PRIVATE
    "${TYE_ROOT}/modules/core" "${TYE_ROOT}/engine/sdk" "${TYE_ROOT}/engine/source")

find_package(SDL3 3.4.16 EXACT CONFIG QUIET)
if(TARGET SDL3::SDL3)
    add_executable(stage2_render_window_test
        WindowTest.mm
        "${TYE_ROOT}/modules/launcher/WindowSDL3/base/WindowService.cpp"
        "${TYE_ROOT}/modules/launcher/WindowSDL3/base/EmbeddedMetalView.mm"
        "${RENDER_ROOT}/Metal/base/PassGraph.cpp"
        "${RENDER_ROOT}/Metal/control/MetalRenderer.mm")
    target_compile_features(stage2_render_window_test PRIVATE cxx_std_20)
    target_compile_options(stage2_render_window_test PRIVATE
        -Wall -Wextra -Wpedantic -Werror)
    target_include_directories(stage2_render_window_test PRIVATE
        "${TYE_ROOT}/modules/core" "${TYE_ROOT}/modules/launcher"
        "${TYE_ROOT}/engine/sdk" "${TYE_ROOT}/engine/source")
    target_link_libraries(stage2_render_window_test PRIVATE SDL3::SDL3
        "-framework Metal" "-framework QuartzCore" "-framework Foundation"
        "-framework AppKit" "-framework CoreGraphics")
    get_target_property(_sdl3_binary SDL3::SDL3 IMPORTED_LOCATION)
    get_filename_component(_sdl3_framework "${_sdl3_binary}" DIRECTORY)
    get_filename_component(_sdl3_framework_parent "${_sdl3_framework}" DIRECTORY)
    set_target_properties(stage2_render_window_test PROPERTIES
        BUILD_RPATH "${_sdl3_framework_parent}")
    add_test(NAME stage2_render_sdl_window COMMAND stage2_render_window_test)
    add_test(NAME stage2_render_sdl_minimize
        COMMAND stage2_render_window_test minimize)
    set_tests_properties(stage2_render_sdl_minimize PROPERTIES
        SKIP_RETURN_CODE 77 TIMEOUT 15)
    add_test(NAME stage2_render_sdl_restore
        COMMAND stage2_render_window_test restore)
    set_tests_properties(stage2_render_sdl_restore PROPERTIES
        SKIP_RETURN_CODE 77 TIMEOUT 15)
endif()
