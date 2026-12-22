#if defined(__linux__)
#define _GNU_SOURCE
#endif
#include <ModuleManager/include/Interface/tye/module/RuntimeModuleCApi.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
#include <windows.h>
#else
#include <pthread.h>
#include <sched.h>
#include <errno.h>
#endif
/* This is a standalone C source adapter. It owns the native thread it creates;
 * Host never takes native thread ownership or invokes a test-only exit API. */
typedef void (*Hook)(void*, unsigned);
typedef struct Source {
    Hook Notify;
    void* Control;
    TyeAbiExternalWorkV1 Work;
    atomic_uint Started;
    atomic_uint Fail;
    atomic_uint Returning;
#if defined(_WIN32)
    HANDLE Thread;
#else
    pthread_t Thread;
#endif
    unsigned Joined;
} Source;
static Hook UnloadHook;
static void* UnloadControl;
#if defined(_WIN32)
BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved) {
    (void)instance; (void)reserved;
    if (reason == DLL_PROCESS_DETACH && UnloadHook) UnloadHook(UnloadControl, 9);
    return TRUE;
}
#else
__attribute__((destructor)) static void Unloaded(void) {
    if (UnloadHook) UnloadHook(UnloadControl, 9);
}
#endif
static void Yield(void) {
#if defined(_WIN32)
    SwitchToThread();
#else
    sched_yield();
#endif
}
#if defined(_WIN32)
static DWORD WINAPI Run(void* opaque)
#else
static void* Run(void* opaque)
#endif
{
    Source* source = (Source*)opaque;
    while (!atomic_load_explicit(&source->Started, memory_order_acquire)) Yield();
    source->Notify(source->Control, 1); /* execution gate */
    TyeAbiModuleError error = {0};
    if (source->Work.Cancellation.IsCancellationRequested(source->Work.Cancellation.Context))
        source->Notify(source->Control, 7);
    source->Work.Completion.Complete(source->Work.Completion.Context, source->Work.Work,
        source->Work.Sequence, 0, 0, NULL, 0, &error);
    source->Work.ConfirmExit(source->Work.Completion.Context, source->Work.Work, source->Work.Sequence, &error);
    source->Notify(source->Control, 2); /* parked AFTER ConfirmExit returned to DSO */
    atomic_store_explicit(&source->Returning, 1, memory_order_release);
#if defined(_WIN32)
    return 0;
#else
    return NULL;
#endif
}
static void TYE_WORK_CALL Cancel(void* opaque) {
    Source* source = (Source*)opaque;
    source->Notify(source->Control, 4);
}
static uint32_t TYE_WORK_CALL Poll(void* opaque) {
    Source* source = (Source*)opaque;
    source->Notify(source->Control, 3);
    if (atomic_load_explicit(&source->Fail, memory_order_acquire)) return TYE_WORK_SOURCE_FAILED;
    unsigned started = atomic_load_explicit(&source->Started, memory_order_acquire);
    if (!started) return TYE_WORK_SOURCE_PENDING;
    if (started == 2) return TYE_WORK_SOURCE_DRAINED;
    if (source->Joined) return TYE_WORK_SOURCE_DRAINED;
#if defined(_WIN32)
    if (WaitForSingleObject(source->Thread, 0) != WAIT_OBJECT_0) return TYE_WORK_SOURCE_PENDING;
    CloseHandle(source->Thread);
#elif defined(__APPLE__)
    /* macOS has no pthread_tryjoin_np. This deliberately adversarial adapter
     * may wait in join after the DSO return gate. Returning is only a hint to
     * schedule join, NEVER exit evidence. The actual pthread_join is the fence;
     * Host must contain even a waiting adapter in its existing WorkerArena. */
    if (!atomic_load_explicit(&source->Returning, memory_order_acquire)) return TYE_WORK_SOURCE_PENDING;
    if (pthread_join(source->Thread, NULL) != 0) return TYE_WORK_SOURCE_FAILED;
#else
    int status = pthread_tryjoin_np(source->Thread, NULL);
    if (status == EBUSY) return TYE_WORK_SOURCE_PENDING;
    if (status != 0) return TYE_WORK_SOURCE_FAILED;
#endif
    source->Joined = 1;
    return TYE_WORK_SOURCE_DRAINED;
}
static void TYE_WORK_CALL Release(void* opaque) {
    Source* source = (Source*)opaque;
    source->Notify(source->Control, 5);
    free(source);
}
TYE_ABI_EXPORT uint32_t CreateSource(Hook hook, void* control, TyeWorkSourceV1* out) {
    Source* source = (Source*)calloc(1, sizeof(Source));
    if (!source) return 0;
    source->Notify = hook; source->Control = control;
    atomic_init(&source->Started, 0);
    atomic_init(&source->Fail, 0);
    atomic_init(&source->Returning, 0);
    UnloadHook = hook; UnloadControl = control;
    *out = (TyeWorkSourceV1){sizeof(*out), 1, source, Cancel, Poll, Release};
    return 1;
}
TYE_ABI_EXPORT uint32_t StartSource(void* opaque, const TyeAbiExternalWorkV1* work) {
    Source* source = (Source*)opaque;
    source->Work = *work;
    /* No Poll may touch Thread until its creation and handle publication finish. */
#if defined(_WIN32)
    source->Thread = CreateThread(NULL, 0, Run, source, 0, NULL);
    if (!source->Thread) return 0;
#else
    if (pthread_create(&source->Thread, NULL, Run, source) != 0) return 0;
#endif
    atomic_store_explicit(&source->Started, 1, memory_order_release);
    return 1;
}
/* A source with no scheduled execution is already physically drained. The Arm
 * caller still owns the final Work-access declaration after receiving endpoints. */
