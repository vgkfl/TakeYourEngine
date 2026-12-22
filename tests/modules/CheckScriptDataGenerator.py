#!/usr/bin/env python3
"""Exercise script authoring metadata and rejected schemas with local Clang."""
import argparse
import importlib.util
import json
from pathlib import Path
import sys
import subprocess
import tempfile
import time
from types import SimpleNamespace
from unittest.mock import patch


def check_unicode_project(args, generator):
    import create_ecs_script as creator
    with tempfile.TemporaryDirectory(prefix="tye-script-unicode-") as temporary:
        project = Path(temporary) / "中文 工程 🚀"
        (project / ".tye").mkdir(parents=True)
        (project / "Source").mkdir()
        stable = "test.中文工程.🚀"
        (project / ".tye/project.json").write_text(json.dumps({"id": stable}), encoding="utf-8")
        creator.create_script(project, "UnicodeScript", directory="Source/Assets/脚本 空间")
        options = SimpleNamespace(discover=str(project / "Source"), compiler=args.compiler,
            source_root=args.source_root, include_directory=[str(args.source_root / "packages/EcsScript/Runtime"), str(args.source_root / "modules/ordinary"),
                str(args.source_root / "modules/core"), str(args.source_root / "engine/sdk"), str(args.source_root / "engine/source")])
        header = project / "ProjectScripts.generated.hpp"
        header.write_text(generator.generate(options), encoding="utf-8")
        (project / "ProjectScriptIds.generated.hpp").write_text(generator.generate_ids(options), encoding="utf-8")
        source = project / "Consumer.cpp"
        identity = json.dumps(stable + ".script.UnicodeScript", ensure_ascii=False)
        source.write_text('#include "ProjectScripts.generated.hpp"\n#include "ProjectScriptIds.generated.hpp"\n'
            'static_assert(tye::generated_script_ids::Type(' + identity + ') == '
            'tye::ecs_script::ScriptDefinition<tye::project_scripts::UnicodeScript>::Type);\n'
            'int main(){auto type=tye::ecs_script::ScriptType<tye::project_scripts::UnicodeScript>();'
            'return std::string(type.Authoring->SourcePath)=="Source/Assets/脚本 空间/UnicodeScript.hpp"?0:1;}\n',
            encoding="utf-8")
        executable = project / "consumer"
        command = [args.compiler, "-std=c++20", str(source), "-o", str(executable)]
        for include in options.include_directory:
            command.extend(["-I", include])
        if sys.platform == "darwin":
            sdk = subprocess.run(["/usr/bin/xcrun", "--sdk", "macosx", "--show-sdk-path"],
                text=True, capture_output=True, check=True).stdout.strip()
            command.extend(["-isysroot", sdk])
        subprocess.run(command, check=True)
        subprocess.run([str(executable)], check=True)
    print("unicode_project: source_paths display_paths stable_ids compiled_consumer=ok")


