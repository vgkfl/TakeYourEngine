#!/usr/bin/env python3
"""Build, verify and publish a kernel-only runtime directory from a profile."""

import argparse
from contextlib import contextmanager
import ctypes
import errno
import hashlib
import json
import os
import re
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

from kernel_profile import canonical_profile, feature_manifest, load_profile, write_if_changed


ROOT = Path(__file__).resolve().parents[2]


def file_sha256(path):
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def run(argv, **kwargs):
    return subprocess.run([str(item) for item in argv], check=True, **kwargs)


@contextmanager
def package_build_lock(build):
    import fcntl
    build.parent.mkdir(parents=True, exist_ok=True)
    # Keep the inode after release: unlinking an advisory lock can admit a
    # third writer while another process still holds the original inode.
    lock = build.with_name(f".{build.name}.kernel-package.lock")
    descriptor = os.open(lock, os.O_CREAT | os.O_RDWR | os.O_NOFOLLOW, 0o600)
    try:
        try:
            fcntl.flock(descriptor, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError as error:
            raise ValueError(f"Kernel build is already in use: {build}") from error
        yield
    finally:
        os.close(descriptor)


def publish_new_directory(candidate, output):
    # The absence check is only an early diagnostic. Publication itself must
    # never replace a competing directory created after that observation.
    library = ctypes.CDLL(None, use_errno=True)
    try:
        if sys.platform == "darwin":
            rename = library.renamex_np
            rename.argtypes = [ctypes.c_char_p, ctypes.c_char_p, ctypes.c_uint]
            arguments = (os.fsencode(candidate), os.fsencode(output), 0x00000004)  # RENAME_EXCL
        elif sys.platform.startswith("linux"):
            rename = library.renameat2
            rename.argtypes = [ctypes.c_int, ctypes.c_char_p, ctypes.c_int, ctypes.c_char_p, ctypes.c_uint]
            arguments = (-100, os.fsencode(candidate), -100, os.fsencode(output), 1)  # AT_FDCWD, RENAME_NOREPLACE
        else:
            raise ValueError("Kernel packaging supports macOS and Linux layouts only.")
    except AttributeError as error:
        raise OSError(errno.ENOSYS, "Atomic kernel package publication is unavailable.") from error
    rename.restype = ctypes.c_int
    if rename(*arguments) != 0:
        code = ctypes.get_errno()
        raise OSError(code, os.strerror(code), os.fspath(output))


def verify_native_dependencies(directory, extra_roots=()):
    directory = directory.resolve()
    images = set()
    for root in (directory / name for name in ("bin", "lib", *extra_roots)):
        for path in root.rglob("*"):
            if path.is_symlink() and not path.resolve().is_relative_to(directory):
                raise ValueError(f"Package symlink escapes: {path}")
            if path.is_file():
                with path.open("rb") as source:
                    magic = source.read(4)
                if magic in (b'\xcf\xfa\xed\xfe', b'\xce\xfa\xed\xfe', b'\xfe\xed\xfa\xcf',
                             b'\xfe\xed\xfa\xce', b'\xca\xfe\xba\xbe', b'\xbe\xba\xfe\xca',
                             b'\xca\xfe\xba\xbf', b'\xbf\xba\xfe\xca', b'\x7fELF'):
                    images.add(path.resolve())
    if (directory / "bin/tye_host").resolve() not in images:
        raise ValueError("The package Host is not a native executable.")

    def system_path(value):
        normalized = os.path.normpath(value)
        roots = ("/usr/lib/", "/System/Library/") if sys.platform == "darwin" else ("/usr/lib/", "/lib/", "/usr/lib64/", "/lib64/")
        return any(normalized.startswith(root) for root in roots)

    def local_search(value, image):
        if sys.platform == "darwin":
            tokens = {"@loader_path": image.parent, "@executable_path": directory / "bin"}
        else:
            tokens = {"$ORIGIN": image.parent, "${ORIGIN}": image.parent}
        for token, base in tokens.items():
            if value == token or value.startswith(token + "/"):
                target = (base / value[len(token):].lstrip("/")).resolve()
                if target.is_relative_to(directory):
                    return target
                break
        if value.startswith("/") and system_path(value):
            return Path(value)
        raise ValueError(f"Package dependency search escapes the package: {value} in {image}")

    dependencies, search = {}, set()
    for image in sorted(images):
        if sys.platform == "darwin":
            commands = run(["otool", "-l", image], capture_output=True, text=True, timeout=15).stdout.splitlines()
            own_id = None
            for index, line in enumerate(commands):
                command = line.strip()
                if command in ("cmd LC_RPATH", "cmd LC_ID_DYLIB"):
                    key = "path " if command == "cmd LC_RPATH" else "name "
                    fields = [item.strip() for item in commands[index + 1:index + 5] if item.strip().startswith(key)]
                    if not fields:
                        raise ValueError(f"Malformed native load command: {image}")
                    value = fields[0][len(key):].rsplit(" (offset ", 1)[0]
                    if command == "cmd LC_RPATH": search.add(local_search(value, image))
                    else: own_id = value
            linked = run(["otool", "-L", image], capture_output=True, text=True, timeout=15).stdout
            dependencies[image] = [line.strip().rsplit(" (compatibility version", 1)[0]
                                   for line in linked.splitlines() if line.startswith("\t")]
            dependencies[image] = [name for name in dependencies[image] if name != own_id]
        else:
            linked = run(["readelf", "-d", image], capture_output=True, text=True, timeout=15).stdout
            dependencies[image] = re.findall(r'\(NEEDED\).*?\[([^\]]+)\]', linked)
            for paths in re.findall(r'\((?:RPATH|RUNPATH)\).*?\[([^\]]*)\]', linked):
                for value in paths.split(":"): search.add(local_search(value, image))

    for image, names in dependencies.items():
        for name in names:
            if sys.platform == "darwin":
                if name.startswith("/") and system_path(name): continue
                if name.startswith("@rpath/"):
                    suffix = name[len("@rpath/"):]
                    targets = [(root / suffix).resolve() for root in search]
                elif name.startswith(("@loader_path/", "@executable_path/")):
                    targets = [local_search(name, image)]
                else:
                    raise ValueError(f"Package has a nonportable dependency: {name} in {image}")
            else:
                if "/" in name:
                    raise ValueError(f"Package has a nonportable dependency: {name} in {image}")
                if name.startswith(("libc.so.", "libm.so.", "libdl.so.", "libpthread.so.", "librt.so.",
                                    "libstdc++.so.", "libgcc_s.so.", "ld-linux", "libc.musl-")):
                    continue
                targets = [(directory / "lib" / name).resolve()]
            if not any(target.is_relative_to(directory) and target.is_file() for target in targets):
                raise ValueError(f"Package dependency is not bundled: {name} in {image}")


def verify_runtime(directory, expected):
    verify_native_dependencies(directory)
    environment = dict(os.environ)
    for name in ("LD_LIBRARY_PATH", "LD_PRELOAD", "DYLD_LIBRARY_PATH", "DYLD_FALLBACK_LIBRARY_PATH", "DYLD_INSERT_LIBRARIES"):
        environment.pop(name, None)
    host = directory / "bin/tye_host"
    actual = json.loads(run([host, "--kernel-features"], cwd=directory,
                            capture_output=True, text=True, timeout=30, env=environment).stdout)
    if actual != expected:
        raise ValueError("Compiled Host capability manifest differs from the selected profile.")
    smoke = run([host, "--silent", "--epochs", "3"], cwd=directory,
                capture_output=True, text=True, timeout=30, env=environment)
    if f"build=kernel-{expected['profileSha256']}" not in smoke.stdout:
        raise ValueError("The installed default StartMethod did not report the selected kernel profile.")


def cmake_cache_values(cache_text):
    values = {}
    for line in cache_text.splitlines():
        if line.startswith(("#", "//")) or "=" not in line:
            continue
        key, value = line.split("=", 1)
        values[key.split(":", 1)[0]] = value
    return values


def can_reuse_configuration(build, profile, cmake, args, values):
    """Skip only the redundant configure; the native build still regenerates."""
    if any(values.get(key) != value for key, value in {
        "CMAKE_BUILD_TYPE": "Release", "TYE_KERNEL_PACKAGE_ONLY": "ON",
        "CMAKE_HOME_DIRECTORY": str(ROOT), "TYE_KERNEL_PROFILE": str(build / "kernel-package-input.json")
    }.items()):
        return False
    if values.get("CMAKE_SUPPRESS_REGENERATION", "OFF").upper() not in ("", "0", "OFF", "FALSE", "NO", "N", "IGNORE", "NOTFOUND"):
        return False
    try:
        cache_time = (build / "CMakeCache.txt").stat().st_mtime_ns
        for key, requested in (("CMAKE_COMMAND", cmake), ("CMAKE_C_COMPILER", args.c_compiler),
                               ("CMAKE_CXX_COMPILER", args.cxx_compiler)):
            cached = values.get(key)
            if not cached or not Path(cached).is_file() or not os.access(cached, os.X_OK): return False
            if Path(cached).stat().st_mtime_ns > cache_time: return False
            if requested:
                selected = shutil.which(str(requested))
                if not selected or Path(cached).resolve() != Path(selected).resolve(): return False
        generator = values.get("CMAKE_GENERATOR")
        if generator == "Unix Makefiles":
            control, marker = build / "Makefile", "--check-build-system CMakeFiles/Makefile.cmake"
            if not (build / "CMakeFiles/Makefile.cmake").is_file(): return False
        elif generator == "Ninja":
            control, marker = build / "build.ninja", "RERUN_CMAKE"
        else:
            return False
        with control.open(encoding="utf-8") as source:
            text = source.read(1024 * 1024 + 1)
        if len(text) > 1024 * 1024 or marker not in text: return False
        directory = build / "kernel-profile"
        def metadata(name):
            with (directory / name).open(encoding="utf-8") as source:
                text = source.read(64 * 1024 + 1)
            if len(text) > 64 * 1024: raise ValueError("Generated kernel metadata is oversized.")
            return text
        expected = feature_manifest(profile)
        return (metadata("kernel-profile.json") == canonical_profile(profile) and
                json.loads(metadata("kernel-features.json")) == expected and
                metadata("KernelProfile.cmake") ==
                f"set(TYE_KERNEL_EXECUTION_DIAGNOSTICS {int(profile['features']['executionDiagnostics'])})\n"
                f"set(TYE_KERNEL_PROFILE_SHA256 {expected['profileSha256']})\n")
    except (OSError, ValueError, UnicodeError, RecursionError):
        return False


def build_package(args):
    # Complete input validation before creating a build or publishing directory.
    profile = load_profile(args.config)
    expected = feature_manifest(profile)
    if args.validate_only:
        print(json.dumps(expected, indent=2))
        return
    if not args.build_dir or not args.output:
        raise ValueError("Packaging requires --build-dir and --output.")
    if args.jobs < 1:
        raise ValueError("--jobs must be positive.")
    build = args.build_dir.resolve()
    if args.output.exists() or args.output.is_symlink():
        raise ValueError(f"Output already exists; choose a new package directory: {args.output}")
    # Canonicalize the parent, retaining the requested leaf even if a symlink
    # appears after the check. The exclusive rename must see that same leaf.
    output = args.output.parent.resolve() / args.output.name
    if output.exists():
        raise ValueError(f"Output already exists; choose a new package directory: {output}")
    if build == ROOT or ROOT.is_relative_to(build):
        raise ValueError("The kernel build directory cannot contain the source repository.")
    if build == output or build.is_relative_to(output) or output.is_relative_to(build):
        raise ValueError("Build and package directories must be separate and must not contain one another.")
    cmake = shutil.which(str(args.cmake or "cmake"))
    if not cmake:
        raise ValueError("CMake was not found; pass --cmake with its executable path.")
    cmake = str(Path(cmake).resolve())
    ctest = str(Path(cmake).resolve().with_name("ctest"))
    if not Path(ctest).is_file():
        raise ValueError("The selected CMake installation has no matching ctest.")
    if sys.platform != "darwin" and not sys.platform.startswith("linux"):
        raise ValueError("Kernel packaging supports macOS and Linux layouts only.")
    with package_build_lock(build):
        build_locked_package(args, profile, expected, build, output, cmake, ctest)


def build_locked_package(args, profile, expected, build, output, cmake, ctest):
    # Revalidate ownership under the same lock that protects the frozen input,
    # configure, compilation, checks, install and final package verification.
    cache = build / "CMakeCache.txt"
    values = {}
    if cache.exists():
        values = cmake_cache_values(cache.read_text(encoding="utf-8"))
        if values.get("TYE_KERNEL_PACKAGE_ONLY") != "ON":
            raise ValueError("Refusing to reconfigure an existing non-package build directory.")
        if values.get("CMAKE_HOME_DIRECTORY") != str(ROOT):
            raise ValueError("The existing package build belongs to another source repository.")
    elif build.exists() and any(build.iterdir()):
        raise ValueError("A new kernel build directory must be empty.")
    build.mkdir(parents=True, exist_ok=True)
    frozen = build / "kernel-package-input.json"
    write_if_changed(frozen, canonical_profile(profile))
    configure = [cmake, "-S", ROOT, "-B", build, "-DCMAKE_BUILD_TYPE=Release",
                 "-DTYE_KERNEL_PACKAGE_ONLY=ON", f"-DTYE_KERNEL_PROFILE={frozen}"]
    for compiler, variable in [(args.c_compiler, "CMAKE_C_COMPILER"),
                               (args.cxx_compiler, "CMAKE_CXX_COMPILER")]:
        if compiler:
            configure.append(f"-D{variable}={compiler}")
    if can_reuse_configuration(build, profile, cmake, args, values):
        print("Reusing the matching kernel configuration; build regeneration and all package checks remain enabled.")
    else:
        run(configure)
    run([cmake, "--build", build, "--config", "Release", "--target", "kernel_package_checks",
         "--parallel", str(args.jobs)])
    run([ctest, "--test-dir", build, "-C", "Release", "--output-on-failure", "-R", "^kernel_"])
    # CMake's install component carries only the Host, default StartMethod,
    # oneTBB dependency/license and normalized kernel configuration.
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=f".{output.name}-preparing-", dir=output.parent) as scratch:
        candidate = Path(scratch) / "runtime"
        run([cmake, "--install", build, "--config", "Release", "--component", "KernelRuntime",
             "--prefix", candidate])
        installed = json.loads((candidate / "kernel-features.json").read_text(encoding="utf-8"))
        if installed != expected:
            raise ValueError("Installed kernel configuration differs from the packaging input.")
        records = []
        for path in sorted(candidate.rglob("*")):
            if path.is_symlink():
                if not path.resolve().is_relative_to(candidate.resolve()) or not path.is_file():
                    raise ValueError(f"Package symlink escapes or has no target: {path}")
                records.append({"path": path.relative_to(candidate).as_posix(), "link": os.readlink(path)})
            elif path.is_file():
                records.append({"path": path.relative_to(candidate).as_posix(),
                                "bytes": path.stat().st_size,
                                "sha256": file_sha256(path)})
        # Validate every installed link before executing any copied image.
        # Native dependency validation and startup then run at a second path.
        relocated = Path(scratch) / "relocated runtime"
        shutil.copytree(candidate, relocated, symlinks=True)
        verify_runtime(relocated, expected)
        manifest = {"schemaVersion": 1, "kind": "tye.kernel-package",
                    "kernel": expected, "configuration": "Release", "files": records}
        (candidate / "kernel-package.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
        if output.exists():
            raise ValueError("Output appeared during packaging; the existing directory was preserved.")
        publish_new_directory(candidate, output)
    print(f"Kernel package ready: {output}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--config", type=Path, default=ROOT / "engine/config/kernel/runtime.json")
    parser.add_argument("--validate-only", action="store_true")
    parser.add_argument("--build-dir", type=Path)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--cmake")
    parser.add_argument("--c-compiler")
    parser.add_argument("--cxx-compiler")
    parser.add_argument("--jobs", type=int, default=3)
    args = parser.parse_args()
    try:
        build_package(args)
    except subprocess.CalledProcessError as error:
        if error.stderr:
            print(error.stderr, file=sys.stderr)
        print(f"Kernel packaging failed: command exited with {error.returncode}; no package was published.", file=sys.stderr)
        return 1
    except (OSError, ValueError, UnicodeError, subprocess.TimeoutExpired) as error:
        print(f"Kernel packaging failed: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
