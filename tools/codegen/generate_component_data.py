#!/usr/bin/env python3
"""Validate project component schemas against Clang AST and emit C++ glue."""

from __future__ import annotations

import argparse
import json
import pathlib
import re
import sys

from data_field_model import expand_fields


KINDS = {name: name for name in ("Unsigned32", "Unsigned64", "Float32", "Float3", "Int32", "Boolean")}
COMPONENT_KINDS = {"data": "DATA", "marker": "MARKER",
                   "tag": "TAG", "layer": "LAYER"}


def load_types(manifest: pathlib.Path, compiler: str, root: pathlib.Path,
               includes: list[str]) -> list[dict]:
    document = json.loads(manifest.read_text(encoding="utf-8"))
    rows = document.get("components")
    if document.get("format") != 1 or not isinstance(rows, list) or not rows:
        raise ValueError("component manifest requires format=1 and components")
    return load_declarations(rows, manifest.parent, compiler, root, includes)


def load_declarations(rows, owner_root, compiler, root, includes, definitions=()):
    found_names: set[str] = set()
    found_ids: set[str] = set()
    result: list[dict] = []
    for row in rows:
        header = row.get("header")
        cpp_type = row.get("cppType")
        stable_name = row.get("stableName")
        display_name = row.get("displayName")
        version = row.get("version")
        readonly = row.get("readonly", [])
        kind = row.get("kind", "data")
        if not isinstance(kind, str) or kind not in COMPONENT_KINDS:
            raise ValueError(f"invalid component kind for {cpp_type}: {kind}")
        if not all(isinstance(value, str) and value for value in
                   (header, cpp_type, stable_name, display_name)) or \
                type(version) is not int or not 1 <= version <= 0xffffffff or \
                not isinstance(readonly, list) or \
                not all(isinstance(value, str) for value in readonly) or \
                not re.fullmatch(r"[A-Za-z_]\w*(::[A-Za-z_]\w*)+", cpp_type) or \
                not re.fullmatch(r"[A-Za-z0-9_.:-]+", stable_name) or \
                '"' in display_name or "\\" in display_name:
            raise ValueError(f"invalid component declaration: {cpp_type}")
        if len(stable_name.encode("utf-8")) >= 128 or \
                len(display_name.encode("utf-8")) >= 128 or \
                any(ord(char) < 32 for char in display_name):
            raise ValueError(f"component catalog name exceeds its contract: {cpp_type}")
        legacy = row.get("legacyLayoutHash")
        if legacy is not None and (not isinstance(legacy, str) or
                not re.fullmatch(r"0x[0-9a-fA-F]+ull", legacy)):
            raise ValueError(f"invalid legacy layout hash for {cpp_type}")
        if cpp_type in found_names or stable_name in found_ids:
            raise ValueError(f"duplicate component identity: {cpp_type}")
        found_names.add(cpp_type)
        found_ids.add(stable_name)
        source_header = (owner_root / header).resolve()
        if not source_header.is_file() or owner_root not in source_header.parents:
            raise ValueError(f"component header must be inside the owner: {header}")
        fields = expand_fields(compiler, root, includes, str(source_header), cpp_type,
            readonly=readonly, transient=row.get("transient", []), limit=1024, definitions=definitions)
        if kind != "data" and fields:
            raise ValueError(f"marker component must be empty: {cpp_type}")
        if kind == "data" and not fields:
            raise ValueError(f"empty component requires marker/tag/layer kind: {cpp_type}")
        for field in fields:
            if field.kind not in KINDS or field.typed_index:
                raise ValueError(f"{cpp_type}::{field.name} has unsupported "
                                 f"field type {field.cpp_type}; POD components require scalar Data or C arrays")
        result.append({**row, "kind": kind, "fields": fields,
                       "sourceHeader": str(source_header)})
    return result


