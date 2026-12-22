#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeControl.hpp>
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeControlTestHooks.hpp>
#include <Executor/include/coreOnly/tye/executor/Executor.hpp>
#include <Executor/include/coreOnly/tye/executor/GraphCompileTestHooks.hpp>
#include <Executor/include/coreOnly/tye/executor/AsyncExecutionRuntimeTestHooks.hpp>
#include <Executor/include/coreOnly/tye/execution/AsyncCAbiHostBridge.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/SchedulerTestHooks.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleLifecycleTestHooks.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldManager.hpp>
#include <common/include/coreOnly/tye/common/BudgetLedger.hpp>
#include <common/include/coreOnly/tye/common/EventLog.hpp>
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <iostream>
#include <new>
#include <optional>
#include <stdexcept>
#include <system_error>
#include <string_view>
#include <thread>
#include <atomic>
#include <filesystem>
#include <array>
#include <cstdio>
#include <exception>
#include <limits>
#include <latch>
#include <semaphore>
#include "internal/SystemHostTestHooks.hpp"
#include "../../engine/source/Bootstrapper/default/service/CompiledGraphExport.hpp"

namespace tye::scheduler_test {
struct ColdStartupAccess {
    static std::shared_ptr<PublicationVisibilityGate> Gate(const Scheduler& scheduler) {
        return scheduler.SharedPublicationVisibilityGate();
    }
    static auto RegistryLock(Scheduler& scheduler) { return std::unique_lock(scheduler._planBuildMutex); }
};
}

namespace {
thread_local bool RejectAllocation = false;
thread_local int SnapshotAllocationsUntilFailure = -1;
thread_local bool FailSelection = true;
thread_local unsigned Rejections = 0;
std::atomic<void*> PendingBudgetBuffer{nullptr};
std::atomic<const tye::BudgetLedger*> PendingBudgetLedger{nullptr};
std::atomic<std::uint64_t> PendingBudgetId{0};
std::atomic<bool> PendingBufferFreed{false}, PendingFreedAtRefund{false};
std::atomic<unsigned> PendingBufferDeletes{0}, PendingBudgetRefunds{0};
void ObservePendingStorage(const tye::BudgetLedger* ledger, std::uint64_t id,
    const void* buffer, std::size_t bytes) noexcept {
    if (!buffer || !bytes) return;
    PendingBudgetLedger.store(ledger, std::memory_order_relaxed);
    PendingBudgetBuffer.store(const_cast<void*>(buffer), std::memory_order_relaxed);
    PendingBudgetId.store(id, std::memory_order_release);
}
void ObservePendingRefund(const tye::BudgetLedger* ledger, std::uint64_t id,
    tye::BudgetReservationState state) noexcept {
    if (PendingBudgetId.load(std::memory_order_acquire) != id ||
        PendingBudgetLedger.load(std::memory_order_relaxed) != ledger ||
        state != tye::BudgetReservationState::Released) return;
    PendingFreedAtRefund.store(PendingBufferFreed.load(std::memory_order_acquire), std::memory_order_relaxed);
    PendingBudgetRefunds.fetch_add(1, std::memory_order_release);
}
void FreeObserved(void* value) noexcept {
    void* expected = value;
    const bool observed = value && PendingBudgetBuffer.compare_exchange_strong(expected, nullptr);
    std::free(value);
    if (observed) {
        PendingBufferDeletes.fetch_add(1, std::memory_order_relaxed);
        PendingBufferFreed.store(true, std::memory_order_release);
    }
}
std::atomic<bool> HoldNextBuild{false}, BuildEntered{false}, ReleaseBuild{false};
void HoldBuild() noexcept {
    if (!HoldNextBuild.exchange(false)) return;
    BuildEntered = true;
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!ReleaseBuild && std::chrono::steady_clock::now() < limit) std::this_thread::yield();
}
void ObserveDispatch(tye::runtime_control_test::BuildDispatchPhase phase) noexcept {
    using Phase = tye::runtime_control_test::BuildDispatchPhase;
    RejectAllocation = phase == (FailSelection ? Phase::SelectionBegin : Phase::SubmissionBegin);
}
void ObserveUnload(bool entering) noexcept { RejectAllocation = entering; }
void ObservePreparationSnapshot(bool entering) noexcept { RejectAllocation = entering; }
void Require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}
bool BindBoundary(tye::Scheduler& scheduler, tye::RuntimeControl& runtime) {
    return bool(scheduler.SetEpochBoundaryHandler({&runtime,
        [](void* value) noexcept { static_cast<void>(static_cast<tye::RuntimeControl*>(value)->CommitReadyAtEpochBoundary()); },
        [](void* value) noexcept { static_cast<void>(static_cast<tye::RuntimeControl*>(value)->CompleteAtEpochBoundary()); },
        {}, [](void*) noexcept { return true; }}));
}
}
void* operator new(std::size_t bytes) {
    if (SnapshotAllocationsUntilFailure == 0) {
        SnapshotAllocationsUntilFailure = -1;
        ++Rejections;
        throw std::bad_alloc{};
    }
    if (SnapshotAllocationsUntilFailure > 0) --SnapshotAllocationsUntilFailure;
    if (RejectAllocation) { ++Rejections; throw std::bad_alloc{}; }
    if (auto* value = std::malloc(std::max<std::size_t>(bytes, 1))) return value;
    throw std::bad_alloc{};
}
void* operator new[](std::size_t bytes) { return ::operator new(bytes); }
void operator delete(void* value) noexcept { FreeObserved(value); }
void operator delete[](void* value) noexcept { FreeObserved(value); }
void operator delete(void* value, std::size_t) noexcept { FreeObserved(value); }
void operator delete[](void* value, std::size_t) noexcept { FreeObserved(value); }

static void Exercise(bool deferred, bool selection) {
    using namespace tye;
    auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(bool(made), "Dispatch allocation ledger failed.");
    auto budget = std::move(made).Value();
    bool escaped = false, accepted = false, expectedState = false, worldPreserved = false, retryAccepted = false;
    std::size_t pendingBeforeCleanup = 0;
    unsigned rejected = 0;
    RuntimeChangeState observedState = RuntimeChangeState::Failed;
    std::optional<Error> observedFailure;
    {
        EventLog events;
        ResourceManager resources(events, budget.get());
        ModuleManager modules(events, budget.get()); modules.BindResourceManager(resources);
        WorldManager worlds(events);
        Executor executor;
        Scheduler scheduler(executor, events);
        RuntimeControl runtime(resources, modules, worlds, scheduler, events, {}, budget.get());
        Require(scheduler.RegisterRootSystemHost(worlds.GetStaticSystemHost()) &&
            scheduler.RegisterScopeProvider(worlds.ScopeProvider()) &&
            worlds.BindSchedulerTopology(scheduler.TopologyCallbacks()), "Dispatch allocation root failed.");
        RuntimeAssemblyPlan plan;
        RuntimeWorldPlan world; world.Key = "dispatch-allocation"; world.Name = "Dispatch Allocation";
        world.Validation = ValidationMode::Debug; world.StartActive = true;
        plan.Worlds.push_back(std::move(world));
        Require(bool(runtime.Start(plan)), "Dispatch allocation startup failed.");
        Require(BindBoundary(scheduler, runtime), "Dispatch allocation publication policy failed.");
        const auto target = runtime.FindWorldByKey("dispatch-allocation");
        Require(target.IsValid(), "Dispatch allocation World missing.");
        std::optional<Result<RuntimeChangeTicket>> response;
        FailSelection = selection; Rejections = 0;
        runtime_control_test::SetBuildDispatchHook(&ObserveDispatch);
        if (!selection) scheduler_test::SaturateNextBuildAdmission();
        try {
            response.emplace(runtime.SetValidationMode(target, ValidationMode::Safe,
                {RuntimeRequestPriority::Interactive, false, deferred}));
            if (deferred) static_cast<void>(runtime.PrepareForEpoch());
        } catch (const std::bad_alloc&) { escaped = true; }
        RejectAllocation = false;
        runtime_control_test::SetBuildDispatchHook(nullptr);
        rejected = Rejections;
        accepted = response && bool(*response);
        pendingBeforeCleanup = runtime.Snapshot().PendingChanges;
        worldPreserved = worlds.GetValidationMode(target) == ValidationMode::Debug;
        if (accepted) {
            const auto status = runtime.Query(response->Value());
            observedState = status.State; observedFailure = status.Failure;
            expectedState = selection ? status.State != RuntimeChangeState::Failed &&
                status.State != RuntimeChangeState::Cancelled :
                status.State == RuntimeChangeState::Failed && status.Failure &&
                status.Failure->Code() == "runtime.build_submission_allocation_failed";
            auto cancelled = runtime.Cancel(response->Value());
            Require(cancelled || cancelled.GetError().Code() == "runtime.ticket_settled",
                "Dispatch allocation original public Ticket could not cancel or settle.");
        }
        static_cast<void>(runtime.PrepareForEpoch());
        auto retry = runtime.SetValidationMode(target, ValidationMode::Safe);
        retryAccepted = bool(retry);
        if (retry) Require(bool(runtime.Cancel(retry.Value())), "Dispatch allocation retry could not cancel.");
        // The unfixed case also cleans its hidden lower-layer registration
        // before assertions; the fixture never abandons the original root.
        auto stopped = runtime.Stop();
        const auto cleanupDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (!stopped && std::chrono::steady_clock::now() < cleanupDeadline) {
            std::this_thread::yield();
            stopped = runtime.Stop();
        }
        Require(bool(stopped), "Dispatch allocation original Stop failed.");
        Require(runtime.Snapshot().PendingChanges == 0 && runtime.Snapshot().QueuedRequests == 0,
            "Dispatch allocation cleanup retained a request.");
    }
    const auto finalBytes = budget->Snapshot().Global.ChargedBytes;
    std::cout << "deferred=" << deferred << " selection=" << selection << " escaped=" << escaped
        << " accepted=" << accepted << " expected_state=" << expectedState << " allocator_rejections=" << rejected
        << " pending_before_cleanup=" << pendingBeforeCleanup << " retry=" << retryAccepted << " final_bytes=" << finalBytes << '\n';
    std::cout << "observed_state=" << static_cast<unsigned>(observedState) << " failure="
        << (observedFailure ? observedFailure->Code() : std::string_view{}) << '\n';
    Require(finalBytes == 0 && worldPreserved, "Dispatch allocation lost original state or physical refund.");
    Require(!escaped && accepted && expectedState && retryAccepted && (selection ? rejected == 0 : rejected != 0),
        "Dispatch allocation lost the public Ticket after lower-layer registration.");
}

static void ExerciseOrder() {
    using namespace tye;
    auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults()); Require(bool(made), "Order ledger failed.");
    auto budget = std::move(made).Value();
    bool ordered = false, nextAdmitted = false;
    {
        EventLog events;
        ResourceManager resources(events, budget.get());
        ModuleManager modules(events, budget.get()); modules.BindResourceManager(resources);
        WorldManager worlds(events);
        Executor executor;
        SchedulerConfig schedulerConfig; schedulerConfig.MaxConcurrentBuilds = 1; schedulerConfig.MaxQueuedBuilds = 16;
        Scheduler scheduler(executor, events, schedulerConfig);
        RuntimeControlConfig config; config.MaxConcurrentBuilds = 1;
        RuntimeControl runtime(resources, modules, worlds, scheduler, events, config, budget.get());
        Require(scheduler.RegisterRootSystemHost(worlds.GetStaticSystemHost()) &&
            scheduler.RegisterScopeProvider(worlds.ScopeProvider()) &&
            worlds.BindSchedulerTopology(scheduler.TopologyCallbacks()), "Order root failed.");
        RuntimeAssemblyPlan plan;
        for (const auto key : {"first", "reused", "older"}) {
            RuntimeWorldPlan world; world.Key = key; world.Name = key;
            world.Validation = ValidationMode::Debug; world.StartActive = true;
            plan.Worlds.push_back(std::move(world));
        }
        Require(bool(runtime.Start(plan)), "Order startup failed.");
        Require(BindBoundary(scheduler, runtime), "Order publication policy failed.");
        struct ClearBuildHook { ~ClearBuildHook() { ReleaseBuild = true; scheduler_test::SetBuildStartedHook(nullptr); } } clearHook;
        BuildEntered = false; ReleaseBuild = false; HoldNextBuild = true;
        scheduler_test::SetBuildStartedHook(&HoldBuild);
        auto first = runtime.SetValidationMode(runtime.FindWorldByKey("first"), ValidationMode::Safe);
        Require(bool(first), "Order first admission failed.");
        const auto enteredLimit = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (!BuildEntered && std::chrono::steady_clock::now() < enteredLimit) std::this_thread::yield();
        Require(BuildEntered, "Order first build did not enter.");
        auto middle = runtime.SetValidationMode(runtime.FindWorldByKey("reused"), ValidationMode::Safe);
        auto older = runtime.SetValidationMode(runtime.FindWorldByKey("older"), ValidationMode::Safe);
        Require(middle && older && runtime.Query(middle.Value()).State == RuntimeChangeState::WaitingToCompile &&
            runtime.Query(older.Value()).State == RuntimeChangeState::WaitingToCompile,
            "Order bypassed the configured single active build.");
        Require(bool(runtime.Cancel(middle.Value())), "Order middle cancellation failed.");
        auto newer = runtime.SetValidationMode(runtime.FindWorldByKey("reused"), ValidationMode::Safe);
        Require(newer && newer.Value().RequestGeneration > older.Value().RequestGeneration,
            "Order reused slot did not have a newer request identity.");
        Require(bool(runtime.Cancel(first.Value())), "Order first cancellation failed.");
        auto olderStatus = runtime.Query(older.Value()); auto newerStatus = runtime.Query(newer.Value());
        ordered = olderStatus.State == RuntimeChangeState::Compiling && olderStatus.BuildTicket.IsValid() &&
            newerStatus.State == RuntimeChangeState::WaitingToCompile && !newerStatus.BuildTicket.IsValid();
        Require(bool(runtime.Cancel(older.Value())), "Order older cancellation failed.");
        auto next = runtime.Query(newer.Value());
        nextAdmitted = next.State == RuntimeChangeState::Compiling && next.BuildTicket.IsValid();
        Require(bool(runtime.Cancel(newer.Value())), "Order newer cancellation failed.");
        ReleaseBuild = true; scheduler_test::SetBuildStartedHook(nullptr);
        auto stopped = runtime.Stop();
        const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (!stopped && std::chrono::steady_clock::now() < limit) {
            std::this_thread::yield(); stopped = runtime.Stop();
        }
        Require(bool(stopped), "Order original Stop failed.");
    }
    Require(ordered && nextAdmitted && budget->Snapshot().Global.ChargedBytes == 0,
        "Dispatch changed stable request order, active build limit or physical refund.");
    std::cout << "stable_request_order=1 reused_slot_not_promoted=1 max_active_builds=1 next_waiter=1 final_bytes=0\n";
}

