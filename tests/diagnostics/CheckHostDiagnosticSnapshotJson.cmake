foreach(required IN ITEMS FIXTURE OUTPUT)
    if(NOT DEFINED ${required} OR "${${required}}" STREQUAL "")
        message(FATAL_ERROR "${required} is required")
    endif()
endforeach()

get_filename_component(output_directory "${OUTPUT}" DIRECTORY)
file(MAKE_DIRECTORY "${output_directory}")
execute_process(
    COMMAND "${FIXTURE}" "${OUTPUT}"
    RESULT_VARIABLE fixture_result
    OUTPUT_VARIABLE fixture_stdout
    ERROR_VARIABLE fixture_stderr)
if(NOT fixture_result EQUAL 0)
    message(FATAL_ERROR
        "Host diagnostic JSON fixture failed (${fixture_result}):\n"
        "${fixture_stdout}${fixture_stderr}")
endif()

file(READ "${OUTPUT}" document)
string(JSON global_covered ERROR_VARIABLE global_covered_error
    GET "${document}" resources globalMetadataBudgetCovered)
string(JSON global_failed ERROR_VARIABLE global_failed_error
    GET "${document}" resources globalMetadataAccountingFailed)
string(JSON global_bytes ERROR_VARIABLE global_bytes_error
    GET "${document}" resources globalMetadataAllocatorBytes)
if(NOT global_covered_error STREQUAL "NOTFOUND" OR
   NOT global_failed_error STREQUAL "NOTFOUND" OR
   NOT global_bytes_error STREQUAL "NOTFOUND" OR
   NOT global_covered OR NOT global_failed OR NOT global_bytes EQUAL 8193)
    message(FATAL_ERROR "Host diagnostic global Resource metadata evidence is invalid")
endif()
string(JSON schema_value ERROR_VARIABLE schema_error
    GET "${document}" schemaVersion)
if(NOT schema_error STREQUAL "NOTFOUND" OR NOT schema_value EQUAL 1)
    message(FATAL_ERROR "Host diagnostic schemaVersion is invalid: ${schema_error}")
endif()
string(JSON revision_value ERROR_VARIABLE revision_error
    GET "${document}" revision)
if(NOT revision_error STREQUAL "NOTFOUND" OR NOT revision_value EQUAL 42)
    message(FATAL_ERROR "Host diagnostic Revision is invalid: ${revision_error}")
endif()
string(JSON host_name_value ERROR_VARIABLE host_name_error
    GET "${document}" scheduler systemHosts 0 name)
if(NOT host_name_error STREQUAL "NOTFOUND" OR
   NOT host_name_value STREQUAL "root\"\\\n")
    message(FATAL_ERROR "Host diagnostic string escaping is invalid")
endif()
string(JSON plan_state_value ERROR_VARIABLE plan_state_error
    GET "${document}" scheduler plans 0 state)
if(NOT plan_state_error STREQUAL "NOTFOUND" OR
   NOT plan_state_value STREQUAL "failed")
    message(FATAL_ERROR "Host diagnostic graph state is invalid")
endif()
string(JSON failure_code_value ERROR_VARIABLE failure_code_error
    GET "${document}" scheduler plans 0 failure code)
if(NOT failure_code_error STREQUAL "NOTFOUND" OR
   NOT failure_code_value STREQUAL "fixture.error")
    message(FATAL_ERROR "Host diagnostic failure object is invalid")
endif()
string(JSON checkpoint_count ERROR_VARIABLE checkpoint_error
    LENGTH "${document}" scheduler plans 0 units 0 checkPoints)
if(NOT checkpoint_error STREQUAL "NOTFOUND" OR
   NOT checkpoint_count EQUAL 1)
    message(FATAL_ERROR "Host diagnostic Checkpoint detail is invalid")
endif()
string(JSON host_port_provider_generation ERROR_VARIABLE host_port_error
    GET "${document}" scheduler plans 0 units 0 hostPorts 0 provider codeGeneration)
string(JSON host_port_scope_revision ERROR_VARIABLE host_port_scope_error
    GET "${document}" scheduler plans 0 units 0 hostPorts 0 scopeRevision)
if(NOT host_port_error STREQUAL "NOTFOUND" OR
   NOT host_port_provider_generation EQUAL 7 OR
   NOT host_port_scope_error STREQUAL "NOTFOUND" OR
   NOT host_port_scope_revision EQUAL 19)
    message(FATAL_ERROR "Host diagnostic Host Port evidence is invalid")
endif()
string(JSON launcher_binding_owner ERROR_VARIABLE launcher_binding_error
    GET "${document}" scheduler plans 0 units 0 launcherBindings 0 owner codeGeneration)
string(JSON launcher_binding_revision ERROR_VARIABLE launcher_binding_revision_error
    GET "${document}" scheduler plans 0 units 0 launcherBindings 0 revision)
if(NOT launcher_binding_error STREQUAL "NOTFOUND" OR
   NOT launcher_binding_owner EQUAL 7 OR
   NOT launcher_binding_revision_error STREQUAL "NOTFOUND" OR
   NOT launcher_binding_revision EQUAL 23)
    message(FATAL_ERROR "Host diagnostic Scheduler Launcher Binding evidence is invalid")
endif()
string(JSON control_value ERROR_VARIABLE control_error
    GET "${document}" worlds items 0 controls 0)
if(NOT control_error STREQUAL "NOTFOUND" OR NOT control_value EQUAL 101)
    message(FATAL_ERROR "Host diagnostic World Control identity is invalid")
endif()
string(JSON launcher_instance_count ERROR_VARIABLE launcher_instance_error
    GET "${document}" worlds launcherInstanceCount)
string(JSON launcher_world_state ERROR_VARIABLE launcher_world_error
    GET "${document}" worlds items 0 launcherBindings 0 state)
string(JSON launcher_global_owner ERROR_VARIABLE launcher_global_error
    GET "${document}" worlds launcherBindings 0 owner codeGeneration)
if(NOT launcher_instance_error STREQUAL "NOTFOUND" OR
   NOT launcher_instance_count EQUAL 1 OR
   NOT launcher_world_error STREQUAL "NOTFOUND" OR
   NOT launcher_world_state EQUAL 3 OR
   NOT launcher_global_error STREQUAL "NOTFOUND" OR
   NOT launcher_global_owner EQUAL 7)
    message(FATAL_ERROR "Host diagnostic World Launcher Binding evidence is invalid")
endif()
string(JSON subsystem_count ERROR_VARIABLE subsystem_error
    LENGTH "${document}" budget subsystems)
if(NOT subsystem_error STREQUAL "NOTFOUND" OR
   NOT subsystem_count EQUAL 5)
    message(FATAL_ERROR "Host diagnostic budget subsystem array is invalid")
endif()
string(JSON attempt_code ERROR_VARIABLE attempt_error
    GET "${document}" tickets 0 rebaseAttempts 0 rootFailure code)
if(NOT attempt_error STREQUAL "NOTFOUND" OR
   NOT attempt_code STREQUAL "fixture.stale")
    message(FATAL_ERROR "Host diagnostic Rebase attempt evidence is invalid")
endif()
