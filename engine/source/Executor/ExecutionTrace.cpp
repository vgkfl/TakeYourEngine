#include <Executor/include/coreOnly/tye/executor/ExecutionTrace.hpp>
#include <Executor/include/coreOnly/tye/executor/Executor.hpp>
#include <Executor/include/coreOnly/tye/executor/GraphCompileTestHooks.hpp>
#include <common/include/coreOnly/tye/common/CheckedIdentity.hpp>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <system_error>
#include <tuple>

namespace tye {
namespace {
std::uint64_t NextIdentity(std::atomic<std::uint64_t>& source) noexcept {
    auto value = source.load(std::memory_order_relaxed);
    for (unsigned attempt = 0; attempt < 8 && value != 0; ++attempt) {
        auto next = value;
        const auto identity = TakeIdentity(next);
        if (source.compare_exchange_weak(value, next, std::memory_order_relaxed)) return identity;
    }
    return 0;
}
std::atomic<std::uint64_t> NextWindow{1}, NextWorker{1};
std::atomic<diagnostic_test::TraceMutexHook> TraceMutexHookForTesting{nullptr};
}
void diagnostic_test::SetTraceMutexHook(TraceMutexHook hook) noexcept {
    TraceMutexHookForTesting.store(hook, std::memory_order_release);
}
std::mutex& diagnostic_test::TraceAccess::Control(Executor& owner) noexcept { return owner._traceControl; }
std::mutex& diagnostic_test::TraceAccess::Graph(ExecutionTraceSession& owner) noexcept { return owner._graphMutex; }
std::shared_ptr<ExecutionTraceSession> diagnostic_test::TraceAccess::Session(const Executor& owner) noexcept {
    return std::atomic_load_explicit(&owner._trace, std::memory_order_acquire);
}
std::unique_lock<std::mutex> detail::LockExecutionTraceMutex(std::mutex& mutex, bool tryOnly) {
    try {
        if (const auto hook = TraceMutexHookForTesting.load(std::memory_order_acquire)) hook(&mutex, tryOnly);
        if (tryOnly) return std::unique_lock<std::mutex>(mutex, std::try_to_lock);
        return std::unique_lock<std::mutex>(mutex);
    } catch (const std::system_error&) {
        std::fputs("Host execution trace synchronization failed\n", stderr);
        std::abort();
    }
}

bool diagnostic_test::AdvanceTraceIdentitySource(TraceIdentitySource kind, std::uint64_t next) noexcept {
    auto& source = kind == TraceIdentitySource::Window ? NextWindow : NextWorker;
    auto current = source.load(std::memory_order_relaxed);
    while (current != 0 && (next == 0 || next >= current)) {
        if (source.compare_exchange_weak(current, next, std::memory_order_relaxed)) return true;
    }
    return false;
}

ExecutionTraceSession::ExecutionTraceSession(std::shared_ptr<GraphDiagnosticStorage> storage,
    std::size_t capacity, std::uint64_t window)
    : _storage(std::move(storage)), _slots(capacity, _storage.get()),
      _graphs(GraphCapacity, _storage.get()), _window(window), _start(std::chrono::steady_clock::now()) {}

Result<std::shared_ptr<ExecutionTraceSession>> ExecutionTraceSession::Create(
    BudgetLedger& ledger, std::size_t capacity, std::size_t bytes) {
    if (capacity == 0 || capacity > MaximumCapacity)
        return Result<std::shared_ptr<ExecutionTraceSession>>::Failure("diagnostic.trace_capacity", "Trace capacity is outside the bounded range.");
    try {
        auto storage = GraphDiagnosticStorage::Create(ledger, bytes);
        const auto window = NextIdentity(NextWindow);
        if (storage && window != 0) return Result<std::shared_ptr<ExecutionTraceSession>>::Success(
            std::allocate_shared<ExecutionTraceSession>(GraphDiagnosticAllocator<ExecutionTraceSession>(storage),
                storage, capacity, window));
    } catch (...) {}
    return Result<std::shared_ptr<ExecutionTraceSession>>::Failure("diagnostic.trace_budget", "Trace storage or identity unavailable.");
}

void ExecutionTraceSession::Drop() noexcept {
    auto value = _dropped.load(std::memory_order_relaxed);
    for (unsigned attempt = 0; attempt < 8 && value != std::numeric_limits<std::uint64_t>::max(); ++attempt)
        if (_dropped.compare_exchange_weak(value, value + 1, std::memory_order_relaxed)) return;
    _dropCountInexact.store(true, std::memory_order_relaxed);
}

bool ExecutionTraceSession::Enter(std::uint64_t unit) noexcept {
    auto state = _admission.load(std::memory_order_acquire);
    for (unsigned attempt = 0; attempt < 8; ++attempt) {
        if (state & ClosedBit) return false;
        const auto count = unit == 1 ? state & CountMask : (state >> 30) & CountMask;
        if (count == CountMask) break;
        if (_admission.compare_exchange_weak(state, state + unit, std::memory_order_acq_rel)) return true;
    }
    // Rejection linearizes here. Stop freezes the pre-close loss bit. A late
    // rejected attempt cannot change a previously complete closed window.
    if (!(_admission.fetch_or(LossBit, std::memory_order_acq_rel) & ClosedBit)) Drop();
    return false;
}
bool ExecutionTraceSession::EnterEpoch() noexcept { return Enter(1); }
void ExecutionTraceSession::LeaveEpoch() noexcept { _admission.fetch_sub(1, std::memory_order_release); }
void ExecutionTraceSession::Stop() noexcept {
    // Control-plane operation, never called by a runtime transition writer.
    auto state = _admission.load(std::memory_order_acquire);
    while (!(state & ClosedBit)) {
        const auto interrupted = (state & (ClosedLossBit - 1)) != 0 ? InterruptedBit : 0;
        const auto loss = (state & LossBit) != 0 ? ClosedLossBit : 0;
        if (_admission.compare_exchange_weak(state, state | ClosedBit | interrupted | loss, std::memory_order_acq_rel)) return;
    }
}
std::uint64_t ExecutionTraceSession::Now() const noexcept {
    const auto value = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now() - _start).count();
    return value < 0 ? 0 : static_cast<std::uint64_t>(value);
}
void ExecutionTraceSession::Write(ExecutionTraceRecord record) noexcept {
    if (!Enter(WriterUnit)) return;
    struct Release { std::atomic<std::uint64_t>& State; ~Release() { State.fetch_sub(WriterUnit, std::memory_order_release); } } release{_admission};
    auto index = _reserved.load(std::memory_order_relaxed);
    bool reserved = false;
    for (unsigned attempt = 0; attempt < 8 && index < _slots.size(); ++attempt)
        if (_reserved.compare_exchange_weak(index, index + 1, std::memory_order_relaxed)) { reserved = true; break; }
    if (!reserved) { Drop(); return; }
    thread_local const std::uint64_t worker = NextIdentity(NextWorker);
    if (worker == 0) { Drop(); return; }
    record.Sequence = index + 1; record.Worker = worker; record.Nanoseconds = Now();
    _slots[index].Value = record;
    _slots[index].Ready.store(true, std::memory_order_release);
}
void ExecutionTraceSession::RegisterGraph(const CompiledGraphDiagnosticView& graph) noexcept {
    // Caller has an Epoch admission. No business waits for a diagnostic reader.
    auto lock = detail::LockExecutionTraceMutex(_graphMutex, true);
    if (!lock.owns_lock()) { _metadataIncomplete.store(true, std::memory_order_relaxed); return; }
    for (std::size_t i = 0; i < _graphCount; ++i) if (_graphs[i].Value.Graph == graph.Graph) return;
    if (_graphCount == _graphs.size()) { _metadataIncomplete.store(true, std::memory_order_relaxed); return; }
    if (graph.Availability != GraphDiagnosticAvailability::Available)
        _metadataIncomplete.store(true, std::memory_order_relaxed);
    auto& slot = _graphs[_graphCount++];
    slot.Value = graph;
    slot.Ready.store(true, std::memory_order_release);
}
Result<std::shared_ptr<const ExecutionTraceSnapshot>> ExecutionTraceSession::Snapshot() const {
    try {
        auto output = std::allocate_shared<ExecutionTraceSnapshot>(
            GraphDiagnosticAllocator<ExecutionTraceSnapshot>(_storage), _storage);
        const auto state = _admission.load(std::memory_order_acquire);
        output->Window = _window; output->CaptureNanoseconds = Now(); output->Capacity = _slots.size();
        output->Closed = (state & ClosedBit) != 0; output->Interrupted = (state & InterruptedBit) != 0;
        output->EpochHolders = state & CountMask; output->Writers = (state >> 30) & CountMask;
        output->ContentionLost = (state & (output->Closed ? ClosedLossBit : LossBit)) != 0;
        output->Reserved = _reserved.load(std::memory_order_acquire);
        output->Dropped = _dropped.load(std::memory_order_relaxed);
        output->DropCountExact = !_dropCountInexact.load(std::memory_order_relaxed);
        output->MetadataComplete = !_metadataIncomplete.load(std::memory_order_relaxed);
        output->Records.reserve(output->Reserved);
        for (std::size_t i = 0; i < output->Reserved; ++i)
            if (_slots[i].Ready.load(std::memory_order_acquire)) output->Records.push_back(_slots[i].Value);
        for (const auto& slot : _graphs)
            if (slot.Ready.load(std::memory_order_acquire)) output->Graphs.push_back(slot.Value);
        for (const auto& event : output->Records) {
            const auto graph = std::find_if(output->Graphs.begin(), output->Graphs.end(),
                [&](const auto& value) { return value.Graph == event.Graph && value.Value; });
            if (event.Graph == 0 || graph == output->Graphs.end()) output->MetadataComplete = false;
            if (!event.HasTrigger || event.Trigger.Sequence == 0) continue;
            output->Occurrences.push_back({event.Trigger.Binding, event.Trigger.Sequence, event.Trigger.OriginEpoch,
                event.Kind == ExecutionTraceKind::TriggerArmed,
                event.Kind == ExecutionTraceKind::TriggerTerminal,
                event.Kind == ExecutionTraceKind::TriggerReset || event.Kind == ExecutionTraceKind::TriggerRetirementReset});
        }
        const auto key = [](const auto& occurrence) {
            return std::tuple{occurrence.Binding.Provider, occurrence.Binding.Index, occurrence.Binding.Generation,
                occurrence.Sequence, occurrence.OriginEpoch};
        };
        std::sort(output->Occurrences.begin(), output->Occurrences.end(), [&](const auto& a, const auto& b) { return key(a) < key(b); });
        std::size_t count = 0;
        for (const auto value : output->Occurrences) {
            if (count != 0 && key(output->Occurrences[count - 1]) == key(value)) {
                auto& prior = output->Occurrences[count - 1];
                prior.ArmObserved |= value.ArmObserved; prior.TerminalObserved |= value.TerminalObserved;
                prior.ResetObserved |= value.ResetObserved;
            } else output->Occurrences[count++] = value;
        }
        output->Occurrences.resize(count);
        output->OccurrencesComplete = true;
        for (auto& occurrence : output->Occurrences) {
            occurrence.StartCoverage = occurrence.ArmObserved ? TraceStartCoverage::Observed : TraceStartCoverage::Unknown;
            occurrence.Complete = occurrence.ArmObserved && occurrence.TerminalObserved && occurrence.ResetObserved;
            output->OccurrencesComplete &= occurrence.Complete;
        }
        output->WindowComplete = output->Closed && !output->Interrupted && !output->ContentionLost &&
            output->EpochHolders == 0 && output->Writers == 0 && output->DropCountExact &&
            output->Dropped == 0 && output->Records.size() == output->Reserved && output->MetadataComplete;
        output->Complete = output->WindowComplete && output->OccurrencesComplete;
        return Result<std::shared_ptr<const ExecutionTraceSnapshot>>::Success(std::move(output));
    } catch (...) {
        return Result<std::shared_ptr<const ExecutionTraceSnapshot>>::Failure(
            "diagnostic.trace_snapshot_budget", "Trace snapshot could not be retained within its pool.");
    }
}
} // namespace tye
