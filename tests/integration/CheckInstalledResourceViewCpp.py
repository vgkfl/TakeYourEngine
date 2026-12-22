"""Check actual relocated SDK C++ consumer inputs, then run that exact DSO."""
import argparse
import json
from pathlib import Path
import shlex
import subprocess
from CheckInstalledResourceView import require, inside, digest


def main():
    parser = argparse.ArgumentParser()
    for name in ("repository", "prefix", "build", "library", "compiler", "sdk-library", "archiver"):
        parser.add_argument("--" + name, required=True, type=Path)
    parser.add_argument("--profile-flags", default="")
    parser.add_argument("--consumer", choices=("resource-view", "structured-task", "entt"), default="resource-view")
    parser.add_argument("--entt-input", type=Path)
    parser.add_argument("--domain-author", type=Path)
    parser.add_argument("--run", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    repo, prefix, build, library = [p.resolve(strict=True) for p in
        (args.repository, args.prefix, args.build, args.library)]
    include = prefix / "include"
    entt = args.consumer == "entt"
    task = args.consumer in ("structured-task", "entt")
    source = repo / "tests/external" / ("EnttConsumer" if entt else "StructuredTaskConsumer" if task else "ResourceViewCppConsumer") / "Consumer.cpp"
    author = None if task else repo / "tests/fixtures/ResourceViewFixture.h"
    numeric = source.parent / "NumericChain.hpp" if task and not entt else None
    entt_root = None
    if entt:
        require(args.entt_input is not None, "Explicit local EnTT directory required")
        entt_root = args.entt_input.resolve(strict=True)
        require(digest(entt_root / "entt.hpp") == "0c764ba30306173ed0b12b5bee1250541a64a6e2a863bbf25ea1828d2d200a53", "EnTT header differs from reviewed 3.15.0 input")
        require(digest(entt_root / "LICENSE") == "3e006921bc500b1284f13e5f880b7b5c3654d71f28f7cfab25a4553e343eec5b", "EnTT license input differs")
    require(library.parent == build / "output", "Unexpected C++ consumer artifact")
    commands = json.loads((build / "compile_commands.json").read_text())
    require(len(commands) == 1 and Path(commands[0]["file"]).resolve() == source, "Unexpected C++ source")
    command = commands[0]
    compile_args = command.get("arguments") or shlex.split(command["command"])
    target = build / "CMakeFiles" / ("tye_installed_entt.dir" if entt else "tye_installed_structured_task.dir" if task else "tye_installed_resource_view_cpp.dir")
    link_args = shlex.split((target / "link.txt").read_text())
    require(Path(compile_args[0]).resolve() == args.compiler.resolve() and
        Path(link_args[0]).resolve() == args.compiler.resolve(), "Wrong C++ compiler/link driver")
    # CMake 3.22 spells the same Clang C++20 mode c++2a.
    require(any(flag in compile_args for flag in ("-std=c++20", "-std=c++2a")), "C++20 required")
    for flag in shlex.split(args.profile_flags):
        if flag.startswith(("-fsanitize=", "-fno-sanitize-recover=")) or flag == "-fno-omit-frame-pointer":
            require(flag in compile_args and flag in link_args, "Missing instrumentation: " + flag)
    roots = []
    for i, token in enumerate(compile_args):
        require(not token.startswith("@"), "Unchecked compiler response input")
        require(token not in ("-include", "-imacros", "-iquote", "-idirafter"), "Unexpected forced include")
        if token in ("-I", "-isystem"):
            roots.append(Path(compile_args[i + 1]).resolve())
        elif token.startswith("-I"):
            roots.append(Path(token[2:]).resolve())
        elif token.startswith("-isystem"):
            roots.append(Path(token[len("-isystem"):]).resolve())
    domain = build / "domain"
    require(set(roots) == ({include, entt_root} if entt else {include} if task else {include, domain}),
            "Header roots must be relocated SDK plus the exact consumer-owned test domain")
    configured_author = args.domain_author
    if not task and configured_author is None:
        configured = [line.split("=", 1)[1] for line in (build / "CMakeCache.txt").read_text().splitlines()
                      if line.startswith("DOMAIN_AUTHOR:")]
        require(len(configured) == 1, "One explicit configured domain author input is required")
        configured_author = Path(configured[0])
    if not task:
        require(configured_author.is_absolute() and configured_author.is_file(), "Domain author must be a real local input")
    domain_inputs = {} if task else {
        domain / "FakeImportAuthor.generated.hpp": configured_author.resolve(),
        domain / "FakeFBX/include/Data/tye/fake_fbx/FakeFbxData.hpp":
            repo / "tests/fixtures/resource_plugins/FakeFBX/include/Data/tye/fake_fbx/FakeFbxData.hpp"}
    objects, archives = [], []
    for i, token in enumerate(link_args):
        install_name = i > 0 and link_args[i - 1] == "-install_name" and token == "@rpath/" + library.name
        require(not token.startswith("@") or install_name, "Unchecked linker response input")
        require(not any(bad in token for bad in ("tye_core", "coreOnly", "force_load", "filelist")), "Core or unchecked link input")
        require(not token.startswith("-l"), "Unexpected explicit library")
        if token.endswith(".o"):
            objects.append((build / token).resolve(strict=True))
        if token.endswith((".a", ".lib")):
            archives.append((build / token).resolve(strict=True))
    sdk = prefix / "lib/libtye_module_sdk.a"
    require(len(objects) == 1 and inside(objects[0], build), "Unexpected object link inputs")
    require(archives == [sdk], "SDK helper must be the actual relocated installed archive")
    # macOS install runs ranlib and may rewrite the archive symbol index and
    # timestamps. Compare all object member bytes, not container timestamps.
    def members(path):
        names = subprocess.check_output([str(args.archiver), "-t", str(path)], text=True).splitlines()
        require(all(name.endswith(".o") or name.startswith("__.SYMDEF") for name in names), "Unexpected SDK archive member")
        objects = [name for name in names if name.endswith(".o")]
        require(objects and len(objects) == len(set(objects)), "Missing/duplicate SDK objects")
        return {name: subprocess.check_output([str(args.archiver), "-p", str(path), name]) for name in objects}
    require(members(sdk) == members(args.sdk_library), "Installed SDK helper objects differ from current build")
    require("-o" in link_args and (build / link_args[link_args.index("-o") + 1]).resolve() == library, "Wrong link output")
    deps = list(target.rglob("*.o.d"))
    require(len(deps) == 1, "Actual object dependency evidence missing")
    dependencies = [Path(p).resolve(strict=True) for p in shlex.split(
        deps[0].read_text().replace("\\\n", " ").split(":", 1)[1])]
    canonical_headers = {row['include']: repo / row['canonical'] for row in
                         json.loads((repo / 'cmake/modules/OwnedHeaderMap.json').read_text())
                         if row['category'] != 'coreOnly'}
    public = []
    for path in dependencies:
        require("coreOnly" not in path.parts, "Private header reached installed consumer")
        if inside(path, include):
            relative = path.relative_to(include)
            require(len(relative.parts) >= 5 and relative.parts[1] == "include" and relative.parts[2] in ("Data", "Interface", "Support") and relative.parts[3] == "tye",
                    "Unexpected installed header namespace")
            original = canonical_headers.get(relative.as_posix())
            originals = [original] if original is not None else []
            require(len(originals) == 1 and digest(path) == digest(originals[0]), "Stale/noncanonical installed header: " + str(relative))
            public.append(relative.as_posix())
        elif entt and inside(path, entt_root):
            require(path == entt_root / "entt.hpp", "Unreviewed third-party header input")
        elif path in domain_inputs:
            require(digest(path) == digest(domain_inputs[path]), "Stale consumer domain input: " + str(path))
        elif inside(path, repo):
            require(path in (source, author, numeric), "Consumer uses repository implementation/header: " + str(path))
        else:
            require("/tye/" not in path.as_posix(), "Foreign SDK dependency")
    specific_headers = ("ModuleManager/include/Support/tye/module/StructuredTask.hpp", "ModuleManager/include/Interface/tye/module/AccessTaskCApi.h") if task else (
        "ResourceManager/include/Support/tye/resource/ResourceView.hpp", "ResourceManager/include/Interface/tye/resource/ResourceViewCApi.h")
    for header in (*specific_headers,
        "Scheduler/include/Interface/tye/system/CommandContext.hpp", "ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp"):
        require(header in public, "Missing actual header dependency: " + header)
    require(source in dependencies and (author is None or author in dependencies), "Missing consumer/C element dependency")
    if entt:
        require(entt_root / "entt.hpp" in dependencies, "Actual EnTT header missing from depfile")
        print("EnTT 3.15.0 local header=" + str(entt_root / "entt.hpp") + " sha256=" + digest(entt_root / "entt.hpp"), flush=True)
    elif task:
        require(numeric in dependencies, "Missing consumer-owned numerical adapter dependency")
        print("Numeric domain sha256=" + digest(numeric), flush=True)
    print("Installed C++ consumer:", args.consumer, library, "sha256=" + digest(library), flush=True)
    print("Actual C++ compile:", shlex.join(compile_args), flush=True)
    print("Actual C++ link:", shlex.join(link_args), flush=True)
    print("SDK helper sha256=" + digest(sdk), "headers=" + str(len(public)), "depfile=" + str(deps[0]), flush=True)
    if args.run:
        require((len(args.run) == 2 and args.run[-1] in ("entt-normal", "entt-cancel", "entt-reload")) if entt else
            (len(args.run) == 1 or (len(args.run) == 2 and args.run[-1] in
            ("required", "optional", "undeclared", "unknown-required", "unknown-optional", "access-only",
             "numeric-single", "numeric-multi", "numeric-cancel"))) if task else
            args.run[-1] in ("--sdk-view", "--sdk-cold-start", "--sdk-cold-stop-resource", "--access-load-view", "--typed-resource", "--typed-lifecycle", "--typed-reload", "--typed-cost", "--handle-view"), "Expected actual SDK runner")
        command = [*args.run, str(library)]
        print("Actual runner command:", shlex.join(command), flush=True)
        subprocess.run(command, check=True)


if __name__ == "__main__":
    main()