def locked_rows(rows: list[dict], existing: dict, update: bool) -> dict:
    if existing and existing.get("format") != 1:
        raise ValueError("unknown component schema lock format")
    old_by_name = {row["cppType"]: row for row in existing.get("components", [])}
    if len(old_by_name) != len(existing.get("components", [])):
        raise ValueError("duplicate component in schema lock")
    if set(old_by_name) - {row["cppType"] for row in rows}:
        raise ValueError("locked components cannot be silently removed")
    output = []
    for row in rows:
        old = old_by_name.get(row["cppType"])
        actual = [{"id": index + 1, "name": field.name,
                   "type": field.cpp_type, **({"transient": True} if field.transient else {})}
                  for index, field in enumerate(row["fields"])]
        if old:
            if old.get("stableName") != row["stableName"] or \
                    old.get("version") != row["version"] or \
                    old.get("kind", "data") != row["kind"]:
                raise ValueError(f"{row['cppType']} identity/version changed; "
                                 "a migration is required")
            if old.get("fields") != actual:
                raise ValueError(f"{row['cppType']} fields changed; "
                                 "a schema migration is required")
            output.append(old)
        elif update:
            output.append({"cppType": row["cppType"],
                           "stableName": row["stableName"],
                           "version": row["version"], "kind": row["kind"],
                           "fields": actual})
        else:
            raise ValueError(f"{row['cppType']} is not locked; run --update-lock")
    return {"format": 1, "components": output}


def emit(rows: list[dict], lock: dict) -> str:
    locked = {row["cppType"]: row for row in lock["components"]}
    includes = sorted({row["sourceHeader"] for row in rows})
    out = [
        "// Generated by tools/generate_component_data.py. Do not edit.",
        "#ifndef TYE_GENERATED_PROJECT_COMPONENTS_HPP",
        "#define TYE_GENERATED_PROJECT_COMPONENTS_HPP",
        "#include <Ecs/include/Support/tye/ecs/ComponentDataSchema.hpp>",
        "#include <Ecs/include/Interface/tye/ecs/EcsWorldApi.h>",
        "#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>",
        "#include <array>", "#include <cstddef>", "#include <cstdint>",
        "#include <span>", "#include <tuple>", "#include <vector>",
    ]
    out.extend(f'#include "{header}"' for header in includes)
    out.extend([
        "namespace tye::generated_component_data {",
        "template<class T> struct Definition;",
    ])
    for row in rows:
        cpp_type = row["cppType"]
        fields = locked[cpp_type]["fields"]
        out.extend([
            f"template<> struct Definition<{cpp_type}> {{",
            f"    using Value = {cpp_type};",
            f'    static constexpr std::uint64_t Type = MakeTypeId("{row["stableName"]}");',
            f"    static constexpr std::uint32_t Version = {row['version']};",
            f'    static constexpr const char* Name = "{row["displayName"]}";',
            f'    static constexpr const char* StableName = "{row["stableName"]}";',
            f'    static constexpr std::uint32_t Kind = TYE_ECS_COMPONENT_{COMPONENT_KINDS[row["kind"]]}_V1;',
            f'    static constexpr bool Marker = {str(row["kind"] != "data").lower()};',
            "    static constexpr bool NativeSnapshot = false;",
            "    static constexpr bool StableFieldsSnapshot = true;",
            f"    static constexpr std::array<ecs::data::Field, {len(fields)}> Fields{{{{",
        ])
        for field, leaf in zip(fields, row["fields"]):
            kind = KINDS[leaf.kind]
            editable = str(leaf.editable).lower()
            out.append(
                f'        {{"{field["name"]}", ecs::data::FieldKind::{kind}, '
                f'offsetof(Value, {field["name"]}), {field["id"]}, {editable}, {str(leaf.transient).lower()}}},')
        out.extend([
            "    }};",
            "    static_assert(std::is_standard_layout_v<Value> &&",
            "                  std::is_trivially_copyable_v<Value>);",
        ])
        if row["kind"] != "data":
            out.append("    static_assert(std::is_empty_v<Value>, \"Markers have no payload.\");")
        if "legacyLayoutHash" in row:
            out.append(f"    static constexpr std::uint64_t Layout = {row['legacyLayoutHash']};")
        else:
            out.append("    static constexpr std::uint64_t Layout = "
                       "ecs::data::LayoutHash<Value>(Fields);")
        out.extend([
            "    static bool Encode(const Value& value, std::vector<std::uint8_t>& bytes) noexcept {",
            "        return ecs::data::Encode(value, Type, Version, Fields, bytes);",
            "    }",
            "    static bool Decode(std::span<const std::uint8_t> bytes, Value& value) noexcept {",
            "        return ecs::data::Decode(bytes, Type, Version, Fields, value);",
            "    }",
            "    static bool EditText(const Value& value, std::uint32_t fieldId,",
            "                         std::string_view text, Value& edited) noexcept {",
            "        return ecs::data::EditText(value, Fields, fieldId, text, edited);",
            "    }",
            "};",
        ])
    out.append("using Types = std::tuple<" +
               ", ".join(row["cppType"] for row in rows) + ">;")
    out.extend(["}  // namespace tye::generated_component_data", "#endif", ""])
    return "\n".join(out)


