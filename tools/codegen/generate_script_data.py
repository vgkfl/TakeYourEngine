#!/usr/bin/env python3
"""Compile project script Data metadata from Clang AST; never parse source with regex."""
import argparse
import json
import pathlib
import re
import subprocess
import sys
from generate_resource_data import clang_ast
from data_field_model import expand_fields

def script_rows(args):
    if hasattr(args, "declarations"):
        return pathlib.Path(args.owner_root).resolve(), args.declarations
    if not getattr(args, "discover", None):
        data = json.loads(pathlib.Path(args.manifest).read_text())
        if data.get("format") != 1 or not isinstance(data.get("scripts"), list):
            raise ValueError("Scripts require a format=1 manifest")
        return pathlib.Path(args.manifest).resolve().parent, data["scripts"]
    if hasattr(args, "_discovered_scripts"):
        return args._discovered_scripts
    root = pathlib.Path(args.discover).resolve(strict=True)
    rows, readonly, transient = {}, {}, {}
    # Only explicit declarations are candidates. Clang preprocessing removes
    # comments/inactive branches and expands includes before metadata is read.
    for header in sorted(root.rglob("*")):
        if header.suffix not in (".h", ".hpp") or not header.is_file():
            continue
        if not re.search(r'\bTYE_ECS_SCRIPT(?:_READONLY|_TRANSIENT)?\s*\(', header.read_text()):
            continue
        if header.is_symlink() or root not in header.resolve().parents:
            raise ValueError("Script declarations cannot escape the project Source directory")
        command = [args.compiler, "-std=c++20", "-x", "c++-header", "-E", "-P",
            '-DTYE_ECS_SCRIPT(T,S,V,...)=TYE_DISCOVER_SCRIPT(__FILE__,#T,S,V __VA_OPT__(,) __VA_ARGS__)',
            '-DTYE_ECS_SCRIPT_READONLY(T,...)=TYE_DISCOVER_READONLY(#T,__VA_ARGS__)',
            '-DTYE_ECS_SCRIPT_TRANSIENT(T,...)=TYE_DISCOVER_TRANSIENT(#T,__VA_ARGS__)']
        for include in args.include_directory:
            command.extend(["-I", include])
        if sys.platform == "darwin":
            sdk = subprocess.run(["/usr/bin/xcrun", "--sdk", "macosx", "--show-sdk-path"],
                capture_output=True, text=True, check=True).stdout.strip()
            command.extend(["-isysroot", sdk])
        command.append(str(header))
        result = subprocess.run(command, capture_output=True, text=True)
        if result.returncode:
            raise ValueError(f"Cannot discover scripts in {header}: {result.stderr.strip()}")
        quoted = r'"(?:[^"\\]|\\.)*"'
        declarations = re.finditer(r'TYE_DISCOVER_SCRIPT\(\s*(' + quoted + r')\s*,\s*(' + quoted +
            r')\s*,\s*(' + quoted + r')\s*,\s*([0-9]+)\s*(?:,\s*(' + quoted + r')\s*)?\)', result.stdout)
        for match in declarations:
            source, cpp_type, stable = (json.loads(match.group(i)) for i in (1, 2, 3))
            source = pathlib.Path(source).resolve()
            if root not in source.parents:
                raise ValueError("Discovered script is outside the project Source directory")
            row = dict(header=source.relative_to(root).as_posix(), cppType=cpp_type,
                stableName=stable, displayName=json.loads(match.group(5)) if match.group(5) else cpp_type.rsplit("::", 1)[-1], version=int(match.group(4)))
            if cpp_type in rows and rows[cpp_type] != row:
                raise ValueError("Conflicting script declarations: " + cpp_type)
            rows[cpp_type] = row
        for marker, policies in (("READONLY", readonly), ("TRANSIENT", transient)):
            for match in re.finditer(r'TYE_DISCOVER_' + marker + r'\(\s*(' + quoted + r')\s*,([^)]*)\)', result.stdout):
                cpp_type = json.loads(match.group(1))
                fields = json.loads("[" + match.group(2) + "]")
                if cpp_type in policies and policies[cpp_type] != fields:
                    raise ValueError("Conflicting field declarations: " + cpp_type)
                policies[cpp_type] = fields
        if re.search(r'\bTYE_DISCOVER_SCRIPT\s*\(', re.sub(
                r'TYE_DISCOVER_SCRIPT\(\s*' + quoted + r'\s*,\s*' + quoted + r'\s*,\s*' + quoted + r'\s*,\s*[0-9]+\s*(?:,\s*' + quoted + r'\s*)?\)', '', result.stdout)):
            raise ValueError("Invalid script declaration in " + str(header))
    for cpp_type in readonly.keys() | transient.keys():
        if cpp_type not in rows:
            raise ValueError("Readonly declaration has no script: " + cpp_type)
    for cpp_type, row in rows.items():
        node = clang_ast(args.compiler, pathlib.Path(args.source_root), args.include_directory,
            str(root / row["header"]), cpp_type)
        data = [child for child in node.get("inner", []) if child.get("kind") == "FieldDecl" and child.get("name") == "Data"]
        if len(data) != 1:
            raise ValueError("A discovered script needs one Data field: " + cpp_type)
        field_type = data[0]["type"]
        row["dataType"] = field_type.get("desugaredQualType", field_type["qualType"])
        row["readonly"] = readonly.get(cpp_type, [])
        row["transient"] = transient.get(cpp_type, [])
    args._discovered_scripts = root, list(rows.values())
    return args._discovered_scripts

