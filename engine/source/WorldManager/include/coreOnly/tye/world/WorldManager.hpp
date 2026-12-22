#ifndef TYE_CORE_WORLD_MANAGER_CONTROL_WORLD_MANAGER_HPP
#define TYE_CORE_WORLD_MANAGER_CONTROL_WORLD_MANAGER_HPP

// Internal kernel contract. This header is never installed for modules.

#include <algorithm>
#include <array>
#include <cstddef>
#include <concepts>
#include <cstdint>
#include <exception>
#include <functional>
#include <limits>
#include <memory>
#include <ModuleSdk/include/Support/tye/common/CheckedIdentity.hpp>
#include <mutex>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <common/include/coreOnly/tye/common/EventLog.hpp>
#include <common/include/coreOnly/tye/common/GenerationalSlotMap.hpp>
#include <common/include/coreOnly/tye/common/PublicationVisibility.hpp>
#include <ModuleSdk/include/Support/tye/common/Handle.hpp>
#include <ModuleSdk/include/Support/tye/common/Result.hpp>
#include <Scheduler/include/Interface/tye/system/ISystemHostProvider.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/SchedulerIntegration.hpp>
#include <Scheduler/include/Interface/tye/system/SystemHost.hpp>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>
#include <WorldManager/include/coreOnly/tye/world/OpaqueContextRequest.hpp>
#include <ModuleManager/include/coreOnly/tye/module/RuntimeModuleDescriptorReader.hpp>
#include <WorldManager/include/coreOnly/tye/world/ValidationMode.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldModuleMode.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldState.hpp>
#include <WorldManager/include/coreOnly/tye/world/StaticSystemHost.hpp>
#include <WorldManager/include/coreOnly/tye/world/World.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldSchedulerScope.hpp>
#include <Executor/include/coreOnly/tye/execution/RuntimePlan.hpp>

namespace tye {
class ResourceConfigurationAuthority;
class BudgetLedger;
class AccessRegistry;
class AccessProviderSession;
class LocationDirectory;

class RuntimeStartupComposer;
class RuntimeChangeCoordinator;
class CapabilityContext;
namespace world_test { struct CandidateStorageAccess; struct LocationStorageAccess; struct StateCaptureStorageAccess; struct QuiesceStorageAccess; }

inline constexpr TypeId WorldRuntimePlanUnitDomain =
    MakeTypeId("tye.scheduler.plan.world");
inline constexpr TypeId StaticRuntimePlanUnitDomain =
    MakeTypeId("tye.scheduler.plan.static_installation");
inline constexpr TypeId StaticRootRuntimePlanUnitDomain =
    MakeTypeId("tye.scheduler.plan.static_root");

enum class WorldQuiescePhase : std::uint8_t {
    Preparing,
    Prepared,
    CommittedRetiring,
    ResidentRetiring,
    Retired,
    Aborted,
};

enum class WorldQuiesceParticipantKind : std::uint8_t {
    Control,
    System,
    Launcher,
};

struct WorldQuiesceBlockerEvidence final {
    WorldQuiesceParticipantKind Kind =
        WorldQuiesceParticipantKind::Control;
    TypeId Type = 0;
    ModuleGenerationOwner Owner;
    AsyncScopeIdentity Scope;
    abi::ModuleError Error;
};

struct WorldQuiesceCommitReport final {
    static constexpr std::size_t MaximumBlockerEvidence = 16;

    std::array<
        WorldQuiesceBlockerEvidence,
        MaximumBlockerEvidence> Blockers{};
    std::size_t BlockerCount = 0;
    std::size_t DroppedBlockers = 0;

    [[nodiscard]] bool HasBlockers() const noexcept {
        return BlockerCount != 0 || DroppedBlockers != 0;
    }
};

struct WorldCommitReport final {
    WorldQuiesceCommitReport Quiesce;
};

class WorldQuiesceTransaction final {
public:
    WorldQuiesceTransaction() noexcept = default;
    ~WorldQuiesceTransaction();

    WorldQuiesceTransaction(const WorldQuiesceTransaction&) = delete;
    WorldQuiesceTransaction& operator=(const WorldQuiesceTransaction&) = delete;
    WorldQuiesceTransaction(WorldQuiesceTransaction&& other) noexcept;
    WorldQuiesceTransaction& operator=(
        WorldQuiesceTransaction&& other) noexcept;

    [[nodiscard]] bool IsValid() const noexcept;
    [[nodiscard]] abi::QuiesceTransactionHandle Handle() const noexcept;
    [[nodiscard]] ModuleGenerationOwner Owner() const noexcept;
    [[nodiscard]] WorldHandle World() const noexcept;
    [[nodiscard]] WorldQuiescePhase Phase() const noexcept;

private:
    friend class WorldManager;
    friend struct world_test::QuiesceStorageAccess;
    struct State;
    explicit WorldQuiesceTransaction(std::shared_ptr<State> state) noexcept
        : _state(std::move(state)) {}

    std::shared_ptr<State> _state;
};

class WorldChangeCandidate final {
public:
    WorldChangeCandidate() noexcept;
    ~WorldChangeCandidate();

    WorldChangeCandidate(const WorldChangeCandidate&) = delete;
    WorldChangeCandidate& operator=(const WorldChangeCandidate&) = delete;
    WorldChangeCandidate(WorldChangeCandidate&&) noexcept;
    WorldChangeCandidate& operator=(WorldChangeCandidate&&) noexcept;

    [[nodiscard]] bool IsValid() const noexcept;
    [[nodiscard]] ModuleGenerationOwner PreviousOwner() const noexcept;
    [[nodiscard]] ModuleGenerationOwner CandidateOwner() const noexcept;

private:
    friend class WorldManager;
    friend struct world_test::CandidateStorageAccess;
    struct State;
    void ResetState() noexcept;
    std::unique_ptr<State> _state;
};

struct WorldModuleBindingDiagnostic final {
    ModuleGenerationOwner Owner;
    bool Static = false;
};

struct WorldLauncherBindingDiagnostic final {
    abi::WorldLauncherBindingView View;
    PlanUnitId LauncherUnit;
    PlanUnitId WorldUnit;
};

struct WorldControlDiagnosticRecord final {
    TypeId Type = 0;
    std::string Name;
    ModuleGenerationOwner Owner;
    SystemHostId Host = 0; // Zero is a live Control without a SystemHost.
};

struct WorldDiagnosticRecord final {
    WorldHandle Handle;
    std::string Name;
    WorldState State = WorldState::Running;
    ValidationMode Validation = ValidationMode::Debug;
    WorldModuleMode ModuleMode = WorldModuleMode::Manual;
    std::uint64_t BindingRevision = 0;
    std::uint64_t CodeRevision = 0;
    SystemHostId RootSystemHost = 0;
    std::vector<TypeId> Controls;
    std::vector<TypeId> Systems;
    std::vector<WorldModuleBindingDiagnostic> Bindings;
    std::vector<WorldLauncherBindingDiagnostic> LauncherBindings;
    std::vector<WorldControlDiagnosticRecord> ControlInstances;
};

struct WorldManagerDiagnosticSnapshot final {
    std::uint64_t PublicationFingerprint = 0;
    bool Complete = true;
    std::vector<WorldDiagnosticRecord> Worlds;
    std::vector<WorldModuleBindingDiagnostic> StaticBindings;
    std::size_t LauncherInstanceCount = 0;
    std::vector<WorldLauncherBindingDiagnostic> LauncherBindings;
};

class WorldManager {
public:
    static constexpr const char* TyeStableTypeName =
        "tye.core.world_manager";
    struct AuthorControlTarget final {
        WorldHandle World;
        TypeId Type=0;
        ModuleGenerationOwner Owner;
        std::uint64_t BindingRevision=0,CodeRevision=0;
        friend bool operator==(const AuthorControlTarget&,const AuthorControlTarget&)=default;
    };
    struct AuthorControlInfo final {
        AuthorControlTarget Target;
        std::uint32_t InterfaceVersion=0,InterfaceSize=0,AllowedAccess=0;
        std::uint64_t ContractHash=0;
        bool Located=false;
    };
    class QuiescedControlView final {
        friend class WorldManager;
        std::shared_ptr<void> Object;
        std::shared_ptr<const void> Metadata;
    public:
        AuthorControlInfo Info;
        const void* Interface=nullptr;
        void* Instance=nullptr;
        abi::QuiesceTransactionHandle Gate;
    };

