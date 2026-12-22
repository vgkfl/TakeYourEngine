# Runtime module layout and build-target identity helpers.
#
# This file is included both by the top-level project (configure mode) and by
# small CMake fixture scripts (script mode). Keep directory checks free of
# target-only commands so fixture tests exercise the same contract.

set(TYE_RUNTIME_MODULE_TREE_KINDS core launcher ordinary)
set(TYE_RUNTIME_MODULE_MANIFEST_KINDS core launcher ordinary infrastructure)

function(tye_validate_runtime_module_binary_path binary_path output_valid)
    set(valid TRUE)
    if("${binary_path}" STREQUAL "" OR IS_ABSOLUTE "${binary_path}")
        set(valid FALSE)
    elseif("${binary_path}" MATCHES "(^|/)[.]([/]|$)" OR
           "${binary_path}" MATCHES "(^|/)[.][.]([/]|$)" OR
           "${binary_path}" MATCHES "\\\\" OR
           "${binary_path}" MATCHES "^[A-Za-z]:")
        set(valid FALSE)
    else()
        string(REPLACE "/" ";" path_segments "${binary_path}")
        foreach(segment IN LISTS path_segments)
            if(segment STREQUAL "")
                set(valid FALSE)
            endif()
        endforeach()
    endif()
    set(${output_valid} ${valid} PARENT_SCOPE)
endfunction()

# Compare canonical paths by components rather than by a raw string prefix.
# This is used for the public facade check as well as the other physical
# boundary checks in this file, so a sibling such as `include/tye_extra` is
# never mistaken for a child of `include/tye`.
function(tye_path_is_same_or_under child_path root_path output_valid)
    file(TO_CMAKE_PATH "${child_path}" child)
    file(TO_CMAKE_PATH "${root_path}" root)
    string(REGEX REPLACE "/+$" "" child "${child}")
    string(REGEX REPLACE "/+$" "" root "${root}")
    set(valid FALSE)
    if(child STREQUAL root)
        set(valid TRUE)
    elseif(NOT root STREQUAL "")
        string(LENGTH "${root}" root_length)
        string(LENGTH "${child}" child_length)
        if(child_length GREATER root_length)
            string(SUBSTRING "${child}" 0 ${root_length} prefix)
            if(prefix STREQUAL root)
                string(SUBSTRING "${child}" ${root_length} 1 separator)
                if(separator STREQUAL "/")
                    set(valid TRUE)
                endif()
            endif()
        endif()
    endif()
    set(${output_valid} ${valid} PARENT_SCOPE)
endfunction()

function(tye_canonical_target_name target output_name)
    set(canonical_target "${target}")
    if(TARGET "${canonical_target}")
        get_target_property(aliased_target "${canonical_target}" ALIASED_TARGET)
        if(NOT aliased_target STREQUAL "aliased_target-NOTFOUND" AND
           NOT aliased_target STREQUAL "")
            set(canonical_target "${aliased_target}")
        endif()
    endif()
    set(${output_name} "${canonical_target}" PARENT_SCOPE)
endfunction()

function(tye_validate_runtime_module_public_facade public_include_root
         output_valid output_error)
    set(valid TRUE)
    set(error "")
    file(REAL_PATH "${public_include_root}" canonical_root)
    file(GLOB_RECURSE public_headers LIST_DIRECTORIES FALSE
        "${canonical_root}/*.h" "${canonical_root}/*.hh"
        "${canonical_root}/*.hpp" "${canonical_root}/*.hxx"
        "${canonical_root}/*.inl" "${canonical_root}/*.ipp" "${canonical_root}/*.tpp")
    if(NOT public_headers)
        set(valid FALSE)
        set(error "Runtime module public include facade contains no public header: ${public_include_root}")
    endif()
    set(logical_headers)
    foreach(public_header IN LISTS public_headers)
        file(RELATIVE_PATH relative_header "${canonical_root}" "${public_header}")
        if(NOT relative_header MATCHES "^(Data|Interface|Support)/tye/[^/]+/.+")
            set(valid FALSE)
            set(error "Runtime module public header must be below include category/tye/domain: ${public_header}")
            break()
        endif()
        set(category "${CMAKE_MATCH_1}")
        string(REGEX REPLACE "^(Data|Interface|Support)/" "" logical_header "${relative_header}")
        list(FIND logical_headers "${logical_header}" duplicate_index)
        if(NOT duplicate_index EQUAL -1)
            set(valid FALSE)
            set(error "Duplicate logical public header: ${logical_header}")
            break()
        endif()
        list(APPEND logical_headers "${logical_header}")
        file(REAL_PATH "${public_header}" canonical_header)
        tye_path_is_same_or_under("${canonical_header}" "${canonical_root}/${category}/tye" header_in_namespace)
        if(NOT header_in_namespace)
            set(valid FALSE)
            set(error "Runtime module public header escapes its include category: ${public_header}")
            break()
        endif()
    endforeach()
    set(${output_valid} ${valid} PARENT_SCOPE)
    set(${output_error} "${error}" PARENT_SCOPE)
endfunction()
function(tye_read_runtime_module_manifest manifest_path
         output_valid output_kind output_binary output_error)
    set(valid TRUE)
    set(kind "")
    set(binary "")
    set(error "")
    if(NOT EXISTS "${manifest_path}")
        set(valid FALSE)
        set(error "Runtime module manifest does not exist: ${manifest_path}")
    else()
        file(READ "${manifest_path}" manifest_json)
        string(JSON kind_type ERROR_VARIABLE kind_type_error
            TYPE "${manifest_json}" kind)
        if(NOT kind_type_error STREQUAL "NOTFOUND" OR
           NOT kind_type STREQUAL "STRING")
            set(valid FALSE)
            set(error "Runtime module manifest kind must be a string: ${manifest_path}")
        else()
            string(JSON kind ERROR_VARIABLE kind_error
                GET "${manifest_json}" kind)
            if(NOT kind_error STREQUAL "NOTFOUND" OR
               NOT kind MATCHES "^(core|launcher|ordinary|infrastructure)$")
                set(valid FALSE)
                set(error "Runtime module manifest has unsupported kind: ${manifest_path}")
            endif()
        endif()
        if(valid)
            string(JSON binary_type ERROR_VARIABLE binary_type_error
                TYPE "${manifest_json}" binary)
            string(JSON binary ERROR_VARIABLE binary_error
                GET "${manifest_json}" binary)
            if(NOT binary_type_error STREQUAL "NOTFOUND" OR
               NOT binary_type STREQUAL "STRING" OR
               NOT binary_error STREQUAL "NOTFOUND")
                set(valid FALSE)
                set(error "Runtime module manifest binary must be a string: ${manifest_path}")
            endif()
        endif()
    endif()
    if(valid)
        tye_validate_runtime_module_binary_path("${binary}" binary_valid)
        if(NOT binary_valid)
            set(valid FALSE)
            set(error "Runtime module manifest binary must be a relative logical path: ${manifest_path}")
        endif()
    endif()
    set(${output_valid} ${valid} PARENT_SCOPE)
    set(${output_kind} "${kind}" PARENT_SCOPE)
    set(${output_binary} "${binary}" PARENT_SCOPE)
    set(${output_error} "${error}" PARENT_SCOPE)
endfunction()

