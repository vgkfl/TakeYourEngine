#include "SchedulerPrivate.hpp"

#include <cstdio>
#include <cstdlib>
#include <system_error>

namespace tye {
namespace {
std::atomic<scheduler_test::RegistryMutexHook> RegistryMutexHookForTesting{nullptr};
}
void scheduler_test::SetRegistryMutexHook(RegistryMutexHook hook) noexcept {
    RegistryMutexHookForTesting.store(hook, std::memory_order_release);
}
std::unique_lock<std::mutex> Scheduler::LockPlanBuildMutex(bool tryOnly) const {
    try {
        if (const auto hook = RegistryMutexHookForTesting.load(std::memory_order_acquire)) hook(this, tryOnly);
        if (tryOnly) return std::unique_lock<std::mutex>(_planBuildMutex, std::try_to_lock);
        return std::unique_lock<std::mutex>(_planBuildMutex);
    } catch (const std::system_error&) {
        std::fputs("Host scheduler registry synchronization failed\n", stderr);
        std::abort();
    }
}

SchedulerSnapshot Scheduler::Snapshot() const {
    PublicationVisibilityGuard visibility(_publicationVisibility);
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
    return SchedulerSnapshot{
        _registryGraphGeneration,
        _registryActiveRootRevision,
        _root.Revision(),
        _registryCommands,
        _registryCheckPoints,
        _registryGraphBuilds,
        _epochs.load(std::memory_order_acquire),
        _running.load(std::memory_order_acquire),
        registryBusy,
        _boundaryPublicationDeferredCount.load(std::memory_order_acquire),
        _controlWorkRevision.load(std::memory_order_acquire),
        _consumedControlWorkRevision.load(std::memory_order_acquire),
        _lastBuildDiagnostics,
        _activeBuilds, _buildQueue.size() + _preparingBuilds,
        _peakActiveBuilds, _peakPendingBuilds, _planBuildWorkers.size(),
    };
}

Result<void> Scheduler::ConfigureCompiledDiagnostics(BudgetLedger& ledger, std::size_t bytes) {
    return _executor.ConfigureCompiledDiagnostics(ledger, bytes);
}

void Scheduler::DisableCompiledDiagnostics() noexcept { _executor.DisableCompiledDiagnostics(); }

Result<void> Scheduler::StartExecutionTrace(BudgetLedger& ledger, std::size_t capacity, std::size_t bytes) {
    return _executor.StartExecutionTrace(ledger, capacity, bytes);
}

void Scheduler::StopExecutionTrace() noexcept { _executor.StopExecutionTrace(); }

SchedulerDiagnosticSnapshot Scheduler::DiagnosticSnapshot(
    bool detailed) const {
    PublicationVisibilityGuard visibility(_publicationVisibility);
    struct RetainedBuild final {
        CompiledDiagnosticCollectionView Compiled;
        CompiledDiagnosticCollectionView RetiredCompiled;
        std::vector<std::uint64_t> ExpectedPartitions;
        DiagnosticExecutionBuildTicket Ticket;
        ExecutionBuildState State = ExecutionBuildState::Pending;
        std::uint64_t PlanGeneration = 0;
        std::uint64_t ClosureId = 0;
        bool GlobalClosure = false;
        bool MirrorIncomplete = false;
        bool RetiredMirrorIncomplete = false;
        std::size_t Partitions = 0;
        std::optional<Error> Failure;
        std::shared_ptr<const SchedulerPlanDiagnostic> Mirror;
        std::shared_ptr<const SchedulerPlanDiagnostic> RetiredMirror;
        std::shared_ptr<const RuntimePlanSnapshot> PlanFallback;
        std::shared_ptr<const PublicationActivePlan> RetiredPlan;
    };
    struct RetainedState final {
        std::shared_ptr<const ActiveExecutionSet> Execution;
        CompiledGraphDiagnosticView Legacy;
        std::uint64_t LegacyExecution = 0;
        LegacyDiagnosticMirror LegacyCandidate;
        LegacyDiagnosticMirror LegacyRetired;
        std::uint64_t PublicationRevision = 0;
        std::uint64_t GraphGeneration = 0;
        std::uint64_t ActiveRootRevision = 0;
        std::size_t Commands = 0;
        std::size_t CheckPoints = 0;
        std::shared_ptr<const PublicationActivePlan> Active;
        std::vector<RetainedBuild> Builds;
    } retained;

    SchedulerDiagnosticSnapshot result;
    result.CompiledCaptureEnabled = _executor.CompiledDiagnosticsEnabled();
    result.Detailed = detailed;
    try {
        {
            auto lock = LockPlanBuildMutex(true);
            if (!lock.owns_lock()) {
                result.Complete = false;
                result.Failure = Error{
                    "diagnostic.scheduler_snapshot_busy",
                    "The Scheduler registry changed while the host diagnostic snapshot was captured."};
                result.SystemHosts.Complete = false;
                result.SystemHosts.Failure = result.Failure;
                return result;
            }
            retained.PublicationRevision =
                _publicationRevision.load(std::memory_order_acquire);
            retained.GraphGeneration = _registryGraphGeneration;
            retained.ActiveRootRevision = _registryActiveRootRevision;
            retained.Commands = _registryCommands;
            retained.CheckPoints = _registryCheckPoints;
            retained.Active = _registryActivePlan;
            retained.Execution = _registryActiveExecution;
            retained.Legacy = _registryLegacyDiagnostic;
            retained.LegacyExecution = _registryLegacyExecutionIdentity;
            retained.LegacyCandidate = _registryLegacyCandidate;
            retained.LegacyRetired = _registryLegacyRetired;
            retained.Builds.reserve(_planBuilds.size());
            for (const auto& [generation, record] : _planBuilds) {
                static_cast<void>(generation);
                if (record == nullptr) {
                    retained.Builds.push_back(RetainedBuild{
                        .MirrorIncomplete = true,
                    });
                    continue;
                }
                retained.Builds.push_back(RetainedBuild{
                    .Compiled = record->CompiledDiagnostic,
                    .RetiredCompiled = record->RetiredCompiledDiagnostic,
                    .Ticket = DiagnosticExecutionBuildTicket{
                        record->Ticket.RequestGeneration,
                        record->Ticket.BasePlanGeneration,
                        record->Ticket.BaseVersion,
                    },
                    .State = record->State,
                    .PlanGeneration = record->PlanGeneration,
                    .ClosureId = record->Closure.Id,
                    .GlobalClosure = record->Closure.GlobalFallback,
                    .MirrorIncomplete = record->DiagnosticMirrorIncomplete,
                    .RetiredMirrorIncomplete =
                        record->RetiredDiagnosticMirrorIncomplete,
                    .Partitions = !record->CandidatePartitions.empty()
                        ? record->CandidatePartitions.size()
                        : record->PlannedPartitions,
                    .Failure = record->Failure,
                    .Mirror = record->DiagnosticMirror,
                    .RetiredMirror = record->RetiredDiagnosticMirror,
                    .PlanFallback = record->DiagnosticMirror == nullptr
                        ? record->Plan
                        : nullptr,
                    .RetiredPlan = record->RetiredPlan,
                });
                for (const auto& partition : record->CandidatePartitions)
                    retained.Builds.back().ExpectedPartitions.push_back(partition.Id.Value);
            }
        }

        result.PublicationRevision = retained.PublicationRevision;
        const auto trace = _executor.ReadExecutionTrace();
        if (!trace) {
            result.TraceAvailability = GraphDiagnosticAvailability::Unavailable;
            result.TraceReason = "trace_snapshot_unavailable";
        } else if (trace.Value()) {
            result.TraceAvailability = GraphDiagnosticAvailability::Available;
            result.TraceReason = "available";
            result.Trace = trace.Value();
        }
        auto topology = SystemHostDiagnosticInspector::Capture(_root, detailed);
        if (topology) {
            result.SystemHosts = std::move(topology).Value();
            result.Complete = result.SystemHosts.Complete;
        } else {
            result.Complete = false;
            result.Failure = topology.GetError();
            result.SystemHosts.Complete = false;
            result.SystemHosts.Failure = topology.GetError();
        }

        const auto capturePlan = [&](
                                     DiagnosticGraphState state,
                                     DiagnosticExecutionBuildState buildState,
                                     DiagnosticExecutionBuildTicket ticket,
                                     const PublicationActivePlan& plan,
                                     std::uint64_t closureId,
                                     bool globalClosure,
                                     std::optional<Error> failure) {
            SchedulerPlanDiagnostic output;
            output.State = state;
            output.BuildState = buildState;
            output.BuildTicket = ticket;
            output.PlanGeneration = plan.Generation;
            output.Version = plan.Version;
            output.ClosureId = closureId;
            output.GlobalClosure = globalClosure;
            output.Partitions = plan.Partitions.size();
            for (const auto& partition : plan.Partitions) output.ExpectedCompiledPartitions.push_back(partition.Id.Value);
            output.Failure = std::move(failure);
            output.Units.reserve(plan.Units.size());
            for (const auto& unit : plan.Units) {
                if (unit == nullptr) {
                    result.Complete = false;
                    continue;
                }
                auto captured = CaptureSchedulerPlanUnitDiagnostic(*unit, detailed);
                if (!captured) {
                    result.Complete = false;
                    result.Failure = captured.GetError();
                    continue;
                }
                output.Units.push_back(std::move(captured).Value());
            }
            output.Relations = plan.Relations;
            return output;
        };

        if (retained.Active != nullptr) {
            result.Plans.push_back(capturePlan(
                DiagnosticGraphState::Active,
                DiagnosticExecutionBuildState::Published,
                {},
                *retained.Active,
                0,
                false,
                std::nullopt));
            if (retained.Execution) result.Plans.back().Compiled = _executor.CaptureCompiledDiagnostics(*retained.Execution);
        } else if (retained.GraphGeneration != 0) {
            SchedulerPlanDiagnostic legacy;
            legacy.State = DiagnosticGraphState::Active;
            legacy.BuildState = DiagnosticExecutionBuildState::Published;
            legacy.PlanGeneration = retained.GraphGeneration;
            legacy.Version = ExecutionPlanVersion{
                retained.ActiveRootRevision,
                retained.ActiveRootRevision,
                retained.ActiveRootRevision,
            };
            legacy.DetailAvailable = false;
            legacy.Partitions = 1;
            legacy.Compiled = _executor.CaptureCompiledDiagnostic(retained.Legacy, retained.LegacyExecution, 0);
            result.Plans.push_back(std::move(legacy));
        }
        const auto appendLegacy = [&](const LegacyDiagnosticMirror& mirror, DiagnosticGraphState state) {
            if (!mirror.Present) return;
            SchedulerPlanDiagnostic plan;
            plan.State = state;
            plan.BuildState = state == DiagnosticGraphState::Candidate
                ? DiagnosticExecutionBuildState::Ready : DiagnosticExecutionBuildState::Published;
            plan.PlanGeneration = mirror.Generation;
            plan.DetailAvailable = false;
            plan.Partitions = 1;
            plan.Compiled = _executor.CaptureCompiledDiagnostic(mirror.Graph, mirror.Execution, 0);
            result.Plans.push_back(std::move(plan));
        };
        appendLegacy(retained.LegacyCandidate, DiagnosticGraphState::Candidate);
        appendLegacy(retained.LegacyRetired, DiagnosticGraphState::Retired);
        std::sort(
            retained.Builds.begin(), retained.Builds.end(),
            [](const auto& left, const auto& right) {
                return left.Ticket.RequestGeneration <
                       right.Ticket.RequestGeneration;
            });
        for (const auto& build : retained.Builds) {
            const auto state = static_cast<DiagnosticExecutionBuildState>(
                build.State);
            const auto graphState = [&] {
                switch (build.State) {
                    case ExecutionBuildState::Pending:
                    case ExecutionBuildState::Ready:
                    case ExecutionBuildState::Queued:
                    case ExecutionBuildState::Publishing:
                        return DiagnosticGraphState::Candidate;
                    case ExecutionBuildState::Failed:
                        return DiagnosticGraphState::Failed;
                    case ExecutionBuildState::Cancelled:
                    case ExecutionBuildState::Superseded:
                        return DiagnosticGraphState::Blocked;
                    case ExecutionBuildState::Published:
                        return DiagnosticGraphState::Active;
                }
                return DiagnosticGraphState::Failed;
            }();
            if (build.State != ExecutionBuildState::Published) {
                SchedulerPlanDiagnostic output;
                bool detailAvailable = false;
                if (build.Mirror != nullptr) {
                    output = *build.Mirror;
                    detailAvailable = true;
                } else if (build.PlanFallback != nullptr) {
                    auto captured = CaptureSchedulerPlanDiagnostic(
                        *build.PlanFallback, detailed);
                    if (captured) {
                        output = std::move(captured).Value();
                        detailAvailable = true;
                    } else {
                        result.Complete = false;
                    }
                }
                output.State = graphState;
                output.Compiled = build.Compiled;
                output.ExpectedCompiledPartitions = build.ExpectedPartitions;
                output.BuildState = state;
                output.BuildTicket = build.Ticket;
                output.PlanGeneration = build.PlanGeneration;
                output.ClosureId = build.ClosureId;
                output.GlobalClosure = build.GlobalClosure;
                output.DetailAvailable = detailAvailable;
                output.Partitions = build.Partitions;
                output.Failure = build.Failure;
                if (!detailed) {
                    for (auto& unit : output.Units) {
                        unit.SourceHosts.clear();
                        unit.Commands.clear();
                        unit.Edges.clear();
                        unit.CheckPoints.clear();
                        unit.Placements.clear();
                        unit.Accesses.clear();
                    }
                }
                result.Plans.push_back(std::move(output));
            }
            if (build.RetiredMirror != nullptr) {
                auto retired = *build.RetiredMirror;
                retired.State = DiagnosticGraphState::Retired;
                retired.BuildState = state;
                retired.BuildTicket = build.Ticket;
                retired.ClosureId = build.ClosureId;
                retired.GlobalClosure = build.GlobalClosure;
                retired.Failure = build.Failure;
                retired.DetailAvailable = true;
                if (!detailed) {
                    for (auto& unit : retired.Units) {
                        unit.SourceHosts.clear();
                        unit.Commands.clear();
                        unit.Edges.clear();
                        unit.CheckPoints.clear();
                        unit.Placements.clear();
                        unit.Accesses.clear();
                    }
                }
                result.Plans.push_back(std::move(retired));
            } else if (build.RetiredPlan != nullptr) {
                result.Plans.push_back(capturePlan(
                    DiagnosticGraphState::Retired,
                    state,
                    build.Ticket,
                    *build.RetiredPlan,
                    build.ClosureId,
                    build.GlobalClosure,
                    build.Failure));
                result.Plans.back().Compiled = build.RetiredCompiled;
            }
            if (build.MirrorIncomplete) {
                result.Complete = false;
            }
            if (build.RetiredMirrorIncomplete) {
                result.Complete = false;
            }
        }
        if (_publicationRevision.load(std::memory_order_acquire) !=
            retained.PublicationRevision) {
            result.Complete = false;
        }
        return result;
    } catch (...) {
        result.Complete = false;
        result.Failure = Error{
            "diagnostic.scheduler_snapshot_failed",
            "The host could not capture the Scheduler diagnostic snapshot."};
        return result;
    }
}

bool Scheduler::ClaimControlThread() noexcept {
    std::lock_guard lock(_controlThreadMutex);
    const auto current = std::this_thread::get_id();
    if (_controlThread == std::thread::id{}) {
        _controlThread = current;
        return true;
    }
    return _controlThread == current;
}

bool Scheduler::IsControlThread() const noexcept {
    std::lock_guard lock(_controlThreadMutex);
    return _controlThread != std::thread::id{} &&
           _controlThread == std::this_thread::get_id();
}

Result<void> Scheduler::RequireControlThread() const {
    return IsControlThread()
               ? Result<void>::Success()
               : Result<void>::Failure(
                     "scheduler.wrong_control_thread",
                     "This Scheduler control operation must run on the control thread.");
}

void identity_test::Access::Seed(Scheduler& scheduler, std::uint64_t next) {
    auto lock = scheduler.LockPlanBuildMutex();
    scheduler._nextBuildRequestGeneration = next;
    scheduler._nextPublicationReservationToken = next;
}

void scheduler_test::FailNextBuildWorkerStart() noexcept {
    FailBuildWorkerStart.store(true, std::memory_order_release);
}

void scheduler_test::FailNextBuildRecordAllocation() noexcept {
    FailBuildRecordAllocation.store(true, std::memory_order_release);
}

void scheduler_test::SaturateNextBuildAdmission() noexcept {
    SaturateBuildAdmission.store(true, std::memory_order_release);
}

void scheduler_test::SetBuildStartedHook(void (*hook)() noexcept) noexcept {
    BuildStartedHook.store(hook, std::memory_order_release);
}

void scheduler_test::SetBuildWorkerPhaseHook(void (*hook)(BuildWorkerPhase) noexcept) noexcept {
    BuildWorkerPhaseHook.store(hook, std::memory_order_release);
}

void scheduler_test::SetColdStartupPrepareHook(void (*hook)(ColdStartupPreparePhase, const char*) noexcept) noexcept {
    ColdStartupPrepareHook.store(hook, std::memory_order_release);
}
} // namespace tye
