#pragma once

#include <SceneDocument/include/Support/tye/scene_document/ContentDocument.hpp>
#include <ModuleSdk/include/Support/tye/common/JsonValue.hpp>
#include <ProjectManager/include/Support/tye/project/AssetMetadata.hpp>
#include <charconv>
#include <limits>
#include <stdexcept>
#include <type_traits>

namespace tye::scene_document {
namespace content_json {
using Json = tye::json::Json;
inline constexpr std::array<std::string_view, 10> ValueNames{
    "bool", "int32", "uint32", "uint64", "float32", "float3", "text", "entity", "component", "asset"};
inline constexpr std::array<std::string_view, 5> RecordNames{"component", "script", "marker", "tag", "layer"};
inline std::string Hex64(std::uint64_t value) {
    std::string text(16, '0');
    constexpr char hex[] = "0123456789abcdef";
    for (unsigned i = 0; i < 16; ++i) { text[15 - i] = hex[value & 15]; value >>= 4; }
    return text;
}
inline std::string IdText(AuthoredId id) { return Hex64(id.High) + Hex64(id.Low); }
inline bool ReadHex(std::string_view text, std::uint64_t& value) noexcept {
    if (text.size() != 16) return false;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value, 16);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size();
}
inline bool ReadId(const Json* input, AuthoredId& id) noexcept {
    const auto* text = input ? input->AsString() : nullptr;
    return text && text->size() == 32 && ReadHex(std::string_view(*text).substr(0, 16), id.High) &&
        ReadHex(std::string_view(*text).substr(16), id.Low);
}
inline bool ReadType(const Json* input, std::uint64_t& id) noexcept {
    const auto* text = input ? input->AsString() : nullptr;
    return text && ReadHex(*text, id);
}
template<class T> inline bool Integer(std::string_view text, T& output) noexcept {
    const auto result = std::from_chars(text.data(), text.data() + text.size(), output);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size();
}
template<class T> inline bool ReadInteger(const Json* input, T& output) noexcept {
    const auto* number = input ? input->AsJsonNumber() : nullptr;
    return number && Integer(number->Text, output);
}
inline bool ReadFloat(const Json* input, float& output) noexcept {
    const auto* number = input ? input->AsJsonNumber() : nullptr;
    if (!number) return false;
    const auto result = std::from_chars(number->Text.data(), number->Text.data() + number->Text.size(), output);
    return result.ec == std::errc{} && result.ptr == number->Text.data() + number->Text.size() && std::isfinite(output);
}
inline Json Number(std::uint32_t value) { return Json(Json::Number{static_cast<double>(value), std::to_string(value)}); }
inline Json Real(float value) {
    char text[64];
    const auto result = std::to_chars(text, text + sizeof(text), value, std::chars_format::general,
        std::numeric_limits<float>::max_digits10);
    if (result.ec != std::errc{}) throw std::runtime_error("Cannot encode a finite float.");
    return Json(Json::Number{value, std::string(text, result.ptr)});
}
inline const Json* Get(const Json::Object& object, std::string_view key) { return tye::json::Find(object, key); }
inline const Json::Array* Array(const Json::Object& object, std::string_view key) {
    const auto* input = Get(object, key); return input ? input->AsArray() : nullptr;
}
inline bool Name(const Json::Object& object, std::string_view key, std::string& output) {
    const auto* input = Get(object, key);
    const auto* text = input ? input->AsString() : nullptr;
    if (!text) return false;
    output = *text; return true;
}
inline bool ReadValue(std::string_view kind, const Json& input, FieldValue& output) {
    if (kind == "bool") { const auto* value = input.AsBool(); if (!value) return false; output = *value; }
    else if (kind == "int32") { std::int32_t value{}; if (!ReadInteger(&input, value)) return false; output = value; }
    else if (kind == "uint32") { std::uint32_t value{}; if (!ReadInteger(&input, value)) return false; output = value; }
    else if (kind == "uint64") {
        const auto* text = input.AsString(); std::uint64_t value{};
        if (!text || !Integer(*text, value)) return false;
        output = value;
    } else if (kind == "float32") { float value{}; if (!ReadFloat(&input, value)) return false; output = value; }
    else if (kind == "float3") {
        const auto* array = input.AsArray(); std::array<float, 3> value{};
        if (!array || array->size() != 3) return false;
        for (unsigned i = 0; i < 3; ++i) if (!ReadFloat(&(*array)[i], value[i])) return false;
        output = value;
    } else if (kind == "text") {
        const auto* text = input.AsString(); if (!text) return false; output = *text;
    } else if (kind == "entity") {
        EntityReference ref; if (!ReadId(&input, ref.Entity)) return false; output = ref;
    } else if (kind == "component") {
        const auto* object = input.AsObject(); ComponentReference ref;
        if (!object || !tye::json::Only(*object, {"entity", "type"}) ||
            !ReadId(Get(*object, "entity"), ref.Entity) || !ReadType(Get(*object, "type"), ref.Type)) return false;
        output = ref;
    } else if (kind == "asset") {
        const auto* object = input.AsObject(); AssetReference ref;
        if (!object || !tye::json::Only(*object, {"asset", "subresource"}) ||
            !ReadId(Get(*object, "asset"), ref.Asset) || !Name(*object, "subresource", ref.Subresource)) return false;
        output = std::move(ref);
    } else return false;
    return true;
}
inline Json WriteValue(const FieldValue& value) {
    return std::visit([]<class T>(const T& input) -> Json {
        if constexpr (std::is_same_v<T, bool> || std::is_same_v<T, std::string>) return Json(input);
        else if constexpr (std::is_same_v<T, std::int32_t>) return Json(Json::Number{static_cast<double>(input), std::to_string(input)});
        else if constexpr (std::is_same_v<T, std::uint32_t>) return Number(input);
        else if constexpr (std::is_same_v<T, std::uint64_t>) return Json(std::to_string(input));
        else if constexpr (std::is_same_v<T, float>) return Real(input);
        else if constexpr (std::is_same_v<T, std::array<float, 3>>) return Json(Json::Array{Real(input[0]), Real(input[1]), Real(input[2])});
        else if constexpr (std::is_same_v<T, EntityReference>) return Json(IdText(input.Entity));
        else if constexpr (std::is_same_v<T, ComponentReference>) return Json(Json::Object{{"entity", Json(IdText(input.Entity))}, {"type", Json(Hex64(input.Type))}});
        else return Json(Json::Object{{"asset", Json(IdText(input.Asset))}, {"subresource", Json(input.Subresource)}});
    }, value);
}
inline Json WriteRecord(const ContentRecord& record) {
    Json::Array fields;
    for (const auto& field : record.Fields) fields.emplace_back(Json::Object{
        {"id", Json(Hex64(field.Id))}, {"kind", Json(std::string(ValueNames[field.Value.index()]))}, {"value", WriteValue(field.Value)}});
    return Json(Json::Object{{"type", Json(Hex64(record.Type))}, {"version", Number(record.Version)},
        {"schema", Json(Hex64(record.Schema))}, {"kind", Json(std::string(RecordNames[static_cast<unsigned>(record.Kind)]))},
        {"enabled", Json(record.Enabled)}, {"fields", Json(std::move(fields))}});
}
inline bool ReadRecord(const Json& input, ContentRecord& record) {
    const auto* object = input.AsObject();
    if (!object || !tye::json::Only(*object, {"type", "version", "schema", "kind", "enabled", "fields"}) ||
        !ReadType(Get(*object, "type"), record.Type) || !ReadType(Get(*object, "schema"), record.Schema) ||
        !ReadInteger(Get(*object, "version"), record.Version)) return false;
    std::string kind;
    if (!Name(*object, "kind", kind)) return false;
    const auto found = std::find(RecordNames.begin(), RecordNames.end(), kind);
    if (found == RecordNames.end()) return false;
    record.Kind = static_cast<RecordKind>(found - RecordNames.begin());
    const auto* enabled = Get(*object, "enabled");
    if (!enabled || !enabled->AsBool()) return false;
    record.Enabled = *enabled->AsBool();
    const auto* fields = Array(*object, "fields");
    if (!fields || fields->size() > (record.Kind == RecordKind::Script ? 64u : 1024u)) return false;
    for (const auto& value : *fields) {
        const auto* row = value.AsObject(); ContentField field;
        if (!row || !tye::json::Only(*row, {"id", "kind", "value"}) ||
            !ReadType(Get(*row, "id"), field.Id) || !Name(*row, "kind", kind)) return false;
        const auto* payload = Get(*row, "value");
        if (!payload || !ReadValue(kind, *payload, field.Value)) return false;
        record.Fields.push_back(std::move(field));
    }
    return true;
}
inline void Pretty(std::string& output, const Json& value, unsigned depth = 0) {
    const auto indent = [&](unsigned n) { output.append(n * 2, ' '); };
    if (const auto* object = value.AsObject()) {
        output += "{"; bool first = true;
        for (const auto& [key, child] : *object) {
            if (!first) output += ",";
            output += "\n"; indent(depth + 1); tye::json::AppendJsonString(output, key); output += ": ";
            Pretty(output, child, depth + 1); first = false;
        }
        if (!first) { output += "\n"; indent(depth); }
        output += "}";
    } else if (const auto* array = value.AsArray()) {
        output += "[";
        for (std::size_t i = 0; i < array->size(); ++i) {
            if (i) output += ",";
            output += "\n"; indent(depth + 1); Pretty(output, (*array)[i], depth + 1);
        }
        if (!array->empty()) { output += "\n"; indent(depth); }
        output += "]";
    } else tye::json::AppendJson(output, value);
}
} // namespace content_json

