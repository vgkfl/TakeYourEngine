#include "base/EcsScriptWorld.hpp"

#include <Ecs/include/Interface/tye/ecs/EcsControlApi.hpp>
#include <EcsScript/include/Interface/tye/ecs_script/EcsScriptControlApi.hpp>
#include <EcsScript/include/Support/tye/ecs_script/Script.hpp>
#include <EcsScript/include/Support/tye/ecs_script/ScriptTickPolicy.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleDescriptorBuilder.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include <WorldManager/include/Support/tye/world/WorldSystemHost.hpp>
#include <Editor/include/Interface/tye/editor/EditorSimulationApi.hpp>

#include <array>
#include <stdexcept>
#include <utility>

namespace {

using namespace tye;

struct ScriptTickCommand final {
    static constexpr auto TyeCommandDomain = CommandDomain::Runtime;
    ControlBinding<ecs_script::EcsScriptControlApi> Scripts;
    ControlBinding<ecs::EcsControlApi> Ecs;
    CapabilityLeaseData Catalog;
    CapabilityLeaseData PolicyProvider;
    ecs_script::ScriptTickPolicyBinding Policy;
    ControlBinding<editor::EditorSimulationControlApi> Simulation;
    bool Registered = false;

    ScriptTickCommand() = default;
    std::shared_ptr<ScriptTickCommand> PrepareBindingInstance() const {
        return std::make_shared<ScriptTickCommand>();
    }
    ScriptTickCommand(const ScriptTickCommand&) = delete;
    ScriptTickCommand& operator=(const ScriptTickCommand&) = delete;
    ~ScriptTickCommand() {
        if (Policy.Destroy) Policy.Destroy(Policy.State);
    }

    Result<void> Bind(CommandBindContext& context) {
        auto& world = context.Get<WorldContext>();
        auto scripts = context.Write(world.Get<ecs_script::EcsScriptControlApi>());
        if (!scripts)
            return Result<void>::Failure(scripts.GetError().Code(),
                                         "EcsScript script Control: " + std::string(scripts.GetError().Message()));
        auto ecs = context.Write(world.Get<ecs::EcsControlApi>());
        if (!ecs)
            return Result<void>::Failure(ecs.GetError().Code(),
                                         "EcsScript ECS Control: " + std::string(ecs.GetError().Message()));
        Scripts = std::move(scripts).Value();
        Ecs = std::move(ecs).Value();
        auto* capabilities=static_cast<CapabilityContext*>(context.Resolve(StableTypeIdOf<CapabilityContext>()));
        if(capabilities) {
            const CapabilityRequirement requirement{ecs_script::ScriptCatalogApi::TyeCapabilityId,
                ecs_script::ScriptCatalogApi::TyeCapabilityVersion,sizeof(ecs_script::ScriptCatalogApi),ecs_script::ScriptCatalogApi::TyeCapabilityContractHash};
            auto catalog=context.RequireCapabilityData(requirement);
            if(catalog)Catalog=std::move(catalog).Value();
            else if(catalog.GetError().Code()!="module.capability_unavailable" &&
                    catalog.GetError().Code()!="module.capability_not_provided_in_scope")
                return Result<void>::Failure(catalog.GetError());
            const CapabilityRequirement policyRequirement{ecs_script::ScriptTickPolicyApi::TyeCapabilityId,
                ecs_script::ScriptTickPolicyApi::TyeCapabilityVersion,sizeof(ecs_script::ScriptTickPolicyApi),
                ecs_script::ScriptTickPolicyApi::TyeCapabilityContractHash};
            auto policy=context.RequireCapabilityData(policyRequirement);
            if(policy) {
                PolicyProvider=std::move(policy).Value();
                const auto* api=static_cast<const ecs_script::ScriptTickPolicyApi*>(PolicyProvider.Interface);
                if(!api || !api->Bind)
                    return Result<void>::Failure("ecs_script.tick_policy_bind_failed","Cannot bind the project script update policy.");
                auto bound=api->Bind(context,PolicyProvider.Owner);
                if(!bound)return Result<void>::Failure(bound.GetError().Code(),
                    "Script tick policy: "+std::string(bound.GetError().Message()));
                Policy=std::move(bound).Value();
                if(!Policy.State || !Policy.Read || !Policy.Destroy)
                    return Result<void>::Failure("ecs_script.tick_policy_bind_failed","The project returned an incomplete script update policy.");
            } else if(policy.GetError().Code()!="module.capability_unavailable" &&
                      policy.GetError().Code()!="module.capability_not_provided_in_scope")
                return Result<void>::Failure(policy.GetError());
        }
        if (!Policy.Read) {
            auto simulation = context.Write(world.Get<editor::EditorSimulationControlApi>());
            if (simulation) Simulation = std::move(simulation).Value();
            else if (simulation.GetError().Code() != "control.provider_unavailable")
                return Result<void>::Failure(simulation.GetError());
        }
        return Result<void>::Success();
    }

