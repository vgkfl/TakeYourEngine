#!/usr/bin/env python3
"""Exercise the production WindowSDL3 -> Input graph in the default Host."""

import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


def write_json(path: Path, value: object) -> None:
    path.parent.mkdir(parents=True,exist_ok=True)
    path.write_text(json.dumps(value, separators=(",", ":")), encoding="utf-8")


def main() -> int:
    if len(sys.argv) != 6:
        print("usage: CheckInputHost.py HOST PROJECT_MANAGER WINDOW_DSO INPUT_DSO ADAPTER_DSO",
              file=sys.stderr)
        return 2
    host, manager, window, input_module, adapter = (
        Path(value).resolve() for value in sys.argv[1:])
    for library in (manager, window, input_module, adapter):
        if not library.is_file() or not Path(str(library) + ".manifest.json").is_file():
            print(f"missing module or generated sidecar: {library}", file=sys.stderr)
            return 2

    with tempfile.TemporaryDirectory(prefix="tye-stage2-input-host-") as raw:
        root = Path(raw)
        project = root / "Project"
        plugins = project / "plugins"
        plugins.mkdir(parents=True)
        (project / "Assets").mkdir()
        for library in (manager, window, input_module, adapter):
            shutil.copy2(library, plugins / library.name)
            shutil.copy2(Path(str(library) + ".manifest.json"),
                         plugins / (library.name + ".manifest.json"))

        write_json(project / ".tye/project.json", {
            "schemaVersion": 1, "id": "stage2.input.host",
            "name": "Input Host", "defaultLaunchProfile": "profile.json",
            "cacheRoot": "Cache",
        })
        write_json(project / "profile.json", {
            "schemaVersion": 3, "id": "input-host",
            "resources": {
                "assetRoot": "Assets",
                "updates": {"watch": False, "pollMilliseconds": 10,
                            "maxPendingMiB": 16, "maxPendingMiBPerSource": 8,
                            "maxConcurrentPrepares": 2, "dirtyPolicy": "reject"},
                "dataCatalogs": [], "importers": [], "representations": [],
            },
            "modules": [
                {"manifest": "plugins/" + library.name + ".manifest.json",
                 "watch": False}
                for library in (window, input_module, adapter)
            ],
            "staticInstall": ["tye.window.sdl3"],
            "worlds": [
                {
                    "key": key, "name": key, "validation": "safe", "startActive": True,
                    "install": ["tye.window.sdl3", "tye.input", "tye.input.window"],
                    "commandPortDependencies": [{
                        "firstModule": "tye.window.sdl3",
                        "firstPort": "tye.window.sdl3.event_port",
                        "secondModule": "tye.input.window",
                        "secondPort": "tye.input.command.capture",
                        "activationModule": "tye.input.window",
                    }],
                }
                for key in ("main", "secondary")
            ],
        })
        write_json(root / "runtime.json", {
            "schemaVersion": 4,
            "projectManager": {
                "manifest": "Project/plugins/" + manager.name + ".manifest.json",
                "projectRoot": "Project", "launchProfile": "profile.json",
                "restartOnChange": False,
            },
        })
        trace = root / "input-host.lifecycle"
        frame_trace = root / "input-host.frames"
        environment = os.environ.copy()
        environment["TYE_TEST_DEFAULT_ROOT_LIFECYCLE"] = str(trace)
        environment["TYE_TEST_STAGE2_INPUT_TRACE"] = str(frame_trace)
        result = subprocess.run(
            [str(host), "--runtime-config", str(root / "runtime.json"),
             "--epochs", "3"],
            cwd=root, env=environment, capture_output=True, text=True,
            timeout=25, check=False,
        )
        evidence = trace.read_text(encoding="utf-8") if trace.exists() else ""
        required = ("process-main-open-owner", "process-main-drive-owner",
                    "process-main-close-owner", "root-destroyed")
        if result.returncode != 0 or any(evidence.count(item + "\n") != 1
                                         for item in required):
            print(f"Host exit: {result.returncode}\n{result.stdout}{result.stderr}"
                  f"Lifecycle:\n{evidence}"
                  f"Input frames:\n{frame_trace.read_text(encoding='utf-8') if frame_trace.exists() else ''}",
                  file=sys.stderr)
            return 1
        if not frame_trace.exists():
            print("Input Capture did not publish World frame evidence",
                  file=sys.stderr)
            return 1
        observed = {}
        for line in frame_trace.read_text(encoding="utf-8").splitlines():
            world_index, generation, sequence = map(int, line.split())
            observed.setdefault((world_index, generation), []).append(sequence)
        if len(observed) != 2 or any(sequences != [1, 2, 3]
                                     for sequences in observed.values()):
            print(f"Input World frame isolation failed: {observed}",
                  file=sys.stderr)
            return 1
        print("WindowSDL3 -> Input Capture ran in two isolated Worlds")
        return 0


if __name__ == "__main__":
    raise SystemExit(main())
