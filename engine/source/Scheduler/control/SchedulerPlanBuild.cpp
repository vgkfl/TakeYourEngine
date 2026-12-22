#include "SchedulerPrivate.hpp"

namespace tye {
void Scheduler::CancelPublication(
    const ExecutionPublicationHooks& hooks) noexcept {
    const auto deliveryHook = PublicationCancelDeliveryHookForTesting.load(
        std::memory_order_acquire);
    if (deliveryHook != nullptr && !deliveryHook(hooks.Context)) {
        return;
    }
    if (hooks.Cancel != nullptr) {
        hooks.Cancel(hooks.Context);
    }
}

void Scheduler::SupersedePublication(
    const ExecutionPublicationHooks& hooks) noexcept {
    // A stale closure is not an explicit cancellation.  Give the owner a
    // chance to rebase its public transaction; older/internal callers that
    // do not provide the optional hook retain the historical cancel cleanup.
    if (hooks.Supersede != nullptr) {
        hooks.Supersede(hooks.Context);
        return;
    }
    CancelPublication(hooks);
}

void Scheduler::DeferPlanCleanup(
    const std::shared_ptr<PlanBuildRecord>& record,
    bool cancel,
    bool supersede) noexcept {
    if (record == nullptr) return;
    record->DeferredCleanup = true;
    record->DeferredCancel = record->DeferredCancel || cancel;
    record->DeferredSupersede =
        record->DeferredSupersede || supersede;
}

std::shared_ptr<Scheduler::PlanBuildRecord>
Scheduler::ExtractPlanBuildHistoryLocked(std::size_t limit) noexcept {
    if (_planBuilds.size() <= limit) return {};
    const auto expired = std::find_if(
        _planBuilds.begin(), _planBuilds.end(), [&](const auto& entry) {
            const auto& candidate = entry.second;
            return candidate->ReservationToken == 0 &&
                   candidate->SlotIndex ==
                       std::numeric_limits<std::size_t>::max() &&
                   !candidate->DeferredCleanup &&
                   !candidate->CleanupClaimed &&
                   candidate->State != ExecutionBuildState::Pending &&
                   candidate->State != ExecutionBuildState::Ready &&
                   candidate->State != ExecutionBuildState::Queued &&
                   candidate->State != ExecutionBuildState::Publishing;
        });
    if (expired == _planBuilds.end()) return {};
    auto record = std::move(expired->second);
    _planBuilds.erase(expired);
    return record;
}

void Scheduler::TrimPlanBuildHistory(std::size_t limit) noexcept {
    while (true) {
        std::shared_ptr<PlanBuildRecord> expired;
        {
            auto lock = LockPlanBuildMutex();
            expired = ExtractPlanBuildHistoryLocked(limit);
        }
        if (expired == nullptr) return;
        expired.reset();
    }
}

Result<void> Scheduler::AdmitBuild(const void* owner) {
    auto lock = LockPlanBuildMutex();
    if (_coldStartupOwner != owner) return Result<void>::Failure(
        "scheduler.cold_startup_busy", "Cold startup owns Scheduler preparation.");
    if (_buildStopping) return Result<void>::Failure(
        "scheduler.build_admission_closed", "Scheduler is clearing its build queue.");
    const auto pending = _buildQueue.size() + _preparingBuilds;
    if (pending >= _config.MaxQueuedBuilds || SaturateBuildAdmission.exchange(false, std::memory_order_acq_rel)) return Result<void>::Failure(
        "scheduler.build_queue_saturated",
        "Scheduler build queue saturated: limit=" + std::to_string(_config.MaxQueuedBuilds) +
        ", observed=" + std::to_string(pending + 1));
    try {
        // These bounded Scheduler workers may wait on Executor compilation.
        // Running them inside WorkerArena would allow pool-to-pool self waits.
        while (_planBuildWorkers.size() < _config.MaxConcurrentBuilds) {
            if (FailBuildWorkerStart.exchange(false, std::memory_order_acq_rel))
                throw std::runtime_error("Injected Scheduler worker start failure.");
            _planBuildWorkers.emplace_back([this] { BuildWorkerLoop(); });
        }
    } catch (...) {
        return Result<void>::Failure("scheduler.plan_worker_start_failed",
            "Scheduler could not start its bounded build workers.");
    }
    ++_preparingBuilds;
    _peakPendingBuilds = std::max(_peakPendingBuilds, pending + 1);
    return Result<void>::Success();
}

void Scheduler::BuildWorkerLoop() noexcept {
    for (;;) {
        BuildJob job;
        {
            auto lock = LockPlanBuildMutex();
            if (const auto hook = BuildWorkerPhaseHook.load(std::memory_order_acquire))
                hook(scheduler_test::BuildWorkerPhase::BeforeWaitLocked);
            _buildCondition.wait(lock, [&] { return _buildStopping || !_buildQueue.empty(); });
            if (_buildQueue.empty()) {
                if (_buildStopping) return;
                continue;
            }
            job = std::move(_buildQueue.front());
            _buildQueue.erase(_buildQueue.begin());
            ++_activeBuilds;
            _peakActiveBuilds = std::max(_peakActiveBuilds, _activeBuilds);
        }
        if (const auto hook = BuildStartedHook.load(std::memory_order_acquire)) hook();
        BuildPlanCandidate(std::move(job.Record), std::move(job.Reusable));
        {
            auto lock = LockPlanBuildMutex();
            --_activeBuilds;
            _buildCondition.notify_all();
        }
        if (const auto hook = BuildWorkerPhaseHook.load(std::memory_order_acquire))
            hook(scheduler_test::BuildWorkerPhase::AfterDrain);
    }
}

Result<ExecutionBuildTicket> Scheduler::SubmitPlan(
    std::shared_ptr<const RuntimePlanSnapshot> plan) {
    return SubmitPlanForOwner(std::move(plan), nullptr);
}

Result<ExecutionBuildTicket> Scheduler::SubmitPlanForOwner(
    std::shared_ptr<const RuntimePlanSnapshot> plan, const void* owner) {
    if (plan == nullptr || plan->Generation() == 0 ||
        !plan->Version().IsValid() || plan->Units().empty()) {
        return Result<ExecutionBuildTicket>::Failure(
            "scheduler.invalid_runtime_plan",
            "SubmitPlan requires a non-empty immutable RuntimePlanSnapshot with valid generation and input version.");
    }

    auto admitted = AdmitBuild(owner);
    if (!admitted) return Result<ExecutionBuildTicket>::Failure(admitted.GetError());
    const auto releaseAdmission = [](Scheduler* self) noexcept {
        auto lock = self->LockPlanBuildMutex();
        --self->_preparingBuilds;
        self->_buildCondition.notify_all();
    };
    std::unique_ptr<Scheduler, decltype(releaseAdmission)> admissionGuard(this, releaseAdmission);

    if (owner != nullptr) {
        try {
            std::shared_ptr<const PublicationActivePlan> baseline;
            {
                baseline = CapturePublicationRegistry().Plan;
            }
            if (baseline) {
                RuntimePlanSnapshotBuilder composed;
                for (const auto& unit : plan->Units()) {
                    auto added = composed.AddUnit(unit);
                    if (!added) return Result<ExecutionBuildTicket>::Failure(added.GetError());
                }
                for (const auto& unit : baseline->Units) {
                    if (std::none_of(plan->Units().begin(), plan->Units().end(),
                            [&](const auto& candidate) { return candidate->Id() == unit->Id(); })) {
                        auto added = composed.AddUnit(unit);
                        if (!added) return Result<ExecutionBuildTicket>::Failure(added.GetError());
                    }
                }
                for (const auto& relation : plan->Relations()) {
                    auto added = composed.AddRelation(relation);
                    if (!added) return Result<ExecutionBuildTicket>::Failure(added.GetError());
                }
                for (const auto& relation : baseline->Relations) {
                    auto added = composed.AddRelation(relation);
                    if (!added) return Result<ExecutionBuildTicket>::Failure(added.GetError());
                }
                auto built = composed.Finish(plan->Generation(), plan->Version());
                if (!built) return Result<ExecutionBuildTicket>::Failure(built.GetError());
                plan = std::move(built).Value();
            }
        } catch (...) {
            return Result<ExecutionBuildTicket>::Failure("scheduler.cold_startup_composition_failed",
                "Cold startup could not retain the external plan units and relations.");
        }
    }

    std::shared_ptr<BudgetReservation> buildBudget;
    if (_budget != nullptr) {
        auto estimated = EstimatePlanBuildBytes(*plan);
        if (!estimated) {
            return Result<ExecutionBuildTicket>::Failure(estimated.GetError());
        }
        auto reserved = _budget->Reserve(BudgetReservationRequest{
            BudgetSubsystem::Graph,
            BudgetAdmissionCategory::Ordinary,
            BudgetValueKind::Estimated,
            estimated.Value(),
            _budget->Config().GraphEstimateVersion,
            BudgetScopeOwner{
                MakeTypeId("tye.scheduler.plan_build"),
                plan->Generation(),
                plan->Version().CodeRevision,
            },
            0,
            plan->Generation(),
        });
        if (!reserved) {
            return Result<ExecutionBuildTicket>::Failure(reserved.GetError());
        }
        auto token = std::move(reserved).Value();
        auto committed = token.Commit();
        if (!committed) {
            return Result<ExecutionBuildTicket>::Failure(committed.GetError());
        }
        try {
            buildBudget = std::make_shared<BudgetReservation>(
                std::move(token));
        } catch (...) {
            return Result<ExecutionBuildTicket>::Failure(
                "scheduler.graph_budget_token_allocation_failed",
                "Scheduler could not retain the plan build budget token.");
        }
    }

    std::shared_ptr<const SchedulerPlanDiagnostic> diagnosticMirror;
    bool diagnosticMirrorIncomplete = false;
    auto diagnostic = CaptureSchedulerPlanDiagnostic(*plan, true);
    if (diagnostic) {
        try {
            diagnosticMirror = std::make_shared<const SchedulerPlanDiagnostic>(
                std::move(diagnostic).Value());
        } catch (...) {
            diagnosticMirrorIncomplete = true;
        }
    } else {
        diagnosticMirrorIncomplete = true;
    }

    std::shared_ptr<ActiveExecutionSet> reusable;
    std::shared_ptr<PlanBuildRecord> record;
    try {
        const auto registry = CapturePublicationRegistry();
        auto lock = LockPlanBuildMutex();
        bool registryBusy = false;
        for (std::size_t index = 0;
             index < _boundaryPublicationCapacity;
             ++index) {
            const auto publicationState =
                _boundaryPublications[index].Current.load(
                    std::memory_order_acquire);
            registryBusy = registryBusy ||
                publicationState == BoundaryPublicationSlot::State::Claimed ||
                publicationState ==
                    BoundaryPublicationSlot::State::PublishedPendingFinalize ||
                publicationState ==
                    BoundaryPublicationSlot::State::CancelledPendingFinalize;
        }
        if (registryBusy) {
            return Result<ExecutionBuildTicket>::Failure(
                "scheduler.publication_registry_busy",
                "The Scheduler publication registry mirror has not finalized the boundary result.");
        }
        const auto activeGeneration =
            registry.Plan == nullptr
                ? 0
                : registry.Plan->Generation;
        if (plan->Generation() <= _latestObservedPlanGeneration) {
            return Result<ExecutionBuildTicket>::Failure(
                "scheduler.plan_generation_not_newer",
                "A submitted RuntimePlanSnapshot must be newer than the latest observed plan.");
        }

        if (_buildStopping) {
            return Result<ExecutionBuildTicket>::Failure(
                "scheduler.build_admission_closed", "Scheduler is clearing its build queue.");
        }
        const auto requestIdentity = TakeIdentity(_nextBuildRequestGeneration);
        if (requestIdentity == 0) {
            return Result<ExecutionBuildTicket>::Failure(
                "scheduler.build_identity_exhausted", "Build ticket identities are exhausted.");
        }
        const ExecutionBuildTicket ticket{
            requestIdentity,
            activeGeneration,
            registry.Plan == nullptr
                ? ExecutionPlanVersion{}
                : registry.Plan->Version,
        };
        if (FailBuildRecordAllocation.exchange(false, std::memory_order_acq_rel)) throw std::bad_alloc{};
        record = std::make_shared<PlanBuildRecord>();
        record->Ticket = ticket;
        record->BasePlan = registry.Plan;
        record->Plan = std::move(plan);
        record->DiagnosticMirror = std::move(diagnosticMirror);
        record->DiagnosticMirrorIncomplete = diagnosticMirrorIncomplete;
        record->PlanGeneration = record->Plan->Generation();
        record->Budget = std::move(buildBudget);
        _planBuilds.emplace(ticket.RequestGeneration, record);
        reusable = registry.Execution;

        _buildQueue.push_back(BuildJob{record, std::move(reusable)});
        _latestObservedPlanGeneration = record->Plan->Generation();
        --_preparingBuilds;
        admissionGuard.release();
        _buildCondition.notify_one();
    } catch (const std::exception& exception) {
        std::shared_ptr<const RuntimePlanSnapshot> rejectedPlan;
        std::shared_ptr<const PublicationActivePlan> rejectedBaseline;
        if (record != nullptr) {
            {
                auto lock = LockPlanBuildMutex();
                record->State = ExecutionBuildState::Failed;
                record->Failure = Error{
                    "scheduler.plan_worker_start_failed", exception.what()};
                rejectedPlan = std::move(record->Plan);
                rejectedBaseline = std::move(record->BasePlan);
            }
        }
        TrimPlanBuildHistory(BuildHistoryLimit());
        return Result<ExecutionBuildTicket>::Failure(
            "scheduler.plan_worker_start_failed",
            "Scheduler could not start the background partition build.");
    }
    TrimPlanBuildHistory(BuildHistoryLimit());
    return Result<ExecutionBuildTicket>::Success(record->Ticket);
}

void Scheduler::BuildPlanCandidate(
    std::shared_ptr<PlanBuildRecord> record,
    std::shared_ptr<ActiveExecutionSet> reusable) noexcept {
    const auto fail = [&](Error error) {
        std::shared_ptr<const RuntimePlanSnapshot> rejectedPlan;
        std::shared_ptr<const PublicationActivePlan> rejectedBaseline;
        {
            auto lock = LockPlanBuildMutex();
            if (record->State == ExecutionBuildState::Pending) {
                record->Failure = std::move(error);
                record->State = ExecutionBuildState::Failed;
            }
            // Cancellation leaves an in-flight worker's inputs in place.
            // Its failure exit must release them without changing that state;
            // terminal diagnostic history must not retain executable payload.
            rejectedPlan = std::move(record->Plan);
            rejectedBaseline = std::move(record->BasePlan);
        }
    };
    const auto isPending = [&]() {
        auto lock = LockPlanBuildMutex();
        return record->State == ExecutionBuildState::Pending;
    };
    const auto abandonCancelledPlan = [&]() {
        std::shared_ptr<ActiveExecutionSet> rejectedCandidate;
        std::shared_ptr<const RuntimePlanSnapshot> rejectedPlan;
        std::shared_ptr<const PublicationActivePlan> rejectedBaseline;
        {
            auto lock = LockPlanBuildMutex();
            if (record->State != ExecutionBuildState::Pending) {
                rejectedCandidate = std::move(record->Candidate);
                rejectedPlan = std::move(record->Plan);
                rejectedBaseline = std::move(record->BasePlan);
            }
        }
    };

    try {
        if (!isPending()) {
            abandonCancelledPlan();
            return;
        }
        auto planned = RuntimePlanPartitioner::Build(
            *record->Plan,
            RuntimePlanPartitionerConfig{
                _config.AccessPolicy,
                Executor::TyeExecutionContractVersion,
                _config.Mode,
            });
        if (!planned) {
            fail(planned.GetError());
            return;
        }
        auto candidatePartitions =
            PublicationClosureBuilder::DescribePartitions(planned.Value());
        PublicationPlanView baseView;
        if (record->BasePlan != nullptr) {
            baseView = PublicationPlanView{
                record->BasePlan->Generation,
                record->BasePlan->Version,
                record->BasePlan->Units,
                record->BasePlan->Relations,
                record->BasePlan->Partitions,
            };
        }
        auto closure = PublicationClosureBuilder::Build(
            baseView,
            *record->Plan,
            planned.Value());
        if (!closure) {
            fail(closure.GetError());
            return;
        }

        auto candidate = std::make_shared<ActiveExecutionSet>();
        candidate->PlanGeneration = record->Plan->Generation();
        candidate->Mode = _config.Mode;
        candidate->Partitions.reserve(planned.Value().size());
        std::vector<Error> diagnostics;
        std::size_t compiled = 0;
        std::size_t reusedCount = 0;
        for (const auto& partitionPlan : planned.Value()) {
            if (!isPending()) {
                abandonCancelledPlan();
                return;
            }
            std::shared_ptr<CompiledExecutionPartition> partition;
            if (reusable != nullptr) {
                const auto found = std::find_if(
                    reusable->Partitions.begin(),
                    reusable->Partitions.end(),
                    [&](const auto& existing) {
                        return existing != nullptr &&
                               existing->Id() == partitionPlan.Id &&
                               existing->Fingerprint() ==
                                   partitionPlan.Fingerprint;
                    });
                if (found != reusable->Partitions.end()) {
                    partition = *found;
                    ++reusedCount;
                }
            }
            if (partition == nullptr) {
                std::shared_ptr<BudgetReservation> partitionBudget;
                if (_budget != nullptr) {
                    auto estimated = EstimateCompiledPartitionBytes(
                        partitionPlan);
                    if (!estimated) {
                        fail(estimated.GetError());
                        return;
                    }
                    auto reserved = _budget->Reserve(
                        BudgetReservationRequest{
                            BudgetSubsystem::Graph,
                            BudgetAdmissionCategory::Ordinary,
                            BudgetValueKind::Estimated,
                            estimated.Value(),
                            _budget->Config().GraphEstimateVersion,
                            BudgetScopeOwner{
                                MakeTypeId("tye.scheduler.partition"),
                                partitionPlan.Id.Value,
                                partitionPlan.Fingerprint.Value,
                            },
                            0,
                            record->Ticket.RequestGeneration,
                        });
                    if (!reserved) {
                        fail(reserved.GetError());
                        return;
                    }
                    auto token = std::move(reserved).Value();
                    auto committed = token.Commit();
                    if (!committed) {
                        fail(committed.GetError());
                        return;
                    }
                    partitionBudget =
                        std::make_shared<BudgetReservation>(
                            std::move(token));
                }
                // Exclusive synchronous borrow; Attach transfers this same owner
                // only after Compile has settled its transient edge storage.
                auto result = _executor.Compile(partitionPlan, partitionBudget.get());
                if (!result) {
                    fail(result.GetError());
                    return;
                }
                partition = std::move(result).Value();
                partition->AttachBudget(std::move(partitionBudget));
                const auto partitionDiagnostics = partition->Diagnostics();
                diagnostics.insert(
                    diagnostics.end(),
                    partitionDiagnostics.begin(),
                    partitionDiagnostics.end());
                ++compiled;
            }
            candidate->Partitions.push_back(std::move(partition));
        }
        auto ordered = _executor.PrepareExecutionOrder(*candidate);
        if (!ordered) { fail(ordered.GetError()); return; }
        auto compiledDiagnostic = _executor.CaptureCompiledDiagnostics(*candidate);

        std::shared_ptr<ActiveExecutionSet> rejectedCandidate;
        std::shared_ptr<const RuntimePlanSnapshot> rejectedPlan;
        std::shared_ptr<const PublicationActivePlan> rejectedBaseline;
        {
            auto lock = LockPlanBuildMutex();
            if (record->State != ExecutionBuildState::Pending) {
                rejectedCandidate = std::move(record->Candidate);
                rejectedPlan = std::move(record->Plan);
                rejectedBaseline = std::move(record->BasePlan);
            } else {
                record->PlannedPartitions = planned.Value().size();
                record->CompiledPartitions = compiled;
                record->ReusedPartitions = reusedCount;
                record->Diagnostics = std::move(diagnostics);
                record->CandidatePartitions =
                    std::move(candidatePartitions);
                record->Closure = std::move(closure).Value();
                record->Candidate = std::move(candidate);
                record->CompiledDiagnostic = std::move(compiledDiagnostic);
                record->State = ExecutionBuildState::Ready;
            }
        }
    } catch (const std::exception& exception) {
        fail(Error{"scheduler.plan_build_exception", exception.what()});
    } catch (...) {
        fail(Error{
            "scheduler.plan_build_exception",
            "Background partition compilation failed with an unknown exception."});
    }
}

ExecutionBuildStatus Scheduler::QueryBuild(
    ExecutionBuildTicket ticket) const {
    auto lock = LockPlanBuildMutex();
    const auto found = _planBuilds.find(ticket.RequestGeneration);
    if (!ticket.IsValid() || found == _planBuilds.end() ||
        found->second->Ticket.BasePlanGeneration !=
            ticket.BasePlanGeneration ||
        found->second->Ticket.BaseVersion != ticket.BaseVersion) {
        return ExecutionBuildStatus{
            ExecutionBuildState::Failed,
            0,
            0,
            0,
            0,
            Error{
                "scheduler.build_ticket_invalid",
                "The requested execution build ticket is invalid or unknown."},
        };
    }
    const auto& record = *found->second;
    auto state = record.State;
    for (std::size_t index = 0;
         index < _boundaryPublicationCapacity;
         ++index) {
        const auto& slot = _boundaryPublications[index];
        if (slot.Record == found->second) {
            const auto publicationState = slot.Current.load(
                std::memory_order_acquire);
            if (publicationState == BoundaryPublicationSlot::State::Claimed ||
                publicationState ==
                    BoundaryPublicationSlot::State::PublishedPendingFinalize) {
                state = ExecutionBuildState::Publishing;
            } else if (
                publicationState ==
                BoundaryPublicationSlot::State::CancelledPendingFinalize) {
                state = slot.BoundaryFailure ==
                                BoundaryPublicationSlot::Failure::ResourceLayoutStale
                            ? ExecutionBuildState::Superseded
                            : ExecutionBuildState::Cancelled;
            }
            break;
        }
    }
    return ExecutionBuildStatus{
        state,
        record.PlanGeneration,
        record.PlannedPartitions,
        record.CompiledPartitions,
        record.ReusedPartitions,
        record.Failure,
    };
}

Result<GraphBuildReport> Scheduler::Prepare() {
    {
        auto lock = LockPlanBuildMutex();
        if (_buildStopping) return Result<GraphBuildReport>::Failure(
            "scheduler.build_admission_closed", "Scheduler is clearing its execution inputs.");
        if (_coldStartupOwner) return Result<GraphBuildReport>::Failure(
            "scheduler.cold_startup_busy", "Cold startup owns graph preparation.");
    }
    auto owner = RequireControlThread();
    if (!owner) {
        return Result<GraphBuildReport>::Failure(owner.GetError());
    }
    if (_activeExecution != nullptr) {
        return Result<GraphBuildReport>::Success(GraphBuildReport{
            _graphGeneration,
            _activePlan == nullptr ? 0 : _activePlan->Generation,
            _activeExecution->NodeCount(),
            true,
        });
    }
    if (!_topologyConnected) {
        return Result<GraphBuildReport>::Failure(
            "scheduler.root_topology_unavailable",
            "SchedulerSystemHost is not connected to the Static layer.");
    }
    const auto observedRevision = _root.Revision();
    if (_activeGraph != nullptr && observedRevision == _activeRootRevision) {
        return Result<GraphBuildReport>::Success(GraphBuildReport{
            _graphGeneration,
            _activeRootRevision,
            _activeGraph->NodeCount(),
            true,
        });
    }

    auto candidate = BuildCandidate();
    if (!candidate) {
        return candidate;
    }
    CommitTopologyCandidate();
    _events.EmitKernel([&] {
        return Event::Create(
            Severity::Info,
            DiagnosticPhase::Construct,
            KernelDiagnosticProducer(MakeTypeId("tye.scheduler")),
            "scheduler.graph_published",
            "Scheduler published a persistent execution graph generation.",
            {});
    });
    return Result<GraphBuildReport>::Success(GraphBuildReport{
        _graphGeneration,
        _activeRootRevision,
        _activeGraph->NodeCount(),
        false,
    });
}

Result<GraphBuildReport> Scheduler::BuildCandidate() {
    {
        auto lock = LockPlanBuildMutex();
        if (_buildStopping) return Result<GraphBuildReport>::Failure(
            "scheduler.build_admission_closed", "Scheduler is clearing its execution inputs.");
    }
    if (_graphGeneration == std::numeric_limits<std::uint64_t>::max()) {
        return Result<GraphBuildReport>::Failure("scheduler.graph_identity_exhausted", "Graph generations are exhausted.");
    }
    NotifyBoundaryPhaseForTesting(scheduler_test::BoundaryPhase::BuildCandidate);
    if (_candidateGraph != nullptr) {
        return Result<GraphBuildReport>::Failure(
            "scheduler.candidate_already_prepared",
            "Scheduler already owns an unpublished candidate graph.");
    }
    const auto observedRevision = _root.Revision();
    HostBuildContext buildContext;
    auto erased = _root.BuildErased(buildContext);
    {
        auto lock = LockPlanBuildMutex();
        _lastBuildDiagnostics = std::move(buildContext.Diagnostics);
    }
    if (!erased) {
        auto lock = LockPlanBuildMutex();
        _lastBuildDiagnostics.push_back(erased.GetError());
        return Result<GraphBuildReport>::Failure(erased.GetError());
    }
    const auto* package = erased.Value().As<SchedulerCommand>();
    if (package == nullptr) {
        return Result<GraphBuildReport>::Failure(
            "scheduler.root_command_format_invalid",
            "SchedulerSystemHost did not produce SchedulerCommand output.");
    }
    std::shared_ptr<BudgetReservation> graphBudget;
    if (_budget != nullptr) {
        auto estimated = EstimateLegacyGraphBytes(*package, _config.Mode);
        if (!estimated) {
            return Result<GraphBuildReport>::Failure(estimated.GetError());
        }
        auto reserved = _budget->Reserve(BudgetReservationRequest{
            BudgetSubsystem::Graph,
            BudgetAdmissionCategory::Ordinary,
            BudgetValueKind::Estimated,
            estimated.Value(),
            _budget->Config().GraphEstimateVersion,
            BudgetScopeOwner{
                MakeTypeId("tye.scheduler.legacy_graph"),
                observedRevision,
                _graphGeneration + 1},
        });
        if (!reserved) {
            return Result<GraphBuildReport>::Failure(reserved.GetError());
        }
        try {
            graphBudget = std::make_shared<BudgetReservation>(
                std::move(reserved).Value());
        } catch (...) {
            return Result<GraphBuildReport>::Failure(
                "scheduler.graph_budget_token_allocation_failed",
                "Scheduler could not retain the legacy graph budget token.");
        }
        auto committed = graphBudget->Commit();
        if (!committed) {
            return Result<GraphBuildReport>::Failure(committed.GetError());
        }
    }
    auto compiled = _executor.Compile(*package, _config.AccessPolicy, false, _config.Mode, graphBudget.get());
    if (!compiled) {
        auto lock = LockPlanBuildMutex();
        _lastBuildDiagnostics.push_back(compiled.GetError());
        return Result<GraphBuildReport>::Failure(compiled.GetError());
    }
    for (const auto& diagnostic : compiled.Value().Diagnostics()) {
        _events.EmitKernel([&] {
            return Event::Create(
                Severity::RecoverableError,
                DiagnosticPhase::Construct,
                KernelDiagnosticProducer(MakeTypeId("tye.scheduler")),
                diagnostic.Code(),
                diagnostic.Message(),
                {});
        });
    }

    auto candidate = std::make_unique<CompiledExecutionGraph>(
        std::move(compiled).Value());
    for (const auto scope : candidate->Scopes()) {
        const SchedulerScopeProviderKey key{scope.Domain, scope.Provider};
        if (!_scopeProviders.contains(key)) {
            const Error error{
                "scheduler.scope_provider_missing",
                "A compiled command references an unregistered Scope Provider."};
            auto lock = LockPlanBuildMutex();
            _lastBuildDiagnostics.push_back(error);
            return Result<GraphBuildReport>::Failure(error);
        }
    }
    if (_root.Revision() != observedRevision) {
        return Result<GraphBuildReport>::Failure(
            "scheduler.root_revision_changed_during_build",
            "SystemHost topology changed while Scheduler compiled a candidate graph.");
    }
    _candidateRootRevision = observedRevision;
    _candidateGraph = std::move(candidate);
    _candidateLegacyGraphBudget = std::move(graphBudget);
    {
        auto lock = LockPlanBuildMutex();
        _registryLegacyCandidate = {_candidateGraph->DiagnosticGraph(),
            _candidateGraph->DiagnosticExecutionIdentity(), _graphGeneration + 1, true};
    }
    return Result<GraphBuildReport>::Success(GraphBuildReport{
        _graphGeneration + 1,
        _candidateRootRevision,
        _candidateGraph->NodeCount(),
        false,
    });
}

Result<void> Scheduler::PrepareTopologyCandidate() {
    {
        auto lock = LockPlanBuildMutex();
        if (_coldStartupOwner) return Result<void>::Success();
    }
    if (_activeExecution != nullptr) {
        return Result<void>::Failure(
            "scheduler.plan_driven_topology_requires_runtime_plan",
            "Plan-driven execution requires WorldManager to submit a new immutable RuntimePlanSnapshot.");
    }
    auto candidate = BuildCandidate();
    if (!candidate) {
        return Result<void>::Failure(candidate.GetError());
    }
    return Result<void>::Success();
}

void Scheduler::CommitTopologyCandidate() noexcept {
    if (_coldStartupOwner.load(std::memory_order_acquire)) return;
    std::shared_ptr<BudgetReservation> rejectedBudget;
    std::shared_ptr<BudgetReservation> retiredBudget;
    std::unique_ptr<CompiledExecutionGraph> rejectedCandidate;
    std::unique_ptr<CompiledExecutionGraph> retiredGraph;
    if (_activeExecution != nullptr) {
        rejectedCandidate = std::move(_candidateGraph);
        rejectedBudget = std::move(_candidateLegacyGraphBudget);
        _candidateRootRevision = 0;
        if (_insideEpochBoundary) {
            _boundaryRetiredLegacyCandidate = std::move(rejectedCandidate);
            _boundaryRetiredLegacyCandidateBudget =
                std::move(rejectedBudget);
            _legacyPublicationPendingFinalize = true;
        } else {
            auto lock = LockPlanBuildMutex();
            _registryLegacyCandidate = {};
        }
        return;
    }
    if (_candidateGraph == nullptr) return;
    retiredGraph = std::move(_activeGraph);
    retiredBudget = std::move(_activeLegacyGraphBudget);
    _activeGraph = std::move(_candidateGraph);
    _activeLegacyGraphBudget = std::move(_candidateLegacyGraphBudget);
    _activeRootRevision = _candidateRootRevision;
    _candidateRootRevision = 0;
    static_cast<void>(TryAdvanceIdentity(_graphGeneration));
    ++_graphBuilds;
    _publicationRevision.fetch_add(1, std::memory_order_release);
    if (_insideEpochBoundary) {
        _boundaryRetiredLegacyGraph = std::move(retiredGraph);
        _boundaryRetiredLegacyGraphBudget = std::move(retiredBudget);
        _legacyPublicationPendingFinalize = true;
        return;
    }
    {
        auto lock = LockPlanBuildMutex();
        if (retiredGraph) _registryLegacyRetired = {retiredGraph->DiagnosticGraph(),
            retiredGraph->DiagnosticExecutionIdentity(), _registryLegacyGeneration, true};
        _registryGraphGeneration = _graphGeneration;
        _registryActiveRootRevision = _activeRootRevision;
        _registryCommands =
            _activeGraph == nullptr ? 0 : _activeGraph->NodeCount();
        _registryCheckPoints =
            _activeGraph == nullptr ? 0 : _activeGraph->CheckPointCount();
        _registryGraphBuilds = _graphBuilds;
        _registryLegacyCandidate = {};
        _registryLegacyDiagnostic = _activeGraph ? _activeGraph->DiagnosticGraph() : CompiledGraphDiagnosticView{};
        _registryLegacyExecutionIdentity = _activeGraph ? _activeGraph->DiagnosticExecutionIdentity() : 0;
        _registryLegacyGeneration = _activeGraph ? _graphGeneration : 0;
    }
}

void Scheduler::CancelTopologyCandidate() noexcept {
    std::shared_ptr<BudgetReservation> rejectedBudget;
    std::unique_ptr<CompiledExecutionGraph> rejectedCandidate;
    if (_insideEpochBoundary) {
        _boundaryRetiredLegacyCandidate = std::move(_candidateGraph);
        _boundaryRetiredLegacyCandidateBudget =
            std::move(_candidateLegacyGraphBudget);
        _candidateRootRevision = 0;
        _legacyPublicationPendingFinalize = true;
    } else {
        auto lock = LockPlanBuildMutex();
        _registryLegacyCandidate = {};
        rejectedCandidate = std::move(_candidateGraph);
        rejectedBudget = std::move(_candidateLegacyGraphBudget);
        _candidateRootRevision = 0;
    }
}

PublicationPlanView Scheduler::RegistryPlanViewLocked() const noexcept {
    if (_registryActivePlan == nullptr) return {};
    return PublicationPlanView{
        _registryActivePlan->Generation,
        _registryActivePlan->Version,
        _registryActivePlan->Units,
        _registryActivePlan->Relations,
        _registryActivePlan->Partitions,
    };
}

Scheduler::PublicationRegistrySnapshot Scheduler::CapturePublicationRegistry() const {
    PublicationVisibilityGuard visibility(_publicationVisibility);
    auto lock = LockPlanBuildMutex();
    return {_registryActivePlan, _registryActiveExecution};
}

Result<std::vector<std::shared_ptr<const RuntimePlanUnit>>>
Scheduler::SnapshotActivePlanUnits() const {
    try {
        PublicationVisibilityGuard visibility(_publicationVisibility);
        auto lock = LockPlanBuildMutex();
        if (_registryActivePlan == nullptr) {
            return Result<std::vector<std::shared_ptr<const RuntimePlanUnit>>>::
                Failure(
                    "scheduler.active_plan_unavailable",
                    "Scheduler has no registry-mirrored active runtime plan.");
        }
        return Result<std::vector<std::shared_ptr<const RuntimePlanUnit>>>::
            Success(_registryActivePlan->Units);
    } catch (...) {
        return Result<std::vector<std::shared_ptr<const RuntimePlanUnit>>>::
            Failure(
                "scheduler.active_plan_snapshot_failed",
                "Scheduler could not retain a read-only active plan-unit snapshot.");
    }
}
} // namespace tye
