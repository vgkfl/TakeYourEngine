#ifndef TYE_CORE_MODULE_MANAGER_CONTROL_MODULE_MANAGER_HPP
#define TYE_CORE_MODULE_MANAGER_CONTROL_MODULE_MANAGER_HPP

// Internal kernel contract. This header is never installed for modules.

#include <cstdint>
#include <atomic>
#include <filesystem>
#include <memory>
#include <limits>
#include <span>
#include <string>
#include <utility>
#include <vector>
#include <unordered_map>

#include <ModuleManager/include/Support/tye/module/Capability.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleDescriptor.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleLoadRequest.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManifest.hpp>

#include <common/include/coreOnly/tye/common/EventLog.hpp>
#include <common/include/coreOnly/tye/common/GenerationalSlotMap.hpp>
#include <common/include/coreOnly/tye/common/PublicationVisibility.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceHostApiProvider.hpp>
#include <ModuleSdk/include/Support/tye/common/Handle.hpp>
#include <ModuleManager/include/coreOnly/tye/module/detail/ModuleRecord.hpp>
#include <ModuleSdk/include/Support/tye/common/Result.hpp>

namespace tye {

namespace service { class ModuleSourcePreparation; }

class BudgetLedger;
struct HostCodeOwnerFactory;
class ModuleManager;
class RuntimeChangeCoordinator;
class ModuleChangeCandidate;
struct ModuleManagerLifetimeGate;

enum class ModuleUnloadState : std::uint8_t {
    Prepared,
    Committed,
    Retired,
    Cancelled,
};

// Stable source-change identity, owned by ModuleManager rather than a watcher.
// A failed request admission may retry this revision without rereading files.
struct ModuleSourceChangeObservation final {
    std::uint64_t Revision = 0;
    bool ReloadRequested = false;
};

class ModuleUnloadCandidate final {
public:
    ModuleUnloadCandidate() noexcept = default;
    ~ModuleUnloadCandidate();
    ModuleUnloadCandidate(const ModuleUnloadCandidate&) = delete;
    ModuleUnloadCandidate& operator=(const ModuleUnloadCandidate&) = delete;
    ModuleUnloadCandidate(ModuleUnloadCandidate&& other) noexcept;
    ModuleUnloadCandidate& operator=(ModuleUnloadCandidate&& other) noexcept;