static void ExerciseUnload(bool deferred, const char* fixture) {
    using namespace tye;
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / ("tye-unload-observation-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    Require(fs::create_directory(root), "Unload observation isolated root failed.");
    struct CleanupRoot { fs::path Root; ~CleanupRoot() { std::error_code error; fs::remove_all(Root, error); } } cleanup{root};
    auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults()); Require(bool(made), "Unload observation ledger failed.");
    auto budget = std::move(made).Value();
    bool escaped = false, accepted = false, expectedFailure = false, keptWatch = false, retryAccepted = false;
    unsigned rejections = 0;
    std::optional<Error> observedFailure;
    {
        EventLog events;
        ResourceManager resources(events, budget.get());
        ModuleManager modules(events, budget.get()); modules.BindResourceManager(resources);
        WorldManager worlds(events);
        Executor executor; Scheduler scheduler(executor, events);
        RuntimeControl runtime(resources, modules, worlds, scheduler, events, {}, budget.get());
        Require(scheduler.RegisterRootSystemHost(worlds.GetStaticSystemHost()) &&
            scheduler.RegisterScopeProvider(worlds.ScopeProvider()) &&
            worlds.BindSchedulerTopology(scheduler.TopologyCallbacks()), "Unload observation root failed.");
        RuntimeAssemblyPlan plan;
        plan.Storage.ModuleShadowRoot = root / "shadow";
        plan.Modules.push_back({std::string(fixture) + ".manifest.json", true});
        auto started = runtime.Start(plan); Require(bool(started), "Unload observation startup failed.");
        Require(started.Value().Modules.size() == 1 && BindBoundary(scheduler, runtime), "Unload observation assembly failed.");
        const auto module = started.Value().Modules.front();
        Require(runtime.Snapshot().WatchedModules == 1, "Unload observation original watch missing.");
        std::optional<Result<RuntimeChangeTicket>> response;
        Rejections = 0; runtime_control_test::SetUnloadObservationHook(&ObserveUnload);
        try {
            response.emplace(runtime.RequestUnload(module, {RuntimeRequestPriority::Interactive, false, deferred}));
            if (deferred) static_cast<void>(runtime.PrepareForEpoch());
        } catch (const std::bad_alloc&) { escaped = true; }
        RejectAllocation = false; runtime_control_test::SetUnloadObservationHook(nullptr);
        rejections = Rejections; accepted = response && bool(*response);
        if (accepted) {
            const auto status = runtime.Query(response->Value()); observedFailure = status.Failure;
            expectedFailure = status.State == RuntimeChangeState::Failed && status.Failure &&
                status.Failure->Code() == "runtime.unload_observation_allocation_failed";
        }
        keptWatch = runtime.Snapshot().WatchedModules == 1 && modules.IsLoaded(module);
        static_cast<void>(runtime.PrepareForEpoch());
        auto retry = runtime.RequestUnload(module);
        retryAccepted = bool(retry);
        if (retry) Require(bool(runtime.Cancel(retry.Value())), "Unload observation retry cancellation failed.");
        static_cast<void>(runtime.PrepareForEpoch());
        if (!escaped && expectedFailure && retryAccepted) {
            auto normal = runtime.RequestUnload(module); Require(bool(normal), "Unload observation final retry failed.");
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            while (runtime.Query(normal.Value()).State != RuntimeChangeState::Published &&
                std::chrono::steady_clock::now() < deadline) {
                Require(runtime.PrepareForEpoch().ErrorCode == 0 && bool(scheduler.Run(1)), "Unload observation normal publication failed.");
                std::this_thread::yield();
            }
            Require(runtime.Query(normal.Value()).State == RuntimeChangeState::Published &&
                runtime.PrepareForEpoch().ErrorCode == 0 && runtime.Snapshot().WatchedModules == 0 &&
                !modules.IsLoaded(module), "Unload observation published request lost watch removal or unload.");
        }
        auto stopped = runtime.Stop(); const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (!stopped && std::chrono::steady_clock::now() < limit) { std::this_thread::yield(); stopped = runtime.Stop(); }
        Require(bool(stopped) && runtime.Snapshot().PendingChanges == 0, "Unload observation original Stop failed.");
    }
    const auto finalBytes = budget->Snapshot().Global.ChargedBytes;
    std::cout << "unload deferred=" << deferred << " escaped=" << escaped << " accepted=" << accepted
        << " original_failure=" << expectedFailure << " rejected_allocations=" << rejections << " watch_preserved=" << keptWatch
        << " retry=" << retryAccepted << " final_bytes=" << finalBytes << " code="
        << (observedFailure ? observedFailure->Code() : std::string_view{}) << '\n';
    Require(!escaped && accepted && expectedFailure && rejections != 0 && keptWatch && retryAccepted && finalBytes == 0,
        "Unload observation allocation lost the original public request or cleanup.");
}
static void ExerciseWorldShutdownErrorNoAllocation() {
    using namespace tye;
    EventLog events;
    ModuleManager modules(events);
    WorldManager worlds(events);
    RuntimeStartupComposer startup(modules, worlds, events);
    RuntimeAssemblyPlan plan;
    RuntimeWorldPlan definition; definition.Key = "shutdown-error"; definition.Name = "Shutdown Error";
    definition.Validation = ValidationMode::Safe; definition.StartActive = true;
    plan.Worlds.push_back(std::move(definition));
    RuntimeStartupState rollback;
    auto applied = startup.Apply(plan, &rollback);
    Require(applied && applied.Value().Worlds.size() == 1, "Shutdown error World failed.");
    auto state = std::move(applied).Value();
    const auto world = state.Worlds.front();
    Require(bool(worlds.RequestPause(world, "test.shutdown", "Prepare shutdown error.")), "Shutdown error pause failed.");
    worlds.FinalizePauses();
    Require(worlds.Get(world)->State == WorldState::Paused, "Shutdown error requires a paused World.");
    const auto previousTerminate = std::set_terminate([] {
        std::fputs("World shutdown error reporting terminated while allocations were rejected\n", stderr);
        std::_Exit(73);
    });
    Rejections = 0; RejectAllocation = true;
    // A past absolute deadline is rejected before any Quiesce allocation.
    const auto failed = startup.ShutdownWorlds(state, 1);
    RejectAllocation = false; std::set_terminate(previousTerminate);
    const auto rejections = Rejections;
    const bool original = !failed && failed.GetError().Code() == "world.destroy_quiesce_busy" &&
        failed.GetError().Message().find("location.wait_permissions") != std::string_view::npos;
    const bool preserved = state.Worlds.size() == 1 && worlds.IsActive(world) && worlds.Get(world)->State == WorldState::Paused;
    const bool retry = bool(startup.Shutdown(state)) && state.Empty() && !worlds.IsActive(world);
    std::cout << "world_shutdown_error original=" << original << " preserved=" << preserved
        << " retry=" << retry << " rejected_allocations=" << rejections << '\n';
    Require(original && preserved && retry && rejections == 0,
        "World shutdown preparation error allocated, changed its cause, or lost the original World.");
}

static void ExerciseStopDuringRunPreparation(bool requestStop) {
    using namespace tye;
    auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(bool(made), "Run preparation Stop budget failed.");
    auto budget = std::move(made).Value();
    bool rejected = false, worldKept = false, admissionKept = false, runResult = false;
    {
        EventLog events;
        ResourceManager resources(events, budget.get());
        ModuleManager modules(events, budget.get()); modules.BindResourceManager(resources);
        WorldManager worlds(events);
        Executor executor; Scheduler scheduler(executor, events);
        RuntimeControl runtime(resources, modules, worlds, scheduler, events, {}, budget.get());
        Require(scheduler.RegisterRootSystemHost(worlds.GetStaticSystemHost()) &&
            scheduler.RegisterScopeProvider(worlds.ScopeProvider()) &&
            worlds.BindSchedulerTopology(scheduler.TopologyCallbacks()), "Run preparation Stop root failed.");
        RuntimeAssemblyPlan plan;
        RuntimeWorldPlan world; world.Key = "run-preparation"; world.Name = "Run Preparation";
        world.StartActive = true; plan.Worlds.push_back(std::move(world));
        Require(bool(runtime.Start(plan)) && BindBoundary(scheduler, runtime), "Run preparation Stop startup failed.");
        struct Probe final {
            RuntimeControl* Runtime; Scheduler* Scheduling; WorldManager* Worlds; BudgetLedger* Budget;
            WorldHandle World; bool RequestStop; bool Rejected = false, WorldKept = false, AdmissionKept = false;
        } probe{&runtime, &scheduler, &worlds, budget.get(), runtime.FindWorldByKey("run-preparation"), requestStop};
        auto run = scheduler.Run(1, {&probe, [](void* context) noexcept {
            auto& state = *static_cast<Probe*>(context);
            if (state.RequestStop) state.Scheduling->RequestStop();
            const auto stopped = state.Runtime->Stop();
            state.Rejected = !stopped && stopped.GetError().Code() == "runtime.stop_scheduler_running";
            state.WorldKept = state.Worlds->IsActive(state.World) &&
                state.Runtime->Snapshot().State == RuntimeControlState::Running;
            state.AdmissionKept = state.Budget->OrdinaryAdmissionOpen();
            return state.RequestStop;
        }});
        rejected = probe.Rejected; worldKept = probe.WorldKept; admissionKept = probe.AdmissionKept;
        runResult = requestStop ? (run && run.Value().Epochs == 0) :
            (!run && run.GetError().Code() == "scheduler.epoch_preparation_failed");
        auto stopped = runtime.Stop(); const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (!stopped && std::chrono::steady_clock::now() < limit) { std::this_thread::yield(); stopped = runtime.Stop(); }
        Require(stopped && runtime.Stop() && runtime.Snapshot().State == RuntimeControlState::Stopped,
            "Run preparation Stop did not release its original admission on return.");
    }
    const auto final = budget->Snapshot().Global;
    std::cout << "stop_during_run_preparation request_stop=" << requestStop << " rejected=" << rejected
        << " world_kept=" << worldKept << " admission_kept=" << admissionKept << " run_result=" << runResult
        << " final_bytes=" << final.ChargedBytes << '\n';
    Require(rejected && worldKept && admissionKept && runResult && final.ChargedBytes == 0 && final.ReservedBytes == 0,
        "Stop retired runtime owners before Scheduler::Run preparation returned.");
}

static void ExerciseEmptyQuiesce() {
    using namespace tye;
    EventLog events;
    Executor executor;
    Scheduler scheduler(executor, events);
    const ModuleGenerationOwner owner{{701, 1}, 3};
    const auto scope = MakeStaticAsyncScopeIdentity(owner);
    bool escaped = false, rejected = false;
    Rejections = 0;
    RejectAllocation = true;
    try {
        auto prepared = scheduler.PrepareAsyncQuiesce(owner, scope, AsyncCancelReason::Quiesce);
        rejected = !prepared && prepared.GetError().Code() == "async.quiesce_transaction_allocation_failed";
    } catch (const std::bad_alloc&) { escaped = true; }
    RejectAllocation = false;
    const auto rejections = Rejections;
    auto abort = scheduler.PrepareAsyncQuiesce(owner, scope, AsyncCancelReason::Quiesce);
    Require(abort && abort.Value()->Owner == owner && abort.Value()->World == scope &&
        abort.Value()->Phase.load() == AsyncQuiesceTransactionPhase::Prepared &&
        scheduler.AbortAsyncQuiesce(abort.Value()) &&
        abort.Value()->Phase.load() == AsyncQuiesceTransactionPhase::Aborted &&
        !scheduler.AbortAsyncQuiesce(abort.Value()), "Empty Quiesce Abort/repeat or identity failed.");
    auto commit = scheduler.PrepareAsyncQuiesce(owner, scope, AsyncCancelReason::Quiesce);
    Require(bool(commit), "Empty Quiesce retry failed.");
    auto committed = scheduler.CommitAsyncQuiesce(commit.Value());
    Require(committed && committed.Value().AdmissionClosed && committed.Value().BlockerCount == 0 &&
        commit.Value()->Phase.load() == AsyncQuiesceTransactionPhase::Retired &&
        !scheduler.CommitAsyncQuiesce(commit.Value()) && !scheduler.AbortAsyncQuiesce(commit.Value()),
        "Empty Quiesce Commit/repeat or terminal rejection failed.");
    std::cout << "empty_quiesce escaped=" << escaped << " original_error=" << rejected
        << " rejected_allocations=" << rejections << " retry_abort=1 retry_commit=1 identities_preserved=1\n";
    Require(!escaped && rejected && rejections == 1, "Empty Quiesce allocation escaped its preparation recovery.");
}

static void ExercisePreparationSnapshot() {
    using namespace tye;
    auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(bool(made), "Preparation snapshot ledger failed.");
    auto budget = std::move(made).Value();
    unsigned rejections = 0;
    {
        EventLog events;
        ResourceManager resources(events, budget.get());
        ModuleManager modules(events, budget.get()); modules.BindResourceManager(resources);
        WorldManager worlds(events);
        Executor executor; Scheduler scheduler(executor, events);
        RuntimeControl runtime(resources, modules, worlds, scheduler, events, {}, budget.get());
        Require(scheduler.RegisterRootSystemHost(worlds.GetStaticSystemHost()) &&
            scheduler.RegisterScopeProvider(worlds.ScopeProvider()) &&
            worlds.BindSchedulerTopology(scheduler.TopologyCallbacks()), "Preparation snapshot root failed.");
        RuntimeAssemblyPlan plan;
        for (unsigned index = 0; index != 3; ++index) {
            RuntimeWorldPlan world;
            world.Key = "prepare-" + std::to_string(index); world.Name = world.Key;
            world.Validation = ValidationMode::Debug; world.StartActive = true;
            plan.Worlds.push_back(std::move(world));
        }
        Require(bool(runtime.Start(plan)) && BindBoundary(scheduler, runtime), "Preparation snapshot startup failed.");
        std::array<WorldHandle, 3> targets;
        std::array<RuntimeChangeTicket, 3> tickets;
        for (unsigned index = 0; index != tickets.size(); ++index) {
            targets[index] = runtime.FindWorldByKey("prepare-" + std::to_string(index));
            auto request = runtime.SetValidationMode(targets[index], ValidationMode::Safe,
                {RuntimeRequestPriority::Interactive, false, index == 1});
            Require(bool(request), "Preparation snapshot request failed.");
            tickets[index] = request.Value();
        }
        std::cout << "prepare_snapshot accepted=3 direct_and_deferred=1\n" << std::flush;
        Rejections = 0;
        const auto previousTerminate = std::set_terminate([] {
            std::fputs("prepare snapshot recovery terminated while allocations were rejected\n", stderr);
            std::_Exit(73);
        });
        runtime_control_test::SetPrepareSnapshotHook(&ObservePreparationSnapshot);
        static_cast<void>(runtime.PrepareForEpoch());
        std::set_terminate(previousTerminate);
        RejectAllocation = false;
        runtime_control_test::SetPrepareSnapshotHook(nullptr);
        rejections = Rejections;
        for (unsigned index = 0; index != tickets.size(); ++index) {
            const auto status = runtime.Query(tickets[index]);
            Require(status.State == RuntimeChangeState::Failed && status.Failure &&
                status.Failure->Code() == "runtime.epoch_change_exception" &&
                worlds.GetValidationMode(targets[index]) == ValidationMode::Debug,
                "Preparation snapshot recovery lost a public request or changed the original World.");
        }
        Require(runtime.Snapshot().PendingChanges == 0, "Preparation snapshot left a logically pending request.");
        Require(runtime.PrepareForEpoch().ErrorCode == 0, "Preparation snapshot original cleanup failed.");
        for (unsigned index = 0; index != tickets.size(); ++index) {
            auto retry = runtime.SetValidationMode(targets[index], ValidationMode::Safe);
            Require(bool(retry) && bool(runtime.Cancel(retry.Value())), "Preparation snapshot original retry/Cancel failed.");
            Require(runtime.Query(tickets[index]).State == RuntimeChangeState::Failed,
                "Preparation snapshot retry rewrote the original terminal request.");
        }
        auto stopped = runtime.Stop(); const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (!stopped && std::chrono::steady_clock::now() < limit) { std::this_thread::yield(); stopped = runtime.Stop(); }
        Require(bool(stopped), "Preparation snapshot original Stop failed.");
    }
    const auto finalBytes = budget->Snapshot().Global.ChargedBytes;
    std::cout << "prepare_snapshot recovered=3 original_worlds=1 retry_cancel=3 rejected_allocations="
        << rejections << " final_bytes=" << finalBytes << '\n';
    Require(rejections == 1 && finalBytes == 0, "Preparation snapshot recovery allocated or failed to refund.");
}

