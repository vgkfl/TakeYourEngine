#ifndef TYE_TEST_RESOURCE_NATIVE_OWNER_FIXTURE_H
#define TYE_TEST_RESOURCE_NATIVE_OWNER_FIXTURE_H

#include <stdint.h>

/* Stable C scalars returned by the real provider-owned native mutation probe. */
typedef struct TestNativeMutationResult {
    uint32_t Succeeded;
    uint32_t TwoReaderBusy;
    uint32_t OneReaderBusy;
    uint32_t VertexCount;
    uint32_t IndexCount;
    uint64_t PayloadRevision;
    uint64_t PayloadAddress;
    uint64_t ResourceIndex;
    uint64_t ResourceGeneration;
} TestNativeMutationResult;

#endif
