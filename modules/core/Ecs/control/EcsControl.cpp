#include "EcsControl.hpp"

#include <Ecs/include/Interface/tye/ecs/EcsControlApi.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>

#include <stdexcept>
#include <utility>

namespace tye::ecs {
namespace {

struct StructuralCommitCommand final {
    ControlBinding<EcsControlApi> Ecs;
    Result<void> Bind(CommandBindContext& context) {
        auto& world = context.Get<WorldContext>();
        auto control = context.Write(world.Get<EcsControlApi>());
        if (!control)
            return Result<void>::Failure(control.GetError().Code(),
                                         "ECS structural commit Control: " + std::string(control.GetError().Message()));
        Ecs = std::move(control).Value();
        return Result<void>::Success();
    }
    CommandResult Run(CommandRunContext& context) noexcept {
        auto control = context.Write(Ecs);
        if (!control)
            return CommandResult::Fatal(control.GetError().Code(),
                                        control.GetError().Message());
        auto borrowed = std::move(control).Value();
        auto* world = static_cast<World*>(
            borrowed.Api().GetWorld(borrowed.Instance()));
        const auto result = world->Commit();
        return result == TYE_ECS_OK_V1
                   ? CommandResult::Success()
                   : CommandResult::Failure(
                         Severity::RecoverableError,
                         "ecs.structural_commit_rejected",
                         "ECS structural batch was rejected.");
    }
};

}  // namespace

EcsControl::EcsControl(const abi::ObjectHostContext& context)
    : _world(context.World),
      _domain(context.World.Index, context.World.Generation, ProjectCatalog()),
      _host("Ecs.StructuralCommit",
            ModuleGenerationOwner{context.Owner, context.CodeGeneration}) {
    if (!_world.IsValid()) throw std::invalid_argument("ECS requires a World");
    auto update = _host.BeginUpdate();
    auto command = update.Bind<StructuralCommitCommand>(
        CommandSpec{.Name = "Ecs.StructuralCommit"});
    if (!command ||
        !update.Export(StructuralCommitCommandPort, command.Value()) ||
        !update.Commit())
        throw std::runtime_error("ECS could not publish its commit Command");
}

std::uint32_t EcsControl::BindControl(const abi::ControlBindContext& context,
                                     abi::ModuleError*) noexcept {
    return context.Scope == abi::ObjectScope::World &&
                   context.World == _world ? 1u : 0u;
}

std::uint32_t EcsControl::PrepareQuiesce(const abi::ObjectQuiesceContext&,
                                        abi::ModuleError*) noexcept { return 1; }

std::uint32_t EcsControl::CommitQuiesce(abi::QuiesceTransactionHandle,
                                       abi::ModuleError*) noexcept { return 1; }

std::uint32_t EcsControl::AbortQuiesce(abi::QuiesceTransactionHandle,
                                      abi::ModuleError*) noexcept { return 1; }

std::uint32_t EcsControl::CaptureState(abi::ObjectStateWriter& writer,
                                       abi::ModuleError* error) const noexcept {
    try {
        auto state = _domain.Capture();
        if (state.empty()) {
            abi::SetModuleError(error, "ecs.capture_busy",
                "ECS has pending structure, unsupported component snapshot data, or foreign registry state.");
            return 0;
        }
        return writer.Write(writer.UserData, state.data(), state.size());
    } catch (...) {
        abi::SetModuleError(error, "ecs.capture_failed", "ECS state capture failed.");
        return 0;
    }
}

std::uint32_t EcsControl::RestoreState(const abi::ObjectStateReader& reader,
                                       abi::ModuleError* error) noexcept {
    const auto result = _domain.Restore(reader.Data, reader.Size);
    if (result != TYE_ECS_OK_V1) {
        abi::SetModuleError(error, "ecs.restore_rejected",
            "ECS snapshot is incompatible with this World or entity tree.");
        return 0;
    }
    return 1;
}

}  // namespace tye::ecs
