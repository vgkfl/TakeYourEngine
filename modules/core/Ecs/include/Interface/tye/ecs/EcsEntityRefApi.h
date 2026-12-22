#ifndef TYE_ECS_ENTITY_REF_API_H
#define TYE_ECS_ENTITY_REF_API_H
#include <Ecs/include/Interface/tye/ecs/EcsWorldApi.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Persistent identity; zero is an empty reference. Never an address or EnTT ID. */
typedef struct TyeEcsEntityRefV1 { uint64_t High; uint64_t Low; } TyeEcsEntityRefV1;
typedef struct TyeEcsEntityRefApiV1 {
    uint32_t (*Get)(const void*, TyeEcsEntityV1, TyeEcsEntityRefV1*);
    uint32_t (*Resolve)(const void*, TyeEcsEntityRefV1, TyeEcsEntityV1*);
    /* Authoring/import only, under exclusive ECS borrow; rejects duplicate IDs. */
    uint32_t (*Assign)(void*, TyeEcsEntityV1, TyeEcsEntityRefV1);
} TyeEcsEntityRefApiV1;
#ifdef __cplusplus
}
#endif
#endif
