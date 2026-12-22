# Kernel-only runtime installation. No Runtime Module implementations or
# project data are selected, built or installed by this component.
if(APPLE)
    set(_kernel_loader_origin "@loader_path")
elseif(UNIX)
    set(_kernel_loader_origin "$ORIGIN")
else()
    message(FATAL_ERROR "Kernel packaging v1 currently supports macOS and Linux layouts only.")
endif()
set_target_properties(tye_host PROPERTIES
    INSTALL_RPATH "${_kernel_loader_origin}/../lib" INSTALL_RPATH_USE_LINK_PATH FALSE)
set_target_properties(tye_default_start_method PROPERTIES
    INSTALL_RPATH "${_kernel_loader_origin}/../../lib" INSTALL_RPATH_USE_LINK_PATH FALSE)
install(TARGETS tye_host RUNTIME DESTINATION bin COMPONENT KernelRuntime)
install(TARGETS tye_default_start_method
    LIBRARY DESTINATION bin/start_methods COMPONENT KernelRuntime)
install(FILES "$<TARGET_FILE:TBB::tbb>" "$<TARGET_SONAME_FILE:TBB::tbb>"
    DESTINATION lib COMPONENT KernelRuntime)
if(NOT EXISTS "${TYE_ONETBB_SOURCE_DIR}/LICENSE.txt")
    message(FATAL_ERROR "Kernel packaging needs the audited oneTBB LICENSE.txt under TYE_ONETBB_SOURCE_DIR.")
endif()
install(FILES "${TYE_ONETBB_SOURCE_DIR}/LICENSE.txt"
    DESTINATION licenses RENAME oneTBB-LICENSE.txt COMPONENT KernelRuntime)
install(FILES "${TYE_KERNEL_PROFILE_DIRECTORY}/kernel-profile.json"
    "${TYE_KERNEL_PROFILE_DIRECTORY}/kernel-features.json"
    DESTINATION . COMPONENT KernelRuntime)

add_executable(kernel_package_runtime_tests tests/kernel/KernelPackageRuntimeTests.cpp)
target_link_libraries(kernel_package_runtime_tests PRIVATE
    tye_runtime_control tye_runtime_internal_contract tye_executor_internal_contract)
add_test(NAME kernel_package_runtime COMMAND kernel_package_runtime_tests)
set_tests_properties(kernel_package_runtime PROPERTIES TIMEOUT 30)
add_test(NAME kernel_package_cold_start COMMAND tye_host --silent --epochs 3)
set_tests_properties(kernel_package_cold_start PROPERTIES TIMEOUT 30)
add_test(NAME kernel_package_build_contract
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/kernel/CheckKernelPackage.py"
        "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_BINARY_DIR}" "$<TARGET_FILE:tye_host>"
        "$<TARGET_FILE:tye_default_start_method>" "${CMAKE_NM}")
set_tests_properties(kernel_package_build_contract PROPERTIES TIMEOUT 45)
add_test(NAME kernel_package_subsystem_boundaries
    COMMAND "${CMAKE_COMMAND}"
        -DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}
        -DCOMPILE_COMMANDS=${CMAKE_BINARY_DIR}/compile_commands.json
        -DMODULE_SDK_BUILD_ROOT=${TYE_MODULE_SDK_BUILD_HEADER_ROOT}
        -DPROJECT_CONTRACT_BUILD_ROOT=${TYE_PROJECT_MANAGER_BUILD_HEADER_ROOT}
        -DTBB_SOURCE_ROOT=${TYE_ONETBB_SOURCE_DIR}
        -DTARGET_REGISTRY=${TYE_KERNEL_TARGET_REGISTRY}
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/kernel/CheckKernelSubsystemBoundaries.cmake")
set_tests_properties(kernel_package_subsystem_boundaries PROPERTIES TIMEOUT 30)
add_test(NAME kernel_package_boundary_rejection
    COMMAND "${CMAKE_COMMAND}"
        -DCMAKE_COMMAND_PATH=${CMAKE_COMMAND}
        -DCHECKER=${CMAKE_CURRENT_SOURCE_DIR}/tests/kernel/CheckKernelSubsystemBoundaries.cmake
        -DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}
        -DTEST_ROOT=${CMAKE_BINARY_DIR}/Testing/Tmp/kernel-boundary-rejection
        -DMODULE_SDK_BUILD_ROOT=${TYE_MODULE_SDK_BUILD_HEADER_ROOT}
        -DTARGET_REGISTRY=${TYE_KERNEL_TARGET_REGISTRY}
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/kernel/CheckKernelSubsystemBoundaryRejection.cmake")
set_tests_properties(kernel_package_boundary_rejection PROPERTIES TIMEOUT 30)
add_custom_target(kernel_package_checks
    DEPENDS tye_host kernel_package_runtime_tests)
