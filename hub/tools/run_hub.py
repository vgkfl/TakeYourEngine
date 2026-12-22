#!/usr/bin/env python3
"""Open the TYE Hub project with its own Editor layout."""

import argparse
import os
from pathlib import Path
import shutil
import subprocess


PROJECT = Path(__file__).resolve().parents[1]
RUNTIME = PROJECT / ".tye/runtime.json"
DEFAULT_HOST = PROJECT / ".build" / "bin" / "tye_host"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=Path, default=DEFAULT_HOST)
    parser.add_argument("--epochs", type=int, default=1000000000)
    args = parser.parse_args()
    host = args.host.resolve(strict=True)
    if not host.is_file() or not RUNTIME.is_file() or args.epochs < 1:
        parser.error("host, runtime configuration and positive epochs are required")
    layout = PROJECT / ".tye/User"
    layout.mkdir(parents=True, exist_ok=True)
    layout = layout / "hub-layout-v4.ini"
    try:
        with (PROJECT / ".tye/Settings/HubLayout.ini").open("rb") as source, layout.open("xb") as target:
            shutil.copyfileobj(source, target)
    except FileExistsError:
        pass
    environment = os.environ.copy()
    environment["TYE_EDITOR_LAYOUT_PATH"] = str(layout)
    child = subprocess.Popen((str(host), "--runtime-config", str(RUNTIME),
                              "--epochs", str(args.epochs)),
                             cwd=PROJECT.parent, env=environment)
    try:
        return child.wait()
    except KeyboardInterrupt:
        child.terminate()
        try:
            child.wait(timeout=3)
        except subprocess.TimeoutExpired:
            child.kill()
            child.wait()
        return 130


if __name__ == "__main__":
    raise SystemExit(main())
