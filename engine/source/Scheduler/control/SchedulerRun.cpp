#include "SchedulerPrivate.hpp"

namespace tye {
ScopeExecutionSnapshot Scheduler::CaptureScopeSnapshot(
    std::span<const SchedulerScopeId> scopes) const {
    std::vector<ScopeExecutionEntry> entries;
    entries.reserve(scopes.size());
    for (const auto scope : scopes) {
        const auto provider = _scopeProviders.find(
            SchedulerScopeProviderKey{scope.Domain, scope.Provider});
        const auto state = provider == _scopeProviders.end()
                               ? SchedulerScopeState::Unavailable
                               : provider->second.Query(
                                     provider->second.Context, scope);
        entries.push_back(ScopeExecutionEntry{scope, state});
    }
    return ScopeExecutionSnapshot(std::move(entries));
}

void Scheduler::ApplyScopeFailure(
    SchedulerScopeId scope,
    const CommandExecutionIssue& issue) {
    const auto provider = _scopeProviders.find(
        SchedulerScopeProviderKey{scope.Domain, scope.Provider});
    if (provider == _scopeProviders.end()) {
        _events.EmitKernel([&] {
            return Event::Create(
                Severity::RecoverableError,
                DiagnosticPhase::Execute,
                KernelDiagnosticProducer(
                    MakeTypeId("tye.scheduler.executor"), issue.Owner),
                "scheduler.scope_provider_missing",
                "A command failure targeted an unavailable Scope Provider.",
                CommandDiagnosticSubjects(issue));
        });
        return;
    }
    provider->second.ApplyFailure(
        provider->second.Context,
        scope,
        ScopeFailureView{
            issue.Result.Level,
            issue.Result.Code(),
            issue.Result.Message(),
            issue.Node.Origin,
        });
}

void Scheduler::ProcessExecutionIssues(const ExecutionReport& report) {
    for (const auto& issue : report.Issues) {
        if (issue.Kind == CommandExecutionIssueKind::Skipped) {
            const auto code =
                issue.SkipReason == CommandSkipReason::ScopeNotRunnable
                    ? "executor.scope_not_runnable"
                    : issue.SkipReason == CommandSkipReason::CoreStopped
                          ? "executor.core_stopped"
                          : issue.SkipReason ==
                                    CommandSkipReason::TriggerNotActivated
                                ? "executor.async_trigger_not_activated"
                                : "executor.dependency_failed";
            const auto message =
                issue.SkipReason == CommandSkipReason::ScopeNotRunnable
                    ? "Command skipped because one of its Scheduler Scopes was unavailable."
                    : issue.SkipReason == CommandSkipReason::CoreStopped
                          ? "Command skipped because Scheduler entered a Core-fatal state."
                          : issue.SkipReason ==
                                    CommandSkipReason::TriggerNotActivated
                                ? "Command skipped because its async Trigger did not complete successfully."
                                : "Command skipped because a dependency did not succeed.";
            _events.EmitKernel([&] {
                return Event::Create(
                    Severity::RecoverableError,
                    DiagnosticPhase::Execute,
                    KernelDiagnosticProducer(
                        MakeTypeId("tye.scheduler.executor"), issue.Owner),
                    code,
                    message,
                    CommandDiagnosticSubjects(issue));
            });
            continue;
        }
        if (issue.Kind == CommandExecutionIssueKind::Waiting) {
            continue;
        }

        _events.EmitKernel([&] {
            return Event::Create(
                issue.Result.Level,
                DiagnosticPhase::Execute,
                KernelDiagnosticProducer(
                    MakeTypeId("tye.scheduler.executor"), issue.Owner),
                issue.Result.Code(),
                issue.Result.Message(),
                CommandDiagnosticSubjects(issue));
        });
        if (issue.Result.Impact == CommandFailureImpact::PrimaryScope) {
            if (!issue.Scopes.Primary) {
                _events.EmitKernel([&] {
                    return Event::Create(
                        Severity::RecoverableError,
                        DiagnosticPhase::Execute,
                        KernelDiagnosticProducer(
                            MakeTypeId("tye.scheduler.executor"), issue.Owner),
                        "scheduler.primary_scope_missing",
                        "A command requested Primary Scope failure handling without a Primary Scope.",
                        CommandDiagnosticSubjects(issue));
                });
                continue;
            }
            ApplyScopeFailure(*issue.Scopes.Primary, issue);
        } else if (issue.Result.Impact == CommandFailureImpact::AllScopes) {
            for (const auto scope : issue.Scopes.All) {
                ApplyScopeFailure(scope, issue);
            }
        }
    }
}

Result<SchedulerRunReport> Scheduler::Run(
    std::size_t maxEpochs,
    SchedulerEpochPreparationHook preparation) {
    auto claimed = ClaimControlThread();
    if (!claimed) {
        return Result<SchedulerRunReport>::Failure(
            "scheduler.wrong_control_thread",
            "Scheduler::Run must be called by its control thread.");
    }
    if (_running.load(std::memory_order_acquire)) {
        return Result<SchedulerRunReport>::Failure(
            "scheduler.already_running",
            "The Scheduler loop is already running.");
    }
    if (maxEpochs == 0) {
        return Result<SchedulerRunReport>::Failure(
            "scheduler.invalid_epoch_limit",
            "A bounded Scheduler run requires at least one Epoch.");
    }
    if (!preparation.IsValid()) {
        return Result<SchedulerRunReport>::Failure(
            "scheduler.epoch_preparation_hook_invalid",
            "A non-null Epoch preparation context requires a Prepare callback.");
    }

    {
        auto lock = LockPlanBuildMutex();
        if (_coldStartupOwner || _runAdmitted) return Result<SchedulerRunReport>::Failure(
            "scheduler.cold_startup_busy", "Scheduler preparation is already owned.");
        // A fresh Run discards only an earlier Run's request. Preparation and
        // initial publication already belong to this admission and may stop it.
        _stopRequested.store(false, std::memory_order_release);
        _runAdmitted = true;
    }
    const auto releaseRun = [this](void*) noexcept {
        auto lock = LockPlanBuildMutex();
        _runAdmitted = false;
    };
    std::unique_ptr<void, decltype(releaseRun)> runAdmission(this, releaseRun);

    _runEpochBoundaryHandler = SnapshotEpochBoundaryHandler();
    struct RunBoundaryHandlerGuard final {
        SchedulerEpochBoundaryHandler& Handler;
        ~RunBoundaryHandlerGuard() { Handler = {}; }
    } runBoundaryHandlerGuard{_runEpochBoundaryHandler};

    DrainRetiredPublications();
    // The first preparation pass must precede initial queued publication as
    // well as the first execution. Subsequent passes happen once per Epoch.
    bool preparedForFirstEpoch = false;
    if (preparation.Prepare != nullptr) {
        if (!preparation.Prepare(preparation.Context)) {
            return Result<SchedulerRunReport>::Failure(
                "scheduler.epoch_preparation_failed",
                "Epoch preparation failed before Scheduler execution.");
        }
        preparedForFirstEpoch = true;
    }
    _boundaryPublicationDeferredThisEpoch.store(
        false, std::memory_order_release);
    // A queued replacement must not preempt an existing execution.  The
    // normal EpochBoundary after the first old-graph epoch owns that swap.
    if (_activeExecution == nullptr) {
        const auto initialPublication =
            PublishInitialQueuedPlanAtBoundary();
        FinalizeBoundaryPublications();
        FlushBoundaryPublicationDiagnostics();
        if (initialPublication == InitialRunPublicationResult::Busy) {
            if (_activeGraph == nullptr) {
                return Result<SchedulerRunReport>::Failure(
                    "scheduler.boundary_publication_busy",
                    "The initial execution publication was still being prepared outside EpochBoundary.");
            }
        }
        if (initialPublication == InitialRunPublicationResult::Rejected) {
            if (_activeGraph == nullptr) {
                DrainRetiredPublications();
                return Result<SchedulerRunReport>::Failure(
                    "scheduler.execution_publication_rejected",
                    "The queued execution plan was rejected at the initial EpochBoundary.");
            }
        }
        if (initialPublication ==
            InitialRunPublicationResult::LegacyPreparationClaimed) {
            auto releaseLegacyClaim = [this](void*) noexcept {
                auto lock = LockPlanBuildMutex();
                _legacyPreparationClaimed = false;
            };
            std::unique_ptr<void, decltype(releaseLegacyClaim)>
                legacyClaimGuard(
                    static_cast<void*>(this), releaseLegacyClaim);
            auto prepared = Prepare();
            if (!prepared) {
                return Result<SchedulerRunReport>::Failure(prepared.GetError());
            }
            _topologyPreparationRequired = false;
        }
    }
    if (_activeExecution == nullptr && _activeGraph == nullptr) {
        return Result<SchedulerRunReport>::Failure(
            "scheduler.execution_graph_missing",
            "Scheduler cannot execute without an active execution graph.");
    }

    struct RunningGuard final {
        std::atomic<bool>& Running;
        explicit RunningGuard(std::atomic<bool>& running) : Running(running) {
            Running.store(true, std::memory_order_release);
        }
        ~RunningGuard() { Running.store(false, std::memory_order_release); }
    } guard(_running);

    SchedulerRunReport report;
    report.Mode = _config.Mode;
    _events.EmitKernel([&] {
        return Event::Create(
            Severity::Info,
            DiagnosticPhase::Execute,
            KernelDiagnosticProducer(MakeTypeId("tye.scheduler")),
            "scheduler.loop_started",
            "Scheduler took ownership of the persistent runtime loop.",
            {});
    });

    // Reuse the original Run scratch for static identities, keyed by the real
    // publication generation. States and the execution snapshot stay per-Epoch.
    // The cache contains no provider/object pins and ends with this Run.
    std::optional<std::uint64_t> capturedScopeGeneration;
    std::vector<SchedulerScopeId> activeScopes;
    while (!_stopRequested.load(std::memory_order_acquire) &&
           report.Epochs < maxEpochs) {
        const auto asyncProgressRevision = _executor.AsyncProgressRevision();
        _boundaryPublicationDeferredThisEpoch.store(
            false, std::memory_order_release);
        DrainRetiredPublications();
        if (_controlWorkReady.exchange(false, std::memory_order_acq_rel)) {
            _consumedControlWorkRevision.store(
                _controlWorkRevision.load(std::memory_order_acquire),
                std::memory_order_release);
        }
        if (!preparedForFirstEpoch && preparation.Prepare != nullptr &&
            !preparation.Prepare(preparation.Context)) {
            return Result<SchedulerRunReport>::Failure(
                "scheduler.epoch_preparation_failed",
                "Epoch preparation failed before Scheduler execution.");
        }
        preparedForFirstEpoch = false;
        if (_topologyPreparationRequired) {
            auto prepared = Prepare();
            if (!prepared) {
                return Result<SchedulerRunReport>::Failure(prepared.GetError());
            }
            _topologyPreparationRequired = false;
        }
        const auto publicationPreparation =
            PrepareBoundaryPublicationBatch();
        if (publicationPreparation ==
            BoundaryBatchPreparationResult::Failed) {
            return Result<SchedulerRunReport>::Failure(
                "scheduler.publication_batch_preparation_failed",
                "Scheduler could not prepare the queued publication batch outside EpochBoundary.");
        }
        std::shared_ptr<AsyncQuiesceTransaction> preparedQuiesce;
        std::shared_ptr<ActiveExecutionSet> quiesceExecution;
        if (_activeExecution && _activeExecution->CurrentOperation() == ActiveExecutionOperation::PreparingQuiesce) {
            auto lock = LockPlanBuildMutex();
            preparedQuiesce = _preparedAsyncQuiesce.lock();
            quiesceExecution = _preparedQuiesceExecution.lock();
        }
        const auto quiescePhase = preparedQuiesce ? preparedQuiesce->Phase.load(std::memory_order_acquire)
            : AsyncQuiesceTransactionPhase::Preparing;
        if (preparedQuiesce && quiesceExecution == _activeExecution &&
            (quiescePhase == AsyncQuiesceTransactionPhase::Prepared || quiescePhase == AsyncQuiesceTransactionPhase::Aborted) &&
            _activeExecution->CurrentOperation() == ActiveExecutionOperation::PreparingQuiesce) {
            // Prepare owns the execution set until Commit/Abort. Executing an
            // old callback here would violate that ownership. Advance only
            // the existing publication boundary, without inventing an Epoch.
            const auto observedWork = _controlWorkRevision.load(std::memory_order_acquire);
            if (quiescePhase == AsyncQuiesceTransactionPhase::Prepared) {
                CommitEpochBoundary();
                FinalizeBoundaryPublications();
                FlushBoundaryPublicationDiagnostics();
            }
            // Abort publishes its phase before draining participants. Wait
            // for the operation owner to release the set, not merely for the
            // phase change. ExecutionOwner itself is cleared by Abort and is
            // never read concurrently here; the paired weak identity is fixed.
            if (quiesceExecution == _activeExecution &&
                quiesceExecution->CurrentOperation() == ActiveExecutionOperation::PreparingQuiesce) {
                std::unique_lock wakeLock(_wakeMutex);
                _wakeCondition.wait_for(wakeLock, std::chrono::milliseconds(1), [&] {
                    return _stopRequested.load(std::memory_order_acquire) ||
                        _controlWorkRevision.load(std::memory_order_acquire) != observedWork ||
                        quiesceExecution->CurrentOperation() != ActiveExecutionOperation::PreparingQuiesce;
                });
            } else {
                // The preparation for this real Epoch already ran. A
                // successful boundary must not pull next-Epoch physical
                // retirement/diagnostic draining into the current one.
                preparedForFirstEpoch = true;
            }
            continue;
        }
        std::span<const SchedulerScopeId> scopes;
        if (_activeExecution) {
            if (capturedScopeGeneration != _graphGeneration) {
                activeScopes = _activeExecution->Scopes();
                capturedScopeGeneration = _graphGeneration;
            }
            scopes = activeScopes;
        } else {
            // The legacy graph already owns a contiguous immutable list.
            scopes = _activeGraph->Scopes();
        }
        const auto scopeSnapshot = CaptureScopeSnapshot(scopes);
        const auto execution = _activeExecution != nullptr
                                   ? _executor.Execute(
                                         *_activeExecution, scopeSnapshot)
                                   : _executor.Execute(
                                         *_activeGraph, scopeSnapshot);
        ++report.Epochs;
        ++_epochs;
        report.Executed += execution.Executed;
        report.Failed += execution.Failed;
        report.Skipped += execution.Skipped;
        report.Waiting += execution.Waiting;
        report.MaxParallelWidth = std::max(
            report.MaxParallelWidth, execution.MaxParallelWidth);
        report.CoreFatal = execution.CoreFatal;
        report.StopReason = execution.StopReason;
        report.Mode = execution.Mode;
        report.OrderVersion = execution.OrderVersion;
        report.OrderFingerprint = execution.OrderFingerprint;
        if (execution.CoreFatal) report.FatalEpoch = _epochs;
        ProcessExecutionIssues(execution);
        if (execution.Waiting != 0 && execution.Executed == 0 &&
            execution.Failed == 0 && execution.Skipped == 0 &&
            !_stopRequested.load(std::memory_order_acquire)) {
            _executor.WaitForAsyncProgress(
                asyncProgressRevision, std::chrono::milliseconds(1));
        }
        CommitEpochBoundary();
        FinalizeBoundaryPublications();
        FlushBoundaryPublicationDiagnostics();
        if (report.CoreFatal) {
            break;
        }
    }

    _events.EmitKernel([&] {
        return Event::Create(
            report.CoreFatal ? Severity::CoreFatal : Severity::Info,
            DiagnosticPhase::Execute,
            KernelDiagnosticProducer(MakeTypeId("tye.scheduler")),
            "scheduler.loop_stopped",
            report.CoreFatal
                ? std::string{"Scheduler stopped after a Core-fatal execution result. reason="} +
                      ExecutionStopReasonName(report.StopReason) +
                      " epoch=" + std::to_string(report.FatalEpoch)
                : "Scheduler completed the requested runtime loop.",
            {});
    });
    return Result<SchedulerRunReport>::Success(report);
}

bool Scheduler::HasRunInFlight() const noexcept {
    auto lock = LockPlanBuildMutex();
    return _runAdmitted;
}

void Scheduler::RequestStop() noexcept {
    _stopRequested.store(true, std::memory_order_release);
    _wakeCondition.notify_all();
    _executor.NotifyAsyncProgress();
}

void Scheduler::NotifyControlWork() noexcept {
    _controlWorkReady.store(true, std::memory_order_release);
    auto revision = _controlWorkRevision.load(std::memory_order_relaxed);
    while (revision != std::numeric_limits<std::uint64_t>::max() &&
           !_controlWorkRevision.compare_exchange_weak(
               revision,
               revision + 1,
               std::memory_order_release,
               std::memory_order_relaxed)) {}
    _wakeCondition.notify_all();
    _executor.NotifyAsyncProgress();
}
} // namespace tye
