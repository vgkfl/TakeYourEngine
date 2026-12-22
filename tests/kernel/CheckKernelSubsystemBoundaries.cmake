if(NOT DEFINED SOURCE_ROOT OR NOT DEFINED COMPILE_COMMANDS OR
   NOT DEFINED TARGET_REGISTRY)
    message(FATAL_ERROR
        "SOURCE_ROOT, COMPILE_COMMANDS and TARGET_REGISTRY are required")
endif()

file(REAL_PATH "${SOURCE_ROOT}" _source_root)
file(REAL_PATH "${COMPILE_COMMANDS}" _compile_commands)
get_filename_component(_build_root "${_compile_commands}" DIRECTORY)
include("${TARGET_REGISTRY}")
set(_excluded_sources)
foreach(_excluded IN LISTS TYE_KERNEL_EXCLUDED_SOURCES)
    file(REAL_PATH "${_excluded}" _excluded)
    list(APPEND _excluded_sources "${_excluded}")
endforeach()
file(READ "${_compile_commands}" _commands_json)
string(JSON _command_count LENGTH "${_commands_json}")

function(tye_path_is_within path root output)
    string(LENGTH "${root}" _root_length)
    string(LENGTH "${path}" _path_length)
    set(_within FALSE)
    if(path STREQUAL root)
        set(_within TRUE)
    elseif(_path_length GREATER _root_length)
        string(SUBSTRING "${path}" 0 ${_root_length} _prefix)
        string(SUBSTRING "${path}" ${_root_length} 1 _separator)
        if(_prefix STREQUAL root AND _separator STREQUAL "/")
            set(_within TRUE)
        endif()
    endif()
    set(${output} ${_within} PARENT_SCOPE)
endfunction()

function(tye_domain_contract domain output_target output_roots)
    set(_sdk "${MODULE_SDK_BUILD_ROOT}")
    if(domain STREQUAL "common")
        set(_target tye_common_objects)
        set(_roots "engine/source/common/include")
    elseif(domain STREQUAL "ResourceManager")
        set(_target tye_resource_manager_objects)
        set(_roots "engine/source/ResourceManager;engine/source/ResourceManager/include;engine/source/common/include")
    elseif(domain STREQUAL "ModuleManager")
        set(_target tye_module_manager_objects)
        set(_roots "engine/source/ModuleManager;engine/source/ModuleManager/include;engine/source/common/include;engine/source/ResourceManager/include")
    elseif(domain STREQUAL "Executor")
        set(_target tye_executor_objects)
        set(_roots "engine/source/Executor/include;engine/source/common/include;engine/source/ModuleManager/include")
    elseif(domain STREQUAL "Scheduler")
        set(_target tye_scheduler_objects)
        set(_roots "engine/source/Scheduler/include;engine/source/common/include;engine/source/Executor/include;engine/source/ModuleManager/include")
    elseif(domain STREQUAL "WorldManager")
        set(_target tye_world_manager_objects)
        # ResourceLoadScope is the narrow owner bridge for Bind preparation;
        # WorldManager does not access ResourceManager implementation records.
        set(_roots "engine/source/WorldManager/include;engine/source/common/include;engine/source/Executor/include;engine/source/ModuleManager/include;engine/source/Scheduler/include;engine/source/ResourceManager/include")
    elseif(domain STREQUAL "RuntimeControl")
        set(_target tye_runtime_control)
        set(_roots "engine/source/RuntimeControl/include;engine/source/common/include;engine/source/ModuleManager/include;engine/source/ResourceManager/include;engine/source/WorldManager/include;engine/source/Executor/include;engine/source/Scheduler/include;packages/Math/Runtime/Math/include")
    elseif(domain STREQUAL "Bootstrapper")
        set(_target "")
        set(_roots "engine/source/Bootstrapper;engine/source/Bootstrapper/include;engine/source/common/include;engine/source/ModuleManager/include;engine/source/ResourceManager/include;engine/source/WorldManager/include;engine/source/Executor/include;engine/source/Scheduler/include;engine/source/RuntimeControl/include;packages/Math/Runtime/Math/include")
    else()
        message(FATAL_ERROR "Unknown kernel subsystem: ${domain}")
    endif()
    set(${output_target} "${_target}" PARENT_SCOPE)
    set(${output_roots} "${_roots}" PARENT_SCOPE)
