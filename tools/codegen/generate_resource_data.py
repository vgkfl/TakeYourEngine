#!/usr/bin/env python3
"""Generate a Resource Data Catalog from JSON manifests and Clang JSON AST."""

from __future__ import annotations

import argparse
import json
import pathlib
import re
import subprocess
import sys
from dataclasses import dataclass


SCALARS = {
    "bool", "char", "signed char", "unsigned char", "short",
    "unsigned short", "int", "unsigned int", "long", "unsigned long",
    "long long", "unsigned long long", "float", "double",
    "std::int8_t", "std::uint8_t", "std::int16_t", "std::uint16_t",
    "std::int32_t", "std::uint32_t", "std::int64_t", "std::uint64_t",
    "std::size_t", "std::string",
}
CONTAINERS = ("std::vector<", "std::array<", "std::optional<")


@dataclass
class Field:
    name: str
    cpp_type: str


@dataclass
class TypeSpec:
    header: str
    cpp_type: str
    stable_name: str
    schema_version: int
    transient: set[str]
    adapter_header: str | None
    adapter_type: str | None
    fields: list[Field]

    @property
    def generated(self) -> bool:
        return self.adapter_type is None


def quote(value: str) -> str:
    return value.replace("\\", "\\\\").replace('"', '\\"')


def identifier(value: str) -> str:
    return re.sub(r"[^A-Za-z0-9_]", "_", value)


def normalize_type(value: str) -> str:
    return " ".join(value.replace("class ", "").replace("struct ", "").split())


def split_template_arguments(value: str) -> tuple[str, list[str]] | None:
    opening = value.find("<")
    if opening < 0 or not value.endswith(">"):
        return None
    outer = value[:opening]
    body = value[opening + 1:-1]
    arguments: list[str] = []
    depth = 0
    start = 0
    for index, character in enumerate(body):
        if character == "<":
            depth += 1
        elif character == ">":
            depth -= 1
        elif character == "," and depth == 0:
            arguments.append(normalize_type(body[start:index]))
            start = index + 1
    arguments.append(normalize_type(body[start:]))
    return outer, arguments


def validate_field_type(value: str, generated_types: set[str]) -> None:
    if "*" in value or "&" in value:
        raise ValueError(f"raw pointers and references are unsupported: {value}")
    if value in SCALARS or value in generated_types:
        return
    parsed = split_template_arguments(value)
    if parsed is not None:
        outer, arguments = parsed
        if outer + "<" not in CONTAINERS:
            raise ValueError(f"unsupported container field type: {value}")
        element_arguments = arguments[:1]
        for argument in element_arguments:
            validate_field_type(argument, generated_types)
        return
    if value.startswith("std::"):
        raise ValueError(f"unsupported standard-library field type: {value}")
    raise ValueError(
        f"nested type {value} must be generated in the same Catalog or use a handwritten parent adapter")


def clang_ast(
    compiler: str,
    source_root: pathlib.Path,
    includes: list[str],
    header: str,
    cpp_type: str,
    definitions=(),
) -> dict:
    command = [
        compiler,
        "-std=c++20",
        "-x", "c++-header",
        "-Xclang", "-ast-dump=json",
        "-Xclang", f"-ast-dump-filter={cpp_type}",
        "-fsyntax-only",
    ]
    command.extend("-D" + value for value in definitions)
    if sys.platform == "darwin":
        sdk = subprocess.run(
            ["/usr/bin/xcrun", "--sdk", "macosx", "--show-sdk-path"],
            text=True,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            check=False,
        )
        if sdk.returncode != 0 or not sdk.stdout.strip():
            raise ValueError(
                f"xcrun could not locate the macOS SDK: {sdk.stderr.strip()}")
        command.extend(["-isysroot", sdk.stdout.strip()])
    for include in includes:
        command.extend(["-I", include])
    command.append(str(source_root / header))
    completed = subprocess.run(
        command,
        cwd=source_root,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        check=False,
    )
    if completed.returncode != 0:
        raise ValueError(
            f"Clang could not inspect {cpp_type}: {completed.stderr.strip()}")
    decoder = json.JSONDecoder()
    offset = 0
    matches = []
    while offset < len(completed.stdout):
        while offset < len(completed.stdout) and completed.stdout[offset].isspace():
            offset += 1
        if offset == len(completed.stdout):
            break
        try:
            node, offset = decoder.raw_decode(completed.stdout, offset)
        except json.JSONDecodeError as error:
            raise ValueError(
                f"Clang returned invalid JSON for {cpp_type}: {error}") from error
        if (node.get("kind") == "CXXRecordDecl" and
                node.get("completeDefinition") and
                node.get("name") == cpp_type.rsplit("::", 1)[-1]):
            matches.append(node)
    if len(matches) != 1:
        raise ValueError(f"{cpp_type} must resolve to one complete C++ record")
    return matches[0]


