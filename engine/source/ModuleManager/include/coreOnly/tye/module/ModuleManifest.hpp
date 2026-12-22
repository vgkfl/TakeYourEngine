#ifndef TYE_CORE_MODULE_MANAGER_BASE_MODULE_MANIFEST_HPP
#define TYE_CORE_MODULE_MANAGER_BASE_MODULE_MANIFEST_HPP

// Internal kernel contract. This header is never installed for modules.

#include <filesystem>
#include <string>
#include <optional>
#include <vector>

#include <ModuleManager/include/coreOnly/tye/module/ModuleKind.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleGenerationPolicy.hpp>
#include <ModuleManager/include/coreOnly/tye/module/AsyncCapabilityPolicy.hpp>
#include <ModuleManager/include/Interface/tye/module/RuntimeModuleApi.hpp>
#include <ModuleManager/include/Support/tye/module/ModuleManifestIdentity.hpp>

namespace tye {

struct ModuleDependency {
    std::string Id;
    std::string MinInclusive;
    std::string MaxExclusive;

    friend bool operator==(
        const ModuleDependency&,
        const ModuleDependency&) = default;
};

struct AsyncCapabilityManifest final {
    std::vector<std::string> RequiredFeatures;
    std::vector<std::string> OptionalFeatures;
    bool SynchronousFallback = false;
    std::uint32_t QueueDepth = 0;
    std::uint32_t MaxAdmittedTasks = 0;
    std::uint32_t MaxExecutingTasks = 0;
    std::uint32_t MaxNestedDepth = 0;
    std::uint32_t WorkBudgetBytes = 0;
    std::uint32_t ResultBudgetBytes = 0;
    std::uint32_t PackageRevision = 0;
    std::uint64_t DeclarationHash = 0;
    std::uint64_t ManifestFingerprint = 0;
    std::uint64_t PlanInputFingerprint = 0;
    AsyncCapabilityGrant Grant;
};

struct ModuleManifest {
    std::uint32_t SchemaVersion = 0;
    std::string Id;
    std::string Name;
    std::string Version;
    ModuleKind Kind = ModuleKind::Ordinary;
    ModuleGenerationPolicy GenerationPolicy =
        ModuleGenerationPolicy::MultiGeneration;
    std::string Binary;
    std::string AbiId;
    std::uint32_t AbiVersion = 0;
    std::vector<ModuleDependency> Dependencies;
    std::vector<std::string> HostServices;
    std::vector<std::string> Tags;
    AsyncCapabilityManifest Async;
    bool AsyncPresent = false;
    std::vector<TyeModuleProtocolEntryV1> Protocols;
    std::vector<abi::HostRequest> HostRequests;
    struct ObjectRole {
        std::uint32_t Kind = 0;
        std::uint64_t Id = 0;
        std::uint32_t Role = TYE_PLAN_ROLE_NONE;
    };
    std::vector<ObjectRole> Objects;
    std::optional<TyePlanDeclarationV1> Plan;
    std::optional<abi::LocationManifestV1> Location;
    abi::RuntimeContractSummary Contracts;
    std::filesystem::path ManifestPath;
};

}  // namespace tye

#endif  // TYE_CORE_MODULE_MANAGER_BASE_MODULE_MANIFEST_HPP