KINDS = {"Int32": "INT32", "Unsigned32": "UINT32", "Unsigned64": "UINT64",
         "Boolean": "BOOL", "Float32": "FLOAT", "Float3": "VEC3",
         "Text": "TEXT", "Entity": "ENTITY", "Component": "COMPONENT"}

def fnv(text):
    value = 14695981039346656037
    for byte in text.encode():
        value = ((value ^ byte) * 1099511628211) & ((1 << 64) - 1)
    return value

def generate_ids(args):
    """Lightweight identities for tools that must not include script implementations.

    Called after generate() has validated the manifest and its schemas.
    """
    _, rows = script_rows(args)
    lines = ["// Generated script identities. Do not edit.", "#pragma once",
             "#include <array>", "#include <cstdint>", "#include <string_view>",
             "namespace tye::generated_script_ids {",
             "struct Identity { std::string_view Name; std::uint64_t Type; };",
             f"inline constexpr std::array<Identity,{len(rows)}> Identities{{{{"]
    for row in rows:
        lines.append(f"    {{{json.dumps(row['stableName'], ensure_ascii=False)},{fnv(row['stableName'])}ull}},")
    lines += ["}};", "consteval std::uint64_t Type(std::string_view name) {",
              "    for (const auto& identity : Identities) if (identity.Name == name) return identity.Type;",
              '    throw "Unknown generated script identity";', "}", "}", ""]
    return "\n".join(lines)

def component_target(cpp_type, scripts):
    match = re.fullmatch(r"tye::ecs_script::ComponentHandle<\s*(?:const )?([A-Za-z_]\w*(?:::[A-Za-z_]\w*)*)\s*>", cpp_type)
    if not match:
        return None
    target = scripts.get(match.group(1))
    if target is None:
        raise ValueError(f"ComponentHandle target is not a registered script: {match.group(1)}")
    return target

