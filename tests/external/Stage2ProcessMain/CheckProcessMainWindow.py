#!/usr/bin/env python3
"""Run the real SDL launcher through the default Host's process-main owner."""

import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


def write_json(path: Path, value: object) -> None:
    path.write_text(json.dumps(value, separators=(",", ":")), encoding="utf-8")


def main() -> int:
    if len(sys.argv) != 4:
        print("usage: CheckProcessMainWindow.py HOST PROJECT_MANAGER WINDOW_DSO",
              file=sys.stderr)
        return 2
    host, manager, window = (Path(value).resolve() for value in sys.argv[1:])
    for library in (manager, window):
        if not library.is_file() or not Path(str(library) + ".manifest.json").is_file():
            print(f"missing module or generated sidecar: {library}", file=sys.stderr)
            return 2

    with tempfile.TemporaryDirectory(prefix="tye-process-main-window-") as raw:
        root = Path(raw)
        project = root / "Project"
        plugins = project / "plugins"
        plugins.mkdir(parents=True)
        (project / "Assets").mkdir()
        (project / ".tye").mkdir()
        for library in (manager, window):
            shutil.copy2(library, plugins / library.name)
            shutil.copy2(Path(str(library) + ".manifest.json"),
                         plugins / (library.name + ".manifest.json"))

        write_json(project / ".tye/project.json", {
            "schemaVersion": 1, "id": "process.main.window",
            "name": "Process Main Window", "defaultLaunchProfile": "profile.json",
            "cacheRoot": "Cache",
        })
        write_json(project / "profile.json", {
            "schemaVersion": 3, "id": "process-main",
            "resources": {
                "assetRoot": "Assets",
                "updates": {"watch": False, "pollMilliseconds": 10,
                            "maxPendingMiB": 16, "maxPendingMiBPerSource": 8,
                            "maxConcurrentPrepares": 2, "dirtyPolicy": "reject"},
                "dataCatalogs": [], "importers": [], "representations": [],
            },
            "modules": [{"manifest": "plugins/" + window.name +
                         ".manifest.json", "watch": False}],
            "staticInstall": ["tye.window.sdl3"],
            "worlds": [
                {"key": "main", "name": "Main", "validation": "safe", "startActive": True,
                 "install": ["tye.window.sdl3"]},
                {"key": "secondary", "name": "Secondary", "validation": "safe", "startActive": True,
                 "install": ["tye.window.sdl3"]},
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
        trace = root / "process-main.lifecycle"
        environment = os.environ.copy()
        environment["TYE_TEST_DEFAULT_ROOT_LIFECYCLE"] = str(trace)
        result = subprocess.run(
            [str(host), "--runtime-config", str(root / "runtime.json"),
             "--epochs", "2"],
            cwd=root, env=environment, capture_output=True, text=True,
            timeout=20, check=False,
        )
        evidence = trace.read_text(encoding="utf-8") if trace.exists() else ""
        required = ("process-main-open-owner", "process-main-drive-owner",
                    "process-main-close-owner", "process-main-start-control-owner",
                    "process-main-run-control-owner", "process-main-stop-control-owner",
                    "root-destroyed")
        if result.returncode != 0 or any(evidence.count(item + "\n") != 1
                                         for item in required):
            print(f"Host exit: {result.returncode}\n{result.stdout}{result.stderr}"
                  f"Lifecycle:\n{evidence}", file=sys.stderr)
            return 1
        print("Real SDL launcher completed with two Worlds on process-main owner")
        return 0


if __name__ == "__main__":
    raise SystemExit(main())
