if(NOT DEFINED BENCHMARK OR NOT EXISTS "${BENCHMARK}")
    message(FATAL_ERROR "The SystemHost benchmark executable is unavailable.")
endif()

execute_process(
    COMMAND "${BENCHMARK}" --warmup 3 --samples 7
    RESULT_VARIABLE benchmark_result
    OUTPUT_VARIABLE benchmark_output
    ERROR_VARIABLE benchmark_error
    OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT benchmark_result EQUAL 0)
    message(FATAL_ERROR
        "The SystemHost benchmark smoke scenario failed: ${benchmark_error}")
endif()

set(number_fields
    schema_version
    timestamp_unix_ns
    warmup
    samples
    scenario_index
    scenario_count
    layers
    commands
    modules
    onetbb_compiled_interface
    onetbb_runtime_interface
    build_ns_p50
    build_ns_p95
    build_ns_p99
    partition_ns_p50
    partition_ns_p95
    partition_ns_p99
    compile_ns_p50
    compile_ns_p95
    compile_ns_p99
    cache_hit_ratio
    planned_partitions
    compiled_partitions
    reused_partitions
    zero_update_epoch_ns_p99
    epoch_boundary_ns_p99)
foreach(field IN LISTS number_fields)
    string(JSON field_type ERROR_VARIABLE json_error
        TYPE "${benchmark_output}" "${field}")
    if(json_error OR NOT field_type STREQUAL "NUMBER")
        message(FATAL_ERROR
            "Benchmark field '${field}' is missing or is not numeric: ${json_error}")
    endif()
endforeach()

set(string_fields
    run_id
    git_commit
    build_config
    compiler_id
    compiler_version
    standard_library
    onetbb_compiled_product
    onetbb_runtime_product
    mutation)
foreach(field IN LISTS string_fields)
    string(JSON field_type ERROR_VARIABLE json_error
        TYPE "${benchmark_output}" "${field}")
    if(json_error OR NOT field_type STREQUAL "STRING")
        message(FATAL_ERROR
            "Benchmark field '${field}' is missing or is not a string: ${json_error}")
    endif()
endforeach()

string(JSON dirty_type ERROR_VARIABLE dirty_error
    TYPE "${benchmark_output}" source_dirty)
if(dirty_error OR NOT dirty_type STREQUAL "BOOLEAN")
    message(FATAL_ERROR
        "Benchmark field 'source_dirty' is missing or is not boolean: ${dirty_error}")
endif()

foreach(field schema_version warmup samples scenario_index scenario_count
              layers commands modules onetbb_compiled_interface
              onetbb_runtime_interface planned_partitions
              compiled_partitions reused_partitions)
    string(JSON ${field} GET "${benchmark_output}" "${field}")
endforeach()
string(JSON mutation GET "${benchmark_output}" mutation)
string(JSON compiled_product GET
    "${benchmark_output}" onetbb_compiled_product)
string(JSON runtime_product GET
    "${benchmark_output}" onetbb_runtime_product)
if(NOT schema_version EQUAL 2 OR NOT warmup EQUAL 3 OR NOT samples EQUAL 7 OR
   NOT scenario_index EQUAL 0 OR NOT scenario_count EQUAL 1 OR
   NOT layers EQUAL 3 OR NOT commands EQUAL 1000 OR NOT modules EQUAL 1 OR
   NOT mutation STREQUAL "none")
    message(FATAL_ERROR "Benchmark smoke scenario metadata is inconsistent.")
endif()
if(NOT compiled_product STREQUAL "2023.1.0" OR
   NOT runtime_product STREQUAL compiled_product OR
   NOT onetbb_compiled_interface EQUAL 12190 OR
   NOT onetbb_runtime_interface EQUAL onetbb_compiled_interface)
    message(FATAL_ERROR
        "Benchmark oneTBB compile/runtime metadata violates the fixed version contract.")
