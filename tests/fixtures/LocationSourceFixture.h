#ifndef TYE_TEST_LOCATION_SOURCE_FIXTURE_H
#define TYE_TEST_LOCATION_SOURCE_FIXTURE_H
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
typedef struct LocationSourceEvidence {
    uint32_t Mode, Failure, Control, Constructs, Binds, GetsOld, GetsNew;
    uint32_t Snapshots, Releases, Destroys, RootDestroys, BadOrder, Live;
    uint32_t Executable, CommandBinds, Runs, RuntimeFailure;
    void* Host;
    void (*Observe)(void*, uint32_t);
    uint32_t Launcher, PortRegisters, PortUnregisters, PortRejects;
    uint32_t Candidate, RestoreMode, Restores, RestoredValue;
    uint32_t QuiesceMode, Prepares, Captures, Commits, Aborts, CommitFailures;
    uintptr_t PreparedObjects[4];
    uint32_t ObjectCommits[4], ObjectAborts[4];
    uint32_t QuiesceEventCount, QuiesceEvents[64];
    uint32_t Topology;
    uint32_t ControlBorrow, StaticControl, StaticMultiRead, Reads, Writes, Refusals, MappedIdentity;
    void* Consumer;
    uint32_t (*CheckExpired)(void*);
    uint32_t ExpectedDenied, Denied;
    const void* LastProvider;
    uint32_t Ordinary;
    uint32_t Installation;
    uint64_t Role;
    uint32_t RemoteContextChecks, ContextChecks;
    const void* ExpectedStaticContext;
    uint32_t ResourceMode, ResourceResolved;
    uint64_t ResourceStableType;
    uint32_t Mixed;
    uint32_t CrossModule, CrossWorldDenied, BindDenialExpected, BindDenialFatal;
    uint32_t BoundProviderIndex, BoundConsumerIndex;
    uint64_t BoundProviderCodeGeneration, BoundConsumerCodeGeneration;
} LocationSourceEvidence;
static inline void LocationProjectTraceWorld(const char* event,
    const LocationSourceEvidence* evidence, uint32_t worldIndex, uint32_t worldGeneration) {
    const char* path = getenv("TYE_LOCATION_PROJECT_TRACE");
    if (!path || !*path) return;
    FILE* output = fopen(path, "a");
    if (!output) return;
    fprintf(output, "%s %u %u %u %llu %u %u %u %llu %u %llu %u %u\n", event, evidence->Runs,
        evidence->Live, evidence->BadOrder,
        (unsigned long long)(evidence->Role ? evidence->Role : 9),
        evidence->Reads, evidence->Writes,
        evidence->BoundProviderIndex,
        (unsigned long long)evidence->BoundProviderCodeGeneration,
        evidence->BoundConsumerIndex,
        (unsigned long long)evidence->BoundConsumerCodeGeneration,
        worldIndex, worldGeneration);
    fclose(output);
}
static inline void LocationProjectTrace(const char* event, const LocationSourceEvidence* evidence) {
    LocationProjectTraceWorld(event, evidence, 0, 0);
}
typedef struct LocationControlApi {
#ifdef __cplusplus
    static constexpr uint64_t TyeControlType = 9901;
    static constexpr uint32_t TyeInterfaceVersion = 1;
    static constexpr uint64_t TyeContractHash = 9902;
#endif
    uint32_t (*Read)(const void*);
    void (*Write)(void*, uint32_t);
} LocationControlApi;
static inline void LocationRecordPrepare(LocationSourceEvidence* e, const void* object) {
    if (e->QuiesceMode < 10) return;
    unsigned index = 0;
    while (index != 4 && e->PreparedObjects[index] && e->PreparedObjects[index] != (uintptr_t)object) ++index;
    if (index == 4) { ++e->BadOrder; return; }
    e->PreparedObjects[index] = (uintptr_t)object;
    const uint32_t event = __atomic_fetch_add(&e->QuiesceEventCount, 1, __ATOMIC_SEQ_CST);
    if (event < 64) e->QuiesceEvents[event] = 100 + index;
}
static inline void LocationRecordFinish(LocationSourceEvidence* e, const void* object, uint32_t commit) {
    if (e->QuiesceMode < 10) return;
    for (unsigned i = 0; i != 4; ++i)
        if (e->PreparedObjects[i] == (uintptr_t)object) {
            if (commit) ++e->ObjectCommits[i]; else ++e->ObjectAborts[i];
            const uint32_t event = __atomic_fetch_add(&e->QuiesceEventCount, 1, __ATOMIC_SEQ_CST);
            if (event < 64) e->QuiesceEvents[event] = (commit ? 300 : 200) + i;
            return;
        }
    ++e->BadOrder;
}
#endif
