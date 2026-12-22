#!/bin/bash
# Run from repository root. Both binaries must already be locally built Release
# runners with the same fixture contract. No configure/build/download occurs.
set -euo pipefail
if [[ $# != 4 ]]; then
    echo 'usage: bash tests/benchmarks/RunAccessTaskPair.sh BEFORE AFTER BUILD_DIR OUTPUT_DIR' >&2
    exit 2
fi
before=$1
after=$2
build_dir=$3
output_dir=$4
mkdir -p "$output_dir"
unset TYE_ACCESS_COST_PROBE TYE_ACCESS_COST_CAPACITY TYE_ACCESS_COST_GROUPS TYE_ACCESS_COST_WORKERS
export TYE_ACCESS_COST_N=16384
for phase in before after after-reverse before-reverse; do
    case "$phase" in before*) runner=$before ;; *) runner=$after ;; esac
    case "$phase" in *reverse) export TYE_ACCESS_COST_REVERSE=1 ;; *) unset TYE_ACCESS_COST_REVERSE ;; esac
    for mode in task_empty task_native resource_view_task task_nested; do
        TYE_ACCESS_COST_MODE=$mode "$runner" \
            "$build_dir/bin/libtye_resource_codec_fixture.dylib" \
            "$build_dir/bin/resource_modules/tye_fake_fbx_resource.dylib" \
            "$build_dir/bin/resource_catalogs/tye_fake_primary_data_catalog.dylib" \
            "$build_dir/bin/resource_catalogs/tye_fake_secondary_data_catalog.dylib" \
            --access-cost > "$output_dir/$phase-$mode.csv" 2> "$output_dir/$phase-$mode.stderr"
    done
done
