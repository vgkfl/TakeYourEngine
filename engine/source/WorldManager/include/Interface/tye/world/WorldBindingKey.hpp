#pragma once
#include <ModuleSdk/include/Support/tye/common/Handle.hpp>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>

namespace tye {
// Immutable logical key supplied by the runtime assembly owner. A World has
// no filesystem/project knowledge; modules resolve the copied key themselves.
struct WorldBindingKeyV1 final {
    static constexpr const char* TyeStableTypeName="tye.world.binding_key.v1";
    static constexpr std::uint64_t Contract=MakeTypeId("tye.world.binding_key.v1;immutable-logical-key;world-scoped;bind-copy");
    std::uint32_t StructSize=sizeof(WorldBindingKeyV1),Version=1;
    std::uint64_t ContractHash=Contract;
    WorldHandle World;
    char Key[128]{};
};
} // namespace tye
