#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <stdexcept>

#include <Ecs/include/Interface/tye/ecs/EcsApi.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleDescriptorBuilder.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include <WorldManager/include/Support/tye/world/WorldSystemHost.hpp>

#ifndef TYE_REAL_MODULE_GENERATION
#define TYE_REAL_MODULE_GENERATION 1
#endif

namespace {

using namespace tye;

class EcsControl;

struct EcsTickCommand final {
    EcsControl* Control = nullptr;
    Result<void> Bind(CommandBindContext&) { return Result<void>::Success(); }
    CommandResult Run(CommandRunContext&) noexcept;
};

class EcsControl final {
public:
    explicit EcsControl(const abi::ObjectHostContext& context)
        : _world(context.World),
          _host(
              "RealEcs.World",
              ModuleGenerationOwner{context.Owner, context.CodeGeneration}) {
        if (!_world.IsValid()) {
            throw std::runtime_error("ECS requires a World-scoped host context.");
        }
        auto update = _host.BeginUpdate();
        const auto command = update.Bind<EcsTickCommand>(
            CommandSpec{.Name = "RealEcs.Maintenance"}, this);
        if (!command || !update.Commit()) {
            throw std::runtime_error("ECS could not publish its maintenance Command.");
        }
    }

    real::EntityHandle Create() noexcept {
        const auto value = _next.fetch_add(1, std::memory_order_relaxed);
        _count.fetch_add(1, std::memory_order_relaxed);
        return real::EntityHandle{
            static_cast<std::uint32_t>(value),
            _world.Generation == 0 ? 1u : _world.Generation};
    }

    void Tick() noexcept { _ticks.fetch_add(1, std::memory_order_relaxed); }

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

    std::uint32_t CaptureState(
        abi::ObjectStateWriter& writer,
        abi::ModuleError*) const noexcept {
        const std::uint64_t values[3]{
            _next.load(std::memory_order_acquire),
            _count.load(std::memory_order_acquire),
            _ticks.load(std::memory_order_acquire)};
        return writer.Write(writer.UserData, values, sizeof(values));
    }

    std::uint32_t RestoreState(
        const abi::ObjectStateReader& reader,
        abi::ModuleError* error) noexcept {
        if (reader.Data == nullptr || reader.Size != sizeof(std::uint64_t) * 3) {
            abi::SetModuleError(
                error,
                "real.ecs.state_incompatible",
                "ECS state does not match the frozen migration schema.");
            return 0;
        }
        std::uint64_t values[3]{};
        std::memcpy(values, reader.Data, sizeof(values));
        _next.store(values[0], std::memory_order_release);
        _count.store(values[1], std::memory_order_release);
        _ticks.store(values[2], std::memory_order_release);
        return 1;
    }