endfunction()

set(_implementation_extensions c cc cpp cxx m mm)
# A contract domain must stay header-only even if a new source was not added
# to any target and therefore has no compile command yet.
foreach(_extension IN LISTS _implementation_extensions)
    file(GLOB_RECURSE _contract_sources LIST_DIRECTORIES FALSE
        "${_source_root}/engine/source/Executor/include/coreOnly/tye/execution/*.${_extension}")
    if(_contract_sources)
        message(FATAL_ERROR
            "The neutral execution contract domain must not own implementation sources: ${_contract_sources}")
    endif()
endforeach()
set(_executor_onetbb_sources
    "/Executor/OneTbbExecutionBackend[.]cpp$"
    "/Executor/AsyncTaskGroupRuntime[.]cpp$")
set(_observed_sources)
if(_command_count GREATER 0)
    math(EXPR _command_last "${_command_count} - 1")
    foreach(_index RANGE 0 ${_command_last})
        string(JSON _source GET "${_commands_json}" ${_index} file)
        file(REAL_PATH "${_source}" _source)
        if(NOT _source MATCHES
           "^${_source_root}/engine/source/(common|ResourceManager|ModuleManager|Executor|Scheduler|WorldManager|RuntimeControl|Bootstrapper)/.*[.](c|cc|cpp|cxx|m|mm)$")
            continue()
        endif()
        set(_domain "${CMAKE_MATCH_1}")
        if(_source MATCHES "/include/coreOnly/tye/execution/")
            message(FATAL_ERROR
                "The neutral execution contract domain must not own implementation sources: ${_source}")
        endif()
        list(APPEND _observed_sources "${_source}")
        string(JSON _command GET "${_commands_json}" ${_index} command)
        tye_domain_contract("${_domain}" _expected_target _allowed_relative_roots)

        if(_domain STREQUAL "Executor")
            foreach(_backend_source IN LISTS _executor_onetbb_sources)
                if(_source MATCHES "${_backend_source}")
                    set(_expected_target tye_executor_onetbb)
                    break()
                endif()
            endforeach()
        elseif(_domain STREQUAL "common" AND
               _source STREQUAL "${_source_root}/engine/source/common/BudgetLedger.cpp")
            set(_expected_target tye_budget_support)
        elseif(_domain STREQUAL "common" AND
               _source STREQUAL "${_source_root}/engine/source/common/NativeLibrary.cpp")
            # Shared by the three native-loading domains; the concrete
            # platform implementation has one separate static-library owner.
            set(_expected_target tye_native_library)
        elseif(_domain STREQUAL "Bootstrapper")
            if(_source MATCHES "/default/service/")
                set(_expected_target tye_default_startup_adapter)
            elseif(_source MATCHES "/base/DefaultStartMethod[.]cpp$")
                set(_expected_target tye_default_start_method_objects)
            elseif(_source MATCHES "/main[.]cpp$")
                set(_expected_target tye_host)
            else()
                set(_expected_target tye_bootstrapper)
            endif()
        endif()
        if(NOT _command MATCHES
           "CMakeFiles/${_expected_target}[.]dir/")
            message(FATAL_ERROR
                "Kernel source is compiled by the wrong implementation target: ${_source}: ${_command}")
        endif()

        set(_allowed_roots)
        foreach(_relative IN LISTS _allowed_relative_roots)
            if(_relative MATCHES "^engine/source/([^/]+)/include$")
                set(_header_owner "${CMAKE_MATCH_1}")
                set(_allowed "${_build_root}/owned-headers/${_header_owner}")
                if(_header_owner STREQUAL "Executor")
                    list(APPEND _allowed_roots "${_build_root}/owned-headers/ExecutionContracts")
                    if(_domain STREQUAL "WorldManager")
                        continue()
                    endif()
                endif()
            elseif(_relative STREQUAL "packages/Math/Runtime/Math/include")
                set(_allowed "${_build_root}/owned-headers/public-Math")
            else()
                file(REAL_PATH "${_source_root}/${_relative}" _allowed)
            endif()
            list(APPEND _allowed_roots "${_allowed}")
        endforeach()
        if(_source STREQUAL "${_source_root}/engine/source/Bootstrapper/base/DefaultStartMethod.cpp")
            list(APPEND _allowed_roots "${_build_root}/default-start-editor-contract/include")
            list(APPEND _allowed_roots "${_build_root}/default-start-content-contract/include")
        endif()
        file(REAL_PATH "${MODULE_SDK_BUILD_ROOT}" _sdk_root)
        list(APPEND _allowed_roots "${_sdk_root}")
        if(_domain STREQUAL "Executor" AND DEFINED TBB_SOURCE_ROOT AND
           NOT TBB_SOURCE_ROOT STREQUAL "")
            foreach(_backend_source IN LISTS _executor_onetbb_sources)
                if(_source MATCHES "${_backend_source}")
                    file(REAL_PATH "${TBB_SOURCE_ROOT}/include"
                        _tbb_include_root)
                    list(APPEND _allowed_roots "${_tbb_include_root}")
                    break()
                endif()
            endforeach()
        endif()
        if(DEFINED PROJECT_CONTRACT_BUILD_ROOT AND
           NOT PROJECT_CONTRACT_BUILD_ROOT STREQUAL "")
            file(REAL_PATH "${PROJECT_CONTRACT_BUILD_ROOT}" _project_root)
            if(_domain STREQUAL "Bootstrapper")
                list(APPEND _allowed_roots "${_project_root}")
            endif()
        endif()

        separate_arguments(_arguments NATIVE_COMMAND "${_command}")
        set(_consume_include FALSE)
        foreach(_argument IN LISTS _arguments)
            set(_include "")
            if(_consume_include)
                set(_include "${_argument}")
                set(_consume_include FALSE)
            elseif(_argument STREQUAL "-I" OR _argument STREQUAL "-isystem")
                set(_consume_include TRUE)
            elseif(_argument MATCHES "^-I(.+)$")
                set(_include "${CMAKE_MATCH_1}")
            elseif(_argument MATCHES "^-isystem(.+)$")
                set(_include "${CMAKE_MATCH_1}")
            endif()
            if(_include STREQUAL "")
                continue()
            endif()
            file(REAL_PATH "${_include}" _canonical_include)
            tye_path_is_within("${_canonical_include}" "${_source_root}"
                _repository_include)
            tye_path_is_within("${_canonical_include}" "${_sdk_root}"
                _sdk_include)
            if(NOT _repository_include AND NOT _sdk_include)
                continue()
            endif()
            set(_approved FALSE)
            foreach(_allowed IN LISTS _allowed_roots)
                if(_canonical_include STREQUAL _allowed)
                    set(_approved TRUE)
                    break()
                endif()
            endforeach()
            if(NOT _approved)
                message(FATAL_ERROR
                    "Kernel implementation received an undeclared include root: ${_source}: ${_canonical_include}")
            endif()
        endforeach()
    endforeach()
