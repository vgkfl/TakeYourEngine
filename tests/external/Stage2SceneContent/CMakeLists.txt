cmake_minimum_required(VERSION 3.22)
project(Stage2SceneContent LANGUAGES CXX)
enable_testing()
get_filename_component(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
if(NOT IS_ABSOLUTE "${ENTT_INPUT_DIR}" OR NOT EXISTS "${ENTT_INPUT_DIR}/entt.hpp")
    message(FATAL_ERROR "Set ENTT_INPUT_DIR to the reviewed local EnTT source")
endif()
add_executable(stage2_scene_content_test Test.cpp
    "${ROOT}/modules/core/Ecs/control/EcsWorld.cpp"
    "${ROOT}/modules/ordinary/Transform/base/TransformWorld.cpp"
    "${ROOT}/packages/EcsScript/Runtime/EcsScript/base/EcsScriptWorld.cpp"
    "${ROOT}/packages/EcsScript/Runtime/EcsScript/base/EcsScriptAuthoring.cpp")
target_compile_features(stage2_scene_content_test PRIVATE cxx_std_20)
target_include_directories(stage2_scene_content_test PRIVATE
    "${ROOT}/modules/core" "${ROOT}/modules/ordinary" "${ROOT}/engine/sdk" "${ROOT}/engine/source"
    "${ROOT}/packages/SceneContent/Runtime" "${ROOT}/packages/SceneDocument/Runtime"
    "${ROOT}/packages/EcsScript/Runtime" "${ROOT}/packages/TransformEcs/Runtime")
target_include_directories(stage2_scene_content_test SYSTEM PRIVATE "${ENTT_INPUT_DIR}")
target_compile_options(stage2_scene_content_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
add_test(NAME stage2_scene_content COMMAND stage2_scene_content_test)
set_tests_properties(stage2_scene_content PROPERTIES TIMEOUT 30)

# Opt in to the real PM file/World transaction fixture when a matching SDK
# prefix is available. The same target can be linked to the CLI sanitizer SDK.
if(TYE_TEST_PROJECT_AUTHORING_SDK_PREFIX)
    find_package(TyeModuleSdk CONFIG REQUIRED
        PATHS "${TYE_TEST_PROJECT_AUTHORING_SDK_PREFIX}/lib/cmake/TyeModuleSdk" NO_DEFAULT_PATH)
    add_executable(project_content_lifecycle_test "${ROOT}/tests/modules/ProjectContentLifecycleTests.cpp"
        "${ROOT}/modules/core/Ecs/control/EcsWorld.cpp")
    target_compile_features(project_content_lifecycle_test PRIVATE cxx_std_20)
    target_compile_definitions(project_content_lifecycle_test PRIVATE TYE_RUNTIME_MODULE_BUILD_ID=1ULL)
    target_include_directories(project_content_lifecycle_test PRIVATE
        "${ROOT}/modules/core" "${ROOT}/modules/ordinary" "${ROOT}/engine/sdk" "${ROOT}/engine/source"
        "${ROOT}/packages/SceneContent/Runtime" "${ROOT}/packages/SceneDocument/Runtime"
        "${ROOT}/packages/EcsScript/Runtime" "${ROOT}/packages/TransformEcs/Runtime")
    target_include_directories(project_content_lifecycle_test SYSTEM PRIVATE "${ENTT_INPUT_DIR}")
    target_link_libraries(project_content_lifecycle_test PRIVATE TYE::ModuleSdk)
    add_test(NAME project_content_lifecycle COMMAND project_content_lifecycle_test)
    set_tests_properties(project_content_lifecycle PROPERTIES TIMEOUT 30)
    if(TYE_TEST_MODEL_PROJECT_ROOT AND TYE_TEST_MODEL_PROJECT_BUILD)
        if(NOT IS_ABSOLUTE "${TYE_TEST_MODEL_PROJECT_ROOT}" OR NOT IS_ABSOLUTE "${TYE_TEST_MODEL_PROJECT_BUILD}" OR
           NOT EXISTS "${TYE_TEST_MODEL_PROJECT_ROOT}/tests/ModelMaterialSourceTests.cpp" OR NOT EXISTS "${TYE_TEST_MODEL_PROJECT_BUILD}/generated/ProjectComponents.generated.hpp")
            message(FATAL_ERROR "Model authoring tests require an actual independently configured project and generated component contract")
        endif()
        add_executable(project_model_material_source_test "${TYE_TEST_MODEL_PROJECT_ROOT}/tests/ModelMaterialSourceTests.cpp" "${TYE_TEST_MODEL_PROJECT_ROOT}/Source/PlayableSceneAssets.cpp")
        target_compile_features(project_model_material_source_test PRIVATE cxx_std_20)
        target_include_directories(project_model_material_source_test PRIVATE "${ROOT}/modules/core" "${ROOT}/modules/ordinary"
            "${ROOT}/packages/SceneContent/Runtime" "${ROOT}/packages/SceneDocument/Runtime"
            "${ROOT}/packages/RenderEcs/Runtime" "${ROOT}/packages/TransformEcs/Runtime"
            "${ROOT}/packages/EcsScript/Runtime" "${TYE_TEST_MODEL_PROJECT_ROOT}/Source" "${TYE_TEST_MODEL_PROJECT_BUILD}/generated")
        foreach(_package Fbx Image GameUi RenderEcs TransformEcs SceneDocument SceneContent EcsScript)
            target_include_directories(project_model_material_source_test PRIVATE "${TYE_TEST_MODEL_PROJECT_BUILD}/package-headers/${_package}")
        endforeach()
        target_link_libraries(project_model_material_source_test PRIVATE TYE::ModuleSdk)
        add_test(NAME project_model_material_source COMMAND project_model_material_source_test)
        set_tests_properties(project_model_material_source PROPERTIES TIMEOUT 20)
    endif()
endif()
