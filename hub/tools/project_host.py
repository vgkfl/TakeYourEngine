"""Select the project's Host and hold its shared release through process launch."""

from contextlib import ExitStack, contextmanager
import fcntl
import json
import os
from pathlib import Path
import re
import stat


@contextmanager
def release_lock(path):
    with os.fdopen(os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK), "rb") as stream:
        if not stat.S_ISREG(os.fstat(stream.fileno()).st_mode):
            raise ValueError(f"Invalid engine release lock: {path}")
        fcntl.flock(stream, fcntl.LOCK_SH)
        yield stream.fileno()


@contextmanager
def project_host(runtime, local_host, override=None):
    runtime = Path(runtime).resolve(strict=True)
    config = json.loads(runtime.read_text(encoding="utf-8"))
    if override is not None or "engineStore" not in config:
        yield (override if override is not None else local_host).resolve(strict=True), (), ()
        return
    configured_store = config["engineStore"]
    if not isinstance(configured_store, str) or not configured_store:
        raise ValueError("engineStore requires a non-empty path.")
    store = (runtime.parent.parent / configured_store).resolve(strict=True)
    with ExitStack() as lease:
        with release_lock(store / ".lock"):
            identity = (store / "current").read_text(encoding="ascii")
            if not re.fullmatch(r"[a-f0-9]{64}\n", identity):
                raise ValueError("The Hub engine release pointer is invalid.")
            release = store / identity.rstrip("\n")
            host = release / "bin/tye_host"
            if host.resolve(strict=True) != host or (release / "release-id").read_text() != identity:
                raise ValueError("The selected Hub engine release is invalid.")
            descriptor = lease.enter_context(release_lock(store / "leases" / (release.name + ".lock")))
        yield host, ("--engine-lease-fd", str(descriptor)), (descriptor,)