endif()

foreach(_domain IN ITEMS common ResourceManager ModuleManager Executor Scheduler
        WorldManager RuntimeControl Bootstrapper)
    set(_domain_sources)
    foreach(_extension IN LISTS _implementation_extensions)
        file(GLOB_RECURSE _found LIST_DIRECTORIES FALSE
            "${_source_root}/engine/source/${_domain}/*.${_extension}")
        list(APPEND _domain_sources ${_found})
    endforeach()
    foreach(_source IN LISTS _domain_sources)
        file(REAL_PATH "${_source}" _canonical_source)
        list(FIND _observed_sources "${_canonical_source}" _observed_index)
        list(FIND _excluded_sources "${_canonical_source}" _excluded_index)
        if(NOT _excluded_index EQUAL -1)
            if(NOT _observed_index EQUAL -1)
                message(FATAL_ERROR "Excluded kernel implementation was compiled: ${_source}")
            endif()
            continue()
        endif()
        if(_observed_index EQUAL -1)
            message(FATAL_ERROR
                "Kernel implementation source has no compile command: ${_source}")
        endif()
    endforeach()
endforeach()

# Lower runtime domains may consume another component only through its
# coreOnly contract. Direct implementation paths and complete Manager headers
# would permit nested registry locks and are rejected here.
set(_extensions c cc cpp cxx m mm h hh hpp hxx inl ipp tpp)
foreach(_domain IN ITEMS common ResourceManager ModuleManager Executor Scheduler
        WorldManager)
    set(_domain_files)
    foreach(_extension IN LISTS _extensions)
        file(GLOB_RECURSE _found LIST_DIRECTORIES FALSE
            "${_source_root}/engine/source/${_domain}/*.${_extension}")
        list(APPEND _domain_files ${_found})
    endforeach()
    foreach(_file IN LISTS _domain_files)
        file(READ "${_file}" _contents)
        # Co-location does not authorize executor-private headers. Resolve
        # quoted/absolute/relative aliases as well as the logical spelling.
        if(_domain MATCHES "^(common|ResourceManager|ModuleManager|WorldManager)$" OR
           _file MATCHES "/include/coreOnly/tye/execution/")
            string(REGEX MATCHALL "#[ \t]*include[ \t]*[<\"][^>\"]+[>\"]" _includes "${_contents}")
            get_filename_component(_file_directory "${_file}" DIRECTORY)
            foreach(_include IN LISTS _includes)
                string(REGEX REPLACE "^#[ \t]*include[ \t]*[<\"]([^>\"]+)[>\"]$" "\\1" _name "${_include}")
                foreach(_root IN ITEMS "${_file_directory}" "${_source_root}"
                        "${_source_root}/engine/source" "${_source_root}/engine/source/Executor/include")
                    if(IS_ABSOLUTE "${_name}")
                        set(_candidate "${_name}")
                    else()
                        set(_candidate "${_root}/${_name}")
                    endif()
                    if(EXISTS "${_candidate}")
                        file(REAL_PATH "${_candidate}" _resolved_header)
                        if(_resolved_header MATCHES "/engine/source/Executor/include/coreOnly/tye/executor/")
                            message(FATAL_ERROR "Execution contract consumer reaches executor-private header: ${_file}: ${_name}")
                        endif()
                    endif()
                endforeach()
            endforeach()
        endif()
        if(_contents MATCHES
           "#[ \t]*include[ \t]*[<\"][^>\"]*(Bootstrapper|ModuleManager|ResourceManager|RuntimeControl|Scheduler|WorldManager|Executor)/(control|core|service|base|default)/")
            message(FATAL_ERROR
                "Kernel subsystem reaches another implementation path: ${_file}")
        endif()
        if(NOT _domain STREQUAL "ModuleManager" AND
           _contents MATCHES
           "#[ \t]*include[ \t]*<ModuleManager/include/coreOnly/tye/module/ModuleManager[.]hpp>")
            message(FATAL_ERROR
                "Lower kernel subsystem includes complete ModuleManager: ${_file}")
        endif()
        if(NOT _domain STREQUAL "ResourceManager" AND
           _contents MATCHES
           "#[ \t]*include[ \t]*<ResourceManager/include/coreOnly/tye/resource/ResourceManager[.]hpp>")
            message(FATAL_ERROR
                "Lower kernel subsystem includes complete ResourceManager: ${_file}")
        endif()
        if(NOT _domain STREQUAL "WorldManager" AND
           _contents MATCHES
           "#[ \t]*include[ \t]*<WorldManager/include/coreOnly/tye/world/WorldManager[.]hpp>")
            message(FATAL_ERROR
                "Lower kernel subsystem includes complete WorldManager: ${_file}")
        endif()
    endforeach()
