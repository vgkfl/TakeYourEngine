foreach(required
        COMPILE_COMMANDS
        SOURCE_ROOT
        SDK_PREFIX
        CONTRACT_ROOT
        MODULE_SOURCE_ROOT
        SHARED_LIBRARY_SUFFIX
        NM
        OTOOL
        RUNTIME_LIBRARIES
        CATALOG_LIBRARIES
        IMPORTER_LIBRARY)
    if(NOT DEFINED ${required} OR "${${required}}" STREQUAL "")
        message(FATAL_ERROR "${required} is required")
    endif()
endforeach()

file(REAL_PATH "${SOURCE_ROOT}" source_root)
file(REAL_PATH "${SDK_PREFIX}" sdk_prefix)
file(REAL_PATH "${CONTRACT_ROOT}" contract_root)
file(READ "${COMPILE_COMMANDS}" compile_commands)

# Validate actual search roots per module, rather than treating all headers in
# the external test project as a shared public directory.
string(JSON command_count LENGTH "${compile_commands}")
math(EXPR command_last "${command_count} - 1")
foreach(index RANGE 0 ${command_last})
    string(JSON source GET "${compile_commands}" ${index} file)
    string(JSON command GET "${compile_commands}" ${index} command)
    set(owners)
    if(source MATCHES "/core_modules/Foundation/")
        set(owners core_modules/Foundation)
    elseif(source MATCHES "/modules/Ecs/")
        set(owners modules/Ecs resources)
    elseif(source MATCHES "/modules/Gameplay/")
        set(owners modules/Gameplay modules/Ecs core_modules/Foundation launcher_modules/AppKitLauncher)
        if(source MATCHES "/modules/Gameplay/LegacyNativeScene[.]cpp$")
            list(APPEND owners resources)
        endif()
    elseif(source MATCHES "/launcher_modules/AppKitLauncher/")
        set(owners launcher_modules/AppKitLauncher)
    elseif(source MATCHES "/modules/Fault/")
        set(owners)
    elseif(source MATCHES "/resources/")
        set(owners resources modules/Ecs)
    else()
        # Explicit local header/codec unit translation units only.
        set(owners core_modules/Foundation modules/Ecs modules/Gameplay launcher_modules/AppKitLauncher resources)
    endif()
    set(allowed "${sdk_prefix}/include")
    get_filename_component(module_build_root "${COMPILE_COMMANDS}" DIRECTORY)
    foreach(owner IN LISTS owners)
        get_filename_component(owner_name "${owner}" NAME)
        list(APPEND allowed "${module_build_root}/owned-headers/public-${owner_name}")
    endforeach()
    separate_arguments(arguments NATIVE_COMMAND "${command}")
    set(consume FALSE)
    foreach(argument IN LISTS arguments)
        set(path "")
        if(consume)
            set(path "${argument}")
            set(consume FALSE)
        elseif(argument STREQUAL "-I" OR argument STREQUAL "-isystem" OR argument STREQUAL "-iquote")
            set(consume TRUE)
        elseif(argument MATCHES "^-I(.+)$")
            set(path "${CMAKE_MATCH_1}")
        elseif(argument MATCHES "^-isystem(.+)$")
            set(path "${CMAKE_MATCH_1}")
        endif()
        if(NOT path STREQUAL "")
            file(REAL_PATH "${path}" canonical_path)
            list(FIND allowed "${canonical_path}" approved)
            if(approved EQUAL -1)
                message(FATAL_ERROR "Real module received undeclared classified header root: ${source}: ${path}")
            endif()
        endif()
    endforeach()
endforeach()

foreach(forbidden
        "${source_root}/engine/source/"
        "${source_root}/engine/sdk/"
        "${source_root}/include/coreOnly/"
        "${source_root}/build/")
    string(FIND "${compile_commands}" "${forbidden}" position)
    if(NOT position EQUAL -1)
        message(FATAL_ERROR
            "Real module compile commands expose a forbidden implementation root: ${forbidden}")
    endif()