    [[nodiscard]] bool IsValid() const noexcept {
        return _lifetimeGate != nullptr && _retirementToken != 0 &&
               _state != nullptr && _status != nullptr &&
               _status->load(std::memory_order_acquire) ==
                   ModuleUnloadState::Prepared &&
               _owner.IsValid() && _preflightGeneration != 0;
    }
    [[nodiscard]] ModuleGenerationOwner Owner() const noexcept {
        return _owner;
    }
    [[nodiscard]] std::uint64_t PreflightGeneration() const noexcept {
        return _preflightGeneration;
    }
    [[nodiscard]] std::uint64_t CapabilityRevision() const noexcept {
        return _capabilityRevision;
    }
    [[nodiscard]] ModuleUnloadState State() const noexcept {
        return _status == nullptr
                   ? ModuleUnloadState::Cancelled
                   : _status->load(std::memory_order_acquire);
    }

private:
    friend class ModuleManager;
    std::shared_ptr<ModuleManagerLifetimeGate> _lifetimeGate;
    std::uint64_t _retirementToken = 0;
    ModuleGenerationOwner _owner;
    std::uint64_t _preflightGeneration = 0;
    std::uint64_t _capabilityRevision = 0;
    std::shared_ptr<std::atomic<ModuleUnloadState>> _status;
    std::shared_ptr<void> _state;
};

enum class ModuleChangeState : std::uint8_t {
    Prepared,
    Committed,
    Cancelled,
    Superseded,
    Retired,
};

// The public candidate API continues to return bool from CommitReload().
// RuntimeControl uses this internal reason to distinguish a transient
// resource-lock contention from a broken publication baseline.
enum class ModuleReloadCommitStatus : std::uint8_t {
    Committed,
    Busy,
    Invalid,
};

enum class ModuleGenerationResidenceState : std::uint8_t {
    Candidate,
    Preferred,
    Retiring,
};

struct ModuleGenerationResidence final {
    ModuleGenerationOwner Owner;
    ModuleGenerationResidenceState State =
        ModuleGenerationResidenceState::Candidate;
    ModuleGenerationPolicy Policy = ModuleGenerationPolicy::MultiGeneration;
    std::uint64_t BuildId = 0;
    std::size_t StrongReferences = 0;
    std::size_t ExternalLeases = 0;
};

struct ModuleDiagnosticRecord final {
    ModuleHandle Handle;
    std::string Name;
    CodeOwnerKind OwnerKind = CodeOwnerKind::RuntimeModule;
    ModuleState State = ModuleState::Loading;
    ModuleGenerationOwner Preferred;
    std::string DescriptorId;
    std::string DescriptorVersion;
    ModuleKind Kind = ModuleKind::Ordinary;
    ModuleGenerationPolicy GenerationPolicy =
        ModuleGenerationPolicy::MultiGeneration;
    std::vector<ModuleGenerationResidence> Residents;
};

// Process cleanup slots outlive individual ModuleManagers. Slot identity disambiguates
// equal manager-local ModuleHandles; these are not active module publications.
enum class ModuleCleanupPhase : std::uint8_t {
    Loaded, Destroy, Resources, LibraryClose, ShadowRemoval, Quarantined,
};

struct ModuleCleanupDiagnosticRecord final {
    std::size_t Slot = 0;
    std::uint64_t SlotGeneration = 0;
    ModuleGenerationOwner Owner;
    ModuleCleanupPhase LastPhase = ModuleCleanupPhase::Loaded;
    std::uint32_t ResourceBlocker = 0;
    bool Retained = false;
    bool Claimed = false;
    std::uint64_t EstimatedBytes = 0;
    std::uint64_t CoveredEstimatedBytes = 0;
    std::uint64_t UncoveredEstimatedBytes = 0;
    std::uint64_t OpaqueAdmissionBytes = 0;
    bool ExternalBytesUnknown = true;
};

struct ModuleCleanupDiagnosticSnapshot final {
    std::size_t Capacity = 0;
    std::size_t Reserved = 0;
    std::size_t Retained = 0;
    std::size_t Burned = 0;
    std::size_t CapacityFailures = 0;
    std::vector<ModuleCleanupDiagnosticRecord> Entries;
};

struct ModuleManagerDiagnosticSnapshot final {
    std::uint64_t CapabilityRevision = 0;
    bool Complete = true;
    std::vector<ModuleDiagnosticRecord> Modules;
    ModuleCleanupDiagnosticSnapshot ProcessCleanup;
};

namespace module_manager_test {
bool SeedCapabilityRevisionForTest(ModuleManager&, std::uint64_t);

enum class LifecycleIdentity : std::uint8_t;
bool SetNextLifecycleIdentityForTest(ModuleManager& manager, ModuleHandle module,
                                     LifecycleIdentity kind, std::uint64_t next) noexcept;

ModuleReloadCommitStatus LastReloadCommitStatus(
    const ModuleChangeCandidate& candidate) noexcept;
bool SetNextCodeGenerationForTest(
    ModuleManager& manager,
    ModuleHandle module,
    std::uint64_t nextGeneration) noexcept;
std::shared_ptr<const void> RetainInstalledGenerationForTesting(
    const ModuleManager& manager,
    ModuleHandle module);

}  // namespace module_manager_test

class ModuleChangeCandidate final {
public:
    ModuleChangeCandidate() noexcept = default;
    ~ModuleChangeCandidate();

    ModuleChangeCandidate(const ModuleChangeCandidate&) = delete;
    ModuleChangeCandidate& operator=(const ModuleChangeCandidate&) = delete;
    ModuleChangeCandidate(ModuleChangeCandidate&& other) noexcept;
    ModuleChangeCandidate& operator=(ModuleChangeCandidate&& other) noexcept;

