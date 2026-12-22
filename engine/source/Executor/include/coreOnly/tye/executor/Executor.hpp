#ifndef TYE_CORE_EXECUTOR_EXECUTOR_HPP
#define TYE_CORE_EXECUTOR_EXECUTOR_HPP

// Internal kernel contract. This header is never installed for modules.

#include <cstdint>
#include <memory>
#include <span>

#include <Executor/include/coreOnly/tye/executor/ActiveExecutionSet.hpp>
#include <Executor/include/coreOnly/tye/executor/AsyncAdmissionLedger.hpp>
#include <Executor/include/coreOnly/tye/executor/AsyncTaskGroupRuntime.hpp>
#include <Executor/include/coreOnly/tye/executor/CompiledExecutionGraph.hpp>
#include <Executor/include/coreOnly/tye/executor/ExecutionTrace.hpp>
#include <Executor/include/coreOnly/tye/execution/ExecutionPlan.hpp>
#include <Executor/include/coreOnly/tye/execution/ExecutionReport.hpp>
#include <Scheduler/include/Interface/tye/system/SchedulerCommand.hpp>
#include <Scheduler/include/Support/tye/system/CommandPackage.hpp>
#include <ModuleSdk/include/Support/tye/common/Result.hpp>

namespace tye {

class Executor {
public:
    static constexpr const char* TyeStableTypeName =
        "tye.core.executor";
    static constexpr std::uint64_t TyeExecutionContractVersion = 2;

    Executor();
    explicit Executor(AsyncTaskGroupRuntimeConfig workerConfig);
    ~Executor();

    Executor(const Executor&) = delete;
    Executor& operator=(const Executor&) = delete;

    // Admission occurs now, never through a borrowed ledger in a compile job.
    // Every Compile holds an immutable pool snapshot; replacing/closing this
    // setting cannot invalidate in-flight compile storage or existing records.
#if TYE_KERNEL_EXECUTION_DIAGNOSTICS
    Result<void> ConfigureCompiledDiagnostics(BudgetLedger& ledger, std::size_t bytes = 8u * 1024u * 1024u) {
        auto storage = GraphDiagnosticStorage::Create(ledger, bytes);
        if (!storage) return Result<void>::Failure("diagnostic.graph_budget_rejected", "Compiled diagnostic storage could not be admitted.");
        std::atomic_store_explicit(&_diagnosticStorage, std::move(storage), std::memory_order_release);
        return Result<void>::Success();
    }
    void DisableCompiledDiagnostics() noexcept {
        std::atomic_store_explicit(&_diagnosticStorage, std::shared_ptr<GraphDiagnosticStorage>{}, std::memory_order_release);
    }
    bool CompiledDiagnosticsEnabled() const noexcept {
        return static_cast<bool>(std::atomic_load_explicit(&_diagnosticStorage, std::memory_order_acquire));
    }
    Result<void> StartExecutionTrace(BudgetLedger& ledger,
        std::size_t capacity = ExecutionTraceSession::DefaultCapacity, std::size_t bytes = 8u * 1024u * 1024u) {
        auto created = ExecutionTraceSession::Create(ledger, capacity, bytes);
        if (!created) return Result<void>::Failure(created.GetError());
        auto lock = detail::LockExecutionTraceMutex(_traceControl);
        auto old = std::atomic_load_explicit(&_trace, std::memory_order_acquire);
        if (old) old->Stop();
        std::atomic_store_explicit(&_trace, std::move(created).Value(), std::memory_order_release);
        return Result<void>::Success();
    }
    void StopExecutionTrace() noexcept {
        auto lock = detail::LockExecutionTraceMutex(_traceControl);
        auto session = std::atomic_load_explicit(&_trace, std::memory_order_acquire);
        if (session) session->Stop();
    }
    Result<std::shared_ptr<const ExecutionTraceSnapshot>> ReadExecutionTrace() const {
        auto session = std::atomic_load_explicit(&_trace, std::memory_order_acquire);
        return session ? session->Snapshot() : Result<std::shared_ptr<const ExecutionTraceSnapshot>>::Success({});
    }
#else
    Result<void> ConfigureCompiledDiagnostics(BudgetLedger&, std::size_t = 8u * 1024u * 1024u) {
        return Result<void>::Failure("kernel.feature_not_compiled", "Execution diagnostics were excluded from this kernel build.");
    }
    void DisableCompiledDiagnostics() noexcept {}
    bool CompiledDiagnosticsEnabled() const noexcept { return false; }
    Result<void> StartExecutionTrace(BudgetLedger&, std::size_t = ExecutionTraceSession::DefaultCapacity,
        std::size_t = 8u * 1024u * 1024u) {
        return Result<void>::Failure("kernel.feature_not_compiled", "Execution diagnostics were excluded from this kernel build.");
    }
    void StopExecutionTrace() noexcept {}
    Result<std::shared_ptr<const ExecutionTraceSnapshot>> ReadExecutionTrace() const {
        return Result<std::shared_ptr<const ExecutionTraceSnapshot>>::Failure(
            "kernel.feature_not_compiled", "Execution diagnostics were excluded from this kernel build.");
    }
#endif
    CompiledDiagnosticCollectionView CaptureCompiledDiagnostics(const ActiveExecutionSet& execution,
        std::span<const std::shared_ptr<CompiledExecutionPartition>> retired = {}) const noexcept;
    CompiledDiagnosticCollectionView CaptureCompiledDiagnostic(
        CompiledGraphDiagnosticView graph, std::uint64_t execution, std::uint64_t generation) const noexcept;

