#include "SchedulerPrivate.hpp"

namespace tye {
Scheduler::Scheduler(
    Executor& executor,
    EventLog& events,
    SchedulerConfig config,
    BudgetLedger* budget)
    : _executor(executor),
      _events(events),
      _config(config),
      _budget(budget),
      _root("Scheduler.RootSystemHost", ModuleHandle{}),
      _publicationVisibility(std::make_shared<PublicationVisibilityGate>()),
      _boundaryPublications(std::make_unique<BoundaryPublicationSlot[]>(
          PublicationSlotCapacity(config.MaxPendingPublications))),
      _boundaryPublicationCapacity(
          PublicationSlotCapacity(config.MaxPendingPublications)),
      _lifetimeGate(std::make_shared<SchedulerLifetimeGate>(*this)) {
    if (!IsValidExecutionMode(_config.Mode)) {
        throw std::invalid_argument("Scheduler execution mode is invalid.");
    }
    if (_config.MaxConcurrentBuilds == 0 || _config.MaxConcurrentBuilds > 64 ||
        _config.MaxQueuedBuilds == 0 || _config.MaxQueuedBuilds > 4096) {
        throw std::invalid_argument("Scheduler build limits must be concurrency 1..64 and queue 1..4096.");
    }
    _stagedPublicationOrder.reserve(_boundaryPublicationCapacity);
    _planBuildWorkers.reserve(_config.MaxConcurrentBuilds);
    _buildQueue.reserve(_config.MaxQueuedBuilds);
}

Scheduler::~Scheduler() {
    {
        std::lock_guard lock(_lifetimeGate->Mutex);
        _lifetimeGate->Owner = nullptr;
    }
    ClearExecutionState(false);
    _scopeProviders.clear();
    _epochBoundaryHandler = {};
    if (_registeredRoot != nullptr) {
        _registeredRoot->Disconnect();
        _registeredRoot = nullptr;
    }
}

void Scheduler::ClearExecutionState(bool reopenAdmission) noexcept {
    // Declared before cleanup holders so admission remains closed through
    // every payload/deleter return, not merely through worker join/map swap.
    // Destruction keeps the original gate closed for the remaining members.
    const auto reopen = [reopenAdmission](Scheduler* self) noexcept {
        if (!reopenAdmission) return;
        auto lock = self->LockPlanBuildMutex();
        self->_buildStopping = false;
        self->_buildCondition.notify_all();
    };
    std::unique_ptr<Scheduler, decltype(reopen)> admission(this, reopen);
    {
        auto lock = LockPlanBuildMutex();
        _buildStopping = true;
        _buildCondition.notify_all();
        _buildCondition.wait(lock, [&] { return _preparingBuilds == 0; });
    }
    std::array<std::shared_ptr<PlanBuildRecord>, 64> releasedRecords{};
    std::array<std::shared_ptr<ActiveExecutionSet>, 64> releasedCandidates{};
    std::array<std::shared_ptr<const RuntimePlanSnapshot>, 64> releasedPlans{};
    std::array<ExecutionPublicationHooks, 64> releasedHooks{};
    std::array<std::shared_ptr<ActiveExecutionSet>, 64>
        releasedRetiredExecutions{};
    std::array<std::shared_ptr<const PublicationActivePlan>, 64>
        releasedRetiredPlans{};
    std::array<std::unique_ptr<CompiledExecutionGraph>, 64>
        releasedLegacyGraphs{};
    std::array<std::unique_ptr<CompiledExecutionGraph>, 64>
        releasedLegacyCandidates{};
    std::shared_ptr<ActiveExecutionSet> stagedExecution;
    std::shared_ptr<PublicationActivePlan> stagedPlan;
    std::shared_ptr<ActiveExecutionSet> boundaryRetiredExecution;
    std::shared_ptr<PublicationActivePlan> boundaryRetiredPlan;
    for (std::size_t index = 0; index < _boundaryPublicationCapacity; ++index) {
        auto& slot = _boundaryPublications[index];
        auto state = slot.Current.load(std::memory_order_acquire);
        if (state == BoundaryPublicationSlot::State::Queued ||
            state == BoundaryPublicationSlot::State::Staged) {
            static_cast<void>(slot.Current.compare_exchange_strong(
                state,
                BoundaryPublicationSlot::State::CancelledPendingFinalize,
                std::memory_order_acq_rel,
                std::memory_order_acquire));
        }
    }
    FinalizeBoundaryPublications();
    DrainRetiredPublications();

    {
        auto lock = LockPlanBuildMutex();
        for (auto& [generation, record] : _planBuilds) {
            static_cast<void>(generation);
            if (record->State == ExecutionBuildState::Pending ||
                record->State == ExecutionBuildState::Ready ||
                record->State == ExecutionBuildState::Queued) {
                record->State = ExecutionBuildState::Cancelled;
            }
            record->ReservationToken = 0;
            record->SlotIndex = std::numeric_limits<std::size_t>::max();
        }
        for (std::size_t index = 0;
             index < _boundaryPublicationCapacity;
             ++index) {
            auto& slot = _boundaryPublications[index];
            releasedRecords[index] = std::move(slot.Record);
            slot.Ticket = {};
            releasedCandidates[index] = std::move(slot.Candidate);
            releasedPlans[index] = std::move(slot.Plan);
            releasedHooks[index] = std::move(slot.Hooks);
            releasedRetiredExecutions[index] =
                std::move(slot.RetiredExecution);
            releasedRetiredPlans[index] = std::move(slot.RetiredPlan);
            releasedLegacyGraphs[index] =
                std::move(slot.RetiredLegacyGraph);
            releasedLegacyCandidates[index] =
                std::move(slot.RetiredLegacyCandidate);
            slot.CancelRequested.store(false, std::memory_order_relaxed);
            slot.BoundaryFailure = BoundaryPublicationSlot::Failure::None;
            slot.PreparedBoundaryFailure.reset();
            slot.PreparedAccessFailure.reset();
            slot.ResourceLayoutsClaimed = false;
            slot.Current.store(
                BoundaryPublicationSlot::State::Empty,
                std::memory_order_release);
        }
    }
    for (auto& worker : _planBuildWorkers) {
        if (worker.joinable()) worker.join();
    }
    std::shared_ptr<ActiveExecutionSet> activeExecution;
    std::shared_ptr<PublicationActivePlan> activePlan;
    std::shared_ptr<ActiveExecutionSet> registryExecution;
    std::shared_ptr<const PublicationActivePlan> registryPlan;
    std::shared_ptr<BudgetReservation> candidateLegacyGraphBudget;
    std::shared_ptr<BudgetReservation> activeLegacyGraphBudget;
    std::shared_ptr<BudgetReservation> boundaryRetiredLegacyGraphBudget;
    std::shared_ptr<BudgetReservation> boundaryRetiredLegacyCandidateBudget;
    std::unique_ptr<CompiledExecutionGraph> candidateGraph;
    std::unique_ptr<CompiledExecutionGraph> activeGraph;
    std::unique_ptr<CompiledExecutionGraph> boundaryRetiredLegacyGraph;
    std::unique_ptr<CompiledExecutionGraph> boundaryRetiredLegacyCandidate;
    std::unordered_map<
        std::uint64_t,
        std::shared_ptr<PlanBuildRecord>> planBuilds;
    {
        auto lock = LockPlanBuildMutex();
        activeExecution = std::move(_activeExecution);
        activePlan = std::move(_activePlan);
        registryExecution = std::move(_registryActiveExecution);
        registryPlan = std::move(_registryActivePlan);
        _registryLegacyDiagnostic = {};
        _registryLegacyExecutionIdentity = 0;
        _registryLegacyGeneration = 0;
        _registryLegacyCandidate = {};
        _registryLegacyRetired = {};
        candidateGraph = std::move(_candidateGraph);
        candidateLegacyGraphBudget = std::move(_candidateLegacyGraphBudget);
        _candidateRootRevision = 0;
        activeGraph = std::move(_activeGraph);
        activeLegacyGraphBudget = std::move(_activeLegacyGraphBudget);
        boundaryRetiredLegacyGraph =
            std::move(_boundaryRetiredLegacyGraph);
        boundaryRetiredLegacyCandidate =
            std::move(_boundaryRetiredLegacyCandidate);
        boundaryRetiredLegacyGraphBudget =
            std::move(_boundaryRetiredLegacyGraphBudget);
        boundaryRetiredLegacyCandidateBudget =
            std::move(_boundaryRetiredLegacyCandidateBudget);
        _legacyPublicationPendingFinalize = false;
        stagedExecution = std::move(_stagedExecution);
        stagedPlan = std::move(_stagedPlan);
        boundaryRetiredExecution = std::move(_boundaryRetiredExecution);
        boundaryRetiredPlan = std::move(_boundaryRetiredPlan);
        _stagedPublicationOrder.clear();
        _legacyPreparationClaimed = false;
        _registryGraphGeneration = 0;
        _registryActiveRootRevision = 0;
        _registryCommands = 0;
        _registryCheckPoints = 0;
        _registryGraphBuilds = 0;
        _boundaryPublicationDeferredThisEpoch.store(
            false, std::memory_order_release);
        _planBuildWorkers.clear();
        planBuilds.swap(_planBuilds);
    }
}

Result<void> Scheduler::RegisterScopeProvider(
    SchedulerScopeProvider provider) {
    if (!ClaimControlThread()) {
        return Result<void>::Failure(
            "scheduler.wrong_control_thread",
            "This Scheduler control operation must run on the control thread.");
    }
    if (_running.load(std::memory_order_acquire)) {
        return Result<void>::Failure(
            "scheduler.scope_registry_busy",
            "Scope Providers cannot change while Scheduler is executing an Epoch.");
    }
    if (!provider.IsValid()) {
        return Result<void>::Failure(
            "scheduler.invalid_scope_provider",
            "A Scope Provider requires a stable key, context, query, and failure callback.");
    }
    if (!_scopeProviders.emplace(provider.Key(), std::move(provider)).second) {
        return Result<void>::Failure(
            "scheduler.duplicate_scope_provider",
            "A Scope Provider with the same Domain and Provider identity is already registered.");
    }
    return Result<void>::Success();
}

Result<void> Scheduler::UnregisterScopeProvider(
    TypeId domain,
    std::uint64_t provider) {
    if (!IsControlThread()) {
        return Result<void>::Failure(
            "scheduler.wrong_control_thread",
            "This Scheduler control operation must run on the control thread.");
    }
    if (_running.load(std::memory_order_acquire)) {
        return Result<void>::Failure(
            "scheduler.scope_registry_busy",
            "Scope Providers cannot change while Scheduler is executing an Epoch.");
    }
    const SchedulerScopeProviderKey key{domain, provider};
    if (!key.IsValid()) {
        return Result<void>::Failure(
            "scheduler.invalid_scope_provider_key",
            "A Scope Provider key requires a Domain and Provider identity.");
    }
    if ((_activeExecution != nullptr &&
         _activeExecution->UsesProvider(key)) ||
        (_activeGraph != nullptr && _activeGraph->UsesProvider(key)) ||
        (_candidateGraph != nullptr && _candidateGraph->UsesProvider(key))) {
        return Result<void>::Failure(
            "scheduler.scope_provider_in_use",
            "A Scope Provider cannot unload while a compiled graph references it.");
    }
    if (_scopeProviders.erase(key) == 0) {
        return Result<void>::Failure(
            "scheduler.scope_provider_missing",
            "The requested Scope Provider is not registered.");
    }
    return Result<void>::Success();
}

Result<void> Scheduler::RegisterRootSystemHost(ISystemHost& host) {
    if (!ClaimControlThread()) {
        return Result<void>::Failure(
            "scheduler.wrong_control_thread",
            "This Scheduler control operation must run on the control thread.");
    }
    if (_running.load(std::memory_order_acquire)) {
        return Result<void>::Failure(
            "scheduler.root_registry_busy",
            "The root SystemHost cannot change while Scheduler is executing an Epoch.");
    }
    if (_registeredRoot != nullptr) {
        return Result<void>::Failure(
            "scheduler.root_already_registered",
            "Scheduler already has a registered root SystemHost.");
    }
    auto connected = host.Connect(_root);
    if (!connected) {
        return connected;
    }
    _registeredRoot = &host;
    _topologyConnected = true;
    return Result<void>::Success();
}

Result<void> Scheduler::UnregisterRootSystemHost(ISystemHost& host) {
    if (!IsControlThread()) {
        return Result<void>::Failure(
            "scheduler.wrong_control_thread",
            "This Scheduler control operation must run on the control thread.");
    }
    if (_running.load(std::memory_order_acquire)) {
        return Result<void>::Failure(
            "scheduler.root_registry_busy",
            "The root SystemHost cannot change while Scheduler is executing an Epoch.");
    }
    {
        auto lock = LockPlanBuildMutex();
        if (_coldStartupOwner || _runAdmitted || _buildStopping) return Result<void>::Failure(
            "scheduler.cold_startup_busy", "The root is retained by Scheduler preparation.");
    }
    if (_registeredRoot != &host) {
        return Result<void>::Failure(
            "scheduler.root_not_registered",
            "The supplied SystemHost is not Scheduler's registered root.");
    }
    ClearExecutionState();
    {
        auto lock = LockPlanBuildMutex();
        _activeRootRevision = 0;
    }
    _registeredRoot->Disconnect();
    _registeredRoot = nullptr;
    _topologyConnected = false;
    return Result<void>::Success();
}

SchedulerTopologyCallbacks Scheduler::TopologyCallbacks() noexcept {
    return SchedulerTopologyCallbacks{
        this,
        [](void* context) -> Result<void> {
            return static_cast<Scheduler*>(context)
                ->PrepareTopologyCandidate();
        },
        [](void* context) noexcept {
            static_cast<Scheduler*>(context)->CommitTopologyCandidate();
        },
        [](void* context) noexcept {
            static_cast<Scheduler*>(context)->CancelTopologyCandidate();
        },
    };
}

Result<void> Scheduler::SetEpochBoundaryHandler(
    SchedulerEpochBoundaryHandler handler) {
    if (!ClaimControlThread()) {
        return Result<void>::Failure(
            "scheduler.wrong_control_thread",
            "This Scheduler control operation must run on the control thread.");
    }
    if (_running.load(std::memory_order_acquire)) {
        return Result<void>::Failure(
            "scheduler.epoch_boundary_registry_busy",
            "The EpochBoundary handler cannot change while Scheduler is running.");
    }
    if (!handler.IsValid()) {
        return Result<void>::Failure(
            handler.AllowExecutionSwap == nullptr
                ? "scheduler.boundary_swap_policy_missing"
                : "scheduler.epoch_boundary_handler_invalid",
            handler.AllowExecutionSwap == nullptr
                ? "An EpochBoundary handler must explicitly approve execution graph publication."
                : "An EpochBoundary handler requires a context and Commit callback.");
    }
    {
        auto lock = LockPlanBuildMutex();
        if (_epochBoundaryHandler.IsValid()) {
            return Result<void>::Failure(
                "scheduler.epoch_boundary_handler_duplicate",
                "Scheduler already has an EpochBoundary handler.");
        }
        _epochBoundaryHandler = std::move(handler);
    }
    return Result<void>::Success();
}

Result<void> Scheduler::ClearEpochBoundaryHandler(void* context) {
    if (!ClaimControlThread()) {
        return Result<void>::Failure(
            "scheduler.wrong_control_thread",
            "This Scheduler control operation must run on the control thread.");
    }
    if (_running.load(std::memory_order_acquire)) {
        return Result<void>::Failure(
            "scheduler.epoch_boundary_registry_busy",
            "The EpochBoundary handler cannot change while Scheduler is running.");
    }
    SchedulerEpochBoundaryHandler retiredHandler;
    std::vector<ExecutionBuildTicket> publicationTickets;
    {
        auto lock = LockPlanBuildMutex();
        if (!_epochBoundaryHandler.IsValid() ||
            _epochBoundaryHandler.Context != context) {
            return Result<void>::Failure(
                "scheduler.epoch_boundary_context_mismatch",
                "The supplied context does not own the active EpochBoundary handler.");
        }
        publicationTickets.reserve(_boundaryPublicationCapacity);
        for (std::size_t index = 0;
             index < _boundaryPublicationCapacity;
             ++index) {
            const auto& slot = _boundaryPublications[index];
            if (slot.Record != nullptr) {
                publicationTickets.push_back(slot.Record->Ticket);
            }
        }
        retiredHandler = std::move(_epochBoundaryHandler);
        _epochBoundaryHandler = {};
    }
    for (const auto ticket : publicationTickets) CancelBuild(ticket);
    return Result<void>::Success();
}
} // namespace tye
