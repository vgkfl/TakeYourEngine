#ifndef TYE_ECS_AUTHORING_API_H
#define TYE_ECS_AUTHORING_API_H
#include <Ecs/include/Interface/tye/ecs/EcsWorldApi.h>
#include <Ecs/include/Interface/tye/ecs/EcsEntityRefApi.h>
#ifdef __cplusplus
extern "C" {
#endif

/* One prepared, owner-local batch. All calls require the same exclusive ECS
   Control borrow; a token never grants access or outlives that borrow. The
   caller prepares its other domain owners before adopting any of them. */
typedef struct TyeEcsAuthoringTokenV1 {
    uint64_t Value;
    uint32_t WorldIndex;
    uint32_t WorldGeneration;
} TyeEcsAuthoringTokenV1;
typedef struct TyeEcsAuthoringApiV1 {
    uint32_t (*Begin)(void*, TyeEcsAuthoringTokenV1*);
    uint32_t (*Create)(void*, TyeEcsAuthoringTokenV1, TyeEcsEntityV1*);
    uint32_t (*Destroy)(void*, TyeEcsAuthoringTokenV1, TyeEcsEntityV1);
    uint32_t (*Reparent)(void*, TyeEcsAuthoringTokenV1, TyeEcsEntityV1, TyeEcsEntityV1);
    uint32_t (*Set)(void*, TyeEcsAuthoringTokenV1, uint64_t, TyeEcsEntityV1, const void*, uint32_t);
    uint32_t (*AddMarker)(void*, TyeEcsAuthoringTokenV1, uint64_t, TyeEcsEntityV1);
    uint32_t (*Remove)(void*, TyeEcsAuthoringTokenV1, uint64_t, TyeEcsEntityV1);
    uint32_t (*Reference)(const void*, TyeEcsAuthoringTokenV1, TyeEcsEntityV1, TyeEcsEntityRefV1*);
    /* Seal performs all fallible structural preparation. A sealed batch can
       only be adopted or aborted; adoption swaps already prepared storage. */
    uint32_t (*Seal)(void*, TyeEcsAuthoringTokenV1);
    uint32_t (*Ready)(const void*, TyeEcsAuthoringTokenV1);
    uint32_t (*Adopt)(void*, TyeEcsAuthoringTokenV1);
    uint32_t (*Abort)(void*, TyeEcsAuthoringTokenV1);
    uint32_t (*Alive)(const void*, TyeEcsAuthoringTokenV1, TyeEcsEntityV1);
    uint32_t (*Parent)(const void*, TyeEcsAuthoringTokenV1, TyeEcsEntityV1, TyeEcsEntityV1*);
    uint32_t (*Count)(const void*, TyeEcsAuthoringTokenV1);
} TyeEcsAuthoringApiV1;
#ifdef __cplusplus
}
#endif
#endif
