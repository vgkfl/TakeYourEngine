"""Compiler preprocessing helpers for adapter-owned discovery processors."""
import json
from pathlib import Path
import re
import subprocess
import sys

QUOTED = r'"(?:[^"\\]|\\.)*"'


def preprocess(context, definitions):
    include_roots = list(context["include_directories"])
    for owner in context["owners"].values():
        include_roots.extend([str(owner["root"]), owner["sourceRoot"]])
    allowed = {Path(f["path"]).resolve() for f in context["files"]}
    output = []
    for entry in context["candidates"]:
        command = [context["compiler"], "-std=c++20", "-x", "c++-header", "-E", "-P"]
        command += ["-D" + definition for definition in definitions]
        command += ["-D" + definition for definition in context.get("defines", [])]
        for root in dict.fromkeys(include_roots):
            command += ["-I", root]
        if sys.platform == "darwin":
            sdk = subprocess.run(["/usr/bin/xcrun", "--sdk", "macosx", "--show-sdk-path"],
                capture_output=True, text=True, check=True).stdout.strip()
            command += ["-isysroot", sdk]
        result = subprocess.run(command + [str(entry["path"])], capture_output=True, text=True, timeout=120)
        if result.returncode:
            raise ValueError(f"Cannot preprocess {entry['path']}: {result.stderr.strip()}")
        output.append(result.stdout)
    return output, allowed, list(dict.fromkeys(include_roots))


def declarations(texts, marker, allowed, project):
    pattern = re.compile(re.escape(marker) + r'\(\s*(' + QUOTED + r')\s*,\s*(' + QUOTED +
        r')\s*,\s*(' + QUOTED + r')\s*,\s*([0-9]+)\s*(?:,\s*(' + QUOTED + r')\s*)?\)')
    rows = {}
    for text in texts:
        for match in pattern.finditer(text):
            source, cpp_type, stable = (json.loads(match.group(i)) for i in (1, 2, 3))
            path = Path(source).resolve(strict=True)
            if path not in allowed or not path.is_relative_to(project):
                raise ValueError(f"Declaration is outside the selected source scope: {path}")
            row = dict(header=path.relative_to(project).as_posix(), cppType=cpp_type,
                stableName=stable, version=int(match.group(4)),
                displayName=json.loads(match.group(5)) if match.group(5) else cpp_type.rsplit("::", 1)[-1])
            if cpp_type in rows and rows[cpp_type] != row:
                raise ValueError(f"Conflicting source declaration: {cpp_type}")
            rows[cpp_type] = row
        if re.search(r"\b" + re.escape(marker) + r"\s*\(", pattern.sub("", text)):
            raise ValueError(f"Malformed source declaration: {marker}")
    return rows