TYE_ABI_EXPORT void MarkUnstartedDrained(void* opaque) {
    atomic_store_explicit(&((Source*)opaque)->Started, 2, memory_order_release);
}
TYE_ABI_EXPORT uint32_t AbandonUnstarted(const TyeAbiExternalWorkV1* work) {
    TyeAbiModuleError error = {0};
    return work->ConfirmExit(work->Completion.Context, work->Work, work->Sequence, &error);
}
TYE_ABI_EXPORT void DiscardUnadmitted(void* opaque) { free(opaque); }
TYE_ABI_EXPORT uint32_t TYE_ABI_CALL CooperativeTask(void* opaque, const TyeWorkCancellationV1* cancellation) {
    Source* source = (Source*)opaque;
    source->Notify(source->Control, 6);
    while (!cancellation->IsCancellationRequested(cancellation->Context)) Yield();
    source->Notify(source->Control, 7);
    return 1;
}
/* Executes a real C consumer of the queried lifecycle extension. */
TYE_ABI_EXPORT uint32_t ArmSource(const TyeWorkSourceHostV1* api, uint64_t trigger,
    const TyeWorkSourceV1* source, TyeAbiExternalWorkV1* out, TyeAbiModuleError* error) {
    TyeAbiAsyncWorkRequest request;
    memset(&request, 0, sizeof(request)); request.StructSize = sizeof(request);
    request.Kind = TYE_ABI_ASYNC_WORK_EXTERNAL_COMPLETION;
    return api->Arm(api->Header.Context, trigger, &request, source, out, error);
}
TYE_ABI_EXPORT void* CreateTask(Hook hook, void* control) {
    Source* source = (Source*)calloc(1, sizeof(Source));
    if (source) { source->Notify = hook; source->Control = control; }
    UnloadHook = hook; UnloadControl = control;
    return source;
}
TYE_ABI_EXPORT void DestroyTask(void* context) { free(context); }
TYE_ABI_EXPORT uint32_t SubmitTask(const TyeAbiWorkLifecycleHostV1* api,
    TyeAbiOpaqueHandle group, void* context, const TyeAbiAsyncAccessPartition* access,
    TyeAbiTaskHandle* task, TyeAbiModuleError* error) {
    TyeAbiAsyncTaskRequestV2 request;
    memset(&request, 0, sizeof(request)); request.StructSize = sizeof(request);
    request.Context = context; request.Invoke = CooperativeTask;
    request.Access = access; request.AccessCount = 1;
    return api->TaskSubmit(api->Context, group, &request, task, error);
}

TYE_ABI_EXPORT void FailSource(void* opaque) {
    atomic_store_explicit(&((Source*)opaque)->Fail, 1, memory_order_release);
}
TYE_ABI_EXPORT uint32_t CompleteUnstarted(const TyeAbiExternalWorkV1* work) {
    TyeAbiModuleError error = {0};
    if (work->Cancellation.IsCancellationRequested(work->Cancellation.Context)) return 0;
    if (!work->Completion.Complete(work->Completion.Context, work->Work,
        work->Sequence, 0, 0, NULL, 0, &error)) return 0;
    return work->ConfirmExit(work->Completion.Context, work->Work, work->Sequence, &error);
}