# A runtime module may link only the contract and platform targets explicitly
# granted by its registry entry.  Keep the small system-library allowlist here
# for portable CMake projects; all non-system libraries still require an
# explicit ALLOWED_PLATFORM_LIBRARIES entry.  This check covers direct link
# items.  The DSO audit below remains responsible for the final transitive
# dynamic-dependency check.
function(tye_is_known_system_link_item link_item output_valid)
    set(valid FALSE)
    if("${link_item}" MATCHES "^(c|m|dl|pthread|rt|atomic|util|System)$" OR
       "${link_item}" MATCHES "^-l(c|m|dl|pthread|rt|atomic|util)$" OR
       "${link_item}" MATCHES "^-pthreads?$" OR
       "${link_item}" MATCHES
           "^/(usr/lib|System/Library|Library/Apple|System/Volumes)(/|$)" OR
       "${link_item}" STREQUAL "Threads::Threads")
        set(valid TRUE)
    endif()
    set(${output_valid} ${valid} PARENT_SCOPE)
endfunction()

# Contract targets exposed to runtime modules are declarations, not an escape
# hatch for implementation code.  Only INTERFACE targets are accepted, plus
# the single SDK runtime explicitly marked by the host.  The complete
# transitive link interface is inspected so an otherwise empty facade cannot
# smuggle a static/object/business library into the module image.
function(tye_validate_runtime_module_contract_target target visited_targets
         output_valid output_error)
    set(valid TRUE)
    set(error "")
    if(NOT TARGET "${target}")
        set(valid FALSE)
        set(error
            "Runtime module contract target does not exist: ${target}")
    else()
        tye_canonical_target_name("${target}" canonical_target)
        list(FIND visited_targets "${canonical_target}" visited_index)
        if(NOT visited_index EQUAL -1)
            set(${output_valid} TRUE PARENT_SCOPE)
            set(${output_error} "" PARENT_SCOPE)
            return()
        endif()
        list(APPEND visited_targets "${canonical_target}")

        get_target_property(contract_type "${canonical_target}" TYPE)
        get_target_property(approved_sdk "${canonical_target}"
            TYE_RUNTIME_MODULE_APPROVED_SDK_LIBRARY)
        if(NOT contract_type STREQUAL "INTERFACE_LIBRARY" AND
           NOT approved_sdk)
            set(valid FALSE)
            set(error
                "Runtime module contract '${target}' must be an INTERFACE library; static, object, shared, and module libraries are implementation dependencies.")
        endif()

        if(valid)
            get_target_property(interface_sources "${canonical_target}"
                INTERFACE_SOURCES)
            if(NOT interface_sources STREQUAL "interface_sources-NOTFOUND" AND
               NOT interface_sources STREQUAL "")
                set(valid FALSE)
                set(error
                    "Runtime module contract '${target}' injects implementation sources through INTERFACE_SOURCES.")
            endif()
        endif()

        if(valid)
            get_target_property(interface_links "${canonical_target}"
                INTERFACE_LINK_LIBRARIES)
            if(interface_links STREQUAL "interface_links-NOTFOUND")
                set(interface_links)
            endif()
            foreach(interface_link IN LISTS interface_links)
                if(interface_link STREQUAL "" OR
                   interface_link STREQUAL "debug" OR
                   interface_link STREQUAL "optimized" OR
                   interface_link STREQUAL "general")
                    continue()
                endif()
                if(interface_link MATCHES "\\$<")
                    set(valid FALSE)
                    set(error
                        "Runtime module contract '${target}' has an uninspectable generator-expression dependency '${interface_link}'.")
                    break()
                endif()
                if(TARGET "${interface_link}")
                    tye_validate_runtime_module_contract_target(
                        "${interface_link}" "${visited_targets}"
                        nested_valid nested_error)
                    if(NOT nested_valid)
                        set(valid FALSE)
                        set(error
                            "Runtime module contract '${target}' has an invalid transitive dependency: ${nested_error}")
                        break()
                    endif()
                else()
                    tye_is_known_system_link_item(
                        "${interface_link}" system_link)
                    if(NOT system_link)
                        set(valid FALSE)
                        set(error
                            "Runtime module contract '${target}' links undeclared implementation item '${interface_link}'.")
                        break()
                    endif()
                endif()
            endforeach()
        endif()
    endif()
    set(${output_valid} ${valid} PARENT_SCOPE)
    set(${output_error} "${error}" PARENT_SCOPE)
endfunction()

function(tye_runtime_module_source_is_owned_or_allowed source module_root
         allowed_sources output_allowed)
    if(EXISTS "${source}")
        file(REAL_PATH "${source}" canonical_source)
    else()
        file(TO_CMAKE_PATH "${source}" canonical_source)
    endif()
    file(REAL_PATH "${module_root}" canonical_module_root)
    tye_path_is_same_or_under(
        "${canonical_source}" "${canonical_module_root}" source_in_module)
    list(FIND allowed_sources "${canonical_source}" source_explicitly_allowed)
    if(source_in_module OR NOT source_explicitly_allowed EQUAL -1)
        set(${output_allowed} TRUE PARENT_SCOPE)
    else()
        set(${output_allowed} FALSE PARENT_SCOPE)
    endif()
endfunction()

function(tye_validate_runtime_module_target_sources target module_root
         output_valid output_error allowed_sources)
    set(valid TRUE)
    set(error "")
    get_target_property(target_sources "${target}" SOURCES)
    if(NOT target_sources OR target_sources STREQUAL "target_sources-NOTFOUND")
        set(valid FALSE)
        set(error "Runtime module target '${target}' has no source list.")
    else()
        get_target_property(target_source_directory "${target}" SOURCE_DIR)
        if(target_source_directory STREQUAL
           "target_source_directory-NOTFOUND" OR
           target_source_directory STREQUAL "")
            set(target_source_directory "${CMAKE_CURRENT_SOURCE_DIR}")
        endif()
        file(REAL_PATH "${module_root}" canonical_module_root)
        set(has_module_entrypoint FALSE)
        foreach(target_source IN LISTS target_sources)
            if(target_source STREQUAL "" OR target_source MATCHES "\\$<")
                set(valid FALSE)
                set(error
                    "Runtime module target '${target}' uses an uninspectable generator-expression source '${target_source}'.")
                break()
            endif()
            if(IS_ABSOLUTE "${target_source}")
                set(absolute_target_source "${target_source}")
            else()
                get_filename_component(absolute_target_source
                    "${target_source}" ABSOLUTE
                    BASE_DIR "${target_source_directory}")
            endif()
            if(EXISTS "${absolute_target_source}")
                file(REAL_PATH "${absolute_target_source}"
                    canonical_target_source)
            else()
                file(TO_CMAKE_PATH "${absolute_target_source}"
                    canonical_target_source)
            endif()
            tye_runtime_module_source_is_owned_or_allowed(
                "${canonical_target_source}" "${canonical_module_root}"
                "${allowed_sources}" source_allowed)
            if(NOT source_allowed)
                set(valid FALSE)
                set(error
                    "Runtime module target '${target}' compiles a source outside its module root: ${absolute_target_source}")
                break()
            endif()
            if(canonical_target_source STREQUAL
               "${canonical_module_root}/module.cpp")
                set(has_module_entrypoint TRUE)
            endif()
        endforeach()
        if(valid AND NOT has_module_entrypoint)
            set(valid FALSE)
            set(error
                "Runtime module target '${target}' must compile '${canonical_module_root}/module.cpp'.")
        endif()
    endif()
    set(${output_valid} ${valid} PARENT_SCOPE)
    set(${output_error} "${error}" PARENT_SCOPE)
endfunction()