    class PreparedLocalPairReplacement final {
    public:
        PreparedLocalPairReplacement(
            const PreparedLocalPairReplacement&) = delete;
        PreparedLocalPairReplacement& operator=(
            const PreparedLocalPairReplacement&) = delete;
        ~PreparedLocalPairReplacement() = default;
        [[nodiscard]] WorldHandle TargetWorld() const noexcept {
            return World;
        }

    private:
        friend class WorldManager;
        PreparedLocalPairReplacement() = default;

        WorldHandle World;
        ModuleGenerationOwner PreviousOwner;
        ModuleGenerationOwner CandidateOwner;
        TypeId ControlType = 0;
        TypeId SystemType = 0;
        ISystemHost* CandidateHost = nullptr;
        SystemHostConnectionToken CandidateConnection;
        std::unordered_map<TypeId, ContextEntry> CandidateControls;
        std::unordered_map<TypeId, SystemContextEntry> CandidateSystems;
        std::unordered_map<
            ModuleHandle,
            ModuleGenerationOwner,
            HandleHash<ModuleHandle>> CandidateModules;
        ModuleCodeLifetimeMap CandidateBindingLifetimes;
        std::unordered_map<TypeId, ContextEntry>::node_type RetiredControl;
        std::unordered_map<TypeId, SystemContextEntry>::node_type RetiredSystem;
        decltype(CandidateModules)::node_type RetiredModule;
        ModuleCodeLifetimeMap::node_type RetiredBindingLifetime;
        bool Committed = false;
    };

    struct OwnedStateSnapshot final {
    private:
        friend struct world_test::StateCaptureStorageAccess;
        std::shared_ptr<const void> CaptureStorage;
    public:
        OwnedStateSnapshot() = default;
        OwnedStateSnapshot(const OwnedStateSnapshot&);
        OwnedStateSnapshot& operator=(const OwnedStateSnapshot&);
        OwnedStateSnapshot(OwnedStateSnapshot&&) noexcept = default;
        OwnedStateSnapshot& operator=(OwnedStateSnapshot&&) noexcept;
        struct WorldScope final {
            WorldHandle Handle;
            std::unordered_map<TypeId, std::vector<std::uint8_t>> Controls;
            std::unordered_map<TypeId, std::vector<std::uint8_t>> Systems;
        };

        ModuleGenerationOwner Owner;
        bool HadStaticScope = false;
        std::unordered_map<TypeId, std::vector<std::uint8_t>> StaticControls;
        std::unordered_map<TypeId, std::vector<std::uint8_t>> StaticSystems;
        std::unordered_map<TypeId, std::vector<std::uint8_t>> StaticLaunchers;
        std::vector<WorldScope> Worlds;

    private:
        friend class WorldManager;
        // Non-owning provenance cannot keep retired object storage alive.
        std::weak_ptr<const void> QuiesceSource;
    };

    explicit WorldManager(EventLog& events);
    ~WorldManager();

    // Host setup only, before publication. One directory for every World/session;
    // rebinding cannot reset the canonical namespace while old grants survive.
    // Until process-side cleanup completion is connected, grants must remain
    // inside the HostRoot lifetime. Directory retention is not a DSO exit proof.
    Result<void> BindHostAccessRegistry(std::uint64_t hostIdentity,
        std::shared_ptr<BudgetLedger> budget);
    [[nodiscard]] AccessRegistry* Accesses() noexcept { return _accessRegistry.get(); }
    // Trusted Host root only. EnsureCustody must transfer an external root pin
    // before returning success, and retain World/EventLog/services until drain.
    Result<void> BindLocationObjectHost(std::shared_ptr<LocationDirectory>, std::weak_ptr<void> host,
        bool (*ensureCustody)(const std::shared_ptr<void>&, WorldManager*, LocationDirectory*) noexcept,
        std::size_t capacity = 64, std::shared_ptr<const void> implementationCode = {},
        const HostCodeOwnerFactory* ownerFactory = nullptr);
    Result<void> PrepareLocationObjectShutdown();
    bool HasPendingLocationObjects() const;
    // Internal Host safe point, outside coordinator/transaction locks and
    // module callbacks. Does not close admission or commit prepared work.
    void PumpLocationObjectRetirement() noexcept;
    // Unpublished Host-only observation. Contains no source callbacks, borrowed
    // pointers or executable plan; all source work finishes on the original owner.
    struct LocationSourceObservation {
        ModuleGenerationOwner Owner;
        WorldHandle World;
        std::uint64_t ObjectType = 0, SourceFingerprint = 0, PlanPolicyFingerprint = 0;
        std::uint64_t DeclarationIdentity = 0, ManifestFingerprint = 0;
        std::uint32_t ObjectKind = 0, Source = 0, HostCount = 0, CommandCount = 0;
    };
    Result<LocationSourceObservation> PrepareLocationSource(WorldHandle,
        const service::ModuleSourcePreparation::ObjectRequest&,
        const std::shared_ptr<LocationObjectConstruction>&, abi::ResourceHostApi resources = {});
    Result<std::shared_ptr<ISystemHost>> PrepareLocationPlan(WorldHandle,
        const service::ModuleSourcePreparation::ObjectRequest&,
        const std::shared_ptr<LocationObjectConstruction>&, abi::ResourceHostApi resources = {});
    // Creates one new, unpublished object. No replacement or publication authority.
    Result<std::shared_ptr<ISystemHost>> PrepareLocationCandidate(WorldHandle,
        const service::ModuleSourcePreparation::ObjectRequest&,
        const std::shared_ptr<LocationObjectConstruction>&,
        std::optional<std::vector<std::uint8_t>> state, abi::ResourceHostApi resources = {});
private:
    struct PreparedSourceObject;
    struct SourceRestoreInput {
        bool Enabled;
        const std::vector<std::uint8_t>* Bytes;
        std::size_t OwnedStorageBytes;
    };
    Result<LocationSourceObservation> PrepareLocationSourceImpl(WorldHandle,
        const service::ModuleSourcePreparation::ObjectRequest&,
        const std::shared_ptr<LocationObjectConstruction>&, abi::ResourceHostApi,
        std::shared_ptr<ISystemHost>* executable,
        SourceRestoreInput restore = {false, nullptr, 0},
        bool worldCommands = false, PreparedSourceObject* objectEntry = nullptr,
        std::shared_ptr<void> hostPorts = {}, const abi::LauncherBindingContext* launcherBinding = nullptr,
        std::shared_ptr<const ResourceConfigurationAuthority> configuration = {});
public:
    // Trusted Object factory only; snapshots the exact candidate generation,
    // never another generation's published capability or a module-supplied role.
    Result<std::shared_ptr<AccessProviderSession>> CreateObjectAccessSession(
        ModuleGenerationOwner, WorldHandle, std::shared_ptr<const void> codeLifetime);

    Result<WorldHandle> CreateWorld(
        std::string name,
        ValidationMode validation,
        WorldModuleMode moduleMode = WorldModuleMode::Manual,
        std::vector<WorldCommandPortDependency> commandPortDependencies = {},
        std::unordered_set<TypeId> selectedOptionalCommands = {},std::string_view bindingKey = {},bool transient=false,WorldHandle authorWorld={});
    Result<WorldHandle> CreateStagedWorld(
        std::string name,
        ValidationMode validation,
        std::vector<WorldCommandPortDependency> commandPortDependencies = {},
        std::unordered_set<TypeId> selectedOptionalCommands = {},std::string_view bindingKey = {},bool transient=false,WorldHandle authorWorld={});

