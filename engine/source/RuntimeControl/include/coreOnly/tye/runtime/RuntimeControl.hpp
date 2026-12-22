#ifndef TYE_CORE_RUNTIME_CONTROL_CONTROL_RUNTIME_CONTROL_HPP
#define TYE_CORE_RUNTIME_CONTROL_CONTROL_RUNTIME_CONTROL_HPP

// Internal kernel contract. This header is never installed for modules.

#include <atomic>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeAssemblyPlan.hpp>
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeControlTypes.hpp>
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeDiagnosticSnapshot.hpp>
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeChangeCoordinator.hpp>
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeStartupComposer.hpp>

namespace tye {

class EventLog;
class BudgetLedger;
class BudgetReservation;
class ModuleManager;
class ResourceManager;
class Scheduler;
class WorldManager;
struct AsyncQuiesceTransaction;
namespace runtime_control_test { struct ControlIdentityAccess; }

class RuntimeControl final {
public:
    RuntimeControl(
        ResourceManager& resources,
        ModuleManager& modules,
        WorldManager& worlds,
        Scheduler& scheduler,
        EventLog& events,
        RuntimeControlConfig config = {},
        BudgetLedger* budget = nullptr);
    ~RuntimeControl();

    RuntimeControl(const RuntimeControl&) = delete;
    RuntimeControl& operator=(const RuntimeControl&) = delete;

    Result<RuntimeStartupState> Start(
        const RuntimeAssemblyPlan& plan);
    Result<WorldHandle> StageWorld(std::string_view key);
    // Host-owned transient execution instance of an existing author World.
    // Keeps the original author binding key, while allocating independent
    // World identities and owner storage; FindWorldByKey remains the author.
    Result<WorldHandle> StageWorldInstance(std::string_view key);
    // Host-only observation of the existing ledger; does not stage or activate.
    [[nodiscard]] WorldHandle FindWorldByKey(std::string_view key) const;
    Result<RuntimeAssemblyAction> EvaluateAssemblyCandidate(
        const RuntimeAssemblyPlan& candidate) const;

    Result<RuntimeChangeTicket> Install(
        WorldHandle world,
        ModuleHandle module,
        RuntimeRequestOptions options = {});
    Result<RuntimeChangeTicket> InstallStatic(
        ModuleHandle module,
        RuntimeRequestOptions options = {});
    Result<RuntimeChangeTicket> Uninstall(
        WorldHandle world,
        ModuleHandle module,
        RuntimeRequestOptions options = {});
    Result<RuntimeChangeTicket> UninstallStatic(
        ModuleHandle module,
        RuntimeRequestOptions options = {});
    Result<RuntimeChangeTicket> Reload(
        ModuleHandle module,
        RuntimeRequestOptions options = {});
    Result<RuntimeChangeTicket> Reload(
        WorldHandle world,
        ModuleHandle module,
        RuntimeRequestOptions options = {});
    Result<RuntimeChangeTicket> RequestUnload(
        ModuleHandle module,
        RuntimeRequestOptions options = {});
    Result<RuntimeChangeTicket> SetValidationMode(
        WorldHandle world,
        ValidationMode validation,
        RuntimeRequestOptions options = {});
    // Original Host control thread only; keeps the exact object and provider.
    Result<RuntimeChangeTicket> RefreshControlSource(WorldHandle,TypeId,ModuleGenerationOwner);
    Result<RuntimeChangeTicket> DestroyWorld(
        WorldHandle world,
        RuntimeRequestOptions options = {});
    Result<RuntimeChangeTicket> ActivateWorld(
        WorldHandle world,
        RuntimeRequestOptions options = {});

