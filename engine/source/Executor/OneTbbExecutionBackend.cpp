#include <Executor/include/coreOnly/tye/executor/Executor.hpp>
#include <Executor/include/coreOnly/tye/executor/EpochOwnerWake.hpp>
#include <Executor/include/coreOnly/tye/executor/GraphCompileTestHooks.hpp>
#include <Executor/include/coreOnly/tye/executor/AsyncTaskGroupRuntimeTestHooks.hpp>
#include <common/include/coreOnly/tye/common/BudgetLedger.hpp>
#include <common/include/coreOnly/tye/common/CheckedIdentity.hpp>
#include <Executor/include/coreOnly/tye/executor/AsyncCommandContext.hpp>
#include <Executor/include/coreOnly/tye/executor/OneTbbVersionContract.hpp>
#include <Executor/include/coreOnly/tye/execution/CommandRunContextHostAccess.hpp>
#include <Executor/include/coreOnly/tye/execution/CommandAccessGrantSet.hpp>
#include <Executor/include/coreOnly/tye/execution/CommandPlacementGrant.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <functional>
#include <limits>
#include <memory>
#include <memory_resource>
#include <map>
#include <mutex>
#include <new>
#include <optional>
#include <queue>
#include <string>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#else
#include <dlfcn.h>
#endif

#include <oneapi/tbb/flow_graph.h>
#include <oneapi/tbb/global_control.h>
#include <oneapi/tbb/task_arena.h>
#include <oneapi/tbb/task_group.h>
#include <oneapi/tbb/version.h>

static_assert(
    std::string_view(TBB_VERSION_STRING) ==
        tye::executor_detail::RequiredOneTbbProductVersion,
    "TYE Executor requires oneTBB product version 2023.1.0.");
static_assert(
    TBB_INTERFACE_VERSION ==
        tye::executor_detail::RequiredOneTbbInterfaceVersion,
    "TYE Executor requires oneTBB interface version 12190.");

namespace tye {
namespace {

std::atomic<std::uint64_t> NextExecutionSetIdentity{1};
std::atomic<std::uint64_t> NextExecutionEpochIdentity{1};
std::atomic<std::uint64_t> NextWorkerArenaIdentity{1};

std::uint64_t AllocateExecutionIdentity(
    std::atomic<std::uint64_t>& source) noexcept {
    return TakeIdentity(source);
}

std::uint64_t AllocateWorkerArenaIdentity() {
    const auto identity = AllocateExecutionIdentity(NextWorkerArenaIdentity);
    if (identity == 0) throw std::overflow_error("executor.worker_arena_identity_exhausted");
    return identity;
}

struct OneTbbRuntimeVersion final {
    std::string Product;
    int Interface = 0;
    std::string LibraryPath;
};

std::string ResolveOneTbbRuntimeLibraryPath() {
#if defined(_WIN32)
    HMODULE module = nullptr;
    const auto address = reinterpret_cast<LPCSTR>(
        &::TBB_runtime_interface_version);
    if (GetModuleHandleExA(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            address,
            &module) != 0) {
        std::array<char, 32768> path{};
        const auto length = GetModuleFileNameA(
            module, path.data(), static_cast<DWORD>(path.size()));
        if (length != 0 && length < path.size()) {
            return std::string(path.data(), length);
        }
    }
#else
    const auto* symbol =
        dlsym(RTLD_DEFAULT, "TBB_runtime_interface_version");
    Dl_info information{};
    if (symbol != nullptr && dladdr(symbol, &information) != 0 &&
        information.dli_fname != nullptr) {
        return information.dli_fname;
    }
#endif
    return "<unavailable>";
}

const OneTbbRuntimeVersion& GetOneTbbRuntimeVersion() {
    static const OneTbbRuntimeVersion version = [] {
        const auto* product = ::TBB_runtime_version();
        return OneTbbRuntimeVersion{
            product == nullptr ? "<null>" : product,
            ::TBB_runtime_interface_version(),
            ResolveOneTbbRuntimeLibraryPath(),
        };
    }();
    return version;
}

using ContinueMessage = oneapi::tbb::flow::continue_msg;
using ContinueNode = oneapi::tbb::flow::continue_node<ContinueMessage>;
using AsyncNode = oneapi::tbb::flow::async_node<ContinueMessage, ContinueMessage>;
using BroadcastNode = oneapi::tbb::flow::broadcast_node<ContinueMessage>;
using StrictDispatchNode = oneapi::tbb::flow::function_node<std::size_t, ContinueMessage>;
using Sender = oneapi::tbb::flow::sender<ContinueMessage>;
using Receiver = oneapi::tbb::flow::receiver<ContinueMessage>;

enum class NodeState : std::uint8_t {
    Pending,
    Waiting,
    Succeeded,
    Failed,
    Skipped,
};

struct RuntimeNode final {
    std::unique_ptr<ContinueNode> Ready;
    std::unique_ptr<AsyncNode> OwnerDispatch;
    std::vector<std::size_t> Incoming;
    std::size_t DiagnosticOutput = 0;
    std::size_t DiagnosticInput = 0;

    [[nodiscard]] Sender& Output() const noexcept {
        return OwnerDispatch != nullptr
                   ? static_cast<Sender&>(
                         oneapi::tbb::flow::output_port<0>(*OwnerDispatch))
                   : static_cast<Sender&>(*Ready);
    }
};

struct AsyncTargetGate final {
    TypeId Trigger = 0;
    AsyncTriggerBindingHandle Binding;
    ExecutionNodeId Target;
    AsyncTargetActivationPolicy Activation =
        AsyncTargetActivationPolicy::RequireSuccess;
    std::shared_ptr<const void> CodeLifetime;
};

struct AsyncProducerGate final {
    TypeId Trigger = 0;
    AsyncTriggerBindingHandle Binding;
    ModuleGenerationOwner Owner;
    AsyncWorldIdentity World;
    std::shared_ptr<const void> CodeLifetime;
};

std::size_t MaxValue(
    std::atomic<std::size_t>& target,
    std::size_t value) noexcept {
    auto current = target.load(std::memory_order_relaxed);
    while (current < value &&
           !target.compare_exchange_weak(
               current, value, std::memory_order_relaxed)) {
    }
    return target.load(std::memory_order_relaxed);
}

// Backend facility failure is an invariant failure, not a normal task outcome.
// Keep the existing allocation policy as the outermost Host OOM boundary.
template<class Body>
decltype(auto) HostBackendBoundary(Body&& body) {
    return detail::HostFatalAllocationBoundary([&]() -> decltype(auto) {
        try {
            return std::forward<Body>(body)();
        } catch (const std::system_error&) {
            std::fputs("TYE fatal: Host backend synchronization failed.\n", stderr);
            std::abort();
        }
    });
}

std::atomic<graph_compile_test::OwnerQueueAdmissionHook> OwnerQueueAdmissionForTesting{nullptr};

struct EpochCoordinator final {
#if TYE_KERNEL_EXECUTION_DIAGNOSTICS
    std::shared_ptr<ExecutionTraceSession> Trace;
#endif
    EpochCoordinator(
        std::size_t partitionCount,
        const ScopeExecutionSnapshot& scopes,
        std::uint64_t executionSetIdentity,
        std::uint64_t planGeneration) noexcept
        : PartitionCount(partitionCount),
          Scopes(scopes),
          ExecutionSetIdentity(executionSetIdentity),
          PlanGeneration(planGeneration),
          Identity(AllocateExecutionIdentity(NextExecutionEpochIdentity)),
          OwnerWake(MainMutex, MainCondition, executionSetIdentity,
              planGeneration, Identity) {}

    void QueueMainTask(std::function<void()> task) {
        if (const auto hook = OwnerQueueAdmissionForTesting.load(std::memory_order_acquire)) hook();
        {
            std::scoped_lock lock(MainMutex);
            MainTasks.push_back(std::move(task));
        }
        MainCondition.notify_one();
    }

    void SignalTerminal() noexcept {
        {
            std::scoped_lock lock(MainMutex);
            ++TerminalCount;
        }
        MainCondition.notify_one();
    }

    void PumpOwners() {
        const auto deadline = LocationDirectory::NowNs() + 1000000;
        for (const auto& directory : Directories) directory->DriveCurrentOwner(deadline);
    }

    template<class Done>
    void WaitUntil(Done done) {
        while (true) {
            std::function<void()> task;
            {
                auto lock = OwnerWake.PumpAndWait([&] { PumpOwners(); },
                    !Directories.empty(), done, [&] { return !MainTasks.empty(); });
                if (!MainTasks.empty()) {
                    task = std::move(MainTasks.front());
                    MainTasks.pop_front();
                } else if (done()) {
                    break;
                }
            }
            if (task) {
                task();
            }
        }
    }
    void WaitForTerminals() { WaitUntil([&] { return TerminalCount == PartitionCount; }); }

    void WaitForBackend(oneapi::tbb::flow::graph& graph) {
        const auto wait = [&] {
            HostBackendBoundary([&] { graph.wait_for_all(); });
        };
        if (Directories.empty()) { wait(); return; }
        // Use the existing oneTBB arena, not another pool or a detached waiter.
        // The owner remains available for platform events until the backend's
        // actual callback epilogues have drained.
        std::atomic<bool> drained{false};
        try {
            HostBackendBoundary([&] {
            oneapi::tbb::task_arena arena(oneapi::tbb::task_arena::attach{});
            arena.enqueue([&] {
                try { wait(); }
                catch (...) { CoreFatal.store(true, std::memory_order_release); }
                std::lock_guard lock(MainMutex);
                drained.store(true, std::memory_order_release);
                MainCondition.notify_all();
            });
            });
        } catch (...) {
            // Only parallel terminal drain or one strict CPU node reaches
            // here. No Named successor needs owner dispatch during this drain.
            // Failed drainer admission degrades event progress, not lifetime.
            CoreFatal.store(true, std::memory_order_release);
            try { wait(); } catch (...) {}
            return;
        }
        WaitUntil([&] { return drained.load(std::memory_order_acquire); });
    }

