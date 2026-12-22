#include <Executor/include/coreOnly/tye/executor/ExternalWorkSource.hpp>
#include <common/include/coreOnly/tye/common/WorkLifecycle.hpp>
#include <common/include/coreOnly/tye/common/IdentityTestAccess.hpp>
#include <common/include/coreOnly/tye/common/CheckedIdentity.hpp>
#include <Executor/include/coreOnly/tye/executor/AsyncExecutionRuntime.hpp>
#include <Executor/include/coreOnly/tye/executor/AsyncAdmissionLedger.hpp>
#include <Executor/include/coreOnly/tye/executor/AsyncExecutionRuntimeTestHooks.hpp>
#include <Executor/include/coreOnly/tye/executor/ExecutionTrace.hpp>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <limits>
#include <mutex>
#include <new>
#include <optional>
#include <system_error>
#include <utility>

namespace tye {
namespace {

std::atomic<bool> FailNextQuiesceCommitForTesting{false};
std::atomic<async_execution_runtime_test::ProgressWaitHook> ProgressWaitHookForTesting{nullptr};

}  // namespace

void async_execution_runtime_test::SetProgressWaitHook(ProgressWaitHook hook) noexcept {
    ProgressWaitHookForTesting.store(hook, std::memory_order_release);
}

void AsyncProgressSignal::WaitFor(std::uint64_t observed, std::chrono::nanoseconds maximum) noexcept {
    try {
        if (const auto hook = ProgressWaitHookForTesting.load(std::memory_order_acquire))
            hook(this, async_execution_runtime_test::ProgressWaitPhase::Lock);
        std::unique_lock lock(_mutex);
        if (const auto hook = ProgressWaitHookForTesting.load(std::memory_order_acquire))
            hook(this, async_execution_runtime_test::ProgressWaitPhase::Wait);
        _condition.wait_for(lock, maximum, [&] {
            return _revision.load(std::memory_order_acquire) != observed;
        });
    } catch (const std::system_error&) {
        std::fputs("Host async progress synchronization failed\n", stderr);
        std::abort();
    }
}

struct AsyncExecutionRuntime::SharedState final {
#if TYE_KERNEL_EXECUTION_DIAGNOSTICS
    std::shared_ptr<ExecutionTraceSession> Trace;
    std::uint64_t TraceGraph = 0;
#endif
    struct WorkRecord final {
        AsyncWorkSnapshot View;
        WorkLifecycle Lifecycle;
        bool ExternalExitRequested = false;
        std::shared_ptr<ExternalWorkSource> Source;
        AsyncWorkKind Kind = AsyncWorkKind::ExternalCompletion;
        AsyncTriggerBindingHandle Trigger;
        std::shared_ptr<const void> CodeLifetime;
        std::uint64_t LastObservedStateRevision = 0;
        std::uint64_t StalledObservations = 0;
        std::uint64_t LastInspectedEpoch = 0;
        std::uint64_t CompletionReservation = 0;
        TypeId CompletionType = 0;
        std::uint32_t CompletionVersion = 0;
        std::size_t CompletionBytes = 0;
        bool CompletionFailed = false;
        bool ResultReserved = false;
        AsyncRuntimeGrant Grant;
        std::size_t ChargedBudgetBytes = 0;
        AsyncAdmissionReservation WorkBudgetReservation;
        AsyncAdmissionReservation CompletionResultReservation;
    };

    struct WorkSlot final {
        std::uint32_t Generation = 1;
        std::optional<WorkRecord> Record;
    };

    struct TriggerRecord final {
        AsyncTriggerBindingHandle Handle;
        AsyncTriggerBindingSpec Spec;
        AsyncTriggerState State = AsyncTriggerState::Idle;
        AsyncTerminalState Terminal = AsyncTerminalState::None;
        std::uint64_t OriginEpoch = 0;
        std::uint64_t Sequence = 0;
        std::uint64_t NextSequence = 1;
        std::uint64_t StateRevision = 0;
        std::uint64_t LastStateChange = 0;
        AsyncWorkToken Work;
        AsyncResultHandle Result;
        std::vector<bool> ConsumedTargets;
        std::vector<std::uint64_t> ClaimedTargets;
        std::uint64_t NextClaimRevision = 1;
    };

    struct TriggerSlot final {
        std::uint32_t Generation = 1;
        std::optional<TriggerRecord> Record;
    };

    // Called only under the existing runtime mutex. Fixed values, no allocation,
    // extra query, shared-owner copy, user callback or diagnostic control lock.
    void TraceTrigger(const TriggerRecord& trigger, ExecutionTraceKind kind,
        ExecutionNodeId target = {}, std::uint64_t claim = 0) noexcept {
#if TYE_KERNEL_EXECUTION_DIAGNOSTICS
        if (!Trace) return;
        ExecutionTraceRecord record;
        record.Graph = TraceGraph; record.Kind = kind; record.HasTrigger = true;
        record.ExecutionSet = trigger.Spec.ExecutionSet; record.PlanGeneration = trigger.Spec.PlanGeneration;
        record.Partition = trigger.Spec.Partition; record.Target = target; record.ClaimRevision = claim;
        record.Trigger = {trigger.Handle, trigger.Spec.Trigger, trigger.Spec.PlanGeneration,
            trigger.Spec.Owner, trigger.Spec.World, trigger.State, trigger.Terminal,
            trigger.OriginEpoch, trigger.Sequence, trigger.StateRevision, trigger.LastStateChange,
            trigger.Work, trigger.Result, 0, trigger.Spec.SourceHost};
        Trace->Write(record);
#endif
    }

    struct ResultStorage final {
        // Destruction is reversed: free the bytes before returning their charge.
        // Aliasing byte owners retain this token through the final real value,
        // rather than through the ResultRecord or a weak control block.
        AsyncAdmissionReservation BudgetReservation;
        AsyncResultPayload Payload;
    };

    struct ResultRecord final {
        AsyncResultHandle Handle;
        AsyncWorkToken Work;
        ModuleGenerationOwner Owner;
        AsyncWorldIdentity World;
        std::uint64_t Sequence = 0;
        TypeId Type = 0;
        std::uint32_t Version = 0;
        std::shared_ptr<const std::vector<std::byte>> Bytes;
        std::size_t Borrows = 0;
        std::uint64_t ExecutionSet = 0;
        std::uint64_t PlanGeneration = 0;
        std::uint64_t Partition = 0;
    };

    struct ResultSlot final {
        std::uint32_t Generation = 1;
        std::optional<ResultRecord> Record;
    };

    struct LocalStateRecord final {
        AsyncLocalStateHandle Handle;
        AsyncLocalStateBinding Binding;
        std::uint64_t Value = 0;
        std::uint64_t StateRevision = 0;
        std::uint64_t LastStateChange = 0;
        std::uint64_t NextClaimRevision = 1;
        std::uint64_t ActiveClaimRevision = 0;
        std::size_t ChargedBudgetBytes = 0;
        AsyncAdmissionReservation BudgetReservation;
    };

    struct LocalStateSlot final {
        std::uint32_t Generation = 1;
        std::optional<LocalStateRecord> Record;
    };

    struct QueuedCompletion final {
        AsyncWorkToken Work;
        std::uint64_t Sequence = 0;
        bool Failed = false;
        bool ResultReserved = false;
        std::shared_ptr<ResultStorage> Result;
    };

    struct RetiredWorkTombstone final {
        AsyncWorkToken Work;
        std::uint64_t Sequence = 0;
        AsyncWorkState Terminal = AsyncWorkState::Cancelled;
    };

    struct QuiescedScope final {
        AsyncQuiesceToken Token;
        ModuleGenerationOwner Owner;
        AsyncWorldIdentity World;
        AsyncCancelReason Reason = AsyncCancelReason::Quiesce;
        AsyncQuiescePhase Phase = AsyncQuiescePhase::Prepared;
        std::uint64_t StateRevision = 0;
    };

    SharedState(
        std::uint64_t provider,
        AsyncRuntimeConfig requested,
        std::shared_ptr<AsyncProgressSignal> progressSignal,
        std::shared_ptr<AsyncAdmissionLedger> admission)
        : Provider(provider == 0 ? 1 : provider),
          Config(requested),
          ProgressSignal(std::move(progressSignal)),
          Admission(admission != nullptr
                        ? std::move(admission)
                        : std::make_shared<AsyncAdmissionLedger>()) {
        Config.MaxWorkTokens = std::max<std::size_t>(1, Config.MaxWorkTokens);
        Config.MaxTriggerBindings =
            std::max<std::size_t>(1, Config.MaxTriggerBindings);
        Config.MaxResults = std::max<std::size_t>(1, Config.MaxResults);
        Config.MaxLocalStates =
            std::max<std::size_t>(1, Config.MaxLocalStates);
        Config.MaxCompletionQueue =
            std::max<std::size_t>(1, Config.MaxCompletionQueue);
        Config.MaxDiagnostics =
            std::max<std::size_t>(1, Config.MaxDiagnostics);
        Config.MaxQuiescedScopes =
            std::max<std::size_t>(1, Config.MaxQuiescedScopes);
        Config.MaxBudgetBytes =
            std::max<std::size_t>(1, Config.MaxBudgetBytes);
        Config.StallBudget = std::max<std::uint64_t>(1, Config.StallBudget);
        Config.DeadlineEpochs =
            std::max<std::uint64_t>(1, Config.DeadlineEpochs);
        RetiredWorkCapacity = std::max<std::size_t>(16, Config.MaxWorkTokens);
        Work.resize(Config.MaxWorkTokens);
        Triggers.resize(Config.MaxTriggerBindings);
        Results.resize(Config.MaxResults);
        LocalStates.resize(Config.MaxLocalStates);
        Quiesced.reserve(Config.MaxQuiescedScopes);
    }

    [[nodiscard]] std::uint64_t Touch() noexcept {
        TryAdvanceIdentity(Clock);
        TryAdvanceIdentity(Revision);
        LastProgress = Clock;
        return Revision;
    }

    static void AdvanceGeneration(std::uint32_t& generation) noexcept {
        AdvanceIdentity(generation);
    }

    [[nodiscard]] AsyncQuiesceToken AllocateQuiesceToken() noexcept {
        if (NextQuiesceGeneration == 0) return {};
        const AsyncQuiesceToken token{
            NextQuiesceIndex, NextQuiesceGeneration, Provider};
        AdvanceIdentityIndex(NextQuiesceIndex, NextQuiesceGeneration);
        return token;
    }

    void AddDiagnostic(
        AsyncDiagnosticKind kind,
        const AsyncWorkSnapshot* work = nullptr,
        const TriggerRecord* trigger = nullptr,
        const LocalStateRecord* local = nullptr,
        const AsyncAdmissionBackpressure* admission = nullptr) noexcept {
        AsyncDiagnosticRecord diagnostic;
        diagnostic.Kind = kind;
        diagnostic.ObservedAt = Clock;
        if (work != nullptr) {
            diagnostic.Work = work->Token;
            diagnostic.Result = work->Result;
            diagnostic.Owner = work->Owner;
            diagnostic.World = work->World;
            diagnostic.Sequence = work->Sequence;
            diagnostic.OriginEpoch = work->OriginEpoch;
            diagnostic.StateRevision = work->StateRevision;
        }
        if (trigger != nullptr) {
            diagnostic.Trigger = trigger->Handle;
            diagnostic.Result = trigger->Result;
            diagnostic.Owner = trigger->Spec.Owner;
            diagnostic.World = trigger->Spec.World;
            diagnostic.PlanGeneration = trigger->Spec.PlanGeneration;
            diagnostic.Sequence = trigger->Sequence;
            diagnostic.OriginEpoch = trigger->OriginEpoch;
            diagnostic.StateRevision = trigger->StateRevision;
        }
        if (local != nullptr) {
            diagnostic.LocalState = local->Handle;
            diagnostic.Owner = local->Binding.Owner;
            diagnostic.World = local->Binding.World;
            diagnostic.StateRevision = local->StateRevision;
        }
        if (admission != nullptr) diagnostic.Admission = *admission;
        try {
            if (Diagnostics.size() == Config.MaxDiagnostics) {
                Diagnostics.erase(Diagnostics.begin());
                if (DroppedDiagnostics !=
                    std::numeric_limits<std::size_t>::max()) {
                    ++DroppedDiagnostics;
                }
            }
            Diagnostics.push_back(diagnostic);
        } catch (...) {
            if (DroppedDiagnostics != std::numeric_limits<std::size_t>::max()) {
                ++DroppedDiagnostics;
            }
        }
    }

    [[nodiscard]] WorkRecord* FindWork(AsyncWorkToken token) noexcept {
        if (!token.IsValid() || token.Provider != Provider ||
            token.Index >= Work.size()) {
            return nullptr;
        }
        auto& slot = Work[token.Index];
        return slot.Generation == token.Generation && slot.Record.has_value()
                   ? &*slot.Record
                   : nullptr;
    }

    [[nodiscard]] const WorkRecord* FindWork(
        AsyncWorkToken token) const noexcept {
        return const_cast<SharedState*>(this)->FindWork(token);
    }

    [[nodiscard]] TriggerRecord* FindTrigger(
        AsyncTriggerBindingHandle handle) noexcept {
        if (!handle.IsValid() || handle.Provider != Provider ||
            handle.Index >= Triggers.size()) {
            return nullptr;
        }
        auto& slot = Triggers[handle.Index];
        return slot.Generation == handle.Generation && slot.Record.has_value()
                   ? &*slot.Record
                   : nullptr;
    }

    [[nodiscard]] const TriggerRecord* FindTrigger(
        AsyncTriggerBindingHandle handle) const noexcept {
        return const_cast<SharedState*>(this)->FindTrigger(handle);
    }