def check_creator(args, generator):
    spec = importlib.util.spec_from_file_location("script_creator", args.source_root / "tools/codegen/create_ecs_script.py")
    creator = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(creator)
    with tempfile.TemporaryDirectory(prefix="tye-script-create-") as folder:
        project = Path(folder)
        (project / ".tye").mkdir()
        (project / ".tye/project.json").write_text('{"id":"test.standard_script"}')
        (project / "Source").mkdir()
        header = creator.create_script(project, "PlayerScript")
        manifest = project / "Source/Scripts.manifest.json"
        if manifest.exists():
            raise RuntimeError("Script creation retained a second handwritten type list")
        options = SimpleNamespace(discover=str(project / "Source"), compiler=args.compiler,
            source_root=args.source_root, include_directory=[str(args.source_root / "packages/EcsScript/Runtime"), str(args.source_root / "modules/ordinary"),
                str(args.source_root / "modules/core"), str(args.source_root / "engine/sdk"),
                str(args.source_root / "engine/source")])
        row = generator.script_rows(options)[1][0]
        if row["displayName"] != "PlayerScript" or row["dataType"] != row["cppType"] + "::Fields":
            raise RuntimeError("Script name must be the component display name, not its Data type")
        expected = creator.TEMPLATE.read_text().replace("@SCRIPT_NAMESPACE@", "tye::project_scripts").replace("@SCRIPT_NAME@", "PlayerScript").replace("@SCRIPT_STABLE_NAME@", json.dumps(row["stableName"]))
        if header.read_text() != expected:
            raise RuntimeError("New scripts diverged from the authoritative template")
        original = header.read_bytes()
        generated = generator.generate(options)
        generated_ids = generator.generate_ids(options)
        (project / "ProjectScriptIds.generated.hpp").write_text(generated_ids)
        if 'Name="PlayerScript"' not in generated or "std::array<TyeScriptFieldV1,0>" not in generated:
            raise RuntimeError("Empty nested Data was not scanned with the script name")
        generated_header = project / "ProjectScripts.generated.hpp"
        generated_header.write_text(generated)
        consumer = project / "Consumer.cpp"
        consumer.write_text('''#include "ProjectScripts.generated.hpp"
#include "ProjectScriptIds.generated.hpp"
static_assert(tye::generated_script_ids::Type("''' + row["stableName"] + '''") ==
    tye::ecs_script::ScriptDefinition<tye::project_scripts::PlayerScript>::Type);
int main() {
    auto type=tye::ecs_script::ScriptType<tye::project_scripts::PlayerScript>();
    auto* state=type.Create({});
    if(!state || type.Authoring->FieldCount ||
       std::string(type.Authoring->DisplayName)!="PlayerScript") return 1;
    TyeEcsReadApiV1 read{}; TyeEcsWriteApiV1 write{}; int world=0;
    TyeEcsScriptFrameV1 frame{sizeof(TyeEcsScriptFrameV1),0,1,{},&read,&write,&world,nullptr,nullptr,nullptr};
    const bool ran=type.Tick(state,&frame) && type.Tick(state,&frame);
    type.Destroy(state); return ran?0:2;
}
''')
        executable = project / "consumer"
        command = [args.compiler, "-std=c++20", "-Wall", "-Wextra", "-Werror",
                   str(consumer), "-o", str(executable)]
        for include in options.include_directory:
            command.extend(["-I", include])
        if sys.platform == "darwin":
            sdk = subprocess.run(["/usr/bin/xcrun", "--sdk", "macosx", "--show-sdk-path"],
                                 text=True, capture_output=True, check=True).stdout.strip()
            command.extend(["-isysroot", sdk])
        subprocess.run(command, check=True)
        subprocess.run([str(executable)], check=True)

        def reject(name, **kwargs):
            try:
                creator.create_script(project, name, **kwargs)
            except (ValueError, OSError):
                if header.read_bytes() != original or manifest.exists():
                    raise RuntimeError("Rejected creation changed existing source or created a type list")
                return
            raise RuntimeError("Invalid/conflicting script creation was accepted: " + name)
        for name in ("PlayerScript", "playerscript", "class", "Data", "Start", "../Escape", "Bad;Name"):
            reject(name)
        reject("Outside", directory="Source/../Outside")
        reject("BadNamespace", cpp_namespace="tye::class")
        (project / "Source/Linked").symlink_to(project / "Source/Assets", target_is_directory=True)
        reject("LinkedScript", directory="Source/Linked")
        (header.parent / "Existing.hpp").write_text("// user-owned source\n")
        reject("Existing")
        if (header.parent / "Existing.hpp").read_text() != "// user-owned source\n":
            raise RuntimeError("Existing source was overwritten")

        # Fail the actual publication boundary; newly created source/directories
        # must roll back, and the previous manifest must remain byte-for-byte.
        with patch.object(creator.os, "link", side_effect=OSError("fixture publication failure")):
            reject("Rollback", directory="Source/Assets/NewFolder/Nested")
        if (project / "Source/Assets/NewFolder").exists():
            raise RuntimeError("Failed creation retained new source directories")
        if list((project / "Source").rglob(".Script.*")):
            raise RuntimeError("Failed creation retained lock or temporary metadata")
        # A cooperating creator owns this lock. Never remove somebody else's.
        lock = project / "Source/.Scripts.create.lock"
        lock.write_text("other creator")
        with creator.creation_lock(lock):
            reject("Locked")
        if lock.read_text() != "other creator":
            raise RuntimeError("Another creator's lock was removed")
        creator.create_script(project, "AfterUnlock")
        ready = project / "locked.txt"
        child_code = '''
import importlib.util,sys
from pathlib import Path
spec=importlib.util.spec_from_file_location("creator",sys.argv[1])
creator=importlib.util.module_from_spec(spec);spec.loader.exec_module(creator)
original=creator.tempfile.mkstemp
def blocked(*args,**kwargs):
    Path(sys.argv[3]).write_text("locked")
    sys.stdin.read(1)
    return original(*args,**kwargs)
creator.tempfile.mkstemp=blocked
creator.create_script(Path(sys.argv[2]),"Interrupted")
'''
        child = subprocess.Popen([sys.executable,"-c",child_code,
            str(args.source_root/"tools/codegen/create_ecs_script.py"),str(project),str(ready)],stdin=subprocess.PIPE)
        try:
            deadline=time.monotonic()+5
            while not ready.exists() and child.poll() is None and time.monotonic()<deadline:
                time.sleep(.01)
            if not ready.exists():
                raise RuntimeError("Interrupted creator did not acquire the project lock")
            reject("WhileLocked")
            child.kill();child.wait(timeout=5)
            if (header.parent/"Interrupted.hpp").exists():
                raise RuntimeError("Interrupted writer published a partial source")
            creator.create_script(project,"AfterTermination")
        finally:
            if child.poll() is None:
                child.kill();child.wait(timeout=5)
        with patch.object(creator.os, "link", side_effect=OSError("fixture publication failure")):
            # Also preserve absence of any manifest on failure.
            try:
                creator.create_script(project, "FirstFailure")
            except OSError:
                pass
            else:
                raise RuntimeError("Injected initial publication failure was ignored")
        if manifest.exists() or (header.parent / "FirstFailure.hpp").exists():
            raise RuntimeError("First creation failure left a partial project declaration")
    print("script_creator: standard_template script_name empty_AST compiled_lifecycle conflicts rollback source_preservation=ok")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--compiler", required=True)
    parser.add_argument("--source-root", type=Path, required=True)
    args = parser.parse_args()
    sys.path.insert(0, str(args.source_root / "tools/codegen"))
    spec = importlib.util.spec_from_file_location("script_generator", args.source_root / "tools/codegen/generate_script_data.py")
    generator = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(generator)
    check_unicode_project(args, generator)
    check_creator(args, generator)
    check_discovery(args, generator)
    check_component_references(args, generator)
    check_nested_schemas(args, generator)
    check_author_defaults(args, generator)
    with tempfile.TemporaryDirectory(prefix="tye-script-schema-") as folder:
        path = Path(folder)
        header = path / "Script.hpp"
        manifest = path / "Scripts.manifest.json"
        header.write_text("namespace sample { struct Data { float Speed=1; int Count=0; }; struct Script {}; }\n")
        row = dict(header="Script.hpp", cppType="sample::Script", dataType="sample::Data",
                   stableName="sample.script", displayName="Script", version=1, readonly=["Count"])
        options = SimpleNamespace(manifest=str(manifest), compiler=args.compiler,
                                  source_root=args.source_root, include_directory=[])
        def generate(rows):
            manifest.write_text(json.dumps(dict(format=1, scripts=rows)))
            return generator.generate(options)
        text = generate([row])
        if "TYE_SCRIPT_FLOAT,1,\"Speed\"" not in text or "TYE_SCRIPT_INT32,0,\"Count\"" not in text:
            raise RuntimeError("Generated field access metadata is incorrect")
        if generate([row]) != text:
            raise RuntimeError("Script metadata generation is unstable")
        def reject(rows, message):
            try:
                generate(rows)
            except ValueError:
                return
            raise RuntimeError(message)
        reject([row, row], "Duplicate identity accepted")
        reject([dict(row, version=True)], "Boolean version accepted")
        reject([dict(row, version=1 << 32)], "Overflowing version accepted")
        reject([dict(row, displayName="x" * 128)], "Oversized display name accepted")
        reject([dict(row, cppType="sample::Script;bad")], "Invalid C++ identity accepted")
        reject([dict(row, header="../Script.hpp")], "Source escaped the project directory")
        reject([dict(row, readonly=["Unknown"])], "Unknown readonly field accepted")
        reject([dict(row, transient="Count")], "Invalid transient field list accepted")
        original = generator.fnv
        generator.fnv = lambda _: 1
        reject([row], "Colliding field IDs accepted")
        generator.fnv = original
        header.write_text("namespace sample { struct Data { float* Pointer=nullptr; }; struct Script {}; }\n")
        reject([dict(row, readonly=[])], "Pointer field accepted as persistent script Data")
    print("script_generator: AST fields stable_ids bounds invalid_schema collision rejection=ok")
    return 0


