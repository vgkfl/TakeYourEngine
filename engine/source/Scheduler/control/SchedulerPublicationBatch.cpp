#include "SchedulerPrivate.hpp"

namespace tye {
Scheduler::BoundaryBatchPreparationResult
Scheduler::PrepareBoundaryPublicationBatch(
    bool claimLegacyPreparation, const char** busyReason, const ColdPreparationClaim* cold) noexcept {
    if (busyReason) *busyReason = "not-busy";
    const auto busy = [&](const char* reason) noexcept {
        if (busyReason) *busyReason = reason;
        return BoundaryBatchPreparationResult::Busy;
    };
    std::shared_ptr<ActiveExecutionSet> rejectedStagedExecution;
    std::shared_ptr<PublicationActivePlan> rejectedStagedPlan;
    std::array<std::shared_ptr<ActiveExecutionSet>, 64>
        rejectedPublicationCandidates{};
    std::array<std::shared_ptr<const RuntimePlanSnapshot>, 64>
        rejectedPublicationPlans{};
    std::array<std::shared_ptr<const PublicationActivePlan>, 64>
        rejectedPublicationBaselines{};
    std::array<std::shared_ptr<PlanBuildRecord>, 64>
        stagedPublicationRecords{};
    std::array<ExecutionBuildTicket, 64> stagedPublicationTickets{};
    std::array<std::size_t, 64> stagedPublicationOrderIdentity{};
    std::size_t stagedPublicationIdentityCount = 0;
    std::shared_ptr<ActiveExecutionSet> stagedExecutionIdentity;
    std::shared_ptr<PublicationActivePlan> stagedPlanIdentity;
    std::shared_ptr<ActiveExecutionSet> activeExecutionIdentity;
    std::shared_ptr<const PublicationActivePlan> activePlanIdentity;
    std::array<ExecutionPublicationHooks, 64> rejectedPublicationHooks{};
    std::array<bool, 64> rejectedPublicationSupersede{};
    std::size_t rejectedPublicationCount = 0;
    const auto releaseRejectedPublications = [&]() noexcept {
        for (std::size_t index = 0; index < rejectedPublicationCount; ++index) {
            if (rejectedPublicationSupersede[index]) {
                SupersedePublication(rejectedPublicationHooks[index]);
            } else if (rejectedPublicationHooks[index].Cancel != nullptr) {
                CancelPublication(rejectedPublicationHooks[index]);
            }
            rejectedPublicationHooks[index] = {};
            rejectedPublicationSupersede[index] = false;
            rejectedPublicationCandidates[index].reset();
            rejectedPublicationPlans[index].reset();
            rejectedPublicationBaselines[index].reset();
        }
        rejectedPublicationCount = 0;
    };
    auto lock = LockPlanBuildMutex(true);
    if (!lock.owns_lock() && cold) {
        if (const auto hook = ColdStartupPrepareHook.load(std::memory_order_acquire))
            hook(scheduler_test::ColdStartupPreparePhase::LockContended, "lock-contended-pending");
        // Only the cold caller may wait. This bounds initial lock acquisition,
        // not publication, cancellation callbacks or physical retirement.
        while (!lock.owns_lock() && std::chrono::steady_clock::now() < cold->Deadline) {
            std::this_thread::sleep_until(std::min(cold->Deadline,
                std::chrono::steady_clock::now() + std::chrono::milliseconds(1)));
            if (std::chrono::steady_clock::now() >= cold->Deadline) break;
            lock = LockPlanBuildMutex(true);
        }
        if (!lock.owns_lock()) return busy("cold-lock-timeout");
    }
    if (!lock.owns_lock()) {
        bool pending = false;
        for (std::size_t index = 0;
             index < _boundaryPublicationCapacity;
             ++index) {
            const auto state = _boundaryPublications[index].Current.load(
                std::memory_order_acquire);
            pending = pending ||
                state == BoundaryPublicationSlot::State::Preparing ||
                state == BoundaryPublicationSlot::State::Queued;
        }
        if (pending) {
            return busy("lock-contended-pending");
        }
        return claimLegacyPreparation
                   ? busy("lock-contended-legacy")
                   : BoundaryBatchPreparationResult::None;
    }
    if (cold) {
        if (!cold->Owner || _coldStartupOwner != cold->Owner)
            return busy("cold-owner-changed");
        if (_buildStopping || _activeBuilds || _preparingBuilds || !_buildQueue.empty())
            return busy("cold-build-state-changed");
        const auto found = _planBuilds.find(cold->Ticket.RequestGeneration);
        if (found == _planBuilds.end()) return busy("cold-ticket-stale");
        const auto& record = found->second;
        const auto sameTicket = [&](const ExecutionBuildTicket& actual) {
            return actual.RequestGeneration == cold->Ticket.RequestGeneration &&
                actual.BasePlanGeneration == cold->Ticket.BasePlanGeneration && actual.BaseVersion == cold->Ticket.BaseVersion;
        };
        if (!sameTicket(record->Ticket)) return busy("cold-ticket-stale");
        if (record->State != ExecutionBuildState::Queued || record->SlotIndex >= _boundaryPublicationCapacity)
            return busy("cold-ticket-not-queued");
        const auto& slot = _boundaryPublications[record->SlotIndex];
        if (slot.Record != record || !sameTicket(slot.Ticket)) return busy("cold-slot-changed");
        if (slot.Current.load(std::memory_order_acquire) != BoundaryPublicationSlot::State::Queued ||
            slot.CancelRequested.load(std::memory_order_acquire)) return busy("cold-ticket-cancelled");
    }

    const auto discardQueuedSlot = [&](std::size_t index,
                                        const Error& failure,
                                        ExecutionBuildState terminal) {
        if (rejectedPublicationCount >= rejectedPublicationCandidates.size()) {
            return false;
        }
        auto& slot = _boundaryPublications[index];
        if (slot.Record == nullptr ||
            slot.Current.load(std::memory_order_acquire) !=
                BoundaryPublicationSlot::State::Queued) {
            return false;
        }
        auto record = slot.Record;
        record->Failure = failure;
        record->State = terminal;
        record->ReservationToken = 0;
        record->SlotIndex = std::numeric_limits<std::size_t>::max();
        rejectedPublicationCandidates[rejectedPublicationCount] =
            std::move(slot.Candidate);
        rejectedPublicationPlans[rejectedPublicationCount] =
            std::move(slot.Plan);
        rejectedPublicationBaselines[rejectedPublicationCount] =
            std::move(record->BasePlan);
        rejectedPublicationHooks[rejectedPublicationCount] =
            std::move(slot.Hooks);
        rejectedPublicationSupersede[rejectedPublicationCount] =
            terminal == ExecutionBuildState::Superseded;
        ++rejectedPublicationCount;
        slot.Record.reset();
        slot.Ticket = {};
        slot.CancelRequested.store(false, std::memory_order_relaxed);
        slot.Current.store(
            BoundaryPublicationSlot::State::Empty,
            std::memory_order_release);
        return true;
    };

    try {
        _stagedPublicationOrder.clear();
        std::size_t unitCapacity =
            _activePlan == nullptr ? 0 : _activePlan->Units.size();
        std::size_t relationCapacity =
            _activePlan == nullptr ? 0 : _activePlan->Relations.size();
        std::size_t partitionCapacity =
            _activeExecution == nullptr ? 0 : _activeExecution->Partitions.size();
        bool preparing = false;
        std::array<std::size_t, 64> queuedOrder{};
        std::size_t queuedCount = 0;
        const auto addCapacity = [](std::size_t& capacity,
                                    std::size_t additional) {
            if (additional >
                std::numeric_limits<std::size_t>::max() - capacity) {
                throw std::length_error(
                    "Scheduler publication batch capacity overflow.");
            }
            capacity += additional;
        };
        for (std::size_t index = 0;
             index < _boundaryPublicationCapacity;
             ++index) {
            auto& slot = _boundaryPublications[index];
            const auto state = slot.Current.load(std::memory_order_acquire);
            preparing = preparing ||
                state == BoundaryPublicationSlot::State::Preparing;
            if (state != BoundaryPublicationSlot::State::Queued) continue;
            if (_graphGeneration == std::numeric_limits<std::uint64_t>::max()) {
                static_cast<void>(discardQueuedSlot(index,
                    Error{"scheduler.graph_identity_exhausted", "Graph generations are exhausted."},
                    ExecutionBuildState::Failed));
                continue;
            }
            const bool closureStale =
                slot.Record != nullptr && slot.Record->Closure.IsValid() &&
                !slot.Record->Closure.MatchesBaseline(
                    RegistryPlanViewLocked());
            if (slot.Record == nullptr || slot.Candidate == nullptr ||
                slot.Plan == nullptr || !slot.Record->Closure.IsValid() ||
                closureStale) {
                const Error failure = closureStale
                                           ? Error{
                                                 "scheduler.publication_closure_stale",
                                                 "The staged publication closure no longer matches its active baseline."}
                                           : Error{
                                                 "scheduler.publication_merge_invalid",
                                                 "The staged publication slot does not contain a complete publication payload."};
                const auto terminal = closureStale
                                          ? ExecutionBuildState::Superseded
                                          : ExecutionBuildState::Failed;
                static_cast<void>(discardQueuedSlot(index, failure, terminal));
                continue;
            }
            if (queuedCount >= queuedOrder.size()) {
                throw std::length_error(
                    "Scheduler publication queue exceeds its fixed capacity.");
            }
            queuedOrder[queuedCount++] = index;
        }
        if (rejectedPublicationCount != 0) {
            // Do not mix a stale-slot cleanup with a new batch proof.  Release
            // the failed payloads first; remaining queued candidates are
            // reconsidered against the current registry on the next pass.
            _stagedPublicationOrder.clear();
            lock.unlock();
            releaseRejectedPublications();
            TrimPlanBuildHistory(BuildHistoryLimit());
            return busy("rejected-cleanup");
        }
        if (queuedCount == 0) {
            if (preparing) {
                return busy("preparing");
            }
            if (claimLegacyPreparation) {
                _legacyPreparationClaimed = true;
            }
            return BoundaryBatchPreparationResult::None;
        }
        std::sort(
            queuedOrder.begin(),
            queuedOrder.begin() + queuedCount,
            [&](std::size_t left, std::size_t right) {
                return _boundaryPublications[left].Record->Closure.Id <
                       _boundaryPublications[right].Record->Closure.Id;
            });

        // Select a deterministic maximal compatible subset.  A single
        // ReservationBusy result must not strand unrelated candidates behind
        // a pair whose merged partition is coupled.  The selected subset is
        // proven incrementally, so every staged batch has a fresh partition
        // proof while conflicting candidates remain queued for a later epoch.
        for (std::size_t queuedIndex = 0;
             queuedIndex < queuedCount;
             ++queuedIndex) {
            const auto candidateIndex = queuedOrder[queuedIndex];
            bool reconsider = true;
            while (reconsider) {
                reconsider = false;
                std::array<PublicationCandidateView, 64> candidateViews{};
                std::size_t candidateCount = 0;
                for (const auto selectedIndex : _stagedPublicationOrder) {
                    const auto& selected = _boundaryPublications[selectedIndex];
                    candidateViews[candidateCount++] = PublicationCandidateView{
                        &selected.Record->Closure,
                        selected.Plan.get(),
                        selected.Candidate.get(),
                    };
                }
                auto& candidate = _boundaryPublications[candidateIndex];
                if (candidate.Record == nullptr ||
                    candidate.Plan == nullptr || candidate.Candidate == nullptr ||
                    candidate.Current.load(std::memory_order_acquire) !=
                        BoundaryPublicationSlot::State::Queued) {
                    continue;
                }
                candidateViews[candidateCount++] = PublicationCandidateView{
                    &candidate.Record->Closure,
                    candidate.Plan.get(),
                    candidate.Candidate.get(),
                };
                PublicationMergeClassification classification;
                const auto proof = ProveMergedPublication(
                    RegistryPlanViewLocked(),
                    _registryActiveExecution.get(),
                    std::span(candidateViews.data(), candidateCount),
                    RuntimePlanPartitionerConfig{
                        _config.AccessPolicy,
                        Executor::TyeExecutionContractVersion,
                        _config.Mode,
                    },
                    &classification);
                if (proof) {
                    _stagedPublicationOrder.push_back(candidateIndex);
                    addCapacity(unitCapacity, candidate.Plan->Units().size());
                    addCapacity(relationCapacity, candidate.Plan->Relations().size());
                    addCapacity(
                        partitionCapacity,
                        candidate.Candidate->Partitions.size());
                    continue;
                }

                if (classification.Kind == PublicationMergeKind::ReservationBusy) {
                    // This candidate conflicts with an already selected
                    // closure.  Leave it queued; later candidates are still
                    // considered against the compatible subset.
                    continue;
                }

                if (classification.Kind == PublicationMergeKind::ClosureStale &&
                    classification.StaleClosure != nullptr) {
                    std::size_t staleIndex =
                        std::numeric_limits<std::size_t>::max();
                    for (const auto selectedIndex : _stagedPublicationOrder) {
                        const auto& selected = _boundaryPublications[selectedIndex];
                        if (selected.Record != nullptr &&
                            &selected.Record->Closure ==
                                classification.StaleClosure) {
                            staleIndex = selectedIndex;
                            break;
                        }
                    }
                    if (staleIndex == std::numeric_limits<std::size_t>::max() &&
                        &candidate.Record->Closure == classification.StaleClosure) {
                        staleIndex = candidateIndex;
                    }
                    if (staleIndex != std::numeric_limits<std::size_t>::max() &&
                        discardQueuedSlot(
                            staleIndex,
                            proof.GetError(),
                            ExecutionBuildState::Superseded)) {
                        _stagedPublicationOrder.erase(
                            std::remove(
                                _stagedPublicationOrder.begin(),
                                _stagedPublicationOrder.end(),
                                staleIndex),
                            _stagedPublicationOrder.end());
                        // If a previously selected closure was stale, retry
                        // this candidate against the reduced subset.
                        reconsider = staleIndex != candidateIndex;
                        continue;
                    }
                }

                // PartitionUnproven and all other proof failures are terminal
                // for this candidate, but never for unrelated queued work.
                if (discardQueuedSlot(
                        candidateIndex,
                        proof.GetError(),
                        ExecutionBuildState::Failed)) {
                    // The candidate is terminally failed; unrelated queued
                    // candidates remain eligible for this batch.
                }
            }
        }

        if (_stagedPublicationOrder.empty()) {
            lock.unlock();
            releaseRejectedPublications();
            TrimPlanBuildHistory(BuildHistoryLimit());
            return (preparing || queuedCount != 0)
                       ? busy("merge-unselected")
                       : BoundaryBatchPreparationResult::Failed;
        }

        for (const auto index : _stagedPublicationOrder) {
            stagedPublicationRecords[index] =
                _boundaryPublications[index].Record;
            stagedPublicationTickets[index] =
                _boundaryPublications[index].Ticket;
        }

        // Constant-size identity shells only: growing publication storage is
        // constructed after Graph admission and the unlocked-window recheck.
        activeExecutionIdentity = _activeExecution;
        activePlanIdentity = _activePlan;
        const auto publicationRevision = _publicationRevision.load(std::memory_order_acquire);
        auto executionStorage = std::make_shared<BudgetOwnedValue<ActiveExecutionSet>>();
        _stagedExecution = std::shared_ptr<ActiveExecutionSet>(
            executionStorage, &executionStorage->Value);
        _stagedExecution->Mode = _config.Mode;
        if (_activeExecution != nullptr)
            _stagedExecution->PlanGeneration = _activeExecution->PlanGeneration;
        _stagedPlan = std::make_shared<PublicationActivePlan>();
        if (_activePlan != nullptr) {
            _stagedPlan->Generation = _activePlan->Generation;
            _stagedPlan->Version = _activePlan->Version;
        }
        stagedExecutionIdentity = _stagedExecution;
        stagedPlanIdentity = _stagedPlan;
        stagedPublicationIdentityCount = _stagedPublicationOrder.size();
        std::copy(
            _stagedPublicationOrder.begin(),
            _stagedPublicationOrder.end(),
            stagedPublicationOrderIdentity.begin());

        if (_budget != nullptr) {
            auto estimated = EstimateActivePublicationBytes(
                unitCapacity, relationCapacity, partitionCapacity, _config.Mode);
            std::optional<Error> budgetFailure;
            std::shared_ptr<BudgetReservation> activeBudget;
            if (!estimated) {
                budgetFailure = estimated.GetError();
            } else {
                std::uint64_t stagedGeneration = _stagedPlan->Generation;
                for (const auto index : _stagedPublicationOrder) {
                    const auto& slot = _boundaryPublications[index];
                    if (slot.Plan != nullptr) {
                        stagedGeneration = std::max(
                            stagedGeneration, slot.Plan->Generation());
                    }
                }
                const BudgetReservationRequest request{
                    BudgetSubsystem::Graph,
                    BudgetAdmissionCategory::Ordinary,
                    BudgetValueKind::Estimated,
                    estimated.Value(),
                    _budget->Config().GraphEstimateVersion,
                    BudgetScopeOwner{
                        MakeTypeId("tye.scheduler.active_publication"),
                        stagedGeneration,
                        _publicationRevision.load(std::memory_order_acquire),
                    },
                    0,
                    stagedGeneration,
                };
                lock.unlock();
                auto reserved = _budget->Reserve(request);
                if (!reserved) {
                    budgetFailure = reserved.GetError();
                } else {
                    try {
                        auto token = std::move(reserved).Value();
                        auto committed = token.Commit();
                        if (!committed) {
                            budgetFailure = committed.GetError();
                        } else {
                            activeBudget =
                                std::make_shared<BudgetReservation>(
                                    std::move(token));
                        }
                    } catch (...) {
                        budgetFailure = Error{
                            "scheduler.graph_budget_token_allocation_failed",
                            "Scheduler could not retain the active publication budget token."};
                    }
                }
                lock = LockPlanBuildMutex();

                bool batchIdentityChanged =
                    _activeExecution != activeExecutionIdentity ||
                    _activePlan != activePlanIdentity ||
                    _publicationRevision.load(std::memory_order_acquire) != publicationRevision ||
                    _stagedExecution != stagedExecutionIdentity ||
                    _stagedPlan != stagedPlanIdentity ||
                    _stagedPublicationOrder.size() !=
                        stagedPublicationIdentityCount;
                for (std::size_t position = 0;
                     position < stagedPublicationIdentityCount;
                     ++position) {
                    const auto index =
                        stagedPublicationOrderIdentity[position];
                    const auto& slot = _boundaryPublications[index];
                    const auto& ticket = stagedPublicationTickets[index];
                    batchIdentityChanged = batchIdentityChanged ||
                        (position < _stagedPublicationOrder.size() &&
                         _stagedPublicationOrder[position] != index) ||
                        slot.Current.load(std::memory_order_acquire) !=
                            BoundaryPublicationSlot::State::Queued ||
                        slot.Record != stagedPublicationRecords[index] ||
                        slot.Ticket.RequestGeneration !=
                            ticket.RequestGeneration ||
                        slot.Ticket.BasePlanGeneration !=
                            ticket.BasePlanGeneration ||
                        slot.Ticket.BaseVersion != ticket.BaseVersion;
                }
                if (batchIdentityChanged) {
                    if (_stagedExecution == stagedExecutionIdentity) {
                        rejectedStagedExecution = std::move(_stagedExecution);
                    }
                    if (_stagedPlan == stagedPlanIdentity) {
                        rejectedStagedPlan = std::move(_stagedPlan);
                    }
                    const bool stillOwnsOrder =
                        _stagedPublicationOrder.size() ==
                            stagedPublicationIdentityCount &&
                        std::equal(
                            _stagedPublicationOrder.begin(),
                            _stagedPublicationOrder.end(),
                            stagedPublicationOrderIdentity.begin());
                    if (stillOwnsOrder) {
                        _stagedPublicationOrder.clear();
                    }
                    lock.unlock();
                    activeBudget.reset();
                    // Rejected slots already left the registry. Even when a
                    // different candidate invalidates this batch, their owner
                    // notifications must be delivered outside the mutex.
                    releaseRejectedPublications();
                    return busy("budget-window-identity-changed");
                }
            }
            if (budgetFailure.has_value()) {
                for (const auto index : _stagedPublicationOrder) {
                    static_cast<void>(discardQueuedSlot(
                        index,
                        *budgetFailure,
                        ExecutionBuildState::Failed));
                }
                rejectedStagedExecution = std::move(_stagedExecution);
                rejectedStagedPlan = std::move(_stagedPlan);
                _stagedPublicationOrder.clear();
                lock.unlock();
                releaseRejectedPublications();
                TrimPlanBuildHistory(BuildHistoryLimit());
                return BoundaryBatchPreparationResult::Failed;
            }
            executionStorage->Budget = activeBudget;
            _stagedPlan->Budget = std::move(activeBudget);
        }

        const auto storageHook = PublicationStorageHookForTesting.load(std::memory_order_acquire);
        if (storageHook != nullptr) storageHook();
        _stagedExecution->Partitions.reserve(partitionCapacity);
        if (_activeExecution != nullptr) _stagedExecution->Partitions = _activeExecution->Partitions;
        std::vector<std::shared_ptr<CompiledExecutionPartition>> alternatives;
        std::vector<std::uint64_t> members;
        if (_config.Mode == ExecutionMode::StrictStable) {
            alternatives.reserve(partitionCapacity);
            members.reserve(partitionCapacity);
            alternatives.insert(alternatives.end(), _stagedExecution->Partitions.begin(), _stagedExecution->Partitions.end());
            for (const auto index : _stagedPublicationOrder) {
                const auto& slot = _boundaryPublications[index];
                members.clear();
                for (const auto& part : slot.Record->Closure.CandidatePartitions) members.push_back(part.Id.Value);
                std::sort(members.begin(), members.end());
                for (const auto& partition : slot.Candidate->Partitions) {
                    if (std::binary_search(members.begin(), members.end(), partition->Id().Value)) {
                        alternatives.push_back(partition);
                    }
                }
            }
        }
        auto preparedOrder = _executor.PreparePublicationOrder(*_stagedExecution, std::move(alternatives));
        if (!preparedOrder) {
            for (const auto index : _stagedPublicationOrder)
                static_cast<void>(discardQueuedSlot(index, preparedOrder.GetError(), ExecutionBuildState::Failed));
            rejectedStagedExecution = std::move(_stagedExecution);
            rejectedStagedPlan = std::move(_stagedPlan);
            _stagedPublicationOrder.clear();
            lock.unlock();
            releaseRejectedPublications();
            TrimPlanBuildHistory(BuildHistoryLimit());
            return BoundaryBatchPreparationResult::Failed;
        }
        if (_config.Mode == ExecutionMode::StrictStable) {
            for (const auto index : _stagedPublicationOrder) {
                if (index >= 64) throw std::runtime_error("Strict publication mask exceeds the bounded batch capacity.");
                const auto& slot = _boundaryPublications[index];
                const auto mask = std::uint64_t{1} << index;
                members.clear();
                for (const auto& part : slot.Record->Closure.ActivePartitions) members.push_back(part.Id.Value);
                std::sort(members.begin(), members.end());
                for (const auto& part : _stagedExecution->Partitions) {
                    if (std::binary_search(members.begin(), members.end(), part->Id().Value) &&
                        !_executor.PreparePublicationChoice(*_stagedExecution, part.get(), mask, false))
                        throw std::runtime_error("Strict removal mapping is incomplete.");
                }
                members.clear();
                for (const auto& part : slot.Record->Closure.CandidatePartitions) members.push_back(part.Id.Value);
                std::sort(members.begin(), members.end());
                for (const auto& part : slot.Candidate->Partitions) {
                    if (std::binary_search(members.begin(), members.end(), part->Id().Value) &&
                        !_executor.PreparePublicationChoice(*_stagedExecution, part.get(), mask, true))
                        throw std::runtime_error("Strict addition mapping is incomplete.");
                }
            }
        }
        _stagedPlan->Units.reserve(unitCapacity);
        _stagedPlan->Relations.reserve(relationCapacity);
        _stagedPlan->Partitions.reserve(partitionCapacity);
        if (_activePlan != nullptr) {
            // Preserve the newly admitted owner; never copy the old Budget.
            _stagedPlan->Units = _activePlan->Units;
            _stagedPlan->Relations = _activePlan->Relations;
            _stagedPlan->Partitions = _activePlan->Partitions;
        }

        for (const auto index : _stagedPublicationOrder) {
            auto& slot = _boundaryPublications[index];
            auto retiredStorage = std::make_shared<BudgetOwnedValue<ActiveExecutionSet>>();
            retiredStorage->Budget = _registryActivePlan ? _registryActivePlan->Budget : nullptr;
            slot.RetiredExecution = std::shared_ptr<ActiveExecutionSet>(
                retiredStorage, &retiredStorage->Value);
            slot.RetiredExecution->ExecutionIdentity =
                _activeExecution == nullptr
                    ? 0
                    : _activeExecution->ExecutionIdentity;
            slot.RetiredExecution->PlanGeneration =
                _activeExecution == nullptr
                    ? 0
                    : _activeExecution->PlanGeneration;
            slot.RetiredExecution->DiagnosticExecutionIdentity.store(
                _activeExecution ? _activeExecution->DiagnosticExecutionIdentity.load(std::memory_order_acquire) : 0,
                std::memory_order_release);
            if (_activeExecution != nullptr) {
                for (const auto& partition : _activeExecution->Partitions) {
                    if (partition == nullptr) continue;
                    const auto found = std::find_if(
                        slot.Record->Closure.ActivePartitions.begin(),
                        slot.Record->Closure.ActivePartitions.end(),
                        [&](const auto& state) {
                            return state.Id == partition->Id();
                        });
                    if (found != slot.Record->Closure.ActivePartitions.end()) {
                        slot.RetiredExecution->Partitions.push_back(partition);
                    }
                }
            }
            slot.RetiredPlan = _registryActivePlan;
            // Control-plane preparation captures the WHOLE old execution as
            // values; retirement ownership itself remains closure-local.
            // Reuse admitted per-slot partition scratch; no boundary capture.
            slot.Record->RetiredCompiledDiagnostic = _activeExecution
                ? _executor.CaptureCompiledDiagnostics(*_activeExecution, slot.RetiredExecution->Partitions)
                : CompiledDiagnosticCollectionView{};
        }
        // The registry mutex excludes QueuePublication and CancelBuild here.
        // Publish the complete, allocation-free batch only after every slot
        // and standby container has been prepared successfully.
        for (const auto index : _stagedPublicationOrder) {
            auto& slot = _boundaryPublications[index];
            if (slot.Current.load(std::memory_order_acquire) !=
                    BoundaryPublicationSlot::State::Queued ||
                slot.Record == nullptr || slot.Candidate == nullptr ||
                slot.Plan == nullptr) {
                rejectedStagedExecution = std::move(_stagedExecution);
                rejectedStagedPlan = std::move(_stagedPlan);
                _stagedPublicationOrder.clear();
                lock.unlock();
                releaseRejectedPublications();
                return BoundaryBatchPreparationResult::Failed;
            }
        }
        for (const auto index : _stagedPublicationOrder) {
            _boundaryPublications[index].Current.store(
                BoundaryPublicationSlot::State::Staged,
                std::memory_order_release);
        }
        // Stale candidates may have been superseded while selecting the
        // compatible subset.  Deliver their owner callback only after the
        // registry mutex is released; the surviving subset can still publish
        // in this boundary.
        lock.unlock();
        releaseRejectedPublications();
        TrimPlanBuildHistory(BuildHistoryLimit());
        return BoundaryBatchPreparationResult::Staged;
    } catch (...) {
        rejectedStagedExecution = std::move(_stagedExecution);
        rejectedStagedPlan = std::move(_stagedPlan);
        _stagedPublicationOrder.clear();
        lock.unlock();
        releaseRejectedPublications();
        TrimPlanBuildHistory(BuildHistoryLimit());
        return BoundaryBatchPreparationResult::Failed;
    }
}
} // namespace tye