    CommandResult Run(CommandRunContext& context) noexcept {
        auto scripts = context.Write(Scripts);
        auto ecs = context.Write(Ecs);
        if (!scripts || !ecs) {
            const auto& error = !scripts ? scripts.GetError() : ecs.GetError();
            return CommandResult::Fatal(error.Code(), error.Message());
        }
        auto scriptBorrow = std::move(scripts).Value();
        auto ecsBorrow = std::move(ecs).Value();
        auto* domain = static_cast<ecs_script::World*>(
            scriptBorrow.Api().GetWorld(scriptBorrow.Instance()));
        const auto& ecsRead = ecsBorrow.Api().Read;
        const auto& ecsWrite = ecsBorrow.Api().Write;
        if(Catalog.Interface && !Registered) try {
            auto synced = ecs_script::SynchronizeScriptCatalog(Catalog, scriptBorrow.Api(), domain, ecsRead,
                ecsBorrow.Api().EntityRefs, ecsBorrow.Api().GetWorld(ecsBorrow.Instance()));
            if (!synced) return CommandResult::Failure(Severity::RecoverableError, synced.GetError());
            Registered=true;
        }catch(...){return CommandResult::Failure(Severity::RecoverableError,"ecs_script.catalog_failed","Cannot prepare project script catalog.");}
        std::uint32_t advance=1;
        if(Policy.Read && (!Policy.Read(Policy.State,context,&advance) || advance>1))
            return CommandResult::Failure(Severity::RecoverableError,
                "ecs_script.tick_policy_failed","The project script update policy is unavailable.");
        if (Simulation.IsValid()) {
            auto simulation = context.Write(Simulation);
            if (!simulation) return CommandResult::Failure(Severity::RecoverableError,
                simulation.GetError().Code(), simulation.GetError().Message());
            auto& gateControl = simulation.Value();
            editor::SimulationTickGate gate;
            if (!gateControl.Api().ReadTickGate || !gateControl.Api().ReadTickGate(gateControl.Instance(), &gate))
                return CommandResult::Failure(Severity::RecoverableError,
                    "ecs_script.simulation_gate_unavailable", "The World simulation gate is unavailable.");
            advance = gate.Advance;
        }
        const auto result = domain->Tick(
            ecsRead, ecsWrite,
            ecsBorrow.Api().GetWorld(ecsBorrow.Instance()), &ecsBorrow.Api().EntityRefs,
            0, nullptr, advance!=0);
        return result == TYE_ECS_SCRIPT_OK_V1
                   ? CommandResult::Success()
                   : CommandResult::Failure(
                         Severity::RecoverableError,
                         "ecs_script.tick_rejected",
                         "ECS Script callback or instance lifecycle failed.");
    }
};

class EcsScriptControl final {
public:
    explicit EcsScriptControl(const abi::ObjectHostContext& context)
        : _world(context.World),
          _domain(context.World.Index, context.World.Generation),
          _host("EcsScript.Tick",
                ModuleGenerationOwner{context.Owner, context.CodeGeneration}) {
        if (!_world.IsValid()) throw std::invalid_argument("ECS Script requires a World");
        auto update = _host.BeginUpdate();
        auto command = update.Bind<ScriptTickCommand>(
            CommandSpec{.Name = "EcsScript.Tick"});
        if (!command ||
            !update.Export(ecs_script::TickCommandPort, command.Value()) ||
            !update.Commit())
            throw std::runtime_error("ECS Script could not publish its Command");
    }

