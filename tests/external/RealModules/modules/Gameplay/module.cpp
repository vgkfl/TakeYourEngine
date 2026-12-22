#include <array>
#include <atomic>
#include <charconv>
#include <cstdlib>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string_view>

#include <Ecs/include/Interface/tye/ecs/EcsApi.hpp>
#include <Ecs/include/Interface/tye/ecs/SceneView.h>
#include <Foundation/include/Interface/tye/foundation/FoundationApi.hpp>
#include <Gameplay/include/Interface/tye/gameplay/GameplayApi.hpp>
#include <AppKitLauncher/include/Interface/tye/launcher/AppKitLauncherApi.hpp>
#include <ModuleManager/include/Support/tye/module/Capability.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleDescriptorBuilder.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include <ResourceManager/include/Support/tye/resource/ResourceClient.hpp>
#include <WorldManager/include/Support/tye/world/WorldSystemHost.hpp>

#ifndef TYE_REAL_MODULE_GENERATION
#define TYE_REAL_MODULE_GENERATION 1
#endif

namespace tye {
template<> struct ResourceViewElementTraits<TyeRealSceneViewElementV1> {
    static constexpr auto ElementFormat = TYE_REAL_SCENE_ELEMENT_FORMAT;
};
}

namespace {

using namespace tye;

std::atomic<std::uint64_t> RunCount{0};
std::atomic<std::uint64_t> EntityCount{0};
std::atomic<std::uint64_t> SceneVersion{0};

struct Scene { static constexpr auto TyeStableTypeName = "tye.real.ecs.scene_resource"; };

struct GameplayCommand final {
    WorldHandle World;
    ResourceReadOnlyLoadDeclaration<Scene> SceneLoad;
    ControlBinding<real::EcsControlApi> Ecs;
    ControlBinding<real::FoundationControlApi> Foundation;
    CapabilityRead<real::FoundationCapabilityApi> Clock;
    ResourcePreparedViewBinding<Scene> SceneBinding;

    explicit GameplayCommand(WorldHandle world) noexcept : World(world) {}

    Result<void> Bind(CommandBindContext& context) {
        auto& world = context.Get<WorldContext>();
        auto ecs = context.Write(world.Get<real::EcsControlApi>());
        if (!ecs) {
            return Result<void>::Failure(ecs.GetError());
        }
        auto foundation =
            context.Read(world.GetStatic<real::FoundationControlApi>());
        if (!foundation) {
            return Result<void>::Failure(foundation.GetError());
        }
        auto clock = context.RequireCapability<real::FoundationCapabilityApi>();
        if (!clock) {
            return Result<void>::Failure(clock.GetError());
        }
        auto loaded = context.DeclareLoadToRead<Scene>("Scenes/main.scene#Main");
        if (!loaded) return Result<void>::Failure(loaded.GetError());
        auto scene = context.DeclareView(loaded.Value(),
            {TYE_REAL_SCENE_VIEW_ID, TYE_REAL_SCENE_VIEW_HASH, TYE_REAL_SCENE_VIEW_VERSION, 0});
        if (!scene) {
            return Result<void>::Failure(scene.GetError());
        }
        Ecs = std::move(ecs).Value();
        Foundation = std::move(foundation).Value();
        Clock = std::move(clock).Value();
        SceneLoad = loaded.Value();
        SceneBinding = std::move(scene).Value();
        return Result<void>::Success();
    }