thread_local const void* FaultHostMutex = nullptr;
thread_local const void* ObserveHostMutex = nullptr;
thread_local std::latch* HostMutexEntered = nullptr;
thread_local unsigned HostMutexCalls = 0;
thread_local bool ArmHostBindRelock = false;
thread_local const void* HostBindRelockMutex = nullptr;
static void InjectHostMutexFailure(const void* mutex, bool tryOnly) {
    if (mutex == ObserveHostMutex && HostMutexEntered) {
        HostMutexEntered->count_down(); HostMutexEntered = nullptr;
    }
    if (mutex == FaultHostMutex) {
        ++HostMutexCalls; FaultHostMutex = nullptr;
        std::fprintf(stderr, "original SystemHost mutex probe calls=%u try=%u\n", HostMutexCalls, unsigned(tryOnly));
        throw std::system_error(std::make_error_code(std::errc::io_error), "test original SystemHost mutex failure");
    }
}
struct HostMutexCommand final {
    std::atomic<unsigned>* Runs;
    explicit HostMutexCommand(std::atomic<unsigned>* runs) : Runs(runs) {}
    void Bind(tye::CommandBindContext&) {
        if (ArmHostBindRelock) { ArmHostBindRelock = false; FaultHostMutex = HostBindRelockMutex; }
    }
    tye::CommandResult Run(tye::CommandRunContext&) { ++*Runs; return tye::CommandResult::Success(); }
};
static void ExerciseSystemHostMutex(std::string_view route) {
    using namespace tye;
    auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(bool(made), "SystemHost mutex ledger failed.");
    auto budget = std::move(made).Value();
    std::atomic<unsigned> runs{0};
    {
        EventLog events;
        ResourceManager resources(events, budget.get());
        ModuleManager modules(events, budget.get()); modules.BindResourceManager(resources);
        WorldManager worlds(events);
        Executor executor; Scheduler scheduler(executor, events);
        RuntimeControl runtime(resources, modules, worlds, scheduler, events, {}, budget.get());
        auto& root = worlds.GetStaticSystemHost();
        auto update = root.BeginUpdate();
        Require(bool(update.Bind<HostMutexCommand>({.Name = "SystemHost mutex command"}, &runs)) && bool(update.Commit()),
            "SystemHost mutex original command registration failed.");
        Require(scheduler.RegisterRootSystemHost(root) && scheduler.RegisterScopeProvider(worlds.ScopeProvider()) &&
            worlds.BindSchedulerTopology(scheduler.TopologyCallbacks()), "SystemHost mutex root failed.");
        RuntimeAssemblyPlan plan;
        RuntimeWorldPlan world; world.Key = "host-mutex"; world.Name = "Host Mutex"; world.StartActive = true;
        plan.Worlds.push_back(std::move(world));
        Require(bool(runtime.Start(plan)) && BindBoundary(scheduler, runtime), "SystemHost mutex real startup failed.");
        Require(scheduler.DiagnosticSnapshot(true).Complete, "SystemHost mutex baseline unavailable.");
        const auto command = system_host_test::Access::Plan(root)->Commands.front();
        auto& stateMutex = system_host_test::Access::StateMutex(root);
        system_host_test::SetMutexHook(&InjectHostMutexFailure);
        struct Restore {
            ~Restore() {
                system_host_test::SetMutexHook(nullptr);
                FaultHostMutex = nullptr; ObserveHostMutex = nullptr; HostMutexEntered = nullptr;
                ArmHostBindRelock = false; HostBindRelockMutex = nullptr;
            }
        } restore;
        if (route == "recovery") {
            std::latch entered(1);
            std::atomic<bool> release{false}, expired{false};
            std::thread holder([&] {
                std::unique_lock lock(stateMutex); entered.count_down();
                const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
                while (!release && std::chrono::steady_clock::now() < until) std::this_thread::yield();
                expired = !release;
            });
            entered.wait();
            const auto before = std::chrono::steady_clock::now();
            const auto busy = SystemHostDiagnosticInspector::Capture(root, true);
            const auto elapsed = std::chrono::steady_clock::now() - before;
            release = true; holder.join();
            Require(!expired && elapsed < std::chrono::seconds(1) && !busy &&
                busy.GetError().Code() == "diagnostic.system_host_snapshot_busy",
                "SystemHost original try contention waited or changed busy.");
            Require(scheduler.DiagnosticSnapshot(true).Complete, "SystemHost real unlock retry failed.");
            std::latch bindingHeld(1), bindingEntered(1);
            release = false; expired = false;
            std::atomic<bool> captureDone{false}, captureComplete{false};
            std::thread bindingHolder([&] {
                std::unique_lock lock(command->BindingMutex); bindingHeld.count_down();
                const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
                while (!release && std::chrono::steady_clock::now() < until) std::this_thread::yield();
                expired = !release;
            });
            bindingHeld.wait();
            std::thread reader([&] {
                ObserveHostMutex = &command->BindingMutex; HostMutexEntered = &bindingEntered;
                const auto captured = scheduler.DiagnosticSnapshot(true);
                captureComplete = captured.Complete;
                captureDone = true;
            });
            bindingEntered.wait();
            const bool waited = !captureDone;
            release = true; bindingHolder.join(); reader.join();
            Require(waited && !expired && captureComplete, "SystemHost binding snapshot changed original blocking/retry semantics.");
            Rejections = 0; RejectAllocation = true;
            const auto oom = SystemHostDiagnosticInspector::Capture(root, true);
            RejectAllocation = false;
            Require(Rejections != 0 && !oom && oom.GetError().Code() == "diagnostic.system_host_snapshot_failed" &&
                scheduler.DiagnosticSnapshot(true).Complete, "SystemHost ordinary snapshot OOM lost retry.");
            Require(scheduler.Run(1) && runs == 1 && runtime.Stop() && runtime.Stop(), "SystemHost recovery execution/Stop failed.");
        } else {
            Require(route == "diagnostic-state" || route == "diagnostic-binding" || route == "runtime-state" ||
                route == "runtime-binding" || route == "plan" || route == "bind-relock", "Unknown SystemHost mutex route.");
            const bool binding = route == "diagnostic-binding" || route == "runtime-binding";
            HostMutexCalls = 0;
            if (route == "bind-relock") {
                auto next = root.BeginUpdate();
                Require(bool(next.Bind<HostMutexCommand>({.Name = "SystemHost relock command"}, &runs)) && bool(next.Commit()),
                    "SystemHost relock original update failed.");
                HostBindRelockMutex = &system_host_test::Access::Plan(root)->Commands.back()->BindingMutex;
                ArmHostBindRelock = true;
                HostBuildContext context;
                const auto built = root.BuildErased(context);
                Require(HostMutexCalls == 1, "SystemHost probe missed real first Bind return/relock.");
                std::cout << "system_host bind_relock accepted=" << bool(built) << " original_mutex_calls=" << HostMutexCalls << '\n';
            } else {
                FaultHostMutex = binding ? static_cast<const void*>(&command->BindingMutex) : &stateMutex;
                if (route == "plan") static_cast<void>(system_host_test::Access::Plan(root));
                else if (route.starts_with("runtime")) {
                    const auto captured = runtime.SetDiagnosticCaptureMode(HostDiagnosticCaptureMode::Detailed);
                    Require(HostMutexCalls == 1, "SystemHost Runtime probe missed actual mutex.");
                    std::cout << "system_host runtime accepted=" << bool(captured) << " complete="
                        << runtime.ReadDiagnosticSnapshot()->Complete << " original_mutex_calls=" << HostMutexCalls << '\n';
                } else {
                    const auto captured = scheduler.DiagnosticSnapshot(true);
                    Require(HostMutexCalls == 1, "SystemHost diagnostic probe missed actual mutex.");
                    std::cout << "system_host diagnostic complete=" << captured.Complete << " original_mutex_calls=" << HostMutexCalls << '\n';
                }
            }
        }
    }
    if (route == "recovery") {
        Require(budget->Snapshot().Global.ChargedBytes == 0, "SystemHost final charge remained.");
        std::cout << "system_host real_try_busy=1 binding_wait=1 oom=1 retry=1 execution=1 stop=1 final_bytes=0\n";
    }
}

thread_local bool FaultProgressWait = false;
thread_local tye::async_execution_runtime_test::ProgressWaitPhase FaultProgressPhase{};
thread_local unsigned ProgressWaitCalls = 0;
thread_local std::latch* ProgressWaitEntered = nullptr;
static void ObserveProgressWait(const tye::AsyncProgressSignal*, tye::async_execution_runtime_test::ProgressWaitPhase phase) {
    using Phase = tye::async_execution_runtime_test::ProgressWaitPhase;
    if (ProgressWaitEntered && phase == Phase::Wait) {
        ProgressWaitEntered->count_down(); ProgressWaitEntered = nullptr;
    }
    if (FaultProgressWait && phase == FaultProgressPhase) {
        FaultProgressWait = false; ++ProgressWaitCalls;
        std::fprintf(stderr, "original async progress facility probe calls=%u phase=%u\n", ProgressWaitCalls, unsigned(phase));
        throw std::system_error(std::make_error_code(std::errc::io_error), "test original async progress facility failure");
    }
}
static void ExerciseProgressWait(std::string_view route) {
    using namespace tye;
    using Phase = async_execution_runtime_test::ProgressWaitPhase;
    async_execution_runtime_test::SetProgressWaitHook(&ObserveProgressWait);
    struct Restore {
        ~Restore() {
            async_execution_runtime_test::SetProgressWaitHook(nullptr);
            FaultProgressWait = false; ProgressWaitEntered = nullptr;
        }
    } restore;
    if (route == "normal") {
        {
        Executor executor;
        const auto original = executor.AsyncProgressRevision();
        Rejections = 0; RejectAllocation = true;
        const auto before = std::chrono::steady_clock::now();
        executor.WaitForAsyncProgress(original, std::chrono::milliseconds(2));
        const auto elapsed = std::chrono::steady_clock::now() - before;
        RejectAllocation = false;
        Require(Rejections == 0 && elapsed >= std::chrono::milliseconds(1) && elapsed < std::chrono::seconds(1) &&
            executor.AsyncProgressRevision() == original, "Async progress original timeout allocated or changed revision.");
        executor.NotifyAsyncProgress();
        const auto changed = executor.AsyncProgressRevision();
        Rejections = 0; RejectAllocation = true;
        const auto immediate = std::chrono::steady_clock::now();
        executor.WaitForAsyncProgress(original, std::chrono::seconds(1));
        const auto readyElapsed = std::chrono::steady_clock::now() - immediate;
        RejectAllocation = false;
        Require(Rejections == 0 && changed != original && readyElapsed < std::chrono::milliseconds(500),
            "Existing async progress did not return immediately without allocation.");
        std::latch entered(1);
        std::thread notifier([&] { entered.wait(); executor.NotifyAsyncProgress(); });
        ProgressWaitEntered = &entered;
        const auto waitStarted = std::chrono::steady_clock::now();
        executor.WaitForAsyncProgress(changed, std::chrono::milliseconds(50));
        const auto notifiedElapsed = std::chrono::steady_clock::now() - waitStarted;
        notifier.join();
        Require(!ProgressWaitEntered && executor.AsyncProgressRevision() != changed &&
            notifiedElapsed < std::chrono::seconds(1), "Actual async progress wait/notification exceeded its original finite wait.");
        }
        std::cout << "async progress original timeout=1 ready=1 notify=1 zero_allocations=1 executor_scope_returned=1\n";
        return;
    }
    Require(route == "signal-lock" || route == "executor-lock" || route == "executor-wait", "Unknown async progress route.");
    FaultProgressWait = true; ProgressWaitCalls = 0;
    FaultProgressPhase = route == "executor-wait" ? Phase::Wait : Phase::Lock;
    if (route == "signal-lock") {
        AsyncProgressSignal signal;
        signal.WaitFor(signal.Revision(), std::chrono::milliseconds(1));
    } else {
        Executor executor;
        executor.WaitForAsyncProgress(executor.AsyncProgressRevision(), std::chrono::milliseconds(1));
    }
    Require(ProgressWaitCalls == 1, "Async progress probe missed the original signal facility.");
    std::cout << "async progress facility ignored=1 original_calls=" << ProgressWaitCalls << '\n';
}

