foreach(required
        GIT_EXECUTABLE SOURCE_ROOT MODULE_SDK_ROOT MATH_SDK_ROOT
        RESOURCE_CONTRACT_ROOT PROJECT_MANAGER_CONTRACT_ROOT
        MODULE_MANAGER_CONTRACT_ROOT SCHEDULER_CONTRACT_ROOT
        WORLD_MANAGER_CONTRACT_ROOT)
    if(NOT DEFINED ${required} OR "${${required}}" STREQUAL "")
        message(FATAL_ERROR "${required} is required")
    endif()
endforeach()

function(check_case_collisions label)
    set(seen_keys "")
    set(seen_paths "")
    foreach(path IN LISTS ARGN)
        string(TOLOWER "${path}" key)
        list(FIND seen_keys "${key}" found)
        if(NOT found EQUAL -1)
            list(GET seen_paths ${found} previous)
            if(NOT previous STREQUAL path)
                message(FATAL_ERROR
                    "${label} has a case-folded path collision: "
                    "${previous} and ${path}")
            endif()
        else()
            list(APPEND seen_keys "${key}")
            list(APPEND seen_paths "${path}")
        endif()
    endforeach()
endfunction()

execute_process(
    COMMAND "${GIT_EXECUTABLE}" -C "${SOURCE_ROOT}" ls-files
    RESULT_VARIABLE git_result
    OUTPUT_VARIABLE git_output
    ERROR_VARIABLE git_error
    OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT git_result EQUAL 0)
    message(FATAL_ERROR "Could not enumerate Git paths: ${git_error}")
endif()
string(REPLACE "\n" ";" git_paths "${git_output}")
check_case_collisions("Git tree" ${git_paths})

set(install_paths
    "lib/cmake/TyeModuleSdk/TyeModuleSdkConfig.cmake"
        "lib/cmake/TyeModuleSdk/TyeModuleSdkConfigVersion.cmake"
        "lib/cmake/TyeModuleSdk/TyeModuleSdkTargets.cmake"
        "lib/cmake/TyeProjectManagerContract/TyeProjectManagerContractConfig.cmake"
        "lib/cmake/TyeProjectManagerContract/TyeProjectManagerContractConfigVersion.cmake"
        "lib/cmake/TyeProjectManagerContract/TyeProjectManagerContractTargets.cmake"
        "lib/libtye_module_sdk.a")
foreach(root IN ITEMS
        "${MODULE_SDK_ROOT}" "${MATH_SDK_ROOT}"
        "${RESOURCE_CONTRACT_ROOT}" "${PROJECT_MANAGER_CONTRACT_ROOT}"
        "${MODULE_MANAGER_CONTRACT_ROOT}" "${SCHEDULER_CONTRACT_ROOT}"
        "${WORLD_MANAGER_CONTRACT_ROOT}")
    foreach(extension IN ITEMS h hh hpp hxx inl ipp tpp)
        file(GLOB_RECURSE headers RELATIVE "${root}" "${root}/*.${extension}")
        foreach(header IN LISTS headers)
            list(APPEND install_paths "include/${header}")
        endforeach()
    endforeach()
endforeach()
check_case_collisions("SDK install mapping" ${install_paths})
