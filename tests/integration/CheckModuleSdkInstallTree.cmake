foreach(required
        CMAKE_COMMAND_PATH REPOSITORY_ROOT SOURCE_DIR BUILD_DIR INSTALL_ROOT CONSUMER_BUILD
        OUTPUT_DIR RUNTIME_EXTENSION_TESTS SDK_CHECK NM OTOOL SHARED_LIBRARY_SUFFIX CXX_COMPILER)
    if(NOT DEFINED ${required} OR "${${required}}" STREQUAL "")
        message(FATAL_ERROR "${required} is required")
    endif()
endforeach()

set(INSTALL_ROOT_A "${INSTALL_ROOT}")
set(INSTALL_ROOT_B "${INSTALL_ROOT}-relocated")
set(PROJECT_INSTALL_ROOT_A "${INSTALL_ROOT}-project")
set(PROJECT_INSTALL_ROOT_B "${INSTALL_ROOT}-project-relocated")
file(REMOVE_RECURSE
    "${INSTALL_ROOT_A}" "${INSTALL_ROOT_B}"
    "${PROJECT_INSTALL_ROOT_A}" "${PROJECT_INSTALL_ROOT_B}"
    "${CONSUMER_BUILD}")

set(install_command
    "${CMAKE_COMMAND_PATH}" --install "${BUILD_DIR}"
    --prefix "${INSTALL_ROOT_A}"
    --component ModuleSdk)
if(DEFINED BUILD_CONFIG AND NOT "${BUILD_CONFIG}" STREQUAL "")
    list(APPEND install_command --config "${BUILD_CONFIG}")
endif()

execute_process(
    COMMAND ${install_command}
    RESULT_VARIABLE install_result
    OUTPUT_VARIABLE install_output
    ERROR_VARIABLE install_error)
if(NOT install_result EQUAL 0)
    message(FATAL_ERROR
        "ModuleSdk install failed: ${install_output}${install_error}")
endif()

set(project_install_command
    "${CMAKE_COMMAND_PATH}" --install "${BUILD_DIR}"
    --prefix "${PROJECT_INSTALL_ROOT_A}"
    --component ProjectManagerContract)
if(DEFINED BUILD_CONFIG AND NOT "${BUILD_CONFIG}" STREQUAL "")
    list(APPEND project_install_command --config "${BUILD_CONFIG}")
endif()
execute_process(
    COMMAND ${project_install_command}
    RESULT_VARIABLE project_install_result
    OUTPUT_VARIABLE project_install_output
    ERROR_VARIABLE project_install_error)
if(NOT project_install_result EQUAL 0)
    message(FATAL_ERROR
        "ProjectManager contract install failed: "
        "${project_install_output}${project_install_error}")
endif()

file(RENAME "${INSTALL_ROOT_A}" "${INSTALL_ROOT_B}")
file(RENAME "${PROJECT_INSTALL_ROOT_A}" "${PROJECT_INSTALL_ROOT_B}")
set(INSTALL_ROOT "${INSTALL_ROOT_B}")
set(PROJECT_INSTALL_ROOT "${PROJECT_INSTALL_ROOT_B}")
if(EXISTS "${INSTALL_ROOT}/include/Support/tye/legacy/EventLog.hpp")
    message(FATAL_ERROR
        "The ABI 13 install tree still exposes the legacy EventLog header.")
endif()
if(EXISTS "${INSTALL_ROOT}/include/ProjectManager/include/Interface/tye/project/ProjectManagerApi.hpp")
    message(FATAL_ERROR
        "The ModuleSdk component contains the ProjectManager contract.")
endif()
foreach(stale_header
        "${INSTALL_ROOT}/include/ModuleManager/include/Interface/tye/module/ModuleBinaryApi.hpp")
    if(EXISTS "${stale_header}")
        message(FATAL_ERROR
            "The ModuleSdk install tree exposes the host-internal legacy binary API: ${stale_header}")
    endif()
endforeach()
foreach(prefix IN ITEMS "${INSTALL_ROOT}" "${PROJECT_INSTALL_ROOT}")
    if(IS_DIRECTORY "${prefix}/include/tye")
        message(FATAL_ERROR "Unclassified compatibility facade remains installed: ${prefix}")
    endif()
    file(GLOB_RECURSE leaked_core_only
        "${prefix}/include/coreOnly/*")
    if(leaked_core_only)
        message(FATAL_ERROR
            "An install component exposes coreOnly headers: ${prefix}")
    endif()
endforeach()
file(GLOB_RECURSE package_files
    "${INSTALL_ROOT}/lib/cmake/*.cmake"
    "${PROJECT_INSTALL_ROOT}/lib/cmake/*.cmake")
foreach(package_file IN LISTS package_files)
    file(READ "${package_file}" package_contents)
    foreach(stale_root IN ITEMS
            "${INSTALL_ROOT_A}" "${PROJECT_INSTALL_ROOT_A}")
        string(FIND "${package_contents}" "${stale_root}" stale_prefix)
        if(NOT stale_prefix EQUAL -1)
            message(FATAL_ERROR
                "Relocated contract package retains prefix A: ${package_file}")
        endif()
    endforeach()