    CommandResult Run(CommandRunContext& context) noexcept {
        auto ecsResult = context.Write(Ecs);
        auto foundationResult = context.Read(Foundation);
        auto clockResult = context.Read(Clock);
        auto identity = context.Resolve(SceneLoad);
        if (!identity) return CommandResult::Fatal(identity.GetError().Code(), identity.GetError().Message());
        auto sceneResult = context.BorrowView(SceneBinding);
        if (!ecsResult || !foundationResult || !clockResult || !sceneResult) {
            const auto* error = !ecsResult
                                    ? &ecsResult.GetError()
                                    : !foundationResult
                                          ? &foundationResult.GetError()
                                          : !clockResult
                                                ? &clockResult.GetError()
                                                : &sceneResult.GetError();
            return CommandResult::Fatal(error->Code(), error->Message());
        }
        auto ecs = std::move(ecsResult).Value();
        auto foundation = std::move(foundationResult).Value();
        auto scene = std::move(sceneResult).Value();
        auto fields = scene.Array<TyeRealSceneViewElementV1>(TYE_REAL_SCENE_ARRAY_ID, TYE_REAL_SCENE_ELEMENT_FORMAT);
        if (!fields) return CommandResult::Fatal(fields.GetError().Code(), fields.GetError().Message());
        auto count = fields.Value().Count();
        if (!count || count.Value() != 1) return CommandResult::Fatal("real.scene.view_count", "Scene view must contain one element.");
        auto value = fields.Value().Read(0);
        auto revision = scene.Revision();
        auto viewIdentity = scene.Identity();
        if (!viewIdentity || viewIdentity.Value().Index != identity.Value().Index ||
            viewIdentity.Value().Generation != identity.Value().Generation)
            return CommandResult::Fatal("real.scene.view_identity", "Scene Resolve and view identity differ.");
        if (!value || !revision) {
            const auto& error = !value ? value.GetError() : revision.GetError();
            return CommandResult::Fatal(error.Code(), error.Message());
        }
        if (foundation.Api().Generation(foundation.Instance()) !=
                clockResult.Value()->Generation ||
            clockResult.Value()->Generation == 0) {
            return CommandResult::Fatal(
                "real.gameplay.foundation_generation_mismatch",
                "Gameplay resolved inconsistent Foundation Control and Capability generations.");
        }
        for (std::uint32_t index = 0; index < value.Value().SpawnCount; ++index) {
            static_cast<void>(ecs.Api().Create(ecs.Instance()));
        }
        RunCount.fetch_add(1, std::memory_order_relaxed);
        EntityCount.fetch_add(
            value.Value().SpawnCount, std::memory_order_relaxed);
        SceneVersion.store(value.Value().SceneVersion, std::memory_order_release);
        if (const auto* path = std::getenv("TYE_REAL_SCENE_VIEW_TRACE")) {
            if (auto* file = std::fopen(path, "ab")) {
                std::fprintf(file, "%u %u %u %u %llu %u %u\n", World.Index, World.Generation,
                    identity.Value().Index, identity.Value().Generation,
                    static_cast<unsigned long long>(revision.Value()), value.Value().SpawnCount, value.Value().SceneVersion);
                std::fclose(file);
            }
        }
        return CommandResult::Success();
    }
};

class GameplayControl final {
public:
    explicit GameplayControl(const abi::ObjectHostContext& context)
        : _world(context.World),
          _owner(context.Owner, context.CodeGeneration),
          _host("RealGameplay.World", _owner) {
        if (!_world.IsValid() || context.Ports.Context == nullptr) {
            throw std::runtime_error(
                "Gameplay requires a World and Host Port service.");
        }
        const abi::HostPortConnectionRequest portRequest{
            .StructSize = static_cast<std::uint32_t>(sizeof(portRequest)),
            .Port = real::PlatformEventPortType,
            .Scope = abi::ObjectScope::Static,
            .ContractVersion = real::PlatformEventContractVersion,
            .CommandFormatVersion = real::PlatformEventFormatVersion,
            .ContractHash = real::PlatformEventContractHash,
            .CommandFormatHash = real::PlatformEventFormatHash,
            .ConsumerOwner = _owner,
        };
        abi::ModuleError error{};
        if (context.Ports.Connect(
                context.Ports.Context,
                &portRequest,
                &_port,
                &error) == 0) {
            throw std::runtime_error(
                std::string("Gameplay Host Port connection failed: ") +
                error.Code);
        }

        auto update = _host.BeginUpdate();
        const auto command = update.Bind<GameplayCommand>(
            CommandSpec{.Name = "RealGameplay.Tick"},
            _world);
        if (!command ||
            !update.Export<real::PlatformEventPort>(command.Value()) ||
            !update.Commit()) {
            throw std::runtime_error("Gameplay could not publish its Command.");
        }
    }

