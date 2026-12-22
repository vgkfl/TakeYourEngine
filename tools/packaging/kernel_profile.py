#!/usr/bin/env python3
"""Strict, build-time configuration for the kernel package (no module selection)."""

import argparse
import hashlib
import json
from pathlib import Path
import sys


MAX_PROFILE_BYTES = 64 * 1024
DEFAULT_PROFILE = {"schemaVersion": 1, "features": {"executionDiagnostics": True}}


def unique_object(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"Duplicate configuration field: {key}")
        result[key] = value
    return result


def load_profile(path=None):
    if path is None:
        return {"schemaVersion": 1, "features": dict(DEFAULT_PROFILE["features"])}
    with Path(path).open("rb") as source:
        data = source.read(MAX_PROFILE_BYTES + 1)
    if len(data) > MAX_PROFILE_BYTES:
        raise ValueError("Kernel profile exceeds 64 KiB.")
    try:
        value = json.loads(data.decode("utf-8"), object_pairs_hook=unique_object)
    except RecursionError as error:
        raise ValueError("Kernel profile nesting exceeds the JSON decoder limit.") from error
    if not isinstance(value, dict) or set(value) != {"schemaVersion", "features"}:
        raise ValueError("Kernel profile requires exactly schemaVersion and features.")
    if type(value["schemaVersion"]) is not int or value["schemaVersion"] != 1:
        raise ValueError("Only kernel profile schemaVersion 1 is supported.")
    features = value["features"]
    if not isinstance(features, dict) or set(features) != {"executionDiagnostics"}:
        raise ValueError("features requires exactly executionDiagnostics; other capabilities are not configurable in v1.")
    if type(features["executionDiagnostics"]) is not bool:
        raise ValueError("executionDiagnostics must be a JSON boolean.")
    return value


def canonical_profile(profile):
    return json.dumps(profile, sort_keys=True, separators=(",", ":")) + "\n"


def feature_manifest(profile):
    return {
        "schemaVersion": 1,
        "kind": "tye.kernel-features",
        "profileSha256": hashlib.sha256(canonical_profile(profile).encode()).hexdigest(),
        "features": dict(profile["features"]),
    }


def write_if_changed(path, content):
    path = Path(path)
    if not path.exists() or path.read_text(encoding="utf-8") != content:
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(content, encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--config", type=Path)
    parser.add_argument("--output-directory", type=Path)
    args = parser.parse_args()
    try:
        profile = load_profile(args.config)
        manifest = feature_manifest(profile)
        if args.output_directory:
            directory = args.output_directory
            write_if_changed(directory / "kernel-profile.json", canonical_profile(profile))
            write_if_changed(directory / "kernel-features.json", json.dumps(manifest, indent=2) + "\n")
            enabled = int(profile["features"]["executionDiagnostics"])
            write_if_changed(directory / "KernelProfile.cmake",
                             f"set(TYE_KERNEL_EXECUTION_DIAGNOSTICS {enabled})\n"
                             f"set(TYE_KERNEL_PROFILE_SHA256 {manifest['profileSha256']})\n")
        else:
            print(json.dumps(manifest, indent=2))
    except (OSError, ValueError, UnicodeError) as error:
        print(f"kernel profile: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