std::atomic<const void*> FaultTraceMutex{nullptr};
std::atomic<unsigned> TraceMutexCalls{0};
thread_local const void* ObserveTraceMutex = nullptr;
thread_local std::latch* TraceMutexEntered = nullptr;
static void InjectTraceMutexFailure(const void* mutex, bool tryOnly) {
    if (mutex == ObserveTraceMutex && TraceMutexEntered) {
        TraceMutexEntered->count_down(); TraceMutexEntered = nullptr;
    }
    auto expected = mutex;
    if (FaultTraceMutex.compare_exchange_strong(expected, nullptr)) {
        const auto calls = ++TraceMutexCalls;
        std::fprintf(stderr, "original trace mutex probe calls=%u try=%u\n", unsigned(calls), unsigned(tryOnly));
        throw std::system_error(std::make_error_code(std::errc::io_error), "test original trace mutex failure");
    }
}
static void ExerciseTraceMutex(std::string_view route) {
    using namespace tye;
    constexpr std::size_t traceBytes = 1024 * 1024;
    auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(bool(made), "Trace mutex ledger failed.");
    auto budget = std::move(made).Value();
    std::atomic<unsigned> runs{0};
    {
        EventLog events;
        ResourceManager resources(events, budget.get());
        ModuleManager modules(events, budget.get()); modules.BindResourceManager(resources);
        WorldManager worlds(events);
        Executor executor; Scheduler scheduler(executor, events);
        RuntimeControl runtime(resources, modules, worlds, scheduler, events, {}, budget.get());
        auto& root = worlds.GetStaticSystemHost();
        auto update = root.BeginUpdate();
        Require(bool(update.Bind<HostMutexCommand>({.Name = "Trace mutex command"}, &runs)) && bool(update.Commit()),
            "Trace mutex original command registration failed.");
        Require(scheduler.RegisterRootSystemHost(root) && scheduler.RegisterScopeProvider(worlds.ScopeProvider()) &&
            worlds.BindSchedulerTopology(scheduler.TopologyCallbacks()), "Trace mutex root failed.");
        Require(bool(runtime.ConfigureCompiledDiagnostics(*budget, 512 * 1024)), "Trace real graph metadata setup failed.");
        RuntimeAssemblyPlan plan;
        RuntimeWorldPlan world; world.Key = "trace-mutex"; world.Name = "Trace Mutex"; world.StartActive = true;
        plan.Worlds.push_back(std::move(world));
        Require(bool(runtime.Start(plan)) && BindBoundary(scheduler, runtime) &&
            bool(runtime.StartExecutionTrace(*budget, 128, traceBytes)), "Trace mutex real startup failed.");
        auto original = diagnostic_test::TraceAccess::Session(executor);
        Require(bool(original), "Trace original session missing.");
        const auto readWindow = [&] {
            const auto read = executor.ReadExecutionTrace();
            Require(read && read.Value(), "Trace actual read failed.");
            return read.Value()->Window;
        };
        const auto initialWindow = readWindow();
        diagnostic_test::SetTraceMutexHook(&InjectTraceMutexFailure);
        struct Restore {
            ~Restore() {
                diagnostic_test::SetTraceMutexHook(nullptr); FaultTraceMutex = nullptr;
                ObserveTraceMutex = nullptr; TraceMutexEntered = nullptr;
            }
        } restore;
        if (route == "recovery") {
            const auto initialCharge = budget->Snapshot().Global.ChargedBytes;
            auto invalid = runtime.StartExecutionTrace(*budget, 0, traceBytes);
            Require(!invalid && invalid.GetError().Code() == "diagnostic.trace_capacity" && readWindow() == initialWindow,
                "Trace capacity rejection changed old window.");
            budget->CloseOrdinaryAdmission();
            auto rejected = runtime.StartExecutionTrace(*budget, 128, traceBytes);
            budget->OpenOrdinaryAdmission();
            Require(!rejected && rejected.GetError().Code() == "diagnostic.trace_budget" && readWindow() == initialWindow,
                "Trace budget rejection changed old window.");
            Rejections = 0; RejectAllocation = true;
            const auto oom = runtime.StartExecutionTrace(*budget, 128, traceBytes);
            RejectAllocation = false;
            Require(!oom && oom.GetError().Code() == "diagnostic.trace_budget" && Rejections != 0 &&
                readWindow() == initialWindow && budget->Snapshot().Global.ChargedBytes == initialCharge,
                "Trace real creation OOM changed old window/charge.");
            Require(original->EnterEpoch(), "Trace old admission failed.");
            std::latch held(1), entered(1);
            std::atomic<bool> release{false}, expired{false}, done{false}, accepted{false};
            auto& control = diagnostic_test::TraceAccess::Control(executor);
            std::thread holder([&] {
                std::unique_lock lock(control); held.count_down();
                const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
                while (!release && std::chrono::steady_clock::now() < until) std::this_thread::yield();
                expired = !release;
            });
            held.wait();
            std::thread replace([&] {
                ObserveTraceMutex = &control; TraceMutexEntered = &entered;
                accepted = bool(runtime.StartExecutionTrace(*budget, 128, traceBytes)); done = true;
            });
            entered.wait(); const bool waited = !done;
            release = true; holder.join(); replace.join(); original->LeaveEpoch();
            Require(waited && accepted && !expired && readWindow() != initialWindow, "Trace original control wait/replacement changed.");
            auto captured = original->Snapshot();
            Require(captured && captured.Value()->Closed && captured.Value()->Interrupted &&
                captured.Value()->EpochHolders == 0, "Trace replacement lost old physical tail/closed identity.");
            auto lastReader = std::move(captured).Value();
            const auto withOld = budget->Snapshot().Global.ChargedBytes;
            original.reset();
            Require(budget->Snapshot().Global.ChargedBytes == withOld, "Trace refunded before last snapshot reader.");
            lastReader.reset();
            Require(budget->Snapshot().Global.ChargedBytes + traceBytes == withOld, "Trace last reader did not refund original pool.");
            auto session = diagnostic_test::TraceAccess::Session(executor);
            release = false; expired = false;
            std::latch graphHeld(1);
            std::thread graphHolder([&] {
                std::unique_lock lock(diagnostic_test::TraceAccess::Graph(*session)); graphHeld.count_down();
                const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
                while (!release && std::chrono::steady_clock::now() < until) std::this_thread::yield();
                expired = !release;
            });
            graphHeld.wait();
            const auto before = std::chrono::steady_clock::now();
            const auto ran = scheduler.Run(1);
            const auto elapsed = std::chrono::steady_clock::now() - before;
            release = true; graphHolder.join();
            const auto busy = session->Snapshot();
            Require(ran && runs == 1 && !expired && elapsed < std::chrono::seconds(1) && busy &&
                !busy.Value()->MetadataComplete && bool(runtime.StopExecutionTrace()), "Trace graph try contention waited or stopped business.");
            Require(bool(runtime.StartExecutionTrace(*budget, 128, traceBytes)) && scheduler.Run(1) && runs == 2 &&
                bool(runtime.StopExecutionTrace()), "Trace real retry/execution failed.");
            const auto complete = executor.ReadExecutionTrace();
            Require(complete && complete.Value()->Complete && complete.Value()->Window != initialWindow,
                "Trace fresh window did not recover complete evidence.");
            Require(runtime.Stop() && runtime.Stop(), "Trace recovery Stop failed.");
        } else {
            Require(route == "start" || route == "adapter" || route == "stop" || route == "graph", "Unknown trace mutex route.");
            FaultTraceMutex = route == "graph" ? static_cast<const void*>(&diagnostic_test::TraceAccess::Graph(*original))
                : &diagnostic_test::TraceAccess::Control(executor);
            TraceMutexCalls = 0;
            if (route == "start") static_cast<void>(runtime.StartExecutionTrace(*budget, 128, traceBytes));
            else if (route == "stop") static_cast<void>(runtime.StopExecutionTrace());
            else if (route == "graph") static_cast<void>(scheduler.Run(1));
            else {
#if defined(__unix__) || defined(__APPLE__)
                const auto* previous = std::getenv("TYE_TEST_HOST_DAG_EXPORT");
                const std::optional<std::string> saved = previous ? std::optional<std::string>(previous) : std::nullopt;
                struct RestoreEnvironment {
                    const std::optional<std::string>& Saved;
                    ~RestoreEnvironment() { if (Saved) ::setenv("TYE_TEST_HOST_DAG_EXPORT", Saved->c_str(), 1); else ::unsetenv("TYE_TEST_HOST_DAG_EXPORT"); }
                } restoreEnvironment{saved};
                Require(::setenv("TYE_TEST_HOST_DAG_EXPORT", "unused-trace-facility-path", 1) == 0, "Trace adapter environment failed.");
                bootstrap::detail::CompiledGraphExport adapter;
                static_cast<void>(adapter.Start(runtime, *budget));
#endif
            }
            Require(TraceMutexCalls == 1, "Trace probe missed original mutex acquisition.");
        }
    }
    if (route == "recovery") {
        Require(budget->Snapshot().Global.ChargedBytes == 0, "Trace final charge remained.");
        std::cout << "trace capacity_budget_oom=1 control_wait=1 graph_try_busy=1 old_tail=1 reader_refund=1 retry=1 business=2 stop=1 final_bytes=0\n";
    }
}

thread_local const tye::Scheduler* FaultScheduler = nullptr;
thread_local bool FaultSchedulerTry = false;
thread_local unsigned SchedulerMutexCalls = 0;
thread_local const tye::Scheduler* RelockScheduler = nullptr;
thread_local bool SchedulerRelockEntered = false;
static void ArmSchedulerRelockFailure() noexcept {
    SchedulerRelockEntered = true;
    FaultScheduler = RelockScheduler;
    FaultSchedulerTry = false;
}
static void InjectSchedulerMutexFailure(const tye::Scheduler* owner, bool tryOnly) {
    if (owner == FaultScheduler && tryOnly == FaultSchedulerTry) {
        ++SchedulerMutexCalls;
        FaultScheduler = nullptr;
        throw std::system_error(std::make_error_code(std::errc::io_error), "test original Scheduler registry mutex failure");
    }
}
static void ExerciseSchedulerRegistry(std::string_view route) {
    using namespace tye;
    auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(bool(made), "Scheduler registry ledger failed.");
    auto budget = std::move(made).Value();
    {
        EventLog events;
        ResourceManager resources(events, budget.get());
        ModuleManager modules(events, budget.get()); modules.BindResourceManager(resources);
        WorldManager worlds(events);
        Executor executor; Scheduler scheduler(executor, events);
        RuntimeControl runtime(resources, modules, worlds, scheduler, events, {}, budget.get());
        Require(scheduler.RegisterRootSystemHost(worlds.GetStaticSystemHost()) &&
            scheduler.RegisterScopeProvider(worlds.ScopeProvider()) &&
            worlds.BindSchedulerTopology(scheduler.TopologyCallbacks()), "Scheduler registry root failed.");
        RuntimeAssemblyPlan plan;
        RuntimeWorldPlan world; world.Key = "registry"; world.Name = "Registry"; world.StartActive = true;
        plan.Worlds.push_back(std::move(world));
        Require(bool(runtime.Start(plan)) && BindBoundary(scheduler, runtime), "Scheduler registry startup failed.");
        const auto original = runtime.ReadDiagnosticSnapshot();
        Require(original && original->Complete, "Scheduler registry baseline unavailable.");
        if (route == "recovery") {
            std::latch entered(1);
            std::atomic<bool> release{false}, expired{false};
            std::thread holder([&] {
                auto held = scheduler_test::ColdStartupAccess::RegistryLock(scheduler);
                entered.count_down();
                const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
                while (!release && std::chrono::steady_clock::now() < until) std::this_thread::yield();
                expired = !release;
            });
            entered.wait();
            const auto before = std::chrono::steady_clock::now();
            const auto busy = scheduler.DiagnosticSnapshot();
            const auto elapsed = std::chrono::steady_clock::now() - before;
            release = true; holder.join();
            Require(!expired && elapsed < std::chrono::seconds(1) && !busy.Complete && busy.Failure &&
                busy.Failure->Code() == "diagnostic.scheduler_snapshot_busy", "Scheduler registry contention waited or changed busy.");
            Require(scheduler.DiagnosticSnapshot().Complete, "Scheduler registry did not recover after real unlock.");
            Rejections = 0; RejectAllocation = true;
            const auto oom = scheduler.DiagnosticSnapshot();
            RejectAllocation = false;
            Require(Rejections != 0 && !oom.Complete && oom.Failure &&
                oom.Failure->Code() == "diagnostic.scheduler_snapshot_failed" && scheduler.DiagnosticSnapshot().Complete,
                "Scheduler registry OOM lost ordinary incomplete/retry behavior.");
            Rejections = 0; RejectAllocation = true;
            const auto worldOom = worlds.DiagnosticSnapshot();
            RejectAllocation = false;
            const auto worldRetry = worlds.DiagnosticSnapshot();
            Require(Rejections != 0 && !worldOom.Complete && worldOom.Worlds.empty() &&
                worldOom.StaticBindings.empty() && worldOom.LauncherBindings.empty() &&
                worldRetry.Complete && worldRetry.Worlds.size() == 1 &&
                worldRetry.Worlds.front().Handle == runtime.FindWorldByKey("registry"),
                "World diagnostic OOM kept partial data or lost original retry.");
            Require(runtime.Stop() && runtime.Stop(), "Scheduler registry recovery Stop failed.");
        } else {
            Require(route == "diagnostic" || route == "runtime" || route == "snapshot" || route == "relock", "Unknown Scheduler registry route.");
            FaultScheduler = route == "relock" ? nullptr : &scheduler;
            FaultSchedulerTry = route != "snapshot"; SchedulerMutexCalls = 0;
            scheduler_test::SetRegistryMutexHook(&InjectSchedulerMutexFailure);
            struct Restore {
                ~Restore() {
                    scheduler_test::SetPublicationPreparingHook(nullptr);
                    scheduler_test::SetRegistryMutexHook(nullptr);
                    FaultScheduler = nullptr; RelockScheduler = nullptr;
                }
            } restore;
            if (route == "relock") {
                RelockScheduler = &scheduler; SchedulerRelockEntered = false;
                scheduler_test::SetPublicationPreparingHook(&ArmSchedulerRelockFailure);
                const auto request = runtime.SetValidationMode(runtime.FindWorldByKey("registry"), ValidationMode::Safe);
                Require(bool(request), "Scheduler registry relock request failed.");
                const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
                while (!SchedulerRelockEntered && std::chrono::steady_clock::now() < until) {
                    static_cast<void>(runtime.PrepareForEpoch());
                    std::this_thread::yield();
                }
                scheduler_test::SetPublicationPreparingHook(nullptr);
                Require(SchedulerRelockEntered && SchedulerMutexCalls == 1,
                    "Scheduler relock probe missed actual QueuePublication callback return.");
                const auto status = runtime.Query(request.Value());
                std::cout << "scheduler publication relock state=" << static_cast<unsigned>(status.State)
                    << " original_registry_locks=" << SchedulerMutexCalls << '\n';
            } else if (route == "snapshot") static_cast<void>(scheduler.Snapshot());
            else if (route == "diagnostic") {
                const auto captured = scheduler.DiagnosticSnapshot();
                Require(SchedulerMutexCalls == 1, "Scheduler registry probe missed actual try acquisition.");
                std::cout << "scheduler diagnostic complete=" << captured.Complete << " code="
                    << (captured.Failure ? captured.Failure->Code() : std::string_view{})
                    << " original_registry_locks=" << SchedulerMutexCalls << '\n';
            } else {
                const auto captured = runtime.SetDiagnosticCaptureMode(HostDiagnosticCaptureMode::Essential);
                Require(SchedulerMutexCalls == 1, "Runtime probe missed Scheduler registry acquisition.");
                std::cout << "scheduler runtime accepted=" << bool(captured)
                    << " complete=" << runtime.ReadDiagnosticSnapshot()->Complete
                    << " original_registry_locks=" << SchedulerMutexCalls << '\n';
            }
        }
    }
    if (route == "recovery") {
        Require(budget->Snapshot().Global.ChargedBytes == 0, "Scheduler recovery final charge remained.");
        std::cout << "scheduler registry real busy=1 oom=1 world_oom=1 retry=1 stop=1 final_bytes=0\n";
    }
}

