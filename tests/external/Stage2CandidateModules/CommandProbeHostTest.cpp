#include "../../fixtures/ExplicitResourceTestBudget.hpp"

#include <Audio/include/Interface/tye/audio/AudioControlApi.hpp>
#include <Executor/include/coreOnly/tye/executor/Executor.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <Particles/include/Interface/tye/particles/ParticlesControlApi.hpp>
#include <Physics/include/Interface/tye/physics/PhysicsControlApi.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeChangeCoordinator.hpp>
#include <SceneDocument/include/Interface/tye/scene_document/SceneDocumentControlApi.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/Scheduler.hpp>
#include <Ui/include/Interface/tye/ui/UiControlApi.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldManager.hpp>
#include <common/include/coreOnly/tye/common/EventLog.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <thread>
#include <unistd.h>

namespace {
using namespace tye;

void Check(bool condition, std::string_view message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

struct TempDirectory final {
    std::filesystem::path Path;
    TempDirectory()
        : Path(std::filesystem::temp_directory_path() /
               ("tye-stage2-candidate-command-" + std::to_string(getpid()) +
                "-" + std::to_string(
                    std::chrono::steady_clock::now().time_since_epoch().count()))) {
        std::filesystem::create_directories(Path);
    }
    ~TempDirectory() {
        std::error_code error;
        std::filesystem::remove_all(Path, error);
    }
};

struct Runtime final {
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
        Check(static_cast<bool>(Worlds.GetStaticSystemHost().ProvideContext(
                  Modules.Capabilities())), "Could not publish capabilities");
        Check(Scheduling.RegisterRootSystemHost(Worlds.GetStaticSystemHost()) &&
                  Scheduling.RegisterScopeProvider(Worlds.ScopeProvider()),
              "Could not connect Scheduler topology");
        Check(static_cast<bool>(Scheduling.SetEpochBoundaryHandler(
                  SchedulerEpochBoundaryHandler{
                      &Boundary, [](void*) noexcept {}, [](void*) noexcept {},
                      {}, [](void*) noexcept { return true; }})),
              "Could not configure Epoch boundary");
    }
};

void RunEpoch(Runtime& runtime) {
    auto result = runtime.Scheduling.Run(
        1, SchedulerEpochPreparationHook{
               &runtime.Changes,
               [](void* context) noexcept {
                   static_cast<RuntimeChangeCoordinator*>(context)
                       ->PrepareControlThread();
                   return true;
               }});
    Check(result && !result.Value().CoreFatal,
          "Candidate Command Host Epoch failed");
    static_cast<void>(runtime.Changes.CompletePublicationsAtEpochBoundary());
    runtime.Changes.PrepareControlThread();
}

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
        if (status.State == RuntimeChangeState::Queued) RunEpoch(runtime);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    throw std::runtime_error("Candidate Command change timed out");
}

void CheckPublished(const RuntimeChangeStatus& status, const char* operation) {
    Check(status.State == RuntimeChangeState::Published,
          std::string(operation) + " failed: " +
              (status.Failure ? std::string(status.Failure->Code()) + " " +
                                    std::string(status.Failure->Message()) : "unknown"));
}

ModuleHandle Load(Runtime& runtime, const std::filesystem::path& manifest,
                  const std::filesystem::path& shadow) {
    Check(std::filesystem::is_regular_file(manifest),
          "Generated sidecar is missing: " + manifest.string());
    auto loaded = runtime.Modules.LoadDefinitions(ModuleLoadRequest{
        .ShadowDirectory = shadow,
        .InterfaceId = abi::RuntimeModuleInterfaceId,
        .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
        .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
        .WatchSource = false,
        .ManifestPath = manifest});
    Check(static_cast<bool>(loaded),
          loaded ? "" : "Definition load failed: " +
                            std::string(loaded.GetError().Code()) + " " +
                            std::string(loaded.GetError().Message()));
    return loaded.Value();
}

template <TypedControlApi TApi>
std::pair<const TApi*, void*> GetControl(Runtime& runtime, WorldHandle world,
                                         ModuleHandle module) {
    const auto* descriptor = runtime.Modules.GetDescriptor(module);
    Check(descriptor != nullptr, "Candidate descriptor is missing");
    const auto found = std::find_if(
        descriptor->Controls.begin(), descriptor->Controls.end(),
        [](const auto& item) { return item.Type == TApi::TyeControlType; });
    Check(found != descriptor->Controls.end() &&
              found->InterfaceVersion == TApi::TyeInterfaceVersion &&
              found->InterfaceSize == sizeof(TApi) &&
              found->ContractHash == TApi::TyeContractHash &&
              found->Interface != nullptr,
          "Candidate Control public contract differs");
    auto* instance = runtime.Worlds.GetLocalOpaque(world, TApi::TyeControlType);
    Check(instance != nullptr, "Candidate World Control is missing");
    return {static_cast<const TApi*>(found->Interface), instance};
}

void CheckCommandGraph(Runtime& runtime, WorldHandle world, ModuleHandle command) {
    auto units = runtime.Scheduling.SnapshotActivePlanUnits();
    Check(static_cast<bool>(units), "Could not inspect Scheduler plan");
    const auto unit = std::find_if(
        units.Value().begin(), units.Value().end(), [&](const auto& item) {
            return item->Id() == runtime.Worlds.PlanUnitOf(world);
        });
    Check(unit != units.Value().end(), "Candidate World plan was not published");
    const auto owner = runtime.Worlds.ModuleBindingOwner(world, command);
    const auto& nodes = (*unit)->Commands().Nodes;
    Check(std::count_if(nodes.begin(), nodes.end(), [&](const auto& node) {
              return node.Command.Owner == owner;
          }) == 1,
          "Candidate Command is not exactly one active DAG node");
}

