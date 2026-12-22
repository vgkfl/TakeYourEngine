get_filename_component(_tye_fbx_package_runtime "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)

add_library(tye_fbx_resource SHARED
    FbxResourceImporter.cpp
    core/FbxDataCatalog.cpp
    vendor/ufbx/ufbx.c)
target_compile_features(tye_fbx_resource PRIVATE cxx_std_20)
target_include_directories(tye_fbx_resource PRIVATE
    "${_tye_fbx_package_runtime}")
target_link_libraries(tye_fbx_resource PRIVATE TYE::ResourceContracts)
if(MSVC)
    target_compile_options(tye_fbx_resource PRIVATE "$<$<CONFIG:Debug>:/O2>")
else()
    target_compile_options(tye_fbx_resource PRIVATE "$<$<CONFIG:Debug>:-O2>")
endif()
option(TYE_FBX_IMPORT_PROFILE "Log FBX import stage timings" OFF)
if(TYE_FBX_IMPORT_PROFILE)
    target_compile_definitions(tye_fbx_resource PRIVATE TYE_FBX_IMPORT_PROFILE)
endif()
set_target_properties(tye_fbx_resource PROPERTIES
    PREFIX ""
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN YES
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/resource_modules"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/resource_modules")
foreach(config Debug Release RelWithDebInfo MinSizeRel)
    string(TOUPPER "${config}" config_upper)
    set_target_properties(tye_fbx_resource PROPERTIES
        LIBRARY_OUTPUT_DIRECTORY_${config_upper}
            "${CMAKE_BINARY_DIR}/bin/resource_modules"
        RUNTIME_OUTPUT_DIRECTORY_${config_upper}
            "${CMAKE_BINARY_DIR}/bin/resource_modules")
endforeach()
if(APPLE)
    target_link_options(tye_fbx_resource PRIVATE
        "-Wl,-exported_symbol,_TYE_GetResourceImporterV1"
        "-Wl,-exported_symbol,_TYE_GetResourceCatalogV1")
endif()

add_executable(tye_static_fbx_test tests/StaticFbxTest.cpp)
target_compile_features(tye_static_fbx_test PRIVATE cxx_std_20)
target_include_directories(tye_static_fbx_test PRIVATE "${_tye_fbx_package_runtime}")
target_link_libraries(tye_static_fbx_test PRIVATE tye_fbx_resource TYE::ResourceContracts)
add_test(NAME stage2_static_fbx_importer COMMAND tye_static_fbx_test)
set_tests_properties(stage2_static_fbx_importer PROPERTIES TIMEOUT 15)
add_executable(tye_fbx_catalog_boundary_test tests/FbxCatalogBoundaryTest.cpp)
target_compile_features(tye_fbx_catalog_boundary_test PRIVATE cxx_std_20)
target_include_directories(tye_fbx_catalog_boundary_test PRIVATE
    "${_tye_fbx_package_runtime}")
target_link_libraries(tye_fbx_catalog_boundary_test PRIVATE TYE::ResourceContracts)
add_test(NAME stage2_fbx_catalog_boundaries COMMAND tye_fbx_catalog_boundary_test)
set_tests_properties(stage2_fbx_catalog_boundaries PROPERTIES TIMEOUT 15)