thread_local bool FaultModule = false;
thread_local tye::module_manager_test::ModuleMutex FaultModuleKind{};
thread_local unsigned ModuleMutexCalls = 0, ModuleMutexFailureAt = 1;
static void InjectModuleMutexFailure(tye::module_manager_test::ModuleMutex kind, const void*, bool tryOnly) {
    if (FaultModule && !tryOnly && kind == FaultModuleKind && ++ModuleMutexCalls == ModuleMutexFailureAt)
        throw std::system_error(std::make_error_code(std::errc::io_error), "test original Module mutex failure");
}
static void ExerciseModuleMutex(std::string_view route, const char* fixture) {
    using namespace tye;
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / ("tye-module-mutex-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    Require(fs::create_directory(root), "Module mutex isolated root failed.");
    struct Cleanup { fs::path Root; ~Cleanup() { std::error_code error; fs::remove_all(Root, error); } } cleanup{root};
    auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(bool(made), "Module mutex ledger failed.");
    auto budget = std::move(made).Value();
    {
        EventLog events;
        ResourceManager resources(events, budget.get());
        ModuleManager modules(events, budget.get()); modules.BindResourceManager(resources);
        auto loaded = modules.LoadDefinitions(ModuleLoadRequest{.ShadowDirectory = root / "shadow",
            .InterfaceId = abi::RuntimeModuleInterfaceId, .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
            .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor), .WatchSource = false,
            .ManifestPath = std::string(fixture) + ".manifest.json"});
        Require(bool(loaded), "Module mutex real fixture load failed.");
        const auto original = modules.DiagnosticSnapshot();
        Require(original.Complete && original.Modules.size() == 1, "Module mutex diagnostic baseline failed.");
        if (route == "allocation") {
            Rejections = 0; RejectAllocation = true;
            const auto rejected = modules.DiagnosticSnapshot();
            RejectAllocation = false;
            Require(!rejected.Complete && Rejections != 0 && modules.DiagnosticSnapshot().Complete,
                "Module diagnostic OOM lost ordinary incomplete/retry semantics.");
            Require(bool(modules.ShutdownModuleAtEpochBoundary(loaded.Value())), "Module diagnostic OOM ordinary shutdown failed.");
        } else {
            Require(route == "cleanup" || route == "preferred" || route == "resident" || route == "query",
                "Unknown Module mutex route.");
            FaultModuleKind = route == "cleanup" ? module_manager_test::ModuleMutex::CleanupRegistry
                : module_manager_test::ModuleMutex::Lifecycle;
            ModuleMutexCalls = 0; ModuleMutexFailureAt = route == "resident" ? 2 : 1;
            FaultModule = true;
            module_manager_test::SetModuleMutexHook(&InjectModuleMutexFailure);
            struct Restore {
                ~Restore() { module_manager_test::SetModuleMutexHook(nullptr); FaultModule = false; }
            } restore;
            if (route == "query") static_cast<void>(modules.GetPreferredGeneration(loaded.Value()));
            else {
                const auto captured = modules.DiagnosticSnapshot();
                Require(ModuleMutexCalls == ModuleMutexFailureAt, "Module fault missed selected original acquisition.");
                std::cout << "module " << route << " complete=" << captured.Complete
                    << " original_mutex_locks=" << ModuleMutexCalls << '\n';
            }
        }
    }
    if (route == "allocation") {
        Require(budget->Snapshot().Global.ChargedBytes == 0, "Module diagnostic OOM final charge remained.");
        std::cout << "module diagnostic actual OOM: incomplete=1 retry=1 unload=1 final_bytes=0\n";
    }
}

thread_local const tye::PublicationVisibilityGate* FaultVisibilityGate = nullptr;
thread_local bool FaultVisibilityTry = false;
thread_local unsigned VisibilityLockCalls = 0, VisibilityFailureAt = 1;
static void InjectVisibilityFailure(const tye::PublicationVisibilityGate* gate, bool tryOnly) {
    if (gate == FaultVisibilityGate && tryOnly == FaultVisibilityTry && ++VisibilityLockCalls == VisibilityFailureAt)
        throw std::system_error(std::make_error_code(std::errc::io_error), "test original publication visibility mutex failure");
}
static void ExerciseVisibilityGate(std::string_view route) {
    using namespace tye;
    auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(bool(made), "Visibility gate ledger failed.");
    auto budget = std::move(made).Value();
    {
        EventLog events;
        ResourceManager resources(events, budget.get());
        ModuleManager modules(events, budget.get()); modules.BindResourceManager(resources);
        WorldManager worlds(events);
        Executor executor; Scheduler scheduler(executor, events);
        RuntimeControl runtime(resources, modules, worlds, scheduler, events, {}, budget.get());
        Require(scheduler.RegisterRootSystemHost(worlds.GetStaticSystemHost()) &&
            scheduler.RegisterScopeProvider(worlds.ScopeProvider()) &&
            worlds.BindSchedulerTopology(scheduler.TopologyCallbacks()), "Visibility gate root failed.");
        RuntimeAssemblyPlan plan;
        RuntimeWorldPlan world; world.Key = "visibility"; world.Name = "Visibility"; world.StartActive = true;
        plan.Worlds.push_back(std::move(world));
        Require(bool(runtime.Start(plan)) && BindBoundary(scheduler, runtime), "Visibility gate startup failed.");
        const auto original = runtime.ReadDiagnosticSnapshot();
        auto gate = scheduler_test::ColdStartupAccess::Gate(scheduler);
        Require(original && original->Complete && gate, "Visibility gate baseline failed.");
        if (route == "contention") {
            Require(PublicationVisibilityGuard(nullptr).OwnsLock() &&
                PublicationVisibilityGuard(nullptr, std::try_to_lock).OwnsLock(), "Null visibility gate changed.");
            {
                PublicationVisibilityGuard outer(gate), recursive(gate);
                PublicationVisibilityGuard recursiveTry(gate, std::try_to_lock);
                Require(outer.OwnsLock() && recursive.OwnsLock() && recursiveTry.OwnsLock(),
                    "Original recursive visibility gate lost same-thread admission.");
            }
            std::latch entered(1);
            std::atomic<bool> release{false}, expired{false};
            std::thread holder([&] {
                PublicationVisibilityGuard held(gate);
                entered.count_down();
                const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
                while (!release && std::chrono::steady_clock::now() < until) std::this_thread::yield();
                expired = !release;
            });
            entered.wait();
            const auto before = std::chrono::steady_clock::now();
            PublicationVisibilityGuard busy(gate, std::try_to_lock);
            const auto elapsed = std::chrono::steady_clock::now() - before;
            release = true; holder.join();
            Require(!busy.OwnsLock() && !expired && elapsed < std::chrono::seconds(1),
                "Visibility try-lock waited or admitted a competing owner.");
            Require(runtime.SetDiagnosticCaptureMode(HostDiagnosticCaptureMode::Essential) &&
                runtime.ReadDiagnosticSnapshot()->Complete, "Visibility snapshot did not recover after real unlock.");
            Require(runtime.Stop() && runtime.Stop(), "Visibility contention Stop/retry failed.");
        } else {
            Require(route == "runtime" || route == "scheduler" || route == "module" || route == "world" || route == "try",
                "Unknown visibility facility route.");
            FaultVisibilityGate = gate.get(); FaultVisibilityTry = route == "try";
            VisibilityLockCalls = 0;
            VisibilityFailureAt = route == "scheduler" ? 2 : route == "module" ? 3 : route == "world" ? 4 : 1;
            publication_visibility_test::SetLockHook(&InjectVisibilityFailure);
            struct Restore {
                ~Restore() { publication_visibility_test::SetLockHook(nullptr); FaultVisibilityGate = nullptr; }
            } restore;
            if (route == "try") { PublicationVisibilityGuard attempted(gate, std::try_to_lock); }
            else {
                const auto captured = runtime.SetDiagnosticCaptureMode(HostDiagnosticCaptureMode::Essential);
                Require(VisibilityLockCalls == VisibilityFailureAt, "Visibility probe did not reach the selected nested original gate.");
                std::cout << "visibility " << route << " accepted=" << bool(captured) << " code="
                    << (captured ? std::string_view{} : captured.GetError().Code())
                    << " old_snapshot=" << (runtime.ReadDiagnosticSnapshot() == original)
                    << " original_gate_locks=" << VisibilityLockCalls << '\n';
            }
        }
    }
    if (route == "contention") {
        Require(budget->Snapshot().Global.ChargedBytes == 0, "Visibility contention final charge remained.");
        std::cout << "visibility real gate: recursive=1 try_busy=1 retry=1 stop=1 final_bytes=0\n";
    }
}

struct ProviderWaitFixture {
    std::binary_semaphore Entered{0}, Continue{0};
    std::atomic<bool> EnteredOnce{false}, Opened{false}, TimedOut{false};
    unsigned Waits = 0;
    bool Fatal = false;
    void Open() noexcept { if (!Opened.exchange(true)) Continue.release(); }
};
thread_local ProviderWaitFixture* ProviderWaitWorker = nullptr;
thread_local ProviderWaitFixture* ProviderWaitMain = nullptr;
static void HoldOriginalProviderCall(tye::resource_manager_test::RegistryPhase phase) noexcept {
    auto* state = ProviderWaitWorker;
    if (!state || phase != tye::resource_manager_test::RegistryPhase::ResourceHostClaimed ||
        state->EnteredOnce.exchange(true)) return;
    state->Entered.release();
    if (!state->Continue.try_acquire_for(std::chrono::seconds(5))) state->TimedOut = true;
}
static void ObserveOriginalProviderWait(const void*) {
    auto* state = ProviderWaitMain;
    if (!state) return;
    ++state->Waits;
    if (state->Fatal) throw std::system_error(std::make_error_code(std::errc::io_error), "test original provider wait failure");
    state->Open();
}
static void ExerciseProviderShutdownWait(bool fatal) {
    using namespace tye;
    auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(bool(made), "Provider wait actual ledger failed.");
    auto budget = std::move(made).Value();
    bool escaped = false;
    {
        EventLog events;
        ResourceManager resources(events, budget.get());
        auto created = resources.CreateResourceHostApi({{905,1},1});
        Require(bool(created), "Provider wait actual Host route failed.");
        auto binding = std::move(created).Value();
        ProviderWaitFixture fixture; fixture.Fatal = fatal;
        bool allocated = false;
        resource_manager_test::SetRegistryHook(&HoldOriginalProviderCall);
        resource_manager_test::SetResourceProviderWaitHook(&ObserveOriginalProviderWait);
        ProviderWaitMain = &fixture;
        std::thread worker([&] {
            ProviderWaitWorker = &fixture;
            abi::ResourceIdentity identity{}; abi::ModuleError error{};
            allocated = binding.Api.Allocate(binding.Api.Context, MakeTypeId("test.resource.provider_wait"), &identity, &error) != 0;
            ProviderWaitWorker = nullptr;
        });
        struct Restore {
            ProviderWaitFixture& Fixture;
            std::thread& Worker;
            ~Restore() {
                resource_manager_test::SetResourceProviderWaitHook(nullptr);
                Fixture.Open();
                if (Worker.joinable()) Worker.join();
                resource_manager_test::SetRegistryHook(nullptr);
                ProviderWaitMain = nullptr;
            }
        } restore{fixture, worker};
        Require(fixture.Entered.try_acquire_for(std::chrono::seconds(2)), "Provider wait missed the actual Host claim.");
        try {
            const auto shutdown = resources.PrepareHostShutdown(std::chrono::steady_clock::now()+std::chrono::seconds(2));
            Require(bool(shutdown), "Provider shutdown did not drain the real Host call.");
        } catch (const std::system_error&) { escaped = true; }
        fixture.Open(); worker.join();
        Require(!fixture.TimedOut && allocated && fixture.Waits == 1, "Provider wait did not cover the actual claim/CV/return.");
        Require(bool(resources.PrepareHostShutdown(std::chrono::steady_clock::now()+std::chrono::seconds(2))),
            "Provider wait did not permit an idempotent drained shutdown.");
    }
    Require(budget->Snapshot().Global.ChargedBytes == 0 && budget->Snapshot().Global.ReservedBytes == 0,
        "Provider wait left original metadata charges after physical cleanup.");
    std::cout << "provider shutdown: escaped=" << escaped << " real_claim=1 waits=1 actual_return=1 final_bytes=0\n";
}

struct ReleaseOwnerInterleave {
    std::binary_semaphore Entered{0}, Continue{0};
    std::atomic<bool> Done{false}, Opened{false}, TimedOut{false};
    unsigned Locks = 0, PauseAt = 2;
    void Open() noexcept { if (!Opened.exchange(true)) Continue.release(); }
};
thread_local ReleaseOwnerInterleave* ReleaseOwnerWorker = nullptr;
static void ObserveReleaseOwnerAcquisition(tye::resource_manager_test::ResourceMutex kind,
    const void*, bool tryOnly) {
    auto* state = ReleaseOwnerWorker;
    if (!state || kind != tye::resource_manager_test::ResourceMutex::Registry || tryOnly) return;
    if (++state->Locks == state->PauseAt) {
        state->Entered.release();
        if (!state->Continue.try_acquire_for(std::chrono::seconds(3))) state->TimedOut = true;
    }
}
static void ExerciseReleaseOwnerInterleave(bool cleanup = false) {
    using namespace tye;
    auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(bool(made), "Release owner actual ledger failed.");
    auto budget = std::move(made).Value();
    bool invalidRelease = false, released = false, committed = false, paused = false;
    unsigned locks = 0;
    {
        EventLog events;
        ResourceManager resources(events, budget.get());
        const ModuleGenerationOwner previous{{906,1},1}, candidate{{906,1},2};
        auto created = resources.CreateResourceHostApi(previous);
        Require(bool(created), "Release owner real Host route failed.");
        auto host = std::move(created).Value();
        const auto type = MakeTypeId("test.resource.release_owner_interleave");
        abi::ResourceIdentity identity{}; abi::ModuleError error{};
        Require(host.Api.Allocate(host.Api.Context, type, &identity, &error), "Release owner actual allocation failed.");
        auto begun = resources.BeginReload(previous, candidate);
        Require(bool(begun), "Release owner real reload failed.");
        auto transaction = std::move(begun).Value();
        Require(bool(transaction->RetainUntyped(type, {identity.Index, identity.Generation})), "Release owner actual retain failed.");
        ReleaseOwnerInterleave state; state.PauseAt = cleanup ? 3 : 2;
        resource_manager_test::SetResourceMutexHook(&ObserveReleaseOwnerAcquisition);
        std::thread worker([&] {
            ReleaseOwnerWorker = &state;
            abi::ModuleError releaseError{};
            released = cleanup ? resources.ReleaseOwnerResources(previous).ReleasedResources != 0
                : host.Api.Release(host.Api.Context, type, identity, &releaseError) != 0;
            ReleaseOwnerWorker = nullptr;
            state.Done.store(true, std::memory_order_release);
        });
        struct Restore {
            ReleaseOwnerInterleave& State; std::thread& Worker;
            ~Restore() { State.Open(); if (Worker.joinable()) Worker.join();
                resource_manager_test::SetResourceMutexHook(nullptr); }
        } restore{state, worker};
        const auto deadline = std::chrono::steady_clock::now()+std::chrono::seconds(2);
        while (!state.Done.load(std::memory_order_acquire)) {
            if (state.Entered.try_acquire_for(std::chrono::milliseconds(1))) { paused = true; break; }
            Require(std::chrono::steady_clock::now() < deadline, "Release owner interleave did not return or reach the original gap.");
        }
        const auto prepared = transaction->Preflight();
        if (prepared) committed = transaction->CommitAtEpochBoundary() == ResourceReloadCommitStatus::Committed;
        state.Open(); worker.join();
        Require(!state.TimedOut, "Release owner controller failed to release the original gate.");
        locks = state.Locks;
        invalidRelease = committed && (released || resources.CountOwnedBy(candidate) != 1);
        Require(released || committed, "Neither real release nor real reload made progress.");
        static_cast<void>(transaction->Rollback());
        Require(resources.ReleaseOwnerResources(candidate).Complete() &&
            resources.ReleaseOwnerResources(previous).Complete(), "Release owner original cleanup remained blocked.");
    }
    Require(!budget->Snapshot().Global.ChargedBytes && !budget->Snapshot().Global.ReservedBytes,
        "Release owner physical cleanup retained fees.");
    std::cout << "release owner: cleanup=" << cleanup << " gap=" << paused << " locks=" << locks << " released=" << released
        << " committed=" << committed << " invalid_release=" << invalidRelease << " final_bytes=0\n";
    Require(!invalidRelease, "An old owner released a resource after reload transferred it to the candidate.");
}

