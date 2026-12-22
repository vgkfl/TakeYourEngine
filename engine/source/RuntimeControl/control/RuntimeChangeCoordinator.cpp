#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeChangeCoordinator.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <limits>
#include <new>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <common/include/coreOnly/tye/common/BudgetLedger.hpp>
#include <common/include/coreOnly/tye/common/CheckedIdentity.hpp>
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeControlTestHooks.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldManager.hpp>

namespace tye {
namespace {
std::atomic<runtime_control_test::PendingBudgetStorageHook> PendingBudgetStorageHookForTesting{nullptr};

std::atomic<runtime_control_test::BuildDispatchHook> BuildDispatchHookForTesting{nullptr};
std::atomic<runtime_control_test::PrepareSnapshotHook> PrepareSnapshotHookForTesting{nullptr};
class PrepareSnapshotObservation final {
public:
    void Begin() noexcept {
        _hook = PrepareSnapshotHookForTesting.load(std::memory_order_acquire);
        if (_hook) _hook(true);
    }
    ~PrepareSnapshotObservation() { if (_hook) _hook(false); }
private:
    runtime_control_test::PrepareSnapshotHook _hook = nullptr;
};

class BuildDispatchObservation final {
public:
    explicit BuildDispatchObservation(bool selection) noexcept
        : _hook(BuildDispatchHookForTesting.load(std::memory_order_acquire)), _selection(selection) {
        if (_hook) _hook(selection ? runtime_control_test::BuildDispatchPhase::SelectionBegin :
            runtime_control_test::BuildDispatchPhase::SubmissionBegin);
    }
    ~BuildDispatchObservation() {
        if (_hook) _hook(_selection ? runtime_control_test::BuildDispatchPhase::SelectionEnd :
            runtime_control_test::BuildDispatchPhase::SubmissionEnd);
    }
private:
    runtime_control_test::BuildDispatchHook _hook;
    bool _selection;
};

Error StateBudgetFailure(bool perChange) {
    return perChange
        ? Error{"runtime.change_state_budget_exhausted", "The captured module state exceeds maxStateMiBPerChange."}
        : Error{"runtime.total_state_budget_exhausted", "Pending runtime changes exceed maxStateMiB."};
}

Error RequestIdentityExhausted() {
    return {"runtime.request_identity_exhausted",
        "The coordinator exhausted its non-reusable request identities."};
}

Result<std::vector<WorldManager::LocationQuiesceTarget>> SelectCandidateSources(
    WorldManager& worlds,
    const std::shared_ptr<const service::ModuleSourcePreparation>& proof,
    const WorldManager::OwnedStateSnapshot& captured) {
    using Output = Result<std::vector<WorldManager::LocationQuiesceTarget>>;
    std::vector<WorldManager::LocationQuiesceTarget> result;
    if (!proof) return Output::Success(std::move(result));
    const auto append = [&](WorldHandle world) -> Result<void> {
        auto selected = worlds.SelectSourceTargets(world, proof);
        if (!selected) return Result<void>::Failure(selected.GetError());
        for (auto& entry : selected.Value()) {
            // A shared launcher is selected by each scope that needs it.
            if (entry.Request.Launcher() &&
                std::any_of(result.begin(), result.end(), [&](const auto& existing) {
                    return existing.Request.Launcher() == entry.Request.Launcher();
                })) continue;
            if (result.size() == 64)
                return Result<void>::Failure("world.candidate_source_capacity", "Source selection exceeds the bounded transaction inventory.");
            result.push_back(std::move(entry));
        }
        return Result<void>::Success();
    };
    try {
        if (captured.HadStaticScope) {
            auto selected = append({});
            if (!selected) return Output::Failure(selected.GetError());
        }
        for (const auto& scope : captured.Worlds) {
            auto selected = append(scope.Handle);
            if (!selected) return Output::Failure(selected.GetError());
        }
        return Output::Success(std::move(result));
    } catch (...) {
        return Output::Failure("world.candidate_source_allocation", "Could not retain the bounded Source selection.");
    }
}

enum class RuntimeChangeKind : std::uint8_t {
    InstallWorld,
    InstallStatic,
    UninstallWorld,
    UninstallStatic,
    Reload,
    ScopedReload,
    Unload,
    ValidationMode,
    DestroyWorld,
    ActivateWorld,
    SourceRefresh,
};

enum class PublicationClaimState : std::uint8_t {
    Open,
    // QueuePublication owns this short arm phase while its slot remains
    // Preparing.  Cancellation may claim it, but a boundary cannot observe
    // the slot until the arm callback has returned and the claim is reopened.
    Arming,
    Claimed,
    Cancelled,
};

enum class BoundaryFailureReason : std::uint8_t {
    Invariant,
    ConsumerCredentialsActive,
    QuiescenceTargetsChanged,
};

static_assert(std::atomic<BoundaryFailureReason>::is_always_lock_free);

Error DescribeBoundaryFailure(BoundaryFailureReason reason) {
    switch (reason) {
        case BoundaryFailureReason::ConsumerCredentialsActive:
            return Error{
                "runtime.consumer_credentials_active",
                "The previous module generation still has active Control binding credentials."};
        case BoundaryFailureReason::QuiescenceTargetsChanged:
            return Error{
                "world.quiescence_targets_changed",
                "The original retirement inventory changed before the publication claim."};
        default:
            return Error{
                "runtime.boundary_commit_invariant_failed",
                "A preflighted no-fail publication no longer matched its active baseline."};
    }
}

bool IsSettled(RuntimeChangeState state) noexcept {
    return state == RuntimeChangeState::Published ||
           state == RuntimeChangeState::Failed ||
           state == RuntimeChangeState::Cancelled;
}

bool IsWorldOnlyChange(RuntimeChangeKind kind) noexcept {
    return kind == RuntimeChangeKind::ValidationMode || kind==RuntimeChangeKind::SourceRefresh ||
           kind == RuntimeChangeKind::DestroyWorld ||
           kind == RuntimeChangeKind::ActivateWorld;
}

bool IsBuildActive(ExecutionBuildState state) noexcept {
    return state == ExecutionBuildState::Pending;
}

Result<RuntimeChangeTicket> AbortPreparedAsyncQuiesceOnFailure(
    Scheduler& scheduler,
    std::shared_ptr<AsyncQuiesceTransaction>& transaction,
    const Error& failure) {
    if (transaction == nullptr) {
        return Result<RuntimeChangeTicket>::Failure(failure);
    }
    auto aborted = scheduler.AbortAsyncQuiesce(transaction);
    transaction.reset();
    if (!aborted) {
        return Result<RuntimeChangeTicket>::Failure(Error::Compose(
            "runtime.async_quiesce_prepare_rollback_failed",
            {"Runtime change preparation failed with [", failure.Code(),
             "] and the prepared async admission scope could not Abort: [",
             aborted.GetError().Code(), "] ", aborted.GetError().Message()}));
    }
    return Result<RuntimeChangeTicket>::Failure(failure);
}

BudgetReservation HoldEmergencyBudget(
    BudgetLedger* budget,
    BudgetAdmissionCategory category,
    TypeId domain,
    const RuntimeChangeTicket& ticket) noexcept {
    if (budget == nullptr) return {};
    auto reserved = budget->Reserve(BudgetReservationRequest{
        BudgetSubsystem::Runtime,
        category,
        BudgetValueKind::Estimated,
        1,
        1,
        BudgetScopeOwner{
            domain,
            ticket.RequestGeneration,
            ticket.Module.Generation},
        ticket.RequestGeneration,
        0,
        BudgetEmergencyStorageBytesPerReservation,
    });
    if (!reserved) return {};
    auto token = std::move(reserved).Value();
    if (!token.Commit()) return {};
    return token;
}

bool IsWorldBaselineChange(std::string_view code) noexcept {
    return code == "world.replacement_baseline_changed" ||
           code == "world.install_baseline_changed" ||
           code == "world.uninstall_baseline_changed" ||
           code == "world.static_install_baseline_changed" ||
           code == "world.static_uninstall_baseline_changed" ||
           code == "world.validation_baseline_changed" ||
           code == "world.destroy_baseline_changed";
}

bool ShouldFailPendingChangeAllocation(const char* stage) noexcept {
    const auto* requested =
        std::getenv("TYE_TEST_RUNTIME_CHANGE_ALLOCATION_FAILURE");
    return requested != nullptr && stage != nullptr &&
           std::string_view(requested) == stage;
}

std::size_t StateBytes(
    const WorldManager::OwnedStateSnapshot& snapshot) noexcept {
    std::size_t result = 0;
    const auto append = [&](const auto& values) {
        for (const auto& [type, bytes] : values) {
            static_cast<void>(type);
            if (bytes.size() > static_cast<std::size_t>(-1) - result) {
                result = static_cast<std::size_t>(-1);
                return;
            }
            result += bytes.size();
        }
    };
    append(snapshot.StaticControls);
    append(snapshot.StaticSystems);
    append(snapshot.StaticLaunchers);
    for (const auto& world : snapshot.Worlds) {
        append(world.Controls);
        append(world.Systems);
    }
    return result;
}

std::size_t SaturatingMultiply(
    std::size_t value,
    std::size_t multiplier) noexcept {
    if (multiplier != 0 &&
        value > std::numeric_limits<std::size_t>::max() / multiplier) {
        return std::numeric_limits<std::size_t>::max();
    }
    return value * multiplier;
}

}  // namespace

static_assert(
    std::is_nothrow_move_constructible_v<RuntimeChangeAttemptEvidence>);
static_assert(
    std::is_nothrow_move_assignable_v<RuntimeChangeAttemptEvidence>);

void RuntimeChangeAttemptHistory::Record(
    ExecutionBuildTicket parent,
    ExecutionBuildTicket ticket,
    std::optional<Error> rootFailure,
    bool rejectStorage) noexcept {
    if (_sequence == std::numeric_limits<std::uint64_t>::max()) {
        RecordMissing();
        return;
    }
    const auto sequence = _sequence + 1;
    if (rejectStorage) {
        RecordMissing();
        return;
    }

    RuntimeChangeAttemptEvidence evidence{
        sequence,
        parent,
        ticket,
        std::move(rootFailure),
    };
    const auto capacity = _attempts.size();
    std::size_t destination = 0;
    if (_count < capacity) {
        destination = (_start + _count) % capacity;
        ++_count;
    } else {
        destination = _start;
        _start = (_start + 1) % capacity;
        if (_dropped != std::numeric_limits<std::uint64_t>::max()) {
            ++_dropped;
        }
        _evidenceIncomplete = true;
    }
    _attempts[destination] = std::move(evidence);
    _sequence = sequence;
}

void RuntimeChangeAttemptHistory::RecordMissing() noexcept {
    if (_sequence != std::numeric_limits<std::uint64_t>::max()) {
        ++_sequence;
    }
    if (_dropped != std::numeric_limits<std::uint64_t>::max()) {
        ++_dropped;
    }
    _evidenceIncomplete = true;
}

void RuntimeChangeAttemptHistory::CopyTo(
    RuntimeChangeStatus& status) const {
    status.RebaseSequence = _sequence;
    status.RebaseAttemptCount = _count;
    status.DroppedRebaseAttempts = _dropped;
    status.EvidenceIncomplete = _evidenceIncomplete;
    status.NextRebaseAttempt =
        _sequence == std::numeric_limits<std::uint64_t>::max()
            ? _sequence
            : _sequence + 1;
    if (_count == 0) {
        status.OldestRebaseAttempt = status.NextRebaseAttempt;
        return;
    }
    status.OldestRebaseAttempt = _attempts[_start].Attempt;
    for (std::size_t index = 0; index < _count; ++index) {
        status.RebaseAttempts[index] =
            _attempts[(_start + index) % _attempts.size()];
    }
    const auto& latest = status.RebaseAttempts[_count - 1];
    status.RebaseFromBuild = latest.ParentTicket;
    status.RebaseToBuild = latest.Ticket;
    status.RebaseCause = latest.RootFailure;
}

struct RuntimeChangeCoordinator::PendingChange final {
    ~PendingChange() {
        if (!Registered && Coordinator != nullptr) {
            RuntimeChangeCoordinator::CleanupChange(*this);
        }
    }

    // Retained scope capacity and candidate/reference values retire before
    // their original transaction estimate, including final history pruning.
    std::shared_ptr<BudgetReservation> Budget;
    RuntimeChangeCoordinator* Coordinator = nullptr;
    ModuleManager* Modules = nullptr;
    WorldManager* Worlds = nullptr;
    Scheduler* Scheduling = nullptr;
    RuntimeChangeTicket Ticket;
    RuntimeChangeKind Kind = RuntimeChangeKind::Reload;
    WorldHandle World;
    ValidationMode RequestedValidation = ValidationMode::Debug;
    TypeId SourceType=0;
    ModuleGenerationOwner SourceOwner;
    std::optional<ModuleChangeCandidate> ModuleCandidate;
    std::optional<ModuleUnloadCandidate> UnloadCandidate;
    WorldChangeCandidate WorldCandidate;
    bool HasWorldCandidate = false;
    std::shared_ptr<const RuntimePlanSnapshot> Plan;
    std::size_t StateBytes = 0;
    bool ModuleStateMigrationAccounted = false;
    ExecutionBuildTicket BuildTicket;
    std::shared_ptr<AsyncQuiesceTransaction> AsyncQuiesce;
    bool AsyncQuiesceCommitted = false;
    bool AsyncQuiesceDeferred = false;
    ModuleGenerationOwner DeferredAsyncOwner;
    WorldHandle DeferredAsyncWorld;
    AsyncCancelReason DeferredAsyncReason = AsyncCancelReason::Quiesce;
    std::vector<WorldHandle> SuspendedWorlds;
    std::atomic<RuntimeChangeState> State{
        RuntimeChangeState::WaitingToCompile};
    std::atomic<bool> Finalized{false};
    std::atomic<bool> PublicationStarted{false};
    std::atomic<bool> ExecutionSwapped{false};
    std::atomic<PublicationClaimState> PublicationClaim{
        PublicationClaimState::Open};
    // The scalar is the publication gate. The adjacent fields are written
    // before it is published and let the boundary validate the candidate
    // identity without doing fallible work in the mutation section.
    std::atomic<std::uint64_t> ReadyToken{0};
    std::uint64_t ReadyRequestGeneration = 0;
    RuntimeChangeKind ReadyKind = RuntimeChangeKind::Reload;
    ExecutionBuildTicket ReadyBuildTicket;
    std::uint64_t ReadyPlanGeneration = 0;
    ExecutionPlanVersion ReadyPlanVersion;
    ModuleGenerationOwner ReadyModuleOwner;
    std::uint64_t ReadyModulePreflightGeneration = 0;
    std::uint64_t ReadyCapabilityRevision = 0;
    std::uint64_t ReadyWorldFingerprint = 0;
    std::uint64_t ReadySchedulerRevision = 0;
    // Set by Rebase when a Scheduler closure became stale.  The evidence is
    // exposed through Query and consumed by RuntimeControl, which translates
    // the coordinator's actual ticket back to the caller's public ticket.
    RuntimeChangeAttemptHistory RebaseHistory;
    std::optional<Error> PendingRebaseCause;
    ExecutionBuildTicket PendingRebaseFromBuild;
    // Scheduler can supersede a queued closure while the control thread is
    // inside its preparation pass.  Keep the cause locally so history
    // trimming cannot erase the only evidence before Poll() gets a chance to
    // rebase the same public transaction.
    std::atomic<bool> SupersedePending{false};
    std::size_t RetirementSlot = static_cast<std::size_t>(-1);
    std::atomic<bool> RetirementReady{false};
    std::atomic<bool> RetirementDrained{true};
    std::atomic<bool> CleanupPending{false};
    std::atomic<bool> BoundaryCommitFailed{false};
    std::atomic<bool> BoundaryCommitBusy{false};
    std::atomic<bool> RetirementBlocked{false};
    std::atomic<bool> CleanupComplete{false};
    std::atomic<bool> TerminalHistoryAcknowledged{false};
    bool Registered = false;
    mutable std::mutex StatusMutex;
    // Derived identity is updated only by management at registration/build/
    // rebase points; Query never inspects mutable candidate ownership.
    ModuleGenerationOwner ObservedOwner;
    ExecutionBuildTicket ObservedBuildTicket;
    std::atomic<std::uint64_t> ActiveClosure{0};
    std::optional<Error> Failure;
    // The boundary writes only bounded evidence. Error strings are created
    // by the control-side consumer, never under a boundary mutex.
    std::atomic<BoundaryFailureReason> BoundaryFailure{
        BoundaryFailureReason::Invariant};
    std::array<
        RuntimeRetirementBlockerEvidence,
        RuntimeChangeStatus::MaximumRetirementBlockers> RetirementBlockers{};
    std::size_t RetirementBlockerCount = 0;
    std::size_t DroppedRetirementBlockers = 0;
    void SetProgress(RuntimeChangeState next) noexcept {
        auto current = State.load(std::memory_order_acquire);
        while (!IsSettled(current) && !Finalized.load(std::memory_order_acquire)) {
            if (State.compare_exchange_weak(current, next, std::memory_order_acq_rel)) return;
        }
    }

