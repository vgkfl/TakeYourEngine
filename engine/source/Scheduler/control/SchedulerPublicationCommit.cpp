#include "SchedulerPrivate.hpp"

namespace tye {
bool Scheduler::ApplyPublicationClosureAtBoundary(
    BoundaryPublicationSlot& slot) noexcept {
    if (_stagedExecution == nullptr || _stagedPlan == nullptr ||
        slot.Record == nullptr || slot.Candidate == nullptr ||
        slot.Plan == nullptr) {
        return false;
    }
    const auto& closure = slot.Record->Closure;
    auto& executionPartitions = _stagedExecution->Partitions;
    executionPartitions.erase(
        std::remove_if(
            executionPartitions.begin(),
            executionPartitions.end(),
            [&](const auto& partition) {
                if (partition == nullptr) return true;
                return std::any_of(
                    closure.ActivePartitions.begin(),
                    closure.ActivePartitions.end(),
                    [&](const auto& state) {
                        return state.Id == partition->Id();
                    });
            }),
        executionPartitions.end());
    for (const auto& candidate : slot.Candidate->Partitions) {
        if (candidate == nullptr) continue;
        const auto found = std::find_if(
            closure.CandidatePartitions.begin(),
            closure.CandidatePartitions.end(),
            [&](const auto& state) { return state.Id == candidate->Id(); });
        if (found != closure.CandidatePartitions.end()) {
            executionPartitions.push_back(candidate);
        }
    }

    auto& units = _stagedPlan->Units;
    units.erase(
        std::remove_if(
            units.begin(), units.end(), [&](const auto& unit) {
                return unit == nullptr || closure.Contains(unit->Id());
            }),
        units.end());
    for (const auto& unit : slot.Plan->Units()) {
        if (unit != nullptr && closure.Contains(unit->Id())) {
            units.push_back(unit);
        }
    }
    std::sort(units.begin(), units.end(), [](const auto& left, const auto& right) {
        return LessPlanUnit(left->Id(), right->Id());
    });

    auto& relations = _stagedPlan->Relations;
    relations.erase(
        std::remove_if(
            relations.begin(), relations.end(), [&](const auto& relation) {
                return closure.Contains(relation.From) ||
                       closure.Contains(relation.To);
            }),
        relations.end());
    for (const auto& relation : slot.Plan->Relations()) {
        if (closure.Contains(relation.From) ||
            closure.Contains(relation.To)) {
            relations.push_back(relation);
        }
    }
    std::sort(relations.begin(), relations.end(), LessPlanRelation);
    relations.erase(
        std::unique(relations.begin(), relations.end()), relations.end());

    auto& partitions = _stagedPlan->Partitions;
    partitions.erase(
        std::remove_if(
            partitions.begin(), partitions.end(), [&](const auto& partition) {
                return std::any_of(
                    partition.Units.begin(),
                    partition.Units.end(),
                    [&](PlanUnitId unit) { return closure.Contains(unit); });
            }),
        partitions.end());
    for (auto& partition : slot.Record->Closure.CandidatePartitions) {
        partitions.push_back(std::move(partition));
    }
    std::sort(
        partitions.begin(), partitions.end(), [](const auto& left, const auto& right) {
            return left.Id.Value < right.Id.Value;
        });

    if (slot.Plan->Generation() >= _stagedPlan->Generation) {
        _stagedPlan->Generation = slot.Plan->Generation();
        _stagedPlan->Version = slot.Plan->Version();
    }
    _stagedExecution->PlanGeneration = _stagedPlan->Generation;
    return true;
}

bool Scheduler::PublishStagedPlansAtEpochBoundary() noexcept {
    if (_stagedPublicationOrder.empty()) return false;
    PublicationVisibilityGuard visibility(_publicationVisibility, std::try_to_lock);
    if (!visibility.OwnsLock()) {
        DeferStagedPublicationsAtEpochBoundary();
        return false;
    }
    bool published = false;
    std::uint64_t successfulClosures = 0;
    for (const auto index : _stagedPublicationOrder) {
        auto& slot = _boundaryPublications[index];
        auto state = BoundaryPublicationSlot::State::Staged;
        if (!slot.Current.compare_exchange_strong(
                state,
                BoundaryPublicationSlot::State::Claimed,
                std::memory_order_acq_rel,
                std::memory_order_acquire)) {
            continue;
        }
        const auto resourceClaimHook = ResourceLayoutClaimHookForTesting.load(
            std::memory_order_acquire);
        if (resourceClaimHook != nullptr) resourceClaimHook();
        if (!ValidateAccessPublication(*slot.Plan, _publicationVisibility.get(), slot.Ticket, slot.Hooks, false)) {
            slot.BoundaryFailure = BoundaryPublicationSlot::Failure::AccessGrantStale;
            slot.Current.store(BoundaryPublicationSlot::State::CancelledPendingFinalize, std::memory_order_release);
            continue;
        }
        // The proof state is retained by the immutable plan and invalidated
        // atomically by ResourceManager before a Handle or layout is retired.
        // This validation is allocation-free and lock-free, and must precede
        // every owner hook so a stale payload cannot partially commit.
        if (!ClaimResourceLayoutEvidenceAtBoundary(*slot.Plan)) {
            slot.BoundaryFailure =
                BoundaryPublicationSlot::Failure::ResourceLayoutStale;
            slot.Current.store(
                BoundaryPublicationSlot::State::CancelledPendingFinalize,
                std::memory_order_release);
            continue;
        }
        slot.ResourceLayoutsClaimed = true;
        const auto resourcesClaimedHook =
            ResourceLayoutsClaimedHookForTesting.load(
                std::memory_order_acquire);
        if (resourcesClaimedHook != nullptr) resourcesClaimedHook();
        if (slot.Hooks.TryClaimExecutionSwap != nullptr &&
            !slot.Hooks.TryClaimExecutionSwap(slot.Hooks.Context)) {
            ReleaseResourceLayoutClaimsAtBoundary(*slot.Plan);
            slot.ResourceLayoutsClaimed = false;
            slot.Current.store(
                BoundaryPublicationSlot::State::CancelledPendingFinalize,
                std::memory_order_release);
            continue;
        }
        // TryClaim is Host code and can reenter the recursive visibility gate.
        // Complete admission only after that callback, still before irreversible
        // ApplyOwnerState. Subsequent Revoke closes future admissions, not this
        // publication qualification; closure reservations protect dependencies.
        if (const auto hook = PublicationAdmissionHookForTesting.load(std::memory_order_acquire)) hook();
        if (!ValidateAccessPublication(*slot.Plan, _publicationVisibility.get(), slot.Ticket, slot.Hooks, true)) {
            ReleaseResourceLayoutClaimsAtBoundary(*slot.Plan);
            slot.ResourceLayoutsClaimed = false;
            slot.BoundaryFailure = BoundaryPublicationSlot::Failure::AccessGrantStale;
            slot.Current.store(BoundaryPublicationSlot::State::CancelledPendingFinalize, std::memory_order_release);
            continue;
        }
    }
    for (const auto index : _stagedPublicationOrder) {
        auto& slot = _boundaryPublications[index];
        if (slot.Current.load(std::memory_order_acquire) !=
            BoundaryPublicationSlot::State::Claimed) {
            continue;
        }
        if (slot.Hooks.ApplyOwnerState != nullptr &&
            !slot.Hooks.ApplyOwnerState(slot.Hooks.Context)) {
            if (slot.ResourceLayoutsClaimed) {
                ReleaseResourceLayoutClaimsAtBoundary(*slot.Plan);
                slot.ResourceLayoutsClaimed = false;
            }
            slot.Current.store(
                BoundaryPublicationSlot::State::CancelledPendingFinalize,
                std::memory_order_release);
            continue;
        }
        const auto ownerAppliedHook =
            PublicationOwnerClaimedHookForTesting.load(
                std::memory_order_acquire);
        if (ownerAppliedHook != nullptr) ownerAppliedHook();
    }
    for (const auto index : _stagedPublicationOrder) {
        auto& slot = _boundaryPublications[index];
        if (slot.Current.load(std::memory_order_acquire) !=
            BoundaryPublicationSlot::State::Claimed) {
            continue;
        }
        if (slot.Hooks.BeforeExecutionSwap != nullptr) {
            slot.Hooks.BeforeExecutionSwap(slot.Hooks.Context);
        }
        if (!ApplyPublicationClosureAtBoundary(slot)) std::terminate();
        successfulClosures |= std::uint64_t{1} << index;
        published = true;
    }
    if (published) {
        if (!_executor.SelectPublicationOrder(*_stagedExecution, successfulClosures)) std::terminate();
        _boundaryRetiredExecution = std::move(_activeExecution);
        _boundaryRetiredPlan = std::move(_activePlan);
        _activeExecution = std::move(_stagedExecution);
        _activePlan = std::move(_stagedPlan);
        _boundaryRetiredLegacyGraph = std::move(_activeGraph);
        _boundaryRetiredLegacyCandidate = std::move(_candidateGraph);
        _boundaryRetiredLegacyGraphBudget =
            std::move(_activeLegacyGraphBudget);
        _boundaryRetiredLegacyCandidateBudget =
            std::move(_candidateLegacyGraphBudget);
        _legacyPublicationPendingFinalize =
            _boundaryRetiredLegacyGraph != nullptr ||
            _boundaryRetiredLegacyCandidate != nullptr;
        _candidateRootRevision = 0;
        _activeRootRevision = 0;
        static_cast<void>(TryAdvanceIdentity(_graphGeneration));
        ++_graphBuilds;
    }
    for (const auto index : _stagedPublicationOrder) {
        auto& slot = _boundaryPublications[index];
        if (slot.Current.load(std::memory_order_acquire) !=
            BoundaryPublicationSlot::State::Claimed) {
            continue;
        }
        if (slot.Hooks.AfterExecutionSwap != nullptr) {
            slot.Hooks.AfterExecutionSwap(slot.Hooks.Context);
        }
    }
    if (published) {
        // Readers retain an immutable mirror under the same visibility gate.
        // Build/slot bookkeeping must not make the publication boundary wait.
        _registryActiveExecution = _activeExecution;
        _registryActivePlan = _activePlan;
        _registryGraphGeneration = _graphGeneration;
        _registryActiveRootRevision = _activeRootRevision;
        _registryCommands = _activeExecution == nullptr
                                ? 0
                                : _activeExecution->NodeCount();
        _registryCheckPoints = _activeExecution == nullptr
                                   ? 0
                                   : _activeExecution->CheckPointCount();
        _registryGraphBuilds = _graphBuilds;
        _publicationRevision.fetch_add(1, std::memory_order_release);
    }
    for (const auto index : _stagedPublicationOrder) {
        auto& slot = _boundaryPublications[index];
        if (slot.Current.load(std::memory_order_acquire) !=
            BoundaryPublicationSlot::State::Claimed) {
            continue;
        }
        if (slot.Hooks.AfterRegistryVisible != nullptr) {
            slot.Hooks.AfterRegistryVisible(slot.Hooks.Context);
        }
        if (slot.ResourceLayoutsClaimed) {
            ReleaseResourceLayoutClaimsAtBoundary(*slot.Plan);
            slot.ResourceLayoutsClaimed = false;
        }
        slot.Current.store(
            BoundaryPublicationSlot::State::PublishedPendingFinalize,
            std::memory_order_release);
    }
    return published;
}

void Scheduler::DeferStagedPublicationsAtEpochBoundary() noexcept {
    bool deferred = false;
    for (const auto index : _stagedPublicationOrder) {
        auto expected = BoundaryPublicationSlot::State::Staged;
        deferred |= _boundaryPublications[index].Current.compare_exchange_strong(
            expected, BoundaryPublicationSlot::State::Queued,
            std::memory_order_acq_rel, std::memory_order_acquire);
    }
    if (deferred && !_boundaryPublicationDeferredThisEpoch.exchange(true, std::memory_order_acq_rel)) {
        _boundaryPublicationDeferredCount.fetch_add(1, std::memory_order_relaxed);
        _boundaryPublicationDiagnosticPending.store(true, std::memory_order_release);
    }
}

Scheduler::InitialRunPublicationResult
Scheduler::PublishInitialQueuedPlanAtBoundary() noexcept {
    bool publicationObserved = false;
    for (std::size_t index = 0;
         index < _boundaryPublicationCapacity;
         ++index) {
        const auto state = _boundaryPublications[index].Current.load(
            std::memory_order_acquire);
        publicationObserved = publicationObserved ||
            state == BoundaryPublicationSlot::State::Preparing ||
            state == BoundaryPublicationSlot::State::Queued ||
            state == BoundaryPublicationSlot::State::Staged;
    }
    if (!publicationObserved) {
        const auto emptyObservedHook =
            InitialPublicationEmptyObservedHookForTesting.load(
                std::memory_order_acquire);
        if (emptyObservedHook != nullptr) emptyObservedHook();
    }
    const auto observation = InitialBatchPrepareHookForTesting.load(std::memory_order_acquire);
    if (observation != nullptr)
        observation(scheduler_test::InitialBatchPreparePhase::Before, false, "not-attempted");
    const char* busyReason = "not-busy";
    const auto prepared = PrepareBoundaryPublicationBatch(true, &busyReason);
    if (observation != nullptr)
        observation(scheduler_test::InitialBatchPreparePhase::After,
            prepared == BoundaryBatchPreparationResult::Busy, busyReason);
    if (prepared == BoundaryBatchPreparationResult::None) {
        return InitialRunPublicationResult::LegacyPreparationClaimed;
    }
    {
        // The initial boundary precedes Running. Exclude idle cancellation's
        // finalizer before publishing the atomic boundary ownership marker.
        auto lock = LockPlanBuildMutex();
        _insideEpochBoundary.store(true, std::memory_order_release);
    }
    NotifyBoundaryPhaseForTesting(scheduler_test::BoundaryPhase::Enter);
    struct BoundaryGuard final {
        Scheduler& Owner;
        ~BoundaryGuard() {
            Owner._insideEpochBoundary.store(false, std::memory_order_release);
            NotifyBoundaryPhaseForTesting(
                scheduler_test::BoundaryPhase::Exit);
        }
    } boundaryGuard{*this};
    if (prepared == BoundaryBatchPreparationResult::Busy ||
        prepared == BoundaryBatchPreparationResult::Failed) {
        if (prepared == BoundaryBatchPreparationResult::Busy) {
            bool pendingPublication = false;
            for (std::size_t index = 0;
                 index < _boundaryPublicationCapacity;
                 ++index) {
                const auto state = _boundaryPublications[index].Current.load(
                    std::memory_order_acquire);
                pendingPublication = pendingPublication ||
                    state == BoundaryPublicationSlot::State::Preparing ||
                    state == BoundaryPublicationSlot::State::Queued;
            }
            if (pendingPublication) {
                bool expected = false;
                if (_boundaryPublicationDeferredThisEpoch
                        .compare_exchange_strong(
                            expected,
                            true,
                            std::memory_order_acq_rel,
                            std::memory_order_acquire)) {
                    _boundaryPublicationDeferredCount.fetch_add(
                        1, std::memory_order_relaxed);
                    _boundaryPublicationDiagnosticPending.store(
                        true, std::memory_order_release);
                }
            }
        }
        return InitialRunPublicationResult::Busy;
    }
    PublicationVisibilityGuard visibility(_publicationVisibility, std::try_to_lock);
    if (!visibility.OwnsLock()) {
        DeferStagedPublicationsAtEpochBoundary();
        return InitialRunPublicationResult::Busy;
    }
    const auto& handler = _runEpochBoundaryHandler;
    if (handler.BeforeExecutionSwap != nullptr) {
        handler.BeforeExecutionSwap(handler.Context);
    }
    if (handler.AllowExecutionSwap == nullptr ||
        !handler.AllowExecutionSwap(handler.Context)) {
        CancelQueuedPlanAtEpochBoundary();
        return InitialRunPublicationResult::Rejected;
    }
    if (!PublishStagedPlansAtEpochBoundary()) {
        return InitialRunPublicationResult::Rejected;
    }
    if (handler.AfterExecutionSwap != nullptr) {
        handler.AfterExecutionSwap(handler.Context);
    }
    return InitialRunPublicationResult::Published;
}

void Scheduler::CancelQueuedPlanAtEpochBoundary() noexcept {
    for (const auto index : _stagedPublicationOrder) {
        auto expected = BoundaryPublicationSlot::State::Staged;
        static_cast<void>(_boundaryPublications[index].Current
            .compare_exchange_strong(
                expected,
                BoundaryPublicationSlot::State::CancelledPendingFinalize,
                std::memory_order_acq_rel,
                std::memory_order_acquire));
    }
}

void Scheduler::CommitEpochBoundary() {
    _insideEpochBoundary.store(true, std::memory_order_release);
    NotifyBoundaryPhaseForTesting(scheduler_test::BoundaryPhase::Enter);
    struct BoundaryGuard final {
        Scheduler& Owner;
        ~BoundaryGuard() {
            Owner._insideEpochBoundary.store(false, std::memory_order_release);
            NotifyBoundaryPhaseForTesting(
                scheduler_test::BoundaryPhase::Exit);
        }
    } boundaryGuard{*this};
    PublicationVisibilityGuard visibility(_publicationVisibility, std::try_to_lock);
    if (!visibility.OwnsLock()) {
        DeferStagedPublicationsAtEpochBoundary();
        return;
    }
    bool deferredPublication = false;
    for (std::size_t index = 0;
         index < _boundaryPublicationCapacity;
         ++index) {
        const auto state = _boundaryPublications[index].Current.load(
            std::memory_order_acquire);
        deferredPublication = deferredPublication ||
            state == BoundaryPublicationSlot::State::Preparing ||
            state == BoundaryPublicationSlot::State::Queued;
    }
    if (deferredPublication) {
        bool expected = false;
        if (_boundaryPublicationDeferredThisEpoch.compare_exchange_strong(
                expected,
                true,
                std::memory_order_acq_rel,
                std::memory_order_acquire)) {
            _boundaryPublicationDeferredCount.fetch_add(
                1, std::memory_order_relaxed);
            _boundaryPublicationDiagnosticPending.store(
                true, std::memory_order_release);
        }
    }
    bool allowPublication = false;
    const auto& handler = _runEpochBoundaryHandler;
    if (handler.BeforeExecutionSwap != nullptr) {
        handler.BeforeExecutionSwap(handler.Context);
    }
    if (handler.AllowExecutionSwap != nullptr) {
        allowPublication = handler.AllowExecutionSwap(handler.Context);
    }
    if (!allowPublication) {
        CancelQueuedPlanAtEpochBoundary();
        return;
    }
    static_cast<void>(PublishStagedPlansAtEpochBoundary());
    if (handler.AfterExecutionSwap != nullptr) {
        handler.AfterExecutionSwap(handler.Context);
    }
    if (_activeExecution == nullptr &&
        _root.Revision() != _activeRootRevision) {
        _topologyPreparationRequired = true;
    }
}
} // namespace tye
