#!/usr/bin/env python3
"""Verify native source planning and adapter-owned rules through a real build."""
import argparse
from functools import partial
import importlib.util
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


def write(path, content):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(content if isinstance(content, str) else json.dumps(content, ensure_ascii=False), encoding="utf-8")


def call(command, ok=True):
    result = subprocess.run(list(map(str, command)), text=True, capture_output=True, timeout=180)
    if (result.returncode == 0) != ok:
        raise RuntimeError(f"Unexpected command result: {command}\n{result.stdout}\n{result.stderr}")
    return result


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--source-root", type=Path, required=True)
    parser.add_argument("--planner", type=Path, required=True)
    parser.add_argument("--compiler", required=True)
    parser.add_argument("--cmake", required=True)
    args = parser.parse_args()
    sys.path.insert(0, str(args.source_root / "tools/project"))
    from project_discovery import run
    run = partial(run, defines=["DISCOVERY_FLAG=1"])
    includes = [str(args.source_root / p) for p in ("modules/ordinary", "modules/core", "engine/sdk", "engine/source", "packages/EcsScript/Runtime", "packages/TransformEcs/Runtime")]
    with tempfile.TemporaryDirectory(prefix="tye-project-discovery-") as temporary:
        root = Path(temporary) / "项目 空间 🚀"
        root.mkdir()
        root = root.resolve()
        write(root / ".tye/project.json", dict(schemaVersion=1, id="test.discovery", name="Discovery",
            defaultLaunchProfile=".tye/Profiles/default.json", sourceRoot="Source"))
        profile = dict(schemaVersion=4, id="default", resources=dict(assetRoot="Source",
            updates=dict(watch=False, pollMilliseconds=100, maxPendingMiB=16, maxPendingMiBPerSource=8,
                maxConcurrentPrepares=2, dirtyPolicy="reject"), dataCatalogs=[], importers=[], representations=[]),
            modules=[], staticInstall=[], worlds=[dict(key="main", name="Main", validation="safe", install=[])], enabledPlugins=[])
        installed = []
        for name in ("AssemblyAuthoring", "ComponentAuthoring", "ScriptAuthoring", "DataContractAuthoring"):
            package = root / "Source/Assets/Packages" / name
            shutil.copytree(args.source_root / "packages" / name, package, ignore=shutil.ignore_patterns("__pycache__", "*.pyc"))
            manifest = json.loads((package / "plugin.json").read_text())
            installed.append(dict(manifest=f"{name}/plugin.json"))
            profile["enabledPlugins"].append(dict(id=manifest["id"], worlds=["main"]))
        inactive = root / "Source/Assets/Packages/NotSelected"
        write(inactive / "Broken.tyerule.json", "this must never be parsed")
        write(root / "Source/Assets/Packages/Disabled/plugin.json", dict(schemaVersion=2,
            id="test.disabled_package", version="1.0.0", requiredModules=[], sourceRoot="Source", projectConfiguration={}))
        write(root / "Source/Assets/Packages/Disabled/Source/Bad.tyerule.json", "must not be processed")
        installed.append(dict(manifest="Disabled/plugin.json"))
        write(root / "Source/Player.hpp", '''#pragma once
#include "ComponentDeclaration.hpp"
#include "DataDeclaration.hpp"
#include <EcsScript/include/Support/tye/ecs_script/Script.hpp>
namespace game {
struct Motion { float Speed=2; unsigned int Count=1; };
struct Alive {};
struct MoveScript { struct Fields { float Speed=3; }; Fields Data;
void Start(tye::ecs_script::ScriptContext&) {} void Update(tye::ecs_script::ScriptContext&) {} void Destroy() {} };
}
TYE_ECS_COMPONENT(game::Motion,"test.motion",1)
TYE_ECS_MARKER(game::Alive,"test.alive",1)
TYE_ECS_SCRIPT(game::MoveScript,"test.move_script",1)
TYE_DATA_CONTRACT(game::Motion,"test.motion.exchange",1,"speed=meters-per-second;count=items;space=fixture")
#if 0
TYE_ECS_COMPONENT(game::Disabled,"test.disabled",1)
#endif
''')
        write(root / "Source/Runtime.cpp", "int ProjectFunction(){return 7;}\n")
        write(root / "Source/Conditional.hpp", '#pragma once\n#include "ComponentDeclaration.hpp"\n#if DISCOVERY_FLAG\nnamespace game {struct Conditional {float Value=1;};}\nTYE_ECS_COMPONENT(game::Conditional,"test.conditional",1)\n#endif\n')
        write(root / "Source/Editor/Editor.cpp", '#error "Editor code reached runtime build"\n')
        write(root / "Source/Tests/Test.cpp", '#error "Test code reached runtime build"\n')
        write(root / ".tye/Packages/installed.json", dict(schemaVersion=2, plugins=installed))
        write(root / ".tye/Profiles/default.json", profile)
        plan_path = root / ".tye/Build/sources.json"
        planner = [args.planner, "--project-root", root, "--output", plan_path]
        call(planner)
        plan = json.loads(plan_path.read_text())
        assert len(plan["rules"]) == 4 and len(plan["owners"]) == 5
        assert all("NotSelected" not in f["path"] for f in plan["files"])
        # The launch plan also tracks editable World documents. Changing local
        # entities must not invalidate the installed component registrations.
        editable = root / "Source/Main.world"
        write(editable, dict(schemaVersion=2, entities=[]))
        plan.setdefault("inputs", []).append(str(editable))
        write(plan_path, plan)
        output = root / ".tye/Build/discovery"
        result = run(plan_path, output, args.compiler, includes, accept_schema=True)
        assert len(result["rules"]) == 4
        assert all(not entry["path"].endswith("Main.world") for entry in result["inputChecks"])
        assert any(entry["path"].endswith("Runtime.cpp") for entry in result["inputChecks"])
        assert (root / ".tye/Schemas/Components.runtime.schema.lock.json").is_file()
        assert result["sources"] == [str(root / "Source/Runtime.cpp")]
        run(plan_path, output, args.compiler, includes)
        retained = (output / "active.json").read_bytes()
        published = output / "active.json"
        published_time = published.stat().st_mtime_ns
        repeated = run(plan_path, output, args.compiler, includes)
        assert repeated["generation"] == result["generation"]
        assert published.read_bytes() == retained and published.stat().st_mtime_ns == published_time
        assert not list(output.glob("generation-*")), "An unchanged discovery left a full historical snapshot"
        extra = root / "Source/Assets/Packages/Extra"
        write(extra / "plugin.json", dict(schemaVersion=2, id="test.extra_adapter", version="1.0.0",
            requiredModules=[], sourceRoot="Source", projectConfiguration={"origin": "custom-adapter"}))
        installed.append(dict(manifest="Extra/plugin.json"))
        profile["enabledPlugins"].append(dict(id="test.extra_adapter", worlds=["main"]))
        write(root / ".tye/Packages/installed.json", dict(schemaVersion=2, plugins=installed))
        write(root / ".tye/Profiles/default.json", profile)
        rule_path = extra / "Source/Extra.tyerule.json"
        write(rule_path, dict(schemaVersion=1, id="test.extra", version=1,
            tags=["PROJECT_EXTRA"], processor="Extra.py"))
        write(extra / "Source/Extra.py", '''def discover(context):
    return {"files":{"Extra.generated.hpp":"#pragma once\\ninline int ExtraValue(){return 9;}\\n"},"roles":["runtime"]}
''')
        call(planner)
        custom = run(plan_path, output, args.compiler, includes)
        assert len(custom["rules"]) == 5
        retained = (output / "active.json").read_bytes()
        write(extra / "Source/Extra.py", 'def discover(context):\n    raise ValueError("intentional rejection")\n')
        try:
            run(plan_path, output, args.compiler, includes)
            raise AssertionError("Failed rule was accepted")
        except ValueError as error:
            assert "intentional rejection" in str(error)
        assert (output / "active.json").read_bytes() == retained
        assert not list(output.glob(".preparing-*"))
        write(extra / "Source/Extra.py", '''def discover(context):
    return {"files":{"Extra.generated.hpp":"#pragma once\\ninline int ExtraValue(){return 9;}\\n"},"roles":["runtime"]}
''')
        duplicate = json.loads(rule_path.read_text())
        duplicate["tags"] = ["TYE_ECS_COMPONENT"]
        write(rule_path, duplicate)
        try:
            run(plan_path, output, args.compiler, includes)
            raise AssertionError("Ambiguous rule tag was accepted")
        except ValueError as error:
            assert "Ambiguous" in str(error)
        assert (output / "active.json").read_bytes() == retained
        duplicate["tags"] = ["PROJECT_EXTRA"]
        duplicate["id"] = ".."
        write(rule_path, duplicate)
        try:
            run(plan_path, output, args.compiler, includes)
            raise AssertionError("A rule id escaped its generation directory")
        except ValueError as error:
            assert "identity" in str(error)
        assert (output / "active.json").read_bytes() == retained
        duplicate["id"] = "test.extra"
        duplicate["after"] = ["test.extra"]
        write(rule_path, duplicate)
        try:
            run(plan_path, output, args.compiler, includes)
            raise AssertionError("A rule dependency cycle was accepted")
        except ValueError as error:
            assert "cycle" in str(error)
        assert (output / "active.json").read_bytes() == retained
        duplicate.pop("after")
        write(rule_path, duplicate)
        # A newly added source is found without editing any component/package catalog.
        write(root / "Source/New.hpp", '#pragma once\n#include "ComponentDeclaration.hpp"\nnamespace game {struct New {float Value=1;};}\nTYE_ECS_COMPONENT(game::New,"test.new",1)\n')
        call(planner)
        try:
            run(plan_path, output, args.compiler, includes)
            raise AssertionError("A new type bypassed schema approval")
        except ValueError as error:
            assert "not locked" in str(error)
        run(plan_path, output, args.compiler, includes, accept_schema=True)
        # Run the exact generic CMake integration used by project SDK consumers.
        cmake = f'''cmake_minimum_required(VERSION 3.22)
project(DiscoveryConsumer LANGUAGES CXX)
set(TYE_PROJECT_SOURCE_PLANNER "{args.planner}")
set(TYE_PROJECT_DISCOVERY_RUNNER "{args.source_root}/tools/project/project_discovery.py")
include("{args.source_root}/cmake/packages/TyeProjectDiscovery.cmake")
set(INCLUDES {' '.join('"'+p+'"' for p in includes)})
tye_discover_project(RESULT PROJECT_ROOT "{root}" OUTPUT_DIR "${{CMAKE_BINARY_DIR}}/discovery" INCLUDE_DIRECTORIES ${{INCLUDES}} DEFINES DISCOVERY_FLAG=1)
add_executable(consumer Consumer.cpp)
target_compile_features(consumer PRIVATE cxx_std_20)
target_include_directories(consumer PRIVATE ${{INCLUDES}})
tye_attach_project_discovery("${{RESULT}}" runtime consumer)
'''
        write(root / "CMakeLists.txt", cmake)
        write(root / "Consumer.cpp", '''#include <ProjectComponents.generated.hpp>
#include <ProjectScripts.generated.hpp>
#include <DataLayouts.generated.hpp>
#include <TransformEcs/include/Support/tye/transform_ecs/TransformDataBinding.hpp>
#include <Extra.generated.hpp>
#include <tuple>
int ProjectFunction();
static_assert(std::tuple_size_v<tye::generated_component_data::Types> == 4);
static_assert(tye::generated_data_layout::Definition<game::Motion>::Layout.FieldCount==2);
int main(){return ProjectFunction()==7 && ExtraValue()==9 &&
tye::generated_script_data::Catalog.Count()==1 ? 0 : 1;}
''')
        build = root / ".tye/Build/consumer"
        profile["discovery"] = ".tye/Build/discovery/active.json"
        write(root / ".tye/Profiles/default.json", profile)
        call([args.cmake, "-S", root, "-B", build, f"-DCMAKE_CXX_COMPILER={args.compiler}"])
        call([args.cmake, "--build", build, "-j", "2"])
        call([build / "consumer"])
        first_view = build / "discovery/configured-runtime.json"
        first = json.loads(first_view.read_text())
        first_file = Path(first["generation"]) / "test.extra/Extra.generated.hpp"
        first_time = first_file.stat().st_mtime_ns
        other = root / ".tye/Build/second-consumer"
        call([args.cmake, "-S", root, "-B", other, f"-DCMAKE_CXX_COMPILER={args.compiler}"])
        latest = json.loads(published.read_text())
        assert latest["generation"] == str(other / "discovery/configured-runtime.generated")
        assert first["generation"] != latest["generation"]
        assert first_file.stat().st_mtime_ns == first_time
        call([args.cmake, "--build", build, "--clean-first", "-j", "2"])
        call([build / "consumer"])
        # A new publication retires only generated files owned by that view.
        unrelated = Path(first["generation"]) / "test.extra/notes.txt"
        write(unrelated, "foreign")
        write(extra / "Source/Extra.py", 'def discover(context):\n    return {"files":{}}\n')
        call([args.cmake, "-S", root, "-B", build, f"-DCMAKE_CXX_COMPILER={args.compiler}"])
        assert not first_file.exists() and unrelated.read_text() == "foreign"
        assert (Path(latest["generation"]) / "test.extra/Extra.generated.hpp").is_file()
        # The source-owner boundary rejects links and preserves the previous plan.
        previous = plan_path.read_bytes()
        (root / "Source/Escape.hpp").symlink_to(args.source_root / "tools/project/project_discovery.py")
        call(planner, ok=False)
        assert plan_path.read_bytes() == previous
        (root / "Source/Escape.hpp").unlink()
        # Real PM validation and source planning share the same package closure.
        def package(name, dependencies=()):
            target = root / "Source/Assets/Packages" / name
            write(target / "plugin.json", dict(schemaVersion=2, id=name, version="1.0.0",
                requiredModules=[], requiredPackages=[dict(id=d, version="1.0.0") for d in dependencies],
                sourceRoot="Source", projectConfiguration={}))
            write(target / "Source/Content.hpp", "#pragma once\n")
            installed.append(dict(manifest=f"{name}/plugin.json"))
        package("Shared")
        package("Left", ["Shared"])
        package("Right", ["Shared"])
        package("Root", ["Left", "Right"])
        write(root / ".tye/Packages/installed.json", dict(schemaVersion=2, plugins=installed))
        original_selection = profile["enabledPlugins"]
        profile["enabledPlugins"] = [dict(id="Root", worlds=["main"])]
        write(root / ".tye/Profiles/default.json", profile)
        call(planner)
        closure = json.loads(plan_path.read_text())
        assert [owner["id"] for owner in closure["owners"]][1:] == ["Shared", "Left", "Right", "Root"]
        previous = plan_path.read_bytes()
        shared_path = root / "Source/Assets/Packages/Shared/plugin.json"
        shared = json.loads(shared_path.read_text())
        shared["requiredPackages"] = [dict(id="Root", version="1.0.0")]
        write(shared_path, shared)
        assert "cycle" in call(planner, ok=False).stderr.lower()
        assert plan_path.read_bytes() == previous
        shared["requiredPackages"] = [dict(id="Missing", version="1.0.0")]
        write(shared_path, shared)
        call(planner, ok=False)
        shared["requiredPackages"] = []
        shared["version"] = "2.0.0"
        write(shared_path, shared)
        call(planner, ok=False)
        shared["version"] = "1.0.0"
        write(shared_path, shared)
        call(planner)
        assert plan_path.read_bytes() == previous
        profile["enabledPlugins"] = original_selection
    print("project discovery: selected owners, adapter rules, generic extension, generated C++ build, scopes, schema refusal, failure preservation, source escape=ok")


if __name__ == "__main__":
    main()
