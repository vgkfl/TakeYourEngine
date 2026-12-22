#include "../fixtures/ExplicitResourceTestBudget.hpp"
#include "../fixtures/ModuleProtocolTestHost.hpp"
#include "../fixtures/TestHostInterfaceSupport.hpp"
#include <common/include/coreOnly/tye/common/NativeLibrary.hpp>
#include <ModuleManager/include/coreOnly/tye/module/AsyncCapabilityPolicy.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldManager.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/Scheduler.hpp>
#include <Executor/include/coreOnly/tye/executor/Executor.hpp>
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeChangeCoordinator.hpp>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iomanip>
#include <sstream>
#include <chrono>
#include <thread>
#include <cstring>
#include <cstdlib>
#include <stdexcept>

using namespace tye;
namespace {
void Require(bool value, std::string_view message) {
    if (!value) throw std::runtime_error(std::string(message));
}
template<class T> void Success(const Result<T>& result, const char* operation) {
    Require(bool(result), result ? operation : std::string(operation) + ": " +
        std::string(result.GetError().Code()) + " " + std::string(result.GetError().Message()));
}
std::string Hex(std::uint64_t value) {
    std::ostringstream stream;
    stream << std::hex << std::setfill('0') << std::setw(16) << value;
    return stream.str();
}
void Manifest(const std::filesystem::path& binary, const std::filesystem::path& path) {
    auto library = NativeLibrary::Open(binary); Success(library, "open probe for authoring");
    auto symbol = library.Value().FindSymbol(TYE_MODULE_BOOTSTRAP_ENTRY); Success(symbol, "probe stable entry");
    TyeModuleBootstrapFunctionV1 load{}; auto address = symbol.Value();
    std::memcpy(&load, &address, sizeof(load));
    TyeAbiModuleLoadHost host{}; host.StructSize = sizeof(host);
    host.AbiVersion = TYE_MODULE_ABI_VERSION; host.ContractHash = TYE_ABI_MODULE_HOST_CONTRACT_HASH;
    const auto bootstrap = test::ModuleBootstrap(host);
    TyeModuleRootV15 root{}; TyeAbiModuleError error{};
    Require(load(&bootstrap, &root, sizeof(root), &error) != 0, "probe metadata load");
    struct RootOwner {
        TyeModuleRootV15& Root;
        ~RootOwner() { if (Root.Instance && Root.Destroy) Root.Destroy(Root.Instance); }
    } owner{root};
    const auto input = test::ModuleManifestInput(root, binary.filename().string());
    std::ofstream output(path); output << abi::WriteModuleManifestV10(input);
    Require(bool(output), "write probe manifest");
}
void Run(const std::filesystem::path& binary, const std::filesystem::path& root, bool unknown) {
    std::filesystem::create_directories(root);
    Manifest(binary, root / "module.json");
    std::filesystem::copy_file(binary, root / binary.filename());
    if (unknown) setenv("TYE_GENERIC_UNKNOWN_DOMAIN", "1", 1);
    else unsetenv("TYE_GENERIC_UNKNOWN_DOMAIN");
    EventLog events;
    ResourceManager resources(events, test::ExplicitResourceBudget());
    ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport());
    modules.BindResourceManager(resources);
    auto loaded = modules.LoadDefinitions({.ShadowDirectory = root / "shadow",
        .InterfaceId = abi::RuntimeModuleInterfaceId, .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
        .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor), .WatchSource = false,
        .ManifestPath = root / "module.json"});
    Success(loaded, "load installed C probe");
    {
        auto definition = modules.AcquireDefinition(loaded.Value()); Success(definition, "definition");
        WorldManager worlds(events);
        worlds.BindCapabilityContext(modules.Capabilities());
        Success(worlds.GetStaticSystemHost().ProvideContext(modules.Capabilities()), "capability context");
        Executor executor({.WorkerConcurrency = 1});
        Scheduler scheduler(executor, events);
        RuntimeChangeCoordinator changes(modules, worlds, scheduler);
        Success(scheduler.RegisterRootSystemHost(worlds.GetStaticSystemHost()), "root");
        Success(scheduler.RegisterScopeProvider(worlds.ScopeProvider()), "scopes");
        Success(worlds.BindSchedulerTopology(scheduler.TopologyCallbacks()), "topology");
        Success(scheduler.SetEpochBoundaryHandler({&worlds, [](void*) noexcept {}, [](void*) noexcept {}, {},
            [](void*) noexcept { return true; }}), "boundary");
        auto world = worlds.CreateWorld("generic installed probe", ValidationMode::Safe, WorldModuleMode::Manual);
        Success(world, "world");
        auto candidate = worlds.PrepareInstall(world.Value(), definition.Value().Owner(),
            definition.Value().ResourceHost(), definition.Value().Descriptor(), definition.Value().CodeLifetime());
        Success(candidate, "prepare installed module");
        auto plan = worlds.BuildCandidatePlan(candidate.Value());
        Success(plan, "candidate Bind");
        if (!unknown) {
            Success(worlds.Commit(candidate.Value()), "commit local fixture World");
            worlds.Retire(candidate.Value());
            // Local commit then resident publication, not a Pending transaction.
            plan = worlds.BuildRuntimePlanSnapshot(); Success(plan, "resident plan");
        }
        auto ticket = scheduler.SubmitPlan(plan.Value()); Success(ticket, "immutable plan submission");
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (scheduler.QueryBuild(ticket.Value()).State == ExecutionBuildState::Pending &&
               std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        const auto built = scheduler.QueryBuild(ticket.Value());
        if (unknown) {
            Require(built.State == ExecutionBuildState::Failed && built.Failure &&
                built.Failure->Code() == "scheduler.unconsumed_access_domain", "unknown access domain not refused at compile");
            std::cout << "G1 installed Bind declaration accepted; compile refused: " << built.Failure->Code() << '\n';
            scheduler.CancelBuild(ticket.Value());
            worlds.Cancel(candidate.Value());
        } else {
            Require(built.State == ExecutionBuildState::Ready, built.Failure ? built.Failure->Code() : "plan not ready");
            Success(scheduler.QueuePublication(ticket.Value()), "queue immutable grant/plan");
            auto run = scheduler.Run(1);
            Success(run, "G2 actual scheduler callback");
            Require(run.Value().Executed == 1 && run.Value().Failed == 0 && !run.Value().CoreFatal,
                "C1 private Task/shared rejection proof did not complete successfully");
        }
    }
    Success(modules.UnloadAtEpochBoundary(loaded.Value()), "unload probe");
}
}
int main(int argc, char** argv) {
    try {
        Require(argc == 2, "expected installed probe DSO");
        // Unique local evidence directory; preserve it on success and failure.
        const auto root = std::filesystem::temp_directory_path() /
            ("t03-generic-probe-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::cout << "evidence-root=" << root << '\n';
        Run(std::filesystem::absolute(argv[1]), root / "unknown", true);
        Run(std::filesystem::absolute(argv[1]), root / "numeric-admission", false);
        unsetenv("TYE_GENERIC_UNKNOWN_DOMAIN");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
