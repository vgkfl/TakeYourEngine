#!/usr/bin/env python3
"""Offline schema-lock and AST rejection checks for user components."""

import argparse
import json
from pathlib import Path
import subprocess
import sys
import tempfile


def run(generator, compiler, root, manifest, lock, output, update=False):
    command = [sys.executable, str(generator), "--manifest", str(manifest),
               "--lock", str(lock), "--output", str(output),
               "--traits-output", str(output.with_name("traits.hpp")),
               "--compiler", compiler, "--source-root", str(root)]
    if update:
        command.append("--update-lock")
    return subprocess.run(command, text=True, capture_output=True, check=False)


def check_nested(args, generator):
    with tempfile.TemporaryDirectory(prefix="tye-nested-component-") as folder:
        path=Path(folder)
        header=path / "Data.hpp"
        header.write_text('''namespace sample {
struct Sample { bool Valid=false; unsigned long long Tick=0; };
struct Settings { int Mode=-2; float Weights[2]{1,2}; };
struct Data { Settings Config; Sample Output; bool Enabled=true; };
}''')
        row=dict(header="Data.hpp",cppType="sample::Data",stableName="sample.nested",
                 displayName="Nested",version=1,readonly=["Config.Mode","Output"],transient=["Output"])
        manifest=path / "manifest.json";manifest.write_text(json.dumps(dict(format=1,components=[row])))
        lock=path / "lock.json";output=path / "generated.hpp"
        result=run(generator,args.compiler,args.source_root,manifest,lock,output,update=True)
        if result.returncode:raise RuntimeError(result.stderr)
        source=path / "Test.cpp"
        source.write_text('''#include "generated.hpp"
#include <Ecs/include/Support/tye/ecs/ComponentFieldAccess.hpp>
using D=tye::generated_component_data::Definition<sample::Data>;
int main(){sample::Data a{},b{};a.Output={true,99};std::vector<std::uint8_t> bytes;
 if(!D::Encode(a,bytes) || !D::Decode(bytes,b) || b.Output.Valid || b.Output.Tick || b.Config.Mode!=-2 || !b.Enabled)return 1;
 if(!D::EditText(a,3,"8",b) || b.Config.Weights[1]!=8 || b.Config.Weights[0]!=1 || b.Output.Tick!=99)return 2;
 if(D::EditText(a,1,"4",b) || D::EditText(a,4,"1",b))return 3;
 if(!D::EditText(a,6,"false",b) || b.Enabled)return 4;
 auto corrupt=bytes;corrupt.back()=2;const auto old=b;
 if(D::Decode(corrupt,b) || b.Config.Weights[1]!=old.Config.Weights[1] || b.Enabled!=old.Enabled)return 5;
 if(tye::ecs::data::FormatField(reinterpret_cast<const std::byte*>(&a.Config.Mode),tye::ecs::data::FieldKind::Int32)!="-2")return 6;
 return 0;}
''')
        binary=path / "test"
        command=[args.compiler,"-std=c++20",str(source),"-o",str(binary),"-I",str(args.source_root / "modules/core"),"-I",str(args.source_root / "engine/sdk")]
        if sys.platform=="darwin":
            sdk=subprocess.run(["/usr/bin/xcrun","--sdk","macosx","--show-sdk-path"],text=True,capture_output=True,check=True).stdout.strip()
            command.extend(["-isysroot",sdk])
        subprocess.run(command,check=True);subprocess.run([str(binary)],check=True)
        frozen=lock.read_bytes()
        for version in (True,1<<32):
            manifest.write_text(json.dumps(dict(format=1,components=[dict(row,version=version)])))
            result=run(generator,args.compiler,args.source_root,manifest,lock,output,update=True)
            if not result.returncode or lock.read_bytes()!=frozen:
                raise RuntimeError("Invalid component schema version was accepted")
        row["transient"]=["Config"]
        manifest.write_text(json.dumps(dict(format=1,components=[row])))
        result=run(generator,args.compiler,args.source_root,manifest,lock,output,update=True)
        if not result.returncode or "migration" not in result.stderr or lock.read_bytes()!=frozen:
            raise RuntimeError("Nested persistence policy bypassed the schema lock")
    print("nested_component: typed_offsets arrays bool int readonly transient restore rollback migration=ok")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--compiler", required=True)
    parser.add_argument("--source-root", type=Path, required=True)
    args = parser.parse_args()
    generator = args.source_root / "tools/codegen/generate_component_data.py"
    check_nested(args,generator)
    with tempfile.TemporaryDirectory(prefix="tye-component-schema-") as folder:
        path = Path(folder)
        header = path / "UserData.hpp"
        manifest = path / "components.json"
        lock = path / "components.lock.json"
        output = path / "generated.hpp"
        header.write_text("#include <cstdint>\nnamespace sample {\n"
                          "struct UserData { std::uint32_t Count = 0; float Weight = 0; };\n"
                          "}\n", encoding="utf-8")
        document = {"format": 1, "components": [{
            "header": "UserData.hpp", "cppType": "sample::UserData",
            "stableName": "sample.user_data", "displayName": "User Data",
            "version": 1}]}
        manifest.write_text(json.dumps(document), encoding="utf-8")
        first = run(generator, args.compiler, args.source_root, manifest,
                    lock, output, update=True)
        if first.returncode or not lock.is_file() or not output.is_file() or \
                "EcsComponentTraits<sample::UserData>" not in \
                output.with_name("traits.hpp").read_text(encoding="utf-8"):
            raise RuntimeError(f"first user component failed: {first.stderr}")
        frozen = lock.read_bytes()
        if run(generator, args.compiler, args.source_root, manifest,
               lock, output).returncode or lock.read_bytes() != frozen:
            raise RuntimeError("normal generation did not preserve the schema lock")
        header.write_text("#include <cstdint>\nnamespace sample {\n"
                          "struct UserData { std::uint32_t Count = 0; "
                          "float Weight = 0; float Added = 0; };\n}\n",
                          encoding="utf-8")
        changed = run(generator, args.compiler, args.source_root, manifest,
                      lock, output, update=True)
        if changed.returncode == 0 or "migration" not in changed.stderr or \
                lock.read_bytes() != frozen:
            raise RuntimeError("schema evolution bypassed the migration gate")
        header.write_text("#include <cstdint>\nnamespace sample {\n"
                          "struct UserData { std::uint32_t Count = 0; "
                          "float* Weight = nullptr; };\n}\n",
                          encoding="utf-8")
        pointer = run(generator, args.compiler, args.source_root, manifest,
                      lock, output)
        if pointer.returncode == 0 or "unsupported field type" not in pointer.stderr:
            raise RuntimeError("raw pointer was accepted as durable Data")
        document["components"][0]["stableName"] = "sample.changed"
        manifest.write_text(json.dumps(document), encoding="utf-8")
        header.write_text("#include <cstdint>\nnamespace sample {\n"
                          "struct UserData { std::uint32_t Count = 0; "
                          "float Weight = 0; };\n}\n", encoding="utf-8")
        renamed = run(generator, args.compiler, args.source_root, manifest,
                      lock, output)
        if renamed.returncode == 0 or "migration" not in renamed.stderr:
            raise RuntimeError("stable type identity was silently replaced")
        # A user's float[3] component must get editable metadata and the same
        # field codec as built-in vectors, without a hand-written adapter.
        vector_path = path / "vectors"
        vector_path.mkdir()
        (vector_path / "Vectors.hpp").write_text(
            "namespace sample { struct VectorData { float Position[3]{}; float Weight=1; }; }\n",
            encoding="utf-8")
        vector_manifest = vector_path / "manifest.json"
        vector_manifest.write_text(json.dumps({"format": 1, "components": [{
            "header": "Vectors.hpp", "cppType": "sample::VectorData",
            "stableName": "sample.vector_data", "displayName": "Vector Data", "version": 1}]}), encoding="utf-8")
        vector_output = vector_path / "generated.hpp"
        vector_result = run(generator, args.compiler, args.source_root, vector_manifest,
                            vector_path / "lock.json", vector_output, update=True)
        if vector_result.returncode or 'FieldKind::Float3' not in vector_output.read_text():
            raise RuntimeError(f"user vector metadata failed: {vector_result.stderr}")
        vector_source = vector_path / "Codec.cpp"
        vector_source.write_text('#include "generated.hpp"\n'
            'using D=tye::generated_component_data::Definition<sample::VectorData>;\n'
            'int main() { sample::VectorData a{{1,2,3},4}, b{}; std::vector<std::uint8_t> bytes;\n'
            'if(!D::Encode(a,bytes) || !D::Decode(bytes,b) || b.Position[2]!=3) return 1;\n'
            'if(!D::EditText(a,1,"5, 6, 7",b) || b.Position[0]!=5 || b.Position[2]!=7 || b.Weight!=4) return 2;\n'
            'if(D::EditText(a,1,"8, 9, nan",b) || b.Position[0]!=5 || b.Position[2]!=7) return 3;\n'
            'return 0; }\n', encoding="utf-8")
        vector_binary = vector_path / "codec"
        vector_command = [args.compiler, "-std=c++20", str(vector_source), "-o", str(vector_binary),
            "-I", str(args.source_root / "modules/core"), "-I", str(args.source_root / "engine/sdk")]
        if sys.platform == "darwin":
            sdk = subprocess.run(["/usr/bin/xcrun", "--sdk", "macosx", "--show-sdk-path"],
                                 text=True, capture_output=True, check=True)
            vector_command.extend(["-isysroot", sdk.stdout.strip()])
        vector_compile = subprocess.run(vector_command, text=True, capture_output=True, check=False)
        if vector_compile.returncode or subprocess.run([str(vector_binary)], check=False).returncode:
            raise RuntimeError(f"user vector codec/edit failed: {vector_compile.stderr}")
        # Empty marker declarations share the same generator and schema lock.
        marker_path = path / "markers"
        marker_path.mkdir()
        marker_header = marker_path / "Markers.hpp"
        marker_manifest = marker_path / "manifest.json"
        marker_lock = marker_path / "lock.json"
        marker_output = marker_path / "generated.hpp"
        marker_header.write_text("namespace sample { struct Player {}; struct Solid {}; }\n", encoding="utf-8")
        marker_document = {"format": 1, "components": [
            {"header": "Markers.hpp", "cppType": "sample::Player", "stableName": "sample.player",
             "displayName": "Player", "version": 1, "kind": "tag"},
            {"header": "Markers.hpp", "cppType": "sample::Solid", "stableName": "sample.solid",
             "displayName": "Solid", "version": 1, "kind": "layer"}]}
        marker_manifest.write_text(json.dumps(marker_document), encoding="utf-8")
        generated = run(generator, args.compiler, args.source_root, marker_manifest,
                        marker_lock, marker_output, update=True)
        if generated.returncode:
            raise RuntimeError(f"empty markers failed: {generated.stderr}")
        marker_frozen = marker_lock.read_bytes()
        marker_document["components"].reverse()
        marker_manifest.write_text(json.dumps(marker_document), encoding="utf-8")
        reordered = run(generator, args.compiler, args.source_root, marker_manifest,
                        marker_lock, marker_output)
        if reordered.returncode or marker_lock.read_bytes() != marker_frozen:
            raise RuntimeError("marker reorder changed locked identities")
        source = marker_path / "Codec.cpp"
        source.write_text('#include "generated.hpp"\n'
            'using P = tye::generated_component_data::Definition<sample::Player>;\n'
            'static_assert(P::Type == tye::MakeTypeId("sample.player"));\n'
            'static_assert(P::Kind == TYE_ECS_COMPONENT_TAG_V1 && P::Fields.empty());\n'
            'int main() { sample::Player a{}, b{}; std::vector<std::uint8_t> bytes;\n'
            'if (!P::Encode(a, bytes) || !P::Decode(bytes, b)) return 1;\n'
            'bytes.push_back(0); return P::Decode(bytes, b) ? 2 : 0; }\n', encoding="utf-8")
        binary = marker_path / "codec"
        compile_command = [args.compiler, "-std=c++20", str(source), "-o", str(binary),
            "-I", str(args.source_root / "modules/core"), "-I", str(args.source_root / "engine/sdk")]
        if sys.platform == "darwin":
            sdk = subprocess.run(["/usr/bin/xcrun", "--sdk", "macosx", "--show-sdk-path"],
                                 text=True, capture_output=True, check=True)
            compile_command.extend(["-isysroot", sdk.stdout.strip()])
        compiled = subprocess.run(compile_command,
            text=True, capture_output=True, check=False)
        if compiled.returncode or subprocess.run([str(binary)], check=False).returncode:
            raise RuntimeError(f"generated marker codec did not compile/run: {compiled.stderr}")
        marker_header.write_text("namespace sample { struct Player { int Value; }; struct Solid {}; }\n",
                                 encoding="utf-8")
        nonempty = run(generator, args.compiler, args.source_root, marker_manifest, marker_lock, marker_output)
        if nonempty.returncode == 0 or "must be empty" not in nonempty.stderr:
            raise RuntimeError("nonempty marker accepted")
        marker_header.write_text("namespace sample { struct Player {}; struct Solid {}; }\n", encoding="utf-8")
        marker_document["components"][0]["kind"] = "tag"
        marker_manifest.write_text(json.dumps(marker_document), encoding="utf-8")
        changed_kind = run(generator, args.compiler, args.source_root, marker_manifest, marker_lock, marker_output, update=True)
        if changed_kind.returncode == 0 or "migration" not in changed_kind.stderr or marker_lock.read_bytes() != marker_frozen:
            raise RuntimeError("marker category silently changed")
        marker_document["components"][0]["kind"] = "invalid"
        marker_manifest.write_text(json.dumps(marker_document), encoding="utf-8")
        invalid = run(generator, args.compiler, args.source_root, marker_manifest, marker_lock, marker_output)
        if invalid.returncode == 0 or "invalid component kind" not in invalid.stderr:
            raise RuntimeError("invalid marker category accepted")
        marker_document["components"][0]["kind"] = "layer"
        marker_document["components"][0]["stableName"] = "sample.player"
        marker_manifest.write_text(json.dumps(marker_document), encoding="utf-8")
        duplicate = run(generator, args.compiler, args.source_root, marker_manifest, marker_lock, marker_output)
        if duplicate.returncode == 0 or "duplicate component identity" not in duplicate.stderr:
            raise RuntimeError("duplicate marker identity accepted")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except RuntimeError as error:
        print(error, file=sys.stderr)
        raise SystemExit(1)
