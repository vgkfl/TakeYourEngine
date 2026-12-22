#include <array>
#include <chrono>
#include <cstdlib>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include <ModuleManager/include/Support/tye/module/RuntimeModuleDescriptorBuilder.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include <ModuleManager/include/Support/tye/module/Capability.hpp>
#include <WorldManager/include/Support/tye/world/WorldCommand.hpp>
#include <WorldManager/include/Support/tye/world/WorldSystemHost.hpp>
#include "RuntimeExtensionApi.hpp"

#ifndef TYE_EXTERNAL_EXTENSION_VALUE
#define TYE_EXTERNAL_EXTENSION_VALUE 1
#endif

#ifndef TYE_EXTERNAL_EXTENSION_MODULE_ID
#define TYE_EXTERNAL_EXTENSION_MODULE_ID "test.external.runtime.extension"
#endif

#ifndef TYE_EXTERNAL_EXTENSION_CAPABILITY_VERSION
#define TYE_EXTERNAL_EXTENSION_CAPABILITY_VERSION 1
#endif

#ifndef TYE_EXTERNAL_EXTENSION_CAPABILITY_HASH
#define TYE_EXTERNAL_EXTENSION_CAPABILITY_HASH RuntimeExtensionApi::TyeCapabilityContractHash
#endif

