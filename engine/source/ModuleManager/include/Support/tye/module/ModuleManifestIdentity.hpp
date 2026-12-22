#ifndef TYE_MODULE_MANIFEST_IDENTITY_HPP
#define TYE_MODULE_MANIFEST_IDENTITY_HPP

#include <algorithm>
#include <cstdint>
#include <string_view>
#include <optional>
#include <tuple>
#include <vector>
#include <ModuleManager/include/Interface/tye/module/ExecutionLocationCApi.h>

namespace tye::abi {

// Owned author/Host input, never a callable Source or an authority grant.
struct LocationManifestV1 {
    std::optional<TyeLocationSourceDeclarationV1> Source;
    std::vector<TyeLocationObjectRuleV1> Objects;
    std::vector<TyeLocationSourceObjectV1> SourceObjects;
    std::uint64_t DeclarationFingerprint = 0;

    void Normalize() {
        const auto less = [](const auto& a, const auto& b) {
            return std::pair{a.ObjectKind, a.ObjectType} < std::pair{b.ObjectKind, b.ObjectType};
        };
        std::sort(Objects.begin(), Objects.end(), less);
        std::sort(SourceObjects.begin(), SourceObjects.end(), less);
    }
    std::uint64_t Fingerprint() const {
        if (Objects.size() > UINT32_MAX || SourceObjects.size() > UINT32_MAX) return 0;
        TyeLocationRequirementsV1 value{};
        value.Declaration = Source ? &*Source : nullptr;
        value.Objects = Objects.data(); value.ObjectCount = static_cast<std::uint32_t>(Objects.size());
        value.SourceObjects = SourceObjects.data(); value.SourceObjectCount = static_cast<std::uint32_t>(SourceObjects.size());
        return TyeLocationDeclarationFingerprintV1(&value);
    }
    static LocationManifestV1 Copy(const TyeLocationRequirementsV1& value) {
        LocationManifestV1 result;
        if (value.Declaration) result.Source = *value.Declaration;
        if (value.ObjectCount) result.Objects.assign(value.Objects, value.Objects + value.ObjectCount);
        if (value.SourceObjectCount) result.SourceObjects.assign(value.SourceObjects, value.SourceObjects + value.SourceObjectCount);
        result.DeclarationFingerprint = value.DeclarationFingerprint;
        result.Normalize(); return result;
    }
};

template<class Append>
void VisitLocationManifestWords(const LocationManifestV1& value, Append add) {
    add(value.Source.has_value());
    if (value.Source) {
        const auto& s = *value.Source;
        add(s.StructSize); add(s.Version); add(s.ContractHash);
        add(s.SourceInterfaceId); add(s.SourceContractHash); add(s.SourceVersion); add(s.SourceMinimumPrefixBytes);
        add(s.ViewContractHash); add(s.ViewVersion); add(s.ViewMinimumPrefixBytes);
        add(s.MinSourceSnapshotBytes); add(s.MinGenerationPlanBytes); add(s.MinSourceRecords); add(s.MinGenerationRecords);
    }
    add(value.Objects.size());
    for (const auto& o : value.Objects) { add(o.ObjectKind); add(o.Flags); add(o.ObjectType); add(o.RoleId); }
    add(value.SourceObjects.size());
    for (const auto& o : value.SourceObjects) { add(o.ObjectKind); add(o.Flags); add(o.ObjectType); }
    add(value.DeclarationFingerprint);
}

inline bool EqualLocationManifest(const std::optional<LocationManifestV1>& a,
                                  const std::optional<LocationManifestV1>& b) {
    if (a.has_value() != b.has_value()) return false;
    if (!a) return true;
    // Compare the full numeric sequence, not hashes or struct padding.
    if (a->Source.has_value() != b->Source.has_value() || a->Objects.size() != b->Objects.size() ||
        a->SourceObjects.size() != b->SourceObjects.size() || a->DeclarationFingerprint != b->DeclarationFingerprint) return false;
    const auto sourceKey = [](const auto& s) {
        return std::tuple{s.StructSize, s.Version, s.ContractHash, s.SourceInterfaceId, s.SourceContractHash,
            s.SourceVersion, s.SourceMinimumPrefixBytes, s.ViewContractHash, s.ViewVersion, s.ViewMinimumPrefixBytes,
            s.MinSourceSnapshotBytes, s.MinGenerationPlanBytes, s.MinSourceRecords, s.MinGenerationRecords};
    };
    if (a->Source && sourceKey(*a->Source) != sourceKey(*b->Source)) return false;
    for (std::size_t i = 0; i < a->Objects.size(); ++i) {
        const auto& x = a->Objects[i]; const auto& y = b->Objects[i];
        if (std::tie(x.ObjectKind, x.Flags, x.ObjectType, x.RoleId) != std::tie(y.ObjectKind, y.Flags, y.ObjectType, y.RoleId)) return false;
    }
    for (std::size_t i = 0; i < a->SourceObjects.size(); ++i) {
        const auto& x = a->SourceObjects[i]; const auto& y = b->SourceObjects[i];
        if (std::tie(x.ObjectKind, x.Flags, x.ObjectType) != std::tie(y.ObjectKind, y.Flags, y.ObjectType)) return false;
    }
    return true;
}

inline bool HasLocationSource(const LocationManifestV1& value, std::uint32_t kind, std::uint64_t id) {
    return std::any_of(value.SourceObjects.begin(), value.SourceObjects.end(), [&](const auto& o) {
        return o.ObjectKind == kind && o.ObjectType == id;
    });
}

template<class Roles>
bool ValidateLocationManifest(const LocationManifestV1& value, const Roles& roles) {
    if (value.Objects.empty() && value.SourceObjects.empty()) return false;
    if (value.Source.has_value() != !value.SourceObjects.empty() ||
        (value.Source && !TyeValidateLocationSourceDeclarationV1(&*value.Source)) ||
        !value.DeclarationFingerprint || value.Fingerprint() != value.DeclarationFingerprint) return false;
    const auto roleOf = [&](const auto& object) -> const typename Roles::value_type* {
        const auto found = std::find_if(roles.begin(), roles.end(), [&](const auto& r) {
            return r.Kind == object.ObjectKind && r.Id == object.ObjectType;
        });
        return found == roles.end() ? nullptr : &*found;
    };
    const auto unique = [](const auto& objects) {
        for (std::size_t i = 0; i < objects.size(); ++i) {
            const auto& o = objects[i];
            if (o.Flags || !o.ObjectType || o.ObjectKind < TYE_PLAN_OBJECT_CONTROL || o.ObjectKind > TYE_PLAN_OBJECT_LAUNCHER ||
                (i && std::pair{objects[i-1].ObjectKind, objects[i-1].ObjectType} >= std::pair{o.ObjectKind, o.ObjectType})) return false;
        }
        return true;
    };
    if (!unique(value.Objects) || !unique(value.SourceObjects)) return false;
    for (const auto& o : value.SourceObjects) {
        const auto* r = roleOf(o); if (!r || r->Role != TYE_PLAN_ROLE_PLAN) return false;
    }
    for (const auto& o : value.Objects) {
        const auto* r = roleOf(o);
        if (!o.RoleId || !r || r->Role > TYE_PLAN_ROLE_PLAN ||
            (r->Role == TYE_PLAN_ROLE_PLAN && !HasLocationSource(value, o.ObjectKind, o.ObjectType))) return false;
    }
    return true;
}

// Shared by offline manifest authoring and the Host reader. Input collections
// are shape-checked and normalized by their owner; this function grants nothing.
// Full DSO declaration identity is independently recomputed after loading.
template<class Manifest>
std::uint64_t ComputeModuleManifestFingerprintV10(const Manifest& m) {
    std::uint64_t hash = 1469598103934665603ull;
    const auto add = [&](std::uint64_t value) { hash = (hash ^ value) * 1099511628211ull; };
    const auto text = [&](std::string_view value) {
        std::uint64_t h = 1469598103934665603ull;
        for (unsigned char c : value) h = (h ^ c) * 1099511628211ull;
        add(h ? h : 1);
    };
    const auto strings = [&](const auto& values) {
        add(values.size()); for (const auto& value : values) text(value);
    };
    add(m.SchemaVersion); text(m.Id); text(m.Name); text(m.Version);
    add(static_cast<std::uint32_t>(m.Kind)); add(static_cast<std::uint32_t>(m.GenerationPolicy));
    text(m.Binary); text(m.AbiId); add(m.AbiVersion);
    add(m.Dependencies.size());
    for (const auto& d : m.Dependencies) { text(d.Id); text(d.MinInclusive); text(d.MaxExclusive); }
    strings(m.HostServices); strings(m.Tags);
    add(m.Async.DeclarationHash); add(m.Async.PlanInputFingerprint);
    // Preserve the original complete-input prefix's zero normalization.
    if (!hash) hash = 1;
    add(m.Async.PackageRevision); add(m.AsyncPresent);
    auto required = m.Async.RequiredFeatures, optional = m.Async.OptionalFeatures;
    std::sort(required.begin(), required.end()); std::sort(optional.begin(), optional.end());
    strings(required); strings(optional);
    add(m.HostRequests.size());
    for (const auto& r : m.HostRequests) {
        text(r.Feature); add(r.Flags); add(r.Scope); add(r.InterfaceId); add(r.ContractHash);
        add(r.InterfaceVersion); add(r.MinimumPrefixSize); add(r.Lifetime);
    }
    add(m.Async.SynchronousFallback); add(m.Async.QueueDepth);
    add(m.Async.MaxAdmittedTasks); add(m.Async.MaxExecutingTasks); add(m.Async.MaxNestedDepth);
    add(m.Async.WorkBudgetBytes); add(m.Async.ResultBudgetBytes);
    add(m.Protocols.size());
    for (const auto& p : m.Protocols) {
        add(p.StructSize); add(p.Flags); add(p.InterfaceId); add(p.ContractHash);
        add(p.InterfaceVersion); add(p.MinimumPrefixSize); add(p.TableBytes); add(p.Scope); add(p.Lifetime);
    }
    add(m.Objects.size());
    for (const auto& o : m.Objects) { add(o.Kind); add(o.Id); add(o.Role); }
    add(m.Plan.has_value());
    if (m.Plan) {
        const auto& p = *m.Plan;
        add(p.ViewVersion); add(p.ViewHash); add(p.ViewPrefixBytes);
        add(p.MinSourceSnapshotBytes); add(p.MinGenerationPlanBytes);
        add(p.MinSourceRecords); add(p.MinGenerationRecords);
    }
    const auto& c = m.Contracts;
    add(c.ExportedControlCount); add(c.ExportedControlHash);
    add(c.ExportedSystemCount); add(c.ExportedSystemHash);
    add(c.ExportedHostPortCount); add(c.ExportedHostPortHash);
    add(c.RequiredHostPortCount); add(c.RequiredHostPortHash);
    add(c.LauncherPairingCount); add(c.LauncherPairingHash);
    add(m.Location.has_value());
    if (m.Location) VisitLocationManifestWords(*m.Location, add);
    return hash ? hash : 1;
}

} // namespace tye::abi
#endif
