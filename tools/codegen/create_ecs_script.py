#!/usr/bin/env python3
"""Create a discoverable project script from the single standard template.

This authors source/metadata only. Building, loading and attaching remain explicit.
Editor authoring should call create_script/the CLI rather than invent a template.
"""
from __future__ import annotations

import argparse
from contextlib import contextmanager
import json
import os
from pathlib import Path
import re
import sys
import tempfile


TEMPLATE = Path(__file__).resolve().parent / "templates/EmptyEcsScript.hpp.in"
KEYWORDS = set("""
alignas alignof and and_eq asm atomic_cancel atomic_commit atomic_noexcept auto
bitand bitor bool break case catch char char8_t char16_t char32_t class compl
concept const consteval constexpr constinit const_cast continue contract_assert
co_await co_return co_yield decltype default delete do double dynamic_cast else
enum explicit export extern false float for friend goto if inline int long
mutable namespace new noexcept not not_eq nullptr operator or or_eq private
protected public register reinterpret_cast requires return short signed sizeof
static static_assert static_cast struct switch synchronized template this
thread_local throw true try typedef typeid typename union unsigned using virtual
void volatile wchar_t while xor xor_eq
""".split())


def identifier(value: str) -> bool:
    return (isinstance(value, str) and
            re.fullmatch(r"[A-Za-z][A-Za-z0-9_]{0,62}", value) is not None and
            "__" not in value and value not in KEYWORDS)


def inside(root: Path, relative: Path) -> Path:
    if relative.is_absolute() or not relative.parts or ".." in relative.parts:
        raise ValueError("Use a project-relative source path without '..'")
    current = root
    for part in relative.parts:
        current /= part
        if current.is_symlink():
            raise ValueError("Script authoring paths cannot use symlinks")
    return current


@contextmanager
def creation_lock(path: Path):
    # Keep one stable inode. Unlinking a lock file after unlock lets a waiter
    # hold the old inode while a third creator locks a replacement inode.
    descriptor = os.open(path, os.O_RDWR | os.O_CREAT | getattr(os, "O_NOFOLLOW", 0), 0o600)
    try:
        if os.name == "nt":
            import msvcrt
            if os.fstat(descriptor).st_size == 0:
                os.write(descriptor, b"\0")
            os.lseek(descriptor, 0, os.SEEK_SET)
            msvcrt.locking(descriptor, msvcrt.LK_NBLCK, 1)
        else:
            import fcntl
            fcntl.flock(descriptor, fcntl.LOCK_EX | fcntl.LOCK_NB)
        yield
    finally:
        # The OS releases the lock on close, including process termination.
        os.close(descriptor)


def create_script(project_root: Path, name: str,
                  directory: str = "Source/Assets/Scripts",
                  cpp_namespace: str = "tye::project_scripts") -> Path:
    if not identifier(name) or name in {"Data", "Fields", "Start", "Update", "Destroy"}:
        raise ValueError("Use a C++ class name that does not conflict with script members")
    if not cpp_namespace or not all(identifier(part) for part in cpp_namespace.split("::")):
        raise ValueError("Use a qualified C++ namespace")
    root = project_root.resolve(strict=True)
    identity_path = inside(root, Path(".tye/project.json"))
    identity = json.loads(identity_path.read_text(encoding="utf-8"))
    project_id = identity.get("id") if isinstance(identity, dict) else None
    if not isinstance(project_id, str) or not project_id or "\0" in project_id:
        raise ValueError("The project needs a stable id in .tye/project.json")
    relative = Path(directory)
    if not relative.parts or relative.parts[0] != "Source":
        raise ValueError("Scripts must be inside the project Source directory")
    header = inside(root, relative / (name + ".hpp"))
    source = inside(root, Path("Source"))
    if not source.is_dir():
        raise ValueError("The project Source directory is missing")
    source_header = header.relative_to(source).as_posix()
    if len(("Source/" + source_header).encode()) >= 256:
        raise ValueError("Script source path exceeds the catalog contract")
    cpp_type = cpp_namespace + "::" + name
    stable_name = project_id + ".script." + name
    content = TEMPLATE.read_text(encoding="utf-8").replace(
        "@SCRIPT_NAMESPACE@", cpp_namespace).replace("@SCRIPT_NAME@", name).replace(
        "@SCRIPT_STABLE_NAME@", json.dumps(stable_name, ensure_ascii=False))

    lock = source / ".Scripts.create.lock"
    inside(root, lock.relative_to(root))
    with creation_lock(lock):
        created_directories = []
        temporary = None
        committed = False
        try:
            # Case-fold explicitly, including on case-sensitive development volumes.
            if any(item.name.casefold() == header.name.casefold() for item in source.rglob("*")):
                raise ValueError("The script source already exists")
            missing = []
            parent = header.parent
            while not parent.exists():
                missing.append(parent)
                parent = parent.parent
            for parent in reversed(missing):
                parent.mkdir()
                created_directories.append(parent)
            descriptor, temporary_name = tempfile.mkstemp(prefix=".Script.", suffix=".tmp", dir=header.parent)
            temporary = Path(temporary_name)
            with os.fdopen(descriptor, "w", encoding="utf-8", newline="\n") as output:
                output.write(content)
                output.flush()
                os.fsync(output.fileno())
            # Same-directory atomic, no-overwrite publication. No second type list
            # needs synchronizing with the source declaration.
            os.link(temporary, header)
            committed = True
            return header
        finally:
            if temporary is not None and temporary.exists():
                temporary.unlink()
            if not committed:
                for parent in reversed(created_directories):
                    parent.rmdir()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", type=Path, required=True)
    parser.add_argument("--name", required=True)
    parser.add_argument("--directory", default="Source/Assets/Scripts")
    parser.add_argument("--namespace", dest="cpp_namespace", default="tye::project_scripts")
    args = parser.parse_args()
    try:
        header = create_script(args.project, args.name, args.directory, args.cpp_namespace)
        print(header)
        print("Discoverable script source created; build and attach explicitly.")
        return 0
    except (ValueError, OSError) as error:
        print(f"Cannot create ECS script: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
