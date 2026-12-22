#pragma once
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>
#include <ModuleSdk/include/Support/tye/common/Result.hpp>

namespace tye {
class CommandBindContext;
class CommandRunContext;
struct ModuleGenerationOwner;
namespace ecs_script {
// Optional project policy for automatic (group zero) updates. Bind declares
// any Control access needed by Read; Read borrows those Controls anew. A policy
// may instead own explicitly shared project data, retained by its binding.
// A denied update still performs script lifecycle maintenance.
struct ScriptTickPolicyBinding final {
    void* State = nullptr;
    std::uint32_t (*Read)(void*, CommandRunContext&, std::uint32_t* advance) noexcept = nullptr;
    void (*Destroy)(void*) noexcept = nullptr;
};
struct ScriptTickPolicyApi final {
    static constexpr TypeId TyeCapabilityId = MakeTypeId("tye.ecs.script.tick-policy");
    static constexpr std::uint32_t TyeCapabilityVersion = 1;
    static constexpr std::uint64_t TyeCapabilityContractHash = MakeTypeId("tye.ecs.script.tick-policy.v1;provider-world-binding;advance-bool");
    // Success transfers a complete binding to the caller. Destroy runs before
    // the policy provider's code lease is released. Failures retain their cause.
    Result<ScriptTickPolicyBinding> (*Bind)(CommandBindContext&, const ModuleGenerationOwner& provider) = nullptr;
};
}
}
