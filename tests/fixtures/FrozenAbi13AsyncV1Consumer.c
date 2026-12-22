#include <stddef.h>
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>

/*
 * Independent ABI 13 async-v1 consumer. This fixture intentionally does not
 * include RuntimeModuleCApi.h: the constants and layouts below are the frozen
 * contract observed by an already-built third-party C DSO.
 */

#if defined(_WIN32)
#define FROZEN_ABI_CALL __cdecl
#define FROZEN_ABI_EXPORT __declspec(dllexport)
#else
#define FROZEN_ABI_CALL
#define FROZEN_ABI_EXPORT __attribute__((visibility("default")))
#endif

#pragma pack(push, 8)

#define FROZEN_ERROR_CODE_CAPACITY 64u
#define FROZEN_ERROR_MESSAGE_CAPACITY 384u
#define FROZEN_COMMAND_RUN_SCOPE 4u
#define FROZEN_CALLBACK_LIFETIME 1u
#define FROZEN_TASK_GROUP_FEATURE UINT64_C(0x10)
#define FROZEN_ACCESS_WRITE 1u
#define FROZEN_TASK_FLAG_NONE 0u
#define FROZEN_TASK_GROUP_COMPLETED 3u
#define FROZEN_EXTENSION_QUERY_INTERFACE_ID UINT64_C(0x37cb7d301e4f8259)
#define FROZEN_EXTENSION_QUERY_CONTRACT_HASH UINT64_C(0xa15d8f3c62b947e0)
#define FROZEN_TASK_GROUP_INTERFACE_ID UINT64_C(0xd1497ba6c8325ef0)
#define FROZEN_TASK_GROUP_CONTRACT_HASH UINT64_C(0xa36e901fd58c247b)

typedef struct FrozenHandle {
    uint32_t Index;
    uint32_t Generation;
} FrozenHandle;

typedef struct FrozenGenerationOwner {
    FrozenHandle Module;
    uint64_t CodeGeneration;
} FrozenGenerationOwner;

typedef struct FrozenAsyncScopeIdentity {
    uint32_t Kind;
    uint32_t Reserved0;
    uint64_t Identity;
    uint64_t Generation;
    uint64_t Reserved[1];
} FrozenAsyncScopeIdentity;

typedef struct FrozenOpaqueHandle {
    uint32_t Index;
    uint32_t Generation;
    uint64_t Provider;
} FrozenOpaqueHandle;

typedef struct FrozenTaskHandle {
    FrozenOpaqueHandle Group;
    uint32_t Index;
    uint32_t Generation;
} FrozenTaskHandle;

typedef struct FrozenModuleError {
    char Code[FROZEN_ERROR_CODE_CAPACITY];
    char Message[FROZEN_ERROR_MESSAGE_CAPACITY];
} FrozenModuleError;

typedef struct FrozenExecutionIdentity {
    uint64_t ExecutionSet;
    uint64_t PlanGeneration;
    uint64_t Partition;
    uint64_t Epoch;
    uint64_t CommandHost;
    uint32_t CommandSlot;
    uint32_t CommandGeneration;
    FrozenGenerationOwner Owner;
    FrozenHandle World;
    FrozenAsyncScopeIdentity AsyncScope;
} FrozenExecutionIdentity;

typedef struct FrozenHostExtensionRequest {
    uint32_t StructSize;
    uint32_t MinimumVersion;
    uint32_t MinimumStructSize;
    uint32_t Scope;
    uint64_t InterfaceId;
    uint64_t ContractHash;
    uint64_t Reserved[2];
} FrozenHostExtensionRequest;

typedef struct FrozenHostExtensionQueryApi {
    uint32_t StructSize;
    uint32_t InterfaceVersion;
    uint64_t InterfaceId;
    uint64_t ContractHash;
    uint32_t Scope;
    uint32_t Lifetime;
    void* Context;
    uint32_t (FROZEN_ABI_CALL *QueryExtension)(
        void*, const FrozenHostExtensionRequest*, void*, uint32_t,
        FrozenModuleError*);
    uint64_t Reserved[4];
} FrozenHostExtensionQueryApi;

typedef struct FrozenAsyncAccessPartition {
    uint32_t StructSize;
    uint32_t Mode;
    uint64_t Domain;
    uint64_t Provider;
    uint64_t Object;
    uint64_t Type;
    uint64_t Begin;
    uint64_t End;
    uint64_t Reserved[2];
} FrozenAsyncAccessPartition;