    [[nodiscard]] RuntimeChangeStatus Query(
        RuntimeChangeTicket ticket) const;
    Result<void> Cancel(RuntimeChangeTicket ticket);
    RuntimeAdvanceReport PrepareForEpoch() noexcept;
    RuntimeBoundaryReport CommitReadyAtEpochBoundary() noexcept;
    RuntimeCompletionReport CompleteAtEpochBoundary() noexcept;
    void RecordBoundaryFailure(
        std::string_view code, std::string_view message) noexcept;
    // The retained-root service may take over only after Scheduler::Run has
    // returned and the original lifecycle thread has ceded this object.
    Result<void> AdoptRetainedHostStopThread() noexcept;
    Result<void> Stop();
    [[nodiscard]] RuntimeControlSnapshot Snapshot() const;
    Result<void> SetDiagnosticCaptureMode(
        HostDiagnosticCaptureMode mode);
    Result<void> ConfigureCompiledDiagnostics(BudgetLedger& ledger, std::size_t bytes = 8u * 1024u * 1024u);
    Result<void> DisableCompiledDiagnostics();
    Result<void> StartExecutionTrace(BudgetLedger& ledger, std::size_t capacity = ExecutionTraceSession::DefaultCapacity,
        std::size_t bytes = 8u * 1024u * 1024u);
    // Stops admission then refreshes the ordinary Host snapshot. A refresh
    // failure does not undo Stop; the next capture can retry reading evidence.
    Result<void> StopExecutionTrace();
    [[nodiscard]] std::shared_ptr<const HostDiagnosticSnapshot>
    ReadDiagnosticSnapshot() const noexcept;
    [[nodiscard]] HostDiagnosticReadResult ReadDiagnosticChanges(
        std::uint64_t fromEventRevision = 1,
        std::size_t maximumEvents = 256) const;

private:
    friend struct runtime_control_test::ControlIdentityAccess;
    class OwnerOperation;
    struct StartupTransaction;
    Result<void> RollbackStartup() noexcept;
    struct WatchEntry final {
        ModuleHandle Module;
        std::uint64_t PendingRevision = 0;
        std::uint64_t AcceptedRevision = 0;
    };

    enum class RequestKind : std::uint8_t {
        Install,
        InstallStatic,
        Uninstall,
        UninstallStatic,
        Reload,
        ScopedReload,
        Unload,
        ValidationMode,
        SourceRefresh,
        DestroyWorld,
        ActivateWorld,
        Cancel,
    };

    struct QueuedRequest final {
        RequestKind Kind = RequestKind::Install;
        RuntimeChangeTicket Ticket;
        WorldHandle World;
        ModuleHandle Module;
        ValidationMode Validation = ValidationMode::Debug;
        RuntimeRequestPriority Priority = RuntimeRequestPriority::Interactive;
        bool AutomaticRetry = false;
        RuntimeChangeTicket ParentTicket;
        std::uint64_t Attempt = 1;
        std::uint64_t QueueSequence = 0;
        std::uint64_t EnqueueEpoch = 0;
    };

    struct QueuedRequestState final {
        RuntimeChangeTicket Ticket;
        RuntimeChangeTicket Actual;
        WorldHandle World;
        ModuleGenerationOwner Owner;
        RuntimeChangeState State = RuntimeChangeState::WaitingToCompile;
        std::optional<Error> Failure;
        bool CancelRequested = false;
        bool AcceptedEmitted = false;
        bool TerminalEmitted = false;
        std::uint64_t RebaseEmittedSequence = 0;
        std::uint64_t RebaseObservedSequence = 0;
        std::uint64_t RebaseDroppedObserved = 0;
        bool RebaseEmitBlocked = false;
        bool EvidenceIncomplete = false;
        bool ProvisionalIdentity = false;
        RequestKind Kind = RequestKind::Install;
        std::optional<Error> DispatchFailure;
        std::uint64_t EvidenceSequence = 0;
        std::optional<RuntimeChangeStatus> TerminalStatus;
        std::shared_ptr<BudgetReservation> Budget;
        RuntimeRequestPriority Priority = RuntimeRequestPriority::Interactive;
        RuntimeChangeTicket ParentTicket;
        RuntimeChangeTicket RetryTicket;
        std::uint64_t Attempt = 1;
        std::uint64_t QueueSequence = 0;
        std::uint64_t EnqueueEpoch = 0;
        bool AutomaticRetry = false;
        bool RetryLinkPending = false;
    };

