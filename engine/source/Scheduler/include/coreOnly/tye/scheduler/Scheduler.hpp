#ifndef TYE_CORE_SCHEDULER_CONTROL_SCHEDULER_HPP
#define TYE_CORE_SCHEDULER_CONTROL_SCHEDULER_HPP

// Internal kernel contract. This header is never installed for modules.

#include <cstddef>
#include <cstdint>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include <Executor/include/coreOnly/tye/executor/ActiveExecutionSet.hpp>
#include <Executor/include/coreOnly/tye/executor/CompiledExecutionGraph.hpp>
#include <Executor/include/coreOnly/tye/execution/ExecutionReport.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/SchedulerIntegration.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/SchedulerDiagnostics.hpp>
#include <Scheduler/include/Interface/tye/system/SystemHost.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/PublicationClosure.hpp>
#include <Executor/include/coreOnly/tye/execution/RuntimePlan.hpp>
#include <common/include/coreOnly/tye/common/EventLog.hpp>
#include <common/include/coreOnly/tye/common/PublicationVisibility.hpp>
#include <ModuleSdk/include/Support/tye/common/Result.hpp>

namespace tye {
namespace identity_test { struct Access; }
namespace scheduler_test { struct ColdStartupAccess; }

class BudgetLedger;
class Executor;
class RuntimeControl;
class HostAccessPublicationProjection;

struct SchedulerConfig final {
#ifdef NDEBUG
    AmbiguousAccessPolicy AccessPolicy =
        AmbiguousAccessPolicy::StableSerialize;
#else
    AmbiguousAccessPolicy AccessPolicy =
        AmbiguousAccessPolicy::Reject;
#endif
    std::size_t MaxPendingPublications = 16;
    std::size_t MaxConcurrentBuilds = 2;
    std::size_t MaxQueuedBuilds = 16;
    ExecutionMode Mode = ExecutionMode::Parallel;
};

struct SchedulerRunReport final {
    std::size_t Epochs = 0;
    std::size_t Executed = 0;
    std::size_t Failed = 0;
    std::size_t Skipped = 0;
    std::size_t Waiting = 0;
    std::size_t MaxParallelWidth = 0;
    bool CoreFatal = false;
    ExecutionStopReason StopReason = ExecutionStopReason::None;
    // Scheduler-owned absolute Epoch of the fatal result, zero if none.
    std::uint64_t FatalEpoch = 0;
    ExecutionMode Mode = ExecutionMode::Parallel;
    std::uint64_t OrderVersion = 0;
    // Last executed Epoch's schedule, which may change only at publication.
    std::uint64_t OrderFingerprint = 0;
};

// Invoked on the Scheduler control thread immediately before each Epoch.
// Preparation is deliberately outside CommitEpochBoundary so callers may do
// fallible work without widening the no-fail publication section.
struct SchedulerEpochPreparationHook final {
    void* Context = nullptr;
    bool (*Prepare)(void*) noexcept = nullptr;

    [[nodiscard]] bool IsValid() const noexcept {
        return Context == nullptr || Prepare != nullptr;
    }
};

struct GraphBuildReport final {
    std::uint64_t GraphGeneration = 0;
    std::uint64_t RootRevision = 0;
    std::size_t Commands = 0;
    bool Reused = false;
};

struct ExecutionBuildTicket final {
    std::uint64_t RequestGeneration = 0;
    std::uint64_t BasePlanGeneration = 0;
    ExecutionPlanVersion BaseVersion;

    [[nodiscard]] bool IsValid() const noexcept {
        return RequestGeneration != 0;
    }
};

class Scheduler;
struct SchedulerLifetimeGate;

class ExecutionPublicationReservation final {
public:
    ExecutionPublicationReservation() noexcept = default;
    ~ExecutionPublicationReservation();

    ExecutionPublicationReservation(
        const ExecutionPublicationReservation&) = delete;
    ExecutionPublicationReservation& operator=(
        const ExecutionPublicationReservation&) = delete;
    ExecutionPublicationReservation(
        ExecutionPublicationReservation&& other) noexcept;
    ExecutionPublicationReservation& operator=(
        ExecutionPublicationReservation&& other) noexcept;

