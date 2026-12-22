option(TYE_KERNEL_PACKAGE_ONLY "Configure only the kernel runtime and its package checks" OFF)
set(TYE_KERNEL_PROFILE "" CACHE FILEPATH "Kernel package configuration (schema 1)")
set(TYE_KERNEL_PROFILE_DIRECTORY "${CMAKE_BINARY_DIR}/kernel-profile")
set(_kernel_profile_args)
if(TYE_KERNEL_PROFILE)
    get_filename_component(TYE_KERNEL_PROFILE "${TYE_KERNEL_PROFILE}" ABSOLUTE)
    list(APPEND _kernel_profile_args --config "${TYE_KERNEL_PROFILE}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${TYE_KERNEL_PROFILE}")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/packaging/kernel_profile.py")
execute_process(
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/packaging/kernel_profile.py"
        ${_kernel_profile_args} --output-directory "${TYE_KERNEL_PROFILE_DIRECTORY}"
    RESULT_VARIABLE _kernel_profile_status
    ERROR_VARIABLE _kernel_profile_error)
if(NOT _kernel_profile_status EQUAL 0)
    message(FATAL_ERROR "Invalid kernel package configuration: ${_kernel_profile_error}")
endif()
include("${TYE_KERNEL_PROFILE_DIRECTORY}/KernelProfile.cmake")
if(NOT TYE_KERNEL_PACKAGE_ONLY AND NOT TYE_KERNEL_EXECUTION_DIAGNOSTICS)
    message(FATAL_ERROR "Kernel diagnostic stripping requires TYE_KERNEL_PACKAGE_ONLY=ON in v1.")
endif()
