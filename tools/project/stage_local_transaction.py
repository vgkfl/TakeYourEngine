"""Prepare local artifacts before publishing; recover interrupted batches on retry.

The lock serializes staging tools. Running consumers must be stopped while a
batch is published: multiple file replacements are not one filesystem rename.
"""
from contextlib import contextmanager
import fcntl
import hashlib
import json
import os
from pathlib import Path
import shutil
import uuid


def digest(path):
    value = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            value.update(block)
    return value.hexdigest()


def regular(path):
    if path.is_symlink() or (path.exists() and not path.is_file()):
        raise ValueError(f"not a regular staging target: {path}")
    for parent in path.parents:
        if parent.is_symlink():
            raise ValueError(f"staging directory is a symlink: {parent}")


def write_journal(path, data):
    # This one private scratch name is recoverable even if the process exits
    # during the first journal write, before any artifact temporary exists.
    candidate = path.with_name(path.name + ".tmp")
    regular(candidate)
    try:
        descriptor = os.open(candidate, os.O_CREAT | os.O_WRONLY | os.O_TRUNC | os.O_NOFOLLOW, 0o600)
        with os.fdopen(descriptor, "w", encoding="utf-8") as output:
            json.dump(data, output)
            output.flush()
            os.fsync(output.fileno())
        os.replace(candidate, path)
    finally:
        candidate.unlink(missing_ok=True)


def recover(journal, roots):
    scratch = journal.with_name(journal.name + ".tmp")
    regular(scratch)
    scratch.unlink(missing_ok=True)
    if not journal.exists():
        return
    regular(journal)
    data = json.loads(journal.read_text(encoding="utf-8"))
    if data.get("phase") not in {"preparing", "publishing", "committed"}:
        raise ValueError(f"invalid staging journal retained: {journal}")
    entries = data["entries"]
    # A damaged journal must never turn recovery into an arbitrary file write.
    for entry in entries:
        target = Path(entry["target"])
        if not target.is_absolute() or not any(target.is_relative_to(root) for root in roots) or ".." in target.parts:
            raise ValueError(f"invalid staging target in {journal}")
        regular(target)
        for key in ("candidate", "backup"):
            if entry[key] is None:
                continue
            path = Path(entry[key])
            if path.parent != target.parent or not path.name.startswith(".tye-stage-"):
                raise ValueError(f"invalid staging backup in {journal}")
            regular(path)
    if data["phase"] == "publishing":
        for entry in reversed(entries):
            target = Path(entry["target"])
            current = digest(target) if target.exists() else None
            if current == entry["old"]:
                continue
            if current not in (None, entry["new"]):
                raise RuntimeError(f"staged target changed externally; recovery files retained in {journal}: {target}")
            if entry["backup"] is None:
                target.unlink(missing_ok=True)
            else:
                backup = Path(entry["backup"])
                if not backup.exists() or digest(backup) != entry["old"]:
                    raise RuntimeError(f"staging backup missing or changed; retained {journal}: {backup}")
                os.replace(backup, target)
    # Cleanup is restartable, including after a successful commit.
    for entry in entries:
        for key in ("candidate", "backup"):
            if entry[key] is not None:
                Path(entry[key]).unlink(missing_ok=True)
    journal.unlink()


@contextmanager
def staging_lock(root):
    cache = root / ".tye/Cache"
    regular(cache / "stage-local.lock")
    cache.mkdir(parents=True, exist_ok=True)
    descriptor = os.open(cache / "stage-local.lock", os.O_CREAT | os.O_RDWR | os.O_NOFOLLOW, 0o600)
    try:
        fcntl.flock(descriptor, fcntl.LOCK_EX | fcntl.LOCK_NB)
        yield cache / "stage-local.transaction.json"
    finally:
        os.close(descriptor)


def stage_files(sources, root, replace=False, extra_roots=(), expected_digests=None,
                remove_targets=()):
    """Publish copied files and owned removals. Returns the changed file count."""
    root = Path(root)
    roots = tuple(Path(path).absolute() for path in (root, *extra_roots))
    with staging_lock(root) as journal:
        recover(journal, roots)
        for path, expected in (expected_digests or {}).items():
            regular(path)
            if (digest(path) if path.exists() else None) != expected:
                raise RuntimeError(f"input changed since preparation: {path}")
        changes = []
        targets = set()
        for source, target in [*sources, *((None, target) for target in remove_targets)]:
            source = Path(source) if source is not None else None
            target = Path(target)
            if target in targets:
                raise ValueError(f"duplicate staging target: {target}")
            targets.add(target)
            if not target.is_absolute() or ".." in target.parts or not any(target.is_relative_to(path) for path in roots):
                raise ValueError(f"target outside staging roots: {target}")
            regular(target)
            new = digest(source) if source is not None else None
            old = digest(target) if target.exists() else None
            if expected_digests is not None and target in expected_digests and old != expected_digests[target]:
                raise RuntimeError(f"target changed since preparation: {target}")
            if old == new:
                continue
            if old is not None and not replace:
                raise ValueError(f"changed staged file requires --replace-staged: {target}")
            changes.append((source, target, old, new))
        if not changes:
            return 0
        # Fix every owned path in the journal before creating/copying bytes.
        # Same-directory candidates retain atomic replacement across extra roots.
        batch = uuid.uuid4().hex
        entries = [dict(target=str(target),
                        candidate=str(target.parent / f".tye-stage-{batch}-{index}-candidate") if new is not None else None,
                        backup=str(target.parent / f".tye-stage-{batch}-{index}-backup") if old is not None else None,
                        old=old, new=new)
                   for index, (_, target, old, new) in enumerate(changes)]
        try:
            write_journal(journal, dict(phase="preparing", entries=entries))
            for (source, target, old, new), entry in zip(changes, entries):
                if source is not None:
                    target.parent.mkdir(parents=True, exist_ok=True)
                    candidate = Path(entry["candidate"])
                    descriptor = os.open(candidate, os.O_CREAT | os.O_EXCL | os.O_WRONLY | os.O_NOFOLLOW, 0o600)
                    os.close(descriptor)
                    shutil.copy2(source, candidate)
                    if digest(candidate) != new:
                        raise RuntimeError(f"source changed while staging: {source}")
                    with candidate.open("rb") as prepared:
                        os.fsync(prepared.fileno())
                if old is not None:
                    backup = Path(entry["backup"])
                    os.link(target, backup)
                    if digest(backup) != old:
                        raise RuntimeError(f"target changed while staging: {target}")
            write_journal(journal, dict(phase="publishing", entries=entries))
            for entry in entries:
                target = Path(entry["target"])
                regular(target)
                if (digest(target) if target.exists() else None) != entry["old"]:
                    raise RuntimeError(f"target changed before publication: {target}")
                if entry["candidate"] is None:
                    target.unlink()
                else:
                    os.replace(entry["candidate"], target)
            write_journal(journal, dict(phase="committed", entries=entries))
        except BaseException:
            if journal.exists():
                # On recovery failure keep the journal and backups for retry.
                recover(journal, roots)
            else:
                for entry in entries:
                    for key in ("candidate", "backup"):
                        if entry[key] is not None:
                            Path(entry[key]).unlink(missing_ok=True)
            raise
        recover(journal, roots)
        return len(entries)