    [[nodiscard]] bool IsValid() const noexcept {
        return _lifetimeGate != nullptr && _ticket.IsValid() && _token != 0;
    }
    void Cancel() noexcept;

private:
    friend class Scheduler;

    ExecutionPublicationReservation(
        std::shared_ptr<SchedulerLifetimeGate> lifetimeGate,
        ExecutionBuildTicket ticket,
        std::uint64_t token) noexcept
        : _lifetimeGate(std::move(lifetimeGate)),
          _ticket(ticket),
          _token(token) {}

    std::shared_ptr<SchedulerLifetimeGate> _lifetimeGate;
    ExecutionBuildTicket _ticket;
    std::uint64_t _token = 0;
};

enum class ExecutionBuildState : std::uint8_t {
    Pending,
    Ready,
    Queued,
    Publishing,
    Published,
    Failed,
    Cancelled,
    Superseded,
};

struct ExecutionBuildStatus final {
    ExecutionBuildState State = ExecutionBuildState::Failed;
    std::uint64_t PlanGeneration = 0;
    std::size_t PlannedPartitions = 0;
    std::size_t CompiledPartitions = 0;
    std::size_t ReusedPartitions = 0;
    std::optional<Error> Failure;
};

struct ExecutionPublicationHooks final {
    void* Context = nullptr;
    void (*BeforeExecutionSwap)(void*) noexcept = nullptr;
    void (*AfterExecutionSwap)(void*) noexcept = nullptr;
    void (*Cancel)(void*) noexcept = nullptr;
    // Retains Context and any callback code owner for every callback body,
    // including callbacks that run without the Scheduler registry mutex.
    std::shared_ptr<const void> Lifetime;
    // The claim is the per-publication linearization point shared with
    // RuntimeControl cancellation. Returning false aborts publication before
    // the active execution set is exchanged.
    bool (*TryClaimExecutionSwap)(void*) noexcept = nullptr;
    // Optional internal delivery for a Scheduler-side stale closure.  This
    // is distinct from Cancel: a World-only owner may rebase the same public
    // transaction, while an explicit caller cancellation remains terminal.
    // The callback is advisory and is never part of the installed SDK ABI.
    void (*Supersede)(void*) noexcept = nullptr;
    // RuntimeControl uses this callback to arm its public ticket while the
    // Scheduler slot is still in Preparing. QueuePublication invokes it after
    // all fallible payload validation has completed and outside the Scheduler
    // registry mutex. It may only publish caller-owned atomic readiness state;
    // returning false aborts visibility and cancels the slot.
    bool (*BeforeQueueVisible)(void*) noexcept = nullptr;
    // Completes the owner-side visibility handshake after QueuePublication
    // has release-stored the slot as Queued. The callback is atomic-only and
    // runs without the registry mutex.
    void (*AfterQueueVisible)(void*) noexcept = nullptr;
    // Runs after all selected publications have claimed their immutable
    // inputs and while the cross-subsystem visibility gate is held.
    bool (*ApplyOwnerState)(void*) noexcept = nullptr;
    // Signals that owner state, active execution, registry mirrors, and the
    // publication revision are visible as one Host observation.
    void (*AfterRegistryVisible)(void*) noexcept = nullptr;
    // Authenticate this exact slot and prepare a synchronous candidate overlay.
    // This does not replace the original World owner or grant validation.
    bool (*PrepareAccessPublication)(void*, const ExecutionBuildTicket&,
        const RuntimePlanSnapshot&, bool claimed, HostAccessPublicationProjection&) noexcept = nullptr;