    [[nodiscard]] bool IsActive(WorldHandle handle) const noexcept;
    [[nodiscard]] bool IsRunnable(WorldHandle handle) const noexcept;
    [[nodiscard]] SchedulerScopeId ScopeOf(
        WorldHandle handle) const noexcept;
    [[nodiscard]] PlanUnitId PlanUnitOf(
        WorldHandle handle) const noexcept;
    [[nodiscard]] PlanUnitId StaticPlanUnitOf(
        ModuleHandle module) const noexcept;
    [[nodiscard]] PlanUnitId StaticRootPlanUnit() const noexcept;
    [[nodiscard]] ExecutionPlanVersion PlanVersionOf(
        WorldHandle handle) const noexcept;
    [[nodiscard]] std::uint64_t PublicationFingerprint() const noexcept;
    Result<std::shared_ptr<const RuntimePlanUnit>> BuildWorldPlanUnit(
        WorldHandle handle,
        CommandPackage<SchedulerCommand> commands) const;
    Result<std::shared_ptr<const RuntimePlanUnit>> BuildWorldPlanUnit(
        WorldHandle handle) const;
    Result<std::shared_ptr<const RuntimePlanSnapshot>>
    BuildRuntimePlanSnapshot(std::uint64_t minimumGeneration = 1, BudgetLedger* budget = nullptr);
    [[nodiscard]] SchedulerScopeProvider ScopeProvider() noexcept;
    [[nodiscard]] World* Get(WorldHandle handle) noexcept;
    [[nodiscard]] const World* Get(WorldHandle handle) const noexcept;
    Result<void> SetModuleMode(
        WorldHandle world,
        WorldModuleMode mode);
    [[nodiscard]] WorldModuleMode GetModuleMode(
        WorldHandle world) const noexcept;
    Result<void> InstallModuleBinding(
        WorldHandle world,
        ModuleHandle module);
    Result<void> InstallModuleBinding(
        WorldHandle world,
        ModuleGenerationOwner owner);
    Result<void> InstallModuleBinding(
        WorldHandle world,
        ModuleGenerationOwner owner,
        const ModuleDescriptorSnapshot& descriptor);
    Result<void> InstallModuleBinding(
        WorldHandle world,
        ModuleGenerationOwner owner,
        const ModuleDescriptorSnapshot& descriptor,
        std::shared_ptr<const void> codeLifetime);
    [[nodiscard]] bool HasModuleBinding(
        WorldHandle world,
        ModuleHandle module) const noexcept;
    [[nodiscard]] bool HasModuleBinding(
        WorldHandle world,
        ModuleGenerationOwner owner) const noexcept;
    [[nodiscard]] ModuleGenerationOwner ModuleBindingOwner(
        WorldHandle world,
        ModuleHandle module) const noexcept;
    bool RemoveModuleBinding(
        WorldHandle world,
        ModuleHandle module) noexcept;
    Result<void> InstallStaticModuleBinding(ModuleHandle module);
    Result<void> InstallStaticModuleBinding(ModuleGenerationOwner owner);
    Result<void> InstallStaticModuleBinding(
        ModuleGenerationOwner owner,
        const ModuleDescriptorSnapshot& descriptor);
    Result<void> InstallStaticModuleBinding(
        ModuleGenerationOwner owner,
        const ModuleDescriptorSnapshot& descriptor,
        std::shared_ptr<const void> codeLifetime);
    [[nodiscard]] bool HasStaticModuleBinding(
        ModuleHandle module) const noexcept;
    [[nodiscard]] bool HasStaticModuleBinding(
        ModuleGenerationOwner owner) const noexcept;
    [[nodiscard]] ModuleGenerationOwner StaticModuleBindingOwner(
        ModuleHandle module) const noexcept;
    [[nodiscard]] bool HasActiveControlCredentials(
        ModuleGenerationOwner owner,const WorldChangeCandidate* retiring=nullptr) const noexcept;
    bool RemoveStaticModuleBinding(ModuleHandle module) noexcept;
    std::size_t RemoveModuleBindingsOwnedBy(ModuleHandle module) noexcept;

    [[nodiscard]] ValidationMode GetValidationMode(
        WorldHandle handle) const noexcept;
    Result<WorldChangeCandidate> PrepareValidationMode(
        WorldHandle handle,
        ValidationMode validation);
    Result<WorldChangeCandidate> PrepareActivate(WorldHandle handle, std::uint64_t waitDeadlineNs = 0);
    // Emits events accumulated by committed validation transactions. This
    // control-thread drain is deliberately outside Scheduler EpochBoundary.
    void DrainCommittedEpochEvents() noexcept;

    Result<void> RequestPause(
        WorldHandle handle,
        std::string_view code, std::string_view message,
        Severity severity=Severity::RecoverableError);
    void FinalizePauses();
    Result<void> Resume(WorldHandle handle);
    void ResumeChangeScopesAtEpochBoundary(
        std::span<const WorldHandle> worlds) noexcept;
    Result<WorldChangeCandidate> PrepareDestroy(WorldHandle handle, std::uint64_t waitDeadlineNs = 0);

    // Allocates storage in Core and delegates only construction/destruction
    // semantics to the owning dynamic module. The context is removed before
    // that module generation is unloaded.
    Result<void> AttachLocalControl(
        WorldHandle world,
        OpaqueControlRequest request);
    Result<void> AttachStaticControl(OpaqueControlRequest request);
    Result<void> AttachLocalSystem(
        WorldHandle world,
        OpaqueSystemRequest request);
    Result<void> AttachStaticSystem(OpaqueSystemRequest request);
    [[nodiscard]] void* GetLocalOpaque(
        WorldHandle world,
        TypeId type) noexcept;
    [[nodiscard]] const void* GetLocalOpaque(
        WorldHandle world,
        TypeId type) const noexcept;
    [[nodiscard]] void* GetStaticOpaque(TypeId type) noexcept;
    [[nodiscard]] const void* GetStaticOpaque(TypeId type) const noexcept;
    [[nodiscard]] void* GetLocalSystemOpaque(
        WorldHandle world,
        TypeId type) noexcept;
    [[nodiscard]] const void* GetLocalSystemOpaque(
        WorldHandle world,
        TypeId type) const noexcept;
    [[nodiscard]] void* GetStaticSystemOpaque(TypeId type) noexcept;
    [[nodiscard]] const void* GetStaticSystemOpaque(
        TypeId type) const noexcept;

    template <typename T, typename... Args>
    Result<void> AttachLocalControl(
        WorldHandle world,
        ModuleHandle owner,
        Args&&... args) {
        return AttachLocalControl<T>(
            world,
            ModuleGenerationOwner{owner, owner.IsValid() ? 1u : 0u},
            std::forward<Args>(args)...);
    }

    template <typename T, typename... Args>
    Result<void> AttachLocalControl(
        WorldHandle world,
        ModuleGenerationOwner owner,
        Args&&... args) {
        constexpr TypeId type = TypeIdOf<T>();
        auto* record = _worlds.Get(world);
        if (record == nullptr) {
            return Result<void>::Failure(
                "world.invalid_handle", "Cannot attach Local to inactive World.");
        }
        if (record->State == WorldState::Destroying) {
            return Result<void>::Failure(
                "world.destroying", "Cannot attach Local while World is destroying.");
        }
        if (record->Locals.contains(type)) {
            return Result<void>::Failure(
                "world.local_exists", "Local type is already attached to World.");
        }
        const auto binding = record->InstalledModules.find(owner.Module);
        if (binding != record->InstalledModules.end() &&
            binding->second != owner) {
            return Result<void>::Failure(
                "world.local_generation_owner_mismatch",
                "A Local cannot be attached from a generation different from the World pin.");
        }

        auto revision = CheckWorldRevision(*record, true, true);
        if (!revision) return revision;
        auto value = CreateContextValue<T>(
            owner.Module, std::forward<Args>(args)...);
        StoreTypedContext(record->Locals, record->InstalledModules,
            record->InstalledModuleLifetimes, type, owner,
            ContextEntry{
                owner, type, std::move(value), std::nullopt, {}, {}});
        record->BindingRevision = NextRevision(record->BindingRevision);
        record->CodeRevision = NextRevision(record->CodeRevision);
        return Result<void>::Success();
    }