    [[nodiscard]] bool IsValid() const noexcept {
        return _lifetimeGate != nullptr && _retirementToken != 0 &&
               _state != nullptr &&
               State() == ModuleChangeState::Prepared &&
               _candidate.IsValid() && _descriptor != nullptr &&
               static_cast<bool>(_codeLifetime);
    }
    [[nodiscard]] ModuleChangeState State() const noexcept {
        return _status == nullptr
                   ? ModuleChangeState::Cancelled
                   : _status->load(std::memory_order_acquire);
    }
    [[nodiscard]] ModuleHandle Module() const noexcept { return _module; }
    [[nodiscard]] ModuleGenerationOwner PreviousOwner() const noexcept {
        return _previous;
    }
    [[nodiscard]] ModuleGenerationOwner CandidateOwner() const noexcept {
        return _candidate;
    }
    [[nodiscard]] std::uint64_t RequestGeneration() const noexcept {
        return _requestGeneration;
    }
    [[nodiscard]] std::uint64_t CapabilityRevision() const noexcept {
        return _capabilityRevision;
    }
    [[nodiscard]] const ModuleDescriptorSnapshot& Descriptor() const noexcept;
    [[nodiscard]] const abi::ResourceHostApi& ResourceHost() const noexcept {
        return _resources;
    }
    [[nodiscard]] const std::shared_ptr<const void>& CodeLifetime() const noexcept {
        return _codeLifetime;
    }
    [[nodiscard]] const std::shared_ptr<const service::ModuleSourcePreparation>& SourcePreparation() const noexcept {
        return _source;
    }
    [[nodiscard]] bool RequiresInstanceStateMigration() const noexcept {
        return _requiresInstanceStateMigration;
    }

private:
    friend class ModuleManager;
    friend class RuntimeChangeCoordinator;
    friend ModuleReloadCommitStatus module_manager_test::LastReloadCommitStatus(
        const ModuleChangeCandidate& candidate) noexcept;

    std::shared_ptr<ModuleManagerLifetimeGate> _lifetimeGate;
    std::uint64_t _retirementToken = 0;
    ModuleHandle _module;
    ModuleGenerationOwner _previous;
    ModuleGenerationOwner _candidate;
    std::uint64_t _requestGeneration = 0;
    std::uint64_t _capabilityRevision = 0;
    abi::ResourceHostApi _resources;
    std::shared_ptr<const void> _codeLifetime;
    std::shared_ptr<const service::ModuleSourcePreparation> _source;
    std::shared_ptr<const ModuleDescriptorSnapshot> _descriptor;
    std::shared_ptr<std::atomic<ModuleChangeState>> _status;
    std::shared_ptr<void> _state;
    bool _requiresInstanceStateMigration = false;
    ModuleReloadCommitStatus _lastCommitStatus =
        ModuleReloadCommitStatus::Invalid;
};

class ModuleLease final {
public:
    ModuleLease() noexcept = default;
    ~ModuleLease() = default;

    ModuleLease(const ModuleLease&) = delete;
    ModuleLease& operator=(const ModuleLease&) = delete;
    ModuleLease(ModuleLease&&) noexcept = default;
    ModuleLease& operator=(ModuleLease&&) noexcept = default;

    [[nodiscard]] explicit operator bool() const noexcept {
        return static_cast<bool>(_lifetime);
    }

    template <typename T>
    [[nodiscard]] const T* Interface() const noexcept {
        return static_cast<const T*>(_interface);
    }

    [[nodiscard]] void* Instance() const noexcept { return _instance; }
    [[nodiscard]] ModuleHandle Module() const noexcept { return _module; }
    [[nodiscard]] std::uint64_t BuildId() const noexcept { return _buildId; }
    [[nodiscard]] std::uint64_t CodeGeneration() const noexcept {
        return _codeGeneration;
    }

private:
    friend class ModuleManager;

    ModuleLease(
        std::shared_ptr<const void> lifetime,
        const void* interface,
        void* instance,
        ModuleHandle module,
        std::uint64_t buildId,
        std::uint64_t codeGeneration) noexcept
        : _lifetime(std::move(lifetime)),
          _interface(interface),
          _instance(instance),
          _module(module),
          _buildId(buildId),
          _codeGeneration(codeGeneration) {}

    std::shared_ptr<const void> _lifetime;
    const void* _interface = nullptr;
    void* _instance = nullptr;
    ModuleHandle _module;
    std::uint64_t _buildId = 0;
    std::uint64_t _codeGeneration = 0;
};

using ModuleGenerationLease = ModuleLease;

class ModuleDefinitionLease final {
public:
    ModuleDefinitionLease() noexcept = default;

    ModuleDefinitionLease(const ModuleDefinitionLease&) = delete;
    ModuleDefinitionLease& operator=(const ModuleDefinitionLease&) = delete;
    ModuleDefinitionLease(ModuleDefinitionLease&&) noexcept = default;
    ModuleDefinitionLease& operator=(ModuleDefinitionLease&&) noexcept = default;