endforeach()

set(INSTALLED_HEADER_EXTENSIONS
    h hh hpp hxx inl ipp tpp)
function(glob_installed_headers root output)
    set(headers)
    foreach(extension IN LISTS INSTALLED_HEADER_EXTENSIONS)
        file(GLOB_RECURSE extension_headers
            RELATIVE "${root}/include"
            "${root}/include/*.${extension}")
        list(APPEND headers ${extension_headers})
    endforeach()
    list(REMOVE_DUPLICATES headers)
    set(${output} "${headers}" PARENT_SCOPE)
endfunction()
glob_installed_headers("${INSTALL_ROOT}" sdk_headers)
glob_installed_headers("${PROJECT_INSTALL_ROOT}" project_headers)
# Exact inventory and content must agree with the same authority used to stage.
file(READ "${REPOSITORY_ROOT}/cmake/modules/OwnedHeaderMap.json" owned_headers)
string(JSON owned_count LENGTH "${owned_headers}")
math(EXPR owned_last "${owned_count} - 1")
set(expected_sdk_headers)
set(expected_project_headers)
foreach(index RANGE 0 ${owned_last})
    string(JSON canonical GET "${owned_headers}" ${index} canonical)
    string(JSON logical GET "${owned_headers}" ${index} include)
    string(JSON category GET "${owned_headers}" ${index} category)
    if(category STREQUAL "coreOnly" OR logical MATCHES "/ModuleBinaryApi[.]hpp$")
        continue()
    endif()
    if(canonical MATCHES "^(engine/sdk/|engine/source/|packages/Math/Runtime/Math/)")
        set(group sdk)
        set(prefix "${INSTALL_ROOT}")
    elseif(canonical MATCHES "^modules/ordinary/ProjectManager/")
        set(group project)
        set(prefix "${PROJECT_INSTALL_ROOT}")
    else()
        continue()
    endif()
    list(APPEND expected_${group}_headers "${logical}")
    if(NOT EXISTS "${prefix}/include/${logical}")
        message(FATAL_ERROR "Missing installed owned header: ${logical}")
    endif()
    file(SHA256 "${REPOSITORY_ROOT}/${canonical}" canonical_hash)
    file(SHA256 "${prefix}/include/${logical}" installed_hash)
    if(NOT canonical_hash STREQUAL installed_hash)
        message(FATAL_ERROR "Installed header differs from canonical owner: ${logical}")
    endif()
endforeach()
foreach(group IN ITEMS sdk project)
    list(SORT ${group}_headers)
    list(SORT expected_${group}_headers)
    if(NOT "${${group}_headers}" STREQUAL "${expected_${group}_headers}")
        message(FATAL_ERROR "Unexpected header inventory in ${group} install component")
    endif()
endforeach()
if(NOT sdk_headers OR NOT project_headers)
    message(FATAL_ERROR "The relocated SDK contains no installed headers.")
endif()
set(header_test_root "${CONSUMER_BUILD}-headers")
file(REMOVE_RECURSE "${header_test_root}")
file(MAKE_DIRECTORY "${header_test_root}")
foreach(header_group IN ITEMS sdk project)
    foreach(header IN LISTS ${header_group}_headers)
        if(header MATCHES "(FakeFbx|FakeAnimation|SceneResource|SceneView|coreOnly|ModuleBinaryApi)")
            message(FATAL_ERROR "Private or test-only header leaked into installed contracts: ${header}")
        endif()
        if(NOT header MATCHES "^[^/]+/include/(Data|Interface|Support)/tye/")
            message(FATAL_ERROR "Unclassified installed public header: ${header}")
        endif()
        set(logical_header "${header}")
        string(MAKE_C_IDENTIFIER "${header_group}_${header}" header_id)
        set(translation_unit "${header_test_root}/${header_id}.cpp")
        set(object_file "${header_test_root}/${header_id}.o")
        file(WRITE "${translation_unit}"
            "#include <${logical_header}>\nint main() { return 0; }\n")
        set(header_compile_command "${CXX_COMPILER}" -std=c++20)
        if(DEFINED PARENT_OSX_SYSROOT AND
           NOT "${PARENT_OSX_SYSROOT}" STREQUAL "")
            list(APPEND header_compile_command
                -isysroot "${PARENT_OSX_SYSROOT}")
        endif()
        list(APPEND header_compile_command
            -I "${INSTALL_ROOT}/include"
            -I "${PROJECT_INSTALL_ROOT}/include"
            -c "${translation_unit}" -o "${object_file}")
        execute_process(
            COMMAND ${header_compile_command}
            RESULT_VARIABLE header_result
            OUTPUT_VARIABLE header_output
            ERROR_VARIABLE header_error)
        if(NOT header_result EQUAL 0)
            message(FATAL_ERROR
                "Installed header does not compile independently: ${header}\n"
                "${header_output}${header_error}")
        endif()
    endforeach()
endforeach()

