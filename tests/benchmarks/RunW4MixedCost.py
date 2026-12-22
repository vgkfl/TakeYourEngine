#!/usr/bin/env python3
"""Run the two W4 mixed-owner modes only after the shared Ledger preflight."""

import argparse
import json
import os
import re
import subprocess
from pathlib import Path

from W4CostPreflight import preflight


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runner", type=Path, required=True)
    parser.add_argument("--service-fixture", type=Path, required=True)
    parser.add_argument("--source-fixture", type=Path, required=True)
    parser.add_argument("--revision", required=True)
    parser.add_argument("--output-dir", type=Path, required=True)
    parser.add_argument("--dirty", action="store_true")
    parser.add_argument("--preflight-only", action="store_true")
    parser.add_argument("--execute-approved-card", action="store_true")
    args = parser.parse_args()
    if not re.fullmatch(r"[0-9a-f]{40}", args.revision):
        parser.error("--revision must be a full lowercase 40-digit Git SHA")
    print("W4 mixed: two real owners, 3 nodes/2 edges, 2 workers, parallel and strict-stable; "
          "each mode 100 warmup + 3 x 1000 measured Epochs")
    if not args.execute_approved_card and not args.preflight_only:
        print("Plan only: no process launched and no output written.")
        return
    repo = Path(__file__).resolve().parents[2]
    supplied = {"mixed_runner": args.runner,
                "location_service_fixture": args.service_fixture,
                "location_source_fixture": args.source_fixture}
    provenance = preflight(repo, args.revision, args.dirty, supplied)
    if args.preflight_only:
        print(f"Accepted card {provenance['card_sha256']}; no sample launched.")
        return
    if args.output_dir.exists():
        parser.error("output directory must not already exist")
    if args.output_dir.resolve().is_relative_to(repo):
        parser.error("sample output directory must be outside the repository")
    args.output_dir.mkdir(parents=True)
    paths = provenance["artifacts"]
    environment = {**os.environ, "TYE_W4_COST_ATTESTATION": provenance["attestation"]}
    raw_files = {}
    for mode in ("parallel", "strict-stable"):
        output = args.output_dir / f"mixed-{mode}.json"
        command = [str(paths["mixed_runner"]), str(paths["location_service_fixture"]),
                   str(paths["location_source_fixture"]), "w4-mixed-sample", mode,
                   str(output), args.revision, "1" if args.dirty else "0"]
        result = subprocess.run(command, capture_output=True, text=True, timeout=180,
                                check=False, env=environment)
        if result.returncode != 0 or not output.is_file():
            raise RuntimeError(f"{mode}: exit={result.returncode}\n{result.stdout}\n{result.stderr}")
        with output.open(encoding="utf-8") as stream:
            record = json.load(stream)
        valid = (
            record["schema"] == "tye.w4.mixed-cost.v1"
            and record["revision"] == args.revision and record["dirty"] == args.dirty
            and record["head"] == provenance["head"]
            and record["card_sha256"] == provenance["card_sha256"]
            and record["mode"] == mode
            and record["worker_concurrency"] == record["tbb_max_parallelism"] == 2
            and record["o3"] == 1 and record["ndebug"] is True
            and record["graph"] == {"nodes": 3, "edges": 2, "layout": "named9-cpu-named10"}
            and record["payload_bytes"] == 4096 and record["integer_rounds"] == 8192
            and record["warmup_epochs"] == 100 and record["batches"] == 3
            and record["epochs_per_batch"] == 1000
            and len(record["raw_epoch_ns"]) == 3000
            and len(record["batch_p50_ns"]) == len(record["batch_p95_ns"]) == 3
            and record["validation"]["checksum_valid"] is True
            and record["validation"]["distinct_owners"] is True
            and record["validation"]["ordered_callbacks"] is True
            and record["failure"] is None
        )
        if not valid:
            raise ValueError(f"{output.name}: invalid W4 mixed raw record")
        raw_files[mode] = output.name
    final = preflight(repo, args.revision, args.dirty, supplied)
    if final["card_sha256"] != provenance["card_sha256"] or final["head"] != provenance["head"]:
        raise ValueError("W4 provenance changed during sampling")
    summary = {"schema": "tye.w4.mixed-batches.v1", "revision": args.revision,
               "dirty": args.dirty, "head": provenance["head"],
               "card_sha256": provenance["card_sha256"], "raw_files": raw_files}
    pending = args.output_dir / "summary.json.pending"
    with pending.open("w", encoding="utf-8") as stream:
        json.dump(summary, stream, indent=2, sort_keys=True)
        stream.write("\n")
    pending.rename(args.output_dir / "summary.json")


if __name__ == "__main__":
    main()
