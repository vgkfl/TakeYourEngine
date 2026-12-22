"""Bounded real Bootstrapper/StartMethod/ProjectManager/AppKit evidence, offline."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


def main():
    host, manager, launcher, evidence = map(Path, sys.argv[1:])
    evidence.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix="default-", dir=evidence))
    project = root / "Project"
    plugins = project / "plugins"
    plugins.mkdir(parents=True)
    (project / "Assets").mkdir()
    for binary in (manager, launcher):
        shutil.copy2(binary, plugins / binary.name)
        shutil.copy2(str(binary) + ".manifest.json", plugins / (binary.name + ".manifest.json"))
    def write(name, value):
        (project / name).parent.mkdir(parents=True, exist_ok=True)
        (project / name).write_text(json.dumps(value), encoding="utf-8")
    write(".tye/project.json", {"schemaVersion": 1, "id": "g2.launcher", "name": "G2 Launcher",
                           "defaultLaunchProfile": "profile.json", "cacheRoot": "Cache"})
    write("profile.json", {"schemaVersion": 3, "id": "g2", "resources": {"assetRoot": "Assets",
        "updates": {"watch": False, "pollMilliseconds": 10, "maxPendingMiB": 16,
                    "maxPendingMiBPerSource": 8, "maxConcurrentPrepares": 2, "dirtyPolicy": "reject"},
        "dataCatalogs": [], "importers": [], "representations": []}, "staticInstall": [], "modules": [
        {"manifest": "plugins/" + launcher.name + ".manifest.json", "watch": False}],
        "worlds": [{"key": "g2", "name": "G2", "validation": "safe", "startActive": True,
                    "install": ["tye.prototype.execution_location"]}]})
    (root / "runtime.json").write_text(json.dumps({"schemaVersion": 4, "projectManager": {
        "manifest": "Project/plugins/" + manager.name + ".manifest.json", "projectRoot": "Project",
        "launchProfile": "profile.json", "restartOnChange": False}}), encoding="utf-8")
    trace = root / "trace.txt"
    env = dict(os.environ, TYE_G2_TRACE=str(trace), TYE_G2_GUI="1")
    result = subprocess.run([str(host), "--runtime-config", str(root / "runtime.json"), "--epochs", "2"],
                            env=env, capture_output=True, text=True, timeout=20)
    (root / "host.log").write_text(result.stdout + result.stderr, encoding="utf-8")
    if result.returncode:
        raise RuntimeError(f"Host exit {result.returncode}: {result.stdout}{result.stderr}")
    rows = [line.split() for line in trace.read_text().splitlines()]
    owner = None
    counts = {}
    starts, ends, ticks = [], [], []
    for event, thread, is_main, time, value in rows:
        counts[event] = counts.get(event, 0) + 1
        if event == "service-created":
            owner = thread
        if event.startswith("cpu-"):
            assert thread != owner, "CPU command unexpectedly on main thread"
            (starts if event == "cpu-start" else ends).append(int(time))
        else:
            assert owner == thread and is_main == "1", ("default Host affinity", event, thread)
        if event in ("service-destroy", "quiesce-prepare", "quiesce-commit"):
            assert value == "1", ("wrong lifecycle thread", event)
        if event == "timer-fired":
            ticks.append(int(time))
    for event in ("service-created", "window-created", "service-destroy", "window-destroyed", "quiesce-prepare", "quiesce-commit"):
        assert counts.get(event) == 1, (event, counts)
    assert len(starts) == len(ends) == 2 and ticks and counts.get("application-event") == 1
    for start, end in zip(starts, ends):
        assert end - start >= 190000 and not any(start < tick < end for tick in ticks)
    print(f"Default Bootstrapper -> StartMethod -> ProjectManager -> Launcher -> Scheduler: {root}")
    print(f"main owner={owner}; two CPU Epochs us={[end-start for start,end in zip(starts,ends)]}; "
          "real AppKit events/timers and same-thread retirement; no pump during CPU Epoch")


if __name__ == "__main__":
    main()
