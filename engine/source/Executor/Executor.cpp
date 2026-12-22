#include <Executor/include/coreOnly/tye/executor/Executor.hpp>
#include <Executor/include/coreOnly/tye/executor/AsyncExecutionRuntimeTestHooks.hpp>

#include <algorithm>
#include <cstring>
#include <limits>
#include <string_view>
#include <tuple>

namespace tye {
namespace executor_detail {
Result<void> PrepareExecutionIdentity(ActiveExecutionSet& execution);
}
namespace {
std::atomic<void (*)() noexcept> ExecutionAbortClaimedHook{nullptr};

bool LessStablePartition(const std::shared_ptr<CompiledExecutionPartition>& a,
                         const std::shared_ptr<CompiledExecutionPartition>& b) noexcept {
    return std::lexicographical_compare(a->StableUnits().begin(), a->StableUnits().end(),
        b->StableUnits().begin(), b->StableUnits().end(), [](auto x, auto y) {
            return std::tie(x.Domain, x.Provider, x.Object) < std::tie(y.Domain, y.Provider, y.Object);
        });
}

void CopyAsyncBlockerError(
    abi::ModuleError& target,
    const Error& source) noexcept {
    source.WriteToBuffers(target.Code, target.Message);
}

}  // namespace

#if TYE_KERNEL_EXECUTION_DIAGNOSTICS
CompiledDiagnosticCollectionView Executor::CaptureCompiledDiagnostics(const ActiveExecutionSet& execution,
    std::span<const std::shared_ptr<CompiledExecutionPartition>> retired) const noexcept {
    CompiledDiagnosticCollectionView result;
    auto storage = std::atomic_load_explicit(&_diagnosticStorage, std::memory_order_acquire);
    if (!storage) for (const auto& partition : execution.Partitions) {
        if (!partition) continue;
        auto graph = partition->DiagnosticGraph();
        if (graph.Value) { storage = graph.Value->Storage; break; }
    }
    if (!storage) {
        for (const auto& partition : execution.Partitions) if (partition) {
            const auto graph = partition->DiagnosticGraph();
            if (graph.Availability == GraphDiagnosticAvailability::Unavailable)
                return {graph.Availability, graph.Reason, {}};
        }
        return {GraphDiagnosticAvailability::Disabled, "capture_disabled_at_compile", {}};
    }
    result.Availability = GraphDiagnosticAvailability::Unavailable; result.Reason = "diagnostic_collection_budget";
    try {
        auto value = std::allocate_shared<CompiledDiagnosticCollection>(
            GraphDiagnosticAllocator<CompiledDiagnosticCollection>(storage), storage);
        value->Partitions.reserve(execution.Partitions.size());
        const auto identity = execution.DiagnosticExecutionIdentity.load(std::memory_order_acquire);
        for (const auto& partition : execution.Partitions) {
            if (!partition) { result.Reason = "partition_unavailable"; return result; }
            value->Partitions.push_back({identity, execution.PlanGeneration, partition->Id().Value,
                partition->Fingerprint().Value, partition->DiagnosticGraph(),
                std::find(retired.begin(), retired.end(), partition) != retired.end()});
        }
        result.Value = std::move(value); result.Availability = GraphDiagnosticAvailability::Available; result.Reason = "available";
    } catch (...) {}
    return result;
}

CompiledDiagnosticCollectionView Executor::CaptureCompiledDiagnostic(
    CompiledGraphDiagnosticView graph, std::uint64_t execution, std::uint64_t generation) const noexcept {
    auto storage = graph.Value ? graph.Value->Storage : std::atomic_load_explicit(&_diagnosticStorage, std::memory_order_acquire);
    if (!storage) return {graph.Availability, graph.Reason, {}};
    CompiledDiagnosticCollectionView result{GraphDiagnosticAvailability::Unavailable, "diagnostic_collection_budget", {}};
    try {
        auto value = std::allocate_shared<CompiledDiagnosticCollection>(
            GraphDiagnosticAllocator<CompiledDiagnosticCollection>(storage), storage);
        value->Partitions.push_back({execution, generation, 0, 0, std::move(graph)});
        result = {GraphDiagnosticAvailability::Available, "available", std::move(value)};
    } catch (...) {}
    return result;
}

#else
CompiledDiagnosticCollectionView Executor::CaptureCompiledDiagnostics(const ActiveExecutionSet&,
    std::span<const std::shared_ptr<CompiledExecutionPartition>>) const noexcept {
    return {GraphDiagnosticAvailability::Disabled, "excluded_from_kernel_build", {}};
}
CompiledDiagnosticCollectionView Executor::CaptureCompiledDiagnostic(
    CompiledGraphDiagnosticView, std::uint64_t, std::uint64_t) const noexcept {
    return {GraphDiagnosticAvailability::Disabled, "excluded_from_kernel_build", {}};
}
#endif

Result<void> Executor::PrepareExecutionOrder(ActiveExecutionSet& execution) {
    if (!IsValidExecutionMode(execution.Mode)) return Result<void>::Failure(
        "executor.execution_mode_invalid", "Unknown execution mode.");
    if (execution.Mode == ExecutionMode::Parallel) return executor_detail::PrepareExecutionIdentity(execution);
    auto order = execution.Partitions;
    for (const auto& partition : order) {
        if (!partition || partition->Mode() != execution.Mode || partition->StableUnits().empty()) {
            return Result<void>::Failure("executor.strict_partition_invalid", "Strict partition identity or mode is unavailable.");
        }
    }
    std::sort(order.begin(), order.end(), LessStablePartition);
    // Validate all unit identities once, including overlap between unequal keys.
    std::vector<PlanUnitId> units;
    std::size_t unitCount = 0;
    for (const auto& partition : order) {
        if (partition->StableUnits().size() > units.max_size() - unitCount)
            return Result<void>::Failure("executor.strict_unit_count_overflow", "Strict unit scratch exceeds its size range.");
        unitCount += partition->StableUnits().size();
    }
    units.reserve(unitCount);
    for (const auto& partition : order) units.insert(units.end(), partition->StableUnits().begin(), partition->StableUnits().end());
    std::sort(units.begin(), units.end(), [](auto a, auto b) {
        return std::tie(a.Domain, a.Provider, a.Object) < std::tie(b.Domain, b.Provider, b.Object);
    });
    if (std::adjacent_find(units.begin(), units.end()) != units.end()) return Result<void>::Failure(
        "executor.strict_unit_duplicate", "A strict execution set contains overlapping unit identities.");
    execution.StrictOrder = std::move(order);
    execution.OrderFingerprint = StrictFingerprintSeed;
    AppendStrictFingerprint(execution.OrderFingerprint, StrictOrderVersion);
    for (const auto& partition : execution.StrictOrder) AppendStrictFingerprint(execution.OrderFingerprint, partition->OrderFingerprint());
    return executor_detail::PrepareExecutionIdentity(execution);
}

Result<void> Executor::PreparePublicationOrder(ActiveExecutionSet& execution,
    std::vector<std::shared_ptr<CompiledExecutionPartition>> alternatives) {
    if (!IsValidExecutionMode(execution.Mode)) return Result<void>::Failure(
        "executor.execution_mode_invalid", "Unknown execution mode.");
    if (execution.Mode == ExecutionMode::Parallel) return executor_detail::PrepareExecutionIdentity(execution);
    for (const auto& partition : alternatives) {
        if (!partition || partition->Mode() != execution.Mode || partition->StableUnits().empty()) {
            return Result<void>::Failure("executor.strict_partition_invalid", "Publication alternative has no strict identity.");
        }
    }
    // Deduplicate reference identity first. The following full semantic key sort
    // alone defines execution order; equal keys are mutually exclusive versions.
    std::sort(alternatives.begin(), alternatives.end(), [](const auto& a, const auto& b) {
        return std::less<const CompiledExecutionPartition*>{}(a.get(), b.get());
    });
    alternatives.erase(std::unique(alternatives.begin(), alternatives.end()), alternatives.end());
    std::sort(alternatives.begin(), alternatives.end(), LessStablePartition);
    execution.StrictOrder.reserve(execution.Partitions.capacity());
    execution.StrictDirectory = std::move(alternatives);
    execution.StrictChoices.assign(execution.StrictDirectory.size(), {});
    execution.StrictLookup.clear();
    execution.StrictLookup.reserve(execution.StrictDirectory.size());
    for (std::size_t i = 0; i < execution.StrictDirectory.size(); ++i)
        execution.StrictLookup.emplace_back(execution.StrictDirectory[i].get(), i);
    std::sort(execution.StrictLookup.begin(), execution.StrictLookup.end(), [](const auto& a, const auto& b) {
        return std::less<const CompiledExecutionPartition*>{}(a.first, b.first);
    });
    for (const auto& partition : execution.Partitions) {
        if (!PreparePublicationChoice(execution, partition.get(), 0, false)) return Result<void>::Failure(
            "executor.strict_partition_missing", "The initial active partition is missing from the prepared directory.");
    }
    return executor_detail::PrepareExecutionIdentity(execution);
}

bool Executor::PreparePublicationChoice(ActiveExecutionSet& execution, const CompiledExecutionPartition* partition,
    std::uint64_t closureMask, bool add) noexcept {
    const auto found = std::lower_bound(execution.StrictLookup.begin(), execution.StrictLookup.end(), partition,
        [](const auto& entry, auto pointer) { return std::less<const CompiledExecutionPartition*>{}(entry.first, pointer); });
    if (found == execution.StrictLookup.end() || found->first != partition) return false;
    auto& choice = execution.StrictChoices[found->second];
    if (closureMask == 0) choice.InitiallyActive = true;
    else if (add) choice.AddMask |= closureMask;
    else choice.RemoveMask |= closureMask;
    return true;
}

bool Executor::SelectPublicationOrder(ActiveExecutionSet& execution, std::uint64_t successfulClosures) noexcept {
    if (execution.Mode == ExecutionMode::Parallel) return true;
    if (!execution.StrictOrder.empty() || execution.StrictOrder.capacity() < execution.Partitions.size()) return false;
    execution.OrderFingerprint = StrictFingerprintSeed;
    AppendStrictFingerprint(execution.OrderFingerprint, StrictOrderVersion);
    if (execution.StrictChoices.size() != execution.StrictDirectory.size()) return false;
    execution.StrictSelectionVisits = 0;
    for (std::size_t i = 0; i < execution.StrictDirectory.size(); ++i) {
        ++execution.StrictSelectionVisits;
        const auto& choice = execution.StrictChoices[i];
        if ((choice.InitiallyActive && !(choice.RemoveMask & successfulClosures)) || (choice.AddMask & successfulClosures)) {
            if (execution.StrictOrder.size() == execution.StrictOrder.capacity()) return false;
            const auto& partition = execution.StrictDirectory[i];
            execution.StrictOrder.push_back(partition);
            AppendStrictFingerprint(execution.OrderFingerprint, partition->OrderFingerprint());
        }
    }
    return execution.StrictOrder.size() == execution.Partitions.size();
}

void async_execution_runtime_test::SetExecutionAbortClaimedHook(void (*hook)() noexcept) noexcept {
    ExecutionAbortClaimedHook.store(hook, std::memory_order_release);
}

std::size_t ActiveExecutionSet::NodeCount() const noexcept {
    std::size_t result = 0;
    for (const auto& partition : Partitions) {
        if (partition != nullptr) {
            result += partition->NodeCount();
        }
    }
    return result;
}

std::size_t ActiveExecutionSet::CheckPointCount() const noexcept {
    std::size_t result = 0;
    for (const auto& partition : Partitions) {
        if (partition != nullptr) {
            result += partition->CheckPointCount();
        }
    }
    return result;
}

std::vector<SchedulerScopeId> ActiveExecutionSet::Scopes() const {
    std::vector<SchedulerScopeId> result;
    for (const auto& partition : Partitions) {
        if (partition == nullptr) {
            continue;
        }
        if (result.empty()) {
            // Compile already made each partition's scope list unique. Seed
            // the first nonempty list directly, preserving occurrence order.
            const auto scopes = partition->Scopes();
            result.assign(scopes.begin(), scopes.end());
            continue;
        }
        for (const auto scope : partition->Scopes()) {
            if (std::find(result.begin(), result.end(), scope) == result.end()) {
                result.push_back(scope);
            }
        }
    }
    return result;
}

bool ActiveExecutionSet::UsesProvider(
    SchedulerScopeProviderKey provider) const noexcept {
    return std::any_of(
        Partitions.begin(),
        Partitions.end(),
        [&](const auto& partition) {
            return partition != nullptr && partition->UsesProvider(provider);
        });
}

bool ActiveExecutionSet::TryBeginOperation(
    ActiveExecutionOperation operation) noexcept {
    auto expected = ActiveExecutionOperation::Idle;
    return operation != ActiveExecutionOperation::Idle &&
           _operation.compare_exchange_strong(
               expected,
               operation,
               std::memory_order_acq_rel,
               std::memory_order_acquire);
}

void ActiveExecutionSet::EndOperation(
    ActiveExecutionOperation operation) noexcept {
    auto expected = operation;
    static_cast<void>(_operation.compare_exchange_strong(
        expected,
        ActiveExecutionOperation::Idle,
        std::memory_order_release,
        std::memory_order_relaxed));
}

ActiveExecutionOperation ActiveExecutionSet::CurrentOperation() const noexcept {
    return _operation.load(std::memory_order_acquire);
}

Result<std::shared_ptr<AsyncQuiesceTransaction>>
ActiveExecutionSet::PrepareAsyncQuiesce(
    ModuleGenerationOwner owner,
    AsyncWorldIdentity world,
    AsyncCancelReason reason) {
    if (!TryBeginOperation(ActiveExecutionOperation::PreparingQuiesce)) {
        return Result<std::shared_ptr<AsyncQuiesceTransaction>>::Failure(
            "async.quiesce_transaction_conflict",
            "The execution set already has an Execute, Quiesce, or retirement operation in progress.");
    }
    std::size_t participantCapacity = 0;
    for (const auto& partition : Partitions) {
        if (partition == nullptr) continue;
        const auto scopeCount = partition->AsyncScopes().size();
        const auto count = scopeCount == 0 ? std::size_t{1} : scopeCount;
        if (count > std::numeric_limits<std::size_t>::max() -
                        participantCapacity) {
            EndOperation(ActiveExecutionOperation::PreparingQuiesce);
            return Result<std::shared_ptr<AsyncQuiesceTransaction>>::Failure(
                "async.quiesce_transaction_capacity_overflow",
                "The compiled execution contains too many asynchronous quiesce participants.");
        }
        participantCapacity += count;
    }
    std::shared_ptr<AsyncQuiesceTransaction> transaction;
    try {
        transaction = std::make_shared<AsyncQuiesceTransaction>();
        transaction->Execution.reserve(participantCapacity);
        transaction->Workers.reserve(participantCapacity);
    } catch (...) {
        EndOperation(ActiveExecutionOperation::PreparingQuiesce);
        return Result<std::shared_ptr<AsyncQuiesceTransaction>>::Failure(
            "async.quiesce_transaction_allocation_failed",
            "The Host could not allocate a bounded quiesce transaction.");
    }
    transaction->Owner = owner;
    transaction->World = world;
    transaction->Reason = reason;
    transaction->Target = this;
    const auto rollback = [&]() noexcept {
        bool restored = true;
        for (auto participant = transaction->Workers.rbegin();
             participant != transaction->Workers.rend(); ++participant) {
            restored = participant->Arena
                           ->AbortQuiesce(participant->Token)
                           .IsSuccess() && restored;
        }
        for (auto participant = transaction->Execution.rbegin();
             participant != transaction->Execution.rend(); ++participant) {
            restored = participant->Partition->AsyncState()
                           ->AbortQuiesce(participant->Token)
                           .IsSuccess() && restored;
        }
        transaction->Workers.clear();
        transaction->Execution.clear();
        if (restored) {
            EndOperation(ActiveExecutionOperation::PreparingQuiesce);
        } else {
            _operation.store(
                ActiveExecutionOperation::CommittedRetiring,
                std::memory_order_release);
        }
        return restored;
    };
    // Until a Prepared handle escapes, this stack frame owns rollback even
    // when a participant's failure diagnostic or its forwarding copy throws.
    auto rollbackPreparing = [&](ActiveExecutionSet*) noexcept {
        static_cast<void>(rollback());
    };
    std::unique_ptr<ActiveExecutionSet, decltype(rollbackPreparing)>
        preparationGuard(this, rollbackPreparing);
    const auto fail = [&](const Error& error) {
        const bool restored = rollback();
        static_cast<void>(preparationGuard.release());
        return Result<std::shared_ptr<AsyncQuiesceTransaction>>::Failure(
            restored ? error.Code() : "async.quiesce_prepare_rollback_failed",
            restored ? error.Message()
                     : "A prepared participant could not be restored; the execution remains resident and closed to admission.");
    };
    const auto prepareExecution = [&](
                                  const std::shared_ptr<CompiledExecutionPartition>& partition,
                                  AsyncOwnerScopeIdentity scope)
        -> Result<void> {
        if (auto* runtime = partition->AsyncState(); runtime != nullptr) {
            auto prepared = runtime->PrepareQuiesce(
                scope.Owner, scope.Scope, reason);
            if (!prepared) {
                return Result<void>::Failure(prepared.GetError());
            }
            try {
                transaction->Execution.push_back(AsyncQuiesceParticipant{
                    partition,
                    scope.Owner,
                    scope.Scope,
                    prepared.Value(),
                });
            } catch (...) {
                static_cast<void>(runtime->AbortQuiesce(prepared.Value()));
                return Result<void>::Failure(
                    "async.quiesce_transaction_allocation_failed",
                    "The Host could not retain an execution quiesce participant.");
            }
        }
        return Result<void>::Success();
    };
    const auto prepareWorker = [&](
                                  const std::shared_ptr<CompiledExecutionPartition>& partition,
                                  AsyncOwnerScopeIdentity scope)
        -> Result<void> {
        auto* arena = partition->TaskGroups();
        if (arena == nullptr || std::any_of(
                transaction->Workers.begin(),
                transaction->Workers.end(),
                [&](const auto& participant) {
                    return participant.Arena == arena &&
                           participant.Owner == scope.Owner &&
                           participant.Scope == scope.Scope;
                })) {
            return Result<void>::Success();
        }
        auto prepared = arena->PrepareQuiesce(
            scope.Owner, scope.Scope, reason);
        if (!prepared) {
            return Result<void>::Failure(prepared.GetError());
        }
        try {
            transaction->Workers.push_back(AsyncWorkerQuiesceParticipant{
                arena,
                scope.Owner,
                scope.Scope,
                prepared.Value(),
            });
        } catch (...) {
            static_cast<void>(arena->AbortQuiesce(prepared.Value()));
            return Result<void>::Failure(
                "async.quiesce_transaction_allocation_failed",
                "The Host could not retain a WorkerArena quiesce participant.");
        }
        return Result<void>::Success();
    };
    const auto prepareParticipants = [&](const auto& prepareScope) -> Result<void> {
        for (const auto& partition : Partitions) {
            if (partition == nullptr) continue;
            const auto scopes = partition->AsyncScopes();
            if (scopes.empty()) {
                auto prepared = prepareScope(
                    partition, AsyncOwnerScopeIdentity{owner, world});
                if (!prepared) return prepared;
                continue;
            }
            for (const auto& scope : scopes) {
                if ((owner.IsValid() && scope.Owner != owner) ||
                    (world.IsValid() && scope.Scope != world)) {
                    continue;
                }
                auto prepared = prepareScope(partition, scope);
                if (!prepared) return prepared;
            }
        }
        return Result<void>::Success();
    };
    // Match the existing Commit order. Workers-then-execution rollback is now
    // the exact reverse of Prepare across both participant arrays.
    auto executionPrepared = prepareParticipants(prepareExecution);
    if (!executionPrepared) return fail(executionPrepared.GetError());
    auto workersPrepared = prepareParticipants(prepareWorker);
    if (!workersPrepared) return fail(workersPrepared.GetError());
    transaction->Phase.store(
        AsyncQuiesceTransactionPhase::Prepared,
        std::memory_order_release);
    static_cast<void>(preparationGuard.release());
    return Result<std::shared_ptr<AsyncQuiesceTransaction>>::Success(
        std::move(transaction));
}

Result<AsyncQuiesceReport> ActiveExecutionSet::CommitAsyncQuiesce(
    const std::shared_ptr<AsyncQuiesceTransaction>& transaction) noexcept {
    if (transaction == nullptr || transaction->Target != this) {
        return Result<AsyncQuiesceReport>::Failure(
            "async.quiesce_transaction_invalid",
            "The execution quiesce transaction is not prepared.");
    }
    const auto phase = transaction->Phase.load(std::memory_order_acquire);
    const auto operation = CurrentOperation();
    const bool prepared =
        phase == AsyncQuiesceTransactionPhase::Prepared &&
        operation == ActiveExecutionOperation::PreparingQuiesce;
    const bool retry =
        phase == AsyncQuiesceTransactionPhase::ResidentRetiring &&
        operation == ActiveExecutionOperation::CommittedRetiring;
    if (!prepared && !retry) {
        return Result<AsyncQuiesceReport>::Failure(
            "async.quiesce_transaction_conflict",
            "The execution set already has an Execute, Quiesce, or retirement operation in progress.");
    }
    // Scheduler stores the last strong execution reference in the transaction.
    // Keep it alive until all accesses through this have completed below.
    const auto executionOwner = transaction->ExecutionOwner;
    static_cast<void>(executionOwner);
    auto expected = phase;
    if (!transaction->Phase.compare_exchange_strong(
            expected,
            AsyncQuiesceTransactionPhase::CommittedRetiring,
            std::memory_order_acq_rel,
            std::memory_order_acquire)) {
        return Result<AsyncQuiesceReport>::Failure(
            "async.quiesce_transaction_not_committable",
            "Only a Prepared execution quiesce transaction can Commit.");
    }
    AsyncQuiesceReport combined;
    const auto appendBlocker = [&](ModuleGenerationOwner owner,
                                   AsyncScopeIdentity scope,
                                   const Error& error,
                                   std::uint64_t partition,
                                   bool workerArena) noexcept {
        ++combined.RemainingBlockers;
        if (combined.BlockerCount == combined.Blockers.size()) {
            ++combined.DroppedBlockers;
            return;
        }
        auto& blocker = combined.Blockers[combined.BlockerCount++];
        blocker.Owner = owner;
        blocker.Scope = scope;
        blocker.Partition = partition;
        blocker.WorkerArena = workerArena;
        CopyAsyncBlockerError(blocker.Error, error);
    };
    for (auto& participant : transaction->Execution) {
        if (participant.Committed) continue;
        auto committed = participant.Partition->AsyncState()->CommitQuiesce(
            participant.Token);
        if (!committed) {
            appendBlocker(
                participant.Owner,
                participant.Scope,
                committed.GetError(),
                participant.Partition->Id().Value,
                false);
            continue;
        }
        participant.Committed = true;
        combined.CancelledWork += committed.Value().CancelledWork;
        combined.CompletionOwnedWork += committed.Value().CompletionOwnedWork;
        combined.ReleasedTriggers += committed.Value().ReleasedTriggers;
        combined.ReleasedLocalStates += committed.Value().ReleasedLocalStates;
        combined.RemainingBlockers += committed.Value().RemainingBlockers;
        combined.CompletionDrain.Consumed +=
            committed.Value().CompletionDrain.Consumed;
        combined.CompletionDrain.Completed +=
            committed.Value().CompletionDrain.Completed;
        combined.CompletionDrain.Failed += committed.Value().CompletionDrain.Failed;
        combined.CompletionDrain.Rejected +=
            committed.Value().CompletionDrain.Rejected;
        combined.CompletionDrain.MadeProgress =
            combined.CompletionDrain.MadeProgress ||
            committed.Value().CompletionDrain.MadeProgress;
        combined.AdmissionClosed = combined.AdmissionClosed ||
                                   committed.Value().AdmissionClosed;
    }
    for (auto& participant : transaction->Workers) {
        if (participant.Committed) continue;
        auto committed = participant.Arena->CommitQuiesce(
            participant.Token);
        if (!committed) {
            appendBlocker(
                participant.Owner,
                participant.Scope,
                committed.GetError(),
                0,
                true);
        } else {
            participant.Committed = true;
            combined.RemainingBlockers += committed.Value().RemainingBlockers;
            combined.AdmissionClosed = combined.AdmissionClosed ||
                                       committed.Value().AdmissionClosed;
        }
    }
    transaction->Phase.store(
        combined.BlockerCount == 0 && combined.DroppedBlockers == 0
            ? (combined.RemainingBlockers == 0
                   ? AsyncQuiesceTransactionPhase::Retired
                   : AsyncQuiesceTransactionPhase::CommittedRetiring)
            : AsyncQuiesceTransactionPhase::ResidentRetiring,
        std::memory_order_release);
    if (combined.BlockerCount != 0 || combined.DroppedBlockers != 0) {
        _operation.store(
            ActiveExecutionOperation::CommittedRetiring,
            std::memory_order_release);
        return Result<AsyncQuiesceReport>::Success(combined);
    }
    transaction->Execution.clear();
    transaction->Workers.clear();
    transaction->ExecutionOwner.reset();
    _operation.store(
        combined.RemainingBlockers == 0
            ? ActiveExecutionOperation::Idle
            : ActiveExecutionOperation::CommittedRetiring,
        std::memory_order_release);
    return Result<AsyncQuiesceReport>::Success(combined);
}

Result<void> ActiveExecutionSet::AbortAsyncQuiesce(
    const std::shared_ptr<AsyncQuiesceTransaction>& transaction) noexcept {
    if (transaction == nullptr || transaction->Target != this) {
        return Result<void>::Failure(
            "async.quiesce_transaction_invalid",
            "The execution quiesce transaction is not abortable.");
    }
    // The transaction may own the final shared reference to this execution
    // set. Retain that reference across transaction cleanup and the final
    // operation-state write.
    const auto executionOwner = transaction->ExecutionOwner;
    static_cast<void>(executionOwner);
    if (CurrentOperation() != ActiveExecutionOperation::PreparingQuiesce) {
        return Result<void>::Failure(
            "async.quiesce_transaction_conflict",
            "The execution set already has an Execute, Quiesce, or retirement operation in progress.");
    }
    auto expected = AsyncQuiesceTransactionPhase::Prepared;
    if (!transaction->Phase.compare_exchange_strong(
            expected,
            AsyncQuiesceTransactionPhase::Aborted,
            std::memory_order_acq_rel,
            std::memory_order_acquire)) {
        return Result<void>::Failure(
            "async.quiesce_transaction_not_abortable",
            "Only a Prepared execution quiesce transaction can Abort.");
    }
    if (const auto hook = ExecutionAbortClaimedHook.load(std::memory_order_acquire)) hook();
    Error firstFailure;
    for (auto participant = transaction->Workers.rbegin();
         participant != transaction->Workers.rend(); ++participant) {
        const auto aborted = participant->Arena->AbortQuiesce(
            participant->Token);
        if (!aborted && firstFailure.Code().empty()) {
            firstFailure = aborted.GetError();
        }
    }
    for (auto participant = transaction->Execution.rbegin();
         participant != transaction->Execution.rend(); ++participant) {
        const auto aborted = participant->Partition->AsyncState()->AbortQuiesce(
            participant->Token);
        if (!aborted && firstFailure.Code().empty()) {
            firstFailure = aborted.GetError();
        }
    }
    transaction->Execution.clear();
    transaction->Workers.clear();
    transaction->ExecutionOwner.reset();
    if (!firstFailure.Code().empty()) {
        transaction->Phase.store(
            AsyncQuiesceTransactionPhase::ResidentRetiring,
            std::memory_order_release);
        _operation.store(
            ActiveExecutionOperation::CommittedRetiring,
            std::memory_order_release);
        return Result<void>::Failure(firstFailure);
    }
    _operation.store(ActiveExecutionOperation::Idle, std::memory_order_release);
    return Result<void>::Success();
}

Result<AsyncQuiesceReport> ActiveExecutionSet::BeginAsyncQuiesce(
    ModuleGenerationOwner owner,
    AsyncWorldIdentity world,
    AsyncCancelReason reason) {
    auto prepared = PrepareAsyncQuiesce(owner, world, reason);
    if (!prepared) {
        return Result<AsyncQuiesceReport>::Failure(prepared.GetError());
    }
    auto committed = CommitAsyncQuiesce(prepared.Value());
    if (!committed &&
        prepared.Value()->Phase.load(std::memory_order_acquire) ==
            AsyncQuiesceTransactionPhase::Prepared) {
        static_cast<void>(AbortAsyncQuiesce(prepared.Value()));
    }
    return committed;
}

AsyncRetirementPumpReport ActiveExecutionSet::PumpAsyncRetirement(
    ModuleGenerationOwner owner,
    AsyncWorldIdentity world) noexcept {
    AsyncRetirementPumpReport combined;
    auto previous = _operation.load(std::memory_order_acquire);
    while (previous == ActiveExecutionOperation::Idle ||
           previous == ActiveExecutionOperation::CommittedRetiring) {
        if (_operation.compare_exchange_weak(
                previous,
                ActiveExecutionOperation::PumpingRetirement,
                std::memory_order_acq_rel,
                std::memory_order_acquire)) {
            break;
        }
    }
    if (previous != ActiveExecutionOperation::Idle &&
        previous != ActiveExecutionOperation::CommittedRetiring) {
        return combined;
    }
    for (const auto& partition : Partitions) {
        if (partition == nullptr) continue;
        if (auto* runtime = partition->AsyncState(); runtime != nullptr) {
            const auto report = runtime->PumpRetirement(
                owner,
                world,
                static_cast<std::size_t>(-1),
                true,
                ExecutionIdentity,
                PlanGeneration,
                partition->Id().Value);
            combined.CompletionsDrained += report.CompletionsDrained;
            combined.WorkReaped += report.WorkReaped;
            combined.TriggersReleased += report.TriggersReleased;
            combined.LocalStatesReleased += report.LocalStatesReleased;
            combined.BorrowBlocked += report.BorrowBlocked;
            combined.RemainingBlockers += report.RemainingBlockers;
            combined.MadeProgress = combined.MadeProgress || report.MadeProgress;
        }
        if (auto* arena = partition->TaskGroups(); arena != nullptr) {
            // WorkerArena is shared, but retirement identity is partition
            // scoped. Pump every (arena, partition) pair so later partitions
            // cannot leave their TaskGroups behind indefinitely.
            const auto report = arena->PumpRetirement(
                owner, world, static_cast<std::size_t>(-1),
                ExecutionIdentity, PlanGeneration, partition->Id().Value);
            combined.WorkReaped += report.WorkReaped;
            combined.BorrowBlocked += report.BorrowBlocked;
            combined.RemainingBlockers += report.RemainingBlockers;
            combined.MadeProgress = combined.MadeProgress || report.MadeProgress;
        }
    }
    _operation.store(previous, std::memory_order_release);
    return combined;
}

bool ActiveExecutionSet::HasAsyncRetirementBlocker(
    ModuleGenerationOwner owner,
    AsyncWorldIdentity world) const noexcept {
    for (const auto& partition : Partitions) {
        if (partition == nullptr) continue;
        const auto* runtime = partition->AsyncState();
        if (runtime != nullptr &&
            runtime->HasRetirementBlocker(
                owner,
                world,
                ExecutionIdentity,
                PlanGeneration,
                partition->Id().Value)) {
            return true;
        }
        const auto* arena = partition->TaskGroups();
        if (arena != nullptr &&
            arena->HasRetirementBlocker(
                owner,
                world,
                ExecutionIdentity,
                PlanGeneration,
                partition->Id().Value)) {
            return true;
        }
    }
    return false;
}

}  // namespace tye

// Executor's oneTBB-dependent implementation lives in
// OneTbbExecutionBackend.cpp. This translation unit intentionally stays free
// of third-party headers.
