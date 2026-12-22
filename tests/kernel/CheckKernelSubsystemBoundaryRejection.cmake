if(NOT DEFINED CMAKE_COMMAND_PATH OR NOT DEFINED CHECKER OR
   NOT DEFINED SOURCE_ROOT OR NOT DEFINED TEST_ROOT OR
   NOT DEFINED MODULE_SDK_BUILD_ROOT OR NOT DEFINED TARGET_REGISTRY)
    message(FATAL_ERROR "Kernel boundary rejection inputs are required")
endif()

file(REMOVE_RECURSE "${TEST_ROOT}")
file(MAKE_DIRECTORY
    "${TEST_ROOT}/engine/source/ModuleManager/control"
    "${TEST_ROOT}/engine/source/ResourceManager/control"
    "${TEST_ROOT}/sdk")
file(WRITE "${TEST_ROOT}/engine/source/ModuleManager/control/Leak.cpp"
    "#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>\n")
file(WRITE "${TEST_ROOT}/engine/source/ResourceManager/control/Owned.cpp" "int x;\n")
file(WRITE "${TEST_ROOT}/compile_commands.json" "[\n"
    "{\"directory\":\"${TEST_ROOT}\",\"file\":\"${TEST_ROOT}/engine/source/ModuleManager/control/Leak.cpp\",\"command\":\"c++ -I${TEST_ROOT}/engine/source -o CMakeFiles/tye_module_manager_objects.dir/control/Leak.cpp.o -c ${TEST_ROOT}/engine/source/ModuleManager/control/Leak.cpp\"},\n"
    "{\"directory\":\"${TEST_ROOT}\",\"file\":\"${TEST_ROOT}/engine/source/ResourceManager/control/Owned.cpp\",\"command\":\"c++ -I${TEST_ROOT}/engine/source/ResourceManager -o CMakeFiles/tye_resource_manager_objects.dir/control/Owned.cpp.o -c ${TEST_ROOT}/engine/source/ResourceManager/control/Owned.cpp\"}\n"
    "]\n")

execute_process(
    COMMAND "${CMAKE_COMMAND_PATH}"
        -DSOURCE_ROOT=${TEST_ROOT}
        -DCOMPILE_COMMANDS=${TEST_ROOT}/compile_commands.json
        -DMODULE_SDK_BUILD_ROOT=${MODULE_SDK_BUILD_ROOT}
        -DTARGET_REGISTRY=${TARGET_REGISTRY}
        -P "${CHECKER}"
    RESULT_VARIABLE _result
    OUTPUT_VARIABLE _output
    ERROR_VARIABLE _error)
if(_result EQUAL 0)
    message(FATAL_ERROR
        "Kernel boundary checker accepted a repository-wide include root and cross-manager dependency")
endif()

set(_cycle_root "${TEST_ROOT}-cycle")
file(REMOVE_RECURSE "${_cycle_root}")
file(MAKE_DIRECTORY "${_cycle_root}/engine/source/common")
file(WRITE "${_cycle_root}/engine/source/common/Owned.cpp" "int x;\n")
file(WRITE "${_cycle_root}/compile_commands.json" "[\n"
    "{\"directory\":\"${_cycle_root}\",\"file\":\"${_cycle_root}/engine/source/common/Owned.cpp\",\"command\":\"c++ -o CMakeFiles/tye_common_objects.dir/Owned.cpp.o -c ${_cycle_root}/engine/source/common/Owned.cpp\"}\n"
    "]\n")
file(WRITE "${_cycle_root}/targets.cmake"
    "set(TYE_KERNEL_BOUNDARY_TARGETS \"tye_resource_internal_contract;tye_common_internal_contract\")\n"
    "set(TYE_KERNEL_TARGET_tye_resource_internal_contract_DEPENDENCIES \"tye_common_internal_contract\")\n"
    "set(TYE_KERNEL_TARGET_tye_common_internal_contract_DEPENDENCIES \"\")\n")
