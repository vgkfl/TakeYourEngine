#ifndef TYE_TEST_MODULE_PROTOCOL_HOST_HPP
#define TYE_TEST_MODULE_PROTOCOL_HOST_HPP

#include <ModuleManager/include/Support/tye/module/ModuleManifestAuthor.hpp>
#include <cstring>

namespace tye::test {
template<class Manifest>
abi::ModuleManifestAuthorV10 CopyManifestInput(const Manifest& source) {
    abi::ModuleManifestAuthorV10 result;
    result.SchemaVersion = source.SchemaVersion; result.Id = source.Id;
    result.Name = source.Name; result.Version = source.Version;
    result.Kind = static_cast<std::uint32_t>(source.Kind);
    result.GenerationPolicy = static_cast<std::uint32_t>(source.GenerationPolicy);
    result.Binary = source.Binary; result.AbiId = source.AbiId; result.AbiVersion = source.AbiVersion;
    for (const auto& d : source.Dependencies) result.Dependencies.push_back({d.Id, d.MinInclusive, d.MaxExclusive});
    result.HostServices = source.HostServices; result.Tags = source.Tags;
    result.Protocols = source.Protocols; result.Plan = source.Plan; result.AsyncPresent = source.AsyncPresent;
    result.Location = source.Location;
    result.HostRequests = source.HostRequests;
    for (const auto& o : source.Objects) result.Objects.push_back({o.Kind, o.Id, o.Role});
    const auto& a = source.Async;
    result.Async = {a.RequiredFeatures, a.OptionalFeatures, a.SynchronousFallback, a.QueueDepth,
        a.MaxAdmittedTasks, a.MaxExecutingTasks, a.MaxNestedDepth, a.WorkBudgetBytes,
        a.ResultBudgetBytes, a.PackageRevision, a.DeclarationHash, a.PlanInputFingerprint};
    const auto& c = source.Contracts;
    result.Contracts.ExportedControlCount = c.ExportedControlCount; result.Contracts.ExportedControlHash = c.ExportedControlHash;
    result.Contracts.ExportedSystemCount = c.ExportedSystemCount; result.Contracts.ExportedSystemHash = c.ExportedSystemHash;
    result.Contracts.ExportedHostPortCount = c.ExportedHostPortCount; result.Contracts.ExportedHostPortHash = c.ExportedHostPortHash;
    result.Contracts.RequiredHostPortCount = c.RequiredHostPortCount; result.Contracts.RequiredHostPortHash = c.RequiredHostPortHash;
    result.Contracts.LauncherPairingCount = c.LauncherPairingCount; result.Contracts.LauncherPairingHash = c.LauncherPairingHash;
    return result;
}

// Local fixture authoring only; production loading always uses ModuleLifecycle.
// No service is added here: the caller supplies the exact existing load Host.
inline TyeModuleBootstrapV1 ModuleBootstrap(TyeAbiModuleLoadHost& host) {
    return {{sizeof(TyeModuleBootstrapV1), 1, TYE_MODULE_BOOTSTRAP_ID,
        TYE_MODULE_BOOTSTRAP_HASH, TYE_ABI_HOST_SCOPE_MODULE_LOAD,
        TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK, &host},
        TYE_MODULE_ROOT_VERSION, sizeof(TyeModuleRootV15), TYE_MODULE_ROOT_HASH,
        [](void* context, const TyeAbiHostExtensionRequest* request, void* output,
            std::uint32_t bytes, TyeAbiModuleError*) -> std::uint32_t {
            if (!request || request->StructSize != sizeof(*request) ||
                request->InterfaceId != TYE_MODULE_LOAD_SERVICES_ID ||
                request->ContractHash != TYE_MODULE_LOAD_SERVICES_HASH ||
                request->MinimumVersion != 1 || request->MinimumStructSize != sizeof(TyeModuleLoadServicesV1) ||
                request->Scope != TYE_ABI_HOST_SCOPE_MODULE_LOAD ||
                request->Reserved[0] || request->Reserved[1] || !output || bytes < sizeof(TyeModuleLoadServicesV1)) return 0;
            const TyeModuleLoadServicesV1 table{{sizeof(table), 1, TYE_MODULE_LOAD_SERVICES_ID,
                TYE_MODULE_LOAD_SERVICES_HASH, TYE_ABI_HOST_SCOPE_MODULE_LOAD,
                TYE_PROTOCOL_LIFETIME_GENERATION, context}, static_cast<const TyeAbiModuleLoadHost*>(context)};
            std::memcpy(output, &table, sizeof(table)); return 1;
        }};
}

inline abi::ModuleManifestAuthorV10 ModuleManifestInput(const TyeModuleRootV15& root,
    std::string binary, std::uint32_t generationPolicy = 0) {
    return abi::MakeModuleManifestAuthorV10(root, std::move(binary), generationPolicy);
}
}
#endif
