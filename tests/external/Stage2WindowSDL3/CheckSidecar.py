#!/usr/bin/env python3
"""Check a WindowSDL3 DSO against a freshly authored runtime sidecar."""

import json
import subprocess
import sys
import tempfile
from pathlib import Path


def stable_id(name: str) -> str:
    value = 1469598103934665603
    for byte in name.encode("utf-8"):
        value = ((value ^ byte) * 1099511628211) & ((1 << 64) - 1)
    return f"{value:016x}"


def require(condition: bool, message: str) -> None:
    if not condition:
        raise RuntimeError(message)


def main() -> int:
    if len(sys.argv) != 5:
        raise SystemExit("usage: CheckSidecar.py DSO SIDECAR AUTHOR SOURCE_MODULE_JSON")
    dso, sidecar, author, source = map(Path, sys.argv[1:])
    source_metadata = json.loads(source.read_text())
    actual = json.loads(sidecar.read_text())
    with tempfile.TemporaryDirectory(prefix="tye-window-sidecar-") as temp:
        fresh_path = Path(temp) / "fresh.manifest.json"
        subprocess.run(
            [str(author), str(dso), str(fresh_path), *source_metadata["tags"]],
            check=True,
        )
        fresh = json.loads(fresh_path.read_text())
    require(actual == fresh, "DSO sidecar differs from a fresh authoring pass")
    require(actual["id"] == source_metadata["id"], "ModuleId mismatch")
    require(actual["kind"] == "launcher", "Module kind mismatch")
    require(actual["abi"]["version"] == source_metadata["abi"]["version"],
            "ABI version mismatch")
    require(actual["tags"] == sorted(set(source_metadata["tags"])), "Tag mismatch")
    location = actual["capabilities"]["location"]
    require(location["objects"] == [{
        "kind": 1,
        "id": stable_id("tye.window.sdl3.control"),
        "roleId": stable_id("tye.location.process_main"),
    }, {
        "kind": 3,
        "id": stable_id("tye.window.sdl3.launcher"),
        "roleId": stable_id("tye.location.process_main"),
    }], "Process-main platform Control/Launcher role mismatch")
    require(location["sourceObjects"] == [{
        "kind": 1,
        "id": stable_id("tye.window.sdl3.control"),
    }, {
        "kind": 3,
        "id": stable_id("tye.window.sdl3.launcher"),
    }], "Location Source object mismatch")
    snapshot_objects = [item for item in actual["objects"]
                        if item["id"] == stable_id("tye.window.sdl3.snapshot.read_control")]
    require(snapshot_objects == [{
        "kind": 1,
        "id": stable_id("tye.window.sdl3.snapshot.read_control"),
        "planRole": 0,
    }], "Read-only Window snapshot must not publish a plan")
    print("WindowSDL3 DSO, sidecar, tags and process-main role agree")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
