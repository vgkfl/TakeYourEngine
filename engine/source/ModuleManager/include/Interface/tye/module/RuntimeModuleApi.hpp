#ifndef TYE_CORE_MODULE_MANAGER_BASE_RUNTIME_MODULE_API_HPP
#define TYE_CORE_MODULE_MANAGER_BASE_RUNTIME_MODULE_API_HPP

// Public ModuleManager contract, aggregated by TYE::ModuleSdk.

#include <cstddef>
#include <cstdint>

#include <ModuleSdk/include/Support/tye/common/Handle.hpp>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>
#include <ModuleManager/include/Interface/tye/module/RuntimeModuleHostApi.hpp>
#include <ModuleManager/include/Interface/tye/module/ModuleProtocolCApi.h>
#include <ModuleManager/include/Interface/tye/module/ExecutionLocationCApi.h>

namespace tye {
class ISystemHost;
class CapabilityContext;
}

namespace tye::abi {

inline constexpr TypeId RuntimeModuleInterfaceId =
    MakeTypeId("tye.runtime.module.interface");
inline constexpr std::uint32_t RuntimeModuleInterfaceVersion =
    TYE_RUNTIME_MODULE_INTERFACE_VERSION;

struct StringView {
    const char* Data = nullptr;
    std::size_t Size = 0;
};

enum class RuntimeModuleKind : std::uint8_t {
    Core,
    Launcher,
    Ordinary,
};

enum DataTypeFlags : std::uint32_t {
    DataTypeNone = 0,
    DataTypeStandardLayout = 1u << 0u,
    DataTypeTriviallyCopyable = 1u << 1u,
    DataTypeTriviallyDestructible = 1u << 2u,
};

struct FieldDescriptor {
    StringView Name;
    TypeId Type = 0;
    std::uint32_t Offset = 0;
    std::uint32_t Size = 0;
    std::uint32_t ArrayExtent = 0;
};

struct DataTypeDescriptor {
    TypeId Type = 0;
    StringView Name;
    std::uint32_t SchemaVersion = 0;
    std::uint32_t Size = 0;
    std::uint32_t Alignment = 0;
    std::uint32_t Flags = DataTypeNone;
    std::uint64_t LayoutHash = 0;
    const FieldDescriptor* Fields = nullptr;
    std::uint32_t FieldCount = 0;
};

enum class ObjectConstructionKind : std::uint8_t {
    Default,
    HostInjected,
    ProjectFactory,
};

struct QuiesceTransactionHandle {
    std::uint64_t Id = 0;
    std::uint64_t Generation = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Id != 0 && Generation != 0;
    }

    friend constexpr bool operator==(
        const QuiesceTransactionHandle&,
        const QuiesceTransactionHandle&) = default;
};
[[nodiscard]] constexpr TyeAbiOpaqueHandle QuiesceHandleToWire(QuiesceTransactionHandle value)noexcept{
    return {static_cast<std::uint32_t>(value.Id),static_cast<std::uint32_t>(value.Generation),value.Id};
}
[[nodiscard]] constexpr QuiesceTransactionHandle QuiesceHandleFromWire(TyeAbiOpaqueHandle value)noexcept{
    return {value.Provider,(static_cast<std::uint64_t>(value.Generation)<<32u)|value.Index};
}

enum class ObjectQuiesceReason : std::uint32_t {
    Reload = 1,
    ScopedReload = 2,
    WorldDestroy = 3,
    Uninstall = 4,
    Stop = 5,
};

struct ObjectQuiesceContext {
    std::uint32_t StructSize = 0;
    ObjectQuiesceReason Reason = ObjectQuiesceReason::Reload;
    QuiesceTransactionHandle Transaction;
    ModuleGenerationOwner Owner;
    WorldHandle World;
    std::uint64_t Reserved[2]{};
};

struct ObjectHostContext {
    std::uint32_t StructSize = 0;
    std::uint32_t Reserved = 0;
    ModuleHandle Owner;
    std::uint64_t CodeGeneration = 0;
    WorldHandle World;
    ResourceHostApi Resources;
    ControlAccessHostApi Controls;
    HostPortHostApi Ports;
    const LauncherBindingContext* LauncherBinding = nullptr;
    DiagnosticHostApi Diagnostics;
    // Borrowed for the object's host lifetime. Acquired capability leases
    // follow the existing provider-generation retirement protocol.
    tye::CapabilityContext* Capabilities = nullptr;
};

using ConstructObjectFunction = std::uint32_t (*)(
    void* storage,
    std::size_t storageSize,
    ModuleError* outError) noexcept;