thread_local bool FaultResource = false;
thread_local tye::resource_manager_test::ResourceMutex FaultResourceKind{};
thread_local bool FaultResourceTry = false;
thread_local unsigned ResourceMutexCalls = 0, ResourceMutexFailureAt = 1;
static void InjectResourceMutexFailure(tye::resource_manager_test::ResourceMutex kind,
    const void*, bool tryOnly) {
    if (FaultResource && kind == FaultResourceKind && tryOnly == FaultResourceTry &&
        ++ResourceMutexCalls == ResourceMutexFailureAt)
        throw std::system_error(std::make_error_code(std::errc::io_error), "test original Resource mutex failure");
}
static void ExerciseFatalResourceCleanup(std::string_view route) {
    using namespace tye;
    using Kind = resource_manager_test::ResourceMutex;
    auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(bool(made), "Resource cleanup facility ledger.");
    auto budget=std::move(made).Value();
    EventLog events;
    auto resources=std::make_unique<ResourceManager>(events,budget.get());
    const ModuleGenerationOwner previous{{904,1},1}, candidate{{904,1},2};
    auto provider=resources->BindProvider();
    std::shared_ptr<ResourceReloadHostTransaction> transaction;
    if (route != "retired-cleanup-provider") {
        auto begun=resources->BeginReload(previous,candidate);
        Require(bool(begun), "Resource cleanup facility actual transaction.");
        transaction=std::move(begun).Value();
    }
    if (route=="rollback-relock") {
        auto handle=transaction->AllocateUntyped(MakeTypeId("test.resource.rollback_relock"));
        Require(bool(handle), "Resource cleanup facility actual candidate handle.");
    } else resources.reset();
    FaultResourceKind=route=="rollback-relock" ? Kind::Registry : Kind::Provider;
    FaultResourceTry=false;
    ResourceMutexCalls=0;
    ResourceMutexFailureAt=route=="retired-rollback-provider" ? 4 : 2;
    FaultResource=true;
    resource_manager_test::SetResourceMutexHook(&InjectResourceMutexFailure);
    struct Restore {
        ~Restore() { resource_manager_test::SetResourceMutexHook(nullptr); FaultResource=false; }
    } restore;
    const auto report=route=="retired-cleanup-provider"
        ? provider.CleanupOwner(provider.ContextLifetime.get(),previous) : transaction->Rollback();
    std::cout << route << " complete=" << report.Complete() << " lock_calls=" << ResourceMutexCalls << '\n';
}
static void ExerciseFatalResourceMutex(std::string_view route) {
    if (route=="rollback-relock" || route=="retired-rollback-provider" || route=="retired-cleanup-provider") {
        ExerciseFatalResourceCleanup(route); return;
    }
    using namespace tye;
    using Kind = resource_manager_test::ResourceMutex;
    auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(bool(made), "Resource facility ledger failed.");
    auto budget = std::move(made).Value();
    EventLog events;
    ResourceManager resources(events, budget.get());
    auto begun = resources.BeginReload({{902,1},1}, {{902,1},2});
    Require(bool(begun), "Resource facility real reload metadata preparation failed.");
    auto transaction = std::move(begun).Value();
    auto created = resources.CreateResourceHostApi({{903,1},1});
    Require(bool(created), "Resource facility Host table failed.");
    auto binding = std::move(created).Value();
    const auto original = resources.DiagnosticSnapshot();
    Require(original.Complete && original.CleanupTransactions.size() == 1,
        "Resource facility baseline lacks actual metadata slot.");
    Require(route == "snapshot-provider" || route == "snapshot-metadata" || route == "snapshot-lease" ||
        route == "snapshot-registry" || route == "host-registry" || route == "metadata-allocate" ||
        route == "global-metadata-allocate",
        "Unknown Resource facility route.");
    FaultResourceKind = route == "snapshot-provider" ? Kind::Provider
        : route == "global-metadata-allocate" ? Kind::GlobalMetadata
        : route == "snapshot-metadata" || route == "metadata-allocate" ? Kind::ReloadMetadata
        : route == "snapshot-lease" ? Kind::PayloadLease : Kind::Registry;
    FaultResourceTry = route == "snapshot-lease" || route == "snapshot-registry";
    ResourceMutexCalls = 0;
    ResourceMutexFailureAt = route == "snapshot-registry" ? 2 : 1;
    FaultResource = true;
    resource_manager_test::SetResourceMutexHook(&InjectResourceMutexFailure);
    struct Restore {
        ~Restore() { resource_manager_test::SetResourceMutexHook(nullptr); FaultResource = false; }
    } restore;
    if (route == "host-registry" || route == "global-metadata-allocate") {
        abi::ResourceIdentity identity{}; abi::ModuleError error{};
        const auto accepted = binding.Api.Allocate(binding.Api.Context, MakeTypeId("test.resource.facility"), &identity, &error);
        std::cout << route << " accepted=" << accepted << " code=" << error.Code << " lock_calls=" << ResourceMutexCalls << '\n';
    } else if (route == "metadata-allocate") {
        const auto accepted = resource_manager_test::ProbeReloadMetadataAllocation(*transaction, 64, alignof(std::max_align_t));
        std::cout << route << " accepted=" << accepted << " lock_calls=" << ResourceMutexCalls << '\n';
    } else {
        const auto captured = resources.DiagnosticSnapshot();
        std::cout << route << " complete=" << captured.Complete << " lock_calls=" << ResourceMutexCalls << '\n';
    }
}

