"""Audit installed C inputs, then run private Task and shared-grant rejection proofs."""
import argparse
import hashlib
import json
from pathlib import Path
import shlex
import subprocess


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def main():
    parser = argparse.ArgumentParser()
    for name in ("repository", "prefix", "build", "library", "runner"):
        parser.add_argument("--" + name, required=True, type=Path)
    args = parser.parse_args()
    repo, prefix, build, library, runner = [getattr(args, name).resolve(strict=True)
        for name in ("repository", "prefix", "build", "library", "runner")]
    include = prefix / "include"
    source = repo / "tests/fixtures/Abi13CRuntimeModule.c"
    entries = json.loads((build / "compile_commands.json").read_text())
    require(len(entries) == 1 and Path(entries[0]["file"]).resolve() == source, "Unexpected C source")
    compile_args = entries[0].get("arguments") or shlex.split(entries[0]["command"])
    require("-std=c11" in compile_args and "-DTYE_GENERIC_CAPABILITY_PROBE=1" in compile_args, "Wrong C variant")
    roots = []
    for i, token in enumerate(compile_args):
        require(not token.startswith("@") and token not in ("-include", "-imacros", "-iquote", "-idirafter"), "Unchecked compiler input")
        if token in ("-I", "-isystem"):
            roots.append(Path(compile_args[i + 1]).resolve())
        elif token.startswith("-I"):
            roots.append(Path(token[2:]).resolve())
    require(roots == [include], "Consumer must use only installed headers")
    target = build / "CMakeFiles/tye_generic_probe.dir"
    link = shlex.split((target / "link.txt").read_text())
    require(link[0] == compile_args[0], "C link driver mismatch")
    require(not any("coreOnly" in x or "tye_core" in x or "tye_module_sdk" in x or
        x.endswith((".a", ".lib")) or x.startswith("-l") for x in link), "Non-C/private link input")
    require(sum(x.endswith(".o") for x in link) == 1, "Unexpected object count")
    require((build / link[link.index("-o") + 1]).resolve() == library, "Artifact mismatch")
    deps = list(target.rglob("*.o.d"))
    require(len(deps) == 1, "Compiler dependency file missing")
    body = deps[0].read_text().replace("\\\n", " ")
    canonical = {row["include"]: repo / row["canonical"] for row in
        json.loads((repo / "cmake/modules/OwnedHeaderMap.json").read_text()) if row["category"] != "coreOnly"}
    found = []
    for item in shlex.split(body.split(":", 1)[1]):
        path = Path(item).resolve(strict=True)
        if include in path.parents:
            name = path.relative_to(include).as_posix()
            require(name in canonical and path.read_bytes() == canonical[name].read_bytes(), "Stale/private installed header")
            found.append(name)
        elif repo in path.parents:
            require(path == source, "Repository header bypassed installation")
    require("ModuleManager/include/Interface/tye/module/RuntimeModuleCApi.h" in found, "Public C contract missing")
    require("ModuleManager/include/Interface/tye/module/AccessTaskCApi.h" in found, "Installed Access/Task contract missing")
    print("installed-probe-sha256=" + hashlib.sha256(library.read_bytes()).hexdigest(), flush=True)
    print("compile=" + shlex.join(compile_args), flush=True)
    print("link=" + shlex.join(link), flush=True)
    subprocess.run([str(runner), str(library)], check=True)


if __name__ == "__main__":
    main()
