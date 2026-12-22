#!/usr/bin/env python3
"""Drive Hub pagination/search and open two same-ID projects in a long workspace."""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time
from types import SimpleNamespace

HUB = Path(__file__).resolve().parents[1]
ENGINE = HUB.parent
sys.path.insert(0, str(ENGINE / "tests/external/Stage2EcsScript"))
from CheckNativeAuthoring import NativeDriver


def save(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value, ensure_ascii=False), encoding="utf-8")


def stop_child(pid):
    try:
        os.kill(pid, signal.SIGTERM)
    except ProcessLookupError:
        return
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        if subprocess.run(["/bin/ps", "-p", str(pid), "-o", "comm="],
                          capture_output=True, text=True).returncode != 0:
            return
        time.sleep(.05)
    os.kill(pid, signal.SIGKILL)


def compact_evidence(evidence):
    if not evidence.name.startswith("hub-targets-"):
        raise ValueError("not a Hub target fixture directory")
    workspace = evidence / ("p" * 100) / ("中文" * 20)
    for root in (workspace / "hub", workspace / "Alpha", workspace / "Beta"):
        for manifest in (root / ".tye/Build/Modules").glob("*.manifest.json"):
            inputs = root / ".tye/test-inputs"
            inputs.mkdir(parents=True, exist_ok=True)
            shutil.copy2(manifest, inputs / manifest.name)
        for relative in (".tye/Build", ".tye/Cache", ".tye/Index", "Source"):
            path = root / relative
            if path.is_dir():
                shutil.rmtree(path)


def check_drawer_toggles(driver, docked=False):
    project = ("Content drawer", "Content drawer body")
    console = ("Output Log drawer", "Output Log drawer body")

    def visible():
        return {row[5] for row in driver.rows()} & {project[1], console[1]}

    if docked:
        opened = driver.wait(visible)
        current = project if project[1] in opened else console
        driver.click(driver.target(current[0]))
        driver.wait(lambda: not visible())

    for drawer, body in (project, console):
        driver.click(driver.target(drawer))
        driver.target(body)
        driver.click(driver.target(drawer))
        driver.wait(lambda: not visible())

    driver.click(driver.target(project[0]))
    driver.target(project[1])
    driver.click(driver.target(console[0]))
    driver.target(console[1])
    driver.click(driver.target(console[0]))
    driver.wait(lambda: not visible())