    template <typename T, typename... Args>
    Result<void> AttachLocalSystem(
        WorldHandle world,
        ModuleHandle owner,
        Args&&... args) {
        return AttachLocalSystem<T>(
            world,
            ModuleGenerationOwner{owner, owner.IsValid() ? 1u : 0u},
            std::forward<Args>(args)...);
    }

    template <typename T, typename... Args>
    Result<void> AttachLocalSystem(
        WorldHandle world,
        ModuleGenerationOwner owner,
        Args&&... args) {
        static_assert(std::derived_from<T, ISystemHostProvider>);
        constexpr TypeId type = TypeIdOf<T>();
        auto* record = _worlds.Get(world);
        if (record == nullptr || record->State == WorldState::Destroying) {
            return Result<void>::Failure(
                "world.invalid_system_world",
                "Cannot attach a System to an inactive or destroying World.");
        }
        if (record->Systems.contains(type)) {
            return Result<void>::Failure(
                "world.system_exists",
                "System type is already attached to World.");
        }
        const auto binding = record->InstalledModules.find(owner.Module);
        if (binding != record->InstalledModules.end() &&
            binding->second != owner) {
            return Result<void>::Failure(
                "world.system_generation_owner_mismatch",
                "A System cannot be attached from a generation different from the World pin.");
        }
        auto revision = CheckWorldRevision(*record, true, true);
        if (!revision) return revision;
        auto value = CreateSystemContextValue<T>(
            owner, std::forward<Args>(args)...);
        auto connection = value->GetSystemHost().PrepareConnect(
            *record->RootSystemHost,
            BoundaryContract::ScopedServices());
        if (!connection) {
            return Result<void>::Failure(connection.GetError());
        }
        auto token = std::move(connection).Value();
        StoreTypedContext(record->Systems, record->InstalledModules,
            record->InstalledModuleLifetimes, type, owner,
            SystemContextEntry{
                owner,
                type,
                value,
                MakeTypedSystemLifecycle<T>(),
                {},
                {}});
        if (!value->GetSystemHost().CommitPreparedConnect(token)) std::terminate();
        record->BindingRevision = NextRevision(record->BindingRevision);
        record->CodeRevision = NextRevision(record->CodeRevision);
        return Result<void>::Success();
    }

    template <typename T>
    T* GetLocal(WorldHandle world) noexcept {
        constexpr TypeId type = TypeIdOf<T>();
        auto* record = _worlds.Get(world);
        if (record == nullptr) {
            return nullptr;
        }
        const auto iterator = record->Locals.find(type);
        if (iterator == record->Locals.end()) {
            return nullptr;
        }
        return static_cast<T*>(iterator->second.Value.get());
    }

    template <typename T>
    const T* GetLocal(WorldHandle world) const noexcept {
        constexpr TypeId type = TypeIdOf<T>();
        const auto* record = _worlds.Get(world);
        if (record == nullptr) {
            return nullptr;
        }
        const auto iterator = record->Locals.find(type);
        if (iterator == record->Locals.end()) {
            return nullptr;
        }
        return static_cast<const T*>(iterator->second.Value.get());
    }

    template <typename T>
    T* GetLocalSystem(WorldHandle world) noexcept {
        constexpr TypeId type = TypeIdOf<T>();
        auto* record = _worlds.Get(world);
        if (record == nullptr) {
            return nullptr;
        }
        const auto iterator = record->Systems.find(type);
        return iterator == record->Systems.end()
                   ? nullptr
                   : static_cast<T*>(iterator->second.Value.get());
    }

    template <typename T, typename... Args>
    Result<void> AttachStaticControl(ModuleHandle owner, Args&&... args) {
        return AttachStaticControl<T>(
            ModuleGenerationOwner{owner, owner.IsValid() ? 1u : 0u},
            std::forward<Args>(args)...);
    }

    template <typename T, typename... Args>
    Result<void> AttachStaticControl(
        ModuleGenerationOwner owner,
        Args&&... args) {
        constexpr TypeId type = TypeIdOf<T>();
        if (_statics.contains(type)) {
            return Result<void>::Failure(
                "world.static_exists", "Static type is already attached.");
        }
        const auto binding = _staticModuleBindings.find(owner.Module);
        if (binding != _staticModuleBindings.end() &&
            binding->second != owner) {
            return Result<void>::Failure(
                "world.static_generation_owner_mismatch",
                "A Static cannot be attached from a generation different from the Static pin.");
        }

        auto value = CreateContextValue<T>(
            owner.Module, std::forward<Args>(args)...);
        StoreTypedContext(_statics, _staticModuleBindings,
            _staticModuleLifetimes, type, owner,
            ContextEntry{
                owner, type, std::move(value), std::nullopt, {}, {}});
        return Result<void>::Success();
    }

    template <typename T>
    Result<void> AttachExistingStaticControl(
        ModuleHandle owner,
        T& instance) {
        return AttachExistingStaticControl(
            ModuleGenerationOwner{owner, owner.IsValid() ? 1u : 0u},
            instance);
    }

    template <typename T>
    Result<void> AttachExistingStaticControl(
        ModuleGenerationOwner owner,
        T& instance) {
        constexpr TypeId type = TypeIdOf<T>();
        if (!owner.IsValid()) {
            return Result<void>::Failure(
                "world.invalid_static_owner",
                "An existing Static control requires a valid owner.");
        }
        if (_statics.contains(type)) {
            return Result<void>::Failure(
                "world.static_exists", "Static type is already attached.");
        }
        const auto binding = _staticModuleBindings.find(owner.Module);
        if (binding != _staticModuleBindings.end() &&
            binding->second != owner) {
            return Result<void>::Failure(
                "world.static_generation_owner_mismatch",
                "An existing Static cannot be attached from a generation different from the Static pin.");
        }

        ContextEntry entry{};
        entry.Owner = owner;
        entry.Type = type;
        entry.Value = std::shared_ptr<T>(&instance, [](T*) noexcept {});
        StoreTypedContext(_statics, _staticModuleBindings,
            _staticModuleLifetimes, type, owner, std::move(entry));
        return Result<void>::Success();
    }

    template <typename T>
    T* GetStatic() noexcept {
        const auto iterator = _statics.find(TypeIdOf<T>());
        return iterator == _statics.end()
                   ? nullptr
                   : static_cast<T*>(iterator->second.Value.get());
    }

    template <typename T>
    const T* GetStatic() const noexcept {
        const auto iterator = _statics.find(TypeIdOf<T>());
        return iterator == _statics.end()
                   ? nullptr
                   : static_cast<const T*>(iterator->second.Value.get());
    }

    [[nodiscard]] bool HasLocal(WorldHandle world, TypeId type) const noexcept;
    [[nodiscard]] bool HasStatic(TypeId type) const noexcept;
    [[nodiscard]] bool HasStaticSystem(TypeId type) const noexcept;
    [[nodiscard]] WorldSystemHost* GetWorldSystemHost(
        WorldHandle world) noexcept;
    [[nodiscard]] const WorldSystemHost* GetWorldSystemHost(
        WorldHandle world) const noexcept;
    [[nodiscard]] StaticSystemHost& GetStaticSystemHost() noexcept {
        return _staticRoot;
    }

    void BindCapabilityContext(CapabilityContext& capabilities) noexcept {
        _capabilities = &capabilities;
    }

