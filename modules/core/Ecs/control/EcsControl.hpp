#ifndef TYE_ECS_PRIVATE_CONTROL_HPP
#define TYE_ECS_PRIVATE_CONTROL_HPP

#include "EcsWorld.hpp"

#include <ModuleManager/include/Interface/tye/module/RuntimeModuleApi.hpp>
#include <WorldManager/include/Support/tye/world/WorldSystemHost.hpp>

namespace tye::ecs {

class EcsControl final {
public:
    explicit EcsControl(const abi::ObjectHostContext& context);

    World& Domain() noexcept { return _domain; }
    ISystemHost& GetSystemHost() noexcept { return _host; }

    std::uint32_t BindControl(const abi::ControlBindContext&,
                              abi::ModuleError*) noexcept;
    std::uint32_t PrepareQuiesce(const abi::ObjectQuiesceContext&,
                                 abi::ModuleError*) noexcept;
    std::uint32_t CommitQuiesce(abi::QuiesceTransactionHandle,
                                abi::ModuleError*) noexcept;
    std::uint32_t AbortQuiesce(abi::QuiesceTransactionHandle,
                               abi::ModuleError*) noexcept;
    std::uint32_t CaptureState(abi::ObjectStateWriter&,
                                abi::ModuleError*) const noexcept;
    std::uint32_t RestoreState(const abi::ObjectStateReader&,
                                abi::ModuleError*) noexcept;

private:
    WorldHandle _world;
    World _domain;
    WorldCommandSystemHost _host;
};

}  // namespace tye::ecs

#endif