    void StartWatcher(std::chrono::milliseconds interval);
    void StopWatcher() noexcept;
    void Watch(std::stop_token stop, std::chrono::milliseconds interval);
    void RemoveWatch(ModuleHandle module) noexcept;
    [[nodiscard]] Result<void> RequireStarted() const;
    Result<WorldHandle> StageWorldDefinition(std::string_view key,bool independent);
    [[nodiscard]] bool ClaimOwnerThread() noexcept;
    [[nodiscard]] bool IsOwnerThread() const noexcept;
    [[nodiscard]] bool IsBoundaryOwnerThread() const noexcept;
    [[nodiscard]] bool HasOwnerThread() const noexcept;
    [[nodiscard]] Result<void> RequireOwnerThread() const;
    [[nodiscard]] Result<RuntimeChangeTicket> EnqueueRequest(
        QueuedRequest request);
    void DrainRequests(RuntimeAdvanceReport& report) noexcept;
    void ProcessRequest(const QueuedRequest& request) noexcept;
    [[nodiscard]] Result<RuntimeChangeTicket> ExecuteRequest(
        const QueuedRequest& request);
    void FailQueuedRequest(
        const QueuedRequest& request,
        Error failure) noexcept;
    Result<void> TrackUnloadTicket(RuntimeChangeTicket ticket, ModuleHandle module);
    [[nodiscard]] bool TrackAcceptedTicket(
        RuntimeChangeTicket ticket,
        RuntimeChangeTicket actual,
        RequestKind kind,
        WorldHandle world = {}) noexcept;
    [[nodiscard]] Result<RuntimeChangeTicket> RetainAcceptedTicket(
        Result<RuntimeChangeTicket> ticket,
        RequestKind kind,
        WorldHandle world = {});
    [[nodiscard]] RuntimeChangeStatus PublicStatusLocked(
        const QueuedRequestState& state) const;
    [[nodiscard]] bool CaptureTerminalStatusLocked(
        QueuedRequestState& state,
        const RuntimeChangeStatus& status) const noexcept;
    void SetLocalTerminalStatusLocked(
        QueuedRequestState& state,
        RuntimeChangeState terminal,
        std::optional<Error> failure = std::nullopt) const noexcept;
    void MarkTicketEvidenceIncompleteLocked(
        QueuedRequestState& state) const noexcept;
    void ObserveRebaseEvidenceLocked(
        QueuedRequestState& state,
        const RuntimeChangeStatus& status) const noexcept;
    bool PruneTicketHistoryLocked(
        std::size_t historyLimit,
        std::shared_ptr<BudgetReservation>& retiredBudget,
        RuntimeChangeTicket protectedTicket = {}) noexcept;
    [[nodiscard]] Result<std::shared_ptr<BudgetReservation>>
    ReserveTicketHistoryBudget(
        RuntimeChangeTicket ticket,
        ModuleGenerationOwner owner) const;
    void FlushTicketDiagnostics() noexcept;
    bool EmitTicketDiagnosticLocked(
        QueuedRequestState& state,
        bool terminal) noexcept;
    bool EmitRebaseDiagnosticLocked(
        QueuedRequestState& state,
        const RuntimeChangeStatus& status) noexcept;
    void RetryQueuedRequestCleanups() noexcept;
    [[nodiscard]] bool IsRequestBlockedLocked(
        const QueuedRequest& request) const noexcept;
    [[nodiscard]] std::uint8_t EffectivePriorityLocked(
        const QueuedRequest& request) const noexcept;
    [[nodiscard]] bool ShouldAutomaticallyRetry(
        const QueuedRequest& request,
        const Error& failure) const noexcept;
    bool ScheduleAutomaticRetry(
        const QueuedRequest& request,
        const Error& failure) noexcept;
    void ApplyQueueEvidenceLocked(
        RuntimeChangeStatus& status,
        const QueuedRequestState& state) const noexcept;
    Result<void> ForceStop(bool reserveBudget = true, std::uint64_t waitDeadlineNs = 0) noexcept;
    Result<void> PrepareCoordinatorStop() noexcept;
    [[nodiscard]] bool PublishDiagnosticSnapshot(
        BudgetAdmissionCategory category =
            BudgetAdmissionCategory::Ordinary) noexcept;
    void RecordDiagnosticSnapshotFailure() noexcept;
    [[nodiscard]] std::unique_lock<std::mutex> LockControlMutex(std::mutex& mutex) const;

