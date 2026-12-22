"""Read-only evidence that the two Trigger DSOs consume the relocated SDK."""
import json
import pathlib
import shlex
import sys

build, prefix, repository = (pathlib.Path(p).resolve() for p in sys.argv[1:])
commands = json.loads((build / "compile_commands.json").read_text())
has_snapshot = any(pathlib.Path(c["file"]).name == "Snapshot.cpp" for c in commands)
assert len(commands) == (6 if has_snapshot else 4), "Expected C/SDK Trigger and optional macOS Snapshot translation units"
for command in commands:
    args = shlex.split(command["command"])
    includes = []
    for i, arg in enumerate(args):
        if arg in ("-I", "-isystem"):
            includes.append(pathlib.Path(args[i + 1]).resolve())
        elif arg.startswith("-I"):
            includes.append(pathlib.Path(arg[2:]).resolve())
    assert includes and all(p == prefix / "include" or prefix / "include" in p.parents for p in includes), includes
    assert not any("coreOnly" in str(p) for p in includes)

required = "ModuleManager/include/Interface/tye/module/TriggerOccurrenceCApi.h"
assert (prefix / "include" / required).read_bytes() == (repository / "engine/source" / required).read_bytes()
for language in (("c", "sdk", "snapshot") if has_snapshot else ("c", "sdk")):
    target = build / "CMakeFiles" / ("tye_installed_snapshot.dir" if language == "snapshot" else f"tye_installed_trigger_{language}.dir")
    deps = "\n".join(p.read_text() for p in target.rglob("*.o.d"))
    assert str(prefix / "include" / required) in deps, "New C contract absent from actual dependencies"
    assert str(repository / "engine/source") not in deps and str(repository / "engine/sdk") not in deps, "Build-tree headers leaked"
    link = (target / "link.txt").read_text()
    assert "tye_core" not in link and "tbb" not in link, "Consumer linked kernel implementation"
    if language == "c":
        assert "tye_module_sdk" not in link and "libc++" not in link and "libstdc++" not in link, "Pure C acquired C++ runtime"
    else:
        assert str(prefix) in link and "tye_module_sdk" in link, "SDK consumer missed installed SDK library"
print("Installed C/SDK Trigger dependency and link boundaries passed")
