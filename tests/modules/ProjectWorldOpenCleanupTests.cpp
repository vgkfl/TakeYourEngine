// Inject only the already accepted Host intent. All cancellation, queueing,
// publication and World retirement use the production managers and scheduler.
#include "Bootstrapper/default/service/ProjectSession.hpp"
#include <Editor/include/Interface/tye/editor/EditorDirectoryPanelApi.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeControl.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldManager.hpp>
#include <Executor/include/coreOnly/tye/executor/Executor.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/Scheduler.hpp>
#include <common/include/coreOnly/tye/common/BudgetLedger.hpp>
#include <common/include/coreOnly/tye/common/EventLog.hpp>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string>
#include <vector>
#define private public
#include "Bootstrapper/default/service/ProjectWorldOpenBridge.hpp"
#undef private
#include <iostream>
#include <new>
#include <stdexcept>
#include <thread>

namespace {
thread_local unsigned FailOpenAllocations = 0, OpenAllocationFailures = 0;
}
void* operator new(std::size_t size) {
    if (FailOpenAllocations) {
        --FailOpenAllocations;
        ++OpenAllocationFailures;
        throw std::bad_alloc();
    }
    if (auto* result = std::malloc(size ? size : 1)) return result;
    throw std::bad_alloc();
}
void operator delete(void* value) noexcept { std::free(value); }

namespace {
using namespace tye;
void Require(bool value, const char* message) {
    if (!value) throw std::runtime_error(std::string(message));
}
struct Fixture final {
    std::shared_ptr<BudgetLedger> Budget;
    EventLog Events;
    ResourceManager Resources;
    WorldManager Worlds;
    ModuleManager Modules;
    Executor Execution;
    Scheduler Scheduling;
    RuntimeControl Runtime;
    service::ProjectSession Session;
    service::ProjectWorldOpenBridge Bridge;
    WorldHandle World;

