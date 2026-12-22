#pragma once
#include <ModuleManager/include/Interface/tye/module/RuntimeModuleApi.hpp>
#include <WorldManager/include/Support/tye/world/WorldSystemHost.hpp>
#include <memory>

namespace workspace {
class WorldEditorControl final {
public:
    explicit WorldEditorControl(const tye::abi::ObjectHostContext&);
    ~WorldEditorControl();
    tye::ISystemHost& GetSystemHost() noexcept;
    std::uint32_t BindControl(const tye::abi::ControlBindContext&, tye::abi::ModuleError*) noexcept;
private:
    struct State;
    std::unique_ptr<State> _state;
};
}