def parse_fields(node: dict, spec: TypeSpec) -> list[Field]:
    if node.get("tagUsed") == "union":
        raise ValueError(f"unions are unsupported: {spec.cpp_type}")
    if node.get("bases"):
        raise ValueError(f"base classes are unsupported: {spec.cpp_type}")
    access = "public" if node.get("tagUsed") == "struct" else "private"
    fields: list[Field] = []
    all_names: set[str] = set()
    for child in node.get("inner", []):
        if child.get("kind") == "AccessSpecDecl":
            access = child.get("access", access)
            continue
        if child.get("kind") != "FieldDecl":
            continue
        name = child.get("name", "")
        if not name:
            raise ValueError(f"an unnamed field is unsupported: {spec.cpp_type}")
        all_names.add(name)
        if child.get("isBitfield"):
            raise ValueError(f"bit-field {spec.cpp_type}::{name} is unsupported")
        if access != "public":
            raise ValueError(f"non-public field {spec.cpp_type}::{name} is unsupported")
        if name in spec.transient:
            continue
        type_node = child.get("type", {})
        cpp_type = normalize_type(
            type_node.get("desugaredQualType") or type_node.get("qualType", ""))
        if not cpp_type:
            raise ValueError(f"field type is unavailable for {spec.cpp_type}::{name}")
        fields.append(Field(name, cpp_type))
    unknown = spec.transient - all_names
    if unknown:
        raise ValueError(
            f"unknown transient fields in {spec.cpp_type}: {', '.join(sorted(unknown))}")
    return fields


def load_manifest(
    path: pathlib.Path,
    compiler: str,
    source_root: pathlib.Path,
    includes: list[str],
) -> tuple[str, str, list[TypeSpec]]:
    document = json.loads(path.read_text(encoding="utf-8"))
    catalog_id = document.get("catalogId", "")
    build_id = document.get("buildId", "")
    raw_types = document.get("types")
    if not catalog_id or not build_id or not isinstance(raw_types, list) or not raw_types:
        raise ValueError("a Catalog manifest requires catalogId, buildId and a non-empty types array")
    specs: list[TypeSpec] = []
    stable_names: set[str] = set()
    cpp_types: set[str] = set()
    for raw in raw_types:
        adapter = raw.get("adapter")
        spec = TypeSpec(
            header=raw.get("header", ""),
            cpp_type=raw.get("cppType", ""),
            stable_name=raw.get("typeId", ""),
            schema_version=raw.get("schemaVersion", 0),
            transient=set(raw.get("transient", [])),
            adapter_header=None if adapter is None else adapter.get("header", ""),
            adapter_type=None if adapter is None else adapter.get("cppType", ""),
            fields=[],
        )
        if not spec.header or not spec.cpp_type or not spec.stable_name or spec.schema_version <= 0:
            raise ValueError("every Data entry requires header, cppType, typeId and a positive schemaVersion")
        if adapter is not None and (not spec.adapter_header or not spec.adapter_type):
            raise ValueError(f"handwritten adapter for {spec.cpp_type} requires header and cppType")
        if spec.cpp_type in cpp_types or spec.stable_name in stable_names:
            raise ValueError(f"duplicate Data type in Catalog: {spec.cpp_type}")
        cpp_types.add(spec.cpp_type)
        stable_names.add(spec.stable_name)
        specs.append(spec)
    generated_types = {spec.cpp_type for spec in specs if spec.generated}
    for spec in specs:
        node = clang_ast(
            compiler, source_root, includes, spec.header, spec.cpp_type)
        spec.fields = parse_fields(node, spec)
        if spec.generated:
            for field in spec.fields:
                validate_field_type(field.cpp_type, generated_types)
    return catalog_id, build_id, specs


