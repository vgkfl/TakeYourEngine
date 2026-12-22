#pragma once

#include "WorldObjectFactoriesPrivate.hpp"

namespace tye::worldmanager_detail {
struct LauncherInstanceKey final {
    ModuleGenerationOwner Owner;
    TypeId Launcher = 0;

    friend bool operator==(
        const LauncherInstanceKey&,
        const LauncherInstanceKey&) = default;
};

struct LauncherInstanceKeyHash final {
    std::size_t operator()(const LauncherInstanceKey& value) const noexcept {
        auto hash = ModuleGenerationOwnerHash{}(value.Owner);
        hash ^= static_cast<std::size_t>(value.Launcher) +
                0x9e3779b97f4a7c15ull + (hash << 6u) + (hash >> 2u);
        return hash;
    }
};

struct LauncherInstanceRecord final {
    ModuleGenerationOwner Owner;
    LauncherDescriptorSnapshot Descriptor;
    std::shared_ptr<void> Value;
    std::shared_ptr<DiagnosticBridge> Diagnostics;
    std::shared_ptr<HostPortObjectBridge> HostPorts;
    std::shared_ptr<const void> CodeLifetime;
    std::shared_ptr<ISystemHost> SystemHost;
    ISystemHost* Host = nullptr;
    std::shared_ptr<void> AbiHostServices;
    std::shared_ptr<LocationObjectConstruction> Location;
    std::shared_ptr<const BudgetReservation> PreparationStorage;
    std::shared_ptr<const void> GenerationMetadata;
};

struct LauncherBindingRecord final {
    abi::WorldLauncherBindingView View;
    abi::LauncherBindingContext Context;
    PlanUnitId LauncherUnit;
    PlanUnitId WorldUnit;
    std::shared_ptr<const void> CodeLifetime;
};

using LauncherInstanceMap = std::unordered_map<
    LauncherInstanceKey,
    LauncherInstanceRecord,
    LauncherInstanceKeyHash>;

using LauncherBindingMap =
    std::unordered_map<std::uint64_t, LauncherBindingRecord>;

bool RetainLauncherInstanceAfterScopeRemoval(
    const LauncherInstanceKey& key,
    const LauncherInstanceRecord& instance,
    const LauncherBindingMap& bindings,
    bool ownerRemainsInstalled,
    WorldHandle removedWorld = {}) noexcept;

ControlDescriptorSnapshot LauncherObjectDescriptor(
    const LauncherDescriptorSnapshot& launcher);

// Shared by production candidate assembly and proof-bound unpublished location
// preparation. The lifecycle view is only a Bind adapter; construction/source
// always retain the original Launcher descriptor and its kind/id.
struct PreparedLauncherObject {
    std::shared_ptr<HostPortObjectBridge> Ports;
    std::shared_ptr<DiagnosticBridge> Diagnostics;
    std::shared_ptr<void> Services;
    std::shared_ptr<void> Object;
};

Result<PreparedLauncherObject> PrepareLauncherObject(
    const LauncherDescriptorSnapshot& launcher, const ModuleDescriptorSnapshot& module,
    ModuleGenerationOwner owner, abi::ResourceHostApi resources, CapabilityContext* capabilities,
    abi::ControlAccessHostApi controls, EventLog& events, std::shared_ptr<const void> code,
    const std::shared_ptr<LocationObjectConstruction>& location = {},
    const service::ModuleSourcePreparation::ObjectRequest* request = nullptr);

Result<void> QuiesceLauncherInstance(LauncherInstanceRecord& entry);

Result<std::vector<std::uint8_t>> CaptureLauncherState(
    const LauncherInstanceRecord& entry, BudgetReservation* budget = nullptr,
    std::size_t maximumBytes = std::numeric_limits<std::size_t>::max(),
    std::size_t maximumTotalBytes = std::numeric_limits<std::size_t>::max());
} // namespace tye::worldmanager_detail
namespace tye {
// namespace

struct WorldManager::LauncherRuntimeState final {
    LauncherInstanceMap Instances;
    LauncherBindingMap Bindings;
    const LauncherInstanceMap* ProjectedInstances = nullptr;
    const LauncherBindingMap* ProjectedBindings = nullptr;
    const std::vector<LauncherInstanceKey>* ExcludedInstances = nullptr;
    const std::vector<std::uint64_t>* ExcludedBindings = nullptr;
    bool ProjectionActive = false;
};

struct WorldQuiesceTransaction::State final {
    enum class Coverage { OwnerAll, OwnerWorld, OwnerStatic, DestroyWorld, ExactObjects, AuthorControls };
    std::vector<WorldManager::AuthorControlTarget> AuthorTargets;
    struct Target final {
        // Reservation precedes the copied record so it outlives its storage.
        BudgetReservation Budget;
        WorldHandle World;
        bool Capture = false;
        bool RetirementTarget = false;
        ModuleGenerationOwner IdentityOwner;
        TypeId IdentityType = 0;
        std::weak_ptr<void> IdentityValue;
        std::shared_ptr<LocationObjectConstruction> Location;
        abi::QuiesceTransactionHandle Transaction{};
        std::shared_ptr<LocationDirectory::WorkTicket> PrepareTicket, CaptureTicket, CommitTicket, AbortTicket;
        std::shared_ptr<LocationObjectFactoryAccess::QuiesceDispatch> PrepareDispatch, CommitDispatch, AbortDispatch;
        bool CommitReturned = false;
        bool PrepareObserved = false, AllowRemote = false;
        std::variant<ContextEntry, SystemContextEntry, LauncherInstanceRecord> Record;
        ~Target() {
            if (!Location) return;
            LocationObjectFactoryAccess::EndQuiescence(Location, Transaction);
            for (const auto& ticket : {PrepareTicket, CaptureTicket, CommitTicket, AbortTicket})
                LocationObjectFactoryAccess::DiscardQuiesceTicket(Location, ticket);
        }
    };
    struct TargetDeleter {
        void operator()(Target* target) const noexcept {
            auto budget = std::move(target->Budget);
            delete target;
        }
    };
    using TargetOwner = std::unique_ptr<Target, TargetDeleter>;
    static TargetOwner MakeTarget() {
        return TargetOwner(new Target{});
    }
    static std::shared_ptr<State> Create() {
        return std::shared_ptr<State>(new State{}, [](State* state) noexcept {
            // Both estimates include the object itself. Preserve each original
            // token through its complete delete, not just member destruction.
            auto budget = std::move(state->StorageBudget);
            delete state;
        });
    }
    struct Participant final {
        enum class Kind : std::uint8_t {
            Control,
            System,
            Launcher,
        };