    [[nodiscard]] explicit operator bool() const noexcept {
        return _owner.IsValid() && static_cast<bool>(_codeLifetime);
    }
    [[nodiscard]] ModuleGenerationOwner Owner() const noexcept {
        return _owner;
    }
    [[nodiscard]] const ModuleDescriptorSnapshot& Descriptor() const noexcept;
    [[nodiscard]] const abi::ResourceHostApi& ResourceHost() const noexcept {
        return _resources;
    }
    [[nodiscard]] const std::shared_ptr<const void>& CodeLifetime() const noexcept {
        return _codeLifetime;
    }
    [[nodiscard]] const std::shared_ptr<const service::ModuleSourcePreparation>& SourcePreparation() const noexcept {
        return _source;
    }

private:
    friend class ModuleManager;

    ModuleGenerationOwner _owner;
    std::shared_ptr<const ModuleDescriptorSnapshot> _descriptor;
    abi::ResourceHostApi _resources;
    std::shared_ptr<const void> _codeLifetime;
    std::shared_ptr<const service::ModuleSourcePreparation> _source;
};

class ModuleManager {
public:
    static constexpr const char* TyeStableTypeName =
        "tye.core.module_manager";

    explicit ModuleManager(EventLog& events, BudgetLedger* budget = nullptr,
        std::span<const HostInterfaceContract> interfaces = {});
    ~ModuleManager();

    ModuleManager(const ModuleManager&) = delete;
    ModuleManager& operator=(const ModuleManager&) = delete;
    ModuleManager(ModuleManager&&) = delete;
    ModuleManager& operator=(ModuleManager&&) = delete;

    void BindResourceManager(ResourceHostApiProvider& resources) noexcept;
    Result<void> BindSourceBudgetOwner(std::shared_ptr<BudgetLedger> budget);
    Result<void> BindImplementationOwner(
        std::shared_ptr<const void> implementationCode, const HostCodeOwnerFactory& owners);
    void BindLifecycleRetirementWake(
        void* context,
        void (*notify)(void*) noexcept) noexcept;

    Result<ModuleHandle> LoadDefinitions(ModuleLoadRequest request);
    Result<ModuleGenerationLease> AcquireGeneration(
        ModuleHandle handle) const;
    Result<ModuleGenerationLease> AcquireGeneration(
        ModuleGenerationOwner owner) const;
    Result<ModuleDefinitionLease> AcquireDefinition(
        ModuleHandle handle) const;
    // Internal Resource bridge only. The returned ticket does not retain this
    // manager or the generation; each actual use rechecks lifecycle admission.
    [[nodiscard]] ResourceCodeOwnerTicket ResourceCodeOwner(
        ModuleGenerationOwner owner) const noexcept;
    [[nodiscard]] ResourceCodeOwnerTicket ResourceCodeOwnerForCandidate(
        const ModuleChangeCandidate& candidate) const noexcept;
    [[nodiscard]] CapabilityContext& Capabilities() noexcept {
        return _capabilityContext;
    }
    [[nodiscard]] const CapabilityContext& Capabilities() const noexcept {
        return _capabilityContext;
    }
    [[nodiscard]] std::uint64_t CapabilityRevision() const noexcept;

    template <CapabilityInterface T>
    Result<CapabilityLease<T>> AcquireCapability(
        TypeId capability = static_cast<TypeId>(T::TyeCapabilityId)) const {
        if (capability != static_cast<TypeId>(T::TyeCapabilityId)) {
            return Result<CapabilityLease<T>>::Failure(
                "module.capability_type_mismatch",
                "The requested capability id does not match its interface type.");
        }
        return _capabilityContext.Acquire<T>();
    }
    // Synchronous compatibility facade for control-thread use outside a real
    // Scheduler EpochBoundary. RuntimeControl uses prepare/commit/retire.
    Result<void> UnloadAtEpochBoundary(ModuleHandle handle);
    // Root teardown additionally requires physical retirement. Retry preserves
    // the committed unload and never republishes or repeats module Destroy.
    Result<void> ShutdownModuleAtEpochBoundary(ModuleHandle handle);
    Result<void> PreflightUnload(ModuleHandle handle);
    Result<void> PreflightShutdown(
        std::span<const ModuleHandle> modules) const;
    Result<ModuleUnloadCandidate> PrepareUnload(ModuleHandle handle);
    bool CommitUnloadAtEpochBoundary(ModuleUnloadCandidate& candidate) noexcept;
    void RetireUnload(ModuleUnloadCandidate& candidate) noexcept;
    void CancelUnload(ModuleUnloadCandidate& candidate) noexcept;
    Result<std::size_t> ShutdownAtEpochBoundary();

