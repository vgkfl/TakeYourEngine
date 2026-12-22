#!/usr/bin/env python3
"""Build and publish the macOS engine release used by Hub project launches."""

import argparse
import fcntl
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

HUB = Path(__file__).resolve().parents[1]
ENGINE = HUB.parent
sys.path.insert(0, str(ENGINE / "tools/project"))
sys.path.insert(0, str(ENGINE / "tools/packaging"))
from package_kernel import cmake_cache_values, file_sha256, publish_new_directory, verify_native_dependencies
from package_bundle import inventory

COMMON = {
    "tye_default_project_manager": "project_manager",
    "tye_window_sdl3": "",
    "tye_editor": "",
    "tye_transform": "",
    "tye_render": "",
    "tye_ui": "",
}
DEFAULT_PACKAGES = (
    "AssemblyAuthoring", "ComponentAuthoring", "TransformEcs", "RenderEcs",
    "GameUi", "SceneDocument", "SceneContent", "EditorWindows",
)
# Shipped in the store only. HubProjectData::DefaultPackages controls new projects.
REFERENCE_PACKAGES = ("RenderAssets", "RenderPipeline", "CoastalBloom")


def run(*args, **kwargs):
    return subprocess.run(args, check=True, **kwargs)


def copy_image(source, target, lib):
    target.parent.mkdir(exist_ok=True, parents=True)
    shutil.copy2(source, target)
    commands = run("otool", "-l", source, capture_output=True, text=True).stdout
    rpaths = re.findall(r"cmd LC_RPATH\s+cmdsize \d+\s+path (.*?) \(offset \d+\)", commands)
    dependencies = run("otool", "-L", source, capture_output=True, text=True).stdout.splitlines()[1:]
    for line in dependencies:
        dependency = line.strip().split(" (compatibility version", 1)[0]
        if not dependency.startswith("@rpath/"):
            continue
        relative = dependency.removeprefix("@rpath/")
        if not (relative.startswith(("libtbb", "SDL3.framework/")) and ".." not in Path(relative).parts):
            continue  # Runtime module install names are checked by the dependency audit.
        dest = lib / relative
        if dest.exists():
            continue
        for rpath in rpaths:
            if Path(rpath).is_absolute() and (Path(rpath) / relative).is_file():
                dest.parent.mkdir(exist_ok=True, parents=True)
                shutil.copy2(Path(rpath) / relative, dest)
                break
        else:
            raise ValueError(f"Missing native dependency {dependency} for {source}")
    if rpaths:
        args = [arg for rpath in rpaths for arg in ("-delete_rpath", rpath)]
        run("install_name_tool", *args, "-add_rpath", "@executable_path/../lib", target)
        run("codesign", "--force", "--sign", "-", target)


def copy_package(source, target, native_libraries):
    source = source.absolute()
    if not source.is_dir() or source.is_symlink():
        raise ValueError(f"Package must be a regular directory: {source}")
    files = inventory(source)
    package = json.loads((source / "plugin.json").read_text(encoding="utf-8"))
    if (package.get("schemaVersion") != 2 or not package.get("id") or
            not package.get("version") or not isinstance(package.get("projectConfiguration"), dict)):
        raise ValueError(f"Package must include a source and configuration manifest: {source}")
    source_root = Path(package["sourceRoot"])
    if (source_root.is_absolute() or ".." in source_root.parts or not source_root.parts or
            not (source / source_root).is_dir()):
        raise ValueError(f"Package source root is invalid: {source}")
    binaries = {path for path in files if path.startswith("Binaries/") and path.endswith(".dylib")}
    manifests = {path for path in files if path.startswith("Binaries/") and path.endswith(".dylib.manifest.json")}
    for manifest in manifests:
        image = manifest.removesuffix(".manifest.json")
        metadata = json.loads((source / manifest).read_text(encoding="utf-8"))
        if image not in binaries or metadata.get("schemaVersion") != 10 or metadata.get("binary") != Path(image).name:
            raise ValueError(f"Package module manifest does not match a compiled library: {manifest}")
    if binaries and not any(path.startswith("Runtime/") and
                            Path(path).suffix in (".cpp", ".c", ".mm", ".cc", ".cxx") for path in files):
        raise ValueError(f"Package with native libraries needs their source files: {source}")
    importer_names = set()
    registration = "Source/Registration.generated.json"
    if registration in files:
        resources = json.loads((source / registration).read_text(encoding="utf-8"))["resources"]
        for key in ("dataCatalogs", "importers"):
            for item in resources.get(key, []):
                library = item["library"]
                if Path(library).name != library or f"Binaries/{library}" not in binaries:
                    raise ValueError(f"Resource registration has no matching packaged library: {library}")
                importer_names.add(f"Binaries/{library}")
    if binaries - {path.removesuffix(".manifest.json") for path in manifests} - importer_names:
        raise ValueError(f"Native library lacks module or resource registration: {source}")
    shutil.copytree(source, target)
    if inventory(target) != files or inventory(source) != files:
        raise ValueError(f"Package changed while publishing: {source}")
    for binary in sorted(binaries):
        copy_image(source / binary, target / binary, native_libraries)
    if inventory(source) != files:
        raise ValueError(f"Package changed while staging its libraries: {source}")


