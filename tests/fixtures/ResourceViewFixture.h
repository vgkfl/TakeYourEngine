#ifndef TYE_TEST_RESOURCE_VIEW_FIXTURE_H
#define TYE_TEST_RESOURCE_VIEW_FIXTURE_H
#include <ResourceManager/include/Interface/tye/resource/ResourceViewCApi.h>
#define TEST_MESH_VIEW_ID UINT64_C(0x182c435680790123)
#define TEST_MESH_VIEW_HASH UINT64_C(0x71882cad912673f0)
#define TEST_MESH_VIEW_HASH_V2 UINT64_C(0x71882cad912673f1)
#define TEST_VERTEX_FORMAT UINT64_C(0x9a451234823ab010)
#define TEST_INDEX_FORMAT UINT64_C(0x9a451234823ab011)
typedef struct TestViewVertex { float X, Y, Z; } TestViewVertex;
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <string.h>
/* Test-only evidence stream; no runtime calls or payload access. */
static inline void ViewEvidence(const char* event, uint64_t a, uint64_t b,
                                uint64_t c, uint64_t d) {
    const char* path = getenv("TYE_TEST_VIEW_EVIDENCE");
    FILE* file = path ? fopen(path, "ab") : NULL;
    if (file) {
        fprintf(file, "%s %llu %llu %llu %llu\n", event,
            (unsigned long long)a, (unsigned long long)b,
            (unsigned long long)c, (unsigned long long)d);
        fclose(file);
    }
}

/* Finite H measurement helpers, local to test DSOs. No public SDK additions. */
#if defined(__clang__) || defined(__GNUC__)
#define TYE_VIEW_BENCH_NOINLINE __attribute__((noinline, unused))
static inline void ViewBenchFence(const void* pointer) {
    __asm__ __volatile__("" : : "r"(pointer) : "memory");
}
#else
#define TYE_VIEW_BENCH_NOINLINE
static inline void ViewBenchFence(const void* pointer) { (void)pointer; }
#endif
typedef struct ViewBenchSample {
    uint64_t Elements, Operations, Nanoseconds;
    unsigned Batch, Mode;
    double Sum;
} ViewBenchSample;
static inline uint64_t ViewBenchNow(void) {
#if defined(__unix__) || defined(__APPLE__)
    struct timespec time;
    if (clock_gettime(CLOCK_MONOTONIC, &time) != 0) return 0;
    return (uint64_t)time.tv_sec * UINT64_C(1000000000) + (uint64_t)time.tv_nsec;
#else
    return 0; /* This finite measurement has not been ported to another clock. */
#endif
}
static TYE_VIEW_BENCH_NOINLINE double ViewBenchDirect(const TestViewVertex* vertices, uint64_t count) {
    /* Compiler-only memory clobber stops hoisting/reusing a whole batch's sum.
       No volatile element load, per-element clock/log or runtime fence. */
    ViewBenchFence(vertices);
    double sum = 0;
    for (uint64_t i = 0; i < count; ++i) sum += vertices[i].X + vertices[i].Y + vertices[i].Z;
    return sum;
}
static inline uint64_t ViewBenchOperations(uint64_t elements) {
    const uint64_t count = UINT64_C(262144) / elements;
    return count < 8 ? 8 : count;
}
static inline int ViewBenchWrite(const char* language, const ViewBenchSample* samples, unsigned count) {
    const char* path = getenv("TYE_TEST_VIEW_BENCHMARK");
    FILE* file = path ? fopen(path, "ab") : NULL;
    if (!file) return 0;
    for (unsigned i = 0; i < count; ++i) {
        const ViewBenchSample* s = &samples[i];
        fprintf(file, "H %s %llu %u %u %llu %llu %.0f\n", language,
            (unsigned long long)s->Elements, s->Batch, s->Mode,
            (unsigned long long)s->Operations, (unsigned long long)s->Nanoseconds, s->Sum);
    }
    return fclose(file) == 0;
}
#endif