    // compileBudget is an exclusive synchronous borrow of a committed Graph
    // estimate. No other thread may resize/release it during this call. It is
    // not retained by the result; Scheduler transfers its owner after success.
    Result<CompiledExecutionGraph> Compile(
        const CommandPackage<SchedulerCommand>& package,
        AmbiguousAccessPolicy accessPolicy,
        bool detailedConflictDiagnostics = false,
        ExecutionMode mode = ExecutionMode::Parallel,
        BudgetReservation* compileBudget = nullptr);

    Result<std::shared_ptr<CompiledExecutionPartition>> Compile(
        const ExecutionPartitionPlan& partition,
        BudgetReservation* compileBudget = nullptr);

    // Fallible preparation and allocation-free final subset selection are separate.
    Result<void> PrepareExecutionOrder(ActiveExecutionSet& execution);
    Result<void> PreparePublicationOrder(ActiveExecutionSet& execution,
        std::vector<std::shared_ptr<CompiledExecutionPartition>> alternatives);
    bool PreparePublicationChoice(ActiveExecutionSet& execution, const CompiledExecutionPartition* partition,
        std::uint64_t closureMask, bool add) noexcept;
    bool SelectPublicationOrder(ActiveExecutionSet& execution, std::uint64_t successfulClosures = 0) noexcept;

    ExecutionReport Execute(
        CompiledExecutionGraph& graph,
        const ScopeExecutionSnapshot& scopes);

    ExecutionReport Execute(
        ActiveExecutionSet& execution,
        const ScopeExecutionSnapshot& scopes);

    [[nodiscard]] std::uint64_t AsyncProgressRevision() const noexcept;
    void WaitForAsyncProgress(
        std::uint64_t observed,
        std::chrono::nanoseconds maximum) const noexcept;
    void NotifyAsyncProgress() noexcept;

private:
    friend struct diagnostic_test::TraceAccess;
    Result<CompiledExecutionGraph> Compile(
        const CommandPackage<SchedulerCommand>& package,
        std::span<const AsyncTriggerBindingSpec> triggers,
        AmbiguousAccessPolicy accessPolicy,
        bool detailedConflictDiagnostics,
        bool asyncRuntimeRequired = false,
        ExecutionMode mode = ExecutionMode::Parallel,
        BudgetReservation* compileBudget = nullptr);

    std::shared_ptr<AsyncAdmissionLedger> _asyncAdmission;
#if TYE_KERNEL_EXECUTION_DIAGNOSTICS
    std::shared_ptr<GraphDiagnosticStorage> _diagnosticStorage;
    std::mutex _traceControl;
    std::shared_ptr<ExecutionTraceSession> _trace;
#endif
    std::shared_ptr<ExecutionTraceSession> CurrentExecutionTrace() const noexcept {
#if TYE_KERNEL_EXECUTION_DIAGNOSTICS
        return std::atomic_load_explicit(&_trace, std::memory_order_acquire);
#else
        return {};
#endif
    }
    std::shared_ptr<AsyncTaskGroupRuntime> _workerArena;
    std::shared_ptr<AsyncProgressSignal> _asyncProgress;
};

}  // namespace tye

#endif  // TYE_CORE_EXECUTOR_EXECUTOR_HPP
#include <chrono>