    static std::shared_ptr<BudgetLedger> MakeBudget() {
        auto result = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
        Require(bool(result), "budget fixture failed");
        return std::move(result).Value();
    }
    static RuntimeControlConfig Config() {
        RuntimeControlConfig config;
        config.MaxQueuedRequests = 1;
        return config;
    }
    Fixture() : Budget(MakeBudget()), Resources(Events, Budget.get()), Worlds(Events),
        Modules(Events, Budget.get()), Scheduling(Execution, Events),
        Runtime(Resources, Modules, Worlds, Scheduling, Events, Config(), Budget.get()) {
        Require(bool(Scheduling.RegisterRootSystemHost(Worlds.GetStaticSystemHost())) &&
            bool(Scheduling.RegisterScopeProvider(Worlds.ScopeProvider())) &&
            bool(Worlds.BindSchedulerTopology(Scheduling.TopologyCallbacks())), "scheduler binding failed");
        Require(bool(Scheduling.SetEpochBoundaryHandler({this,
            [](void* p) noexcept { static_cast<Fixture*>(p)->Runtime.CommitReadyAtEpochBoundary(); },
            [](void* p) noexcept { static_cast<Fixture*>(p)->Runtime.CompleteAtEpochBoundary(); }, {},
            [](void*) noexcept { return true; }})), "boundary registration failed");
        auto plan = RuntimeAssemblyPlan::CoreOnly();
        plan.Worlds.push_back({.Key = "dormant", .Name = "Dormant", .StartActive = false});
        auto started = Runtime.Start(plan);
        if (!started) throw std::runtime_error(std::string(std::string(started.GetError().Code()) + ": " + std::string(started.GetError().Message())));
        auto staged = Runtime.StageWorld("dormant");
        Require(bool(staged), "World staging failed");
        World = staged.Value();
        Bridge._pending.emplace();
        Bridge._pending->World = World;
        Bridge._pending->Owned = true;
    }
    ~Fixture() { static_cast<void>(Runtime.Stop()); }
    void Epoch() {
        auto result = Scheduling.Run(1, SchedulerEpochPreparationHook{&Runtime,
            [](void* p) noexcept { return static_cast<RuntimeControl*>(p)->PrepareForEpoch().ErrorCode == 0; }});
        Require(bool(result) || result.GetError().Code() == "scheduler.boundary_publication_busy", "epoch failed");
    }
    template<class Predicate> void Until(Predicate done) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(4);
        while (!done() && std::chrono::steady_clock::now() < end) {
            Epoch();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        Require(done(), "runtime did not settle");
    }
    void Update() { Bridge.Update(Session, Modules, Runtime, Worlds); }
    void CheckCleaned() {
        Until([&] { Update(); return !Bridge._pending; });
        Require(!Worlds.IsActive(World), "abandoned staged World remains live");
        auto reopened = Runtime.StageWorld("dormant");
        Require(bool(reopened) && reopened.Value() != World, "cleanup did not permit reopening");
    }
};
void Run(std::string_view mode) {
    Fixture f;
    if (mode == "full-queue") {
        auto filler = f.Runtime.ActivateWorld({});
        Require(bool(filler), "could not fill request queue");
        f.Update(); // The real capability is absent: this abandons the UI intent.
        const bool retained = bool(f.Bridge._pending);
        f.Until([&] { return f.Runtime.Query(filler.Value()).State == RuntimeChangeState::Failed; });
        Require(retained, "bridge forgot staged World after cleanup queue rejection");
        f.CheckCleaned();
    } else if (mode == "cancelled-cleanup") {
        auto cleanup = f.Runtime.DestroyWorld(f.World);
        Require(bool(cleanup), "could not accept cleanup");
        f.Bridge._pending->Cleanup = cleanup.Value();
        Require(bool(f.Runtime.Cancel(cleanup.Value())), "could not cancel queued cleanup");
        f.Update();
        Require(bool(f.Bridge._pending), "bridge forgot cancelled cleanup before physical removal");
        f.CheckCleaned();
    } else if (mode == "queued-activation") {
        auto activation = f.Runtime.ActivateWorld(f.World);
        Require(bool(activation), "could not accept activation");
        f.Bridge._pending->Ticket = activation.Value();
        f.Bridge._pending->Activating = true;
        f.Update();
        f.CheckCleaned();
        Require(f.Runtime.Query(activation.Value()).State == RuntimeChangeState::Cancelled,
            "abandoned queued activation was published");
    } else if (mode == "published-paused") {
        auto activation = f.Runtime.ActivateWorld(f.World);
        Require(bool(activation), "could not accept activation");
        f.Until([&] { return f.Runtime.Query(activation.Value()).State == RuntimeChangeState::Published; });
        f.Bridge._pending->Ticket = activation.Value();
        f.Bridge._pending->Activating = true;
        Require(bool(f.Worlds.RequestPause(f.World, "test.pause", "Pause adopted World.")), "pause failed");
        f.Worlds.FinalizePauses();
        Require(!f.Worlds.IsRunnable(f.World), "adopted World did not pause");
        f.Update();
        Require(!f.Bridge._pending, "adopted World still held as abandoned UI intent");
        for (int i = 0; i < 20; ++i) f.Epoch();
        Require(f.Worlds.IsActive(f.World) && !f.Worlds.Get(f.World)->ActivationStaged,
            "bridge destroyed an already adopted paused World");
    } else if (mode == "failure-storage") {
        // The removed string-error allocation paths are now one fixed value.
        // Recording the accepted intent's failure must attempt no allocation.
        FailOpenAllocations = 2;
        f.Bridge.Fail("The project World open operation failed.");
        FailOpenAllocations = 0;
        Require(OpenAllocationFailures == 0 && f.Bridge._pending &&
            f.Bridge._pending->Outcome == service::ProjectWorldOpenBridge::OpenOutcome::Failed &&
            f.Bridge._pending->Failure.Message() == "The project World open operation failed.",
            "fixed failure storage allocated or lost the accepted intent");
        f.CheckCleaned();
    } else throw std::runtime_error("unknown cleanup case");
}
}
int main(int argc, char** argv) {
    try {
        Require(argc == 2, "expected cleanup selector");
        Run(argv[1]);
        std::cout << "World open cleanup passed: " << argv[1] << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