        Kind ObjectKind = Kind::Control;
        TypeId Type = 0;
        ModuleGenerationOwner Owner;
        WorldHandle World;
        AsyncScopeIdentity Scope;
        void* Storage = nullptr;
        abi::PrepareObjectQuiesceFunction Prepare = nullptr;
        abi::FinishObjectQuiesceFunction Commit = nullptr;
        abi::FinishObjectQuiesceFunction Abort = nullptr;
        const TyeObjectLifecycleV2* CAbiLifecycle = nullptr;
        std::shared_ptr<DiagnosticBridge> Diagnostics;
        bool Prepared = false;
        bool Committed = false;
        std::shared_ptr<AccessProviderSession> AccessSession;
        Target* TargetRecord = nullptr;
        bool AbortFailed = false;
        bool CommitPending = false;
        abi::ModuleError CommitError{};
    };

    WorldManager* Manager = nullptr;
    abi::QuiesceTransactionHandle Token;
    ModuleGenerationOwner Owner;
    WorldHandle World;
    abi::ObjectQuiesceReason Reason = abi::ObjectQuiesceReason::Reload;
    Coverage Covers = Coverage::OwnerAll;
    // Shutdown may cover objects already committed by a cancelled transaction.
    // Its inventory includes only the remainder; the originals retain identity
    // in the same registry until their active objects/bindings are removed.
    // With Covers/Owner this also identifies shutdown retries before Prepare
    // callbacks run, including failure with no transaction handle returned.
    bool RuntimeShutdown = false;
    // Set only by this transaction's original candidate after active storage
    // has transferred to its retired containers. This is not a phase shortcut.
    bool RetirementPublished = false;
    std::atomic<WorldQuiescePhase> Phase{WorldQuiescePhase::Preparing};
    std::atomic<bool> Capturing{false};
    Target* ActiveCapture = nullptr;
    bool CapturePending = false, AbortRequested = false;
    std::uint64_t PreparationDeadlineNs = 0;
    bool RollbackPending = false;
    bool RetirementStarted = false, PreparingRemainder = false, Advancing = false, RollingBack = false;
    BudgetReservation StorageBudget;
    std::vector<TargetOwner> Targets;
    bool HadStaticScope = false;
    std::vector<WorldHandle> CaptureWorlds;
    struct ScopeBinding { WorldHandle World; ModuleGenerationOwner Owner; };
    std::vector<ScopeBinding> ScopeBindings;
    std::vector<Participant> Participants;
    LocationDirectory::TransactionIdentity LocationTransaction;
    std::array<std::shared_ptr<LocationDirectory::Lease>, 64> ProtectedLocationObjects;
    std::size_t ProtectedLocationCount = 0;
    std::shared_ptr<LocationDirectory::WorkTicket> LastLocationPrepare;

