#include "Source.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static pthread_mutex_t TraceMutex = PTHREAD_MUTEX_INITIALIZER;
void TriggerTrace(const char* event, unsigned lane, uint64_t value) {
    const char* path = getenv("TYE_TRIGGER_TRACE");
    if (!path) return;
    pthread_mutex_lock(&TraceMutex);
    FILE* file = fopen(path, "ab");
    if (file) { fprintf(file, "%s %u %llu\n", event, lane, (unsigned long long)value); fclose(file); }
    pthread_mutex_unlock(&TraceMutex);
}
typedef struct Source {
    unsigned Lane, Joined;
    atomic_uint Started, Returning;
    pthread_t Thread;
    TyeAbiExternalWorkV1 Work;
} Source;
static void Pause(void) { const struct timespec delay = {0, 1000000}; nanosleep(&delay, NULL); }
static void* Run(void* opaque) {
    Source* s = (Source*)opaque;
    while (!atomic_load_explicit(&s->Started, memory_order_acquire)) Pause();
    const char* mode = getenv("TYE_TRIGGER_MODE");
    TyeAbiModuleError error = {0};
    uint32_t accepted = 0;
    if (mode && !strcmp(mode, "cancel")) {
        unsigned i;
        for (i = 0; i < 10000 && !s->Work.Cancellation.IsCancellationRequested(s->Work.Cancellation.Context); ++i) Pause();
        accepted = s->Work.Cancellation.IsCancellationRequested(s->Work.Cancellation.Context);
        TriggerTrace("cancel-observed", s->Lane, accepted);
    } else if (mode && !strcmp(mode, "failure")) {
        accepted = s->Work.Completion.Fail(s->Work.Completion.Context, s->Work.Work, s->Work.Sequence, &error);
    } else {
        const uint64_t value = 40 + s->Lane;
        accepted = s->Work.Completion.Complete(s->Work.Completion.Context, s->Work.Work, s->Work.Sequence,
            TEST_RESULT, 1, &value, sizeof(value), &error);
    }
    TriggerTrace("completion", s->Lane, accepted);
    accepted = s->Work.ConfirmExit(s->Work.Completion.Context, s->Work.Work, s->Work.Sequence, &error);
    TriggerTrace("last-access", s->Lane, accepted);
    // The runner releases this independent test gate only after observing both
    // Target callbacks. Neither Target reads source Work/Sequence or state.
    const char* exitPath = getenv("TYE_TRIGGER_EXIT");
    unsigned i;
    for (i = 0; i < 10000; ++i) {
        FILE* gate = exitPath ? fopen(exitPath, "rb") : NULL;
        if (gate) { fclose(gate); break; }
        Pause();
    }
    TriggerTrace("returning", s->Lane, i < 10000);
    atomic_store_explicit(&s->Returning, 1, memory_order_release);
    return NULL;
}
static void TYE_WORK_CALL Cancel(void* opaque) {
    Source* s = (Source*)opaque; TriggerTrace("cancel-request", s->Lane, 1);
}
static uint32_t TYE_WORK_CALL Poll(void* opaque) {
    Source* s = (Source*)opaque;
    const unsigned started = atomic_load_explicit(&s->Started, memory_order_acquire);
    if (!started) return TYE_WORK_SOURCE_PENDING;
    if (started == 2) { s->Joined = 1; return TYE_WORK_SOURCE_DRAINED; }
    if (s->Joined) return TYE_WORK_SOURCE_DRAINED;
    if (!atomic_load_explicit(&s->Returning, memory_order_acquire)) return TYE_WORK_SOURCE_PENDING;
    // Returning is only a scheduling hint. This real join is the exit fence.
    if (pthread_join(s->Thread, NULL) != 0) return TYE_WORK_SOURCE_FAILED;
    s->Joined = 1; TriggerTrace("joined", s->Lane, 1);
    return TYE_WORK_SOURCE_DRAINED;
}
static void TYE_WORK_CALL Release(void* opaque) {
    Source* s = (Source*)opaque; TriggerTrace("released", s->Lane, s->Joined); free(s);
}
uint32_t TriggerSourceCreate(unsigned lane, TyeWorkSourceV1* output) {
    Source* s = (Source*)calloc(1, sizeof(Source)); if (!s) return 0;
    s->Lane = lane; atomic_init(&s->Started, 0); atomic_init(&s->Returning, 0);
    *output = (TyeWorkSourceV1){sizeof(*output), 1, s, Cancel, Poll, Release};
    return 1;
}
void TriggerSourceDiscard(void* source) { free(source); }
uint32_t TriggerSourceStart(void* opaque, const TyeAbiExternalWorkV1* work) {
    Source* s = (Source*)opaque; s->Work = *work;
    if (pthread_create(&s->Thread, NULL, Run, s)) {
        TyeAbiModuleError error = {0};
        work->Completion.Fail(work->Completion.Context, work->Work, work->Sequence, &error);
        work->ConfirmExit(work->Completion.Context, work->Work, work->Sequence, &error);
        atomic_store_explicit(&s->Started, 2, memory_order_release);
        return 0;
    }
    atomic_store_explicit(&s->Started, 1, memory_order_release);
    return 1;
}