def emit_traits(rows: list[dict]) -> str:
    out = [
        "// Generated by tools/generate_component_data.py. Do not edit.",
        "#ifndef TYE_GENERATED_PROJECT_COMPONENT_TRAITS_HPP",
        "#define TYE_GENERATED_PROJECT_COMPONENT_TRAITS_HPP",
        "#include <Ecs/include/Support/tye/ecs/EcsJob.hpp>",
        "#include <ProjectComponents.generated.hpp>",
        "namespace tye::ecs {",
    ]
    for row in rows:
        cpp_type = row["cppType"]
        out.extend([
            f"template<> struct EcsComponentTraits<{cpp_type}> {{",
            f"    using Definition = generated_component_data::Definition<{cpp_type}>;",
            "    static constexpr TypeId Type = Definition::Type;",
            "    static constexpr std::uint64_t LayoutHash = Definition::Layout;",
            "    static constexpr std::uint32_t Version = Definition::Version;",
            "};",
        ])
    out.extend(["}  // namespace tye::ecs", "#endif", ""])
    return "\n".join(out)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--manifest", required=True)
    parser.add_argument("--lock", required=True)
    parser.add_argument("--output", required=True)
    parser.add_argument("--traits-output")
    parser.add_argument("--compiler", required=True)
    parser.add_argument("--source-root", required=True)
    parser.add_argument("--include-directory", action="append", default=[])
    parser.add_argument("--update-lock", action="store_true")
    args = parser.parse_args()
    manifest = pathlib.Path(args.manifest).resolve()
    lock_path = pathlib.Path(args.lock).resolve()
    root = pathlib.Path(args.source_root).resolve()
    includes = [str(root), str(root / "engine/source"), str(manifest.parent)]
    includes.extend(args.include_directory)
    try:
        rows = load_types(manifest, args.compiler, root, includes)
        old = json.loads(lock_path.read_text(encoding="utf-8")) \
            if lock_path.exists() else {}
        lock = locked_rows(rows, old, args.update_lock)
        if args.update_lock:
            lock_path.write_text(json.dumps(lock, indent=2) + "\n", encoding="utf-8")
        output = pathlib.Path(args.output)
        output.parent.mkdir(parents=True, exist_ok=True)
        output.write_text(emit(rows, lock), encoding="utf-8")
        if args.traits_output:
            traits = pathlib.Path(args.traits_output)
            traits.parent.mkdir(parents=True, exist_ok=True)
            traits.write_text(emit_traits(rows), encoding="utf-8")
    except (OSError, ValueError, json.JSONDecodeError) as error:
        print(f"component data generation failed: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
