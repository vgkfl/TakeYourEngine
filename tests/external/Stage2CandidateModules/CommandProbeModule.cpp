#include <Audio/include/Interface/tye/audio/AudioControlApi.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleDescriptorBuilder.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include <Particles/include/Interface/tye/particles/ParticlesControlApi.hpp>
#include <Physics/include/Interface/tye/physics/PhysicsControlApi.hpp>
#include <SceneDocument/include/Interface/tye/scene_document/SceneDocumentControlApi.hpp>
#include <Ui/include/Interface/tye/ui/UiControlApi.hpp>
#include <WorldManager/include/Support/tye/world/WorldSystemHost.hpp>

#include <array>
#include <stdexcept>
#include <utility>

namespace {
using namespace tye;

struct CandidateCommand final {
    ControlBinding<scene_document::SceneDocumentControlApi> Scene;
    ControlBinding<physics::PhysicsControlApi> Physics;
    ControlBinding<audio::AudioControlApi> Audio;
    ControlBinding<particles::ParticlesControlApi> Particles;
    ControlBinding<ui::UiControlApi> Ui;
    bool Executed = false;

    Result<void> Bind(CommandBindContext& context) {
        auto& world = context.Get<WorldContext>();
        auto scene = context.Write(world.Get<scene_document::SceneDocumentControlApi>());
        if (!scene) return Result<void>::Failure(scene.GetError());
        auto physics = context.Write(world.Get<physics::PhysicsControlApi>());
        if (!physics) return Result<void>::Failure(physics.GetError());
        auto audio = context.Write(world.Get<audio::AudioControlApi>());
        if (!audio) return Result<void>::Failure(audio.GetError());
        auto particles = context.Write(world.Get<particles::ParticlesControlApi>());
        if (!particles) return Result<void>::Failure(particles.GetError());
        auto ui = context.Write(world.Get<ui::UiControlApi>());
        if (!ui) return Result<void>::Failure(ui.GetError());
        Scene = std::move(scene).Value();
        Physics = std::move(physics).Value();
        Audio = std::move(audio).Value();
        Particles = std::move(particles).Value();
        Ui = std::move(ui).Value();
        return Result<void>::Success();
    }

