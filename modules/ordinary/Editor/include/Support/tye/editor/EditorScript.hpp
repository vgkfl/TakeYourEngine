#pragma once

#include <Editor/include/Interface/tye/editor/EditorSimulationApi.hpp>
#include <WorldManager/include/Support/tye/world/WorldSystemHost.hpp>
#include <tuple>

namespace tye::editor {

struct EditorScript {
    static constexpr bool TyeEditorScript = true;
};

// The original editor still services window and playback controls in both
// modes. Only the project tool callback is restricted by this binding.
template<class T>
class EditorCommand final {
public:
    static constexpr auto TyeCommandDomain = CommandDomain::Editor;

    template<class... Args>
    explicit EditorCommand(Args&&... args)
        : _factory([arguments = std::make_tuple(std::forward<Args>(args)...)] {
            return std::apply([](const auto&... values) { return std::make_unique<T>(values...); }, arguments);
        }) {}

    std::shared_ptr<EditorCommand> PrepareBindingInstance() const {
        return std::shared_ptr<EditorCommand>(new EditorCommand(_factory, FactoryTag{}));
    }

    Result<void> Bind(CommandBindContext& context) {
        const auto& world = context.Get<WorldContext>();
        const auto* instance = static_cast<const WorldInstanceContextV1*>(
            context.Resolve(StableTypeIdOf<WorldInstanceContextV1>()));
        if (instance) {
            if (instance->StructSize < sizeof(*instance) || instance->Version != 1 ||
                instance->ContractHash != WorldInstanceContextV1::Contract ||
                instance->World != world.GetWorld())
                return Result<void>::Failure("editor.script_world_context_invalid",
                    "Editor commands require their original World instance context.");
            if (instance->Transient) return Result<void>::Success();
        }
        auto simulation = context.Read(world.Get<EditorSimulationStateApi>());
        if (!simulation) return Result<void>::Failure(Error::Compose(simulation.GetError().Code(),
            {"EditorHost binding World simulation state. ", simulation.GetError().Message()}));
        _simulation = std::move(simulation).Value();
        _command = _factory();
        return _command->Bind(context);
    }

    CommandResult Run(CommandRunContext& context) noexcept {
        if (!_command) return CommandResult::Success();
        {
            auto simulation = context.Read(_simulation);
            if (!simulation)
                return CommandResult::Failure(Severity::RecoverableError,
                    simulation.GetError().Code(), simulation.GetError().Message());
            auto& control = simulation.Value();
            SimulationState state;
            if (!control.Api().ReadState || !control.Api().ReadState(control.Instance(), &state))
                return CommandResult::Failure(Severity::RecoverableError,
                    "editor.script_simulation_state_unavailable", "Cannot read the author World's mode.");
            if (state.Mode != SimulationMode::Stopped || state.AuthoringBlocked || state.StepPending)
                return CommandResult::Success();
        }
        return _command->Run(context);
    }

private:
    using Factory = std::function<std::unique_ptr<T>()>;
    struct FactoryTag {};
    EditorCommand(Factory factory, FactoryTag) : _factory(std::move(factory)) {}

    Factory _factory;
    std::unique_ptr<T> _command;
    ControlBinding<EditorSimulationStateApi> _simulation;
};

template<std::derived_from<EditorScript> T, class... Args>
Result<CommandRef> BindEditorScript(SystemHostUpdate& update, CommandSpec spec, Args&&... args) {
    return update.Bind<EditorCommand<T>>(std::move(spec), std::forward<Args>(args)...);
}

} // namespace tye::editor