    Result<void> RequestReload(ModuleHandle handle);
    Result<ModuleChangeCandidate> PrepareReload(ModuleHandle handle);
    Result<void> PreflightReload(ModuleChangeCandidate& candidate);
    Result<std::size_t> MigratePreparedState(
        ModuleChangeCandidate& candidate,
        std::size_t maximumBytes,
        std::size_t maximumTotalBytes = std::numeric_limits<std::size_t>::max());
    [[nodiscard]] bool CommitReload(
        ModuleChangeCandidate& candidate) noexcept;
    bool RetireReload(ModuleChangeCandidate& candidate) noexcept;
    void CancelReload(ModuleChangeCandidate& candidate) noexcept;
    // Releases committed candidates abandoned by their public wrappers. This
    // control-thread drain must execute outside Scheduler EpochBoundary.
    void DrainCommittedRetirements(ModuleHandle onlyModule = {}) noexcept;
    Result<ModuleSourceChangeObservation> PollSourceChange(ModuleHandle handle);
    Result<bool> PollForChanges(ModuleHandle handle);
    std::size_t PollForChanges();

    Result<ModuleLease> Acquire(ModuleHandle handle) const;
    Result<ModuleLease> Acquire(ModuleGenerationOwner owner) const;
    [[nodiscard]] bool IsLoaded(ModuleHandle handle) const;
    [[nodiscard]] bool HasPendingReload(ModuleHandle handle) const;
    [[nodiscard]] std::uint64_t GetBuildId(ModuleHandle handle) const;
    [[nodiscard]] std::uint64_t GetCodeGeneration(ModuleHandle handle) const;
    [[nodiscard]] ModuleGenerationOwner GetPreferredGeneration(
        ModuleHandle handle) const;
    [[nodiscard]] std::vector<ModuleGenerationResidence>
    SnapshotResidentGenerations(ModuleHandle handle) const;
    [[nodiscard]] ModuleManagerDiagnosticSnapshot DiagnosticSnapshot() const;
    [[nodiscard]] static ModuleCleanupDiagnosticSnapshot ProcessCleanupDiagnosticSnapshot();
    [[nodiscard]] std::filesystem::path GetSourceLibrary(
        ModuleHandle handle) const;
    [[nodiscard]] Result<bool> PreferredSourceChanged(ModuleGenerationOwner owner) const;
    Result<ModuleManifest> GetInstalledManifest(
        ModuleHandle handle) const;

    Result<ModuleHandle> RegisterModule(
        std::string name,
        std::uint64_t codeGeneration = 1);
    Result<ModuleHandle> RegisterHostGeneration(
        std::string name,
        std::uint64_t codeGeneration = 1);
    Result<ModuleHandle> RegisterProjectRuntimeGeneration(
        std::string projectId,
        std::uint64_t codeGeneration = 1);

    [[nodiscard]] bool IsActive(ModuleHandle handle) const noexcept;
    [[nodiscard]] const Module* Get(ModuleHandle handle) const noexcept;
    [[nodiscard]] Module* Get(ModuleHandle handle) noexcept;

    Result<void> InstallDescriptor(
        ModuleHandle handle,
        ModuleDescriptorSnapshot descriptor);
    Result<void> ReplaceDescriptorAtEpochBoundary(
        ModuleHandle handle,
        ModuleDescriptorSnapshot descriptor,
        std::uint64_t codeGeneration);
    Result<void> ValidateReplacementDescriptor(
        ModuleHandle handle,
        const ModuleDescriptorSnapshot& descriptor) const;
    [[nodiscard]] const ModuleDescriptorSnapshot* GetDescriptor(
        ModuleHandle handle) const noexcept;
    [[nodiscard]] ModuleHandle FindById(
        const std::string& moduleId) const noexcept;
    [[nodiscard]] std::vector<ModuleHandle> GetDependents(
        ModuleHandle handle) const;
    Result<void> BeginUnload(ModuleHandle handle);
    Result<void> CancelUnload(ModuleHandle handle);
    Result<void> InvalidateAtEpochBoundary(ModuleHandle handle);

private:
    friend class RuntimeChangeCoordinator;
    friend bool module_manager_test::SeedCapabilityRevisionForTest(ModuleManager&, std::uint64_t);
    friend bool module_manager_test::SetNextLifecycleIdentityForTest(
        ModuleManager&, ModuleHandle, module_manager_test::LifecycleIdentity,
        std::uint64_t) noexcept;
    friend bool module_manager_test::SetNextCodeGenerationForTest(
        ModuleManager& manager,
        ModuleHandle module,
        std::uint64_t nextGeneration) noexcept;
    friend std::shared_ptr<const void>
    module_manager_test::RetainInstalledGenerationForTesting(
        const ModuleManager& manager,
        ModuleHandle module);

