"""Keep owner-private helpers hidden after splitting implementation files."""

import json
from pathlib import Path
import shlex
import subprocess
import sys


def main():
    commands_path, library, system, nm = sys.argv[1:]
    owners = {"WorldManager", "Scheduler", "ResourceManager"}
    counts = dict.fromkeys(owners, 0)
    for entry in json.loads(Path(commands_path).read_text()):
        parts = Path(entry["file"]).parts
        owner = next((name for name in owners
                      if ("source", name) in tuple(zip(parts, parts[1:]))), None)
        if owner is None:
            continue
        arguments = entry.get("arguments")
        if arguments is None:
            arguments = shlex.split(entry["command"])
        for flag in ("-fvisibility=hidden", "-fvisibility-inlines-hidden"):
            if flag not in arguments:
                raise ValueError(f"{entry['file']} lacks {flag}")
        counts[owner] += 1
    if any(count == 0 for count in counts.values()):
        raise ValueError(f"Missing owner compilation evidence: {counts}")

    options = ["-gU"] if system == "Darwin" else ["-D", "--defined-only"]
    result = subprocess.run([nm, *options, library], capture_output=True,
                            text=True, check=True, timeout=20)
    private_names = ("worldmanager_detail", "scheduler_detail",
                     "resource_pipeline_detail", "ReplacementStaging")
    leaked = [line for line in result.stdout.splitlines()
              if any(name in line for name in private_names)]
    if leaked:
        raise ValueError("Private kernel symbols exported:\n" + "\n".join(leaked))
    print(f"Owner visibility verified: {counts}; no private dynamic exports")


if __name__ == "__main__":
    main()
