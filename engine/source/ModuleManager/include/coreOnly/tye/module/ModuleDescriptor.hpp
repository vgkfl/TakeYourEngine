#ifndef TYE_CORE_MODULE_MANAGER_BASE_MODULE_DESCRIPTOR_HPP
#define TYE_CORE_MODULE_MANAGER_BASE_MODULE_DESCRIPTOR_HPP

// Internal kernel contract. This header is never installed for modules.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleGenerationPolicy.hpp>
#include <ModuleManager/include/coreOnly/tye/module/AsyncCapabilityPolicy.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleKind.hpp>
#include <ModuleManager/include/Interface/tye/module/RuntimeModuleApi.hpp>
#include <ModuleManager/include/Support/tye/module/ModuleManifestIdentity.hpp>

namespace tye {

// Host-owned native snapshots may omit later Quiesce/Capture operations.
// Construct/Bind/Destroy are the factory's actual mandatory call closure.
[[nodiscard]] inline bool IsUsableNativeObjectLifecycle(
    const TyeObjectLifecycleV2& lifecycle) noexcept {
    if (lifecycle.StructSize < sizeof(TyeObjectLifecycleV2) ||
        lifecycle.InterfaceVersion != 2 ||
        lifecycle.ContractHash != TYE_OBJECT_LIFECYCLE_V2_HASH ||
        lifecycle.Construct == nullptr || lifecycle.Destroy == nullptr ||
        lifecycle.Bind == nullptr) return false;
    for (const auto value : lifecycle.Reserved) if (value != 0) return false;
    return true;
}

[[nodiscard]] inline bool IsCompleteNativeObjectLifecycle(
    const TyeObjectLifecycleV2& lifecycle) noexcept {
    return IsUsableNativeObjectLifecycle(lifecycle) &&
        lifecycle.StructSize == sizeof(TyeObjectLifecycleV2) &&
        lifecycle.PrepareQuiesce != nullptr && lifecycle.CommitQuiesce != nullptr &&
        lifecycle.AbortQuiesce != nullptr && lifecycle.Capture != nullptr &&
        lifecycle.Restore != nullptr;
}

struct ModulePlanBudgetState;

struct ObjectPlanBinding final {
    std::uint32_t Role = TYE_PLAN_ROLE_NONE;
    std::uint32_t Kind = 0;
    std::uint64_t ObjectId = 0;
    TyeObjectPlanProtocolV1 Protocol{};
    std::shared_ptr<ModulePlanBudgetState> Budget;
};

struct FieldDescriptorSnapshot {
    std::string Name;
    TypeId Type = 0;
    std::uint32_t Offset = 0;
    std::uint32_t Size = 0;
    std::uint32_t ArrayExtent = 0;
};

struct DataTypeDescriptorSnapshot {
    TypeId Type = 0;
    std::string Name;
    std::uint32_t SchemaVersion = 0;
    std::uint32_t Size = 0;
    std::uint32_t Alignment = 0;
    std::uint32_t Flags = 0;
    std::uint64_t LayoutHash = 0;
    std::vector<FieldDescriptorSnapshot> Fields;
};

struct ControlDescriptorSnapshot {
    TypeId Type = 0;
    std::string Name;
    abi::ObjectConstructionKind Construction = abi::ObjectConstructionKind::Default;
    std::uint32_t Size = 0;
    std::uint32_t Alignment = 0;
    std::uint64_t ContractHash = 0;
    abi::ConstructObjectFunction Construct = nullptr;
    abi::ConstructHostObjectFunction ConstructWithHost = nullptr;
    abi::DestroyObjectFunction Destroy = nullptr;
    abi::BindControlFunction BindControl = nullptr;
    abi::GetSystemHostFunction GetSystemHost = nullptr;
    abi::PrepareObjectQuiesceFunction PrepareQuiesce = nullptr;
    abi::FinishObjectQuiesceFunction CommitQuiesce = nullptr;
    abi::FinishObjectQuiesceFunction AbortQuiesce = nullptr;
    abi::CaptureObjectStateFunction CaptureState = nullptr;
    abi::RestoreObjectStateFunction RestoreState = nullptr;
    TyeObjectLifecycleV2 CAbiLifecycle{};
    ObjectPlanBinding Plan;
    abi::ObjectScope Scope = abi::ObjectScope::World;
    std::uint8_t AllowedAccess = abi::ControlAccessNone;
    std::uint32_t InterfaceVersion = 0;
    std::uint32_t InterfaceSize = 0;
    const void* Interface = nullptr;
};

struct SystemDescriptorSnapshot {
    TypeId Type = 0;
    std::string Name;
    abi::ObjectConstructionKind Construction = abi::ObjectConstructionKind::Default;
    std::uint32_t Size = 0;
    std::uint32_t Alignment = 0;
    std::uint64_t ContractHash = 0;
    abi::ConstructObjectFunction Construct = nullptr;
    abi::ConstructHostObjectFunction ConstructWithHost = nullptr;
    abi::DestroyObjectFunction Destroy = nullptr;
    abi::BindSystemFunction BindWorld = nullptr;
    abi::GetSystemHostFunction GetSystemHost = nullptr;
    abi::PrepareSystemQuiesceFunction PrepareQuiesce = nullptr;
    abi::FinishSystemQuiesceFunction CommitQuiesce = nullptr;
    abi::FinishSystemQuiesceFunction AbortQuiesce = nullptr;
    abi::CaptureSystemStateFunction CaptureState = nullptr;
    abi::RestoreSystemStateFunction RestoreState = nullptr;
    TyeObjectLifecycleV2 CAbiLifecycle{};
    ObjectPlanBinding Plan;
};

struct LauncherDescriptorSnapshot {
    TypeId Launcher = 0;
    TypeId Control = 0;
    std::string Name;
    std::uint32_t DescriptorVersion = 0;
    std::uint32_t BindingContractVersion = 0;
    std::uint64_t DescriptorHash = 0;
    std::uint64_t BindingContractHash = 0;
    TypeId RequiredPort = 0;
    abi::LauncherExecutionKind Execution = abi::LauncherExecutionKind::InProcess;
    abi::LauncherActivation Activation = abi::LauncherActivation::OnDemand;
    abi::ObjectConstructionKind Construction = abi::ObjectConstructionKind::Default;
    std::uint32_t Size = 0;
    std::uint32_t Alignment = 0;
    abi::ConstructObjectFunction Construct = nullptr;
    abi::ConstructHostObjectFunction ConstructWithHost = nullptr;
    abi::DestroyObjectFunction Destroy = nullptr;
    abi::GetSystemHostFunction GetSystemHost = nullptr;
    abi::PrepareObjectQuiesceFunction PrepareQuiesce = nullptr;
    abi::FinishObjectQuiesceFunction CommitQuiesce = nullptr;
    abi::FinishObjectQuiesceFunction AbortQuiesce = nullptr;
    abi::CaptureObjectStateFunction CaptureState = nullptr;
    abi::RestoreObjectStateFunction RestoreState = nullptr;
    TyeObjectLifecycleV2 CAbiLifecycle{};
    ObjectPlanBinding Plan;
};

struct HostPortDescriptorSnapshot {
    TypeId Port = 0;
    std::string Name;
    TypeId ProviderObject = 0;
    abi::ObjectScope Scope = abi::ObjectScope::World;
    abi::HostPortMultiplicity Multiplicity = abi::HostPortMultiplicity::Single;
    std::uint32_t ContractVersion = 0;
    std::uint32_t CommandFormatVersion = 0;
    std::uint64_t ContractHash = 0;
    std::uint64_t CommandFormatHash = 0;
};

struct HostPortRequirementSnapshot {
    TypeId Port = 0;
    std::string Name;
    TypeId ConsumerObject = 0;
    abi::ObjectScope Scope = abi::ObjectScope::World;
    abi::LauncherBindingPolicy Policy = abi::LauncherBindingPolicy::Required;
    std::uint32_t ContractVersion = 0;
    std::uint32_t CommandFormatVersion = 0;
    std::uint64_t ContractHash = 0;
    std::uint64_t CommandFormatHash = 0;
};

struct ResourceLoaderDescriptorSnapshot {
    TypeId Loader = 0;
    TypeId ResourceType = 0;
    std::string Name;
    std::int32_t Priority = 0;
    std::uint64_t ContractHash = 0;
};

struct ModuleDependencySnapshot {
    std::string Id;
    std::string MinInclusive;
    std::string MaxExclusive;