    const std::size_t PartitionCount;
    const ScopeExecutionSnapshot& Scopes;
    const std::uint64_t ExecutionSetIdentity;
    const std::uint64_t PlanGeneration;
    const std::uint64_t Identity;
    std::atomic<bool> CoreFatal{false};
    std::atomic<std::size_t> Running{0};
    std::atomic<std::size_t> MaxParallel{0};
    std::mutex MainMutex;
    std::condition_variable MainCondition;
    std::deque<std::function<void()>> MainTasks;
    std::vector<std::shared_ptr<LocationDirectory>> Directories;
    std::size_t TerminalCount = 0;
    EpochOwnerWake OwnerWake;
};

}  // namespace

namespace executor_detail {
// Called only by the current prepare/Execute owner, before publication or
// callbacks. Existing execution sets keep their identity after exhaustion.
Result<void> PrepareExecutionIdentity(ActiveExecutionSet& execution) {
    if (execution.ExecutionIdentity == 0)
        execution.ExecutionIdentity = AllocateExecutionIdentity(NextExecutionSetIdentity);
    if (execution.ExecutionIdentity == 0) return Result<void>::Failure(
        "executor.execution_identity_exhausted", "Execution identity space is exhausted.");
    return Result<void>::Success();
}
}

namespace graph_compile_test {
void SetOwnerQueueAdmissionHook(OwnerQueueAdmissionHook hook) noexcept {
    OwnerQueueAdmissionForTesting.store(hook, std::memory_order_release);
}
bool AdvanceIdentitySource(IdentitySource kind, std::uint64_t next) noexcept {
    auto& source = kind == IdentitySource::ExecutionSet ? NextExecutionSetIdentity
        : kind == IdentitySource::Epoch ? NextExecutionEpochIdentity : NextWorkerArenaIdentity;
    auto current = source.load(std::memory_order_relaxed);
    while (current != 0 && (next == 0 || next >= current)) {
        if (source.compare_exchange_weak(current, next, std::memory_order_relaxed)) return true;
    }
    return false;
}
namespace {
std::atomic<LifetimeProbeFactory> LifetimeFactory{nullptr};
std::atomic<EpilogueObserver> Epilogue{nullptr};
std::atomic<BudgetObserver> CompileObserver{nullptr};
std::atomic<PathQueryObserver> QueryObserver{nullptr};
std::atomic<AccessPairObserver> PairObserver{nullptr};
std::atomic<AccessDomainObserver> DomainObserver{nullptr};
std::atomic<OwnerWakeObserver> WakeObserver{nullptr};
}
void SetLifetimeProbeFactory(LifetimeProbeFactory factory) noexcept {
    LifetimeFactory.store(factory, std::memory_order_release);
}
void SetEpilogueObserver(EpilogueObserver observer) noexcept { Epilogue.store(observer, std::memory_order_release); }
void SetBudgetObserver(BudgetObserver observer) noexcept {
    CompileObserver.store(observer, std::memory_order_release);
}
void SetPathQueryObserver(PathQueryObserver observer) noexcept {
    QueryObserver.store(observer, std::memory_order_release);
}
void SetAccessPairObserver(AccessPairObserver observer) noexcept {
    PairObserver.store(observer, std::memory_order_release);
}
void SetAccessDomainObserver(AccessDomainObserver observer) noexcept {
    DomainObserver.store(observer, std::memory_order_release);
}
void SetOwnerWakeObserver(OwnerWakeObserver observer) noexcept {
    WakeObserver.store(observer, std::memory_order_release);
}
}

namespace {
using EdgePair = std::pair<std::size_t, std::size_t>;
using EdgeIndex = std::map<EdgePair, std::size_t>;
// Graph edge estimate policy 1 (code policy, NOT the user GraphEstimateVersion
// label): 64/input for Incoming; 192/input one-time credit; 256/unique edge
// for oneTBB successor storage and per-edge compile adjacency. Excludes RSS,
// allocator headers and exact third-party node sizes. Map allowance includes
// key/index, parent/children/color allowance and alignment; no bucket storage.
constexpr std::uint64_t EdgeCreditBytes = 192;
constexpr std::uint64_t PersistentEdgeBytes = 256;
constexpr std::uint64_t EdgeIndexNodeBytes =
    ((sizeof(EdgeIndex::value_type) + 4 * sizeof(void*) + alignof(std::max_align_t) - 1) /
     alignof(std::max_align_t)) * alignof(std::max_align_t);
struct CompileAllocationRejected final : std::bad_alloc {};

// One synchronous, exclusive borrow of the already committed Scheduler token.
// Construct before the lambda owning graph/scratch; destruct after its result.
// Scratch S includes all simultaneously live allocator requests from the edge
// vector, the domain lookup records and the two Access ordinal indexes.
// Domain records die before edge/pair scratch. No additional token or credit.
class CompileBudgetContext final : public std::pmr::memory_resource {
public:
    explicit CompileBudgetContext(BudgetReservation* token) noexcept
        : _token(token), _initial(token ? token->Bytes() : 0),
          _observer(graph_compile_test::CompileObserver.load(std::memory_order_acquire)) {}
    Result<void> Initialize(std::size_t inputs) {
        if (inputs > Maximum / EdgeCreditBytes) return Overflow();
        _credit = inputs * EdgeCreditBytes;
        if (_token && (_token->State() != BudgetReservationState::Committed || _initial < _credit ||
                       _token->Request().Subsystem != BudgetSubsystem::Graph ||
                       _token->Request().ValueKind != BudgetValueKind::Estimated))
            return Result<void>::Failure("scheduler.compile_budget_invalid", "Compile requires an exclusive committed Graph estimate.");
        _base = _token ? _initial - _credit : 0;
        _initialized = true;
        Observe(graph_compile_test::BudgetPhase::Started);
        return Result<void>::Success();
    }
    ~CompileBudgetContext() override {
        // Before settlement, every target is >= initial; rollback never borrows.
        // After settlement a wrapper failure belongs to the outer token owner.
        if (_initialized && !_settled && _token && _token->Bytes() >= _initial) RefundTo(_initial);
        if (_initialized && !_settled) Observe(graph_compile_test::BudgetPhase::Aborted);
    }
    Result<void> AddUnique() {
        if (_persistent > Maximum - PersistentEdgeBytes || _map > Maximum - EdgeIndexNodeBytes)
            return Overflow();
        const auto persistent = _persistent + PersistentEdgeBytes;
        const auto map = _map + EdgeIndexNodeBytes;
        auto result = ResizeTarget(persistent, map, _scratch);
        if (!result) return result;
        _persistent = persistent; _map = map;
        return Result<void>::Success();
    }
    void Observe(graph_compile_test::BudgetPhase phase, std::uint64_t allocation = 0) const noexcept {
        if (_observer) _observer({phase, _token, _initial, _base, _credit,
                                 _persistent, _map, _scratch, allocation});
    }
    Result<void> Finish() {
        // Called explicitly after the compile lambda destroyed map and all PMR vectors.
        if (_refundFailed || _scratch != 0)
            return Result<void>::Failure("scheduler.compile_budget_refund_failed", "Compile scratch refund did not complete.");
        if (_base > Maximum - _persistent) return Overflow();
        if (_token) {
            auto result = _token->Resize(_base + _persistent);
            if (!result) return result;
        }
        _map = 0;
        _settled = true;
        Observe(graph_compile_test::BudgetPhase::Settled);
        return Result<void>::Success();
    }
    const std::optional<Error>& AllocationFailure() const noexcept { return _allocationFailure; }
private:
    static constexpr auto Maximum = std::numeric_limits<std::uint64_t>::max();
    static Result<void> Overflow() {
        return Result<void>::Failure("scheduler.graph_budget_estimate_overflow", "Compile edge storage estimate overflowed.");
    }
    Result<void> ResizeTarget(std::uint64_t persistent, std::uint64_t map, std::uint64_t scratch) {
        if (persistent > Maximum - map || persistent + map > Maximum - scratch) return Overflow();
        const auto storage = std::max(_credit, persistent + map + scratch);
        if (_base > Maximum - storage) return Overflow();
        return _token ? _token->Resize(_base + storage) : Result<void>::Success();
    }
    void RefundTo(std::uint64_t bytes) noexcept {
        if (!_token) return;
        try { if (!_token->Resize(bytes)) _refundFailed = true; }
        catch (...) { _refundFailed = true; }
    }
    void RefundScratch() noexcept {
        // Previously admitted arithmetic; _scratch only decreased.
        RefundTo(_base + std::max(_credit, _persistent + _map + _scratch));
    }
    void* do_allocate(std::size_t bytes, std::size_t alignment) override {
        auto result = bytes > Maximum - _scratch ? Overflow() : ResizeTarget(_persistent, _map, _scratch + bytes);
        if (!result) {
            _allocationFailure = result.GetError();
            throw CompileAllocationRejected{};
        }
        void* allocation;
        try { allocation = std::pmr::new_delete_resource()->allocate(bytes, alignment); }
        catch (...) { RefundScratch(); throw; }
        _scratch += bytes;
        Observe(graph_compile_test::BudgetPhase::Allocated, bytes);
        return allocation;
    }
    void do_deallocate(void* ptr, std::size_t bytes, std::size_t alignment) noexcept override {
        std::pmr::new_delete_resource()->deallocate(ptr, bytes, alignment);
        _scratch -= bytes;
        RefundScratch();
        Observe(graph_compile_test::BudgetPhase::Deallocated, bytes);
    }
    bool do_is_equal(const std::pmr::memory_resource& other) const noexcept override { return this == &other; }
    BudgetReservation* _token;
    std::uint64_t _initial, _base = 0, _credit = 0, _persistent = 0, _map = 0, _scratch = 0;
    bool _initialized = false, _settled = false, _refundFailed = false;
    std::optional<Error> _allocationFailure;
    graph_compile_test::BudgetObserver _observer;
};
}

struct CompiledExecutionGraph::Impl final {
    explicit Impl(std::size_t nodeCount, std::uint64_t executionIdentity)
        : LifetimeProbe([] {
              const auto factory = graph_compile_test::LifetimeFactory.load(std::memory_order_acquire);
              return factory ? factory() : std::shared_ptr<const void>{};
          }()),
          ExecutionSetIdentity(executionIdentity),
          Graph(),
          Start(Graph),
          States(std::make_unique<std::atomic<NodeState>[]>(nodeCount)),
          Results(nodeCount),
          SkipReasons(nodeCount),
          BlockingScopes(nodeCount),
          Commands(nodeCount),
          AsyncFeatureGrants(nodeCount),
          AsyncGrants(nodeCount),
          CommandWorlds(nodeCount) {}

    void TraceEvent(ExecutionTraceKind kind, std::uint64_t node, bool succeeded = false,
        CommandSkipReason reason = CommandSkipReason::DependencyFailed,
        const AsyncTriggerSnapshot* trigger = nullptr) noexcept {
#if TYE_KERNEL_EXECUTION_DIAGNOSTICS
        if (!ActiveEpoch || !ActiveEpoch->Trace) return;
        ExecutionTraceRecord record;
        record.Graph = Diagnostic.Graph; record.Node = node; record.HasNode = true;
        record.ExecutionSet = ActiveEpoch->ExecutionSetIdentity; record.PlanGeneration = ActiveEpoch->PlanGeneration;
        record.Partition = PartitionIdentity; record.Epoch = ActiveEpoch->Identity; record.HasEpoch = true;
        record.Kind = kind; record.Succeeded = succeeded; record.SkipReason = reason;
        if (trigger) { record.HasTrigger = true; record.HasPendingTargets = true; record.Trigger = *trigger; }
        ActiveEpoch->Trace->Write(record);
#endif
    }

    void Dispatch(std::size_t index,
        const std::shared_ptr<LocationDirectory::WorkTicket>& claimedLocation = {}) noexcept {
        auto* epoch = ActiveEpoch;
        if (epoch == nullptr) {
            return;
        }
        const auto running =
            epoch->Running.fetch_add(1, std::memory_order_relaxed) + 1;
        MaxValue(epoch->MaxParallel, running);

        bool callbackStarted = false;
        const auto finish = [&](NodeState state, CommandResult result = {}) {
            if (callbackStarted) TraceEvent(ExecutionTraceKind::CommandOutcome, index, result.Succeeded);
            else TraceEvent(state == NodeState::Waiting ? ExecutionTraceKind::Waiting :
                state == NodeState::Skipped ? ExecutionTraceKind::Skipped : ExecutionTraceKind::DispatchFailed,
                index, false, SkipReasons[index]);
            Results[index] = std::move(result);
            States[index].store(state, std::memory_order_release);
            epoch->Running.fetch_sub(1, std::memory_order_relaxed);
        };

        if (epoch->CoreFatal.load(std::memory_order_acquire)) {
            SkipReasons[index] = CommandSkipReason::CoreStopped;
            finish(NodeState::Skipped);
            return;
        }
        for (const auto dependency : Nodes[index].Incoming) {
            const auto state = States[dependency].load(std::memory_order_acquire);
            if (state == NodeState::Waiting) {
                SkipReasons[index] = CommandSkipReason::TriggerWaiting;
                finish(NodeState::Waiting);
                return;
            }
            if (state == NodeState::Failed || state == NodeState::Skipped) {
                SkipReasons[index] = CommandSkipReason::DependencyFailed;
                finish(NodeState::Skipped);
                return;
            }
        }

        const auto& command = Commands[index];
        for (const auto scope : command.Scopes.All) {
            if (epoch->Scopes.Query(scope) != SchedulerScopeState::Runnable) {
                SkipReasons[index] = CommandSkipReason::ScopeNotRunnable;
                BlockingScopes[index] = scope;
                finish(NodeState::Skipped);
                return;
            }
        }
        CommandResult result;
        std::shared_ptr<LocationDirectory::WorkTicket> locationTicket;
        try {
            AsyncCommandInvocationBinding asyncBinding;
            asyncBinding.Runtime = AsyncRuntime;
            asyncBinding.WorkerArena = WorkerArena.get();
            asyncBinding.Node = NodeIds[index];
            asyncBinding.Owner = command.Owner;
            asyncBinding.World = CommandWorlds[index];
            asyncBinding.CodeLifetime = command.Instance;
            asyncBinding.ExecutionSet = epoch->ExecutionSetIdentity;
            asyncBinding.PlanGeneration = epoch->PlanGeneration;
            asyncBinding.Partition = PartitionIdentity;
            asyncBinding.Epoch = epoch->Identity;
            asyncBinding.GrantedFeatures = AsyncFeatureGrants[index];
            asyncBinding.Grant = AsyncGrants[index];
            asyncBinding.Affinity = command.Affinity;
            if (LocationGrants[index]) {
                asyncBinding.Placement = EffectiveInvocationPlacement::Named;
                asyncBinding.World = LocationGrants[index]->Scope();
            }
            asyncBinding.ParentAccess = CommandAccessDomains[index];
            asyncBinding.NativeAccess = NativeInvocations[index].get();
            for (const auto& producer : ProducerGates[index]) {
                const auto trigger = AsyncRuntime->QueryTrigger(producer.Binding);
                if (trigger) TraceEvent(ExecutionTraceKind::TriggerObservation, index, false,
                    CommandSkipReason::DependencyFailed, &trigger.Value());
                if (!trigger) {
                    finish(
                        NodeState::Failed,
                        CommandResult::Fatal(
                            "executor.async_trigger_state_missing",
                            "A compiled async producer lost its Trigger runtime state."));
                    epoch->CoreFatal.store(true, std::memory_order_release);
                    return;
                }
                if (trigger.Value().State != AsyncTriggerState::Idle) {
                    SkipReasons[index] = CommandSkipReason::TriggerWaiting;
                    finish(NodeState::Waiting);
                    return;
                }
                asyncBinding.World = producer.World;
                asyncBinding.CodeLifetime = producer.CodeLifetime;
                asyncBinding.Producers.push_back(AsyncCommandProducerBinding{
                    producer.Trigger,
                    producer.Binding,
                    producer.Owner,
                    producer.World,
                    producer.CodeLifetime,
                });
            }
            for (const auto& gate : TargetGates[index]) {
                const auto trigger = AsyncRuntime->QueryTrigger(gate.Binding, gate.Target);
                if (trigger) TraceEvent(ExecutionTraceKind::TriggerObservation, index, false,
                    CommandSkipReason::DependencyFailed, &trigger.Value());
                if (!trigger) {
                    if (trigger.GetError().Code() == "async.trigger_target_inactive") {
                        SkipReasons[index] = CommandSkipReason::TriggerNotActivated;
                        finish(NodeState::Skipped);
                        return;
                    }
                    finish(
                        NodeState::Failed,
                        CommandResult::Fatal(
                            "executor.async_trigger_state_missing",
                            "A compiled async target lost its Trigger runtime state."));
                    epoch->CoreFatal.store(true, std::memory_order_release);
                    return;
                }
                if (trigger.Value().State != AsyncTriggerState::Open) {
                    SkipReasons[index] = CommandSkipReason::TriggerWaiting;
                    finish(NodeState::Waiting);
                    return;
                }
                if (gate.Activation ==
                        AsyncTargetActivationPolicy::RequireSuccess &&
                    trigger.Value().Terminal != AsyncTerminalState::Completed) {
                    static_cast<void>(AsyncRuntime->DismissTrigger(
                        gate.Binding, gate.Target, trigger.Value().Sequence));
                    SkipReasons[index] = CommandSkipReason::TriggerNotActivated;
                    finish(NodeState::Skipped);
                    return;
                }
                asyncBinding.World = trigger.Value().World;
                asyncBinding.CodeLifetime = gate.CodeLifetime;
                asyncBinding.Targets.push_back(AsyncCommandTargetBinding{
                    gate.Trigger, gate.Binding, gate.Target, gate.Activation, trigger.Value(), false});
            }
            if (command.Instance == nullptr || command.Invoke == nullptr) {
                finish(
                    NodeState::Failed,
                    CommandResult::Fatal(
                        "executor.invalid_compiled_command",
                        "A compiled SchedulerCommand lost its invocation target."));
                epoch->CoreFatal.store(true, std::memory_order_release);
                return;
            }

            auto context = detail::CommandRunContextHostAccess::Create(
                NodeIds[index].Origin,
                command.Contexts,
                abi::ExecutionContextIdentity{
                    .ExecutionSet = epoch->ExecutionSetIdentity,
                    .Epoch = epoch->Identity,
                    .CommandHost = NodeIds[index].Origin.Host,
                    .CommandSlot = NodeIds[index].Origin.Slot,
                    .CommandGeneration = NodeIds[index].Origin.Generation,
                },
                detail::CommandRunContextHostAccess::Metadata{
                    .PlanGeneration = epoch->PlanGeneration,
                    .Partition = PartitionIdentity,
                    .Owner = command.Owner,
                    .World = asyncBinding.World.AsLegacyWorld(),
                });
            detail::AsyncCommandInvocationScope invocation(
                context, std::move(asyncBinding));
            auto nativeClaim = invocation.ClaimNativeAccess();
            if (!nativeClaim) {
                static_cast<void>(invocation.Finish());
                finish(NodeState::Failed, CommandResult::Failure(Severity::RecoverableError, nativeClaim.GetError()));
                return;
            }
            if (LocationGrants[index]) {
                auto admitted = LocationGrants[index]->Enter(claimedLocation);
                if (!admitted) {
                    static_cast<void>(invocation.Finish());
                    finish(NodeState::Failed, CommandResult::Failure(Severity::RecoverableError, admitted.GetError()));
                    return;
                }
                locationTicket = claimedLocation;
            }
            TraceEvent(ExecutionTraceKind::CallbackBegin, index);
            callbackStarted = true;
            {
                detail::AsyncCommandInvocationScope::CallbackScope callback(invocation, LocationGrants[index].get());
                result = command.Invoke(command.Instance.get(), context);
            }
            TraceEvent(ExecutionTraceKind::CallbackEnd, index, result.Succeeded);
            auto finished = invocation.Finish();
            if (!finished && result.Succeeded) {
                result = CommandResult::Failure(
                    Severity::RecoverableError, finished.GetError());
            }
        } catch (...) {
            result = CommandResult::Fatal(
                "executor.async_command_admission_failed",
                "The Host could not establish callback-scoped async admission.");
        }
        if (locationTicket) {
            auto closed = LocationGrants[index]->Finish(locationTicket, result.Succeeded);
            if (!closed && result.Succeeded) result = CommandResult::Failure(Severity::RecoverableError, closed.GetError());
            else if (!closed) {
                result.Diagnostic.AppendMessage(" [location finish: ");
                result.Diagnostic.AppendMessage(closed.GetError().Code());
                result.Diagnostic.AppendMessage("]");
            }
        }
        if (!result.Succeeded &&
            result.Impact == CommandFailureImpact::StopScheduler) {
            epoch->CoreFatal.store(true, std::memory_order_release);
        }
        finish(
            result.Succeeded ? NodeState::Succeeded : NodeState::Failed,
            std::move(result));
    }