execute_process(
    COMMAND "${CMAKE_COMMAND_PATH}"
        -DSOURCE_ROOT=${_cycle_root}
        -DCOMPILE_COMMANDS=${_cycle_root}/compile_commands.json
        -DMODULE_SDK_BUILD_ROOT=${MODULE_SDK_BUILD_ROOT}
        -DTARGET_REGISTRY=${_cycle_root}/targets.cmake
        -P "${CHECKER}"
    RESULT_VARIABLE _cycle_result
    OUTPUT_VARIABLE _cycle_output
    ERROR_VARIABLE _cycle_error)
if(_cycle_result EQUAL 0)
    message(FATAL_ERROR
        "Kernel boundary checker accepted a reversed target dependency")
endif()

# Co-located execution headers must not grant WorldManager executor access;
# a contract header may not smuggle that access transitively either.
foreach(_case IN ITEMS world-logical world-relative world-space contract contract-tab implementation)
    set(_root "${TEST_ROOT}/execution-${_case}")
    file(MAKE_DIRECTORY "${_root}/engine/source/Executor/include/coreOnly/tye/executor"
        "${_root}/engine/source/Executor/include/coreOnly/tye/execution"
        "${_root}/engine/source/WorldManager/include/coreOnly/tye/world")
    file(WRITE "${_root}/engine/source/Executor/include/coreOnly/tye/executor/Private.hpp" "// private\n")
    set(_consumer "${_root}/engine/source/WorldManager/include/coreOnly/tye/world/Consumer.hpp")
    set(_name "Executor/include/coreOnly/tye/executor/Private.hpp")
    set(_expected "executor-private header")
    if(_case STREQUAL "world-relative")
        set(_name "../../../../../Executor/include/coreOnly/tye/executor/Private.hpp")
    elseif(_case MATCHES "^contract")
        set(_consumer "${_root}/engine/source/Executor/include/coreOnly/tye/execution/Shared.hpp")
    endif()
    set(_directive "#include")
    if(_case STREQUAL "world-space")
        set(_directive "# include")
    elseif(_case STREQUAL "contract-tab")
        set(_directive "#\tinclude")
    endif()
    file(WRITE "${_consumer}" "${_directive} \"${_name}\"\n")
    if(_case STREQUAL "implementation")
        file(WRITE "${_root}/engine/source/Executor/include/coreOnly/tye/execution/Unregistered.cpp" "int ordinary_fixture;\n")
        set(_expected "must not own implementation")
    endif()
    file(WRITE "${_root}/compile_commands.json" "[]\n")
    file(WRITE "${_root}/targets.cmake" "set(TYE_KERNEL_BOUNDARY_TARGETS)\n")
    execute_process(COMMAND "${CMAKE_COMMAND_PATH}"
        -DSOURCE_ROOT=${_root} -DCOMPILE_COMMANDS=${_root}/compile_commands.json
        -DMODULE_SDK_BUILD_ROOT=${MODULE_SDK_BUILD_ROOT}
        -DTARGET_REGISTRY=${_root}/targets.cmake -P "${CHECKER}"
        RESULT_VARIABLE _result ERROR_VARIABLE _error OUTPUT_VARIABLE _output)
    if(_result EQUAL 0 OR NOT _error MATCHES "${_expected}")
        message(FATAL_ERROR "Execution contract case ${_case} did not reject private access: ${_error}")
    endif()
endforeach()