namespace {

using namespace tye;

RuntimeExtensionApi ExtensionApi{
    sizeof(RuntimeExtensionApi),
    static_cast<std::uint32_t>(TYE_EXTERNAL_EXTENSION_VALUE),
    0,
    static_cast<std::uint64_t>(TYE_EXTERNAL_EXTENSION_VALUE),
};

std::mutex ExtensionApiMutex;

std::filesystem::path BarrierPath(
    std::string_view phase,
    std::string_view scope) {
    const auto* root = std::getenv("TYE_TEST_RUNTIME_EXTENSION_DSO_BARRIER");
    if (root == nullptr || *root == '\0') return {};
    return std::filesystem::path(root) /
           (std::string(phase) + "-" + std::string(scope) + "-" +
            std::to_string(TYE_EXTERNAL_EXTENSION_VALUE));
}

void SignalBarrier(std::string_view phase, std::string_view scope) noexcept {
    try {
        const auto path = BarrierPath(phase, scope);
        if (path.empty()) return;
        std::ofstream signal(path, std::ios::binary | std::ios::trunc);
        signal << "ready\n";
    } catch (...) {
    }
}

void WaitAfterDiagnostic(std::string_view scope) noexcept {
    try {
        const auto arm = BarrierPath("arm", scope);
        if (arm.empty() || !std::filesystem::exists(arm)) return;
        SignalBarrier("callback-returned", scope);
        const auto release = BarrierPath("release", scope);
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (!std::filesystem::exists(release) &&
               std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    } catch (...) {
    }
}

void EmitDiagnostic(
    const abi::DiagnosticHostApi& diagnostics,
    Severity level,
    std::string_view code,
    std::string_view message) noexcept {
    abi::ModuleDiagnosticEventView event;
    event.StructSize = sizeof(event);
    event.Level = level;
    event.Code = MakeTypeId(code);
    event.CodeName = {
        code.data(), static_cast<std::uint32_t>(code.size()), 0};
    event.Message = {
        message.data(), static_cast<std::uint32_t>(message.size()), 0};
    abi::ModuleError error{};
    static_cast<void>(diagnostics.Emit(
        diagnostics.Context, &event, &error));
}

void EmitCAbiDiagnostic(
    const TyeAbiDiagnosticHostApi& diagnostics,
    Severity level,
    std::string_view code,
    std::string_view message) noexcept {
    TyeAbiDiagnosticEvent event{};
    event.StructSize = sizeof(event);
    event.Severity = static_cast<std::uint32_t>(level);
    event.Code = MakeTypeId(code);
    event.CodeName = {
        code.data(), static_cast<std::uint64_t>(code.size())};
    event.Message = {
        message.data(), static_cast<std::uint64_t>(message.size())};
    TyeAbiModuleError error{};
    static_cast<void>(diagnostics.Emit(
        diagnostics.Context, &event, &error));
}

class RuntimeExtensionModuleInstance final {
public:
    explicit RuntimeExtensionModuleInstance(
        TyeAbiDiagnosticHostApi diagnostics)
        : _diagnostics(diagnostics),
          _writer([this](std::stop_token stop) {
              while (!stop.stop_requested()) {
                  EmitCAbiDiagnostic(
                      _diagnostics,
                      Severity::Info,
                      "test.external_runtime_extension.module_concurrent",
                      "External module-instance background diagnostic.");
                  WaitAfterDiagnostic("module");
                  std::this_thread::sleep_for(std::chrono::milliseconds(5));
              }
          }) {}

    ~RuntimeExtensionModuleInstance() {
        SignalBarrier("destroy-entered", "module");
        _writer.request_stop();
        if (_writer.joinable()) _writer.join();
        EmitCAbiDiagnostic(
            _diagnostics,
            Severity::Info,
            "test.external_runtime_extension.module_destroyed",
            "External module instance destroyed after joining its worker.");
    }

private:
    TyeAbiDiagnosticHostApi _diagnostics;
    std::jthread _writer;
};

void RecordRun() noexcept {
    std::lock_guard<std::mutex> lock(ExtensionApiMutex);
    ExtensionApi.Runs += 1;
}

struct ExtensionCommand final {
    static constexpr const char* TyeStableTypeName =
        "test.external_runtime_extension.command";
    static constexpr std::uint32_t TyeCommandFormatVersion = 1;
    static constexpr std::uint64_t TyeCommandFormatHash =
        0x91db40e3a8bb7e12ull;

    std::string Name;
    ExecutionAffinity Affinity = ExecutionAffinity::AnyWorker;
    CommandScopeSet Scopes;
    ModuleGenerationOwner Owner;
    std::shared_ptr<void> Instance;
    std::shared_ptr<const CommandContextTable> Contexts;
    SchedulerCommandInvoke Invoke = nullptr;
};

struct ExtensionCommandInstance final {
    CapabilityRead<RuntimeExtensionApi> Capability;

    Result<void> Bind(CommandBindContext& context) {
        auto capability = context.RequireCapability<RuntimeExtensionApi>();
        if (!capability) {
            return Result<void>::Failure(capability.GetError());
        }
        Capability = std::move(capability).Value();
        return Result<void>::Success();
    }

    CommandResult Run(CommandRunContext& context) noexcept {
        auto capability = context.Read(Capability);
        if (!capability || capability.Value()->Value !=
                               TYE_EXTERNAL_EXTENSION_VALUE) {
            return CommandResult::Fatal(
                "test.external_runtime_extension.capability_generation_mismatch",
                "The extension Command resolved a Capability from another code generation.");
        }
        RecordRun();
        return CommandResult::Success();
    }
};

struct ExtensionWorldCommandInstance final {
    CapabilityRead<RuntimeExtensionApi> Capability;

    Result<void> Bind(CommandBindContext& context) {
        auto capability = context.RequireCapability<RuntimeExtensionApi>();
        if (!capability) {
            return Result<void>::Failure(capability.GetError());
        }
        Capability = std::move(capability).Value();
        return Result<void>::Success();
    }

    CommandResult Run(CommandRunContext& context) noexcept {
        auto capability = context.Read(Capability);
        if (!capability || capability.Value()->Value !=
                               TYE_EXTERNAL_EXTENSION_VALUE) {
            return CommandResult::Fatal(
                "test.external_runtime_extension.capability_generation_mismatch",
                "The extension World Command resolved a Capability from another code generation.");
        }
        RecordRun();
        return CommandResult::Success();
    }
};

class ExtensionCommandHost final : public SystemHost<ExtensionCommand> {
public:
    ExtensionCommandHost(
        std::string name,
        ModuleGenerationOwner owner)
        : SystemHost(std::move(name), owner) {}
};

class ExtensionRootHost final : public WorldCommandSystemHost {
public:
    ExtensionRootHost(
        std::string name,
        ModuleGenerationOwner owner)
        : WorldCommandSystemHost(std::move(name), owner) {
        RegisterInput<ExtensionCommand>(
            [](const CommandPackage<ExtensionCommand>& input,
               Builder& output,
               HostBuildContext&) -> Result<void> {
                return output.TransformFrom(
                    input,
                    [](const ExtensionCommand& source) {
                        WorldCommand command;
                        command.Name = source.Name;
                        command.Affinity = source.Affinity;
                        command.Scopes = source.Scopes;
                        command.Owner = source.Owner;
                        command.Instance = source.Instance;
                        command.Contexts = source.Contexts;
                        command.Invoke = source.Invoke;
                        return Result<WorldCommand>::Success(
                            std::move(command));
                    });
            });
        auto update = BeginUpdate();
        auto bound = update.Bind<ExtensionWorldCommandInstance>(
            CommandSpec{"ExternalExtension.WorldCommand"});
        if (!bound || !update.Commit()) {
            throw std::runtime_error(
                "The external fixture could not publish its world command.");
        }
    }
};

class RuntimeExtensionControl final {
public:
    explicit RuntimeExtensionControl(const abi::ObjectHostContext& context)
        : _owner(context.Owner, context.CodeGeneration),
          _diagnostics(context.Diagnostics),
          _root("ExternalExtension.Root", _owner),
          _commands("ExternalExtension.Commands", _owner) {
        auto connected = _commands.Connect(_root);
        if (!connected) {
            throw std::runtime_error(std::string(connected.GetError().Message()));
        }
        auto update = _commands.BeginUpdate();
        auto bound = update.Bind<ExtensionCommandInstance>(
            CommandSpec{"ExternalExtension.Command"});
        if (!bound || !update.Commit()) {
            throw std::runtime_error(
                "The external fixture could not publish its command.");
        }
        EmitDiagnostic(
            Severity::Info,
            "test.external_runtime_extension.constructed",
            "External runtime extension Control constructed.");
        _diagnosticWriter = std::jthread([this](std::stop_token stop) {
            while (!stop.stop_requested()) {
                if (!_quiesced.load(std::memory_order_acquire)) {
                    EmitDiagnostic(
                        Severity::Info,
                        "test.external_runtime_extension.concurrent",
                        "External runtime extension background diagnostic.");
                    WaitAfterDiagnostic("object");
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        });
    }

    ~RuntimeExtensionControl() {
        SignalBarrier("destroy-entered", "object");
        _diagnosticWriter.request_stop();
        if (_diagnosticWriter.joinable()) _diagnosticWriter.join();
        EmitDiagnostic(
            Severity::Info,
            "test.external_runtime_extension.destroyed",
            "External runtime extension Control destroyed.");
    }

    std::uint32_t BindControl(
        const abi::ControlBindContext& context,
        abi::ModuleError*) noexcept {
        _boundWorld = context.World;
        // Static Controls are bound without a World handle.
        return 1u;
    }

    ISystemHost& GetSystemHost() noexcept { return _root; }

    std::uint32_t PrepareQuiesce(
        const abi::ObjectQuiesceContext& context,
        abi::ModuleError*) noexcept {
        _quiesceTransaction = context.Transaction;
        _quiesced.store(true, std::memory_order_release);
        EmitDiagnostic(
            Severity::Info,
            "test.external_runtime_extension.quiesced",
            "External runtime extension Control quiesced.");
        return 1u;
    }
    std::uint32_t CommitQuiesce(
        abi::QuiesceTransactionHandle transaction,
        abi::ModuleError*) noexcept {
        if (transaction != _quiesceTransaction) return 0;
        _diagnosticWriter.request_stop();
        return 1u;
    }
    std::uint32_t AbortQuiesce(
        abi::QuiesceTransactionHandle transaction,
        abi::ModuleError*) noexcept {
        if (transaction != _quiesceTransaction) return 0;
        _quiesceTransaction = {};
        _quiesced.store(false, std::memory_order_release);
        return 1u;
    }

private:
    void EmitDiagnostic(
        Severity level,
        std::string_view code,
        std::string_view message) noexcept {
        ::EmitDiagnostic(_diagnostics, level, code, message);
    }

    ModuleGenerationOwner _owner;
    abi::DiagnosticHostApi _diagnostics;
    ExtensionRootHost _root;
    ExtensionCommandHost _commands;
    WorldHandle _boundWorld;
    std::atomic<bool> _quiesced{false};
    abi::QuiesceTransactionHandle _quiesceTransaction;
    std::jthread _diagnosticWriter;
};

#if defined(TYE_EXTERNAL_EXTENSION_LAUNCHER)

struct ExternalLauncherPort final {
    static constexpr const char* TyeStableTypeName =
        "test.external.runtime_extension.launcher_port";
};

inline constexpr TypeId ExternalLauncherType =
    MakeTypeId("test.external.runtime_extension.launcher");
inline constexpr TypeId ExternalLauncherControlType =
    MakeTypeId("test.external.runtime_extension.launcher_control");
inline constexpr TypeId ExternalLauncherPortType =
    StableTypeIdOf<ExternalLauncherPort>();
inline constexpr std::uint32_t ExternalLauncherContractVersion = 1;
inline constexpr std::uint32_t ExternalLauncherFormatVersion = 1;
inline constexpr std::uint64_t ExternalLauncherContractHash =
    0x6ec68f0527a2b19dull;
inline constexpr std::uint64_t ExternalLauncherFormatHash =
    0x74e4237981c50a37ull;

struct ExternalLauncherCommand final {
    Result<void> Bind(CommandBindContext&) {
        return Result<void>::Success();
    }

    CommandResult Run(CommandRunContext&) noexcept {
        RecordRun();
        return CommandResult::Success();
    }
};

class ExternalLauncher final : public ISystemHostProvider {
public:
    explicit ExternalLauncher(const abi::ObjectHostContext& context)
        : _diagnostics(context.Diagnostics),
          _host(
              "ExternalExtension.Launcher",
              ModuleGenerationOwner{
                  context.Owner, context.CodeGeneration}) {
        if (context.World.IsValid() || context.LauncherBinding != nullptr ||
            context.Ports.Context == nullptr) {
            throw std::runtime_error(
                "The external Launcher received an invalid host context.");
        }
        auto update = _host.BeginUpdate();
        auto command = update.Bind<ExternalLauncherCommand>(
            CommandSpec{"ExternalExtension.Launcher.Receive"});
        if (!command ||
            !update.Export<ExternalLauncherPort>(command.Value()) ||
            !update.Commit()) {
            throw std::runtime_error(
                "The external Launcher could not export its Port command.");
        }
        const abi::HostPortRegistrationRequest request{
            .StructSize = static_cast<std::uint32_t>(sizeof(request)),
            .Scope = abi::ObjectScope::Static,
            .Port = ExternalLauncherPortType,
            .ProviderObject = ExternalLauncherType,
            .ContractVersion = ExternalLauncherContractVersion,
            .CommandFormatVersion = ExternalLauncherFormatVersion,
            .ContractHash = ExternalLauncherContractHash,
            .CommandFormatHash = ExternalLauncherFormatHash,
            .ProviderOwner = ModuleGenerationOwner{
                context.Owner, context.CodeGeneration},
        };
        abi::ModuleError error{};
        if (context.Ports.Register(
                context.Ports.Context, &request, &_port, &error) == 0) {
            throw std::runtime_error(
                std::string("The external Launcher could not register its Port: ") +
                error.Code);
        }
        _writer = std::jthread([this](std::stop_token stop) {
            while (!stop.stop_requested()) {
                if (!_quiesced.load(std::memory_order_acquire)) {
                    EmitDiagnostic(
                        _diagnostics,
                        Severity::Info,
                        "test.external_runtime_extension.launcher_concurrent",
                        "External Launcher background diagnostic.");
                    WaitAfterDiagnostic("launcher");
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        });
    }

    ~ExternalLauncher() {
        SignalBarrier("destroy-entered", "launcher");
        _writer.request_stop();
        if (_writer.joinable()) _writer.join();
        EmitDiagnostic(
            _diagnostics,
            Severity::Info,
            "test.external_runtime_extension.launcher_destroyed",
            "External Launcher destroyed after joining its worker.");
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
        _writer.request_stop();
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
    abi::DiagnosticHostApi _diagnostics;
    SchedulerSystemHost _host;
    abi::HostPortIdentity _port;
    std::atomic<bool> _quiesced{false};
    abi::QuiesceTransactionHandle _quiesceTransaction;
    std::jthread _writer;
};

class ExternalLauncherControl final : public ISystemHostProvider {
public:
    explicit ExternalLauncherControl(const abi::ObjectHostContext& context)
        : _diagnostics(context.Diagnostics),
          _host(
              "ExternalExtension.LauncherControl",
              ModuleGenerationOwner{
                  context.Owner, context.CodeGeneration}) {
        if (!context.World.IsValid() || context.LauncherBinding == nullptr ||
            context.LauncherBinding->Binding.World != context.World ||
            context.LauncherBinding->Binding.Launcher !=
                ExternalLauncherType ||
            context.LauncherBinding->Binding.Control !=
                ExternalLauncherControlType ||
            context.Ports.Context == nullptr) {
            throw std::runtime_error(
                "The external Launcher Control received an invalid Binding context.");
        }
        auto update = _host.BeginUpdate();
        auto command = update.Bind<ExternalLauncherCommand>(
            CommandSpec{"ExternalExtension.LauncherControl.Upload"});
        if (!command ||
            !update.Export<ExternalLauncherPort>(command.Value()) ||
            !update.Commit()) {
            throw std::runtime_error(
                "The external Launcher Control could not export its upload command.");
        }
        const abi::HostPortConnectionRequest request{
            .StructSize = static_cast<std::uint32_t>(sizeof(request)),
            .Port = ExternalLauncherPortType,
            .Scope = abi::ObjectScope::Static,
            .ContractVersion = ExternalLauncherContractVersion,
            .CommandFormatVersion = ExternalLauncherFormatVersion,
            .ContractHash = ExternalLauncherContractHash,
            .CommandFormatHash = ExternalLauncherFormatHash,
            .ConsumerOwner = ModuleGenerationOwner{
                context.Owner, context.CodeGeneration},
        };
        abi::ModuleError error{};
        if (context.Ports.Connect(
                context.Ports.Context,
                &request,
                &_connection,
                &error) == 0) {
            throw std::runtime_error(
                std::string("The external Launcher Control could not connect: ") +
                error.Code);
        }
        _writer = std::jthread([this](std::stop_token stop) {
            while (!stop.stop_requested()) {
                if (!_quiesced.load(std::memory_order_acquire)) {
                    EmitDiagnostic(
                        _diagnostics,
                        Severity::Info,
                        "test.external_runtime_extension.launcher_control_concurrent",
                        "External Launcher Control background diagnostic.");
                    WaitAfterDiagnostic("launcher-control");
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        });
    }

    ~ExternalLauncherControl() {
        SignalBarrier("destroy-entered", "launcher-control");
        _writer.request_stop();
        if (_writer.joinable()) _writer.join();
        EmitDiagnostic(
            _diagnostics,
            Severity::Info,
            "test.external_runtime_extension.launcher_control_destroyed",
            "External Launcher Control destroyed after joining its worker.");
    }

    ISystemHost& GetSystemHost() noexcept override { return _host; }

    std::uint32_t BindControl(
        const abi::ControlBindContext& context,
        abi::ModuleError*) noexcept {
        return context.World.IsValid() ? 1u : 0u;
    }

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
        _writer.request_stop();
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
    abi::DiagnosticHostApi _diagnostics;
    WorldCommandSystemHost _host;
    abi::HostPortConnectionIdentity _connection;
    std::atomic<bool> _quiesced{false};
    abi::QuiesceTransactionHandle _quiesceTransaction;
    std::jthread _writer;
};

#endif

constexpr std::array<abi::ModuleDependencyDescriptor, 0> Dependencies{};
constexpr std::array<abi::StringView, 0> HostServices{};
constexpr std::array<abi::DataTypeDescriptor, 0> DataTypes{};
#if defined(TYE_EXTERNAL_EXTENSION_LAUNCHER)
const std::array Controls{
    abi::MakeHostInjectedControlDescriptor<ExternalLauncherControl>(
        ExternalLauncherControlType,
        {"External Launcher Control",
         sizeof("External Launcher Control") - 1},
        0xc214c8f946e32a71ull),
};
const std::array HostPorts{
    abi::HostPortDescriptor{
        ExternalLauncherPortType,
        {"External Launcher Port", sizeof("External Launcher Port") - 1},
        ExternalLauncherType,
        abi::ObjectScope::Static,
        abi::HostPortMultiplicity::Multiple,
        0,
        ExternalLauncherContractVersion,
        ExternalLauncherFormatVersion,
        ExternalLauncherContractHash,
        ExternalLauncherFormatHash,
    },
};
const std::array RequiredHostPorts{
    abi::HostPortRequirementDescriptor{
        ExternalLauncherPortType,
        {"External Launcher Port", sizeof("External Launcher Port") - 1},
        ExternalLauncherControlType,
        abi::ObjectScope::Static,
        abi::LauncherBindingPolicy::Required,
        0,
        ExternalLauncherContractVersion,
        ExternalLauncherFormatVersion,
        ExternalLauncherContractHash,
        ExternalLauncherFormatHash,
    },
};
const std::array Launchers{
    abi::MakeLauncherDescriptor<ExternalLauncher>(
        ExternalLauncherType,
        ExternalLauncherControlType,
        ExternalLauncherPortType,
        {"External Launcher", sizeof("External Launcher") - 1},
        1,
        1,
        0x2ab7981ea26405f3ull,
        0xcd26f3d4a49b6081ull,
        abi::LauncherActivation::OnDemand),
};
#else
const std::array Controls{
    abi::MakeHostInjectedControlDescriptor<RuntimeExtensionControl>(
        MakeTypeId("test.external_runtime_extension.control"),
        {"External Runtime Extension Control",
         sizeof("External Runtime Extension Control") - 1},
        0x11a0b9c7d4e2f301ull),
};
constexpr std::array<abi::LauncherDescriptor, 0> Launchers{};
#endif
constexpr std::array<abi::ResourceLoaderDescriptor, 0> ResourceLoaders{};
const std::array Capabilities{
    abi::CapabilityDescriptor{
        RuntimeExtensionApi::TyeCapabilityId,
        {"External runtime extension",
         sizeof("External runtime extension") - 1},
        TYE_EXTERNAL_EXTENSION_CAPABILITY_VERSION,
        sizeof(RuntimeExtensionApi),
        TYE_EXTERNAL_EXTENSION_CAPABILITY_HASH,
        &ExtensionApi,
    },
};

#if defined(TYE_EXTERNAL_EXTENSION_LAUNCHER)
const auto Descriptor = abi::MakeRuntimeModuleDescriptor(
    abi::RuntimeModuleKind::Launcher,
    {TYE_EXTERNAL_EXTENSION_MODULE_ID,
     sizeof(TYE_EXTERNAL_EXTENSION_MODULE_ID) - 1},
    {"External Runtime Launcher",
     sizeof("External Runtime Launcher") - 1},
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
#else
const auto Descriptor = abi::MakeRuntimeModuleDescriptor(
    abi::RuntimeModuleKind::Ordinary,
    {TYE_EXTERNAL_EXTENSION_MODULE_ID,
     sizeof(TYE_EXTERNAL_EXTENSION_MODULE_ID) - 1},
    {"External Runtime Extension",
     sizeof("External Runtime Extension") - 1},
    {"1.0.0", sizeof("1.0.0") - 1},
    Dependencies,
    HostServices,
    DataTypes,
    Controls,
    Launchers,
    ResourceLoaders,
    Capabilities);
#endif

}  // namespace

TYE_RUNTIME_MODULE_EXPORT std::uint32_t TYE_ABI_CALL TYE_LoadModuleBootstrap_v1(
    const TyeModuleBootstrapV1* bootstrap,
    TyeModuleRootV15* outApi, std::uint32_t outputBytes,
    TyeAbiModuleError* outError) {
    const auto loaded = abi::ExportRuntimeModuleC(
        bootstrap,
        outApi, outputBytes,
        outError,
        Descriptor,
        TYE_RUNTIME_MODULE_BUILD_ID);
    if (loaded == 0) return 0;
    const auto* host = TyeQueryModuleLoadServicesV1(bootstrap, outError);
    if (!host) { *outApi = {}; return 0; }
    const auto rejectedWithError = [](std::uint32_t accepted,
                                      const TyeAbiModuleError& error) {
        return accepted == 0 && error.Code[0] != '\0';
    };
    TyeAbiOpaqueHandle token{};
    TyeAbiModuleError serviceError{};
    TyeAbiResourceRequest resourceRequest{};
    resourceRequest.StructSize = sizeof(resourceRequest);
    auto serviceAccepted = host->Resources.Declare(
        host->Resources.Context,
        &resourceRequest,
        &token,
        &serviceError);
    if (!rejectedWithError(serviceAccepted, serviceError)) {
        *outApi = {};
        abi::SetCAbiModuleError(
            outError,
            "runtime_module.load_resource_probe_failed",
            "The load-time Resource table did not fail closed with a structured error.");
        return 0;
    }
    serviceError = {};
    TyeAbiControlAccessRequest controlRequest{};
    controlRequest.StructSize = sizeof(controlRequest);
    serviceAccepted = host->Controls.Declare(
        host->Controls.Context,
        &controlRequest,
        &token,
        &serviceError);
    if (!rejectedWithError(serviceAccepted, serviceError)) {
        *outApi = {};
        abi::SetCAbiModuleError(
            outError,
            "runtime_module.load_control_probe_failed",
            "The load-time Control table did not fail closed with a structured error.");
        return 0;
    }
    serviceError = {};
    TyeAbiHostPortRegistration portRequest{};
    portRequest.StructSize = sizeof(portRequest);
    serviceAccepted = host->Ports.Register(
        host->Ports.Context,
        &portRequest,
        &token,
        &serviceError);
    if (!rejectedWithError(serviceAccepted, serviceError)) {
        *outApi = {};
        abi::SetCAbiModuleError(
            outError,
            "runtime_module.load_port_probe_failed",
            "The load-time Host Port table did not fail closed with a structured error.");
        return 0;
    }
    serviceError = {};
    TyeAbiHostExtensionRequest extensionRequest{};
    extensionRequest.StructSize = sizeof(extensionRequest);
    extensionRequest.MinimumVersion = TYE_ABI_ASYNC_WORK_HOST_VERSION;
    extensionRequest.MinimumStructSize = sizeof(TyeAbiAsyncWorkHostApi);
    extensionRequest.Scope = TYE_ABI_HOST_SCOPE_MODULE_LOAD;
    extensionRequest.InterfaceId = TYE_ABI_ASYNC_WORK_HOST_INTERFACE_ID;
    extensionRequest.ContractHash = TYE_ABI_ASYNC_WORK_HOST_CONTRACT_HASH;
    TyeAbiAsyncWorkHostApi async{};
    serviceAccepted = host->Extensions.QueryExtension(
        host->Extensions.Context, &extensionRequest, &async, sizeof(async),
        &serviceError);
    if (!rejectedWithError(serviceAccepted, serviceError)) {
        *outApi = {};
        abi::SetCAbiModuleError(
            outError,
            "runtime_module.load_async_probe_failed",
            "The load-time extension query did not fail closed with a structured error.");
        return 0;
    }
    try {
        outApi->Instance = new RuntimeExtensionModuleInstance(host->Diagnostics);
        outApi->Destroy = [](void* instance) noexcept {
            delete static_cast<RuntimeExtensionModuleInstance*>(instance);
        };
        return 1;
    } catch (...) {
        *outApi = {};
        abi::SetCAbiModuleError(
            outError,
            "runtime_module.instance_construction_failed",
            "The external fixture could not create its module instance.");
        return 0;
    }
}