function(tye_validate_runtime_module_link_libraries target link_items
         allowed_contract_targets allowed_platform_targets
         allowed_platform_items output_valid output_error)
    set(valid TRUE)
    set(error "")
    set(link_index 0)
    list(LENGTH link_items link_count)
    while(link_index LESS link_count)
        list(GET link_items ${link_index} link_item)
        # CMake may retain these keywords in LINK_LIBRARIES for
        # configuration-specific entries.  They are not link dependencies.
        if(link_item STREQUAL "debug" OR link_item STREQUAL "optimized" OR
           link_item STREQUAL "general")
            math(EXPR link_index "${link_index} + 1")
            continue()
        endif()
        if(link_item STREQUAL "")
            math(EXPR link_index "${link_index} + 1")
            continue()
        endif()

        if(link_item MATCHES "\\$<")
            set(valid FALSE)
            set(error
                "Runtime module target '${target}' uses an uninspectable generator-expression link item '${link_item}'.")
            break()
        endif()

        if(TARGET "${link_item}")
            tye_canonical_target_name("${link_item}" canonical_link_target)
            list(FIND allowed_contract_targets "${link_item}" contract_match)
            if(contract_match EQUAL -1)
                list(FIND allowed_contract_targets
                    "${canonical_link_target}" contract_match)
            endif()
            list(FIND allowed_platform_targets "${link_item}" platform_match)
            if(platform_match EQUAL -1)
                list(FIND allowed_platform_targets
                    "${canonical_link_target}" platform_match)
            endif()
            if(contract_match EQUAL -1 AND platform_match EQUAL -1)
                # Threads::Threads is the CMake spelling of a platform/system
                # threading dependency on the supported generators.  It is
                # treated like the raw system names below rather than being
                # forced into every module's explicit platform list.
                tye_is_known_system_link_item("${link_item}" system_target)
                if(system_target)
                    set(platform_match 0)
                endif()
            endif()
            if(contract_match EQUAL -1 AND platform_match EQUAL -1)
                set(valid FALSE)
                set(error
                    "Runtime module target '${target}' links undeclared target '${link_item}'.")
                break()
            endif()
        else()
            set(item_allowed FALSE)
            list(FIND allowed_platform_items "${link_item}" platform_item_match)
            if(NOT platform_item_match EQUAL -1)
                set(item_allowed TRUE)
            else()
                get_filename_component(link_item_name "${link_item}" NAME)
                foreach(allowed_item IN LISTS allowed_platform_items)
                    get_filename_component(allowed_item_name "${allowed_item}" NAME)
                    if(NOT link_item_name STREQUAL "" AND
                       link_item_name STREQUAL allowed_item_name)
                        set(item_allowed TRUE)
                        break()
                    endif()
                endforeach()
            endif()
            if(NOT item_allowed)
                tye_is_known_system_link_item("${link_item}" system_item)
                if(system_item)
                    set(item_allowed TRUE)
                endif()
            endif()
            if(NOT item_allowed)
                set(valid FALSE)
                set(error
                    "Runtime module target '${target}' links undeclared library or flag '${link_item}'.")
                break()
            endif()
        endif()
        math(EXPR link_index "${link_index} + 1")
    endwhile()
    set(${output_valid} ${valid} PARENT_SCOPE)
    set(${output_error} "${error}" PARENT_SCOPE)
endfunction()

function(tye_check_runtime_module_directory
         module_directory expected_kind output_valid output_error)
    set(validation_error "")
    if(NOT expected_kind MATCHES "^(core|launcher|ordinary|infrastructure)$")
        set(validation_error
            "Unsupported runtime module root kind '${expected_kind}'.")
    elseif(NOT IS_DIRECTORY "${module_directory}")
        set(validation_error
            "Runtime module root is not a directory: ${module_directory}")
    elseif(NOT EXISTS "${module_directory}/module.json")
        set(validation_error
            "Runtime module root has no module.json: ${module_directory}")
    elseif(NOT EXISTS "${module_directory}/module.cpp")
        set(validation_error
            "Runtime module root has no module.cpp: ${module_directory}")
    else()
        tye_read_runtime_module_manifest(
            "${module_directory}/module.json" manifest_valid manifest_kind
            manifest_binary manifest_error)
        if(NOT manifest_valid)
            set(validation_error "${manifest_error}")
        elseif(NOT manifest_kind STREQUAL expected_kind)
            set(validation_error
                "Runtime module kind '${manifest_kind}' does not match '${expected_kind}' root: ${module_directory}")
        endif()
    endif()

    if(validation_error STREQUAL "")
        set(${output_valid} TRUE PARENT_SCOPE)
    else()
        set(${output_valid} FALSE PARENT_SCOPE)
    endif()
    set(${output_error} "${validation_error}" PARENT_SCOPE)
endfunction()

function(tye_validate_runtime_module_tree tree_root expected_kind)
    if(NOT EXISTS "${tree_root}")
        return()
    endif()
    if(CMAKE_SCRIPT_MODE_FILE)
        file(GLOB module_entries
            LIST_DIRECTORIES TRUE "${tree_root}/*")
    else()
        file(GLOB module_entries CONFIGURE_DEPENDS
            LIST_DIRECTORIES TRUE "${tree_root}/*")
    endif()
    foreach(module_directory IN LISTS module_entries)
        if(NOT IS_DIRECTORY "${module_directory}")
            continue()
        endif()
        tye_check_runtime_module_directory(
            "${module_directory}" "${expected_kind}"
            module_valid module_error)
        if(NOT module_valid)
            message(FATAL_ERROR "${module_error}")
        endif()
    endforeach()
endfunction()

function(tye_runtime_module_root_kind module_directory output_kind)
    set(found_kind "")
    if(EXISTS "${module_directory}")
        file(REAL_PATH "${module_directory}" canonical_module)
        get_filename_component(_package_runtime "${canonical_module}" DIRECTORY)
        get_filename_component(_package_root "${_package_runtime}" DIRECTORY)
        get_filename_component(_package_parent "${_package_root}" DIRECTORY)
        get_filename_component(_runtime_name "${_package_runtime}" NAME)
        if(_runtime_name STREQUAL "Runtime" AND _package_parent STREQUAL "${CMAKE_SOURCE_DIR}/packages" AND EXISTS "${_package_root}/plugin.json")
            set(found_kind ordinary)
        endif()
        foreach(candidate_kind IN ITEMS core launcher ordinary)
            set(candidate_root "${CMAKE_SOURCE_DIR}/modules/${candidate_kind}")
            if(NOT EXISTS "${candidate_root}")
                continue()
            endif()
            file(REAL_PATH "${candidate_root}" canonical_root)
            get_filename_component(module_parent "${canonical_module}" DIRECTORY)
            if(module_parent STREQUAL canonical_root)
                set(found_kind "${candidate_kind}")
            endif()
        endforeach()
    endif()
    set(${output_kind} "${found_kind}" PARENT_SCOPE)
endfunction()

function(tye_runtime_module_target_output_name target output_name)
    get_target_property(target_name "${target}" OUTPUT_NAME)
    if(target_name STREQUAL "target_name-NOTFOUND" OR target_name STREQUAL "")
        set(target_name "${target}")
    endif()
    get_target_property(prefix "${target}" PREFIX)
    if(prefix STREQUAL "prefix-NOTFOUND")
        set(prefix "${CMAKE_SHARED_LIBRARY_PREFIX}")
    endif()
    get_target_property(suffix "${target}" SUFFIX)
    if(suffix STREQUAL "suffix-NOTFOUND")
        set(suffix "${CMAKE_SHARED_LIBRARY_SUFFIX}")
    endif()
    set(${output_name} "${prefix}${target_name}${suffix}" PARENT_SCOPE)
