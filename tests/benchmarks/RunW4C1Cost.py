#!/usr/bin/env python3
"""Coordinate the approved W4-C1 cold-process sample; never samples by default."""

import argparse
import json
import os
import re
import subprocess
from pathlib import Path

from W4CostPreflight import preflight


FIELDS = ("wall_ns", "startup_ns", "epochs_ns", "stop_ns", "user_cpu_us", "sys_cpu_us", "peak_rss_bytes")
SERVICES = {"zero": 0, "default": 2}


def percentile(values, percent):
    ordered = sorted(values)
    return ordered[(len(ordered) * percent + 99) // 100 - 1]


def run_one(args, kind, batch, index, phase):
    output = args.output_dir / f"{phase}-{batch:02d}-{index:02d}-{kind}.json"
    command = [str(args.runner), "w4-c1-sample", kind, str(args.method),
               str(output), args.revision, "1" if args.dirty else "0"]
    environment = {**os.environ, "TYE_W4_COST_ATTESTATION": args.provenance["attestation"]}
    result = subprocess.run(command, capture_output=True, text=True, timeout=30,
                            check=False, env=environment)
    if result.returncode != 0 or not output.is_file():
        raise RuntimeError(f"{output.name}: exit={result.returncode}\n{result.stdout}\n{result.stderr}")
    with output.open(encoding="utf-8") as stream:
        record = json.load(stream)
    valid = (
        record["schema"] == "tye.w4.c1-process.v1"
        and record["revision"] == args.revision and record["dirty"] == args.dirty
        and record["head"] == args.provenance["head"]
        and record["card_sha256"] == args.provenance["card_sha256"]
        and record["services"] == record["opened_service_threads"] == SERVICES[kind]
        and record["worker_concurrency"] == record["tbb_max_parallelism"] == 2
        and record["epochs"] == 1000 and record["o3"] is True and record["ndebug"] is True
        and record["failure"] is None and record["validation"]["root_destroyed"] is True
        and record["validation"]["completed_epochs"] == 1000
        and all(type(record[field]) is int and record[field] >= 0 for field in FIELDS)
        and all(record[field] for field in ("compiler", "compiler_version", "cmake_version", "onetbb_version"))
        and record["budget"]["reservation_slots"] == 2048
        and record["budget"]["emergency_slots"] == 512
        and record["budget"]["emergency_arena_bytes"] == 524288
    )
    if not valid:
        raise ValueError(f"{output.name}: invalid W4-C1 raw record")
    return output.name, record


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runner", type=Path, required=True)
    parser.add_argument("--method", type=Path, required=True)
    parser.add_argument("--revision", required=True)
    parser.add_argument("--output-dir", type=Path, required=True)
    parser.add_argument("--dirty", action="store_true")
    parser.add_argument("--preflight-only", action="store_true",
                        help="Validate the committed cost card and local build without launching samples")
    parser.add_argument("--execute-approved-card", action="store_true",
                        help="Run samples only after tests/fixtures/W4CostCard.md is independently accepted")
    args = parser.parse_args()
    if not re.fullmatch(r"[0-9a-f]{40}", args.revision):
        parser.error("--revision must be a full lowercase 40-digit Git SHA")
    if percentile([1, 2, 3, 4], 50) != 2 or percentile([1, 2, 3, 4], 95) != 4:
        raise RuntimeError("nearest-rank percentile self-check failed")
    print("W4-C1: zero/default services, 2 workers, 10 cold-process warmups each, "
          "3 batches x 30 cold processes each, alternating order")
    if not args.execute_approved_card and not args.preflight_only:
        print("Plan only: no process launched and no output written.")
        return
    repo = Path(__file__).resolve().parents[2]
    args.provenance = preflight(repo, args.revision, args.dirty,
                                {"c1_runner": args.runner, "default_start_method": args.method})
    args.runner = args.provenance["artifacts"]["c1_runner"]
    args.method = args.provenance["artifacts"]["default_start_method"]
    if args.preflight_only:
        print(f"Accepted card {args.provenance['card_sha256']}; no sample launched.")
        return
    if args.output_dir.exists():
        parser.error("output directory must not already exist")
    if args.output_dir.resolve().is_relative_to(repo):
        parser.error("sample output directory must be outside the repository")
    args.output_dir.mkdir(parents=True)
    records = {kind: [[] for _ in range(3)] for kind in SERVICES}
    raw_files = {kind: [[] for _ in range(3)] for kind in SERVICES}
    toolchain = None
    for phase, batches, count in (("warmup", 1, 10), ("measure", 3, 30)):
        for batch in range(batches):
            for index in range(count):
                order = ("zero", "default") if (batch * count + index) % 2 == 0 else ("default", "zero")
                for kind in order:
                    name, record = run_one(args, kind, batch, index, phase)
                    current = tuple(record[field] for field in
                                    ("compiler", "compiler_version", "cmake_version", "onetbb_version"))
                    if toolchain is None:
                        toolchain = current
                    elif current != toolchain:
                        raise ValueError(f"{name}: toolchain differs from the first sample")
                    if phase == "measure":
                        records[kind][batch].append(record)
                        raw_files[kind][batch].append(name)
    summary = {
        "schema": "tye.w4.c1-batches.v1",
        "revision": args.revision, "dirty": args.dirty,
        "head": args.provenance["head"], "card_sha256": args.provenance["card_sha256"],
        "warmup_processes_per_kind": 10, "batches": 3,
        "processes_per_batch_per_kind": 30,
        "toolchain": dict(zip(("compiler", "compiler_version", "cmake_version", "onetbb_version"), toolchain)),
        "modes": {},
    }
    for kind in SERVICES:
        summary["modes"][kind] = {
            "services": SERVICES[kind],
            "raw_files_by_batch": raw_files[kind],
            "metrics": {
                field: {
                    "batch_p50": [percentile([row[field] for row in batch], 50) for batch in records[kind]],
                    "batch_p95": [percentile([row[field] for row in batch], 95) for batch in records[kind]],
                }
                for field in FIELDS
            },
            "dso_unload_observed_count": sum(
                row["validation"]["dso_unload_observed"] for batch in records[kind] for row in batch),
        }
    pending = args.output_dir / "summary.json.pending"
    final = preflight(repo, args.revision, args.dirty,
                      {"c1_runner": args.runner, "default_start_method": args.method})
    if final["card_sha256"] != args.provenance["card_sha256"] or final["head"] != args.provenance["head"]:
        raise ValueError("W4 provenance changed during sampling")
    with pending.open("w", encoding="utf-8") as stream:
        json.dump(summary, stream, indent=2, sort_keys=True)
        stream.write("\n")
    pending.rename(args.output_dir / "summary.json")


if __name__ == "__main__":
    main()