    std::size_t RemoveLocalsOwnedBy(ModuleHandle owner);
    std::size_t RemoveStaticsOwnedBy(ModuleHandle owner);
    std::size_t RemoveSystemsOwnedBy(ModuleHandle owner);
    Result<std::size_t> RemoveModuleFromWorldAtEpochBoundary(
        WorldHandle world,
        ModuleHandle owner);
    Result<std::size_t> RemoveStaticModuleAtEpochBoundary(ModuleHandle owner, std::uint64_t waitDeadlineNs = 0);
    // A nonzero deadline has the same exclusive lock-free management contract
    // as PrepareLocationQuiescence, including for published mixed generations.
    Result<WorldQuiesceTransaction> PrepareInstanceQuiescence(
        ModuleGenerationOwner owner,
        abi::ObjectQuiesceReason reason =
            abi::ObjectQuiesceReason::Reload,
        std::uint64_t waitDeadlineNs = 0);
    Result<WorldQuiesceTransaction> PrepareInstanceQuiescence(
        WorldHandle world,
        ModuleGenerationOwner owner,
        abi::ObjectQuiesceReason reason =
            abi::ObjectQuiesceReason::ScopedReload,
        std::uint64_t waitDeadlineNs = 0);
    Result<WorldQuiesceCommitReport> CommitInstanceQuiescence(
        WorldQuiesceTransaction& transaction) noexcept;
    struct LocationQuiesceTarget final {
        WorldHandle World;
        service::ModuleSourcePreparation::ObjectRequest Request;
        std::shared_ptr<LocationObjectConstruction> Controller;
    };
    Result<std::vector<LocationQuiesceTarget>> SelectSourceTargets(
        WorldHandle world,
        std::shared_ptr<const service::ModuleSourcePreparation> proof) const;
    // Trusted Host-only selection of already constructed unpublished objects.
    // A nonzero deadline enables bounded HostTransactionWait. The management
    // caller must hold no coordinator/transaction lock and retain exclusive
    // World preparation ownership for this call. Zero preserves exact dispatch.
    Result<WorldQuiesceTransaction> PrepareLocationQuiescence(
        std::span<const LocationQuiesceTarget> targets, std::uint64_t waitDeadlineNs = 0);
    // Proof-bound Source objects enter the ordinary installation transaction.
    // The loader remains responsible for module/generation admission.
    // A nonzero deadline requires the same lock-free, exclusive management
    // ownership as PrepareLocationQuiescence. It does not release caller locks.
    // Default zero still requires each selected object's current owner.
    Result<WorldChangeCandidate> PrepareSourceInstall(
        std::span<const LocationQuiesceTarget> objects, std::uint64_t waitDeadlineNs = 0,
        abi::ResourceHostApi resources = {},
        std::shared_ptr<const ResourceConfigurationAuthority> configuration = {});
    Result<void> AbortInstanceQuiescence(
        WorldQuiesceTransaction& transaction) noexcept;
    // Trusted Host author safe point only, after the original Scheduler has
    // paused these scopes and drained actual asynchronous users. These gates
    // reuse the original Quiesce registry and must be released with Abort;
    // they grant no Command access and do not retire the existing objects.
    std::vector<WorldHandle> AuthoringWorlds()const;
    Result<WorldChangeCandidate> PrepareSourceRefresh(WorldHandle,TypeId,ModuleGenerationOwner);
    std::uint64_t AuthoringProviderIdentity()const noexcept{return _scopeProviderId;}
    Result<AuthorControlInfo> FindAuthorControl(WorldHandle,TypeId)const;
    Result<WorldQuiesceTransaction> PrepareAuthoringQuiescence(
        std::span<const AuthorControlTarget>,std::uint64_t waitDeadlineNs=0);
    Result<QuiescedControlView> ReadQuiescedControl(const WorldQuiesceTransaction&,
        const AuthorControlTarget&,std::uint32_t version,std::uint32_t bytes,std::uint64_t hash,
        abi::AccessMode access=abi::AccessMode::Write)const;
    // Nonzero deadline has the same lock-free exclusive management contract
    // as PrepareLocationQuiescence. A timed-out capture retains its original
    // storage until the retirement pump observes the physical tail.
    Result<OwnedStateSnapshot> CaptureQuiescedOwnedStateAtEpochBoundary(
        const WorldQuiesceTransaction& transaction, std::uint64_t waitDeadlineNs = 0,
        std::size_t maximumBytes = std::numeric_limits<std::size_t>::max(),
        std::size_t maximumTotalBytes = std::numeric_limits<std::size_t>::max()) const;
    Result<WorldChangeCandidate> PrepareReplacement(
        ModuleGenerationOwner previousOwner,
        ModuleGenerationOwner candidateOwner,
        abi::ResourceHostApi resources,
        const ModuleDescriptorSnapshot& descriptor,
        const OwnedStateSnapshot& previousState,
        WorldQuiesceTransaction objectQuiesce,
        std::shared_ptr<const void> codeLifetime,
        std::span<const LocationQuiesceTarget> sources = {},
        std::uint64_t waitDeadlineNs = 0);
    Result<WorldChangeCandidate> PrepareInstall(
        WorldHandle world,
        ModuleGenerationOwner owner,
        abi::ResourceHostApi resources,
        const ModuleDescriptorSnapshot& descriptor,
        std::shared_ptr<const void> codeLifetime,
        std::shared_ptr<const ResourceConfigurationAuthority> configuration = {},
        std::span<const LocationQuiesceTarget> sources = {},
        std::uint64_t waitDeadlineNs = 0);
    Result<WorldChangeCandidate> PrepareStaticInstall(
        ModuleGenerationOwner owner,
        abi::ResourceHostApi resources,
        const ModuleDescriptorSnapshot& descriptor,
        std::shared_ptr<const void> codeLifetime,
        std::shared_ptr<const ResourceConfigurationAuthority> configuration = {},
        std::span<const LocationQuiesceTarget> sources = {},
        std::uint64_t waitDeadlineNs = 0);
    // Nonzero deadline requires the lock-free preparation contract above.
    Result<WorldChangeCandidate> PrepareUninstall(
        WorldHandle world,
        ModuleGenerationOwner owner,
        std::uint64_t waitDeadlineNs = 0);
    Result<WorldChangeCandidate> PrepareStaticUninstall(
        ModuleGenerationOwner owner, std::uint64_t waitDeadlineNs = 0);
    Result<void> PreflightReplacement(
        WorldChangeCandidate& candidate);
    Result<std::shared_ptr<const RuntimePlanSnapshot>> BuildCandidatePlan(
        WorldChangeCandidate& candidate, BudgetLedger* budget = nullptr);
    Result<void> ValidateActiveScopedGenerationIsolation(
        WorldHandle world,
        ModuleHandle module,
        std::span<const std::shared_ptr<const RuntimePlanUnit>> activeUnits) const;
    Result<void> ValidateScopedGenerationIsolation(
        WorldHandle world,
        ModuleHandle module,
        const RuntimePlanSnapshot& candidatePlan) const;
    Result<void> Commit(
        WorldChangeCandidate& candidate,
        WorldCommitReport* report = nullptr) noexcept;
    bool Retire(WorldChangeCandidate& candidate) noexcept;
    void Cancel(WorldChangeCandidate& candidate) noexcept;