    [[nodiscard]] bool IsValid() const noexcept {
        return (BeforeExecutionSwap == nullptr) == (Cancel == nullptr) &&
               (AfterExecutionSwap == nullptr) == (Cancel == nullptr) &&
               (Cancel == nullptr || TryClaimExecutionSwap != nullptr);
    }
};

struct SchedulerSnapshot final {
    std::uint64_t GraphGeneration = 0;
    std::uint64_t ActiveRootRevision = 0;
    std::uint64_t ObservedRootRevision = 0;
    std::size_t Commands = 0;
    std::size_t CheckPoints = 0;
    std::size_t GraphBuilds = 0;
    std::size_t Epochs = 0;
    bool Running = false;
    bool PublicationRegistryBusy = false;
    std::uint64_t BoundaryPublicationDeferredCount = 0;
    std::uint64_t ControlWorkRevision = 0;
    std::uint64_t ConsumedControlWorkRevision = 0;
    std::vector<Error> LastBuildDiagnostics;
    std::size_t ActiveBuilds = 0;
    std::size_t PendingBuilds = 0;
    std::size_t PeakActiveBuilds = 0;
    std::size_t PeakPendingBuilds = 0;
    std::size_t BuildThreads = 0;
};

class Scheduler {
public:
    static constexpr const char* TyeStableTypeName =
        "tye.core.scheduler";

    Scheduler(
        Executor& executor,
        EventLog& events,
        SchedulerConfig config = {},
        BudgetLedger* budget = nullptr);
    ~Scheduler();

    Scheduler(const Scheduler&) = delete;
    Scheduler& operator=(const Scheduler&) = delete;

    Result<GraphBuildReport> Prepare();
    Result<ExecutionBuildTicket> SubmitPlan(
        std::shared_ptr<const RuntimePlanSnapshot> plan);
    [[nodiscard]] ExecutionBuildStatus QueryBuild(
        ExecutionBuildTicket ticket) const;
    Result<ExecutionPublicationReservation> ReservePublication(
        ExecutionBuildTicket ticket);
    Result<void> QueuePublication(
        ExecutionPublicationReservation reservation,
        ExecutionPublicationHooks hooks = {});
    Result<void> QueuePublication(
        ExecutionBuildTicket ticket,
        ExecutionPublicationHooks hooks = {});
    [[nodiscard]] bool CanQueuePublication() const noexcept;
    void CancelBuild(ExecutionBuildTicket ticket) noexcept;
    // Releases objects retained by a completed boundary publication. This is
    // a control-thread operation and must run outside CommitEpochBoundary().
    void DrainRetiredPublications() noexcept;
    Result<AsyncQuiesceReport> BeginAsyncQuiesce(
        ModuleGenerationOwner owner = {},
        AsyncWorldIdentity world = {},
        AsyncCancelReason reason = AsyncCancelReason::Quiesce);
    Result<std::shared_ptr<AsyncQuiesceTransaction>> PrepareAsyncQuiesce(
        ModuleGenerationOwner owner = {},
        AsyncWorldIdentity world = {},
        AsyncCancelReason reason = AsyncCancelReason::Quiesce);
    Result<AsyncQuiesceReport> CommitAsyncQuiesce(
        const std::shared_ptr<AsyncQuiesceTransaction>& transaction) noexcept;
    Result<void> AbortAsyncQuiesce(
        const std::shared_ptr<AsyncQuiesceTransaction>& transaction) noexcept;
    void PumpAsyncRetirements() noexcept;
    [[nodiscard]] bool HasAsyncRetirementBlocker(
        ModuleGenerationOwner owner = {},
        AsyncWorldIdentity world = {}) const noexcept;
    Result<SchedulerRunReport> Run(
        std::size_t maxEpochs,
        SchedulerEpochPreparationHook preparation = {});
    Result<void> RegisterScopeProvider(SchedulerScopeProvider provider);
    Result<void> UnregisterScopeProvider(
        TypeId domain,
        std::uint64_t provider);
    Result<void> RegisterRootSystemHost(ISystemHost& host);
    Result<void> UnregisterRootSystemHost(ISystemHost& host);
    [[nodiscard]] SchedulerTopologyCallbacks TopologyCallbacks() noexcept;
    Result<void> SetEpochBoundaryHandler(
        SchedulerEpochBoundaryHandler handler);
    Result<void> ClearEpochBoundaryHandler(void* context);
    void RequestStop() noexcept;
    void NotifyControlWork() noexcept;

