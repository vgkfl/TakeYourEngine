cmake_minimum_required(VERSION 3.22)
project(TyeDesktopScene LANGUAGES CXX)
enable_testing()
get_filename_component(root "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(TYE_ENTT_INPUT_DIR "${root}/.cache/third-party/entt/3.15.0" CACHE PATH "Reviewed EnTT")
file(SHA256 "${TYE_ENTT_INPUT_DIR}/entt.hpp" header)
file(SHA256 "${TYE_ENTT_INPUT_DIR}/LICENSE" license)
if(NOT header STREQUAL "0c764ba30306173ed0b12b5bee1250541a64a6e2a863bbf25ea1828d2d200a53" OR
   NOT license STREQUAL "3e006921bc500b1284f13e5f880b7b5c3654d71f28f7cfab25a4553e343eec5b")
    message(FATAL_ERROR "Expected original EnTT 3.15.0 header and license")
endif()
find_package(SDL3 3.4.16 EXACT CONFIG REQUIRED PATHS
    "${root}/.cache/third-party/sdl3/3.4.16/sdk/share/cmake/SDL3")
set(assets "${root}/templates/EmptyProject/Source/Assets")
add_executable(tye_desktop_scene Main.cpp Scene.cpp
    "${root}/modules/core/Ecs/control/EcsWorld.cpp"
    "${root}/modules/ordinary/Transform/base/TransformWorld.cpp")
target_compile_features(tye_desktop_scene PRIVATE cxx_std_20)
target_compile_definitions(tye_desktop_scene PRIVATE NOMINMAX)
target_include_directories(tye_desktop_scene PRIVATE "${assets}/DefaultWorld"
    "${root}/modules/core" "${root}/engine/sdk" "${root}/modules/ordinary" "${root}/engine/source"
    "${root}/resource_modules" "${root}/modules/launcher")
foreach(pkg SceneContent SceneDocument EcsScript TransformEcs RenderEcs GameUi)
    target_include_directories(tye_desktop_scene PRIVATE "${root}/packages/${pkg}/Runtime")
endforeach()
target_include_directories(tye_desktop_scene SYSTEM PRIVATE "${TYE_ENTT_INPUT_DIR}")
target_link_libraries(tye_desktop_scene PRIVATE SDL3::SDL3)
if(MSVC)
    target_compile_options(tye_desktop_scene PRIVATE /utf-8 /bigobj)
endif()
if(WIN32)
    add_custom_command(TARGET tye_desktop_scene POST_BUILD COMMAND "${CMAKE_COMMAND}" -E
        copy_if_different "$<TARGET_FILE:SDL3::SDL3>" "$<TARGET_FILE_DIR:tye_desktop_scene>")
elseif(APPLE)
    set_target_properties(tye_desktop_scene PROPERTIES BUILD_RPATH
        "${root}/.cache/third-party/sdl3/3.4.16/sdk")
endif()
add_test(NAME desktop_scene COMMAND tye_desktop_scene "${assets}" --check)
set_tests_properties(desktop_scene PROPERTIES TIMEOUT 30 ENVIRONMENT "SDL_VIDEO_DRIVER=dummy")