def prepare_fbx(source, staging, work, build):
    source = source.absolute()
    if not source.is_dir() or source.is_symlink():
        raise ValueError(f"An FBX import requires a directory: {source}")
    files = inventory(source)
    models = [path for path in files if Path(path).suffix.lower() == ".fbx"]
    if not models or "asset.json" in files or any(path.endswith(".tyeasset") for path in files):
        raise ValueError(f"Select an FBX source folder with at least one .fbx: {source}")
    relative = Path("Shared") / source.name
    assets = work / "sources"
    copied_source = assets / relative
    shutil.copytree(source, copied_source)
    if inventory(copied_source) != files or inventory(source) != files:
        raise ValueError(f"FBX source changed during import: {source}")
    bundle = staging / "modules/Packages/Fbx"
    registration = json.loads((bundle / "Source/Registration.generated.json").read_text())["resources"]
    catalog, = registration["dataCatalogs"]
    importer, = registration["importers"]
    library = build / "package-bundles/Fbx/Binaries" / importer["library"]
    if importer["library"] != catalog["library"]:
        raise ValueError("FBX import requires a matching importer and catalog binary.")
    cache = work / "cache"
    run(build / "bin/tye_prepare_shared_fbx", assets, cache, library,
        catalog["id"], catalog["buildId"], importer["id"], importer["buildId"],
        importer["version"], timeout=180)
    for model in models:
        prepared = cache / "Imported" / relative / (model + ".tyeasset")
        shutil.move(prepared, copied_source / (model + ".tyeasset"))
    (copied_source / "asset.json").write_text(json.dumps(
        {"schemaVersion": 1, "sources": models}, ensure_ascii=False) + "\n", encoding="utf-8")
    target = staging / "modules/Assets" / source.name
    target.parent.mkdir(parents=True, exist_ok=True)
    copied_source.rename(target)


