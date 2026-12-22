#!/bin/bash
# Finite local controls only. No build, download or direct oneTBB access.
set -euo pipefail
if [[ $# != 2 ]]; then
    echo 'usage: bash tests/benchmarks/RunAccessTaskWakeControl.sh BUILD_DIR OUTPUT_DIR' >&2
    exit 2
fi
build_dir=$1
output_dir=$2
mkdir -p "$output_dir"
export TYE_ACCESS_COST_N=16384 TYE_ACCESS_COST_CAPACITY=32 TYE_ACCESS_COST_GROUPS=1
unset TYE_ACCESS_COST_WORKERS
for phase in off on on-reverse off-reverse; do
    case "$phase" in on*) export TYE_ACCESS_COST_PROBE=1 ;; *) unset TYE_ACCESS_COST_PROBE ;; esac
    modes=(task_native task_owned host_task_owned backend_host_task_owned)
    case "$phase" in *reverse) export TYE_ACCESS_COST_REVERSE=1; modes=(backend_host_task_owned host_task_owned task_owned task_native) ;; *) unset TYE_ACCESS_COST_REVERSE ;; esac
    for mode in "${modes[@]}"; do
        TYE_ACCESS_COST_MODE=$mode "$build_dir/bin/resource_load_module_tests" \
            "$build_dir/bin/libtye_resource_codec_fixture.dylib" \
            "$build_dir/bin/resource_modules/tye_fake_fbx_resource.dylib" \
            "$build_dir/bin/resource_catalogs/tye_fake_primary_data_catalog.dylib" \
            "$build_dir/bin/resource_catalogs/tye_fake_secondary_data_catalog.dylib" \
            --access-cost > "$output_dir/$phase-$mode.csv" 2> "$output_dir/$phase-$mode.stderr"
    done
done