endfunction()

function(tye_register_runtime_module target module_directory expected_kind)
    get_property(registry_finalized GLOBAL PROPERTY
        TYE_RUNTIME_MODULE_REGISTRY_FINALIZED)
    if(registry_finalized)
        message(FATAL_ERROR
            "Runtime module registration is not allowed after the registry has been finalized: ${target}")
    endif()
    set(options)
    set(one_value_args PUBLIC_INCLUDE_ROOT BUILD_PUBLIC_INCLUDE_ROOT MANIFEST
        BINARY_OUTPUT_RELATIVE_PATH)
    set(multi_value_args ALLOWED_INCLUDE_ROOTS ALLOWED_EXTERNAL_CONTRACTS
        ALLOWED_PLATFORM_LIBRARIES ALLOWED_SOURCE_FILES)
    cmake_parse_arguments(REG "${options}" "${one_value_args}"
        "${multi_value_args}" ${ARGN})

    if(NOT TARGET "${target}")
        message(FATAL_ERROR
            "Runtime module target '${target}' must exist before registration.")
    endif()
    get_target_property(target_type "${target}" TYPE)
    if(NOT target_type STREQUAL "SHARED_LIBRARY")
        message(FATAL_ERROR
            "Runtime module target '${target}' must be a shared library.")
    endif()
    if(expected_kind STREQUAL "infrastructure")
        message(FATAL_ERROR
            "Infrastructure modules use a dedicated host and cannot be registered as runtime modules: ${module_directory}")
    endif()
    if(NOT expected_kind MATCHES "^(core|launcher|ordinary)$")
        message(FATAL_ERROR "Unsupported runtime module kind '${expected_kind}'.")
    endif()
    get_target_property(declared_target_kind "${target}" TYE_RUNTIME_MODULE_KIND)
    if(NOT declared_target_kind STREQUAL "declared_target_kind-NOTFOUND" AND
       NOT declared_target_kind STREQUAL "" AND
       NOT declared_target_kind STREQUAL expected_kind)
        message(FATAL_ERROR
            "Runtime module target '${target}' declares kind '${declared_target_kind}', expected '${expected_kind}'.")
    endif()
    set_target_properties("${target}" PROPERTIES
        TYE_RUNTIME_MODULE_KIND "${expected_kind}")

    tye_runtime_module_root_kind("${module_directory}" actual_root_kind)
    if(NOT actual_root_kind STREQUAL expected_kind)
        message(FATAL_ERROR
            "Runtime module directory must be a direct child of the '${expected_kind}_modules' root: ${module_directory}")
    endif()

    if(REG_MANIFEST)
        set(manifest_path "${REG_MANIFEST}")
    else()
        set(manifest_path "${module_directory}/module.json")
    endif()
    tye_check_runtime_module_directory(
        "${module_directory}" "${expected_kind}"
        directory_valid directory_error)
    if(NOT directory_valid)
        message(FATAL_ERROR "${directory_error}")
    endif()
    if(NOT EXISTS "${manifest_path}")
        message(FATAL_ERROR "Runtime module manifest does not exist: ${manifest_path}")
    endif()
    tye_read_runtime_module_manifest(
        "${manifest_path}" manifest_valid manifest_kind manifest_binary manifest_error)
    if(NOT manifest_valid)
        message(FATAL_ERROR "${manifest_error}")
    endif()
    if(NOT manifest_kind STREQUAL expected_kind)
        message(FATAL_ERROR
            "Runtime module manifest kind '${manifest_kind}' does not match '${expected_kind}'.")
    endif()

    if(REG_PUBLIC_INCLUDE_ROOT)
        set(public_include_root "${REG_PUBLIC_INCLUDE_ROOT}")
    else()
        set(public_include_root "${module_directory}/include")
    endif()
    if(NOT IS_DIRECTORY "${public_include_root}")
        message(FATAL_ERROR
            "Runtime module has no sole public include facade: ${public_include_root}")
    endif()
    file(GLOB_RECURSE public_headers LIST_DIRECTORIES FALSE
        "${public_include_root}/*.h" "${public_include_root}/*.hh"
        "${public_include_root}/*.hpp" "${public_include_root}/*.hxx"
        "${public_include_root}/*.inl" "${public_include_root}/*.ipp"
        "${public_include_root}/*.tpp")
    if(NOT public_headers)
        message(FATAL_ERROR
            "Runtime module include facade contains no public header: ${public_include_root}")
    endif()

    file(REAL_PATH "${module_directory}" canonical_module_directory)
    file(REAL_PATH "${manifest_path}" canonical_manifest_path)
    file(REAL_PATH "${public_include_root}" canonical_public_include_root)
    if(NOT canonical_manifest_path STREQUAL
       "${canonical_module_directory}/module.json")
        message(FATAL_ERROR
            "Runtime module manifest must be the module root's module.json: ${manifest_path}")
    endif()
    set(expected_public_include_root "${canonical_module_directory}/include")
    if(NOT canonical_public_include_root STREQUAL expected_public_include_root)
        message(FATAL_ERROR
            "Runtime module public include facade must remain inside its module root: ${public_include_root}")
    endif()
    tye_validate_runtime_module_public_facade(
        "${canonical_public_include_root}" facade_valid facade_error)
    if(NOT facade_valid)
        message(FATAL_ERROR "${facade_error}")
    endif()
    if(REG_BUILD_PUBLIC_INCLUDE_ROOT)
        set(build_public_include_root "${REG_BUILD_PUBLIC_INCLUDE_ROOT}")
    else()
        set(build_public_include_root "${public_include_root}")
    endif()
    if(NOT IS_DIRECTORY "${build_public_include_root}")
        message(FATAL_ERROR
            "Runtime module build public include facade does not exist: ${build_public_include_root}")
    endif()
    file(REAL_PATH "${build_public_include_root}"
        canonical_build_public_include_root)
    set(canonical_allowed_include_roots)
    foreach(allowed_include_root IN LISTS REG_ALLOWED_INCLUDE_ROOTS)
        if(allowed_include_root STREQUAL "" OR
           NOT IS_DIRECTORY "${allowed_include_root}")
            message(FATAL_ERROR
                "Runtime module allowed include root is not an existing directory: ${allowed_include_root}")
        endif()
        file(REAL_PATH "${allowed_include_root}"
            canonical_allowed_include_root)
        list(APPEND canonical_allowed_include_roots
            "${canonical_allowed_include_root}")
    endforeach()
    list(REMOVE_DUPLICATES canonical_allowed_include_roots)
    set(canonical_allowed_source_files)
    foreach(allowed_source IN LISTS REG_ALLOWED_SOURCE_FILES)
        if(NOT IS_ABSOLUTE "${allowed_source}" OR
           NOT EXISTS "${allowed_source}" OR
           IS_DIRECTORY "${allowed_source}")
            message(FATAL_ERROR
                "Runtime module allowed source must be an existing absolute file: ${allowed_source}")
        endif()
        file(REAL_PATH "${allowed_source}" canonical_allowed_source)
        list(APPEND canonical_allowed_source_files "${canonical_allowed_source}")
    endforeach()
    list(REMOVE_DUPLICATES canonical_allowed_source_files)
    foreach(allowed_contract IN LISTS REG_ALLOWED_EXTERNAL_CONTRACTS)
        tye_validate_runtime_module_contract_target(
            "${allowed_contract}" "" contract_valid contract_error)
        if(NOT contract_valid)
            message(FATAL_ERROR "${contract_error}")
        endif()
    endforeach()
    set(resolved_platform_libraries)
    set(resolved_platform_targets)
    set(resolved_platform_link_items)
    set(resolved_contract_targets)
    foreach(allowed_contract IN LISTS REG_ALLOWED_EXTERNAL_CONTRACTS)
        tye_canonical_target_name("${allowed_contract}" canonical_contract)
        list(APPEND resolved_contract_targets
            "${allowed_contract}" "${canonical_contract}")
    endforeach()
    list(REMOVE_DUPLICATES resolved_contract_targets)
    foreach(allowed_platform IN LISTS REG_ALLOWED_PLATFORM_LIBRARIES)
        if(allowed_platform STREQUAL "" OR
           allowed_platform MATCHES "[\r\n\t]")
            message(FATAL_ERROR
                "Runtime module allowed platform dependency must be a non-empty path, name, or target: ${target}")
        endif()
        # A platform dependency is intentionally recorded as the exact
        # install-time path or basename emitted by the platform linker.  Do
        # not accept globbing or shell-style patterns in the registry.
        if(allowed_platform MATCHES "[*?]")
            message(FATAL_ERROR
                "Runtime module allowed platform dependency may not contain a wildcard: ${allowed_platform}")
        endif()
        if(TARGET "${allowed_platform}")
            set(platform_target "${allowed_platform}")
            tye_canonical_target_name("${platform_target}" platform_target)
            list(APPEND resolved_platform_targets
                "${allowed_platform}" "${platform_target}")
            get_target_property(platform_imported "${platform_target}" IMPORTED)
            get_target_property(platform_opt_in "${platform_target}"
                TYE_PLATFORM_LIBRARY)
            if(NOT platform_imported AND NOT platform_opt_in)
                message(FATAL_ERROR
                    "Runtime module platform target '${allowed_platform}' must be imported or explicitly marked TYE_PLATFORM_LIBRARY; business DSOs cannot be approved implicitly.")
            endif()
            get_target_property(platform_type "${platform_target}" TYPE)
            set(platform_locations)
            if(platform_imported)
                get_target_property(platform_location "${platform_target}"
                    IMPORTED_LOCATION)
                if(NOT platform_location STREQUAL
                   "platform_location-NOTFOUND" AND
                   NOT platform_location STREQUAL "")
                    list(APPEND platform_locations "${platform_location}")
                endif()
                get_target_property(platform_configurations
                    "${platform_target}" IMPORTED_CONFIGURATIONS)
                if(platform_configurations STREQUAL
                   "platform_configurations-NOTFOUND")
                    set(platform_configurations)
                endif()
                list(APPEND platform_configurations
                    DEBUG RELEASE RELWITHDEBINFO MINSIZEREL)
                list(REMOVE_DUPLICATES platform_configurations)
                foreach(platform_configuration IN LISTS platform_configurations)
                    string(TOUPPER "${platform_configuration}"
                        platform_configuration_upper)
                    get_target_property(platform_config_location
                        "${platform_target}"
                        "IMPORTED_LOCATION_${platform_configuration_upper}")
                    if(NOT platform_config_location STREQUAL
                       "platform_config_location-NOTFOUND" AND
                       NOT platform_config_location STREQUAL "")
                        list(APPEND platform_locations
                            "${platform_config_location}")
                    endif()
                    get_target_property(platform_config_implib
                        "${platform_target}"
                        "IMPORTED_IMPLIB_${platform_configuration_upper}")
                    if(NOT platform_config_implib STREQUAL
                       "platform_config_implib-NOTFOUND" AND
                       NOT platform_config_implib STREQUAL "")
                        list(APPEND platform_locations
                            "${platform_config_implib}")
                    endif()
                endforeach()
                get_target_property(platform_implib "${platform_target}"
                    IMPORTED_IMPLIB)
                if(NOT platform_implib STREQUAL "platform_implib-NOTFOUND" AND
                   NOT platform_implib STREQUAL "")
                    list(APPEND platform_locations "${platform_implib}")
                endif()
            elseif(platform_type STREQUAL "SHARED_LIBRARY" OR
                   platform_type STREQUAL "MODULE_LIBRARY")
                tye_runtime_module_target_output_name(
                    "${platform_target}" platform_output_name)
                list(APPEND platform_locations "${platform_output_name}")
            elseif(platform_type STREQUAL "STATIC_LIBRARY" AND platform_opt_in)
                # Explicitly reviewed implementation archives (e.g. Jolt) are
                # linked into the owning DSO. Record the target for link checks;
                # there is no dynamic basename to grant to the DSO audit. Any
                # transitive dynamic dependencies remain subject to that audit.
                continue()
            endif()
            if(NOT platform_locations)
                message(FATAL_ERROR
                    "Runtime module platform target '${allowed_platform}' has no discoverable dynamic-library location; use ALLOWED_EXTERNAL_CONTRACTS for a pure interface contract or declare an exact platform library name.")
            endif()
            foreach(platform_location IN LISTS platform_locations)
                get_filename_component(platform_name
                    "${platform_location}" NAME)
                if(platform_name STREQUAL "")
                    message(FATAL_ERROR
                        "Runtime module platform target '${allowed_platform}' has an invalid dynamic-library location: ${platform_location}")
                endif()
                list(APPEND resolved_platform_libraries "${platform_name}")
            endforeach()
            # The target identity is needed for the link allowlist; the
            # basename above remains the representation used by the DSO audit.
        elseif(allowed_platform MATCHES "::")
            message(FATAL_ERROR
                "Runtime module allowed platform target does not exist: ${allowed_platform}")
        else()
            list(APPEND resolved_platform_libraries "${allowed_platform}")
            list(APPEND resolved_platform_link_items "${allowed_platform}")
        endif()
    endforeach()
    list(REMOVE_DUPLICATES resolved_platform_libraries)
    list(APPEND resolved_platform_link_items ${resolved_platform_libraries})
    list(REMOVE_DUPLICATES resolved_platform_targets)
    list(REMOVE_DUPLICATES resolved_platform_link_items)

    get_target_property(direct_link_items "${target}" LINK_LIBRARIES)
    if(direct_link_items STREQUAL "direct_link_items-NOTFOUND")
        set(direct_link_items)
    endif()
    tye_validate_runtime_module_link_libraries(
        "${target}" "${direct_link_items}" "${resolved_contract_targets}"
        "${resolved_platform_targets}" "${resolved_platform_link_items}"
        direct_links_valid direct_links_error)
    if(NOT direct_links_valid)
        message(FATAL_ERROR "${direct_links_error}")
    endif()

    get_property(registry_count GLOBAL PROPERTY TYE_RUNTIME_MODULE_REGISTRY_COUNT)
    if(NOT registry_count)
        set(registry_count 0)
    endif()
    math(EXPR registry_index "${registry_count} + 1")
    # A target and a module root can each be registered only once. Checking
    # here gives a local deterministic error before the final tree audit.
    if(registry_count GREATER 0)
        foreach(existing_index RANGE 1 ${registry_count})
            get_property(existing_target GLOBAL PROPERTY
                TYE_RUNTIME_MODULE_${existing_index}_TARGET)
            get_property(existing_root GLOBAL PROPERTY
                TYE_RUNTIME_MODULE_${existing_index}_ROOT)
            if(existing_target STREQUAL target)
                message(FATAL_ERROR
                    "Runtime module target '${target}' is registered more than once.")
            endif()
            if(existing_root STREQUAL canonical_module_directory)
                message(FATAL_ERROR
                    "Runtime module directory is registered more than once: ${module_directory}")
            endif()
        endforeach()
    endif()

    tye_runtime_module_target_output_name("${target}" target_binary_name)
    if(REG_BINARY_OUTPUT_RELATIVE_PATH)
        set(expected_binary_path "${REG_BINARY_OUTPUT_RELATIVE_PATH}")
    else()
        set(expected_binary_path "${target_binary_name}")
    endif()
    tye_validate_runtime_module_binary_path(
        "${expected_binary_path}" expected_binary_path_valid)
    if(NOT expected_binary_path_valid)
        message(FATAL_ERROR
            "Runtime module target output path is not a valid relative path: ${expected_binary_path}")
    endif()
    if(NOT manifest_binary STREQUAL expected_binary_path)
        message(FATAL_ERROR
            "Runtime module target '${target}' output path is '${expected_binary_path}' but module.json binary is '${manifest_binary}'.")
    endif()

    set_property(GLOBAL PROPERTY TYE_RUNTIME_MODULE_REGISTRY_COUNT
        "${registry_index}")
    set_property(GLOBAL PROPERTY TYE_RUNTIME_MODULE_${registry_index}_TARGET
        "${target}")
    set_property(GLOBAL PROPERTY TYE_RUNTIME_MODULE_${registry_index}_ROOT
        "${canonical_module_directory}")
    set_property(GLOBAL PROPERTY TYE_RUNTIME_MODULE_${registry_index}_MANIFEST
        "${canonical_manifest_path}")
    set_property(GLOBAL PROPERTY TYE_RUNTIME_MODULE_${registry_index}_KIND
        "${expected_kind}")
    set_property(GLOBAL PROPERTY TYE_RUNTIME_MODULE_${registry_index}_PUBLIC_ROOT
        "${canonical_public_include_root}")
    set_property(GLOBAL PROPERTY TYE_RUNTIME_MODULE_${registry_index}_BUILD_PUBLIC_ROOT
        "${canonical_build_public_include_root}")
    set_property(GLOBAL PROPERTY TYE_RUNTIME_MODULE_${registry_index}_BINARY
        "${manifest_binary}")
    set_property(GLOBAL PROPERTY TYE_RUNTIME_MODULE_${registry_index}_OUTPUT_RELATIVE
        "${expected_binary_path}")
    set_property(GLOBAL PROPERTY TYE_RUNTIME_MODULE_${registry_index}_ALLOWED_INCLUDE_ROOTS
        "${canonical_allowed_include_roots}")
    set_property(GLOBAL PROPERTY TYE_RUNTIME_MODULE_${registry_index}_ALLOWED_SOURCE_FILES
        "${canonical_allowed_source_files}")
    set_property(GLOBAL PROPERTY TYE_RUNTIME_MODULE_${registry_index}_ALLOWED_EXTERNAL_CONTRACTS
        "${REG_ALLOWED_EXTERNAL_CONTRACTS}")
    set_property(GLOBAL PROPERTY TYE_RUNTIME_MODULE_${registry_index}_ALLOWED_EXTERNAL_CONTRACT_TARGETS
        "${resolved_contract_targets}")
    set_property(GLOBAL PROPERTY TYE_RUNTIME_MODULE_${registry_index}_ALLOWED_PLATFORM_LIBRARIES
        "${resolved_platform_libraries}")
    set_property(GLOBAL PROPERTY TYE_RUNTIME_MODULE_${registry_index}_ALLOWED_PLATFORM_TARGETS
        "${resolved_platform_targets}")
    set_property(GLOBAL PROPERTY TYE_RUNTIME_MODULE_${registry_index}_ALLOWED_PLATFORM_LINK_ITEMS
        "${resolved_platform_link_items}")
    set_target_properties("${target}" PROPERTIES
        TYE_RUNTIME_MODULE_BINARY "${manifest_binary}")