    [[nodiscard]] SchedulerSystemHost& GetSystemHost() noexcept {
        return _root;
    }
    [[nodiscard]] const SchedulerSystemHost& GetSystemHost() const noexcept {
        return _root;
    }
    [[nodiscard]] bool IsRunning() const noexcept {
        return _running.load(std::memory_order_acquire);
    }
    // Includes initial preparation and the final Run-owned cleanup.
    [[nodiscard]] bool HasRunInFlight() const noexcept;
    [[nodiscard]] std::uint64_t PublicationRevision() const noexcept {
        PublicationVisibilityGuard visibility(_publicationVisibility);
        return _publicationRevision.load(std::memory_order_acquire);
    }
    Result<std::vector<std::shared_ptr<const RuntimePlanUnit>>>
    SnapshotActivePlanUnits() const;
    [[nodiscard]] SchedulerSnapshot Snapshot() const;
    [[nodiscard]] SchedulerDiagnosticSnapshot DiagnosticSnapshot(
        bool detailed = true) const;
    Result<void> ConfigureCompiledDiagnostics(BudgetLedger& ledger, std::size_t bytes);
    void DisableCompiledDiagnostics() noexcept;
    Result<void> StartExecutionTrace(BudgetLedger& ledger, std::size_t capacity, std::size_t bytes);
    void StopExecutionTrace() noexcept;

private:
    friend struct identity_test::Access;
    friend struct scheduler_test::ColdStartupAccess;
    friend class ExecutionPublicationReservation;
    friend class RuntimeControl;
    friend class RuntimeChangeCoordinator;
    [[nodiscard]] std::unique_lock<std::mutex> LockPlanBuildMutex(bool tryOnly = false) const;

    struct PlanBuildRecord;
    struct BoundaryPublicationSlot;
    struct PublicationActivePlan;

    // A cold owner excludes Run preparation as well as epochs and ordinary
    // build/publication admission. Its address remains stable until rollback
    // or publication has completed. Only RuntimeControl may acquire it.
    Result<void> ClaimColdStartup(const void* owner);
    void ReleaseColdStartup(const void* owner) noexcept;
    Result<ExecutionBuildTicket> SubmitPlanForOwner(
        std::shared_ptr<const RuntimePlanSnapshot> plan, const void* owner);
    Result<ExecutionPublicationReservation> ReservePublicationForOwner(
        ExecutionBuildTicket ticket, const void* owner);
    Result<void> PublishColdStartup(const void* owner, ExecutionBuildTicket ticket,
        ExecutionPublicationHooks hooks);
    bool ColdStartupBuildsDrained(const void* owner) const noexcept;
    std::atomic<const void*> _coldStartupOwner{nullptr};
    bool _runAdmitted = false; // includes the pre-Epoch preparation callback

    enum class BoundaryBatchPreparationResult : std::uint8_t {
        None,
        Staged,
        Busy,
        Failed,
    };
    struct ColdPreparationClaim {
        const void* Owner;
        ExecutionBuildTicket Ticket;
        std::chrono::steady_clock::time_point Deadline;
    };

    enum class InitialRunPublicationResult : std::uint8_t {
        LegacyPreparationClaimed,
        Published,
        Rejected,
        Busy,
    };