    ResourceManager& _resources;
    ModuleManager& _modules;
    WorldManager& _worlds;
    Scheduler& _scheduler;
    EventLog& _events;
    BudgetLedger* _budget = nullptr;
    RuntimeControlConfig _config;
    RuntimeStartupComposer _startup;
    // OwnerOperation pins this unique owner across lock-free preparation.
    // Query takes only the short coordinator observation lock. Stop detaches
    // here, then destroys outside locks on the original control owner.
    std::unique_ptr<RuntimeChangeCoordinator> _changes;
    std::atomic<RuntimeChangeCoordinator*> _boundaryChanges{nullptr};
    mutable std::mutex _coordinatorMutex;
    std::shared_ptr<StartupTransaction> _startupTransaction;
    // Stop resumes the original Commit; a retiring execution cannot Prepare again.
    std::shared_ptr<AsyncQuiesceTransaction> _stopAsyncQuiesce;
    RuntimeStartupState* _state = nullptr; // observation of the stable owner record
    std::optional<RuntimeAssemblyPlan> _activeAssembly;
    std::unordered_map<std::uint64_t,std::string> _worldInstanceOrigins;
    mutable std::mutex _watchMutex;
    std::condition_variable_any _watchWake;
    std::vector<WatchEntry> _watched;
    std::unordered_map<
        std::uint64_t,
        ModuleHandle> _unloadTickets;
    mutable std::mutex _unloadMutex;
    std::jthread _watcher;
    mutable std::mutex _stateMutex;
    mutable std::mutex _requestMutex;
    std::deque<QueuedRequest> _requestQueue;
    mutable std::unordered_map<
        std::uint64_t,
        QueuedRequestState> _queuedRequestStates;
    std::uint64_t _nextPublicRequestGeneration = 1;
    std::uint64_t _nextQueueSequence = 1;
    std::uint64_t _requestEpoch = 0;
    std::uint64_t _nextTicketEvidenceSequence = 1;
    std::size_t _rejectedRequests = 0;
    std::size_t _automaticRetries = 0;
    mutable bool _ticketEvidenceIncomplete = false;
    mutable std::size_t _droppedTicketEvidence = 0;
    mutable std::mutex _ownerThreadMutex;
    bool _ownerOperationActive = false;
    std::thread::id _ownerThread;
    std::atomic<std::uintptr_t> _ownerThreadToken{0};
    std::atomic<RuntimeControlState> _boundaryControlState{
        RuntimeControlState::Cold};
    RuntimeControlState _controlState = RuntimeControlState::Cold;
    std::optional<Error> _lastFailure;
#if TYE_KERNEL_EXECUTION_DIAGNOSTICS
    HostDiagnosticCaptureMode _diagnosticCaptureMode =
        HostDiagnosticCaptureMode::Detailed;
    std::shared_ptr<const HostDiagnosticSnapshot> _diagnosticSnapshot;
    std::uint64_t _nextDiagnosticSnapshotRevision = 1;
    std::uint64_t _diagnosticSnapshotFailures = 0;
    bool _diagnosticSnapshotFailurePending = false;
#endif
};

}  // namespace tye

#endif  // TYE_CORE_RUNTIME_CONTROL_CONTROL_RUNTIME_CONTROL_HPP