    std::uint64_t Count() const noexcept {
        return _count.load(std::memory_order_acquire);
    }

private:
    WorldHandle _world;
    WorldCommandSystemHost _host;
    std::atomic<std::uint64_t> _next{1};
    std::atomic<std::uint64_t> _count{0};
    std::atomic<std::uint64_t> _ticks{0};
};

CommandResult EcsTickCommand::Run(CommandRunContext&) noexcept {
    if (Control == nullptr) {
        return CommandResult::Fatal(
            "real.ecs.control_missing",
            "The ECS maintenance Command lost its World Control.");
    }
    Control->Tick();
    return CommandResult::Success();
}

constexpr real::EcsControlApi EcsInterface{
    .Create = [](void* instance) noexcept {
        return static_cast<EcsControl*>(instance)->Create();
    },
    .Count = [](const void* instance) noexcept {
        return static_cast<const EcsControl*>(instance)->Count();
    },
    .Generation = [](const void*) noexcept {
        return static_cast<std::uint32_t>(TYE_REAL_MODULE_GENERATION);
    },
};

constexpr std::array<abi::ModuleDependencyDescriptor, 0> Dependencies{};
constexpr std::array<abi::StringView, 0> HostServices{};
constexpr std::array<abi::DataTypeDescriptor, 0> DataTypes{};
constexpr std::array Controls{
    abi::MakeHostInjectedTypedControlDescriptor<EcsControl>(
        real::EcsControlApi::TyeControlType,
        {"ECS World Control", sizeof("ECS World Control") - 1},
        abi::ObjectScope::World,
        abi::ControlAccessRead | abi::ControlAccessWrite,
        real::EcsControlApi::TyeInterfaceVersion,
        sizeof(real::EcsControlApi),
        real::EcsControlApi::TyeContractHash,
        &EcsInterface),
};
constexpr std::array<abi::LauncherDescriptor, 0> Launchers{};
constexpr std::array<abi::ResourceLoaderDescriptor, 0> ResourceLoaders{};
constexpr std::array<abi::CapabilityDescriptor, 0> Capabilities{};

const auto Descriptor = abi::MakeRuntimeModuleDescriptor(
    abi::RuntimeModuleKind::Ordinary,
    {"tye.real.ecs", sizeof("tye.real.ecs") - 1},
    {"Real ECS", sizeof("Real ECS") - 1},
    {"1.0.0", sizeof("1.0.0") - 1},
    Dependencies,
    HostServices,
    DataTypes,
    Controls,
    Launchers,
    ResourceLoaders,
    Capabilities);

}  // namespace

#include "SceneCodec.hpp"

TYE_RUNTIME_MODULE_EXPORT std::uint32_t TYE_ABI_CALL TYE_LoadModuleBootstrap_v1(
    const TyeModuleBootstrapV1* bootstrap, TyeModuleRootV15* module,
    std::uint32_t outputBytes, TyeAbiModuleError* error) {
    if (!tye::abi::ExportRuntimeModuleC(bootstrap, module, outputBytes, error, Descriptor, TYE_RUNTIME_MODULE_BUILD_ID)) return 0;
    const auto* host = TyeQueryModuleLoadServicesV1(bootstrap, error);
    if (!host) { *module = {}; return 0; }
    if (module->Instance || module->Destroy) {
        tye::abi::SetCAbiModuleError(error, "real.scene.instance_conflict", "Module adapter already owns an instance.");
        return 0;
    }
    try {
        auto owner = std::make_unique<SceneCodecOwner>();
        auto view = owner->View();
        TyeAbiResourceViewRegistrationV1 registration{};
        registration.StructSize = sizeof(registration); registration.ContractCount = 1;
        registration.Codec.StructSize = sizeof(registration.Codec);
        registration.Codec.CodecId = TYE_REAL_SCENE_CODEC_ID;
        registration.Codec.Representation = TYE_REAL_SCENE_REPRESENTATION;
        registration.Codec.Recipe = TYE_REAL_SCENE_RECIPE;
        registration.Codec.Codec = owner->Codec.Api();
        registration.Contracts = &view; // Host copies metadata before returning.
        TyeAbiResourceViewProviderHostV1 api{};
        TyeAbiHostExtensionRequest query{};
        query.StructSize = sizeof(query); query.MinimumVersion = 1;
        query.MinimumStructSize = sizeof(api); query.InterfaceId = TYE_ABI_RESOURCE_VIEW_PROVIDER_ID;
        query.ContractHash = TYE_ABI_RESOURCE_VIEW_PROVIDER_HASH; query.Scope = TYE_ABI_HOST_SCOPE_MODULE_LOAD;
        if (!host->Extensions.QueryExtension(host->Extensions.Context, &query, &api, sizeof(api), error) ||
            !api.Register(api.Context, &registration, error)) { *module = {}; return 0; }
        module->Instance = owner.release();
        module->Destroy = [](void* p) { delete static_cast<SceneCodecOwner*>(p); };
        return 1;
    } catch (...) {
        *module = {};
        tye::abi::SetCAbiModuleError(error, "real.scene.owner_allocation", "Scene codec owner allocation failed.");
        return 0;
    }
}