def check_preview_scroll(build, evidence, package, profile, runtime):
    # Short native paths keep actual cover images within the widget contract.
    # Scrolling must load late rows without first selecting their details pane.
    with tempfile.TemporaryDirectory(prefix="tye-preview-native-", dir="/tmp") as temporary:
        workspace = Path(temporary).resolve()
        hub = workspace / "hub"
        package(hub, "tye_default_project_manager.dylib", build / "project_manager")
        for name in ("tye_window_sdl3.dylib", "tye_editor.dylib", "tye_hub_project.dylib"):
            package(hub, name)
        (hub / "Source/Assets").mkdir(parents=True)
        save(hub / ".tye/project.json", json.loads((HUB / ".tye/project.json").read_text()))
        save(hub / ".tye/Profiles/Editor.json", profile)
        save(hub / ".tye/runtime.json", runtime)
        for index in range(64):
            root = workspace / f"Preview{index:03d}"
            save(root / ".tye/project.json", {"schemaVersion": 1, "id": f"preview.{index}",
                "name": root.name, "defaultLaunchProfile": ".tye/Profiles/Editor.json"})
            save(root / ".tye/runtime.json", {})
            shutil.copy2(ENGINE / "modules/ordinary/Editor/assets/tye-file-icons/material.png", root / ".tye/last-preview.png")
        output = evidence / "preview-scroll"
        output.mkdir()
        shutil.copy2(HUB / ".tye/Settings/HubLayout.ini", output / "layout.ini")
        trace = output / "previews.txt"
        run = SimpleNamespace(host=build / "tye_host", start_method=build / "start_methods/tye_default_start_method.dylib",
            runtime_config=hub / ".tye/runtime.json", project=hub, working_directory=workspace, use_project_archive=True,
            environment={"TYE_TEST_WINDOW_POINTER_PUMP": "1", "TYE_TEST_EDITOR_SOURCE_PREVIEW_TRACE": str(trace)})
        driver = NativeDriver(run, output, "scroll")
        def loaded(path):
            return trace.exists() and any(line.split(" ", 4)[-1] == str(path)
                for line in trace.read_text().splitlines() if line.startswith("file "))
        try:
            driver.target("Preview000", 0x485542)
            driver.wait(lambda: loaded(workspace / "Preview000/.tye/last-preview.png"))
            tail = workspace / "Preview063/.tye/last-preview.png"
            if loaded(tail):
                raise RuntimeError("offscreen project requested a preview before scrolling")
            tab = driver.target("Panel tab", 0x485542)
            _, x, y, width, height, _ = tab[6].split()
            point = float(x) + float(width)*.5, float(y) + float(height)*.6
            driver.pointer_target(0x485542)
            for _ in range(4):
                if any(row[1] == str(0x485542) and row[5] == "Preview063" for row in driver.rows()):
                    break
                driver.send(1, point); driver.send(4, point, 0)
            driver.target("Preview063", 0x485542)
            driver.wait(lambda: loaded(tail))
        finally:
            driver.close()
        # Without a saved layout the Hub starts with both panels in a regular
        # dock node instead of the auto-hide drawer from the preset.
        output = evidence / "docked-drawers"
        output.mkdir()
        driver = NativeDriver(run, output, "docked")
        try:
            driver.wait(lambda: any(row[5] == "Panel tab" and int(row[0]) >= 12
                for row in driver.rows()))
            check_drawer_toggles(driver, docked=True)
        finally:
            driver.close()
    print("hub_previews: native_SDL offscreen_deferred late_row_uploaded_after_scroll=ok")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-bin", type=Path, required=True)
    parser.add_argument("--evidence-root", type=Path, required=True)
    args = parser.parse_args()
    build = args.build_bin.resolve()
    args.evidence_root.mkdir(parents=True, exist_ok=True)
    evidence = Path(tempfile.mkdtemp(prefix="hub-targets-", dir=args.evidence_root)).resolve()
    print(f"evidence={evidence}", flush=True)
    workspace = evidence / ("p" * 100) / ("中文" * 20)
    hub = workspace / "hub"
    profile = json.loads((HUB / ".tye/Profiles/Editor.json").read_text())
    runtime = json.loads((HUB / ".tye/runtime.json").read_text())

    def package(root, name, directory=build):
        for artifact in (directory / name, directory / (name + ".manifest.json")):
            target = root / ".tye/Build/Modules" / artifact.name
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(artifact, target)

    package(hub, "tye_default_project_manager.dylib", build / "project_manager")
    for name in ("tye_window_sdl3.dylib", "tye_editor.dylib", "tye_hub_project.dylib"):
        package(hub, name)
    (hub / "Source/Assets").mkdir(parents=True)
    save(hub / ".tye/project.json", json.loads((HUB / ".tye/project.json").read_text()))
    save(hub / ".tye/Profiles/Editor.json", profile)
    save(hub / ".tye/runtime.json", runtime)
    targets = []
    for name in ("Alpha", "Beta"):
        root = workspace / name
        package(root, "tye_default_project_manager.dylib", build / "project_manager")
        package(root, "tye_window_sdl3.dylib")
        (root / "Source/Assets").mkdir(parents=True)
        save(root / ".tye/project.json", {"schemaVersion": 1, "id": "duplicate.project",
            "name": name, "defaultLaunchProfile": ".tye/Profiles/Editor.json", "cacheRoot": ".tye/Cache"})
        target_profile = dict(profile)
        target_profile.update(id=name + ".profile", worlds=[],
            modules=[profile["modules"][0]], staticInstall=["tye.window.sdl3"])
        save(root / ".tye/Profiles/Editor.json", target_profile)
        save(root / ".tye/runtime.json", runtime)
        shutil.copy2(ENGINE / "modules/ordinary/Editor/assets/tye-file-icons/material.png", root / ".tye/last-preview.png")
        if len(str(root).encode()) <= 256:
            raise RuntimeError("native fixture did not exercise the long-path boundary")
        targets.append(root)
    for group in ("Project", "Template"):
        for index in range(300):
            root = workspace / f"A{group}{index:03d}"
            save(root / ".tye/project.json", {"schemaVersion": 1, "id": f"page.{group.lower()}.{index}",
                "name": f"A {group} {index:03d}", "defaultLaunchProfile": ".tye/Profiles/Editor.json"})
            save(root / ".tye/runtime.json", {})
            if group == "Template":
                save(root / ".tye/Settings/Hub.json", {"isTemplate": True})
    shutil.copy2(HUB / ".tye/Settings/HubLayout.ini", evidence / "layout.ini")
    run = SimpleNamespace(host=build / "tye_host", start_method=build / "start_methods/tye_default_start_method.dylib",
        runtime_config=hub / ".tye/runtime.json", project=hub, working_directory=evidence, use_project_archive=True,
        environment={"TYE_TEST_WINDOW_POINTER_PUMP": "1"})
    driver = NativeDriver(run, evidence, "hub")
    children = []
    try:
        driver.wait(lambda: any(row[1] == str(0x485542) and row[5] == "Panel tab" and
            int(row[0]) >= 12 and row[6].startswith("docked ") for row in driver.rows()))
        for page in range(5):
            driver.target(f"{page*64+1}-{min(302,(page+1)*64)} of 302 projects", 0x485542)
            if page < 4:
                driver.click(driver.target("Next projects", 0x485542))
        driver.click(driver.target("Previous projects", 0x485542))
        driver.target("193-256 of 302 projects", 0x485542)
        driver.click(driver.target("新建项目", 0x485542))
        for page in range(5):
            driver.target(f"{page*64+1}-{min(300,(page+1)*64)} of 300 templates", 0x485542)
            if page < 4:
                driver.click(driver.target("Next templates", 0x485542))
        driver.click(driver.target("当前项目", 0x485542))
        for root in targets:
            driver.click(driver.target("搜索项目", 0x485542))
            driver.send(5, value=4, modifiers=1024); driver.send(6, value=4)
            driver.send(7, text=root.name)
            driver.send(5, value=40); driver.send(6, value=40)
            driver.wait(lambda: any(row[5] == "搜索项目" and row[6] == root.name
                for row in driver.rows()))
            driver.click(driver.target(root.name, 0x485542))
            driver.target("项目 ID", 0x485544)
            if driver.observe(lambda: any("Process started: " + root.name in row[5] for row in driver.rows()), .35):
                raise RuntimeError(f"Single click launched {root.name}")
            driver.double_click(driver.target(root.name, 0x485542))
            def launched():
                for row in driver.rows():
                    match = re.search(r"Process started: " + root.name + r" \(PID (\d+)\)", row[5])
                    if match:
                        return int(match[1])
                return None
            pid = driver.wait(launched)
            children.append(pid)
            cwd = subprocess.run(["/usr/sbin/lsof", "-a", "-p", str(pid), "-d", "cwd", "-Fn"],
                                 capture_output=True, text=True, check=True).stdout
            if "n" + str(root) not in cwd.splitlines():
                raise RuntimeError(f"Hub opened another root for {root}: {cwd}")
            (evidence / (root.name + "-launch.txt")).write_text(cwd)
            stop_child(pid)
            children.remove(pid)
        check_drawer_toggles(driver)
        driver.click(driver.target("Output Log drawer"))
        driver.wait(lambda: any(row[5] == "Console:Log" and
            re.match(r"Log [1-9][0-9]*###", row[6]) for row in driver.rows()))
        for _ in range(2):
            driver.click(driver.target("Console:Clear"))
            driver.wait(lambda: any(row[5] == "Console:Log" and
                row[6].startswith("Log 0###") for row in driver.rows()))
        driver.click(driver.target("Output Log drawer"))
        driver.wait(lambda: all(row[5] != "Console:Clear" for row in driver.rows()))
        driver.click(driver.target("Output Log drawer"))
        driver.target("Console:Clear")
    finally:
        for pid in children:
            stop_child(pid)
        driver.close()
    # Keep exact manifests, profiles, traces and launch roots. These copied
    # libraries and source caches can be regenerated from the build arguments.
    compact_evidence(evidence)
    check_preview_scroll(build, evidence, package, profile, runtime)
    print("hub_targets: native_SDL 302_projects 300_templates pagination search duplicate_ids long_utf8_paths two_correct_child_roots console_clear_and_reopen drawer_toggles=ok")


if __name__ == "__main__":
    main()