    [[nodiscard]] ResultRecord* FindResult(
        AsyncResultHandle handle) noexcept {
        if (!handle.IsValid() || handle.Provider != Provider ||
            handle.Index >= Results.size()) {
            return nullptr;
        }
        auto& slot = Results[handle.Index];
        return slot.Generation == handle.Generation && slot.Record.has_value()
                   ? &*slot.Record
                   : nullptr;
    }

    [[nodiscard]] const ResultRecord* FindResult(
        AsyncResultHandle handle) const noexcept {
        return const_cast<SharedState*>(this)->FindResult(handle);
    }

    [[nodiscard]] LocalStateRecord* FindLocalState(
        AsyncLocalStateHandle handle) noexcept {
        if (!handle.IsValid() || handle.Provider != Provider ||
            handle.Index >= LocalStates.size()) {
            return nullptr;
        }
        auto& slot = LocalStates[handle.Index];
        return slot.Generation == handle.Generation && slot.Record.has_value()
                   ? &*slot.Record
                   : nullptr;
    }

    [[nodiscard]] const LocalStateRecord* FindLocalState(
        AsyncLocalStateHandle handle) const noexcept {
        return const_cast<SharedState*>(this)->FindLocalState(handle);
    }

    [[nodiscard]] bool CanReserveBudget(std::size_t bytes) const noexcept {
        return bytes <= Config.MaxBudgetBytes &&
               BudgetBytes <= Config.MaxBudgetBytes - bytes;
    }

    [[nodiscard]] static bool MatchesScope(
        ModuleGenerationOwner scopeOwner,
        AsyncWorldIdentity scopeWorld,
        ModuleGenerationOwner owner,
        AsyncWorldIdentity world) noexcept {
        return (!scopeOwner.IsValid() || scopeOwner == owner) &&
               (!scopeWorld.IsValid() || scopeWorld == world);
    }

    [[nodiscard]] bool IsQuiesced(
        ModuleGenerationOwner owner,
        AsyncWorldIdentity world) const noexcept {
        return std::any_of(
            Quiesced.begin(), Quiesced.end(), [&](const auto& scope) {
                return scope.Phase != AsyncQuiescePhase::Aborted &&
                       scope.Phase != AsyncQuiescePhase::Retired &&
                       MatchesScope(scope.Owner, scope.World, owner, world);
            });
    }

    [[nodiscard]] QuiescedScope* FindQuiesce(
        AsyncQuiesceToken token) noexcept {
        if (!token.IsValid() || token.Provider != Provider) return nullptr;
        const auto found = std::find_if(
            Quiesced.begin(), Quiesced.end(), [&](auto& scope) {
                return scope.Token == token;
            });
        return found == Quiesced.end() ? nullptr : &*found;
    }

    [[nodiscard]] const QuiescedScope* FindQuiesce(
        AsyncQuiesceToken token) const noexcept {
        return const_cast<SharedState*>(this)->FindQuiesce(token);
    }

    void ResetTriggerForRetirement(TriggerRecord& trigger) noexcept {
        if (trigger.Result.IsValid()) {
            const auto* result = FindResult(trigger.Result);
            if (result != nullptr && result->Borrows != 0) return;
        }
        TraceTrigger(trigger, ExecutionTraceKind::TriggerRetirementReset);
        trigger.State = AsyncTriggerState::Idle;
        trigger.Terminal = AsyncTerminalState::None;
        trigger.OriginEpoch = 0;
        trigger.Sequence = 0;
        trigger.Work = {};
        trigger.Result = {};
        std::fill(
            trigger.ConsumedTargets.begin(),
            trigger.ConsumedTargets.end(),
            false);
        std::fill(
            trigger.ClaimedTargets.begin(),
            trigger.ClaimedTargets.end(),
            0);
        trigger.StateRevision = Touch();
        trigger.LastStateChange = Clock;
    }

    std::size_t CountMatchingWork(
        ModuleGenerationOwner owner,
        AsyncWorldIdentity world) const noexcept {
        return static_cast<std::size_t>(std::count_if(
            Work.begin(), Work.end(), [&](const auto& slot) {
                return slot.Record.has_value() &&
                       MatchesScope(
                           owner,
                           world,
                           slot.Record->View.Owner,
                           slot.Record->View.World);
            }));
    }

    void CancelWorkRecord(
        WorkRecord& work,
        AsyncCancelReason reason) noexcept {
        work.Lifecycle.RequestCancellation();
        if (!work.Lifecycle.TryFinish(WorkOutcome::Cancelled)) return;
        ReleaseCompletionReservation(work);
        work.View.State = AsyncWorkState::Cancelling;
        work.View.CancelReason = reason;
        work.View.StateRevision = Touch();
        work.View.LastStateChange = Clock;
        work.View.State = AsyncWorkState::Cancelled;
        work.View.StateRevision = Touch();
        work.View.LastStateChange = Clock;
        SetTriggerTerminal(work, AsyncTerminalState::Cancelled);
    }

    void ReleaseCompletionReservation(WorkRecord& work) noexcept {
        if (work.CompletionReservation == 0) return;
        if (PendingCompletionReservations != 0) {
            --PendingCompletionReservations;
        }
        if (work.ResultReserved && PendingResultReservations != 0) {
            --PendingResultReservations;
        }
        work.CompletionReservation = 0;
        work.CompletionType = 0;
        work.CompletionVersion = 0;
        work.CompletionBytes = 0;
        work.CompletionFailed = false;
        work.ResultReserved = false;
        work.CompletionResultReservation.Reset();
    }

    void RestoreAfterCompletionAbort(WorkRecord& work) noexcept {
        ReleaseCompletionReservation(work);
        const auto quiesced = std::find_if(
            Quiesced.begin(), Quiesced.end(), [&](const auto& scope) {
                // Prepare only closes new admission and must remain abortable.
                // A failed completion inherits cancellation only after Commit.
                return (scope.Phase == AsyncQuiescePhase::CommittedRetiring ||
                        scope.Phase == AsyncQuiescePhase::ResidentRetiring) &&
                       MatchesScope(
                           scope.Owner, scope.World,
                           work.View.Owner, work.View.World);
            });
        if (quiesced != Quiesced.end()) {
            CancelWorkRecord(work, quiesced->Reason);
            return;
        }
        work.View.State = AsyncWorkState::Running;
        work.View.StateRevision = Touch();
        work.View.LastStateChange = Clock;
    }

    [[nodiscard]] static bool MatchesIdentity(
        std::uint64_t scopeExecutionSet,
        std::uint64_t scopePlanGeneration,
        std::uint64_t scopePartition,
        std::uint64_t executionSet,
        std::uint64_t planGeneration,
        std::uint64_t partition) noexcept {
        return (scopeExecutionSet == 0 || scopeExecutionSet == executionSet) &&
               (scopePlanGeneration == 0 ||
                scopePlanGeneration == planGeneration) &&
               (scopePartition == 0 || scopePartition == partition);
    }

    [[nodiscard]] std::size_t CountRetirementBlockers(
        ModuleGenerationOwner owner,
        AsyncWorldIdentity world,
        std::uint64_t executionSet = 0,
        std::uint64_t planGeneration = 0,
        std::uint64_t partition = 0) const noexcept {
        const auto matches = [&](ModuleGenerationOwner candidateOwner,
                                 AsyncWorldIdentity candidateWorld,
                                 std::uint64_t candidateExecutionSet,
                                 std::uint64_t candidatePlanGeneration,
                                 std::uint64_t candidatePartition) {
            return MatchesScope(owner, world, candidateOwner, candidateWorld) &&
                   MatchesIdentity(
                       executionSet,
                       planGeneration,
                       partition,
                       candidateExecutionSet,
                       candidatePlanGeneration,
                       candidatePartition);
        };
        std::size_t blockers = 0;
        blockers += static_cast<std::size_t>(std::count_if(
            Work.begin(), Work.end(), [&](const auto& slot) {
                return slot.Record.has_value() &&
                       matches(
                           slot.Record->View.Owner,
                           slot.Record->View.World,
                           slot.Record->View.ExecutionSet,
                           slot.Record->View.PlanGeneration,
                           slot.Record->View.Partition);
            }));
        blockers += static_cast<std::size_t>(std::count_if(
            Triggers.begin(), Triggers.end(), [&](const auto& slot) {
                return slot.Record.has_value() &&
                       matches(
                           slot.Record->Spec.Owner,
                           slot.Record->Spec.World,
                           slot.Record->Spec.ExecutionSet,
                           slot.Record->Spec.PlanGeneration,
                           slot.Record->Spec.Partition);
            }));
        blockers += static_cast<std::size_t>(std::count_if(
            Results.begin(), Results.end(), [&](const auto& slot) {
                return slot.Record.has_value() &&
                       matches(
                           slot.Record->Owner,
                           slot.Record->World,
                           slot.Record->ExecutionSet,
                           slot.Record->PlanGeneration,
                           slot.Record->Partition);
            }));
        blockers += static_cast<std::size_t>(std::count_if(
            LocalStates.begin(), LocalStates.end(), [&](const auto& slot) {
                return slot.Record.has_value() &&
                       matches(
                           slot.Record->Binding.Owner,
                           slot.Record->Binding.World,
                           slot.Record->Binding.ExecutionSet,
                           slot.Record->Binding.PlanGeneration,
                           slot.Record->Binding.Partition);
            }));
        return blockers;
    }

    Result<AsyncWorkToken> AllocateWork(
        AsyncWorkRequest request,
        AsyncTriggerBindingHandle trigger,
        AsyncWorkState initialState,
        AsyncTaskGroupRuntime* sourceArena = nullptr) {
        if (!request.Owner.IsValid() || !request.World.IsValid() ||
            !request.Producer.IsValid() || request.OriginEpoch == 0 ||
            request.Sequence == 0 || !request.CodeLifetime) {
            return Result<AsyncWorkToken>::Failure(
                "async.work_identity_invalid",
                "Async work requires an owner, World, producer, origin Epoch, sequence, and code lifetime.");
        }
        std::size_t chargedBudgetBytes = 0;
        if (!TryComputeAsyncHostWorkCharge(
                AsyncHostWorkChargeKind::WorkToken,
                request.BudgetBytes,
                chargedBudgetBytes)) {
            return Result<AsyncWorkToken>::Failure(
                "async.work_charge_overflow",
                "The WorkToken base charge and declared payload overflow the Host byte domain.");
        }
        AsyncAdmissionReservation grantReservation;
        const bool grantSupplied = request.Grant.PlanFingerprint != 0 ||
            request.Grant.Scope.IsValid();
        if (grantSupplied) {
            if (request.Grant.Scope != request.World) {
                AddDiagnostic(AsyncDiagnosticKind::InvalidIdentity);
                return Result<AsyncWorkToken>::Failure(
                    "async.work_grant_scope_mismatch",
                    "The WorkToken scope does not match its immutable Host grant.");
            }
            AsyncAdmissionBackpressure backpressure;
            auto reserved = Admission->Reserve(
                request.Owner, request.Grant,
                AsyncAdmissionResource::WorkBytes,
                chargedBudgetBytes, &backpressure);
            if (!reserved) {
                AddDiagnostic(
                    AsyncDiagnosticKind::Backpressure, nullptr, nullptr,
                    nullptr,
                    backpressure.IsValid() ? &backpressure : nullptr);
                return Result<AsyncWorkToken>::Failure(reserved.GetError());
            }
            grantReservation = std::move(reserved).Value();
        }
        if (!CanReserveBudget(chargedBudgetBytes)) {
            AddDiagnostic(AsyncDiagnosticKind::Backpressure);
            return Result<AsyncWorkToken>::Failure(
                "async.work_budget_exhausted",
                "The bounded async work budget is exhausted.");
        }
        const auto slot = std::find_if(
            Work.begin(), Work.end(), [](const auto& item) {
                return item.Generation != 0 && !item.Record.has_value();
            });
        if (slot == Work.end()) {
            AddDiagnostic(AsyncDiagnosticKind::Backpressure);
            return Result<AsyncWorkToken>::Failure(
                "async.work_capacity_exhausted",
                "The bounded WorkToken registry is full.");
        }
        const auto index = static_cast<std::uint32_t>(slot - Work.begin());
        const AsyncWorkToken token{index, slot->Generation, Provider};
        WorkRecord record;
        record.View = AsyncWorkSnapshot{
            token,
            initialState,
            request.Owner,
            request.World,
            request.Producer,
            request.OriginEpoch,
            request.Sequence,
            0,
            0,
            AsyncCancelReason::Explicit,
            request.DrainBeforeCommit,
            request.BudgetBytes,
            {},
            request.ExecutionSet,
            request.PlanGeneration,
            request.Partition,
            request.ParentCommand,
            0,
            0,
        };
        if (request.ExternalSource != nullptr) {
            AsyncTaskGroupRequest callback;
            callback.Owner = request.Owner;
            callback.World = request.World;
            callback.ParentCommand = request.ParentCommand;
            callback.ParentWork = record.View.Token;
            callback.CodeLifetime = request.CodeLifetime;
            callback.ExecutionSet = request.ExecutionSet;
            callback.PlanGeneration = request.PlanGeneration;
            callback.Partition = request.Partition;
            callback.OriginEpoch = request.OriginEpoch;
            callback.Grant = request.Grant;
            auto source = ExternalWorkSource::Prepare(*request.ExternalSource, sourceArena, std::move(callback));
            if (!source) return Result<AsyncWorkToken>::Failure(source.GetError());
            record.Source = std::move(source).Value();
            static_cast<void>(record.Lifecycle.TryBeginExecution());
        }
        record.Kind = request.Kind;
        record.Trigger = trigger;
        record.CodeLifetime = std::move(request.CodeLifetime);
        record.Grant = request.Grant;
        record.ChargedBudgetBytes = chargedBudgetBytes;
        record.WorkBudgetReservation = std::move(grantReservation);
        slot->Record.emplace(std::move(record));
        if (slot->Record->Source) slot->Record->Source->Activate();
        slot->Record->View.StateRevision = Touch();
        slot->Record->View.LastStateChange = Clock;
        if (const auto* triggerRecord = FindTrigger(trigger)) {
            slot->Record->View.Trigger = triggerRecord->Spec.Trigger;
        }
        BudgetBytes += chargedBudgetBytes;
        return Result<AsyncWorkToken>::Success(token);
    }