inline Result<std::string> EncodeContentText(ContentDocument document) {
    using namespace content_json;
    auto valid = ValidateContent(document);
    if (!valid) return Result<std::string>::Failure(valid.GetError());
    CanonicalizeContent(document);
    Json::Array entities, exemptions;
    for (const auto& entity : document.Entities) {
        Json::Array records;
        for (const auto& record : entity.Records) records.push_back(WriteRecord(record));
        entities.emplace_back(Json::Object{{"id", Json(IdText(entity.Id))}, {"parent", Json(IdText(entity.Parent))},
            {"name", Json(entity.Name)}, {"records", Json(std::move(records))}});
    }
    for (const auto& exemption : document.Exemptions) exemptions.emplace_back(Json::Object{
        {"entity", Json(IdText(exemption.Entity))}, {"component", Json(Hex64(exemption.Type))}});
    Json::Array prefabs, scenes;
    for (const auto& instance : document.References) {
        Json::Array overrides;
        for (const auto& local : instance.Overrides)
            overrides.emplace_back(Json::Object{{"entity", Json(IdText(local.Entity))}, {"record", WriteRecord(local.Record)}});
        auto& references = instance.Kind == Scene ? scenes : prefabs;
        references.emplace_back(Json::Object{{"id", Json(IdText(instance.Id))},
            {"asset", WriteValue(FieldValue(instance.Asset))}, {"overrides", Json(std::move(overrides))}});
    }
    Json::Object object{{"schemaVersion", Number(scenes.empty() ? 1 : 2)}, {"kind", Json(std::string(document.Kind == Scene ? "scene" : "prefab"))},
        {"entities", Json(std::move(entities))}, {"exemptions", Json(std::move(exemptions))}};
    if (document.Kind == Prefab) object.emplace("primary", Json(IdText(document.Primary)));
    if (!prefabs.empty()) object.emplace("prefabs", Json(std::move(prefabs)));
    if (!scenes.empty()) object.emplace("scenes", Json(std::move(scenes)));
    std::string output; Pretty(output, Json(std::move(object))); output += "\n";
    if (output.size() > MaxEncodedBytes) return Result<std::string>::Failure("content.text_full", "Encoded content exceeds the document limit.");
    return Result<std::string>::Success(std::move(output));
}
inline Result<ContentDocument> DecodeContentText(std::string_view text) {
    using namespace content_json;
    const auto fail = [](std::string_view message) { return Result<ContentDocument>::Failure("content.text_invalid", message); };
    auto bounded = CheckJsonInputLimits(text, "content", {.Bytes = MaxEncodedBytes});
    if (!bounded) return Result<ContentDocument>::Failure(bounded.GetError());
    Json root(nullptr); std::string error;
    if (!tye::json::Parser(text).Parse(root, error)) return fail(error);
    const auto* object = root.AsObject(); std::string kind;
    const bool sceneReferences = object && tye::json::Schema(*object, 2);
    if (!object || (!sceneReferences && !tye::json::Schema(*object, 1)) ||
        !tye::json::Only(*object, {"schemaVersion", "kind", "primary", "entities", "exemptions", "prefabs", "scenes"}) ||
        !Name(*object, "kind", kind) || (kind != "scene" && kind != "prefab")) return fail("Unknown content format or root field.");
    if (sceneReferences ? (kind != "scene" || !Get(*object, "scenes")) : bool(Get(*object, "scenes")))
        return fail("Scene references require a schema 2 Scene.");
    ContentDocument document;
    document.Kind = kind == "scene" ? Scene : Prefab;
    if (document.Kind == Prefab) {
        if (!ReadId(Get(*object, "primary"), document.Primary)) return fail("A Prefab requires a primary entity.");
    } else if (Get(*object, "primary")) return fail("A Scene cannot declare a primary entity.");
    const auto* entities = Array(*object, "entities");
    const auto* exemptions = Array(*object, "exemptions");
    if (!entities || entities->size() > MaxNodes || !exemptions || exemptions->size() > MaxRecords)
        return fail("Invalid entity or exemption extent.");
    std::size_t count = 0;
    for (const auto& value : *entities) {
        const auto* row = value.AsObject(); ContentEntity entity;
        if (!row || !tye::json::Only(*row, {"id", "parent", "name", "records"}) ||
            !ReadId(Get(*row, "id"), entity.Id) || !ReadId(Get(*row, "parent"), entity.Parent) ||
            !Name(*row, "name", entity.Name)) return fail("Invalid content entity.");
        const auto* records = Array(*row, "records");
        if (!records || records->size() > MaxRecords - count) return fail("Invalid record extent.");
        count += records->size();
        for (const auto& input : *records) {
            ContentRecord record;
            if (!ReadRecord(input, record)) return fail("Invalid component record or field value.");
            entity.Records.push_back(std::move(record));
        }
        document.Entities.push_back(std::move(entity));
    }
    for (const auto& value : *exemptions) {
        const auto* row = value.AsObject(); ComponentExemption exemption;
        if (!row || !tye::json::Only(*row, {"entity", "component"}) ||
            !ReadId(Get(*row, "entity"), exemption.Entity) || !ReadType(Get(*row, "component"), exemption.Type))
            return fail("Invalid component exemption.");
        document.Exemptions.push_back(exemption);
    }
    for (const auto referenceKind : {Prefab, Scene}) {
        const auto* input = Get(*object, referenceKind == Scene ? "scenes" : "prefabs");
        if (!input) continue;
        const auto* instances = input->AsArray();
        if (!instances || (referenceKind == Scene && instances->empty()) ||
            instances->size() > MaxPrefabReferences - document.References.size())
            return fail("Invalid nested content reference extent.");
        for (const auto& value : *instances) {
            const auto* row = value.AsObject();
            ContentInstanceReference instance;
            instance.Kind = referenceKind;
            FieldValue asset;
            if (!row || !json::Only(*row, {"id", "asset", "overrides"}) || !ReadId(Get(*row, "id"), instance.Id) ||
                !Get(*row, "asset") || !ReadValue("asset", *Get(*row, "asset"), asset))
                return fail("Invalid nested content reference.");
            instance.Asset = std::get<AssetReference>(std::move(asset));
            const auto* overrides = Array(*row, "overrides");
            if (!overrides || overrides->size() > MaxRecords - count)
                return fail("Nested overrides exceed the shared content record capacity.");
            count += overrides->size();
            for (const auto& value : *overrides) {
                const auto* fields = value.AsObject();
                ComponentOverride local;
                if (!fields || !json::Only(*fields, {"entity", "record"}) || !ReadId(Get(*fields, "entity"), local.Entity) ||
                    !Get(*fields, "record") || !ReadRecord(*Get(*fields, "record"), local.Record))
                    return fail("Invalid nested component override record.");
                instance.Overrides.push_back(std::move(local));
            }
            document.References.push_back(std::move(instance));
        }
    }
    auto valid = ValidateContent(document);
    if (!valid) return Result<ContentDocument>::Failure(valid.GetError());
    CanonicalizeContent(document);
    return Result<ContentDocument>::Success(std::move(document));
}
inline Result<std::string> EncodeAssetMetadata(AssetId asset) {
    return project::EncodeProjectAssetMetadata({asset.High,asset.Low});
}
inline Result<AssetId> DecodeAssetMetadata(std::string_view text) {
    auto id=project::DecodeProjectAssetMetadata(text);
    if(!id)return Result<AssetId>::Failure(id.GetError());
    return Result<AssetId>::Success({id.Value().High,id.Value().Low});
}
} // namespace tye::scene_document
