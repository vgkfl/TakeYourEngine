cmake_minimum_required(VERSION 3.22)
project(Stage2Ui LANGUAGES C CXX)
enable_testing()

set(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../..")
include("${ROOT}/cmake/dependencies/RmlUi.cmake")
add_executable(stage2_ui_test
    Test.cpp
    "${ROOT}/modules/ordinary/Ui/base/UiWorld.cpp")
target_compile_features(stage2_ui_test PRIVATE cxx_std_20)
target_include_directories(stage2_ui_test PRIVATE "${ROOT}/modules/ordinary" "${ROOT}/engine/sdk")

add_library(stage2_ui_module_compile OBJECT "${ROOT}/modules/ordinary/Ui/module.cpp")
target_compile_features(stage2_ui_module_compile PRIVATE cxx_std_20)
target_include_directories(stage2_ui_module_compile PRIVATE
    "${ROOT}/modules/ordinary" "${ROOT}/engine/sdk" "${ROOT}/engine/source"
    "${ROOT}/modules/core" "${ROOT}/resource_modules"
    "${ROOT}/modules/launcher")

if(APPLE)
    target_compile_options(stage2_ui_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
    target_compile_options(stage2_ui_module_compile PRIVATE
        -Wall -Wextra -Wpedantic -Werror)
endif()
add_test(NAME stage2_ui_domain COMMAND stage2_ui_test)

add_executable(stage2_game_ui_test GameUiTest.cpp "${ROOT}/modules/ordinary/Ui/base/GameUiWorld.cpp")
target_compile_features(stage2_game_ui_test PRIVATE cxx_std_20)
target_compile_options(stage2_game_ui_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
target_include_directories(stage2_game_ui_test PRIVATE "${ROOT}/modules/ordinary" "${ROOT}/modules/core" "${ROOT}/engine/sdk")
target_link_libraries(stage2_game_ui_test PRIVATE RmlUi::Core)
target_include_directories(stage2_game_ui_test PRIVATE "${TYE_UI_GENERATED_DIR}")
target_compile_definitions(stage2_game_ui_test PRIVATE TYE_UI_FONT="${TYE_RMLUI_SOURCE_DIR}/Samples/assets/LatoLatin-Regular.ttf")
add_test(NAME stage2_game_ui_documents COMMAND stage2_game_ui_test)
set_tests_properties(stage2_game_ui_documents PROPERTIES TIMEOUT 30)
add_executable(stage2_ecs_ui_test EcsUiTest.cpp "${ROOT}/modules/ordinary/Ui/base/GameUiWorld.cpp"
    "${ROOT}/modules/core/Ecs/control/EcsWorld.cpp")
target_compile_features(stage2_ecs_ui_test PRIVATE cxx_std_20)
target_compile_options(stage2_ecs_ui_test PRIVATE -Wall -Wextra -Wpedantic -Werror -Wno-missing-field-initializers)
target_include_directories(stage2_ecs_ui_test PRIVATE "${ROOT}/modules/ordinary" "${ROOT}/modules/core" "${ROOT}/engine/sdk" "${ROOT}/engine/source" "${TYE_UI_GENERATED_DIR}" "${ROOT}/packages/GameUi/Runtime")
foreach(package TransformEcs RenderEcs SceneContent EditorWindows)
    target_include_directories(stage2_ecs_ui_test PRIVATE "${ROOT}/packages/${package}/Runtime")
endforeach()
target_include_directories(stage2_ecs_ui_test SYSTEM PRIVATE "${ROOT}/.cache/third-party/entt/3.15.0")
target_link_libraries(stage2_ecs_ui_test PRIVATE RmlUi::Core)
add_test(NAME stage2_ecs_ui_components COMMAND stage2_ecs_ui_test)
set_tests_properties(stage2_ecs_ui_components PROPERTIES TIMEOUT 30)

if(APPLE)
    enable_language(OBJCXX)
    add_executable(stage2_game_ui_render GameUiRenderTest.mm
        "${ROOT}/modules/ordinary/Ui/base/GameUiWorld.cpp"
        "${ROOT}/modules/core/Render/control/SceneRenderer.cpp"
        "${ROOT}/modules/core/Render/Metal/base/PassGraph.cpp"
        "${ROOT}/modules/core/Render/Metal/control/MetalRenderer.mm")
    target_compile_features(stage2_game_ui_render PRIVATE cxx_std_20)
    target_compile_options(stage2_game_ui_render PRIVATE -Wall -Wextra -Wpedantic -Werror)
    target_include_directories(stage2_game_ui_render PRIVATE "${ROOT}/modules/ordinary" "${ROOT}/modules/core" "${ROOT}/engine/source" "${ROOT}/engine/sdk")
    target_link_libraries(stage2_game_ui_render PRIVATE RmlUi::Core
        "-framework Metal" "-framework QuartzCore" "-framework Foundation" "-framework CoreGraphics")
    target_include_directories(stage2_game_ui_render PRIVATE "${TYE_UI_GENERATED_DIR}")
    target_compile_definitions(stage2_game_ui_render PRIVATE TYE_UI_FONT="${TYE_RMLUI_SOURCE_DIR}/Samples/assets/LatoLatin-Regular.ttf")
    add_test(NAME stage2_game_ui_metal COMMAND stage2_game_ui_render)
    set_tests_properties(stage2_game_ui_metal PROPERTIES TIMEOUT 30)
    find_package(SDL3 3.4.16 EXACT CONFIG QUIET PATHS
        "${ROOT}/.cache/third-party/sdl3/3.4.16/sdk/share/cmake/SDL3")
    if(TARGET SDL3::SDL3)
        add_executable(stage2_game_ui_window GameUiWindowTest.mm
            "${ROOT}/modules/ordinary/Ui/base/GameUiWorld.cpp"
            "${ROOT}/modules/core/Render/Metal/base/PassGraph.cpp"
            "${ROOT}/modules/core/Render/Metal/control/MetalRenderer.mm"
            "${ROOT}/modules/launcher/WindowSDL3/base/WindowService.cpp"
            "${ROOT}/modules/launcher/WindowSDL3/base/EmbeddedMetalView.mm")
        target_compile_features(stage2_game_ui_window PRIVATE cxx_std_20)
        target_compile_options(stage2_game_ui_window PRIVATE -Wall -Wextra -Wpedantic -Werror)
        target_include_directories(stage2_game_ui_window PRIVATE "${ROOT}/modules/ordinary" "${ROOT}/modules/core" "${ROOT}/modules/launcher" "${ROOT}/engine/sdk" "${ROOT}/engine/source" "${ROOT}/packages/GameUi/Runtime")
        target_compile_definitions(stage2_game_ui_window PRIVATE TYE_UI_FONT="${TYE_RMLUI_SOURCE_DIR}/Samples/assets/LatoLatin-Regular.ttf")
        target_link_libraries(stage2_game_ui_window PRIVATE RmlUi::Core SDL3::SDL3
            "-framework Metal" "-framework QuartzCore" "-framework Foundation" "-framework CoreGraphics" "-framework AppKit")
        target_include_directories(stage2_game_ui_window PRIVATE "${TYE_UI_GENERATED_DIR}")
        get_target_property(_tye_ui_sdl SDL3::SDL3 IMPORTED_LOCATION)
        get_filename_component(_tye_ui_framework "${_tye_ui_sdl}" DIRECTORY)
        get_filename_component(_tye_ui_framework_parent "${_tye_ui_framework}" DIRECTORY)
        set_target_properties(stage2_game_ui_window PROPERTIES BUILD_RPATH "${_tye_ui_framework_parent}")
        add_test(NAME stage2_game_ui_window COMMAND stage2_game_ui_window)
        set_tests_properties(stage2_game_ui_window PROPERTIES TIMEOUT 30 RUN_SERIAL TRUE)
    endif()
endif()
