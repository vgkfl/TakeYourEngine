#ifndef TYE_MODULE_MANIFEST_AUTHOR_HPP
#define TYE_MODULE_MANIFEST_AUTHOR_HPP

#include <ModuleManager/include/Support/tye/module/ModuleDeclarationIdentity.h>
#include <ModuleManager/include/Support/tye/module/ModuleManifestIdentity.hpp>
#include <ModuleManager/include/Support/tye/module/HostRequest.hpp>
#include <algorithm>
#include <iomanip>
#include <locale>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

namespace tye::abi {

// Offline authoring values. No Host grant, Instance, DSO handle or ownership
// transfer is created here. Call with the module author's valid static records.
// The installed SDK and the Host share the canonical fingerprint calculation.
struct ModuleManifestAuthorV10 {
    struct Dependency { std::string Id, MinInclusive, MaxExclusive; };
    struct ObjectRole { std::uint32_t Kind; std::uint64_t Id; std::uint32_t Role; };
    struct AsyncInput {
        std::vector<std::string> RequiredFeatures, OptionalFeatures;
        std::uint32_t SynchronousFallback = 0, QueueDepth = 0;
        std::uint32_t MaxAdmittedTasks = 0, MaxExecutingTasks = 0, MaxNestedDepth = 0;
        std::uint32_t WorkBudgetBytes = 0, ResultBudgetBytes = 0, PackageRevision = 0;
        std::uint64_t DeclarationHash = 0, PlanInputFingerprint = 0;
    } Async;
    std::uint32_t SchemaVersion = 10, Kind = 0, GenerationPolicy = 0;
    std::uint32_t AbiVersion = TYE_MODULE_ROOT_VERSION;
    std::string Id, Name, Version, Binary, AbiId = "tye.runtime.module";
    std::vector<Dependency> Dependencies;
    std::vector<std::string> HostServices, Tags;
    bool AsyncPresent = false;
    std::vector<TyeModuleProtocolEntryV1> Protocols;
    std::vector<HostRequest> HostRequests;
    std::vector<ObjectRole> Objects;
    std::optional<TyePlanDeclarationV1> Plan;
    std::optional<LocationManifestV1> Location;
    TyeAbiRuntimeContractSummary Contracts{};