endfunction()

function(tye_write_runtime_module_registry output_file)
    get_property(registry_count GLOBAL PROPERTY TYE_RUNTIME_MODULE_REGISTRY_COUNT)
    if(NOT registry_count)
        set(registry_count 0)
    endif()
    file(WRITE "${output_file}"
        "# Generated runtime-module registry. Do not edit.\n"
        "set(TYE_RUNTIME_MODULE_REGISTRY_COUNT ${registry_count})\n")
    if(registry_count GREATER 0)
        foreach(index RANGE 1 ${registry_count})
            foreach(field IN ITEMS TARGET ROOT MANIFEST KIND PUBLIC_ROOT
                    BUILD_PUBLIC_ROOT BINARY OUTPUT_RELATIVE ALLOWED_INCLUDE_ROOTS
                    ALLOWED_EXTERNAL_CONTRACTS ALLOWED_EXTERNAL_CONTRACT_TARGETS
                    ALLOWED_PLATFORM_LIBRARIES ALLOWED_PLATFORM_TARGETS
                    ALLOWED_PLATFORM_LINK_ITEMS)
                get_property(value GLOBAL PROPERTY
                    TYE_RUNTIME_MODULE_${index}_${field})
                # Bracket quoting keeps semicolon-separated lists and paths
                # containing spaces intact when included by script mode.
                file(APPEND "${output_file}"
                    "set(TYE_RUNTIME_MODULE_${index}_${field} [==[${value}]==])\n")
            endforeach()
            get_property(target GLOBAL PROPERTY
                TYE_RUNTIME_MODULE_${index}_TARGET)
            get_target_property(target_sources "${target}" SOURCES)
            get_target_property(target_source_directory "${target}" SOURCE_DIR)
            if(NOT target_sources OR target_sources STREQUAL
               "target_sources-NOTFOUND" OR
               target_source_directory STREQUAL
               "target_source_directory-NOTFOUND")
                message(FATAL_ERROR
                    "Runtime module target '${target}' has no inspectable source list.")
            endif()
            set(active_sources)
            foreach(target_source IN LISTS target_sources)
                if(target_source STREQUAL "" OR target_source MATCHES "\\$<")
                    message(FATAL_ERROR
                        "Runtime module target '${target}' uses an uninspectable source '${target_source}'.")
                endif()
                if(IS_ABSOLUTE "${target_source}")
                    set(absolute_source "${target_source}")
                else()
                    get_filename_component(absolute_source "${target_source}"
                        ABSOLUTE BASE_DIR "${target_source_directory}")
                endif()
                if(EXISTS "${absolute_source}")
                    file(REAL_PATH "${absolute_source}" absolute_source)
                endif()
                list(APPEND active_sources "${absolute_source}")
            endforeach()
            list(REMOVE_DUPLICATES active_sources)
            file(APPEND "${output_file}"
                "set(TYE_RUNTIME_MODULE_${index}_ACTIVE_SOURCE_FILES [==[${active_sources}]==])\n")
        endforeach()
    endif()
