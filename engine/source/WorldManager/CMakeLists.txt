add_library(tye_world_internal_contract INTERFACE)
target_include_directories(tye_world_internal_contract INTERFACE
    "${TYE_WorldManager_CORE_HEADER_ROOT}")
target_link_libraries(tye_world_internal_contract INTERFACE
    tye_common_internal_contract
    tye_execution_internal_contract
    tye_module_generation_contract
    tye_scheduler_integration_contract
    TYE::ModuleSdk)

add_library(tye_world_manager_objects OBJECT
    control/AccessCAbiBridge.cpp
    control/AccessRegistry.cpp
    control/WorldSupport.cpp
    control/WorldObjectLifecycle.cpp
    control/WorldLauncherLifecycle.cpp
    control/WorldQuiesceProtocol.cpp
    control/WorldCandidatePreparation.cpp
    control/WorldControlAccess.cpp
    control/WorldLocationPreparation.cpp
    control/WorldManager.cpp
    control/WorldModuleRemoval.cpp
    control/WorldPublicationMetadata.cpp
    control/WorldModuleBindings.cpp
    control/WorldPlanSnapshot.cpp
    control/WorldQuiescePreparation.cpp
    control/WorldQuiesceCompletion.cpp
    control/WorldStateCapture.cpp
    control/WorldReplacementStaging.cpp
    control/WorldCandidateTopology.cpp
    control/WorldCandidateCommit.cpp
    control/WorldDiagnostics.cpp
    control/WorldContextAttachment.cpp
    control/WorldReplacementInputs.cpp
    control/WorldReplacementLaunchers.cpp
    control/WorldReplacementControls.cpp
    control/WorldReplacementSystems.cpp
    control/WorldCAbiCommand.cpp
    control/WorldHostPort.cpp
    control/WorldLocationObject.cpp
    control/WorldObjectHost.cpp
    control/WorldSourcePlan.cpp)
target_compile_features(tye_world_manager_objects PRIVATE cxx_std_20)
target_link_libraries(tye_world_manager_objects PRIVATE
    tye_world_internal_contract
    tye_resource_internal_contract)