    bool HasPendingQuiescence() const noexcept {
        return PreparingRemainder || std::any_of(Participants.begin(), Participants.end(),
            [](const auto& participant) { return participant.CommitPending; });
    }

    LocationDirectory::DispatchDependencies LocationDependencies(
        std::span<const std::shared_ptr<LocationDirectory::WorkTicket>> before = {}) const {
        return {LocationTransaction,
            std::span(ProtectedLocationObjects.data(), ProtectedLocationCount), before};
    }

    void ReleaseRetiringCommandCells() const noexcept {
        for (const auto& target : Targets) {
            if (!target->RetirementTarget) continue;
            if (auto object = target->IdentityValue.lock())
                ReleaseCAbiObjectLifetimeCells(target->IdentityOwner, target->World, object);
        }
    }

    void ReleaseTargets(bool retainIdentity = false) noexcept {
        Participants.clear();
        if (retainIdentity) {
            for (auto& target : Targets) {
                // Terminal identity markers must not keep the callback payload's
                // strong object reference after production takes over retirement.
                target->PrepareDispatch.reset();
                target->CommitDispatch.reset();
                target->AbortDispatch.reset();
                if (target->Location) for (auto* ticket : {&target->PrepareTicket, &target->CaptureTicket,
                    &target->CommitTicket, &target->AbortTicket}) {
                    LocationObjectFactoryAccess::DiscardQuiesceTicket(target->Location, *ticket);
                    ticket->reset();
                }
                std::visit([](auto& entry) { entry = std::decay_t<decltype(entry)>{}; }, target->Record);
            }
        } else Targets.clear();
        LastLocationPrepare.reset();
        for (auto& object : ProtectedLocationObjects) object.reset();
        ProtectedLocationCount = 0;
        CaptureWorlds.clear();
        ScopeBindings.clear();
        // Vector capacities remain owned by this transaction until its last
        // handle is released; StorageBudget must remain charged with them.
    }
};

template <typename Participant>
inline void AppendQuiesceBlocker(WorldQuiesceCommitReport& report,
    const Participant& participant,
    const abi::ModuleError& error) noexcept {
    if (report.BlockerCount == report.Blockers.size()) { ++report.DroppedBlockers; return; }
    auto& blocker = report.Blockers[report.BlockerCount++];
    using Kind = typename Participant::Kind;
    blocker.Kind = participant.ObjectKind == Kind::Control ? WorldQuiesceParticipantKind::Control :
        participant.ObjectKind == Kind::System ? WorldQuiesceParticipantKind::System : WorldQuiesceParticipantKind::Launcher;
    blocker.Type = participant.Type; blocker.Owner = participant.Owner;
    blocker.Scope = participant.Scope; blocker.Error = error;
}

const TyeObjectLifecycleV2* CAbiQuiesceLifecycle(
    const ControlDescriptorSnapshot& descriptor) noexcept;

const TyeObjectLifecycleV2* CAbiQuiesceLifecycle(
    const SystemDescriptorSnapshot& descriptor) noexcept;

const TyeObjectLifecycleV2* CAbiQuiesceLifecycle(
    const LauncherDescriptorSnapshot& descriptor) noexcept;

template <typename Participant, typename Invoke>
bool InvokeQuiesceParticipant(Participant& participant, abi::QuiesceTransactionHandle token,
    abi::ModuleError& error, QuiesceCall call, Invoke&& invoke, std::uint64_t waitDeadlineNs = 0,
    bool* pending = nullptr, bool allowAdmission = true) noexcept {
    if (pending) *pending = false;
    auto* target = participant.TargetRecord;
    if (!target || !target->Location) return invoke();
    if (call == QuiesceCall::Commit && target->CommitReturned) {
        abi::SetModuleError(&error, "world.location_commit_exit_unproven", "The successful Commit callback cannot be invoked twice.");
        return false;
    }
    const auto& ticket = call == QuiesceCall::Prepare ? target->PrepareTicket :
        call == QuiesceCall::Commit ? target->CommitTicket : target->AbortTicket;
    try {
        if (call != QuiesceCall::Prepare) {
            LocationObjectFactoryAccess::DiscardQuiesceTicket(target->Location, target->PrepareTicket);
            LocationObjectFactoryAccess::DiscardQuiesceTicket(target->Location, target->CaptureTicket);
        }
        const auto& dispatch = call == QuiesceCall::Prepare ? target->PrepareDispatch :
            call == QuiesceCall::Commit ? target->CommitDispatch : target->AbortDispatch;
        if (!dispatch || dispatch->Context.Transaction != token || dispatch->Value.get() != participant.Storage) {
            abi::SetModuleError(&error, "world.location_quiesce_identity", "Original prepared payload and transaction required."); return false;
        }
        auto driven = LocationObjectFactoryAccess::DispatchQuiesceCurrent(target->Location, ticket,
            target->AllowRemote, waitDeadlineNs, pending, allowAdmission);
        if (!driven) {
            abi::SetModuleError(&error, driven.GetError().Code().data(), driven.GetError().Message().data()); return false;
        }
        const bool accepted = dispatch->Accepted;
        if (call == QuiesceCall::Prepare) {
            target->PrepareObserved = true;
            if (accepted) participant.Prepared = true;
        }
        if (call == QuiesceCall::Commit && accepted) target->CommitReturned = true;
        error = dispatch->Error;
        if (!dispatch->ProvedComplete(ticket)) {
            abi::SetModuleError(&error, "world.location_quiesce_exit_unproven",
                "Quiesce success requires the original completed invocation and tail.");
            return false;
        }
        return accepted && dispatch->Finished;
    } catch (...) {
        LocationObjectFactoryAccess::Retain(target->Location);
        abi::SetModuleError(&error, "world.location_quiesce_retained", "An unproven callback exit retains its original target.");
        return false;
    }
}

template <typename Participant>
bool PrepareQuiesceParticipant(
    Participant& participant,
    const abi::ObjectQuiesceContext& context,
    abi::ModuleError& error, std::uint64_t waitDeadlineNs = 0) noexcept {
    return InvokeQuiesceParticipant(participant, context.Transaction, error, QuiesceCall::Prepare, [&] {
    if (participant.CAbiLifecycle != nullptr) {
        TyeAbiModuleError cError{};
        const TyeAbiObjectQuiesceContext cContext{
            sizeof(TyeAbiObjectQuiesceContext),
            static_cast<std::uint32_t>(context.Reason),
            ToCAbi(context.Transaction),
            ToCAbi(context.Owner),
            ToCAbi(context.World),
            {0, 0},
        };
        const auto accepted = participant.CAbiLifecycle->PrepareQuiesce(
            participant.CAbiLifecycle->Context,
            participant.Storage,
            &cContext,
            &cError);
        if (accepted == 0) {
            SetModuleError(&error, cError.Code, cError.Message);
        }
        return accepted != 0;
    }
    if (!participant.Prepare && !participant.Commit && !participant.Abort)
        return participant.AccessSession != nullptr;
    return participant.Prepare != nullptr &&
           participant.Prepare(participant.Storage, &context, &error) != 0;
    }, waitDeadlineNs);
}

template <typename Participant>
bool CommitQuiesceParticipant(
    Participant& participant,
    abi::QuiesceTransactionHandle transaction,
    abi::ModuleError& error, bool* pending = nullptr, bool allowAdmission = true) noexcept {
    return InvokeQuiesceParticipant(participant, transaction, error, QuiesceCall::Commit, [&] {
    if (participant.CAbiLifecycle != nullptr) {
        TyeAbiModuleError cError{};
        const auto accepted = participant.CAbiLifecycle->CommitQuiesce(
            participant.CAbiLifecycle->Context,
            participant.Storage,
            ToCAbi(transaction),
            &cError);
        if (accepted == 0) {
            SetModuleError(&error, cError.Code, cError.Message);
        }
        return accepted != 0;
    }
    if (!participant.Prepare && !participant.Commit && !participant.Abort)
        return participant.AccessSession != nullptr;
    return participant.Commit != nullptr &&
           participant.Commit(participant.Storage, transaction, &error) != 0;
    }, 0, pending, allowAdmission);
}

template <typename Participant>
bool AbortQuiesceParticipant(
    Participant& participant,
    abi::QuiesceTransactionHandle transaction,
    abi::ModuleError& error, bool* pending = nullptr) noexcept {
    return InvokeQuiesceParticipant(participant, transaction, error, QuiesceCall::Abort, [&] {
    if (participant.CAbiLifecycle != nullptr) {
        TyeAbiModuleError cError{};
        const auto accepted = participant.CAbiLifecycle->AbortQuiesce(
            participant.CAbiLifecycle->Context,
            participant.Storage,
            ToCAbi(transaction),
            &cError);
        if (accepted == 0) {
            SetModuleError(&error, cError.Code, cError.Message);
        }
        return accepted != 0;
    }
    if (!participant.Prepare && !participant.Commit && !participant.Abort)
        return participant.AccessSession != nullptr;
    return participant.Abort != nullptr &&
           participant.Abort(participant.Storage, transaction, &error) != 0;
    }, 0, pending);
}

// One factory result carries the same records consumed by the ordinary
// candidate, publication and cancellation owners. It owns no separate registry.
struct WorldManager::PreparedSourceObject final {
    std::optional<ContextEntry> Control;
    std::optional<SystemContextEntry> System;
    std::optional<LauncherInstanceRecord> Launcher;
};

struct WorldChangeCandidate::State final {
    enum class Kind : std::uint8_t {
        Replacement,
        Install,
        UninstallWorld,
        UninstallStatic,
        ValidationMode,
        DestroyWorld,
        ActivateWorld,
        SourceRefresh,
    };