    struct NamedDispatch final : LocationDirectory::HostDispatch {
        Impl* Partition;
        std::size_t Index;
        std::shared_ptr<const HostCommandPlacementGrant> Grant;
        std::function<void()> Continue;
        NamedDispatch(Impl* p, std::size_t index, std::shared_ptr<const HostCommandPlacementGrant> grant,
            std::function<void()> continuation)
            : Partition(p), Index(index), Grant(std::move(grant)), Continue(std::move(continuation)) {}
        bool Run(const std::shared_ptr<LocationDirectory::WorkTicket>& ticket) noexcept override {
            Partition->Dispatch(Index, ticket);
            return Partition->States[Index].load(std::memory_order_acquire) == NodeState::Succeeded;
        }
        void Complete(const std::shared_ptr<LocationDirectory::WorkTicket>& ticket, bool invoked) noexcept override {
            Grant->Release(ticket);
            if (!invoked && Partition->States[Index].load(std::memory_order_acquire) == NodeState::Pending) {
                Partition->Results[Index] = CommandResult::Failure(Severity::RecoverableError,
                    "location.command_cancelled", "Named dispatch cancelled before owner entry.");
                Partition->States[Index].store(NodeState::Failed, std::memory_order_release);
            }
            Continue();
        }
    };

    void QueueNamed(std::size_t index, std::function<void()> continuation) noexcept {
        const auto grant = LocationGrants[index];
        // The graph's reserved callback tail drains before FinishEpoch can rebind ActiveEpoch.
        auto* const epoch = ActiveEpoch;
        std::shared_ptr<LocationDirectory::WorkTicket> ticket;
        bool attached = false;
        const auto fail = [&](const Error& error) {
            Results[index] = CommandResult::Failure(Severity::RecoverableError, error.Code(), error.Message());
            States[index].store(NodeState::Failed, std::memory_order_release);
            if (ticket) {
                static_cast<void>(grant->Directory()->CancelWork(ticket));
                grant->Release(ticket);
            }
            if (!attached) continuation();
        };
        try {
            auto prepared = grant->Prepare();
            if (!prepared) { fail(prepared.GetError()); return; }
            ticket = std::move(prepared).Value();
            auto storage = grant->Directory()->ReserveHostStorage(sizeof(NamedDispatch) + 64);
            if (!storage) { fail(storage.GetError()); return; }
            auto payload = std::make_shared<NamedDispatch>(this, index, grant, continuation);
            auto bound = grant->Directory()->AttachDispatch(ticket, payload, std::move(storage).Value());
            if (!bound) { fail(bound.GetError()); return; }
            attached = true;
            auto accepted = grant->Directory()->AcceptWork(ticket);
            if (!accepted) fail(accepted.GetError());
            else if (epoch) {
                const EpochOwnerWakeIdentity identity{epoch->ExecutionSetIdentity,
                    epoch->PlanGeneration, PartitionIdentity, epoch->Identity};
                const bool notified = epoch->OwnerWake.Notify(identity,
                    grant->Directory().get(), grant->Location());
                if (const auto observer = graph_compile_test::WakeObserver.load(std::memory_order_acquire))
                    observer({identity.ExecutionSet, identity.PlanGeneration,
                        identity.Partition, identity.Epoch, notified});
            }
        } catch (...) {
            fail(Error{"location.command_admission_failed", "Named dispatch preparation failed before owner entry."});
        }
    }

    bool PrepareEpoch(EpochCoordinator& epoch) noexcept {
        if (RunningEpoch.exchange(true, std::memory_order_acq_rel)) {
            return false;
        }
        if (AsyncRuntime != nullptr) {
#if TYE_KERNEL_EXECUTION_DIAGNOSTICS
            if (epoch.Trace || TraceConfigured) {
                AsyncRuntime->SetExecutionTrace(epoch.Trace, Diagnostic.Graph);
                TraceConfigured = static_cast<bool>(epoch.Trace);
            }
#endif
            static_cast<void>(AsyncRuntime->InspectProgress(epoch.Identity));
            static_cast<void>(AsyncRuntime->PumpRetirement(
                {}, {}, static_cast<std::size_t>(-1), false));
        }
        ActiveEpoch = &epoch;
        for (std::size_t index = 0; index < Commands.size(); ++index) {
            States[index].store(NodeState::Pending, std::memory_order_relaxed);
            Results[index] = {};
            SkipReasons[index] = CommandSkipReason::DependencyFailed;
            BlockingScopes[index].reset();
        }
        return true;
    }

    void StartEpoch() {
        TraceEvent(ExecutionTraceKind::Start, Commands.size() + Anchors.size());
        Start.try_put(ContinueMessage{});
    }

    void WaitForGraph() {
        if (ActiveEpoch) ActiveEpoch->WaitForBackend(Graph);
        else Graph.wait_for_all();
    }

    void AppendReport(ExecutionReport& report) {
        report.Issues.reserve(report.Issues.size() + Commands.size());
        for (std::size_t index = 0; index < Commands.size(); ++index) {
            const auto state = States[index].load(std::memory_order_acquire);
            if (state == NodeState::Succeeded) {
                ++report.Executed;
                continue;
            }
            if (state == NodeState::Waiting) {
                ++report.Waiting;
                report.Issues.push_back(CommandExecutionIssue{
                    NodeIds[index],
                    CommandExecutionIssueKind::Waiting,
                    SkipReasons[index],
                    std::nullopt,
                    {},
                    Commands[index].Scopes,
                    Commands[index].Owner,
                });
                continue;
            }
            if (state == NodeState::Skipped) {
                ++report.Skipped;
                report.Issues.push_back(CommandExecutionIssue{
                    NodeIds[index],
                    CommandExecutionIssueKind::Skipped,
                    SkipReasons[index],
                    BlockingScopes[index],
                    {},
                    Commands[index].Scopes,
                    Commands[index].Owner,
                });
                continue;
            }
            ++report.Failed;
            report.Issues.push_back(CommandExecutionIssue{
                NodeIds[index],
                CommandExecutionIssueKind::Failed,
                CommandSkipReason::DependencyFailed,
                std::nullopt,
                Results[index],
                Commands[index].Scopes,
                Commands[index].Owner,
            });
        }
    }

    void FinishEpoch() noexcept {
        ActiveEpoch = nullptr;
        RunningEpoch.store(false, std::memory_order_release);
    }

    static ExecutionReport RunEpoch(
        std::span<Impl* const> partitions,
        const ScopeExecutionSnapshot& scopes,
        std::uint64_t executionSetIdentity,
        std::uint64_t planGeneration,
        std::uint64_t orderFingerprint,
        std::shared_ptr<ExecutionTraceSession> trace) {
        ExecutionReport report;
        if (partitions.empty()) {
            return report;
        }
        if (executionSetIdentity == 0) {
            report.CoreFatal = true;
            report.StopReason = ExecutionStopReason::ExecutionIdentityExhausted;
            return report;
        }
        const auto mode = partitions.front() == nullptr ? ExecutionMode::Parallel : partitions.front()->Mode;
        report.Mode = mode;
        report.OrderVersion = mode == ExecutionMode::StrictStable ? StrictOrderVersion : 0;
        report.OrderFingerprint = orderFingerprint;
        for (const auto* partition : partitions) {
            if (partition != nullptr && (partition->Mode != mode ||
                (mode == ExecutionMode::StrictStable && partition->StrictDispatcher == nullptr))) {
                report.CoreFatal = true;
                report.StopReason = ExecutionStopReason::StrictScheduleUnavailable;
                return report;
            }
        }

        EpochCoordinator epoch(
            partitions.size(),
            scopes,
            executionSetIdentity,
            planGeneration);
        if (epoch.Identity == 0) {
            report.CoreFatal = true;
            report.StopReason = ExecutionStopReason::EpochIdentityExhausted;
            return report;
        }
        for (const auto* partition : partitions) if (partition) {
            for (const auto& directory : partition->LocationDirectories)
                if (std::find(epoch.Directories.begin(), epoch.Directories.end(), directory) == epoch.Directories.end())
                    epoch.Directories.push_back(directory);
            if (!partition->LocationDirectories.empty())
                for (const auto& grant : partition->LocationGrants)
                    if (grant && grant->Directory()->IsCurrentOwner(grant->Location()))
                        epoch.OwnerWake.Bind({grant->Directory().get(), grant->Location(),
                            partition->PartitionIdentity});
        }
        epoch.OwnerWake.Freeze();
#if TYE_KERNEL_EXECUTION_DIAGNOSTICS
        if (trace && trace->EnterEpoch()) epoch.Trace = std::move(trace);
        struct TraceRelease { EpochCoordinator& Epoch; ~TraceRelease() { if (Epoch.Trace) Epoch.Trace->LeaveEpoch(); } } traceRelease{epoch};
#endif
        std::size_t prepared = 0;
        for (auto* partition : partitions) {
            if (partition == nullptr || !partition->PrepareEpoch(epoch)) {
                for (std::size_t index = 0; index < prepared; ++index) {
                    partitions[index]->FinishEpoch();
                }
                for (auto* candidate : partitions) {
                    if (candidate != nullptr) {
                        report.Failed += candidate->Commands.size();
                    }
                }
                report.CoreFatal = true;
                report.ConcurrentOperationRejected = partition != nullptr;
                report.StopReason = partition == nullptr
                    ? ExecutionStopReason::NullPartition
                    : ExecutionStopReason::PartitionClaimRejected;
                return report;
            }
            ++prepared;
#if TYE_KERNEL_EXECUTION_DIAGNOSTICS
            if (epoch.Trace) epoch.Trace->RegisterGraph(partition->Diagnostic);
#endif
        }
        struct EpochRelease {
            std::span<Impl* const> Partitions;
            ~EpochRelease() { for (auto* partition : Partitions) partition->FinishEpoch(); }
        } epochRelease{partitions};

        // Backend scheduling is outside Command/C ABI recovery. Catch Host
        // OOM before stack unwinding can release an Epoch still in use.
        HostBackendBoundary([&] {
        if (mode == ExecutionMode::StrictStable) {
            // The owning execution set has already selected its stable partition order.
            // This node has no ordinary graph successors. wait_for_all helps the same
            // managed backend and observes both Dispatch/Finish and the task epilogue.
            // Never wait for ordinary Terminals: their graph was not started.
            for (auto* partition : partitions) {
                for (const auto index : partition->StrictIndices) {
                    if (partition->LocationGrants[index]) {
                        std::atomic<bool> complete{false};
                        partition->QueueNamed(index, [&] {
                            std::lock_guard lock(epoch.MainMutex);
                            complete.store(true, std::memory_order_release);
                            epoch.MainCondition.notify_all();
                        });
                        epoch.WaitUntil([&] { return complete.load(std::memory_order_acquire); });
                    } else if (partition->Commands[index].Affinity == ExecutionAffinity::SchedulerThread) {
                        partition->Dispatch(index);
                    } else {
                        bool submitted = false;
                        try {
                            submitted = HostBackendBoundary([&] { return partition->StrictDispatcher->try_put(index); });
                        } catch (...) {
                            // Drain any backend epilogue before releasing the
                            // Epoch claim, even when task publication throws.
                        }
                        partition->WaitForGraph();
                        if (!submitted) {
                            epoch.CoreFatal.store(true, std::memory_order_release);
                            report.StopReason = ExecutionStopReason::StrictDispatchRejected;
                            if (partition->States[index].load(std::memory_order_acquire) == NodeState::Pending)
                                partition->Dispatch(index);
                        }
                    }
                }
            }
        } else {
            for (auto* partition : partitions) {
                partition->StartEpoch();
            }
            epoch.WaitForTerminals();
        }
        for (auto* partition : partitions) {
            partition->WaitForGraph();
        }
        });
        epoch.OwnerWake.Close();
        for (auto* partition : partitions) {
            partition->AppendReport(report);
        }
        report.MaxParallelWidth =
            epoch.MaxParallel.load(std::memory_order_relaxed);
        report.CoreFatal = epoch.CoreFatal.load(std::memory_order_acquire);
        return report;
    }

