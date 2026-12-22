#ifndef TYE_ECS_SCRIPT_CONTROL_API_HPP
#define TYE_ECS_SCRIPT_CONTROL_API_HPP

#include <EcsScript/include/Interface/tye/ecs_script/EcsScriptApi.h>
#include <EcsScript/include/Interface/tye/ecs_script/EcsScriptAuthoringApi.h>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>

namespace tye::ecs_script {

inline constexpr TypeId TickCommandPort =
    MakeTypeId("tye.ecs.script.command.tick");

struct EcsScriptControlApi final {
    static constexpr TypeId TyeControlType = MakeTypeId("tye.ecs.script.world.control");
    static constexpr std::uint32_t TyeInterfaceVersion = 9;
    static constexpr std::uint64_t TyeContractHash = MakeTypeId("tye.ecs.script.control.v9;recursive-fields-transient;scoped-prepared-authoring;catalog-sync;exact-member-type-removals;retained-component-reference-targets");

    TyeEcsScriptWorldApiV1 World;
    void* (*GetWorld)(void*) noexcept = nullptr;
    TyeScriptAuthoringApiV1 Authoring{};
};

}  // namespace tye::ecs_script

#endif