    struct WorldBaseline final {
        WorldHandle Handle;
        std::uint64_t RootRevision = 0;
        std::uint64_t BindingRevision = 0;
        std::uint64_t CodeRevision = 0;
        tye::ValidationMode Validation = tye::ValidationMode::Debug;
        WorldState State = WorldState::Running;
    };

    struct StagedWorld final {
        WorldHandle Handle;
        std::unordered_map<TypeId, ContextEntry> Controls;
        std::unordered_map<TypeId, SystemContextEntry> Systems;
        ModuleCodeLifetimeMap BindingLifetimes;
        std::unordered_map<ModuleHandle, ModuleGenerationOwner, HandleHash<ModuleHandle>> Bindings;
    };

    struct PreparedHostConnection final {
        ISystemHost* Host = nullptr;
        ISystemHost* Parent = nullptr;
        BoundaryContract Boundary;
        SystemHostConnectionToken Token;
        std::shared_ptr<ISystemHost> Lifetime;
        std::shared_ptr<LocationObjectConstruction> Location;
    };

    struct ResidentHostConnection final {
        ISystemHost* Host = nullptr;
        ISystemHost* Parent = nullptr;
        BoundaryContract Boundary;
    };

    WorldManager* Manager = nullptr;
    State* PreviousCandidate = nullptr;
    State* NextCandidate = nullptr;
    explicit State(WorldManager& manager) noexcept : Manager(&manager), NextCandidate(manager._candidates) {
        if (NextCandidate) NextCandidate->PreviousCandidate = this;
        manager._candidates = this;
    }
    void UnlinkCandidate() noexcept {
        if (!Manager) return;
        if (PreviousCandidate) PreviousCandidate->NextCandidate = NextCandidate;
        else Manager->_candidates = NextCandidate;
        if (NextCandidate) NextCandidate->PreviousCandidate = PreviousCandidate;
        PreviousCandidate = NextCandidate = nullptr;
    }
    Kind Change = Kind::Replacement;
    struct SourceRefresh final {WorldHandle World;TypeId Type=0;ModuleGenerationOwner Owner;std::shared_ptr<ISystemHost> Before,After;};
    std::optional<SourceRefresh> RefreshedSource;
    std::vector<SourceRefresh> ReboundSources;
    ModuleGenerationOwner PreviousOwner;
    ModuleGenerationOwner CandidateOwner;
    std::shared_ptr<const void> GenerationMetadata;
    // Refund only after the charged candidate containers have been destroyed.
    std::shared_ptr<const BudgetReservation> PreparationStorage;
    std::shared_ptr<const LocationPreparationInputs> LocationInputs;
    std::shared_ptr<LocationDirectory::WorkTicket> LastLocationPreparation;
    std::uint64_t PreparationDeadlineNs = 0;
    std::unordered_map<TypeId, ContextEntry> StagedStatics;
    std::unordered_map<TypeId, SystemContextEntry> StagedStaticSystems;
    std::vector<StagedWorld> StagedWorlds;
    std::unordered_map<
        ModuleHandle,
        ModuleGenerationOwner,
        HandleHash<ModuleHandle>> StagedBindings;
    ModuleCodeLifetimeMap StagedStaticBindingLifetimes;
    std::vector<ModuleCodeLifetimeMap::node_type> RetiredBindingLifetimes;
    std::vector<WorldBaseline> WorldBaselines;
    std::vector<PreparedHostConnection> PreparedHosts;
    std::vector<ResidentHostConnection> ResidentHosts;
    struct RetiringCommand final {LogicalCommandId Id;ModuleGenerationOwner Owner;WorldHandle World;};
    BudgetReservation RetiringCommandStorage;
    std::vector<RetiringCommand> RetiringCommands;
    std::vector<std::shared_ptr<void>> RetiredControls;
    std::vector<std::shared_ptr<void>> RetiredSystems;
    std::vector<std::shared_ptr<void>> ProjectedHostPorts;
    std::vector<const void*> ExcludedHostPorts;
    LauncherInstanceMap StagedLauncherInstances;
    LauncherBindingMap StagedLauncherBindings;
    std::vector<LauncherInstanceKey> ExcludedLauncherInstances;
    std::vector<std::uint64_t> ExcludedLauncherBindings;
    std::vector<LauncherInstanceMap::node_type> RetiredLauncherInstances;
    std::vector<LauncherBindingMap::node_type> RetiredLauncherBindings;
    std::optional<World> RetiredWorld;
    WorldHandle DestroyedWorld;
    WorldHandle ActivatedWorld;
    std::size_t OwnedStaticControlCount = 0;
    std::size_t OwnedStaticSystemCount = 0;
    std::size_t OwnedLocalControlCount = 0;
    std::size_t OwnedLocalSystemCount = 0;
    bool AffectsStatic = false;
    std::uint64_t StaticRootRevision = 0;
    bool StaticBindingRemovedForPlan = false;
    bool WorldBindingMovedForPlan = false;
    bool GenerationBindingsChangedForPlan = false;
    bool Preflighted = false;
    bool TopologyActivated = false;
    bool TopologyProjected = false;
    bool CandidatePlanBuilt = false;
    const RuntimePlanSnapshot* AccessPlan = nullptr;
    BudgetReservation AccessIndexBudget;
    std::unique_ptr<const HostCommandAccessGrantSet*[]> AccessSets;
    std::size_t AccessSetCount = 0;
    bool Committed = false;
    bool OwnerWideQuiescence = false;
    WorldQuiesceTransaction ObjectQuiesce;
    tye::ValidationMode CandidateValidation = tye::ValidationMode::Debug;