    friend bool operator==(
        const ModuleDependencySnapshot&,
        const ModuleDependencySnapshot&) = default;
};

struct CapabilityDescriptorSnapshot {
    TypeId Capability = 0;
    std::string Name;
    std::uint32_t Version = 0;
    std::uint32_t InterfaceSize = 0;
    std::uint64_t ContractHash = 0;
    const void* Interface = nullptr;
    std::shared_ptr<const std::vector<std::byte>> InterfaceStorage;
};

struct AsyncCapabilitySnapshot final {
    std::vector<abi::HostRequest> HostRequests;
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

    friend bool operator==(
        const AsyncCapabilitySnapshot&,
        const AsyncCapabilitySnapshot&) = default;
};

struct ModuleDescriptorSnapshot {
    // Shared with the actual generation and every copied immutable snapshot.
    // Declared first so the reservation outlives all dynamically stored values.
    std::shared_ptr<const void> MetadataBudgetLifetime;
    std::string Id;
    std::string DisplayName;
    std::string Version;
    ModuleKind Kind = ModuleKind::Ordinary;
    std::vector<ModuleDependencySnapshot> Dependencies;
    std::vector<std::string> HostServices;
    std::vector<DataTypeDescriptorSnapshot> DataTypes;
    std::vector<ControlDescriptorSnapshot> Controls;
    std::vector<SystemDescriptorSnapshot> Systems;
    std::vector<HostPortDescriptorSnapshot> HostPorts;
    std::vector<HostPortRequirementSnapshot> RequiredHostPorts;
    std::vector<LauncherDescriptorSnapshot> Launchers;
    std::vector<ResourceLoaderDescriptorSnapshot> ResourceLoaders;
    std::vector<CapabilityDescriptorSnapshot> Capabilities;
    AsyncCapabilitySnapshot Async;
    abi::RuntimeContractSummary Contracts;
    bool AsyncPresent = false;
    std::vector<TyeModuleProtocolEntryV1> Protocols;
    std::optional<TyePlanDeclarationV1> PlanDeclaration;
    std::optional<abi::LocationManifestV1> Location;
    std::uint64_t PlanPolicyFingerprint = 0;
    ModuleGenerationPolicy GenerationPolicy =
        ModuleGenerationPolicy::MultiGeneration;
};

}  // namespace tye

#endif  // TYE_CORE_MODULE_MANAGER_BASE_MODULE_DESCRIPTOR_HPP
