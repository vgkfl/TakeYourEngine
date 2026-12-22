#ifndef TYE_ECS_CONTROL_API_HPP
#define TYE_ECS_CONTROL_API_HPP

#include <Ecs/include/Interface/tye/ecs/EcsWorldApi.h>
#include <Ecs/include/Interface/tye/ecs/EcsEntityRefApi.h>
#include <Ecs/include/Interface/tye/ecs/EcsAuthoringApi.h>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>

namespace tye::ecs {

inline constexpr TypeId StructuralCommitCommandPort =
    MakeTypeId("tye.ecs.command.structural_commit");

struct EcsControlApi final {
    static constexpr TypeId TyeControlType = MakeTypeId("tye.ecs.world.control");
    static constexpr std::uint32_t TyeInterfaceVersion = 6;
    static constexpr std::uint64_t TyeContractHash = MakeTypeId("tye.ecs.control.v6;read-write-query;entity-refs;prepared-authoring");

    TyeEcsReadApiV1 Read;
    TyeEcsWriteApiV1 Write;
    void* (*GetWorld)(void*) noexcept = nullptr;
    // Includes all committed live entities, even those without components.
    // A short buffer reports the required count and leaves output untouched.
    std::uint32_t (*ReadEntities)(const void* ecsWorld,
                                  TyeEcsEntityV1* output,
                                  std::uint32_t capacity,
                                  std::uint32_t* count) noexcept = nullptr;
    TyeEcsQueryApiV1 Query{};
    TyeEcsEntityRefApiV1 EntityRefs{};
    TyeEcsAuthoringApiV1 Authoring{};
};

}  // namespace tye::ecs

#endif
