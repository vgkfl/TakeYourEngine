#ifndef TYE_REAL_SCENE_VIEW_H
#define TYE_REAL_SCENE_VIEW_H
#include <stddef.h>
#include <stdint.h>

/* Fixed v1 wire/view identities. Not native C++ type or layout identities. */
#define TYE_REAL_SCENE_VIEW_ID UINT64_C(0x491cf8bd602a3e75)
#define TYE_REAL_SCENE_VIEW_HASH UINT64_C(0x739d06a4c81ef252)
#define TYE_REAL_SCENE_VIEW_VERSION 1u
#define TYE_REAL_SCENE_ARRAY_ID UINT64_C(0x38b27a94f561dce0)
#define TYE_REAL_SCENE_ELEMENT_FORMAT UINT64_C(0x851fdb692c073ea4)
#define TYE_REAL_SCENE_CODEC_ID UINT64_C(0x73d4058c16ae29fb)
#define TYE_REAL_SCENE_REPRESENTATION UINT64_C(0x2c09db74e8f153a6)
#define TYE_REAL_SCENE_RECIPE UINT64_C(0x6ef3851c492ab0d7)
typedef struct TyeRealSceneViewElementV1 {
    uint32_t SpawnCount;
    uint32_t SceneVersion;
} TyeRealSceneViewElementV1;

#ifdef __cplusplus
static_assert(sizeof(TyeRealSceneViewElementV1) == 8);
static_assert(alignof(TyeRealSceneViewElementV1) == 4);
static_assert(offsetof(TyeRealSceneViewElementV1, SpawnCount) == 0);
static_assert(offsetof(TyeRealSceneViewElementV1, SceneVersion) == 4);
#else
_Static_assert(sizeof(TyeRealSceneViewElementV1) == 8, "Scene size");
_Static_assert(_Alignof(TyeRealSceneViewElementV1) == 4, "Scene alignment");
_Static_assert(offsetof(TyeRealSceneViewElementV1, SpawnCount) == 0, "Spawn offset");
_Static_assert(offsetof(TyeRealSceneViewElementV1, SceneVersion) == 4, "Version offset");
#endif
#endif
