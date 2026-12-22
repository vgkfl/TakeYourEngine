#include "SchedulerPrivate.hpp"

namespace tye {
Result<AsyncQuiesceReport> Scheduler::BeginAsyncQuiesce(
    ModuleGenerationOwner owner,
    AsyncWorldIdentity world,
    AsyncCancelReason reason) {
    std::shared_ptr<ActiveExecutionSet> execution;
    {
        PublicationVisibilityGuard visibility(_publicationVisibility);
        auto lock = LockPlanBuildMutex();
        execution = _registryActiveExecution != nullptr
                        ? _registryActiveExecution
                        : _activeExecution;
    }
    if (execution == nullptr) {
        AsyncQuiesceReport report;
        report.AdmissionClosed = true;
        return Result<AsyncQuiesceReport>::Success(report);
    }
    return execution->BeginAsyncQuiesce(owner, world, reason);
}

Result<std::shared_ptr<AsyncQuiesceTransaction>>
Scheduler::PrepareAsyncQuiesce(
    ModuleGenerationOwner owner,
    AsyncWorldIdentity world,
    AsyncCancelReason reason) {
    std::shared_ptr<ActiveExecutionSet> execution;
    {
        PublicationVisibilityGuard visibility(_publicationVisibility);
        auto lock = LockPlanBuildMutex();
        execution = _registryActiveExecution != nullptr
                        ? _registryActiveExecution
                        : _activeExecution;
    }
    if (execution == nullptr) {
        try {
            auto empty = std::make_shared<AsyncQuiesceTransaction>();
            empty->Owner = owner;
            empty->World = world;
            empty->Reason = reason;
            empty->Phase.store(
                AsyncQuiesceTransactionPhase::Prepared,
                std::memory_order_release);
            return Result<std::shared_ptr<AsyncQuiesceTransaction>>::Success(
                std::move(empty));
        } catch (const std::bad_alloc&) {
            return Result<std::shared_ptr<AsyncQuiesceTransaction>>::Failure(
                "async.quiesce_transaction_allocation_failed",
                "The Host could not allocate a bounded quiesce transaction.");
        }
    }
    auto prepared = execution->PrepareAsyncQuiesce(owner, world, reason);
    if (prepared) {
        prepared.Value()->ExecutionOwner = execution;
        {
            auto lock = LockPlanBuildMutex();
            _preparedAsyncQuiesce = prepared.Value();
            _preparedQuiesceExecution = execution;
        }
        NotifyControlWork();
    }
    return prepared;
}

Result<AsyncQuiesceReport> Scheduler::CommitAsyncQuiesce(
    const std::shared_ptr<AsyncQuiesceTransaction>& transaction) noexcept {
    if (transaction == nullptr) {
        return Result<AsyncQuiesceReport>::Failure(
            "async.quiesce_transaction_invalid",
            "The Scheduler quiesce transaction is not prepared.");
    }
    const auto phase = transaction->Phase.load(std::memory_order_acquire);
    if (phase != AsyncQuiesceTransactionPhase::Prepared &&
        phase != AsyncQuiesceTransactionPhase::ResidentRetiring) {
        return Result<AsyncQuiesceReport>::Failure(
            "async.quiesce_transaction_invalid",
            "The Scheduler quiesce transaction is neither prepared nor retryable.");
    }
    if (transaction->ExecutionOwner == nullptr) {
        AsyncQuiesceReport report;
        report.AdmissionClosed = true;
        transaction->Phase.store(
            AsyncQuiesceTransactionPhase::Retired,
            std::memory_order_release);
        return Result<AsyncQuiesceReport>::Success(report);
    }
    return transaction->ExecutionOwner->CommitAsyncQuiesce(transaction);
}

Result<void> Scheduler::AbortAsyncQuiesce(
    const std::shared_ptr<AsyncQuiesceTransaction>& transaction) noexcept {
    if (transaction == nullptr ||
        transaction->Phase.load(std::memory_order_acquire) !=
            AsyncQuiesceTransactionPhase::Prepared) {
        return Result<void>::Failure(
            "async.quiesce_transaction_invalid",
            "The Scheduler quiesce transaction is not abortable.");
    }
    if (transaction->ExecutionOwner == nullptr) {
        transaction->Phase.store(
            AsyncQuiesceTransactionPhase::Aborted,
            std::memory_order_release);
        return Result<void>::Success();
    }
    auto aborted = transaction->ExecutionOwner->AbortAsyncQuiesce(transaction);
    if (aborted) NotifyControlWork();
    return aborted;
}

void Scheduler::PumpAsyncRetirements() noexcept {
    AsyncTaskGroupRuntime::PumpRetainedArenaRegistry();
    std::vector<std::shared_ptr<ActiveExecutionSet>> executions;
    try {
        PublicationVisibilityGuard visibility(_publicationVisibility);
        auto lock = LockPlanBuildMutex();
        const auto add = [&](const auto& execution) {
            if (execution != nullptr &&
                std::find(executions.begin(), executions.end(), execution) ==
                    executions.end()) {
                executions.push_back(execution);
            }
        };
        // Stop may Commit the current execution before it can clear the graph.
        // Only an already committed set is eligible; pumping an ordinary active
        // execution would cancel its live work.
        if (_activeExecution != nullptr &&
            _activeExecution->CurrentOperation() == ActiveExecutionOperation::CommittedRetiring) {
            add(_activeExecution);
        }
        if (_registryActiveExecution != nullptr &&
            _registryActiveExecution->CurrentOperation() == ActiveExecutionOperation::CommittedRetiring) {
            add(_registryActiveExecution);
        }
        add(_boundaryRetiredExecution);
        for (const auto& [generation, record] : _planBuilds) {
            static_cast<void>(generation);
            if (record != nullptr) add(record->RetiredExecution);
        }
    } catch (...) {
        // Gathering is only a temporary view. Keep every registry owner and
        // retry on the control thread instead of escaping this noexcept pump.
        NotifyControlWork();
        return;
    }
    for (const auto& execution : executions) {
        static_cast<void>(execution->PumpAsyncRetirement());
    }
    AsyncTaskGroupRuntime::PumpRetainedArenaRegistry();
}

bool Scheduler::HasAsyncRetirementBlocker(
    ModuleGenerationOwner owner,
    AsyncWorldIdentity world) const noexcept {
    std::vector<std::shared_ptr<ActiveExecutionSet>> executions;
    {
        PublicationVisibilityGuard visibility(_publicationVisibility);
        auto lock = LockPlanBuildMutex();
        try {
            executions.reserve(_planBuilds.size() + 4);
            const auto add = [&](const auto& execution) {
                if (execution != nullptr &&
                    std::find(executions.begin(), executions.end(), execution) ==
                        executions.end()) {
                    executions.push_back(execution);
                }
            };
            add(_activeExecution);
            add(_registryActiveExecution);
            add(_boundaryRetiredExecution);
            for (const auto& [generation, record] : _planBuilds) {
                static_cast<void>(generation);
                if (record != nullptr) add(record->RetiredExecution);
            }
        } catch (...) {
            return true;
        }
    }
    return std::any_of(
        executions.begin(), executions.end(), [&](const auto& execution) {
            return execution->HasAsyncRetirementBlocker(owner, world);
        });
}
} // namespace tye