    bool ClaimTerminal(bool publicationRejected) noexcept {
        auto claim = PublicationClaim.load(std::memory_order_acquire);
        while (claim != PublicationClaimState::Cancelled) {
            if (claim == PublicationClaimState::Claimed && !publicationRejected) return false;
            if (PublicationClaim.compare_exchange_weak(claim, PublicationClaimState::Cancelled,
                    std::memory_order_acq_rel)) break;
        }
        return !Finalized.exchange(true, std::memory_order_acq_rel);
    }
};

struct RuntimeChangeCoordinator::PublicationLease final {
    std::shared_ptr<PendingChange> Pending;
    std::shared_ptr<BudgetReservation> Budget;
    std::uint64_t Attempt = 0;
    ~PublicationLease() {
        if (!Pending || Attempt == 0) return;
        auto* pending = Pending.get();
        // The original retirement slot retains Pending until ActiveClosure is
        // zero. Return our own pins before publishing that final proof: Stop
        // may destroy the coordinator and ledger immediately after observing it.
        Pending.reset();
        Budget.reset();
        auto expected = Attempt;
        // A new attempt may start only after this exact lease has closed.
        if (!pending->ActiveClosure.compare_exchange_strong(
                expected, 0, std::memory_order_release, std::memory_order_relaxed)) {
            std::terminate();
        }
    }
};

void RuntimeChangeCoordinator::RefreshObservation(PendingChange& pending) {
    const auto owner = pending.ModuleCandidate ? pending.ModuleCandidate->CandidateOwner()
        : pending.UnloadCandidate ? pending.UnloadCandidate->Owner()
        : pending.HasWorldCandidate ? pending.WorldCandidate.CandidateOwner()
        : pending.ReadyModuleOwner;
    std::lock_guard lock(pending.StatusMutex);
    pending.ObservedOwner = owner;
    pending.ObservedBuildTicket = pending.BuildTicket;
}

struct RuntimeChangeCoordinator::RuntimeRetirementSlot final {
    std::shared_ptr<PendingChange> Owner;
    std::atomic<PendingChange*> Visible{nullptr};
};


class RuntimeChangeCoordinator::ManagementClaim final {
public:
    explicit ManagementClaim(RuntimeChangeCoordinator& owner) noexcept
        : _owner(owner), _held(!owner._managementClaim.test_and_set(std::memory_order_acquire)) {}
    ~ManagementClaim() { if (_held) _owner._managementClaim.clear(std::memory_order_release); }
    explicit operator bool() const noexcept { return _held; }
    ManagementClaim(const ManagementClaim&) = delete;
    ManagementClaim& operator=(const ManagementClaim&) = delete;
private:
    RuntimeChangeCoordinator& _owner;
    bool _held;
};

namespace runtime_control_test {
void SetPendingBudgetStorageHook(PendingBudgetStorageHook hook) noexcept {
    PendingBudgetStorageHookForTesting.store(hook, std::memory_order_release);
}
void SetPrepareSnapshotHook(PrepareSnapshotHook hook) noexcept {
    PrepareSnapshotHookForTesting.store(hook, std::memory_order_release);
}
void SetBuildDispatchHook(BuildDispatchHook hook) noexcept {
    BuildDispatchHookForTesting.store(hook, std::memory_order_release);
}
struct CoordinatorIdentityAccess final {
    static bool Seed(RuntimeChangeCoordinator& coordinator, std::uint64_t next) noexcept {
        RuntimeChangeCoordinator::ManagementClaim claim(coordinator);
        if (!claim) return false;
        std::lock_guard lock(coordinator._mutex);
        if (next == 0 || coordinator._nextRequestGeneration == 0 || next < coordinator._nextRequestGeneration)
            return false;
        for (const auto& [generation, pending] : coordinator._pending) {
            static_cast<void>(generation);
            if (!IsSettled(pending->State.load(std::memory_order_acquire))) return false;
        }
        for (std::size_t i = 0; i < coordinator._retirementSlotCount; ++i)
            if (coordinator._retirementSlots[i].Owner) return false;
        coordinator._nextRequestGeneration = next;
        return true;
    }
};
bool SeedNextCoordinatorRequestIdentityForTesting(RuntimeChangeCoordinator& coordinator, std::uint64_t next) noexcept {
    return CoordinatorIdentityAccess::Seed(coordinator, next);
}
} // namespace runtime_control_test

Result<RuntimeChangeTicket> RuntimeChangeCoordinator::Install(WorldHandle world, ModuleHandle module) {
    ManagementClaim claim(*this);
    if (!claim) return Result<RuntimeChangeTicket>::Failure(
        "runtime.change_management_busy",
        "Another management operation owns runtime change preparation.");
    return InstallImpl(world, module);
}

Result<RuntimeChangeTicket> RuntimeChangeCoordinator::InstallStatic(ModuleHandle module) {
    ManagementClaim claim(*this);
    if (!claim) return Result<RuntimeChangeTicket>::Failure(
        "runtime.change_management_busy",
        "Another management operation owns runtime change preparation.");
    return InstallStaticImpl(module);
}

Result<RuntimeChangeTicket> RuntimeChangeCoordinator::Uninstall(WorldHandle world, ModuleHandle module) {
    ManagementClaim claim(*this);
    if (!claim) return Result<RuntimeChangeTicket>::Failure(
        "runtime.change_management_busy",
        "Another management operation owns runtime change preparation.");
    return UninstallImpl(world, module);
}

Result<RuntimeChangeTicket> RuntimeChangeCoordinator::UninstallStatic(ModuleHandle module) {
    ManagementClaim claim(*this);
    if (!claim) return Result<RuntimeChangeTicket>::Failure(
        "runtime.change_management_busy",
        "Another management operation owns runtime change preparation.");
    return UninstallStaticImpl(module);
}

Result<RuntimeChangeTicket> RuntimeChangeCoordinator::RequestReload(ModuleHandle module) {
    ManagementClaim claim(*this);
    if (!claim) return Result<RuntimeChangeTicket>::Failure(
        "runtime.change_management_busy",
        "Another management operation owns runtime change preparation.");
    return RequestReloadImpl(module);
}

Result<RuntimeChangeTicket> RuntimeChangeCoordinator::RequestReload(WorldHandle world, ModuleHandle module) {
    ManagementClaim claim(*this);
    if (!claim) return Result<RuntimeChangeTicket>::Failure(
        "runtime.change_management_busy",
        "Another management operation owns runtime change preparation.");
    return RequestReloadImpl(world, module);
}

Result<RuntimeChangeTicket> RuntimeChangeCoordinator::RequestUnload(ModuleHandle module) {
    ManagementClaim claim(*this);
    if (!claim) return Result<RuntimeChangeTicket>::Failure(
        "runtime.change_management_busy",
        "Another management operation owns runtime change preparation.");
    return RequestUnloadImpl(module);
}

Result<RuntimeChangeTicket> RuntimeChangeCoordinator::RequestValidationMode(WorldHandle world, ValidationMode validation) {
    ManagementClaim claim(*this);
    if (!claim) return Result<RuntimeChangeTicket>::Failure(
        "runtime.change_management_busy",
        "Another management operation owns runtime change preparation.");
    return RequestValidationModeImpl(world, validation);
}

Result<RuntimeChangeTicket> RuntimeChangeCoordinator::RequestSourceRefresh(WorldHandle world,TypeId type,ModuleGenerationOwner owner){
    ManagementClaim claim(*this);if(!claim)return Result<RuntimeChangeTicket>::Failure("runtime.change_management_busy","Another operation owns runtime source preparation.");
    auto reserved=ReserveWorldRequest(world);if(!reserved)return Result<RuntimeChangeTicket>::Failure(reserved.GetError());
    auto allocated=AllocatePendingChange({},nullptr,world);if(!allocated)return Result<RuntimeChangeTicket>::Failure(allocated.GetError());auto pending=std::move(allocated).Value();
    auto candidate=_worlds.PrepareSourceRefresh(world,type,owner);if(!candidate)return Result<RuntimeChangeTicket>::Failure(candidate.GetError());
    auto plan=_worlds.BuildCandidatePlan(candidate.Value(),_budget);if(!plan){_worlds.Cancel(candidate.Value());return Result<RuntimeChangeTicket>::Failure(plan.GetError());}
    pending->Kind=RuntimeChangeKind::SourceRefresh;pending->SourceType=type;pending->SourceOwner=owner;pending->WorldCandidate=std::move(candidate).Value();pending->HasWorldCandidate=true;pending->Plan=std::move(plan).Value();return RegisterTopologyChange(std::move(pending));
}

Result<RuntimeChangeTicket> RuntimeChangeCoordinator::DestroyWorld(WorldHandle world) {
    ManagementClaim claim(*this);
    if (!claim) return Result<RuntimeChangeTicket>::Failure(
        "runtime.change_management_busy",
        "Another management operation owns runtime change preparation.");
    return DestroyWorldImpl(world);
}

Result<RuntimeChangeTicket> RuntimeChangeCoordinator::ActivateWorld(WorldHandle world) {
    ManagementClaim claim(*this);
    if (!claim) return Result<RuntimeChangeTicket>::Failure(
        "runtime.change_management_busy",
        "Another management operation owns runtime change preparation.");
    return ActivateWorldImpl(world);
}

RuntimeChangeStatus RuntimeChangeCoordinator::Poll(RuntimeChangeTicket ticket) {
    ManagementClaim claim(*this);
    return claim ? PollImpl(ticket) : Query(ticket);
}

void RuntimeChangeCoordinator::PrepareControlThread() noexcept {
    ManagementClaim claim(*this);
    if (claim) PrepareControlThreadImpl();
}

std::size_t RuntimeChangeCoordinator::DrainRetiredChanges() noexcept {
    ManagementClaim claim(*this);
    return claim ? DrainRetiredChangesImpl() : 0;
}

bool RuntimeChangeCoordinator::PrepareStop() noexcept {
    ManagementClaim claim(*this);
    return claim && PrepareStopImpl();
}

std::uint64_t RuntimeControlConfig::LocationPreparationDeadlineNs() const noexcept {
    if (LocationPreparationMilliseconds == 0) return 0;
    // Same monotonic nanosecond domain as the Host location directory.
    const auto now = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
    const auto duration = std::uint64_t{LocationPreparationMilliseconds} * 1000000;
    return duration > std::numeric_limits<std::uint64_t>::max() - now
        ? std::numeric_limits<std::uint64_t>::max() : now + duration;
}

RuntimeChangeCoordinator::RuntimeChangeCoordinator(
    ModuleManager& modules,
    WorldManager& worlds,
    Scheduler& scheduler,
    RuntimeControlConfig config,
    BudgetLedger* budget) noexcept
    : _modules(modules),
      _worlds(worlds),
      _scheduler(scheduler),
      _budget(budget),
      _config(config) {
    const auto publicationVisibility =
        _scheduler.SharedPublicationVisibilityGate();
    _publicationGateBound = _worlds.BindPublicationVisibilityGate(publicationVisibility).IsSuccess();
    // Setup is serial, before any Runtime requests or publication worker use.
    // Never move Modules to another gate after WorldManager rejected a rebind.
    if (_publicationGateBound) _modules.BindPublicationVisibilityGate(publicationVisibility);
    if (_publicationGateBound) _worlds.BindCapabilityContext(_modules.Capabilities());
    if (_config.MaxPendingChanges == 0) {
        _config.MaxPendingChanges = 1;
    }
    if (_config.MaxConcurrentBuilds == 0) {
        _config.MaxConcurrentBuilds = 1;
    }
    _config.MaxConcurrentBuilds = std::min(
        _config.MaxConcurrentBuilds, _config.MaxPendingChanges);
    if (_config.MaxStateBytes == 0) {
        _config.MaxStateBytes = 1;
    }
    if (_config.MaxStateBytesPerChange == 0) {
        _config.MaxStateBytesPerChange = 1;
    }
    _config.MaxStateBytesPerChange = std::min(
        _config.MaxStateBytesPerChange, _config.MaxStateBytes);
    _retirementSlots.reset(new (std::nothrow)
        RuntimeRetirementSlot[_config.MaxPendingChanges]);
    _retirementSlotCount =
        _retirementSlots == nullptr ? 0 : _config.MaxPendingChanges;
}

RuntimeChangeCoordinator::~RuntimeChangeCoordinator() {
    // As with all direct C++ owners, destruction requires exclusive access.
    // RuntimeControl checks this at its retained Stop safe point first.
    ManagementClaim claim(*this);
    if (!claim || !PrepareStopImpl()) std::terminate();
}

bool RuntimeChangeCoordinator::PrepareStopImpl() noexcept {
    if (!_publicationGateBound) return true;
    _scheduler.DrainRetiredPublications();
    // Management excludes registration and slot reuse. Retain one original
    // slot owner at a time, outside the lock for subsystem callbacks; Stop
    // needs neither an allocating history snapshot nor a second owner list.
    for (std::size_t index = 0; index < _retirementSlotCount; ++index) {
        std::shared_ptr<PendingChange> change;
        {
            std::lock_guard lock(_mutex);
            change = _retirementSlots[index].Owner;
        }
        if (change != nullptr &&
            !IsSettled(change->State.load(std::memory_order_acquire))) {
            _scheduler.CancelBuild(change->BuildTicket);
            CancelChange(*change);
        }
    }
    DrainDeferredCleanups();
    _scheduler.DrainRetiredPublications();
    DrainDeferredCleanups();
    static_cast<void>(DrainRetiredChangesImpl());
    _modules.DrainCommittedRetirements();
    // Published is a visibility result, not proof of physical retirement.
    // The original slot is released only after its callback, async, World
    // and Module cleanup obligations have all completed.
    std::lock_guard lock(_mutex);
    for (std::size_t index = 0; index < _retirementSlotCount; ++index) {
        if (_retirementSlots[index].Owner != nullptr) return false;
    }
    return true;
}

bool RuntimeChangeCoordinator::PruneAcknowledgedHistoryLocked(
    std::size_t historyLimit,
    std::shared_ptr<PendingChange>& retired) noexcept {
    while (_pending.size() >= historyLimit) {
        auto expired = _pending.end();
        for (auto iterator = _pending.begin(); iterator != _pending.end();
             ++iterator) {
            const auto& pending = *iterator->second;
            if (!IsSettled(
                    pending.State.load(std::memory_order_acquire)) ||
                !pending.TerminalHistoryAcknowledged.load(
                    std::memory_order_acquire) ||
                !pending.RetirementDrained.load(
                    std::memory_order_acquire)) {
                continue;
            }
            if (expired == _pending.end() ||
                iterator->first < expired->first) {
                expired = iterator;
            }
        }
        if (expired == _pending.end()) return false;
        if (expired->second->Ticket.Module.IsValid()) {
            const auto indexed = _pendingByModule.find(
                expired->second->Ticket.Module);
            if (indexed != _pendingByModule.end() &&
                indexed->second == expired->first) {
                _pendingByModule.erase(indexed);
            }
        } else {
            const auto indexed = _pendingByWorld.find(
                expired->second->Ticket.World);
            if (indexed != _pendingByWorld.end() &&
                indexed->second == expired->first) {
                _pendingByWorld.erase(indexed);
            }
        }
        retired = expired->second;
        _pending.erase(expired);
    }
    return true;
}

Result<void> RuntimeChangeCoordinator::ReserveRequest(
    ModuleHandle module,
    RetirementAdmission admission) {
    if (!_publicationGateBound) return Result<void>::Failure(
        "runtime.publication_gate_mismatch", "Runtime admission requires the original Host publication gate.");
    if (!_scheduler.IsRunning()) {
        _scheduler.DrainRetiredPublications();
        static_cast<void>(DrainRetiredChangesImpl());
        _modules.DrainCommittedRetirements();
        DrainDeferredCleanups();
    }
    if (!module.IsValid() || !_modules.IsLoaded(module)) {
        return Result<void>::Failure(
            "runtime.module_invalid",
            "A runtime change requires an active module definition.");
    }
    std::shared_ptr<PendingChange> retired;
    std::unique_lock lock(_mutex);
    const auto historyLimit = std::max<std::size_t>(
        64, SaturatingMultiply(_config.MaxPendingChanges, 4));
    if (!PruneAcknowledgedHistoryLocked(historyLimit, retired)) {
        return Result<void>::Failure(
            "runtime.change_history_full",
            "The coordinator cannot retain another change until RuntimeControl captures a terminal history record.");
    }
    for (const auto& [generation, pending] : _pending) {
        static_cast<void>(generation);
        if (pending->Ticket.Module != module) continue;
        const auto state = pending->State.load(std::memory_order_acquire);
        if (!IsSettled(state)) {
            return Result<void>::Failure(
                "runtime.module_change_in_progress",
                "Each module may own at most one active runtime change.");
        }
        if (!pending->RetirementDrained.load(
                std::memory_order_acquire)) {
            // A scoped publication can remain resident until other Worlds
            // release their bindings. Binding changes do not replace code.
            const bool allow = admission == RetirementAdmission::AdoptPreferred ||
                (admission == RetirementAdmission::WorldBinding &&
                 pending->Kind == RuntimeChangeKind::ScopedReload);
            if (!allow || state != RuntimeChangeState::Published) {
                return Result<void>::Failure(
                    "runtime.module_retirement_pending",
                    "The previous change for this module has not physically retired.");
            }
        }
    }
    const auto existing = _pendingByModule.find(module);
    if (existing != _pendingByModule.end()) {
        _pendingByModule.erase(existing);
    }
    const auto active = static_cast<std::size_t>(std::count_if(
        _pending.begin(), _pending.end(), [](const auto& entry) {
            return !IsSettled(
                entry.second->State.load(std::memory_order_acquire));
        }));
    if (active >= _config.MaxPendingChanges) {
        return Result<void>::Failure(
            "runtime.pending_budget_exhausted",
            "The runtime change queue reached maxPendingChanges.");
    }
    lock.unlock();
    retired.reset();
    return Result<void>::Success();
}

Result<void> RuntimeChangeCoordinator::ReserveWorldRequest(
    WorldHandle world,
    bool allowDestroying) {
    if (!_publicationGateBound) return Result<void>::Failure(
        "runtime.publication_gate_mismatch", "Runtime admission requires the original Host publication gate.");
    if (!_scheduler.IsRunning()) {
        _scheduler.DrainRetiredPublications();
        static_cast<void>(DrainRetiredChangesImpl());
        _modules.DrainCommittedRetirements();
        DrainDeferredCleanups();
    }
    const auto* worldRecord = _worlds.Get(world);
    if (!world.IsValid() || worldRecord == nullptr ||
        (!allowDestroying && worldRecord->State == WorldState::Destroying)) {
        return Result<void>::Failure(
            "runtime.world_invalid",
            "A World runtime change requires an active compatible World.");
    }
    std::shared_ptr<PendingChange> retired;
    std::unique_lock lock(_mutex);
    const auto historyLimit = std::max<std::size_t>(
        64, SaturatingMultiply(_config.MaxPendingChanges, 4));
    if (!PruneAcknowledgedHistoryLocked(historyLimit, retired)) {
        return Result<void>::Failure(
            "runtime.change_history_full",
            "The coordinator cannot retain another change until RuntimeControl captures a terminal history record.");
    }
    const auto existing = _pendingByWorld.find(world);
    if (existing != _pendingByWorld.end()) {
        const auto found = _pending.find(existing->second);
        if (found != _pending.end() &&
            !IsSettled(found->second->State.load(std::memory_order_acquire))) {
            return Result<void>::Failure(
                "runtime.world_validation_change_in_progress",
                "Each World may own at most one active World-only change.");
        }
        if (found != _pending.end() &&
            !found->second->RetirementDrained.load(std::memory_order_acquire)) {
            return Result<void>::Failure(
                "runtime.world_validation_retirement_pending",
                "The previous World-only change has not retired.");
        }
        _pendingByWorld.erase(existing);
    }
    const auto held = _scopeHolds.find(world);
    if (held != _scopeHolds.end() && held->second.first != 0) {
        return Result<void>::Failure(
            "runtime.world_change_in_progress",
            "The World is already held by another runtime publication.");
    }
    const auto active = static_cast<std::size_t>(std::count_if(
        _pending.begin(), _pending.end(), [](const auto& entry) {
            return !IsSettled(
                entry.second->State.load(std::memory_order_acquire));
        }));
    if (active >= _config.MaxPendingChanges) {
        return Result<void>::Failure(
            "runtime.pending_budget_exhausted",
            "The runtime change queue reached maxPendingChanges.");
    }
    lock.unlock();
    retired.reset();
    return Result<void>::Success();
}

Result<std::shared_ptr<RuntimeChangeCoordinator::PendingChange>>
RuntimeChangeCoordinator::AllocatePendingChange(
    ModuleHandle module,
    const char* faultStage,
    WorldHandle world) {
    {
        std::lock_guard lock(_mutex);
        if (_nextRequestGeneration == 0)
            return Result<std::shared_ptr<PendingChange>>::Failure(RequestIdentityExhausted());
    }
    try {
        if (ShouldFailPendingChangeAllocation(faultStage)) {
            throw std::bad_alloc();
        }
        auto pending = std::make_shared<PendingChange>();
        pending->Coordinator = this;
        pending->Modules = &_modules;
        pending->Worlds = &_worlds;
        pending->Scheduling = &_scheduler;
        pending->Ticket.Module = module;
        pending->Ticket.World = world;
        pending->World = world;
        return Result<std::shared_ptr<PendingChange>>::Success(
            std::move(pending));
    } catch (...) {
        return Result<std::shared_ptr<PendingChange>>::Failure(
            "runtime.change_allocation_failed",
            "Core could not allocate the runtime change transaction.");
    }
}

Result<void> RuntimeChangeCoordinator::ValidateStateBudget(
    std::size_t bytes,
    std::uint64_t excludeRequestGeneration) const {
    if (bytes > _config.MaxStateBytesPerChange) {
        auto error = StateBudgetFailure(true);
        return Result<void>::Failure(error);
    }
    if (bytes > RemainingStateBudget(excludeRequestGeneration)) {
        auto error = StateBudgetFailure(false);
        return Result<void>::Failure(error);
    }
    return Result<void>::Success();
}

std::size_t RuntimeChangeCoordinator::RemainingStateBudget(std::uint64_t excludeRequestGeneration) const {
    std::size_t retained = 0;
    std::lock_guard lock(_mutex);
    for (const auto& [generation, pending] : _pending) {
        if (generation == excludeRequestGeneration ||
            IsSettled(pending->State.load(std::memory_order_acquire))) {
            continue;
        }
        if (pending->StateBytes > static_cast<std::size_t>(-1) - retained) {
            retained = static_cast<std::size_t>(-1);
            break;
        }
        retained += pending->StateBytes;
    }
    return _config.MaxStateBytes - std::min(retained, _config.MaxStateBytes);
}

auto RuntimeChangeCoordinator::CaptureStateForChange(
    const WorldQuiesceTransaction& transaction, std::uint64_t deadlineNs,
    std::uint64_t excludeRequestGeneration) const {
    const auto totalRemaining = RemainingStateBudget(excludeRequestGeneration);
    auto captured = _worlds.CaptureQuiescedOwnedStateAtEpochBoundary(
        transaction, deadlineNs, _config.MaxStateBytesPerChange, totalRemaining);
    if (!captured && captured.GetError().Code() == "world.state_capture_budget_exceeded") {
        auto error = StateBudgetFailure(true);
        return Result<WorldManager::OwnedStateSnapshot>::Failure(error);
    }
    if (!captured && captured.GetError().Code() == "world.total_state_capture_budget_exceeded") {
        auto error = StateBudgetFailure(false);
        return Result<WorldManager::OwnedStateSnapshot>::Failure(error);
    }
    return captured;
}

Result<std::shared_ptr<BudgetReservation>>
RuntimeChangeCoordinator::ReserveChangeBudget(
    const PendingChange& pending,
    std::size_t stateBytes,
    const std::shared_ptr<const RuntimePlanSnapshot>& plan) const {
    if (_budget == nullptr) {
        return Result<std::shared_ptr<BudgetReservation>>::Success({});
    }
    std::uint64_t bytes = sizeof(PendingChange) + sizeof(PublicationLease) + 128u + 2048u;
    const auto add = [&bytes](std::uint64_t value) noexcept {
        if (value > std::numeric_limits<std::uint64_t>::max() - bytes) {
            return false;
        }
        bytes += value;
        return true;
    };
    const auto suspendedBytes = pending.SuspendedWorlds.capacity() >
                                    std::numeric_limits<std::uint64_t>::max() /
                                        sizeof(WorldHandle)
                                    ? std::numeric_limits<std::uint64_t>::max()
                                    : pending.SuspendedWorlds.capacity() *
                                          sizeof(WorldHandle);
    if (!add(stateBytes) || !add(suspendedBytes)) {
        return Result<std::shared_ptr<BudgetReservation>>::Failure(
            "runtime.change_budget_size_overflow",
            "The runtime change budget estimate overflowed.");
    }
    // Runtime owns only its transaction references here. Scheduler separately
    // accounts the immutable plan allocations, so units and relations are not
    // charged a second time.
    static_cast<void>(plan);
    BudgetReservationRequest request;
    request.Subsystem = BudgetSubsystem::Runtime;
    request.Category = BudgetAdmissionCategory::Ordinary;
    request.ValueKind = BudgetValueKind::Estimated;
    request.Bytes = bytes;
    request.EstimateVersion = 1;
    request.Owner = BudgetScopeOwner{
        MakeTypeId("tye.runtime.pending_change"),
        pending.Ticket.Module.Index,
        pending.Ticket.Module.Generation};
    request.Ticket = pending.Ticket.RequestGeneration;
    request.BuildTicket = pending.BuildTicket.RequestGeneration;
    auto reserved = _budget->Reserve(request);
    if (!reserved) {
        return Result<std::shared_ptr<BudgetReservation>>::Failure(reserved.GetError());
    }
    try {
        auto token = std::make_shared<BudgetReservation>(
            std::move(reserved).Value());
        auto committed = token->Commit();
        if (!committed) {
            return Result<std::shared_ptr<BudgetReservation>>::Failure(committed.GetError());
        }
        return Result<std::shared_ptr<BudgetReservation>>::Success(
            std::move(token));
    } catch (...) {
        return Result<std::shared_ptr<BudgetReservation>>::Failure(
            "runtime.change_budget_token_allocation_failed",
            "RuntimeControl could not retain the change budget token.");
    }
}

Result<RuntimeChangeTicket>
RuntimeChangeCoordinator::RegisterTopologyChange(
    std::shared_ptr<PendingChange> pending) {
    pending->Coordinator = this;
    pending->Modules = &_modules;
    pending->Worlds = &_worlds;
    pending->Scheduling = &_scheduler;
    {
        std::lock_guard lock(_mutex);
        pending->Ticket = RuntimeChangeTicket{
            TakeIdentity(_nextRequestGeneration),
            pending->Ticket.Module,
            pending->Ticket.World};
    }
    if (pending->Ticket.RequestGeneration == 0) {
        CleanupChange(*pending);
        return Result<RuntimeChangeTicket>::Failure(RequestIdentityExhausted());
    }
    auto budget = ReserveChangeBudget(
        *pending, pending->StateBytes, pending->Plan);
    if (!budget) {
        CleanupChange(*pending);
        return Result<RuntimeChangeTicket>::Failure(budget.GetError());
    }
    pending->Budget = std::move(budget).Value();
    if (const auto hook = PendingBudgetStorageHookForTesting.load(std::memory_order_acquire))
        hook(_budget, pending->Budget ? pending->Budget->Id() : 0,
            pending->SuspendedWorlds.data(), pending->SuspendedWorlds.capacity() * sizeof(WorldHandle));
    RefreshObservation(*pending);
    std::size_t slot = static_cast<std::size_t>(-1);
    {
        std::lock_guard lock(_mutex);
        for (std::size_t index = 0; index < _retirementSlotCount; ++index) {
            if (_retirementSlots[index].Owner == nullptr) {
                slot = index;
                _retirementSlots[index].Owner = pending;
                pending->RetirementSlot = index;
                pending->RetirementDrained.store(
                    false, std::memory_order_release);
                break;
            }
        }
    }
    if (slot == static_cast<std::size_t>(-1)) {
        CleanupChange(*pending);
        return Result<RuntimeChangeTicket>::Failure(
            "runtime.retirement_queue_full",
            "No preallocated Runtime retirement slot is available.");
    }
    try {
        std::lock_guard lock(_mutex);
        _pending.emplace(pending->Ticket.RequestGeneration, pending);
        if (pending->Ticket.Module.IsValid()) {
            _pendingByModule[pending->Ticket.Module] =
                pending->Ticket.RequestGeneration;
        } else {
            _pendingByWorld[pending->Ticket.World] =
                pending->Ticket.RequestGeneration;
        }
        _retirementSlots[slot].Visible.store(
            pending.get(), std::memory_order_release);
        pending->Registered = true;
    } catch (...) {
        {
            std::lock_guard lock(_mutex);
            _pending.erase(pending->Ticket.RequestGeneration);
            if (pending->Ticket.Module.IsValid()) {
                const auto indexed = _pendingByModule.find(
                    pending->Ticket.Module);
                if (indexed != _pendingByModule.end() &&
                    indexed->second == pending->Ticket.RequestGeneration) {
                    _pendingByModule.erase(indexed);
                }
            } else {
                const auto indexed = _pendingByWorld.find(
                    pending->Ticket.World);
                if (indexed != _pendingByWorld.end() &&
                    indexed->second == pending->Ticket.RequestGeneration) {
                    _pendingByWorld.erase(indexed);
                }
            }
            _retirementSlots[slot].Visible.store(
                nullptr, std::memory_order_release);
        }
        CleanupChange(*pending);
        ReleaseRetirementSlot(*pending);
        return Result<RuntimeChangeTicket>::Failure(
            "runtime.change_registration_failed",
            "Core could not retain the runtime change transaction.");
    }
    StartWaitingBuilds();
    return Result<RuntimeChangeTicket>::Success(pending->Ticket);
}

void RuntimeChangeCoordinator::ReleaseRetirementSlot(
    PendingChange& pending) noexcept {
    const auto slot = pending.RetirementSlot;
    if (slot == static_cast<std::size_t>(-1) ||
        pending.RetirementDrained.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    std::shared_ptr<PendingChange> retained;
    {
        std::lock_guard lock(_mutex);
        if (slot >= _retirementSlotCount) return;
        _retirementSlots[slot].Visible.store(
            nullptr, std::memory_order_release);
        retained = std::move(_retirementSlots[slot].Owner);
        pending.RetirementSlot = static_cast<std::size_t>(-1);
    }
}

Result<void> RuntimeChangeCoordinator::SubmitBuild(PendingChange& pending) {
    if (pending.Plan == nullptr) {
        return Result<void>::Failure(
            "runtime.plan_missing",
            "A topology change has no immutable runtime plan.");
    }
    auto build = [&] {
        try {
            BuildDispatchObservation observation(false);
            return _scheduler.SubmitPlan(pending.Plan);
        } catch (const std::bad_alloc&) {
            // Registration already owns this transaction. Keep its Ticket
            // observable and let MarkFailure retain the original cleanup.
            return Result<ExecutionBuildTicket>::Failure(
                "runtime.build_submission_allocation_failed",
                "RuntimeControl could not prepare the registered plan submission.");
        }
    }();
    if (!build) {
        // Saturation is transient Scheduler backpressure. Keep the accepted
        // change waiting for the next control pump, without module adaptation.
        if (build.GetError().Code() == "scheduler.build_queue_saturated") {
            return Result<void>::Failure(build.GetError());
        }
        MarkFailure(pending, build.GetError());
        return Result<void>::Failure(build.GetError());
    }
    pending.BuildTicket = build.Value();
    {
        // One observation publishes the new build identity together with its
        // attempt evidence, including a submission delayed by backpressure.
        std::lock_guard lock(pending.StatusMutex);
        pending.ObservedBuildTicket = pending.BuildTicket;
        if (pending.PendingRebaseCause.has_value()) {
            pending.RebaseHistory.Record(
                pending.PendingRebaseFromBuild,
                pending.BuildTicket,
                std::move(pending.PendingRebaseCause),
                runtime_control_test::RejectRebaseEvidenceStorage());
            pending.PendingRebaseCause.reset();
            pending.PendingRebaseFromBuild = {};
        }
    }
    pending.SetProgress(RuntimeChangeState::Compiling);
    return Result<void>::Success();
}

Result<void> RuntimeChangeCoordinator::HoldScope(
    PendingChange& pending,
    WorldHandle world,
    std::string_view code, std::string_view message) {
    std::lock_guard lock(_mutex);
    auto found = _scopeHolds.find(world);
    bool inserted = false;
    if (found == _scopeHolds.end()) {
        const auto* current = _worlds.Get(world);
        if (current == nullptr || current->State == WorldState::Destroying) {
            return Result<void>::Failure(
                "runtime.change_scope_unavailable",
                "A runtime change target World is unavailable.");
        }
        const bool ownsPause = current->State == WorldState::Running;
        try {
            found = _scopeHolds.emplace(
                world, std::pair<std::size_t, bool>{0, ownsPause}).first;
            inserted = true;
        } catch (...) {
            return Result<void>::Failure(
                "runtime.change_scope_allocation_failed",
                "Core could not retain the runtime change Scope hold.");
        }
        if (ownsPause) {
            auto paused = _worlds.RequestPause(
                world, std::move(code), std::move(message));
            if (!paused) {
                _scopeHolds.erase(found);
                return paused;
            }
        }
    }
    try {
        pending.SuspendedWorlds.push_back(world);
        ++found->second.first;
    } catch (...) {
        if (inserted) {
            const bool resume = found->second.second;
            _scopeHolds.erase(found);
            if (resume) {
                const std::array targets{world};
                _worlds.ResumeChangeScopesAtEpochBoundary(targets);
            }
        }
        return Result<void>::Failure(
            "runtime.change_scope_allocation_failed",
            "Core could not retain the runtime change Scope list.");
    }
    return Result<void>::Success();
}

void RuntimeChangeCoordinator::ReleaseScopes(
    PendingChange& pending) noexcept {
    std::size_t resumeCount = 0;
    {
        std::lock_guard lock(_mutex);
        for (const auto world : pending.SuspendedWorlds) {
            const auto found = _scopeHolds.find(world);
            if (found == _scopeHolds.end()) continue;
            if (found->second.first != 0) --found->second.first;
            if (found->second.first == 0) {
                if (found->second.second) {
                    pending.SuspendedWorlds[resumeCount++] = world;
                }
                _scopeHolds.erase(found);
            }
        }
        pending.SuspendedWorlds.resize(resumeCount);
    }
    _worlds.ResumeChangeScopesAtEpochBoundary(pending.SuspendedWorlds);
    pending.SuspendedWorlds.clear();
}

void RuntimeChangeCoordinator::StartWaitingBuilds() {
    std::size_t activeBuilds = 0;
    {
        BuildDispatchObservation observation(true);
        // Management excludes registration and slot reuse. Only these original
        // bounded owners can retain active builds; terminal history needs no
        // allocating snapshot just to choose the next waiting request.
        for (std::size_t index = 0; index < _retirementSlotCount; ++index) {
            std::shared_ptr<PendingChange> change;
            {
                std::lock_guard lock(_mutex);
                change = _retirementSlots[index].Owner;
            }
            if (!change || !change->Registered) continue;
            ExecutionBuildTicket observed;
            {
                std::lock_guard lock(change->StatusMutex);
                observed = change->ObservedBuildTicket;
            }
            if (observed.IsValid() && IsBuildActive(_scheduler.QueryBuild(observed).State))
                ++activeBuilds;
        }
    }
    std::uint64_t previous = 0;
    while (activeBuilds < _config.MaxConcurrentBuilds) {
        std::shared_ptr<PendingChange> change;
        {
            BuildDispatchObservation observation(true);
            std::lock_guard lock(_mutex);
            std::size_t best = _retirementSlotCount;
            for (std::size_t index = 0; index < _retirementSlotCount; ++index) {
                const auto& candidate = _retirementSlots[index].Owner;
                if (!candidate || !candidate->Registered || candidate->Ticket.RequestGeneration <= previous ||
                    candidate->State.load(std::memory_order_acquire) != RuntimeChangeState::WaitingToCompile ||
                    candidate->Kind == RuntimeChangeKind::Unload) continue;
                if (best == _retirementSlotCount || candidate->Ticket.RequestGeneration <
                    _retirementSlots[best].Owner->Ticket.RequestGeneration) best = index;
            }
            if (best != _retirementSlotCount) change = _retirementSlots[best].Owner;
        }
        if (!change) break;
        previous = change->Ticket.RequestGeneration;
        if (SubmitBuild(*change)) ++activeBuilds;
    }
}

Result<RuntimeChangeTicket> RuntimeChangeCoordinator::InstallImpl(
    WorldHandle world,
    ModuleHandle module) {
    auto reserved = ReserveRequest(module, RetirementAdmission::WorldBinding);
    if (!reserved) {
        return Result<RuntimeChangeTicket>::Failure(reserved.GetError());
    }
    auto allocated = AllocatePendingChange(module);
    if (!allocated) {
        return Result<RuntimeChangeTicket>::Failure(allocated.GetError());
    }
    auto pending = std::move(allocated).Value();
    auto definition = _modules.AcquireDefinition(module);
    if (!definition) {
        return Result<RuntimeChangeTicket>::Failure(definition.GetError());
    }
    std::vector<WorldManager::LocationQuiesceTarget> sources;
    if (definition.Value().SourcePreparation()) {
        auto selected = _worlds.SelectSourceTargets(world, definition.Value().SourcePreparation());
        if (!selected)
            return Result<RuntimeChangeTicket>::Failure(selected.GetError());
        sources = std::move(selected).Value();
    }
    auto worldCandidate = _worlds.PrepareInstall(
        world,
        definition.Value().Owner(),
        definition.Value().ResourceHost(),
        definition.Value().Descriptor(),
        definition.Value().CodeLifetime(), {}, sources,
        _config.LocationPreparationDeadlineNs());
    if (!worldCandidate) {
        return Result<RuntimeChangeTicket>::Failure(worldCandidate.GetError());
    }
    auto plan = _worlds.BuildCandidatePlan(worldCandidate.Value(), _budget);
    if (!plan) {
        _worlds.Cancel(worldCandidate.Value());
        return Result<RuntimeChangeTicket>::Failure(plan.GetError());
    }
    pending->Kind = RuntimeChangeKind::InstallWorld;
    pending->World = world;
    pending->WorldCandidate = std::move(worldCandidate).Value();
    pending->HasWorldCandidate = true;
    pending->Plan = std::move(plan).Value();
    auto paused = HoldScope(
        *pending,
        world,
            "runtime.install_pending",
            "The World is waiting for a module installation to publish.");
    if (!paused) {
        _worlds.Cancel(pending->WorldCandidate);
        return Result<RuntimeChangeTicket>::Failure(paused.GetError());
    }
    return RegisterTopologyChange(std::move(pending));
}

Result<RuntimeChangeTicket> RuntimeChangeCoordinator::InstallStaticImpl(
    ModuleHandle module) {
    auto reserved = ReserveRequest(module);
    if (!reserved) {
        return Result<RuntimeChangeTicket>::Failure(reserved.GetError());
    }
    auto allocated = AllocatePendingChange(module);
    if (!allocated) {
        return Result<RuntimeChangeTicket>::Failure(allocated.GetError());
    }
    auto pending = std::move(allocated).Value();
    auto definition = _modules.AcquireDefinition(module);
    if (!definition) {
        return Result<RuntimeChangeTicket>::Failure(definition.GetError());
    }
    std::vector<WorldManager::LocationQuiesceTarget> sources;
    if (definition.Value().SourcePreparation()) {
        auto selected = _worlds.SelectSourceTargets({}, definition.Value().SourcePreparation());
        if (!selected)
            return Result<RuntimeChangeTicket>::Failure(selected.GetError());
        sources = std::move(selected).Value();
    }
    auto worldCandidate = _worlds.PrepareStaticInstall(
        definition.Value().Owner(),
        definition.Value().ResourceHost(),
        definition.Value().Descriptor(),
        definition.Value().CodeLifetime(), {}, sources,
        _config.LocationPreparationDeadlineNs());
    if (!worldCandidate) {
        return Result<RuntimeChangeTicket>::Failure(worldCandidate.GetError());
    }
    auto plan = _worlds.BuildCandidatePlan(worldCandidate.Value(), _budget);
    if (!plan) {
        _worlds.Cancel(worldCandidate.Value());
        return Result<RuntimeChangeTicket>::Failure(plan.GetError());
    }
    pending->Kind = RuntimeChangeKind::InstallStatic;
    pending->WorldCandidate = std::move(worldCandidate).Value();
    pending->HasWorldCandidate = true;
    pending->Plan = std::move(plan).Value();
    return RegisterTopologyChange(std::move(pending));
}

Result<RuntimeChangeTicket> RuntimeChangeCoordinator::UninstallImpl(
    WorldHandle world,
    ModuleHandle module) {
    auto reserved = ReserveRequest(module, RetirementAdmission::WorldBinding);
    if (!reserved) {
        return Result<RuntimeChangeTicket>::Failure(reserved.GetError());
    }
    auto allocated = AllocatePendingChange(module);
    if (!allocated) {
        return Result<RuntimeChangeTicket>::Failure(allocated.GetError());
    }
    auto pending = std::move(allocated).Value();
    const auto owner = _worlds.ModuleBindingOwner(world, module);
    if (!owner.IsValid())
        return Result<RuntimeChangeTicket>::Failure("world.uninstall_candidate_invalid",
            "A World uninstall candidate requires an active installation.");
    auto asyncPrepared = _scheduler.PrepareAsyncQuiesce(
        owner, world, AsyncCancelReason::Quiesce);
    if (!asyncPrepared) {
        if (asyncPrepared.GetError().Code() !=
            "async.quiesce_transaction_conflict") {
            return Result<RuntimeChangeTicket>::Failure(asyncPrepared.GetError());
        }
        pending->AsyncQuiesceDeferred = true;
        pending->DeferredAsyncOwner = owner;
        pending->DeferredAsyncWorld = world;
        pending->DeferredAsyncReason = AsyncCancelReason::Quiesce;
    } else {
        pending->AsyncQuiesce = std::move(asyncPrepared).Value();
    }
    auto worldCandidate =
        _worlds.PrepareUninstall(world, owner, _config.LocationPreparationDeadlineNs());
    if (!worldCandidate) {
        return AbortPreparedAsyncQuiesceOnFailure(
            _scheduler,
            pending->AsyncQuiesce,
            worldCandidate.GetError());
    }
    auto plan = _worlds.BuildCandidatePlan(worldCandidate.Value(), _budget);
    if (!plan) {
        _worlds.Cancel(worldCandidate.Value());
        return AbortPreparedAsyncQuiesceOnFailure(
            _scheduler, pending->AsyncQuiesce, plan.GetError());
    }
    pending->Kind = RuntimeChangeKind::UninstallWorld;
    pending->World = world;
    pending->WorldCandidate = std::move(worldCandidate).Value();
    pending->HasWorldCandidate = true;
    pending->Plan = std::move(plan).Value();
    auto paused = HoldScope(
        *pending,
        world,
            "runtime.uninstall_pending",
            "The World is waiting for a module uninstall to publish.");
    if (!paused) {
        _worlds.Cancel(pending->WorldCandidate);
        return AbortPreparedAsyncQuiesceOnFailure(
            _scheduler, pending->AsyncQuiesce, paused.GetError());
    }
    return RegisterTopologyChange(std::move(pending));
}

Result<RuntimeChangeTicket> RuntimeChangeCoordinator::UninstallStaticImpl(
    ModuleHandle module) {
    auto reserved = ReserveRequest(module);
    if (!reserved) {
        return Result<RuntimeChangeTicket>::Failure(reserved.GetError());
    }
    auto allocated = AllocatePendingChange(module);
    if (!allocated) {
        return Result<RuntimeChangeTicket>::Failure(allocated.GetError());
    }
    auto pending = std::move(allocated).Value();
    auto definition = _modules.AcquireDefinition(module);
    if (!definition) {
        return Result<RuntimeChangeTicket>::Failure(definition.GetError());
    }
    auto asyncPrepared = _scheduler.PrepareAsyncQuiesce(
        definition.Value().Owner(),
        MakeStaticAsyncScopeIdentity(definition.Value().Owner()),
        AsyncCancelReason::Quiesce);
    if (!asyncPrepared) {
        return Result<RuntimeChangeTicket>::Failure(asyncPrepared.GetError());
    }
    pending->AsyncQuiesce = std::move(asyncPrepared).Value();
    auto worldCandidate =
        _worlds.PrepareStaticUninstall(definition.Value().Owner(), _config.LocationPreparationDeadlineNs());
    if (!worldCandidate) {
        return AbortPreparedAsyncQuiesceOnFailure(
            _scheduler,
            pending->AsyncQuiesce,
            worldCandidate.GetError());
    }
    auto plan = _worlds.BuildCandidatePlan(worldCandidate.Value(), _budget);
    if (!plan) {
        _worlds.Cancel(worldCandidate.Value());
        return AbortPreparedAsyncQuiesceOnFailure(
            _scheduler, pending->AsyncQuiesce, plan.GetError());
    }
    pending->Kind = RuntimeChangeKind::UninstallStatic;
    pending->WorldCandidate = std::move(worldCandidate).Value();
    pending->HasWorldCandidate = true;
    pending->Plan = std::move(plan).Value();
    return RegisterTopologyChange(std::move(pending));
}

Result<RuntimeChangeTicket> RuntimeChangeCoordinator::RequestReloadImpl(
    ModuleHandle module) {
    RuntimeChangeTicket existingTicket;
    {
        std::lock_guard lock(_mutex);
        const auto existing = _pendingByModule.find(module);
        if (existing != _pendingByModule.end()) {
            const auto found = _pending.find(existing->second);
            if (found != _pending.end() &&
                !IsSettled(found->second->State.load(std::memory_order_acquire))) {
                existingTicket = found->second->Ticket;
            }
        }
    }
    if (existingTicket.IsValid()) {
        static_cast<void>(Cancel(existingTicket));
        DrainDeferredCleanups();
    }
    auto reserved = ReserveRequest(module);
    if (!reserved) {
        return Result<RuntimeChangeTicket>::Failure(reserved.GetError());
    }
    auto allocated = AllocatePendingChange(module, "reload");
    if (!allocated) {
        return Result<RuntimeChangeTicket>::Failure(allocated.GetError());
    }
    auto pending = std::move(allocated).Value();
    auto moduleCandidate = _modules.PrepareReload(module);
    if (!moduleCandidate) {
        return Result<RuntimeChangeTicket>::Failure(moduleCandidate.GetError());
    }
    auto cleanupModule = [&]() noexcept {
        _modules.CancelReload(moduleCandidate.Value());
    };
    const auto previousOwner = moduleCandidate.Value().PreviousOwner();
    auto asyncPrepared = _scheduler.PrepareAsyncQuiesce(
        previousOwner, {}, AsyncCancelReason::Quiesce);
    if (!asyncPrepared) {
        cleanupModule();
        return Result<RuntimeChangeTicket>::Failure(asyncPrepared.GetError());
    }
    pending->AsyncQuiesce = std::move(asyncPrepared).Value();
    const auto preparationDeadline = _config.LocationPreparationDeadlineNs();
    auto objectQuiesce = _worlds.PrepareInstanceQuiescence(
        previousOwner, abi::ObjectQuiesceReason::Reload, preparationDeadline);
    if (!objectQuiesce) {
        cleanupModule();
        return AbortPreparedAsyncQuiesceOnFailure(
            _scheduler,
            pending->AsyncQuiesce,
            objectQuiesce.GetError());
    }
    auto captured = CaptureStateForChange(
        objectQuiesce.Value(), preparationDeadline);
    if (!captured) {
        static_cast<void>(_worlds.AbortInstanceQuiescence(
            objectQuiesce.Value()));
        cleanupModule();
        return AbortPreparedAsyncQuiesceOnFailure(
            _scheduler, pending->AsyncQuiesce, captured.GetError());
    }
    const auto capturedBytes = StateBytes(captured.Value());
    auto stateBudget = ValidateStateBudget(capturedBytes);
    if (!stateBudget) {
        static_cast<void>(_worlds.AbortInstanceQuiescence(
            objectQuiesce.Value()));
        cleanupModule();
        return AbortPreparedAsyncQuiesceOnFailure(
            _scheduler, pending->AsyncQuiesce, stateBudget.GetError());
    }
    auto sources = SelectCandidateSources(_worlds,
        moduleCandidate.Value().SourcePreparation(), captured.Value());
    if (!sources) {
        static_cast<void>(_worlds.AbortInstanceQuiescence(objectQuiesce.Value()));
        cleanupModule();
        return AbortPreparedAsyncQuiesceOnFailure(
            _scheduler, pending->AsyncQuiesce, sources.GetError());
    }
    auto worldCandidate = _worlds.PrepareReplacement(
        moduleCandidate.Value().PreviousOwner(),
        moduleCandidate.Value().CandidateOwner(),
        moduleCandidate.Value().ResourceHost(),
        moduleCandidate.Value().Descriptor(),
        captured.Value(),
        std::move(objectQuiesce).Value(),
        moduleCandidate.Value().CodeLifetime(), sources.Value(), preparationDeadline);
    if (!worldCandidate) {
        cleanupModule();
        return AbortPreparedAsyncQuiesceOnFailure(
            _scheduler,
            pending->AsyncQuiesce,
            worldCandidate.GetError());
    }
    auto plan = _worlds.BuildCandidatePlan(worldCandidate.Value(), _budget);
    if (!plan) {
        _worlds.Cancel(worldCandidate.Value());
        cleanupModule();
        return AbortPreparedAsyncQuiesceOnFailure(
            _scheduler, pending->AsyncQuiesce, plan.GetError());
    }
    pending->Kind = RuntimeChangeKind::Reload;
    pending->ModuleCandidate.emplace(std::move(moduleCandidate).Value());
    pending->WorldCandidate = std::move(worldCandidate).Value();
    pending->HasWorldCandidate = true;
    pending->Plan = std::move(plan).Value();
    pending->StateBytes = capturedBytes;
    for (const auto& scope : captured.Value().Worlds) {
        auto paused = HoldScope(
            *pending,
            scope.Handle,
            "runtime.module_change_pending",
            "The World is waiting for a module replacement to publish.");
        if (!paused) {
            ReleaseScopes(*pending);
            _worlds.Cancel(pending->WorldCandidate);
            _modules.CancelReload(*pending->ModuleCandidate);
            return AbortPreparedAsyncQuiesceOnFailure(
                _scheduler, pending->AsyncQuiesce, paused.GetError());
        }
    }
    return RegisterTopologyChange(std::move(pending));
}

Result<RuntimeChangeTicket> RuntimeChangeCoordinator::RequestReloadImpl(
    WorldHandle world,
    ModuleHandle module) {
    if (!world.IsValid() || !_worlds.IsActive(world)) {
        return Result<RuntimeChangeTicket>::Failure(
            "runtime.world_invalid",
            "A scoped module reload requires an active World.");
    }
    const auto previousOwner = _worlds.ModuleBindingOwner(world, module);
    const auto preferredOwner = _modules.GetPreferredGeneration(module);
    if (!previousOwner.IsValid() || !preferredOwner.IsValid()) {
        return Result<RuntimeChangeTicket>::Failure(
            "runtime.scoped_reload_binding_missing",
            "The target World must pin a resident generation of the requested module.");
    }
    if (_worlds.HasStaticModuleBinding(module)) {
        return Result<RuntimeChangeTicket>::Failure(
            "runtime.scoped_reload_static_coupling",
            "A module with Static state must use generation-wide reload publication.");
    }

    // A lagging World pins the retiring generation. It must be able to join
    // the resident preferred generation before another image can be admitted.
    const bool adoptsPreferred = previousOwner != preferredOwner;
    auto reserved = ReserveRequest(module, adoptsPreferred
        ? RetirementAdmission::AdoptPreferred : RetirementAdmission::RequireDrained);
    if (!reserved) {
        return Result<RuntimeChangeTicket>::Failure(reserved.GetError());
    }
    auto allocated = AllocatePendingChange(module, "scoped_reload");
    if (!allocated) {
        return Result<RuntimeChangeTicket>::Failure(allocated.GetError());
    }
    auto pending = std::move(allocated).Value();
    pending->World = world;

    std::optional<ModuleChangeCandidate> moduleCandidate;
    ModuleGenerationOwner candidateOwner;
    abi::ResourceHostApi resourceHost{};
    ModuleDescriptorSnapshot descriptor;
    std::shared_ptr<const void> codeLifetime;
    std::shared_ptr<const service::ModuleSourcePreparation> sourceProof;
    if (adoptsPreferred) {
        auto definition = _modules.AcquireDefinition(module);
        if (!definition) {
            return Result<RuntimeChangeTicket>::Failure(definition.GetError());
        }
        candidateOwner = definition.Value().Owner();
        resourceHost = definition.Value().ResourceHost();
        descriptor = definition.Value().Descriptor();
        codeLifetime = definition.Value().CodeLifetime();
        sourceProof = definition.Value().SourcePreparation();
    } else {
        auto prepared = _modules.PrepareReload(module);
        if (!prepared) {
            return Result<RuntimeChangeTicket>::Failure(prepared.GetError());
        }
        moduleCandidate.emplace(std::move(prepared).Value());
        candidateOwner = moduleCandidate->CandidateOwner();
        resourceHost = moduleCandidate->ResourceHost();
        descriptor = moduleCandidate->Descriptor();
        codeLifetime = moduleCandidate->CodeLifetime();
        sourceProof = moduleCandidate->SourcePreparation();
    }
    const auto cleanupModule = [&]() noexcept {
        if (moduleCandidate.has_value()) {
            _modules.CancelReload(*moduleCandidate);
        }
    };
    if (descriptor.GenerationPolicy !=
        ModuleGenerationPolicy::MultiGeneration) {
        cleanupModule();
        return Result<RuntimeChangeTicket>::Failure(
            "runtime.scoped_reload_generation_policy_forbidden",
            "single_generation_only modules require generation-wide reload publication.");
    }
    auto activeUnits = _scheduler.SnapshotActivePlanUnits();
    if (!activeUnits) {
        cleanupModule();
        return Result<RuntimeChangeTicket>::Failure(activeUnits.GetError());
    }
    auto activeIsolation = _worlds.ValidateActiveScopedGenerationIsolation(
        world, module, activeUnits.Value());
    if (!activeIsolation) {
        cleanupModule();
        return Result<RuntimeChangeTicket>::Failure(
            activeIsolation.GetError().Code() ==
                    "world.scoped_reload_shared_coupling"
                ? "runtime.scoped_reload_shared_coupling"
                : activeIsolation.GetError().Code(),
            std::string(activeIsolation.GetError().Message()) +
                (activeIsolation.GetError().Code() ==
                         "world.scoped_reload_shared_coupling"
                     ? " Use generation-wide reload so every coupled World publishes together."
                     : ""));
    }

    auto asyncPrepared = _scheduler.PrepareAsyncQuiesce(
        previousOwner, world, AsyncCancelReason::Quiesce);
    if (!asyncPrepared) {
        cleanupModule();
        return Result<RuntimeChangeTicket>::Failure(asyncPrepared.GetError());
    }
    pending->AsyncQuiesce = std::move(asyncPrepared).Value();
    const auto preparationDeadline = _config.LocationPreparationDeadlineNs();
    auto objectQuiesce = _worlds.PrepareInstanceQuiescence(
        world, previousOwner, abi::ObjectQuiesceReason::ScopedReload, preparationDeadline);
    if (!objectQuiesce) {
        cleanupModule();
        return AbortPreparedAsyncQuiesceOnFailure(
            _scheduler,
            pending->AsyncQuiesce,
            objectQuiesce.GetError());
    }
    auto captured = CaptureStateForChange(
        objectQuiesce.Value(), preparationDeadline);
    if (!captured) {
        static_cast<void>(_worlds.AbortInstanceQuiescence(
            objectQuiesce.Value()));
        cleanupModule();
        return AbortPreparedAsyncQuiesceOnFailure(
            _scheduler, pending->AsyncQuiesce, captured.GetError());
    }
    const auto capturedBytes = StateBytes(captured.Value());
    auto stateBudget = ValidateStateBudget(capturedBytes);
    if (!stateBudget) {
        static_cast<void>(_worlds.AbortInstanceQuiescence(
            objectQuiesce.Value()));
        cleanupModule();
        return AbortPreparedAsyncQuiesceOnFailure(
            _scheduler, pending->AsyncQuiesce, stateBudget.GetError());
    }
    auto sources = SelectCandidateSources(_worlds, sourceProof, captured.Value());
    if (!sources) {
        static_cast<void>(_worlds.AbortInstanceQuiescence(objectQuiesce.Value()));
        cleanupModule();
        return AbortPreparedAsyncQuiesceOnFailure(
            _scheduler, pending->AsyncQuiesce, sources.GetError());
    }
    auto worldCandidate = _worlds.PrepareReplacement(
        previousOwner,
        candidateOwner,
        resourceHost,
        sourceProof ? sourceProof->Descriptor() : descriptor,
        captured.Value(),
        std::move(objectQuiesce).Value(),
        std::move(codeLifetime), sources.Value(), preparationDeadline);
    if (!worldCandidate) {
        cleanupModule();
        return AbortPreparedAsyncQuiesceOnFailure(
            _scheduler,
            pending->AsyncQuiesce,
            worldCandidate.GetError());
    }
    auto plan = _worlds.BuildCandidatePlan(worldCandidate.Value(), _budget);
    if (!plan) {
        _worlds.Cancel(worldCandidate.Value());
        cleanupModule();
        return AbortPreparedAsyncQuiesceOnFailure(
            _scheduler, pending->AsyncQuiesce, plan.GetError());
    }
    auto isolated = _worlds.ValidateScopedGenerationIsolation(
        world, module, *plan.Value());
    if (!isolated) {
        _worlds.Cancel(worldCandidate.Value());
        cleanupModule();
        return AbortPreparedAsyncQuiesceOnFailure(
            _scheduler,
            pending->AsyncQuiesce,
            Error{
                "runtime.scoped_reload_shared_coupling",
                std::string(isolated.GetError().Message()) +
                    " Use generation-wide reload so every coupled World publishes together."});
    }

    pending->Kind = RuntimeChangeKind::ScopedReload;
    pending->World = world;
    pending->ModuleCandidate = std::move(moduleCandidate);
    pending->WorldCandidate = std::move(worldCandidate).Value();
    pending->HasWorldCandidate = true;
    pending->Plan = std::move(plan).Value();
    pending->StateBytes = capturedBytes;
    auto paused = HoldScope(
        *pending,
        world,
        "runtime.module_generation_adoption_pending",
        "The World is waiting for a scoped module generation publication.");
    if (!paused) {
        _worlds.Cancel(pending->WorldCandidate);
        if (pending->ModuleCandidate.has_value()) {
            _modules.CancelReload(*pending->ModuleCandidate);
        }
        return AbortPreparedAsyncQuiesceOnFailure(
            _scheduler, pending->AsyncQuiesce, paused.GetError());
    }
    return RegisterTopologyChange(std::move(pending));
}

Result<RuntimeChangeTicket> RuntimeChangeCoordinator::RequestUnloadImpl(
    ModuleHandle module) {
    auto reserved = ReserveRequest(module);
    if (!reserved) {
        return Result<RuntimeChangeTicket>::Failure(reserved.GetError());
    }
    auto allocated = AllocatePendingChange(module, "unload");
    if (!allocated) {
        return Result<RuntimeChangeTicket>::Failure(allocated.GetError());
    }
    auto pending = std::move(allocated).Value();
    if (_worlds.HasStaticModuleBinding(module)) {
        return Result<RuntimeChangeTicket>::Failure(
            "runtime.module_still_installed",
            "A module must be uninstalled from Static scope before unload.");
    }
    if (_worlds.HasModuleBindingInAnyWorld(module)) {
        return Result<RuntimeChangeTicket>::Failure(
            "runtime.module_still_installed",
            "A module must be uninstalled from every World before unload.");
    }
    auto prepared = _modules.PrepareUnload(module);
    if (!prepared) {
        return Result<RuntimeChangeTicket>::Failure(prepared.GetError());
    }
    pending->Kind = RuntimeChangeKind::Unload;
    pending->UnloadCandidate.emplace(std::move(prepared).Value());
    pending->State.store(
        RuntimeChangeState::ReadyToPublish, std::memory_order_release);
    auto registered = RegisterTopologyChange(pending);
    if (!registered) return registered;
    pending->ReadyRequestGeneration = pending->Ticket.RequestGeneration;
    pending->ReadyKind = pending->Kind;
    pending->ReadyModuleOwner = pending->UnloadCandidate->Owner();
    pending->ReadyModulePreflightGeneration =
        pending->UnloadCandidate->PreflightGeneration();
    pending->ReadyCapabilityRevision =
        pending->UnloadCandidate->CapabilityRevision();
    pending->ReadyWorldFingerprint = _worlds.PublicationFingerprint();
    pending->ReadySchedulerRevision = _scheduler.PublicationRevision();
    if (ArmPublicationAtQueue(pending.get())) CommitPublicationAtQueue(pending.get());
    return registered;
}

Result<RuntimeChangeTicket> RuntimeChangeCoordinator::RequestValidationModeImpl(
    WorldHandle world,
    ValidationMode validation) {
    auto reserved = ReserveWorldRequest(world);
    if (!reserved) {
        return Result<RuntimeChangeTicket>::Failure(reserved.GetError());
    }
    auto allocated = AllocatePendingChange({}, nullptr, world);
    if (!allocated) {
        return Result<RuntimeChangeTicket>::Failure(allocated.GetError());
    }
    auto pending = std::move(allocated).Value();
    auto worldCandidate = _worlds.PrepareValidationMode(world, validation);
    if (!worldCandidate) {
        return Result<RuntimeChangeTicket>::Failure(worldCandidate.GetError());
    }
    auto plan = _worlds.BuildCandidatePlan(worldCandidate.Value(), _budget);
    if (!plan) {
        _worlds.Cancel(worldCandidate.Value());
        return Result<RuntimeChangeTicket>::Failure(plan.GetError());
    }
    pending->Kind = RuntimeChangeKind::ValidationMode;
    pending->RequestedValidation = validation;
    pending->WorldCandidate = std::move(worldCandidate).Value();
    pending->HasWorldCandidate = true;
    pending->Plan = std::move(plan).Value();
    return RegisterTopologyChange(std::move(pending));
}

Result<RuntimeChangeTicket> RuntimeChangeCoordinator::DestroyWorldImpl(
    WorldHandle world) {
    auto reserved = ReserveWorldRequest(world, true);
    if (!reserved) {
        return Result<RuntimeChangeTicket>::Failure(reserved.GetError());
    }
    auto allocated = AllocatePendingChange({}, "destroy_world", world);
    if (!allocated) {
        return Result<RuntimeChangeTicket>::Failure(allocated.GetError());
    }
    auto pending = std::move(allocated).Value();
    auto asyncPrepared = _scheduler.PrepareAsyncQuiesce(
        {}, world, AsyncCancelReason::WorldDestroy);
    if (!asyncPrepared) {
        return Result<RuntimeChangeTicket>::Failure(asyncPrepared.GetError());
    }
    pending->AsyncQuiesce = std::move(asyncPrepared).Value();
    auto worldCandidate = _worlds.PrepareDestroy(world, _config.LocationPreparationDeadlineNs());
    if (!worldCandidate) {
        return AbortPreparedAsyncQuiesceOnFailure(
            _scheduler,
            pending->AsyncQuiesce,
            worldCandidate.GetError());
    }
    auto plan = _worlds.BuildCandidatePlan(worldCandidate.Value(), _budget);
    if (!plan) {
        _worlds.Cancel(worldCandidate.Value());
        return AbortPreparedAsyncQuiesceOnFailure(
            _scheduler, pending->AsyncQuiesce, plan.GetError());
    }
    pending->Kind = RuntimeChangeKind::DestroyWorld;
    pending->World = world;
    pending->WorldCandidate = std::move(worldCandidate).Value();
    pending->HasWorldCandidate = true;
    pending->Plan = std::move(plan).Value();
    return RegisterTopologyChange(std::move(pending));
}

Result<RuntimeChangeTicket> RuntimeChangeCoordinator::ActivateWorldImpl(
    WorldHandle world) {
    auto reserved = ReserveWorldRequest(world);
    if (!reserved) return Result<RuntimeChangeTicket>::Failure(reserved.GetError());
    auto allocated = AllocatePendingChange({}, nullptr, world);
    if (!allocated) return Result<RuntimeChangeTicket>::Failure(allocated.GetError());
    auto pending = std::move(allocated).Value();
    auto candidate = _worlds.PrepareActivate(world, _config.LocationPreparationDeadlineNs());
    if (!candidate) return Result<RuntimeChangeTicket>::Failure(candidate.GetError());
    auto plan = _worlds.BuildCandidatePlan(candidate.Value(), _budget);
    if (!plan) {
        _worlds.Cancel(candidate.Value());
        return Result<RuntimeChangeTicket>::Failure(plan.GetError());
    }
    pending->Kind = RuntimeChangeKind::ActivateWorld;
    pending->World = world;
    pending->WorldCandidate = std::move(candidate).Value();
    pending->HasWorldCandidate = true;
    pending->Plan = std::move(plan).Value();
    return RegisterTopologyChange(std::move(pending));
}

std::shared_ptr<RuntimeChangeCoordinator::PendingChange>
RuntimeChangeCoordinator::Find(RuntimeChangeTicket ticket) const {
    std::lock_guard lock(_mutex);
    const auto found = _pending.find(ticket.RequestGeneration);
    if (!ticket.IsValid() || found == _pending.end() ||
        found->second->Ticket != ticket) {
        return {};
    }
    return found->second;
}

void RuntimeChangeCoordinator::CleanupChange(PendingChange& pending) noexcept {
    if (pending.ActiveClosure.load(std::memory_order_acquire) != 0) {
        if (pending.Scheduling != nullptr && pending.BuildTicket.IsValid()) {
            pending.Scheduling->CancelBuild(pending.BuildTicket);
        }
        if (pending.ActiveClosure.load(std::memory_order_acquire) != 0) return;
    }
    if (pending.CleanupComplete.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    auto rollbackBudget = HoldEmergencyBudget(
        pending.Coordinator == nullptr ? nullptr : pending.Coordinator->_budget,
        BudgetAdmissionCategory::Rollback,
        MakeTypeId("tye.runtime.rollback"),
        pending.Ticket);
    try {
        if (pending.Scheduling != nullptr && pending.AsyncQuiesce != nullptr &&
            !pending.AsyncQuiesceCommitted) {
            static_cast<void>(pending.Scheduling->AbortAsyncQuiesce(
                pending.AsyncQuiesce));
            pending.AsyncQuiesce.reset();
        }
        if (pending.Scheduling != nullptr && pending.BuildTicket.IsValid()) {
            pending.Scheduling->CancelBuild(pending.BuildTicket);
        }
        if (pending.HasWorldCandidate && pending.Worlds != nullptr) {
            pending.Worlds->Cancel(pending.WorldCandidate);
            pending.HasWorldCandidate = false;
        }
        // A candidate plan may own Command storage and deleters from the
        // staged module generation. Destroy it while ModuleCandidate still
        // keeps that DSO loaded; the reverse order can jump through an
        // unloaded deleter during cancellation or exception unwinding.
        pending.Plan.reset();
        if (pending.ModuleCandidate.has_value() &&
            pending.Modules != nullptr) {
            pending.Modules->CancelReload(*pending.ModuleCandidate);
            pending.ModuleCandidate.reset();
        }
        if (pending.UnloadCandidate.has_value() &&
            pending.Modules != nullptr) {
            pending.Modules->CancelUnload(*pending.UnloadCandidate);
            pending.UnloadCandidate.reset();
        }
        if (pending.Coordinator != nullptr) {
            pending.Coordinator->ReleaseScopes(pending);
        }
    } catch (...) {
    }
}

void RuntimeChangeCoordinator::MarkFailure(
    PendingChange& pending,
    Error failure,
    bool publicationRejected) noexcept {
    // Seal the transaction before invoking any subsystem. Scheduler
    // cancellation may synchronously invoke the publication cancel hook.
    if (!pending.ClaimTerminal(publicationRejected)) return;
    try {
        std::lock_guard lock(pending.StatusMutex);
        pending.Failure = failure;
    } catch (...) {
    }
    pending.ReadyToken.store(0, std::memory_order_release);
    pending.State.store(RuntimeChangeState::Failed, std::memory_order_release);
    pending.CleanupPending.store(true, std::memory_order_release);
}

Result<void> RuntimeChangeCoordinator::Rebase(
    PendingChange& pending,
    const Error* staleCause) {
    // Management owns mutation, but Scheduler may still own readers from the
    // previous closure. Its complete hook lifetime, not its state, is proof.
    if (pending.ActiveClosure.load(std::memory_order_acquire) != 0) {
        _scheduler.CancelBuild(pending.BuildTicket);
        _scheduler.DrainRetiredPublications();
        if (pending.ActiveClosure.load(std::memory_order_acquire) != 0) {
            pending.SupersedePending.store(true, std::memory_order_release);
            return Result<void>::Failure("runtime.publication_readers_pending",
                "The previous publication closure still retains its candidate inputs.");
        }
    }
    if (pending.Finalized.load(std::memory_order_acquire) ||
        IsSettled(pending.State.load(std::memory_order_acquire))) {
        return Result<void>::Failure(
            "runtime.ticket_settled",
            "The runtime change reached a terminal state before rebase.");
    }
    const auto previousBuild = pending.BuildTicket;
    _scheduler.CancelBuild(pending.BuildTicket);
    pending.BuildTicket = {};
    RefreshObservation(pending);
    if (staleCause != nullptr) {
        try {
            std::lock_guard statusLock(pending.StatusMutex);
            pending.PendingRebaseCause = *staleCause;
            pending.PendingRebaseFromBuild = previousBuild;
        } catch (...) {
            try {
                std::lock_guard statusLock(pending.StatusMutex);
                pending.PendingRebaseCause.reset();
                pending.PendingRebaseFromBuild = {};
                pending.RebaseHistory.RecordMissing();
            } catch (...) {
            }
        }
    }
    const auto replacementPreviousOwner =
        pending.HasWorldCandidate
            ? pending.WorldCandidate.PreviousOwner()
            : ModuleGenerationOwner{};
    const auto replacementCandidateOwner =
        pending.HasWorldCandidate
            ? pending.WorldCandidate.CandidateOwner()
            : ModuleGenerationOwner{};

    if (pending.AsyncQuiesce != nullptr &&
        !pending.AsyncQuiesceCommitted) {
        const auto owner = pending.AsyncQuiesce->Owner;
        const auto world = pending.AsyncQuiesce->World;
        const auto reason = pending.AsyncQuiesce->Reason;
        auto aborted = _scheduler.AbortAsyncQuiesce(pending.AsyncQuiesce);
        if (!aborted) {
            MarkFailure(pending, aborted.GetError());
            return Result<void>::Failure(aborted.GetError());
        }
        pending.AsyncQuiesce.reset();
        auto prepared = _scheduler.PrepareAsyncQuiesce(owner, world, reason);
        if (!prepared) {
            MarkFailure(pending, prepared.GetError());
            return Result<void>::Failure(prepared.GetError());
        }
        pending.AsyncQuiesce = std::move(prepared).Value();
    }
    auto plan = pending.HasWorldCandidate
                    ? _worlds.BuildCandidatePlan(pending.WorldCandidate, _budget)
                    : Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure(
                          "runtime.rebase_candidate_missing",
                          "A topology rebase requires a World candidate.");
    if (!plan) {
        if (pending.HasWorldCandidate) {
            _worlds.Cancel(pending.WorldCandidate);
            pending.HasWorldCandidate = false;
        }
        Result<WorldChangeCandidate> rebuilt =
            Result<WorldChangeCandidate>::Failure(
                "runtime.rebase_unsupported",
                "The runtime change cannot be rebuilt.");
        const auto preparationDeadline = _config.LocationPreparationDeadlineNs();
        if ((pending.Kind == RuntimeChangeKind::Reload ||
             pending.Kind == RuntimeChangeKind::ScopedReload) &&
            pending.ModuleCandidate.has_value()) {
            auto objectQuiesce =
                pending.Kind == RuntimeChangeKind::ScopedReload
                    ? _worlds.PrepareInstanceQuiescence(
                          pending.World,
                          pending.ModuleCandidate->PreviousOwner(),
                          abi::ObjectQuiesceReason::ScopedReload, preparationDeadline)
                    : _worlds.PrepareInstanceQuiescence(
                          pending.ModuleCandidate->PreviousOwner(),
                          abi::ObjectQuiesceReason::Reload, preparationDeadline);
            if (objectQuiesce) {
                auto captured =
                    CaptureStateForChange(
                        objectQuiesce.Value(), preparationDeadline, pending.Ticket.RequestGeneration);
                if (captured) {
                    const auto capturedBytes = StateBytes(captured.Value());
                    auto budget = ValidateStateBudget(
                        capturedBytes,
                        pending.Ticket.RequestGeneration);
                    if (!budget) {
                        static_cast<void>(_worlds.AbortInstanceQuiescence(
                            objectQuiesce.Value()));
                        rebuilt = Result<WorldChangeCandidate>::Failure(budget.GetError());
                    } else {
                        auto sources = SelectCandidateSources(_worlds,
                            pending.ModuleCandidate->SourcePreparation(), captured.Value());
                        if (!sources) {
                            static_cast<void>(_worlds.AbortInstanceQuiescence(objectQuiesce.Value()));
                            rebuilt = Result<WorldChangeCandidate>::Failure(sources.GetError());
                        } else {
                            rebuilt = _worlds.PrepareReplacement(
                                pending.ModuleCandidate->PreviousOwner(),
                                pending.ModuleCandidate->CandidateOwner(),
                                pending.ModuleCandidate->ResourceHost(),
                                pending.ModuleCandidate->Descriptor(),
                                captured.Value(),
                                std::move(objectQuiesce).Value(),
                                pending.ModuleCandidate->CodeLifetime(), sources.Value(), preparationDeadline);
                            if (rebuilt) pending.StateBytes = capturedBytes;
                        }
                    }
                } else {
                    static_cast<void>(_worlds.AbortInstanceQuiescence(
                        objectQuiesce.Value()));
                    rebuilt = Result<WorldChangeCandidate>::Failure(captured.GetError());
                }
            } else {
                rebuilt = Result<WorldChangeCandidate>::Failure(objectQuiesce.GetError());
            }
        } else {
            if (pending.Kind == RuntimeChangeKind::ValidationMode) {
                rebuilt = _worlds.PrepareValidationMode(
                    pending.World, pending.RequestedValidation);
            } else if(pending.Kind==RuntimeChangeKind::SourceRefresh){
                rebuilt=_worlds.PrepareSourceRefresh(pending.World,pending.SourceType,pending.SourceOwner);
            } else if (pending.Kind == RuntimeChangeKind::ActivateWorld) {
                rebuilt = _worlds.PrepareActivate(pending.World);
            } else if (pending.Kind == RuntimeChangeKind::DestroyWorld) {
                rebuilt = _worlds.PrepareDestroy(pending.World, preparationDeadline);
            } else if (pending.Kind == RuntimeChangeKind::UninstallWorld) {
                rebuilt = _worlds.PrepareUninstall(
                    pending.World, replacementPreviousOwner, preparationDeadline);
            } else {
                auto definition =
                    _modules.AcquireDefinition(pending.Ticket.Module);
                if (!definition) {
                    rebuilt = Result<WorldChangeCandidate>::Failure(definition.GetError());
                } else {
                    if (pending.Kind == RuntimeChangeKind::ScopedReload) {
                        if (definition.Value().Owner() !=
                            replacementCandidateOwner) {
                            rebuilt = Result<WorldChangeCandidate>::Failure(
                                "runtime.scoped_reload_candidate_stale",
                                "The preferred generation changed before scoped adoption could be rebuilt.");
                        } else {
                            auto objectQuiesce =
                                _worlds.PrepareInstanceQuiescence(
                                    pending.World,
                                    replacementPreviousOwner,
                                    abi::ObjectQuiesceReason::ScopedReload, preparationDeadline);
                            if (!objectQuiesce) {
                                rebuilt = Result<WorldChangeCandidate>::Failure(objectQuiesce.GetError());
                            } else {
                                auto captured =
                                    CaptureStateForChange(
                                        objectQuiesce.Value(), preparationDeadline, pending.Ticket.RequestGeneration);
                                if (!captured) {
                                    static_cast<void>(
                                        _worlds.AbortInstanceQuiescence(
                                            objectQuiesce.Value()));
                                    rebuilt = Result<WorldChangeCandidate>::Failure(captured.GetError());
                                } else {
                                    const auto capturedBytes =
                                        StateBytes(captured.Value());
                                    auto budget = ValidateStateBudget(
                                        capturedBytes,
                                        pending.Ticket.RequestGeneration);
                                    if (!budget) {
                                        static_cast<void>(
                                            _worlds.AbortInstanceQuiescence(
                                                objectQuiesce.Value()));
                                        rebuilt = Result<WorldChangeCandidate>::Failure(budget.GetError());
                                    } else {
                                        auto sources = SelectCandidateSources(_worlds,
                                            definition.Value().SourcePreparation(), captured.Value());
                                        if (!sources) {
                                            static_cast<void>(_worlds.AbortInstanceQuiescence(objectQuiesce.Value()));
                                            rebuilt = Result<WorldChangeCandidate>::Failure(sources.GetError());
                                        } else {
                                            rebuilt = _worlds.PrepareReplacement(
                                                replacementPreviousOwner,
                                                replacementCandidateOwner,
                                                definition.Value().ResourceHost(),
                                                definition.Value().Descriptor(),
                                                captured.Value(),
                                                std::move(objectQuiesce).Value(),
                                                definition.Value().CodeLifetime(), sources.Value(), preparationDeadline);
                                            if (rebuilt) pending.StateBytes = capturedBytes;
                                        }
                                    }
                                }
                            }
                        }
                    } else if (pending.Kind == RuntimeChangeKind::InstallWorld) {
                        auto sources = definition.Value().SourcePreparation()
                            ? _worlds.SelectSourceTargets(pending.World, definition.Value().SourcePreparation())
                            : Result<std::vector<WorldManager::LocationQuiesceTarget>>::Success({});
                        rebuilt = sources ? _worlds.PrepareInstall(
                            pending.World, definition.Value().Owner(), definition.Value().ResourceHost(),
                            definition.Value().Descriptor(), definition.Value().CodeLifetime(), {},
                            sources.Value(), preparationDeadline)
                            : Result<WorldChangeCandidate>::Failure(sources.GetError());
                    } else if (pending.Kind ==
                               RuntimeChangeKind::InstallStatic) {
                        auto sources = definition.Value().SourcePreparation()
                            ? _worlds.SelectSourceTargets({}, definition.Value().SourcePreparation())
                            : Result<std::vector<WorldManager::LocationQuiesceTarget>>::Success({});
                        rebuilt = sources ? _worlds.PrepareStaticInstall(
                            definition.Value().Owner(), definition.Value().ResourceHost(),
                            definition.Value().Descriptor(), definition.Value().CodeLifetime(), {},
                            sources.Value(), preparationDeadline)
                            : Result<WorldChangeCandidate>::Failure(sources.GetError());
                    } else if (pending.Kind ==
                               RuntimeChangeKind::UninstallStatic) {
                        rebuilt = _worlds.PrepareStaticUninstall(
                            definition.Value().Owner(), preparationDeadline);
                    }
                }
            }
        }
        if (!rebuilt) {
            MarkFailure(pending, rebuilt.GetError());
            return Result<void>::Failure(rebuilt.GetError());
        }
        pending.WorldCandidate = std::move(rebuilt).Value();
        pending.HasWorldCandidate = true;
        RefreshObservation(pending);
        plan = _worlds.BuildCandidatePlan(pending.WorldCandidate, _budget);
        if (!plan) {
            MarkFailure(pending, plan.GetError());
            return Result<void>::Failure(plan.GetError());
        }
    }
    auto refreshedBudget = ReserveChangeBudget(
        pending, pending.StateBytes, plan.Value());
    if (!refreshedBudget) {
        MarkFailure(pending, refreshedBudget.GetError());
        return Result<void>::Failure(refreshedBudget.GetError());
    }
    auto previousBudget = std::move(pending.Budget);
    pending.Budget = std::move(refreshedBudget).Value();
    pending.Plan = std::move(plan).Value();
    previousBudget.reset();
    {
        std::lock_guard lock(pending.StatusMutex);
        pending.Failure.reset();
    }
    pending.SetProgress(RuntimeChangeState::WaitingToCompile);
    StartWaitingBuilds();
    return Result<void>::Success();
}

RuntimeChangeStatus RuntimeChangeCoordinator::PollImpl(
    RuntimeChangeTicket ticket) {
    auto pending = Find(ticket);
    if (pending == nullptr) return Query(ticket);
    StartWaitingBuilds();
    const auto observe = [&]() -> RuntimeChangeStatus {
        return Query(ticket);
    };
    const auto failAndObserve = [&](Error failure, bool publicationRejected = false) -> RuntimeChangeStatus {
        MarkFailure(*pending, std::move(failure), publicationRejected);
        return Query(ticket);
    };
    const auto rebaseAndObserve =
        [&](const Error* cause = nullptr) -> RuntimeChangeStatus {
        static_cast<void>(Rebase(*pending, cause));
        return Query(ticket);
    };

    if (pending->AsyncQuiesceDeferred &&
        pending->AsyncQuiesce == nullptr &&
        !pending->Finalized.load(std::memory_order_acquire)) {
        auto prepared = _scheduler.PrepareAsyncQuiesce(
            pending->DeferredAsyncOwner,
            pending->DeferredAsyncWorld,
            pending->DeferredAsyncReason);
        if (!prepared) {
            if (prepared.GetError().Code() !=
                "async.quiesce_transaction_conflict") {
                return failAndObserve(prepared.GetError());
            }
            return observe();
        }
        pending->AsyncQuiesce = std::move(prepared).Value();
        pending->AsyncQuiesceDeferred = false;
        if (!pending->BuildTicket.IsValid() &&
            pending->State.load(std::memory_order_acquire) ==
                RuntimeChangeState::WaitingToCompile) {
            auto submitted = SubmitBuild(*pending);
            if (!submitted) return observe();
        }
    }

    // Scheduler may remove and trim a stale publication record before the
    // control thread can query its build ticket.  Consume the owner-side
    // marker first so history trimming cannot strand the public ticket.
    if (pending->SupersedePending.exchange(
            false, std::memory_order_acq_rel)) {
        if (pending->Finalized.load(std::memory_order_acquire) ||
            IsSettled(pending->State.load(std::memory_order_acquire))) {
            return observe();
        }
        Error staleCause{
            "scheduler.publication_closure_stale",
            "The publication closure became stale while another candidate was published."};
        // The Scheduler callback only publishes an atomic marker.  Prefer a
        // precise cause while the build record is still retained; history
        // trimming is allowed, in which case the stable stale cause above is
        // sufficient and Rebase captures the old ticket itself.
        if (pending->Scheduling != nullptr && pending->BuildTicket.IsValid()) {
            const auto build = pending->Scheduling->QueryBuild(
                pending->BuildTicket);
            if (build.Failure.has_value() &&
                build.Failure->Code() == "scheduler.publication_closure_stale") {
                staleCause = *build.Failure;
            }
        }
        if (pending->ModuleCandidate.has_value()) {
            return failAndObserve(Error::Compose(
                "runtime.publication_closure_stale",
                {"The module publication closure became stale and cannot be safely rebuilt: ",
                 staleCause.Message()}));
        }
        return rebaseAndObserve(&staleCause);
    }

    const auto current = pending->State.load(std::memory_order_acquire);
    // Unload has no Scheduler build ticket and is prepared by its dedicated
    // control-thread path.  Other queued states must inspect the build record
    // so a Scheduler-side Superseded transition cannot remain invisible.
    if (current == RuntimeChangeState::WaitingToCompile ||
        current == RuntimeChangeState::Failed || IsSettled(current) ||
        pending->Kind == RuntimeChangeKind::Unload) {
        return observe();
    }

    const bool wasQueued = current == RuntimeChangeState::Queued;
    const auto build = _scheduler.QueryBuild(pending->BuildTicket);
    if (build.State == ExecutionBuildState::Pending) {
        if (!wasQueued) {
            pending->SetProgress(RuntimeChangeState::Compiling);
        }
        return observe();
    }
    if (build.State == ExecutionBuildState::Superseded) {
        const bool closureStale =
            build.Failure.has_value() &&
            build.Failure->Code() == "scheduler.publication_closure_stale";
        if (closureStale && pending->ModuleCandidate.has_value()) {
            return failAndObserve(Error::Compose(
                "runtime.publication_closure_stale",
                {"The module publication closure became stale and cannot be safely rebuilt: ",
                 build.Failure->Message()}));
        }
        if (closureStale) {
            return rebaseAndObserve(&*build.Failure);
        }
        // Superseded is retryable only with an explicit closure-stale proof.
        // Other causes are structural failures and must not trigger an
        // unbounded rebase loop.
        return failAndObserve(build.Failure.value_or(Error{
            "runtime.execution_build_superseded",
            "The Scheduler superseded the execution candidate without a retryable closure-stale cause."}));
    }
    if (build.State == ExecutionBuildState::Failed ||
        build.State == ExecutionBuildState::Cancelled) {
        // Missing history is not Scheduler rejection authority. In particular,
        // it must not revoke a publication that already owns the claim.
        const bool publicationRejected = !build.Failure.has_value() ||
            build.Failure->Code() != "scheduler.build_ticket_invalid";
        return failAndObserve(build.Failure.value_or(Error{
            "runtime.execution_build_unavailable",
            "The runtime execution candidate cannot be published."}), publicationRejected);
    }
    // A queued record remains owned by its publication slot.  A Ready result
    // here means the slot disappeared without a terminal notification; fail
    // closed rather than duplicating the reservation or stranding the ticket.
    if (wasQueued) {
        if (build.State == ExecutionBuildState::Ready) {
            return failAndObserve(Error{
                "runtime.publication_queue_lost",
                "The Scheduler publication slot disappeared while the runtime ticket was queued."});
        }
        return observe();
    }
    if (build.State != ExecutionBuildState::Ready) {
        return observe();
    }
    pending->SetProgress(RuntimeChangeState::ReadyToPublish);
    auto reservation = _scheduler.ReservePublication(pending->BuildTicket);
    if (!reservation) {
        if (reservation.GetError().Code() ==
            "scheduler.publication_closure_stale") {
            if (pending->ModuleCandidate.has_value()) {
                return failAndObserve(Error{
                    "runtime.publication_closure_stale",
                    "The module publication closure became stale and cannot be safely rebuilt: " +
                        std::string(reservation.GetError().Message())});
            }
            return rebaseAndObserve(&reservation.GetError());
        }
        if (reservation.GetError().Code() ==
                "scheduler.publication_queue_busy" ||
            reservation.GetError().Code() ==
                "scheduler.publication_closure_busy" ||
            reservation.GetError().Code() ==
                "scheduler.publication_registry_busy") {
            return observe();
        }
        if (reservation.GetError().Code() ==
            "scheduler.plan_base_version_changed") {
            if (pending->ModuleCandidate.has_value()) {
                return failAndObserve(Error{
                    "runtime.reload_rebase_before_preflight",
                    "A reload baseline changed before module preflight; request a fresh module candidate."});
            }
            return rebaseAndObserve();
        }
        return failAndObserve(reservation.GetError());
    }
    auto worldReady = _worlds.PreflightReplacement(
        pending->WorldCandidate);
    if (!worldReady) {
        if (IsWorldBaselineChange(worldReady.GetError().Code())) {
            return rebaseAndObserve();
        }
        return failAndObserve(worldReady.GetError());
    }
    if (pending->ModuleCandidate.has_value()) {
        if (pending->ModuleCandidate->RequiresInstanceStateMigration()) {
            _scheduler.PumpAsyncRetirements();
            if (_scheduler.HasAsyncRetirementBlocker(
                    pending->ModuleCandidate->PreviousOwner(), {})) {
                pending->SetProgress(RuntimeChangeState::WaitingForLeases);
                return observe();
            }
        }
        auto moduleReady =
            _modules.PreflightReload(*pending->ModuleCandidate);
        if (!moduleReady) {
            if (moduleReady.GetError().Code() == "module.generation_busy" ||
                moduleReady.GetError().Code() ==
                    "module.publication_gate_busy" ||
                moduleReady.GetError().Code() == "resource.codec_publication_busy") {
                // Resource preflight has not mutated state on this Busy path,
                // and ModuleManager has reopened the lease gate. Retry the same
                // candidate/build; commit-boundary Busy remains a separate failure.
                pending->SetProgress(RuntimeChangeState::WaitingForLeases);
                return observe();
            }
            return failAndObserve(moduleReady.GetError());
        }
        const auto remainingStateBytes =
            pending->StateBytes > _config.MaxStateBytesPerChange
                ? 0
                : _config.MaxStateBytesPerChange - pending->StateBytes;
        const auto totalRemaining = RemainingStateBudget(pending->Ticket.RequestGeneration);
        const auto remainingTotalBytes = totalRemaining > pending->StateBytes ? totalRemaining - pending->StateBytes : 0;
        auto migrated = _modules.MigratePreparedState(
            *pending->ModuleCandidate, remainingStateBytes, remainingTotalBytes);
        if (!migrated) {
            if (migrated.GetError().Code() == "module.instance_state_total_budget_exceeded")
                return failAndObserve(StateBudgetFailure(false));
            if (migrated.GetError().Code() == "module.generation_busy" ||
                migrated.GetError().Code() ==
                    "module.instance_state_migration_busy") {
                pending->SetProgress(RuntimeChangeState::WaitingForLeases);
                return observe();
            }
            return failAndObserve(migrated.GetError());
        }
        if (!pending->ModuleStateMigrationAccounted &&
            migrated.Value() >
                std::numeric_limits<std::size_t>::max() - pending->StateBytes) {
            return failAndObserve(Error{
                "runtime.change_state_size_overflow",
                "The combined World and module instance state size overflowed."});
        }
        const auto totalStateBytes = pending->ModuleStateMigrationAccounted
                                         ? pending->StateBytes
                                         : pending->StateBytes + migrated.Value();
        if (!pending->ModuleStateMigrationAccounted &&
            totalStateBytes != pending->StateBytes) {
            auto stateBudget = ValidateStateBudget(
                totalStateBytes, pending->Ticket.RequestGeneration);
            if (!stateBudget) return failAndObserve(stateBudget.GetError());
            pending->Budget.reset();
            auto refreshedBudget = ReserveChangeBudget(
                *pending, totalStateBytes, pending->Plan);
            if (!refreshedBudget) {
                return failAndObserve(refreshedBudget.GetError());
            }
            pending->Budget = std::move(refreshedBudget).Value();
            pending->StateBytes = totalStateBytes;
        }
        pending->ModuleStateMigrationAccounted = true;
    }

    // Publish the readiness token before exposing the Scheduler slot as
    // Queued.  QueuePublication transitions its slot under the Scheduler
    // mutex and may be observed immediately by the boundary thread; filling
    // these fields afterwards permits a claim to race with a zero token and
    // can resurrect a cancellation.  The slot is still Reserved/Preparing
    // while this metadata is written, so no boundary claim can consume it.
    pending->ReadyRequestGeneration = pending->Ticket.RequestGeneration;
    pending->ReadyKind = pending->Kind;
    pending->ReadyBuildTicket = pending->BuildTicket;
    pending->ReadyPlanGeneration = pending->Plan == nullptr
                                       ? 0
                                       : pending->Plan->Generation();
    pending->ReadyPlanVersion = pending->Plan == nullptr
                                    ? ExecutionPlanVersion{}
                                    : pending->Plan->Version();
    if (IsWorldOnlyChange(pending->Kind)) {
        pending->ReadyModuleOwner = {};
    } else if (pending->ModuleCandidate) {
        pending->ReadyModuleOwner = pending->ModuleCandidate->CandidateOwner();
    } else if (pending->Kind == RuntimeChangeKind::UninstallWorld) {
        pending->ReadyModuleOwner = pending->WorldCandidate.PreviousOwner();
    } else {
        pending->ReadyModuleOwner = ModuleGenerationOwner{
            pending->Ticket.Module, pending->Modules == nullptr
                ? 0 : pending->Modules->GetCodeGeneration(pending->Ticket.Module)};
    }
    pending->ReadyModulePreflightGeneration =
        pending->ModuleCandidate.has_value()
            ? pending->ModuleCandidate->RequestGeneration()
            : 0;
    pending->ReadyCapabilityRevision =
        pending->ModuleCandidate.has_value()
            ? pending->ModuleCandidate->CapabilityRevision()
            : pending->Modules->CapabilityRevision();
    pending->ReadyWorldFingerprint = _worlds.PublicationFingerprint();
    pending->ReadySchedulerRevision = _scheduler.PublicationRevision();
    std::shared_ptr<PublicationLease> publicationLease;
    try {
        if (ShouldFailPendingChangeAllocation("publication_lifetime")) throw std::bad_alloc{};
        publicationLease = std::make_shared<PublicationLease>();
        publicationLease->Pending = pending;
        publicationLease->Budget = pending->Budget;
    } catch (...) {
        return failAndObserve(Error{"runtime.publication_lifetime_allocation_failed",
            "RuntimeControl could not retain the publication callback lifetime."});
    }
    std::uint64_t noClosure = 0;
    if (!pending->ActiveClosure.compare_exchange_strong(noClosure,
            pending->BuildTicket.RequestGeneration, std::memory_order_acq_rel)) {
        return failAndObserve(Error{"runtime.publication_readers_pending",
            "The previous publication closure still retains its candidate inputs."});
    }
    publicationLease->Attempt = pending->BuildTicket.RequestGeneration;
    auto queued = _scheduler.QueuePublication(
        std::move(reservation).Value(),
        ExecutionPublicationHooks{
            pending.get(),
            &RuntimeChangeCoordinator::CommitBeforeExecutionSwap,
            &RuntimeChangeCoordinator::CommitAfterExecutionSwap,
            &RuntimeChangeCoordinator::CancelPublication,
            publicationLease,
            &RuntimeChangeCoordinator::TryClaimExecutionSwap,
            &RuntimeChangeCoordinator::SupersedePublication,
            &RuntimeChangeCoordinator::ArmPublicationAtQueue,
            &RuntimeChangeCoordinator::CommitPublicationAtQueue,
            &RuntimeChangeCoordinator::ApplyOwnerState,
            &RuntimeChangeCoordinator::CommitAfterRegistryVisible,
            &RuntimeChangeCoordinator::PrepareAccessPublication,
        });
    if (!queued) {
        if (queued.GetError().Code() == "scheduler.resource_layout_stale") {
            return failAndObserve(queued.GetError());
        }
        if (queued.GetError().Code() ==
            "scheduler.publication_closure_stale") {
            if (pending->ModuleCandidate.has_value()) {
                return failAndObserve(Error{
                    "runtime.publication_closure_stale",
                    "The module publication closure became stale and cannot be safely rebuilt: " +
                        std::string(queued.GetError().Message())});
            }
            return rebaseAndObserve(&queued.GetError());
        }
        if (queued.GetError().Code() == "scheduler.plan_base_version_changed") {
            if (pending->ModuleCandidate.has_value()) {
                return failAndObserve(Error{
                    "runtime.reload_rebase_after_preflight",
                    "A reload baseline changed after module preflight; request a fresh module candidate."});
            }
            return rebaseAndObserve();
        }
        return failAndObserve(queued.GetError());
    }
    return observe();
}

RuntimeChangeStatus RuntimeChangeCoordinator::Query(
    RuntimeChangeTicket ticket) const {
    auto pending = Find(ticket);
    if (pending == nullptr) {
        RuntimeChangeStatus invalid;
        invalid.State = RuntimeChangeState::Failed;
        invalid.Failure = Error{
            "runtime.change_ticket_invalid",
            "The runtime change ticket is invalid or no longer retained."};
        return invalid;
    }
    RuntimeChangeStatus result;
    {
        std::lock_guard lock(pending->StatusMutex);
        result.State = pending->State.load(std::memory_order_acquire);
        result.Failure = pending->Failure;
        pending->RebaseHistory.CopyTo(result);
        result.Owner = pending->ObservedOwner;
        result.BuildTicket = pending->ObservedBuildTicket;
    }
    if (result.BuildTicket.IsValid()) {
        const auto build = _scheduler.QueryBuild(result.BuildTicket);
        result.PlanGeneration = build.PlanGeneration;
        result.PlannedPartitions = build.PlannedPartitions;
        result.CompiledPartitions = build.CompiledPartitions;
        result.ReusedPartitions = build.ReusedPartitions;
    }
    if (pending->ExecutionSwapped.load(std::memory_order_acquire)) {
        result.RetirementBlockerCount = pending->RetirementBlockerCount;
        result.DroppedRetirementBlockers =
            pending->DroppedRetirementBlockers;
        std::copy_n(
            pending->RetirementBlockers.begin(),
            result.RetirementBlockerCount,
            result.RetirementBlockers.begin());
        result.RetirementBlocked = pending->RetirementBlocked.load(
            std::memory_order_acquire);
    }
    return result;
}

bool RuntimeChangeCoordinator::AcknowledgeTerminalHistory(
    RuntimeChangeTicket ticket) noexcept {
    auto pending = Find(ticket);
    if (pending == nullptr) return false;
    if (!IsSettled(pending->State.load(std::memory_order_acquire))) {
        return false;
    }
    pending->TerminalHistoryAcknowledged.store(
        true, std::memory_order_release);
    return true;
}

bool RuntimeChangeCoordinator::HasMatchingReadyToken(
    const PendingChange& pending,
    bool validateEnvironment) noexcept {
    const auto token = pending.ReadyToken.load(std::memory_order_acquire);
    return token != 0 && token == pending.Ticket.RequestGeneration &&
        HasMatchingReadyInputs(pending, validateEnvironment);
}

bool RuntimeChangeCoordinator::HasMatchingReadyInputs(
    const PendingChange& pending, bool validateEnvironment) noexcept {
    const auto& readyBuild = pending.ReadyBuildTicket;
    const auto& build = pending.BuildTicket;
    const auto requiresCapabilityBaseline =
        pending.Kind == RuntimeChangeKind::Reload ||
        pending.Kind == RuntimeChangeKind::ScopedReload ||
        pending.Kind == RuntimeChangeKind::Unload;
    if (pending.ReadyRequestGeneration != pending.Ticket.RequestGeneration ||
        pending.ReadyKind != pending.Kind || pending.Modules == nullptr ||
        pending.Worlds == nullptr || pending.Scheduling == nullptr ||
        (validateEnvironment &&
         (pending.ReadyWorldFingerprint == 0 ||
          pending.ReadyWorldFingerprint !=
              pending.Worlds->PublicationFingerprint() ||
          pending.ReadySchedulerRevision == 0 ||
          pending.ReadySchedulerRevision !=
              pending.Scheduling->PublicationRevision())) ||
        (requiresCapabilityBaseline &&
         pending.ReadyCapabilityRevision !=
             pending.Modules->CapabilityRevision())) {
        return false;
    }
    if (IsWorldOnlyChange(pending.Kind)) {
        return pending.Ticket.World.IsValid() &&
               pending.Ticket.World == pending.World &&
               !pending.Ticket.Module.IsValid() &&
               !pending.ReadyModuleOwner.IsValid() &&
               pending.HasWorldCandidate &&
               pending.Plan != nullptr &&
               pending.ReadyPlanGeneration == pending.Plan->Generation() &&
               pending.ReadyPlanVersion == pending.Plan->Version() &&
               readyBuild.RequestGeneration == build.RequestGeneration &&
               readyBuild.BasePlanGeneration == build.BasePlanGeneration &&
               readyBuild.BaseVersion == build.BaseVersion;
    }
    if (!pending.ReadyModuleOwner.IsValid() ||
        pending.ReadyModuleOwner.Module != pending.Ticket.Module) {
        return false;
    }
    if (pending.Kind == RuntimeChangeKind::Unload) {
        return pending.UnloadCandidate.has_value() &&
               pending.UnloadCandidate->IsValid() &&
               pending.UnloadCandidate->Owner() == pending.ReadyModuleOwner &&
               pending.UnloadCandidate->PreflightGeneration() ==
                   pending.ReadyModulePreflightGeneration &&
               pending.Modules->GetCodeGeneration(pending.Ticket.Module) ==
                   pending.ReadyModuleOwner.CodeGeneration;
    }
    return
           readyBuild.RequestGeneration == build.RequestGeneration &&
           readyBuild.BasePlanGeneration == build.BasePlanGeneration &&
           readyBuild.BaseVersion == build.BaseVersion &&
           pending.Plan != nullptr &&
           pending.ReadyPlanGeneration == pending.Plan->Generation() &&
           pending.ReadyPlanVersion == pending.Plan->Version() &&
           (!pending.ModuleCandidate.has_value() ||
            pending.ModuleCandidate->RequestGeneration() ==
                pending.ReadyModulePreflightGeneration);
}

std::size_t RuntimeChangeCoordinator::PendingCount() const noexcept {
    std::lock_guard lock(_mutex);
    return static_cast<std::size_t>(std::count_if(
        _pending.begin(), _pending.end(), [](const auto& entry) {
            return !IsSettled(
                entry.second->State.load(std::memory_order_acquire));
        }));
}

bool RuntimeChangeCoordinator::PrepareAccessPublication(void* context,
    const ExecutionBuildTicket& ticket, const RuntimePlanSnapshot& plan, bool claimed,
    HostAccessPublicationProjection& projection) noexcept {
    projection = {};
    if (!context) return false;
    const auto& pending = *static_cast<const PendingChange*>(context);
    const auto& build = pending.BuildTicket;
    if (pending.Finalized.load(std::memory_order_acquire) || pending.Plan.get() != &plan ||
        ticket.RequestGeneration != build.RequestGeneration ||
        ticket.BasePlanGeneration != build.BasePlanGeneration || ticket.BaseVersion != build.BaseVersion)
        return false;
    if (claimed) {
        if (pending.PublicationClaim.load(std::memory_order_acquire) != PublicationClaimState::Claimed ||
            !pending.PublicationStarted.load(std::memory_order_acquire) ||
            !HasMatchingReadyInputs(pending, false)) return false;
    } else {
        const auto state = pending.State.load(std::memory_order_acquire);
        const auto claim = pending.PublicationClaim.load(std::memory_order_acquire);
        if (!((state == RuntimeChangeState::Queued && claim == PublicationClaimState::Open) ||
              (state == RuntimeChangeState::ReadyToPublish && claim == PublicationClaimState::Arming)) ||
            pending.PublicationStarted.load(std::memory_order_acquire) ||
            !HasMatchingReadyToken(pending, false)) return false;
    }
    return !pending.HasWorldCandidate || pending.Worlds->PrepareAccessPublication(pending.WorldCandidate, plan, projection);
}

bool RuntimeChangeCoordinator::ArmPublicationAtQueue(void* context) noexcept {
    if (context == nullptr) return false;
    auto& pending = *static_cast<PendingChange*>(context);

    // Claim the arm phase before publishing the token.  MarkFailure and
    // CancelChange can claim Arming as well, which prevents either path from
    // being overwritten by a late readiness store.
    auto expectedClaim = PublicationClaimState::Open;
    if (!pending.PublicationClaim.compare_exchange_strong(
            expectedClaim,
            PublicationClaimState::Arming,
            std::memory_order_acq_rel,
            std::memory_order_acquire)) {
        return false;
    }
    if (pending.Finalized.load(std::memory_order_acquire) ||
        pending.State.load(std::memory_order_acquire) !=
            RuntimeChangeState::ReadyToPublish) {
        auto expectedArming = PublicationClaimState::Arming;
        static_cast<void>(pending.PublicationClaim.compare_exchange_strong(
            expectedArming,
            PublicationClaimState::Cancelled,
            std::memory_order_acq_rel,
            std::memory_order_acquire));
        return false;
    }

    // Keep the public state at ReadyToPublish until Scheduler has made its
    // slot visible.  ReadyToken is an internal arm marker in this phase; the
    // boundary validation path intentionally ignores it while the state is
    // not Queued.
    pending.ReadyToken.store(
        pending.Ticket.RequestGeneration, std::memory_order_release);
    if (pending.Finalized.load(std::memory_order_acquire) ||
        pending.State.load(std::memory_order_acquire) !=
            RuntimeChangeState::ReadyToPublish) {
        pending.ReadyToken.store(0, std::memory_order_release);
        auto expectedArming = PublicationClaimState::Arming;
        static_cast<void>(pending.PublicationClaim.compare_exchange_strong(
            expectedArming,
            PublicationClaimState::Cancelled,
            std::memory_order_acq_rel,
            std::memory_order_acquire));
        return false;
    }
    return true;
}

void RuntimeChangeCoordinator::CommitPublicationAtQueue(
    void* context) noexcept {
    if (context == nullptr) return;
    auto& pending = *static_cast<PendingChange*>(context);
    if (pending.Finalized.load(std::memory_order_acquire)) return;

    // The Scheduler slot has already been release-stored as Queued when this
    // callback runs. Publish the public state only now. A boundary claim may
    // race and complete the same transition; its claim path handles that
    // case and leaves the terminal state authoritative.
    auto expectedState = RuntimeChangeState::ReadyToPublish;
    if (!pending.State.compare_exchange_strong(
            expectedState,
            RuntimeChangeState::Queued,
            std::memory_order_acq_rel,
            std::memory_order_acquire)) {
        return;
    }
    auto expectedClaim = PublicationClaimState::Arming;
    if (!pending.PublicationClaim.compare_exchange_strong(
            expectedClaim,
            PublicationClaimState::Open,
            std::memory_order_release,
            std::memory_order_acquire)) {
        // A terminal/c boundary claim won while the state was being
        // committed. Never leave an armed token visible after cancellation;
        // a successful boundary claim owns the token and will consume it.
        if (expectedClaim != PublicationClaimState::Claimed) {
            pending.ReadyToken.store(0, std::memory_order_release);
        }
    }
}

void RuntimeChangeCoordinator::CommitBeforeExecutionSwap(
    void* context) noexcept {
    static_cast<void>(context);
}

bool RuntimeChangeCoordinator::TryClaimExecutionSwap(
    void* context) noexcept {
    auto& pending = *static_cast<PendingChange*>(context);
    const auto observedState = pending.State.load(std::memory_order_acquire);
    const auto observedClaim = pending.PublicationClaim.load(
        std::memory_order_acquire);
    const bool armed =
        observedState == RuntimeChangeState::ReadyToPublish &&
        observedClaim == PublicationClaimState::Arming;
    const bool queued =
        observedState == RuntimeChangeState::Queued &&
        observedClaim == PublicationClaimState::Open;
    if (pending.Finalized.load(std::memory_order_acquire) ||
        pending.PublicationStarted.load(std::memory_order_acquire) ||
        (!armed && !queued) || !HasMatchingReadyToken(pending, false)) {
        return false;
    }
    const auto controlProvider = pending.Kind == RuntimeChangeKind::ScopedReload
        ? pending.WorldCandidate.PreviousOwner()
        : pending.ModuleCandidate ? pending.ModuleCandidate->PreviousOwner() : ModuleGenerationOwner{};
    if (controlProvider.IsValid() &&
        pending.Worlds != nullptr &&
        pending.Worlds->HasActiveControlCredentials(
            controlProvider, pending.HasWorldCandidate ? &pending.WorldCandidate : nullptr)) {
        pending.BoundaryFailure.store(
            BoundaryFailureReason::ConsumerCredentialsActive,
            std::memory_order_relaxed);
        pending.BoundaryCommitFailed.store(true, std::memory_order_release);
        return false;
    }
    if (pending.HasWorldCandidate &&
        (pending.Worlds == nullptr || !pending.Worlds->MatchesQuiescenceTargets(pending.WorldCandidate))) {
        pending.BoundaryFailure.store(
            BoundaryFailureReason::QuiescenceTargetsChanged,
            std::memory_order_relaxed);
        pending.BoundaryCommitFailed.store(true, std::memory_order_release);
        return false;
    }
    if (IsWorldOnlyChange(pending.Kind)) {
        if (!pending.Ticket.World.IsValid() ||
            pending.Ticket.World != pending.World) {
            return false;
        }
    } else if (pending.ModuleCandidate.has_value()) {
        if (pending.ModuleCandidate->CandidateOwner() !=
            pending.ReadyModuleOwner) {
            return false;
        }
    } else if (pending.Kind == RuntimeChangeKind::UninstallWorld) {
        if (!pending.HasWorldCandidate ||
            pending.Worlds->ModuleBindingOwner(pending.World, pending.Ticket.Module) !=
                pending.ReadyModuleOwner) {
            return false;
        }
    } else if (pending.Modules == nullptr ||
               pending.Modules->GetCodeGeneration(pending.Ticket.Module) !=
                   pending.ReadyModuleOwner.CodeGeneration) {
        return false;
    }
    if (!IsWorldOnlyChange(pending.Kind) &&
        pending.HasWorldCandidate &&
        pending.WorldCandidate.CandidateOwner() != pending.ReadyModuleOwner) {
        return false;
    }
    // If the arm callback has completed but its post-visibility commit has
    // not yet run, the Scheduler slot is already Queued. Publish the public
    // Runtime state before claiming so a cancellation cannot be overwritten
    // by a late state store.
    if (armed) {
        auto expectedState = RuntimeChangeState::ReadyToPublish;
        if (!pending.State.compare_exchange_strong(
                expectedState,
                RuntimeChangeState::Queued,
                std::memory_order_acq_rel,
                std::memory_order_acquire)) {
            return false;
        }
    }
    auto expectedClaim = armed
                             ? PublicationClaimState::Arming
                             : PublicationClaimState::Open;
    if (!pending.PublicationClaim.compare_exchange_strong(
            expectedClaim,
            PublicationClaimState::Claimed,
            std::memory_order_acq_rel)) {
        return false;
    }
    pending.PublicationStarted.store(true, std::memory_order_release);
    pending.ReadyToken.store(0, std::memory_order_release);
    return true;
}

bool RuntimeChangeCoordinator::ApplyOwnerState(void* context) noexcept {
    auto& pending = *static_cast<PendingChange*>(context);
    if (!pending.PublicationStarted.load(std::memory_order_acquire) ||
        pending.Finalized.load(std::memory_order_acquire)) {
        return false;
    }
    if (pending.ModuleCandidate.has_value()) {
        if (!pending.Modules->CommitReload(*pending.ModuleCandidate)) {
            if (pending.ModuleCandidate->_lastCommitStatus ==
                ModuleReloadCommitStatus::Busy) {
                pending.BoundaryCommitBusy.store(
                    true, std::memory_order_release);
            } else {
                pending.BoundaryCommitFailed.store(
                    true, std::memory_order_release);
            }
            return false;
        }
    }
    if (pending.AsyncQuiesce != nullptr && !pending.AsyncQuiesceCommitted) {
        auto committed = pending.Scheduling->CommitAsyncQuiesce(
            pending.AsyncQuiesce);
        if (!committed) {
            std::terminate();
        }
        if (committed.Value().BlockerCount != 0 ||
            committed.Value().DroppedBlockers != 0) {
            for (std::size_t index = 0;
                 index < committed.Value().BlockerCount;
                 ++index) {
                if (pending.RetirementBlockerCount ==
                    pending.RetirementBlockers.size()) {
                    ++pending.DroppedRetirementBlockers;
                    continue;
                }
                const auto& source = committed.Value().Blockers[index];
                auto& target = pending.RetirementBlockers[
                    pending.RetirementBlockerCount++];
                target.Kind = source.WorkerArena
                                  ? RuntimeRetirementParticipantKind::WorkerArena
                                  : RuntimeRetirementParticipantKind::AsyncExecution;
                target.Owner = source.Owner;
                target.Scope = source.Scope;
                target.Partition = source.Partition;
                target.Error = source.Error;
            }
            pending.DroppedRetirementBlockers +=
                committed.Value().DroppedBlockers;
            pending.RetirementBlocked.store(true, std::memory_order_release);
        }
        pending.AsyncQuiesceCommitted = true;
    }
    if (pending.HasWorldCandidate) {
        WorldCommitReport report;
        auto committed = pending.Worlds->Commit(
            pending.WorldCandidate, &report);
        if (!committed) {
            std::terminate();
        }
        if (report.Quiesce.HasBlockers()) {
            for (std::size_t index = 0;
                 index < report.Quiesce.BlockerCount;
                 ++index) {
                if (pending.RetirementBlockerCount ==
                    pending.RetirementBlockers.size()) {
                    ++pending.DroppedRetirementBlockers;
                    continue;
                }
                const auto& source = report.Quiesce.Blockers[index];
                auto& target = pending.RetirementBlockers[
                    pending.RetirementBlockerCount++];
                target.Kind =
                    source.Kind == WorldQuiesceParticipantKind::Control
                        ? RuntimeRetirementParticipantKind::Control
                        : source.Kind == WorldQuiesceParticipantKind::System
                              ? RuntimeRetirementParticipantKind::System
                              : RuntimeRetirementParticipantKind::Launcher;
                target.Owner = source.Owner;
                target.Scope = source.Scope;
                target.Type = source.Type;
                target.Error = source.Error;
            }
            pending.DroppedRetirementBlockers +=
                report.Quiesce.DroppedBlockers;
            pending.RetirementBlocked.store(true, std::memory_order_release);
        }
    }
    return true;
}

void RuntimeChangeCoordinator::CommitAfterExecutionSwap(
    void* context) noexcept {
    static_cast<void>(context);
}

void RuntimeChangeCoordinator::CommitAfterRegistryVisible(
    void* context) noexcept {
    auto& pending = *static_cast<PendingChange*>(context);
    if (!pending.PublicationStarted.load(std::memory_order_acquire) ||
        pending.Finalized.load(std::memory_order_acquire)) {
        return;
    }
    pending.ExecutionSwapped.store(true, std::memory_order_release);
}

std::size_t
RuntimeChangeCoordinator::CompletePublicationsAtEpochBoundary() noexcept {
    if (!_publicationGateBound) return 0;
    PublicationVisibilityGuard visibility(
        _scheduler.SharedPublicationVisibilityGate(), std::try_to_lock);
    if (!visibility.OwnsLock()) return 0;
    std::size_t published = 0;
    for (std::size_t index = 0; index < _retirementSlotCount; ++index) {
        auto* completed = _retirementSlots[index].Visible.load(
            std::memory_order_acquire);
        if (completed == nullptr ||
            completed->Finalized.load(std::memory_order_acquire)) {
            continue;
        }
        if (completed->Kind == RuntimeChangeKind::Unload) {
            if (completed->State.load(std::memory_order_acquire) !=
                    RuntimeChangeState::Queued ||
                !HasMatchingReadyToken(*completed)) {
                continue;
            }
            auto expectedClaim = PublicationClaimState::Open;
            if (!completed->PublicationClaim.compare_exchange_strong(
                    expectedClaim,
                    PublicationClaimState::Claimed,
                    std::memory_order_acq_rel)) {
                continue;
            }
            completed->PublicationStarted.store(
                true, std::memory_order_release);
            completed->ReadyToken.store(0, std::memory_order_release);
            if (!completed->Modules->CommitUnloadAtEpochBoundary(
                    *completed->UnloadCandidate)) {
                completed->BoundaryCommitFailed.store(
                    true, std::memory_order_release);
                continue;
            }
        } else if (!completed->ExecutionSwapped.load(
                       std::memory_order_acquire)) {
            continue;
        }
        completed->Finalized.store(true, std::memory_order_release);
        completed->RetirementReady.store(true, std::memory_order_release);
        completed->State.store(
            RuntimeChangeState::Published, std::memory_order_release);
        ++published;
    }
    return published;
}

std::size_t RuntimeChangeCoordinator::DrainRetiredChangesImpl() noexcept {
    if (!_publicationGateBound) return 0;
    std::size_t retired = 0;
    for (std::size_t index = 0; index < _retirementSlotCount; ++index) {
        std::shared_ptr<PendingChange> completed;
        {
            std::lock_guard lock(_mutex);
            completed = _retirementSlots[index].Owner;
        }
        if (completed == nullptr ||
            !completed->RetirementReady.load(std::memory_order_acquire) ||
            completed->RetirementDrained.load(std::memory_order_acquire)) {
            continue;
        }
        auto retirementBudget = HoldEmergencyBudget(
            _budget,
            BudgetAdmissionCategory::Retirement,
            MakeTypeId("tye.runtime.retirement"),
            completed->Ticket);
        if (_budget != nullptr && !retirementBudget) {
            continue;
        }
        // Published preparation is no longer a reader. Its whole-plan view
        // must not retain independent generations behind this closure's old
        // physical work; Scheduler's subset and the original candidate own it.
        completed->Plan.reset();
        if (completed->ActiveClosure.load(std::memory_order_acquire) != 0) continue;
        if (!completed->RetirementReady.load(std::memory_order_acquire) ||
            completed->RetirementDrained.load(std::memory_order_acquire)) {
            continue;
        }
        ModuleGenerationOwner asyncOwner;
        AsyncScopeIdentity asyncWorld;
        if (completed->AsyncQuiesce != nullptr) {
            asyncOwner = completed->AsyncQuiesce->Owner;
            asyncWorld = completed->AsyncQuiesce->World;
        } else if (completed->Kind == RuntimeChangeKind::DestroyWorld) {
            asyncWorld = completed->World;
        } else if (completed->Kind == RuntimeChangeKind::ActivateWorld) {
            // Activation retires no prior World work.
        } else if (completed->ModuleCandidate.has_value()) {
            asyncOwner = completed->ModuleCandidate->PreviousOwner();
            if (completed->Kind == RuntimeChangeKind::ScopedReload) {
                asyncWorld = completed->World;
            }
        } else if (completed->UnloadCandidate.has_value()) {
            asyncOwner = completed->UnloadCandidate->Owner();
        } else if (completed->HasWorldCandidate) {
            asyncOwner = completed->WorldCandidate.PreviousOwner();
            asyncWorld = completed->World;
        }
        if (completed->AsyncQuiesce != nullptr &&
            completed->AsyncQuiesce->Phase.load(std::memory_order_acquire) ==
                AsyncQuiesceTransactionPhase::ResidentRetiring) {
            auto retried = completed->Scheduling->CommitAsyncQuiesce(
                completed->AsyncQuiesce);
            if (!retried || retried.Value().BlockerCount != 0 ||
                retried.Value().DroppedBlockers != 0) {
                continue;
            }
        }
        if (asyncOwner.IsValid() || asyncWorld.IsValid()) {
            _scheduler.PumpAsyncRetirements();
            if (_scheduler.HasAsyncRetirementBlocker(
                    asyncOwner, asyncWorld)) {
                continue;
            }
        }
        if (completed->HasWorldCandidate) {
            if (!completed->Worlds->Retire(completed->WorldCandidate)) {
                continue;
            }
            completed->HasWorldCandidate = false;
            // Terminal ticket history owns diagnostic identity, not retired
            // candidate storage or its emergency reservation slots.
            completed->WorldCandidate = {};
        }
        ReleaseScopes(*completed);
        if (completed->ModuleCandidate.has_value()) {
            if (!completed->Modules->RetireReload(
                    *completed->ModuleCandidate)) {
                continue;
            }
            completed->ModuleCandidate.reset();
        }
        if (completed->UnloadCandidate.has_value()) {
            completed->Modules->RetireUnload(*completed->UnloadCandidate);
            completed->UnloadCandidate.reset();
        }
        completed->RetirementBlocked.store(false, std::memory_order_release);
        ReleaseRetirementSlot(*completed);
        ++retired;
    }
    return retired;
}

void RuntimeChangeCoordinator::CancelChange(
    PendingChange& pending, bool publicationRejected) noexcept {
    if (!pending.ClaimTerminal(publicationRejected)) return;
    pending.ReadyToken.store(0, std::memory_order_release);
    pending.State.store(
        RuntimeChangeState::Cancelled, std::memory_order_release);
    pending.CleanupPending.store(true, std::memory_order_release);
}

void RuntimeChangeCoordinator::DrainDeferredCleanups() noexcept {
    for (std::size_t index = 0; index < _retirementSlotCount; ++index) {
        std::shared_ptr<PendingChange> pending;
        {
            std::lock_guard lock(_mutex);
            pending = _retirementSlots[index].Owner;
        }
        if (pending == nullptr ||
            !pending->CleanupPending.exchange(
                false, std::memory_order_acq_rel)) {
            continue;
        }
        CleanupChange(*pending);
        if (pending->CleanupComplete.load(std::memory_order_acquire)) ReleaseRetirementSlot(*pending);
        else pending->CleanupPending.store(true, std::memory_order_release);
    }
}

void RuntimeChangeCoordinator::CancelPublication(void* context) noexcept {
    auto& pending = *static_cast<PendingChange*>(context);
    if (pending.BoundaryCommitBusy.exchange(
            false, std::memory_order_acq_rel)) {
        pending.Coordinator->MarkFailure(pending, Error{
            "runtime.resource_reload_busy",
            "Resource reload publication failed because the resource registry was busy; the caller may submit a new reload after cleanup."}, true);
        return;
    }
    if (pending.BoundaryCommitFailed.exchange(
            false, std::memory_order_acq_rel)) {
        auto failure = DescribeBoundaryFailure(pending.BoundaryFailure.exchange(
            BoundaryFailureReason::Invariant, std::memory_order_relaxed));
        pending.Coordinator->MarkFailure(pending, std::move(failure), true);
        return;
    }
    CancelChange(pending, true);
}

void RuntimeChangeCoordinator::SupersedePublication(void* context) noexcept {
    if (context == nullptr) return;
    auto& pending = *static_cast<PendingChange*>(context);
    // Scheduler invokes this callback from publication preparation.  Keep it
    // strictly non-blocking: the control thread will claim management and do
    // all build-history/error-detail work when it consumes the marker.
    pending.SupersedePending.store(true, std::memory_order_release);
    pending.ReadyToken.store(0, std::memory_order_release);
}

Result<void> RuntimeChangeCoordinator::Cancel(
    RuntimeChangeTicket ticket, bool deferCleanup) {
    auto pending = Find(ticket);
    if (pending == nullptr) {
        return Result<void>::Failure(
            "runtime.ticket_unknown",
            "The runtime change ticket is unknown to this coordinator.");
    }
    if (IsSettled(pending->State.load(std::memory_order_acquire))) {
        return Result<void>::Failure(
            "runtime.ticket_settled",
            "The runtime change ticket has already reached a terminal state or publication has claimed it.");
    }
    auto expectedClaim = PublicationClaimState::Open;
    while (!pending->PublicationClaim.compare_exchange_weak(
            expectedClaim, PublicationClaimState::Cancelled, std::memory_order_acq_rel)) {
        if (expectedClaim != PublicationClaimState::Open && expectedClaim != PublicationClaimState::Arming) {
            return Result<void>::Failure(
                "runtime.ticket_settled",
                "Publication or cancellation already claimed this runtime ticket.");
        }
    }
    CancelChange(*pending);
    if (deferCleanup) return Result<void>::Success();
    ManagementClaim claim(*this);
    if (claim && !_scheduler.IsRunning()) {
        DrainDeferredCleanups();
    }
    if (claim) StartWaitingBuilds();
    return Result<void>::Success();
}

Result<void> RuntimeChangeCoordinator::CancelPendingChange(
    ModuleHandle module) {
    RuntimeChangeTicket ticket;
    {
        std::lock_guard lock(_mutex);
        const auto indexed = _pendingByModule.find(module);
        if (indexed != _pendingByModule.end()) {
            const auto found = _pending.find(indexed->second);
            if (found != _pending.end()) ticket = found->second->Ticket;
        }
    }
    return Cancel(ticket);
}

void RuntimeChangeCoordinator::PrepareControlThreadImpl() noexcept {
    if (!_publicationGateBound) return;
    PrepareSnapshotObservation observation;
    try {
        _scheduler.DrainRetiredPublications();
        static_cast<void>(DrainRetiredChangesImpl());
        _modules.DrainCommittedRetirements();
        DrainDeferredCleanups();
        for (std::size_t index = 0; index < _retirementSlotCount; ++index) {
            auto* pending = _retirementSlots[index].Visible.load(
                std::memory_order_acquire);
            if (pending != nullptr &&
                pending->BoundaryCommitFailed.exchange(
                    false, std::memory_order_acq_rel)) {
                auto failure = DescribeBoundaryFailure(pending->BoundaryFailure.exchange(
                    BoundaryFailureReason::Invariant, std::memory_order_relaxed));
                MarkFailure(*pending, std::move(failure), true);
            }
            if (pending != nullptr &&
                pending->BoundaryCommitBusy.exchange(
                    false, std::memory_order_acq_rel)) {
                MarkFailure(*pending, Error{
                    "runtime.resource_reload_busy",
                    "Resource reload publication failed because the resource registry was busy; the caller may submit a new reload after cleanup."}, true);
            }
        }
        DrainDeferredCleanups();
        StartWaitingBuilds();
        observation.Begin();
        std::vector<RuntimeChangeTicket> tickets;
        {
            std::lock_guard lock(_mutex);
            tickets.reserve(_pending.size());
            for (const auto& [generation, pending] : _pending) {
                static_cast<void>(generation);
                // Terminal states need no build polling. Their independent
                // cleanup/retirement pumps ran above; history remains queryable.
                if (!IsSettled(pending->State.load(std::memory_order_acquire)))
                    tickets.push_back(pending->Ticket);
            }
        }
        std::sort(
            tickets.begin(), tickets.end(), [](auto left, auto right) {
                return left.RequestGeneration < right.RequestGeneration;
            });
        for (const auto ticket : tickets) {
            auto pending = Find(ticket);
            if (pending == nullptr) continue;
            try {
                const auto state = pending->State.load(
                    std::memory_order_acquire);
                if (pending->Kind == RuntimeChangeKind::Unload &&
                    (state == RuntimeChangeState::Queued ||
                     state == RuntimeChangeState::WaitingForLeases ||
                     state == RuntimeChangeState::ReadyToPublish)) {
                    if (state == RuntimeChangeState::Queued &&
                        HasMatchingReadyToken(*pending)) {
                        continue;
                    }
                    auto prepareClaim = PublicationClaimState::Open;
                    if (!pending->PublicationClaim.compare_exchange_strong(
                            prepareClaim, PublicationClaimState::Arming,
                            std::memory_order_acq_rel)) continue;
                    pending->ReadyToken.store(0, std::memory_order_release);
                    pending->SetProgress(RuntimeChangeState::WaitingForLeases);
                    if (pending->UnloadCandidate.has_value()) {
                        _modules.CancelUnload(*pending->UnloadCandidate);
                        pending->UnloadCandidate.reset();
                    }
                    auto prepared = _modules.PrepareUnload(ticket.Module);
                    if (!prepared) {
                        if (prepared.GetError().Code() ==
                            "module.generation_busy") {
                            auto arming = PublicationClaimState::Arming;
                            static_cast<void>(pending->PublicationClaim.compare_exchange_strong(
                                arming, PublicationClaimState::Open, std::memory_order_acq_rel));
                        } else {
                            MarkFailure(*pending, prepared.GetError());
                        }
                        continue;
                    }
                    pending->UnloadCandidate.emplace(
                        std::move(prepared).Value());
                    RefreshObservation(*pending);
                    pending->ReadyRequestGeneration =
                        ticket.RequestGeneration;
                    pending->ReadyKind = pending->Kind;
                    pending->ReadyModuleOwner =
                        pending->UnloadCandidate->Owner();
                    pending->ReadyModulePreflightGeneration =
                        pending->UnloadCandidate->PreflightGeneration();
                    pending->ReadyCapabilityRevision =
                        pending->UnloadCandidate->CapabilityRevision();
                    pending->ReadyWorldFingerprint =
                        _worlds.PublicationFingerprint();
                    pending->ReadySchedulerRevision =
                        _scheduler.PublicationRevision();
                    auto arming = PublicationClaimState::Arming;
                    if (pending->PublicationClaim.compare_exchange_strong(
                            arming, PublicationClaimState::Open, std::memory_order_acq_rel)) {
                        pending->SetProgress(RuntimeChangeState::ReadyToPublish);
                        if (ArmPublicationAtQueue(pending.get())) CommitPublicationAtQueue(pending.get());
                    }
                    continue;
                }
                const auto status = PollImpl(ticket);
                static_cast<void>(status);
            } catch (const std::exception& exception) {
                MarkFailure(*pending, Error{
                    "runtime.epoch_change_exception", exception.what()});
            } catch (...) {
                MarkFailure(*pending, Error{
                    "runtime.epoch_change_exception",
                    "Runtime change preparation threw an unknown exception."});
            }
        }
    } catch (...) {
        // Snapshot preparation may itself have failed to allocate. The
        // original retirement slots already own every registered request;
        // retain one at a time and release it outside the registry lock.
        for (std::size_t index = 0; index < _retirementSlotCount; ++index) {
            std::shared_ptr<PendingChange> pending;
            {
                std::lock_guard lock(_mutex);
                pending = _retirementSlots[index].Owner;
            }
            if (pending == nullptr ||
                IsSettled(pending->State.load(std::memory_order_acquire))) continue;
            MarkFailure(*pending, Error{
                "runtime.epoch_change_exception",
                "Runtime change preparation failed at the epoch boundary."});
        }
    }
}

bool RuntimeChangeCoordinator::ValidateReadyAtEpochBoundary(
    std::size_t* validated) const noexcept {
    try {
        std::size_t count = 0;
        for (std::size_t index = 0; index < _retirementSlotCount; ++index) {
            const auto* pending = _retirementSlots[index].Visible.load(
                std::memory_order_acquire);
            if (pending == nullptr) continue;
            const auto state = pending->State.load(std::memory_order_acquire);
            if (state != RuntimeChangeState::Queued) {
                continue;
            }
            if (HasMatchingReadyToken(*pending, false)) {
                ++count;
            }
        }
        if (validated != nullptr) *validated = count;
        // Per-change validation is performed by TryClaimExecutionSwap at the
        // publication slot linearization point. A stale change must not veto
        // unrelated closures in the same boundary batch.
        return true;
    } catch (...) {
        return false;
    }
}

}  // namespace tye
