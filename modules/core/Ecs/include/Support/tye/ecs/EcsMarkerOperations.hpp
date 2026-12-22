#ifndef TYE_ECS_MARKER_OPERATIONS_HPP
#define TYE_ECS_MARKER_OPERATIONS_HPP
#include <Ecs/include/Interface/tye/ecs/EcsControlApi.hpp>
namespace tye::ecs {
// Call only within the caller's authorized ECS write lease. This queues one
// structural operation; visibility and rollback remain owned by Commit.
inline std::uint32_t QueueMarkerMembership(const TyeEcsQueryApiV1& query,
    const TyeEcsWriteApiV1& write, void* world, TypeId type,
    TyeEcsEntityV1 entity, bool add) noexcept {
    if (!world || !type) return TYE_ECS_INVALID_V1;
    if (add) return query.QueueAddMarker
        ? query.QueueAddMarker(world, type, entity) : TYE_ECS_INVALID_V1;
    return write.QueueRemoveComponent
        ? write.QueueRemoveComponent(world, type, entity) : TYE_ECS_INVALID_V1;
}
inline std::uint32_t QueueMarkerMembership(const EcsControlApi& api, void* world,
    TypeId type, TyeEcsEntityV1 entity, bool add) noexcept {
    return QueueMarkerMembership(api.Query, api.Write, world, type, entity, add);
}
}
#endif