def generate(args):
    source_root, declarations = script_rows(args)
    if len(declarations) > 256:
        raise ValueError("A project may register at most 256 script types")
    names, ids, type_ids = set(), set(), set()
    lines = ["// Generated script metadata. Do not edit.", "#pragma once",
             "#include <EcsScript/include/Support/tye/ecs_script/Script.hpp>", "#include <array>"]
    rows = []
    scripts = {row.get("cppType"): row for row in declarations}
    for row in declarations:
        script, state, stable = row["cppType"], row["dataType"], row["stableName"]
        for name in (script, state):
            if not isinstance(name, str) or not re.fullmatch(r"[A-Za-z_]\w*(?:::[A-Za-z_]\w*)*", name):
                raise ValueError("Script and Data names must be qualified C++ type names")
        if not isinstance(stable, str) or not stable or "\0" in stable:
            raise ValueError("Invalid stable script name")
        display = row["displayName"]
        if not isinstance(display, str) or not display or "\0" in display or len(display.encode()) >= 128:
            raise ValueError("Script display name exceeds contract")
        source = row["header"]
        if row.get("sourcePrefix", "Source/") not in ("", "Source/"):
            raise ValueError("Invalid script authoring source prefix")
        if not isinstance(source, str) or not source or "\0" in source or pathlib.Path(source).is_absolute() or len((row.get("sourcePrefix", "Source/") + source).encode()) >= 256:
            raise ValueError("Script source path exceeds contract")
        header = (source_root / row["header"]).resolve()
        if not header.is_file() or source_root not in header.parents:
            raise ValueError("Script source must be inside the project Source directory")
        if header.relative_to(source_root).as_posix() != row["header"]:
            raise ValueError("Script source path must be canonical and relative to Source")
        if script in names or stable in ids or fnv(stable) in type_ids or not fnv(stable) or type(row["version"]) is not int or not 1 <= row["version"] <= 0xffffffff:
            raise ValueError("Duplicate/invalid script identity")
        names.add(script); ids.add(stable); type_ids.add(fnv(stable))
        for key in ("transient", "readonly"):
            values = row.get(key, [])
            if not isinstance(values, list) or any(not isinstance(v, str) for v in values) or len(set(values)) != len(values):
                raise ValueError(f"Invalid {key} field list")
        def adapter(cpp_type):
            if cpp_type == "tye::ecs_script::Vec3": return "Float3"
            if cpp_type == "TyeEcsEntityRefV1": return "Entity"
            if component_target(cpp_type, scripts): return "Component"
            return None
        fields = expand_fields(args.compiler, pathlib.Path(args.source_root), args.include_directory,
            str(header), state, readonly=row.get("readonly", []), transient=row.get("transient", []), adapters=adapter,
            definitions=getattr(args, "definitions", ()))
        field_ids = set()
        for field in fields:
            target = component_target(field.cpp_type, scripts)
            identity = fnv(stable + "." + field.name)
            if not identity or identity in field_ids:
                raise ValueError("Duplicate script field identity")
            field_ids.add(identity)
        # Header-name tokens retain their bytes; C++ does not decode JSON/UCN
        # escapes in #include. Reject delimiters rather than emitting another path.
        include_path = header.as_posix()
        if any(character in include_path for character in ('"', '\n', '\r', '\0')):
            raise ValueError("Script header path cannot be represented by a C++ include")
        lines.append('#include "' + include_path + '"')
        rows.append((row, fields))
    lines.append("namespace tye::ecs_script {")
    for row, fields in rows:
        schema = [(f.name, f.cpp_type if component_target(f.cpp_type, scripts) is None else
                   f.cpp_type + ";target=" + component_target(f.cpp_type, scripts)["stableName"]) for f in fields]
        # Preserve existing flat schemas. Storage policy changes are schema
        # changes; readonly alone is an editor authorization, not persistence.
        schema += [(f.name, "transient") for f in fields if f.transient]
        lines += [f"template<> struct ScriptDefinition<{row['cppType']}> {{",
                  f"    static constexpr std::uint64_t Type={fnv(row['stableName'])}ull;",
                  f"    static constexpr std::uint64_t Hash={fnv(json.dumps(schema))}ull;",
                  f"    static constexpr std::uint32_t Version={row['version']};",
                  "    static constexpr const char* Name=" + json.dumps(row['displayName'], ensure_ascii=False) + ";",
                  "    static constexpr const char* Source=" + json.dumps(row.get("sourcePrefix", "Source/") + row['header'], ensure_ascii=False) + ";",
                  f"    static constexpr std::array<TyeScriptFieldV1,{len(fields)}> Fields{{{{"]
        for field in fields:
            if len(field.name.encode()) >= 128:
                raise ValueError("Script field name exceeds contract")
            target = component_target(field.cpp_type, scripts)
            kind = KINDS[field.kind]
            target_id = fnv(target["stableName"]) if target else 0
            lines.append(f"        {{{fnv(row['stableName']+'.'+field.name)}ull,TYE_SCRIPT_{kind},{int(field.editable)},{json.dumps(field.name, ensure_ascii=False)},{target_id}ull,{int(field.transient)}}},")
        lines += ["    }};", f"    static bool Read(const {row['dataType']}& data,std::uint64_t id,TyeScriptValueV1& out) {{"]
        if not fields:
            lines.append("        (void)data; (void)id; (void)out;")
        for field in fields:
            target = component_target(field.cpp_type, scripts)
            target_arg = f",{fnv(target['stableName'])}ull" if target else ""
            lines.append(f"        if(id=={fnv(row['stableName']+'.'+field.name)}ull)return ReadScriptValue(data.{field.name},out{target_arg});")
        lines += ["        return false;", "    }", f"    static bool Write({row['dataType']}& data,std::uint64_t id,const TyeScriptValueV1& value) {{"]
        if not fields:
            lines.append("        (void)data; (void)id; (void)value;")
        for field in fields:
            target = component_target(field.cpp_type, scripts)
            target_arg = f",{fnv(target['stableName'])}ull" if target else ""
            lines.append(f"        if(id=={fnv(row['stableName']+'.'+field.name)}ull)return WriteScriptValue(data.{field.name},value{target_arg});")
        lines += ["        return false;", "    }", "};"]
    lines += ["}", "namespace tye::generated_script_data {", "inline const ecs_script::ScriptCatalogApi Catalog{",
              f"    []() noexcept->std::uint32_t{{return {len(rows)};}},",
              "    [](std::uint32_t index,TyeEcsScriptTypeV1* out) noexcept->std::uint32_t {",
              "        if(!out)return 0; switch(index){"]
    for index, (row, _) in enumerate(rows):
        lines.append(f"        case {index}:*out=ecs_script::ScriptType<{row['cppType']}>();return 1;")
    lines += ["        default:return 0;}", "    }};",
              "template<class Visitor> inline void VisitTypes(Visitor&& visitor) {"]
    if not rows:
        lines.append("    (void)visitor;")
    for row, _ in rows:
        lines.append(f"    visitor.template operator()<{row['cppType']}>();")
    lines += ["}", "}", ""]
    return "\n".join(lines)

if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--manifest")
    mode.add_argument("--discover")
    for option in ("output", "compiler", "source-root"):
        parser.add_argument("--" + option, required=True)
    parser.add_argument("--ids-output")
    parser.add_argument("--include-directory", action="append", default=[])
    args = parser.parse_args()
    try:
        text = generate(args)
        path = pathlib.Path(args.output)
        path.parent.mkdir(parents=True, exist_ok=True)
        if not path.exists() or path.read_text() != text:
            path.write_text(text)
        if args.ids_output:
            ids = generate_ids(args)
            ids_path = pathlib.Path(args.ids_output)
            ids_path.parent.mkdir(parents=True, exist_ok=True)
            if not ids_path.exists() or ids_path.read_text() != ids:
                ids_path.write_text(ids)
    except (ValueError, KeyError, OSError) as error:
        print(error, file=sys.stderr)
        sys.exit(1)
