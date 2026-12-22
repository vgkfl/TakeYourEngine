#pragma once
#include <ModuleSdk/include/Support/tye/common/Handle.hpp>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>

namespace tye {
// Optional immutable context for transient execution of an author World.
// The author binding key remains the source locator; this is the independent
// runtime identity, never an instruction to save runtime values to that source.
struct WorldInstanceContextV1 final {
    static constexpr const char* TyeStableTypeName="tye.world.instance_context";
    static constexpr std::uint64_t Contract=MakeTypeId("tye.world.instance_context.v1;independent-world;original-author-route;transient-author-writes-disabled");
    std::uint32_t StructSize=sizeof(WorldInstanceContextV1),Version=1;
    std::uint64_t ContractHash=Contract;
    WorldHandle World,AuthorWorld;
    std::uint32_t Transient=0,Reserved=0;
};
}
