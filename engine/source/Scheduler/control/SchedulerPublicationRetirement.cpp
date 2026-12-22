#include "SchedulerPrivate.hpp"

namespace tye {
Result<SchedulerPlanDiagnostic>
Scheduler::CapturePublicationPlanDiagnostic(
    const PublicationActivePlan& plan,
    bool detailed) {
    try {
        SchedulerPlanDiagnostic result;
        result.PlanGeneration = plan.Generation;
        result.Version = plan.Version;
        result.Partitions = plan.Partitions.size();
        for (const auto& partition : plan.Partitions) result.ExpectedCompiledPartitions.push_back(partition.Id.Value);
        result.Units.reserve(plan.Units.size());
        for (const auto& unit : plan.Units) {
            if (unit == nullptr) {
                return Result<SchedulerPlanDiagnostic>::Failure(
                    "diagnostic.plan_unit_missing",
                    "A Scheduler publication diagnostic contains a null unit.");
            }
            auto captured =
                CaptureSchedulerPlanUnitDiagnostic(*unit, detailed);
            if (!captured) {
                return Result<SchedulerPlanDiagnostic>::Failure(captured.GetError());
            }
            result.Units.push_back(std::move(captured).Value());
        }
        result.Relations = plan.Relations;
        return Result<SchedulerPlanDiagnostic>::Success(
            std::move(result));
    } catch (...) {
        return Result<SchedulerPlanDiagnostic>::Failure(
            "diagnostic.publication_snapshot_failed",
            "The host could not retain a pointer-free Scheduler publication diagnostic.");
    }
}

ExecutionPublicationReservation::~ExecutionPublicationReservation() {
    Cancel();
}

ExecutionPublicationReservation::ExecutionPublicationReservation(
    ExecutionPublicationReservation&& other) noexcept
    : _lifetimeGate(std::move(other._lifetimeGate)),
      _ticket(std::exchange(other._ticket, {})),
      _token(std::exchange(other._token, 0)) {}

ExecutionPublicationReservation&
ExecutionPublicationReservation::operator=(
    ExecutionPublicationReservation&& other) noexcept {
    if (this == &other) return *this;
    Cancel();
    _lifetimeGate = std::move(other._lifetimeGate);
    _ticket = std::exchange(other._ticket, {});
    _token = std::exchange(other._token, 0);
    return *this;
}

void ExecutionPublicationReservation::Cancel() noexcept {
    const auto lifetimeGate = std::move(_lifetimeGate);
    if (lifetimeGate != nullptr) {
        std::lock_guard lock(lifetimeGate->Mutex);
        if (lifetimeGate->Owner != nullptr) {
            lifetimeGate->Owner->ReleasePublicationReservation(
                _ticket, _token);
        }
    }
    _ticket = {};
    _token = 0;
}

void Scheduler::DrainRetiredPublications() noexcept {
    PumpAsyncRetirements();
    while (true) {
        std::shared_ptr<PlanBuildRecord> record;
        ExecutionPublicationHooks retiredHooks;
        bool cancel = false;
        bool supersede = false;
        bool retirementBlocked = false;
        {
            auto lock = LockPlanBuildMutex();
            const auto found = std::find_if(
                _planBuilds.begin(), _planBuilds.end(), [](const auto& entry) {
                    return entry.second->DeferredCleanup &&
                           !entry.second->CleanupClaimed &&
                           (entry.second->Plan != nullptr ||
                            entry.second->Candidate != nullptr ||
                            entry.second->BasePlan != nullptr ||
                            entry.second->RetiredPlan != nullptr ||
                            entry.second->RetiredExecution == nullptr ||
                            !entry.second->RetiredExecution
                                 ->HasAsyncRetirementBlocker());
                });
            if (found == _planBuilds.end()) break;
            record = found->second;
            record->CleanupClaimed = true;
            retirementBlocked = record->RetiredExecution != nullptr &&
                record->RetiredExecution->HasAsyncRetirementBlocker();
            cancel = record->DeferredCancel;
            supersede = record->DeferredSupersede;
            if (!retirementBlocked) retiredHooks = std::move(record->Hooks);
        }
        if (!retirementBlocked) {
            if (supersede) {
                SupersedePublication(retiredHooks);
            } else if (cancel) {
                CancelPublication(retiredHooks);
            }
        }

        std::shared_ptr<ActiveExecutionSet> retiredExecution;
        std::shared_ptr<const PublicationActivePlan> retiredPlan;
        std::shared_ptr<const PublicationActivePlan> buildBaseline;
        std::shared_ptr<const SchedulerPlanDiagnostic>
            retiredDiagnosticMirror;
        bool retiredDiagnosticMirrorIncomplete = false;
        std::unique_ptr<CompiledExecutionGraph> retiredLegacyGraph;
        std::unique_ptr<CompiledExecutionGraph> retiredLegacyCandidate;
        std::shared_ptr<ActiveExecutionSet> rejectedCandidate;
        std::shared_ptr<const RuntimePlanSnapshot> rejectedPlan;
        {
            auto lock = LockPlanBuildMutex();
            // Full preparation/baseline views also contain unrelated closures.
            // Only the compiled retired subset and its callback owner wait for
            // physical exit; its original publication token follows storage.
            if (!retirementBlocked) retiredExecution = std::move(record->RetiredExecution);
            retiredPlan = std::move(record->RetiredPlan);
            buildBaseline = std::move(record->BasePlan);
            if (!retirementBlocked) {
                retiredLegacyGraph = std::move(record->RetiredLegacyGraph);
                retiredLegacyCandidate = std::move(record->RetiredLegacyCandidate);
            }
            rejectedCandidate = std::move(record->Candidate);
            rejectedPlan = std::move(record->Plan);
            if (retiredPlan != nullptr) record->RetiredDiagnosticMirrorIncomplete = true;
        }
        if (retiredPlan != nullptr) {
            try {
                auto diagnostic = CapturePublicationPlanDiagnostic(
                    *retiredPlan, true);
                if (diagnostic) {
                    diagnostic.Value().Compiled = record->RetiredCompiledDiagnostic;
                    retiredDiagnosticMirror =
                        std::make_shared<const SchedulerPlanDiagnostic>(
                            std::move(diagnostic).Value());
                } else {
                    retiredDiagnosticMirrorIncomplete = true;
                }
            } catch (...) {
                // Both capture failure diagnostics and compiled-view copies
                // can allocate. Optional history must not interrupt cleanup.
                retiredDiagnosticMirrorIncomplete = true;
            }
        }
        {
            auto lock = LockPlanBuildMutex();
            if (retiredPlan != nullptr) {
                record->RetiredDiagnosticMirror = std::move(retiredDiagnosticMirror);
                record->RetiredDiagnosticMirrorIncomplete = retiredDiagnosticMirrorIncomplete;
            }
            if (!retirementBlocked) {
                record->DeferredCleanup = false;
                record->DeferredCancel = false;
                record->DeferredSupersede = false;
            }
            record->CleanupClaimed = false;
        }
        // Local holders destruct here, outside EpochBoundary and without the
        // Scheduler plan registry mutex.
        retiredHooks = {};
        rejectedPlan.reset();
        rejectedCandidate.reset();
        retiredLegacyCandidate.reset();
        retiredLegacyGraph.reset();
        retiredPlan.reset();
        retiredExecution.reset();
        buildBaseline.reset();
        TrimPlanBuildHistory(BuildHistoryLimit());
    }
}

Result<void> Scheduler::ClaimColdStartup(const void* owner) {
    if (!owner || !ClaimControlThread()) return Result<void>::Failure(
        "scheduler.wrong_control_thread", "Cold startup requires its Scheduler control owner.");
    {
        auto lock = LockPlanBuildMutex();
        bool busy = _coldStartupOwner || _runAdmitted || _running.load() ||
            _legacyPreparationClaimed || _buildStopping || _preparingBuilds ||
            _activeBuilds || !_buildQueue.empty() || _candidateGraph;
        for (std::size_t i = 0; i < _boundaryPublicationCapacity; ++i)
            busy = busy || _boundaryPublications[i].Current.load() != BoundaryPublicationSlot::State::Empty;
        for (const auto& [id, record] : _planBuilds) {
            static_cast<void>(id);
            busy = busy || record->State == ExecutionBuildState::Pending ||
                record->State == ExecutionBuildState::Ready;
        }
        if (busy) return Result<void>::Failure(
            "scheduler.cold_startup_busy", "Epoch preparation or another publication owns Scheduler.");
        if (_latestObservedPlanGeneration == std::numeric_limits<std::uint64_t>::max())
            return Result<void>::Failure("scheduler.plan_generation_exhausted", "Cold startup has no newer plan identity.");
        _coldStartupOwner = owner;
    }
    if (HasAsyncRetirementBlocker()) {
        ReleaseColdStartup(owner);
        return Result<void>::Failure("scheduler.cold_startup_async_blocked",
            "Cold startup cannot replace an external execution with outstanding asynchronous work.");
    }
    return Result<void>::Success();
}

void Scheduler::ReleaseColdStartup(const void* owner) noexcept {
    auto lock = LockPlanBuildMutex();
    if (_coldStartupOwner == owner) _coldStartupOwner = nullptr;
}

bool Scheduler::ColdStartupBuildsDrained(const void* owner) const noexcept {
    auto lock = LockPlanBuildMutex();
    return _coldStartupOwner == owner && !_activeBuilds && !_preparingBuilds && _buildQueue.empty();
}

Result<void> Scheduler::PublishColdStartup(const void* owner,
    ExecutionBuildTicket ticket, ExecutionPublicationHooks hooks) {
    {
        auto lock = LockPlanBuildMutex();
        if (!owner || _coldStartupOwner != owner) return Result<void>::Failure(
            "scheduler.cold_startup_owner_invalid", "Cold publication requires its original startup owner.");
        if (!_buildCondition.wait_for(lock, std::chrono::seconds(5), [&] {
                return !_activeBuilds && !_preparingBuilds && _buildQueue.empty();
            })) return Result<void>::Failure("scheduler.cold_startup_build_pending",
                "The startup build is still owned by a compilation worker.");
    }
    const auto status = QueryBuild(ticket);
    if (status.State != ExecutionBuildState::Ready) return Result<void>::Failure(
        status.Failure ? status.Failure->Code() : "scheduler.cold_startup_build_failed",
        status.Failure ? status.Failure->Message() : "The startup execution could not be prepared.");
    auto reserved = ReservePublicationForOwner(ticket, owner);
    if (!reserved) return Result<void>::Failure(reserved.GetError());
    auto queued = QueuePublication(std::move(reserved).Value(), std::move(hooks));
    if (!queued) return queued;
    const char* busyReason = nullptr;
    if (const auto hook = ColdStartupPrepareHook.load(std::memory_order_acquire))
        hook(scheduler_test::ColdStartupPreparePhase::Before, nullptr);
    const ColdPreparationClaim claim{owner, ticket,
        std::chrono::steady_clock::now() + std::chrono::seconds(5)};
    const auto preparation = PrepareBoundaryPublicationBatch(false, &busyReason, &claim);
    if (const auto hook = ColdStartupPrepareHook.load(std::memory_order_acquire))
        hook(scheduler_test::ColdStartupPreparePhase::After, busyReason);
    if (preparation != BoundaryBatchPreparationResult::Staged) {
        // Preserve the first preparation result before cancellation replaces
        // the ticket state. Busy has several causes; this is diagnostic data,
        // not a claim that lock contention caused the startup failure.
        const auto rejected = QueryBuild(ticket);
        const char* phase = preparation == BoundaryBatchPreparationResult::Busy ? "busy" :
            preparation == BoundaryBatchPreparationResult::None ? "none" : "failed";
        CancelBuild(ticket);
        return Result<void>::Failure("scheduler.cold_startup_batch_failed",
            std::string("Cold publication could not prepare its batch: preparation=") + phase +
            ", prepareReason=" + busyReason +
            ", ticketState=" + std::to_string(static_cast<unsigned>(rejected.State)) +
            (rejected.Failure ? ", cause=" + std::string(rejected.Failure->Code()) + ": " + std::string(rejected.Failure->Message()) : ""));
    }
    // The original boundary performs every proof/owner claim before the
    // irreversible owner callback and then uses the existing no-fail swap.
    bool published;
    {
        // Cold preparation may wait before entering its no-wait boundary.
        PublicationVisibilityGuard visibility(_publicationVisibility);
        // Cold startup does not run the loop. Serialize boundary entry with
        // idle cancellation's slot transfer, then retain the original swap.
        {
            auto lock = LockPlanBuildMutex();
            _insideEpochBoundary.store(true, std::memory_order_release);
        }
        published = PublishStagedPlansAtEpochBoundary();
        _insideEpochBoundary.store(false, std::memory_order_release);
    }
    FinalizeBoundaryPublications();
    DrainRetiredPublications();
    if (!published) return Result<void>::Failure(
        "scheduler.cold_startup_publication_rejected", "Startup was rejected before publication.");
    return Result<void>::Success();
}

bool Scheduler::FinalizeBoundaryPublications(bool onlyIfIdle) noexcept {
    // The common, unchanged-graph Epoch has no payload to release. Inspect
    // the authoritative state under its existing lock before constructing
    // the bounded cleanup arrays. Do not add a second pending-work ledger.
    {
        auto lock = LockPlanBuildMutex();
        // Preparation may cancel and reuse a slot while the loop is idle.
        // The actual initial/cold boundary may not: Running is still false,
        // but its staged batch and callback stack are owned by the boundary.
        if (onlyIfIdle && (_running.load(std::memory_order_acquire) ||
                           _insideEpochBoundary.load(std::memory_order_acquire))) return false;
        bool pending = _boundaryRetiredExecution || _boundaryRetiredPlan ||
                       _stagedExecution || _stagedPlan ||
                       !_stagedPublicationOrder.empty() ||
                       _legacyPublicationPendingFinalize;
        for (std::size_t index = 0;
             !pending && index < _boundaryPublicationCapacity;
             ++index) {
            const auto state = _boundaryPublications[index].Current.load(
                std::memory_order_acquire);
            pending = state == BoundaryPublicationSlot::State::PublishedPendingFinalize ||
                      state == BoundaryPublicationSlot::State::CancelledPendingFinalize;
        }
        if (!pending) return false;
    }
    // Retain the original slow path: every moved owner and callback lifetime
    // is destroyed outside the registry lock and outside EpochBoundary.
    std::vector<std::shared_ptr<CompiledExecutionPartition>> releasedStrictDirectory;
    std::vector<ActiveExecutionSet::StrictChoice> releasedStrictChoices;
    std::vector<std::pair<const CompiledExecutionPartition*, std::size_t>> releasedStrictLookup;
    std::shared_ptr<ActiveExecutionSet> retiredBoundaryExecution;
    std::shared_ptr<PublicationActivePlan> retiredBoundaryPlan;
    std::shared_ptr<ActiveExecutionSet> rejectedStagedExecution;
    std::shared_ptr<PublicationActivePlan> rejectedStagedPlan;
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
    std::array<std::shared_ptr<PlanBuildRecord>, 64> publishedRecords{};
    std::size_t publishedCount = 0;
    std::shared_ptr<BudgetReservation> retiredLegacyGraphBudget;
    std::shared_ptr<BudgetReservation> retiredLegacyCandidateBudget;
    std::unique_ptr<CompiledExecutionGraph> retiredLegacyGraph;
    std::unique_ptr<CompiledExecutionGraph> retiredLegacyCandidate;
    {
        auto lock = LockPlanBuildMutex();
        // Startup boundary entry can win after the fast-path inspection.
        // Recheck under the same lock used to enter that boundary and transfer
        // every mutable boundary payload.
        if (onlyIfIdle && (_running.load(std::memory_order_acquire) ||
                           _insideEpochBoundary.load(std::memory_order_acquire))) return false;
        for (std::size_t index = 0;
             index < _boundaryPublicationCapacity;
             ++index) {
            auto& slot = _boundaryPublications[index];
            const auto state = slot.Current.load(std::memory_order_acquire);
            const auto published = state ==
                BoundaryPublicationSlot::State::PublishedPendingFinalize;
            const auto cancelled = state ==
                BoundaryPublicationSlot::State::CancelledPendingFinalize;
            if (!published && !cancelled) {
                if (state == BoundaryPublicationSlot::State::Queued) {
                    // A visibility-contended batch returns to Queued. Its
                    // unused retirement preparation must not pin the old
                    // execution after a later stale rejection or slot reuse.
                    releasedRetiredExecutions[index] = std::move(slot.RetiredExecution);
                    releasedRetiredPlans[index] = std::move(slot.RetiredPlan);
                    releasedLegacyGraphs[index] = std::move(slot.RetiredLegacyGraph);
                    releasedLegacyCandidates[index] = std::move(slot.RetiredLegacyCandidate);
                }
                continue;
            }
            const auto boundaryFailure = slot.BoundaryFailure;
            auto record = slot.Record;
            if (record != nullptr) {
                record->Hooks = std::move(slot.Hooks);
                record->ReservationToken = 0;
                record->SlotIndex =
                    std::numeric_limits<std::size_t>::max();
                if (published) {
                    record->RetiredExecution =
                        std::move(slot.RetiredExecution);
                    record->RetiredPlan = std::move(slot.RetiredPlan);
                    record->State = ExecutionBuildState::Published;
                    DeferPlanCleanup(record, false);
                    if (publishedCount < publishedRecords.size()) {
                        publishedRecords[publishedCount++] = record;
                    }
                } else {
                    record->Candidate = std::move(slot.Candidate);
                    record->Plan = std::move(slot.Plan);
                    if (boundaryFailure == BoundaryPublicationSlot::Failure::AccessGrantStale) {
                        record->Failure = std::move(slot.PreparedAccessFailure);
                        record->State = ExecutionBuildState::Failed;
                        // A consumed owner claim must terminate through original
                        // Cancel/Cleanup, never the closure-stale rebase path.
                        DeferPlanCleanup(record, true);
                    } else if (boundaryFailure == BoundaryPublicationSlot::Failure::ResourceLayoutStale) {
                        record->Failure =
                            std::move(slot.PreparedBoundaryFailure);
                        record->State = ExecutionBuildState::Superseded;
                        DeferPlanCleanup(record, false, true);
                    } else {
                        record->State = ExecutionBuildState::Cancelled;
                        DeferPlanCleanup(record, true);
                    }
                }
            }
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
        retiredBoundaryExecution = std::move(_boundaryRetiredExecution);
        if (publishedCount != 0 && _activeExecution != nullptr) {
            releasedStrictDirectory.swap(_activeExecution->StrictDirectory);
            releasedStrictChoices.swap(_activeExecution->StrictChoices);
            releasedStrictLookup.swap(_activeExecution->StrictLookup);
        }
        retiredBoundaryPlan = std::move(_boundaryRetiredPlan);
        rejectedStagedExecution = std::move(_stagedExecution);
        rejectedStagedPlan = std::move(_stagedPlan);
        _stagedPublicationOrder.clear();
        if (_legacyPublicationPendingFinalize) {
            if (_boundaryRetiredLegacyGraph) _registryLegacyRetired = {
                _boundaryRetiredLegacyGraph->DiagnosticGraph(),
                _boundaryRetiredLegacyGraph->DiagnosticExecutionIdentity(), _registryLegacyGeneration, true};
            _registryLegacyCandidate = {};
            _registryGraphGeneration = _graphGeneration;
            _registryActiveRootRevision = _activeRootRevision;
            _registryCommands = _activeExecution != nullptr
                                    ? _activeExecution->NodeCount()
                                    : (_activeGraph == nullptr
                                           ? 0
                                           : _activeGraph->NodeCount());
            _registryCheckPoints = _activeExecution != nullptr
                                       ? _activeExecution->CheckPointCount()
                                       : (_activeGraph == nullptr
                                              ? 0
                                              : _activeGraph->CheckPointCount());
            _registryGraphBuilds = _graphBuilds;
            _registryLegacyDiagnostic = _activeGraph ? _activeGraph->DiagnosticGraph() : CompiledGraphDiagnosticView{};
            _registryLegacyExecutionIdentity = _activeGraph ? _activeGraph->DiagnosticExecutionIdentity() : 0;
            _registryLegacyGeneration = _activeGraph ? _graphGeneration : 0;
            retiredLegacyGraph =
                std::move(_boundaryRetiredLegacyGraph);
            retiredLegacyCandidate =
                std::move(_boundaryRetiredLegacyCandidate);
            retiredLegacyGraphBudget =
                std::move(_boundaryRetiredLegacyGraphBudget);
            retiredLegacyCandidateBudget =
                std::move(_boundaryRetiredLegacyCandidateBudget);
            _legacyPublicationPendingFinalize = false;
        }
    }
    for (std::size_t index = 0; index < publishedCount; ++index) {
        for (const auto& diagnostic : publishedRecords[index]->Diagnostics) {
            _events.EmitKernel([&] {
                return Event::Create(
                    Severity::Warning,
                    DiagnosticPhase::Construct,
                    KernelDiagnosticProducer(MakeTypeId("tye.scheduler")),
                    diagnostic.Code(),
                    diagnostic.Message(),
                    {});
            });
        }
    }
    return true;
}

void Scheduler::FlushBoundaryPublicationDiagnostics() noexcept {
    if (!_boundaryPublicationDiagnosticPending.exchange(
            false, std::memory_order_acq_rel)) {
        return;
    }
    _events.EmitKernel([&] {
        return Event::Create(
            Severity::Warning,
            DiagnosticPhase::Runtime,
            KernelDiagnosticProducer(MakeTypeId("tye.scheduler")),
            "scheduler.boundary_publication_deferred",
            "EpochBoundary continued the active graph while a publication slot was being prepared.",
            {});
    });
}

SchedulerEpochBoundaryHandler
Scheduler::SnapshotEpochBoundaryHandler() const noexcept {
    auto lock = LockPlanBuildMutex();
    return _epochBoundaryHandler;
}
} // namespace tye