endif()
if(NOT planned_partitions EQUAL 1 OR NOT compiled_partitions EQUAL 0 OR
   NOT reused_partitions EQUAL 1)
    message(FATAL_ERROR
        "Benchmark smoke scenario did not reuse its unchanged execution partition.")
endif()

function(assert_percentiles prefix)
    string(JSON p50 GET "${benchmark_output}" "${prefix}_p50")
    string(JSON p95 GET "${benchmark_output}" "${prefix}_p95")
    string(JSON p99 GET "${benchmark_output}" "${prefix}_p99")
    if(p50 GREATER p95 OR p95 GREATER p99)
        message(FATAL_ERROR
            "Benchmark percentiles are not monotonic for ${prefix}.")
    endif()
endfunction()
assert_percentiles(build_ns)
assert_percentiles(partition_ns)
assert_percentiles(compile_ns)

function(assert_maximum field maximum)
    string(JSON value GET "${benchmark_output}" "${field}")
    if(value GREATER maximum)
        message(FATAL_ERROR
            "Benchmark ${field}=${value} exceeded smoke ceiling ${maximum}.")
    endif()
endfunction()
assert_maximum(build_ns_p99 2000000000)
assert_maximum(partition_ns_p99 2000000000)
assert_maximum(compile_ns_p99 5000000000)
assert_maximum(zero_update_epoch_ns_p99 2000000000)
assert_maximum(epoch_boundary_ns_p99 100000000)
string(JSON cache_hit_ratio GET "${benchmark_output}" cache_hit_ratio)
if(cache_hit_ratio LESS 0.8)
    message(FATAL_ERROR
        "Benchmark cache hit ratio ${cache_hit_ratio} is below the smoke baseline 0.8.")
endif()

execute_process(
    COMMAND "${BENCHMARK}" --list-scenarios
    RESULT_VARIABLE list_result
    OUTPUT_VARIABLE list_output
    ERROR_VARIABLE list_error
    OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT list_result EQUAL 0)
    message(FATAL_ERROR
        "Could not enumerate the benchmark scenario contract: ${list_error}")
endif()
string(REPLACE "\r\n" "\n" list_output "${list_output}")
string(REPLACE "\n" ";" scenario_lines "${list_output}")
list(FILTER scenario_lines EXCLUDE REGEX "^$")
list(LENGTH scenario_lines scenario_line_count)
if(NOT scenario_line_count EQUAL 27)
    message(FATAL_ERROR
        "Benchmark contract contains ${scenario_line_count} scenarios instead of 27.")
endif()

set(actual_keys)
set(expected_index 0)
foreach(line IN LISTS scenario_lines)
    foreach(field scenario_index scenario_count layers commands modules)
        string(JSON ${field} GET "${line}" "${field}")
    endforeach()
    string(JSON mutation GET "${line}" mutation)
    if(NOT scenario_index EQUAL expected_index OR
       NOT scenario_count EQUAL 27)
        message(FATAL_ERROR
            "Benchmark scenario indices/counts are not stable and contiguous.")
    endif()
    list(APPEND actual_keys
        "${layers}|${commands}|${modules}|${mutation}")
    math(EXPR expected_index "${expected_index} + 1")
endforeach()
set(expected_keys)
foreach(layer 3 5 10)
    foreach(command 1000 10000 100000)
        list(APPEND expected_keys
            "${layer}|${command}|1|single_leaf"
            "${layer}|${command}|2|single_leaf"
            "${layer}|${command}|2|multi_module")
    endforeach()
endforeach()
list(REMOVE_DUPLICATES actual_keys)
list(LENGTH actual_keys unique_count)
list(SORT actual_keys)
list(SORT expected_keys)
if(NOT unique_count EQUAL 27 OR NOT actual_keys STREQUAL expected_keys)
    message(FATAL_ERROR
        "Benchmark scenarios are duplicated or differ from the frozen 27-case matrix.")
endif()

message(STATUS
    "SystemHost benchmark metadata, smoke baseline, and 27-case matrix are valid.")