    template <typename Control, typename System>
    Result<std::unique_ptr<PreparedLocalPairReplacement>>
    PrepareLocalPairReplacementAtEpochBoundary(
        WorldHandle world,
        ModuleGenerationOwner previousOwner,
        ModuleGenerationOwner candidateOwner,
        const std::shared_ptr<Control>& control,
        const std::shared_ptr<System>& system) {
        static_assert(std::derived_from<System, ISystemHostProvider>);
        auto* record = _worlds.Get(world);
        if (record == nullptr || record->State == WorldState::Destroying ||
            !candidateOwner.IsValid() || control == nullptr ||
            system == nullptr) {
            return Result<std::unique_ptr<PreparedLocalPairReplacement>>::Failure(
                "world.prepared_pair_invalid",
                "Prepared publication requires an active World, owner, Control, and System.");
        }
        constexpr auto controlType = TypeIdOf<Control>();
        constexpr auto systemType = TypeIdOf<System>();
        const auto controlIterator = record->Locals.find(controlType);
        const auto systemIterator = record->Systems.find(systemType);
        if (previousOwner.IsValid()) {
            if (controlIterator == record->Locals.end() ||
                systemIterator == record->Systems.end() ||
                controlIterator->second.Owner != previousOwner ||
                systemIterator->second.Owner != previousOwner) {
                return Result<std::unique_ptr<PreparedLocalPairReplacement>>::Failure(
                    "world.prepared_pair_previous_mismatch",
                    "The resident World pair does not belong to the expected previous generation.");
            }
            const auto ownsAdditionalPreviousEntry =
                std::any_of(
                    record->Locals.begin(),
                    record->Locals.end(),
                    [&](const auto& entry) {
                        return entry.first != controlType &&
                               entry.second.Owner == previousOwner;
                    }) ||
                std::any_of(
                    record->Systems.begin(),
                    record->Systems.end(),
                    [&](const auto& entry) {
                        return entry.first != systemType &&
                               entry.second.Owner == previousOwner;
                    });
            if (ownsAdditionalPreviousEntry) {
                return Result<std::unique_ptr<PreparedLocalPairReplacement>>::Failure(
                    "world.prepared_pair_generation_mix_forbidden",
                    "A pair replacement cannot leave another object from the previous generation in the same World.");
            }
        } else if (controlIterator != record->Locals.end() ||
                   systemIterator != record->Systems.end()) {
            return Result<std::unique_ptr<PreparedLocalPairReplacement>>::Failure(
                "world.prepared_pair_collision",
                "Initial prepared publication collides with an existing World context.");
        }
        auto prepared = std::unique_ptr<PreparedLocalPairReplacement>(
            new PreparedLocalPairReplacement());
        prepared->World = world;
        prepared->PreviousOwner = previousOwner;
        prepared->CandidateOwner = candidateOwner;
        prepared->ControlType = controlType;
        prepared->SystemType = systemType;
        prepared->CandidateHost = &system->GetSystemHost();
        try {
            record->Locals.reserve(record->Locals.size() + 1);
            record->Systems.reserve(record->Systems.size() + 1);
            record->InstalledModules.reserve(
                record->InstalledModules.size() + 1);
            record->InstalledModuleLifetimes.reserve(
                record->InstalledModuleLifetimes.size() + 1);
            prepared->CandidateControls.reserve(1);
            prepared->CandidateSystems.reserve(1);
            prepared->CandidateModules.reserve(1);
            prepared->CandidateControls.emplace(
                controlType,
                ContextEntry{
                    candidateOwner,
                    controlType,
                    control,
                    std::nullopt,
                    {},
                    {}});
            prepared->CandidateSystems.emplace(
                systemType,
                SystemContextEntry{
                    candidateOwner,
                    systemType,
                    system,
                    MakeTypedSystemLifecycle<System>(),
                    {},
                    {}});
            prepared->CandidateModules.emplace(
                candidateOwner.Module, candidateOwner);
            prepared->CandidateBindingLifetimes.emplace(candidateOwner.Module,
                ModuleBindingLifetime{{}, RetainGenerationPlanMetadata(candidateOwner)});
            prepared->CandidateControls.at(controlType).GenerationMetadata = RetainGenerationPlanMetadata(candidateOwner);
            prepared->CandidateSystems.at(systemType).GenerationMetadata = RetainGenerationPlanMetadata(candidateOwner);
        } catch (...) {
            return Result<std::unique_ptr<PreparedLocalPairReplacement>>::Failure(
                "world.prepared_pair_reserve_failed",
                "Core could not preconstruct all no-fail publication nodes.");
        }
        auto connection = system->GetSystemHost().PrepareConnect(
            *record->RootSystemHost,
            BoundaryContract::ScopedServices());
        if (!connection) {
            return Result<std::unique_ptr<PreparedLocalPairReplacement>>::Failure(connection.GetError());
        }
        prepared->CandidateConnection = std::move(connection).Value();
        return Result<std::unique_ptr<PreparedLocalPairReplacement>>::Success(
            std::move(prepared));
    }

    Result<void> CommitLocalPairReplacementAtEpochBoundary(
        PreparedLocalPairReplacement& prepared);
    void CancelLocalPairReplacementAtEpochBoundary(
        PreparedLocalPairReplacement& prepared) noexcept;
    void RetireLocalPairReplacementAtEpochBoundary(
        PreparedLocalPairReplacement& prepared) noexcept;

    Result<void> BindSchedulerTopology(
        SchedulerTopologyCallbacks callbacks) {
        if (!callbacks.IsValid()) {
            return Result<void>::Failure(
                "world.scheduler_topology_callbacks_invalid",
                "Scheduler topology registration requires complete Prepare, Commit, and Cancel callbacks.");
        }
        if (_schedulerTopology.Context != nullptr &&
            _schedulerTopology.Context != callbacks.Context) {
            return Result<void>::Failure(
                "world.scheduler_topology_already_bound",
                "WorldManager already has a different Scheduler topology consumer.");
        }
        _schedulerTopology = callbacks;
        return Result<void>::Success();
    }

    void UnbindSchedulerTopology(void* context) noexcept {
        if (_schedulerTopology.Context == context) {
            _schedulerTopology = {};
        }
    }

    [[nodiscard]] std::vector<WorldHandle> GetActiveWorlds() const;
    [[nodiscard]] WorldManagerDiagnosticSnapshot DiagnosticSnapshot() const;

private:
    friend class RuntimeChangeCoordinator;
    friend struct WorldChangeCandidate::State;
    void CancelCandidateState(WorldChangeCandidate::State& state) noexcept;
    [[nodiscard]] bool HasModuleBindingInAnyWorld(ModuleHandle module) const noexcept;
    // Ordinary work cannot consume the final shutdown entry. A World/Static
    // remainder needs that entry while all 64 original identities remain live;
    // it retires after removing its scope, even if owner transactions span other
    // scopes. Pending cleanup retains its own entry/token for the next retry.
    static constexpr std::size_t QuiesceTransactionCapacity = 64;
    static constexpr std::size_t QuiesceRegistryCapacity = QuiesceTransactionCapacity + 1;
    enum class ObjectQuiesceSelection : std::uint8_t {
        OwnerAll,
        OwnerWorld,
        OwnerStatic,
        DestroyWorld,
        AuthorControls,
    };

    Result<WorldQuiesceTransaction> PrepareInstanceQuiescenceImpl(
        ModuleGenerationOwner owner,
        WorldHandle world,
        abi::ObjectQuiesceReason reason,
        ObjectQuiesceSelection selection,
        std::uint64_t waitDeadlineNs = 0, bool runtimeShutdown = false,
        std::span<const AuthorControlTarget> authorTargets={});
    Result<WorldQuiesceTransaction> PrepareQuiescenceTargets(
        std::shared_ptr<WorldQuiesceTransaction::State>);
    Result<void> PrepareQuiescenceDispatches(WorldQuiesceTransaction::State&, bool remainder,
        std::size_t* failureIndex);
    WorldQuiesceCommitReport PrepareQuiescenceRemainder(
        const std::shared_ptr<WorldQuiesceTransaction::State>&) noexcept;
    bool AdvanceQuiescenceRollback(std::shared_ptr<WorldQuiesceTransaction::State>) noexcept;
    Result<WorldQuiesceCommitReport> AdvanceQuiescenceCommit(WorldQuiesceTransaction&, bool retryFailed) noexcept;
    Result<void> ValidateQuiescenceAdmission(ModuleGenerationOwner, WorldHandle, bool destroysWorld,
        bool runtimeShutdown = false) const;
    Result<void> ResumeQuiescenceForRuntimeShutdown(ModuleGenerationOwner, WorldHandle,
        const char* blockerCode);
    bool HasCommittedQuiescenceTarget(ModuleGenerationOwner, WorldHandle, TypeId,
        std::size_t recordKind, const std::shared_ptr<void>&,
        abi::QuiesceTransactionHandle except) const noexcept;
    void RetireShutdownQuiescence() noexcept;
    [[nodiscard]] bool MatchesQuiescenceTargets(const WorldQuiesceTransaction::State&) const noexcept;
    [[nodiscard]] bool MatchesQuiescenceTargets(const WorldChangeCandidate&) const noexcept;
    Result<WorldQuiesceTransaction> PrepareStaticInstanceQuiescence(
        ModuleGenerationOwner owner,
        abi::ObjectQuiesceReason reason, std::uint64_t waitDeadlineNs = 0);
    Result<WorldQuiesceTransaction> PrepareWorldDestroyQuiescence(
        WorldHandle world, std::uint64_t waitDeadlineNs = 0);
    void RetireInstanceQuiescence(
        WorldQuiesceTransaction& transaction) noexcept;
    [[nodiscard]] bool HasPreparedInstanceQuiescence(
        const WorldQuiesceTransaction& transaction) const noexcept;
    [[nodiscard]] bool MatchesQuiesceSnapshot(
        const WorldQuiesceTransaction&, const OwnedStateSnapshot&) const noexcept;
    [[nodiscard]] bool HasCommittedInstanceQuiescence(
        ModuleGenerationOwner owner,
        WorldHandle world, const std::shared_ptr<void>& object) const noexcept;
    friend class RuntimeStartupComposer;