# One compilation owner is shared by the normal DSO and unload-observer
# fixture; reusing its object does not grant another target/root access.
foreach(_case IN ITEMS valid valid-content fixture-owner direct-shared-owner other-source whole-source whole-editor whole-content)
    set(_root "${TEST_ROOT}/default-start-${_case}")
    file(MAKE_DIRECTORY "${_root}/engine/source/Bootstrapper/base"
        "${_root}/default-start-editor-contract/include" "${_root}/default-start-content-contract/include"
        "${_root}/owned-headers/public-Editor" "${_root}/packages/SceneContent/Runtime")
    set(_source "DefaultStartMethod.cpp")
    set(_target "tye_default_start_method_objects")
    set(_include "-I${_root}/default-start-editor-contract/include")
    set(_expected_error "wrong implementation target")
    if(_case STREQUAL "valid-content")
        set(_include "-I${_root}/default-start-content-contract/include")
    elseif(_case STREQUAL "fixture-owner")
        set(_target "default_start_options_allocation_fixture")
    elseif(_case STREQUAL "direct-shared-owner")
        set(_target "tye_default_start_method")
    elseif(_case STREQUAL "other-source")
        set(_source "Other.cpp")
    elseif(_case STREQUAL "whole-source")
        set(_include "-I${_root}/engine/source")
        set(_expected_error "include root")
    elseif(_case STREQUAL "whole-editor")
        set(_include "-I${_root}/owned-headers/public-Editor")
        set(_expected_error "include root")
    elseif(_case STREQUAL "whole-content")
        set(_include "-I${_root}/packages/SceneContent/Runtime")
        set(_expected_error "include root")
    endif()
    file(WRITE "${_root}/engine/source/Bootstrapper/base/${_source}" "int ordinary_fixture;\n")
    file(WRITE "${_root}/compile_commands.json"
        "[{\"directory\":\"${_root}\",\"file\":\"${_root}/engine/source/Bootstrapper/base/${_source}\",\"command\":\"c++ ${_include} -o CMakeFiles/${_target}.dir/${_source}.o -c ${_root}/engine/source/Bootstrapper/base/${_source}\"}]\n")
    file(WRITE "${_root}/targets.cmake" "set(TYE_KERNEL_BOUNDARY_TARGETS)\n")
    execute_process(COMMAND "${CMAKE_COMMAND_PATH}"
        -DSOURCE_ROOT=${_root} -DCOMPILE_COMMANDS=${_root}/compile_commands.json
        -DMODULE_SDK_BUILD_ROOT=${MODULE_SDK_BUILD_ROOT}
        -DTARGET_REGISTRY=${_root}/targets.cmake -P "${CHECKER}"
        RESULT_VARIABLE _result OUTPUT_VARIABLE _output ERROR_VARIABLE _error)
    if(_case STREQUAL "valid" OR _case STREQUAL "valid-content")
        if(NOT _result EQUAL 0)
            message(FATAL_ERROR "The default provider's exact object owner was rejected: ${_error}")
        endif()
    elseif(_result EQUAL 0 OR NOT _error MATCHES "${_expected_error}")
        message(FATAL_ERROR "Default provider case ${_case} did not reach its expected rejection: ${_error}")
    endif()
endforeach()

# Exclusions must be explicit and absent from compiler inputs; ordinary missing
# sources remain an error even in a configurable kernel build.
foreach(_case IN ITEMS excluded ordinary-missing excluded-compiled)
    set(_root "${TEST_ROOT}/optional-${_case}")
    file(MAKE_DIRECTORY "${_root}/engine/source/common")
    file(WRITE "${_root}/engine/source/common/Owned.cpp" "int owned;\n")
    file(WRITE "${_root}/engine/source/common/Optional.cpp" "int optional;\n")
    set(_extra_command "")
    if(_case STREQUAL "excluded-compiled")
        set(_extra_command ",{\"file\":\"${_root}/engine/source/common/Optional.cpp\",\"command\":\"c++ -o CMakeFiles/tye_common_objects.dir/Optional.cpp.o -c ${_root}/engine/source/common/Optional.cpp\"}")
    endif()
    file(WRITE "${_root}/compile_commands.json"
        "[{\"file\":\"${_root}/engine/source/common/Owned.cpp\",\"command\":\"c++ -o CMakeFiles/tye_common_objects.dir/Owned.cpp.o -c ${_root}/engine/source/common/Owned.cpp\"}${_extra_command}]\n")
    file(WRITE "${_root}/targets.cmake" "set(TYE_KERNEL_BOUNDARY_TARGETS)\n")
    if(NOT _case STREQUAL "ordinary-missing")
        file(APPEND "${_root}/targets.cmake"
            "set(TYE_KERNEL_EXCLUDED_SOURCES \"${_root}/engine/source/common/Optional.cpp\")\n")
    endif()
    execute_process(COMMAND "${CMAKE_COMMAND_PATH}"
        -DSOURCE_ROOT=${_root} -DCOMPILE_COMMANDS=${_root}/compile_commands.json
        -DMODULE_SDK_BUILD_ROOT=${MODULE_SDK_BUILD_ROOT}
        -DTARGET_REGISTRY=${_root}/targets.cmake -P "${CHECKER}"
        RESULT_VARIABLE _result OUTPUT_VARIABLE _output ERROR_VARIABLE _error)
    if(_case STREQUAL "excluded")
        if(NOT _result EQUAL 0)
            message(FATAL_ERROR "Explicitly excluded optional source was rejected: ${_error}")
        endif()
    else()
        set(_expected "no compile command")
        if(_case STREQUAL "excluded-compiled")
            set(_expected "Excluded kernel implementation was compiled")
        endif()
        if(_result EQUAL 0 OR NOT _error MATCHES "${_expected}")
            message(FATAL_ERROR "Optional source case ${_case} missed its rejection: ${_error}")
        endif()
    endif()
