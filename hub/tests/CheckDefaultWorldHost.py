#!/usr/bin/env python3
"""Exercise the standard empty World through the real local Host, offline."""

import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import sys


# The product's default layout keeps Game behind the World tab. This fixture
# deliberately displays both views, so the existing visibility/presentation
# assertions exercise two actual targets without depending on default tab focus.
DUAL_VIEW_LAYOUT = """[Window][tye_world_view]
Pos=0,108
Size=637,584
Collapsed=0
DockId=0x00000001,0

[Window][tye_game_view]
Pos=642,108
Size=638,584
Collapsed=0
DockId=0x00000002,0

[Window][##editor-dock-host]
Pos=0,108
Size=1280,584
Collapsed=0

[Window][tye_workspace_2]
ViewportPos=150,150
ViewportId=0xAAA00002
Size=300,400
Collapsed=0

[Docking][Data]
DockSpace ID=0xEECE0C4A Window=0xA59A0534 Pos=116,228 Size=1280,584 Split=X
  DockNode ID=0x00000001 Parent=0xEECE0C4A SizeRef=637,584 CentralNode=1
  DockNode ID=0x00000002 Parent=0xEECE0C4A SizeRef=638,584
"""


def write_json(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value, indent=2) + "\n", encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--skeleton", type=Path, required=True)
    parser.add_argument("--packages", type=Path, required=True)
    parser.add_argument("--manager", type=Path, required=True)
    parser.add_argument("--host", type=Path, required=True)
    parser.add_argument("--ecs", type=Path)
    parser.add_argument("--transform", type=Path)
    parser.add_argument("--default-scene", action="store_true")
    args = parser.parse_args()
    if bool(args.ecs) != bool(args.transform):
        parser.error("--ecs and --transform must be provided together")
    # Subprocesses run from the copied project, not the invocation directory.
    args.host = args.host.resolve(strict=True)
    root = Path(tempfile.mkdtemp(prefix="tye-default-world-host-"))
    try:
        project = root / "Project"
        shutil.copytree(args.skeleton, project)
        modules = project / ".tye/Build/Modules"
        modules.mkdir(parents=True)
        names = ["tye_window_sdl3", "tye_editor", "tye_project_workspace", "tye_project_workspace_editor"]
        if args.default_scene:
            names += ["tye_render", "tye_ecs", "tye_transform", "tye_transform_ecs", "tye_project_default_world", "tye_ui", "tye_scene_document"]
        extra = [args.ecs, args.transform] if args.ecs else []
        if extra and 'tye_transform_ecs' not in names:names.append('tye_transform_ecs')
        def package(name):
            directory = args.packages / "default-project" if args.default_scene and name in {
                "tye_project_default_world", "tye_ecs"} else args.packages
            return directory / (name + ".dylib")
        for binary in [args.manager, *(package(name) for name in names), *extra]:
            for source in [binary, Path(str(binary) + ".manifest.json")]:
                if not source.is_file() or source.is_symlink():
                    raise AssertionError(f"missing local module package: {source}")
                shutil.copy2(source, modules / source.name)
        profile = {
            "schemaVersion": 3, "id": "test.default-world.editor",
            "resources": {
                "assetRoot": "Source/Assets",
                "updates": {"watch": False, "pollMilliseconds": 250,
                            "maxPendingMiB": 16, "maxPendingMiBPerSource": 8,
                            "maxConcurrentPrepares": 1, "dirtyPolicy": "reject"},
                "dataCatalogs": [], "importers": [], "representations": [],
            },
            "modules": [{"manifest": f".tye/Build/Modules/{name}.dylib.manifest.json",
                         "watch": False} for name in names],
            "staticInstall": ["tye.window.sdl3", "tye.editor", "tye.project.workspace"],
            "worlds": [{"key": "main", "name": "Default World", "validation": "safe",
                        "content": "Source/Assets/Worlds/Default.world",
                        "startActive": False, "install": ["tye.window.sdl3", "tye.editor", "tye.project.workspace.editor"],
                        "commandPortDependencies": []}],
        }
        if extra:
            profile["modules"] += [{"manifest": f".tye/Build/Modules/{binary.name}.manifest.json",
                                    "watch": False} for binary in extra]
            profile["worlds"][0]["install"] += ["tye.ecs", "tye.transform", "tye.transform.ecs"]
            profile["worlds"][0]["commandPortDependencies"] = [
                {"firstModule": "tye.project.workspace.editor",
                 "firstPort": "tye.project.workspace.editor.apply_edits",
                 "secondModule": "tye.ecs", "secondPort": "tye.ecs.command.structural_commit",
                 "activationModule": "tye.ecs"},
                {"firstModule": "tye.ecs", "firstPort": "tye.ecs.command.structural_commit",
                 "secondModule": "tye.transform.ecs", "secondPort": "tye.transform.command.propagate",
                 "activationModule": "tye.transform"},
                {"firstModule": "tye.transform.ecs", "firstPort": "tye.transform.command.propagate",
                 "secondModule": "tye.project.workspace.editor",
                 "secondPort": "tye.project.workspace.editor.publish",
                 "activationModule": "tye.transform"},
                {"firstModule": "tye.ecs", "firstPort": "tye.ecs.command.structural_commit",
                 "secondModule": "tye.project.workspace.editor",
                 "secondPort": "tye.project.workspace.editor.publish",
                 "activationModule": "tye.ecs"},
            ]
        if args.default_scene:
            binding = json.loads((project / "Source/Assets/DefaultWorld/Bindings.json").read_text())
            profile["resources"].update(binding["resources"])
            registration=json.loads((args.packages.parent/'package-bundles/SceneDocument/Source/Registration.generated.json').read_text())
            for key in ('dataCatalogs','importers','representations'):
                for row in registration['resources'][key]:
                    item=dict(row)
                    if 'library' in item:item['library']='.tye/Build/Modules/'+Path(item['library']).name
                    profile['resources'][key].append(item)
            profile["staticInstall"].insert(0, "tye.render")
            world=json.loads((project/'Source/Assets/Worlds/Default.world').read_text())
        else:
            world={"schemaVersion":2,"name":"Default World","validation":"safe",
                "install":profile['worlds'][0]['install'],"optionalCommands":[],
                "commandPortDependencies":profile['worlds'][0]['commandPortDependencies'],"entities":[],"instances":[]}
        write_json(project/'Source/Assets/Worlds/Default.world',world)
        secondary={**world,'name':'Secondary World'}
        write_json(project/'Source/Assets/Worlds/Secondary.world',secondary)
        write_json(project/'Source/Assets/Worlds/Secondary.world.tyemeta',
            {'schemaVersion':1,'assetId':'e88a9a014b0642ae819570f6506d35a2'})
        profile['schemaVersion']=5
        profile['enabledPlugins']=[]
        profile['worlds'][0]={key:profile['worlds'][0][key] for key in ('key','content','startActive')}
        profile["worlds"].append({**profile["worlds"][0], "key": "secondary",
                                  "content": "Source/Assets/Worlds/Secondary.world"})
        write_json(project / ".tye/project.json", {
            "schemaVersion": 1, "id": "test.default-world", "name": "Empty World Test",
            "defaultLaunchProfile": ".tye/Profiles/Editor.json", "cacheRoot": ".tye/Cache",
        })
        runtime = project / ".tye/runtime.json"
        write_json(runtime, {
            "schemaVersion": 5,
            # Use the module budget of a project created through Hub.
            "budget": {"module": {"softMiB": 256, "admissionMiB": 384, "hardMiB": 448}},
            "projectManager": {"manifest": f".tye/Build/Modules/{args.manager.name}.manifest.json",
                               "launchProfile": ".tye/Profiles/Editor.json",
                               "restartOnChange": False},
        })
        # Reuse the saved layout across process restarts. Saved docking slots
        # must not reopen World/Game viewports while no World is active.
        runs = [("inactive", False), ("active", True),
                ("multi-world", True), ("reopened", False)]
        for label, active in runs:
            profile["worlds"][0]["startActive"] = active
            profile["worlds"][1]["startActive"] = label == "multi-world"
            expected_worlds = 2 if label == "multi-world" else int(active)
            write_json(project / ".tye/Profiles/Editor.json", profile)
            output = root / (label + ".json")
            ui_trace = root / (label + ".ui.log")
            layout = project / ".tye/User/layout.ini"
            layout.parent.mkdir(parents=True, exist_ok=True)
            if not layout.exists():
                layout.write_text(DUAL_VIEW_LAYOUT, encoding="utf-8")
            environment = dict(os.environ, TYE_TEST_HOST_DAG_EXPORT=str(output),
                               TYE_TEST_STAGE2_EDITOR_UI_TRACE=str(ui_trace),
                               TYE_TEST_EDITOR_NATIVE_FOCUS_STATE=str(root / (label + ".native.json")),
                               TYE_TEST_EDITOR_WIDGET_TARGETS=str(root / (label + ".widgets.txt")),
                               TYE_TEST_DEFAULT_WORLD_TRACE=str(root / (label + ".scene.log")),
                               TYE_TEST_RENDER_RESOURCE_STATS=str(root / (label + ".resources.log")),
                               TYE_EDITOR_LAYOUT_PATH=str(layout))
            command = [str(args.host.resolve()), "--runtime-config", str(runtime), "--epochs", "32"]
            if label == "inactive":
                # Exercise the public CLI independently of CTest's environment.
                environment["TYE_SILENT_STARTUP"] = "0"
                command.append("--silent")
            completed = subprocess.run(
                command,
                cwd=project, env=environment, capture_output=True, text=True, timeout=30)
            (root / (label + ".log")).write_text(
                completed.stdout + completed.stderr, encoding="utf-8")
            if completed.returncode != 0:
                raise AssertionError(f"Host failed with active={active}: {completed.stderr}")
            if label == "inactive" or environment.get("TYE_SILENT_STARTUP") == "1":
                native = json.loads((root / (label + ".native.json")).read_text())
                if native["appActive"] or native["keyboardId"] or any(window["visible"] for window in native["windows"]):
                    raise AssertionError(f"Silent Host showed or activated a native window: {native}")
                if active and len(native["windows"]) != 1:
                    raise AssertionError("Startup opened a separate native World or Inspector")
            if active:
                rows = [line.split("|") for line in (root / (label + ".widgets.txt")).read_text().splitlines()]
                documents = [row for row in rows if len(row) == 7 and row[5] == "World document:"]
                panels = [row for row in rows if len(row) == 7 and row[5] == "World panel:"]
                if (len(documents) != expected_worlds or any(row[6] != "0" for row in documents)
                        or not panels or any(row[6] != "docked" for row in panels)):
                    raise AssertionError("World tabs or their tool panels escaped their startup dock")
            snapshot = json.loads(output.read_text(encoding="utf-8"))
            if len(snapshot["worlds"]["items"]) != expected_worlds:
                raise AssertionError("World activation did not match the explicit profile selection")
            if not snapshot["worlds"]["complete"] or not snapshot["scheduler"]["complete"]:
                raise AssertionError("Host diagnostics were incomplete")
            if snapshot["runtime"]["lastFailure"] is not None or snapshot["scheduler"]["failure"] is not None:
                raise AssertionError("Host runtime or scheduler reported a failure")
            frames = [line.split() for line in ui_trace.read_text(encoding="utf-8").splitlines()]
            if not frames or not all(len(frame) == 8 and frame[0] == "frame" for frame in frames):
                raise AssertionError(f"missing or malformed native viewport evidence: {label}")
            expected_views = ["1", "1"] if active else ["0", "0"]
            if frames[-1][4:6] != expected_views:
                raise AssertionError(f"World/Game visibility did not match {label} startup: {frames[-1]}")
            if not active and (frames[-1][3] != "0" or frames[-1][6:8] != ["0", "0"]):
                raise AssertionError("empty viewport shells published a World rendering/input target")
            if args.default_scene and active:
                if (root / (label + ".scene.log")).read_text().splitlines() != ["entities=4 sky=1 lights=1 cubes=2"] * expected_worlds:
                    raise AssertionError("default scene was not created exactly once")
                if frames[-1][6:8] != ["1", "1"]:
                    raise AssertionError("the active default scene has no real World/Game presentation targets")
                resources = [dict(field.split("=", 1) for field in line.split())
                             for line in (root / (label + ".resources.log")).read_text().splitlines()]
                if len(resources) != expected_worlds or len({row["render_id"] for row in resources}) != expected_worlds:
                    raise AssertionError("active Worlds did not receive independent render identities")
                if any(row["mesh_uploads"] != "1" or row["meshes"] != "1" or row["image_uploads"] != "0" for row in resources):
                    raise AssertionError("default Worlds failed to share the immutable cube GPU resource")
                commands = [command for host in snapshot["scheduler"]["systemHosts"] for command in host["commands"]]
                if any(command["name"] == "Render.Prepare" for command in commands):
                    raise AssertionError("obsolete Render-owned ECS extraction remains in the production graph")
        profile["worlds"][0]["startActive"] = False
        profile["worlds"][1]["startActive"] = False
        write_json(project / ".tye/Profiles/Editor.json", profile)
        write_json(project / "Source/Assets/Worlds/Other.world", {"schemaVersion": 1, "controls": []})
        for leaf, expected in [("Default.world", 1), ("Other.world", 0)]:
            output = root / (leaf + ".diagnostics.json")
            trace = root / (leaf + ".open.log")
            panels = root / (leaf + ".panels.log")
            env = dict(os.environ, TYE_TEST_HOST_DAG_EXPORT=str(output),
                       TYE_TEST_DEFAULT_WORLD_TRACE=str(root / (leaf + ".scene.log")),
                       TYE_TEST_WORLD_OPEN_TRACE=str(trace),
                       TYE_TEST_PROJECT_EDITOR_PANELS_TRACE=str(panels),
                       TYE_TEST_STAGE2_EDITOR_OPEN_FILE=f"Source/Assets/Worlds/{leaf}",
                       TYE_EDITOR_LAYOUT_PATH=str(root / (leaf + ".layout.ini")))
            # A bounded open smoke run, not a trace-storage pressure test.
            # 240 active UI epochs hit export formatting failure; the existing
            # export arena is bounded to 8 MiB. Keep this smoke workload bounded.
            # The lit fixture has more Commands per epoch. Keep the same live
            # open assertions inside the existing 8 MiB diagnostic arena.
            epochs = "48" if args.default_scene else "96"
            result = subprocess.run([str(args.host), "--runtime-config", str(runtime), "--epochs", epochs],
                                    cwd=project, env=env, capture_output=True, text=True, timeout=45)
            (root / (leaf + ".host.log")).write_text(result.stdout + result.stderr, encoding="utf-8")
            if result.returncode:
                raise AssertionError(f"live World open failed: {result.returncode}")
            snapshot = json.loads(output.read_text(encoding="utf-8"))
            if len(snapshot["worlds"]["items"]) != expected:
                raise AssertionError("live open activated the wrong number of Worlds")
            if not snapshot["worlds"]["complete"] or not snapshot["scheduler"]["complete"]:
                raise AssertionError("live World open diagnostics were incomplete")
            if snapshot["runtime"]["lastFailure"] is not None or snapshot["scheduler"]["failure"] is not None:
                raise AssertionError("live World open failed in the runtime or scheduler")
            lines = trace.read_text(encoding="utf-8").splitlines() if trace.exists() else []
            if len(lines) != 1 or int(lines[0].split(" ", 6)[5]) != expected:
                raise AssertionError(f"World open did not finish with one correct UI outcome: {lines}")
            if expected and lines[0].split(" ", 6)[2] != "main":
                raise AssertionError(f"World open selected a different profile binding: {lines}")
            if expected and panels.read_text(encoding="utf-8").splitlines() != [
                    f"Hierarchy=1 Inspector=2 World=3 Game=4 ecs={int(bool(extra) or args.default_scene)} transform={int(bool(extra) or args.default_scene)}"]:
                raise AssertionError("the template did not publish its own complete basic window set")
            if expected and args.default_scene and (root / (leaf + ".scene.log")).read_text().splitlines() != [
                    "entities=4 sky=1 lights=1 cubes=2"]:
                raise AssertionError("live World activation did not assemble the authored default scene")
        if args.default_scene:
            sys.path.insert(0, str(args.skeleton.resolve().parents[1] / 'tests/external/Stage2Editor'))
            from CheckWorldDocumentInput import check_documents
            check_documents(project, args.host, root / 'document-input')
        print("default_world_host: inactive=0 active=1 reopened=0 empty_views=0 live_open=1 unbound=0 real_host=ok")
    except BaseException:
        print(f"Default World failure evidence retained at {root}")
        raise
    else:
        shutil.rmtree(root)


if __name__ == "__main__":
    main()