    struct CapabilitySlot final {
        ModuleHandle Owner;
        std::uint64_t CodeGeneration = 0;
        std::uint32_t Version = 0;
        std::uint32_t InterfaceSize = 0;
        std::uint64_t ContractHash = 0;
        const void* Interface = nullptr;
        std::uint64_t ContractRevision = 0;
    };

    struct CapabilityRegistrySnapshot final {
        std::uint64_t Revision = 0;
        std::unordered_map<TypeId, CapabilitySlot> Slots;
    };

    struct Lifecycle;

    Result<ModuleHandle> RegisterCodeOwner(
        std::string name,
        CodeOwnerKind kind,
        std::uint64_t codeGeneration);
    Result<std::shared_ptr<const void>> RetainInstalledGeneration(
        ModuleHandle handle) const;
    Result<CapabilityLeaseData> AcquireCapabilityData(
        const CapabilityRequirement& requirement) const;
    Result<CapabilityLeaseData> AcquireCapabilityDataForOwner(
        const CapabilityRequirement& requirement,
        ModuleGenerationOwner owner) const;
    Result<std::shared_ptr<const CapabilityRegistrySnapshot>>
    BuildCapabilitySnapshot(
        ModuleHandle owner,
        std::uint64_t codeGeneration,
        const ModuleDescriptorSnapshot& descriptor) const;
    Result<std::shared_ptr<const CapabilityRegistrySnapshot>>
    BuildCapabilityRemovalSnapshot(ModuleHandle owner) const;
    void PublishCapabilitySnapshot(
        std::shared_ptr<const CapabilityRegistrySnapshot> snapshot) noexcept;
    std::shared_ptr<const CapabilityRegistrySnapshot>
    ExchangeCapabilitySnapshot(
        std::shared_ptr<const CapabilityRegistrySnapshot> snapshot) noexcept;
    Result<abi::ResourceHostApi> GetInstalledResourceHostApi(
        ModuleHandle handle) const;
    void PublishReplacementDescriptorAtEpochBoundary(
        ModuleHandle handle,
        ModuleDescriptorSnapshot descriptor,
        std::uint64_t codeGeneration,
        std::shared_ptr<const CapabilityRegistrySnapshot> capabilities) noexcept;
    void BindPublicationVisibilityGate(
        std::shared_ptr<PublicationVisibilityGate> gate) noexcept {
        _publicationVisibility = std::move(gate);
    }

    EventLog& _events;
    const std::vector<HostInterfaceContract> _hostInterfaces;
    std::shared_ptr<BudgetLedger> _sourceBudgetOwner;
    std::shared_ptr<const void> _implementationCode;
    const HostCodeOwnerFactory* _implementationOwners = nullptr;
    Result<void> ApplyHostAsyncSupport(ModuleDescriptorSnapshot&) const;
    Result<BudgetReservation> ReserveLifecycleScratch(std::uint64_t bytes) const;
    GenerationalSlotMap<Module, ModuleHandle> _modules;
    std::unique_ptr<Lifecycle> _lifecycle;
    std::shared_ptr<ModuleManagerLifetimeGate> _lifetimeGate;
    std::shared_ptr<const CapabilityRegistrySnapshot> _capabilitySnapshot;
    std::shared_ptr<const void> _capabilityLifetime;
    CapabilityContext _capabilityContext;
    std::shared_ptr<PublicationVisibilityGate> _publicationVisibility;
    std::atomic<bool> _leaseGateOpen{true};
    std::uint64_t _nextUnloadPreflightGeneration = 1;
};

}  // namespace tye

#endif  // TYE_CORE_MODULE_MANAGER_CONTROL_MODULE_MANAGER_HPP
