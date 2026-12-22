#include "WorldEditorControl.hpp"
#include "../../../../Assets/Editor/WorldEditor.hpp"
#include "../../../../Assets/Editor/EditorScripts.hpp"
#include <stdexcept>

namespace workspace {
using namespace tye;
struct WorldEditorControl::State final {
    WorldHandle World;
    WorldCommandSystemHost Host;
    EditorHost Scripts;
    explicit State(const abi::ObjectHostContext& context)
        : World(context.World),
          Host("Project.WorldEditor", {context.Owner, context.CodeGeneration}),
          Scripts("Project.EditorHost", {context.Owner, context.CodeGeneration}) {
        if (!World.IsValid()) throw std::invalid_argument("Project World editor requires World scope.");
        RegisterEditorScripts(Scripts);
        const auto connected = Scripts.Connect(Host, BoundaryContract::ScopedServices());
        if (!connected) throw std::runtime_error(std::string(connected.GetError().Message()));
        RegisterWorldEditorCommands(Host);
    }
};
WorldEditorControl::WorldEditorControl(const abi::ObjectHostContext& context)
    : _state(std::make_unique<State>(context)) {}
WorldEditorControl::~WorldEditorControl() = default;
ISystemHost& WorldEditorControl::GetSystemHost() noexcept { return _state->Host; }
std::uint32_t WorldEditorControl::BindControl(const abi::ControlBindContext& context,
    abi::ModuleError*) noexcept {
    return context.Scope == abi::ObjectScope::World && context.World == _state->World;
}
}
