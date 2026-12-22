#ifndef TYE_STAGE2_ECS_TEST_BRIDGE_H
#define TYE_STAGE2_ECS_TEST_BRIDGE_H

#include <Ecs/include/Interface/tye/ecs/EcsWorldApi.h>

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void* Stage2CreateWorld(uint32_t index, uint32_t generation);
void* Stage2CreateEmptyCatalogWorld(uint32_t index, uint32_t generation);
void Stage2DestroyWorld(void* world);
const TyeEcsReadApiV1* Stage2GetReadApi(void);
const TyeEcsWriteApiV1* Stage2GetWriteApi(void);
uint32_t Stage2ReadEntities(const void* world, TyeEcsEntityV1* output,
                             uint32_t capacity, uint32_t* count);
uint32_t Stage2CommitWorld(void* world);
uint32_t Stage2CaptureWorld(const void* world, void* output, uint32_t capacity,
                            uint32_t* needed);
uint32_t Stage2RestoreWorld(void* world, const void* data, uint32_t bytes);
uint32_t Stage2SeedRegistryProbe(void* world, uint32_t* entity);
uint32_t Stage2RegistryProbeAlive(void* world, uint32_t entity);
const void* Stage2PositionAddress(void* world, uint32_t valueX);

#ifdef __cplusplus
}
#endif

#endif
