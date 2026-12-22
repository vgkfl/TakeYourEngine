tye_owned_public_root("${CMAKE_CURRENT_SOURCE_DIR}/packages/Fbx/Runtime/FbxViews/include" TYE_FBX_VIEWS_BUILD_HEADER_ROOT)
foreach(_view CLIP MESH MATERIAL SKIN)
    set(TYE_FBX_${_view}_VIEW_BUILD_HEADER_ROOT "${TYE_FBX_VIEWS_BUILD_HEADER_ROOT}")
endforeach()
set(_fbx_view_sources
    packages/Fbx/Runtime/FbxViews/base/ClipViewCodec.cpp
    packages/Fbx/Runtime/FbxViews/base/MeshViewCodec.cpp
    packages/Fbx/Runtime/FbxViews/base/MaterialViewCodec.cpp
    packages/Fbx/Runtime/FbxViews/base/SkinViewCodec.cpp
    packages/Fbx/Runtime/FbxViews/base/FbxCatalogCodec.cpp)
add_library(tye_fbx_views SHARED packages/Fbx/Runtime/FbxViews/module.cpp ${_fbx_view_sources})
add_executable(tye_fbx_views_manifest tests/fixtures/ModuleManifestAuthorMain.cpp ${_fbx_view_sources})
foreach(_target tye_fbx_views tye_fbx_views_manifest)
    target_compile_features(${_target} PRIVATE cxx_std_20)
    target_compile_definitions(${_target} PRIVATE TYE_RUNTIME_MODULE_BUILD_ID=1ULL)
    target_link_libraries(${_target} PRIVATE TYE::ModuleSdk TYE::ResourceContracts)
    target_include_directories(${_target} PRIVATE "${TYE_FBX_VIEWS_BUILD_HEADER_ROOT}" "${TYE_RESOURCE_PACKAGE_HEADER_ROOT}")
endforeach()
target_compile_definitions(tye_fbx_views_manifest PRIVATE TYE_MANIFEST_GENERATION_POLICY=1
    TYE_MANIFEST_MODULE_SOURCE="${CMAKE_CURRENT_SOURCE_DIR}/packages/Fbx/Runtime/FbxViews/module.cpp")
set_target_properties(tye_fbx_views PROPERTIES PREFIX "" OUTPUT_NAME "tye_fbx_views"
    CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES)
if(APPLE)
    target_link_options(tye_fbx_views PRIVATE "-Wl,-exported_symbol,_TYE_LoadModuleBootstrap_v1")
endif()
add_dependencies(tye_fbx_views tye_fbx_views_manifest)
set_property(TARGET tye_fbx_views APPEND PROPERTY LINK_DEPENDS "$<TARGET_FILE:tye_fbx_views_manifest>")
add_custom_command(TARGET tye_fbx_views POST_BUILD COMMAND $<TARGET_FILE:tye_fbx_views_manifest>
    $<TARGET_FILE:tye_fbx_views> "$<TARGET_FILE:tye_fbx_views>.manifest.json" fbx resource-view VERBATIM)
tye_register_runtime_module(tye_fbx_views "${CMAKE_CURRENT_SOURCE_DIR}/packages/Fbx/Runtime/FbxViews" ordinary
    PUBLIC_INCLUDE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/packages/Fbx/Runtime/FbxViews/include"
    BUILD_PUBLIC_INCLUDE_ROOT "${TYE_FBX_VIEWS_BUILD_HEADER_ROOT}"
    ALLOWED_INCLUDE_ROOTS ${TYE_MODULE_SDK_BUILD_INCLUDE_ROOTS} "${TYE_FBX_VIEWS_BUILD_HEADER_ROOT}" "${TYE_RESOURCE_PACKAGE_HEADER_ROOT}"
    ALLOWED_EXTERNAL_CONTRACTS TYE::ModuleSdk TYE::ResourceContracts)
# Compatibility target names resolve to the same DSO and generation.
foreach(_view clip mesh material skin)
    add_library(tye_fbx_${_view}_view ALIAS tye_fbx_views)
endforeach()
add_executable(stage2_fbx_material_view_test packages/Fbx/Runtime/FbxViews/tests/MaterialViewTest.cpp
    packages/Fbx/Runtime/FbxViews/base/MaterialViewCodec.cpp packages/Fbx/Runtime/FbxViews/base/FbxCatalogCodec.cpp)
target_compile_features(stage2_fbx_material_view_test PRIVATE cxx_std_20)
target_include_directories(stage2_fbx_material_view_test PRIVATE "${TYE_FBX_VIEWS_BUILD_HEADER_ROOT}" "${TYE_RESOURCE_PACKAGE_HEADER_ROOT}")
target_link_libraries(stage2_fbx_material_view_test PRIVATE TYE::ModuleSdk TYE::ResourceContracts)
add_test(NAME stage2_fbx_material_view COMMAND stage2_fbx_material_view_test)
