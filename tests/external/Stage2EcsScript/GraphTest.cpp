#include "../../fixtures/ExplicitResourceTestBudget.hpp"

#include <Ecs/include/Interface/tye/ecs/EcsControlApi.hpp>
#include <EcsScript/include/Interface/tye/ecs_script/EcsScriptControlApi.hpp>
#include <Executor/include/coreOnly/tye/executor/Executor.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeChangeCoordinator.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/Scheduler.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldManager.hpp>
#include <common/include/coreOnly/tye/common/EventLog.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <filesystem>
#include <new>
#include <stdexcept>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

using namespace tye;

void Check(bool condition, std::string_view message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

struct Probe {
    TyeEcsEntityV1 Root{};
    TyeEcsScriptInstanceV1 Script{};
    std::atomic<std::uint32_t> Leases{0};
    std::atomic<std::uint32_t> Ticks{0};
    std::atomic<std::uint32_t> LastChildSlot{0};
    std::atomic<std::uint32_t> LastChildGeneration{0};
    std::atomic<std::uint32_t> CommittedOnNextTick{0};
};

std::atomic<Probe*> ActiveProbe{nullptr};

struct ScriptState { Probe* Owner; };

std::uint32_t RetainCode(void* context) {
    static_cast<Probe*>(context)->Leases.fetch_add(1, std::memory_order_relaxed);
    return 1;
}

void ReleaseCode(void* context) {
    static_cast<Probe*>(context)->Leases.fetch_sub(1, std::memory_order_relaxed);
}

void* CreateScript(TyeEcsEntityV1) {
    auto* owner = ActiveProbe.load(std::memory_order_acquire);
    return owner ? new (std::nothrow) ScriptState{owner} : nullptr;
}

void DestroyScript(void* instance) { delete static_cast<ScriptState*>(instance); }

std::uint32_t TickScript(void* instance, const TyeEcsScriptFrameV1* frame) {
    auto* state = static_cast<ScriptState*>(instance);
    if (!state || !frame || !frame->EcsRead || !frame->EcsWrite ||
        !frame->EcsWorld) return 0;
    const auto previousSlot = state->Owner->LastChildSlot.load(
        std::memory_order_acquire);
    if (previousSlot) {
        const TyeEcsEntityV1 previous{
            frame->Entity.WorldIndex, frame->Entity.WorldGeneration,
            previousSlot, state->Owner->LastChildGeneration.load(
                std::memory_order_acquire)};
        if (!frame->EcsRead->Alive(frame->EcsWorld, previous)) return 0;
        state->Owner->CommittedOnNextTick.fetch_add(
            1, std::memory_order_relaxed);
    }
    TyeEcsEntityV1 child{};
    if (frame->EcsWrite->QueueCreate(frame->EcsWorld, frame->Entity, &child) !=
            TYE_ECS_OK_V1 ||
        frame->EcsRead->Alive(frame->EcsWorld, child))
        return 0;
    state->Owner->LastChildGeneration.store(child.Generation,
                                           std::memory_order_release);
    state->Owner->LastChildSlot.store(child.Slot, std::memory_order_release);
    state->Owner->Ticks.fetch_add(1, std::memory_order_release);
    return 1;
}

TyeEcsScriptTypeV1 ScriptType(Probe& probe) {
    return TyeEcsScriptTypeV1{
        sizeof(TyeEcsScriptTypeV1), 0,
        0x7363726970746731ull, 0xb43a0c9f27d85411ull,
        1, 99, 1, 0, 1, &probe, &RetainCode, &ReleaseCode,
        &CreateScript, &DestroyScript, &TickScript, nullptr, nullptr, nullptr, 0};
}

struct TempDirectory {
    std::filesystem::path Path;
    TempDirectory() {
        Path = std::filesystem::temp_directory_path() /
               ("tye-stage2-ecs-graph-" + std::to_string(
                   std::chrono::steady_clock::now().time_since_epoch().count()));
        std::filesystem::create_directories(Path);
    }
    ~TempDirectory() {
        std::error_code error;
        std::filesystem::remove_all(Path, error);
    }
};

struct Runtime {
    EventLog Events;
    ResourceManager Resources;
    ModuleManager Modules;
    WorldManager Worlds;
    Executor Work;
    Scheduler Scheduling;
    RuntimeChangeCoordinator Changes;
    int Boundary = 0;

    Runtime()
        : Resources(Events, test::ExplicitResourceBudget()),
          Modules(Events, test::ExplicitResourceBudget()),
          Worlds(Events), Scheduling(Work, Events),
          Changes(Modules, Worlds, Scheduling) {
        Modules.BindResourceManager(Resources);
        auto context = Worlds.GetStaticSystemHost().ProvideContext(
            Modules.Capabilities());
        Check(static_cast<bool>(context), "Could not publish capabilities.");
        Check(Scheduling.RegisterRootSystemHost(Worlds.GetStaticSystemHost()) &&
                  Scheduling.RegisterScopeProvider(Worlds.ScopeProvider()),
              "Could not connect Scheduler topology.");
        auto boundary = Scheduling.SetEpochBoundaryHandler(
            SchedulerEpochBoundaryHandler{
                &Boundary,
                [](void*) noexcept {},
                [](void*) noexcept {},
                {},
                [](void*) noexcept { return true; }});
        Check(static_cast<bool>(boundary), "Could not configure epoch boundary.");
    }
};

RuntimeChangeStatus Drive(Runtime& runtime, RuntimeChangeTicket ticket) {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::seconds(10);
    RuntimeChangeStatus status;
    while (std::chrono::steady_clock::now() < deadline) {
        runtime.Changes.PrepareControlThread();
        status = runtime.Changes.Query(ticket);
        if (status.State == RuntimeChangeState::Published ||
            status.State == RuntimeChangeState::Failed)
            return status;
        if (status.State == RuntimeChangeState::Queued) {
            auto run = runtime.Scheduling.Run(
                1, SchedulerEpochPreparationHook{
                    &runtime.Changes,
                    [](void* context) noexcept {
                        static_cast<RuntimeChangeCoordinator*>(context)
                            ->PrepareControlThread();
                        return true;
                    }});
            Check(static_cast<bool>(run), "Scheduler rejected module publication.");
            static_cast<void>(runtime.Changes.CompletePublicationsAtEpochBoundary());
            runtime.Changes.PrepareControlThread();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return runtime.Changes.Query(ticket);
}

ModuleHandle Load(Runtime& runtime, const std::filesystem::path& manifest,
                  const std::filesystem::path& shadow) {
    auto loaded = runtime.Modules.LoadDefinitions(ModuleLoadRequest{
        .ShadowDirectory = shadow,
        .InterfaceId = abi::RuntimeModuleInterfaceId,
        .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
        .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
        .WatchSource = false,
        .ManifestPath = manifest});
    Check(static_cast<bool>(loaded),
          loaded ? "" : "Could not load production module: " +
              std::string(loaded.GetError().Code()) + " " + std::string(loaded.GetError().Message()));
    return loaded.Value();
}

template <TypedControlApi TApi>
struct ControlFixture {
    const TApi* Api = nullptr;
    void* Instance = nullptr;
};

template <TypedControlApi TApi>
ControlFixture<TApi> GetControlFixture(Runtime& runtime, WorldHandle world,
                                        ModuleHandle module) {
    const auto* descriptor = runtime.Modules.GetDescriptor(module);
    Check(descriptor != nullptr, "Installed module descriptor is missing.");
    const auto found = std::find_if(descriptor->Controls.begin(),
                                    descriptor->Controls.end(),
        [](const auto& control) { return control.Type == TApi::TyeControlType; });
    Check(found != descriptor->Controls.end() &&
              found->InterfaceVersion == TApi::TyeInterfaceVersion &&
              found->InterfaceSize == sizeof(TApi) &&
              found->ContractHash == TApi::TyeContractHash &&
              found->Interface != nullptr,
          "Installed module Control interface does not match the test contract.");
    auto* instance = runtime.Worlds.GetLocalOpaque(world, TApi::TyeControlType);
    Check(instance != nullptr, "Installed World Control is missing.");
    return {static_cast<const TApi*>(found->Interface), instance};
}

RuntimeChangeStatus Install(Runtime& runtime, WorldHandle world,
                            ModuleHandle module) {
    auto change = runtime.Changes.Install(world, module);
    Check(static_cast<bool>(change),
          change ? "" : "Could not stage production module: " +
              std::string(change.GetError().Code()) + " " + std::string(change.GetError().Message()));
    return Drive(runtime, change.Value());
}

WorldCommandPortDependency TickBeforeCommit(ModuleHandle script,
                                            ModuleHandle ecs) {
    return WorldCommandPortDependency{
        .FirstModule = script,
        .FirstPort = ecs_script::TickCommandPort,
        .SecondModule = ecs,
        .SecondPort = ecs::StructuralCommitCommandPort,
        .ActivationModule = script};
}

void CheckPublishedRelation(Runtime& runtime, WorldHandle world,
                            ModuleHandle script, ModuleHandle ecs,
                            bool expectTick) {
    auto units = runtime.Scheduling.SnapshotActivePlanUnits();
    Check(static_cast<bool>(units), "Could not inspect active plan units.");
    const auto unit = std::find_if(units.Value().begin(), units.Value().end(),
        [&](const auto& item) { return item->Id() == runtime.Worlds.PlanUnitOf(world); });
    Check(unit != units.Value().end(), "World plan unit was not published.");
    const auto& commands = (*unit)->Commands();
    const auto findExport = [&](ModuleHandle module, TypeId port)
        -> const CommandExport* {
        const auto owner = runtime.Worlds.ModuleBindingOwner(world, module);
        const CommandExport* found = nullptr;
        for (const auto& exported : commands.Exports) {
            if (exported.Port != port) continue;
            const auto owns = [&](ExecutionNodeId id) {
                const auto node = std::find_if(commands.Nodes.begin(),
                    commands.Nodes.end(),
                    [id](const auto& value) { return value.Id == id; });
                return node != commands.Nodes.end() && node->Command.Owner == owner;
            };
            if (!std::all_of(exported.Boundary.Entries.begin(),
                             exported.Boundary.Entries.end(), owns) ||
                !std::all_of(exported.Boundary.Exits.begin(),
                             exported.Boundary.Exits.end(), owns))
                continue;
            Check(found == nullptr, "Module exported a duplicate Command Port.");
            found = &exported;
        }
        return found;
    };
    const auto* commit = findExport(ecs, ecs::StructuralCommitCommandPort);
    const auto* tick = findExport(script, ecs_script::TickCommandPort);
    Check(commit != nullptr && (tick != nullptr) == expectTick,
          "Published World has unexpected Command Port exports.");
    if (!expectTick) return;
    for (const auto from : tick->Boundary.Exits) {
        for (const auto to : commit->Boundary.Entries) {
            Check(std::find_if(commands.Edges.begin(), commands.Edges.end(),
                [&](const auto& edge) {
                    return edge.Dependency == from && edge.Command == to;
                }) != commands.Edges.end(),
                "Published World lacks Tick -> StructuralCommit edge.");
        }
    }
}

void TestPositive(const std::filesystem::path& ecsManifest,
                  const std::filesystem::path& scriptManifest) {
    Probe probe;
    ActiveProbe.store(&probe, std::memory_order_release);
    TempDirectory temp;
    {
        Runtime runtime;
        auto ecsModule = Load(runtime, ecsManifest, temp.Path / "ecs-shadow");
        auto scriptModule = Load(runtime, scriptManifest,
                                 temp.Path / "script-shadow");
        auto created = runtime.Worlds.CreateWorld(
            "Stage2EcsGraph", ValidationMode::Safe, WorldModuleMode::Manual,
            {TickBeforeCommit(scriptModule, ecsModule)});
        Check(static_cast<bool>(created), "Could not create graph World.");
        const auto world = created.Value();
        Check(static_cast<bool>(runtime.Scheduling.Prepare()),
              "Could not prepare graph World topology.");
        auto ecsInstall = Install(runtime, world, ecsModule);
        Check(ecsInstall.State == RuntimeChangeState::Published,
              "Production ECS install failed: " +
                  (ecsInstall.Failure ? std::string(ecsInstall.Failure->Code()) : "unknown"));
        auto scriptInstall = Install(runtime, world, scriptModule);
        Check(scriptInstall.State == RuntimeChangeState::Published,
              "Production ECS Script install failed: " +
                  (scriptInstall.Failure
                       ? std::string(scriptInstall.Failure->Code()) + ": " +
                             std::string(scriptInstall.Failure->Message())
                       : "unknown"));
        CheckPublishedRelation(runtime, world, scriptModule, ecsModule, true);

        // Fixture setup runs between epochs, with no Scheduler command executing.
        const auto ecs = GetControlFixture<ecs::EcsControlApi>(
            runtime, world, ecsModule);
        const auto scripts = GetControlFixture<ecs_script::EcsScriptControlApi>(
            runtime, world, scriptModule);
        auto* ecsWorld = ecs.Api->GetWorld(ecs.Instance);
        auto* scriptWorld = scripts.Api->GetWorld(scripts.Instance);
        Check(ecsWorld != nullptr && scriptWorld != nullptr,
              "Installed Controls did not expose World domains.");
        Check(ecs.Api->Write.QueueCreate(ecsWorld, {}, &probe.Root) ==
                  TYE_ECS_OK_V1 &&
                  !ecs.Api->Read.Alive(ecsWorld, probe.Root),
              "Could not queue a fixture root entity.");
        auto rootCommit = runtime.Scheduling.Run(1);
        Check(rootCommit && !rootCommit.Value().CoreFatal &&
                  ecs.Api->Read.Alive(ecsWorld, probe.Root),
              "ECS did not commit the fixture root entity.");
        auto type = ScriptType(probe);
        Check(scripts.Api->World.RegisterType(scriptWorld, &type) ==
                  TYE_ECS_SCRIPT_OK_V1,
              "Could not register fixture script type.");
        Check(scripts.Api->World.Attach(
                  scriptWorld, &ecs.Api->Read, ecsWorld, type.TypeId,
                  probe.Root, &probe.Script) == TYE_ECS_SCRIPT_OK_V1,
              "Could not attach fixture script.");
        for (int epoch = 0; epoch < 4; ++epoch) {
            auto run = runtime.Scheduling.Run(1);
            Check(run && !run.Value().CoreFatal,
                  "Production ECS/SystemHost graph execution failed.");
        }
        Check(probe.Ticks.load(std::memory_order_acquire) >= 2 &&
                  probe.CommittedOnNextTick.load(std::memory_order_acquire) >= 1 &&
                  ecs.Api->Read.Count(ecsWorld) == 1 +
                      probe.Ticks.load(std::memory_order_acquire) &&
                  probe.Leases.load(std::memory_order_acquire) == 1,
              "Script Tick did not observe the previous epoch's commit: ticks=" +
                  std::to_string(probe.Ticks.load(std::memory_order_acquire)) +
                  " next=" + std::to_string(probe.CommittedOnNextTick.load(
                      std::memory_order_acquire)) +
                  " root=" + std::to_string(probe.Root.Slot) +
                  " script=" + std::to_string(probe.Script.Slot) +
                  " leases=" + std::to_string(probe.Leases.load(
                      std::memory_order_acquire)));

        auto uninstall = runtime.Changes.Uninstall(world, ecsModule);
        if (uninstall) {
            auto refused = Drive(runtime, uninstall.Value());
            Check(refused.State == RuntimeChangeState::Failed && refused.Failure,
                  "ECS uninstall was accepted while Script Tick depends on commit.");
        } else {
            Check(uninstall.GetError().Code() ==
                      "world.command_port_module_missing" ||
                      uninstall.GetError().Code() ==
                          "module.uninstall_dependents_present" ||
                      uninstall.GetError().Code() ==
                          "system_host.command_control_scope_stale",
                  "ECS uninstall failed for an unrelated reason: " +
                      std::string(uninstall.GetError().Code()));
        }
        Check(runtime.Worlds.HasModuleBinding(world, ecsModule) &&
                  runtime.Worlds.HasModuleBinding(world, scriptModule),
              "Failed ECS uninstall changed World module bindings.");
        CheckPublishedRelation(runtime, world, scriptModule, ecsModule, true);
    }
    ActiveProbe.store(nullptr, std::memory_order_release);
    Check(probe.Leases.load(std::memory_order_acquire) == 0,
          "Production Host retirement retained project script code.");
}

void TestMissingPort(const std::filesystem::path& ecsManifest,
                     const std::filesystem::path& scriptManifest) {
    TempDirectory temp;
    Runtime runtime;
    auto ecsModule = Load(runtime, ecsManifest, temp.Path / "ecs-shadow");
    auto scriptModule = Load(runtime, scriptManifest,
                             temp.Path / "script-shadow");
    auto relation = TickBeforeCommit(scriptModule, ecsModule);
    relation.SecondPort = MakeTypeId("test.stage2.missing.commit");
    auto created = runtime.Worlds.CreateWorld(
        "Stage2MissingCommandPort", ValidationMode::Safe,
        WorldModuleMode::Manual, {relation});
    Check(static_cast<bool>(created), "Could not create missing-port World.");
    Check(static_cast<bool>(runtime.Scheduling.Prepare()),
          "Could not prepare missing-port baseline.");
    auto ecsStatus = Install(runtime, created.Value(), ecsModule);
    Check(ecsStatus.State == RuntimeChangeState::Published,
          "ECS-only baseline failed with inactive relation.");
    auto scriptInstall = runtime.Changes.Install(created.Value(), scriptModule);
    if (scriptInstall) {
        auto scriptStatus = Drive(runtime, scriptInstall.Value());
        Check(scriptStatus.State == RuntimeChangeState::Failed &&
                  scriptStatus.Failure &&
                  scriptStatus.Failure->Code() == "world.command_port_export_missing",
              "Missing Command Port was not rejected at Script activation.");
    } else {
        Check(scriptInstall.GetError().Code() ==
                  "world.command_port_export_missing",
              "Missing Command Port was rejected for an unrelated reason: " +
                  std::string(scriptInstall.GetError().Code()));
    }
    Check(runtime.Worlds.HasModuleBinding(created.Value(), ecsModule) &&
              !runtime.Worlds.HasModuleBinding(created.Value(), scriptModule),
          "Failed Script installation changed World module bindings.");
    CheckPublishedRelation(runtime, created.Value(), scriptModule, ecsModule,
                           false);
}

void TestDuplicateRelation(const std::filesystem::path& ecsManifest,
                           const std::filesystem::path& scriptManifest) {
    TempDirectory temp;
    Runtime runtime;
    auto ecsModule = Load(runtime, ecsManifest, temp.Path / "ecs-shadow");
    auto scriptModule = Load(runtime, scriptManifest,
                             temp.Path / "script-shadow");
    const auto relation = TickBeforeCommit(scriptModule, ecsModule);
    auto created = runtime.Worlds.CreateWorld(
        "Stage2DuplicateCommandPort", ValidationMode::Safe,
        WorldModuleMode::Manual, {relation, relation});
    Check(!created &&
              created.GetError().Code() == "world.command_port_dependency_invalid",
          "Duplicate World Command Port relation was accepted.");
}

void TestReloadRepro(const std::filesystem::path& ecsManifest,
                     const std::filesystem::path& scriptManifest,
                     bool includeScript) {
    TempDirectory temp;
    Runtime runtime;
    const auto ecs = Load(runtime, ecsManifest, temp.Path / "ecs-shadow");
    const auto script = includeScript
        ? Load(runtime, scriptManifest, temp.Path / "script-shadow")
        : ModuleHandle{};
    auto created = runtime.Worlds.CreateWorld(
        "Stage2EcsReloadRepro", ValidationMode::Safe,
        WorldModuleMode::Manual,
        includeScript ? std::vector{TickBeforeCommit(script, ecs)}
                      : std::vector<WorldCommandPortDependency>{});
    Check(static_cast<bool>(created), "Reload repro World creation failed.");
    Check(static_cast<bool>(runtime.Scheduling.Prepare()),
          "Reload repro baseline preparation failed.");
    Check(Install(runtime, created.Value(), ecs).State ==
              RuntimeChangeState::Published,
          "Reload repro ECS installation failed.");
    if (includeScript) {
        Check(Install(runtime, created.Value(), script).State ==
                  RuntimeChangeState::Published,
              "Reload repro EcsScript installation failed.");
        CheckPublishedRelation(runtime, created.Value(), script, ecs, true);
    }
    runtime.Changes.DrainRetiredChanges();
    runtime.Scheduling.DrainRetiredPublications();
    auto reload = runtime.Changes.RequestReload(
        created.Value(), includeScript ? script : ecs);
    Check(static_cast<bool>(reload),
          reload ? "" : "Reload repro request failed: " +
              std::string(reload.GetError().Code()));
    std::fprintf(stderr, "stage2_ecs_reload_repro: request accepted\n");
    auto last = RuntimeChangeState::Published;
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::seconds(10);
    while (std::chrono::steady_clock::now() < deadline) {
        runtime.Changes.PrepareControlThread();
        auto status = runtime.Changes.Query(reload.Value());
        if (status.State != last) {
            std::fprintf(stderr, "stage2_ecs_reload_repro: state=%d\n",
                         static_cast<int>(status.State));
            last = status.State;
        }
        if (status.State == RuntimeChangeState::Published) {
            if (includeScript)
                CheckPublishedRelation(runtime, created.Value(), script, ecs,
                                       true);
            return;
        }
        Check(status.State != RuntimeChangeState::Failed,
              "Reload repro failed before publication: " +
                  (status.Failure ? std::string(status.Failure->Code()) : "unknown"));
        if (status.State == RuntimeChangeState::Queued) {
            std::fprintf(stderr, "stage2_ecs_reload_repro: entering Run(1)\n");
            auto run = runtime.Scheduling.Run(
                1, SchedulerEpochPreparationHook{
                    &runtime.Changes,
                    [](void* context) noexcept {
                        static_cast<RuntimeChangeCoordinator*>(context)
                            ->PrepareControlThread();
                        return true;
                    }});
            Check(run && !run.Value().CoreFatal,
                  "Reload repro Scheduler Run failed.");
            runtime.Changes.CompletePublicationsAtEpochBoundary();
            runtime.Changes.PrepareControlThread();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    throw std::runtime_error("Reload repro did not publish in 10 seconds.");
}

int RunBoundedReloadRepro(const std::filesystem::path& ecsManifest,
                          const std::filesystem::path& scriptManifest,
                          bool includeScript) {
    const auto child = fork();
    Check(child >= 0, "Could not fork bounded reload repro.");
    if (child == 0) {
        try {
            TestReloadRepro(ecsManifest, scriptManifest, includeScript);
            std::fprintf(stderr, "stage2_ecs_reload_repro: published\n");
            _exit(0);
        } catch (const std::exception& error) {
            std::fprintf(stderr, "stage2_ecs_reload_repro: %s\n", error.what());
            _exit(1);
        }
    }
    for (int tick = 0; tick < 1500; ++tick) {
        int status = 0;
        const auto observed = waitpid(child, &status, WNOHANG);
        if (observed == child)
            return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
        Check(observed >= 0, "Could not wait for reload repro child.");
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    kill(child, SIGKILL);
    int status = 0;
    waitpid(child, &status, 0);
    std::fprintf(stderr,
                 "stage2_ecs_reload_repro: child timed out after 15 seconds\n");
    return 1;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 3 &&
        !(argc == 4 &&
          (std::string(argv[3]) == "--reload-repro" ||
           std::string(argv[3]) == "--reload-repro-ecs-only")))
        return 2;
    try {
        if (argc == 4)
            return RunBoundedReloadRepro(
                argv[1], argv[2],
                std::string(argv[3]) == "--reload-repro");
        TestPositive(argv[1], argv[2]);
        TestMissingPort(argv[1], argv[2]);
        TestDuplicateRelation(argv[1], argv[2]);
        std::puts("stage2_ecs_graph: tick_commit=ordered missing_port=closed duplicate=rejected uninstall=guarded");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "stage2_ecs_graph: %s\n", error.what());
        return 1;
    }
}