    Result<AsyncResultHandle> AllocateResult(
        WorkRecord& work,
        std::shared_ptr<ResultStorage> storage) {
        const auto slot = std::find_if(
            Results.begin(), Results.end(), [](const auto& item) {
                return item.Generation != 0 && !item.Record.has_value();
            });
        if (slot == Results.end()) {
            AddDiagnostic(AsyncDiagnosticKind::Backpressure, &work.View);
            return Result<AsyncResultHandle>::Failure(
                "async.result_capacity_exhausted",
                "The bounded ResultRecord registry is full.");
        }
        try {
            const auto index =
                static_cast<std::uint32_t>(slot - Results.begin());
            const AsyncResultHandle handle{index, slot->Generation, Provider};
            ResultRecord record;
            record.Handle = handle;
            record.Work = work.View.Token;
            record.Owner = work.View.Owner;
            record.World = work.View.World;
            record.Sequence = work.View.Sequence;
            record.Type = storage->Payload.Type;
            record.Version = storage->Payload.Version;
            record.Bytes = std::shared_ptr<const std::vector<std::byte>>(
                storage, &storage->Payload.Bytes);
            record.ExecutionSet = work.View.ExecutionSet;
            record.PlanGeneration = work.View.PlanGeneration;
            record.Partition = work.View.Partition;
            slot->Record.emplace(std::move(record));
            return Result<AsyncResultHandle>::Success(handle);
        } catch (...) {
            return Result<AsyncResultHandle>::Failure(
                "async.result_allocation_failed",
                "The Host could not retain the immutable async result.");
        }
    }

    void SetTriggerTerminal(
        WorkRecord& work,
        AsyncTerminalState terminal,
        AsyncResultHandle result = {}) noexcept {
        auto* trigger = FindTrigger(work.Trigger);
        if (trigger == nullptr || trigger->State != AsyncTriggerState::Armed ||
            trigger->Work != work.View.Token ||
            trigger->Sequence != work.View.Sequence) {
            return;
        }
        trigger->State = AsyncTriggerState::Open;
        trigger->Terminal = terminal;
        trigger->Result = result;
        trigger->StateRevision = Touch();
        trigger->LastStateChange = Clock;
        TraceTrigger(*trigger, ExecutionTraceKind::TriggerTerminal);
    }

    void TryResetTrigger(TriggerRecord& trigger) noexcept {
        if (trigger.State != AsyncTriggerState::Open ||
            std::any_of(
                trigger.ConsumedTargets.begin(),
                trigger.ConsumedTargets.end(),
                [](bool consumed) { return !consumed; })) {
            return;
        }
        const auto* result = FindResult(trigger.Result);
        if (result != nullptr && result->Borrows != 0) return;
        TraceTrigger(trigger, ExecutionTraceKind::TriggerReset);
        trigger.State = AsyncTriggerState::Idle;
        trigger.Terminal = AsyncTerminalState::None;
        trigger.OriginEpoch = 0;
        trigger.Sequence = 0;
        trigger.Work = {};
        trigger.Result = {};
        std::fill(
            trigger.ConsumedTargets.begin(),
            trigger.ConsumedTargets.end(),
            false);
        trigger.StateRevision = Touch();
        trigger.LastStateChange = Clock;
    }

    void ReleaseBorrow(AsyncResultHandle handle) noexcept {
        std::scoped_lock lock(Mutex);
        auto* result = FindResult(handle);
        if (result == nullptr || result->Borrows == 0) return;
        --result->Borrows;
        static_cast<void>(Touch());
        const auto* work = FindWork(result->Work);
        if (work != nullptr) {
            auto* trigger = FindTrigger(work->Trigger);
            if (trigger != nullptr && trigger->Work == work->View.Token &&
                trigger->Result == handle) TryResetTrigger(*trigger);
        }
    }

    void RememberRetiredWork(const WorkRecord& work) noexcept {
        try {
            if (RetiredWork.size() == RetiredWorkCapacity) {
                RetiredWork.pop_front();
            }
            RetiredWork.push_back(RetiredWorkTombstone{
                work.View.Token, work.View.Sequence, work.View.State});
        } catch (...) {
        }
    }

    [[nodiscard]] const RetiredWorkTombstone* FindRetiredWork(
        AsyncWorkToken token) const noexcept {
        const auto found = std::find_if(
            RetiredWork.begin(), RetiredWork.end(), [&](const auto& item) {
                return item.Work == token;
            });
        return found == RetiredWork.end() ? nullptr : &*found;
    }

    const std::uint64_t Provider;
    AsyncRuntimeConfig Config;
    mutable std::mutex Mutex;
    std::vector<WorkSlot> Work;
    std::vector<TriggerSlot> Triggers;
    std::vector<ResultSlot> Results;
    std::vector<LocalStateSlot> LocalStates;
    std::deque<QueuedCompletion> Completions;
    std::deque<RetiredWorkTombstone> RetiredWork;
    std::size_t RetiredWorkCapacity = 1;
    std::vector<QuiescedScope> Quiesced;
    std::vector<AsyncDiagnosticRecord> Diagnostics;
    std::shared_ptr<AsyncProgressSignal> ProgressSignal;
    std::shared_ptr<AsyncAdmissionLedger> Admission;
    std::uint64_t Revision = 1;
    std::uint64_t Clock = 1;
    std::uint64_t LastProgress = 1;
    std::uint32_t NextQuiesceIndex = 0;
    std::uint32_t NextQuiesceGeneration = 1;
    std::uint64_t NextCompletionReservation = 1;
    std::size_t BudgetBytes = 0;
    std::size_t PendingCompletionReservations = 0;
    std::size_t PendingResultReservations = 0;
    std::size_t DroppedDiagnostics = 0;
};

AsyncExecutionRuntime::AsyncExecutionRuntime(
    std::uint64_t provider,
    AsyncRuntimeConfig config,
    std::shared_ptr<AsyncProgressSignal> progressSignal,
    std::shared_ptr<AsyncAdmissionLedger> admission)
    : _state(std::make_shared<SharedState>(
          provider, config, std::move(progressSignal), std::move(admission))) {}

AsyncExecutionRuntime::~AsyncExecutionRuntime() = default;

void AsyncExecutionRuntime::SetExecutionTrace(std::shared_ptr<ExecutionTraceSession> trace, std::uint64_t graph) noexcept {
#if TYE_KERNEL_EXECUTION_DIAGNOSTICS
    {
        std::scoped_lock lock(_state->Mutex);
        _state->Trace.swap(trace);
        _state->TraceGraph = graph;
    }
    // A replaced pool may return its Diagnostic reservation; do so outside runtime lock.
#endif
}

std::uint64_t AsyncExecutionRuntime::Provider() const noexcept {
    return _state == nullptr ? 0 : _state->Provider;
}

Result<AsyncTriggerBindingHandle>
AsyncExecutionRuntime::RegisterTriggerBinding(
    AsyncTriggerBindingSpec binding) {
    auto state = _state;
    std::scoped_lock lock(state->Mutex);
    if (binding.Trigger == 0 || binding.PlanGeneration == 0 ||
        !binding.Owner.IsValid() || !binding.World.IsValid() ||
        !binding.Producer.IsValid() ||
        !binding.ReleaseCheckPoint.IsValid() || binding.Targets.empty() ||
        binding.QueueDepth != 1 || !binding.CodeLifetime) {
        state->AddDiagnostic(AsyncDiagnosticKind::InvalidIdentity);
        return Result<AsyncTriggerBindingHandle>::Failure(
            "async.trigger_binding_invalid",
            "A Trigger binding requires stable plan, owner, World, producer, CheckPoint, target, lifetime, and single-flight depth.");
    }
    if (state->IsQuiesced(binding.Owner, binding.World)) {
        state->AddDiagnostic(AsyncDiagnosticKind::Quiesced);
        return Result<AsyncTriggerBindingHandle>::Failure(
            "async.trigger_quiesced",
            "Trigger binding admission is closed for this owner and World.");
    }
    if (std::any_of(
            binding.Targets.begin(), binding.Targets.end(), [&](const auto& target) {
                return !target.Target.IsValid() ||
                       target.Target == binding.Producer;
            })) {
        return Result<AsyncTriggerBindingHandle>::Failure(
            "async.trigger_target_invalid",
            "A Trigger target must be valid and distinct from its producer.");
    }
    for (std::size_t index = 0; index < binding.Targets.size(); ++index) {
        for (std::size_t other = index + 1;
             other < binding.Targets.size(); ++other) {
            if (binding.Targets[index].Target ==
                binding.Targets[other].Target) {
                return Result<AsyncTriggerBindingHandle>::Failure(
                    "async.trigger_target_duplicate",
                    "A Trigger binding cannot contain the same target twice.");
            }
        }
    }
    if (std::any_of(
            state->Triggers.begin(), state->Triggers.end(),
            [&](const auto& slot) {
                return slot.Record.has_value() &&
                       slot.Record->Spec.Trigger == binding.Trigger &&
                       (slot.Record->Spec.SourceHost == binding.SourceHost ||
                        slot.Record->Spec.Producer == binding.Producer) &&
                       slot.Record->Spec.PlanGeneration ==
                           binding.PlanGeneration &&
                       slot.Record->Spec.World == binding.World;
            })) {
        return Result<AsyncTriggerBindingHandle>::Failure(
            "async.trigger_binding_duplicate",
            "A plan cannot register the same World Trigger identity twice.");
    }
    const auto slot = std::find_if(
        state->Triggers.begin(), state->Triggers.end(), [](const auto& item) {
            return item.Generation != 0 && !item.Record.has_value();
        });
    if (slot == state->Triggers.end()) {
        state->AddDiagnostic(AsyncDiagnosticKind::Backpressure);
        return Result<AsyncTriggerBindingHandle>::Failure(
            "async.trigger_capacity_exhausted",
            "The bounded Trigger binding registry is full.");
    }
    try {
        const auto index =
            static_cast<std::uint32_t>(slot - state->Triggers.begin());
        const AsyncTriggerBindingHandle handle{
            index, slot->Generation, state->Provider};
        SharedState::TriggerRecord record;
        record.Handle = handle;
        // Prepare every fallible array before transferring the code owner.
        // On failure binding is still a parameter, destroyed after the runtime
        // lock; its deleter may synchronously query this same runtime.
        record.ConsumedTargets.resize(binding.Targets.size(), false);
        record.ClaimedTargets.resize(binding.Targets.size(), 0);
        record.Spec = std::move(binding);
        slot->Record.emplace(std::move(record));
        slot->Record->StateRevision = state->Touch();
        slot->Record->LastStateChange = state->Clock;
        return Result<AsyncTriggerBindingHandle>::Success(handle);
    } catch (...) {
        return Result<AsyncTriggerBindingHandle>::Failure(
            "async.trigger_allocation_failed",
            "The Host could not retain Trigger runtime state.");
    }
}

Result<AsyncLocalStateHandle> AsyncExecutionRuntime::BindLocalState(
    AsyncLocalStateBinding binding) {
    auto state = _state;
    std::scoped_lock lock(state->Mutex);
    if (!binding.Owner.IsValid() || !binding.World.IsValid() ||
        !binding.Command.IsValid() || binding.StateType == 0 ||
        !binding.CodeLifetime) {
        state->AddDiagnostic(AsyncDiagnosticKind::InvalidIdentity);
        return Result<AsyncLocalStateHandle>::Failure(
            "async.local_state_binding_invalid",
            "Local state requires an owner, World, Command, type, and code lifetime.");
    }
    std::size_t chargedBudgetBytes = 0;
    if (!TryComputeAsyncHostWorkCharge(
            AsyncHostWorkChargeKind::LocalState,
            binding.BudgetBytes,
            chargedBudgetBytes)) {
        return Result<AsyncLocalStateHandle>::Failure(
            "async.local_state_charge_overflow",
            "The LocalState base charge and declared state bytes overflow the Host byte domain.");
    }
    AsyncAdmissionReservation grantReservation;
    const bool grantSupplied = binding.Grant.PlanFingerprint != 0 ||
        binding.Grant.Scope.IsValid();
    if (grantSupplied) {
        if (binding.Grant.Scope != binding.World) {
            state->AddDiagnostic(AsyncDiagnosticKind::InvalidIdentity);
            return Result<AsyncLocalStateHandle>::Failure(
                "async.local_state_grant_scope_mismatch",
                "The LocalState scope does not match its immutable Host grant.");
        }
        AsyncAdmissionBackpressure backpressure;
        auto reserved = state->Admission->Reserve(
            binding.Owner, binding.Grant,
            AsyncAdmissionResource::WorkBytes,
            chargedBudgetBytes, &backpressure);
        if (!reserved) {
            state->AddDiagnostic(
                AsyncDiagnosticKind::Backpressure, nullptr, nullptr, nullptr,
                backpressure.IsValid() ? &backpressure : nullptr);
            return Result<AsyncLocalStateHandle>::Failure(reserved.GetError());
        }
        grantReservation = std::move(reserved).Value();
    }
    if (state->IsQuiesced(binding.Owner, binding.World)) {
        state->AddDiagnostic(AsyncDiagnosticKind::Quiesced);
        return Result<AsyncLocalStateHandle>::Failure(
            "async.local_state_quiesced",
            "LocalState admission is closed for this owner and World.");
    }
    if (!state->CanReserveBudget(chargedBudgetBytes)) {
        state->AddDiagnostic(AsyncDiagnosticKind::Backpressure);
        return Result<AsyncLocalStateHandle>::Failure(
            "async.local_state_budget_exhausted",
            "The bounded async state budget is exhausted.");
    }
    const auto slot = std::find_if(
        state->LocalStates.begin(), state->LocalStates.end(),
        [](const auto& item) { return item.Generation != 0 && !item.Record.has_value(); });
    if (slot == state->LocalStates.end()) {
        return Result<AsyncLocalStateHandle>::Failure(
            "async.local_state_capacity_exhausted",
            "The bounded LocalState registry is full.");
    }
    const auto index =
        static_cast<std::uint32_t>(slot - state->LocalStates.begin());
    const AsyncLocalStateHandle handle{
        index, slot->Generation, state->Provider};
    const auto initialValue = binding.InitialValue;
    SharedState::LocalStateRecord record;
    record.Handle = handle;
    record.Binding = std::move(binding);
    record.Value = initialValue;
    record.StateRevision = 0;
    record.LastStateChange = 0;
    record.ChargedBudgetBytes = chargedBudgetBytes;
    record.BudgetReservation = std::move(grantReservation);
    slot->Record.emplace(std::move(record));
    slot->Record->StateRevision = state->Touch();
    slot->Record->LastStateChange = state->Clock;
    state->BudgetBytes += chargedBudgetBytes;
    return Result<AsyncLocalStateHandle>::Success(handle);
}

Result<AsyncWorkToken> AsyncExecutionRuntime::BeginWork(
    AsyncWorkRequest request) {
    auto state = _state;
    std::scoped_lock lock(state->Mutex);
    if (state->IsQuiesced(request.Owner, request.World)) {
        state->AddDiagnostic(AsyncDiagnosticKind::Quiesced);
        return Result<AsyncWorkToken>::Failure(
            "async.work_quiesced",
            "WorkToken admission is closed for this owner and World.");
    }
    return state->AllocateWork(
        std::move(request), {}, AsyncWorkState::Registered);
}

const WorkLifecycle* AsyncExecutionRuntime::ExternalCancellationContext(
    AsyncWorkToken token, std::uint64_t sequence) const noexcept {
    std::scoped_lock lock(_state->Mutex);
    const auto* work = _state->FindWork(token);
    if (work == nullptr || work->View.Sequence != sequence ||
        work->Lifecycle.ActiveExecutors() != 1 || work->ExternalExitRequested) {
        return nullptr;
    }
    return &work->Lifecycle;
}

Result<void> AsyncExecutionRuntime::RequestExternalExit(
    AsyncWorkToken token, std::uint64_t sequence) {
    std::scoped_lock lock(_state->Mutex);
    auto* work = _state->FindWork(token);
    if (work == nullptr || work->View.Sequence != sequence ||
        work->Lifecycle.ActiveExecutors() != 1) {
        return Result<void>::Failure("async.external_execution_stale",
            "The external exit declaration references no registered execution.");
    }
    work->ExternalExitRequested = true;
    // Do NOT decrement the executor. The C caller will still return into its DSO.
    return Result<void>::Success();
}

void AsyncExecutionRuntime::PollExternalSources() noexcept {
    // Fixed-capacity slot array. Copy one registration under the owner lock,
    // execute adapter callbacks outside it, then validate the same generation.
    const auto state = _state;
    for (std::size_t index = 0; index < state->Work.size(); ++index) {
        std::shared_ptr<ExternalWorkSource> source;
        AsyncWorkToken token;
        bool cancel = false;
        bool lastAccessDeclared = false;
        {
            std::scoped_lock lock(state->Mutex);
            const auto& slot = state->Work[index];
            if (!slot.Record || !slot.Record->Source || slot.Record->Lifecycle.ActiveExecutors() == 0) continue;
            source = slot.Record->Source;
            token = slot.Record->View.Token;
            cancel = slot.Record->Lifecycle.IsCancellationRequested();
            lastAccessDeclared = slot.Record->ExternalExitRequested;
        }
        if (!source->Poll(cancel, lastAccessDeclared)) continue;
        {
            std::scoped_lock lock(state->Mutex);
            auto* work = state->FindWork(token);
            if (work != nullptr && work->Source == source && work->Lifecycle.ActiveExecutors() != 0) {
                static_cast<void>(work->Lifecycle.ConfirmExecutionExited());
            }
        }
        // Last source/pin reference is dropped in Host code outside the lock.
    }
}

Result<void> AsyncExecutionRuntime::StartWork(AsyncWorkToken token) {
    auto state = _state;
    std::scoped_lock lock(state->Mutex);
    auto* work = state->FindWork(token);
    if (work == nullptr) {
        state->AddDiagnostic(AsyncDiagnosticKind::WrongGeneration);
        return Result<void>::Failure(
            "async.work_token_stale",
            "The WorkToken does not identify a live Host record.");
    }
    if (work->View.State != AsyncWorkState::Registered) {
        return Result<void>::Failure(
            "async.work_start_invalid",
            "Only registered work can enter Running.");
    }
    work->View.State = AsyncWorkState::Running;
    work->View.StateRevision = state->Touch();
    work->View.LastStateChange = state->Clock;
    return Result<void>::Success();
}

