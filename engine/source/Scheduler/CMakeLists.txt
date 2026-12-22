add_library(tye_scheduler_integration_contract INTERFACE)
target_include_directories(tye_scheduler_integration_contract INTERFACE
    "${TYE_Scheduler_CORE_HEADER_ROOT}")
target_link_libraries(tye_scheduler_integration_contract INTERFACE
    tye_common_internal_contract
    tye_execution_internal_contract
    TYE::ModuleSdk)

add_library(tye_scheduler_internal_contract INTERFACE)
target_link_libraries(tye_scheduler_internal_contract INTERFACE
    tye_scheduler_integration_contract
    tye_execution_internal_contract
    tye_executor_internal_contract
    TYE::ModuleSdk)

add_library(tye_scheduler_objects OBJECT
    core/Plan/RuntimePlanPartitioner.cpp
    core/Plan/PublicationClosure.cpp
    control/SchedulerSupport.cpp
    control/SchedulerPublicationRetirement.cpp
    control/Scheduler.cpp
    control/SchedulerPlanBuild.cpp
    control/SchedulerAsyncQuiesce.cpp
    control/SchedulerPublicationQueue.cpp
    control/SchedulerPublicationBatch.cpp
    control/SchedulerPublicationCommit.cpp
    control/SchedulerRun.cpp
    control/SchedulerSnapshot.cpp
    control/SchedulerDiagnostics.cpp)
target_compile_features(tye_scheduler_objects PRIVATE cxx_std_20)
target_link_libraries(tye_scheduler_objects PRIVATE
    tye_scheduler_internal_contract)
