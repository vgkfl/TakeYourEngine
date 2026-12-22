"""Verify the actual C build inputs before exercising the installed consumer."""
import argparse
import hashlib
import json
from pathlib import Path
import shlex
import subprocess


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def inside(path, root):
    return path == root or root in path.parents


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser()
    for name in ("repository", "prefix", "build", "library", "compiler"):
        parser.add_argument("--" + name, required=True, type=Path)
    parser.add_argument("--profile-flags", default="")
    parser.add_argument("--run", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    repo, prefix, build, library = [p.resolve(strict=True) for p in
                                    (args.repository, args.prefix, args.build, args.library)]
    include = prefix / "include"
    source = repo / "tests/fixtures/Abi13CRuntimeModule.c"
    author = repo / "tests/fixtures/ResourceViewFixture.h"
    require(library.parent == build / "output", "Unexpected external consumer artifact directory")
    commands = json.loads((build / "compile_commands.json").read_text())
    require(len(commands) == 1, "External C project must compile exactly the existing consumer source")
    entry = commands[0]
    require(Path(entry["file"]).resolve() == source, "Unexpected consumer source")
    compile_args = entry.get("arguments") or shlex.split(entry["command"])
    link_file = build / "CMakeFiles/tye_installed_resource_view_consumer.dir/link.txt"
    link_args = shlex.split(link_file.read_text())
    require(Path(compile_args[0]).resolve() == args.compiler.resolve(), "Wrong C compiler")
    require(Path(link_args[0]).resolve() == args.compiler.resolve(), "Link must use the C compiler")
    require("-std=c11" in compile_args, "C11 compilation was not selected")
    for flag in shlex.split(args.profile_flags):
        if flag.startswith(("-fsanitize=", "-fno-sanitize-recover=")) or flag == "-fno-omit-frame-pointer":
            require(flag in compile_args and flag in link_args, "Missing compile/link profile flag: " + flag)
    roots = []
    for i, token in enumerate(compile_args):
        require(not token.startswith("@"), "Unchecked compiler response file")
        require(token not in ("-include", "-imacros", "-idirafter", "-iquote"), "Unexpected forced/include input")
        if token in ("-I", "-isystem"):
            roots.append(Path(compile_args[i + 1]).resolve())
        elif token.startswith("-I"):
            roots.append(Path(token[2:]).resolve())
        elif token.startswith("-isystem"):
            roots.append(Path(token[len("-isystem"):]).resolve())
    require(roots == [include],
            "All explicit consumer header roots must be the relocated SDK categories")
    objects = []
    for i, token in enumerate(link_args):
        install_name = i > 0 and link_args[i - 1] == "-install_name" and token == "@rpath/" + library.name
        require(not token.startswith("@") or install_name, "Unchecked linker response file")
        require(not any(bad in token for bad in ("tye_core", "tye_module_sdk", "coreOnly")), "Core/SDK implementation in link")
        require(not token.endswith((".a", ".lib")) and not token.startswith("-l"), "Unexpected explicit library link")
        require("force_load" not in token and "filelist" not in token, "Unchecked linker input list")
        if token.endswith(".o"):
            objects.append((build / token).resolve())
    require(len(objects) == 1 and inside(objects[0], build), "Link must contain only the consumer object")
    require("-o" in link_args and (build / link_args[link_args.index("-o") + 1]).resolve() == library,
            "Link output is not the tested external DSO")
    # These are the dependency files emitted by the actual object compilation,
    # not a separate preprocessor invocation with a different include search path.
    deps = list((build / "CMakeFiles/tye_installed_resource_view_consumer.dir").rglob("*.o.d"))
    require(len(deps) == 1, "Expected the actual compiler object dependency file")
    body = deps[0].read_text().replace("\\\n", " ")
    dependencies = [Path(p).resolve(strict=True) for p in shlex.split(body.split(":", 1)[1])]
    public = []
    canonical_headers = {row['include']: repo / row['canonical'] for row in
                         json.loads((repo / 'cmake/modules/OwnedHeaderMap.json').read_text())
                         if row['category'] != 'coreOnly'}
    for path in dependencies:
        if inside(path, include):
            relative = path.relative_to(include)
            require(len(relative.parts) >= 5 and relative.parts[1] == "include" and relative.parts[2] in ("Data", "Interface", "Support") and relative.parts[3] == "tye",
                    "Unexpected installed header namespace")
            original = canonical_headers.get(relative.as_posix())
            originals = [original] if original is not None else []
            require(len(originals) == 1 and digest(path) == digest(originals[0]),
                    "Installed header differs from current canonical source: " + str(relative))
            public.append(relative.as_posix())
        elif inside(path, repo):
            require(path in (source, author), "Repository header outside installed SDK/explicit fixture: " + str(path))
        else:
            require("/tye/" not in path.as_posix(), "Public tye header resolved outside this installed SDK")
    for header in ("ModuleManager/include/Interface/tye/module/RuntimeModuleCApi.h", "ResourceManager/include/Interface/tye/resource/ResourceLoadCApi.h", "ResourceManager/include/Interface/tye/resource/ResourceViewCApi.h"):
        require(header in public, "Required public header absent from compiler dependency evidence: " + header)
    require(source in dependencies and author in dependencies, "Expected explicit fixture source/header dependency")
    print("F installed consumer:", library, "sha256=" + digest(library), flush=True)
    print("C compile:", shlex.join(compile_args), flush=True)
    print("C link:", shlex.join(link_args), flush=True)
    print("Actual dependency file:", deps[0], flush=True)
    print("Current canonical public headers:", ", ".join(sorted(public)), flush=True)
    if args.run:
        require(args.run[-1] == "--stable-view", "Only the existing stable view runner is allowed")
        command = [*args.run, str(library)]
        print("Actual runner command:", shlex.join(command), flush=True)
        subprocess.run(command, check=True)


if __name__ == "__main__":
    main()
