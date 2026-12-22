#include <array>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <string_view>

#include <ModuleManager/include/Support/tye/module/RuntimeModuleDescriptorBuilder.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include <WorldManager/include/Support/tye/world/WorldSystemHost.hpp>

#ifndef TYE_REAL_MODULE_GENERATION
#define TYE_REAL_MODULE_GENERATION 1
#endif

namespace {

using namespace tye;

bool Fail(std::string_view phase) noexcept {
    const auto* selected = std::getenv("TYE_REAL_FAULT_PHASE");
    return selected != nullptr && std::string_view(selected) == phase;
}

struct FaultCommand final {
    Result<void> Bind(CommandBindContext&) {
        if (!Fail("command_bind")) return Result<void>::Success();
        return Result<void>::Failure(
            "real.fault.command_bind_rejected",
            "The real fault Command rejected binding.");
    }

    CommandResult Run(CommandRunContext&) noexcept {
        return Fail("command_fatal")
                   ? CommandResult::Fatal(
                         "real.fault.command_fatal",
                         "The real fault Command requested a fatal result.")
                   : CommandResult::Success();
    }
};

struct FaultControl final {
    explicit FaultControl(const abi::ObjectHostContext& context)
        : _world(context.World),
          _host(
              "RealFault.World",
              ModuleGenerationOwner{context.Owner, context.CodeGeneration}) {
        if (Fail("construct")) {
            throw std::runtime_error("Requested deterministic construct failure.");
        }
        if (Fail("host_port")) {
            const abi::HostPortConnectionRequest request{
                .StructSize = static_cast<std::uint32_t>(sizeof(request)),
                .Port = MakeTypeId("tye.real.missing.required_port"),
                .Scope = abi::ObjectScope::Static,
                .ContractVersion = 1,
                .CommandFormatVersion = 1,
                .ContractHash = 0x44d764b0ed398d51ull,
                .CommandFormatHash = 0x8b9762ce5819a0d3ull,
                .ConsumerOwner =
                    ModuleGenerationOwner{context.Owner, context.CodeGeneration},
            };
            abi::HostPortConnectionIdentity connection;
            abi::ModuleError error{};
            if (context.Ports.Context == nullptr ||
                context.Ports.Connect == nullptr ||
                context.Ports.Connect(
                    context.Ports.Context,
                    &request,
                    &connection,
                    &error) == 0) {
                throw std::runtime_error(
                    std::string("Requested deterministic Host Port failure: ") +
                    error.Code);
            }
            throw std::runtime_error(
                "The missing deterministic Host Port unexpectedly connected.");
        }
        auto update = _host.BeginUpdate();
        const auto command = update.Bind<FaultCommand>(
            CommandSpec{.Name = "RealFault.Deterministic"});
        if (!command || !update.Commit()) {
            throw std::runtime_error(
                command
                    ? "The real fault Command could not be published."
                    : std::string(command.GetError().Code()) + ": " +
                          std::string(command.GetError().Message()));
        }
    }

    std::uint32_t BindControl(
        const abi::ControlBindContext& context,
        abi::ModuleError* error) noexcept {
        if (!Fail("bind") && context.World == _world) return 1;
        abi::SetModuleError(
            error,
            "real.fault.bind_rejected",
            "The real fault module rejected Control binding.");
        return 0;
    }

    std::uint32_t CaptureState(
        abi::ObjectStateWriter& writer,
        abi::ModuleError* error) const noexcept {
        if (Fail("capture")) {
            abi::SetModuleError(
                error,
                "real.fault.capture_rejected",
                "The real fault module rejected state capture.");
            return 0;
        }
        constexpr std::uint64_t state = 0xf00dbeefull;
        return writer.Write(writer.UserData, &state, sizeof(state));
    }

    std::uint32_t RestoreState(
        const abi::ObjectStateReader& reader,
        abi::ModuleError* error) noexcept {
        if (Fail("restore") || reader.Data == nullptr ||
            reader.Size != sizeof(std::uint64_t)) {
            abi::SetModuleError(
                error,
                "real.fault.restore_rejected",
                "The real fault module rejected state restore.");
            return 0;
        }
        return 1;
    }

    std::uint32_t PrepareQuiesce(
        const abi::ObjectQuiesceContext&,
        abi::ModuleError* error) noexcept {
        if (!Fail("quiesce")) return 1;
        abi::SetModuleError(
            error,
            "real.fault.quiesce_rejected",
            "The real fault module rejected quiesce.");
        return 0;
    }
    std::uint32_t CommitQuiesce(
        abi::QuiesceTransactionHandle,
        abi::ModuleError*) noexcept { return 1; }
    std::uint32_t AbortQuiesce(
        abi::QuiesceTransactionHandle,
        abi::ModuleError*) noexcept { return 1; }

    ISystemHost& GetSystemHost() noexcept { return _host; }

private:
    WorldHandle _world;
    WorldCommandSystemHost _host;
};

constexpr std::array<abi::ModuleDependencyDescriptor, 0> Dependencies{};
constexpr std::array<abi::StringView, 0> HostServices{};
constexpr std::array<abi::DataTypeDescriptor, 0> DataTypes{};
constexpr std::array Controls{
    abi::MakeHostInjectedControlDescriptor<FaultControl>(
        MakeTypeId("tye.real.fault.control"),
        {"Deterministic Fault Control",
         sizeof("Deterministic Fault Control") - 1},
        0x259252c719936d17ull),
};
constexpr std::array<abi::LauncherDescriptor, 0> Launchers{};
constexpr std::array<abi::ResourceLoaderDescriptor, 0> ResourceLoaders{};
constexpr std::array<abi::CapabilityDescriptor, 0> Capabilities{};

const auto Descriptor = abi::MakeRuntimeModuleDescriptor(
    abi::RuntimeModuleKind::Ordinary,
    {"tye.real.fault", sizeof("tye.real.fault") - 1},
    {"Real Fault Module", sizeof("Real Fault Module") - 1},
    {"1.0.0", sizeof("1.0.0") - 1},
    Dependencies,
    HostServices,
    DataTypes,
    Controls,
    Launchers,
    ResourceLoaders,
    Capabilities);

}  // namespace

TYE_DEFINE_RUNTIME_MODULE(Descriptor)