    CommandResult Run(CommandRunContext& context) noexcept {
        try {
            auto scene = context.Write(Scene);
            auto physics = context.Write(Physics);
            auto audio = context.Write(Audio);
            auto particles = context.Write(Particles);
            auto ui = context.Write(Ui);
            if (!scene || !physics || !audio || !particles || !ui) {
                const auto& error = !scene ? scene.GetError() :
                    !physics ? physics.GetError() : !audio ? audio.GetError() :
                    !particles ? particles.GetError() : ui.GetError();
                return CommandResult::Fatal(error.Code(), error.Message());
            }
            auto sceneBorrow = std::move(scene).Value();
            auto physicsBorrow = std::move(physics).Value();
            auto audioBorrow = std::move(audio).Value();
            auto particlesBorrow = std::move(particles).Value();
            auto uiBorrow = std::move(ui).Value();
            if (Executed) {
                if (physicsBorrow.Api().Advance(physicsBorrow.Instance(),
                                                10'000, 1) != physics::Ok)
                    return CommandResult::Fatal("candidate.physics", "Physics step failed.");
                return CommandResult::Success();
            }

            scene_document::Node sceneNode{};
            sceneNode.Id = {0x53, 1};
            const scene_document::DocumentInput document{
                {0x53, 2}, scene_document::Scene, &sceneNode, 1,
                nullptr, 0, nullptr, 0};
            if (sceneBorrow.Api().Replace(sceneBorrow.Instance(), &document) !=
                scene_document::Ok)
                return CommandResult::Fatal("candidate.scene", "Scene replacement failed.");

            physics::BodyDesc body{};
            body.Geometry.Radius = 1.0f;
            body.Motion = physics::MotionKind::Dynamic;
            body.Velocity.X = 1.0f;
            physics::BodyHandle bodyHandle{};
            if (physicsBorrow.Api().CreateBody(physicsBorrow.Instance(), &body,
                                               &bodyHandle) != physics::Ok)
                return CommandResult::Fatal("candidate.physics", "Body creation failed.");

            const std::array samples{0.25f, -0.5f};
            audio::ClipHandle clip{};
            if (audioBorrow.Api().CreateClip(audioBorrow.Instance(), samples.data(),
                                              samples.size(), &clip) != audio::Ok)
                return CommandResult::Fatal("candidate.audio", "Clip creation failed.");
            audio::VoiceParams voiceParams{};
            audio::VoiceHandle voiceHandle{};
            std::array<float, 4> stereo{};
            if (audioBorrow.Api().PlayVoice(audioBorrow.Instance(), clip, &voiceParams, &voiceHandle) != audio::Ok ||
                audioBorrow.Api().MixStereo(audioBorrow.Instance(), stereo.data(), 2) != audio::Ok ||
                stereo != std::array<float, 4>{.25f, .25f, -.5f, -.5f})
                return CommandResult::Fatal("candidate.audio", "Authorized stereo voice/mix failed.");

            particles::EmitterDesc emitter{};
            emitter.Seed = 1;
            emitter.RatePerSecond = 100;
            emitter.LifetimeTicks = 10;
            particles::EmitterHandle emitterHandle{};
            if (particlesBorrow.Api().CreateEmitter(particlesBorrow.Instance(),
                                                     &emitter, &emitterHandle) !=
                particles::Ok)
                return CommandResult::Fatal("candidate.particles", "Emitter creation failed.");

            ui::NodeDesc node{};
            node.Local = {0, 0, 20, 20};
            ui::NodeHandle nodeHandle{};
            if (uiBorrow.Api().CreateNode(uiBorrow.Instance(), {}, &node,
                                           &nodeHandle) != ui::Ok)
                return CommandResult::Fatal("candidate.ui", "Ui node creation failed.");
            if (physicsBorrow.Api().Advance(physicsBorrow.Instance(),
                                            10'000, 1) != physics::Ok)
                return CommandResult::Fatal("candidate.physics", "Physics step failed.");
            Executed = true;
            return CommandResult::Success();
        } catch (...) {
            return CommandResult::Fatal("candidate.exception",
                                        "Candidate Command raised an exception.");
        }
    }
};

class CandidateCommandControl final {
public:
    explicit CandidateCommandControl(const abi::ObjectHostContext& context)
        : World(context.World),
          Host("Stage2.CandidateCommand",
               ModuleGenerationOwner{context.Owner, context.CodeGeneration}) {
        if (!World.IsValid()) throw std::invalid_argument("A World is required.");
        auto update = Host.BeginUpdate();
        if (!update.Bind<CandidateCommand>(
                 CommandSpec{.Name = "Stage2.CandidateCommand.FiveWrites"}) ||
            !update.Commit())
            throw std::runtime_error("Candidate Command publication failed.");
    }

    ISystemHost& GetSystemHost() noexcept { return Host; }
    std::uint32_t BindControl(const abi::ControlBindContext& context,
                              abi::ModuleError*) noexcept {
        return context.Scope == abi::ObjectScope::World && context.World == World;
    }
    std::uint32_t PrepareQuiesce(const abi::ObjectQuiesceContext&,
                                 abi::ModuleError*) noexcept { return 1; }
    std::uint32_t CommitQuiesce(abi::QuiesceTransactionHandle,
                                abi::ModuleError*) noexcept { return 1; }
    std::uint32_t AbortQuiesce(abi::QuiesceTransactionHandle,
                               abi::ModuleError*) noexcept { return 1; }

private:
    WorldHandle World;
    WorldCommandSystemHost Host;
};

constexpr std::array Dependencies{
    abi::ModuleDependencyDescriptor{{"tye.scene_document", 18},
                                    {"0.1.0", 5}, {"2.0.0", 5}},
    abi::ModuleDependencyDescriptor{{"tye.physics", 11},
                                    {"0.1.0", 5}, {"2.0.0", 5}},
    abi::ModuleDependencyDescriptor{{"tye.audio", 9},
                                    {"0.1.0", 5}, {"2.0.0", 5}},
    abi::ModuleDependencyDescriptor{{"tye.particles", 13},
                                    {"1.0.0", 5}, {"2.0.0", 5}},
    abi::ModuleDependencyDescriptor{{"tye.ui", 6},
                                    {"0.1.0", 5}, {"2.0.0", 5}},
};
constexpr std::array<abi::StringView, 0> HostServices{};
constexpr std::array<abi::DataTypeDescriptor, 0> DataTypes{};
const std::array Controls{
    abi::MakeHostInjectedControlDescriptor<CandidateCommandControl>(
        MakeTypeId("tye.stage2.candidate_command.control"),
        {"Stage2 Candidate Command Control", 32},
        0x9a8b88b2a49457c1ull),
};
constexpr std::array<abi::LauncherDescriptor, 0> Launchers{};
constexpr std::array<abi::ResourceLoaderDescriptor, 0> ResourceLoaders{};
constexpr std::array<abi::CapabilityDescriptor, 0> Capabilities{};

const auto Descriptor = abi::MakeRuntimeModuleDescriptor(
    abi::RuntimeModuleKind::Ordinary,
    {"tye.stage2.candidate_command", 28},
    {"Stage2 Candidate Command", 24},
    {"1.0.0", 5}, Dependencies, HostServices, DataTypes, Controls,
    Launchers, ResourceLoaders, Capabilities);
}  // namespace

TYE_DEFINE_RUNTIME_MODULE(Descriptor)
