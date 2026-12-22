#ifndef TYE_TRANSFORM_API_H
#define TYE_TRANSFORM_API_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TyeTransformVec3V3 {
    float X, Y, Z;
} TyeTransformVec3V3;

typedef struct TyeTransformQuatV3 {
    float X, Y, Z, W;
} TyeTransformQuatV3;

typedef struct TyeTransformTrsV3 {
    TyeTransformVec3V3 Position;
    TyeTransformQuatV3 Rotation;
    TyeTransformVec3V3 Scale;
} TyeTransformTrsV3;

/* Caller-owned node identities and a synchronous hierarchy reader. No source
 * system or callback/context is retained by Transform. The scope and node
 * generations must remain stable for one operation. Zero is the parent root. */
typedef struct TyeTransformNodeV4 {
    uint32_t WorldIndex, WorldGeneration, Slot, Generation;
} TyeTransformNodeV4;
typedef struct TyeTransformHierarchyV1 {
    uint32_t StructSize, Version;
    uint64_t ContractHash;
    uint32_t (*Alive)(const void*, TyeTransformNodeV4);
    uint32_t (*Parent)(const void*, TyeTransformNodeV4, TyeTransformNodeV4*);
    uint32_t (*Count)(const void*);
} TyeTransformHierarchyV1;
#define TYE_TRANSFORM_HIERARCHY_HASH_V1 UINT64_C(0x5742d903b561a901)
enum { TYE_TRANSFORM_WORLD_API_VERSION_V4 = 4 };
#define TYE_TRANSFORM_WORLD_API_HASH_V4 UINT64_C(0x2fb94be3d9a12504)

enum {
    TYE_TRANSFORM_OK_V3 = 0,
    TYE_TRANSFORM_INVALID_V3 = 1,
    TYE_TRANSFORM_STALE_V3 = 2,
    TYE_TRANSFORM_MISSING_V3 = 3,
    TYE_TRANSFORM_SINGULAR_V3 = 4,
    TYE_TRANSFORM_EXCEPTION_V3 = 5,
    TYE_TRANSFORM_LAYOUT_V3 = 6
};

typedef struct TyeTransformWorldApiV4 {
    uint32_t StructSize;
    uint32_t Version;
    uint64_t ContractHash;
    uint32_t (*SetLocal)(void* world, const TyeTransformHierarchyV1* hierarchy,
                         const void* context, TyeTransformNodeV4 entity,
                         const TyeTransformTrsV3* local);
    uint32_t (*GetLocal)(const void* world, const TyeTransformHierarchyV1* hierarchy,
                         const void* context, TyeTransformNodeV4 entity,
                         TyeTransformTrsV3* out);
    /* Returns the last successful Propagate snapshot. */
    uint32_t (*GetWorld)(const void* world, const TyeTransformHierarchyV1* hierarchy,
                         const void* context, TyeTransformNodeV4 entity,
                         TyeTransformTrsV3* out);
    uint32_t (*Propagate)(void* world, const TyeTransformHierarchyV1* hierarchy,
                          const void* context, uint32_t* changed);
    /* Pure preflight only; the caller must not treat it as an ECS reparent commit. */
    uint32_t (*ComputeKeepWorldLocal)(const TyeTransformTrsV3* desiredWorld,
                                      const TyeTransformTrsV3* newParentWorld,
                                      TyeTransformTrsV3* outLocal);
} TyeTransformWorldApiV4;

#ifdef __cplusplus
}
#endif

#endif
