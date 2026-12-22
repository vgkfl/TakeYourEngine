add_library(tye_execution_internal_contract INTERFACE)
target_include_directories(tye_execution_internal_contract INTERFACE
    "${TYE_EXECUTION_CORE_HEADER_ROOT}")
target_link_libraries(tye_execution_internal_contract INTERFACE
    tye_common_internal_contract
    tye_module_generation_contract
    TYE::ModuleSdk)

add_library(tye_executor_internal_contract INTERFACE)
target_include_directories(tye_executor_internal_contract INTERFACE
    "${TYE_Executor_CORE_HEADER_ROOT}")
target_link_libraries(tye_executor_internal_contract INTERFACE
    tye_execution_internal_contract
    TYE::ModuleSdk)

add_library(tye_executor_objects OBJECT
    LocationDirectory.cpp
    LocationHostAdapter.cpp
    LocationRoot.cpp
    AsyncAdmissionLedger.cpp
    AsyncCAbiValidation.cpp
    AsyncCommandContext.cpp
    AsyncExecutionRuntime.cpp
    Executor.cpp)
if(TYE_KERNEL_EXECUTION_DIAGNOSTICS)
    target_sources(tye_executor_objects PRIVATE ExecutionDiagnostics.cpp ExecutionTrace.cpp)
else()
    set_property(GLOBAL APPEND PROPERTY TYE_KERNEL_EXCLUDED_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/ExecutionDiagnostics.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/ExecutionTrace.cpp")
endif()
target_compile_features(tye_executor_objects PRIVATE cxx_std_20)
target_link_libraries(tye_executor_objects PRIVATE
    tye_executor_internal_contract)

add_library(tye_executor_onetbb OBJECT
    OneTbbExecutionBackend.cpp
    AsyncTaskGroupRuntime.cpp)
target_compile_features(tye_executor_onetbb PRIVATE cxx_std_20)
target_link_libraries(tye_executor_onetbb PRIVATE
    tye_executor_internal_contract
    TBB::tbb)
