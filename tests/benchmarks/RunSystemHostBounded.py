"""Approved P3-1: three serial children, each with a 30s total deadline.

Run from the repository root after committing and rebuilding the benchmark.
Uses wait4 for each exact child, never cumulative RUSAGE_CHILDREN.
"""
import hashlib
import json
import os
from pathlib import Path
import platform
import subprocess
import sys
import time


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def git(*args):
    return subprocess.check_output(["git", *args], text=True).strip()


def main():
    binary = Path(sys.argv[1]).resolve(strict=True)
    output = Path(sys.argv[2]).resolve()
    build = binary.parent.parent
    sources = ["tests/benchmarks/SystemHostBenchmark.cpp", "tests/benchmarks/RunSystemHostBounded.py",
               "tests/benchmarks/CheckSystemHostBenchmarkCli.py", "CMakeLists.txt"]
    if git("diff", "HEAD", "--", *sources):
        raise RuntimeError("Commit benchmark tool changes before measurement")
    head = git("rev-parse", "HEAD")
    header = build / "generated" / "SystemHostBenchmarkBuildMetadata.hpp"
    if head not in header.read_text():
        raise RuntimeError("Rebuild benchmark after tool commit")
    output.mkdir(parents=True, exist_ok=False)
    identity = {
        "source_commit": head, "binary": str(binary), "binary_sha256": digest(binary),
        "platform": platform.platform(), "deadline_seconds": 30,
        "rss_unit": "bytes" if sys.platform == "darwin" else "KiB",
        "environment": {key: os.environ.get(key) for key in
                        ("ASAN_OPTIONS", "UBSAN_OPTIONS", "TSAN_OPTIONS", "DYLD_LIBRARY_PATH",
                         "LD_LIBRARY_PATH", "OMP_NUM_THREADS", "TBB_NUM_THREADS")},
        "sources": {name: {"blob": git("rev-parse", "HEAD:" + name),
                           "sha256": digest(Path(name))} for name in sources},
        "metadata": header.read_text(),
        "flags": (build / "CMakeFiles/system_host_benchmark.dir/flags.make").read_text(),
    }
    (output / "identity.json").write_text(json.dumps(identity, indent=2) + "\n")
    for index in (0, 3, 6):
        if digest(binary) != identity["binary_sha256"] or git("rev-parse", "HEAD") != head:
            raise RuntimeError("Measurement identity changed")
        argv = [str(binary), "--scenario-index", str(index), "--warmup", "1",
                "--samples", "3", "--trace-phases"]
        record = {"matrix_index": index, "argv": argv, "source_commit": head,
                  "binary_sha256": identity["binary_sha256"]}
        record_path = output / f"{index}-result.json"
        record_path.write_text(json.dumps(record, indent=2) + "\n")
        timed_out = False
        with (output / f"{index}-summary.jsonl").open("x") as stdout, \
                (output / f"{index}-phases.jsonl").open("x") as stderr:
            started = time.monotonic()
            child = subprocess.Popen(argv, stdout=stdout, stderr=stderr)
            while True:
                pid, status, usage = os.wait4(child.pid, os.WNOHANG)
                if pid:
                    break
                if time.monotonic() - started >= 30:
                    timed_out = True
                    child.kill()
                    pid, status, usage = os.wait4(child.pid, 0)
                    break
                time.sleep(0.01)
            child.returncode = os.waitstatus_to_exitcode(status)
            elapsed = time.monotonic() - started
            timed_out = timed_out or elapsed >= 30
        phases = []
        for line in (output / f"{index}-phases.jsonl").read_text().splitlines():
            try:
                phases.append(json.loads(line))
            except json.JSONDecodeError:
                pass
        try:
            summary = json.loads((output / f"{index}-summary.jsonl").read_text())
        except json.JSONDecodeError:
            summary = None
        valid = (not timed_out and child.returncode == 0 and summary is not None
                 and summary.get("git_commit") == head and phases
                 and phases[-1].get("phase") == "scenario"
                 and phases[-1].get("state") == "complete")
        record.update(pid=child.pid, wall_seconds=elapsed, exit_code=child.returncode,
                      timeout=timed_out, max_rss=usage.ru_maxrss,
                      rss_unit=identity["rss_unit"], last_phase=phases[-1] if phases else None,
                      valid=bool(valid))
        record_path.write_text(json.dumps(record, indent=2) + "\n")
        print(json.dumps(record), flush=True)
        if not valid:
            return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
