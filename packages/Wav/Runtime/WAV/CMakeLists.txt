add_library(tye_wav_resource SHARED WavResourceImporter.cpp PcmDataCatalog.cpp)
target_compile_features(tye_wav_resource PRIVATE cxx_std_20)
target_include_directories(tye_wav_resource PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/..")
target_link_libraries(tye_wav_resource PRIVATE TYE::ResourceContracts)
set_target_properties(tye_wav_resource PROPERTIES PREFIX "" CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN YES LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/resource_modules")
if(APPLE)
    target_link_options(tye_wav_resource PRIVATE "-Wl,-exported_symbol,_TYE_GetResourceImporterV1"
        "-Wl,-exported_symbol,_TYE_GetResourceCatalogV1")
endif()