    Result<void> DestroyWorldForRuntimeShutdown(WorldHandle handle, std::uint64_t waitDeadlineNs = 0);
    void RetireWorldControlBindings(WorldHandle world) noexcept;

    struct LauncherRuntimeState;

    enum class ControlTokenKind : std::uint8_t {
        Binding,
        Lease,
    };

    struct ControlTokenRecord final {
        ControlTokenKind Kind = ControlTokenKind::Binding;
        LogicalCommandId CallerCommand;
        ExecutionNodeId CallerNode;
        ModuleGenerationOwner CallerOwner;
        WorldHandle CallerWorld;
        AsyncScopeIdentity CallerScope;
        WorldHandle ProviderWorld;
        abi::AccessMode Access = abi::AccessMode::Read;
        TypeId Type = 0;
        ModuleGenerationOwner ProviderOwner;
        std::weak_ptr<void> BindingInstance;
        // Leases pin their provider. Location candidate bindings also pin it
        // until the original consumer plan returns the binding token.
        std::shared_ptr<void> LeaseInstance;
        const void* Interface = nullptr;
        std::uint32_t InterfaceVersion = 0;
        std::uint32_t InterfaceSize = 0;
        std::uint64_t ContractHash = 0;
        abi::ExecutionContextIdentity Execution;
        std::weak_ptr<LocationObjectConstruction> Location;
        CommandAccessKey AccessKey;
        bool LocationBound = false;
        bool CommandBound = false;
    };

    [[nodiscard]] abi::ControlAccessHostApi ControlAccessApi() noexcept;
    bool ValidateCommandControl(const ControlTokenRecord&, const abi::ExecutionContextIdentity*) noexcept;
    struct CandidateControlView;
    struct ControlProviderView;
    friend struct LocationObjectFactoryAccess;
    void AppendCandidateControlOwners(std::vector<ModuleGenerationOwner>&, WorldHandle,
        const CandidateControlView*) const;
    Result<std::shared_ptr<const RuntimePlanUnit>> BuildWorldPlanUnitImpl(
        WorldHandle, const CandidateControlView*) const;
    Result<std::shared_ptr<const RuntimePlanUnit>> BuildWorldPlanUnitImpl(
        WorldHandle, CommandPackage<SchedulerCommand>, const CandidateControlView*) const;
    std::uint32_t DeclareControlAccess(
        const abi::ControlAccessRequest* request,
        abi::ControlAccessToken* outToken,
        abi::ModuleError* outError, const CandidateControlView* view = nullptr,
        const ControlProviderView* frozen = nullptr) noexcept;
    std::uint32_t ResolveControlAccess(
        abi::ControlAccessToken token,
        const abi::ExecutionContextIdentity* execution,
        abi::ControlAccessView* outView,
        abi::ModuleError* outError) noexcept;
    std::uint32_t ReleaseControlAccess(
        abi::ControlAccessToken token,
        abi::ModuleError* outError) noexcept;
    std::uint32_t QueryControlOwner(
        abi::ControlAccessToken token,
        ModuleGenerationOwner* outOwner,
        abi::ModuleError* outError) noexcept;
    static std::uint32_t DeclareControlAccessCallback(
        void* context,
        const abi::ControlAccessRequest* request,
        abi::ControlAccessToken* outToken,
        abi::ModuleError* outError) noexcept;
    static std::uint32_t ResolveControlAccessCallback(
        void* context,
        abi::ControlAccessToken token,
        const abi::ExecutionContextIdentity* execution,
        abi::ControlAccessView* outView,
        abi::ModuleError* outError) noexcept;
    static std::uint32_t ReleaseControlAccessCallback(
        void* context,
        abi::ControlAccessToken token,
        abi::ModuleError* outError) noexcept;
    static std::uint32_t QueryControlOwnerCallback(
        void* context,
        abi::ControlAccessToken token,
        ModuleGenerationOwner* outOwner,
        abi::ModuleError* outError) noexcept;
    void EndControlExecution(
        const abi::ExecutionContextIdentity* execution) noexcept;
    static void EndControlExecutionCallback(
        void* context,
        const abi::ExecutionContextIdentity* execution) noexcept;

    struct GenerationPlanMetadata final {
        ModuleGenerationPolicy Policy = ModuleGenerationPolicy::MultiGeneration;
        bool DescriptorKnown = false;
        bool AsyncPresent = false;
        std::uint64_t PlanPolicyFingerprint = 0;
        std::uint64_t PlacementFingerprint = 0;
        std::uint64_t AsyncFeatures = 0;
        AsyncCapabilitySnapshot Async;
        std::vector<RuntimePlanCapabilityBinding> Capabilities;

        friend bool operator==(
            const GenerationPlanMetadata&,
            const GenerationPlanMetadata&) = default;
    };

    struct GenerationPlanMetadataEntry final {
        std::shared_ptr<GenerationPlanMetadata> Value;
        // AcquireDefinition can issue independent leases for the same owner.
        // Observe each live lease without keeping the module's code resident.
        std::vector<std::weak_ptr<const void>> CodeLifetimes;
    };
    Result<std::shared_ptr<const void>> RegisterGenerationPlanMetadata(
        ModuleGenerationOwner owner,
        const ModuleDescriptorSnapshot* descriptor,
        const std::shared_ptr<const void>& codeLifetime = {});
    std::shared_ptr<const void> RetainGenerationPlanMetadata(ModuleGenerationOwner) const noexcept;
    void PruneGenerationPlanMetadata() noexcept;
    Result<void> CheckWorldRevision(const World& world, bool binding, bool code) const noexcept;
    friend struct WorldManagerMetadataTestAccess;
    friend struct world_test::LocationStorageAccess;
    RuntimePlanPublicationMetadata BuildPublicationMetadata(
        RuntimePlanUnitScopeKind scope,
        std::span<const ModuleGenerationOwner> owners,
        const CommandPackage<SchedulerCommand>& commands,
        ModuleGenerationOwner sharedStatic = {},
        WorldHandle world = {}) const;
    Result<void> BindPublicationVisibilityGate(std::shared_ptr<PublicationVisibilityGate> gate);
    bool PrepareAccessPublication(const WorldChangeCandidate&, const RuntimePlanSnapshot&,
        HostAccessPublicationProjection&) const noexcept;
    static bool ValidateAccessPublicationOwner(const void*, const HostCommandAccessGrantSet&,
        const HostAccessPublicationProjection*) noexcept;

    void ApplyScopeFailureNoexcept(
        WorldHandle world,
        const ScopeFailureView& failure) noexcept;
    struct ReplacementStaging;
    Result<void> StageReplacement(
        WorldChangeCandidate::State& state,
        abi::ResourceHostApi resources,
        const ModuleDescriptorSnapshot& descriptor,
        const OwnedStateSnapshot& previousState,
        std::shared_ptr<const void> codeLifetime,
        std::shared_ptr<const ResourceConfigurationAuthority> configuration = {},
        std::span<const LocationQuiesceTarget> sources = {});
    Result<void> PrepareCandidateTopology(WorldChangeCandidate::State& state,
        const std::shared_ptr<const void>& codeLifetime);
    void ActivateCandidateTopology(
        WorldChangeCandidate::State& state,
        bool markChanged,
        bool projection = false) noexcept;
    void RestoreResidentTopology(
        WorldChangeCandidate::State& state,
        bool markChanged) noexcept;

