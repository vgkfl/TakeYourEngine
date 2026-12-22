#include "SchedulerPrivate.hpp"

namespace tye {
Result<ExecutionPublicationReservation> Scheduler::ReservePublication(
    ExecutionBuildTicket ticket) {
    return ReservePublicationForOwner(ticket, nullptr);
}

Result<ExecutionPublicationReservation> Scheduler::ReservePublicationForOwner(
    ExecutionBuildTicket ticket, const void* owner) {
    std::shared_ptr<ActiveExecutionSet> rejectedCandidate;
    std::shared_ptr<const RuntimePlanSnapshot> rejectedPlan;
    std::shared_ptr<const PublicationActivePlan> rejectedBaseline;
    ExecutionPublicationHooks rejectedHooks;
    bool supersedeRejectedHooks = false;
    const auto registry = CapturePublicationRegistry();
    auto lock = LockPlanBuildMutex();
    if (_coldStartupOwner != owner) return Result<ExecutionPublicationReservation>::Failure(
        "scheduler.cold_startup_busy", "Cold startup owns Scheduler publication.");
    if (owner == nullptr && _epochBoundaryHandler.AllowExecutionSwap == nullptr) {
        return Result<ExecutionPublicationReservation>::Failure(
            "scheduler.boundary_swap_policy_missing",
            "An execution publication requires an explicit boundary swap policy.");
    }
    const auto found = _planBuilds.find(ticket.RequestGeneration);
    if (!ticket.IsValid() || found == _planBuilds.end() ||
        found->second->Ticket.BasePlanGeneration !=
            ticket.BasePlanGeneration ||
        found->second->Ticket.BaseVersion != ticket.BaseVersion) {
        return Result<ExecutionPublicationReservation>::Failure(
            "scheduler.build_ticket_invalid",
            "The requested execution build ticket is invalid or unknown.");
    }
    auto& record = found->second;
    if (record->State != ExecutionBuildState::Ready ||
        record->Candidate == nullptr) {
        return Result<ExecutionPublicationReservation>::Failure(
            "scheduler.build_not_ready",
            "The execution plan must finish compiling before publication is queued.");
    }
    if (!record->Closure.IsValid()) {
        const Error invalid{
            "scheduler.publication_merge_invalid",
            "The execution build does not contain a valid publication closure."};
        record->Failure = invalid;
        record->State = ExecutionBuildState::Failed;
        rejectedCandidate = std::move(record->Candidate);
        rejectedPlan = std::move(record->Plan);
        rejectedBaseline = std::move(record->BasePlan);
        lock.unlock();
        rejectedCandidate.reset();
        rejectedPlan.reset();
        rejectedBaseline.reset();
        TrimPlanBuildHistory(BuildHistoryLimit());
        return Result<ExecutionPublicationReservation>::Failure(invalid);
    }
    if (!record->Closure.MatchesBaseline(registry.View())) {
        const Error stale{
            "scheduler.publication_closure_stale",
            "A plan unit, dependency, or partition inside the publication closure changed while this candidate was compiling."};
        record->Failure = stale;
        record->State = ExecutionBuildState::Superseded;
        rejectedCandidate = std::move(record->Candidate);
        rejectedPlan = std::move(record->Plan);
        rejectedBaseline = std::move(record->BasePlan);
        lock.unlock();
        rejectedCandidate.reset();
        rejectedPlan.reset();
        rejectedBaseline.reset();
        TrimPlanBuildHistory(BuildHistoryLimit());
        return Result<ExecutionPublicationReservation>::Failure(stale);
    }
    for (const auto scope : record->Candidate->Scopes()) {
        if (!_scopeProviders.contains(
                SchedulerScopeProviderKey{scope.Domain, scope.Provider})) {
            const Error failure{
                "scheduler.scope_provider_missing",
                "A compiled partition references an unregistered Scope Provider."};
            record->State = ExecutionBuildState::Failed;
            record->Failure = failure;
            rejectedCandidate = std::move(record->Candidate);
            rejectedPlan = std::move(record->Plan);
            rejectedBaseline = std::move(record->BasePlan);
            lock.unlock();
            rejectedCandidate.reset();
            rejectedPlan.reset();
            rejectedBaseline.reset();
            TrimPlanBuildHistory(BuildHistoryLimit());
            return Result<ExecutionPublicationReservation>::Failure(failure);
        }
    }
    std::size_t availableSlot = _boundaryPublicationCapacity;
    for (std::size_t index = 0;
         index < _boundaryPublicationCapacity;
         ++index) {
        const auto& slot = _boundaryPublications[index];
        const auto state = slot.Current.load(std::memory_order_acquire);
        if (state == BoundaryPublicationSlot::State::Claimed ||
            state == BoundaryPublicationSlot::State::Staged ||
            state == BoundaryPublicationSlot::State::PublishedPendingFinalize ||
            state == BoundaryPublicationSlot::State::CancelledPendingFinalize) {
            return Result<ExecutionPublicationReservation>::Failure(
                "scheduler.publication_registry_busy",
                "The Scheduler publication registry mirror has not finalized a boundary result.");
        }
        if (state == BoundaryPublicationSlot::State::Empty) {
            if (availableSlot == _boundaryPublicationCapacity) {
                availableSlot = index;
            }
            continue;
        }
        if (slot.Record != nullptr &&
            slot.Record->Closure.Overlaps(record->Closure)) {
            return Result<ExecutionPublicationReservation>::Failure(
                "scheduler.publication_closure_busy",
                "Another publication already reserves an overlapping plan-unit closure.");
        }
    }
    if (availableSlot == _boundaryPublicationCapacity) {
        return Result<ExecutionPublicationReservation>::Failure(
            "scheduler.publication_queue_busy",
            "All preallocated Scheduler publication slots are occupied.");
    }
    std::array<PublicationCandidateView, 65> candidateViews{};
    std::size_t candidateCount = 0;
    for (std::size_t index = 0;
         index < _boundaryPublicationCapacity;
         ++index) {
        const auto& occupied = _boundaryPublications[index];
        if (occupied.Current.load(std::memory_order_acquire) ==
                BoundaryPublicationSlot::State::Empty ||
            occupied.Record == nullptr) {
            continue;
        }
        const auto* plan = occupied.Plan != nullptr
                               ? occupied.Plan.get()
                               : occupied.Record->Plan.get();
        const auto* execution = occupied.Candidate != nullptr
                                    ? occupied.Candidate.get()
                                    : occupied.Record->Candidate.get();
        candidateViews[candidateCount++] = PublicationCandidateView{
            &occupied.Record->Closure, plan, execution};
    }
    candidateViews[candidateCount++] = PublicationCandidateView{
        &record->Closure, record->Plan.get(), record->Candidate.get()};
    PublicationMergeClassification classification;
    const auto proof = ProveMergedPublication(
        registry.View(),
        registry.Execution.get(),
        std::span(candidateViews.data(), candidateCount),
        RuntimePlanPartitionerConfig{
            _config.AccessPolicy,
            Executor::TyeExecutionContractVersion,
            _config.Mode,
        },
        &classification);
    if (!proof) {
        // A single candidate whose merged partition grew beyond the closure
        // can no longer be safely retried against the old baseline.  Retain
        // the stale root cause on its build record, then release all payload
        // ownership after leaving the registry mutex.  Reservation conflicts
        // remain transient and are deliberately left ReadyToPublish.
        if (classification.Kind == PublicationMergeKind::ClosureStale &&
            classification.StaleClosure != nullptr) {
            // The classification is based on the closure-sorted view inside
            // ProveMergedPublication.  Resolve it back to a live slot by
            // pointer identity instead of reusing the temporary sorted index.
            if (classification.StaleClosure == &record->Closure) {
                record->Failure = proof.GetError();
                record->State = ExecutionBuildState::Superseded;
                rejectedCandidate = std::move(record->Candidate);
                rejectedPlan = std::move(record->Plan);
                rejectedBaseline = std::move(record->BasePlan);
                lock.unlock();
                rejectedCandidate.reset();
                rejectedPlan.reset();
                rejectedBaseline.reset();
                TrimPlanBuildHistory(BuildHistoryLimit());
                return Result<ExecutionPublicationReservation>::Failure(proof.GetError());
            }

            for (std::size_t index = 0;
                 index < _boundaryPublicationCapacity;
                 ++index) {
                auto& staleSlot = _boundaryPublications[index];
                if (staleSlot.Record == nullptr ||
                    &staleSlot.Record->Closure !=
                        classification.StaleClosure) {
                    continue;
                }
                const auto staleState = staleSlot.Current.load(
                    std::memory_order_acquire);
                // A Preparing/Claimed slot is owned by another transition;
                // leave it intact and report a transient conflict.  The next
                // attempt will classify the completed slot deterministically.
                if (staleState == BoundaryPublicationSlot::State::Preparing ||
                    staleState == BoundaryPublicationSlot::State::Claimed ||
                    staleState ==
                        BoundaryPublicationSlot::State::PublishedPendingFinalize ||
                    staleState == BoundaryPublicationSlot::State::Staged ||
                    staleState ==
                        BoundaryPublicationSlot::State::CancelledPendingFinalize) {
                    lock.unlock();
                    return Result<ExecutionPublicationReservation>::Failure(
                        "scheduler.publication_closure_busy",
                        "A publication closure is being finalized by another transition.");
                }
                auto staleRecord = staleSlot.Record;
                staleRecord->Failure = proof.GetError();
                staleRecord->State = ExecutionBuildState::Superseded;
                if (staleState == BoundaryPublicationSlot::State::Reserved) {
                    rejectedCandidate = std::move(staleRecord->Candidate);
                    rejectedPlan = std::move(staleRecord->Plan);
                } else {
                    rejectedCandidate = std::move(staleSlot.Candidate);
                    rejectedPlan = std::move(staleSlot.Plan);
                }
                rejectedBaseline = std::move(staleRecord->BasePlan);
                rejectedHooks = std::move(staleSlot.Hooks);
                supersedeRejectedHooks = rejectedHooks.Supersede != nullptr;
                staleSlot.Record.reset();
                staleSlot.Ticket = {};
                staleSlot.CancelRequested.store(false, std::memory_order_relaxed);
                staleRecord->ReservationToken = 0;
                staleRecord->SlotIndex =
                    std::numeric_limits<std::size_t>::max();
                staleSlot.Current.store(
                    BoundaryPublicationSlot::State::Empty,
                    std::memory_order_release);
                lock.unlock();
                if (supersedeRejectedHooks) {
                    SupersedePublication(rejectedHooks);
                } else {
                    CancelPublication(rejectedHooks);
                }
                rejectedHooks = {};
                rejectedCandidate.reset();
                rejectedPlan.reset();
                rejectedBaseline.reset();
                TrimPlanBuildHistory(BuildHistoryLimit());
                // The newly submitted candidate must retry after the stale
                // owner has been re-based or cancelled by RuntimeControl.
                return Result<ExecutionPublicationReservation>::Failure(
                    "scheduler.publication_closure_busy",
                    "A previously queued publication closure became stale and was superseded; retry after its owner rebase.");
            }
        }
        lock.unlock();
        return Result<ExecutionPublicationReservation>::Failure(proof.GetError());
    }
    const auto token = TakeIdentity(_nextPublicationReservationToken);
    if (token == 0) {
        return Result<ExecutionPublicationReservation>::Failure(
            "scheduler.publication_identity_exhausted", "Publication identities are exhausted.");
    }
    auto& slot = _boundaryPublications[availableSlot];
    slot.CancelRequested.store(false, std::memory_order_relaxed);
    slot.BoundaryFailure = BoundaryPublicationSlot::Failure::None;
    slot.PreparedBoundaryFailure.reset();
    slot.PreparedAccessFailure.reset();
    slot.ResourceLayoutsClaimed = false;
    slot.Record = record;
    slot.Ticket = ticket;
    record->ReservationToken = token;
    record->SlotIndex = availableSlot;
    slot.Current.store(
        BoundaryPublicationSlot::State::Reserved,
        std::memory_order_release);
    lock.unlock();
    return Result<ExecutionPublicationReservation>::Success(
        ExecutionPublicationReservation(_lifetimeGate, ticket, token));
}

Result<void> Scheduler::QueuePublication(
    ExecutionPublicationReservation reservation,
    ExecutionPublicationHooks hooks) {
    if (!hooks.IsValid()) {
        return Result<void>::Failure(
            "scheduler.publication_hooks_invalid",
            "Execution publication hooks must provide both Commit and Cancel or neither callback.");
    }
    Error boundaryLayoutStale{
        "scheduler.resource_layout_stale",
        "A Resource Handle generation or schema layout changed before publication claim."};
    Error boundaryAccessStale{
        "scheduler.access_grant_stale",
        "A Grant or its current Host provider closure no longer admits this publication."};
    // Clear can remove the registry/slot owners while validation is unlocked.
    // These retained payloads must outlive the lock on every early return.
    std::shared_ptr<PlanBuildRecord> record;
    std::shared_ptr<const RuntimePlanSnapshot> layoutPlan;
    std::shared_ptr<ActiveExecutionSet> rejectedCandidate;
    std::shared_ptr<const RuntimePlanSnapshot> rejectedPlan;
    std::shared_ptr<const PublicationActivePlan> rejectedBaseline;
    const auto registry = CapturePublicationRegistry();
    auto lock = LockPlanBuildMutex();
    const auto found = _planBuilds.find(
        reservation._ticket.RequestGeneration);
    const auto invalidSlot = std::numeric_limits<std::size_t>::max();
    if (!reservation.IsValid() ||
        reservation._lifetimeGate != _lifetimeGate ||
        found == _planBuilds.end() ||
        found->second->SlotIndex == invalidSlot ||
        found->second->SlotIndex >= _boundaryPublicationCapacity ||
        found->second->ReservationToken != reservation._token ||
        found->second->Ticket.BasePlanGeneration !=
            reservation._ticket.BasePlanGeneration ||
        found->second->Ticket.BaseVersion != reservation._ticket.BaseVersion) {
        return Result<void>::Failure(
            "scheduler.publication_reservation_invalid",
            "The execution publication reservation is invalid or no longer owns the slot.");
    }
    record = found->second;
    if (_legacyPreparationClaimed) {
        return Result<void>::Failure(
            "scheduler.publication_queue_busy",
            "Legacy graph preparation owns the initial publication boundary.");
    }
    if (_coldStartupOwner == nullptr && _epochBoundaryHandler.AllowExecutionSwap == nullptr) {
        return Result<void>::Failure(
            "scheduler.boundary_swap_policy_missing",
            "An execution publication requires an explicit boundary swap policy.");
    }
    if (record->State != ExecutionBuildState::Ready ||
        record->Candidate == nullptr) {
        return Result<void>::Failure(
            "scheduler.build_not_ready",
            "The reserved execution plan is no longer ready for publication.");
    }
    auto& slot = _boundaryPublications[record->SlotIndex];
    if (slot.Record != record ||
        slot.Current.load(std::memory_order_acquire) !=
            BoundaryPublicationSlot::State::Reserved) {
        return Result<void>::Failure(
            "scheduler.publication_reservation_invalid",
            "The reserved publication slot no longer belongs to this build.");
    }
    layoutPlan = record->Plan;
    lock.unlock();
    const auto layoutValidation = layoutPlan == nullptr
                                      ? Result<void>::Failure(
                                            "scheduler.resource_layout_proof_invalid",
                                            "The reserved publication has no immutable runtime plan.")
                                      : ValidateResourceLayoutEvidence(*layoutPlan);
    lock = LockPlanBuildMutex();
    const auto afterLayoutValidation = _planBuilds.find(
        reservation._ticket.RequestGeneration);
    if (afterLayoutValidation == _planBuilds.end() ||
        afterLayoutValidation->second != record ||
        record->SlotIndex >= _boundaryPublicationCapacity ||
        &_boundaryPublications[record->SlotIndex] != &slot ||
        slot.Record != record || slot.Ticket.RequestGeneration !=
                                     reservation._ticket.RequestGeneration ||
        slot.Current.load(std::memory_order_acquire) !=
            BoundaryPublicationSlot::State::Reserved) {
        return Result<void>::Failure(
            "scheduler.publication_reservation_invalid",
            "The publication reservation changed while Resource layout evidence was validated.");
    }
    if (!layoutValidation) {
        record->Failure = layoutValidation.GetError();
        record->State = ExecutionBuildState::Superseded;
        rejectedCandidate = std::move(record->Candidate);
        rejectedPlan = std::move(record->Plan);
        rejectedBaseline = std::move(record->BasePlan);
        slot.Record.reset();
        slot.Ticket = {};
        slot.CancelRequested.store(false, std::memory_order_relaxed);
        slot.Current.store(
            BoundaryPublicationSlot::State::Empty,
            std::memory_order_release);
        record->ReservationToken = 0;
        record->SlotIndex = invalidSlot;
        reservation._lifetimeGate.reset();
        reservation._ticket = {};
        reservation._token = 0;
        lock.unlock();
        rejectedCandidate.reset();
        rejectedPlan.reset();
        rejectedBaseline.reset();
        TrimPlanBuildHistory(BuildHistoryLimit());
        return Result<void>::Failure(layoutValidation.GetError());
    }
    if (!record->Closure.MatchesBaseline(registry.View())) {
        const Error stale{
            "scheduler.publication_closure_stale",
            "A plan unit, dependency, or partition inside the reserved publication closure changed before it was queued."};
        record->Failure = stale;
        record->State = ExecutionBuildState::Superseded;
        rejectedCandidate = std::move(record->Candidate);
        rejectedPlan = std::move(record->Plan);
        rejectedBaseline = std::move(record->BasePlan);
        slot.Record.reset();
        slot.Ticket = {};
        slot.Current.store(
            BoundaryPublicationSlot::State::Empty,
            std::memory_order_release);
        record->ReservationToken = 0;
        record->SlotIndex = invalidSlot;
        lock.unlock();
        rejectedCandidate.reset();
        rejectedPlan.reset();
        rejectedBaseline.reset();
        TrimPlanBuildHistory(BuildHistoryLimit());
        return Result<void>::Failure(stale);
    }
    for (const auto scope : record->Candidate->Scopes()) {
        if (!_scopeProviders.contains(
                SchedulerScopeProviderKey{scope.Domain, scope.Provider})) {
            const Error failure{
                "scheduler.scope_provider_missing",
                "A compiled partition references an unregistered Scope Provider."};
            record->State = ExecutionBuildState::Failed;
            record->Failure = failure;
            rejectedCandidate = std::move(record->Candidate);
            rejectedPlan = std::move(record->Plan);
            rejectedBaseline = std::move(record->BasePlan);
            lock.unlock();
            rejectedCandidate.reset();
            rejectedPlan.reset();
            rejectedBaseline.reset();
            TrimPlanBuildHistory(BuildHistoryLimit());
            return Result<void>::Failure(failure);
        }
    }
    auto expectedPublicationState = BoundaryPublicationSlot::State::Reserved;
    if (!slot.Current.compare_exchange_strong(
            expectedPublicationState,
            BoundaryPublicationSlot::State::Preparing,
            std::memory_order_acq_rel,
            std::memory_order_acquire)) {
        return Result<void>::Failure(
            "scheduler.publication_queue_busy",
            "Another execution plan already owns the boundary publication slot.");
    }
    lock.unlock();
    const auto preparingHook = PublicationPreparingHookForTesting.load(
        std::memory_order_acquire);
    if (preparingHook != nullptr) preparingHook();

    lock = LockPlanBuildMutex();
    const auto current = _planBuilds.find(
        reservation._ticket.RequestGeneration);
    if (current == _planBuilds.end() || current->second != record ||
        record->SlotIndex >= _boundaryPublicationCapacity ||
        &_boundaryPublications[record->SlotIndex] != &slot ||
        slot.Record != record ||
        slot.Current.load(std::memory_order_acquire) !=
            BoundaryPublicationSlot::State::Preparing) {
        return Result<void>::Failure(
            "scheduler.publication_reservation_invalid",
            "The publication slot was cancelled while its payload was being prepared.");
    }

    slot.Candidate = std::move(record->Candidate);
    slot.Plan = std::move(record->Plan);
    slot.Hooks = std::move(hooks);
    slot.BoundaryFailure = BoundaryPublicationSlot::Failure::None;
    slot.PreparedBoundaryFailure = std::move(boundaryLayoutStale);
    slot.PreparedAccessFailure = std::move(boundaryAccessStale);
    slot.ResourceLayoutsClaimed = false;

    // Keep the slot in Preparing while the owner arms its own readiness
    // state.  The callback is deliberately invoked without the registry
    // mutex: it may only perform a bounded atomic state transition.  This
    // closes the window in which RuntimeControl could report Queued while
    // Scheduler still owned an uncommitted Preparing payload.
    const auto beforeQueueVisible = slot.Hooks.BeforeQueueVisible;
    const auto callbackContext = slot.Hooks.Context;
    // Clear may transfer and destroy the slot while this callback is paused.
    // Its original Context/code owner must outlive the actual callback return,
    // independently of slot/record lifetime, including trusted Core-only hooks.
    auto beforeQueueLifetime = slot.Hooks.Lifetime;
    lock.unlock();
    const bool armAccepted =
        beforeQueueVisible == nullptr || beforeQueueVisible(callbackContext);
    beforeQueueLifetime.reset(); // Owner deleters may reenter; no registry lock.

    lock = LockPlanBuildMutex();
    const auto currentAfterArm = _planBuilds.find(
        reservation._ticket.RequestGeneration);
    const bool slotStillPreparing =
        currentAfterArm != _planBuilds.end() &&
        currentAfterArm->second == record &&
        record->SlotIndex < _boundaryPublicationCapacity &&
        &_boundaryPublications[record->SlotIndex] == &slot &&
        slot.Record == record &&
        slot.Current.load(std::memory_order_acquire) ==
            BoundaryPublicationSlot::State::Preparing;
    if (!slotStillPreparing) {
        // A concurrent teardown is allowed to win while the arm callback is
        // running.  If we still own a Preparing slot, move it through the
        // ordinary cancellation finalizer so payload and hooks are released
        // exactly once.  A slot already claimed by the boundary is left
        // untouched; its claim has won this race.
        bool cancelledOwnedSlot = false;
        if (currentAfterArm != _planBuilds.end() &&
            record->SlotIndex < _boundaryPublicationCapacity &&
            &_boundaryPublications[record->SlotIndex] == &slot &&
            slot.Record == record &&
            slot.Current.load(std::memory_order_acquire) ==
                BoundaryPublicationSlot::State::Preparing) {
            record->State = ExecutionBuildState::Cancelled;
            record->ReservationToken = 0;
            record->SlotIndex = std::numeric_limits<std::size_t>::max();
            reservation._lifetimeGate.reset();
            reservation._ticket = {};
            reservation._token = 0;
            slot.Current.store(
                BoundaryPublicationSlot::State::CancelledPendingFinalize,
                std::memory_order_release);
            cancelledOwnedSlot = true;
        }
        lock.unlock();
        if (cancelledOwnedSlot && FinalizeBoundaryPublications(true)) {
            DrainRetiredPublications();
        }
        return Result<void>::Failure(
            "scheduler.publication_reservation_invalid",
            "The publication slot was cancelled while its payload was being armed.");
    }

    if (!armAccepted) {
        // The owner rejected the arm (usually because a concurrent terminal
        // transition claimed its publication state). Keep the payload in the
        // slot until the normal finalizer delivers Cancel outside this mutex;
        // this preserves the single callback and all ownership guarantees.
        record->State = ExecutionBuildState::Cancelled;
        record->ReservationToken = 0;
        record->SlotIndex = std::numeric_limits<std::size_t>::max();
        reservation._lifetimeGate.reset();
        reservation._ticket = {};
        reservation._token = 0;
        slot.Current.store(
            BoundaryPublicationSlot::State::CancelledPendingFinalize,
            std::memory_order_release);
        lock.unlock();
        if (FinalizeBoundaryPublications(true)) {
            DrainRetiredPublications();
        }
        return Result<void>::Failure(
            "scheduler.publication_arm_rejected",
            "The publication owner rejected readiness while the slot was being armed.");
    }

    auto cancelled = slot.CancelRequested.exchange(
        false, std::memory_order_acq_rel);
    bool queuedVisible = false;
    const auto afterQueueVisible = slot.Hooks.AfterQueueVisible;
    const auto afterQueueContext = slot.Hooks.Context;
    auto afterQueueLifetime = slot.Hooks.Lifetime;
    const auto afterQueueTicket = slot.Ticket;
    if (!cancelled) {
        record->State = ExecutionBuildState::Queued;
        record->ReservationToken = 0;
        reservation._lifetimeGate.reset();
        reservation._ticket = {};
        reservation._token = 0;
        slot.Current.store(
            BoundaryPublicationSlot::State::Queued,
            std::memory_order_release);
        queuedVisible = true;
    }
    if (cancelled) {
        slot.Current.store(
            BoundaryPublicationSlot::State::CancelledPendingFinalize,
            std::memory_order_release);
    }
    lock.unlock();

    // Commit the owner-visible Runtime state only after the slot's release
    // store above. A boundary can claim the slot before this callback; the
    // claim path performs the same state transition and leaves the claim
    // authoritative.
    if (queuedVisible && afterQueueVisible != nullptr) {
        afterQueueVisible(afterQueueContext);
    }
    if (queuedVisible) {
        if (const auto hook = AfterQueueVisibleHookForTesting.load(std::memory_order_acquire)) hook();
    }

    if (queuedVisible) {
        // Cancellation may arrive while the visibility callback runs. CAS
        // gives CancelBuild the same linearization point as a boundary claim:
        // if the slot is still Queued, cancellation wins; if it is already
        // Claimed, the boundary wins. The slot may also have been cancelled,
        // finalized, and reused while the callback was running, so verify the
        // complete owner identity before consuming its cancellation flag.
        lock = LockPlanBuildMutex();
        const auto currentAfterQueueVisible = _planBuilds.find(
            afterQueueTicket.RequestGeneration);
        const bool stillOwnsQueuedSlot =
            currentAfterQueueVisible != _planBuilds.end() &&
            currentAfterQueueVisible->second == record &&
            record->SlotIndex < _boundaryPublicationCapacity &&
            &_boundaryPublications[record->SlotIndex] == &slot &&
            slot.Record == record &&
            slot.Ticket.RequestGeneration ==
                afterQueueTicket.RequestGeneration &&
            slot.Ticket.BasePlanGeneration ==
                afterQueueTicket.BasePlanGeneration &&
            slot.Ticket.BaseVersion == afterQueueTicket.BaseVersion &&
            slot.Current.load(std::memory_order_acquire) ==
                BoundaryPublicationSlot::State::Queued;
        if (stillOwnsQueuedSlot &&
            slot.CancelRequested.exchange(
                false, std::memory_order_acq_rel)) {
            auto expectedQueued = BoundaryPublicationSlot::State::Queued;
            cancelled = slot.Current.compare_exchange_strong(
                expectedQueued,
                BoundaryPublicationSlot::State::CancelledPendingFinalize,
                std::memory_order_acq_rel,
                std::memory_order_acquire);
        }
        lock.unlock();
    }
    afterQueueLifetime.reset();
    if (cancelled && FinalizeBoundaryPublications(true)) {
        DrainRetiredPublications();
    }
    return Result<void>::Success();
}

Result<void> Scheduler::QueuePublication(
    ExecutionBuildTicket ticket,
    ExecutionPublicationHooks hooks) {
    auto reservation = ReservePublication(ticket);
    if (!reservation) {
        return Result<void>::Failure(reservation.GetError());
    }
    return QueuePublication(
        std::move(reservation).Value(), std::move(hooks));
}

void Scheduler::ReleasePublicationReservation(
    ExecutionBuildTicket ticket,
    std::uint64_t token) noexcept {
    std::shared_ptr<PlanBuildRecord> releasedReservation;
    auto lock = LockPlanBuildMutex();
    const auto found = _planBuilds.find(ticket.RequestGeneration);
    if (found == _planBuilds.end() || token == 0) return;
    auto& record = found->second;
    if (record->ReservationToken != token ||
        record->Ticket.BasePlanGeneration != ticket.BasePlanGeneration ||
        record->Ticket.BaseVersion != ticket.BaseVersion ||
        record->SlotIndex >= _boundaryPublicationCapacity) {
        return;
    }
    auto& slot = _boundaryPublications[record->SlotIndex];
    if (slot.Record != record ||
        slot.Current.load(std::memory_order_acquire) !=
            BoundaryPublicationSlot::State::Reserved) {
        return;
    }
    releasedReservation = record;
    slot.Record.reset();
    slot.Ticket = {};
    slot.CancelRequested.store(false, std::memory_order_relaxed);
    slot.Current.store(
        BoundaryPublicationSlot::State::Empty,
        std::memory_order_release);
    record->ReservationToken = 0;
    record->SlotIndex = std::numeric_limits<std::size_t>::max();
}

bool Scheduler::CanQueuePublication() const noexcept {
    auto lock = LockPlanBuildMutex();
    if (_legacyPreparationClaimed || _coldStartupOwner) return false;
    bool hasEmpty = false;
    for (std::size_t index = 0;
         index < _boundaryPublicationCapacity;
         ++index) {
        const auto state = _boundaryPublications[index].Current.load(
            std::memory_order_acquire);
        if (state == BoundaryPublicationSlot::State::Reserved ||
            state == BoundaryPublicationSlot::State::Preparing) {
            return false;
        }
        hasEmpty = hasEmpty || state == BoundaryPublicationSlot::State::Empty;
    }
    return hasEmpty;
}

void Scheduler::CancelBuild(ExecutionBuildTicket ticket) noexcept {
    std::shared_ptr<ActiveExecutionSet> rejectedCandidate;
    std::shared_ptr<const RuntimePlanSnapshot> rejectedPlan;
    std::shared_ptr<const PublicationActivePlan> rejectedBaseline;
    std::shared_ptr<PlanBuildRecord> releasedReservation;
    bool finalizeSlotCancellation = false;
    BuildJob rejectedJob;
    {
        auto lock = LockPlanBuildMutex();
        const auto found = _planBuilds.find(ticket.RequestGeneration);
        if (!ticket.IsValid() || found == _planBuilds.end() ||
            found->second->Ticket.BasePlanGeneration !=
                ticket.BasePlanGeneration ||
            found->second->Ticket.BaseVersion != ticket.BaseVersion) {
            return;
        }
        auto& record = found->second;
        if (record->State == ExecutionBuildState::Published ||
            record->State == ExecutionBuildState::Publishing ||
            record->State == ExecutionBuildState::Failed ||
            record->State == ExecutionBuildState::Cancelled ||
            record->State == ExecutionBuildState::Superseded) {
            return;
        }
        if (record->SlotIndex < _boundaryPublicationCapacity) {
            auto& slot = _boundaryPublications[record->SlotIndex];
            if (slot.Record != record) return;
            auto state = slot.Current.load(std::memory_order_acquire);
            if (state == BoundaryPublicationSlot::State::Reserved) {
                releasedReservation = record;
                slot.Record.reset();
                slot.Ticket = {};
                slot.Current.store(
                    BoundaryPublicationSlot::State::Empty,
                    std::memory_order_release);
                record->ReservationToken = 0;
                record->SlotIndex =
                    std::numeric_limits<std::size_t>::max();
                record->State = ExecutionBuildState::Cancelled;
                rejectedCandidate = std::move(record->Candidate);
                rejectedPlan = std::move(record->Plan);
                rejectedBaseline = std::move(record->BasePlan);
            } else if (state == BoundaryPublicationSlot::State::Queued ||
                       state == BoundaryPublicationSlot::State::Staged) {
                if (!slot.Current.compare_exchange_strong(
                        state,
                        BoundaryPublicationSlot::State::CancelledPendingFinalize,
                        std::memory_order_acq_rel,
                        std::memory_order_acquire)) {
                    return;
                }
                finalizeSlotCancellation = true;
            } else if (state == BoundaryPublicationSlot::State::Preparing) {
                slot.CancelRequested.store(true, std::memory_order_release);
            } else {
                return;
            }
        } else {
            const auto previousState = record->State;
            record->State = ExecutionBuildState::Cancelled;
            rejectedCandidate = std::move(record->Candidate);
            const auto queued = std::find_if(_buildQueue.begin(), _buildQueue.end(),
                [&](const auto& job) { return job.Record == record; });
            const bool wasQueued = queued != _buildQueue.end();
            if (wasQueued) {
                rejectedJob = std::move(*queued);
                _buildQueue.erase(queued);
            }
            if (previousState != ExecutionBuildState::Pending || wasQueued) {
                rejectedPlan = std::move(record->Plan);
                rejectedBaseline = std::move(record->BasePlan);
            }
        }
    }
    if (finalizeSlotCancellation && FinalizeBoundaryPublications(true)) {
        DrainRetiredPublications();
        return;
    }
}
} // namespace tye
