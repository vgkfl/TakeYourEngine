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
#include <Ui/include/Interface/tye/ui/GameUiControlApi.hpp>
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
               ("tye-stage2-candidate-host-" + std::to_string(getpid()) +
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
        auto context = Worlds.GetStaticSystemHost().ProvideContext(
            Modules.Capabilities());
        Check(static_cast<bool>(context), "Could not publish capabilities");
        Check(Scheduling.RegisterRootSystemHost(Worlds.GetStaticSystemHost()) &&
                  Scheduling.RegisterScopeProvider(Worlds.ScopeProvider()),
              "Could not connect Scheduler topology");
        auto boundary = Scheduling.SetEpochBoundaryHandler(
            SchedulerEpochBoundaryHandler{
                &Boundary,
                [](void*) noexcept {},
                [](void*) noexcept {},
                {},
                [](void*) noexcept { return true; }});
        Check(static_cast<bool>(boundary), "Could not configure Epoch boundary");
    }
};

void RunEpoch(Runtime& runtime) {
    auto run = runtime.Scheduling.Run(
        1, SchedulerEpochPreparationHook{
               &runtime.Changes,
               [](void* context) noexcept {
                   static_cast<RuntimeChangeCoordinator*>(context)
                       ->PrepareControlThread();
                   return true;
               }});
    Check(run && !run.Value().CoreFatal, "Candidate Host Epoch failed");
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
    throw std::runtime_error("Candidate Runtime change timed out");
}

ModuleHandle Load(Runtime& runtime, const std::filesystem::path& manifest,
                  const std::filesystem::path& shadow) {
    Check(std::filesystem::is_regular_file(manifest),
          "Generated candidate sidecar is missing: " + manifest.string());
    auto loaded = runtime.Modules.LoadDefinitions(ModuleLoadRequest{
        .ShadowDirectory = shadow,
        .InterfaceId = abi::RuntimeModuleInterfaceId,
        .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
        .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
        .WatchSource = false,
        .ManifestPath = manifest});
    Check(static_cast<bool>(loaded),
          loaded ? "" : "Candidate definition load failed: " +
                            std::string(loaded.GetError().Code()) + " " +
                            std::string(loaded.GetError().Message()));
    return loaded.Value();
}

template <TypedControlApi TApi>
struct ControlFixture final {
    const TApi* Api = nullptr;
    void* Instance = nullptr;
};

template <TypedControlApi TApi>
ControlFixture<TApi> GetControl(Runtime& runtime, WorldHandle world,
                                ModuleHandle module) {
    const auto* descriptor = runtime.Modules.GetDescriptor(module);
    Check(descriptor != nullptr, "Installed candidate descriptor is missing");
    const auto found = std::find_if(
        descriptor->Controls.begin(), descriptor->Controls.end(),
        [](const auto& control) { return control.Type == TApi::TyeControlType; });
    Check(found != descriptor->Controls.end() &&
              found->InterfaceVersion == TApi::TyeInterfaceVersion &&
              found->InterfaceSize == sizeof(TApi) &&
              found->ContractHash == TApi::TyeContractHash &&
              found->Interface != nullptr,
          "Candidate Control interface does not match public contract");
    auto* instance = runtime.Worlds.GetLocalOpaque(world, TApi::TyeControlType);
    Check(instance != nullptr, "Candidate World Control is missing");
    return {static_cast<const TApi*>(found->Interface), instance};
}

void CheckPublished(const RuntimeChangeStatus& status, const char* operation) {
    Check(status.State == RuntimeChangeState::Published,
          std::string(operation) + " failed: " +
              (status.Failure ? std::string(status.Failure->Code()) + " " +
                                    std::string(status.Failure->Message())
                              : "unknown"));
}