def emit_serialization_declaration(spec: TypeSpec) -> str:
    return f"""template <> bool Write<{spec.cpp_type}>(
    ResourceWriter&, const {spec.cpp_type}&, ResourceModuleError*) noexcept;
template <> bool Read<{spec.cpp_type}>(
    ResourceReader&, {spec.cpp_type}&, ResourceModuleError*) noexcept;"""


def emit_serialization_definition(spec: TypeSpec) -> str:
    writes = "\n".join(
        f"    if (!Write(writer, value.{field.name}, error)) return false;"
        for field in spec.fields
    )
    reads = "\n".join(
        f"    if (!Read(reader, value.{field.name}, error)) return false;"
        for field in spec.fields
    )
    return f"""template <> bool Write<{spec.cpp_type}>(
    ResourceWriter& writer,
    const {spec.cpp_type}& value,
    ResourceModuleError* error) noexcept {{
{writes}
    return true;
}}

template <> bool Read<{spec.cpp_type}>(
    ResourceReader& reader,
    {spec.cpp_type}& value,
    ResourceModuleError* error) noexcept {{
{reads}
    return true;
}}"""


def emit_adapter(spec: TypeSpec) -> tuple[str, str]:
    adapter = identifier(spec.cpp_type) + "_ResourceData"
    schema_fields = ",\n".join(
        "            ResourceFieldSchema{"
        f'ResourceStringView{{"{quote(field.name)}", {len(field.name)}}}, '
        f"resource_serialization::FieldTypeId<{field.cpp_type}>()}}"
        for field in spec.fields
    )
    layout_material = spec.stable_name + "@" + str(spec.schema_version) + "|" + "|".join(
        field.name + ":" + field.cpp_type for field in spec.fields)
    serialization_material = "tye.serialization.v1|" + layout_material
    layout_fields = ",\n".join(
        "            ResourceLayoutField{"
        f'MakeTypeId("{quote(field.name)}"), '
        f"resource_serialization::FieldTypeId<decltype({spec.cpp_type}::{field.name})>(), "
        f"offsetof({spec.cpp_type}, {field.name}), "
        f"sizeof(decltype({spec.cpp_type}::{field.name})), "
        f"alignof(decltype({spec.cpp_type}::{field.name}))}}"
        for field in spec.fields
    )
    code = f"""class {adapter} final : public IResourceData {{
public:
    [[nodiscard]] TypeId Type() const noexcept override {{
        return MakeTypeId("{quote(spec.stable_name)}");
    }}
    [[nodiscard]] ResourceSchemaView Schema() const noexcept override {{
        static const std::array<ResourceFieldSchema, {len(spec.fields)}> fields{{{{
{schema_fields}
        }}}};
        static const std::array<ResourceLayoutField, {len(spec.fields)}> layout{{{{
{layout_fields}
        }}}};
        return ResourceSchemaView{{
            ResourceStringView{{"{quote(spec.stable_name)}", {len(spec.stable_name)}}},
            {spec.schema_version},
            MakeTypeId("{quote(layout_material)}"),
            fields.data(),
            static_cast<std::uint32_t>(fields.size()),
            ResourceSerializationContract{{
                1,
                MakeTypeId("{quote(serialization_material)}"),
                MakeResourceRuntimeLayoutHash(
                    MakeTypeId("{quote(spec.stable_name)}"),
                    1,
                    sizeof({spec.cpp_type}),
                    alignof({spec.cpp_type}),
                    layout),
                ResourceSerializationPortability::TargetAbiBound,
            }},
        }};
    }}
    [[nodiscard]] std::size_t Size() const noexcept override {{ return sizeof({spec.cpp_type}); }}
    [[nodiscard]] std::size_t Alignment() const noexcept override {{ return alignof({spec.cpp_type}); }}
    std::uint32_t Serialize(
        const void* object, ResourceWriter& writer,
        ResourceModuleError* error) const noexcept override {{
        if (object == nullptr) {{
            SetResourceModuleError(error, "resource.serialize_null", "Cannot serialize a null Data object.");
            return 0;
        }}
        return resource_serialization::Write(
            writer, *static_cast<const {spec.cpp_type}*>(object), error) ? 1u : 0u;
    }}
    std::uint32_t Deserialize(
        ResourceReader& reader, ResourceObjectStorage storage,
        ResourceModuleError* error) const noexcept override {{
        if (storage.Data == nullptr || storage.Size < sizeof({spec.cpp_type}) ||
            storage.Alignment < alignof({spec.cpp_type}) ||
            reinterpret_cast<std::uintptr_t>(storage.Data) % alignof({spec.cpp_type}) != 0 ||
            reader.SourceSchemaVersion() > {spec.schema_version}) {{
            SetResourceModuleError(error, "resource.deserialize_schema_unsupported", "Data storage or source schema is incompatible.");
            return 0;
        }}
        {spec.cpp_type}* value = nullptr;
        try {{
            value = std::construct_at(static_cast<{spec.cpp_type}*>(storage.Data));
            if (!resource_serialization::Read(reader, *value, error)) {{
                std::destroy_at(value);
                return 0;
            }}
            return 1;
        }} catch (...) {{
            if (value != nullptr) std::destroy_at(value);
            SetResourceModuleError(error, "resource.deserialize_exception", "Data construction threw inside its Catalog.");
            return 0;
        }}
    }}
    std::uint32_t CopyConstruct(
        const void* object, ResourceObjectStorage storage,
        ResourceModuleError* error) const noexcept override {{
        if (object == nullptr || storage.Data == nullptr || storage.Size < sizeof({spec.cpp_type}) ||
            storage.Alignment < alignof({spec.cpp_type})) {{
            SetResourceModuleError(error, "resource.copy_storage_invalid", "Data copy storage is invalid.");
            return 0;
        }}
        try {{
            std::construct_at(static_cast<{spec.cpp_type}*>(storage.Data), *static_cast<const {spec.cpp_type}*>(object));
            return 1;
        }} catch (...) {{
            SetResourceModuleError(error, "resource.copy_exception", "Data copy construction threw inside its Catalog.");
            return 0;
        }}
    }}
    std::uint32_t MoveConstruct(
        void* object, ResourceObjectStorage storage,
        ResourceModuleError* error) const noexcept override {{
        if (object == nullptr || storage.Data == nullptr || storage.Size < sizeof({spec.cpp_type}) ||
            storage.Alignment < alignof({spec.cpp_type})) {{
            SetResourceModuleError(error, "resource.move_storage_invalid", "Data move storage is invalid.");
            return 0;
        }}
        try {{
            std::construct_at(static_cast<{spec.cpp_type}*>(storage.Data), std::move(*static_cast<{spec.cpp_type}*>(object)));
            return 1;
        }} catch (...) {{
            SetResourceModuleError(error, "resource.move_exception", "Data move construction threw inside its Catalog.");
            return 0;
        }}
    }}
    void Destroy(void* object) const noexcept override {{
        if (object != nullptr) std::destroy_at(static_cast<{spec.cpp_type}*>(object));
    }}
}};"""
    return code, adapter