def check_author_defaults(args, generator):
    with tempfile.TemporaryDirectory(prefix="tye-script-author-defaults-") as folder:
        root=Path(folder)
        includes=[str(args.source_root/p) for p in ("modules/ordinary","modules/core","engine/sdk", "engine/source",
            "packages/EcsScript/Runtime","packages/SceneContent/Runtime","packages/SceneDocument/Runtime","packages/TransformEcs/Runtime")]
        (root/'Scripts.hpp').write_text('''#pragma once
#include <EcsScript/include/Support/tye/ecs_script/Script.hpp>
namespace sample {
inline int Constructed=0, Lifecycle=0;
class Defaults {
public:
 struct Fields {std::int32_t Count=17; float Scratch=71; std::string Label="作者默认值";
  tye::ecs_script::Vec3 Position{1,2,3}; tye::ecs_script::EntityRef Peer{}; bool Active=true;};
 Fields Data;
 Defaults(){++Constructed;}
 void Start(const tye::ecs_script::ScriptContext&){++Lifecycle;}
 void Update(const tye::ecs_script::ScriptContext&){++Lifecycle;}
 void Destroy(){++Lifecycle;}
};
class BadDefaults {
public:
 struct Fields {tye::ecs_script::EntityRef Peer{11,22};}; Fields Data;
 BadDefaults(){++Constructed;}
 void Start(const tye::ecs_script::ScriptContext&){++Lifecycle;}
 void Update(const tye::ecs_script::ScriptContext&){++Lifecycle;}
 void Destroy(){++Lifecycle;}
};
}
''',encoding='utf-8')
        rows=[dict(header='Scripts.hpp',cppType='sample::Defaults',dataType='sample::Defaults::Fields',
            stableName='sample.defaults',displayName='Defaults',version=1,readonly=['Count'],transient=['Scratch']),
            dict(header='Scripts.hpp',cppType='sample::BadDefaults',dataType='sample::BadDefaults::Fields',
                stableName='sample.bad_defaults',displayName='BadDefaults',version=1)]
        manifest=root/'Scripts.json';manifest.write_text(json.dumps(dict(format=1,scripts=rows)))
        options=SimpleNamespace(manifest=str(manifest),compiler=args.compiler,source_root=args.source_root,include_directory=includes)
        (root/'Generated.hpp').write_text(generator.generate(options),encoding='utf-8')
        consumer=root/'Consumer.cpp'
        consumer.write_text('''#include "Generated.hpp"
#include <SceneContent/include/Support/tye/scene_content/ScriptAdapter.hpp>
#include <SceneDocument/include/Support/tye/scene_document/ContentJson.hpp>
int main(){
 using namespace tye; using namespace scene_content;
 using Definition=ecs_script::ScriptDefinition<sample::Defaults>;
 unsigned visited=0; generated_script_data::VisitTypes([&]<class T>(){
  static_assert(ecs_script::ScriptDefinition<T>::Type!=0); ++visited;});
 if(visited!=2)return 1;
 const auto fields=ScriptFields(Definition::Fields); const auto contract=ScriptContract<sample::Defaults>(fields);
 auto record=contract.CreateRecord(); if(!record || record.Value().Fields.size()!=5)return 2;
 const auto find=[&](const char* name)->const ContentField*{
  const auto field=std::find_if(Definition::Fields.begin(),Definition::Fields.end(),[&](const auto& f){return std::string_view(f.Name)==name;});
  if(field==Definition::Fields.end())return nullptr;
  const auto value=std::find_if(record.Value().Fields.begin(),record.Value().Fields.end(),[&](const auto& f){return f.Id==field->Id;});
  return value==record.Value().Fields.end()?nullptr:&*value;};
 if(!find("Count") || std::get<std::int32_t>(find("Count")->Value)!=17 || find("Scratch"))return 3;
 if(!find("Label") || std::get<std::string>(find("Label")->Value)!="作者默认值")return 4;
 if(!find("Position") || std::get<std::array<float,3>>(find("Position")->Value)!=std::array<float,3>{1,2,3})return 5;
 ContentDocument document; document.Entities.push_back({{1,1},{},"Default script",{record.Value()}});
 const std::array catalog{contract}; if(!ValidateContentTypes(document,catalog,{}))return 6;
 auto text=EncodeContentText(document); if(!text || !DecodeContentText(text.Value()))return 7;
 auto bad=ScriptDefaultRecord<sample::BadDefaults>();
 if(bad || bad.GetError().Message().find("Peer")==std::string_view::npos)return 8;
 if(sample::Constructed || sample::Lifecycle)return 9;
 return 0;
}
''',encoding='utf-8')
        command=[args.compiler,'-std=c++20','-Wall','-Wextra','-Werror',str(consumer),'-o',str(root/'consumer')]
        for include in includes:command.extend(['-I',include])
        if sys.platform=='darwin':
            sdk=subprocess.run(['/usr/bin/xcrun','--sdk','macosx','--show-sdk-path'],capture_output=True,text=True,check=True).stdout.strip()
            command.extend(['-isysroot',sdk])
        subprocess.run(command,check=True);subprocess.run([str(root/'consumer')],check=True)
    print('script_author_defaults: generated_types readonly transient portable_fields rejected_runtime_refs no_gameplay_construction=ok')


