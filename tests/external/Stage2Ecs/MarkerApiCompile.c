#include <Ecs/include/Interface/tye/ecs/EcsWorldApi.h>

static uint32_t ReadMarkers(void* raw, const TyeEcsEntityV1* entities,
                            const void* const* values, uint32_t rows, uint32_t columns) {
    uint32_t* count = (uint32_t*)raw;
    if (!entities || values || !rows || columns) return 0;
    *count += rows;
    return 1;
}

uint32_t Stage2MarkerCQuery(const TyeEcsQueryApiV1* api, void* world, uint64_t type) {
    uint32_t count = 0;
    const TyeEcsQueryTermV1 term = {type, TYE_ECS_QUERY_WITH_V1};
    if (!api || api->StructSize != sizeof(*api) || api->Version != 1 || !api->VisitRead ||
        api->VisitRead(world, &term, 1, ReadMarkers, &count) != TYE_ECS_OK_V1) return 0;
    return count;
}
