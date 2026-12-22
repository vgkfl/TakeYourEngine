# Offline build-tree SDK. No kernel or module implementation source is exposed
# to ordinary consumers. The ECS adapter is a compilation-only owner boundary.
if(TYE_BUILD_STAGE2_ECS AND TARGET tye_editor)
    set(TYE_PROJECT_SDK_ROOT "${CMAKE_BINARY_DIR}/project-sdk")
    set(TYE_PROJECT_SDK_INCLUDE_ROOTS ${TYE_MODULE_SDK_BUILD_INCLUDE_ROOTS}
        ${TYE_PROJECT_MANAGER_BUILD_INCLUDE_ROOTS}
        "${TYE_EDITOR_BUILD_HEADER_ROOT}" "${TYE_INPUT_BUILD_HEADER_ROOT}"
        "${TYE_ANIMATION_BUILD_HEADER_ROOT}" "${TYE_STAGE2_ECS_BUILD_HEADER_ROOT}"
        "${TYE_TRANSFORM_BUILD_HEADER_ROOT}" "${TYE_RENDER_BUILD_HEADER_ROOT}"
        "${TYE_WINDOW_SDL3_BUILD_HEADER_ROOT}")
    foreach(_world_service IN ITEMS Physics Audio Ui)
        tye_owned_public_root("${CMAKE_CURRENT_SOURCE_DIR}/modules/ordinary/${_world_service}/include" _world_service_root)
        list(APPEND TYE_PROJECT_SDK_INCLUDE_ROOTS "${_world_service_root}")
    endforeach()
    list(REMOVE_DUPLICATES TYE_PROJECT_SDK_INCLUDE_ROOTS)
    foreach(relative IN ITEMS module.cpp control/EcsControl.hpp control/EcsWorld.hpp
            base/EcsComponentCatalog.hpp)
        configure_file("${CMAKE_CURRENT_SOURCE_DIR}/modules/core/Ecs/${relative}"
            "${TYE_PROJECT_SDK_ROOT}/adapter/Ecs/${relative}" COPYONLY)
    endforeach()
    foreach(tool IN ITEMS generate_component_data.py generate_resource_data.py data_field_model.py
            generate_script_data.py create_ecs_script.py tagged_declarations.py compiler_metadata.py)
        configure_file("${CMAKE_CURRENT_SOURCE_DIR}/tools/codegen/${tool}"
            "${TYE_PROJECT_SDK_ROOT}/tools/${tool}" COPYONLY)
    endforeach()
    foreach(tool IN ITEMS project_discovery.py stage_local_transaction.py)
        configure_file("${CMAKE_CURRENT_SOURCE_DIR}/tools/project/${tool}"
            "${TYE_PROJECT_SDK_ROOT}/tools/${tool}" COPYONLY)
    endforeach()
    configure_file("${CMAKE_CURRENT_SOURCE_DIR}/cmake/packages/TyeProjectDiscovery.cmake"
        "${TYE_PROJECT_SDK_ROOT}/cmake/TyeProjectDiscovery.cmake" COPYONLY)
    configure_file("${CMAKE_CURRENT_SOURCE_DIR}/cmake/packages/TyePackageHeaders.cmake"
        "${TYE_PROJECT_SDK_ROOT}/cmake/TyePackageHeaders.cmake" COPYONLY)
    configure_file("${CMAKE_CURRENT_SOURCE_DIR}/tools/codegen/templates/EmptyEcsScript.hpp.in"
        "${TYE_PROJECT_SDK_ROOT}/tools/templates/EmptyEcsScript.hpp.in" COPYONLY)
    configure_file("${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/ModuleManifestAuthorMain.cpp"
        "${TYE_PROJECT_SDK_ROOT}/tools/ModuleManifestAuthorMain.cpp" COPYONLY)
    configure_file("${CMAKE_CURRENT_SOURCE_DIR}/cmake/install/TyeProjectSdkConfig.cmake.in"
        "${TYE_PROJECT_SDK_ROOT}/TyeProjectSdkConfig.cmake" @ONLY)
    add_custom_target(tye_project_sdk DEPENDS tye_ecs_runtime tye_module_sdk tye_project_sources tye_project_packages)
endif()
