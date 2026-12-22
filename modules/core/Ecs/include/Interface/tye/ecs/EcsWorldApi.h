#ifndef TYE_ECS_WORLD_API_H
#define TYE_ECS_WORLD_API_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TyeEcsEntityV1 {
    uint32_t WorldIndex;
    uint32_t WorldGeneration;
    uint32_t Slot;
    uint32_t Generation;
} TyeEcsEntityV1;

typedef struct TyeEcsComponentContractV1 {
    uint64_t TypeId;
    uint64_t LayoutHash;
    uint32_t Version;
    uint32_t ElementBytes;
} TyeEcsComponentContractV1;

enum { TYE_ECS_BATCH_LIMIT_V1 = 64, TYE_ECS_JOIN_TYPES_LIMIT_V1 = 8 };
enum { TYE_ECS_ACCESS_READ_V1 = 1, TYE_ECS_ACCESS_WRITE_V1 = 2 };
enum {
    TYE_ECS_COMPONENT_DATA_V1 = 0,
    TYE_ECS_COMPONENT_MARKER_V1 = 1,
    TYE_ECS_COMPONENT_TAG_V1 = 2,
    TYE_ECS_COMPONENT_LAYER_V1 = 3
};
enum {
    TYE_ECS_QUERY_READ_V1 = 1, TYE_ECS_QUERY_WRITE_V1 = 2,
    TYE_ECS_QUERY_WITH_V1 = 3, TYE_ECS_QUERY_WITHOUT_V1 = 4
};
typedef struct TyeEcsQueryTermV1 {
    uint64_t TypeId;
    uint32_t Role;
} TyeEcsQueryTermV1;
enum {
    TYE_ECS_OK_V1 = 0,
    TYE_ECS_INVALID_V1 = 1,
    TYE_ECS_STALE_V1 = 2,
    TYE_ECS_CYCLE_V1 = 3,
    TYE_ECS_CAPACITY_V1 = 4,
    TYE_ECS_LAYOUT_V1 = 5,
    TYE_ECS_EXCEPTION_V1 = 6,
    TYE_ECS_ABORTED_V1 = 7
};

/* Pointers are borrowed for the synchronous callback only. A zero return
   stops traversal. The entities pointer is null unless IDs were requested. */
typedef uint32_t (*TyeEcsReadPageV1)(void*, const TyeEcsEntityV1*,
                                      const void*, uint32_t count, uint32_t stride);
typedef uint32_t (*TyeEcsWritePageV1)(void*, const TyeEcsEntityV1*,
                                       void*, uint32_t count, uint32_t stride);
/* values[row * typeCount + column] points into World-owned component storage. */
typedef uint32_t (*TyeEcsReadJoinV1)(void*, const TyeEcsEntityV1*,
                                      const void* const*, uint32_t rows,
                                      uint32_t typeCount);
/* writable is null for columns declared read-only. */
typedef uint32_t (*TyeEcsWriteJoinV1)(void*, const TyeEcsEntityV1*,
                                       const void* const* values,
                                       void* const* writable, uint32_t rows,
                                       uint32_t typeCount);

/* Native callers obtain these tables through a Command's Bind-time grant and
   a live Run lease. The C tables do not independently attest that grant. */
typedef struct TyeEcsReadApiV1 {
    uint32_t StructSize;
    uint32_t Version;
    uint64_t ContractHash;
    uint32_t (*Alive)(const void*, TyeEcsEntityV1);
    uint32_t (*Parent)(const void*, TyeEcsEntityV1, TyeEcsEntityV1* out);
    uint32_t (*Children)(const void*, TyeEcsEntityV1, TyeEcsEntityV1* out,
                         uint32_t capacity, uint32_t* count);
    uint32_t (*Count)(const void*);
    uint32_t (*ComponentCount)(const void*, uint64_t typeId);
    uint32_t (*ComponentContract)(const void*, uint64_t typeId,
                                  TyeEcsComponentContractV1* out);
    uint32_t (*VisitPage)(const void*, uint64_t typeId, uint32_t includeEntities,
                          TyeEcsReadPageV1, void* context);
    uint32_t (*VisitJoin)(const void*, const uint64_t* typeIds,
                          uint32_t typeCount, TyeEcsReadJoinV1, void* context);
} TyeEcsReadApiV1;

typedef struct TyeEcsWriteApiV1 {
    uint32_t StructSize;
    uint32_t Version;
    uint64_t ContractHash;
    uint32_t (*QueueCreate)(void*, TyeEcsEntityV1 parent, TyeEcsEntityV1* out);
    uint32_t (*QueueDestroy)(void*, TyeEcsEntityV1);
    uint32_t (*QueueReparent)(void*, TyeEcsEntityV1 child, TyeEcsEntityV1 parent);
    uint32_t (*QueueSetComponent)(void*, uint64_t typeId, TyeEcsEntityV1,
                                  const void* value, uint32_t bytes);
    uint32_t (*QueueRemoveComponent)(void*, uint64_t typeId, TyeEcsEntityV1);
    uint32_t (*VisitPage)(void*, uint64_t typeId, uint32_t includeEntities,
                          TyeEcsWritePageV1, void* context);
    uint32_t (*VisitJoin)(void*, const uint64_t* typeIds,
                          const uint8_t* accessFlags, uint32_t typeCount,
                          TyeEcsWriteJoinV1, void* context);
} TyeEcsWriteApiV1;

/* Query returns data columns only, in term order. With/Without test presence
   and never supply value pointers. Marker-only queries return entities with
   columns=0 and null value arrays. All pointers expire after the callback.
   There must be 1..8 unique terms; an all-Without query visits live entities.
   QueueAddMarker and QueueRemoveComponent publish through structural Commit. */
typedef struct TyeEcsQueryApiV1 {
    uint32_t StructSize;
    uint32_t Version;
    uint64_t ContractHash;
    uint32_t (*Contains)(const void*, uint64_t, TyeEcsEntityV1, uint32_t* present);
    uint32_t (*QueueAddMarker)(void*, uint64_t, TyeEcsEntityV1);
    uint32_t (*VisitRead)(const void*, const TyeEcsQueryTermV1*, uint32_t,
                          TyeEcsReadJoinV1, void*);
    uint32_t (*VisitWrite)(void*, const TyeEcsQueryTermV1*, uint32_t,
                           TyeEcsWriteJoinV1, void*);
} TyeEcsQueryApiV1;

#ifdef __cplusplus
}
#endif

#endif