void ExerciseCandidates(Runtime& runtime, WorldHandle world,
                        const std::array<ModuleHandle, 5>& modules) {
    const auto scene = GetControl<scene_document::SceneDocumentControlApi>(
        runtime, world, modules[0]);
    const auto physics = GetControl<physics::PhysicsControlApi>(
        runtime, world, modules[1]);
    const auto audio = GetControl<audio::AudioControlApi>(
        runtime, world, modules[2]);
    const auto particles = GetControl<particles::ParticlesControlApi>(
        runtime, world, modules[3]);
    const auto ui = GetControl<ui::UiControlApi>(runtime, world, modules[4]);

    scene_document::Node sceneNode{};
    sceneNode.Id = {1, 1};
    sceneNode.Name[0] = 'R';
    const scene_document::DocumentInput document{
        {2, 1}, scene_document::Scene, &sceneNode, 1, nullptr, 0, nullptr, 0};
    Check(scene.Api->Replace(scene.Instance, &document) == scene_document::Ok,
          "Installed SceneDocument could not replace document");

    physics::BodyDesc body{};
    body.Geometry.Radius = 1;
    body.Motion = physics::MotionKind::Dynamic;
    body.Velocity.X = 1;
    physics::BodyHandle bodyHandle{};
    Check(physics.Api->CreateBody(physics.Instance, &body, &bodyHandle) ==
              physics::Ok,
          "Installed Physics could not create body");

    const std::array<float, 2> samples{0.25f, -0.5f};
    audio::ClipHandle clip{};
    audio::VoiceHandle voice{};
    Check(audio.Api->CreateClip(audio.Instance, samples.data(), samples.size(),
                                &clip) == audio::Ok &&
              audio.Api->Play(audio.Instance, clip, 1, &voice) == audio::Ok,
          "Installed Audio could not create/play clip");

    particles::EmitterDesc emitter{};
    emitter.Seed = 1;
    emitter.RatePerSecond = 100;
    emitter.LifetimeTicks = 10;
    particles::EmitterHandle emitterHandle{};
    Check(particles.Api->CreateEmitter(particles.Instance, &emitter,
                                       &emitterHandle) == particles::Ok,
          "Installed Particles could not create emitter");

    ui::NodeDesc node{};
    node.Local = {0, 0, 20, 20};
    node.Focusable = true;
    ui::NodeHandle nodeHandle{};
    Check(ui.Api->CreateNode(ui.Instance, {}, &node, &nodeHandle) == ui::Ok,
          "Installed Ui could not create node");

    const auto gameUi=GetControl<ui::GameUiControlApi>(runtime,world,modules[4]);
    constexpr char gameRml[]="<rml><head><style>body{width:100%;height:100%;background-color:#123456;}</style></head><body/></rml>";
    ui::DocumentDesc gameDesc;gameDesc.Rml={gameRml,sizeof(gameRml)-1};
    gameDesc.SourcePath={"ui/host.rml",11};gameDesc.Width=320;gameDesc.Height=180;
    ui::DocumentHandle gameDocument;
    Check(gameUi.Api->Load(gameUi.Instance,&gameDesc,&gameDocument)==ui::GameUiResult::Ok,
          "Installed RmlUi Control could not load a real document");

    RunEpoch(runtime);

    ui::UiFrameInfo gameFrame;
    Check(gameUi.Api->DescribeFrame(gameUi.Instance,gameDocument,&gameFrame)==ui::GameUiResult::Ok &&
          gameFrame.Vertices && gameFrame.Indices && gameFrame.Batches,
          "Installed RmlUi document did not retain its copied frame across an Epoch");
    Check(gameUi.Api->Close(gameUi.Instance,gameDocument)==ui::GameUiResult::Ok,
          "Installed RmlUi document could not close before module retirement");

    scene_document::SnapshotInfo sceneInfo{};
    Check(scene.Api->Describe(scene.Instance, &sceneInfo) == scene_document::Ok &&
              sceneInfo.Id == document.Id && sceneInfo.NodeCount == 1,
          "SceneDocument state did not survive Epoch");
    Check(physics.Api->Advance(physics.Instance, 10'000, 1) == physics::Ok,
          "Installed Physics fixed step failed");
    physics::SnapshotInfo physicsInfo{};
    Check(physics.Api->DescribeSnapshot(physics.Instance, &physicsInfo) ==
              physics::Ok && physicsInfo.Tick == 1 && physicsInfo.Count == 1,
          "Physics snapshot did not cross Epoch");
    physics::RayHit ray{};
    Check(physics.Api->Raycast(physics.Instance, {0, 5, 0}, {0, -1, 0}, 10, &ray) == physics::Ok &&
          ray.Body == bodyHandle && ray.Normal.Y > .9f &&
          physics.Api->ApplyImpulse(physics.Instance, bodyHandle, {0, 1, 0}) == physics::Ok &&
          physics.Api->SetGravity(physics.Instance, {}) == physics::Ok,
          "Installed Physics v2 queries/impulse/gravity failed");
    std::array<float, 2> mixed{};
    Check(audio.Api->Mix(audio.Instance, mixed.data(), mixed.size()) ==
              audio::Ok && mixed == samples,
          "Installed Audio offline mix failed");
    const std::array<float, 4> stereo{.125f, -.25f, .25f, -.125f};
    audio::VoiceParams voiceParams{};
    voiceParams.Loop = 1;
    Check(audio.Api->CreatePcmClip(audio.Instance, stereo.data(), 2, 2, audio::SampleRate, &clip) == audio::Ok &&
          audio.Api->PlayVoice(audio.Instance, clip, &voiceParams, &voice) == audio::Ok,
          "Installed Audio v2 stereo voice failed");
    std::array<float, 4> stereoOutput{};
    Check(audio.Api->MixStereo(audio.Instance, stereoOutput.data(), 2) == audio::Ok && stereoOutput == stereo,
          "Installed Audio v2 stereo output failed");
#if defined(TYE_TEST_AUDIO_DEVICE)
    Check(audio.Api->OpenDevice(audio.Instance) == audio::Ok &&
          audio.Api->Submit(audio.Instance, 512) == audio::Ok,
          "Installed Audio could not open and queue its device before retirement");
#endif
    Check(particles.Api->Advance(particles.Instance, 10'000, 1) ==
              particles::Ok,
          "Installed Particles fixed step failed");
    particles::SnapshotInfo particleInfo{};
    Check(particles.Api->DescribeSnapshot(particles.Instance, &particleInfo) ==
              particles::Ok && particleInfo.Tick == 1 && particleInfo.Count == 1,
          "Particles snapshot did not cross Epoch");
    ui::NodeHandle hit{};
    Check(ui.Api->HitTest(ui.Instance, 5, 5, &hit) == ui::Ok &&
              hit == nodeHandle,
          "Installed Ui could not hit-test node");

    RunEpoch(runtime);
    Check(runtime.Worlds.GetLocalOpaque(
              world, scene_document::SceneDocumentControlApi::TyeControlType) ==
              scene.Instance &&
              runtime.Worlds.GetLocalOpaque(
                  world, physics::PhysicsControlApi::TyeControlType) ==
                  physics.Instance &&
              runtime.Worlds.GetLocalOpaque(
                  world, audio::AudioControlApi::TyeControlType) ==
                  audio.Instance &&
              runtime.Worlds.GetLocalOpaque(
                  world, particles::ParticlesControlApi::TyeControlType) ==
                  particles.Instance &&
              runtime.Worlds.GetLocalOpaque(
                  world, ui::UiControlApi::TyeControlType) == ui.Instance,
          "Candidate Control instance changed across Epochs");
}

void TestHostInstall(const std::array<std::filesystem::path, 5>& manifests) {
    TempDirectory temp;
    Runtime runtime;
    std::array<ModuleHandle, 5> modules{};
    for (std::size_t i = 0; i < modules.size(); ++i)
        modules[i] = Load(runtime, manifests[i],
                          temp.Path / ("shadow-" + std::to_string(i)));
    auto created = runtime.Worlds.CreateWorld(
        "Stage2CandidateHost", ValidationMode::Safe, WorldModuleMode::Manual);
    Check(static_cast<bool>(created), "Could not create candidate test World");
    const auto world = created.Value();
    Check(static_cast<bool>(runtime.Scheduling.Prepare()),
          "Could not prepare candidate World topology");
    for (const auto module : modules) {
        auto staged = runtime.Changes.Install(world, module);
        Check(static_cast<bool>(staged),
              staged ? "" : "Candidate install could not be staged: " +
                                std::string(staged.GetError().Code()) + " " +
                                std::string(staged.GetError().Message()));
        CheckPublished(Drive(runtime, staged.Value()), "Candidate install");
        Check(runtime.Worlds.HasModuleBinding(world, module),
              "Published candidate is not bound to World");
    }

    ExerciseCandidates(runtime, world, modules);

    // Keep each old DSO resident while the replacement World starts. Jolt's
    // private registry and SDL references must remain generation-independent.
    for (const std::size_t index : {std::size_t(1), std::size_t(2)}) {
        auto oldLease = runtime.Modules.Acquire(modules[index]);
        Check(static_cast<bool>(oldLease), "Could not retain old service generation");
        const auto generation = runtime.Modules.GetCodeGeneration(modules[index]);
        physics::BodyHandle oldBody{};
        audio::ClipHandle oldClip{};
        if (index == 1) {
            const auto control = GetControl<physics::PhysicsControlApi>(runtime, world, modules[index]);
            physics::BodySnapshot body{}; physics::SnapshotInfo info{};
            Check(control.Api->ReadSnapshot(control.Instance, &body, 1, &info) == physics::Ok,
                  "Could not capture old body identity");
            oldBody = body.Handle;
        } else {
            const auto control = GetControl<audio::AudioControlApi>(runtime, world, modules[index]);
            const float sample = .125f;
            Check(control.Api->CreateClip(control.Instance, &sample, 1, &oldClip) == audio::Ok,
                  "Could not capture old clip identity");
        }
        auto reload = runtime.Changes.RequestReload(world, modules[index]);
        Check(static_cast<bool>(reload), "Could not request service reload");
        CheckPublished(Drive(runtime, reload.Value()), "Service reload");
        Check(runtime.Modules.GetCodeGeneration(modules[index]) > generation, "Service generation did not advance");
        if (index == 1) {
            const auto control = GetControl<physics::PhysicsControlApi>(runtime, world, modules[index]);
            auto body = physics::BodyDesc{}; body.Geometry.Radius = .5f; body.Motion = physics::MotionKind::Dynamic;
            physics::BodyHandle fresh{};
            Check(control.Api->DestroyBody(control.Instance, oldBody) == physics::Invalid &&
                  control.Api->CreateBody(control.Instance, &body, &fresh) == physics::Ok &&
                  control.Api->Advance(control.Instance, 10'000, 1) == physics::Ok,
                  "Reloaded Jolt World reused old identity or registry");
        } else {
            const auto control = GetControl<audio::AudioControlApi>(runtime, world, modules[index]);
            audio::VoiceHandle voice{}; audio::AudioStats stats{};
            Check(control.Api->Play(control.Instance, oldClip, 1, &voice) == audio::Invalid &&
                  control.Api->Describe(control.Instance, &stats) == audio::Ok && stats.DeviceOpen == 0 && stats.Clips == 0,
                  "Reloaded Audio retained old clip/device state");
#if defined(TYE_TEST_AUDIO_DEVICE)
            Check(control.Api->OpenDevice(control.Instance) == audio::Ok &&
                  control.Api->Submit(control.Instance, 512) == audio::Ok,
                  "Reloaded Audio device could not start");
#endif
        }
    }
    runtime.Changes.DrainRetiredChanges();
    runtime.Scheduling.DrainRetiredPublications();

    for (const auto module : modules) {
        auto staged = runtime.Changes.Uninstall(world, module);
        Check(static_cast<bool>(staged),
              staged ? "" : "Candidate uninstall could not be staged: " +
                                std::string(staged.GetError().Code()) + " " +
                                std::string(staged.GetError().Message()));
        CheckPublished(Drive(runtime, staged.Value()), "Candidate uninstall");
        Check(!runtime.Worlds.HasModuleBinding(world, module),
              "Retired candidate remained bound to World");
    }
    Check(runtime.Worlds.GetLocalOpaque(
              world, scene_document::SceneDocumentControlApi::TyeControlType) ==
              nullptr &&
              runtime.Worlds.GetLocalOpaque(
                  world, physics::PhysicsControlApi::TyeControlType) == nullptr &&
              runtime.Worlds.GetLocalOpaque(
                  world, audio::AudioControlApi::TyeControlType) == nullptr &&
              runtime.Worlds.GetLocalOpaque(
                  world, particles::ParticlesControlApi::TyeControlType) ==
                  nullptr &&
              runtime.Worlds.GetLocalOpaque(
                  world, ui::UiControlApi::TyeControlType) == nullptr,
          "Retired candidate Control remains available");
    runtime.Changes.DrainRetiredChanges();
    runtime.Scheduling.DrainRetiredPublications();
    for (const auto module : modules) {
        auto staged = runtime.Changes.RequestUnload(module);
        Check(static_cast<bool>(staged),
              staged ? "" : "Candidate unload could not be staged: " +
                                std::string(staged.GetError().Code()) + " " +
                                std::string(staged.GetError().Message()));
        CheckPublished(Drive(runtime, staged.Value()), "Candidate unload");
        Check(!runtime.Modules.IsLoaded(module),
              "Retired candidate generation remained loaded");
    }
    runtime.Changes.DrainRetiredChanges();
    runtime.Scheduling.DrainRetiredPublications();
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 6) {
        std::fprintf(stderr,
                     "usage: HostInstallTest SCENE_SIDECAR PHYSICS_SIDECAR "
                     "AUDIO_SIDECAR PARTICLES_SIDECAR UI_SIDECAR\n");
        return 2;
    }
    try {
        TestHostInstall({argv[1], argv[2], argv[3], argv[4], argv[5]});
        std::puts("candidate Host install, Epoch state and retirement passed");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "candidate Host install: %s\n", error.what());
        return 1;
    }
}
