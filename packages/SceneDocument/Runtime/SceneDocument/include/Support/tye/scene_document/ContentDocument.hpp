#pragma once

#include <SceneDocument/include/Interface/tye/scene_document/SceneDocumentControlApi.hpp>
#include <ModuleSdk/include/Support/tye/common/Result.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <set>
#include <span>
#include <string>
#include <tuple>
#include <variant>
#include <vector>

namespace tye::scene_document {

// Author-side values only. These owning C++ records never cross a module ABI.
// Asset identity is supplied by the adjacent metadata, not duplicated in text.
using AssetId = AuthoredId;
inline auto IdKey(AuthoredId id) noexcept { return std::pair{id.High, id.Low}; }
struct AssetReference final {
    AssetId Asset{};
    std::string Subresource;
    friend bool operator==(const AssetReference&, const AssetReference&) = default;
};
struct EntityReference final {
    AuthoredId Entity{};
    friend bool operator==(const EntityReference&, const EntityReference&) = default;
};
struct ComponentReference final {
    AuthoredId Entity{};
    TypeId Type = 0;
    friend bool operator==(const ComponentReference&, const ComponentReference&) = default;
};
using FieldValue = std::variant<bool, std::int32_t, std::uint32_t, std::uint64_t,
    float, std::array<float, 3>, std::string, EntityReference, ComponentReference, AssetReference>;
enum class ValueKind : std::uint32_t {
    Boolean, Int32, Uint32, Uint64, Float32, Float3, Text, Entity, Component, Asset,
};
inline ValueKind KindOf(const FieldValue& value) noexcept {
    return static_cast<ValueKind>(value.index());
}
struct ContentField final {
    TypeId Id = 0;
    FieldValue Value = false;
    friend bool operator==(const ContentField&, const ContentField&) = default;
};
enum class RecordKind : std::uint32_t { Component, Script, Marker, Tag, Layer };
struct ContentRecord final {
    TypeId Type = 0;
    std::uint32_t Version = 0;
    std::uint64_t Schema = 0;
    RecordKind Kind = RecordKind::Component;
    bool Enabled = true; // Script author state; other records must remain enabled.
    std::vector<ContentField> Fields;
    friend bool operator==(const ContentRecord&, const ContentRecord&) = default;
};
struct ContentEntity final {
    AuthoredId Id{}, Parent{};
    std::string Name;
    std::vector<ContentRecord> Records;
    friend bool operator==(const ContentEntity&, const ContentEntity&) = default;
};
struct ComponentExemption final {
    AuthoredId Entity{};
    TypeId Type = 0;
    friend bool operator==(const ComponentExemption&, const ComponentExemption&) = default;
};
struct ComponentOverride final {
    AuthoredId Entity{};
    ContentRecord Record;
    friend bool operator==(const ComponentOverride&,const ComponentOverride&)=default;
};
// References compose content domains. Their member references/parenting stay
// within each source; nested values use that source's explicit exemptions.
struct ContentInstanceReference final {
    AuthoredId Id{};
    AssetReference Asset;
    std::vector<ComponentOverride> Overrides;
    DocumentKind Kind = Prefab;
    friend bool operator==(const ContentInstanceReference&,const ContentInstanceReference&)=default;
};
inline constexpr std::size_t MaxPrefabReferences=128,MaxPrefabDepth=16;
struct ContentDocument final {
    DocumentKind Kind = Scene;
    AuthoredId Primary{};
    std::vector<ContentEntity> Entities;
    std::vector<ComponentExemption> Exemptions;
    std::vector<ContentInstanceReference> References;
    friend bool operator==(const ContentDocument&, const ContentDocument&) = default;
};
struct FieldContract final {
    TypeId Id = 0;
    ValueKind Kind = ValueKind::Boolean;
    std::uint32_t TextCapacity = 0;
    TypeId ReferencedComponent = 0;
    bool Editable = true;
    std::string_view Name{};
};
// Derived from the real generated/owner catalog during Bind. The document has
// no module, System, Command or execution-order declarations.
struct ContentTypeContract final {
    TypeId Type = 0;
    std::uint32_t Version = 0;
    std::uint64_t Schema = 0;
    RecordKind Kind = RecordKind::Component;
    std::span<const FieldContract> Fields;
    std::span<const TypeId> RequiredPorts;
    std::string_view Name{};
    Result<void> (*ValidateRecord)(const ContentRecord&)=nullptr;
    Result<ContentRecord> (*CreateRecord)()=nullptr; // Same-image owner default recipe; optional.
    bool DataAssetValue=false; // Owner opts in only stable shared author values, never runtime handles.
};

inline const ContentRecord* FindRecord(const ContentEntity& entity, TypeId type) noexcept {
    const auto it = std::find_if(entity.Records.begin(), entity.Records.end(),
        [type](const auto& row) { return row.Type == type; });
    return it == entity.Records.end() ? nullptr : &*it;
}
inline const ContentEntity* FindEntity(const ContentDocument& document, AuthoredId id) noexcept {
    const auto it = std::find_if(document.Entities.begin(), document.Entities.end(),
        [id](const auto& row) { return row.Id == id; });
    return it == document.Entities.end() ? nullptr : &*it;
}
inline bool IsExempt(const ContentDocument& document, AuthoredId entity, TypeId type) noexcept {
    return std::any_of(document.Exemptions.begin(), document.Exemptions.end(),
        [=](const auto& row) { return row.Entity == entity && row.Type == type; });
}
inline bool ValidContentText(std::string_view value, std::size_t capacity) noexcept {
    if (value.size() > capacity || value.find('\0') != value.npos) return false;
    for (std::size_t i = 0; i < value.size();) {
        const auto lead = static_cast<unsigned char>(value[i++]);
        if (lead < 0x80) continue;
        unsigned count = 0, scalar = 0, minimum = 0;
        if (lead >= 0xc2 && lead <= 0xdf) { count = 1; scalar = lead & 31; minimum = 0x80; }
        else if (lead >= 0xe0 && lead <= 0xef) { count = 2; scalar = lead & 15; minimum = 0x800; }
        else if (lead >= 0xf0 && lead <= 0xf4) { count = 3; scalar = lead & 7; minimum = 0x10000; }
        else return false;
        if (count > value.size() - i) return false;
        while (count--) {
            const auto next = static_cast<unsigned char>(value[i++]);
            if ((next & 0xc0) != 0x80) return false;
            scalar = (scalar << 6) | (next & 63);
        }
        if (scalar < minimum || scalar > 0x10ffff || (scalar >= 0xd800 && scalar <= 0xdfff)) return false;
    }
    return true;
}
inline Result<void> ValidateContent(const ContentDocument& document) {
    const auto fail = [](std::string_view message) {
        return Result<void>::Failure("content.document_invalid", message);
    };
    if ((document.Kind != Scene && document.Kind != Prefab) || document.Entities.size() > MaxNodes ||
        document.Exemptions.size() > MaxRecords) return fail("Invalid content kind or entity/exemption extent.");
    std::map<std::pair<std::uint64_t, std::uint64_t>, const ContentEntity*> entities;
    std::size_t records = 0, payload = 0;
    for (const auto& entity : document.Entities) {
        if (!entity.Id.IsValid() || !ValidContentText(entity.Name, 63) ||
            !entities.emplace(IdKey(entity.Id), &entity).second) return fail("Invalid or duplicate entity ID/name.");
        if (entity.Records.size() > MaxRecords - records) return fail("Content record capacity exceeded.");
        records += entity.Records.size();
        std::set<TypeId> types;
        for (const auto& record : entity.Records) {
            if (!record.Type || !record.Version || !record.Schema ||
                static_cast<unsigned>(record.Kind) > static_cast<unsigned>(RecordKind::Layer) ||
                (record.Kind != RecordKind::Script && !record.Enabled) || !types.insert(record.Type).second ||
                record.Fields.size() > (record.Kind == RecordKind::Script ? 64u : 1024u) ||
                (record.Kind >= RecordKind::Marker && !record.Fields.empty())) return fail("Invalid or duplicate content record.");
            std::set<TypeId> fields;
            std::size_t recordBytes = 32;
            for (const auto& field : record.Fields) {
                if (!field.Id || !fields.insert(field.Id).second || field.Value.valueless_by_exception())
                    return fail("Invalid or duplicate content field.");
                if (const auto* real = std::get_if<float>(&field.Value); real && !std::isfinite(*real)) return fail("Non-finite field value.");
                if (const auto* vector = std::get_if<std::array<float, 3>>(&field.Value))
                    for (float value : *vector) if (!std::isfinite(value)) return fail("Non-finite vector field.");
                if (const auto* text = std::get_if<std::string>(&field.Value)) {
                    if (!ValidContentText(*text, 1024)) return fail("Invalid or oversized text field.");
                    recordBytes += text->size();
                }
                if (const auto* asset = std::get_if<AssetReference>(&field.Value)) {
                    if (!asset->Asset.IsValid() || !ValidContentText(asset->Subresource, 511)) return fail("Invalid asset reference.");
                    recordBytes += asset->Subresource.size();
                }
                recordBytes += 64;
            }
            if (recordBytes > MaxRecordBytes || recordBytes > MaxPayloadBytes - payload) return fail("Content payload capacity exceeded.");
            payload += recordBytes;
        }
    }
    if ((document.Kind == Scene && document.Primary.IsValid()) ||
        (document.Kind == Prefab && (!document.Primary.IsValid() || !entities.contains(IdKey(document.Primary)))))
        return fail("A Prefab requires one primary member; a Scene has no primary entity.");
    if(document.References.size()>MaxPrefabReferences)return fail("Content exceeds its bounded nested instance capacity.");
    std::set<std::pair<std::uint64_t,std::uint64_t>> referenceIds;
    for(const auto& instance:document.References){
        if(instance.Kind != Prefab && (instance.Kind != Scene || document.Kind != Scene))
            return fail("Only a Scene can contain another Scene reference.");
        if(!instance.Id.IsValid() || entities.contains(IdKey(instance.Id)) || !referenceIds.insert(IdKey(instance.Id)).second || !instance.Asset.Asset.IsValid() || !instance.Asset.Subresource.empty() || instance.Overrides.size()>MaxRecords)
            return fail("A nested content reference requires a unique local identity, complete asset and bounded overrides.");
        std::set<std::tuple<std::uint64_t,std::uint64_t,TypeId>> overrides;
        for(const auto& local:instance.Overrides){
            if(!local.Entity.IsValid() || !local.Record.Type || !local.Record.Version || !local.Record.Schema || local.Record.Kind>=RecordKind::Marker ||
                local.Record.Fields.size()>(local.Record.Kind==RecordKind::Script?64u:1024u) || !overrides.emplace(local.Entity.High,local.Entity.Low,local.Record.Type).second)return fail("Invalid or duplicate nested Prefab component override.");
            if(records==MaxRecords)return fail("Nested Prefab overrides exceed the shared content record capacity.");++records;
            auto record=local.Record;
            for(auto& field:record.Fields){if(auto* reference=std::get_if<EntityReference>(&field.Value))reference->Entity={};if(auto* reference=std::get_if<ComponentReference>(&field.Value))reference->Entity={};}
            ContentDocument envelope;envelope.Entities.push_back({{1,1},{},"Override",{std::move(record)}});
            auto valid=ValidateContent(envelope);if(!valid)return valid;
            std::size_t bytes=32+local.Record.Fields.size()*64;
            for(const auto& field:local.Record.Fields){if(const auto* text=std::get_if<std::string>(&field.Value))bytes+=text->size();if(const auto* asset=std::get_if<AssetReference>(&field.Value))bytes+=asset->Subresource.size();}
            if(bytes>MaxPayloadBytes-payload)return fail("Nested Prefab overrides exceed the shared content payload capacity.");payload+=bytes;
        }
    }
    // Parent edges are a forest. Reference cycles are allowed and resolved after all births.
    std::map<std::pair<std::uint64_t, std::uint64_t>, unsigned> colors;
    for (const auto& entity : document.Entities) {
        auto cursor = &entity;
        std::vector<decltype(IdKey(entity.Id))> chain;
        while (cursor) {
            auto& color = colors[IdKey(cursor->Id)];
            if (color == 2) break;
            if (color == 1) return fail("Cyclic content parent relationship.");
            color = 1;
            chain.push_back(IdKey(cursor->Id));
            if (!cursor->Parent.IsValid()) break;
            const auto parent = entities.find(IdKey(cursor->Parent));
            if (parent == entities.end()) return fail("A parent lies outside this content document.");
            cursor = parent->second;
        }
        for (const auto& key : chain) colors[key] = 2;
        for (const auto& record : entity.Records) for (const auto& field : record.Fields) {
            AuthoredId target{}; TypeId component = 0;
            if (const auto* ref = std::get_if<EntityReference>(&field.Value)) target = ref->Entity;
            if (const auto* ref = std::get_if<ComponentReference>(&field.Value)) {
                target = ref->Entity; component = ref->Type;
                if (!component) return fail("A component reference requires a stable type ID.");
            }
            if (!target.IsValid()) continue;
            const auto found = entities.find(IdKey(target));
            if (found == entities.end() || (component && !FindRecord(*found->second, component)))
                return fail("An entity/component reference lies outside this content document or is missing.");
        }
    }
    std::set<std::tuple<std::uint64_t, std::uint64_t, TypeId>> exemptions;
    for (const auto& exemption : document.Exemptions) {
        const auto found = entities.find(IdKey(exemption.Entity));
        const auto* record = found == entities.end() ? nullptr : FindRecord(*found->second, exemption.Type);
        if (!record || record->Kind >= RecordKind::Marker ||
            !exemptions.emplace(exemption.Entity.High, exemption.Entity.Low, exemption.Type).second)
            return fail("An exemption must name one existing value-bearing component on one member entity.");
    }
    return Result<void>::Success();
}
inline Result<void> ValidateContentTypes(const ContentDocument& document,
    std::span<const ContentTypeContract> catalog, std::span<const TypeId> availablePorts) {
    auto valid = ValidateContent(document);
    if (!valid) return valid;
    std::map<TypeId, const ContentTypeContract*> types;
    for (const auto& type : catalog) {
        if (!type.Type || !type.Version || !type.Schema || !types.emplace(type.Type, &type).second)
            return Result<void>::Failure("content.catalog_invalid", "Content type catalog has invalid or duplicate identities.");
    }
    const std::set<TypeId> ports(availablePorts.begin(), availablePorts.end());
    for (const auto& entity : document.Entities) for (const auto& record : entity.Records) {
        const auto failure=[&](std::string_view code,std::string_view message,TypeId field=0){
            return Result<void>::Failure(code,std::string(message)+" Entity="+std::to_string(entity.Id.High)+":"+
                std::to_string(entity.Id.Low)+", type="+std::to_string(record.Type)+(field?", field="+std::to_string(field):std::string{}));
        };
        const auto found = types.find(record.Type);
        if (found == types.end()) return failure("content.type_missing", "Content requires an unavailable type.");
        const auto& type = *found->second;
        if (record.Version != type.Version || record.Schema != type.Schema || record.Kind != type.Kind)
            return failure("content.schema_mismatch", "Content schema differs from the installed owner.");
        for (const auto port : type.RequiredPorts) if (!port || !ports.contains(port))
            return failure("content.command_missing", "World lacks a required consumer port: " + std::to_string(port));
        if (record.Fields.size() != type.Fields.size()) return failure("content.fields_mismatch", "Persistent field count differs from the installed owner.");
        std::set<TypeId> expected;
        for (const auto& field : type.Fields) {
            if (!field.Id || !expected.insert(field.Id).second) return failure("content.catalog_invalid", "Duplicate or zero field identity.",field.Id);
            const auto actual = std::find_if(record.Fields.begin(), record.Fields.end(), [&](const auto& value) { return value.Id == field.Id; });
            if (actual == record.Fields.end() || KindOf(actual->Value) != field.Kind)
                return failure("content.fields_mismatch", "Persistent field kind/identity differs from the installed owner.",field.Id);
            if (field.Kind == ValueKind::Text && (!field.TextCapacity || std::get<std::string>(actual->Value).size() >= field.TextCapacity))
                return failure("content.text_capacity", "Content text exceeds the declared owner capacity.",field.Id);
            if (field.Kind == ValueKind::Component && std::get<ComponentReference>(actual->Value).Type != field.ReferencedComponent)
                return failure("content.reference_type", "Content reference differs from the declared target component type.",field.Id);
        }
        if(type.ValidateRecord){auto accepted=type.ValidateRecord(record);if(!accepted)return failure(accepted.GetError().Code(),accepted.GetError().Message());}
    }
    return Result<void>::Success();
}
// Primary subtree is the default membership. Additional members are explicit;
// references never silently absorb another entity into this author domain.
inline Result<ContentDocument> SelectPrefabMembers(const ContentDocument& source,AuthoredId primary,std::span<const AuthoredId> additional={}){
    using Output=Result<ContentDocument>;
    auto valid=ValidateContent(source);if(!valid)return Output::Failure(valid.GetError());
    if(!FindEntity(source,primary))return Output::Failure("content.prefab_primary_missing","Choose a current member as the Prefab primary entity.");
    std::set<std::pair<std::uint64_t,std::uint64_t>> members{IdKey(primary)};
    bool changed=true;while(changed){changed=false;for(const auto& entity:source.Entities)if(members.contains(IdKey(entity.Parent)))changed|=members.insert(IdKey(entity.Id)).second;}
    for(const auto id:additional){if(!FindEntity(source,id) && std::none_of(source.References.begin(),source.References.end(),[=](const auto& reference){return reference.Id==id;}))return Output::Failure("content.prefab_member_missing","An explicitly selected Prefab member no longer exists.");members.insert(IdKey(id));}
    ContentDocument result;result.Kind=Prefab;result.Primary=primary;
    for(auto entity:source.Entities)if(members.contains(IdKey(entity.Id))){if(!members.contains(IdKey(entity.Parent)))entity.Parent={};result.Entities.push_back(std::move(entity));}
    for(const auto& exemption:source.Exemptions)if(members.contains(IdKey(exemption.Entity)))result.Exemptions.push_back(exemption);
    for(const auto& reference:source.References)if(members.contains(IdKey(reference.Id)))result.References.push_back(reference);
    valid=ValidateContent(result);if(!valid)return Output::Failure(Error::Compose(valid.GetError().Code(),{"Prefab membership must include every internal reference target explicitly: ",valid.GetError().Message()}));
    return Output::Success(std::move(result));
}
inline void CanonicalizeContent(ContentDocument& document) {
    std::sort(document.References.begin(),document.References.end(),[](const auto& a,const auto& b){return IdKey(a.Id)<IdKey(b.Id);});
    for(auto& instance:document.References){
        std::sort(instance.Overrides.begin(),instance.Overrides.end(),[](const auto& a,const auto& b){return std::tie(a.Entity.High,a.Entity.Low,a.Record.Type)<std::tie(b.Entity.High,b.Entity.Low,b.Record.Type);});
        for(auto& local:instance.Overrides)std::sort(local.Record.Fields.begin(),local.Record.Fields.end(),[](const auto& a,const auto& b){return a.Id<b.Id;});
    }
    std::sort(document.Entities.begin(), document.Entities.end(), [](const auto& a, const auto& b) { return IdKey(a.Id) < IdKey(b.Id); });
    for (auto& entity : document.Entities) {
        std::sort(entity.Records.begin(), entity.Records.end(), [](const auto& a, const auto& b) { return a.Type < b.Type; });
        for (auto& record : entity.Records) std::sort(record.Fields.begin(), record.Fields.end(), [](const auto& a, const auto& b) { return a.Id < b.Id; });
    }
    std::sort(document.Exemptions.begin(), document.Exemptions.end(), [](const auto& a, const auto& b) {
        return std::tie(a.Entity.High, a.Entity.Low, a.Type) < std::tie(b.Entity.High, b.Entity.Low, b.Type);
    });
}
} // namespace tye::scene_document
