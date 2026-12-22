add_library(tye_module_generation_contract INTERFACE)
target_include_directories(tye_module_generation_contract INTERFACE
    "${TYE_ModuleManager_CORE_HEADER_ROOT}")
target_link_libraries(tye_module_generation_contract INTERFACE
    TYE::ModuleSdk)

add_library(tye_module_internal_contract INTERFACE)
target_link_libraries(tye_module_internal_contract INTERFACE
    tye_common_internal_contract
    tye_module_generation_contract
    tye_resource_internal_contract
    TYE::ModuleSdk)

add_library(tye_module_manager_objects OBJECT
    control/ModuleManager.cpp
    control/ModuleLifecycle.cpp
    service/ModuleLoadHostBridge.cpp
    service/ModuleShadowCache.cpp
    service/ModuleManifestLoader.cpp
    service/RuntimeModuleDescriptorReader.cpp
    service/SharedLibrary.cpp)
target_include_directories(tye_module_manager_objects PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_features(tye_module_manager_objects PRIVATE cxx_std_20)
target_link_libraries(tye_module_manager_objects PRIVATE
    tye_module_internal_contract)
