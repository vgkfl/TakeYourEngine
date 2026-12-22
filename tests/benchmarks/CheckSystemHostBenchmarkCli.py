"""Bounded CLI and side-channel contract checks; never runs the full matrix."""
import json
import subprocess
import sys


def run(*args):
    return subprocess.run([sys.argv[1], *args], capture_output=True, text=True, timeout=30)


for args in [
    ("--scenario-index", "27"), ("--scenario-index", "-1"),
    ("--scenario-index", "x"), ("--scenario-index", "1x"),
    ("--scenario-index", ""), ("--scenario-index",),
    ("--scenario-index", "184467440737095516160"),
    ("--scenario-index", "0", "--full"),
    ("--full", "--scenario-index", "0"),
    ("--scenario-index", "0", "--list-scenarios"),
    ("--scenario-index", "0", "--scenario-index", "0"),
    ("--minimal", "--full"), ("--minimal", "--scenario-index", "0"),
    ("--compare-epochs", "4"), ("--compare-execution", "--full"),
    ("--compare-execution", "--trace-phases"),
]:
    result = run(*args)
    assert result.returncode == 2 and not result.stdout, (args, result)

listed = run("--list-scenarios")
assert listed.returncode == 0
matrix = [json.loads(line) for line in listed.stdout.splitlines()]
assert len(matrix) == 27 and [item["scenario_index"] for item in matrix] == list(range(27))
minimal = run("--minimal", "--warmup", "1", "--samples", "3")
assert minimal.returncode == 0, minimal.stderr
minimal_summary = json.loads(minimal.stdout)
assert minimal_summary["commands"] == 1 and minimal_summary["layers"] == 1
assert (minimal_summary["zero_update_epoch_ns_p50"] <=
        minimal_summary["zero_update_epoch_ns_p95"] <=
        minimal_summary["zero_update_epoch_ns_p99"])
comparison = run("--minimal", "--warmup", "1", "--samples", "3",
                 "--compare-execution", "--compare-epochs", "4")
assert comparison.returncode == 0, comparison.stderr
compared = json.loads(comparison.stdout)["execution_comparison"]
assert compared["epochs_per_window"] == 4
for arm in ("repeated_run1", "continuous_run_n", "direct_executor"):
    assert len(compared[f"{arm}_window_ns_per_epoch"]) == 3
result = run("--scenario-index", "0", "--warmup", "1", "--samples", "1", "--trace-phases")
assert result.returncode == 0, result.stderr
summary = json.loads(result.stdout)
assert summary["schema_version"] == 2 and summary["scenario_index"] == 0
assert summary["scenario_count"] == 1 and summary["commands"] == 1000
assert summary["mutation"] == "single_leaf"
trace = [json.loads(line) for line in result.stderr.splitlines()]
assert all(item["execution_index"] == 0 and item["matrix_scenario_index"] == 0 for item in trace)
required = {"initial_bind_commit", "mutation", "build", "package_conversion", "snapshot_partition",
            "compile", "scheduler_setup_submit", "scheduler_wait", "scheduler_queue",
            "scheduler_run", "reuse_submit", "reuse_wait", "reuse_cancel", "owners_exit", "scenario"}
assert required == {item["phase"] for item in trace}
assert trace[-2]["phase"] == "owners_exit" and trace[-2]["state"] == "complete"
assert trace[-1]["phase"] == "scenario" and trace[-1]["state"] == "complete"
for phase in required:
    states = [item["state"] for item in trace if item["phase"] == phase]
    assert states == ["start", "complete"] * (2 if phase in {
        "mutation", "build", "package_conversion", "snapshot_partition", "compile"} else 1), (phase, states)
raw_compile = [item for item in trace if item["phase"] == "compile" and item["state"] == "complete"]
assert [item["iteration_kind"] for item in raw_compile] == ["warmup", "mutation_sample"]
assert raw_compile[1]["elapsed_ns"] == summary["compile_ns_p50"]
print("benchmark CLI and phase contracts passed")