    void Normalize() {
        if (!NormalizeHostRequests(HostRequests, Async.RequiredFeatures, Async.OptionalFeatures, AsyncPresent))
            throw std::invalid_argument("Invalid explicit Host request declaration");
        std::sort(Dependencies.begin(), Dependencies.end(), [](const auto& a, const auto& b) { return a.Id < b.Id; });
        std::sort(HostServices.begin(), HostServices.end()); std::sort(Tags.begin(), Tags.end());
        std::sort(Async.RequiredFeatures.begin(), Async.RequiredFeatures.end());
        std::sort(Async.OptionalFeatures.begin(), Async.OptionalFeatures.end());
        std::sort(Protocols.begin(), Protocols.end(), [](const auto& a, const auto& b) { return a.InterfaceId < b.InterfaceId; });
        std::sort(Objects.begin(), Objects.end(), [](const auto& a, const auto& b) {
            return std::tie(a.Kind, a.Id) < std::tie(b.Kind, b.Id);
        });
        for (std::size_t i = 1; i < Protocols.size(); ++i)
            if (Protocols[i-1].InterfaceId == Protocols[i].InterfaceId) throw std::invalid_argument("Duplicate protocol identity");
        for (std::size_t i = 1; i < Objects.size(); ++i)
            if (std::tie(Objects[i-1].Kind, Objects[i-1].Id) == std::tie(Objects[i].Kind, Objects[i].Id))
                throw std::invalid_argument("Duplicate object identity");
        if (Location) {
            Location->Normalize();
            if (!ValidateLocationManifest(*Location, Objects)) throw std::invalid_argument("Invalid location declaration");
        }
    }
};

inline ModuleManifestAuthorV10 MakeModuleManifestAuthorV10(
    const TyeRuntimeMetadataV2& d, const TyeModuleProtocolEntryV1* protocols,
    std::uint32_t protocolCount, const TyePlanDeclarationV1* plan,
    std::string binary, std::uint32_t generationPolicy = 0) {
    ModuleManifestAuthorV10 m;
    const auto text = [](TyeAbiStringView v) { return v.Size ? std::string(v.Data, v.Size) : std::string{}; };
    m.Id = text(d.ModuleId); m.Name = text(d.DisplayName); m.Version = text(d.Version);
    m.Kind = d.Kind; m.GenerationPolicy = generationPolicy; m.Binary = std::move(binary);
    m.AsyncPresent = d.AsyncPresent != 0; m.Contracts = d.Contracts;
    for (std::uint32_t i = 0; i < d.HostRequestCount; ++i) m.HostRequests.push_back(HostRequest::Copy(d.HostRequests[i]));
    m.Async.PackageRevision = d.PackageRevision;
    std::size_t scratchBytes = 0;
    if (!TyeModuleDeclarationScratchBytesV2(&d, protocolCount, &scratchBytes))
        throw std::length_error("Module declaration scratch size overflows");
    std::vector<std::uint32_t> scratch(scratchBytes / sizeof(std::uint32_t));
    if (!TyeComputeModuleDeclarationV2(&d, protocols, protocolCount, plan,
            scratch.data(), scratchBytes, &m.Async.DeclarationHash))
        throw std::invalid_argument("Module declaration cannot be normalized");
    m.Async.PlanInputFingerprint = TyeComputeModulePlanInputV2(m.Async.DeclarationHash);
    if (protocolCount) m.Protocols.assign(protocols, protocols + protocolCount);
    for (const auto& p : m.Protocols) {
        if (p.InterfaceId == TYE_LOCATION_REQUIREMENTS_ID) {
            if (m.Location || !TyeValidateLocationRequirementsEntryV1(&p, &d, UINT32_MAX))
                throw std::invalid_argument("Invalid location requirements protocol");
            m.Location = LocationManifestV1::Copy(*static_cast<const TyeLocationRequirementsV1*>(p.Table));
        }
    }
    for (auto& p : m.Protocols) p.Table = nullptr;
    if (plan) m.Plan = *plan;
    for (std::uint32_t i = 0; i < d.DependencyCount; ++i) {
        const auto& v = d.Dependencies[i];
        m.Dependencies.push_back({text(v.ModuleId), text(v.MinInclusive), text(v.MaxExclusive)});
    }
    for (std::uint32_t i = 0; i < d.HostServiceCount; ++i) m.HostServices.push_back(text(d.HostServices[i]));
    for (std::uint32_t i = 0; i < d.ControlCount; ++i)
        m.Objects.push_back({TYE_PLAN_OBJECT_CONTROL, d.Controls[i].Type, d.Controls[i].PlanRole});
    for (std::uint32_t i = 0; i < d.SystemCount; ++i)
        m.Objects.push_back({TYE_PLAN_OBJECT_SYSTEM, d.Systems[i].Type, d.Systems[i].PlanRole});
    for (std::uint32_t i = 0; i < d.LauncherCount; ++i)
        m.Objects.push_back({TYE_PLAN_OBJECT_LAUNCHER, d.Launchers[i].Launcher, d.Launchers[i].PlanRole});
    const auto& a = d.Async;
    for (std::uint32_t i = 0; i < a.RequiredFeatureCount; ++i) m.Async.RequiredFeatures.push_back(text(a.RequiredFeatures[i]));
    for (std::uint32_t i = 0; i < a.OptionalFeatureCount; ++i) m.Async.OptionalFeatures.push_back(text(a.OptionalFeatures[i]));
    m.Async.SynchronousFallback = a.SynchronousFallback; m.Async.QueueDepth = a.QueueDepth;
    m.Async.MaxAdmittedTasks = a.MaxAdmittedTasks; m.Async.MaxExecutingTasks = a.MaxExecutingTasks;
    m.Async.MaxNestedDepth = a.MaxNestedDepth; m.Async.WorkBudgetBytes = a.WorkBudgetBytes;
    m.Async.ResultBudgetBytes = a.ResultBudgetBytes;
    m.Normalize(); return m;
}

// Authoring accepts an unwired location declaration without granting Load.
inline ModuleManifestAuthorV10 MakeModuleManifestAuthorV10(
    const TyeModuleRootV15& root, std::string binary, std::uint32_t generationPolicy = 0) {
    if (!TyeValidateModuleRootV15(&root) || !root.ProtocolCount || !root.Protocols)
        throw std::invalid_argument("Invalid author protocol directory");
    std::vector<TyeModuleProtocolEntryV1> ordinary;
    for (std::uint32_t i = 0; i < root.ProtocolCount; ++i)
        if (root.Protocols[i].InterfaceId != TYE_LOCATION_REQUIREMENTS_ID) ordinary.push_back(root.Protocols[i]);
    auto filtered = root; filtered.Protocols = ordinary.data(); filtered.ProtocolCount = static_cast<std::uint32_t>(ordinary.size());
    TyeModuleProtocolSelectionV1 selected{};
    if (!TyeSelectModuleProtocolsV1(&filtered, root.ProtocolCount, &selected))
        throw std::invalid_argument("Invalid author metadata/Plan protocols");
    return MakeModuleManifestAuthorV10(*selected.Metadata->Descriptor, root.Protocols, root.ProtocolCount,
        selected.Plan ? selected.Plan->Declaration : nullptr, std::move(binary), generationPolicy);
}

// JSON strings are escaped, and uint64 identities/byte minima use exact
// sixteen-digit hex strings. No JSON floating-point conversion loses bits.
inline std::string WriteModuleManifestV10(ModuleManifestAuthorV10 m) {
    m.Normalize();
    std::ostringstream out;
    // Manifest integers and fixed-width identities use the wire format, even
    // when an embedding author's process installs grouped numeric formatting.
    out.imbue(std::locale::classic());
    const auto quoted = [&](std::string_view value) {
        constexpr char digits[] = "0123456789abcdef";
        out << '"';
        for (unsigned char c : value) {
            if (c == '"' || c == '\\') out << '\\' << c;
            else if (c < 32) out << "\\u00" << digits[c >> 4] << digits[c & 15];
            else out << c;
        }
        out << '"';
    };
    const auto hex = [&](std::uint64_t n) { out << '"' << std::hex << std::setfill('0') << std::setw(16) << n << std::dec << '"'; };
    const auto strings = [&](const auto& values) {
        out << '['; bool comma = false;
        for (const auto& v : values) { if (comma) out << ','; comma = true; quoted(v); }
        out << ']';
    };
    out << "{\"schemaVersion\":10,\"id\":"; quoted(m.Id);
    out << ",\"name\":"; quoted(m.Name); out << ",\"version\":"; quoted(m.Version);
    out << ",\"kind\":";
    if (m.Kind == TYE_ABI_RUNTIME_MODULE_KIND_ORDINARY) quoted("ordinary");
    else if (m.Kind == TYE_ABI_RUNTIME_MODULE_KIND_LAUNCHER) quoted("launcher");
    else if (m.Kind == TYE_ABI_RUNTIME_MODULE_KIND_CORE) quoted("core");
    else throw std::invalid_argument("Unknown module kind");
    if (m.GenerationPolicy > 1) throw std::invalid_argument("Unknown generation policy");
    out << ",\"generationPolicy\":"; quoted(m.GenerationPolicy ? "single_generation_only" : "multi_generation");
    out << ",\"binary\":"; quoted(m.Binary);
    out << ",\"abi\":{\"id\":"; quoted(m.AbiId); out << ",\"version\":" << m.AbiVersion << "},\"dependencies\":[";
    bool comma = false;
    for (const auto& d : m.Dependencies) {
        if (comma) out << ','; comma = true;
        out << "{\"id\":"; quoted(d.Id); out << ",\"minInclusive\":"; quoted(d.MinInclusive);
        out << ",\"maxExclusive\":"; quoted(d.MaxExclusive); out << '}';
    }
    out << "],\"hostServices\":"; strings(m.HostServices); out << ",\"tags\":"; strings(m.Tags);
    out << ",\"protocols\":["; comma = false;
    for (const auto& p : m.Protocols) {
        if (comma) out << ','; comma = true;
        out << "{\"id\":"; hex(p.InterfaceId); out << ",\"version\":" << p.InterfaceVersion << ",\"hash\":"; hex(p.ContractHash);
        out << ",\"minimumPrefix\":" << p.MinimumPrefixSize << ",\"tableBytes\":" << p.TableBytes
            << ",\"scope\":" << p.Scope << ",\"lifetime\":" << p.Lifetime
            << ",\"required\":" << (p.Flags == TYE_PROTOCOL_REQUIRED ? "true" : "false") << '}';
    }
    out << "],\"hostRequests\":["; comma = false;
    for (const auto& r : m.HostRequests) {
        if (comma) out << ','; comma = true;
        out << "{\"feature\":"; quoted(r.Feature);
        out << ",\"required\":" << (r.Flags == TYE_PROTOCOL_REQUIRED ? "true" : "false");
        out << ",\"id\":"; hex(r.InterfaceId); out << ",\"hash\":"; hex(r.ContractHash);
        out << ",\"version\":" << r.InterfaceVersion << ",\"minimumPrefix\":" << r.MinimumPrefixSize
            << ",\"scope\":" << r.Scope << ",\"lifetime\":" << r.Lifetime << '}';
    }
    out << "],\"objects\":["; comma = false;
    for (const auto& o : m.Objects) {
        if (comma) out << ','; comma = true;
        out << "{\"kind\":" << o.Kind << ",\"id\":"; hex(o.Id); out << ",\"planRole\":" << o.Role << '}';
    }
    out << "],\"contracts\":["; comma = false;
    const auto contract = [&](const char* kind, std::uint32_t count, std::uint64_t hash) {
        if (!count) return;
        if (comma) out << ','; comma = true;
        out << "{\"kind\":"; quoted(kind); out << ",\"count\":" << count << ",\"hash\":"; hex(hash); out << '}';
    };
    const auto& c = m.Contracts;
    contract("exported_control", c.ExportedControlCount, c.ExportedControlHash);
    contract("exported_system", c.ExportedSystemCount, c.ExportedSystemHash);
    contract("exported_host_port", c.ExportedHostPortCount, c.ExportedHostPortHash);
    contract("required_host_port", c.RequiredHostPortCount, c.RequiredHostPortHash);
    contract("launcher_pairing", c.LauncherPairingCount, c.LauncherPairingHash);
    out << "],\"capabilities\":{\"async\":";
    const auto& a = m.Async;
    if (!m.AsyncPresent) out << "null";
    else {
        out << "{\"requiredFeatures\":"; strings(a.RequiredFeatures); out << ",\"optionalFeatures\":"; strings(a.OptionalFeatures);
        out << ",\"synchronousFallback\":" << (a.SynchronousFallback ? "true" : "false")
            << ",\"queueDepth\":" << a.QueueDepth << ",\"maxAdmittedTasks\":" << a.MaxAdmittedTasks
            << ",\"maxExecutingTasks\":" << a.MaxExecutingTasks << ",\"maxNestedDepth\":" << a.MaxNestedDepth
            << ",\"workBudgetBytes\":" << a.WorkBudgetBytes << ",\"resultBudgetBytes\":" << a.ResultBudgetBytes << '}';
    }
    out << ",\"plan\":";
    if (!m.Plan) out << "null";
    else {
        const auto& p = *m.Plan;
        out << "{\"viewVersion\":" << p.ViewVersion << ",\"viewHash\":"; hex(p.ViewHash);
        out << ",\"viewPrefixBytes\":" << p.ViewPrefixBytes << ",\"minSourceSnapshotBytes\":"; hex(p.MinSourceSnapshotBytes);
        out << ",\"minGenerationPlanBytes\":"; hex(p.MinGenerationPlanBytes);
        out << ",\"minSourceRecords\":" << p.MinSourceRecords << ",\"minGenerationRecords\":" << p.MinGenerationRecords << '}';
    }
    out << ",\"location\":";
    if (!m.Location) out << "null";
    else {
        const auto& l = *m.Location;
        out << "{\"source\":";
        if (!l.Source) out << "null";
        else {
            const auto& s = *l.Source;
            out << "{\"version\":" << s.Version << ",\"contractHash\":"; hex(s.ContractHash);
            out << ",\"sourceInterfaceId\":"; hex(s.SourceInterfaceId);
            out << ",\"sourceContractHash\":"; hex(s.SourceContractHash);
            out << ",\"sourceVersion\":" << s.SourceVersion << ",\"sourceMinimumPrefixBytes\":" << s.SourceMinimumPrefixBytes;
            out << ",\"viewContractHash\":"; hex(s.ViewContractHash);
            out << ",\"viewVersion\":" << s.ViewVersion << ",\"viewMinimumPrefixBytes\":" << s.ViewMinimumPrefixBytes;
            out << ",\"minSourceSnapshotBytes\":"; hex(s.MinSourceSnapshotBytes);
            out << ",\"minGenerationPlanBytes\":"; hex(s.MinGenerationPlanBytes);
            out << ",\"minSourceRecords\":" << s.MinSourceRecords << ",\"minGenerationRecords\":" << s.MinGenerationRecords << '}';
        }
        out << ",\"objects\":["; comma = false;
        for (const auto& o : l.Objects) {
            if (comma) out << ','; comma = true;
            out << "{\"kind\":" << o.ObjectKind << ",\"id\":"; hex(o.ObjectType);
            out << ",\"roleId\":"; hex(o.RoleId); out << '}';
        }
        out << "],\"sourceObjects\":["; comma = false;
        for (const auto& o : l.SourceObjects) {
            if (comma) out << ','; comma = true;
            out << "{\"kind\":" << o.ObjectKind << ",\"id\":"; hex(o.ObjectType); out << '}';
        }
        out << "],\"declarationFingerprint\":"; hex(l.DeclarationFingerprint); out << '}';
    }
    out << "},\"identity\":{\"packageRevision\":" << a.PackageRevision << ",\"declarationHash\":"; hex(a.DeclarationHash);
    out << ",\"manifestFingerprint\":"; hex(ComputeModuleManifestFingerprintV10(m));
    out << ",\"planInputFingerprint\":"; hex(a.PlanInputFingerprint); out << "}}\n";
    return out.str();
}

} // namespace tye::abi
#endif