def check_nested_schemas(args, generator):
    with tempfile.TemporaryDirectory(prefix="tye-nested-script-") as folder:
        root=Path(folder);header=root / "Script.hpp"
        includes=[str(args.source_root / p) for p in ("modules/ordinary","modules/core","engine/sdk", "engine/source","packages/EcsScript/Runtime")]
        prefix='''#include <EcsScript/include/Support/tye/ecs_script/Script.hpp>
#include <array>
#include <vector>
namespace sample { class Target { public: struct Fields {float Value=1;}; Fields Data; };
'''
        header.write_text(prefix+'''struct Output {bool Valid=false;float Rotation[4]{};};
struct Data {Output Live;std::array<tye::ecs_script::ReadOnlyComponentHandle<Target>,2> Links;};
class Script {}; }
''')
        manifest=root / "manifest.json"
        row=dict(header="Script.hpp",cppType="sample::Script",dataType="sample::Data",stableName="sample.nested",displayName="Nested",version=1,readonly=["Live"],transient=["Live"])
        target=dict(header="Script.hpp",cppType="sample::Target",dataType="sample::Target::Fields",stableName="sample.target",displayName="Target",version=1)
        manifest.write_text(json.dumps(dict(format=1,scripts=[row,target])))
        options=SimpleNamespace(manifest=str(manifest),compiler=args.compiler,source_root=args.source_root,include_directory=includes)
        text=generator.generate(options)
        if 'TYE_SCRIPT_BOOL,0,"Live.Valid",0ull,1' not in text or 'data.Live.Rotation[3]' not in text or 'TYE_SCRIPT_COMPONENT,1,"Links[1]"' not in text:
            raise RuntimeError("Recursive policies, array indexing or const handles were lost")
        for declaration in ("struct Data {float Values[65];};", "struct Data {std::vector<float> Values;};",
                            "struct Data {struct Child {float* Pointer;} Live;};",
                            "struct Data {class Child {float Value;} Live;};"):
            header.write_text(prefix+declaration+" class Script {}; }\n")
            bad=dict(row,readonly=[],transient=[])
            manifest.write_text(json.dumps(dict(format=1,scripts=[bad,target])))
            try:generator.generate(options)
            except ValueError:pass
            else:raise RuntimeError("Unsupported nested Data was accepted: "+declaration)
    print("nested_script: recursive_policies fixed_arrays const_references bounded_rejection=ok")