typedef struct FrozenAsyncTaskGroupRequest {
    uint32_t StructSize;
    uint32_t Reserved0;
    FrozenExecutionIdentity Execution;
    FrozenOpaqueHandle ParentWork;
    FrozenOpaqueHandle ParentGroup;
    const FrozenAsyncAccessPartition* ParentAccess;
    uint32_t ParentAccessCount;
    uint32_t Reserved1;
    uint64_t BudgetBytes;
    uint64_t Reserved[2];
} FrozenAsyncTaskGroupRequest;

typedef struct FrozenAsyncTaskRequest {
    uint32_t StructSize;
    uint32_t Flags;
    void* Context;
    uint32_t (FROZEN_ABI_CALL *Invoke)(void*, uint32_t);
    const FrozenAsyncAccessPartition* Access;
    uint32_t AccessCount;
    uint32_t Reserved0;
    uint64_t BudgetBytes;
    uint64_t Reserved[3];
} FrozenAsyncTaskRequest;

typedef struct FrozenAsyncTaskGroupView {
    uint32_t StructSize;
    uint32_t State;
    FrozenOpaqueHandle Group;
    FrozenExecutionIdentity Execution;
    uint64_t PendingTasks;
    uint64_t StateRevision;
    uint64_t Reserved[2];
} FrozenAsyncTaskGroupView;

typedef struct FrozenAsyncTaskGroupHostApi {
    uint32_t StructSize;
    uint32_t InterfaceVersion;
    uint64_t InterfaceId;
    uint64_t ContractHash;
    uint32_t Scope;
    uint32_t Lifetime;
    uint64_t GrantedFeatures;
    void* Context;
    uint32_t (FROZEN_ABI_CALL *TaskGroupBegin)(
        void*, const FrozenAsyncTaskGroupRequest*, FrozenOpaqueHandle*,
        FrozenModuleError*);
    uint32_t (FROZEN_ABI_CALL *TaskSubmit)(
        void*, FrozenOpaqueHandle, const FrozenAsyncTaskRequest*,
        FrozenTaskHandle*, FrozenModuleError*);
    uint32_t (FROZEN_ABI_CALL *TaskGroupCancel)(
        void*, FrozenOpaqueHandle, uint32_t, FrozenModuleError*);
    uint32_t (FROZEN_ABI_CALL *TaskGroupJoin)(
        void*, FrozenOpaqueHandle, uint64_t, FrozenModuleError*);
    uint32_t (FROZEN_ABI_CALL *TaskGroupQuery)(
        void*, FrozenOpaqueHandle, FrozenAsyncTaskGroupView*,
        FrozenModuleError*);
    uint32_t (FROZEN_ABI_CALL *TaskGroupRelease)(
        void*, FrozenOpaqueHandle, FrozenModuleError*);
    uint64_t Reserved[4];
} FrozenAsyncTaskGroupHostApi;

#pragma pack(pop)

_Static_assert(sizeof(FrozenExecutionIdentity) == 104u,
               "frozen execution identity layout changed");
_Static_assert(sizeof(FrozenHostExtensionRequest) == 48u,
               "frozen extension request layout changed");
_Static_assert(sizeof(FrozenHostExtensionQueryApi) == 80u,
               "frozen extension query layout changed");
_Static_assert(sizeof(FrozenAsyncAccessPartition) == 72u,
               "frozen access layout changed");
_Static_assert(sizeof(FrozenAsyncTaskGroupRequest) == 184u,
               "frozen TaskGroup request layout changed");
_Static_assert(sizeof(FrozenAsyncTaskRequest) == 72u,
               "frozen Task request layout changed");
_Static_assert(sizeof(FrozenAsyncTaskGroupView) == 160u,
               "frozen TaskGroup view layout changed");
_Static_assert(sizeof(FrozenAsyncTaskGroupHostApi) == 128u,
               "frozen TaskGroup table layout changed");
_Static_assert(offsetof(FrozenAsyncTaskGroupHostApi, TaskGroupBegin) == 48u,
               "frozen TaskGroup prefix changed");