using ConstructHostObjectFunction = std::uint32_t (*)(
    void* storage,
    std::size_t storageSize,
    const ObjectHostContext* host,
    ModuleError* outError) noexcept;
// Destroy must synchronously stop and join every thread owned by the object.
// After it returns, no object code may execute and no saved host API may be
// used. Quiesce stops production of new work but does not replace this join.
using DestroyObjectFunction = void (*)(void* storage) noexcept;

using ObjectStateWriter = StateWriter;
using ObjectStateReader = StateReader;

using CaptureObjectStateFunction = std::uint32_t (*)(
    const void* storage,
    ObjectStateWriter* writer,
    ModuleError* outError) noexcept;
using RestoreObjectStateFunction = std::uint32_t (*)(
    void* storage,
    const ObjectStateReader* reader,
    ModuleError* outError) noexcept;

struct ControlBindContext {
    std::uint32_t StructSize = 0;
    std::uint32_t Reserved = 0;
    WorldHandle World;
    ObjectScope Scope = ObjectScope::World;
    std::uint8_t Reserved0 = 0;
    std::uint16_t Reserved1 = 0;
    ControlAccessHostApi Controls;
};

using BindControlFunction = std::uint32_t (*)(
    void* storage,
    const ControlBindContext* context,
    ModuleError* outError) noexcept;
using GetSystemHostFunction = ISystemHost* (*)(void* storage) noexcept;
using PrepareObjectQuiesceFunction = std::uint32_t (*)(
    void* storage,
    const ObjectQuiesceContext* context,
    ModuleError* outError) noexcept;
using FinishObjectQuiesceFunction = std::uint32_t (*)(
    void* storage,
    QuiesceTransactionHandle transaction,
    ModuleError* outError) noexcept;

struct ControlDescriptor {
    TypeId Type = 0;
    StringView Name;
    ObjectConstructionKind Construction = ObjectConstructionKind::Default;
    ObjectScope Scope = ObjectScope::World;
    std::uint8_t AllowedAccess = ControlAccessNone;
    std::uint8_t Reserved0 = 0;
    std::uint16_t Reserved1 = 0;
    std::uint32_t Size = 0;
    std::uint32_t Alignment = 0;
    std::uint32_t InterfaceVersion = 0;
    std::uint32_t InterfaceSize = 0;
    std::uint64_t ContractHash = 0;
    const void* Interface = nullptr;
    ConstructObjectFunction Construct = nullptr;
    ConstructHostObjectFunction ConstructWithHost = nullptr;
    DestroyObjectFunction Destroy = nullptr;
    BindControlFunction BindControl = nullptr;
    GetSystemHostFunction GetSystemHost = nullptr;
    PrepareObjectQuiesceFunction PrepareQuiesce = nullptr;
    FinishObjectQuiesceFunction CommitQuiesce = nullptr;
    FinishObjectQuiesceFunction AbortQuiesce = nullptr;
    CaptureObjectStateFunction CaptureState = nullptr;
    RestoreObjectStateFunction RestoreState = nullptr;
    TyeObjectLifecycleV2 CAbiLifecycle{};
    std::uint32_t PlanRole = TYE_PLAN_ROLE_NONE;
    std::uint32_t (TYE_ABI_CALL *GetPlanSource)(
        void*, TyeObjectPlanSourceV1*, TyeAbiModuleError*) = nullptr;
    std::uint64_t ExecutionLocationRole = 0;
    std::uint32_t (TYE_ABI_CALL *GetLocationPlanSource)(
        void*, TyeLocationPlanSourceV1*, TyeAbiModuleError*) = nullptr;
};

using SystemBindContext = ControlBindContext;

using SystemStateWriter = ObjectStateWriter;
using SystemStateReader = ObjectStateReader;

using BindSystemFunction = std::uint32_t (*)(
    void* storage,
    const SystemBindContext* context,
    ModuleError* outError) noexcept;
using PrepareSystemQuiesceFunction = PrepareObjectQuiesceFunction;
using FinishSystemQuiesceFunction = FinishObjectQuiesceFunction;
using CaptureSystemStateFunction = CaptureObjectStateFunction;
using RestoreSystemStateFunction = RestoreObjectStateFunction;