def check_discovery(args, generator):
    with tempfile.TemporaryDirectory(prefix="tye-script-discovery-") as folder:
        root=Path(folder)
        includes=[str(args.source_root / p) for p in ("modules/ordinary","modules/core","engine/sdk", "engine/source","packages/EcsScript/Runtime")]
        health=root / "Health.hpp"
        health.write_text('''#pragma once
#include <EcsScript/include/Support/tye/ecs_script/Script.hpp>
namespace discovered {
class Health { public:
    struct Fields { float Hp=100; }; Fields Data{};
    void Start(tye::ecs_script::ScriptContext&) {} void Update(tye::ecs_script::ScriptContext&) {} void Destroy() {}
}; }
TYE_ECS_SCRIPT(discovered::Health, "discovery.health", 1)
TYE_ECS_SCRIPT_READONLY(discovered::Health, "Hp")
TYE_ECS_SCRIPT_TRANSIENT(discovered::Health, "Hp")
#if 0
TYE_ECS_SCRIPT(discovered::Absent, "discovery.absent", 1)
#endif
// TYE_ECS_SCRIPT(discovered::Comment, "discovery.comment", 1)
''')
        damage=root / "Damage.hpp"
        damage.write_text('''#pragma once
#include "Health.hpp"
namespace discovered { class Damage { public:
    struct Fields { tye::ecs_script::ComponentHandle<Health> Target; }; Fields Data{};
    void Start(tye::ecs_script::ScriptContext&) {} void Update(tye::ecs_script::ScriptContext&) {} void Destroy() {}
}; }
TYE_ECS_SCRIPT(discovered::Damage, "discovery.damage", 1, "Damage Tool")
''')
        def options():
            return SimpleNamespace(discover=str(root),compiler=args.compiler,source_root=root,include_directory=includes)
        text=generator.generate(options())
        if 'return 2;' not in text or 'Name="Damage Tool"' not in text or 'TYE_SCRIPT_FLOAT,0,"Hp",0ull,1' not in text:
            raise RuntimeError("Discovery lost unique included declarations, display name or readonly fields")
        if 'discovered::Absent' in text or 'discovered::Comment' in text or 'TYE_SCRIPT_COMPONENT,1,"Target"' not in text:
            raise RuntimeError("Discovery accepted inactive source or lost an automatic component reference")
        ids=generator.generate_ids(options())
        moved=root / "Moved";moved.mkdir();health.rename(moved / health.name)
        damage.write_text(damage.read_text().replace('"Health.hpp"','"Moved/Health.hpp"'))
        if generator.generate_ids(options())!=ids:
            raise RuntimeError("Moving script source changed persisted type identity")
        # Add a source file only, without changing a CMake list or manifest.
        extra=root / "Added.hpp"
        extra.write_text(damage.read_text().replace("Damage", "Added").replace("discovery.damage", "discovery.added"))
        added=generator.generate(options())
        if 'return 3;' not in added or 'ScriptDefinition<discovered::Added>' not in added:
            raise RuntimeError("A newly marked source file was not registered automatically")
        (root / "Generated.hpp").write_text(added)
        consumer=root / "Consumer.cpp"
        consumer.write_text('''#include "Generated.hpp"
int main(){ auto& catalog=tye::generated_script_data::Catalog;
 if(catalog.Count()!=3)return 1;
 for(unsigned i=0;i<3;++i){TyeEcsScriptTypeV1 type{};if(!catalog.Read(i,&type))return 2;
 auto* state=type.Create({});if(!state)return 3;type.Destroy(state);}return 0;}
''')
        command=[args.compiler,"-std=c++20","-Wall","-Wextra","-Werror",str(consumer),"-o",str(root / "consumer")]
        for include in includes:command.extend(["-I",include])
        if sys.platform=="darwin":
            sdk=subprocess.run(["/usr/bin/xcrun","--sdk","macosx","--show-sdk-path"],capture_output=True,text=True,check=True).stdout.strip()
            command.extend(["-isysroot",sdk])
        subprocess.run(command,check=True);subprocess.run([str(root / "consumer")],check=True)
        extra.write_text(extra.read_text().replace("discovery.added","discovery.health"))
        try:generator.generate(options())
        except ValueError:pass
        else:raise RuntimeError("Discovery accepted duplicate stable identities")
        extra.unlink();(moved / health.name).unlink()
        try:generator.generate(options())
        except ValueError:pass
        else:raise RuntimeError("Discovery accepted a missing script dependency")
    print("script_discovery: source_only_add preprocessing includes dedup rename_ids readonly typed_reference compiled_catalog collision missing_dependency=ok")