    Result<GraphBuildReport> BuildCandidate();
    Result<void> PrepareTopologyCandidate();
    void CommitTopologyCandidate() noexcept;
    void CancelTopologyCandidate() noexcept;
    void CommitEpochBoundary();
    void ClearExecutionState(bool reopenAdmission = true) noexcept;
    void BuildPlanCandidate(
        std::shared_ptr<PlanBuildRecord> record,
        std::shared_ptr<ActiveExecutionSet> reusable) noexcept;
    [[nodiscard]] bool PublishStagedPlansAtEpochBoundary() noexcept;
    void DeferStagedPublicationsAtEpochBoundary() noexcept;
    [[nodiscard]] BoundaryBatchPreparationResult
    PrepareBoundaryPublicationBatch(
        bool claimLegacyPreparation = false, const char** busyReason = nullptr,
        const ColdPreparationClaim* cold = nullptr) noexcept;
    bool FinalizeBoundaryPublications(bool onlyIfIdle = false) noexcept;
    void FlushBoundaryPublicationDiagnostics() noexcept;
    [[nodiscard]] SchedulerEpochBoundaryHandler
    SnapshotEpochBoundaryHandler() const noexcept;
    [[nodiscard]] InitialRunPublicationResult
    PublishInitialQueuedPlanAtBoundary() noexcept;
    void CancelQueuedPlanAtEpochBoundary() noexcept;
    [[nodiscard]] PublicationPlanView RegistryPlanViewLocked() const noexcept;
    [[nodiscard]] bool ApplyPublicationClosureAtBoundary(
        BoundaryPublicationSlot& slot) noexcept;
    void DeferPlanCleanup(
        const std::shared_ptr<PlanBuildRecord>& record,
        bool cancel,
        bool supersede = false) noexcept;
    [[nodiscard]] std::shared_ptr<PlanBuildRecord>
    ExtractPlanBuildHistoryLocked(std::size_t limit) noexcept;
    void TrimPlanBuildHistory(std::size_t limit) noexcept;
    void ReleasePublicationReservation(
        ExecutionBuildTicket ticket,
        std::uint64_t token) noexcept;
    static void CancelPublication(
        const ExecutionPublicationHooks& hooks) noexcept;
    static void SupersedePublication(
        const ExecutionPublicationHooks& hooks) noexcept;
    [[nodiscard]] ScopeExecutionSnapshot CaptureScopeSnapshot(
        std::span<const SchedulerScopeId> scopes) const;
    void ProcessExecutionIssues(const ExecutionReport& report);
    [[nodiscard]] static Result<SchedulerPlanDiagnostic>
    CapturePublicationPlanDiagnostic(
        const PublicationActivePlan& plan,
        bool detailed);
    void ApplyScopeFailure(
        SchedulerScopeId scope,
        const CommandExecutionIssue& issue);
    [[nodiscard]] bool ClaimControlThread() noexcept;
    [[nodiscard]] bool IsControlThread() const noexcept;
    [[nodiscard]] Result<void> RequireControlThread() const;
    [[nodiscard]] std::shared_ptr<PublicationVisibilityGate>
    SharedPublicationVisibilityGate() const noexcept {
        return _publicationVisibility;
    }
    struct PublicationRegistrySnapshot;
    [[nodiscard]] PublicationRegistrySnapshot CapturePublicationRegistry() const;

