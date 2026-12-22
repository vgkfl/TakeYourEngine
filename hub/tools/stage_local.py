#!/usr/bin/env python3
"""Stage locally built module binaries into the Hub project."""

import argparse
from pathlib import Path
import sys


ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT.parent / "tools/project"))
from stage_local_transaction import stage_files
from package_bundle import publish as publish_package,inventory as package_inventory
MODULES = ("tye_window_sdl3", "tye_editor", "tye_hub_project", "tye_project_workspace", "tye_project_workspace_editor",
           "tye_project_default_world", "tye_ecs", "tye_transform", "tye_render", "tye_ui")
DEFAULT_PROJECT_MODULES = {"tye_project_default_world", "tye_ecs"}
LIGHTING_NOTICE = ROOT.parent / "modules/core/Render/Metal/base/InfernuxLightingNotice.md"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-bin", type=Path, required=True)
    parser.add_argument("--replace-staged", action="store_true")
    args = parser.parse_args()
    build_bin = args.build_bin.resolve(strict=True)
    sources = []
    manager = build_bin / "project_manager" / "tye_default_project_manager.dylib"
    for binary in (manager, *((build_bin / "default-project" if name in DEFAULT_PROJECT_MODULES else build_bin) /
                             f"{name}.dylib" for name in MODULES)):
        for source in (binary, Path(str(binary) + ".manifest.json")):
            if not source.is_file() or source.is_symlink():
                parser.error(f"missing regular build artifact: {source}")
            target = ROOT / ".tye/Build/Modules" / source.name
            if target.is_symlink():
                parser.error(f"staged target is a symlink: {target}")
            sources.append((source, target))
    # Retain the upstream licence with the local binary distribution as well
    # as the reusable project source. The app still uses this staged workspace.
    packages=[]
    for name in ('AssemblyAuthoring','ComponentAuthoring','TransformEcs','RenderEcs','GameUi','SceneDocument','SceneContent','EditorWindows'):
        package=build_bin.parent/'package-bundles'/name
        if not (package/'plugin.json').is_file():parser.error(f'missing package bundle: {package}')
        package_inventory(package)
        packages.append((package,ROOT/'.tye/Build/PackageBundles'/name))
    for target in (ROOT / ".tye/Build/Modules/tye_render.dylib.NOTICE.md",
                   ROOT.parent / "TYE Hub.app/Contents/Resources/InfernuxLightingNotice.md"):
        if not LIGHTING_NOTICE.is_file() or LIGHTING_NOTICE.is_symlink():
            parser.error(f"missing regular licence notice: {LIGHTING_NOTICE}")
        if target.is_symlink():
            parser.error(f"staged target is a symlink: {target}")
        sources.append((LIGHTING_NOTICE, target))
    stage_files(sources, ROOT, args.replace_staged,
                extra_roots=(ROOT.parent / "TYE Hub.app",))
    for source,target in packages:publish_package(source,target)
    print(f"verified {len(sources)} Hub artifacts and {len(packages)} complete package bundles")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
