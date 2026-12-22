#ifndef TYE_EXECUTOR_EXECUTION_TRACE_HPP
#define TYE_EXECUTOR_EXECUTION_TRACE_HPP

#include <chrono>
#include <mutex>
#include <Executor/include/coreOnly/tye/executor/ExecutionDiagnostics.hpp>
#include <Executor/include/coreOnly/tye/execution/ExecutionReport.hpp>

namespace tye {

namespace diagnostic_test { struct TraceAccess; }
namespace detail {
[[nodiscard]] std::unique_lock<std::mutex> LockExecutionTraceMutex(
    std::mutex& mutex, bool tryOnly = false);
}

enum class ExecutionTraceKind : std::uint8_t {
    CallbackBegin, CallbackEnd, CommandOutcome, DispatchFailed, Skipped, Waiting,
    Start, Terminal, CheckPoint, SchedulerReady, SchedulerBridge, StrictDispatch,
    TriggerObservation, TriggerArmed, TriggerTerminal, TriggerClaim,
    TriggerCommit, TriggerAbort, TriggerReset, TriggerRetirementReset
};
enum class TraceStartCoverage : std::uint8_t { Observed, Unknown };

struct ExecutionTraceRecord final {
    std::uint64_t Sequence = 0, Nanoseconds = 0, Worker = 0;
    std::uint64_t Graph = 0, Node = 0, ExecutionSet = 0, PlanGeneration = 0, Partition = 0, Epoch = 0;
    ExecutionTraceKind Kind = ExecutionTraceKind::Start;
    CommandSkipReason SkipReason = CommandSkipReason::DependencyFailed;
    bool Succeeded = false;
    bool HasNode = false, HasEpoch = false, HasTrigger = false;
    bool HasPendingTargets = false;
    AsyncTriggerSnapshot Trigger;
    std::uint64_t ClaimRevision = 0;
    ExecutionNodeId Target;
};

struct ExecutionTraceSnapshot final {
    struct Occurrence final {
        AsyncTriggerBindingHandle Binding;
        std::uint64_t Sequence = 0, OriginEpoch = 0;
        bool ArmObserved = false, TerminalObserved = false, ResetObserved = false;
        TraceStartCoverage StartCoverage = TraceStartCoverage::Unknown;
        bool Complete = false;
    };
    explicit ExecutionTraceSnapshot(std::shared_ptr<GraphDiagnosticStorage> storage)
        : Storage(std::move(storage)), Records(Storage.get()), Graphs(Storage.get()), Occurrences(Storage.get()) {}
    std::shared_ptr<GraphDiagnosticStorage> Storage;
    std::uint64_t Window = 0, CaptureNanoseconds = 0, Capacity = 0, Reserved = 0, Dropped = 0;
    std::uint64_t EpochHolders = 0, Writers = 0;
    bool Closed = false, Interrupted = false, Complete = false, MetadataComplete = true;
    bool WindowComplete = false, OccurrencesComplete = false, ContentionLost = false, DropCountExact = true;
    std::pmr::vector<ExecutionTraceRecord> Records;
    std::pmr::vector<CompiledGraphDiagnosticView> Graphs;
    std::pmr::vector<Occurrence> Occurrences;
};

class ExecutionTraceSession final {
public:
    static constexpr std::size_t DefaultCapacity = 8192, MaximumCapacity = 65536;
    static constexpr std::size_t GraphCapacity = 256;
#if TYE_KERNEL_EXECUTION_DIAGNOSTICS
    static Result<std::shared_ptr<ExecutionTraceSession>> Create(
        BudgetLedger& ledger, std::size_t capacity = DefaultCapacity, std::size_t bytes = 8u * 1024u * 1024u);
    ExecutionTraceSession(std::shared_ptr<GraphDiagnosticStorage> storage, std::size_t capacity, std::uint64_t window);
    // Nonblocking linearized admission, distinct Epoch holders and slot writers.
    bool EnterEpoch() noexcept;
    void LeaveEpoch() noexcept;
    void Stop() noexcept;
    void Write(ExecutionTraceRecord record) noexcept;
    void RegisterGraph(const CompiledGraphDiagnosticView& graph) noexcept;
    Result<std::shared_ptr<const ExecutionTraceSnapshot>> Snapshot() const;
private:
    friend struct diagnostic_test::TraceAccess;
    struct Slot { std::atomic<bool> Ready{false}; ExecutionTraceRecord Value; };
    struct GraphSlot { std::atomic<bool> Ready{false}; CompiledGraphDiagnosticView Value; };
    static constexpr std::uint64_t ClosedBit = std::uint64_t{1} << 63;
    static constexpr std::uint64_t InterruptedBit = std::uint64_t{1} << 62;
    static constexpr std::uint64_t LossBit = std::uint64_t{1} << 61;
    static constexpr std::uint64_t ClosedLossBit = std::uint64_t{1} << 60;
    static constexpr std::uint64_t CountMask = (std::uint64_t{1} << 30) - 1;
    static constexpr std::uint64_t WriterUnit = std::uint64_t{1} << 30;
    bool Enter(std::uint64_t unit) noexcept;
    void Drop() noexcept;
    std::uint64_t Now() const noexcept;
    std::shared_ptr<GraphDiagnosticStorage> _storage;
    std::pmr::vector<Slot> _slots;
    std::pmr::vector<GraphSlot> _graphs;
    const std::uint64_t _window;
    const std::chrono::steady_clock::time_point _start;
    std::atomic<std::uint64_t> _admission{0}, _reserved{0}, _dropped{0};
    std::atomic<bool> _metadataIncomplete{false};
    std::atomic<bool> _dropCountInexact{false};
    std::mutex _graphMutex;
    std::size_t _graphCount = 0;
#else
    // No collector, clocks, counters, locks or storage in the stripped build.
    static Result<std::shared_ptr<ExecutionTraceSession>> Create(
        BudgetLedger&, std::size_t = DefaultCapacity, std::size_t = 8u * 1024u * 1024u) {
        return Result<std::shared_ptr<ExecutionTraceSession>>::Failure(
            "kernel.feature_not_compiled", "Execution diagnostics were excluded from this kernel build.");
    }
    bool EnterEpoch() noexcept { return false; }
    void LeaveEpoch() noexcept {}
    void Stop() noexcept {}
    void Write(ExecutionTraceRecord) noexcept {}
    void RegisterGraph(const CompiledGraphDiagnosticView&) noexcept {}
    Result<std::shared_ptr<const ExecutionTraceSnapshot>> Snapshot() const {
        return Result<std::shared_ptr<const ExecutionTraceSnapshot>>::Failure(
            "kernel.feature_not_compiled", "Execution diagnostics were excluded from this kernel build.");
    }
#endif
};

} // namespace tye
#endif