    // Prepare the original binding/lifetime nodes before publishing the entry.
    // The caller has already checked its exact generation and duplicate type.
    // Failed allocation removes only nodes inserted by this attempt.
    template <typename Entries, typename Bindings, typename Entry>
    void StoreTypedContext(Entries& entries, Bindings& bindings,
        ModuleCodeLifetimeMap& lifetimes, TypeId type,
        ModuleGenerationOwner owner, Entry entry) {
        const auto metadata = RetainGenerationPlanMetadata(owner);
        // A failed rehash may destroy its tentative node before this catch.
        // Keep the value until the attempt's binding nodes are removed.
        const auto rollbackValue = entry.Value;
        bool insertedBinding = false;
        bool insertedLifetime = false;
        try {
            if (owner.IsValid()) {
                insertedBinding = bindings.try_emplace(owner.Module, owner).second;
                insertedLifetime = lifetimes.try_emplace(owner.Module).second;
            }
            entry.GenerationMetadata = metadata;
            entries.emplace(type, std::move(entry));
        } catch (...) {
            if (insertedLifetime) lifetimes.erase(owner.Module);
            if (insertedBinding) bindings.erase(owner.Module);
            throw;
        }
        if (owner.IsValid()) lifetimes.at(owner.Module).Metadata = metadata;
    }

    template <typename T, typename... Args>
    std::shared_ptr<T> CreateContextValue(
        ModuleHandle owner,
        Args&&... args) {
        if constexpr (
            std::constructible_from<
                T,
                ModuleHandle,
                EventLog&,
                Args...>) {
            return std::make_shared<T>(
                owner, _events, std::forward<Args>(args)...);
        } else {
            return std::make_shared<T>(std::forward<Args>(args)...);
        }
    }

    template <typename T, typename... Args>
    std::shared_ptr<T> CreateSystemContextValue(
        ModuleGenerationOwner owner,
        Args&&... args) {
        if constexpr (
            std::constructible_from<
                T,
                ModuleGenerationOwner,
                EventLog&,
                Args...>) {
            return std::make_shared<T>(
                owner, _events, std::forward<Args>(args)...);
        } else {
            return CreateContextValue<T>(
                owner.Module, std::forward<Args>(args)...);
        }
    }

    template <typename T>
    static SystemDescriptorSnapshot MakeTypedSystemLifecycle() {
        SystemDescriptorSnapshot lifecycle;
        lifecycle.Type = TypeIdOf<T>();
        if constexpr (requires { T::TyeStableTypeName; }) {
            lifecycle.Name = T::TyeStableTypeName;
        } else {
            lifecycle.Name = "TypedSystem";
        }
        lifecycle.Size = static_cast<std::uint32_t>(sizeof(T));
        lifecycle.Alignment = static_cast<std::uint32_t>(alignof(T));
        lifecycle.GetSystemHost = [](void* value) noexcept -> ISystemHost* {
            return value == nullptr
                       ? nullptr
                       : &static_cast<T*>(value)->GetSystemHost();
        };
        static_assert(
            !requires { &T::Quiesce; },
            "One-way Quiesce is not valid for ABI 13 object lifecycles.");
        constexpr bool hasTransactionalQuiesce = requires(
            T& system,
            const abi::ObjectQuiesceContext& context,
            abi::QuiesceTransactionHandle transaction,
            abi::ModuleError* outError) {
            { system.PrepareQuiesce(context, outError) }
                noexcept -> std::same_as<std::uint32_t>;
            { system.CommitQuiesce(transaction, outError) }
                noexcept -> std::same_as<std::uint32_t>;
            { system.AbortQuiesce(transaction, outError) }
                noexcept -> std::same_as<std::uint32_t>;
        };
        if constexpr (hasTransactionalQuiesce) {
            lifecycle.PrepareQuiesce = [](
                void* value,
                const abi::ObjectQuiesceContext* context,
                abi::ModuleError* error) noexcept {
                return value != nullptr && context != nullptr
                           ? static_cast<T*>(value)->PrepareQuiesce(
                                 *context, error)
                           : 0u;
            };
            lifecycle.CommitQuiesce = [](
                void* value,
                abi::QuiesceTransactionHandle transaction,
                abi::ModuleError* error) noexcept {
                return value != nullptr
                           ? static_cast<T*>(value)->CommitQuiesce(
                                 transaction, error)
                           : 0u;
            };
            lifecycle.AbortQuiesce = [](
                void* value,
                abi::QuiesceTransactionHandle transaction,
                abi::ModuleError* error) noexcept {
                return value != nullptr
                           ? static_cast<T*>(value)->AbortQuiesce(
                                 transaction, error)
                           : 0u;
            };
        }
        lifecycle.CaptureState = [](
                                     const void*,
                                     abi::ObjectStateWriter*,
                                     abi::ModuleError*) noexcept {
            return 1u;
        };
        lifecycle.RestoreState = [](
                                     void*,
                                     const abi::ObjectStateReader*,
                                     abi::ModuleError*) noexcept {
            return 1u;
        };
        return lifecycle;
    }

    struct CachedPlanUnit final {
        ExecutionPlanVersion Version;
        std::uint64_t InputSignature = 0;
        std::shared_ptr<const RuntimePlanUnit> Unit;
    };
    enum class CachePublication { Publish, PreserveResident };
    Result<std::shared_ptr<const RuntimePlanSnapshot>> BuildRuntimePlanSnapshotImpl(
        std::uint64_t minimumGeneration, BudgetLedger* budget, CachePublication cachePublication,
        const CandidateControlView* view = nullptr);

    EventLog& _events;
    WorldChangeCandidate::State* _candidates = nullptr; // non-owning intrusive shutdown inventory
    struct LocationObjects;
    struct LocationObjectsDeleter {
        void operator()(LocationObjects*) const noexcept;
    };
    std::unique_ptr<LocationObjects, LocationObjectsDeleter> _locationObjects;
    Result<void> RegisterLocationObject(const std::shared_ptr<LocationObjectConstruction>&);
    void FinishLocationObjectRegistration(const std::shared_ptr<LocationObjectConstruction>&);
    void ForgetTerminalLocationObjects();
    std::unique_ptr<AccessRegistry> _accessRegistry;
    BudgetLedger* _accessBudget = nullptr;
    std::uint64_t _accessHostIdentity = 0;
    std::shared_ptr<PublicationVisibilityGate> _publicationVisibility;
    CapabilityContext* _capabilities = nullptr;
    std::uint64_t _scopeProviderId = 0;
    mutable std::mutex _controlAccessMutex;
    std::unordered_map<std::uint64_t, ControlTokenRecord> _controlTokens;
    std::uint64_t _nextControlToken = 1;
    StaticContext _staticContext;
    StaticSystemHost _staticRoot;
    ModuleCodeLifetimeMap _staticModuleLifetimes;
    std::unordered_map<TypeId, ContextEntry> _statics;
    std::unordered_map<TypeId, SystemContextEntry> _staticSystems;
    std::unordered_map<
        ModuleHandle,
        ModuleGenerationOwner,
        HandleHash<ModuleHandle>> _staticModuleBindings;
    std::unordered_map<
        ModuleGenerationOwner,
        GenerationPlanMetadataEntry,
        ModuleGenerationOwnerHash> _generationPlanMetadata;
    std::unordered_map<
        std::uint64_t,
        std::shared_ptr<WorldQuiesceTransaction::State>>
        _quiesceTransactions;
    std::uint64_t _nextQuiesceTransaction = 1;
    std::vector<std::shared_ptr<void>> _projectedHostPorts;
    const std::vector<const void*>* _excludedHostPortBridges = nullptr;
    bool _hostPortProjectionActive = false;
    WorldHandle _projectedDestroyedWorld;
    WorldHandle _projectedActivatedWorld;
    std::unique_ptr<LauncherRuntimeState> _launcherState;
    SchedulerTopologyCallbacks _schedulerTopology;
    GenerationalSlotMap<World, WorldHandle> _worlds;
    // Source units only. Snapshot-specific HostPort/Launcher bindings are
    // assembled from current generation-pinned endpoints on every build.
    std::unordered_map<PlanUnitId, CachedPlanUnit, PlanUnitIdHash>
        _planUnitCache;
    std::uint64_t _nextRuntimePlanGeneration = 1;
};

}  // namespace tye

#endif  // TYE_CORE_WORLD_MANAGER_CONTROL_WORLD_MANAGER_HPP