endfunction()

# CMake does not expose a useful global target list through the normal target
# properties.  Walk the processed directory tree so the bidirectional audit
# can also catch a shared target which compiles a module entry point but was
# never registered.  The walk is intentionally kept local to configure mode;
# script-mode fixtures only need the registry metadata checks below.
function(tye_collect_runtime_directory_targets directory output_targets)
    set(collected)
    if(IS_DIRECTORY "${directory}")
        get_property(directory_targets DIRECTORY "${directory}"
            PROPERTY BUILDSYSTEM_TARGETS)
        if(directory_targets)
            list(APPEND collected ${directory_targets})
        endif()
        get_property(subdirectories DIRECTORY "${directory}"
            PROPERTY SUBDIRECTORIES)
        foreach(subdirectory IN LISTS subdirectories)
            tye_collect_runtime_directory_targets(
                "${subdirectory}" nested_targets)
            list(APPEND collected ${nested_targets})
        endforeach()
    endif()
    list(REMOVE_DUPLICATES collected)
    set(${output_targets} "${collected}" PARENT_SCOPE)
endfunction()

function(tye_validate_runtime_module_registry)
    get_property(registry_count GLOBAL PROPERTY TYE_RUNTIME_MODULE_REGISTRY_COUNT)
    if(NOT registry_count)
        set(registry_count 0)
    endif()

    # Discover every direct child of the three runtime-module roots. Empty
    # roots are valid; an existing module directory must be registered exactly
    # once, while an orphan target is rejected below.
    set(discovered_roots)
    set(discovered_kinds)
    file(GLOB _package_runtime_manifests CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/packages/*/Runtime/*/module.json")
    foreach(_package_manifest IN LISTS _package_runtime_manifests)
        get_filename_component(_package_module "${_package_manifest}" DIRECTORY)
        tye_runtime_module_root_kind("${_package_module}" _package_kind)
        if(NOT _package_kind STREQUAL "ordinary")
            message(FATAL_ERROR "Runtime package providers need their owning plugin.json: ${_package_manifest}")
        endif()
        list(APPEND discovered_roots "${_package_module}")
        list(APPEND discovered_kinds ordinary)
    endforeach()
    foreach(root_kind IN ITEMS core launcher ordinary)
        set(root_directory "${CMAKE_SOURCE_DIR}/modules/${root_kind}")
        if(NOT EXISTS "${root_directory}")
            continue()
        endif()
        file(GLOB children LIST_DIRECTORIES TRUE "${root_directory}/*")
        foreach(child IN LISTS children)
            if(NOT IS_DIRECTORY "${child}")
                continue()
            endif()
            file(REAL_PATH "${child}" canonical_child)
            list(FIND discovered_roots "${canonical_child}" duplicate_child)
            if(NOT duplicate_child EQUAL -1)
                message(FATAL_ERROR
                    "The same physical runtime module directory is exposed by more than one approved root: ${canonical_child}")
            endif()
            list(APPEND discovered_roots "${canonical_child}")
            list(APPEND discovered_kinds "${root_kind}")
        endforeach()
    endforeach()

    # A manifest hidden below a module directory would otherwise never be
    # visited by the direct-child audit and could carry an unregistered DSO.
    # Runtime module roots are deliberately flat: every module.json must live
    # directly below one approved root.
    foreach(root_kind IN ITEMS core launcher ordinary)
        set(root_directory "${CMAKE_SOURCE_DIR}/modules/${root_kind}")
        if(NOT IS_DIRECTORY "${root_directory}")
            continue()
        endif()
        file(GLOB_RECURSE nested_manifests LIST_DIRECTORIES FALSE
            "${root_directory}/*/module.json")
        foreach(nested_manifest IN LISTS nested_manifests)
            get_filename_component(nested_parent "${nested_manifest}" DIRECTORY)
            file(REAL_PATH "${nested_parent}" canonical_nested_parent)
            list(FIND discovered_roots "${canonical_nested_parent}" direct_index)
            if(direct_index EQUAL -1)
                message(FATAL_ERROR
                    "Runtime module manifest must be directly below an approved module root: ${nested_manifest}")
            endif()
        endforeach()
    endforeach()

    list(LENGTH discovered_roots discovered_count)
    if(discovered_count GREATER 0)
        math(EXPR discovered_last "${discovered_count} - 1")
        foreach(discovered_index RANGE 0 ${discovered_last})
            list(GET discovered_roots ${discovered_index} discovered_root)
            list(GET discovered_kinds ${discovered_index} discovered_kind)
            set(matches 0)
            if(registry_count GREATER 0)
                foreach(index RANGE 1 ${registry_count})
                    get_property(registered_root GLOBAL PROPERTY
                        TYE_RUNTIME_MODULE_${index}_ROOT)
                    if(registered_root STREQUAL discovered_root)
                        math(EXPR matches "${matches} + 1")
                    endif()
                endforeach()
            endif()
            if(NOT matches EQUAL 1)
                message(FATAL_ERROR
                    "Runtime module directory '${discovered_root}' must correspond to exactly one registered DSO target (found ${matches}).")
            endif()
        endforeach()
    endif()

    set(seen_targets)
    set(seen_roots)
    if(registry_count GREATER 0)
        foreach(index RANGE 1 ${registry_count})
            get_property(target GLOBAL PROPERTY
                TYE_RUNTIME_MODULE_${index}_TARGET)
            get_property(root GLOBAL PROPERTY
                TYE_RUNTIME_MODULE_${index}_ROOT)
            get_property(kind GLOBAL PROPERTY
                TYE_RUNTIME_MODULE_${index}_KIND)
            get_property(manifest GLOBAL PROPERTY
                TYE_RUNTIME_MODULE_${index}_MANIFEST)
            get_property(binary GLOBAL PROPERTY
                TYE_RUNTIME_MODULE_${index}_BINARY)
            get_property(output_relative GLOBAL PROPERTY
                TYE_RUNTIME_MODULE_${index}_OUTPUT_RELATIVE)
            get_property(allowed_platform_libraries GLOBAL PROPERTY
                TYE_RUNTIME_MODULE_${index}_ALLOWED_PLATFORM_LIBRARIES)
            get_property(allowed_source_files GLOBAL PROPERTY
                TYE_RUNTIME_MODULE_${index}_ALLOWED_SOURCE_FILES)
            if(NOT TARGET "${target}")
                message(FATAL_ERROR
                    "Runtime module registry target does not exist: ${target}")
            endif()
            get_target_property(target_type "${target}" TYPE)
            if(NOT target_type STREQUAL "SHARED_LIBRARY")
                message(FATAL_ERROR
                    "Runtime module registry target '${target}' is not a runtime DSO.")
            endif()
            tye_validate_runtime_module_target_sources(
                "${target}" "${root}" target_sources_valid
                target_sources_error "${allowed_source_files}")
            if(NOT target_sources_valid)
                message(FATAL_ERROR "${target_sources_error}")
            endif()
            list(FIND seen_targets "${target}" target_seen)
            if(NOT target_seen EQUAL -1)
                message(FATAL_ERROR
                    "Runtime module target '${target}' is registered more than once.")
            endif()
            list(APPEND seen_targets "${target}")
            list(FIND seen_roots "${root}" root_seen)
            if(NOT root_seen EQUAL -1)
                message(FATAL_ERROR
                    "Runtime module directory '${root}' is registered more than once.")
            endif()
            list(APPEND seen_roots "${root}")
            if(NOT kind MATCHES "^(core|launcher|ordinary)$")
                message(FATAL_ERROR
                    "Runtime module registry contains unsupported kind '${kind}'.")
            endif()
            get_target_property(declared_target_kind "${target}"
                TYE_RUNTIME_MODULE_KIND)
            if(NOT declared_target_kind STREQUAL kind)
                message(FATAL_ERROR
                    "Runtime module target '${target}' kind does not match registry kind '${kind}'.")
            endif()
            tye_runtime_module_root_kind("${root}" actual_root_kind)
            if(NOT actual_root_kind STREQUAL kind)
                message(FATAL_ERROR
                    "Runtime module registry root '${root}' is not under the '${kind}_modules' root.")
            endif()
            tye_check_runtime_module_directory(
                "${root}" "${kind}" directory_valid directory_error)
            if(NOT directory_valid)
                message(FATAL_ERROR "${directory_error}")
            endif()
            tye_read_runtime_module_manifest(
                "${manifest}" manifest_valid manifest_kind manifest_binary manifest_error)
            if(NOT manifest_valid)
                message(FATAL_ERROR "${manifest_error}")
            endif()
            if(NOT manifest_binary STREQUAL binary OR
               NOT manifest_kind STREQUAL kind)
                message(FATAL_ERROR
                    "Runtime module registry metadata disagrees with ${manifest}.")
            endif()
            get_property(public_root GLOBAL PROPERTY
                TYE_RUNTIME_MODULE_${index}_PUBLIC_ROOT)
            if(NOT IS_DIRECTORY "${public_root}")
                message(FATAL_ERROR
                    "Runtime module public include root does not exist: ${public_root}")
            endif()
            file(REAL_PATH "${public_root}" canonical_public_root)
            if(NOT canonical_public_root STREQUAL "${root}/include")
                message(FATAL_ERROR
                    "Runtime module public include root escapes its module root: ${public_root}")
            endif()
            tye_validate_runtime_module_public_facade(
                "${canonical_public_root}" facade_valid facade_error)
            if(NOT facade_valid)
                message(FATAL_ERROR "${facade_error}")
            endif()
            tye_runtime_module_target_output_name(
                "${target}" target_binary_name)
            if(output_relative STREQUAL "")
                set(output_relative "${target_binary_name}")
            endif()
            tye_validate_runtime_module_binary_path(
                "${output_relative}" output_relative_valid)
            if(NOT output_relative_valid)
                message(FATAL_ERROR
                    "Runtime module registry output path is not a valid relative path: ${output_relative}")
            endif()
            if(NOT binary STREQUAL output_relative)
                message(FATAL_ERROR
                    "Runtime module target '${target}' output path '${output_relative}' does not match '${binary}'.")
            endif()
            get_target_property(declared_target_binary "${target}"
                TYE_RUNTIME_MODULE_BINARY)
            if(NOT declared_target_binary STREQUAL binary)
                message(FATAL_ERROR
                    "Runtime module target '${target}' binary identity does not match '${binary}'.")
            endif()
            get_target_property(direct_link_items "${target}" LINK_LIBRARIES)
            if(direct_link_items STREQUAL "direct_link_items-NOTFOUND")
                set(direct_link_items)
            endif()
            get_property(allowed_contract_targets GLOBAL PROPERTY
                TYE_RUNTIME_MODULE_${index}_ALLOWED_EXTERNAL_CONTRACT_TARGETS)
            if(allowed_contract_targets STREQUAL
               "allowed_contract_targets-NOTFOUND")
                set(allowed_contract_targets)
            endif()
            foreach(allowed_contract_target IN LISTS allowed_contract_targets)
                tye_validate_runtime_module_contract_target(
                    "${allowed_contract_target}" "" contract_valid
                    contract_error)
                if(NOT contract_valid)
                    message(FATAL_ERROR "${contract_error}")
                endif()
            endforeach()
            get_property(allowed_platform_targets GLOBAL PROPERTY
                TYE_RUNTIME_MODULE_${index}_ALLOWED_PLATFORM_TARGETS)
            if(allowed_platform_targets STREQUAL
               "allowed_platform_targets-NOTFOUND")
                set(allowed_platform_targets)
            endif()
            get_property(allowed_platform_items GLOBAL PROPERTY
                TYE_RUNTIME_MODULE_${index}_ALLOWED_PLATFORM_LINK_ITEMS)
            if(allowed_platform_items STREQUAL
               "allowed_platform_items-NOTFOUND")
                set(allowed_platform_items)
            endif()
            tye_validate_runtime_module_link_libraries(
                "${target}" "${direct_link_items}"
                "${allowed_contract_targets}" "${allowed_platform_targets}"
                "${allowed_platform_items}" direct_links_valid direct_links_error)
            if(NOT direct_links_valid)
                message(FATAL_ERROR "${direct_links_error}")
            endif()
            foreach(allowed_platform IN LISTS allowed_platform_libraries)
                if(allowed_platform STREQUAL "" OR
                   allowed_platform MATCHES "[\r\n\t]" OR
                   allowed_platform MATCHES "[*?]")
                    message(FATAL_ERROR
                        "Runtime module registry contains an invalid allowed platform dependency '${allowed_platform}'.")
                endif()
            endforeach()
        endforeach()
    endif()

    # Perform the reverse half of the registry check.  Any shared target that
    # compiles an approved module's physical entry point is a runtime DSO by
    # construction and must appear exactly once in the registry.  This catches
    # an accidentally duplicated or forgotten target even when the directory
    # itself has one valid registration.
    if(NOT CMAKE_SCRIPT_MODE_FILE)
        tye_collect_runtime_directory_targets(
            "${CMAKE_SOURCE_DIR}" all_build_targets)
        foreach(candidate_target IN LISTS all_build_targets)
            if(NOT TARGET "${candidate_target}")
                continue()
            endif()
            get_target_property(candidate_type "${candidate_target}" TYPE)
            if(NOT candidate_type STREQUAL "SHARED_LIBRARY")
                continue()
            endif()
            get_target_property(candidate_sources "${candidate_target}" SOURCES)
            get_target_property(candidate_source_directory "${candidate_target}"
                SOURCE_DIR)
            if(candidate_source_directory STREQUAL
               "candidate_source_directory-NOTFOUND" OR
               candidate_source_directory STREQUAL "")
                set(candidate_source_directory "${CMAKE_SOURCE_DIR}")
            endif()
            set(candidate_module_root "")
            foreach(candidate_source IN LISTS candidate_sources)
                if(candidate_source MATCHES "^\\$<" OR
                   candidate_source STREQUAL "")
                    continue()
                endif()
                if(IS_ABSOLUTE "${candidate_source}")
                    set(candidate_absolute_source "${candidate_source}")
                else()
                    get_filename_component(candidate_absolute_source
                        "${candidate_source}" ABSOLUTE
                        BASE_DIR "${candidate_source_directory}")
                endif()
                if(EXISTS "${candidate_absolute_source}")
                    file(REAL_PATH "${candidate_absolute_source}"
                        candidate_canonical_source)
                else()
                    file(TO_CMAKE_PATH "${candidate_absolute_source}"
                        candidate_canonical_source)
                endif()
                foreach(discovered_root IN LISTS discovered_roots)
                    if(candidate_canonical_source STREQUAL
                       "${discovered_root}/module.cpp")
                        set(candidate_module_root "${discovered_root}")
                    endif()
                endforeach()
            endforeach()
            if(candidate_module_root STREQUAL "")
                continue()
            endif()
            set(candidate_matches 0)
            if(registry_count GREATER 0)
                foreach(index RANGE 1 ${registry_count})
                    get_property(registered_target GLOBAL PROPERTY
                        TYE_RUNTIME_MODULE_${index}_TARGET)
                    if(registered_target STREQUAL candidate_target)
                        math(EXPR candidate_matches
                            "${candidate_matches} + 1")
                    endif()
                endforeach()
            endif()
            if(NOT candidate_matches EQUAL 1)
                message(FATAL_ERROR
                    "Runtime module entry point '${candidate_module_root}/module.cpp' is compiled by target '${candidate_target}' but that target has ${candidate_matches} registry entries.")
            endif()
        endforeach()
    endif()
endfunction()