def check_component_references(args, generator):
    with tempfile.TemporaryDirectory(prefix="tye-script-references-") as folder:
        path = Path(folder)
        header = path / "Scripts.hpp"
        header.write_text('''#pragma once
#include <EcsScript/include/Support/tye/ecs_script/Script.hpp>
namespace sample {
class Health {
public:
    struct Fields { float Hp=100; }; Fields Data{};
    void Start(tye::ecs_script::ScriptContext&) {} void Update(tye::ecs_script::ScriptContext&) {} void Destroy() {}
};
using HealthLink=tye::ecs_script::ComponentHandle<Health>;
class Damage {
public:
    struct Fields { HealthLink Target; }; Fields Data{};
    void Start(tye::ecs_script::ScriptContext& context) {
        Data.Target=context.Entities().GetComponent<Health>(context.Entity());
    }
    void Update(tye::ecs_script::ScriptContext&) { if(Data.Target)Data.Target->Hp-=1; }
    void Destroy() {}
};
class Self {
public:
    struct Fields { tye::ecs_script::ComponentHandle<Self> Target; }; Fields Data{};
    void Start(tye::ecs_script::ScriptContext&) {} void Update(tye::ecs_script::ScriptContext&) {} void Destroy() {}
};
}
''')
        manifest = path / "Scripts.manifest.json"
        rows = [dict(header="Scripts.hpp", cppType="sample::" + name,
                     dataType="sample::" + name + "::Fields", stableName="sample." + name,
                     displayName=name, version=1) for name in ("Damage", "Health", "Self")]
        options = SimpleNamespace(manifest=str(manifest), compiler=args.compiler,
            source_root=args.source_root, include_directory=[str(args.source_root / p)
                for p in ("modules/ordinary", "modules/core", "engine/sdk", "engine/source", "packages/EcsScript/Runtime")])
        manifest.write_text(json.dumps(dict(format=1, scripts=rows)))
        generated = generator.generate(options)
        if f'TYE_SCRIPT_COMPONENT,1,"Target",{generator.fnv("sample.Health")}ull' not in generated:
            raise RuntimeError("Aliased ComponentHandle lost its stable target identity")
        (path / "Generated.hpp").write_text(generated)
        consumer = path / "Consumer.cpp"
        consumer.write_text('''#include "Generated.hpp"
int main() {
    auto health=tye::ecs_script::ScriptType<sample::Health>();
    auto damage=tye::ecs_script::ScriptType<sample::Damage>();
    auto* state=damage.Create({});
    if(!state || !damage.ComponentData || !damage.ComponentTypeKey)return 1;
    const auto& field=damage.Authoring->Fields[0];
    TyeScriptValueV1 value{};value.Kind=TYE_SCRIPT_COMPONENT;value.Entity={11,12};value.Unsigned=health.TypeId;
    if(!damage.Authoring->Write(state,field.Id,&value))return 2;
    TyeScriptValueV1 read{};
    if(!damage.Authoring->Read(state,field.Id,&read) || read.Entity.Low!=12 || read.Unsigned!=health.TypeId)return 3;
    value.Unsigned=damage.TypeId;
    if(damage.Authoring->Write(state,field.Id,&value))return 4;
    damage.Destroy(state);return 0;
}
''')
        command = [args.compiler, "-std=c++20", "-Wall", "-Wextra", "-Werror",
                   str(consumer), "-o", str(path / "consumer")]
        for include in options.include_directory:
            command.extend(["-I", include])
        if sys.platform == "darwin":
            sdk = subprocess.run(["/usr/bin/xcrun", "--sdk", "macosx", "--show-sdk-path"],
                                 text=True, capture_output=True, check=True).stdout.strip()
            command.extend(["-isysroot", sdk])
        subprocess.run(command, check=True)
        subprocess.run([str(path / "consumer")], check=True)
        manifest.write_text(json.dumps(dict(format=1, scripts=[rows[0]])))
        try:
            generator.generate(options)
        except ValueError as error:
            if "not a registered script" not in str(error):
                raise
        else:
            raise RuntimeError("An unregistered ComponentHandle target was accepted")
    print("script_reference_generator: alias self_reference forward_catalog typed_codec compiled_API missing_target=ok")


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (ValueError, RuntimeError) as error:
        print(error, file=sys.stderr)
        raise SystemExit(1)
