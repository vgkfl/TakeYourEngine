#!/usr/bin/env python3
"""Check two projects sharing a release and adopting the next one on reopen."""
import argparse
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time
from types import SimpleNamespace

HUB = Path(__file__).resolve().parents[1]
ENGINE = HUB.parent
sys.path[:0] = [str(HUB / "tools"), str(ENGINE / "tests/external/Stage2EcsScript"),
                str(ENGINE / "tests/external/Stage2Editor")]
from publish_engine import COMMON, DEFAULT_PACKAGES, publish, refresh_module
from CheckNativeAuthoring import NativeDriver
from CheckNativePanelInteraction import quit_host
from CheckHubTargets import stop_child


def save(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value), encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--fbx-source", type=Path)
    args = parser.parse_args()
    build = args.build.resolve()
    with tempfile.TemporaryDirectory(prefix="tye-shared-engine-") as scratch:
        base = Path(scratch).resolve()
        store = base / "hub/.tye/Build/EngineStore"
        fbx_folders = []
        if args.fbx_source is not None:
            folder = base / "input/Warehouse"
            folder.mkdir(parents=True)
            shutil.copy2(args.fbx_source, folder)
            fbx_folders.append(folder)
        release = publish(build, store, COMMON, jobs=2, skip_build=True,
                          default_packages=True, fbx_folders=fbx_folders)
        packages = release / "modules/Packages"
        coast = packages / "CoastalBloom"
        descriptor = json.loads((coast / "plugin.json").read_text())
        assert descriptor["id"] == "sample.coastal_bloom"
        for dependency in ("RenderPipeline", "RenderAssets"):
            provider = json.loads((packages / dependency / "plugin.json").read_text())
            assert {"id": provider["id"], "version": provider["version"]} in descriptor["requiredPackages"]
            descriptor = provider
        for preset in ("Coastal", "Coast"):
            path = coast / "Source/Rendering" / (preset + ".pipeline.json")
            assert json.loads(path.read_text())["passes"]
            assert json.loads(path.with_suffix(".json.tyemeta").read_text())["assetId"]
        hub = base / "hub"
        shutil.copytree(ENGINE / "templates/EmptyProject", base / "templates/EmptyProject")
        local_modules = hub / ".tye/Build/Modules"
        local_modules.mkdir()
        for name, source_dir in {
            "tye_project_workspace": "bin", "tye_project_workspace_editor": "bin",
            "tye_project_default_world": "bin/default-project", "tye_ecs": "bin/default-project",
        }.items():
            for suffix in (".dylib", ".dylib.manifest.json"):
                shutil.copy2(build / source_dir / (name + suffix), local_modules)
        profiles = {}
        for name in ("Alpha", "Beta"):
            root = base / name
            subprocess.run([build / "bin/tye_hub_project_state_tests", "--create-empty", hub, name], check=True, timeout=30)
            profiles[name] = json.loads((root / ".tye/Profiles/Editor.json").read_text())
            assert json.loads((root / ".tye/runtime.json").read_text())["engineStore"] == "../hub/.tye/Build/EngineStore"
            for module in COMMON:
                assert not (root / ".tye/Build/Modules" / (module + ".dylib")).exists()
            for module in COMMON.keys() - {"tye_default_project_manager"}:
                assert any(row["manifest"] == f"shared:{module}.dylib.manifest.json"
                           for row in profiles[name]["modules"])
            catalog = json.loads((root / ".tye/Packages/installed.json").read_text())
            assert all(row["descriptor"]["id"] != "sample.coastal_bloom" for row in catalog["plugins"])
            expected_packages = DEFAULT_PACKAGES + (("Fbx",) if fbx_folders else ())
            assert {row["manifest"] for row in catalog["plugins"]} == {
                f"shared:Packages/{package}/plugin.json" for package in expected_packages}
            assert not any((root / "Source/Assets/Packages").glob("*/plugin.json"))
            if fbx_folders:
                assert json.loads((root / ".tye/project.json").read_text())["sharedAssets"] == ["Warehouse"]
                assert not list((root / "Source/Assets").rglob("*.fbx"))
                assert (release / "modules/Assets/Warehouse" / (args.fbx_source.name + ".tyeasset")).is_file()
            for package, binary in (("SceneDocument", "tye_scene_document"), ("TransformEcs", "tye_transform_ecs")):
                assert any(row["manifest"] == f"shared:Packages/{package}/Binaries/{binary}.dylib.manifest.json"
                           for row in profiles[name]["modules"])
            subprocess.run([build / "bin/tye_project_sources", "--project-root", root,
                "--output", root / ".tye/Build/test-source-plan.json"], check=True, timeout=30)
            source_plan = json.loads((root / ".tye/Build/test-source-plan.json").read_text())
            assert any(Path(owner["root"]).is_relative_to(release / "modules/Packages")
                       for owner in source_plan["owners"])

        for name in ("tye_default_project_manager", "tye_window_sdl3", "tye_editor", "tye_hub_project"):
            directory = build / "bin" / ("project_manager" if name == "tye_default_project_manager" else "")
            for suffix in (".dylib", ".dylib.manifest.json"):
                shutil.copy2(directory / (name + suffix), local_modules)
        (hub / "Source/Assets").mkdir(parents=True)
        for file in ("project.json", "runtime.json", "Profiles/Editor.json"):
            save(hub / ".tye" / file, json.loads((HUB / ".tye" / file).read_text()))
        hub_evidence = base / "hub-evidence"
        hub_evidence.mkdir()
        drivers = []
        children = []

        def open_project(name, selected, label):
            root = base / name
            evidence = base / label
            evidence.mkdir()
            driver = NativeDriver(SimpleNamespace(host=selected / "bin/tye_host",
                start_method=selected / "bin/start_methods/tye_default_start_method.dylib",
                project=root, runtime_config=root / ".tye/runtime.json",
                use_project_archive=True,
                environment={"TYE_SILENT_STARTUP": "1", "TYE_TEST_WINDOW_POINTER_PUMP": "1"}),
                evidence, label)
            drivers.append(driver)
            try:
                driver.target("Content drawer")
                if fbx_folders and label == "alpha-old":
                    driver.click(driver.target("Content drawer"))
                    driver.click(driver.target("Directory:Shared", 0))
                    driver.click(driver.target("Directory:Shared/Warehouse", 0))
                    driver.target(f"ProjectFile:Shared/Warehouse/{args.fbx_source.name}", 0)
            except RuntimeError as error:
                raise RuntimeError((evidence / (label + "-host.log")).read_text()) from error
            shadows = root / ".tye/Cache/ModuleShadow"
            for module in COMMON:
                assert not list(shadows.glob(module + ".g*.dylib"))
            return driver

        try:
            old_alpha = open_project("Alpha", release, "alpha-old")
            old_beta = open_project("Beta", release, "beta-old")
            newer = publish(build, store, COMMON | {"tye_input": ""}, jobs=2, skip_build=True,
                            default_packages=True, keep_imports=True)
            assert release != newer and release.is_dir()
            # Simulate a relink in an otherwise empty build. The post-link path
            # must not pick up unfinished siblings, or drop optional inputs.
            relink = base / "relink"
            (relink / "bin").mkdir(parents=True)
            editor = relink / "bin/tye_editor.dylib"
            sidecar = editor.with_name(editor.name + ".manifest.json")
            shutil.copy2(build / "bin" / editor.name, editor)
            subprocess.run(["install_name_tool", "-id", "@rpath/relinked_editor.dylib", editor], check=True)
            subprocess.run(["codesign", "--force", "--sign", "-", editor], check=True)
            save(sidecar, {"binary": "wrong.dylib"})
            try:
                refresh_module(relink, store, "tye_editor")
            except ValueError:
                assert (store / "current").read_text().strip() == newer.name
            else:
                raise AssertionError("A failed module update moved current")
            shutil.copy2(build / "bin" / sidecar.name, sidecar)
            before = json.loads((newer / "engine-release.json").read_text())["files"]
            newer = refresh_module(relink, store, "tye_editor")
            after = json.loads((newer / "engine-release.json").read_text())["files"]
            assert set(before) == set(after)
            assert {path for path in before if before[path] != after[path]} == {"modules/tye_editor.dylib"}
            assert release.is_dir()
            assert (store / "current").read_text().strip() == newer.name
            quit_host(old_alpha)
            assert release.is_dir() and old_beta.process.poll() is None
            profiles["Alpha"]["modules"].append(dict(manifest="shared:tye_input.dylib.manifest.json", watch=False))
            save(base / "Alpha/.tye/Profiles/Editor.json", profiles["Alpha"])
            runtime = base / "Alpha/.tye/runtime.json"
            stale = json.loads(runtime.read_text())
            stale["engineStore"] = "../absent-hub/EngineStore"
            save(runtime, stale)
            hub_driver = NativeDriver(SimpleNamespace(host=build / "bin/tye_host",
                start_method=build / "bin/start_methods/tye_default_start_method.dylib",
                project=hub, runtime_config=hub / ".tye/runtime.json", use_project_archive=True,
                environment={"TYE_SILENT_STARTUP": "1", "TYE_TEST_WINDOW_POINTER_PUMP": "1"}),
                hub_evidence, "hub")
            drivers.append(hub_driver)
            hub_driver.double_click(hub_driver.target("Alpha", 0x485542))

            def launched():
                for row in hub_driver.rows():
                    status = re.search(r"Process started: Alpha \(PID (\d+)\)", row[5])
                    if status:
                        return int(status[1])

            pid = hub_driver.wait(launched)
            children.append(pid)

            def using_release():
                result = subprocess.run(["/usr/sbin/lsof", "-nP", "-a", "-p", str(pid), "-d", "txt", "-Fn"],
                    capture_output=True, text=True)
                return f"n{newer / 'modules/tye_editor.dylib'}" in result.stdout.splitlines()

            hub_driver.wait(using_release)
            assert json.loads(runtime.read_text())["engineStore"] == "../hub/.tye/Build/EngineStore"
            stop_child(pid)
            children.remove(pid)
            hub_driver.close()
            new_alpha = open_project("Alpha", newer, "alpha-new")
            quit_host(old_beta)
            assert not release.exists() and newer.is_dir()
            quit_host(new_alpha)
            imported = base / "outside" / "Imported"
            imported.parent.mkdir()
            shutil.copytree(base / "Alpha", imported)
            imported_runtime = imported / ".tye/runtime.json"
            stale = json.loads(imported_runtime.read_text())
            stale["engineStore"] = "../missing/EngineStore"
            save(imported_runtime, stale)
            subprocess.run([build / "bin/tye_hub_project_state_tests", "--import-project", hub, imported],
                           check=True, timeout=30)
            assert json.loads(imported_runtime.read_text())["engineStore"] == "../../hub/.tye/Build/EngineStore"
            profiles["Alpha"]["modules"][0]["manifest"] = "shared:../bin/tye_host"
            save(base / "Alpha/.tye/Profiles/Editor.json", profiles["Alpha"])
            invalid = subprocess.run([newer / "bin/tye_host", "--silent", "--epochs", "1",
                "--runtime-config", base / "Alpha/.tye/runtime.json"], capture_output=True, text=True, timeout=30)
            assert invalid.returncode and "project.module_path_invalid" in invalid.stderr, invalid.stderr
            print("shared releases: two Hosts, newer release on reopen, final old lease retirement, path escape rejected")
        finally:
            for pid in children:
                stop_child(pid)
            for driver in drivers:
                driver.close()


if __name__ == "__main__":
    main()
