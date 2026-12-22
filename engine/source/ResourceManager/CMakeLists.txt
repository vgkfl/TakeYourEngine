add_library(tye_resource_internal_contract INTERFACE)
target_include_directories(tye_resource_internal_contract INTERFACE
    "${TYE_ResourceManager_CORE_HEADER_ROOT}")
target_link_libraries(tye_resource_internal_contract INTERFACE
    tye_common_internal_contract
    TYE::ResourceContracts)

add_library(tye_resource_manager_objects OBJECT
    control/ResourceManager.cpp
    control/ResourceMemoryAccounting.cpp
    control/ResourcePipelineSupport.cpp
    control/ResourcePipelineLifetime.cpp
    control/ResourcePipelineConfiguration.cpp
    control/ResourcePipeline.cpp
    control/ResourcePipelineImport.cpp
    control/ResourcePipelineCandidates.cpp
    control/ResourcePipelineUpdates.cpp
    control/ResourcePipelinePublication.cpp
    control/ResourcePipelineMaintenance.cpp
    control/ResourceCodecReload.cpp
    control/ResourceScopedLoads.cpp
    service/DynamicLibrary.cpp
    service/ResourceImportPreparation.cpp
    service/ResourcePackage.cpp)
target_include_directories(tye_resource_manager_objects PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_features(tye_resource_manager_objects PRIVATE cxx_std_20)
target_link_libraries(tye_resource_manager_objects PRIVATE
    tye_resource_internal_contract)