def publish(build, store, modules, jobs, skip_build, packages=(), default_packages=False,
            fbx_folders=(), keep_imports=False):
    values = cmake_cache_values((build / "CMakeCache.txt").read_text())
    if Path(values["CMAKE_HOME_DIRECTORY"]).resolve() != ENGINE.resolve():
        raise ValueError("Select a TYE CMake build directory.")
    cmake = values["CMAKE_COMMAND"]
    supplied = {p.name for p in packages}
    bundled = DEFAULT_PACKAGES + tuple(name for name in REFERENCE_PACKAGES if name not in supplied)
    if not skip_build:
        targets = ["tye_host", "tye_module_sdk", *modules]
        if default_packages:
            targets.extend(f"tye_package_{name}" for name in bundled)
        if fbx_folders:
            targets.extend(("tye_package_Fbx", "tye_prepare_shared_fbx"))
        # A full release (including a sandbox build) must not publish intermediate links.
        run(cmake, "--build", build, "--parallel", str(jobs), "--target", *targets,
            env=dict(os.environ, TYE_HUB_BATCH_PUBLISH="1"))
    sources = [build / "package-bundles" / name for name in bundled] if default_packages else []
    sources.extend(packages)
    for folders in (sources, fbx_folders):
        if (any(not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9_.-]{0,127}", folder.name) for folder in folders)
                or len({folder.name.casefold() for folder in folders}) != len(folders)):
            raise ValueError("Shared folders require unique, path-safe names.")
    store.mkdir(exist_ok=True, parents=True)
    leases = store / "leases"
    leases.mkdir(exist_ok=True)
    if leases.is_symlink():
        raise ValueError("The release lease directory must belong to the store.")
    current = store / "current"
    if current.is_symlink():
        raise ValueError("The Hub release pointer cannot be a symbolic link.")
    previous = current.read_text().strip() if keep_imports and current.is_file() else None
    if previous is not None and not re.fullmatch(r"[0-9a-f]{64}", previous):
        raise ValueError("The previous Hub release ID is invalid.")
    with tempfile.TemporaryDirectory(prefix=".engine-preparing-", dir=store) as temp:
        staging = Path(temp) / "release"
        bin_dir = build / "bin"
        lib = staging / "lib"
        copy_image(bin_dir / "tye_host", staging / "bin/tye_host", lib)
        start = "start_methods/tye_default_start_method.dylib"
        copy_image(bin_dir / start, staging / "bin" / start, lib)
        licenses = staging / "licenses"
        licenses.mkdir()
        shutil.copy2(Path(values["TYE_ONETBB_SOURCE_DIR"]) / "LICENSE.txt",
                     licenses / "oneTBB-LICENSE.txt")
        shutil.copy2(Path(values["SDL3_DIR"]).parents[2] / "LICENSE.txt",
                     licenses / "SDL3-LICENSE.txt")
        shutil.copy2(ENGINE / "modules/core/Render/Metal/base/InfernuxLightingNotice.md", licenses)
        for name, subdirectory in modules.items():
            binary = name + ".dylib"
            original = bin_dir / subdirectory / binary
            copy_image(original, staging / "modules" / binary, lib)
            sidecar = binary + ".manifest.json"
            shutil.copy2(original.with_name(sidecar), staging / "modules" / sidecar)
        for package in sources:
            copy_package(package, staging / "modules/Packages" / package.name, lib)
        if previous is not None:
            for kind, inputs in (("Packages", sources), ("Assets", fbx_folders)):
                source_root = store / previous / "modules" / kind
                if not source_root.is_dir():
                    continue
                replaced = {entry.name.casefold() for entry in inputs}
                for folder in sorted(source_root.iterdir()):
                    if folder.name.casefold() in replaced:
                        continue
                    target = staging / "modules" / kind / folder.name
                    if folder.is_symlink() or not folder.is_dir():
                        raise ValueError(f"Invalid published folder: {folder}")
                    files = inventory(folder)
                    shutil.copytree(folder, target)
                    if inventory(target) != files or inventory(folder) != files:
                        raise ValueError(f"Published folder changed during preparation: {folder}")
        if fbx_folders:
            destination = staging / "modules/Packages/Fbx"
            if not destination.is_dir():
                copy_package(build / "package-bundles/Fbx", destination, lib)
            for index, folder in enumerate(fbx_folders):
                prepare_fbx(folder, staging, Path(temp) / str(index), build)
        for component in ("ModuleSdk", "ProjectManagerContract"):
            run(cmake, "--install", build, "--prefix", staging / "sdk", "--component", component,
                stdout=subprocess.DEVNULL)
        prepared = prepare_release(staging)
        with os.fdopen(os.open(store / ".lock", os.O_CREAT | os.O_RDWR | os.O_NOFOLLOW, 0o600), "r+") as gate:
            fcntl.flock(gate, fcntl.LOCK_EX)
            if current.is_symlink() or (keep_imports and
                    (current.read_text().strip() if current.is_file() else None) != previous):
                raise ValueError("Another Hub release was published during preparation. Retry the import.")
            return commit_release(store, staging, *prepared)


def prepare_release(staging):
    verify_native_dependencies(staging, extra_roots=("modules",))
    env = {k: v for k, v in os.environ.items() if not k.startswith(("DYLD_", "LD_"))}
    run(staging / "bin/tye_host", "--silent", "--epochs", "1", env=env, cwd=staging)
    records = {p.relative_to(staging).as_posix(): file_sha256(p)
               for p in sorted(staging.rglob("*")) if p.is_file()}
    receipt = json.dumps({"schemaVersion": 1, "files": records}, sort_keys=True)
    identity = hashlib.sha256(receipt.encode()).hexdigest()
    (staging / "engine-release.json").write_text(receipt + "\n")
    (staging / "release-id").write_text(identity + "\n")
    return identity, receipt, records


def commit_release(store, staging, identity, receipt, records):
    """The caller holds the store's exclusive gate until current is replaced."""
    current = store / "current"
    leases = store / "leases"
    published = store / identity
    if published.exists():
        if (published.is_symlink() or (published / "engine-release.json").read_text() != receipt + "\n" or
            any((published / path).is_symlink() or file_sha256(published / path) != digest
                for path, digest in records.items())):
            raise ValueError("An existing release with this identity has changed.")
    else:
        publish_new_directory(staging, published)
    os.close(os.open(leases / (identity + ".lock"), os.O_CREAT | os.O_RDWR | os.O_NOFOLLOW, 0o600))
    pointer = staging.parent / "current"
    pointer.write_text(identity + "\n")
    os.replace(pointer, current)
    for path in store.iterdir():
        if path == published or path.is_symlink() or not re.fullmatch(r"[0-9a-f]{64}", path.name):
            continue
        marker = path / "release-id"
        if not marker.is_file() or marker.is_symlink() or marker.read_text() != path.name + "\n":
            continue
        lock = leases / (path.name + ".lock")
        if not lock.is_file():
            continue
        with os.fdopen(os.open(lock, os.O_RDONLY | os.O_NOFOLLOW), "r") as lease:
            try:
                fcntl.flock(lease, fcntl.LOCK_EX | fcntl.LOCK_NB)
            except BlockingIOError:
                continue
            shutil.rmtree(path)
    return published


