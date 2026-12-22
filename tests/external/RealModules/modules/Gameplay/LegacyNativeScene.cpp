// The legacy Scene path exercises native leases across Gameplay generations.
#include <array>
#include <atomic>
#include <charconv>
#include <cstdlib>
#include <cstdint>
#include <stdexcept>
#include <string_view>

#include <Ecs/include/Interface/tye/ecs/EcsApi.hpp>
#include <Foundation/include/Interface/tye/foundation/FoundationApi.hpp>
#include <Gameplay/include/Interface/tye/gameplay/GameplayApi.hpp>
#include <AppKitLauncher/include/Interface/tye/launcher/AppKitLauncherApi.hpp>
#include <ModuleManager/include/Support/tye/module/Capability.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleDescriptorBuilder.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include <ResourceManager/include/Support/tye/resource/ResourceClient.hpp>
#include <ResourceManager/include/Support/tye/resource/ResourceCatalogAuthor.hpp>
#include <ResourceManager/include/Interface/tye/resource/ResourceCodecProviderCApi.h>
#include <resources/include/Support/tye/scene/SceneResourceData.hpp>
#include <WorldManager/include/Support/tye/world/WorldSystemHost.hpp>

#ifndef TYE_REAL_MODULE_GENERATION
#define TYE_REAL_MODULE_GENERATION 1
#endif

namespace {

using namespace tye;

std::atomic<std::uint64_t> RunCount{0};
std::atomic<std::uint64_t> EntityCount{0};
std::atomic<std::uint64_t> SceneVersion{0};

std::uint32_t ReadEnvironmentNumber(const char* name) {
    const auto* value = std::getenv(name);
    if (value == nullptr || *value == '\0') return 0;
    std::uint32_t result = 0;
    const std::string_view text(value);
    const auto parsed = std::from_chars(
        text.data(), text.data() + text.size(), result);
    return parsed.ec == std::errc{} ? result : 0;
}

struct GameplayCommand final {
    abi::ResourceHostApi Resources{};
    Handle<real::SceneResource> Scene;
    ControlBinding<real::EcsControlApi> Ecs;
    ControlBinding<real::FoundationControlApi> Foundation;
    CapabilityRead<real::FoundationCapabilityApi> Clock;
    ResourcePreparedReadBinding<real::SceneResource> OwnedScene;

    GameplayCommand(
        abi::ResourceHostApi resources,
        Handle<real::SceneResource> scene) noexcept
        : Resources(resources), Scene(scene) {}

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
        if (Scene.IsValid()) {
            auto scene = context.Read<real::SceneResource>(Resources, Scene);
            if (!scene && scene.GetError().Code() == "resource.lease_contract_mismatch")
                return Result<void>::Failure("legacy.foreign_native", "Host-owned Scene rejected at Bind");
            if (!scene) return Result<void>::Failure(scene.GetError());
            return Result<void>::Failure("legacy.unexpected_grant", "Foreign native Scene was granted");
        }
        auto source = context.DeclareLoadToRead<real::SceneResource>("Scenes/main.scene#Main");
        if (!source) return Result<void>::Failure(source.GetError());
        auto scene = context.Read(source.Value());
        if (!scene) return Result<void>::Failure(scene.GetError());
        OwnedScene = std::move(scene).Value();
        Ecs = std::move(ecs).Value();
        Foundation = std::move(foundation).Value();
        Clock = std::move(clock).Value();
        return Result<void>::Success();
    }

