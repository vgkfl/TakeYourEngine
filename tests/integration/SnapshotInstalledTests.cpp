#include "../fixtures/ExplicitResourceTestBudget.hpp"
#include "../fixtures/InstalledModuleFixture.hpp"
#include "../fixtures/TestHostInterfaceSupport.hpp"
#include <ModuleManager/include/Interface/tye/module/TriggerOccurrenceCApi.h>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldManager.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/Scheduler.hpp>
#include <Executor/include/coreOnly/tye/executor/Executor.hpp>
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeChangeCoordinator.hpp>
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
    unsigned Copied = 0, BorrowEnded = 0, Mutated = 0, Last = 0, Verified = 0;
    unsigned Targets = 0, Released = 0, Groups = 0, NoExecutor = 0, Rejected = 0, Armed = 0, Cancelled = 0;
};
Trace ReadTrace(const std::filesystem::path& path) {
    Trace t; std::ifstream in(path); std::string line;
    unsigned released[3]{}, targets[3]{};
    while (std::getline(in, line)) {
        if (in.eof()) break;
        std::istringstream row(line); std::string event; unsigned lane; std::uint64_t value;
        Require(bool(row >> event >> lane >> value) && lane >= 1 && lane <= 2, "trace shape");
        if (event == "copied") { Require(value == 128*1024, "copy bytes"); ++t.Copied; }
        else if (event == "borrow-ended") ++t.BorrowEnded;
        else if (event == "source-v2") { Require(value == 2, "source version"); ++t.Mutated; }
        else if (event == "target") { Require(value == ++targets[lane], "duplicate/out-of-order target"); ++t.Targets; }
        else if (event == "released") { Require(value == ++released[lane], "duplicate/out-of-order release"); ++t.Released; }
        else if (event == "group-exited") ++t.Groups;
        else if (event == "no-executor") ++t.NoExecutor;
        else if (event == "admission-rejected") ++t.Rejected;
        else if (event == "armed") ++t.Armed;
        else if (event == "last-access") { Require(value == 1, "ConfirmExit"); ++t.Last; }
        else if (event == "verified-v1") { Require(value == 1 && t.BorrowEnded == 2 && t.Mutated == 2, "consumer before borrow end/v2"); ++t.Verified; }
        else if (event == "cancel-observed") { Require(value == 1, "original cancellation"); ++t.Cancelled; }
        else if (event == "completion" || event == "failed" || event == "release-safe" || event == "returning") Require(value == 1, event);
        else Require(event == "bound" || (event == "readmit-wait" && value == 1), "unknown trace event");
    }
    return t;
}
void Run(const std::filesystem::path& binary, const std::filesystem::path& root, const std::string& mode) {
    std::filesystem::create_directories(root);
    const auto trace = root / "trace.txt", exit = root / "allow-exit", consume = root / "allow-consume", output = root / "snapshot.bin";
    Require(!setenv("TYE_TRIGGER_TRACE", trace.c_str(), 1) && !setenv("TYE_TRIGGER_EXIT", exit.c_str(), 1) &&
        !setenv("TYE_SNAPSHOT_CONSUME", consume.c_str(), 1) && !setenv("TYE_SNAPSHOT_OUTPUT", output.c_str(), 1) &&
        !setenv("TYE_TRIGGER_MODE", mode.c_str(), 1), "environment");
    struct ExitGuard { std::filesystem::path Exit, Consume; ~ExitGuard() { std::ofstream(Exit).put('1'); std::ofstream(Consume).put('1'); } } guard{exit, consume};
    test::StageInstalledModule(binary, root);
    EventLog events; ResourceManager resources(events, test::ExplicitResourceBudget());
    ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport()); modules.BindResourceManager(resources);
    auto loaded = modules.LoadDefinitions({.ShadowDirectory = root / "shadow", .InterfaceId = abi::RuntimeModuleInterfaceId,
        .InterfaceVersion = abi::RuntimeModuleInterfaceVersion, .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
        .WatchSource = false, .ManifestPath = root / "module.json"}); Success(loaded, "actual loader");
    std::weak_ptr<const void> code;
    {
        auto definition = modules.AcquireDefinition(loaded.Value()); Success(definition, "definition"); code = definition.Value().CodeLifetime();
        const auto& grant = definition.Value().Descriptor().Async.Grant;
        Require(grant.WorkBudgetBytes == 512*1024 && grant.ResultBudgetBytes == 256, "effective snapshot budgets");
        WorldManager worlds(events); worlds.BindCapabilityContext(modules.Capabilities());
        auto budget = std::shared_ptr<BudgetLedger>(test::ExplicitResourceBudget(), [](BudgetLedger*) {});
        Success(worlds.BindHostAccessRegistry(992, budget), "Host directory");
        Success(worlds.GetStaticSystemHost().ProvideContext(modules.Capabilities()), "capability context");
        Executor executor({.WorkerConcurrency = 2}); Scheduler scheduler(executor, events);
        RuntimeChangeCoordinator changes(modules, worlds, scheduler);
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
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (scheduler.QueryBuild(ticket.Value()).State == ExecutionBuildState::Pending && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        auto build = scheduler.QueryBuild(ticket.Value());
        Require(build.State == ExecutionBuildState::Ready, build.Failure ? build.Failure->Code() : "compile timeout");
        Success(scheduler.QueuePublication(ticket.Value()), "publication");
        deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
        Trace seen; bool consuming = false, exiting = false; unsigned retainedEpochs = 0;
        for (unsigned epoch = 1; epoch <= 2048 && std::chrono::steady_clock::now() < deadline; ++epoch) {
            auto run = scheduler.Run(1);
            if (!run) for (const auto& e : events.Snapshot()) std::cerr << e.Code.View() << ": " << e.Message.View() << '\n';
            Success(run, "Epoch");
            if (run.Value().Failed || run.Value().CoreFatal)
                for (const auto& e : events.Snapshot()) std::cerr << e.Code.View() << ": " << e.Message.View() << '\n';
            Require(!run.Value().Failed && !run.Value().CoreFatal, "snapshot callback failed");
            seen = ReadTrace(trace);
            if (!consuming && seen.Mutated == 2 && epoch >= 2) {
                Require(epoch >= 2 && seen.Copied == 2 && seen.BorrowEnded == 2, "snapshot did not span Epochs");
                std::ofstream(consume).put('1'); consuming = true;
            }
            if (!exiting && seen.Targets >= 2 && seen.Last >= 2 && epoch >= 2) {
                if (mode != "admission-launch-failure") {
                    Require(seen.Released == 0 && seen.Groups == 0 && !code.expired(), "logical end mistaken for physical exit");
                    if (++retainedEpochs < (mode == "late-exit" ? 3u : 1u)) continue;
                }
                std::ofstream(exit).put('1'); exiting = true;
            }
            if (seen.Targets == 4 && seen.Released == 4) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        Require(consuming && exiting && seen.Targets == 4 && seen.Released == 4 && seen.Copied == 2 &&
            seen.Armed == 4 && seen.Rejected == 4 && seen.Last == 4, "bounded retirement/readmission incomplete");
        Require(seen.Groups == (mode == "admission-launch-failure" ? 0u : 2u) &&
            seen.NoExecutor == (mode == "admission-launch-failure" ? 4u : 2u), "physical-exit evidence");
        if (mode == "normal" || mode == "late-exit") {
            Require(seen.Verified == 2 && std::filesystem::file_size(output) == 128*1024, "snapshot file length");
            std::ifstream file(output, std::ios::binary);
            for (std::uint64_t i = 0; i < 16384; ++i) {
                std::uint64_t value = 0; file.read(reinterpret_cast<char*>(&value), sizeof(value));
                Require(bool(file) && value == 1000000 + 20000 + i, "snapshot file v1 content");
            }
        } else Require(seen.Verified == 0 && !std::filesystem::exists(output), "unsuccessful work wrote output");
        if (mode == "cancel") Require(seen.Cancelled == 2, "both sources must observe cancellation");
        std::cout << mode << ": two 128KiB copies, borrowed-end=" << seen.BorrowEnded << ", targets=" << seen.Targets <<
            ", source releases=" << seen.Released << ", real group exits=" << seen.Groups << '\n';
    }
    Success(modules.UnloadAtEpochBoundary(loaded.Value()), "unload");
    Require(code.expired(), "code pin did not retire");
}
}
int main(int argc, char** argv) {
    try {
        Require(argc == 4, "library, evidence root, mode required");
        const auto serial = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        Run(std::filesystem::absolute(argv[1]), std::filesystem::absolute(argv[2]) / serial, argv[3]); return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
