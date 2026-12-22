#ifndef TYE_STAGE2_ENTT_BOUNDARY_ABI_H
#define TYE_STAGE2_ENTT_BOUNDARY_ABI_H

#include <stdint.h>

#if defined(__cplusplus)
extern "C" {
#endif

#if defined(_WIN32)
#define STAGE2_EXPORT __declspec(dllexport)
#else
#define STAGE2_EXPORT __attribute__((visibility("default")))
#endif

enum { STAGE2_BATCH_LIMIT = 16 };

typedef struct Stage2PositionV1 {
    int32_t X;
    int32_t Y;
} Stage2PositionV1;

typedef struct Stage2VelocityV1 {
    int32_t X;
} Stage2VelocityV1;

typedef struct Stage2ComponentContract {
    uint64_t TypeId;
    uint64_t LayoutHash;
    uint32_t Version;
    uint32_t ElementSize;
} Stage2ComponentContract;

typedef struct Stage2ComponentApi {
    uint32_t StructSize;
    uint32_t AbiVersion;
    Stage2ComponentContract Contract;
    void* (*Create)(void);
    void (*Destroy)(void*);
    uint32_t (*Insert)(void*, uint32_t entity, const void* data, uint32_t bytes);
    uint32_t (*Count)(const void*);
    uint64_t (*Revision)(const void*);
    uint64_t (*TypedSum)(const void*);
    uint32_t (*Enumerate)(const void*, uint32_t offset, uint32_t capacity,
                          uint32_t* entities, void* data, uint32_t stride,
                          uint32_t* written);
    uint32_t (*ReadBatch)(const void*, const uint32_t* entities, uint32_t count,
                          uint8_t* present, void* data, uint32_t stride);
} Stage2ComponentApi;

typedef uint32_t (*Stage2GetComponentApiFunction)(Stage2ComponentApi*, uint32_t);
STAGE2_EXPORT uint32_t Stage2GetComponentApi(Stage2ComponentApi*, uint32_t);

#if defined(__cplusplus)
}
#endif

#endif