    Executor& _executor;
    EventLog& _events;
    SchedulerConfig _config;
    BudgetLedger* _budget = nullptr;
    SchedulerSystemHost _root;
    ISystemHost* _registeredRoot = nullptr;
    SchedulerEpochBoundaryHandler _epochBoundaryHandler;
    SchedulerEpochBoundaryHandler _runEpochBoundaryHandler;
    std::unordered_map<
        SchedulerScopeProviderKey,
        SchedulerScopeProvider,
        SchedulerScopeProviderKeyHash> _scopeProviders;
    std::shared_ptr<BudgetReservation> _activeLegacyGraphBudget;
    std::shared_ptr<BudgetReservation> _candidateLegacyGraphBudget;
    std::shared_ptr<BudgetReservation> _boundaryRetiredLegacyGraphBudget;
    std::shared_ptr<BudgetReservation> _boundaryRetiredLegacyCandidateBudget;
    std::unique_ptr<CompiledExecutionGraph> _activeGraph;
    std::unique_ptr<CompiledExecutionGraph> _candidateGraph;
    std::unique_ptr<CompiledExecutionGraph> _boundaryRetiredLegacyGraph;
    std::unique_ptr<CompiledExecutionGraph> _boundaryRetiredLegacyCandidate;
    bool _legacyPublicationPendingFinalize = false;
    std::atomic<bool> _insideEpochBoundary{false};
    std::shared_ptr<ActiveExecutionSet> _activeExecution;
    std::shared_ptr<PublicationActivePlan> _activePlan;
    std::shared_ptr<PublicationVisibilityGate> _publicationVisibility;
    mutable std::mutex _planBuildMutex;
    // Active registry mirrors use the visibility gate. Slot/build records use
    // _planBuildMutex; a boundary never waits for that control-plane registry.
    std::shared_ptr<ActiveExecutionSet> _registryActiveExecution;
    std::shared_ptr<const PublicationActivePlan> _registryActivePlan;
    CompiledGraphDiagnosticView _registryLegacyDiagnostic;
    std::uint64_t _registryLegacyExecutionIdentity = 0;
    std::uint64_t _registryLegacyGeneration = 0;
    struct LegacyDiagnosticMirror final {
        CompiledGraphDiagnosticView Graph;
        std::uint64_t Execution = 0;
        std::uint64_t Generation = 0;
        bool Present = false;
    };
    LegacyDiagnosticMirror _registryLegacyCandidate;
    // Bounded last-retired values only; never retains the graph or module code.
    LegacyDiagnosticMirror _registryLegacyRetired;
    std::uint64_t _registryGraphGeneration = 0;
    std::uint64_t _registryActiveRootRevision = 0;
    std::size_t _registryCommands = 0;
    std::size_t _registryCheckPoints = 0;
    std::size_t _registryGraphBuilds = 0;
    std::unordered_map<
        std::uint64_t,
        std::shared_ptr<PlanBuildRecord>> _planBuilds;
    std::unique_ptr<BoundaryPublicationSlot[]> _boundaryPublications;
    std::size_t _boundaryPublicationCapacity = 0;
    std::shared_ptr<ActiveExecutionSet> _stagedExecution;
    std::shared_ptr<PublicationActivePlan> _stagedPlan;
    std::shared_ptr<ActiveExecutionSet> _boundaryRetiredExecution;
    std::shared_ptr<PublicationActivePlan> _boundaryRetiredPlan;
    std::vector<std::size_t> _stagedPublicationOrder;
    bool _legacyPreparationClaimed = false;
    std::shared_ptr<SchedulerLifetimeGate> _lifetimeGate;
    std::uint64_t _nextPublicationReservationToken = 1;
    struct BuildJob {
        std::shared_ptr<PlanBuildRecord> Record;
        std::shared_ptr<ActiveExecutionSet> Reusable;
    };
    Result<void> AdmitBuild(const void* owner = nullptr);
    void BuildWorkerLoop() noexcept;
    std::vector<std::thread> _planBuildWorkers;
    std::vector<BuildJob> _buildQueue;
    std::condition_variable _buildCondition;
    std::size_t _preparingBuilds = 0;
    std::size_t _activeBuilds = 0;
    std::size_t _peakActiveBuilds = 0;
    std::size_t _peakPendingBuilds = 0;
    bool _buildStopping = false;
    std::uint64_t _nextBuildRequestGeneration = 1;
    std::uint64_t _latestObservedPlanGeneration = 0;
    std::vector<Error> _lastBuildDiagnostics;
    std::uint64_t _activeRootRevision = 0;
    std::uint64_t _candidateRootRevision = 0;
    std::uint64_t _graphGeneration = 0;
    std::size_t _graphBuilds = 0;
    bool _topologyPreparationRequired = false;
    std::atomic<std::size_t> _epochs{0};
    std::atomic<std::uint64_t> _publicationRevision{1};
    std::atomic<std::uint64_t> _boundaryPublicationDeferredCount{0};
    // Prevent the preparation pass and the following EpochBoundary from
    // counting the same deferred publication twice within one Epoch.
    std::atomic<bool> _boundaryPublicationDeferredThisEpoch{false};
    std::atomic<bool> _boundaryPublicationDiagnosticPending{false};
    bool _topologyConnected = false;
    std::atomic<bool> _running{false};
    std::atomic<bool> _stopRequested{false};
    mutable std::mutex _controlThreadMutex;
    mutable std::mutex _wakeMutex;
    std::condition_variable _wakeCondition;
    // Weak observation of the existing transaction, protected by
    // _planBuildMutex. The transaction remains owned by its caller.
    std::weak_ptr<AsyncQuiesceTransaction> _preparedAsyncQuiesce;
    std::weak_ptr<ActiveExecutionSet> _preparedQuiesceExecution;
    std::atomic<bool> _controlWorkReady{false};
    std::atomic<std::uint64_t> _controlWorkRevision{0};
    std::atomic<std::uint64_t> _consumedControlWorkRevision{0};
    std::thread::id _controlThread;
};

}  // namespace tye

#endif  // TYE_CORE_SCHEDULER_CONTROL_SCHEDULER_HPP