endforeach()
string(FIND "${compile_commands}" "coreOnly" core_only)
if(NOT core_only EQUAL -1)
    message(FATAL_ERROR
        "Real module compile commands expose a coreOnly contract.")
endif()
string(FIND "${compile_commands}" "${sdk_prefix}/include" sdk_include)
string(FIND "${compile_commands}" "${module_build_root}/owned-headers/public-" contract_include)
if(sdk_include EQUAL -1 OR contract_include EQUAL -1)
    message(FATAL_ERROR
        "Real module compile commands do not use the relocated SDK and public contract roots.")
endif()
string(FIND "${compile_commands}" "prefix-a" stale_prefix)
if(NOT stale_prefix EQUAL -1)
    message(FATAL_ERROR
        "Real module compile commands retain the pre-relocation SDK prefix.")
endif()

set(module_manifests
    "core_modules/Foundation|tye_real_foundation_v1${SHARED_LIBRARY_SUFFIX}"
    "launcher_modules/AppKitLauncher|tye_real_appkit_launcher_v1${SHARED_LIBRARY_SUFFIX}"
    "modules/Ecs|tye_real_ecs_v1${SHARED_LIBRARY_SUFFIX}"
    "modules/Gameplay|tye_real_gameplay_v1${SHARED_LIBRARY_SUFFIX}"
    "modules/Fault|tye_real_fault_v1${SHARED_LIBRARY_SUFFIX}")
foreach(entry IN LISTS module_manifests)
    string(REPLACE "|" ";" fields "${entry}")
    list(GET fields 0 module_directory)
    list(GET fields 1 expected_binary)
    set(manifest "${MODULE_SOURCE_ROOT}/${module_directory}/module.json")
    if(NOT EXISTS "${manifest}")
        message(FATAL_ERROR "Real module manifest is missing: ${manifest}")
    endif()
    file(READ "${manifest}" manifest_text)
    string(FIND
        "${manifest_text}" "\"binary\": \"${expected_binary}\""
        binary_match)
    if(binary_match EQUAL -1)
        message(FATAL_ERROR
            "${manifest} does not name target output ${expected_binary}.")
    endif()
endforeach()

function(check_export library expected)
    execute_process(
        COMMAND "${NM}" -gU "${library}"
        RESULT_VARIABLE result
        OUTPUT_VARIABLE symbols
        ERROR_VARIABLE diagnostic)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "nm failed for ${library}: ${diagnostic}")
    endif()
    string(REGEX MATCHALL "TYE_[A-Za-z0-9_]+" exported "${symbols}")
    list(REMOVE_DUPLICATES exported)
    list(LENGTH exported export_count)
    if(NOT export_count EQUAL 1 OR NOT exported STREQUAL "${expected}")
        message(FATAL_ERROR
            "${library} exported ${exported}; expected only ${expected}.")
    endif()
endfunction()

foreach(library IN LISTS RUNTIME_LIBRARIES)
    check_export("${library}" "TYE_LoadModuleBootstrap_v1")
    execute_process(
        COMMAND "${OTOOL}" -L "${library}"
        RESULT_VARIABLE result
        OUTPUT_VARIABLE dependencies
        ERROR_VARIABLE diagnostic)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "otool failed for ${library}: ${diagnostic}")
    endif()
    get_filename_component(self_name "${library}" NAME)
    string(REPLACE "${self_name}" "" other_dependencies "${dependencies}")
    if(other_dependencies MATCHES
       "(tye_core|tye_runtime_control|tye_resource_manager|tye_scheduler|tye_executor|libtbb|tye_real_[A-Za-z0-9_]+\\.dylib)")
        message(FATAL_ERROR
            "Real runtime DSO links an implementation or business DSO: ${dependencies}")
    endif()
endforeach()

foreach(catalog IN LISTS CATALOG_LIBRARIES)
    check_export(
        "${catalog}" "TYE_GetResourceCatalogV1")
endforeach()
check_export(
    "${IMPORTER_LIBRARY}" "TYE_GetResourceImporterV1")

message(STATUS
    "Real modules use only relocated public contracts, approved platform libraries, and single exports.")
