#ifndef TYE_CORE_EXECUTOR_ACTIVE_EXECUTION_SET_HPP
#define TYE_CORE_EXECUTOR_ACTIVE_EXECUTION_SET_HPP

// Internal kernel contract. This header is never installed for modules.

#include <cstddef>
#include <cstdint>
#include <atomic>
#include <memory>
#include <vector>

#include <Executor/include/coreOnly/tye/executor/CompiledExecutionPartition.hpp>

namespace tye {

struct ActiveExecutionSet;

enum class ActiveExecutionOperation : std::uint8_t {
    Idle,
    Executing,
    PreparingQuiesce,
    CommittedRetiring,
    PumpingRetirement,
};

enum class AsyncQuiesceTransactionPhase : std::uint8_t {
    Preparing,
    Prepared,
    CommittedRetiring,
    ResidentRetiring,
    Retired,
    Aborted,
};

struct AsyncQuiesceParticipant final {
    std::shared_ptr<CompiledExecutionPartition> Partition;
    ModuleGenerationOwner Owner;
    AsyncScopeIdentity Scope;
    AsyncQuiesceToken Token;
    bool Committed = false;
};

struct AsyncWorkerQuiesceParticipant final {
    AsyncTaskGroupRuntime* Arena = nullptr;
    ModuleGenerationOwner Owner;
    AsyncScopeIdentity Scope;
    AsyncQuiesceToken Token;
    bool Committed = false;
};

struct AsyncQuiesceTransaction final {
    ModuleGenerationOwner Owner;
    AsyncWorldIdentity World;
    AsyncCancelReason Reason = AsyncCancelReason::Quiesce;
    std::vector<AsyncQuiesceParticipant> Execution;
    std::vector<AsyncWorkerQuiesceParticipant> Workers;
    std::atomic<AsyncQuiesceTransactionPhase> Phase{
        AsyncQuiesceTransactionPhase::Preparing};
    ActiveExecutionSet* Target = nullptr;
    std::shared_ptr<ActiveExecutionSet> ExecutionOwner;
};

struct ActiveExecutionSet final {
    std::uint64_t PlanGeneration = 0;
    std::vector<std::shared_ptr<CompiledExecutionPartition>> Partitions;
    // Kept after the historical aggregate members so internal test and
    // scheduler construction sites retain their pre-async initialization.
    std::uint64_t ExecutionIdentity = 0;
    ExecutionMode Mode = ExecutionMode::Parallel;
    std::uint64_t OrderFingerprint = 0;
    // Fixed at preparation/publication, never sorted by Execute.
    std::vector<std::shared_ptr<CompiledExecutionPartition>> StrictOrder;
    // Publication-only alternatives. Finalize releases unused pins outside locks.
    std::vector<std::shared_ptr<CompiledExecutionPartition>> StrictDirectory;
    struct StrictChoice { std::uint64_t RemoveMask = 0, AddMask = 0; bool InitiallyActive = false; };
    std::vector<StrictChoice> StrictChoices;
    // Reference lookup only; pointer order never determines command/partition order.
    std::vector<std::pair<const CompiledExecutionPartition*, std::size_t>> StrictLookup;
    std::size_t StrictSelectionVisits = 0;

    [[nodiscard]] std::size_t NodeCount() const noexcept;
    [[nodiscard]] std::size_t CheckPointCount() const noexcept;
    [[nodiscard]] std::vector<SchedulerScopeId> Scopes() const;
    [[nodiscard]] bool UsesProvider(
        SchedulerScopeProviderKey provider) const noexcept;
    Result<std::shared_ptr<AsyncQuiesceTransaction>> PrepareAsyncQuiesce(
        ModuleGenerationOwner owner = {},
        AsyncWorldIdentity world = {},
        AsyncCancelReason reason = AsyncCancelReason::Quiesce);
    Result<AsyncQuiesceReport> CommitAsyncQuiesce(
        const std::shared_ptr<AsyncQuiesceTransaction>& transaction) noexcept;
    Result<void> AbortAsyncQuiesce(
        const std::shared_ptr<AsyncQuiesceTransaction>& transaction) noexcept;
    Result<AsyncQuiesceReport> BeginAsyncQuiesce(
        ModuleGenerationOwner owner = {},
        AsyncWorldIdentity world = {},
        AsyncCancelReason reason = AsyncCancelReason::Quiesce);
    AsyncRetirementPumpReport PumpAsyncRetirement(
        ModuleGenerationOwner owner = {},
        AsyncWorldIdentity world = {}) noexcept;
    [[nodiscard]] bool HasAsyncRetirementBlocker(
        ModuleGenerationOwner owner = {},
        AsyncWorldIdentity world = {}) const noexcept;

    [[nodiscard]] bool TryBeginOperation(
        ActiveExecutionOperation operation) noexcept;
    void EndOperation(ActiveExecutionOperation operation) noexcept;
    [[nodiscard]] ActiveExecutionOperation CurrentOperation() const noexcept;

    // Aggregate construction is used by Scheduler publication sites. The
    // field is internal-only; transitions remain centralized by the methods.
    std::atomic<ActiveExecutionOperation> _operation{
        ActiveExecutionOperation::Idle};
    // Diagnostic mirror only: reading the lazily assigned business identity
    // during first Execute would race. Zero means no execution observed yet.
    std::atomic<std::uint64_t> DiagnosticExecutionIdentity{0};
};

}  // namespace tye

#endif  // TYE_CORE_EXECUTOR_ACTIVE_EXECUTION_SET_HPP
