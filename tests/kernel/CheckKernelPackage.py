"""Check actual compiler inputs, binary capabilities and removed collectors."""
import json
from pathlib import Path
import shlex
import subprocess
import sys


def main():
    source, build, host, library, nm = sys.argv[1:]
    source, build = Path(source).resolve(), Path(build)
    expected = json.loads((build / "kernel-profile/kernel-features.json").read_text())
    compiled = json.loads(subprocess.run([host, "--kernel-features"], check=True,
                                        capture_output=True, text=True, timeout=15).stdout)
    if compiled != expected:
        raise ValueError("Compiled capability manifest does not match the selected configuration.")
    enabled = expected["features"]["executionDiagnostics"]
    inputs = set()
    commands = json.loads((build / "compile_commands.json").read_text())
    for entry in commands:
        path = Path(entry["file"]).resolve()
        if not path.is_relative_to(source):
            continue
        relative = path.relative_to(source).as_posix()
        if relative.startswith(("modules/", "packages/")):
            raise ValueError(f"A non-kernel implementation entered the package build: {relative}")
        inputs.add(relative)
        if relative.startswith("engine/source/"):
            args = entry.get("arguments") or shlex.split(entry["command"])
            if f"-DTYE_KERNEL_EXECUTION_DIAGNOSTICS={int(enabled)}" not in args:
                raise ValueError(f"Kernel compilation used inconsistent feature policy: {relative}")
    collectors = {"engine/source/Executor/ExecutionDiagnostics.cpp", "engine/source/Executor/ExecutionTrace.cpp",
                  "engine/source/RuntimeControl/control/RuntimeDiagnosticSnapshot.cpp",
                  "engine/source/RuntimeControl/control/RuntimeDiagnosticJson.cpp"}
    if enabled and not collectors.issubset(inputs):
        raise ValueError("Full kernel is missing diagnostic implementation sources.")
    if not enabled and collectors.intersection(inputs):
        raise ValueError("Disabled diagnostic implementations are still being compiled.")
    symbols = subprocess.run([nm, library], check=True, capture_output=True, text=True, timeout=30).stdout
    for name in ("ExecutionTraceSession5Write", "GraphDiagnosticStorage6Create"):
        if (name in symbols) != enabled:
            raise ValueError(f"Final kernel collector symbols disagree with configuration: {name}")
    print("Kernel configuration, implementation inputs and collector symbols verified.")


if __name__ == "__main__":
    main()