endforeach()

# NativeLibrary has one exact implementation owner, not a blanket exception
# for Common sources or permission to depend on a higher-level Manager.
foreach(_case IN ITEMS valid other-owner higher-include higher-dependency)
    set(_native_root "${TEST_ROOT}/native-${_case}")
    file(MAKE_DIRECTORY "${_native_root}/engine/source/common/include"
        "${_native_root}/engine/source/ResourceManager/include")
    set(_native_source "NativeLibrary.cpp")
    set(_native_include "")
    set(_native_dependency "tye_common_internal_contract")
    set(_expected_error "wrong implementation target")
    if(_case STREQUAL "other-owner")
        set(_native_source "OtherCommon.cpp")
    elseif(_case STREQUAL "higher-include")
        set(_native_include "-I${_native_root}/engine/source/ResourceManager/include")
        set(_expected_error "include root")
    elseif(_case STREQUAL "higher-dependency")
        set(_native_dependency "tye_resource_internal_contract")
        set(_expected_error "dependency is not declared")
    endif()
    file(WRITE "${_native_root}/engine/source/common/${_native_source}" "int ordinary_fixture;\n")
    file(WRITE "${_native_root}/compile_commands.json"
        "[{\"directory\":\"${_native_root}\",\"file\":\"${_native_root}/engine/source/common/${_native_source}\",\"command\":\"c++ ${_native_include} -o CMakeFiles/tye_native_library.dir/${_native_source}.o -c ${_native_root}/engine/source/common/${_native_source}\"}]\n")
    file(WRITE "${_native_root}/targets.cmake"
        "set(TYE_KERNEL_BOUNDARY_TARGETS \"tye_common_internal_contract;tye_resource_internal_contract;tye_native_library\")\n"
        "set(TYE_KERNEL_TARGET_tye_common_internal_contract_DEPENDENCIES \"\")\n"
        "set(TYE_KERNEL_TARGET_tye_resource_internal_contract_DEPENDENCIES \"tye_common_internal_contract\")\n"
        "set(TYE_KERNEL_TARGET_tye_native_library_DEPENDENCIES \"${_native_dependency}\")\n")
    execute_process(COMMAND "${CMAKE_COMMAND_PATH}"
        -DSOURCE_ROOT=${_native_root}
        -DCOMPILE_COMMANDS=${_native_root}/compile_commands.json
        -DMODULE_SDK_BUILD_ROOT=${MODULE_SDK_BUILD_ROOT}
        -DTARGET_REGISTRY=${_native_root}/targets.cmake
        -P "${CHECKER}"
        RESULT_VARIABLE _native_result OUTPUT_VARIABLE _native_output ERROR_VARIABLE _native_error)
    if(_case STREQUAL "valid")
        if(NOT _native_result EQUAL 0)
            message(FATAL_ERROR "NativeLibrary's exact implementation/contract mapping was rejected: ${_native_error}")
        endif()
    elseif(_native_result EQUAL 0 OR NOT _native_error MATCHES "${_expected_error}")
        message(FATAL_ERROR "NativeLibrary boundary case ${_case} did not reach its expected rejection: ${_native_error}")
    endif()
endforeach()
