#!/usr/bin/env python3
"""Compile a TYE fullscreen HLSL shader to a validated Metal library asset."""

import argparse
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile


CONTRACT = "tye.render.fullscreen.v1"
FRAGMENT = "tye_hlsl_fragment"
MAX_LIBRARY_BYTES = 30 * 1024


def run(*argv):
    child = subprocess.run(argv, check=False, capture_output=True, timeout=120)
    if child.returncode:
        detail = child.stderr.decode("utf-8", "replace").strip()
        raise ValueError(f"{Path(argv[0]).name} failed ({child.returncode}): {detail}")
    return child.stdout


def reflect_fullscreen(reflection, entry):
    if reflection.get("entryPoints") != [{"name": entry, "mode": "frag"}]:
        raise ValueError("Expected one fragment entry point.")
    for category, kind in (("inputs", "vec2"), ("outputs", "vec4")):
        values = reflection.get(category, [])
        if len(values) != 1 or values[0].get("type") != kind or values[0].get("location") != 0 or "array" in values[0]:
            raise ValueError(f"Expected one {kind} in {category}, at location zero.")
    if set(reflection) - {"entryPoints", "types", "inputs", "outputs", "separate_images",
                          "separate_samplers", "ubos"}:
        raise ValueError("The shader declares resources outside the fullscreen contract.")
    slots = (("separate_images", 0, "texture2D"), ("separate_samplers", 1, "sampler"),
             ("ubos", 2, None))
    for category, binding, kind in slots:
        values = reflection.get(category, [])
        if len(values) != 1:
            raise ValueError(f"Expected one binding in {category}.")
        value = values[0]
        if value.get("set") != 0 or value.get("binding") != binding or "array" in value:
            raise ValueError(f"Incorrect resource set, index, or array shape in {category}.")
        if kind and value.get("type") != kind:
            raise ValueError(f"Incorrect {category} resource type.")
        if category == "ubos":
            members = reflection.get("types", {}).get(value.get("type"), {}).get("members", [])
            if (value.get("block_size") != 16 or len(members) != 1 or
                    members[0].get("type") != "vec4" or members[0].get("offset") != 0 or
                    "array" in members[0]):
                raise ValueError("Fullscreen parameters require a single float4 uniform.")


def compile_metal(descriptor, output, dxc, cross, xcrun):
    descriptor = descriptor.resolve(strict=True)
    document = json.loads(descriptor.read_text(encoding="utf-8"))
    if (not isinstance(document, dict) or set(document) != {"version", "source", "entry", "contract"} or
            type(document["version"]) is not int or document["version"] != 1 or
            document["contract"] != CONTRACT):
        raise ValueError(f"Expected a version 1 {CONTRACT} descriptor.")
    entry = document["entry"]
    if not isinstance(entry, str) or not re.fullmatch(r"[A-Za-z_]\w{0,127}", entry, re.ASCII):
        raise ValueError("The HLSL entry is not a valid identifier.")
    name = document["source"]
    if not isinstance(name, str) or not name or "\0" in name:
        raise ValueError("The descriptor requires a relative HLSL source path.")
    source = (descriptor.parent / name).resolve(strict=True)
    if Path(name).is_absolute() or not source.is_relative_to(descriptor.parent) or source.suffix.lower() != ".hlsl":
        raise ValueError("The HLSL source must be inside the descriptor directory.")
    output = output.absolute()
    if output.suffixes[-2:] != [".metalbin", ".json"]:
        raise ValueError("The output filename must end in .metalbin.json.")
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".tye-shader-", dir=output.parent) as temp:
        stage = Path(temp)
        spirv = stage / "shader.spv"
        run(dxc, "-spirv", "-T", "ps_6_0", "-E", entry, "-HV", "2021",
            "-fvk-s-shift", "1", "0", "-fvk-b-shift", "2", "0", "-Fo", str(spirv), str(source))
        reflect_fullscreen(json.loads(run(cross, str(spirv), "--reflect")), entry)
        msl = run(cross, str(spirv), "--msl", "--rename-entry-point", entry, FRAGMENT, "frag")
        bindings = re.findall(rb"\[\[(buffer|texture|sampler)\((\d+)\)\]\]", msl)
        if sorted(bindings) != [(b"buffer", b"0"), (b"sampler", b"0"), (b"texture", b"0")]:
            raise ValueError("SPIRV-Cross produced incompatible Metal bindings.")
        source_metal = stage / "shader.metal"
        object_metal = stage / "shader.air"
        library = stage / "shader.metallib"
        source_metal.write_bytes(msl)
        run(xcrun, "-sdk", "macosx", "metal", "-c", str(source_metal), "-o", str(object_metal))
        run(xcrun, "-sdk", "macosx", "metallib", str(object_metal), "-o", str(library))
        payload = library.read_bytes()
        if not payload.startswith(b"MTLB") or len(payload) > MAX_LIBRARY_BYTES:
            raise ValueError("The compiled library is invalid or exceeds the shader artifact limit.")
        artifact = stage / "shader.metalbin.json"
        artifact.write_text(json.dumps({"schemaVersion": 1, "contract": CONTRACT,
                                        "metalLibrary": payload.hex()}, separators=(",", ":")) + "\n",
                            encoding="utf-8")
        artifact.replace(output)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("descriptor", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--dxc", default="dxc")
    parser.add_argument("--spirv-cross", default="spirv-cross")
    parser.add_argument("--xcrun", default="xcrun")
    args = parser.parse_args()
    try:
        compile_metal(args.descriptor, args.output, args.dxc, args.spirv_cross, args.xcrun)
    except (ValueError, OSError, subprocess.TimeoutExpired) as error:
        print(f"TYE shader compile: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