set(configure_command
    "${CMAKE_COMMAND_PATH}"
    -S "${SOURCE_DIR}"
    -B "${CONSUMER_BUILD}"
    "-DCMAKE_PREFIX_PATH=${INSTALL_ROOT}\;${PROJECT_INSTALL_ROOT}"
    "-DTYE_EXTERNAL_OUTPUT_DIRECTORY=${OUTPUT_DIR}"
    -DCMAKE_EXPORT_COMPILE_COMMANDS=ON)
if(DEFINED GENERATOR AND NOT "${GENERATOR}" STREQUAL "")
    list(APPEND configure_command -G "${GENERATOR}")
endif()
if(DEFINED GENERATOR_PLATFORM AND NOT "${GENERATOR_PLATFORM}" STREQUAL "")
    list(APPEND configure_command -A "${GENERATOR_PLATFORM}")
endif()
if(DEFINED GENERATOR_TOOLSET AND NOT "${GENERATOR_TOOLSET}" STREQUAL "")
    list(APPEND configure_command -T "${GENERATOR_TOOLSET}")
endif()
if(DEFINED CXX_COMPILER AND NOT "${CXX_COMPILER}" STREQUAL "")
    list(APPEND configure_command "-DCMAKE_CXX_COMPILER=${CXX_COMPILER}")
endif()
if(DEFINED BUILD_CONFIG AND NOT "${BUILD_CONFIG}" STREQUAL "")
    list(APPEND configure_command "-DCMAKE_BUILD_TYPE=${BUILD_CONFIG}")
endif()
foreach(parent_setting
        CXX_FLAGS SHARED_LINKER_FLAGS OSX_ARCHITECTURES OSX_SYSROOT
        OSX_DEPLOYMENT_TARGET)
    if(DEFINED PARENT_${parent_setting} AND
       NOT "${PARENT_${parent_setting}}" STREQUAL "")
        list(APPEND configure_command
            "-DCMAKE_${parent_setting}=${PARENT_${parent_setting}}")
    endif()
endforeach()
execute_process(
    COMMAND ${configure_command}
    RESULT_VARIABLE configure_result
    OUTPUT_VARIABLE configure_output
    ERROR_VARIABLE configure_error)
if(NOT configure_result EQUAL 0)
    message(FATAL_ERROR
        "Install-tree ModuleSdk consumer configure failed: "
        "${configure_output}${configure_error}")
endif()

set(build_command "${CMAKE_COMMAND_PATH}" --build "${CONSUMER_BUILD}")
if(DEFINED BUILD_CONFIG AND NOT "${BUILD_CONFIG}" STREQUAL "")
    list(APPEND build_command --config "${BUILD_CONFIG}")
endif()
execute_process(
    COMMAND ${build_command}
    RESULT_VARIABLE build_result
    OUTPUT_VARIABLE build_output
    ERROR_VARIABLE build_error)
if(NOT build_result EQUAL 0)
    message(FATAL_ERROR
        "Install-tree ModuleSdk consumer build failed: "
        "${build_output}${build_error}")
endif()

set(COMPILE_COMMANDS "${CONSUMER_BUILD}/compile_commands.json")
set(SOURCE_ROOT "${REPOSITORY_ROOT}")
set(SDK_ROOT "${INSTALL_ROOT}/include")
set(PROJECT_CONTRACT_ROOT "${PROJECT_INSTALL_ROOT}/include")
set(LIBRARIES
    "${OUTPUT_DIR}/tye_external_runtime_extension_v1${SHARED_LIBRARY_SUFFIX}"
    "${OUTPUT_DIR}/tye_external_runtime_extension_v2${SHARED_LIBRARY_SUFFIX}"
    "${OUTPUT_DIR}/tye_external_runtime_extension_bad${SHARED_LIBRARY_SUFFIX}"
    "${OUTPUT_DIR}/tye_external_runtime_launcher_v1${SHARED_LIBRARY_SUFFIX}"
    "${OUTPUT_DIR}/tye_external_runtime_launcher_v2${SHARED_LIBRARY_SUFFIX}")
set(OTool "${OTOOL}")
include("${SDK_CHECK}")

execute_process(
    COMMAND "${RUNTIME_EXTENSION_TESTS}"
        "${OUTPUT_DIR}/tye_external_runtime_extension_v1${SHARED_LIBRARY_SUFFIX}"
        "${OUTPUT_DIR}/tye_external_runtime_extension_v2${SHARED_LIBRARY_SUFFIX}"
        "${OUTPUT_DIR}/tye_external_runtime_extension_bad${SHARED_LIBRARY_SUFFIX}"
        "${OUTPUT_DIR}/tye_external_runtime_launcher_v1${SHARED_LIBRARY_SUFFIX}"
        "${OUTPUT_DIR}/tye_external_runtime_launcher_v2${SHARED_LIBRARY_SUFFIX}"
    RESULT_VARIABLE runtime_result
    OUTPUT_VARIABLE runtime_output
    ERROR_VARIABLE runtime_error)
if(NOT runtime_result EQUAL 0)
    message(FATAL_ERROR
        "Install-tree ABI 13 module did not load or emit diagnostics: "
        "${runtime_output}${runtime_error}")
endif()
