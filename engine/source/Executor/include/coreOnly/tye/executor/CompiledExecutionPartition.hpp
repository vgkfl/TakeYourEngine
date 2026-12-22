#ifndef TYE_CORE_EXECUTOR_COMPILED_EXECUTION_PARTITION_HPP
#define TYE_CORE_EXECUTOR_COMPILED_EXECUTION_PARTITION_HPP

// Internal kernel contract. This header is never installed for modules.

#include <cstddef>
#include <span>
#include <utility>
#include <vector>

#include <Executor/include/coreOnly/tye/executor/CompiledExecutionGraph.hpp>
#include <Executor/include/coreOnly/tye/executor/AsyncExecutionRuntime.hpp>
#include <Executor/include/coreOnly/tye/execution/ExecutionPlan.hpp>

namespace tye {

class BudgetReservation;
class AsyncTaskGroupRuntime;
class Executor;
class Scheduler;

class CompiledExecutionPartition final {
public:
    ~CompiledExecutionPartition() = default;

    CompiledExecutionPartition(const CompiledExecutionPartition&) = delete;
    CompiledExecutionPartition& operator=(const CompiledExecutionPartition&) =
        delete;
    CompiledExecutionPartition(CompiledExecutionPartition&&) = delete;
    CompiledExecutionPartition& operator=(CompiledExecutionPartition&&) =
        delete;

    [[nodiscard]] ExecutionPartitionId Id() const noexcept { return _id; }
    [[nodiscard]] ExecutionMode Mode() const noexcept { return _graph.Mode(); }
    [[nodiscard]] std::uint64_t OrderFingerprint() const noexcept { return _graph.OrderFingerprint(); }
    [[nodiscard]] std::span<const PlanUnitId> StableUnits() const noexcept { return _stableUnits; }
    [[nodiscard]] ExecutionPartitionFingerprint Fingerprint() const noexcept {
        return _fingerprint;
    }
    [[nodiscard]] std::size_t NodeCount() const noexcept {
        return _graph.NodeCount();
    }
    [[nodiscard]] CompiledGraphDiagnosticView DiagnosticGraph() const noexcept { return _graph.DiagnosticGraph(); }
    [[nodiscard]] std::size_t CheckPointCount() const noexcept {
        return _graph.CheckPointCount();
    }
    [[nodiscard]] std::span<const SchedulerScopeId> Scopes() const noexcept {
        return _graph.Scopes();
    }
    [[nodiscard]] bool UsesProvider(
        SchedulerScopeProviderKey provider) const noexcept {
        return _graph.UsesProvider(provider);
    }
    [[nodiscard]] std::span<const Error> Diagnostics() const noexcept {
        return _graph.Diagnostics();
    }
    [[nodiscard]] std::span<const AsyncOwnerScopeIdentity>
    AsyncScopes() const noexcept {
        return _asyncScopes;
    }
    [[nodiscard]] AsyncExecutionRuntime* AsyncState() noexcept;
    [[nodiscard]] const AsyncExecutionRuntime* AsyncState() const noexcept;
    [[nodiscard]] AsyncTaskGroupRuntime* TaskGroups() noexcept;
    [[nodiscard]] const AsyncTaskGroupRuntime* TaskGroups() const noexcept;

private:
    friend class Executor;
    friend class Scheduler;

    void AttachBudget(
        std::shared_ptr<BudgetReservation> budget) noexcept {
        _budget = std::move(budget);
    }

    CompiledExecutionPartition(
        ExecutionPartitionId id,
        ExecutionPartitionFingerprint fingerprint,
        CompiledExecutionGraph graph,
        std::vector<AsyncOwnerScopeIdentity> asyncScopes,
        std::vector<PlanUnitId> stableUnits) noexcept
        : _id(id),
          _fingerprint(fingerprint),
          _graph(std::move(graph)),
          _asyncScopes(std::move(asyncScopes)),
          _stableUnits(std::move(stableUnits)) {}

    // Reverse destruction: release all graph-owned storage before its charge.
    std::shared_ptr<BudgetReservation> _budget;
    ExecutionPartitionId _id;
    ExecutionPartitionFingerprint _fingerprint;
    CompiledExecutionGraph _graph;
    std::vector<AsyncOwnerScopeIdentity> _asyncScopes;
    std::vector<PlanUnitId> _stableUnits;
};

}  // namespace tye

#endif  // TYE_CORE_EXECUTOR_COMPILED_EXECUTION_PARTITION_HPP