void CheckEffects(Runtime& runtime, WorldHandle world,
                  const std::array<ModuleHandle, 6>& modules,
                  std::uint64_t expectedTick) {
    const auto [sceneApi, scene] =
        GetControl<scene_document::SceneDocumentControlApi>(runtime, world,
                                                             modules[0]);
    scene_document::SnapshotInfo sceneInfo{};
    Check(sceneApi->Describe(scene, &sceneInfo) == scene_document::Ok &&
              sceneInfo.Id == scene_document::AuthoredId{0x53, 2} &&
              sceneInfo.NodeCount == 1,
          "DAG Command did not write SceneDocument");

    const auto [physicsApi, physics] =
        GetControl<physics::PhysicsControlApi>(runtime, world, modules[1]);
    physics::SnapshotInfo physicsInfo{};
    Check(physicsApi->DescribeSnapshot(physics, &physicsInfo) == physics::Ok &&
              physicsInfo.Count == 1 && physicsInfo.Tick == expectedTick,
          "DAG Command did not write Physics");

    const auto [audioApi, audio] =
        GetControl<audio::AudioControlApi>(runtime, world, modules[2]);
    audio::AudioStats audioInfo{};
    Check(audioApi->Describe(audio, &audioInfo) == audio::Ok &&
              audioInfo.Clips == 1,
          "DAG Command did not write Audio");

    const auto [particlesApi, particles] =
        GetControl<particles::ParticlesControlApi>(runtime, world, modules[3]);
    if (expectedTick == 1)
        Check(particlesApi->Advance(particles, 10'000, 1) == particles::Ok,
              "Particles snapshot advancement failed");
    particles::SnapshotInfo particleInfo{};
    Check(particlesApi->DescribeSnapshot(particles, &particleInfo) ==
              particles::Ok && particleInfo.Count == 1,
          "DAG Command did not write Particles");

    const auto [uiApi, ui] =
        GetControl<ui::UiControlApi>(runtime, world, modules[4]);
    ui::SnapshotInfo uiInfo{};
    Check(uiApi->DescribeSnapshot(ui, &uiInfo) == ui::Ok && uiInfo.Count == 1,
          "DAG Command did not write Ui");
}

void Test(const std::array<std::filesystem::path, 6>& manifests) {
    TempDirectory temp;
    Runtime runtime;
    std::array<ModuleHandle, 6> modules{};
    for (std::size_t i = 0; i < modules.size(); ++i)
        modules[i] = Load(runtime, manifests[i],
                          temp.Path / ("shadow-" + std::to_string(i)));
    auto created = runtime.Worlds.CreateWorld(
        "Stage2CandidateCommand", ValidationMode::Safe, WorldModuleMode::Manual);
    Check(static_cast<bool>(created), "Could not create Candidate World");
    const auto world = created.Value();
    Check(static_cast<bool>(runtime.Scheduling.Prepare()),
          "Could not prepare Candidate Scheduler");
    for (const auto module : modules) {
        auto staged = runtime.Changes.Install(world, module);
        Check(static_cast<bool>(staged), "Candidate install could not be staged");
        CheckPublished(Drive(runtime, staged.Value()), "Candidate install");
        Check(runtime.Worlds.HasModuleBinding(world, module),
              "Candidate install was not published");
    }
    CheckCommandGraph(runtime, world, modules[5]);
    RunEpoch(runtime);
    CheckEffects(runtime, world, modules, 1);
    RunEpoch(runtime);
    CheckEffects(runtime, world, modules, 2);

    for (auto it = modules.rbegin(); it != modules.rend(); ++it) {
        auto staged = runtime.Changes.Uninstall(world, *it);
        Check(static_cast<bool>(staged), "Candidate uninstall could not be staged");
        CheckPublished(Drive(runtime, staged.Value()), "Candidate uninstall");
        Check(!runtime.Worlds.HasModuleBinding(world, *it),
              "Retired Candidate remains bound");
    }
    runtime.Changes.DrainRetiredChanges();
    runtime.Scheduling.DrainRetiredPublications();
    for (auto it = modules.rbegin(); it != modules.rend(); ++it) {
        auto staged = runtime.Changes.RequestUnload(*it);
        Check(static_cast<bool>(staged), "Candidate unload could not be staged");
        CheckPublished(Drive(runtime, staged.Value()), "Candidate unload");
        Check(!runtime.Modules.IsLoaded(*it), "Candidate generation remains loaded");
    }
    runtime.Changes.DrainRetiredChanges();
    runtime.Scheduling.DrainRetiredPublications();
}
}  // namespace

int main(int argc, char** argv) {
    if (argc != 7) {
        std::fprintf(stderr,
                     "usage: CommandProbeHostTest SCENE PHYSICS AUDIO PARTICLES UI COMMAND\n");
        return 2;
    }
    try {
        Test({argv[1], argv[2], argv[3], argv[4], argv[5], argv[6]});
        std::puts("candidate Command DAG Bind/Run, five writes and retirement passed");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "candidate Command Host: %s\n", error.what());
        return 1;
    }
}