endforeach()

set(_ordered_targets ${TYE_KERNEL_BOUNDARY_TARGETS})
set(TYE_ALLOWED_tye_common_internal_contract "")
set(TYE_ALLOWED_tye_common_objects tye_common_internal_contract)
set(TYE_ALLOWED_tye_native_library tye_common_internal_contract)
set(TYE_ALLOWED_tye_budget_support tye_common_internal_contract)
set(TYE_ALLOWED_tye_resource_internal_contract tye_common_internal_contract)
set(TYE_ALLOWED_tye_resource_manager_objects tye_resource_internal_contract)
set(TYE_ALLOWED_tye_module_generation_contract "")
set(TYE_ALLOWED_tye_module_internal_contract
    tye_common_internal_contract tye_module_generation_contract
    tye_resource_internal_contract)
set(TYE_ALLOWED_tye_module_manager_objects tye_module_internal_contract)
set(TYE_ALLOWED_tye_execution_internal_contract
    tye_common_internal_contract tye_module_generation_contract)
set(TYE_ALLOWED_tye_executor_internal_contract tye_execution_internal_contract)
set(TYE_ALLOWED_tye_executor_objects tye_executor_internal_contract)
set(TYE_ALLOWED_tye_executor_onetbb tye_executor_internal_contract)
set(TYE_ALLOWED_tye_scheduler_integration_contract
    tye_common_internal_contract tye_execution_internal_contract)