    std::uint32_t BindControl(
        const abi::ControlBindContext& context,
        abi::ModuleError*) noexcept {
        return context.Scope == abi::ObjectScope::World &&
                       context.World == _world
                   ? 1u
                   : 0u;
    }

    ISystemHost& GetSystemHost() noexcept { return _host; }
    std::uint32_t PrepareQuiesce(
        const abi::ObjectQuiesceContext&,
        abi::ModuleError*) noexcept { return 1; }
    std::uint32_t CommitQuiesce(
        abi::QuiesceTransactionHandle,
        abi::ModuleError*) noexcept { return 1; }
    std::uint32_t AbortQuiesce(
        abi::QuiesceTransactionHandle,
        abi::ModuleError*) noexcept { return 1; }

private:
    WorldHandle _world;
    ModuleGenerationOwner _owner;
    WorldCommandSystemHost _host;
    abi::HostPortConnectionIdentity _port;
};

const real::GameplayTelemetryApi Telemetry{
    sizeof(real::GameplayTelemetryApi),
    TYE_REAL_MODULE_GENERATION,
    []() noexcept { return RunCount.load(std::memory_order_acquire); },
    []() noexcept { return EntityCount.load(std::memory_order_acquire); },
    []() noexcept { return SceneVersion.load(std::memory_order_acquire); },
};

constexpr std::array Dependencies{
    abi::ModuleDependencyDescriptor{
        {"tye.real.ecs", sizeof("tye.real.ecs") - 1},
        {"1.0.0", sizeof("1.0.0") - 1},
        {"3.0.0", sizeof("3.0.0") - 1},
    },
    abi::ModuleDependencyDescriptor{
        {"tye.real.foundation", sizeof("tye.real.foundation") - 1},
        {"1.0.0", sizeof("1.0.0") - 1},
        {"3.0.0", sizeof("3.0.0") - 1},
    },
};
constexpr std::array<abi::StringView, 0> HostServices{};
constexpr std::array<abi::DataTypeDescriptor, 0> DataTypes{};
constexpr std::array Controls{
    abi::MakeHostInjectedControlDescriptor<GameplayControl>(
        MakeTypeId("tye.real.gameplay.control"),
        {"Gameplay World Control", sizeof("Gameplay World Control") - 1},
        0x3493a58e073b6e2dull),
};
constexpr std::array<abi::HostPortDescriptor, 0> HostPorts{};
constexpr std::array RequiredHostPorts{
    abi::HostPortRequirementDescriptor{
        real::PlatformEventPortType,
        {"Platform Event Port", sizeof("Platform Event Port") - 1},
        MakeTypeId("tye.real.gameplay.control"),
        abi::ObjectScope::Static,
        abi::LauncherBindingPolicy::Required,
        0,
        real::PlatformEventContractVersion,
        real::PlatformEventFormatVersion,
        real::PlatformEventContractHash,
        real::PlatformEventFormatHash,
    },
};
constexpr std::array<abi::LauncherDescriptor, 0> Launchers{};
constexpr std::array<abi::ResourceLoaderDescriptor, 0> ResourceLoaders{};
const std::array Capabilities{
    abi::CapabilityDescriptor{
        real::GameplayTelemetryApi::TyeCapabilityId,
        {"Gameplay Telemetry", sizeof("Gameplay Telemetry") - 1},
        real::GameplayTelemetryApi::TyeCapabilityVersion,
        sizeof(real::GameplayTelemetryApi),
        real::GameplayTelemetryApi::TyeCapabilityContractHash,
        &Telemetry,
    },
};

const auto Descriptor = abi::MakeRuntimeModuleDescriptor(
    abi::RuntimeModuleKind::Ordinary,
    {"tye.real.gameplay", sizeof("tye.real.gameplay") - 1},
    {"Real Gameplay", sizeof("Real Gameplay") - 1},
    {"1.0.0", sizeof("1.0.0") - 1},
    Dependencies,
    HostServices,
    DataTypes,
    Controls,
    HostPorts,
    RequiredHostPorts,
    Launchers,
    ResourceLoaders,
    Capabilities);

}  // namespace

TYE_DEFINE_RUNTIME_MODULE(Descriptor)