    Result<AsyncArmResult> AsyncExecutionRuntime::ArmTrigger(
    AsyncTriggerBindingHandle binding,
    AsyncArmRequest request,
    AsyncTaskGroupRuntime* sourceArena) {
    auto state = _state;
    std::scoped_lock lock(state->Mutex);
    auto* trigger = state->FindTrigger(binding);
    if (trigger == nullptr) {
        state->AddDiagnostic(AsyncDiagnosticKind::WrongGeneration);
        return Result<AsyncArmResult>::Failure(
            "async.trigger_binding_stale",
            "The Trigger binding does not identify this execution runtime.");
    }
    if (request.Owner != trigger->Spec.Owner) {
        state->AddDiagnostic(
            AsyncDiagnosticKind::WrongGeneration, nullptr, trigger);
        return Result<AsyncArmResult>::Failure(
            "async.trigger_owner_mismatch",
            "Only the Trigger binding's exact module generation may arm it.");
    }
    if (request.World != trigger->Spec.World) {
        state->AddDiagnostic(
            AsyncDiagnosticKind::WrongWorld, nullptr, trigger);
        return Result<AsyncArmResult>::Failure(
            "async.trigger_world_mismatch",
            "Only the Trigger binding's World may arm it.");
    }
    if (request.Producer != trigger->Spec.Producer) {
        state->AddDiagnostic(
            AsyncDiagnosticKind::InvalidIdentity, nullptr, trigger);
        return Result<AsyncArmResult>::Failure(
            "async.trigger_producer_mismatch",
            "Only the statically bound Producer may arm this Trigger.");
    }
    if (request.OriginEpoch == 0) {
        return Result<AsyncArmResult>::Failure(
            "async.trigger_origin_epoch_invalid",
            "A Trigger activation requires a non-zero origin Epoch.");
    }
    if (state->IsQuiesced(request.Owner, request.World)) {
        state->AddDiagnostic(
            AsyncDiagnosticKind::Quiesced, nullptr, trigger);
        return Result<AsyncArmResult>::Failure(
            "async.trigger_quiesced",
            "Trigger activation is closed for this owner and World.");
    }
    if (trigger->State != AsyncTriggerState::Idle) {
        state->AddDiagnostic(
            AsyncDiagnosticKind::Backpressure, nullptr, trigger);
        return Result<AsyncArmResult>::Failure(
            "async.trigger_single_flight_busy",
            "The previous Trigger activation has not completed and drained.");
    }
    const auto sequence = trigger->NextSequence;
    if (sequence == 0) {
        return Result<AsyncArmResult>::Failure(
            "async.trigger_sequence_exhausted", "Trigger sequences are exhausted.");
    }
    auto work = state->AllocateWork(
        AsyncWorkRequest{
            request.Owner,
            request.World,
            request.Producer,
            request.OriginEpoch,
            sequence,
            request.Kind,
            request.DrainBeforeCommit,
            request.BudgetBytes,
            trigger->Spec.CodeLifetime,
            request.ExecutionSet == 0 ? trigger->Spec.ExecutionSet
                                      : request.ExecutionSet,
            request.PlanGeneration == 0 ? trigger->Spec.PlanGeneration
                                        : request.PlanGeneration,
            request.Partition == 0 ? trigger->Spec.Partition
                                   : request.Partition,
            request.ParentCommand,
            request.Grant,
            request.ExternalSource,
        },
        binding,
        AsyncWorkState::Running, sourceArena);
    if (!work) {
        return Result<AsyncArmResult>::Failure(work.GetError());
    }
    // A compiled Trigger binding can be reused by a new ActiveExecutionSet.
    // Publish the active occurrence identity and consume its sequence only
    // after Work admission succeeds.
    const auto& admitted = state->FindWork(work.Value())->View;
    trigger->Spec.ExecutionSet = admitted.ExecutionSet;
    trigger->Spec.PlanGeneration = admitted.PlanGeneration;
    trigger->Spec.Partition = admitted.Partition;
    AdvanceIdentity(trigger->NextSequence);
    trigger->State = AsyncTriggerState::Armed;
    trigger->Terminal = AsyncTerminalState::None;
    trigger->OriginEpoch = request.OriginEpoch;
    trigger->Sequence = sequence;
    trigger->Work = work.Value();
    trigger->Result = {};
    std::fill(
        trigger->ConsumedTargets.begin(),
        trigger->ConsumedTargets.end(),
        false);
    std::fill(
        trigger->ClaimedTargets.begin(),
        trigger->ClaimedTargets.end(),
        0);
    trigger->StateRevision = state->Touch();
    trigger->LastStateChange = state->Clock;
    state->TraceTrigger(*trigger, ExecutionTraceKind::TriggerArmed);
    return Result<AsyncArmResult>::Success(
        AsyncArmResult{work.Value(), sequence});
}

Result<AsyncCompletionReservation> AsyncExecutionRuntime::ReserveCompletion(
    AsyncWorkToken token,
    std::uint64_t sequence,
    TypeId type,
    std::uint32_t version,
    std::size_t bytes,
    bool failed) {
    auto state = _state;
    std::scoped_lock lock(state->Mutex);
    auto* work = state->FindWork(token);
    if (work == nullptr) {
        if (const auto* retired = state->FindRetiredWork(token);
            retired != nullptr) {
            if (sequence != retired->Sequence) {
                state->AddDiagnostic(AsyncDiagnosticKind::WrongSequence);
                return Result<AsyncCompletionReservation>::Failure(
                    "async.completion_sequence_mismatch",
                    "Completion does not match the retired WorkToken sequence.");
            }
            if (retired->Terminal == AsyncWorkState::Cancelled) {
                state->AddDiagnostic(AsyncDiagnosticKind::LateCompletion);
                return Result<AsyncCompletionReservation>::Failure(
                    "async.completion_late",
                    "Completion arrived after cancellation and Host retirement.");
            }
            state->AddDiagnostic(AsyncDiagnosticKind::DuplicateCompletion);
            return Result<AsyncCompletionReservation>::Failure(
                "async.completion_duplicate",
                "Completion references an already retired terminal WorkToken.");
        }
        state->AddDiagnostic(AsyncDiagnosticKind::WrongGeneration);
        return Result<AsyncCompletionReservation>::Failure(
            "async.completion_token_stale",
            "Completion references a stale WorkToken.");
    }
    if (sequence == 0 || sequence != work->View.Sequence) {
        state->AddDiagnostic(
            AsyncDiagnosticKind::WrongSequence, &work->View);
        return Result<AsyncCompletionReservation>::Failure(
            "async.completion_sequence_mismatch",
            "Completion does not match the WorkToken sequence.");
    }
    if (work->View.State == AsyncWorkState::Completed ||
        work->View.State == AsyncWorkState::Failed ||
        work->View.State == AsyncWorkState::Completing) {
        state->AddDiagnostic(
            AsyncDiagnosticKind::DuplicateCompletion, &work->View);
        return Result<AsyncCompletionReservation>::Failure(
            "async.completion_duplicate",
            "Work already has a completion terminal state.");
    }
    if (work->View.State == AsyncWorkState::Cancelling ||
        work->View.State == AsyncWorkState::Cancelled) {
        state->AddDiagnostic(
            AsyncDiagnosticKind::LateCompletion, &work->View);
        return Result<AsyncCompletionReservation>::Failure(
            "async.completion_late",
            "Completion arrived after cancellation won the terminal race.");
    }
    if (work->View.State != AsyncWorkState::Running) {
        return Result<AsyncCompletionReservation>::Failure(
            "async.completion_before_start",
            "Only running work can submit completion.");
    }
    if ((failed && (type != 0 || version != 0 || bytes != 0)) ||
        (!failed && (type != 0 || version != 0 || bytes != 0) &&
         (type == 0 || version == 0))) {
        return Result<AsyncCompletionReservation>::Failure(
            "async.result_identity_invalid",
            "A completion result requires both TypeId and version.");
    }
    if (bytes > AsyncHostSingleResultLimitBytes) {
        state->AddDiagnostic(
            AsyncDiagnosticKind::Backpressure, &work->View);
        return Result<AsyncCompletionReservation>::Failure(
            "async.result_size_limit_exceeded",
            "The completion result exceeds the Host single-result byte limit.");
    }
    if (state->Completions.size() >= state->Config.MaxCompletionQueue ||
        state->PendingCompletionReservations >=
            state->Config.MaxCompletionQueue - state->Completions.size()) {
        state->AddDiagnostic(
            AsyncDiagnosticKind::Backpressure, &work->View);
        return Result<AsyncCompletionReservation>::Failure(
            "async.completion_queue_backpressure",
            "The Host-owned completion queue is full.");
    }
    const bool resultReserved = !failed && (type != 0 || version != 0 || bytes != 0);
    if (resultReserved) {
        const auto occupied = static_cast<std::size_t>(std::count_if(
            state->Results.begin(), state->Results.end(),
            [](const auto& slot) { return slot.Generation == 0 || slot.Record.has_value(); }));
        if (occupied >= state->Results.size() ||
            state->PendingResultReservations >=
                state->Results.size() - occupied) {
            state->AddDiagnostic(
                AsyncDiagnosticKind::Backpressure, &work->View);
            return Result<AsyncCompletionReservation>::Failure(
                "async.result_capacity_exhausted",
                "The bounded ResultRecord registry has no reservable slot.");
        }
    }
    AsyncAdmissionReservation resultBudgetReservation;
    const bool grantSupplied = work->Grant.PlanFingerprint != 0 ||
        work->Grant.Scope.IsValid();
    if (resultReserved && bytes != 0 && grantSupplied) {
        AsyncAdmissionBackpressure backpressure;
        auto reserved = state->Admission->Reserve(
            work->View.Owner, work->Grant,
            AsyncAdmissionResource::ResultBytes,
            bytes, &backpressure);
        if (!reserved) {
            state->AddDiagnostic(
                AsyncDiagnosticKind::Backpressure, &work->View, nullptr,
                nullptr,
                backpressure.IsValid() ? &backpressure : nullptr);
            return Result<AsyncCompletionReservation>::Failure(reserved.GetError());
        }
        resultBudgetReservation = std::move(reserved).Value();
    }
    const auto reservationId = TakeIdentity(state->NextCompletionReservation);
    if (reservationId == 0) {
        return Result<AsyncCompletionReservation>::Failure(
            "async.completion_identity_exhausted", "Completion reservation identities are exhausted.");
    }
    ++state->PendingCompletionReservations;
    if (resultReserved) ++state->PendingResultReservations;
    work->CompletionReservation = reservationId;
    work->CompletionType = type;
    work->CompletionVersion = version;
    work->CompletionBytes = bytes;
    work->CompletionFailed = failed;
    work->ResultReserved = resultReserved;
    work->CompletionResultReservation =
        std::move(resultBudgetReservation);
    work->View.State = AsyncWorkState::Completing;
    work->View.StateRevision = state->Touch();
    work->View.LastStateChange = state->Clock;

    AsyncCompletionReservation reservation;
    reservation._provider = state->Provider;
    reservation._reservation = reservationId;
    reservation._work = token;
    reservation._sequence = sequence;
    reservation._type = type;
    reservation._version = version;
    reservation._bytes = bytes;
    reservation._failed = failed;
    reservation._resultReserved = resultReserved;
    return Result<AsyncCompletionReservation>::Success(
        std::move(reservation));
}

Result<void> AsyncExecutionRuntime::CommitCompletion(
    AsyncCompletionReservation reservation,
    AsyncResultPayload payload) {
    auto state = _state;
    std::scoped_lock lock(state->Mutex);
    auto* work = state->FindWork(reservation._work);
    const bool matches = reservation.IsValid() &&
        reservation._provider == state->Provider && work != nullptr &&
        work->View.Sequence == reservation._sequence &&
        work->View.State == AsyncWorkState::Completing &&
        work->CompletionReservation == reservation._reservation &&
        work->CompletionType == reservation._type &&
        work->CompletionVersion == reservation._version &&
        work->CompletionBytes == reservation._bytes &&
        work->CompletionFailed == reservation._failed &&
        work->ResultReserved == reservation._resultReserved;
    if (!matches) {
        return Result<void>::Failure(
            "async.completion_reservation_stale",
            "The completion reservation was aborted, consumed, or superseded.");
    }
    const bool payloadMatches =
        payload.Type == reservation._type &&
        payload.Version == reservation._version &&
        payload.Bytes.size() == reservation._bytes &&
        (!reservation._failed ||
         (payload.Type == 0 && payload.Version == 0 && payload.Bytes.empty()));
    if (!payloadMatches) {
        std::vector<std::byte>().swap(payload.Bytes);
        state->RestoreAfterCompletionAbort(*work);
        if (state->ProgressSignal != nullptr) state->ProgressSignal->Notify();
        return Result<void>::Failure(
            "async.completion_reservation_payload_mismatch",
            "The completion payload does not match its Host reservation.");
    }
    try {
        std::shared_ptr<SharedState::ResultStorage> storage;
        if (reservation._resultReserved) {
            // Allocate the owner before moving either bytes or the reservation.
            // The same owner survives queueing, draining, borrowing and reaping.
            storage = std::make_shared<SharedState::ResultStorage>();
            storage->BudgetReservation = std::move(work->CompletionResultReservation);
            storage->Payload = std::move(payload);
        }
        state->Completions.push_back(SharedState::QueuedCompletion{
            reservation._work,
            reservation._sequence,
            reservation._failed,
            reservation._resultReserved,
            std::move(storage)});
    } catch (...) {
        // Owner allocation may fail before payload ownership transferred. Keep
        // the original reservation until these caller-transferred bytes are gone.
        std::vector<std::byte>().swap(payload.Bytes);
        state->RestoreAfterCompletionAbort(*work);
        if (state->ProgressSignal != nullptr) state->ProgressSignal->Notify();
        return Result<void>::Failure(
            "async.completion_queue_allocation_failed",
            "The Host could not enqueue the reserved completion.");
    }
    work->ResultReserved = false;
    state->ReleaseCompletionReservation(*work);
    if (state->ProgressSignal != nullptr) state->ProgressSignal->Notify();
    return Result<void>::Success();
}

Result<void> AsyncExecutionRuntime::AbortCompletion(
    AsyncCompletionReservation reservation) noexcept {
    auto state = _state;
    std::scoped_lock lock(state->Mutex);
    auto* work = state->FindWork(reservation._work);
    if (!reservation.IsValid() || reservation._provider != state->Provider ||
        work == nullptr || work->View.Sequence != reservation._sequence ||
        work->View.State != AsyncWorkState::Completing ||
        work->CompletionReservation != reservation._reservation) {
        return Result<void>::Failure(
            "async.completion_reservation_stale",
            "The completion reservation was already consumed or superseded.");
    }
    state->RestoreAfterCompletionAbort(*work);
    if (state->ProgressSignal != nullptr) state->ProgressSignal->Notify();
    return Result<void>::Success();
}

Result<void> AsyncExecutionRuntime::SignalCompletion(
    AsyncWorkToken token,
    std::uint64_t sequence,
    AsyncResultPayload result) {
    auto reservation = ReserveCompletion(
        token, sequence, result.Type, result.Version, result.Bytes.size());
    if (!reservation) {
        return Result<void>::Failure(reservation.GetError());
    }
    AsyncCompletionPreparation preparation(*this, std::move(reservation).Value());
    return preparation.Commit(std::move(result));
}

Result<void> AsyncExecutionRuntime::SignalFailure(
    AsyncWorkToken token,
    std::uint64_t sequence) {
    auto reservation = ReserveCompletion(token, sequence, 0, 0, 0, true);
    if (!reservation) {
        return Result<void>::Failure(reservation.GetError());
    }
    AsyncCompletionPreparation preparation(*this, std::move(reservation).Value());
    return preparation.Commit();
}

Result<void> AsyncExecutionRuntime::CancelWork(
    AsyncWorkToken token,
    AsyncCancelReason reason) {
    auto state = _state;
    std::scoped_lock lock(state->Mutex);
    auto* work = state->FindWork(token);
    if (work == nullptr) {
        state->AddDiagnostic(AsyncDiagnosticKind::WrongGeneration);
        return Result<void>::Failure(
            "async.cancel_token_stale",
            "Cancellation references a stale WorkToken.");
    }
    if (work->View.State == AsyncWorkState::Cancelled ||
        work->View.State == AsyncWorkState::Cancelling) {
        state->AddDiagnostic(
            AsyncDiagnosticKind::DuplicateCancel, &work->View);
        return Result<void>::Failure(
            "async.cancel_duplicate",
            "Cancellation already owns this WorkToken terminal transition.");
    }
    if (work->View.State == AsyncWorkState::Completed ||
        work->View.State == AsyncWorkState::Failed ||
        work->View.State == AsyncWorkState::Completing) {
        return Result<void>::Failure(
            "async.cancel_settled",
            "Completion already owns this WorkToken terminal transition.");
    }
    state->CancelWorkRecord(*work, reason);
    return Result<void>::Success();
}

AsyncCompletionDrainReport AsyncExecutionRuntime::DrainCompletions(
    std::size_t maximum) noexcept {
    AsyncCompletionDrainReport report;
    auto state = _state;
    std::scoped_lock lock(state->Mutex);
    while (report.Consumed < maximum && !state->Completions.empty()) {
        auto completion = std::move(state->Completions.front());
        state->Completions.pop_front();
        if (completion.ResultReserved &&
            state->PendingResultReservations != 0) {
            --state->PendingResultReservations;
        }
        ++report.Consumed;
        auto* work = state->FindWork(completion.Work);
        if (work == nullptr || work->View.Sequence != completion.Sequence) {
            state->AddDiagnostic(AsyncDiagnosticKind::WrongSequence);
            ++report.Rejected;
            continue;
        }
        if (work->View.State == AsyncWorkState::Cancelled ||
            work->View.State == AsyncWorkState::Cancelling) {
            state->AddDiagnostic(
                AsyncDiagnosticKind::LateCompletion, &work->View);
            ++report.Rejected;
            continue;
        }
        if (work->View.State == AsyncWorkState::Completed ||
            work->View.State == AsyncWorkState::Failed) {
            state->AddDiagnostic(
                AsyncDiagnosticKind::DuplicateCompletion, &work->View);
            ++report.Rejected;
            continue;
        }
        if (work->View.State != AsyncWorkState::Completing) {
            ++report.Rejected;
            continue;
        }
        AsyncResultHandle result;
        bool failed = completion.Failed;
        if (!failed && completion.Result != nullptr) {
            auto allocated = state->AllocateResult(
                *work, std::move(completion.Result));
            if (!allocated) {
                failed = true;
            } else {
                result = allocated.Value();
            }
        }
        static_cast<void>(work->Lifecycle.TryFinish(
            failed ? WorkOutcome::Failed : WorkOutcome::Succeeded));
        work->View.State = failed ? AsyncWorkState::Failed
                                  : AsyncWorkState::Completed;
        work->View.Result = result;
        if (const auto* resultRecord = state->FindResult(result)) {
            work->View.ResultBytes = resultRecord->Bytes == nullptr
                                         ? 0
                                         : resultRecord->Bytes->size();
        } else {
            work->View.ResultBytes = 0;
        }
        work->View.StateRevision = state->Touch();
        work->View.LastStateChange = state->Clock;
        state->SetTriggerTerminal(
            *work,
            failed ? AsyncTerminalState::Failed
                   : AsyncTerminalState::Completed,
            result);
        if (failed) {
            ++report.Failed;
        } else {
            ++report.Completed;
        }
        report.MadeProgress = true;
    }
    return report;
}

Result<AsyncProgressReport> AsyncExecutionRuntime::InspectProgress(
    std::uint64_t currentEpoch) {
    if (currentEpoch == 0) {
        return Result<AsyncProgressReport>::Failure(
            "async.progress_epoch_invalid",
            "Async progress inspection requires a non-zero current Epoch.");
    }
    AsyncProgressReport report;
    auto state = _state;
    report.CompletionDrain =
        DrainCompletions(state->Config.MaxCompletionQueue);
    std::scoped_lock lock(state->Mutex);
    for (const auto& slot : state->Work) {
        if (slot.Record.has_value() &&
            slot.Record->View.State != AsyncWorkState::Completed &&
            slot.Record->View.State != AsyncWorkState::Cancelled &&
            slot.Record->View.State != AsyncWorkState::Failed &&
            slot.Record->View.OriginEpoch > currentEpoch) {
            return Result<AsyncProgressReport>::Failure(
                "async.progress_epoch_regressed",
                "Async progress inspection cannot precede a live WorkToken origin Epoch.");
        }
    }
    for (auto& slot : state->Work) {
        if (!slot.Record.has_value()) continue;
        auto& work = *slot.Record;
        if (work.View.State == AsyncWorkState::Completed ||
            work.View.State == AsyncWorkState::Cancelled ||
            work.View.State == AsyncWorkState::Failed) {
            continue;
        }
        ++report.Inspected;
        // ReserveCompletion owns the terminal decision until Commit/Abort.
        // Progress policy must not revoke that same owner while its payload
        // is being prepared. Abort observes a closed quiesce scope itself.
        if (work.View.State == AsyncWorkState::Completing) {
            ++report.RemainingActive;
            continue;
        }
        if (currentEpoch - work.View.OriginEpoch >=
            state->Config.DeadlineEpochs) {
            state->AddDiagnostic(
                AsyncDiagnosticKind::DeadlineExceeded, &work.View);
            state->CancelWorkRecord(work, AsyncCancelReason::Deadline);
            ++report.CancelledDeadline;
            continue;
        }
        if (work.LastInspectedEpoch == currentEpoch) {
            ++report.RemainingActive;
            continue;
        }
        work.LastInspectedEpoch = currentEpoch;
        if (work.LastObservedStateRevision == work.View.StateRevision) {
            if (work.StalledObservations !=
                std::numeric_limits<std::uint64_t>::max()) {
                ++work.StalledObservations;
            }
        } else {
            work.LastObservedStateRevision = work.View.StateRevision;
            work.StalledObservations = 0;
        }
        if (work.StalledObservations >= state->Config.StallBudget) {
            state->AddDiagnostic(
                AsyncDiagnosticKind::NoProgress, &work.View);
            state->CancelWorkRecord(work, AsyncCancelReason::NoProgress);
            ++report.CancelledNoProgress;
        } else {
            ++report.RemainingActive;
        }
    }
    return Result<AsyncProgressReport>::Success(report);
}

Result<AsyncWorkSnapshot> AsyncExecutionRuntime::QueryWork(
    AsyncWorkToken token) const {
    auto state = _state;
    std::scoped_lock lock(state->Mutex);
    const auto* work = state->FindWork(token);
    if (work == nullptr) {
        return Result<AsyncWorkSnapshot>::Failure(
            "async.work_token_stale",
            "The WorkToken does not identify a live Host record.");
    }
    auto view = work->View;
    view.ActiveExecutors = work->Lifecycle.ActiveExecutors();
    view.ExternalExitRequested = work->ExternalExitRequested;
    if (work->Source) view.ExternalSource = work->Source->State();
    return Result<AsyncWorkSnapshot>::Success(std::move(view));
}

Result<AsyncTriggerSnapshot> AsyncExecutionRuntime::QueryTrigger(
    AsyncTriggerBindingHandle binding, ExecutionNodeId selectedTarget) const {
    auto state = _state;
    std::scoped_lock lock(state->Mutex);
    const auto* trigger = state->FindTrigger(binding);
    if (trigger == nullptr) {
        return Result<AsyncTriggerSnapshot>::Failure(
            "async.trigger_binding_stale",
            "The Trigger binding does not identify a live runtime slot.");
    }
    // The original gate can select only an unclaimed, unconsumed Target. Read
    // the eligibility and occurrence under this same lock; do not claim here.
    if (selectedTarget.IsValid()) {
        const auto found = std::find_if(trigger->Spec.Targets.begin(), trigger->Spec.Targets.end(),
            [&](const auto& target) { return target.Target == selectedTarget; });
        if (found == trigger->Spec.Targets.end())
            return Result<AsyncTriggerSnapshot>::Failure("async.trigger_target_unbound", "The Target is outside this binding.");
        const auto index = static_cast<std::size_t>(found - trigger->Spec.Targets.begin());
        if (trigger->ConsumedTargets[index] || trigger->ClaimedTargets[index])
            return Result<AsyncTriggerSnapshot>::Failure("async.trigger_target_inactive", "This Target is already consumed or claimed.");
    }
    const auto pending = static_cast<std::size_t>(std::count(
        trigger->ConsumedTargets.begin(),
        trigger->ConsumedTargets.end(),
        false));
    return Result<AsyncTriggerSnapshot>::Success(AsyncTriggerSnapshot{
        trigger->Handle,
        trigger->Spec.Trigger,
        trigger->Spec.PlanGeneration,
        trigger->Spec.Owner,
        trigger->Spec.World,
        trigger->State,
        trigger->Terminal,
        trigger->OriginEpoch,
        trigger->Sequence,
        trigger->StateRevision,
        trigger->LastStateChange,
        trigger->Work,
        trigger->Result,
        trigger->State == AsyncTriggerState::Open ? pending : 0,
        trigger->Spec.SourceHost,
    });
}

Result<AsyncTriggerOutcome> AsyncExecutionRuntime::ConsumeTrigger(
    AsyncTriggerBindingHandle binding,
    ExecutionNodeId target,
    std::uint64_t sequence) {
    auto claimed = ClaimTrigger(binding, target, sequence);
    if (!claimed) {
        return Result<AsyncTriggerOutcome>::Failure(claimed.GetError());
    }
    auto committed = CommitTrigger(claimed.Value().first);
    if (!committed) {
        static_cast<void>(AbortTrigger(claimed.Value().first));
        return Result<AsyncTriggerOutcome>::Failure(committed.GetError());
    }
    return Result<AsyncTriggerOutcome>::Success(claimed.Value().second);
}

Result<std::pair<AsyncTriggerClaim, AsyncTriggerOutcome>>
AsyncExecutionRuntime::ClaimTrigger(
    AsyncTriggerBindingHandle binding,
    ExecutionNodeId target,
    std::uint64_t sequence) {
    auto state = _state;
    std::scoped_lock lock(state->Mutex);
    auto* trigger = state->FindTrigger(binding);
    if (trigger == nullptr) {
        return Result<std::pair<AsyncTriggerClaim, AsyncTriggerOutcome>>::Failure(
            "async.trigger_binding_stale",
            "The Trigger binding does not identify a live runtime slot.");
    }
    if (trigger->State != AsyncTriggerState::Open) {
        return Result<std::pair<AsyncTriggerClaim, AsyncTriggerOutcome>>::Failure(
            "async.trigger_not_open",
            "A Target can consume only an open Trigger activation.");
    }
    if (sequence == 0 || sequence != trigger->Sequence) {
        state->AddDiagnostic(
            AsyncDiagnosticKind::WrongSequence, nullptr, trigger);
        return Result<std::pair<AsyncTriggerClaim, AsyncTriggerOutcome>>::Failure(
            "async.trigger_sequence_mismatch",
            "The Target does not match the open Trigger sequence.");
    }
    const auto found = std::find_if(
        trigger->Spec.Targets.begin(), trigger->Spec.Targets.end(),
        [&](const auto& candidate) { return candidate.Target == target; });
    if (found == trigger->Spec.Targets.end()) {
        return Result<std::pair<AsyncTriggerClaim, AsyncTriggerOutcome>>::Failure(
            "async.trigger_target_unbound",
            "The Command is not a statically bound Trigger target.");
    }
    const auto index =
        static_cast<std::size_t>(found - trigger->Spec.Targets.begin());
    if (trigger->ConsumedTargets[index]) {
        return Result<std::pair<AsyncTriggerClaim, AsyncTriggerOutcome>>::Failure(
            "async.trigger_target_duplicate_consume",
            "The Target already consumed this Trigger sequence.");
    }
    if (trigger->ClaimedTargets[index] != 0) {
        return Result<std::pair<AsyncTriggerClaim, AsyncTriggerOutcome>>::Failure(
            "async.trigger_target_claimed",
            "The Target occurrence already has an active claim.");
    }
    const bool activated =
        trigger->Terminal == AsyncTerminalState::Completed ||
        found->Activation == AsyncTargetActivationPolicy::ObserveTerminal;
    const auto claimRevision = TakeIdentity(trigger->NextClaimRevision);
    if (claimRevision == 0) {
        return Result<std::pair<AsyncTriggerClaim, AsyncTriggerOutcome>>::Failure(
            "async.trigger_claim_exhausted", "Trigger claim identities are exhausted.");
    }
    trigger->ClaimedTargets[index] = claimRevision;
    state->TraceTrigger(*trigger, ExecutionTraceKind::TriggerClaim, target, claimRevision);
    const AsyncTriggerOutcome outcome{
        trigger->Terminal, trigger->Result, activated};
    static_cast<void>(state->Touch());
    return Result<std::pair<AsyncTriggerClaim, AsyncTriggerOutcome>>::Success(
        std::make_pair(
            AsyncTriggerClaim{binding, target, sequence, claimRevision},
            outcome));
}

Result<void> AsyncExecutionRuntime::CommitTrigger(
    AsyncTriggerClaim claim) noexcept {
    auto state = _state;
    std::scoped_lock lock(state->Mutex);
    auto* trigger = state->FindTrigger(claim.Binding);
    if (trigger == nullptr || !claim.IsValid() ||
        trigger->State != AsyncTriggerState::Open ||
        trigger->Sequence != claim.Sequence) {
        return Result<void>::Failure(
            "async.trigger_claim_stale",
            "The Trigger occurrence claim is no longer current.");
    }
    const auto found = std::find_if(
        trigger->Spec.Targets.begin(), trigger->Spec.Targets.end(),
        [&](const auto& candidate) { return candidate.Target == claim.Target; });
    if (found == trigger->Spec.Targets.end()) {
        return Result<void>::Failure(
            "async.trigger_claim_stale",
            "The Trigger occurrence claim target is no longer bound.");
    }
    const auto index = static_cast<std::size_t>(
        found - trigger->Spec.Targets.begin());
    if (trigger->ConsumedTargets[index] ||
        trigger->ClaimedTargets[index] != claim.ClaimRevision) {
        return Result<void>::Failure(
            "async.trigger_claim_stale",
            "The Trigger occurrence claim was already consumed or aborted.");
    }
    trigger->ClaimedTargets[index] = 0;
    trigger->ConsumedTargets[index] = true;
    state->TraceTrigger(*trigger, ExecutionTraceKind::TriggerCommit, claim.Target, claim.ClaimRevision);
    static_cast<void>(state->Touch());
    state->TryResetTrigger(*trigger);
    return Result<void>::Success();
}

Result<void> AsyncExecutionRuntime::AbortTrigger(
    AsyncTriggerClaim claim) noexcept {
    auto state = _state;
    std::scoped_lock lock(state->Mutex);
    auto* trigger = state->FindTrigger(claim.Binding);
    if (trigger == nullptr || !claim.IsValid() ||
        trigger->State != AsyncTriggerState::Open ||
        trigger->Sequence != claim.Sequence) {
        return Result<void>::Failure(
            "async.trigger_claim_stale",
            "The Trigger occurrence claim is no longer current.");
    }
    const auto found = std::find_if(
        trigger->Spec.Targets.begin(), trigger->Spec.Targets.end(),
        [&](const auto& candidate) { return candidate.Target == claim.Target; });
    if (found == trigger->Spec.Targets.end()) {
        return Result<void>::Failure(
            "async.trigger_claim_stale",
            "The Trigger occurrence claim target is no longer bound.");
    }
    const auto index = static_cast<std::size_t>(
        found - trigger->Spec.Targets.begin());
    if (trigger->ClaimedTargets[index] != claim.ClaimRevision) {
        return Result<void>::Failure(
            "async.trigger_claim_stale",
            "The Trigger occurrence claim was already consumed or aborted.");
    }
    trigger->ClaimedTargets[index] = 0;
    static_cast<void>(state->Touch());
    state->TraceTrigger(*trigger, ExecutionTraceKind::TriggerAbort, claim.Target, claim.ClaimRevision);
    return Result<void>::Success();
}

Result<void> AsyncExecutionRuntime::DismissTrigger(
    AsyncTriggerBindingHandle binding,
    ExecutionNodeId target,
    std::uint64_t sequence) noexcept {
    auto claimed = ClaimTrigger(binding, target, sequence);
    if (!claimed) {
        return Result<void>::Failure(claimed.GetError());
    }
    return CommitTrigger(claimed.Value().first);
}

Result<AsyncResultBorrow> AsyncExecutionRuntime::BorrowResult(
    AsyncResultHandle handle,
    ModuleGenerationOwner owner,
    AsyncWorldIdentity world,
    TypeId type,
    std::uint32_t version) {
    auto state = _state;
    struct BorrowOwner final {
        std::shared_ptr<SharedState> State;
        AsyncResultHandle Handle;
        bool Active = false;
        ~BorrowOwner() {
            if (Active) State->ReleaseBorrow(Handle);
        }
    };
    // Both owner and control-block allocation precede the runtime lock. A
    // failed shared_ptr construction deletes an inactive owner, never calling
    // back into ReleaseBorrow while the mutex is held.
    std::shared_ptr<BorrowOwner> release;
    try {
        release = std::shared_ptr<BorrowOwner>(new BorrowOwner{state, handle});
    } catch (...) {
        return Result<AsyncResultBorrow>::Failure(
            "async.result_borrow_allocation_failed",
            "The Host could not prepare a callback-scoped result borrow.");
    }
    std::scoped_lock lock(state->Mutex);
    auto* result = state->FindResult(handle);
    if (result == nullptr) {
        return Result<AsyncResultBorrow>::Failure(
            "async.result_handle_stale",
            "The ResultHandle does not identify a retained result.");
    }
    if (result->Owner != owner) {
        state->AddDiagnostic(AsyncDiagnosticKind::WrongGeneration);
        return Result<AsyncResultBorrow>::Failure(
            "async.result_owner_mismatch",
            "The ResultHandle belongs to another module generation.");
    }
    if (result->World != world) {
        state->AddDiagnostic(AsyncDiagnosticKind::WrongWorld);
        return Result<AsyncResultBorrow>::Failure(
            "async.result_world_mismatch",
            "The ResultHandle belongs to another World.");
    }
    if ((type == 0) != (version == 0)) {
        return Result<AsyncResultBorrow>::Failure(
            "async.result_identity_invalid",
            "A result borrow must specify both TypeId and version or neither.");
    }
    if (type != 0 &&
        (result->Type != type || result->Version != version)) {
        return Result<AsyncResultBorrow>::Failure(
            "async.result_type_mismatch",
            "The requested result type or version does not match its immutable record.");
    }
    if (result->Borrows == std::numeric_limits<std::size_t>::max()) {
        return Result<AsyncResultBorrow>::Failure(
            "async.result_borrow_capacity_exhausted",
            "The Result borrow count cannot represent another borrower.");
    }
    AsyncResultBorrow borrow;
    borrow._type = result->Type;
    borrow._version = result->Version;
    borrow._sequence = result->Sequence;
    borrow._handle = result->Handle;
    borrow._bytes = result->Bytes;
    ++result->Borrows;
    release->Active = true;
    borrow._release = std::move(release);
    static_cast<void>(state->Touch());
    return Result<AsyncResultBorrow>::Success(std::move(borrow));
}

Result<void> AsyncExecutionRuntime::ReapWork(AsyncWorkToken token) {
    PollExternalSources();
    std::shared_ptr<const void> retiredLifetime;
    std::shared_ptr<ExternalWorkSource> retiredSource;
    std::shared_ptr<const std::vector<std::byte>> retiredBytes;
    auto state = _state;
    {
        std::scoped_lock lock(state->Mutex);
        auto* work = state->FindWork(token);
        if (work == nullptr) {
            return Result<void>::Failure(
                "async.work_token_stale",
                "The WorkToken does not identify a retained record.");
        }
        if (work->View.State != AsyncWorkState::Completed &&
            work->View.State != AsyncWorkState::Cancelled &&
            work->View.State != AsyncWorkState::Failed) {
            return Result<void>::Failure(
                "async.work_not_terminal",
                "Only terminal work can be reaped.");
        }
        if (!work->Lifecycle.IsExecutionSettled()) {
            return Result<void>::Failure("async.work_execution_outstanding",
                "Work has no trusted execution-exit proof.");
        }
        if (auto* trigger = state->FindTrigger(work->Trigger);
            trigger != nullptr && trigger->Work == token) {
            return Result<void>::Failure(
                "async.work_trigger_not_drained",
                "The Trigger activation has not drained all targets and result borrows.");
        }
        if (work->View.Result.IsValid()) {
            auto* result = state->FindResult(work->View.Result);
            if (result == nullptr || result->Borrows != 0) {
                state->AddDiagnostic(
                    AsyncDiagnosticKind::BorrowOutstanding, &work->View);
                return Result<void>::Failure(
                    "async.result_borrow_outstanding",
                    "The ResultRecord still has an active callback borrow.");
            }
            auto& resultSlot = state->Results[work->View.Result.Index];
            retiredBytes = std::move(resultSlot.Record->Bytes);
            resultSlot.Record.reset();
            SharedState::AdvanceGeneration(resultSlot.Generation);
        }
        auto& slot = state->Work[token.Index];
        const auto budget = slot.Record->ChargedBudgetBytes;
        state->RememberRetiredWork(*slot.Record);
        retiredLifetime = std::move(slot.Record->CodeLifetime);
        retiredSource = std::move(slot.Record->Source);
        slot.Record.reset();
        SharedState::AdvanceGeneration(slot.Generation);
        state->BudgetBytes -= std::min(state->BudgetBytes, budget);
        static_cast<void>(state->Touch());
    }
    return Result<void>::Success();
}

Result<void> AsyncExecutionRuntime::ReleaseTriggerBinding(
    AsyncTriggerBindingHandle binding) noexcept {
    std::shared_ptr<const void> retiredLifetime;
    auto state = _state;
    {
        std::scoped_lock lock(state->Mutex);
        auto* trigger = state->FindTrigger(binding);
        if (trigger == nullptr) {
            return Result<void>::Failure(
                "async.trigger_binding_stale",
                "The Trigger binding does not identify a live runtime slot.");
        }
        if (trigger->State != AsyncTriggerState::Idle) {
            return Result<void>::Failure(
                "async.trigger_binding_active",
                "A Trigger binding cannot be released before its activation and result borrows drain.");
        }
        auto& slot = state->Triggers[binding.Index];
        retiredLifetime = std::move(slot.Record->Spec.CodeLifetime);
        slot.Record.reset();
        SharedState::AdvanceGeneration(slot.Generation);
        static_cast<void>(state->Touch());
    }
    return Result<void>::Success();
}

namespace {

template <typename LocalState>
bool MatchesLocalState(
    const LocalState& local,
    ModuleGenerationOwner owner,
    AsyncWorldIdentity world,
    LogicalCommandId command) noexcept {
    return local.Binding.Owner == owner && local.Binding.World == world &&
           local.Binding.Command == command;
}

}  // namespace

Result<AsyncLocalStateSnapshot> AsyncExecutionRuntime::ObserveLocalState(
    AsyncLocalStateHandle handle,
    ModuleGenerationOwner owner,
    AsyncWorldIdentity world,
    LogicalCommandId command) const {
    auto state = _state;
    std::scoped_lock lock(state->Mutex);
    const auto* local = state->FindLocalState(handle);
    if (local == nullptr) {
        return Result<AsyncLocalStateSnapshot>::Failure(
            "async.local_state_handle_stale",
            "The LocalStateHandle does not identify a live Host record.");
    }
    if (!MatchesLocalState(*local, owner, world, command)) {
        return Result<AsyncLocalStateSnapshot>::Failure(
            "async.local_state_identity_mismatch",
            "LocalStateHandle use crossed its owner, World, or Command boundary.");
    }
    return Result<AsyncLocalStateSnapshot>::Success(AsyncLocalStateSnapshot{
        local->Handle,
        local->Binding.Owner,
        local->Binding.World,
        local->Binding.Command,
        local->Binding.StateType,
        local->Value,
        local->StateRevision,
        local->LastStateChange,
        local->ActiveClaimRevision != 0,
        local->Binding.ExecutionSet,
        local->Binding.PlanGeneration,
        local->Binding.Partition,
    });
}

Result<AsyncLocalStateClaim> AsyncExecutionRuntime::ClaimLocalState(
    AsyncLocalStateHandle handle,
    ModuleGenerationOwner owner,
    AsyncWorldIdentity world,
    LogicalCommandId command,
    std::uint64_t expectedRevision) {
    auto state = _state;
    std::scoped_lock lock(state->Mutex);
    auto* local = state->FindLocalState(handle);
    if (local == nullptr) {
        return Result<AsyncLocalStateClaim>::Failure(
            "async.local_state_handle_stale",
            "The LocalStateHandle does not identify a live Host record.");
    }
    if (!MatchesLocalState(*local, owner, world, command)) {
        return Result<AsyncLocalStateClaim>::Failure(
            "async.local_state_identity_mismatch",
            "LocalStateHandle claim crossed its owner, World, or Command boundary.");
    }
    if (expectedRevision == 0 || expectedRevision != local->StateRevision) {
        return Result<AsyncLocalStateClaim>::Failure(
            "async.local_state_revision_stale",
            "LocalState changed before this claim.");
    }
    if (local->ActiveClaimRevision != 0) {
        return Result<AsyncLocalStateClaim>::Failure(
            "async.local_state_already_claimed",
            "LocalState already has an active one-shot claim.");
    }
    const auto claimRevision = TakeIdentity(local->NextClaimRevision);
    if (claimRevision == 0) {
        return Result<AsyncLocalStateClaim>::Failure(
            "async.local_claim_exhausted", "LocalState claim identities are exhausted.");
    }
    local->ActiveClaimRevision = claimRevision;
    static_cast<void>(state->Touch());
    return Result<AsyncLocalStateClaim>::Success(
        AsyncLocalStateClaim{handle, local->StateRevision, claimRevision});
}

Result<void> AsyncExecutionRuntime::CommitLocalState(
    AsyncLocalStateClaim claim,
    std::uint64_t value) {
    auto state = _state;
    std::scoped_lock lock(state->Mutex);
    auto* local = state->FindLocalState(claim.State);
    if (local == nullptr) {
        return Result<void>::Failure(
            "async.local_state_handle_stale",
            "The LocalStateHandle does not identify a live Host record.");
    }
    if (!claim.IsValid() ||
        local->StateRevision != claim.StateRevision ||
        local->ActiveClaimRevision != claim.ClaimRevision) {
        return Result<void>::Failure(
            "async.local_state_claim_stale",
            "The LocalState claim was already consumed or superseded.");
    }
    if (!TryAdvanceIdentity(local->StateRevision)) {
        return Result<void>::Failure(
            "async.local_revision_exhausted", "LocalState revisions are exhausted; cancel the claim and release the state.");
    }
    local->Value = value;
    local->ActiveClaimRevision = 0;
    static_cast<void>(state->Touch());
    local->LastStateChange = state->Clock;
    return Result<void>::Success();
}

Result<void> AsyncExecutionRuntime::CancelLocalStateClaim(
    AsyncLocalStateClaim claim) noexcept {
    auto state = _state;
    std::scoped_lock lock(state->Mutex);
    auto* local = state->FindLocalState(claim.State);
    if (local == nullptr || !claim.IsValid() ||
        local->StateRevision != claim.StateRevision ||
        local->ActiveClaimRevision != claim.ClaimRevision) {
        return Result<void>::Failure(
            "async.local_state_claim_stale",
            "The LocalState claim was already consumed or superseded.");
    }
    local->ActiveClaimRevision = 0;
    static_cast<void>(state->Touch());
    return Result<void>::Success();
}

Result<void> AsyncExecutionRuntime::ReleaseLocalState(
    AsyncLocalStateHandle handle) noexcept {
    std::shared_ptr<const void> retiredLifetime;
    auto state = _state;
    {
        std::scoped_lock lock(state->Mutex);
        auto* local = state->FindLocalState(handle);
        if (local == nullptr) {
            return Result<void>::Failure(
                "async.local_state_handle_stale",
                "The LocalStateHandle does not identify a live Host record.");
        }
        if (local->ActiveClaimRevision != 0) {
            return Result<void>::Failure(
                "async.local_state_claim_active",
                "A claimed LocalState cannot be released.");
        }
        auto& slot = state->LocalStates[handle.Index];
        const auto budget = slot.Record->ChargedBudgetBytes;
        retiredLifetime = std::move(slot.Record->Binding.CodeLifetime);
        slot.Record.reset();
        SharedState::AdvanceGeneration(slot.Generation);
        state->BudgetBytes -= std::min(state->BudgetBytes, budget);
        static_cast<void>(state->Touch());
    }
    return Result<void>::Success();
}

Result<AsyncQuiesceToken> AsyncExecutionRuntime::PrepareQuiesce(
    ModuleGenerationOwner owner,
    AsyncWorldIdentity world,
    AsyncCancelReason reason) {
    auto state = _state;
    std::scoped_lock lock(state->Mutex);
    const auto existing = std::find_if(
        state->Quiesced.begin(), state->Quiesced.end(),
        [&](const auto& scope) {
            return scope.Owner == owner && scope.World == world;
        });
    if (existing != state->Quiesced.end()) {
        return Result<AsyncQuiesceToken>::Failure(
            "async.quiesce_transaction_conflict",
            "A distinct quiesce transaction already owns this execution scope.");
    }
    if (state->Quiesced.size() == state->Config.MaxQuiescedScopes) {
        state->AddDiagnostic(AsyncDiagnosticKind::Backpressure);
        return Result<AsyncQuiesceToken>::Failure(
            "async.quiesce_scope_capacity_exhausted",
            "The bounded quiesce scope registry is full.");
    }
    const auto token = state->AllocateQuiesceToken();
    if (!token.IsValid()) {
        return Result<AsyncQuiesceToken>::Failure(
            "async.quiesce_identity_exhausted", "Quiesce identities are exhausted.");
    }
    try {
        state->Quiesced.push_back(SharedState::QuiescedScope{
            token, owner, world, reason, AsyncQuiescePhase::Prepared,
            state->Touch()});
    } catch (...) {
        return Result<AsyncQuiesceToken>::Failure(
            "async.quiesce_prepare_failed",
            "The Host could not retain the quiesce transaction.");
    }
    state->AddDiagnostic(AsyncDiagnosticKind::Quiesced);
    return Result<AsyncQuiesceToken>::Success(token);
}

Result<void> AsyncExecutionRuntime::AbortQuiesce(
    AsyncQuiesceToken token) noexcept {
    auto state = _state;
    std::scoped_lock lock(state->Mutex);
    auto found = std::find_if(
        state->Quiesced.begin(), state->Quiesced.end(),
        [&](const auto& scope) { return scope.Token == token; });
    if (found == state->Quiesced.end() ||
        found->Phase != AsyncQuiescePhase::Prepared) {
        return Result<void>::Failure(
            "async.quiesce_token_stale",
            "The quiesce token is not an active Prepare transaction.");
    }
    state->Quiesced.erase(found);
    static_cast<void>(state->Touch());
    return Result<void>::Success();
}

Result<AsyncQuiesceReport> AsyncExecutionRuntime::CommitQuiesce(
    AsyncQuiesceToken token) noexcept {
    if (FailNextQuiesceCommitForTesting.exchange(
            false, std::memory_order_acq_rel)) {
        return Result<AsyncQuiesceReport>::Failure(
            "async.test_quiesce_commit_blocked",
            "The deterministic test hook retained the async participant.");
    }
    AsyncQuiesceReport report;
    auto state = _state;
    ModuleGenerationOwner owner;
    AsyncWorldIdentity world;
    AsyncCancelReason reason = AsyncCancelReason::Quiesce;
    {
        std::scoped_lock lock(state->Mutex);
        auto* scope = state->FindQuiesce(token);
        if (scope == nullptr || scope->Phase != AsyncQuiescePhase::Prepared) {
            return Result<AsyncQuiesceReport>::Failure(
                "async.quiesce_token_stale",
                "The quiesce token is not an active Prepare transaction.");
        }
        owner = scope->Owner;
        world = scope->World;
        reason = scope->Reason;
        scope->Phase = AsyncQuiescePhase::CommittedRetiring;
        scope->StateRevision = state->Touch();
        report.AdmissionClosed = true;
        const auto matches = [&](ModuleGenerationOwner candidateOwner,
                                 AsyncWorldIdentity candidateWorld) {
            return SharedState::MatchesScope(
                owner, world, candidateOwner, candidateWorld);
        };
        for (auto& slot : state->Work) {
            if (!slot.Record.has_value() ||
                !matches(slot.Record->View.Owner, slot.Record->View.World)) continue;
            auto& work = *slot.Record;
            if (work.View.State == AsyncWorkState::Registered ||
                work.View.State == AsyncWorkState::Running) {
                state->CancelWorkRecord(work, reason);
                ++report.CancelledWork;
            } else if (work.View.State == AsyncWorkState::Completing ||
                       work.View.State == AsyncWorkState::Completed ||
                       work.View.State == AsyncWorkState::Failed) {
                ++report.CompletionOwnedWork;
            }
        }
    }
    report.CompletionDrain =
        DrainCompletions(state->Config.MaxCompletionQueue);
    const auto pumped = PumpRetirement(owner, world, state->Config.MaxWorkTokens, true);
    report.ReleasedTriggers = pumped.TriggersReleased;
    report.ReleasedLocalStates = pumped.LocalStatesReleased;
    report.RemainingBlockers = pumped.RemainingBlockers;
    return Result<AsyncQuiesceReport>::Success(report);
}

void async_execution_runtime_test::FailNextQuiesceCommit() noexcept {
    FailNextQuiesceCommitForTesting.store(true, std::memory_order_release);
}

Result<AsyncQuiesceReport> AsyncExecutionRuntime::BeginQuiesce(
    ModuleGenerationOwner owner,
    AsyncWorldIdentity world,
    AsyncCancelReason reason) {
    auto prepared = PrepareQuiesce(owner, world, reason);
    if (!prepared) {
        return Result<AsyncQuiesceReport>::Failure(prepared.GetError());
    }
    auto committed = CommitQuiesce(prepared.Value());
    if (!committed) static_cast<void>(AbortQuiesce(prepared.Value()));
    return committed;
}

AsyncRetirementPumpReport AsyncExecutionRuntime::PumpRetirement(
    ModuleGenerationOwner owner,
    AsyncWorldIdentity world,
    std::size_t maximum,
    bool force,
    std::uint64_t executionSet,
    std::uint64_t planGeneration,
    std::uint64_t partition) noexcept {
    PollExternalSources();
    AsyncRetirementPumpReport report;
    auto state = _state;
    const auto drained = DrainCompletions(state->Config.MaxCompletionQueue);
    report.CompletionsDrained = drained.Consumed;
    std::unique_lock lock(state->Mutex);
    const auto matches = [&](ModuleGenerationOwner candidateOwner,
                             AsyncWorldIdentity candidateWorld,
                             std::uint64_t candidateExecutionSet,
                             std::uint64_t candidatePlanGeneration,
                             std::uint64_t candidatePartition) {
        return SharedState::MatchesScope(
                   owner, world, candidateOwner, candidateWorld) &&
               SharedState::MatchesIdentity(
                   executionSet,
                   planGeneration,
                   partition,
                   candidateExecutionSet,
                   candidatePlanGeneration,
                   candidatePartition);
    };
    for (auto& slot : state->Work) {
        if (!slot.Record.has_value() ||
            !matches(
                slot.Record->View.Owner,
                slot.Record->View.World,
                slot.Record->View.ExecutionSet,
                slot.Record->View.PlanGeneration,
                slot.Record->View.Partition)) continue;
        auto& work = *slot.Record;
        if (force && (work.View.State == AsyncWorkState::Registered ||
                      work.View.State == AsyncWorkState::Running)) {
            state->CancelWorkRecord(work, AsyncCancelReason::Quiesce);
        }
    }
    for (auto& slot : state->Triggers) {
        if (!slot.Record.has_value() ||
            !matches(
                slot.Record->Spec.Owner,
                slot.Record->Spec.World,
                slot.Record->Spec.ExecutionSet,
                slot.Record->Spec.PlanGeneration,
                slot.Record->Spec.Partition)) continue;
        auto& trigger = *slot.Record;
        if (force && trigger.State == AsyncTriggerState::Armed) {
            if (auto* work = state->FindWork(trigger.Work);
                work && (work->View.State == AsyncWorkState::Registered ||
                         work->View.State == AsyncWorkState::Running)) {
                state->CancelWorkRecord(*work, AsyncCancelReason::Quiesce);
            }
        }
        if (trigger.State == AsyncTriggerState::Open && force) {
            state->ResetTriggerForRetirement(trigger);
        }
        if (force && trigger.State == AsyncTriggerState::Idle) {
            auto pin = std::move(slot.Record->Spec.CodeLifetime);
            slot.Record.reset();
            SharedState::AdvanceGeneration(slot.Generation);
            ++report.TriggersReleased;
            static_cast<void>(state->Touch());
            lock.unlock();
            pin.reset();
            lock.lock();
        }
    }
    for (auto& slot : state->LocalStates) {
        if (!force) break;
        if (!slot.Record.has_value() ||
            !matches(
                slot.Record->Binding.Owner,
                slot.Record->Binding.World,
                slot.Record->Binding.ExecutionSet,
                slot.Record->Binding.PlanGeneration,
                slot.Record->Binding.Partition)) continue;
        if (slot.Record->ActiveClaimRevision != 0) continue;
        const auto budget = slot.Record->ChargedBudgetBytes;
        auto pin = std::move(slot.Record->Binding.CodeLifetime);
        slot.Record.reset();
        SharedState::AdvanceGeneration(slot.Generation);
        state->BudgetBytes -= std::min(state->BudgetBytes, budget);
        ++report.LocalStatesReleased;
        static_cast<void>(state->Touch());
        lock.unlock();
        pin.reset();
        lock.lock();
    }
    for (auto& slot : state->Work) {
        if (report.WorkReaped == maximum || !slot.Record.has_value() ||
            !matches(
                slot.Record->View.Owner,
                slot.Record->View.World,
                slot.Record->View.ExecutionSet,
                slot.Record->View.PlanGeneration,
                slot.Record->View.Partition)) continue;
        auto& work = *slot.Record;
        if (work.View.State != AsyncWorkState::Completed &&
            work.View.State != AsyncWorkState::Cancelled &&
            work.View.State != AsyncWorkState::Failed) continue;
        if (!work.Lifecycle.IsExecutionSettled()) continue;
        if (auto* trigger = state->FindTrigger(work.Trigger);
            trigger != nullptr && trigger->Work == work.View.Token) {
            continue;
        }
        if (work.View.Result.IsValid()) {
            auto* result = state->FindResult(work.View.Result);
            if (result != nullptr && result->Borrows != 0) {
                ++report.BorrowBlocked;
                continue;
            }
            if (result != nullptr) {
                state->Results[work.View.Result.Index].Record.reset();
                SharedState::AdvanceGeneration(
                    state->Results[work.View.Result.Index].Generation);
            }
        }
        const auto budget = work.ChargedBudgetBytes;
        state->RememberRetiredWork(work);
        auto pin = std::move(work.CodeLifetime);
        auto source = std::move(work.Source);
        slot.Record.reset();
        SharedState::AdvanceGeneration(slot.Generation);
        state->BudgetBytes -= std::min(state->BudgetBytes, budget);
        ++report.WorkReaped;
        static_cast<void>(state->Touch());
        // Library finalizers may reenter Host code. Publish retirement under
        // the owner lock, then release every code owner outside it.
        lock.unlock();
        source.reset();
        pin.reset();
        lock.lock();
    }
    report.MadeProgress = report.CompletionsDrained != 0 ||
                          report.WorkReaped != 0 ||
                          report.TriggersReleased != 0 ||
                          report.LocalStatesReleased != 0;
    report.RemainingBlockers = state->CountRetirementBlockers(
        owner, world, executionSet, planGeneration, partition);
    for (auto iterator = state->Quiesced.begin();
         iterator != state->Quiesced.end();) {
        if ((iterator->Phase == AsyncQuiescePhase::CommittedRetiring ||
             iterator->Phase == AsyncQuiescePhase::ResidentRetiring) &&
            state->CountRetirementBlockers(
                iterator->Owner, iterator->World) == 0) {
            iterator->Phase = AsyncQuiescePhase::Retired;
            iterator = state->Quiesced.erase(iterator);
            static_cast<void>(state->Touch());
        } else {
            ++iterator;
        }
    }
    return report;
}

bool AsyncExecutionRuntime::HasRetirementBlocker(
    ModuleGenerationOwner owner,
    AsyncWorldIdentity world,
    std::uint64_t executionSet,
    std::uint64_t planGeneration,
    std::uint64_t partition) const noexcept {
    auto state = _state;
    std::scoped_lock lock(state->Mutex);
    const bool blocked = state->CountRetirementBlockers(
                             owner,
                             world,
                             executionSet,
                             planGeneration,
                             partition) != 0;
    if (blocked) {
        state->AddDiagnostic(AsyncDiagnosticKind::RetirementBlocked);
    }
    return blocked;
}

AsyncRuntimeSnapshot AsyncExecutionRuntime::Snapshot() const {
    auto state = _state;
    std::scoped_lock lock(state->Mutex);
    AsyncRuntimeSnapshot snapshot;
    snapshot.Provider = state->Provider;
    snapshot.Revision = state->Revision;
    snapshot.LastProgress = state->LastProgress;
    snapshot.BudgetBytes = state->BudgetBytes;
    snapshot.PendingCompletions =
        state->Completions.size() + state->PendingCompletionReservations;
    snapshot.DroppedDiagnostics = state->DroppedDiagnostics;
    snapshot.Diagnostics = state->Diagnostics;
    snapshot.Work.reserve(state->Work.size());
    snapshot.Triggers.reserve(state->Triggers.size());
    snapshot.Results.reserve(state->Results.size());
    snapshot.LocalStates.reserve(state->LocalStates.size());
    snapshot.QuiescedScopes.reserve(state->Quiesced.size());
    for (const auto& slot : state->Work) {
        if (slot.Record.has_value()) {
            auto view = slot.Record->View;
            view.ActiveExecutors = slot.Record->Lifecycle.ActiveExecutors();
            view.ExternalExitRequested = slot.Record->ExternalExitRequested;
            if (slot.Record->Source) view.ExternalSource = slot.Record->Source->State();
            snapshot.Work.push_back(std::move(view));
        }
    }
    for (const auto& slot : state->Triggers) {
        if (!slot.Record.has_value()) continue;
        const auto& trigger = *slot.Record;
        const auto pending = static_cast<std::size_t>(std::count(
            trigger.ConsumedTargets.begin(),
            trigger.ConsumedTargets.end(),
            false));
        snapshot.Triggers.push_back(AsyncTriggerSnapshot{
            trigger.Handle,
            trigger.Spec.Trigger,
            trigger.Spec.PlanGeneration,
            trigger.Spec.Owner,
            trigger.Spec.World,
            trigger.State,
            trigger.Terminal,
            trigger.OriginEpoch,
            trigger.Sequence,
            trigger.StateRevision,
            trigger.LastStateChange,
            trigger.Work,
            trigger.Result,
            trigger.State == AsyncTriggerState::Open ? pending : 0,
            trigger.Spec.SourceHost,
        });
    }
    for (const auto& slot : state->Results) {
        if (!slot.Record.has_value()) continue;
        const auto& result = *slot.Record;
        snapshot.Results.push_back(AsyncResultSnapshot{
            result.Handle,
            result.Work,
            result.Owner,
            result.World,
            result.Sequence,
            result.Type,
            result.Version,
            result.Bytes == nullptr ? 0 : result.Bytes->size(),
            result.Borrows,
            result.ExecutionSet,
            result.PlanGeneration,
            result.Partition,
        });
    }
    for (const auto& slot : state->LocalStates) {
        if (!slot.Record.has_value()) continue;
        const auto& local = *slot.Record;
        snapshot.LocalStates.push_back(AsyncLocalStateSnapshot{
            local.Handle,
            local.Binding.Owner,
            local.Binding.World,
            local.Binding.Command,
            local.Binding.StateType,
            local.Value,
            local.StateRevision,
            local.LastStateChange,
            local.ActiveClaimRevision != 0,
            local.Binding.ExecutionSet,
            local.Binding.PlanGeneration,
            local.Binding.Partition,
        });
    }
    for (const auto& scope : state->Quiesced) {
        snapshot.QuiescedScopes.push_back(AsyncQuiescedScope{
            scope.Owner,
            scope.World,
            scope.Reason,
            scope.StateRevision,
        });
    }
    return snapshot;
}

void identity_test::Access::Seed(AsyncExecutionRuntime& runtime,
    std::uint32_t generation, std::uint64_t next) {
    auto& state = *runtime._state;
    std::scoped_lock lock(state.Mutex);
    for (auto& slot : state.Work) if (!slot.Record) slot.Generation = generation;
    for (auto& slot : state.Results) if (!slot.Record) slot.Generation = generation;
    for (auto& slot : state.Triggers) {
        if (!slot.Record) slot.Generation = generation;
        else { slot.Record->NextSequence = next; slot.Record->NextClaimRevision = next; }
    }
    for (auto& slot : state.LocalStates) {
        if (!slot.Record) slot.Generation = generation;
        else slot.Record->NextClaimRevision = next;
    }
    state.NextCompletionReservation = next;
    state.NextQuiesceGeneration = generation;
    state.NextQuiesceIndex = std::numeric_limits<std::uint32_t>::max() - 2;
}

}  // namespace tye
