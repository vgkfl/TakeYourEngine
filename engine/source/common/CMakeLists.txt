add_library(tye_common_internal_contract INTERFACE)
target_compile_definitions(tye_common_internal_contract INTERFACE
    TYE_KERNEL_EXECUTION_DIAGNOSTICS=${TYE_KERNEL_EXECUTION_DIAGNOSTICS}
    TYE_KERNEL_PROFILE_SHA256="${TYE_KERNEL_PROFILE_SHA256}"
    TYE_KERNEL_PACKAGE_BUILD=$<BOOL:${TYE_KERNEL_PACKAGE_ONLY}>)
target_include_directories(tye_common_internal_contract INTERFACE
    "${TYE_common_CORE_HEADER_ROOT}")
target_link_libraries(tye_common_internal_contract INTERFACE
    TYE::ModuleSdk)

add_library(tye_common_objects OBJECT
    DiagnosticBridge.cpp)
target_compile_features(tye_common_objects PRIVATE cxx_std_20)
target_link_libraries(tye_common_objects PRIVATE
    tye_common_internal_contract)

add_library(tye_budget_support STATIC BudgetLedger.cpp)
set_target_properties(tye_budget_support PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_compile_features(tye_budget_support PUBLIC cxx_std_20)
target_link_libraries(tye_budget_support PUBLIC tye_common_internal_contract)

add_library(tye_native_library STATIC NativeLibrary.cpp)
set_target_properties(tye_native_library PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_compile_features(tye_native_library PUBLIC cxx_std_20)
target_link_libraries(tye_native_library PUBLIC tye_common_internal_contract PRIVATE ${CMAKE_DL_LIBS})
