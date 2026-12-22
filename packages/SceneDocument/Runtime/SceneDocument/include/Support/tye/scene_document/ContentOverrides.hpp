#pragma once
#include <SceneDocument/include/Support/tye/scene_document/ContentDocument.hpp>

namespace tye::scene_document {

inline bool SameRecordShape(const ContentRecord& a, const ContentRecord& b) noexcept {
    if (a.Type != b.Type || a.Version != b.Version || a.Schema != b.Schema || a.Kind != b.Kind || a.Fields.size() != b.Fields.size()) return false;
    for (const auto& field : a.Fields) {
        const auto found = std::find_if(b.Fields.begin(), b.Fields.end(), [&](const auto& other) { return field.Id == other.Id; });
        if (found == b.Fields.end() || KindOf(field.Value) != KindOf(found->Value)) return false;
    }
    return true;
}

inline Result<ContentDocument> EffectiveContent(const ContentDocument& source, std::span<const ComponentOverride> overrides) {
    auto valid = ValidateContent(source);
    if (!valid) return Result<ContentDocument>::Failure(valid.GetError());
    ContentDocument effective = source;
    std::set<std::tuple<std::uint64_t,std::uint64_t,TypeId>> seen;
    for (const auto& override : overrides) {
        auto entity = std::find_if(effective.Entities.begin(), effective.Entities.end(), [&](const auto& row) { return row.Id == override.Entity; });
        if (entity == effective.Entities.end() || !IsExempt(source, override.Entity, override.Record.Type) ||
            !seen.emplace(override.Entity.High,override.Entity.Low,override.Record.Type).second)
            return Result<ContentDocument>::Failure("content.override_conflict", "Local value override is not authorized by this source asset.");
        auto record = std::find_if(entity->Records.begin(), entity->Records.end(), [&](const auto& row) { return row.Type == override.Record.Type; });
        if (record == entity->Records.end() || !SameRecordShape(*record,override.Record))
            return Result<ContentDocument>::Failure("content.override_conflict", "An overridden entity/component was removed or its schema changed.");
        *record = override.Record;
    }
    valid = ValidateContent(effective);
    if (!valid) return Result<ContentDocument>::Failure(valid.GetError());
    CanonicalizeContent(effective);
    return Result<ContentDocument>::Success(std::move(effective));
}

// A local edit is stored only when it differs from the source. The caller owns
// the draft and publishes the returned candidate as one edit-history action.
inline Result<std::vector<ComponentOverride>> EditLocalComponent(const ContentDocument& source,
    std::span<const ComponentOverride> existing, AuthoredId entity, ContentRecord value) {
    std::vector<ComponentOverride> next(existing.begin(), existing.end());
    auto before = EffectiveContent(source,next);
    if (!before) return Result<std::vector<ComponentOverride>>::Failure(before.GetError());
    const auto* member = FindEntity(source,entity);
    const auto* base = member ? FindRecord(*member,value.Type) : nullptr;
    if (!base || !IsExempt(source,entity,value.Type) || !SameRecordShape(*base,value))
        return Result<std::vector<ComponentOverride>>::Failure("content.association_action_required", "Choose dissolve, apply to source, save as, or exempt this existing component.");
    // Compare field order independently without interpreting the owner's data.
    auto canonicalBase = *base;
    std::sort(canonicalBase.Fields.begin(),canonicalBase.Fields.end(),[](const auto& a,const auto& b){return a.Id<b.Id;});
    std::sort(value.Fields.begin(),value.Fields.end(),[](const auto& a,const auto& b){return a.Id<b.Id;});
    const auto found = std::find_if(next.begin(),next.end(),[&](const auto& row){return row.Entity==entity && row.Record.Type==value.Type;});
    if (value == canonicalBase) { if (found != next.end()) next.erase(found); }
    else if (found != next.end()) found->Record = std::move(value);
    else next.push_back({entity,std::move(value)});
    auto effective = EffectiveContent(source,next);
    if (!effective) return Result<std::vector<ComponentOverride>>::Failure(effective.GetError());
    return Result<std::vector<ComponentOverride>>::Success(std::move(next));
}

inline Result<ContentDocument> RemapContent(const ContentDocument& document,
    const std::map<std::pair<std::uint64_t,std::uint64_t>,AuthoredId>& mapping) {
    auto valid = ValidateContent(document);
    if (!valid) return Result<ContentDocument>::Failure(valid.GetError());
    std::set<std::pair<std::uint64_t,std::uint64_t>> targets;
    if (mapping.size() != document.Entities.size())
        return Result<ContentDocument>::Failure("content.mapping_invalid", "Content remapping requires the complete member set.");
    for (const auto& entity : document.Entities) {
        const auto found = mapping.find(IdKey(entity.Id));
        if (found == mapping.end() || !found->second.IsValid() || !targets.insert(IdKey(found->second)).second)
            return Result<ContentDocument>::Failure("content.mapping_invalid", "Content remapping has missing or duplicate target identities.");
    }
    const auto remap = [&](AuthoredId id) { return id.IsValid() ? mapping.at(IdKey(id)) : id; };
    auto next = document;
    next.Primary = remap(next.Primary);
    for (auto& entity : next.Entities) {
        entity.Id = remap(entity.Id); entity.Parent = remap(entity.Parent);
        for (auto& record : entity.Records) for (auto& field : record.Fields) {
            if (auto* ref=std::get_if<EntityReference>(&field.Value)) ref->Entity=remap(ref->Entity);
            if (auto* ref=std::get_if<ComponentReference>(&field.Value)) ref->Entity=remap(ref->Entity);
        }
    }
    for (auto& exemption : next.Exemptions) exemption.Entity=remap(exemption.Entity);
    CanonicalizeContent(next);
    return Result<ContentDocument>::Success(std::move(next));
}
} // namespace tye::scene_document
