#!/usr/bin/env python3
"""Validate and summarize preserved uniform/mixed Shader/Material CSV pairs."""
import argparse
import csv
import hashlib
import json
import math
from pathlib import Path
import statistics

from ReportPerformance import quantile


def metrics(rows):
    result = {}
    for key in ("submit_wall_us", "submit_cpu_us", "wait_wall_us", "wait_cpu_us", "gpu_us"):
        values = [float(row[key]) for row in rows]
        if any(not math.isfinite(value) or value < 0 for value in values):
            raise ValueError(f"Invalid {key} measurement")
        result[key] = {"mean": statistics.mean(values), "p50": statistics.median(values),
                       "p95": quantile(values, .95), "p99": quantile(values, .99), "max": max(values)}
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("evidence", type=Path)
    args = parser.parse_args()
    root = args.evidence.resolve()
    result = {"unit": "microseconds", "percentiles": "linear interpolation",
              "workload": {"instances": 101, "resolution": [1280, 720], "shadow": False,
                           "warmup": 150, "samples_per_run": 600, "runs_per_case": 3},
              "cases": {}, "sha256": {}}
    for mode, name in ((0, "uniform"), (1, "numeric_variation")):
        result["cases"][name] = {}
        for version in ("before", "after"):
            combined, runs = [], []
            expected_draws = 102 if mode == 1 and version == "before" else 2
            for run in (1, 2, 3):
                path = root / f"verified-mode{mode}-{version}-{run}.csv"
                with path.open() as stream:
                    rows = list(csv.DictReader(stream))
                if len(rows) != 600 or [int(row["sample"]) for row in rows] != list(range(600)):
                    raise ValueError(f"{path}: incomplete or reordered samples")
                if any(int(row["draws"]) != expected_draws or int(row["instances"]) != 101 or
                       float(row["gpu_us"]) <= 0 or float(row["submit_cpu_us"]) <= 0 for row in rows):
                    raise ValueError(f"{path}: unexpected workload or absent timestamp")
                summary = metrics(rows)
                runs.append({"file": path.name, "metrics": summary})
                combined += rows
                result["sha256"][path.name] = hashlib.sha256(path.read_bytes()).hexdigest()
            result["cases"][name][version] = {
                "draws": expected_draws, "samples": len(combined), "runs": runs, "metrics": metrics(combined)}
    output = root / "shader-material-performance-summary.json"
    output.write_text(json.dumps(result, indent=2) + "\n")
    for name, case in result["cases"].items():
        before, after = (case[version] for version in ("before", "after"))
        print(f"{name}: draws {before['draws']} -> {after['draws']}")
        for key in ("submit_cpu_us", "gpu_us", "wait_wall_us"):
            a, b = (entry["metrics"][key] for entry in (before, after))
            print(f"  {key}: P50 {a['p50']:.3f} -> {b['p50']:.3f}, "
                  f"P95 {a['p95']:.3f} -> {b['p95']:.3f}, P50 change {(b['p50']/a['p50']-1)*100:+.1f}%")
    print("12 complete paired CSVs validated, 7200 samples. Summary: " + str(output))


if __name__ == "__main__":
    main()