    ecs_script::World& Domain() noexcept { return _domain; }
    ISystemHost& GetSystemHost() noexcept { return _host; }

    std::uint32_t BindControl(const abi::ControlBindContext& context,
                              abi::ModuleError*) noexcept {
        return context.Scope == abi::ObjectScope::World &&
                       context.World == _world ? 1u : 0u;
    }
    std::uint32_t PrepareQuiesce(const abi::ObjectQuiesceContext&,
                                 abi::ModuleError*) noexcept { return 1; }
    std::uint32_t CommitQuiesce(abi::QuiesceTransactionHandle,
                                abi::ModuleError*) noexcept { return 1; }
    std::uint32_t AbortQuiesce(abi::QuiesceTransactionHandle,
                               abi::ModuleError*) noexcept { return 1; }

    std::uint32_t CaptureState(abi::ObjectStateWriter& writer,
                               abi::ModuleError* error) const noexcept {
        try {
            auto state = _domain.Capture();
            if (state.empty()) {
                abi::SetModuleError(error, "ecs_script.capture_busy",
                                    "ECS Script has live script type registrations.");
                return 0;
            }
            return writer.Write(writer.UserData, state.data(), state.size());
        } catch (...) {
            abi::SetModuleError(error, "ecs_script.capture_failed",
                                "ECS Script state capture failed.");
            return 0;
        }
    }

    std::uint32_t RestoreState(const abi::ObjectStateReader& reader,
                               abi::ModuleError* error) noexcept {
        if (_domain.Restore(reader.Data, reader.Size) != TYE_ECS_SCRIPT_OK_V1) {
            abi::SetModuleError(error, "ecs_script.restore_rejected",
                                "ECS Script state is incompatible with this World.");
            return 0;
        }
        return 1;
    }

private:
    WorldHandle _world;
    ecs_script::World _domain;
    RuntimeHost _host;
};

const ecs_script::EcsScriptControlApi EcsScriptInterface{
    ecs_script::Api(),
    [](void* instance) noexcept -> void* {
        return &static_cast<EcsScriptControl*>(instance)->Domain();
    },
    ecs_script::AuthoringApi(),
};

constexpr std::array Dependencies{
    abi::ModuleDependencyDescriptor{
        {"tye.ecs", sizeof("tye.ecs") - 1},
        {"2.0.0", sizeof("2.0.0") - 1},
        {"3.0.0", sizeof("3.0.0") - 1},
    },
};
constexpr std::array<abi::StringView, 0> HostServices{};
constexpr std::array<abi::DataTypeDescriptor, 0> DataTypes{};
const std::array Controls{
    abi::MakeHostInjectedTypedControlDescriptor<EcsScriptControl>(
        ecs_script::EcsScriptControlApi::TyeControlType,
        {"ECS Script World Control", sizeof("ECS Script World Control") - 1},
        abi::ObjectScope::World,
        abi::ControlAccessRead | abi::ControlAccessWrite,
        ecs_script::EcsScriptControlApi::TyeInterfaceVersion,
        sizeof(ecs_script::EcsScriptControlApi),
        ecs_script::EcsScriptControlApi::TyeContractHash,
        &EcsScriptInterface),
};
constexpr std::array<abi::LauncherDescriptor, 0> Launchers{};
constexpr std::array<abi::ResourceLoaderDescriptor, 0> ResourceLoaders{};
constexpr std::array<abi::CapabilityDescriptor, 0> Capabilities{};

const auto Descriptor = abi::MakeRuntimeModuleDescriptor(
    abi::RuntimeModuleKind::Ordinary,
    {"tye.ecs.script", sizeof("tye.ecs.script") - 1},
    {"ECS Script", sizeof("ECS Script") - 1},
    {"2.0.0", sizeof("2.0.0") - 1},
    Dependencies, HostServices, DataTypes, Controls,
    Launchers, ResourceLoaders, Capabilities);

}  // namespace

TYE_DEFINE_RUNTIME_MODULE(Descriptor)
