#import <AppKit/AppKit.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <stdexcept>
#include <thread>

#include <AppKitLauncher/include/Interface/tye/launcher/AppKitLauncherApi.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleDescriptorBuilder.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include <Scheduler/include/Interface/tye/system/SystemHost.hpp>
#include <WorldManager/include/Support/tye/world/WorldCommand.hpp>
#include <WorldManager/include/Support/tye/world/WorldSystemHost.hpp>

#ifndef TYE_REAL_MODULE_GENERATION
#define TYE_REAL_MODULE_GENERATION 1
#endif

namespace {

using namespace tye;

std::atomic<std::uint64_t> BackendProbeCount{0};

void ProbeAppKit() noexcept {
    @autoreleasepool {
        if (NSClassFromString(@"NSScreen") != Nil &&
            [NSColorSpace genericRGBColorSpace] != nil) {
            BackendProbeCount.fetch_add(1, std::memory_order_relaxed);
        }
    }
}

struct PlatformCommand final {
    Result<void> Bind(CommandBindContext&) { return Result<void>::Success(); }
    CommandResult Run(CommandRunContext&) noexcept {
        BackendProbeCount.fetch_add(1, std::memory_order_relaxed);
        return CommandResult::Success();
    }
};

template <TypeId LauncherType, TypeId PortType, typename PortTag>
class AppKitLauncher final : public ISystemHostProvider {
public:
    explicit AppKitLauncher(const abi::ObjectHostContext& context)
        : _owner(context.Owner, context.CodeGeneration),
          _host("RealLauncher.AppKit", _owner) {
        if (context.World.IsValid() || context.LauncherBinding != nullptr ||
            context.Ports.Context == nullptr) {
            throw std::runtime_error("AppKit Launcher received an invalid context.");
        }
        ProbeAppKit();
        auto update = _host.BeginUpdate();
        const auto command = update.template Bind<PlatformCommand>(
            CommandSpec{.Name = "RealLauncher.PlatformEvents"});
        if (!command ||
            !update.template Export<PortTag>(command.Value()) ||
            !update.Commit()) {
            throw std::runtime_error("AppKit Launcher could not export its Port.");
        }
        const abi::HostPortRegistrationRequest request{
            .StructSize = static_cast<std::uint32_t>(sizeof(request)),
            .Scope = abi::ObjectScope::Static,
            .Port = PortType,
            .ProviderObject = LauncherType,
            .ContractVersion = real::PlatformEventContractVersion,
            .CommandFormatVersion = real::PlatformEventFormatVersion,
            .ContractHash = real::PlatformEventContractHash,
            .CommandFormatHash = real::PlatformEventFormatHash,
            .ProviderOwner = _owner,
        };
        abi::ModuleError error{};
        if (context.Ports.Register(
                context.Ports.Context, &request, &_port, &error) == 0) {
            throw std::runtime_error(
                std::string("AppKit Launcher Port registration failed: ") +
                error.Code);
        }
        _pump = std::jthread([this](std::stop_token stop) {
            while (!stop.stop_requested()) {
                if (!_quiesced.load(std::memory_order_acquire)) {
                    ProbeAppKit();
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        });
    }

    ~AppKitLauncher() {
        _pump.request_stop();
        if (_pump.joinable()) _pump.join();
    }

    ISystemHost& GetSystemHost() noexcept override { return _host; }
    std::uint32_t PrepareQuiesce(
        const abi::ObjectQuiesceContext& context,
        abi::ModuleError*) noexcept {
        _quiesceTransaction = context.Transaction;
        _quiesced.store(true, std::memory_order_release);
        return 1;
    }
    std::uint32_t CommitQuiesce(
        abi::QuiesceTransactionHandle transaction,
        abi::ModuleError*) noexcept {
        if (transaction != _quiesceTransaction) return 0;
        _pump.request_stop();
        return 1;
    }
    std::uint32_t AbortQuiesce(
        abi::QuiesceTransactionHandle transaction,
        abi::ModuleError*) noexcept {
        if (transaction != _quiesceTransaction) return 0;
        _quiesceTransaction = {};
        _quiesced.store(false, std::memory_order_release);
        return 1;
    }

private:
    ModuleGenerationOwner _owner;
    SchedulerSystemHost _host;
    abi::HostPortIdentity _port;
    std::atomic<bool> _quiesced{false};
    abi::QuiesceTransactionHandle _quiesceTransaction;
    std::jthread _pump;
};

template <TypeId LauncherType, TypeId PortType, typename PortTag>
class AppKitLauncherControl final : public ISystemHostProvider {
public:
    explicit AppKitLauncherControl(const abi::ObjectHostContext& context)
        : _world(context.World),
          _owner(context.Owner, context.CodeGeneration),
          _host("RealLauncher.WorldControl", _owner) {
        if (!_world.IsValid() || context.LauncherBinding == nullptr ||
            context.LauncherBinding->Binding.Launcher != LauncherType ||
            context.Ports.Context == nullptr) {
            throw std::runtime_error(
                "AppKit Launcher Control received an invalid pairing.");
        }
        auto update = _host.BeginUpdate();
        const auto command = update.template Bind<PlatformCommand>(
            CommandSpec{.Name = "RealLauncher.WorldUpload"});
        if (!command ||
            !update.template Export<PortTag>(command.Value()) ||
            !update.Commit()) {
            throw std::runtime_error(
                "AppKit Launcher Control could not publish its upload Command.");
        }
        const abi::HostPortConnectionRequest request{
            .StructSize = static_cast<std::uint32_t>(sizeof(request)),
            .Port = PortType,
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
                &request,
                &_connection,
                &error) == 0) {
            throw std::runtime_error(
                std::string("AppKit Launcher Control connection failed: ") +
                error.Code);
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
    ISystemHost& GetSystemHost() noexcept override { return _host; }
    std::uint32_t PrepareQuiesce(
        const abi::ObjectQuiesceContext& context,
        abi::ModuleError*) noexcept {
        _quiesceTransaction = context.Transaction;
        return 1;
    }
    std::uint32_t CommitQuiesce(
        abi::QuiesceTransactionHandle transaction,
        abi::ModuleError*) noexcept {
        return transaction == _quiesceTransaction ? 1u : 0u;
    }
    std::uint32_t AbortQuiesce(
        abi::QuiesceTransactionHandle transaction,
        abi::ModuleError*) noexcept {
        if (transaction != _quiesceTransaction) return 0;
        _quiesceTransaction = {};
        return 1;
    }

private:
    WorldHandle _world;
    ModuleGenerationOwner _owner;
    WorldCommandSystemHost _host;
    abi::HostPortConnectionIdentity _connection;
    abi::QuiesceTransactionHandle _quiesceTransaction;
};

const real::LauncherTelemetryApi Telemetry{
    sizeof(real::LauncherTelemetryApi),
    TYE_REAL_MODULE_GENERATION,
    []() noexcept {
        return BackendProbeCount.load(std::memory_order_acquire);
    },
};

using PrimaryLauncher = AppKitLauncher<
    real::AppKitLauncherType,
    real::PlatformEventPortType,
    real::PlatformEventPort>;
using PrimaryLauncherControl =
    AppKitLauncherControl<
        real::AppKitLauncherType,
        real::PlatformEventPortType,
        real::PlatformEventPort>;
using MirrorLauncher = AppKitLauncher<
    real::AppKitMirrorLauncherType,
    real::MirrorPlatformEventPortType,
    real::MirrorPlatformEventPort>;
using MirrorLauncherControl =
    AppKitLauncherControl<
        real::AppKitMirrorLauncherType,
        real::MirrorPlatformEventPortType,
        real::MirrorPlatformEventPort>;

constexpr std::array<abi::ModuleDependencyDescriptor, 0> Dependencies{};
constexpr std::array<abi::StringView, 0> HostServices{};
constexpr std::array<abi::DataTypeDescriptor, 0> DataTypes{};
const std::array Controls{
    abi::MakeHostInjectedControlDescriptor<PrimaryLauncherControl>(
        real::AppKitLauncherControlType,
        {"AppKit Launcher Control", sizeof("AppKit Launcher Control") - 1},
        0x7350ee9e30e0ccf1ull),
    abi::MakeHostInjectedControlDescriptor<MirrorLauncherControl>(
        real::AppKitMirrorLauncherControlType,
        {"AppKit Mirror Launcher Control",
         sizeof("AppKit Mirror Launcher Control") - 1},
        0xb6e06dc8e564fba9ull),
};
constexpr std::array HostPorts{
    abi::HostPortDescriptor{
        real::PlatformEventPortType,
        {"Platform Event Port", sizeof("Platform Event Port") - 1},
        real::AppKitLauncherType,
        abi::ObjectScope::Static,
        abi::HostPortMultiplicity::Multiple,
        0,
        real::PlatformEventContractVersion,
        real::PlatformEventFormatVersion,
        real::PlatformEventContractHash,
        real::PlatformEventFormatHash,
    },
    abi::HostPortDescriptor{
        real::MirrorPlatformEventPortType,
        {"Platform Event Port", sizeof("Platform Event Port") - 1},
        real::AppKitMirrorLauncherType,
        abi::ObjectScope::Static,
        abi::HostPortMultiplicity::Multiple,
        0,
        real::PlatformEventContractVersion,
        real::PlatformEventFormatVersion,
        real::PlatformEventContractHash,
        real::PlatformEventFormatHash,
    },
};
constexpr std::array RequiredHostPorts{
    abi::HostPortRequirementDescriptor{
        real::PlatformEventPortType,
        {"Platform Event Port", sizeof("Platform Event Port") - 1},
        real::AppKitLauncherControlType,
        abi::ObjectScope::Static,
        abi::LauncherBindingPolicy::Required,
        0,
        real::PlatformEventContractVersion,
        real::PlatformEventFormatVersion,
        real::PlatformEventContractHash,
        real::PlatformEventFormatHash,
    },
    abi::HostPortRequirementDescriptor{
        real::MirrorPlatformEventPortType,
        {"Platform Event Port", sizeof("Platform Event Port") - 1},
        real::AppKitMirrorLauncherControlType,
        abi::ObjectScope::Static,
        abi::LauncherBindingPolicy::Optional,
        0,
        real::PlatformEventContractVersion,
        real::PlatformEventFormatVersion,
        real::PlatformEventContractHash,
        real::PlatformEventFormatHash,
    },
};
const std::array Launchers{
    abi::MakeLauncherDescriptor<PrimaryLauncher>(
        real::AppKitLauncherType,
        real::AppKitLauncherControlType,
        real::PlatformEventPortType,
        {"AppKit Desktop Launcher", sizeof("AppKit Desktop Launcher") - 1},
        1,
        1,
        0xe86157c39d2704bfull,
        0x78fd6944d154052bull,
        abi::LauncherActivation::AlwaysActive),
    abi::MakeLauncherDescriptor<MirrorLauncher>(
        real::AppKitMirrorLauncherType,
        real::AppKitMirrorLauncherControlType,
        real::MirrorPlatformEventPortType,
        {"AppKit Mirror Launcher", sizeof("AppKit Mirror Launcher") - 1},
        1,
        1,
        0xa0799b24939fe393ull,
        0xb6e06dc8e564fba9ull,
        abi::LauncherActivation::OnDemand),
};
constexpr std::array<abi::ResourceLoaderDescriptor, 0> ResourceLoaders{};
const std::array Capabilities{
    abi::CapabilityDescriptor{
        real::LauncherTelemetryApi::TyeCapabilityId,
        {"Launcher Telemetry", sizeof("Launcher Telemetry") - 1},
        real::LauncherTelemetryApi::TyeCapabilityVersion,
        sizeof(real::LauncherTelemetryApi),
        real::LauncherTelemetryApi::TyeCapabilityContractHash,
        &Telemetry,
    },
};

const auto Descriptor = abi::MakeRuntimeModuleDescriptor(
    abi::RuntimeModuleKind::Launcher,
    {"tye.real.appkit_launcher", sizeof("tye.real.appkit_launcher") - 1},
    {"Real AppKit Launcher", sizeof("Real AppKit Launcher") - 1},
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