static void CopyErrorCode(
    char* output,
    uint32_t capacity,
    const FrozenModuleError* error,
    const char* fallback) {
    const char* source =
        error != NULL && error->Code[0] != '\0' ? error->Code : fallback;
    size_t length;
    if (output == NULL || capacity == 0u) return;
    length = strlen(source);
    if (length >= capacity) length = capacity - 1u;
    memcpy(output, source, length);
    output[length] = '\0';
}

static uint32_t FROZEN_ABI_CALL RunFrozenTask(
    void* context,
    uint32_t cancellationRequested) {
    _Atomic uint32_t* runs = (_Atomic uint32_t*)context;
    if (runs == NULL || cancellationRequested != 0u) return 0u;
    atomic_fetch_add_explicit(runs, 1u, memory_order_release);
    return 1u;
}

FROZEN_ABI_EXPORT uint32_t TyeFrozenAbi13AsyncV1Exercise(
    const void* extensionsValue,
    const void* executionValue,
    const void* parentAccessValue,
    char* errorCode,
    uint32_t errorCodeCapacity) {
    const FrozenHostExtensionQueryApi* extensions =
        (const FrozenHostExtensionQueryApi*)extensionsValue;
    const FrozenExecutionIdentity* execution =
        (const FrozenExecutionIdentity*)executionValue;
    const FrozenAsyncAccessPartition* parentAccess =
        (const FrozenAsyncAccessPartition*)parentAccessValue;
    FrozenHostExtensionRequest query;
    FrozenAsyncTaskGroupHostApi api;
    _Alignas(FrozenAsyncTaskGroupHostApi)
        unsigned char prefixStorage[48u + sizeof(uint64_t)];
    FrozenAsyncTaskGroupHostApi* prefix =
        (FrozenAsyncTaskGroupHostApi*)prefixStorage;
    FrozenAsyncTaskGroupRequest groupRequest;
    FrozenAsyncTaskRequest taskRequest;
    FrozenAsyncTaskGroupView view;
    FrozenOpaqueHandle group;
    FrozenTaskHandle task;
    FrozenModuleError error;
    _Atomic uint32_t taskRuns = 0u;

    if (errorCode != NULL && errorCodeCapacity != 0u) errorCode[0] = '\0';
    if (extensions == NULL || execution == NULL || parentAccess == NULL ||
        extensions->StructSize != sizeof(*extensions) ||
        extensions->InterfaceVersion != 1u ||
        extensions->InterfaceId != FROZEN_EXTENSION_QUERY_INTERFACE_ID ||
        extensions->ContractHash != FROZEN_EXTENSION_QUERY_CONTRACT_HASH ||
        extensions->Scope != FROZEN_COMMAND_RUN_SCOPE ||
        extensions->Lifetime != FROZEN_CALLBACK_LIFETIME ||
        extensions->Context == NULL || extensions->QueryExtension == NULL) {
        CopyErrorCode(errorCode, errorCodeCapacity, NULL,
                      "frozen_v1.extension_query_layout");
        return 0u;
    }

    memset(&query, 0, sizeof(query));
    query.StructSize = (uint32_t)sizeof(query);
    query.MinimumVersion = 1u;
    query.MinimumStructSize = 48u;
    query.Scope = FROZEN_COMMAND_RUN_SCOPE;
    query.InterfaceId = FROZEN_TASK_GROUP_INTERFACE_ID;
    query.ContractHash = FROZEN_TASK_GROUP_CONTRACT_HASH;
    memset(prefixStorage, 0, sizeof(prefixStorage));
    memset(prefixStorage + 48u, 0xa5, sizeof(uint64_t));
    memset(&error, 0, sizeof(error));
    if (extensions->QueryExtension(
            extensions->Context, &query, prefix, 48u, &error) == 0u ||
        prefix->StructSize != sizeof(api) || prefix->InterfaceVersion != 1u ||
        prefix->InterfaceId != FROZEN_TASK_GROUP_INTERFACE_ID ||
        prefix->ContractHash != FROZEN_TASK_GROUP_CONTRACT_HASH ||
        prefix->Scope != FROZEN_COMMAND_RUN_SCOPE ||
        prefix->Lifetime != FROZEN_CALLBACK_LIFETIME ||
        prefix->GrantedFeatures != FROZEN_TASK_GROUP_FEATURE ||
        prefix->Context == NULL ||
        memcmp(prefixStorage + 48u,
               "\245\245\245\245\245\245\245\245",
               sizeof(uint64_t)) != 0) {
        CopyErrorCode(errorCode, errorCodeCapacity, &error,
                      "frozen_v1.task_group_prefix");
        return 0u;
    }

    query.MinimumStructSize = (uint32_t)sizeof(api);
    memset(&api, 0, sizeof(api));
    memset(&error, 0, sizeof(error));
    if (extensions->QueryExtension(
            extensions->Context, &query, &api, (uint32_t)sizeof(api),
            &error) == 0u ||
        api.StructSize != sizeof(api) || api.InterfaceVersion != 1u ||
        api.InterfaceId != FROZEN_TASK_GROUP_INTERFACE_ID ||
        api.ContractHash != FROZEN_TASK_GROUP_CONTRACT_HASH ||
        api.Scope != FROZEN_COMMAND_RUN_SCOPE ||
        api.Lifetime != FROZEN_CALLBACK_LIFETIME ||
        api.GrantedFeatures != FROZEN_TASK_GROUP_FEATURE ||
        api.Context == NULL || api.Context != prefix->Context ||
        api.TaskGroupBegin == NULL ||
        api.TaskSubmit == NULL || api.TaskGroupCancel == NULL ||
        api.TaskGroupJoin == NULL || api.TaskGroupQuery == NULL ||
        api.TaskGroupRelease == NULL) {
        CopyErrorCode(errorCode, errorCodeCapacity, &error,
                      "frozen_v1.task_group_query");
        return 0u;
    }

    memset(&groupRequest, 0, sizeof(groupRequest));
    groupRequest.StructSize = (uint32_t)sizeof(groupRequest);
    groupRequest.Execution = *execution;
    groupRequest.ParentAccess = parentAccess;
    groupRequest.ParentAccessCount = 1u;
    memset(&group, 0, sizeof(group));
    memset(&error, 0, sizeof(error));
    if (api.TaskGroupBegin(
            api.Context, &groupRequest, &group, &error) == 0u) {
        CopyErrorCode(errorCode, errorCodeCapacity, &error,
                      "frozen_v1.task_group_begin");
        return 0u;
    }

    memset(&taskRequest, 0, sizeof(taskRequest));
    taskRequest.StructSize = (uint32_t)sizeof(taskRequest);
    taskRequest.Flags = FROZEN_TASK_FLAG_NONE;
    taskRequest.Context = &taskRuns;
    taskRequest.Invoke = &RunFrozenTask;
    taskRequest.Access = parentAccess;
    taskRequest.AccessCount = 1u;
    memset(&task, 0, sizeof(task));
    memset(&error, 0, sizeof(error));
    if (api.TaskSubmit(
            api.Context, group, &taskRequest, &task, &error) == 0u ||
        api.TaskGroupJoin(
            api.Context, group, UINT64_C(1000000000), &error) == 0u) {
        FrozenModuleError cleanupError;
        memset(&cleanupError, 0, sizeof(cleanupError));
        (void)api.TaskGroupCancel(api.Context, group, 0u, &cleanupError);
        (void)api.TaskGroupJoin(
            api.Context, group, UINT64_C(1000000000), &cleanupError);
        (void)api.TaskGroupRelease(api.Context, group, &cleanupError);
        CopyErrorCode(errorCode, errorCodeCapacity, &error,
                      "frozen_v1.task_submit_or_join");
        return 0u;
    }

    memset(&view, 0, sizeof(view));
    view.StructSize = (uint32_t)sizeof(view);
    memset(&error, 0, sizeof(error));
    if (api.TaskGroupQuery(api.Context, group, &view, &error) == 0u ||
        view.State != FROZEN_TASK_GROUP_COMPLETED ||
        view.PendingTasks != 0u ||
        atomic_load_explicit(&taskRuns, memory_order_acquire) != 1u ||
        api.TaskGroupRelease(api.Context, group, &error) == 0u) {
        FrozenModuleError cleanupError;
        memset(&cleanupError, 0, sizeof(cleanupError));
        (void)api.TaskGroupCancel(api.Context, group, 0u, &cleanupError);
        (void)api.TaskGroupJoin(
            api.Context, group, UINT64_C(1000000000), &cleanupError);
        (void)api.TaskGroupRelease(api.Context, group, &cleanupError);
        CopyErrorCode(errorCode, errorCodeCapacity, &error,
                      "frozen_v1.task_group_result");
        return 0u;
    }
    return 1u;
}