struct SystemDescriptor {
    TypeId Type = 0;
    StringView Name;
    ObjectConstructionKind Construction = ObjectConstructionKind::Default;
    std::uint8_t Reserved0 = 0;
    std::uint16_t Reserved1 = 0;
    std::uint32_t Size = 0;
    std::uint32_t Alignment = 0;
    std::uint64_t ContractHash = 0;
    ConstructObjectFunction Construct = nullptr;
    ConstructHostObjectFunction ConstructWithHost = nullptr;
    DestroyObjectFunction Destroy = nullptr;
    BindSystemFunction BindWorld = nullptr;
    GetSystemHostFunction GetSystemHost = nullptr;
    PrepareSystemQuiesceFunction PrepareQuiesce = nullptr;
    FinishSystemQuiesceFunction CommitQuiesce = nullptr;
    FinishSystemQuiesceFunction AbortQuiesce = nullptr;
    CaptureSystemStateFunction CaptureState = nullptr;
    RestoreSystemStateFunction RestoreState = nullptr;
    TyeObjectLifecycleV2 CAbiLifecycle{};
    std::uint32_t PlanRole = TYE_PLAN_ROLE_PLAN;
    std::uint32_t (TYE_ABI_CALL *GetPlanSource)(
        void*, TyeObjectPlanSourceV1*, TyeAbiModuleError*) = nullptr;
    std::uint64_t ExecutionLocationRole = 0;
    std::uint32_t (TYE_ABI_CALL *GetLocationPlanSource)(
        void*, TyeLocationPlanSourceV1*, TyeAbiModuleError*) = nullptr;
};

enum class HostPortMultiplicity : std::uint8_t {
    Single,
    Multiple,
};

struct HostPortDescriptor {
    TypeId Port = 0;
    StringView Name;
    TypeId ProviderObject = 0;
    ObjectScope Scope = ObjectScope::World;
    HostPortMultiplicity Multiplicity = HostPortMultiplicity::Single;
    std::uint16_t Reserved0 = 0;
    std::uint32_t ContractVersion = 0;
    std::uint32_t CommandFormatVersion = 0;
    std::uint64_t ContractHash = 0;
    std::uint64_t CommandFormatHash = 0;
};

struct HostPortRequirementDescriptor {
    TypeId Port = 0;
    StringView Name;
    TypeId ConsumerObject = 0;
    ObjectScope Scope = ObjectScope::World;
    LauncherBindingPolicy Policy = LauncherBindingPolicy::Required;
    std::uint16_t Reserved0 = 0;
    std::uint32_t ContractVersion = 0;
    std::uint32_t CommandFormatVersion = 0;
    std::uint64_t ContractHash = 0;
    std::uint64_t CommandFormatHash = 0;
};

enum class LauncherExecutionKind : std::uint8_t {
    InProcess,
};

struct LauncherDescriptor {
    TypeId Launcher = 0;
    TypeId Control = 0;
    StringView Name;
    std::uint32_t DescriptorVersion = 0;
    std::uint32_t BindingContractVersion = 0;
    std::uint64_t DescriptorHash = 0;
    std::uint64_t BindingContractHash = 0;
    TypeId RequiredPort = 0;
    LauncherExecutionKind Execution = LauncherExecutionKind::InProcess;
    LauncherActivation Activation = LauncherActivation::OnDemand;
    ObjectConstructionKind Construction = ObjectConstructionKind::Default;
    std::uint8_t Reserved0 = 0;
    std::uint32_t Size = 0;
    std::uint32_t Alignment = 0;
    ConstructObjectFunction Construct = nullptr;
    ConstructHostObjectFunction ConstructWithHost = nullptr;
    DestroyObjectFunction Destroy = nullptr;
    GetSystemHostFunction GetSystemHost = nullptr;
    PrepareObjectQuiesceFunction PrepareQuiesce = nullptr;
    FinishObjectQuiesceFunction CommitQuiesce = nullptr;
    FinishObjectQuiesceFunction AbortQuiesce = nullptr;
    CaptureObjectStateFunction CaptureState = nullptr;
    RestoreObjectStateFunction RestoreState = nullptr;
    TyeObjectLifecycleV2 CAbiLifecycle{};
    std::uint32_t PlanRole = TYE_PLAN_ROLE_PLAN;
    std::uint32_t (TYE_ABI_CALL *GetPlanSource)(
        void*, TyeObjectPlanSourceV1*, TyeAbiModuleError*) = nullptr;
    std::uint64_t ExecutionLocationRole = 0;
    std::uint32_t (TYE_ABI_CALL *GetLocationPlanSource)(
        void*, TyeLocationPlanSourceV1*, TyeAbiModuleError*) = nullptr;
};

struct RuntimeContractSummary {
    std::uint32_t ExportedControlCount = 0;
    std::uint32_t ExportedSystemCount = 0;
    std::uint32_t ExportedHostPortCount = 0;
    std::uint32_t RequiredHostPortCount = 0;
    std::uint32_t LauncherPairingCount = 0;
    std::uint32_t Reserved = 0;
    std::uint64_t ExportedControlHash = 0;
    std::uint64_t ExportedSystemHash = 0;
    std::uint64_t ExportedHostPortHash = 0;
    std::uint64_t RequiredHostPortHash = 0;
    std::uint64_t LauncherPairingHash = 0;
};