static void ExerciseResourceDiagnosticContention() {
    using namespace tye;
    EventLog events;
    auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(bool(made), "Resource contention budget failed.");
    auto budget = std::move(made).Value();
    {
        ResourceManager resources(events, budget.get());
        for (auto target : {resource_manager_test::CodecPublicationMutex::Resource,
                            resource_manager_test::CodecPublicationMutex::PayloadLease}) {
            struct Barrier {
                std::latch Entered{1};
                std::atomic<bool> Release{false}, Acquired{false}, Expired{false};
            } barrier;
            std::thread holder([&] {
                const auto held = resource_manager_test::TryWithCodecPublicationMutex(resources, target,
                    [](void* pointer) noexcept {
                        auto& value = *static_cast<Barrier*>(pointer);
                        value.Acquired = true; value.Entered.count_down();
                        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
                        while (!value.Release && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
                        value.Expired = !value.Release;
                    }, &barrier);
                if (!held) barrier.Entered.count_down();
            });
            barrier.Entered.wait();
            const auto before = std::chrono::steady_clock::now();
            const auto busy = resources.DiagnosticSnapshot();
            const auto elapsed = std::chrono::steady_clock::now() - before;
            barrier.Release = true; holder.join();
            Require(barrier.Acquired && !barrier.Expired && !busy.Complete && elapsed < std::chrono::seconds(1),
                "Resource diagnostic try-lock waited or mislabeled real contention.");
            Require(resources.DiagnosticSnapshot().Complete, "Resource diagnostic did not recover after real unlock.");
        }
    }
    Require(budget->Snapshot().Global.ChargedBytes == 0, "Resource contention final charge remained.");
    std::cout << "resource diagnostic real contention: lease_registry=1 resource_registry=1 retry=1 final_bytes=0\n";
}

thread_local const tye::RuntimeControl* FaultControl = nullptr;
thread_local tye::runtime_control_test::ControlMutex FaultControlMutex{};
thread_local unsigned ControlMutexCalls = 0, ControlMutexFailureAt = 1;
static void InjectControlMutexFailure(const tye::RuntimeControl* owner,
    tye::runtime_control_test::ControlMutex kind) {
    if (owner == FaultControl && kind == FaultControlMutex && ++ControlMutexCalls == ControlMutexFailureAt)
        throw std::system_error(std::make_error_code(std::errc::io_error), "test original RuntimeControl mutex failure");
}
static void ExerciseFatalControlMutex(std::string_view route) {
    using namespace tye;
    using Kind = runtime_control_test::ControlMutex;
    auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(bool(made), "Control mutex facility ledger failed.");
    auto budget = std::move(made).Value();
    EventLog events;
    ResourceManager resources(events, budget.get());
    ModuleManager modules(events, budget.get()); modules.BindResourceManager(resources);
    WorldManager worlds(events);
    Executor executor; Scheduler scheduler(executor, events);
    RuntimeControl runtime(resources, modules, worlds, scheduler, events, {}, budget.get());
    Require(scheduler.RegisterRootSystemHost(worlds.GetStaticSystemHost()) &&
        scheduler.RegisterScopeProvider(worlds.ScopeProvider()) &&
        worlds.BindSchedulerTopology(scheduler.TopologyCallbacks()), "Control mutex facility root failed.");
    RuntimeAssemblyPlan plan;
    RuntimeWorldPlan world; world.Key = "control-mutex"; world.Name = "Control Mutex"; world.StartActive = true;
    plan.Worlds.push_back(std::move(world));
    Require(bool(runtime.Start(plan)) && BindBoundary(scheduler, runtime), "Control mutex facility startup failed.");
    const auto original = runtime.ReadDiagnosticSnapshot();
    Require(original && original->Complete, "Control mutex facility baseline unavailable.");
    Require(route == "capture-state" || route == "capture-watch" || route == "capture-request" ||
        route == "capture-coordinator" || route == "capture-tickets" || route == "snapshot-state",
        "Unknown control mutex facility route.");
    FaultControl = &runtime;
    FaultControlMutex = route == "capture-watch" ? Kind::Watch
        : route == "capture-request" || route == "capture-tickets" ? Kind::Request
        : route == "capture-coordinator" ? Kind::Coordinator : Kind::State;
    ControlMutexCalls = 0; ControlMutexFailureAt = route == "capture-tickets" ? 2 : 1;
    runtime_control_test::SetControlMutexHook(&InjectControlMutexFailure);
    struct Restore {
        ~Restore() { runtime_control_test::SetControlMutexHook(nullptr); FaultControl = nullptr; }
    } restore;
    if (route == "snapshot-state") static_cast<void>(runtime.Snapshot());
    else {
        const auto captured = runtime.SetDiagnosticCaptureMode(HostDiagnosticCaptureMode::Essential);
        std::cout << route << " accepted=" << bool(captured) << " code="
            << (captured ? std::string_view{} : captured.GetError().Code())
            << " old_snapshot=" << (runtime.ReadDiagnosticSnapshot() == original)
            << " lock_calls=" << ControlMutexCalls << '\n';
    }
}

static void ExerciseFatalDiagnosticRead() {
    using namespace tye;
    EventLog events;
    ResourceManager resources(events);
    ModuleManager modules(events); modules.BindResourceManager(resources);
    WorldManager worlds(events);
    Executor executor; Scheduler scheduler(executor, events);
    RuntimeControl runtime(resources, modules, worlds, scheduler, events);
    Require(bool(runtime.ReadDiagnosticSnapshot()), "Runtime facility probe snapshot unavailable.");
    event_log_test::SetLockHook([] {
        throw std::system_error(std::make_error_code(std::errc::io_error), "test Host diagnostic mutex failure");
    });
    struct Restore { ~Restore() { event_log_test::SetLockHook(nullptr); } } restore;
    static_cast<void>(runtime.ReadDiagnosticChanges(1, 1));
}

static void ExerciseDiagnosticSnapshotIdentity() {
    using namespace tye;
    constexpr auto max = std::numeric_limits<std::uint64_t>::max();
    auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(bool(made), "Snapshot identity ledger failed.");
    auto budget = std::move(made).Value();
    std::shared_ptr<const HostDiagnosticSnapshot> retained;
    {
        EventLog events;
        ResourceManager resources(events, budget.get());
        ModuleManager modules(events, budget.get()); modules.BindResourceManager(resources);
        WorldManager worlds(events);
        Executor executor; Scheduler scheduler(executor, events);
        RuntimeControl runtime(resources, modules, worlds, scheduler, events, {}, budget.get());
        Require(scheduler.RegisterRootSystemHost(worlds.GetStaticSystemHost()) &&
            scheduler.RegisterScopeProvider(worlds.ScopeProvider()) &&
            worlds.BindSchedulerTopology(scheduler.TopologyCallbacks()), "Snapshot identity root failed.");
        RuntimeAssemblyPlan plan;
        RuntimeWorldPlan world; world.Key = "snapshot-identity"; world.Name = "Snapshot Identity";
        world.Validation = ValidationMode::Debug; world.StartActive = true;
        plan.Worlds.push_back(std::move(world));
        Require(bool(runtime.Start(plan)) && BindBoundary(scheduler, runtime), "Snapshot identity startup failed.");
        const auto target = runtime.FindWorldByKey("snapshot-identity");
        const auto original = runtime.ReadDiagnosticSnapshot();
        Require(original && original->Revision > 0 && original->Complete, "Original snapshot unavailable.");
        Require(runtime_control_test::SeedNextControlIdentityForTesting(runtime,
            runtime_control_test::ControlIdentity::DiagnosticSnapshot, max - 1), "Snapshot identity seed failed.");
        std::atomic<bool> readerFailed{false};
        std::jthread reader([&](std::stop_token stop) {
            std::uint64_t previous = 0;
            while (!stop.stop_requested()) {
                const auto snapshot = runtime.ReadDiagnosticSnapshot();
                if (!snapshot || snapshot->Revision == 0 || snapshot->Revision < previous) readerFailed = true;
                if (snapshot) previous = snapshot->Revision;
            }
        });
        const auto charged = [&] { return budget->Snapshot().Subsystems[
            BudgetSubsystemIndex(BudgetSubsystem::Diagnostic)].ChargedBytes; };
        const auto beforeFailure = charged();
        Rejections = 0; RejectAllocation = true;
        const auto oom = runtime.SetDiagnosticCaptureMode(HostDiagnosticCaptureMode::Essential);
        RejectAllocation = false;
        Require(!oom && oom.GetError().Code() == "diagnostic.snapshot_capture_failed" && Rejections != 0 &&
            runtime.ReadDiagnosticSnapshot() == original && charged() == beforeFailure,
            "Snapshot OOM changed original snapshot or retained partial charge.");
        budget_ledger_test::SetAdmissionHook([](BudgetSubsystem subsystem) noexcept {
            return subsystem != BudgetSubsystem::Diagnostic;
        });
        const auto denied = runtime.SetDiagnosticCaptureMode(HostDiagnosticCaptureMode::Essential);
        budget_ledger_test::SetAdmissionHook(nullptr);
        Require(!denied && denied.GetError().Code() == "diagnostic.snapshot_capture_failed" &&
            runtime.ReadDiagnosticSnapshot() == original && charged() == beforeFailure,
            "Snapshot budget rejection changed original snapshot or charge.");
        for (const auto expected : {max - 1, max}) {
            Require(bool(runtime.SetDiagnosticCaptureMode(HostDiagnosticCaptureMode::Essential)),
                "Snapshot capture skipped final identity after recoverable failures.");
            retained = runtime.ReadDiagnosticSnapshot();
            Require(retained && retained->Revision == expected && retained->Complete && retained->FailedCaptures == 2,
                "Snapshot identity or recovered failure evidence mismatch.");
            const auto json = FormatHostDiagnosticSnapshotJson(*retained);
            Require(json && json.Value().find("\"revision\":" + std::to_string(expected) + ",") != std::string::npos,
                "Snapshot formatter lost final uint64 revision.");
        }
        const auto stableCharge = charged();
        for (unsigned attempt = 0; attempt < 2; ++attempt) {
            const auto exhausted = runtime.SetDiagnosticCaptureMode(HostDiagnosticCaptureMode::Detailed);
            Require(!exhausted && exhausted.GetError().Code() == "diagnostic.snapshot_capture_failed" &&
                runtime.ReadDiagnosticSnapshot() == retained && charged() == stableCharge,
                "Exhausted snapshot identity replaced last value or leaked storage.");
        }
        Require(!runtime_control_test::SeedNextControlIdentityForTesting(runtime,
            runtime_control_test::ControlIdentity::DiagnosticSnapshot, 1) &&
            !runtime_control_test::SeedNextControlIdentityForTesting(runtime,
                runtime_control_test::ControlIdentity::DiagnosticSnapshot, max), "Exhausted snapshot source reopened.");
        const auto request = runtime.SetValidationMode(target, ValidationMode::Safe);
        Require(request && runtime.Cancel(request.Value()) && worlds.GetValidationMode(target) == ValidationMode::Debug,
            "Snapshot exhaustion changed business request/cancellation or original World.");
        Require(runtime.Stop() && runtime.Stop() && runtime.Snapshot().State == RuntimeControlState::Stopped &&
            runtime.ReadDiagnosticSnapshot() == retained, "Snapshot exhaustion prevented physical Stop/retry.");
        reader.request_stop(); reader.join();
        Require(!readerFailed, "Concurrent snapshot reader observed reused/invalid identity.");
    }
    Require(retained && retained->Revision == max && retained->Complete &&
        budget->Snapshot().Global.ChargedBytes != 0, "Retained snapshot lost its value/budget after owner destruction.");
    const std::weak_ptr<const HostDiagnosticSnapshot> weak = retained;
    retained.reset();
    const auto settled = budget->Snapshot();
    Require(weak.expired() && settled.Global.ChargedBytes == 0 && settled.Global.ReservedBytes == 0,
        "Snapshot budget outlived the value through a weak control block.");
    std::cout << "snapshot identity: max_once=1 failed_capture_preserved=1 business_stop=1 weak_only_refunded=1 final_bytes=0\n";
}

static void ExercisePendingBudgetLifetime(const char* fixture) {
    using namespace tye;
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / ("tye-pending-budget-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    Require(fs::create_directory(root), "Pending budget isolated root failed.");
    struct CleanupRoot { fs::path Root; ~CleanupRoot() { std::error_code error; fs::remove_all(Root, error); } } cleanup{root};
    auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(bool(made), "Pending value budget ledger failed.");
    auto budget = std::move(made).Value();
    PendingBudgetBuffer = nullptr; PendingBudgetLedger = nullptr; PendingBudgetId = 0;
    PendingBufferFreed = false; PendingFreedAtRefund = false; PendingBufferDeletes = 0; PendingBudgetRefunds = 0;
    runtime_control_test::SetPendingBudgetStorageHook(&ObservePendingStorage);
    budget_ledger_test::SetRetirementHook(&ObservePendingRefund);
    struct RestoreHooks {
        ~RestoreHooks() {
            runtime_control_test::SetPendingBudgetStorageHook(nullptr);
            budget_ledger_test::SetRetirementHook(nullptr);
            PendingBudgetBuffer = nullptr;
        }
    } restore;
    {
        EventLog events;
        ResourceManager resources(events, budget.get());
        ModuleManager modules(events, budget.get()); modules.BindResourceManager(resources);
        WorldManager worlds(events);
        Executor executor; Scheduler scheduler(executor, events);
        RuntimeControl runtime(resources, modules, worlds, scheduler, events, {}, budget.get());
        Require(scheduler.RegisterRootSystemHost(worlds.GetStaticSystemHost()) &&
            scheduler.RegisterScopeProvider(worlds.ScopeProvider()) &&
            worlds.BindSchedulerTopology(scheduler.TopologyCallbacks()), "Pending budget root failed.");
        RuntimeAssemblyPlan plan;
        plan.Storage.ModuleShadowRoot = root / "shadow";
        plan.Modules.push_back({std::string(fixture) + ".manifest.json", false});
        RuntimeWorldPlan world; world.Key = "pending-budget"; world.Name = "Pending Budget"; world.StartActive = true;
        plan.Worlds.push_back(std::move(world));
        auto started = runtime.Start(plan);
        Require(started && started.Value().Modules.size() == 1 && BindBoundary(scheduler, runtime), "Pending budget startup failed.");
        const auto target = runtime.FindWorldByKey("pending-budget");
        auto request = runtime.Install(target, started.Value().Modules.front());
        Require(request && PendingBudgetId.load(std::memory_order_acquire) != 0 && PendingBudgetBuffer.load() != nullptr,
            "Pending budget did not observe the actual admitted scope buffer.");
        Require(bool(runtime.Cancel(request.Value())), "Pending budget original cancellation failed.");
        static_cast<void>(runtime.PrepareForEpoch());
        auto stopped = runtime.Stop();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (!stopped && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield(); stopped = runtime.Stop();
        }
        Require(bool(stopped) && scheduler.ClearEpochBoundaryHandler(&runtime), "Pending budget original physical stop failed.");
    }
    const auto settled = budget->Snapshot();
    std::cout << "pending_buffer_deallocations=" << PendingBufferDeletes << " pending_refunds=" << PendingBudgetRefunds
        << " buffer_freed_at_refund=" << PendingFreedAtRefund << " final_bytes="
        << settled.Global.ChargedBytes + settled.Global.ReservedBytes << '\n';
    Require(PendingBufferDeletes == 1 && PendingBudgetRefunds == 1 && PendingFreedAtRefund &&
        settled.Global.ChargedBytes == 0 && settled.Global.ReservedBytes == 0,
        "Pending transaction budget refunded before its original scope buffer deallocation.");
}

static void ExerciseAbiSnapshotAbort() {
    using namespace tye;
    struct Command {
        std::shared_ptr<int> Lifetime;
        explicit Command(std::shared_ptr<int> lifetime) : Lifetime(std::move(lifetime)) {}
        void Bind(CommandBindContext&) {}
        CommandResult Run(CommandRunContext&) { return CommandResult::Success(); }
    };
    struct Source final : SystemHost<SchedulerCommand> {
        CommandRef Original;
        mutable bool Armed = true;
        int FailAfter;
        explicit Source(int failAfter) : SystemHost("SnapshotAbort", ModuleHandle{}), FailAfter(failAfter) {}
        Result<CommandPackage<SchedulerCommand>> BuildCAbiPackage(HostBuildContext& context) const override {
            auto package = SystemHost::BuildCAbiPackage(context);
            if (Armed && package) {
                auto update = const_cast<Source*>(this)->BeginUpdate();
                Require(update.Remove(Original) && update.Commit(), "Retire original Source record after snapshot capture");
                Armed = false;
                SnapshotAllocationsUntilFailure = FailAfter;
            }
            return package;
        }
    };
    for (int failAfter : {0, 1}) {
        Source host(failAfter);
        abi::CAbiCppSystemHostBridge bridge;
        TyeObjectPlanSourceV1 source{}; TyeAbiModuleError error{};
        Require(bridge.Export(host, source, &error), "Snapshot abort Source export");
        std::thread reader;
        struct JoinReader { std::thread& Reader; ~JoinReader() { if (Reader.joinable()) Reader.join(); } } join{reader};
        std::atomic<bool> returned{false};
        bool duringDrop = false;
        unsigned drops = 0;
        auto lifetime = std::shared_ptr<int>(new int(1), [&](int* value) {
            SnapshotAllocationsUntilFailure = -1;
            reader = std::thread([&] {
                TyePlanCommandRegistryViewV1 registry{}; TyeAbiModuleError query{};
                source.Snapshot(source.Header.Context, TYE_PLAN_COMMAND_REGISTRY_SNAPSHOT_VERSION,
                    TYE_PLAN_COMMAND_REGISTRY_VIEW_HASH, reinterpret_cast<TyePlanViewV1*>(&registry), sizeof(registry), &query);
                returned.store(true, std::memory_order_release);
            });
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (!returned.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < deadline)
                std::this_thread::yield();
            duringDrop = returned.load(std::memory_order_acquire); ++drops; delete value;
        });
        auto update = host.BeginUpdate();
        auto command = update.Bind<Command>({.Name = "OneShot"}, lifetime);
        Require(command && update.Commit(), "Snapshot abort original Command");
        host.Original = command.Value(); lifetime.reset(); Rejections = 0;
        TyePlanViewV1 output{}; output.Revision = 791;
        const bool accepted = source.Snapshot(source.Header.Context, 1, TYE_PLAN_VIEW_HASH, &output, sizeof(output), &error) != 0;
        SnapshotAllocationsUntilFailure = -1;
        if (reader.joinable()) reader.join();
        const bool failure = !accepted && std::string_view(error.Code) == "runtime_module.c_abi_system_snapshot_failed";
        std::cout << "abi_snapshot_abort after=" << failAfter << " rejected=" << Rejections
                  << " drops=" << drops << " query_during_drop=" << duringDrop << '\n';
        Require(failure && Rejections == 1 && output.Revision == 791 && drops == 1 && duringDrop,
            "ABI Snapshot preparation cleanup held its mutex or lost the original failure and value");
        TyePlanViewV1 retry{};
        Require(source.Snapshot(source.Header.Context, 1, TYE_PLAN_VIEW_HASH, &retry, sizeof(retry), &error) &&
            retry.CommandCount == 0, "Snapshot abort retry did not use the preserved current Source");
        source.ReleaseSnapshot(source.Header.Context, &retry); bridge.DetachForRetirement();
    }
}

namespace {
thread_local const void* RegistryMutex = nullptr;
thread_local bool CaptureRegistryMutex = false;
thread_local unsigned SkipRegistryMutex = 0;
void ObserveRegistryMutex(const void* mutex, bool tryOnly) {
    if (CaptureRegistryMutex) {
        RegistryMutex = mutex;
        CaptureRegistryMutex = false;
        return;
    }
    if (mutex != RegistryMutex) return;
    if (SkipRegistryMutex) { --SkipRegistryMutex; return; }
    RegistryMutex = nullptr;
    std::fprintf(stderr, "original SDK adapter mutex failed try=%u\n", unsigned(tryOnly));
    throw std::system_error(std::make_error_code(std::errc::io_error), "original SDK adapter mutex failure");
}
struct RegistryObject final {
    static inline unsigned Made = 0, Dropped = 0;
    static inline int FailAfterConstruction = -1;
    RegistryObject() {
        ++Made;
        SnapshotAllocationsUntilFailure = FailAfterConstruction;
    }
    ~RegistryObject() { ++Dropped; }
};

void ExerciseAbiRegistry(std::string_view route) {
    using namespace tye;
    using Registry = abi::CAbiCppObjectHostRegistry<RegistryObject>;
    using Lifetimes = detail::ResourceHostLifetimeRegistry;
    TyeAbiObjectHostContext host{}; host.StructSize = sizeof(host);
    alignas(RegistryObject) std::byte storage[sizeof(RegistryObject)];
    TyeAbiModuleError error{};
    if (route == "recovery") {
        // Reject each actual Add allocation in turn, after bridge construction.
        // This leaves the real C construction rollback and tracking error intact.
        bool accepted = false;
        unsigned failed = 0;
        for (int after = 0; after != 12 && !accepted; ++after) {
            RegistryObject::Made = RegistryObject::Dropped = 0;
            RegistryObject::FailAfterConstruction = after; Rejections = 0;
            accepted = abi::ConstructCAbiObject<RegistryObject, false>(
                nullptr, storage, sizeof(storage), &host, &error) != 0;
            SnapshotAllocationsUntilFailure = -1;
            if (!accepted) {
                ++failed;
                Require(Rejections == 1 && RegistryObject::Made == 1 && RegistryObject::Dropped == 1 &&
                    !Registry::Find(storage) && std::string_view(error.Code) == "runtime_module.host_context_tracking_failed",
                    "C object registration OOM lost rollback, original error or empty registry");
            } else {
                auto* bridge = Registry::Find(storage);
                Require(bridge && RegistryObject::Made == 1 && RegistryObject::Dropped == 0,
                    "C object registration retry failed");
                auto acquired = Lifetimes::Acquire(bridge);
                std::weak_ptr<const void> weak = acquired;
                Require(acquired && acquired.get() == bridge, "C object lifetime did not resolve its original bridge");
                abi::DestroyCAbiObject<RegistryObject>(nullptr, storage);
                Require(!Registry::Find(storage) && !Lifetimes::Acquire(bridge) &&
                    !weak.expired() && RegistryObject::Dropped == 1,
                    "C object retirement lost physical bridge hold or failed to remove original registrations");
                acquired.reset();
                Require(weak.expired(), "C object retirement leaked its bridge");
            }
        }
        RegistryObject::FailAfterConstruction = -1;
        Require(accepted && failed >= 3, "C registration allocator sweep missed its actual preparation allocations");

        auto first = std::make_shared<abi::CAbiCppObjectHostBridge>(host);
        auto duplicate = std::make_shared<abi::CAbiCppObjectHostBridge>(host);
        Require(Registry::Add(storage, first) && !Registry::Add(storage, duplicate) &&
            Registry::Find(storage) == first.get() && !Lifetimes::Acquire(duplicate.get()),
            "Duplicate C object tracking replaced the original or leaked pending resource registration");
        RejectAllocation = true; Rejections = 0;
        auto retired = Registry::Take(storage);
        const auto missing = Registry::Take(storage);
        const auto resourceMissing = Lifetimes::Acquire(first.get());
        RejectAllocation = false;
        Require(retired == first && !missing && !resourceMissing && Rejections == 0,
            "C object retirement allocated or failed to clear the original node");
        // The weak registry never extends a last owner's lifetime.
        auto weakOwner = std::make_shared<int>(1); void* context = weakOwner.get();
        Require(Lifetimes::Register(context, weakOwner), "Resource lifetime original registration failed");
        weakOwner.reset();
        Require(!Lifetimes::Acquire(context) && !Lifetimes::Register(nullptr, {}) &&
            !Lifetimes::Acquire(nullptr), "Resource expired/invalid lifetime behavior changed");
        Lifetimes::Unregister(context); Lifetimes::Unregister(nullptr);
        std::cout << "abi_registry failed_allocations=" << failed
            << " c_rollback=1 retry=1 duplicate=1 allocation_free_retire=1 final_bridge_released=1\n";
        return;
    }

    system_host_test::SetMutexHook(&ObserveRegistryMutex);
    struct Restore final {
        ~Restore() { system_host_test::SetMutexHook(nullptr); RegistryMutex = nullptr; }
    } restore;
    auto lifetime = std::make_shared<int>(1); void* context = lifetime.get();
    if (route == "resource-register" || route == "resource-acquire" || route == "resource-unregister") {
        CaptureRegistryMutex = true;
        Require(Lifetimes::Register(context, lifetime) && RegistryMutex, "Resource mutex observation missed original lock");
        if (route == "resource-register") static_cast<void>(Lifetimes::Register(context, lifetime));
        else if (route == "resource-acquire") static_cast<void>(Lifetimes::Acquire(context));
        else if (route == "resource-unregister") Lifetimes::Unregister(context);
        else Require(false, "Unknown resource mutex route");
    } else if (route.starts_with("object-")) {
        auto bridge = std::make_shared<abi::CAbiCppObjectHostBridge>(host);
        Require(Registry::Add(storage, bridge), "Original object mutex setup failed");
        CaptureRegistryMutex = true;
        Require(Registry::Find(storage) == bridge.get() && RegistryMutex, "Object mutex observation missed original lock");
        if (route == "object-add") {
            alignas(RegistryObject) std::byte other[sizeof(RegistryObject)];
            static_cast<void>(abi::ConstructCAbiObject<RegistryObject, false>(nullptr, other, sizeof(other), &host, &error));
        } else if (route == "object-find") static_cast<void>(Registry::Find(storage));
        else if (route == "object-take" || route == "object-reap") {
            SkipRegistryMutex = route == "object-reap" ? 1 : 0;
            static_cast<void>(Registry::Take(storage));
        } else Require(false, "Unknown object mutex route");
    } else if (route.starts_with("source-")) {
        abi::CAbiCppSystemHostBridge bridge;
        SchedulerSystemHost source("Registry facility Source", ModuleHandle{});
        TyeObjectPlanSourceV1 output{};
        Require(bridge.Export(source, output, &error), "Original Source export failed");
        TyePlanViewV1 snapshot{};
        Require(output.Snapshot(output.Header.Context, 1, TYE_PLAN_VIEW_HASH, &snapshot, sizeof(snapshot), &error),
            "Original Source snapshot failed");
        TyePlanCommandRegistryViewV1 registry{};
        CaptureRegistryMutex = true;
        Require(output.Snapshot(output.Header.Context, TYE_PLAN_COMMAND_REGISTRY_SNAPSHOT_VERSION,
            TYE_PLAN_COMMAND_REGISTRY_VIEW_HASH, reinterpret_cast<TyePlanViewV1*>(&registry), sizeof(registry), &error) &&
            RegistryMutex, "Source mutex observation missed original lock");
        if (route == "source-export") static_cast<void>(bridge.Export(source, output, &error));
        else if (route == "source-snapshot") static_cast<void>(output.Snapshot(
            output.Header.Context, 1, TYE_PLAN_VIEW_HASH, &snapshot, sizeof(snapshot), &error));
        else if (route == "source-release") output.ReleaseSnapshot(output.Header.Context, &snapshot);
        else if (route == "source-detach") bridge.DetachForRetirement();
        else Require(false, "Unknown Source mutex route");
    } else if (route == "resource-mint") {
        abi::CAbiCppObjectHostBridge bridge(host);
        CaptureRegistryMutex = true;
        Require(!bridge.CanReap() && RegistryMutex, "Resource mint mutex observation missed original lock");
        static_cast<void>(bridge.CanReap());
    } else Require(false, "Unknown SDK registry mutex route");
    Require(false, "SDK adapter facility failure was downgraded or missed its original lock");
}
}

namespace {
struct SdkWorkErrorProbe final {
    unsigned Runs = 0, Drops = 0, Returned = 0, Escaped = 0, Allocations = 0;
    tye::Error Original;
    std::optional<tye::AsyncWorkContext> Work;
};
struct SdkWorkErrorCommand final {
    SdkWorkErrorProbe* Probe;
    explicit SdkWorkErrorCommand(SdkWorkErrorProbe* probe) : Probe(probe) {}
    ~SdkWorkErrorCommand() { ++Probe->Drops; }
    void Bind(tye::CommandBindContext&) {}
    tye::CommandResult Run(tye::CommandRunContext& context) {
        using namespace tye;
        ++Probe->Runs;
        // The actual Host route used for a synchronous C++ module callback.
        // Bind the same original Command context through its SDK adapter; do
        // not fabricate a failing query or a copied error-conversion algorithm.
        abi::CAbiCommandContextAccess::BindResourceLoads(context,
            MakeCAbiHostExtensionQuery(TYE_ABI_HOST_SCOPE_COMMAND_RUN, &context, false));
        auto made = context.Work();
        Require(made && made.Value().IsLive(), "SDK Work error callback marker unavailable");
        Probe->Work = made.Value();
        auto baseline = made.Value().Occurrence(817);
        Require(!baseline && baseline.GetError().Code() == "host.extension_unavailable",
            "SDK Work error did not reach the original Host query rejection");
        Probe->Original = baseline.GetError();
        Rejections = 0;
        RejectAllocation = true;
        try {
            const auto rejected = [&](auto result) {
                Require(!result && result.GetError().Code() == Probe->Original.Code() &&
                    result.GetError().Message() == Probe->Original.Message(),
                    "SDK Work rejection changed its original error");
                ++Probe->Returned;
            };
            rejected(made.Value().Occurrence(817));
            rejected(made.Value().Claim(817, 1));
            rejected(made.Value().Commit({}));
            rejected(made.Value().Abort({}));
            rejected(made.Value().BorrowResult({}, 817, 1));
            rejected(made.Value().ReleaseResult({}));
            TyeWorkSourceV1 source{};
            rejected(made.Value().ArmSource(817, source, 256));
        } catch (const std::bad_alloc&) { ++Probe->Escaped; }
        RejectAllocation = false;
        Probe->Allocations = Rejections;
        return CommandResult::Success();
    }
};
void ExerciseSdkWorkError() {
    using namespace tye;
    auto created = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(bool(created), "SDK Work error ledger creation failed");
    auto ledger = std::move(created).Value();
    SdkWorkErrorProbe probe;
    {
        EventLog events; ResourceManager resources(events, ledger.get());
        ModuleManager modules(events, ledger.get()); modules.BindResourceManager(resources);
        WorldManager worlds(events); Executor executor; Scheduler scheduler(executor, events);
        RuntimeControl runtime(resources, modules, worlds, scheduler, events, {}, ledger.get());
        auto& root = worlds.GetStaticSystemHost();
        auto update = root.BeginUpdate();
        Require(update.Bind<SdkWorkErrorCommand>({.Name = "SDK Work error conversion"}, &probe) && update.Commit(),
            "SDK Work error original Command registration failed");
        Require(scheduler.RegisterRootSystemHost(root) && scheduler.RegisterScopeProvider(worlds.ScopeProvider()) &&
            worlds.BindSchedulerTopology(scheduler.TopologyCallbacks()), "SDK Work error root setup failed");
        RuntimeAssemblyPlan plan;
        RuntimeWorldPlan world; world.Key = "sdk-work-error"; world.Name = "SDK Work Error"; world.StartActive = true;
        plan.Worlds.push_back(std::move(world));
        Require(runtime.Start(plan) && BindBoundary(scheduler, runtime) && scheduler.Run(1),
            "SDK Work error real startup/Run failed");
        Require(probe.Runs == 1 && probe.Work && !probe.Work->IsLive(), "SDK Work callback marker escaped its original lifetime");
        Rejections = 0; RejectAllocation = true;
        auto expired = probe.Work->Occurrence(817);
        RejectAllocation = false;
        Require(!expired && expired.GetError().Code() == "work.sdk_context_expired" && Rejections == 0,
            "SDK Work escaped wrapper reacquired permission or allocated its expiry error");
        Require(runtime.Stop() && runtime.Stop(), "SDK Work error original Stop failed");
    }
    std::cout << "sdk_work_error returned=" << probe.Returned << " bad_alloc=" << probe.Escaped
        << " rejected_allocations=" << probe.Allocations << " command_drops=" << probe.Drops
        << " final_bytes=" << ledger->Snapshot().Global.ChargedBytes << '\n';
    Require(probe.Returned == 7 && probe.Escaped == 0 && probe.Allocations == 0 && probe.Drops == 1 &&
        ledger->Snapshot().Global.ChargedBytes == 0,
        "SDK Work fixed-buffer errors allocated, escaped, or lost normal physical cleanup");
}
}

int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string_view(argv[1]) == "sdk-work-error") { ExerciseSdkWorkError(); return 0; }
        if (argc == 3 && std::string_view(argv[1]) == "abi-registry") { ExerciseAbiRegistry(argv[2]); return 0; }
        if (argc == 2 && std::string_view(argv[1]) == "abi-snapshot-abort") { ExerciseAbiSnapshotAbort(); return 0; }
        if (argc == 3 && std::string_view(argv[1]) == "progress-wait") { ExerciseProgressWait(argv[2]); return std::string_view(argv[2]) == "normal" ? 0 : 42; }
        if (argc == 3 && std::string_view(argv[1]) == "trace-mutex") { ExerciseTraceMutex(argv[2]); return std::string_view(argv[2]) == "recovery" ? 0 : 42; }
        if (argc == 3 && std::string_view(argv[1]) == "system-host-mutex") { ExerciseSystemHostMutex(argv[2]); return std::string_view(argv[2]) == "recovery" ? 0 : 42; }
        if (argc == 3 && std::string_view(argv[1]) == "scheduler-registry") { ExerciseSchedulerRegistry(argv[2]); return std::string_view(argv[2]) == "recovery" ? 0 : 42; }
        if (argc == 4 && std::string_view(argv[1]) == "module-mutex") { ExerciseModuleMutex(argv[2], argv[3]); return std::string_view(argv[2]) == "allocation" ? 0 : 42; }
        if (argc == 3 && std::string_view(argv[1]) == "visibility-gate") { ExerciseVisibilityGate(argv[2]); return std::string_view(argv[2]) == "contention" ? 0 : 42; }
        if (argc == 2 && std::string_view(argv[1]) == "resource-release-owner") { ExerciseReleaseOwnerInterleave(); return 0; }
        if (argc == 2 && std::string_view(argv[1]) == "resource-cleanup-owner") { ExerciseReleaseOwnerInterleave(true); return 0; }
        if (argc == 3 && std::string_view(argv[1]) == "provider-shutdown-wait") {
            const bool fatal = std::string_view(argv[2]) == "fatal";
            Require(fatal || std::string_view(argv[2]) == "normal", "Unknown provider wait route.");
            ExerciseProviderShutdownWait(fatal); return fatal ? 42 : 0;
        }
        if (argc == 3 && std::string_view(argv[1]) == "fatal-resource-mutex") { ExerciseFatalResourceMutex(argv[2]); return 42; }
        if (argc == 2 && std::string_view(argv[1]) == "resource-diagnostic-contention") { ExerciseResourceDiagnosticContention(); return 0; }
        if (argc == 3 && std::string_view(argv[1]) == "fatal-control-mutex") { ExerciseFatalControlMutex(argv[2]); return 42; }
        if (argc == 2 && std::string_view(argv[1]) == "fatal-diagnostic-read") { ExerciseFatalDiagnosticRead(); return 42; }
        if (argc == 2 && std::string_view(argv[1]) == "diagnostic-snapshot") { ExerciseDiagnosticSnapshotIdentity(); return 0; }
        if (argc == 3 && std::string_view(argv[1]) == "pending-budget") { ExercisePendingBudgetLifetime(argv[2]); return 0; }
        if (argc == 2 && std::string_view(argv[1]) == "world-shutdown-error") { ExerciseWorldShutdownErrorNoAllocation(); return 0; }
        if (argc == 3 && std::string_view(argv[1]) == "stop-preparation") {
            Require(std::string_view(argv[2]) == "failure" || std::string_view(argv[2]) == "stop", "Invalid preparation route.");
            ExerciseStopDuringRunPreparation(std::string_view(argv[2]) == "stop"); return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "empty-quiesce") { ExerciseEmptyQuiesce(); return 0; }
        if (argc == 2 && std::string_view(argv[1]) == "prepare") { ExercisePreparationSnapshot(); return 0; }
        if (argc == 4 && std::string_view(argv[1]) == "unload") {
            Require(std::string_view(argv[2]) == "direct" || std::string_view(argv[2]) == "deferred", "Invalid unload route.");
            ExerciseUnload(std::string_view(argv[2]) == "deferred", argv[3]); return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "order") { ExerciseOrder(); return 0; }
        Require(argc == 3, "Expected direct/deferred and selection/submission.");
        Require(std::string_view(argv[1]) == "direct" || std::string_view(argv[1]) == "deferred", "Invalid request route.");
        Require(std::string_view(argv[2]) == "selection" || std::string_view(argv[2]) == "submission", "Invalid allocation domain.");
        Exercise(std::string_view(argv[1]) == "deferred", std::string_view(argv[2]) == "selection");
        return 0;
    } catch (const std::exception& error) {
        RejectAllocation = false; tye::runtime_control_test::SetBuildDispatchHook(nullptr);
        tye::budget_ledger_test::SetAdmissionHook(nullptr);
        tye::runtime_control_test::SetUnloadObservationHook(nullptr);
        tye::runtime_control_test::SetPrepareSnapshotHook(nullptr);
        std::cerr << error.what() << '\n'; return 1;
    }
}