    std::shared_ptr<const void> LifetimeProbe;
    CompiledGraphDiagnosticView Diagnostic;
#if TYE_KERNEL_EXECUTION_DIAGNOSTICS
    bool TraceConfigured = false;
#endif
    std::uint64_t ExecutionSetIdentity;
    std::uint64_t PlanGeneration = 0;
    std::uint64_t PartitionIdentity = 0;
    ExecutionMode Mode = ExecutionMode::Parallel;
    std::uint64_t OrderFingerprint = 0;
    std::vector<std::size_t> StrictIndices;
    std::vector<ExecutionNodeId> StrictIds;
    std::shared_ptr<AsyncExecutionRuntime> AsyncRuntime;
    std::shared_ptr<AsyncTaskGroupRuntime> WorkerArena;
    oneapi::tbb::flow::graph Graph;
    BroadcastNode Start;
    std::unique_ptr<StrictDispatchNode> StrictDispatcher;
    std::vector<std::unique_ptr<ContinueNode>> Anchors;
    std::unique_ptr<ContinueNode> Terminal;
    std::vector<RuntimeNode> Nodes;
    std::unique_ptr<std::atomic<NodeState>[]> States;
    std::vector<CommandResult> Results;
    std::vector<CommandSkipReason> SkipReasons;
    std::vector<std::optional<SchedulerScopeId>> BlockingScopes;
    // Command instances and their Context shared_ptr control blocks may be
    // implemented by a runtime DSO. Declare retained code lifetimes first so
    // reverse member destruction releases Commands before unloading code.
    std::vector<std::shared_ptr<const void>> CodeLifetimes;
    std::vector<SchedulerCommand> Commands;
    std::vector<std::uint64_t> AsyncFeatureGrants;
    std::vector<AsyncRuntimeGrant> AsyncGrants;
    std::vector<AsyncWorldIdentity> CommandWorlds;
    std::vector<ExecutionNodeId> NodeIds;
    std::vector<std::vector<AsyncProducerGate>> ProducerGates;
    std::vector<std::vector<AsyncTargetGate>> TargetGates;
    std::vector<std::vector<AsyncAccessPartition>> CommandAccessDomains;
    std::vector<std::unique_ptr<HostNativeCommandInvocation>> NativeInvocations;
    std::vector<std::shared_ptr<const HostCommandPlacementGrant>> LocationGrants;
    std::vector<std::shared_ptr<LocationDirectory>> LocationDirectories;
    std::vector<SchedulerScopeId> Scopes;
    std::vector<Error> Diagnostics;
    EpochCoordinator* ActiveEpoch = nullptr;
    std::atomic<bool> RunningEpoch{false};
};

CompiledExecutionGraph::CompiledExecutionGraph(
    std::unique_ptr<Impl> implementation) noexcept
    : _implementation(std::move(implementation)) {}

CompiledExecutionGraph::~CompiledExecutionGraph() = default;
CompiledExecutionGraph::CompiledExecutionGraph(
    CompiledExecutionGraph&&) noexcept = default;
CompiledExecutionGraph& CompiledExecutionGraph::operator=(
    CompiledExecutionGraph&&) noexcept = default;

Executor::Executor()
    : Executor(AsyncTaskGroupRuntimeConfig{}) {}

Executor::Executor(AsyncTaskGroupRuntimeConfig workerConfig)
    : _asyncAdmission(std::make_shared<AsyncAdmissionLedger>()),
      _workerArena(std::make_shared<AsyncTaskGroupRuntime>(
          AllocateWorkerArenaIdentity(), workerConfig,
          _asyncAdmission)),
      _asyncProgress(std::make_shared<AsyncProgressSignal>()) {}

std::size_t CompiledExecutionGraph::NodeCount() const noexcept {
    return _implementation == nullptr ? 0 : _implementation->Commands.size();
}

CompiledGraphDiagnosticView CompiledExecutionGraph::DiagnosticGraph() const noexcept {
    return _implementation ? _implementation->Diagnostic : CompiledGraphDiagnosticView{};
}
std::uint64_t CompiledExecutionGraph::DiagnosticExecutionIdentity() const noexcept {
    return _implementation ? _implementation->ExecutionSetIdentity : 0;
}

std::size_t CompiledExecutionGraph::CheckPointCount() const noexcept {
    return _implementation == nullptr ? 0 : _implementation->Anchors.size();
}

std::span<const SchedulerScopeId> CompiledExecutionGraph::Scopes() const noexcept {
    return _implementation == nullptr
               ? std::span<const SchedulerScopeId>{}
               : std::span<const SchedulerScopeId>{_implementation->Scopes};
}

bool CompiledExecutionGraph::UsesProvider(
    SchedulerScopeProviderKey provider) const noexcept {
    const auto scopes = Scopes();
    return std::any_of(
        scopes.begin(), scopes.end(), [&](SchedulerScopeId scope) {
            return scope.Domain == provider.Domain &&
                   scope.Provider == provider.Provider;
        });
}

std::span<const Error> CompiledExecutionGraph::Diagnostics() const noexcept {
    return _implementation == nullptr
               ? std::span<const Error>{}
               : std::span<const Error>{_implementation->Diagnostics};
}

ExecutionMode CompiledExecutionGraph::Mode() const noexcept {
    return _implementation ? _implementation->Mode : ExecutionMode::Parallel;
}
std::uint64_t CompiledExecutionGraph::OrderFingerprint() const noexcept {
    return _implementation ? _implementation->OrderFingerprint : 0;
}
std::span<const ExecutionNodeId> CompiledExecutionGraph::StrictOrder() const noexcept {
    return _implementation ? std::span<const ExecutionNodeId>{_implementation->StrictIds}
                           : std::span<const ExecutionNodeId>{};
}

Result<CompiledExecutionGraph> Executor::Compile(
    const CommandPackage<SchedulerCommand>& package,
    AmbiguousAccessPolicy accessPolicy,
    bool detailedConflictDiagnostics,
    ExecutionMode mode,
    BudgetReservation* compileBudget) {
    if (!package.Triggers.empty())
        return Result<CompiledExecutionGraph>::Failure("executor.trigger_publication_required",
            "A declared Trigger graph requires a Host-admitted RuntimePlan snapshot.");
    return Compile(package, {}, accessPolicy, detailedConflictDiagnostics, false, mode, compileBudget);
}

Result<CompiledExecutionGraph> Executor::Compile(
    const CommandPackage<SchedulerCommand>& package,
    std::span<const AsyncTriggerBindingSpec> triggers,
    AmbiguousAccessPolicy accessPolicy,
    bool detailedConflictDiagnostics,
    bool asyncRuntimeRequired,
    ExecutionMode mode,
    BudgetReservation* compileBudget) {
    if (accessPolicy != AmbiguousAccessPolicy::Reject &&
        accessPolicy != AmbiguousAccessPolicy::StableSerialize)
        return Result<CompiledExecutionGraph>::Failure(
            "scheduler.access_policy_invalid", "Unknown ambiguous-access policy.");
    CompileBudgetContext budget(compileBudget);
    struct PairSummary {
        graph_compile_test::AccessPairObserver Observer =
            graph_compile_test::PairObserver.load(std::memory_order_acquire);
        graph_compile_test::AccessPairObservation Value;
        ~PairSummary() { if (Observer) Observer(Value); }
    } pairSummary;
    auto initialized = budget.Initialize(package.Edges.size());
    if (!initialized) return Result<CompiledExecutionGraph>::Failure(initialized.GetError());
    try {
    auto compiled = [&]() -> Result<CompiledExecutionGraph> {
    if (!IsValidExecutionMode(mode)) return Result<CompiledExecutionGraph>::Failure(
        "executor.execution_mode_invalid", "Unknown execution mode.");
    const auto& runtimeVersion = GetOneTbbRuntimeVersion();
    auto version = executor_detail::ValidateOneTbbRuntimeVersion(
        TBB_VERSION_STRING,
        TBB_INTERFACE_VERSION,
        runtimeVersion.Product,
        runtimeVersion.Interface,
        runtimeVersion.LibraryPath);
    if (!version) {
        return Result<CompiledExecutionGraph>::Failure(version.GetError());
    }

    struct ScopedCheckPointHash final {
        std::size_t operator()(const ScopedCheckPoint& value) const noexcept {
            return static_cast<std::size_t>(value.Host) ^
                   (static_cast<std::size_t>(value.Point) << 1u);
        }
    };
    struct GraphEdge final {
        std::size_t From = 0;
        std::size_t To = 0;
        ExecutionEdgeKind Kind = ExecutionEdgeKind::Ordering;
        std::uint32_t Reasons = 0;
    };

#if TYE_KERNEL_EXECUTION_DIAGNOSTICS
    const auto diagnosticStorage = std::atomic_load_explicit(&_diagnosticStorage, std::memory_order_acquire);
#endif
    const auto executionIdentity = AllocateExecutionIdentity(NextExecutionSetIdentity);
    if (executionIdentity == 0) return Result<CompiledExecutionGraph>::Failure(
        "executor.execution_identity_exhausted", "Execution identity space is exhausted.");
    auto implementation = std::make_unique<CompiledExecutionGraph::Impl>(
        package.Nodes.size(), executionIdentity);
    implementation->CodeLifetimes = package.CodeLifetimes;
    implementation->Mode = mode;
#if TYE_KERNEL_EXECUTION_DIAGNOSTICS
    implementation->Diagnostic.Graph = AllocateDiagnosticGraphIdentity();
#else
    implementation->Diagnostic.Availability = GraphDiagnosticAvailability::Disabled;
    implementation->Diagnostic.Reason = "excluded_from_kernel_build";
#endif
    implementation->WorkerArena = _workerArena;
    implementation->Nodes.resize(package.Nodes.size());
    implementation->NodeIds.reserve(package.Nodes.size());
    implementation->ProducerGates.resize(package.Nodes.size());
    implementation->TargetGates.resize(package.Nodes.size());
    implementation->CommandAccessDomains.resize(package.Nodes.size());
    implementation->NativeInvocations.resize(package.Nodes.size());
    implementation->LocationGrants.resize(package.Nodes.size());

    auto grantEvidence = ValidateHostGrantDeclarations(package);
    if (!grantEvidence) return Result<CompiledExecutionGraph>::Failure(grantEvidence.GetError());
    auto placementEvidence = HostCommandPlacementAccess::Validate(package);
    if (!placementEvidence) return Result<CompiledExecutionGraph>::Failure(placementEvidence.GetError());
    for (const auto& set : package.HostAccessGrants()) {
        if (std::find(implementation->CodeLifetimes.begin(), implementation->CodeLifetimes.end(), set) == implementation->CodeLifetimes.end())
            implementation->CodeLifetimes.push_back(set);
    }
    for (const auto& access : package.Accesses) {
        if (access.Consumer == 0) {
            return Result<CompiledExecutionGraph>::Failure(
                "scheduler.unconsumed_access_domain",
                "Scheduler Root received a command access domain that no SystemHost consumed.");
        }
    }

    std::unordered_map<ExecutionNodeId, std::size_t, ExecutionNodeIdHash>
        nodeIndex;
    for (std::size_t index = 0; index < package.Nodes.size(); ++index) {
        const auto& node = package.Nodes[index];
        if (!node.Id.IsValid() || !nodeIndex.emplace(node.Id, index).second) {
            return Result<CompiledExecutionGraph>::Failure(
                "scheduler.duplicate_execution_node",
                "SchedulerCommand package contains an invalid or duplicate node.");
        }
        if (node.Command.Instance == nullptr || node.Command.Invoke == nullptr) {
            return Result<CompiledExecutionGraph>::Failure(
                "scheduler.invalid_scheduler_command",
                "SchedulerCommand requires an instance and invocation function.");
        }
        for (const auto& placement : package.HostPlacements()) if (placement.Node == node.Id && placement.Grant) {
            implementation->LocationGrants[index] = placement.Grant;
            const auto& directory = placement.Grant->Directory();
            if (std::find(implementation->LocationDirectories.begin(), implementation->LocationDirectories.end(), directory) == implementation->LocationDirectories.end())
                implementation->LocationDirectories.push_back(directory);
            implementation->CommandWorlds[index] = placement.Grant->Scope();
        }
        if (node.Command.Scopes.Primary &&
            (!node.Command.Scopes.Primary->IsValid() ||
             !node.Command.Scopes.Contains(*node.Command.Scopes.Primary))) {
            return Result<CompiledExecutionGraph>::Failure(
                "scheduler.invalid_primary_scope",
                "A SchedulerCommand primary Scope must be valid and present in its Scope set.");
        }
        std::vector<SchedulerScopeId> nodeScopes;
        for (const auto scope : node.Command.Scopes.All) {
            if (!scope.IsValid() ||
                std::find(nodeScopes.begin(), nodeScopes.end(), scope) !=
                    nodeScopes.end()) {
                return Result<CompiledExecutionGraph>::Failure(
                    "scheduler.invalid_command_scope_set",
                    "A SchedulerCommand contains an invalid or duplicate Scope.");
            }
            nodeScopes.push_back(scope);
            if (std::find(
                    implementation->Scopes.begin(),
                    implementation->Scopes.end(),
                    scope) == implementation->Scopes.end()) {
                implementation->Scopes.push_back(scope);
            }
        }
        implementation->Commands[index] = node.Command;
        implementation->NodeIds.push_back(node.Id);
        for (const auto& set : package.HostAccessGrants()) {
            if (set->Command() != node.Id.Origin) continue;
            if (implementation->LocationGrants[index] && implementation->LocationGrants[index]->Scope() != set->Scope())
                return Result<CompiledExecutionGraph>::Failure("location.command_scope_mismatch", "Location and access authority must share the original scope.");
            if (implementation->NativeInvocations[index])
                return Result<CompiledExecutionGraph>::Failure("access.duplicate_grant_set", "A compiled node must have one canonical grant snapshot.");
            auto invocation = HostNativeCommandInvocation::Create(set);
            if (!invocation) return Result<CompiledExecutionGraph>::Failure(invocation.GetError());
            implementation->NativeInvocations[index] = std::move(invocation).Value();
            implementation->CommandWorlds[index] = set->Scope();
        }
    }

    using OriginEntry = std::pair<LogicalCommandId, std::size_t>;
    std::vector<OriginEntry> origins;
    const auto originKey = [](LogicalCommandId id) {
        return std::tuple{id.Host, id.Slot, id.Generation};
    };
    // All prior validation stays before this compile-local scratch. Both
    // Scheduler Graph budget paths reserve its bytes before entering Compile.
    if (!package.Accesses.empty()) {
        const auto count = implementation->NodeIds.size();
        if (count > origins.max_size() ||
            count > std::numeric_limits<std::uint64_t>::max() / sizeof(OriginEntry)) {
            return Result<CompiledExecutionGraph>::Failure(
                "scheduler.graph_budget_estimate_overflow",
                "Compiled access origin scratch exceeded the graph budget value range.");
        }
        origins.reserve(count);
        for (std::size_t index = 0; index < count; ++index)
            origins.emplace_back(implementation->NodeIds[index].Origin, index);
        std::sort(origins.begin(), origins.end(), [&](const auto& a, const auto& b) {
            if (originKey(a.first) != originKey(b.first)) return originKey(a.first) < originKey(b.first);
            return a.second < b.second;
        });
    }
    {
    struct DomainLookupEntry { std::size_t AccessOrdinal, DomainOrdinal; };
    std::pmr::vector<DomainLookupEntry> lookup(&budget);
    const auto count = package.Accesses.size();
    if (count > lookup.max_size() || count > static_cast<std::uintmax_t>(std::numeric_limits<std::ptrdiff_t>::max()) ||
        count > std::numeric_limits<std::uint64_t>::max() / sizeof(DomainLookupEntry))
        return Result<CompiledExecutionGraph>::Failure("scheduler.graph_budget_estimate_overflow",
            "Compiled access domain index exceeded the graph budget value range.");
    lookup.reserve(count);
    for (std::size_t i = 0; i < count; ++i) lookup.push_back({i, 0});
    const auto domainKey = [&](std::size_t i) {
        const auto& access = package.Accesses[i];
        return std::tuple{access.Command.Host, access.Command.Slot, access.Command.Generation,
            access.Key.Domain, access.Key.Provider, access.Key.Object, access.Key.Type};
    };
    std::sort(lookup.begin(), lookup.end(), [&](const auto& a, const auto& b) {
        const auto left = domainKey(a.AccessOrdinal), right = domainKey(b.AccessOrdinal);
        return left < right || (left == right && a.AccessOrdinal < b.AccessOrdinal);
    });
    for (std::size_t ordinal = 0; ordinal < count; ++ordinal) {
        const auto& access = package.Accesses[ordinal];
        const auto first = std::lower_bound(origins.begin(), origins.end(), access.Command,
            [&](const OriginEntry& entry, LogicalCommandId id) { return originKey(entry.first) < originKey(id); });
        const auto last = std::upper_bound(first, origins.end(), access.Command,
            [&](LogicalCommandId id, const OriginEntry& entry) { return originKey(id) < originKey(entry.first); });
        if (first == last) {
            return Result<CompiledExecutionGraph>::Failure(
                "scheduler.async_command_access_unbound",
                "A Command access declaration has no compiled Command owner.");
        }
        const auto wanted = domainKey(ordinal);
        auto record = std::lower_bound(lookup.begin(), lookup.end(), wanted,
            [&](const auto& item, const auto& key) { return domainKey(item.AccessOrdinal) < key; });
        const bool append = record->AccessOrdinal == ordinal;
        // Every Expansion of this Origin starts empty and processes the same
        // declaration sequence. Its domain positions are therefore identical.
        // Store an ordinal, never a vector element reference across growth.
        if (append) record->DomainOrdinal = implementation->CommandAccessDomains[first->second].size();
        for (auto entry = first; entry != last; ++entry) {
            const auto index = entry->second;
            auto& domains = implementation->CommandAccessDomains[index];
            if (append) {
                domains.push_back(AsyncAccessPartition{
                    access.Key,
                    access.Mode,
                    0,
                    std::numeric_limits<std::uint64_t>::max()});
            } else if (access.Mode == CommandAccessMode::Write) {
                domains[record->DomainOrdinal].Mode = CommandAccessMode::Write;
            }
        }
    }
    } // Domain scratch is returned before any edge/pair allocation.
    budget.Observe(graph_compile_test::BudgetPhase::DomainsReleased);

    if (const auto observer = graph_compile_test::DomainObserver.load(std::memory_order_acquire))
        observer(implementation->NodeIds, implementation->CommandAccessDomains);

    std::unordered_map<ScopedCheckPoint, std::size_t, ScopedCheckPointHash>
        pointIndex;
    for (std::size_t index = 0; index < package.CheckPoints.size(); ++index) {
        const auto& point = package.CheckPoints[index];
        if (!point.Point.IsValid() || point.StableName.empty() ||
            !pointIndex.emplace(point.Point, index).second) {
            return Result<CompiledExecutionGraph>::Failure(
                "scheduler.invalid_check_point",
                "The translated graph contains an invalid or duplicate scoped CheckPoint.");
        }
    }

    const std::size_t commandCount = package.Nodes.size();
    const std::size_t graphNodeCount = commandCount + package.CheckPoints.size();
    std::pmr::vector<GraphEdge> edges(&budget);
    EdgeIndex edgeIndex;
    const auto addEdge = [&](std::size_t from,
                             std::size_t to,
                             ExecutionEdgeKind kind,
                             GraphDiagnosticEdgeReason reason) -> Result<void> {
        if (from >= graphNodeCount || to >= graphNodeCount || from == to) {
            return Result<void>::Failure(
                "scheduler.invalid_graph_edge",
                "The translated graph contains an invalid self or missing-node edge.");
        }
        const auto found = edgeIndex.find({from, to});
        if (found != edgeIndex.end()) {
            edges[found->second].Reasons |= static_cast<std::uint32_t>(reason);
            if (kind == ExecutionEdgeKind::Dependency) edges[found->second].Kind = kind;
            budget.Observe(graph_compile_test::BudgetPhase::DuplicateEdge);
            return Result<void>::Success();
        }
        if (edges.size() == edges.max_size() || edgeIndex.size() == edgeIndex.max_size())
            return Result<void>::Failure("scheduler.graph_budget_estimate_overflow", "Compile edge container capacity exhausted.");
        auto admitted = budget.AddUnique();
        if (!admitted) return admitted;
        if (edges.size() == edges.capacity()) {
            const auto next = edges.capacity() > edges.max_size() / 2 ? edges.max_size() :
                std::max<std::size_t>(1, edges.capacity() * 2);
            edges.reserve(next); // allocator admits old and new buffers together
        }
        edgeIndex.emplace(EdgePair{from, to}, edges.size());
        edges.push_back(GraphEdge{from, to, kind, static_cast<std::uint32_t>(reason)});
        budget.Observe(graph_compile_test::BudgetPhase::UniqueEdge);
        return Result<void>::Success();
    };
    const auto findPoint = [&](ScopedCheckPoint point)
        -> std::optional<std::size_t> {
        const auto found = pointIndex.find(point);
        return found == pointIndex.end()
                   ? std::nullopt
                   : std::optional<std::size_t>(commandCount + found->second);
    };

    for (const auto& edge : package.Edges) {
        const auto dependency = nodeIndex.find(edge.Dependency);
        const auto command = nodeIndex.find(edge.Command);
        if (dependency == nodeIndex.end() || command == nodeIndex.end()) {
            return Result<CompiledExecutionGraph>::Failure(
                "scheduler.missing_execution_dependency",
                "A command package edge references a missing execution node.");
        }
        auto added = addEdge(dependency->second, command->second, edge.Kind, GraphDiagnosticEdgeReason::Declared);
        if (!added) {
            return Result<CompiledExecutionGraph>::Failure(added.GetError());
        }
        if (edge.Kind == ExecutionEdgeKind::Dependency) {
            implementation->Nodes[command->second].Incoming.push_back(
                dependency->second);
        }
    }

    for (const auto& definition : package.CheckPoints) {
        const auto current = findPoint(definition.Point);
        if (!current) {
            return Result<CompiledExecutionGraph>::Failure(
                "scheduler.unknown_check_point",
                "A CheckPoint declaration lost its scoped anchor.");
        }
        for (const auto point : definition.Before) {
            const auto target = findPoint(point);
            if (!target) {
                return Result<CompiledExecutionGraph>::Failure(
                    "scheduler.unknown_check_point",
                    "A CheckPoint relation references an unavailable anchor.");
            }
            auto added = addEdge(
                *current, *target, ExecutionEdgeKind::Ordering, GraphDiagnosticEdgeReason::CheckPointOrder);
            if (!added) {
                return Result<CompiledExecutionGraph>::Failure(added.GetError());
            }
        }
        for (const auto point : definition.After) {
            const auto source = findPoint(point);
            if (!source) {
                return Result<CompiledExecutionGraph>::Failure(
                    "scheduler.unknown_check_point",
                    "A CheckPoint relation references an unavailable anchor.");
            }
            auto added = addEdge(
                *source, *current, ExecutionEdgeKind::Ordering, GraphDiagnosticEdgeReason::CheckPointOrder);
            if (!added) {
                return Result<CompiledExecutionGraph>::Failure(added.GetError());
            }
        }
    }

    for (const auto& placement : package.Placements) {
        if (!placement.Boundary.IsValid()) {
            return Result<CompiledExecutionGraph>::Failure(
                "scheduler.invalid_check_point_placement",
                "A command CheckPoint placement has an empty boundary.");
        }
        for (const auto point : placement.Before) {
            const auto target = findPoint(point);
            if (!target) {
                return Result<CompiledExecutionGraph>::Failure(
                    "scheduler.unknown_check_point",
                    "A command placement references an unavailable CheckPoint.");
            }
            for (const auto exit : placement.Boundary.Exits) {
                const auto source = nodeIndex.find(exit);
                if (source == nodeIndex.end()) {
                    return Result<CompiledExecutionGraph>::Failure(
                        "scheduler.invalid_command_boundary",
                        "A command placement exit references a missing node.");
                }
                auto added = addEdge(
                    source->second, *target, ExecutionEdgeKind::Ordering, GraphDiagnosticEdgeReason::Placement);
                if (!added) {
                    return Result<CompiledExecutionGraph>::Failure(added.GetError());
                }
            }
        }
        for (const auto point : placement.After) {
            const auto source = findPoint(point);
            if (!source) {
                return Result<CompiledExecutionGraph>::Failure(
                    "scheduler.unknown_check_point",
                    "A command placement references an unavailable CheckPoint.");
            }
            for (const auto entry : placement.Boundary.Entries) {
                const auto target = nodeIndex.find(entry);
                if (target == nodeIndex.end()) {
                    return Result<CompiledExecutionGraph>::Failure(
                        "scheduler.invalid_command_boundary",
                        "A command placement entry references a missing node.");
                }
                auto added = addEdge(
                    *source, target->second, ExecutionEdgeKind::Ordering, GraphDiagnosticEdgeReason::Placement);
                if (!added) {
                    return Result<CompiledExecutionGraph>::Failure(added.GetError());
                }
            }
        }
    }

    if (!triggers.empty() || asyncRuntimeRequired) {
        implementation->AsyncRuntime = std::make_shared<AsyncExecutionRuntime>(
            implementation->ExecutionSetIdentity,
            AsyncRuntimeConfig{},
            _asyncProgress,
            _asyncAdmission);
    }
    const auto queryObserver = graph_compile_test::QueryObserver.load(std::memory_order_acquire);
    const auto hasDeclaredPath = [&](std::size_t from, std::size_t to) {
        graph_compile_test::PathQueryObservation observation{graph_compile_test::PathQueryKind::Declared, edges.size()};
        const auto finish = [&](bool found) {
            observation.Found = found;
            if (queryObserver) queryObserver(observation);
            return found;
        };
        std::vector<bool> visited(graphNodeCount, false);
        std::vector<std::size_t> pending{from};
        while (!pending.empty()) {
            const auto current = pending.back();
            pending.pop_back();
            if (current == to) return finish(true);
            if (visited[current]) continue;
            visited[current] = true;
            if (queryObserver) ++observation.ExpandedNodes;
            for (auto edge = edgeIndex.lower_bound({current, 0});
                 edge != edgeIndex.end() && edge->first.first == current; ++edge) {
                if (queryObserver) ++observation.EnumeratedEdges;
                pending.push_back(edges[edge->second].To);
            }
        }
        return finish(false);
    };
    for (const auto& trigger : triggers) {
        const auto producer = nodeIndex.find(trigger.Producer);
        const auto release = findPoint(trigger.ReleaseCheckPoint);
        if (producer == nodeIndex.end()) {
            return Result<CompiledExecutionGraph>::Failure(
                "executor.async_trigger_producer_missing",
                "A compiled async Trigger references a missing producer.");
        }
        if (!release) {
            return Result<CompiledExecutionGraph>::Failure(
                "executor.async_trigger_checkpoint_missing",
                "A compiled async Trigger references a missing CheckPoint.");
        }
        auto registered =
            implementation->AsyncRuntime->RegisterTriggerBinding(trigger);
        if (!registered) {
            return Result<CompiledExecutionGraph>::Failure(registered.GetError());
        }
        if (!hasDeclaredPath(producer->second, *release)) {
            return Result<CompiledExecutionGraph>::Failure(
                "executor.async_trigger_producer_placement_missing",
                "The Trigger producer must declare a static path to its release CheckPoint.");
        }
        implementation->ProducerGates[producer->second].push_back(
            AsyncProducerGate{
                trigger.Trigger,
                registered.Value(),
                trigger.Owner,
                trigger.World,
                trigger.CodeLifetime,
            });
        for (const auto& target : trigger.Targets) {
            const auto found = nodeIndex.find(target.Target);
            if (found == nodeIndex.end()) {
                return Result<CompiledExecutionGraph>::Failure(
                    "executor.async_trigger_target_missing",
                    "A compiled async Trigger references a missing target.");
            }
            if (!hasDeclaredPath(*release, found->second)) {
                return Result<CompiledExecutionGraph>::Failure(
                    "executor.async_trigger_target_placement_missing",
                    "A Trigger target must declare a static path from its release CheckPoint.");
            }
            if (!implementation->TargetGates[found->second].empty()) {
                return Result<CompiledExecutionGraph>::Failure(
                    "executor.async_composite_trigger_unsupported",
                    "Multiple Trigger bindings require an explicit CompositeTrigger policy.");
            }
            implementation->TargetGates[found->second].push_back(
                AsyncTargetGate{
                    trigger.Trigger, registered.Value(), target.Target,
                    target.Activation,
                    trigger.CodeLifetime});
        }
    }

    using BoundaryNodes = std::pair<std::vector<std::size_t>, std::vector<std::size_t>>;
    const auto boundaryNodes = [&](const CommandBoundary& boundary) -> Result<BoundaryNodes> {
        if (pairSummary.Observer) ++pairSummary.Value.BoundaryConversions;
        if (!boundary.IsValid()) {
            return Result<BoundaryNodes>::Failure(
                "scheduler.invalid_access_boundary",
                "A command access has an empty execution boundary.");
        }
        BoundaryNodes result;
        for (const auto entry : boundary.Entries) {
            const auto found = nodeIndex.find(entry);
            if (found == nodeIndex.end()) {
                return Result<BoundaryNodes>::Failure(
                    "scheduler.invalid_access_boundary",
                    "A command access entry references a missing node.");
            }
            result.first.push_back(found->second);
        }
        for (const auto exit : boundary.Exits) {
            const auto found = nodeIndex.find(exit);
            if (found == nodeIndex.end()) {
                return Result<BoundaryNodes>::Failure(
                    "scheduler.invalid_access_boundary",
                    "A command access exit references a missing node.");
            }
            result.second.push_back(found->second);
        }
        return Result<BoundaryNodes>::Success(std::move(result));
    };
    const auto reachable = [&](std::size_t source, std::size_t target) {
        graph_compile_test::PathQueryObservation observation{graph_compile_test::PathQueryKind::Access, edges.size()};
        const auto finish = [&](bool found) {
            observation.Found = found;
            if (queryObserver) queryObserver(observation);
            return found;
        };
        std::vector<bool> seen(graphNodeCount, false);
        std::queue<std::size_t> pending;
        pending.push(source);
        seen[source] = true;
        while (!pending.empty()) {
            const auto current = pending.front();
            pending.pop();
            if (current == target) {
                return finish(true);
            }
            if (queryObserver) ++observation.ExpandedNodes;
            for (auto edge = edgeIndex.lower_bound({current, 0});
                 edge != edgeIndex.end() && edge->first.first == current; ++edge) {
                if (queryObserver) ++observation.EnumeratedEdges;
                const auto next = edges[edge->second].To;
                if (!seen[next]) {
                    seen[next] = true;
                    pending.push(next);
                }
            }
        }
        return finish(false);
    };
    const auto boundaryPrecedes = [&](
        const BoundaryNodes& first,
        const BoundaryNodes& second) -> bool {
        for (const auto exit : first.second) {
            for (const auto entry : second.first) {
                if (!reachable(exit, entry)) {
                    return false;
                }
            }
        }
        return true;
    };
    const auto logicalLess = [](LogicalCommandId left, LogicalCommandId right) {
        if (left.Host != right.Host) {
            return left.Host < right.Host;
        }
        if (left.Slot != right.Slot) {
            return left.Slot < right.Slot;
        }
        return left.Generation < right.Generation;
    };
    const auto orderBoundaries = [&](
        const BoundaryNodes& first,
        const BoundaryNodes& second) -> Result<void> {
        for (const auto exit : first.second) {
            for (const auto entry : second.first) {
                auto added = addEdge(
                    exit, entry, ExecutionEdgeKind::Ordering, GraphDiagnosticEdgeReason::AccessConflict);
                if (!added) {
                    return added;
                }
            }
        }
        return Result<void>::Success();
    };

    { // Access indexes refund immediately after this loop, including on failure.
    const auto count = package.Accesses.size();
    std::size_t nonReadCount = 0;
    for (const auto& access : package.Accesses) {
        if (access.Mode != CommandAccessMode::Read) {
            if (nonReadCount == std::numeric_limits<std::size_t>::max())
                throw std::length_error("Access index count overflow");
            ++nonReadCount;
        }
    }
    if (count >= 2 && nonReadCount != 0) {
    std::pmr::vector<std::size_t> all(&budget), nonRead(&budget);
    constexpr auto maxBytes = std::min<std::uintmax_t>(
        std::numeric_limits<std::size_t>::max(), std::numeric_limits<std::uint64_t>::max());
    if (count > all.max_size() || nonReadCount > nonRead.max_size() ||
        count > maxBytes / sizeof(std::size_t) ||
        nonReadCount > maxBytes / sizeof(std::size_t) - count)
        throw std::length_error("Access index capacity overflow");
    all.reserve(count);
    nonRead.reserve(nonReadCount);
    for (std::size_t index = 0; index < count; ++index) {
        all.push_back(index);
        if (package.Accesses[index].Mode != CommandAccessMode::Read) nonRead.push_back(index);
    }
    const auto keyTuple = [](const CommandAccessKey& key) {
        return std::tie(key.Domain, key.Provider, key.Object, key.Type);
    };
    const auto less = [&](std::size_t a, std::size_t b) {
        const auto first = keyTuple(package.Accesses[a].Key), second = keyTuple(package.Accesses[b].Key);
        return first < second || (first == second && a < b);
    };
    std::sort(all.begin(), all.end(), less);
    std::sort(nonRead.begin(), nonRead.end(), less);
    // Keep global lexicographic (left,right) order: edges added for an earlier
    // key can make a later pair ordered. Never process one key group at a time.
    for (std::size_t left = 0; left < count; ++left) {
        const auto& first = package.Accesses[left];
        const auto& candidates = first.Mode == CommandAccessMode::Read ? nonRead : all;
        // count is checked against vector max_size/byte limits above, so +1 is safe.
        const auto lower = std::lower_bound(candidates.begin(), candidates.end(), left + 1,
            [&](std::size_t index, std::size_t minimum) {
                const auto key = keyTuple(package.Accesses[index].Key), wanted = keyTuple(first.Key);
                return key < wanted || (key == wanted && index < minimum);
            });
        for (auto candidate = lower; candidate != candidates.end(); ++candidate) {
            const auto right = *candidate;
            const auto& second = package.Accesses[right];
            if (second.Key != first.Key) break;
            if (pairSummary.Observer) ++pairSummary.Value.Candidates;
            if (first.Command == second.Command || first.Key != second.Key ||
                (first.Mode == CommandAccessMode::Read &&
                 second.Mode == CommandAccessMode::Read)) {
                continue;
            }
            if (pairSummary.Observer) ++pairSummary.Value.Conflicts;
            { // Reuse only this pair's immutable node mapping; release before diagnostics.
                auto firstNodes = boundaryNodes(first.Boundary);
                if (!firstNodes) {
                    return Result<CompiledExecutionGraph>::Failure(firstNodes.GetError());
                }
                auto secondNodes = boundaryNodes(second.Boundary);
                if (!secondNodes) {
                    return Result<CompiledExecutionGraph>::Failure(secondNodes.GetError());
                }
                if (boundaryPrecedes(firstNodes.Value(), secondNodes.Value())) continue;
                if (boundaryPrecedes(secondNodes.Value(), firstNodes.Value())) continue;
                if (accessPolicy != AmbiguousAccessPolicy::Reject) {
                    const bool firstWins = logicalLess(first.Command, second.Command);
                    auto ordered = firstWins
                        ? orderBoundaries(firstNodes.Value(), secondNodes.Value())
                        : orderBoundaries(secondNodes.Value(), firstNodes.Value());
                    if (!ordered) {
                        return Result<CompiledExecutionGraph>::Failure(ordered.GetError());
                    }
                }
            }
            if (accessPolicy == AmbiguousAccessPolicy::Reject) {
                const auto detail =
                    !detailedConflictDiagnostics ||
                            (first.DebugName.empty() && second.DebugName.empty())
                        ? std::string{}
                        : " Conflicting declarations: '" + first.DebugName +
                              "' and '" + second.DebugName + "'.";
                return Result<CompiledExecutionGraph>::Failure(
                    "scheduler.ambiguous_access_order",
                    "Conflicting command accesses have no dependency or CheckPoint direction." +
                        detail);
            }
            implementation->Diagnostics.push_back(Error{
                "scheduler.access_stably_serialized",
                "Scheduler serialized an ambiguous conflicting command access.",
            });
        }
    }

    }
    }

    std::vector<std::vector<std::size_t>> outgoing(graphNodeCount);
    std::vector<std::size_t> indegree(graphNodeCount, 0);
    for (const auto& edge : edges) {
        outgoing[edge.From].push_back(edge.To);
        ++indegree[edge.To];
    }
    auto cycleIndegree = indegree;
    std::queue<std::size_t> ready;
    for (std::size_t index = 0; index < graphNodeCount; ++index) {
        if (cycleIndegree[index] == 0) {
            ready.push(index);
        }
    }
    std::size_t visited = 0;
    while (!ready.empty()) {
        const auto current = ready.front();
        ready.pop();
        ++visited;
        for (const auto next : outgoing[current]) {
            if (--cycleIndegree[next] == 0) {
                ready.push(next);
            }
        }
    }
    if (visited != graphNodeCount) {
        return Result<CompiledExecutionGraph>::Failure(
            "scheduler.command_cycle",
            "Commands and scoped CheckPoints form a cycle.");
    }

    if (mode == ExecutionMode::StrictStable) {
        implementation->StrictDispatcher = std::make_unique<StrictDispatchNode>(
            implementation->Graph, 1,
            [runtime = implementation.get()](std::size_t index) {
                if (runtime->Diagnostic.Value)
                    runtime->TraceEvent(ExecutionTraceKind::StrictDispatch, runtime->Diagnostic.Value->Nodes.size() - 1);
                runtime->Dispatch(index);
                if (auto observer = graph_compile_test::Epilogue.load(std::memory_order_acquire)) observer();
                return ContinueMessage{};
            });
        // Use full identities, never package position or a hash as a tie breaker.
        const auto key = [&](std::size_t index) {
            if (index < commandCount) {
                const auto id = package.Nodes[index].Id;
                return std::tuple<std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t>{
                    0, id.Origin.Host, id.Origin.Slot, id.Origin.Generation, id.ExpansionIndex};
            }
            const auto point = package.CheckPoints[index - commandCount].Point;
            return std::tuple<std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t>{
                1, point.Host, point.Point, 0, 0};
        };
        const auto later = [&](std::size_t a, std::size_t b) { return key(a) > key(b); };
        std::priority_queue<std::size_t, std::vector<std::size_t>, decltype(later)> ordered(later);
        auto remaining = indegree;
        for (std::size_t i = 0; i < graphNodeCount; ++i) if (remaining[i] == 0) ordered.push(i);
        implementation->StrictIndices.reserve(commandCount);
        implementation->StrictIds.reserve(commandCount);
        while (!ordered.empty()) {
            const auto node = ordered.top(); ordered.pop();
            if (node < commandCount) {
                implementation->StrictIndices.push_back(node);
                implementation->StrictIds.push_back(package.Nodes[node].Id);
            }
            for (const auto next : outgoing[node]) if (--remaining[next] == 0) ordered.push(next);
        }
        auto& fingerprint = implementation->OrderFingerprint;
        fingerprint = StrictFingerprintSeed;
        AppendStrictFingerprint(fingerprint, StrictOrderVersion);
        for (const auto id : implementation->StrictIds) {
            AppendStrictFingerprint(fingerprint, id.Origin.Host);
            AppendStrictFingerprint(fingerprint, id.Origin.Slot);
            AppendStrictFingerprint(fingerprint, id.Origin.Generation);
            AppendStrictFingerprint(fingerprint, id.ExpansionIndex);
        }
    }

    std::shared_ptr<CompiledGraphDiagnostic> diagnostic;
#if TYE_KERNEL_EXECUTION_DIAGNOSTICS
    if (implementation->Diagnostic.Graph == 0) {
        implementation->Diagnostic.Availability = GraphDiagnosticAvailability::Unavailable;
        implementation->Diagnostic.Reason = "diagnostic_identity_exhausted";
    } else if (diagnosticStorage) {
        implementation->Diagnostic.Availability = GraphDiagnosticAvailability::Unavailable;
        implementation->Diagnostic.Reason = "diagnostic_budget_or_capacity";
        try {
            {
                diagnostic = std::allocate_shared<CompiledGraphDiagnostic>(
                    GraphDiagnosticAllocator<CompiledGraphDiagnostic>(diagnosticStorage), diagnosticStorage);
                diagnostic->Graph = implementation->Diagnostic.Graph;
                diagnostic->Mode = mode;
                diagnostic->OrderFingerprint = implementation->OrderFingerprint;
                diagnostic->StrictOrder.assign(implementation->StrictIds.begin(), implementation->StrictIds.end());
                const auto appendNode = [&](GraphDiagnosticNodeKind kind, std::string_view name, bool executes) {
                    diagnostic->Nodes.emplace_back(diagnostic->Storage.get());
                    auto& node = diagnostic->Nodes.back();
                    node.Id = diagnostic->Nodes.size() - 1;
                    node.Kind = kind;
                    node.Name = name;
                    node.ExecutedInMode = executes;
                };
                for (std::size_t i = 0; i < commandCount; ++i) {
                    const auto& command = package.Nodes[i];
                    appendNode(GraphDiagnosticNodeKind::Command, command.Command.Name, true);
                    auto& node = diagnostic->Nodes.back();
                    node.Command = command.Id;
                    node.Owner = command.Command.Owner;
                    node.Affinity = command.Command.Affinity;
                    node.PlacementKind = static_cast<std::uint32_t>(command.Command.Affinity);
                    if (const auto& grant = implementation->LocationGrants[i]) {
                        node.PlacementKind = TYE_LOCATION_NAMED; node.PlacementRole = grant->Role();
                        node.LocationProvider = grant->Location().Provider; node.LocationIndex = grant->Location().Index;
                        node.LocationGeneration = grant->Location().Generation;
                    }
                    node.Scopes.assign(command.Command.Scopes.All.begin(), command.Command.Scopes.All.end());
                }
                for (const auto& point : package.CheckPoints) {
                    appendNode(GraphDiagnosticNodeKind::CheckPoint, point.StableName, mode == ExecutionMode::Parallel);
                    diagnostic->Nodes.back().CheckPoint = point.Point;
                }
                appendNode(GraphDiagnosticNodeKind::Start, "start", mode == ExecutionMode::Parallel);
                appendNode(GraphDiagnosticNodeKind::Terminal, "terminal", mode == ExecutionMode::Parallel);
                for (std::size_t i = 0; i < commandCount; ++i) {
                    appendNode(GraphDiagnosticNodeKind::SchedulerReady, "ready", mode == ExecutionMode::Parallel);
                    diagnostic->Nodes.back().Command = package.Nodes[i].Id;
                    diagnostic->Nodes.back().Owner = package.Nodes[i].Command.Owner;
                    // Ready always runs in the backend, even when it queues a scheduler-thread callback.
                    implementation->Nodes[i].DiagnosticInput = diagnostic->Nodes.back().Id;
                    implementation->Nodes[i].DiagnosticOutput = diagnostic->Nodes.back().Id;
                }
                for (std::size_t i = 0; i < commandCount; ++i) {
                    if (!implementation->LocationGrants[i] && package.Nodes[i].Command.Affinity != ExecutionAffinity::SchedulerThread) continue;
                    appendNode(GraphDiagnosticNodeKind::SchedulerBridge, implementation->LocationGrants[i] ? "namedLocationDispatch" : "schedulerThreadBridge", mode == ExecutionMode::Parallel);
                    diagnostic->Nodes.back().Command = package.Nodes[i].Id;
                    diagnostic->Nodes.back().Owner = package.Nodes[i].Command.Owner;
                    diagnostic->Nodes.back().Affinity = package.Nodes[i].Command.Affinity;
                    if (const auto& grant = implementation->LocationGrants[i]) {
                        diagnostic->Nodes.back().PlacementKind = TYE_LOCATION_NAMED;
                        diagnostic->Nodes.back().PlacementRole = grant->Role();
                    }
                    implementation->Nodes[i].DiagnosticOutput = diagnostic->Nodes.back().Id;
                }
                if (mode == ExecutionMode::StrictStable)
                    appendNode(GraphDiagnosticNodeKind::StrictDispatcher, "strictDispatcher", true);
                for (std::size_t i = 0; i < commandCount; ++i) {
                    const bool named = bool(implementation->LocationGrants[i]);
                    const bool scheduler = named || package.Nodes[i].Command.Affinity == ExecutionAffinity::SchedulerThread;
                    const bool strict = mode == ExecutionMode::StrictStable;
                    diagnostic->Commands.push_back({i, implementation->Nodes[i].DiagnosticInput,
                        implementation->Nodes[i].DiagnosticOutput,
                        strict ? (scheduler ? 0 : diagnostic->Nodes.back().Id) : implementation->Nodes[i].DiagnosticOutput,
                        named ? (strict ? GraphDiagnosticDispatch::NamedLocationStrict : GraphDiagnosticDispatch::NamedLocationQueue) :
                        strict ? (scheduler ? GraphDiagnosticDispatch::SchedulerDirect : GraphDiagnosticDispatch::StrictDispatcher)
                               : (scheduler ? GraphDiagnosticDispatch::SchedulerQueue : GraphDiagnosticDispatch::ReadyCallback),
                        !(strict && scheduler)});
                }
                for (const auto& edge : edges)
                    diagnostic->LogicalEdges.push_back({edge.From, edge.To, edge.Kind, edge.Reasons});
                for (const auto& spec : triggers) {
                    diagnostic->Triggers.emplace_back(diagnostic->Storage.get());
                    auto& out = diagnostic->Triggers.back();
                    out.Trigger = spec.Trigger; out.SourceHost = spec.SourceHost; out.Owner = spec.Owner; out.Scope = spec.World;
                    out.Producer = spec.Producer; out.ReleaseCheckPoint = spec.ReleaseCheckPoint;
                    out.PlanGeneration = spec.PlanGeneration; out.ExecutionSet = spec.ExecutionSet;
                    out.Partition = spec.Partition; out.QueueDepth = spec.QueueDepth;
                    out.Targets.assign(spec.Targets.begin(), spec.Targets.end());
                    for (const auto& gate : implementation->ProducerGates[nodeIndex.at(spec.Producer)]) {
                        if (gate.Trigger != spec.Trigger || gate.World != spec.World || gate.Owner != spec.Owner) continue;
                        const auto registered = implementation->AsyncRuntime->QueryTrigger(gate.Binding);
                        if (registered && registered.Value().PlanGeneration == spec.PlanGeneration) {
                            out.Binding = gate.Binding; break;
                        }
                    }
                    if (!out.Binding.IsValid()) {
                        implementation->Diagnostic.Reason = "diagnostic_binding_unavailable";
                        diagnostic.reset();
                        break;
                    }
                }
            }
        } catch (...) { diagnostic.reset(); }
    }
#endif
    const auto recordBackendEdge = [&](std::size_t from, std::size_t to,
                                       ExecutionEdgeKind kind, std::uint32_t reasons) noexcept {
        if (!diagnostic) return;
        try { diagnostic->BackendEdges.push_back({from, to, kind, reasons}); }
        catch (...) { diagnostic.reset(); }
    };

    implementation->Anchors.reserve(package.CheckPoints.size());
    for (std::size_t index = 0; index < package.CheckPoints.size(); ++index) {
        implementation->Anchors.push_back(std::make_unique<ContinueNode>(
            implementation->Graph,
            [raw = implementation.get(), index](const ContinueMessage&) {
                raw->TraceEvent(ExecutionTraceKind::CheckPoint, raw->Commands.size() + index);
                return ContinueMessage{};
            }));
    }
    implementation->Terminal = std::make_unique<ContinueNode>(
        implementation->Graph,
        [raw = implementation.get()](const ContinueMessage&) {
            raw->TraceEvent(ExecutionTraceKind::Terminal, raw->Commands.size() + raw->Anchors.size() + 1);
            if (raw->ActiveEpoch != nullptr) {
                raw->ActiveEpoch->SignalTerminal();
            }
            if (auto observer = graph_compile_test::Epilogue.load(std::memory_order_acquire)) observer();
            return ContinueMessage{};
        });

    for (std::size_t index = 0; index < commandCount; ++index) {
        auto& runtime = implementation->Nodes[index];
        const bool ownerDispatch = implementation->LocationGrants[index] ||
            implementation->Commands[index].Affinity == ExecutionAffinity::SchedulerThread;
        runtime.Ready = std::make_unique<ContinueNode>(
            implementation->Graph,
            [raw = implementation.get(), index, ownerDispatch](
                const ContinueMessage&) {
                if (raw->Diagnostic.Value) raw->TraceEvent(ExecutionTraceKind::SchedulerReady, raw->Nodes[index].DiagnosticInput);
                if (!ownerDispatch) {
                    raw->Dispatch(index);
                }
                return ContinueMessage{};
            });
        if (ownerDispatch) {
            runtime.OwnerDispatch = std::make_unique<AsyncNode>(
                implementation->Graph,
                oneapi::tbb::flow::unlimited,
                [raw = implementation.get(), index](
                    const ContinueMessage&,
                    AsyncNode::gateway_type& gateway) {
                    HostBackendBoundary([&] {
                    if (raw->Diagnostic.Value) raw->TraceEvent(ExecutionTraceKind::SchedulerBridge, raw->Nodes[index].DiagnosticOutput);
                    gateway.reserve_wait();
                    if (raw->ActiveEpoch != nullptr) {
                        if (raw->LocationGrants[index]) {
                            raw->QueueNamed(index, [&gateway]() {
                                HostBackendBoundary([&] {
                                gateway.try_put(ContinueMessage{});
                                gateway.release_wait();
                                });
                            });
                        } else raw->ActiveEpoch->QueueMainTask(
                            [raw, index, &gateway]() {
                                raw->Dispatch(index);
                                gateway.try_put(ContinueMessage{});
                                gateway.release_wait();
                            });
                    } else {
                        gateway.release_wait();
                    }
                    });
                });
            oneapi::tbb::flow::make_edge(
                *runtime.Ready, *runtime.OwnerDispatch);
            recordBackendEdge(runtime.DiagnosticInput, runtime.DiagnosticOutput, ExecutionEdgeKind::Ordering,
                static_cast<std::uint32_t>(GraphDiagnosticEdgeReason::BackendBridge));
        }
    }

    const auto sender = [&](std::size_t index) -> Sender& {
        if (index < commandCount) {
            return implementation->Nodes[index].Output();
        }
        return *implementation->Anchors[index - commandCount];
    };
    const auto receiver = [&](std::size_t index) -> Receiver& {
        if (index < commandCount) {
            return *implementation->Nodes[index].Ready;
        }
        return *implementation->Anchors[index - commandCount];
    };
    for (const auto& edge : edges) {
        oneapi::tbb::flow::make_edge(sender(edge.From), receiver(edge.To));
        recordBackendEdge(edge.From < commandCount ? implementation->Nodes[edge.From].DiagnosticOutput : edge.From,
            edge.To < commandCount ? implementation->Nodes[edge.To].DiagnosticInput : edge.To, edge.Kind, edge.Reasons);
    }
    if (graphNodeCount == 0) {
        oneapi::tbb::flow::make_edge(
            implementation->Start, *implementation->Terminal);
        recordBackendEdge(graphNodeCount, graphNodeCount + 1, ExecutionEdgeKind::Ordering,
            static_cast<std::uint32_t>(GraphDiagnosticEdgeReason::BackendStart));
    } else {
        for (std::size_t index = 0; index < graphNodeCount; ++index) {
            if (indegree[index] == 0) {
                oneapi::tbb::flow::make_edge(
                    implementation->Start, receiver(index));
                recordBackendEdge(graphNodeCount, index < commandCount ? implementation->Nodes[index].DiagnosticInput : index, ExecutionEdgeKind::Ordering,
                    static_cast<std::uint32_t>(GraphDiagnosticEdgeReason::BackendStart));
            }
            if (outgoing[index].empty()) {
                oneapi::tbb::flow::make_edge(
                    sender(index), *implementation->Terminal);
                recordBackendEdge(index < commandCount ? implementation->Nodes[index].DiagnosticOutput : index,
                    graphNodeCount + 1, ExecutionEdgeKind::Ordering,
                    static_cast<std::uint32_t>(GraphDiagnosticEdgeReason::BackendTerminal));
            }
        }
    }

    if (diagnostic) {
        implementation->Diagnostic.Value = std::move(diagnostic);
        implementation->Diagnostic.Availability = GraphDiagnosticAvailability::Available;
        implementation->Diagnostic.Reason = "available";
    }
    return Result<CompiledExecutionGraph>::Success(
        CompiledExecutionGraph(std::move(implementation)));
    }(); // every edge-index/scratch object is gone before settlement
    if (!compiled) return compiled;
    auto finished = budget.Finish();
    if (!finished) return Result<CompiledExecutionGraph>::Failure(finished.GetError());
    return compiled;
    } catch (const std::bad_alloc&) {
        if (budget.AllocationFailure()) return Result<CompiledExecutionGraph>::Failure(
            budget.AllocationFailure()->Code(), budget.AllocationFailure()->Message());
        return Result<CompiledExecutionGraph>::Failure("scheduler.graph_compile_allocation_failed", "Graph compilation allocation failed.");
    } catch (const std::length_error&) {
        return Result<CompiledExecutionGraph>::Failure("scheduler.graph_budget_estimate_overflow", "Graph compilation exceeded container capacity.");
    }
}

Result<std::shared_ptr<CompiledExecutionPartition>> Executor::Compile(
    const ExecutionPartitionPlan& partition,
    BudgetReservation* compileBudget) {
    if (!partition.Id.IsValid() || !partition.Fingerprint.IsValid() ||
        partition.Units.empty()) {
        return Result<std::shared_ptr<CompiledExecutionPartition>>::Failure(
            "executor.invalid_partition_plan",
            "Executor requires a partition with stable identity, fingerprint, and source units.");
    }
    // Compile-local scratch: bounded by the source node count, including
    // duplicate ownership. Scheduler reserves these exact entry bytes in the
    // compiled Graph owner before calling Compile. Direct callers have no ledger.
    using OwnershipEntry = std::pair<ExecutionNodeId, std::size_t>;
    std::vector<OwnershipEntry> ownership;
    std::size_t ownershipCount = 0;
    for (const auto& unit : partition.Units) {
        if (unit == nullptr) continue;
        if (unit->Commands().Nodes.size() > ownership.max_size() - ownershipCount) {
            return Result<std::shared_ptr<CompiledExecutionPartition>>::Failure(
                "scheduler.graph_budget_estimate_overflow",
                "Compiled partition ownership scratch exceeded the graph budget value range.");
        }
        ownershipCount += unit->Commands().Nodes.size();
    }
    ownership.reserve(ownershipCount);
    for (std::size_t unitIndex = 0; unitIndex < partition.Units.size(); ++unitIndex) {
        const auto& unit = partition.Units[unitIndex];
        if (unit == nullptr) continue;
        for (const auto& node : unit->Commands().Nodes)
            ownership.emplace_back(node.Id, unitIndex);
    }
    const auto nodeKey = [](ExecutionNodeId id) {
        return std::tuple{id.Origin.Host, id.Origin.Slot,
                          id.Origin.Generation, id.ExpansionIndex};
    };
    std::sort(ownership.begin(), ownership.end(), [&](const auto& a, const auto& b) {
        if (nodeKey(a.first) != nodeKey(b.first)) return nodeKey(a.first) < nodeKey(b.first);
        return a.second < b.second; // Preserve the original first owning unit.
    });
    std::vector<std::uint64_t> asyncFeatureGrants(
        partition.Commands.Nodes.size(), 0);
    std::vector<AsyncRuntimeGrant> asyncGrants(
        partition.Commands.Nodes.size());
    std::vector<AsyncWorldIdentity> commandWorlds(
        partition.Commands.Nodes.size());
    for (std::size_t commandIndex = 0;
         commandIndex < partition.Commands.Nodes.size(); ++commandIndex) {
        const auto owner = partition.Commands.Nodes[commandIndex].Command.Owner;
        const auto node = partition.Commands.Nodes[commandIndex].Id;
        const auto owning = std::lower_bound(ownership.begin(), ownership.end(), node,
            [&](const OwnershipEntry& entry, ExecutionNodeId id) {
                return nodeKey(entry.first) < nodeKey(id);
            });
        if (owning != ownership.end() && owning->first == node) {
            const auto& unit = partition.Units[owning->second];
            const auto pin = std::find_if(
                unit->Publication().ModulePins.begin(),
                unit->Publication().ModulePins.end(),
                [&](const auto& candidate) { return candidate.Owner == owner; });
            if (pin != unit->Publication().ModulePins.end()) {
                asyncFeatureGrants[commandIndex] |= pin->AsyncFeatures;
                if (pin->Async.IsValid()) {
                    asyncGrants[commandIndex] = pin->Async;
                }
                if (unit->Publication().AsyncScope.IsValid()) {
                    commandWorlds[commandIndex] =
                        unit->Publication().AsyncScope;
                }
            }
        }
    }
    const bool asyncRuntimeRequired = std::any_of(
        asyncFeatureGrants.begin(), asyncFeatureGrants.end(),
        [](std::uint64_t granted) {
            return (granted & AsyncWorkHostFeatures) != 0;
        });
    auto graph = Compile(
        partition.Commands,
        partition.AsyncTriggers,
        partition.AccessPolicy,
        partition.DetailedConflictDiagnostics,
        asyncRuntimeRequired,
        partition.Mode,
        compileBudget);
    if (!graph) {
        return Result<std::shared_ptr<CompiledExecutionPartition>>::Failure(graph.GetError());
    }
    std::vector<AsyncOwnerScopeIdentity> asyncScopes;
    for (const auto& unit : partition.Units) {
        if (unit == nullptr || !unit->Publication().AsyncScope.IsValid()) {
            continue;
        }
        for (const auto& pin : unit->Publication().ModulePins) {
            if (pin.AsyncFeatures == 0 || !pin.Async.IsValid()) continue;
            asyncScopes.push_back(AsyncOwnerScopeIdentity{
                pin.Owner, unit->Publication().AsyncScope});
        }
    }
    std::sort(
        asyncScopes.begin(), asyncScopes.end(),
        [](const auto& left, const auto& right) {
            if (left.Owner.Module.Index != right.Owner.Module.Index) {
                return left.Owner.Module.Index < right.Owner.Module.Index;
            }
            if (left.Owner.Module.Generation !=
                right.Owner.Module.Generation) {
                return left.Owner.Module.Generation <
                       right.Owner.Module.Generation;
            }
            if (left.Owner.CodeGeneration != right.Owner.CodeGeneration) {
                return left.Owner.CodeGeneration < right.Owner.CodeGeneration;
            }
            if (left.Scope.Kind != right.Scope.Kind) {
                return left.Scope.Kind < right.Scope.Kind;
            }
            if (left.Scope.Identity != right.Scope.Identity) {
                return left.Scope.Identity < right.Scope.Identity;
            }
            return left.Scope.Generation < right.Scope.Generation;
        });
    asyncScopes.erase(
        std::unique(asyncScopes.begin(), asyncScopes.end()),
        asyncScopes.end());
    graph.Value()._implementation->PartitionIdentity = partition.Id.Value;
    graph.Value()._implementation->AsyncFeatureGrants =
        std::move(asyncFeatureGrants);
    graph.Value()._implementation->AsyncGrants = std::move(asyncGrants);
    for (std::size_t i = 0; i < commandWorlds.size(); ++i) {
        const auto& grant = graph.Value()._implementation->LocationGrants[i];
        if (grant && commandWorlds[i] != grant->Scope())
            return Result<std::shared_ptr<CompiledExecutionPartition>>::Failure("location.command_scope_mismatch", "Partition scope differs from the original Named grant.");
    }
    graph.Value()._implementation->CommandWorlds = std::move(commandWorlds);
    std::vector<PlanUnitId> stableUnits;
    if (partition.Mode == ExecutionMode::StrictStable) {
        stableUnits.reserve(partition.Units.size());
        for (const auto& unit : partition.Units) {
            if (unit == nullptr || !unit->Id().IsValid()) {
                return Result<std::shared_ptr<CompiledExecutionPartition>>::Failure(
                    "executor.strict_unit_identity_invalid", "Strict partitions require complete unit identities.");
            }
            stableUnits.push_back(unit->Id());
        }
        std::sort(stableUnits.begin(), stableUnits.end(), [](auto a, auto b) {
            return std::tie(a.Domain, a.Provider, a.Object) < std::tie(b.Domain, b.Provider, b.Object);
        });
        if (stableUnits.empty() || std::adjacent_find(stableUnits.begin(), stableUnits.end()) != stableUnits.end()) {
            return Result<std::shared_ptr<CompiledExecutionPartition>>::Failure(
                "executor.strict_unit_identity_invalid", "Strict partitions require nonempty unique unit identities.");
        }
        auto& fingerprint = graph.Value()._implementation->OrderFingerprint;
        AppendStrictFingerprint(fingerprint, stableUnits.size());
        for (const auto unit : stableUnits) {
            AppendStrictFingerprint(fingerprint, unit.Domain);
            AppendStrictFingerprint(fingerprint, unit.Provider);
            AppendStrictFingerprint(fingerprint, unit.Object);
        }
    }
    if (!partition.AsyncTriggers.empty()) {
        graph.Value()._implementation->PlanGeneration =
            partition.AsyncTriggers.front().PlanGeneration;
    }
    return Result<std::shared_ptr<CompiledExecutionPartition>>::Success(
        std::shared_ptr<CompiledExecutionPartition>(
            new CompiledExecutionPartition(
                partition.Id,
                partition.Fingerprint,
                std::move(graph).Value(),
                std::move(asyncScopes), std::move(stableUnits))));
}

AsyncExecutionRuntime* CompiledExecutionPartition::AsyncState() noexcept {
    return _graph._implementation == nullptr
               ? nullptr
               : _graph._implementation->AsyncRuntime.get();
}

const AsyncExecutionRuntime* CompiledExecutionPartition::AsyncState()
    const noexcept {
    return _graph._implementation == nullptr
               ? nullptr
               : _graph._implementation->AsyncRuntime.get();
}

AsyncTaskGroupRuntime* CompiledExecutionPartition::TaskGroups() noexcept {
    return _graph._implementation == nullptr
               ? nullptr
               : _graph._implementation->WorkerArena.get();
}

const AsyncTaskGroupRuntime* CompiledExecutionPartition::TaskGroups()
    const noexcept {
    return _graph._implementation == nullptr
               ? nullptr
               : _graph._implementation->WorkerArena.get();
}

ExecutionReport Executor::Execute(
    CompiledExecutionGraph& graph,
    const ScopeExecutionSnapshot& scopes) {
    if (detail::HasActiveExecutorInvocation()) {
        ExecutionReport report;
        report.CoreFatal = true;
        report.StopReason = ExecutionStopReason::CallbackReentryRejected;
        return report;
    }
    if (graph._implementation == nullptr) {
        ExecutionReport report;
        report.CoreFatal = true;
        report.StopReason = ExecutionStopReason::GraphUnavailable;
        return report;
    }
    CompiledExecutionGraph::Impl* partition = graph._implementation.get();
    return CompiledExecutionGraph::Impl::RunEpoch(
        std::span<CompiledExecutionGraph::Impl* const>{&partition, 1},
        scopes,
        graph._implementation->ExecutionSetIdentity,
        graph._implementation->PlanGeneration,
        graph._implementation->OrderFingerprint,
        CurrentExecutionTrace());
}

std::uint64_t Executor::AsyncProgressRevision() const noexcept {
    return _asyncProgress == nullptr ? 0 : _asyncProgress->Revision();
}

void Executor::WaitForAsyncProgress(
    std::uint64_t observed,
    std::chrono::nanoseconds maximum) const noexcept {
    if (_asyncProgress != nullptr) _asyncProgress->WaitFor(observed, maximum);
}

void Executor::NotifyAsyncProgress() noexcept {
    if (_asyncProgress != nullptr) _asyncProgress->Notify();
}

ExecutionReport Executor::Execute(
    ActiveExecutionSet& execution,
    const ScopeExecutionSnapshot& scopes) {
    ExecutionReport report;
    if (detail::HasActiveExecutorInvocation()) {
        report.CoreFatal = true;
        report.StopReason = ExecutionStopReason::CallbackReentryRejected;
        return report;
    }
    if (!execution.TryBeginOperation(ActiveExecutionOperation::Executing)) {
        report.CoreFatal = true;
        report.ConcurrentOperationRejected = true;
        // Do not inspect the losing execution's mutable plan/partition identity.
        report.StopReason = ExecutionStopReason::OperationClaimRejected;
        return report;
    }
    struct OperationRelease final {
        ActiveExecutionSet& Execution;
        ~OperationRelease() {
            Execution.EndOperation(ActiveExecutionOperation::Executing);
        }
    } release{execution};
    if (execution.PlanGeneration == 0 || execution.Partitions.empty()) {
        report.CoreFatal = true;
        report.StopReason = execution.PlanGeneration == 0
            ? ExecutionStopReason::PlanGenerationUnavailable
            : ExecutionStopReason::EmptyPartitions;
        return report;
    }

    if (!executor_detail::PrepareExecutionIdentity(execution)) {
        report.CoreFatal = true;
        report.StopReason = ExecutionStopReason::ExecutionIdentityExhausted;
        return report;
    }
    execution.DiagnosticExecutionIdentity.store(execution.ExecutionIdentity, std::memory_order_release);
    std::vector<CompiledExecutionGraph::Impl*> partitions;
    partitions.reserve(execution.Partitions.size());
    std::unordered_set<CompiledExecutionGraph::Impl*> unique;
    if (execution.Mode == ExecutionMode::StrictStable && execution.StrictOrder.size() != execution.Partitions.size()) {
        report.CoreFatal = true;
        report.StopReason = ExecutionStopReason::StrictScheduleUnavailable;
        return report;
    }
    const auto& ordered = execution.Mode == ExecutionMode::StrictStable ? execution.StrictOrder : execution.Partitions;
    for (const auto& partition : ordered) {
        if (partition == nullptr ||
            partition->_graph._implementation == nullptr ||
            !unique.emplace(partition->_graph._implementation.get()).second) {
            report.CoreFatal = true;
            report.StopReason = partition == nullptr
                ? ExecutionStopReason::NullPartition
                : partition->_graph._implementation == nullptr
                    ? ExecutionStopReason::PartitionGraphUnavailable
                    : ExecutionStopReason::DuplicatePartition;
            return report;
        }
        if (partition->Mode() != execution.Mode) {
            report.CoreFatal = true;
            report.StopReason = ExecutionStopReason::StrictScheduleUnavailable;
            return report;
        }
        partitions.push_back(partition->_graph._implementation.get());
    }
    return CompiledExecutionGraph::Impl::RunEpoch(
        partitions,
        scopes,
        execution.ExecutionIdentity,
        execution.PlanGeneration,
        execution.OrderFingerprint,
        CurrentExecutionTrace());
}

Executor::~Executor() = default;

void async_task_group_runtime_test::RunCostControlInBackendGraph(void (*body)(void*), void* context) {
    oneapi::tbb::flow::graph graph;
    oneapi::tbb::flow::continue_node<oneapi::tbb::flow::continue_msg> node(graph,
        [&](const oneapi::tbb::flow::continue_msg&) {
            body(context);
            return oneapi::tbb::flow::continue_msg{};
        });
    node.try_put(oneapi::tbb::flow::continue_msg{});
    graph.wait_for_all();
}

}  // namespace tye