set(TYE_ALLOWED_tye_scheduler_internal_contract
    tye_scheduler_integration_contract tye_execution_internal_contract
    tye_executor_internal_contract)
set(TYE_ALLOWED_tye_scheduler_objects tye_scheduler_internal_contract)
set(TYE_ALLOWED_tye_world_internal_contract
    tye_common_internal_contract tye_execution_internal_contract
    tye_module_generation_contract tye_scheduler_integration_contract)
set(TYE_ALLOWED_tye_world_manager_objects tye_world_internal_contract tye_resource_internal_contract)
set(TYE_ALLOWED_tye_core
    tye_common_objects tye_native_library tye_budget_support tye_resource_manager_objects
    tye_module_manager_objects tye_executor_objects tye_executor_onetbb
    tye_scheduler_objects tye_world_manager_objects)
set(TYE_ALLOWED_tye_runtime_internal_contract
    tye_common_internal_contract tye_module_internal_contract
    tye_resource_internal_contract tye_world_internal_contract
    tye_scheduler_internal_contract)
set(TYE_ALLOWED_tye_runtime_control
    tye_core tye_runtime_internal_contract)
set(TYE_ALLOWED_tye_bootstrapper_internal_contract tye_common_internal_contract)
set(TYE_ALLOWED_tye_bootstrapper tye_bootstrapper_internal_contract tye_native_library tye_budget_support)
set(TYE_ALLOWED_tye_default_startup_adapter
    tye_runtime_control tye_bootstrapper_internal_contract
    tye_module_internal_contract tye_runtime_internal_contract)
set(TYE_ALLOWED_tye_default_start_method_objects
    tye_default_startup_adapter tye_bootstrapper
    tye_bootstrapper_internal_contract tye_executor_internal_contract
    tye_module_internal_contract tye_resource_internal_contract
    tye_runtime_internal_contract tye_scheduler_internal_contract
    tye_world_internal_contract)
set(TYE_ALLOWED_tye_default_start_method
    ${TYE_ALLOWED_tye_default_start_method_objects} tye_default_start_method_objects)
set(TYE_ALLOWED_tye_host
    tye_bootstrapper tye_bootstrapper_internal_contract)
foreach(_target IN LISTS _ordered_targets)
    list(FIND _ordered_targets "${_target}" _target_index)
    set(_dependency_variable "TYE_KERNEL_TARGET_${_target}_DEPENDENCIES")
    foreach(_dependency IN LISTS ${_dependency_variable})
        if(NOT _dependency MATCHES "^tye_")
            continue()
        endif()
        list(FIND _ordered_targets "${_dependency}" _dependency_index)
        if(_dependency_index EQUAL -1)
            message(FATAL_ERROR
                "Kernel target depends on an unregistered internal target: ${_target} -> ${_dependency}")
        endif()
        set(_allowed_variable "TYE_ALLOWED_${_target}")
        list(FIND ${_allowed_variable} "${_dependency}" _allowed_index)
        if(_allowed_index EQUAL -1)
            message(FATAL_ERROR
                "Kernel target dependency is not declared by the frozen graph: ${_target} -> ${_dependency}")
        endif()
        if(NOT _dependency_index LESS _target_index)
            message(FATAL_ERROR
                "Kernel target dependency graph is cyclic or reversed: ${_target} -> ${_dependency}")
        endif()
    endforeach()
    set(_allowed_variable "TYE_ALLOWED_${_target}")
    foreach(_required_dependency IN LISTS ${_allowed_variable})
        list(FIND ${_dependency_variable}
            "${_required_dependency}" _required_index)
        if(_required_index EQUAL -1)
            message(FATAL_ERROR
                "Kernel target dependency is missing from the frozen graph: ${_target} -> ${_required_dependency}")
        endif()
    endforeach()
endforeach()