    void ClearAccessProjection() noexcept {
        AccessPlan = nullptr;
        AccessSets.reset();
        AccessSetCount = 0;
        AccessIndexBudget = {};
    }

    ~State() {
        UnlinkCandidate();
        if (!Committed && Manager != nullptr && ObjectQuiesce.IsValid() &&
            ObjectQuiesce.Phase() == WorldQuiescePhase::Prepared) {
            static_cast<void>(
                Manager->AbortInstanceQuiescence(ObjectQuiesce));
        }
        if (Committed) {
            RetiredControls.clear();
            RetiredSystems.clear();
            RetiredLauncherBindings.clear();
            RetiredLauncherInstances.clear();
            RetiredBindingLifetimes.clear();
            return;
        }
        if (TopologyActivated) {
            return;
        }
        for (auto& prepared : PreparedHosts) {
            if (prepared.Host != nullptr) {
                prepared.Host->CancelPreparedConnect(prepared.Token);
            }
        }
        PreparedHosts.clear();
        for (auto& staged : StagedWorlds) {
            RetireAccessEntries(staged.Systems);
            RetireAccessEntries(staged.Controls);
            staged.Systems.clear();
            staged.Controls.clear();
            staged.BindingLifetimes.clear();
        }
        RetireAccessEntries(StagedStaticSystems);
        RetireAccessEntries(StagedStatics);
        StagedStaticSystems.clear();
        StagedStatics.clear();
        for (auto& [identity, binding] : StagedLauncherBindings) {
            static_cast<void>(identity);
            binding.View.State = abi::LauncherBindingState::Cancelled;
            binding.Context.Binding = binding.View;
        }
        StagedLauncherBindings.clear();
        RetireAccessEntries(StagedLauncherInstances);
        StagedLauncherInstances.clear();
        ProjectedHostPorts.clear();
    }
};
} // namespace tye