    CommandResult Run(CommandRunContext& context) noexcept {
        auto ecsResult = context.Write(Ecs);
        auto foundationResult = context.Read(Foundation);
        auto clockResult = context.Read(Clock);
        auto sceneResult = context.Read(OwnedScene);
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
        if (foundation.Api().Generation(foundation.Instance()) !=
                clockResult.Value()->Generation ||
            clockResult.Value()->Generation == 0) {
            return CommandResult::Fatal(
                "real.gameplay.foundation_generation_mismatch",
                "Gameplay resolved inconsistent Foundation Control and Capability generations.");
        }
        for (std::uint32_t index = 0; index < scene->SpawnCount; ++index) {
            static_cast<void>(ecs.Api().Create(ecs.Instance()));
        }
        RunCount.fetch_add(1, std::memory_order_relaxed);
        EntityCount.fetch_add(
            scene->SpawnCount, std::memory_order_relaxed);
        SceneVersion.store(scene->SceneVersion, std::memory_order_release);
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
        const auto index = ReadEnvironmentNumber("TYE_REAL_SCENE_INDEX");
        const auto generation =
            ReadEnvironmentNumber("TYE_REAL_SCENE_GENERATION");
        if (generation) _scene = Handle<real::SceneResource>{index, generation};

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
            context.Resources,
            _scene);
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
    Handle<real::SceneResource> _scene;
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

const auto Descriptor = [] {
    auto result = abi::MakeRuntimeModuleDescriptor(
        abi::RuntimeModuleKind::Ordinary,
        {"tye.real.gameplay", sizeof("tye.real.gameplay") - 1},
        {"Real Gameplay", sizeof("Real Gameplay") - 1},
        {"1.0.0", sizeof("1.0.0") - 1},
        Dependencies, HostServices, DataTypes, Controls, HostPorts,
        RequiredHostPorts, Launchers, ResourceLoaders, Capabilities);
    static constexpr std::array<abi::StringView, 1> required{{{"access-grant", 12}}};
    result.AsyncPresent = 1;
    result.Async = abi::MakeDefaultAsyncCapability();
    result.Async.RequiredFeatures = required.data();
    result.Async.RequiredFeatureCount = required.size();
    result.Async.SynchronousFallback = 0;
    static const auto requests = abi::AuthorHostRequests(result.Async);
    result.HostRequests = requests.data();
    result.HostRequestCount = requests.size();
    return result;
}();

}  // namespace

TYE_RUNTIME_MODULE_EXPORT std::uint32_t TYE_ABI_CALL TYE_LoadModuleBootstrap_v1(
    const TyeModuleBootstrapV1* bootstrap, TyeModuleRootV15* module,
    std::uint32_t bytes, TyeAbiModuleError* error) {
    if (!abi::ExportRuntimeModuleC(bootstrap, module, bytes, error, Descriptor, TYE_RUNTIME_MODULE_BUILD_ID)) return 0;
    if (std::getenv("TYE_REAL_SCENE_GENERATION")) return 1;
    // Each generation owns the C++ object it reads, even during replacement.
    static const SceneResourceData<1> data;
    static resource_author::CatalogCodec codec(data, RuntimeTypeRequestOf<real::SceneResource>(), data.Schema().Name);
    TyeAbiResourceCodecRegistrationV1 registration{};
    registration.StructSize = sizeof(registration);
    registration.CodecId = MakeTypeId("legacy.scene.codec");
    registration.Representation = MakeTypeId("legacy.scene.native");
    registration.Recipe = MakeTypeId("legacy.scene.recipe");
    registration.NativeType = resource_detail::NativeTypeToken<real::SceneResource>();
    registration.Codec = codec.Api();
    const auto* host = TyeQueryModuleLoadServicesV1(bootstrap, error);
    TyeAbiResourceCodecProviderHostV1 api{};
    TyeAbiHostExtensionRequest query{};
    query.StructSize = sizeof(query); query.MinimumVersion = 1;
    query.MinimumStructSize = sizeof(api); query.InterfaceId = TYE_ABI_RESOURCE_CODEC_PROVIDER_ID;
    query.ContractHash = TYE_ABI_RESOURCE_CODEC_PROVIDER_HASH; query.Scope = TYE_ABI_HOST_SCOPE_MODULE_LOAD;
    if (!host || !host->Extensions.QueryExtension(host->Extensions.Context, &query, &api, sizeof(api), error) ||
        !api.Register(api.Context, &registration, error)) { *module = {}; return 0; }
    return 1;
}