def generate(catalog_id: str, build_id: str, specs: list[TypeSpec], author_only: bool = False) -> str:
    catalog_namespace = identifier(catalog_id)
    includes = sorted({spec.header for spec in specs} | {
        spec.adapter_header for spec in specs if spec.adapter_header
    })
    generated = [spec for spec in specs if spec.generated]
    declarations = "\n".join(emit_serialization_declaration(spec) for spec in generated)
    definitions = "\n\n".join(emit_serialization_definition(spec) for spec in generated)
    adapter_blocks: list[str] = []
    adapter_names: dict[str, str] = {}
    for spec in specs:
        if spec.generated:
            block, name = emit_adapter(spec)
            adapter_blocks.append(block)
            adapter_names[spec.cpp_type] = name
        else:
            adapter_names[spec.cpp_type] = spec.adapter_type or ""
    instances = "\n".join(
        f"const {adapter_names[spec.cpp_type]} {identifier(spec.cpp_type)}Adapter{{}};"
        for spec in specs
    )
    entries = ",\n".join(
        "        resource_author::LocalCatalogEntry{"
        f"&{identifier(spec.cpp_type)}Adapter, RuntimeTypeRequestOf<{spec.cpp_type}>(), "
        f'ResourceStringView{{"{quote(spec.stable_name)}", {len(spec.stable_name)}}}}}'
        for spec in specs
    )
    # Manifest inputs name canonical files for AST extraction; generated
    # cross-owner public includes use the same spelling as installed clients.
    mapping_path = pathlib.Path(__file__).resolve().parents[2] / "cmake/modules/OwnedHeaderMap.json"
    header_names = {row["canonical"]: row["include"] for row in json.loads(mapping_path.read_text())}
    include_lines = "\n".join(
        f'#include <{header_names[value]}>' if value in header_names else f'#include "{value}"'
        for value in includes)
    adapter_code = "\n\n".join(adapter_blocks)
    output = f"""// Generated by tools/generate_resource_data.py. Do not edit.
#include <array>
#include <cstdint>
#include <memory>
#include <new>
#include <utility>

{include_lines}
#include <ResourceManager/include/Support/tye/resource/ResourceSerialization.hpp>
#include <ResourceManager/include/Support/tye/resource/ResourceCatalogAuthor.hpp>

namespace tye::resource_serialization {{
{declarations}

{definitions}
}}  // namespace tye::resource_serialization

namespace tye::generated_resource_data::{catalog_namespace} {{
{adapter_code}

{instances}

const std::array<resource_author::LocalCatalogEntry, {len(specs)}> CatalogEntries{{{{
{entries}
}}}};
}}  // namespace tye::generated_resource_data::{catalog_namespace}

TYE_RESOURCE_EXPORT std::uint32_t TYE_GetResourceCatalogV1(
    TyeResourceCatalogV1* output, TyeResourceError* error) noexcept {{
    return tye::resource_author::Catalog<{len(specs)}>::Publish(output, error,
        {{"{quote(catalog_id)}", {len(catalog_id)}}}, {{"{quote(build_id)}", {len(build_id)}}},
        tye::generated_resource_data::{catalog_namespace}::CatalogEntries);
}}
"""

    if author_only:
        return output.split("const std::array<resource_author::LocalCatalogEntry", 1)[0] + (
            "}  // namespace tye::generated_resource_data::" + catalog_namespace + "\n")
    return output


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--author-only", action="store_true")
    parser.add_argument("--manifest", required=True)
    parser.add_argument("--output", required=True)
    parser.add_argument("--compiler", required=True)
    parser.add_argument("--source-root", required=True)
    parser.add_argument("--include-directory", action="append", default=[])
    arguments = parser.parse_args()
    manifest = pathlib.Path(arguments.manifest).resolve()
    output = pathlib.Path(arguments.output)
    source_root = pathlib.Path(arguments.source_root).resolve()
    includes = [str(source_root), str(source_root / "engine/source")]
    includes.extend(arguments.include_directory)
    try:
        catalog_id, build_id, specs = load_manifest(
            manifest, arguments.compiler, source_root, includes)
        generated = generate(catalog_id, build_id, specs, arguments.author_only)
        output.parent.mkdir(parents=True, exist_ok=True)
        output.write_text(generated, encoding="utf-8")
    except (OSError, ValueError, json.JSONDecodeError) as error:
        print(f"resource data generation failed: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