def refresh_module(build, store, name):
    """Adopt one completed link and its sidecar without reading other in-flight targets."""
    if name not in COMMON:
        raise ValueError(f"Not a shared engine target: {name}")
    current = store / "current"
    if current.is_symlink():
        raise ValueError("The Hub release pointer cannot be a symbolic link.")
    if not current.exists():
        print(f"Hub store not initialized at {store}. Run publish_engine.py --build {build} --store {store}.")
        return None
    binary = name + ".dylib"
    sidecar = binary + ".manifest.json"
    source = build / "bin" / COMMON[name]
    # Multiple independent targets may finish at the same time. Read the base
    # only after acquiring the gate, so each release includes the preceding link.
    with os.fdopen(os.open(store / ".lock", os.O_RDWR | os.O_NOFOLLOW), "r+") as gate:
        fcntl.flock(gate, fcntl.LOCK_EX)
        pointer = current.read_text(encoding="ascii")
        if not re.fullmatch(r"[a-f0-9]{64}\n", pointer):
            raise ValueError("Invalid Hub engine release pointer.")
        previous = store / pointer.strip()
        if (previous.is_symlink() or (store / "leases").is_symlink() or
                (previous / "release-id").read_text() != pointer):
            raise ValueError("Invalid Hub engine release.")
        receipt = (previous / "engine-release.json").read_bytes().removesuffix(b"\n")
        if hashlib.sha256(receipt).hexdigest() != previous.name:
            raise ValueError("Hub release receipt changed.")
        original = json.loads(receipt)["files"]
        with tempfile.TemporaryDirectory(prefix=".engine-preparing-", dir=store) as temp:
            staging = Path(temp) / "release"
            shutil.copytree(previous, staging, symlinks=True)
            (staging / "engine-release.json").unlink()
            (staging / "release-id").unlink()
            if any(path.is_symlink() for path in staging.rglob("*")):
                raise ValueError("Unexpected symlink in Hub release.")
            modules = staging / "modules"
            old = json.loads((modules / sidecar).read_text())
            inputs = {path: file_sha256(path) for path in (source / binary, source / sidecar)}
            updated = json.loads((source / sidecar).read_text())
            if (updated.get("binary") != binary or
                    any(updated.get(k) != old[k] for k in ("schemaVersion", "id", "kind", "abi"))):
                raise ValueError(f"Incompatible {name} manifest. Publish a full engine release.")
            copy_image(source / binary, modules / binary, staging / "lib")
            shutil.copy2(source / sidecar, modules / sidecar)
            if any(file_sha256(path) != digest for path, digest in inputs.items()):
                raise ValueError(f"{name} changed during publication.")
            prepared = prepare_release(staging)
            records = prepared[2]
            for filename in (binary, sidecar):
                original["modules/" + filename] = records["modules/" + filename]
            if original != records:
                raise ValueError("Release contents or native dependencies changed. Publish a full release.")
            return commit_release(store, staging, *prepared)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, default=HUB / ".build")
    parser.add_argument("--store", type=Path, default=HUB / ".tye/Build/EngineStore")
    parser.add_argument("--refresh-module", choices=COMMON, help="update only one linked Hub module")
    parser.add_argument("--module", action="append", default=[], help="also publish this TYE library target")
    parser.add_argument("--package", type=Path, action="append", default=[],
                        help="validate and publish a complete additional package directory")
    parser.add_argument("--fbx", type=Path, action="append", default=[],
                        help="import and publish an FBX source directory with prepared resources")
    parser.add_argument("--jobs", type=int, default=4)
    parser.add_argument("--skip-build", action="store_true", help="stage previously built targets")
    args = parser.parse_args()
    if sys.platform != "darwin" or args.jobs < 1 or any(not re.fullmatch(r"tye_[a-z0-9_]+", n) for n in args.module):
        parser.error("macOS, a positive job count and native module target names are required")
    if args.refresh_module:
        if os.environ.get("TYE_HUB_BATCH_PUBLISH") == "1":
            return
        if args.module or args.package or args.fbx:
            parser.error("--refresh-module cannot include other release inputs")
        result = refresh_module(args.build.resolve(strict=True), args.store.resolve(), args.refresh_module)
        if result:
            print(f"Hub shared {args.refresh_module}: {result}")
        return
    modules = COMMON | {n: "" for n in args.module if n not in COMMON}
    result = publish(args.build.resolve(strict=True), args.store.resolve(), modules, args.jobs,
                     args.skip_build, args.package, default_packages=True,
                     fbx_folders=args.fbx, keep_imports=True)
    print(result)


if __name__ == "__main__":
    main()
