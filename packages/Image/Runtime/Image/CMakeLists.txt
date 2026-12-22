if(NOT APPLE)
    message(FATAL_ERROR "ImageIO resource importer is currently macOS-only")
endif()
get_filename_component(_tye_image_package_runtime "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
add_library(tye_image_resource SHARED
    ImageResourceImporter.mm
    core/ImageDataCatalog.cpp)
target_compile_features(tye_image_resource PRIVATE cxx_std_20)
target_include_directories(tye_image_resource PRIVATE
    "${_tye_image_package_runtime}")
target_link_libraries(tye_image_resource PRIVATE
    TYE::ResourceContracts
    "-framework ImageIO" "-framework CoreGraphics" "-framework CoreFoundation")
set_target_properties(tye_image_resource PROPERTIES
    PREFIX ""
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN YES
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/resource_modules"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/resource_modules")
target_link_options(tye_image_resource PRIVATE
    "-Wl,-exported_symbol,_TYE_GetResourceImporterV1"
    "-Wl,-exported_symbol,_TYE_GetResourceCatalogV1")
