#include "../fixtures/ExplicitResourceTestBudget.hpp"
#include "../fixtures/InstalledModuleFixture.hpp"
#include "../fixtures/TestHostInterfaceSupport.hpp"
#include "../external/TriggerConsumer/Source.h"
#include <ModuleManager/include/Interface/tye/module/TriggerOccurrenceCApi.h>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldManager.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/Scheduler.hpp>
#include <Executor/include/coreOnly/tye/executor/Executor.hpp>
#include <chrono>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <thread>
using namespace tye;
namespace {
void Require(bool ok, std::string_view why) { if (!ok) throw std::runtime_error(std::string(why)); }
template<class T> void Success(const Result<T>& r, const char* why) {
    Require(bool(r), r ? why : std::string(why) + ": " + std::string(r.GetError().Code()) + " " + std::string(r.GetError().Message()));
}
struct Trace {
    unsigned Targets = 0, Releases = 0, Joins = 0, LastAccess = 0, Snapshots = 0, SnapshotReleases = 0;
    unsigned SeenTargets = 0, SeenReleases = 0;
};
Trace ReadTrace(const std::filesystem::path& path, std::uint32_t terminal) {
    Trace result; std::ifstream in(path); std::string line;
    while (std::getline(in, line)) {
        if (in.eof()) break; // A concurrent writer may not have flushed its whole line yet.
        std::istringstream row(line); std::string event; unsigned lane; std::uint64_t value;
        Require(bool(row >> event >> lane >> value), "malformed complete trace line");
        if (event == "target") {
            Require(lane >= 1 && lane <= 2 && value == terminal && !(result.SeenTargets & (1u << lane)), "Target terminal, scope or duplicate");
            result.SeenTargets |= 1u << lane; ++result.Targets;
        } else if (event == "released") {
            Require(lane >= 1 && lane <= 2 && value == 1 && !(result.SeenReleases & (1u << lane)), "Release before join or duplicate");
            result.SeenReleases |= 1u << lane; ++result.Releases;
        } else if (event == "joined") { Require(value == 1, "join failure"); ++result.Joins; }
        else if (event == "last-access") { Require(value == 1, "last-access declaration failed"); ++result.LastAccess; }
        else if (event == "snapshot") ++result.Snapshots;
        else if (event == "snapshot-release") { Require(value == 1, "duplicate snapshot release"); ++result.SnapshotReleases; }
        else if (event == "completion" || event == "returning" || event == "cancel-observed") Require(value == 1, event + " failed");
    }
    return result;
}
void Run(const std::filesystem::path& binary, const std::filesystem::path& root, const std::string& mode) {
    std::filesystem::create_directories(root);
    const auto trace = root / "trace.txt", exit = root / "allow-exit";
    Require(!setenv("TYE_TRIGGER_TRACE", trace.c_str(), 1) && !setenv("TYE_TRIGGER_EXIT", exit.c_str(), 1) &&
        !setenv("TYE_TRIGGER_MODE", mode.c_str(), 1), "test environment");
    struct ExitGuard { std::filesystem::path Path; ~ExitGuard() { std::ofstream(Path).put('1'); } } exitGuard{exit};
    test::StageInstalledModule(binary, root);
    // Required extension failures must occur in the real loader, before any
    // Object Construct. These are explicitly simulated deficient Host lists.
    for (unsigned missing = 0; missing < 4; ++missing) {
        auto interfaces = TestHostInterfaceSupport();
        auto found = std::find_if(interfaces.begin(), interfaces.end(), [](const auto& value) { return value.Id == TYE_TRIGGER_OCCURRENCE_INTERFACE_ID; });
        Require(found != interfaces.end(), "occurrence support missing");
        if (missing == 0) interfaces.erase(found);
        if (missing == 1) found->Version = 0;
        if (missing == 2) ++found->Hash;
        if (missing == 3) found->Size = sizeof(TyeHostTableHeaderV1);
        EventLog events; ResourceManager resources(events, test::ExplicitResourceBudget());
        ModuleManager modules(events, test::ExplicitResourceBudget(), interfaces); modules.BindResourceManager(resources);
        auto loaded = modules.LoadDefinitions({.ShadowDirectory = root / ("missing-" + std::to_string(missing)),
            .InterfaceId = abi::RuntimeModuleInterfaceId, .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
            .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor), .WatchSource = false, .ManifestPath = root / "module.json"});
        Require(!loaded && loaded.GetError().Code() == "runtime_module.required_host_extension_unavailable" && !std::filesystem::exists(trace),
            loaded ? "required missing accepted" : std::string(loaded.GetError().Code()) + ": required check did not precede Construct");
    }
    EventLog events; ResourceManager resources(events, test::ExplicitResourceBudget());
    ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport()); modules.BindResourceManager(resources);
    auto loaded = modules.LoadDefinitions({.ShadowDirectory = root / "shadow", .InterfaceId = abi::RuntimeModuleInterfaceId,
        .InterfaceVersion = abi::RuntimeModuleInterfaceVersion, .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
        .WatchSource = false, .ManifestPath = root / "module.json"}); Success(loaded, "actual loader");
    std::weak_ptr<const void> code;
    const auto terminal = mode == "cancel" ? TYE_ABI_ASYNC_TERMINAL_CANCELLED :
        mode == "failure" ? TYE_ABI_ASYNC_TERMINAL_FAILED : TYE_ABI_ASYNC_TERMINAL_COMPLETED;
    {
        auto definition = modules.AcquireDefinition(loaded.Value()); Success(definition, "definition"); code = definition.Value().CodeLifetime();
        Require(definition.Value().Descriptor().ResourceLoaders.size() == 1 &&
            definition.Value().Descriptor().ResourceLoaders.front().ContractHash == TEST_LOADER_CONTRACT,
            "Installed author loader contract was not preserved by Host validation");
        WorldManager worlds(events); worlds.BindCapabilityContext(modules.Capabilities());
        auto budget = std::shared_ptr<BudgetLedger>(test::ExplicitResourceBudget(), [](BudgetLedger*) {});
        Success(worlds.BindHostAccessRegistry(992, budget), "Host directory");
        Success(worlds.GetStaticSystemHost().ProvideContext(modules.Capabilities()), "capability context");
        Executor executor({.WorkerConcurrency = 2}); Scheduler scheduler(executor, events);
        Success(scheduler.RegisterRootSystemHost(worlds.GetStaticSystemHost()), "root");
        Success(scheduler.RegisterScopeProvider(worlds.ScopeProvider()), "scopes");
        Success(worlds.BindSchedulerTopology(scheduler.TopologyCallbacks()), "topology");
        Success(scheduler.SetEpochBoundaryHandler({&worlds, [](void*) noexcept {}, [](void*) noexcept {}, {},
            [](void*) noexcept { return true; }}), "boundary");
        auto world = worlds.CreateWorld("installed Trigger", ValidationMode::Safe, WorldModuleMode::Manual); Success(world, "World");
        auto candidate = worlds.PrepareInstall(world.Value(), definition.Value().Owner(), definition.Value().ResourceHost(),
            definition.Value().Descriptor(), definition.Value().CodeLifetime()); Success(candidate, "Construct/GetSource/Snapshot");
        auto plan = worlds.BuildCandidatePlan(candidate.Value()); Success(plan, "candidate graph");
        Success(worlds.Commit(candidate.Value()), "local commit"); worlds.Retire(candidate.Value());
        plan = worlds.BuildRuntimePlanSnapshot(); Success(plan, "resident snapshot");
        auto ticket = scheduler.SubmitPlan(plan.Value()); Success(ticket, "SubmitPlan");
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
        while (scheduler.QueryBuild(ticket.Value()).State == ExecutionBuildState::Pending && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        auto build = scheduler.QueryBuild(ticket.Value()); Require(build.State == ExecutionBuildState::Ready,
            build.Failure ? build.Failure->Code() : "compile timeout");
        Success(scheduler.QueuePublication(ticket.Value()), "publication");
        Trace observed; bool exitReleased = false;
        for (unsigned epoch = 0; epoch < 256 && std::chrono::steady_clock::now() < deadline; ++epoch) {
            auto run = scheduler.Run(1); Success(run, "Epoch");
            if (run.Value().Failed || run.Value().CoreFatal)
                for (const auto& event : events.Snapshot()) std::cerr << event.Code.View() << ": " << event.Message.View() << '\n';
            Require(!run.Value().Failed && !run.Value().CoreFatal, "real Trigger callback failed");
            observed = ReadTrace(trace, terminal);
            if (!exitReleased && observed.Targets == 2 && observed.LastAccess == 2) {
                Require(observed.Releases == 0 && observed.Joins == 0 && !code.expired(), "Target consumption was mistaken for physical exit");
                std::ofstream(exit).put('1'); exitReleased = true;
            }
            if (exitReleased && observed.Releases == 2) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        Require(exitReleased && observed.Targets == 2 && observed.Joins == 2 && observed.Releases == 2,
            "bounded original retirement pump did not complete both independent lanes");
        Require(observed.Snapshots == observed.SnapshotReleases, "snapshot owner did not release once");
    }
    Success(modules.UnloadAtEpochBoundary(loaded.Value()), "unload");
    Require(code.expired(), "module generation pin did not retire");
    std::cout << "installed " << binary.filename() << ' ' << mode << ": independent Target, source join, release and code retirement passed\n";
}
}
int main(int argc, char** argv) {
    try {
        Require(argc == 4, "library, evidence root, mode required");
        const auto serial = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        Run(std::filesystem::absolute(argv[1]), std::filesystem::absolute(argv[2]) / serial, argv[3]); return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