struct ResourceLoaderDescriptor {
    TypeId Loader = 0;
    TypeId ResourceType = 0;
    StringView Name;
    std::int32_t Priority = 0;
    // User-defined Loader/ResourceType contract identity, not the C record ABI.
    std::uint64_t ContractHash = 0;
};

struct ModuleDependencyDescriptor {
    StringView ModuleId;
    StringView MinInclusive;
    StringView MaxExclusive;
};

// A capability is a versioned function table exported by a runtime module.
// The pointer remains valid only while the caller holds the module generation
// lease returned by ModuleManager.
struct CapabilityDescriptor {
    TypeId Capability = 0;
    StringView Name;
    std::uint32_t Version = 0;
    std::uint32_t InterfaceSize = 0;
    std::uint64_t ContractHash = 0;
    const void* Interface = nullptr;
};

struct AsyncCapabilityDescriptor {
    std::uint32_t StructSize = 0;
    std::uint32_t SynchronousFallback = 0;
    const StringView* RequiredFeatures = nullptr;
    std::uint32_t RequiredFeatureCount = 0;
    const StringView* OptionalFeatures = nullptr;
    std::uint32_t OptionalFeatureCount = 0;
    std::uint32_t QueueDepth = 0;
    std::uint32_t MaxAdmittedTasks = 0;
    std::uint32_t MaxExecutingTasks = 0;
    std::uint32_t MaxNestedDepth = 0;
    std::uint32_t WorkBudgetBytes = 0;
    std::uint32_t ResultBudgetBytes = 0;
    std::uint64_t Reserved[2]{};
};

struct RuntimeModuleDescriptor {
    std::uint32_t StructSize = 0;
    RuntimeModuleKind Kind = RuntimeModuleKind::Ordinary;
    std::uint8_t Reserved0 = 0;
    std::uint16_t Reserved1 = 0;
    StringView ModuleId;
    StringView DisplayName;
    StringView Version;

    const ModuleDependencyDescriptor* Dependencies = nullptr;
    std::uint32_t DependencyCount = 0;
    const StringView* HostServices = nullptr;
    std::uint32_t HostServiceCount = 0;

    const DataTypeDescriptor* DataTypes = nullptr;
    std::uint32_t DataTypeCount = 0;
    const ControlDescriptor* Controls = nullptr;
    std::uint32_t ControlCount = 0;
    const SystemDescriptor* Systems = nullptr;
    std::uint32_t SystemCount = 0;
    const HostPortDescriptor* HostPorts = nullptr;
    std::uint32_t HostPortCount = 0;
    const HostPortRequirementDescriptor* RequiredHostPorts = nullptr;
    std::uint32_t RequiredHostPortCount = 0;
    const LauncherDescriptor* Launchers = nullptr;
    std::uint32_t LauncherCount = 0;
    const ResourceLoaderDescriptor* ResourceLoaders = nullptr;
    std::uint32_t ResourceLoaderCount = 0;
    const CapabilityDescriptor* Capabilities = nullptr;
    std::uint32_t CapabilityCount = 0;
    AsyncCapabilityDescriptor Async;
    RuntimeContractSummary Contracts;
    std::uint32_t AsyncPresent = 0;
    std::uint32_t PackageRevision = 1;
    // Manifest identity is Host-owned; module descriptors leave this zero.
    std::uint64_t ReservedManifestFingerprint = 0;
    const TyeHostRequestV1* HostRequests = nullptr;
    std::uint32_t HostRequestCount = 0;
    const TyeLocationSourceDeclarationV1* LocationSourceDeclaration = nullptr;
};

constexpr bool IsEmptyAsyncRequirement(const AsyncCapabilityDescriptor& value) noexcept {
    return !value.StructSize && !value.SynchronousFallback &&
        !value.RequiredFeatures && !value.RequiredFeatureCount &&
        !value.OptionalFeatures && !value.OptionalFeatureCount &&
        !value.QueueDepth && !value.MaxAdmittedTasks && !value.MaxExecutingTasks &&
        !value.MaxNestedDepth && !value.WorkBudgetBytes && !value.ResultBudgetBytes &&
        !value.Reserved[0] && !value.Reserved[1];
}

}  // namespace tye::abi

#endif  // TYE_CORE_MODULE_MANAGER_BASE_RUNTIME_MODULE_API_HPP
