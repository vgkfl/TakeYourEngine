#include <ModuleManager/include/Interface/tye/module/AccessTaskCApi.h>
#include <ResourceManager/include/Interface/tye/resource/ResourceBorrowQueryCApi.h>
#include "StructuredTaskV1RejectionFixture.h"
#include <stdlib.h>
#include <string.h>

static uint32_t CheckTaskExtensions(const TyeTaskInvocationV2* invocation, unsigned shared) {
    TyeAbiHostExtensionRequest request = {0}; TyeAbiModuleError error = {0};
    TyeStructuredTaskHostV2 table = {0}, unchanged;
    /* Public table/context values are copyable within the same live callback. */
    const TyeAbiHostExtensionQueryApi queryCopy = invocation->Extensions;
    const TyeAbiHostExtensionQueryApi* query = &queryCopy;
    if (invocation->StructSize != sizeof(*invocation) || query->StructSize != sizeof(*query) ||
        query->Scope != TYE_ABI_HOST_SCOPE_TASK_RUN || !query->QueryExtension ||
        query->Context != invocation->Tasks->Header.Context) return 0;
    request.StructSize = sizeof(request); request.Scope = TYE_ABI_HOST_SCOPE_TASK_RUN;
    request.MinimumVersion = TYE_STRUCTURED_TASK_VERSION; request.MinimumStructSize = sizeof(table);
    request.InterfaceId = TYE_STRUCTURED_TASK_INTERFACE_ID; request.ContractHash = TYE_STRUCTURED_TASK_CONTRACT_HASH;
    for (uint32_t prefix = sizeof(TyeHostTableHeaderV1); prefix <= sizeof(table); prefix += sizeof(void*)) {
        unsigned char bytes[sizeof(table) + 8]; memset(bytes, 0x6d, sizeof(bytes));
        request.MinimumStructSize = prefix;
        if (!query->QueryExtension(query->Context, &request, bytes, prefix, &error)) return 0;
        for (uint32_t i = prefix; i < sizeof(bytes); ++i) if (bytes[i] != 0x6d) return 0;
    }
    request.MinimumStructSize = sizeof(table);
    if (!query->QueryExtension(query->Context, &request, &table, sizeof(table), &error) ||
        table.Header.Context != query->Context || table.Header.InterfaceVersion != 2) return 0;
    unchanged = table; request.InterfaceId = TYE_TEST_STRUCTURED_TASK_V1_ID;
    request.ContractHash = TYE_TEST_STRUCTURED_TASK_V1_HASH; request.MinimumVersion = 1;
    if (query->QueryExtension(query->Context, &request, &table, sizeof(table), &error) ||
        memcmp(&table, &unchanged, sizeof(table))) return 0;
    /* Shared cases in this fixture delegate Provider native storage, not Resource. */
    {
        TyeResourceBorrowQueryHostV1 resource = {0}, original = resource;
        request.InterfaceId = TYE_RESOURCE_BORROW_QUERY_INTERFACE_ID;
        request.ContractHash = TYE_RESOURCE_BORROW_QUERY_CONTRACT_HASH; request.MinimumStructSize = sizeof(resource);
        if (query->QueryExtension(query->Context, &request, &resource, sizeof(resource), &error) ||
            memcmp(&resource, &original, sizeof(resource))) return 0;
    }
    if (!shared) {
        TyeAccessRunV1 access = {0}, original = access;
        request.InterfaceId = TYE_ACCESS_RUN_INTERFACE_ID;
        request.ContractHash = TYE_ACCESS_RUN_CONTRACT_HASH; request.MinimumStructSize = sizeof(access);
        if (invocation->Access || query->QueryExtension(query->Context, &request, &access, sizeof(access), &error) ||
            memcmp(&access, &original, sizeof(access))) return 0;
    }
    return 1;
}

typedef struct Payload {
    unsigned Value, Nested;
    TyeAbiHostExtensionQueryApi ForeignExtensions;
    TyeStructuredTaskHostV2 Foreign;
    TyeTaskGroup ForeignGroup;
    TyeWorkCancellationV1 ForeignCancellation, SavedCancellation;
} Payload;
static void TYE_ABI_CALL Drop(void* p) { free(p); }

static uint32_t RejectRepeatedJoin(const TyeStructuredTaskHostV2* host, TyeTaskGroup group) {
    TyeTaskGroupStatusV1 before = {0}, after = {0}; TyeAbiModuleError error = {0};
    before.StructSize = sizeof(before); after.StructSize = sizeof(after);
    if (!host->Query(host->Header.Context, group, &before, &error) ||
        host->Join(host->Header.Context, group, 0, &error) ||
        strcmp(error.Code, "async.task_group_already_joined")) return 0;
    return host->Query(host->Header.Context, group, &after, &error) && !memcmp(&before, &after, sizeof(before));
}

static uint32_t RejectForeignQuery(const TyeAbiHostExtensionQueryApi* query) {
    TyeAbiHostExtensionRequest request = {0}; TyeStructuredTaskHostV2 output = {0}, before = output;
    TyeAbiModuleError error = {0};
    if (!query->QueryExtension) return 1;
    request.StructSize = sizeof(request); request.Scope = TYE_ABI_HOST_SCOPE_TASK_RUN;
    request.MinimumVersion = TYE_STRUCTURED_TASK_VERSION; request.MinimumStructSize = sizeof(output);
    request.InterfaceId = TYE_STRUCTURED_TASK_INTERFACE_ID; request.ContractHash = TYE_STRUCTURED_TASK_CONTRACT_HASH;
    return !query->QueryExtension(query->Context, &request, &output, sizeof(output), &error) &&
        !memcmp(&output, &before, sizeof(output));
}
typedef struct AccessPayload { TyeAccessGrant Grant, Foreign; unsigned Nested, Writable; uint64_t Bytes;
    TyeAbiHostExtensionQueryApi ForeignExtensions; } AccessPayload;
static uint32_t TYE_ABI_CALL AccessInvoke(const TyeTaskInvocationV2* invocation) {
    if (!CheckTaskExtensions(invocation, 1)) return TYE_TASK_FAILED;
    AccessPayload* p = invocation->Payload;
    if (!RejectForeignQuery(&p->ForeignExtensions)) return TYE_TASK_FAILED;
    const TyeAccessRunV1* access = invocation->Access;
    const TyeStructuredTaskHostV2* tasks = invocation->Tasks;
    TyeAbiModuleError error = {0}; TyeBatchViewV1 view = {0};
    if (!access || access->Header.Scope != TYE_ABI_HOST_SCOPE_TASK_RUN) return TYE_TASK_FAILED;
    view.StructSize = sizeof(view);
    if (access->Borrow(access->Header.Context, p->Foreign, &view, &error)) return TYE_TASK_FAILED;
    if (!access->Borrow(access->Header.Context, p->Grant, &view, &error) || view.ByteExtent != p->Bytes ||
        view.Mode != (p->Writable ? TYE_ABI_ACCESS_WRITE : TYE_ABI_ACCESS_READ) ||
        (p->Writable ? view.WriteData == NULL : view.WriteData != NULL)) return TYE_TASK_FAILED;
    if (p->Writable) *(uint64_t*)view.WriteData = 321;
    else if (*(const uint64_t*)view.ReadData != 321) return TYE_TASK_FAILED;
    if (!access->ReleaseBorrow(access->Header.Context, view.Borrow, &error) ||
        access->ReleaseBorrow(access->Header.Context, view.Borrow, &error)) return TYE_TASK_FAILED;
    if (p->Nested) for (unsigned childWrite = 0; childWrite < 2; ++childWrite) {
        TyeGrantUseV1 use = {p->Grant, childWrite ? TYE_ABI_ACCESS_WRITE : TYE_ABI_ACCESS_READ, 0};
        TyeTaskGroupRequestV1 request = {0}; TyeTaskGroup group = {0}; TyeTaskRequestV2 task = {0};
        TyeAbiTaskHandle handle = {0}; TyeTaskReclaimV1 reclaimed = {0};
        request.StructSize = sizeof(request); request.AccessMode = TYE_TASK_GRANTED_ACCESS;
        request.Parent = invocation->Self.Group; request.Access = &use; request.AccessCount = 1;
        if (!tasks->Begin(tasks->Header.Context, &request, &group, &error)) return TYE_TASK_FAILED;
        if (access->Borrow(access->Header.Context, p->Grant, &view, &error)) return TYE_TASK_FAILED;
        AccessPayload* child = malloc(sizeof(*child)); if (!child) return TYE_TASK_FAILED;
        *child = *p; child->Nested = 0; child->Writable = childWrite;
        child->ForeignExtensions = invocation->Extensions;
        task.StructSize = sizeof(task); task.AccessMode = TYE_TASK_GRANTED_ACCESS;
        task.Access = &use; task.AccessCount = 1; task.Invoke = AccessInvoke;
        task.Payload = (TyeTaskPayloadV1){sizeof(TyeTaskPayloadV1), 0, child, Drop, sizeof(*child)};
        if (!tasks->Submit(tasks->Header.Context, group, &task, &handle, &error)) { Drop(child); return TYE_TASK_FAILED; }
        if (!tasks->Join(tasks->Header.Context, group, 0, &error)) return TYE_TASK_FAILED;
        if (!RejectRepeatedJoin(tasks, group)) return TYE_TASK_FAILED;
        if (!CheckTaskExtensions(invocation, 1)) return TYE_TASK_FAILED;
        reclaimed.StructSize = sizeof(reclaimed);
        if (!tasks->ReclaimPayload(tasks->Header.Context, handle, &reclaimed, &error)) return TYE_TASK_FAILED;
        reclaimed.Payload.Drop(reclaimed.Payload.Object);
        if (!tasks->ReleaseGroup(tasks->Header.Context, group, &error)) return TYE_TASK_FAILED;
        if (!access->Borrow(access->Header.Context, p->Grant, &view, &error)) return TYE_TASK_FAILED;
        if (!access->ReleaseBorrow(access->Header.Context, view.Borrow, &error)) return TYE_TASK_FAILED;
    }
    return TYE_TASK_SUCCESS;
}

TYE_ABI_EXPORT uint32_t ExerciseNativeAccessTask(const TyeAbiHostExtensionQueryApi* query,
    TyeAccessGrant grant, TyeAccessGrant foreign, uint32_t mode, uint64_t bytes, TyeAbiModuleError* error) {
    TyeAbiHostExtensionRequest extension = {0}; TyeStructuredTaskHostV2 tasks = {0}; TyeAccessRunV1 access = {0};
    extension.StructSize = sizeof(extension); extension.MinimumVersion = 1; extension.Scope = TYE_ABI_HOST_SCOPE_COMMAND_RUN;
    extension.InterfaceId = TYE_STRUCTURED_TASK_INTERFACE_ID; extension.ContractHash = TYE_STRUCTURED_TASK_CONTRACT_HASH;
    extension.MinimumStructSize = sizeof(tasks);
    if (!query->QueryExtension(query->Context, &extension, &tasks, sizeof(tasks), error)) return 0;
    extension.InterfaceId = TYE_ACCESS_RUN_INTERFACE_ID; extension.ContractHash = TYE_ACCESS_RUN_CONTRACT_HASH;
    extension.MinimumStructSize = sizeof(access);
    if (!query->QueryExtension(query->Context, &extension, &access, sizeof(access), error)) return 0;
    TyeGrantUseV1 use = {grant, TYE_ABI_ACCESS_WRITE, 0};
    TyeTaskGroupRequestV1 request = {0}; TyeTaskGroup group = {0}; TyeTaskRequestV2 task = {0};
    TyeAbiTaskHandle handle = {0}; TyeTaskReclaimV1 result = {0}; TyeBatchViewV1 view = {0};
    view.StructSize = sizeof(view);
    if (!access.Borrow(access.Header.Context, grant, &view, error) || view.Mode != mode || !view.WriteData || view.ByteExtent != bytes) return 0;
    if (!access.ReleaseBorrow(access.Header.Context, view.Borrow, error)) return 0;
    request.StructSize = sizeof(request); request.AccessMode = TYE_TASK_GRANTED_ACCESS;
    request.Access = &use; request.AccessCount = 1;
    if (!tasks.Begin(tasks.Header.Context, &request, &group, error)) return 0;
    if (access.Borrow(access.Header.Context, grant, &view, error)) return 0;
    AccessPayload* payload = malloc(sizeof(*payload)); if (!payload) return 0;
    *payload = (AccessPayload){grant, foreign, 1, 1, bytes};
    task.StructSize = sizeof(task); task.AccessMode = TYE_TASK_GRANTED_ACCESS;
    task.Access = &use; task.AccessCount = 1; task.Invoke = AccessInvoke;
    task.Payload = (TyeTaskPayloadV1){sizeof(TyeTaskPayloadV1), 0, payload, Drop, sizeof(*payload)};
    if (!tasks.Submit(tasks.Header.Context, group, &task, &handle, error)) { Drop(payload); return 0; }
    if (!tasks.Join(tasks.Header.Context, group, 0, error)) return 0;
    result.StructSize = sizeof(result);
    if (!tasks.ReclaimPayload(tasks.Header.Context, handle, &result, error)) return 0;
    result.Payload.Drop(result.Payload.Object);
    if (!tasks.ReleaseGroup(tasks.Header.Context, group, error)) return 0;
    if (!access.Borrow(access.Header.Context, grant, &view, error) || *(const uint64_t*)view.ReadData != 321) return 0;
    return access.ReleaseBorrow(access.Header.Context, view.Borrow, error);
}
static uint32_t TYE_ABI_CALL Invoke(const TyeTaskInvocationV2* invocation) {
    if (!CheckTaskExtensions(invocation, 0)) return TYE_TASK_FAILED;
    Payload* p = invocation->Payload;
    if (!RejectForeignQuery(&p->ForeignExtensions)) return TYE_TASK_FAILED;
    p->SavedCancellation = invocation->Cancellation;
    if (invocation->Cancellation.IsCancellationRequested(invocation->Cancellation.Context)) return TYE_TASK_FAILED;
    if (p->ForeignCancellation.IsCancellationRequested &&
        p->ForeignCancellation.IsCancellationRequested(p->ForeignCancellation.Context) != 1) return TYE_TASK_FAILED;
    if (!invocation->Tasks || invocation->Access || invocation->StructSize != sizeof(*invocation) ||
        invocation->Tasks->Header.Scope != TYE_ABI_HOST_SCOPE_TASK_RUN) return TYE_TASK_FAILED;
    if (p->Foreign.Header.Context) {
        TyeTaskGroupStatusV1 status = {0}; TyeAbiModuleError error = {0}; status.StructSize = sizeof(status);
        if (p->Foreign.Query(p->Foreign.Header.Context, p->ForeignGroup, &status, &error) || status.State)
            return TYE_TASK_FAILED;
    }
    if (p->Nested == 3) return TYE_TASK_FAILED;
    if (p->Nested == 4) return TYE_TASK_CANCELLED;
    if (p->Nested == 5) return 91; /* Unknown outcome fails closed. */
    if (p->Nested) {
        TyeTaskGroupRequestV1 request = {0}; TyeTaskGroup group = {0}; TyeAbiModuleError error = {0};
        TyeTaskRequestV2 task = {0}; TyeAbiTaskHandle handle = {0}; TyeTaskReclaimV1 result = {0};
        const TyeStructuredTaskHostV2* host = invocation->Tasks;
        request.StructSize = sizeof(request); request.AccessMode = TYE_TASK_NO_SHARED_ACCESS;
        request.Parent = invocation->Self.Group;
        ++request.Parent.Generation;
        if (host->Begin(host->Header.Context, &request, &group, &error) || group.Provider || group.Generation || group.Index)
            return TYE_TASK_FAILED;
        request.Parent = invocation->Self.Group;
        if (!host->Begin(host->Header.Context, &request, &group, &error)) return TYE_TASK_FAILED;
        Payload* child = calloc(1, sizeof(*child)); if (!child) return TYE_TASK_FAILED;
        child->Value = 40;
        child->Foreign = *host; child->ForeignGroup = group;
        child->ForeignCancellation = invocation->Cancellation;
        child->ForeignExtensions = invocation->Extensions;
        task.StructSize = sizeof(task); task.AccessMode = TYE_TASK_NO_SHARED_ACCESS;
        task.Payload = (TyeTaskPayloadV1){sizeof(TyeTaskPayloadV1), 0, child, Drop, sizeof(*child)};
        task.Invoke = Invoke;
        if (!host->Submit(host->Header.Context, group, &task, &handle, &error)) { Drop(child); return TYE_TASK_FAILED; }
        if (p->Nested == 2) {
            if (!host->Cancel(host->Header.Context, group, TYE_TASK_CANCEL_EXPLICIT, &error)) return TYE_TASK_FAILED;
            if (host->Join(host->Header.Context, group, 0, &error)) return TYE_TASK_FAILED;
        } else if (!host->Join(host->Header.Context, group, 0, &error)) return TYE_TASK_FAILED;
        if (!RejectRepeatedJoin(host, group)) return TYE_TASK_FAILED;
        if (!CheckTaskExtensions(invocation, 0)) return TYE_TASK_FAILED;
        result.StructSize = sizeof(result);
        if (!host->ReclaimPayload(host->Header.Context, handle, &result, &error)) return TYE_TASK_FAILED;
        if (p->Nested != 2 && ((Payload*)result.Payload.Object)->SavedCancellation.IsCancellationRequested(
                ((Payload*)result.Payload.Object)->SavedCancellation.Context) != 1) {
            result.Payload.Drop(result.Payload.Object); return TYE_TASK_FAILED;
        }
        p->Value = ((Payload*)result.Payload.Object)->Value;
        if (result.Status != (p->Nested == 2 ? TYE_TASK_CANCELLED : TYE_TASK_SUCCESS)) {
            result.Payload.Drop(result.Payload.Object); return TYE_TASK_FAILED;
        }
        result.Payload.Drop(result.Payload.Object);
        if (!host->ReleaseGroup(host->Header.Context, group, &error)) return TYE_TASK_FAILED;
    } else ++p->Value;
    return TYE_TASK_SUCCESS;
}

/* Called from an actual compiled Command; all Task callbacks/Drop live in this DSO. */
TYE_ABI_EXPORT uint32_t ExerciseStructuredTask(const TyeAbiHostExtensionQueryApi* query, TyeAbiModuleError* error) {
    static TyeStructuredTaskHostV2 previous;
    TyeAbiHostExtensionRequest extension = {0}; TyeStructuredTaskHostV2 host = {0};
    extension.StructSize = sizeof(extension); extension.InterfaceId = TYE_STRUCTURED_TASK_INTERFACE_ID;
    extension.ContractHash = TYE_STRUCTURED_TASK_CONTRACT_HASH; extension.MinimumVersion = 1;
    extension.MinimumStructSize = sizeof(host); extension.Scope = TYE_ABI_HOST_SCOPE_COMMAND_RUN;
    if (!query->QueryExtension(query->Context, &extension, &host, sizeof(host), error)) return 0;
    {
        TyeAbiHostExtensionRequest old = extension;
        TyeStructuredTaskHostV2 output = host, original = host;
        old.InterfaceId = TYE_TEST_STRUCTURED_TASK_V1_ID; old.ContractHash = TYE_TEST_STRUCTURED_TASK_V1_HASH;
        if (query->QueryExtension(query->Context, &old, &output, sizeof(output), error) ||
            memcmp(&output, &original, sizeof(output))) return 0;
    }
    if (previous.Header.Context) {
        TyeTaskGroupRequestV1 request = {0}; TyeTaskGroup output = {17, 23, 29}, original = output;
        request.StructSize = sizeof(request); request.AccessMode = TYE_TASK_NO_SHARED_ACCESS;
        if (previous.Begin(previous.Header.Context, &request, &output, error) || memcmp(&output, &original, sizeof(output))) return 0;
    }
    previous = host;
    {
        unsigned char prefix[sizeof(TyeHostTableHeaderV1) + 8]; TyeHostTableHeaderV1 header;
        memset(prefix, 0xa5, sizeof(prefix)); extension.MinimumStructSize = sizeof(TyeHostTableHeaderV1);
        if (!query->QueryExtension(query->Context, &extension, prefix, sizeof(TyeHostTableHeaderV1), error)) return 0;
        memcpy(&header, prefix, sizeof(header));
        if (header.StructSize != sizeof(host) || header.InterfaceId != extension.InterfaceId) return 0;
        for (unsigned i = sizeof(header); i < sizeof(prefix); ++i) if (prefix[i] != 0xa5) return 0;
        extension.MinimumStructSize = sizeof(TyeHostTableHeaderV1) + 1;
        memset(prefix, 0xa5, sizeof(prefix));
        if (query->QueryExtension(query->Context, &extension, prefix, sizeof(prefix), error)) return 0;
        for (unsigned i = 0; i < sizeof(prefix); ++i) if (prefix[i] != 0xa5) return 0;
        extension.MinimumStructSize = sizeof(TyeHostTableHeaderV1);
        extension.ContractHash ^= 1;
        memset(prefix, 0xa5, sizeof(prefix));
        if (query->QueryExtension(query->Context, &extension, prefix, sizeof(TyeHostTableHeaderV1), error)) return 0;
        for (unsigned i = 0; i < sizeof(prefix); ++i) if (prefix[i] != 0xa5) return 0;
        extension.InterfaceId = TYE_ABI_ASYNC_TASK_GROUP_HOST_INTERFACE_ID;
        extension.ContractHash = TYE_ABI_ASYNC_TASK_GROUP_HOST_CONTRACT_HASH;
        if (query->QueryExtension(query->Context, &extension, prefix, sizeof(TyeHostTableHeaderV1), error)) return 0;
    }
    for (unsigned nested = 0; nested < 6; ++nested) {
        TyeTaskGroupRequestV1 request = {0}; TyeTaskGroup group = {0};
        TyeTaskRequestV2 task = {0}; TyeAbiTaskHandle handle = {{17, 23, 29}, 31, 37}, unchanged = handle;
        TyeTaskReclaimV1 result = {0}; TyeTaskGroupStatusV1 status = {0};
        request.StructSize = sizeof(request); request.AccessMode = TYE_TASK_NO_SHARED_ACCESS;
        if (!host.Begin(host.Header.Context, &request, &group, error)) return 0;
        Payload* payload = calloc(1, sizeof(*payload)); if (!payload) return 0;
        payload->Value = 40; payload->Nested = nested;
        payload->Foreign = host; payload->ForeignGroup = group;
        task.StructSize = sizeof(task); task.AccessMode = TYE_TASK_NO_SHARED_ACCESS;
        task.Payload = (TyeTaskPayloadV1){sizeof(TyeTaskPayloadV1), 0, payload, Drop, sizeof(*payload)};
        task.Invoke = Invoke; task.Flags = 1;
        if (host.Submit(host.Header.Context, group, &task, &handle, error) || memcmp(&handle, &unchanged, sizeof(handle))) return 0;
        /* Failed Submit retained caller ownership: the same owner can be submitted once. */
        task.Flags = 0;
        if (!host.Submit(host.Header.Context, group, &task, &handle, error)) { Drop(payload); return 0; }
        if ((host.Join(host.Header.Context, group, 0, error) != 0) != (nested < 3)) return 0;
        if (!RejectRepeatedJoin(&host, group)) return 0;
        status.StructSize = sizeof(status);
        if (!host.Query(host.Header.Context, group, &status, error) ||
            status.State != (nested < 3 ? TYE_TASK_GROUP_COMPLETED : nested == 4 ? TYE_TASK_GROUP_CANCELLED : TYE_TASK_GROUP_FAILED) ||
            status.Running || status.Queued || status.LogicallyTerminal != 1 || status.PhysicallyExited != 1) return 0;
        result.StructSize = sizeof(result);
        if (!host.ReclaimPayload(host.Header.Context, handle, &result, error)) return 0;
        if (payload->SavedCancellation.IsCancellationRequested(payload->SavedCancellation.Context) != 1) {
            result.Payload.Drop(result.Payload.Object); return 0;
        }
        if (result.Status != (nested < 3 ? TYE_TASK_SUCCESS : nested == 4 ? TYE_TASK_CANCELLED : TYE_TASK_FAILED) ||
            result.Payload.Object != payload || ((Payload*)result.Payload.Object)->Value != (nested >= 2 ? 40u : 41u)) {
            result.Payload.Drop(result.Payload.Object); return 0;
        }
        result.Payload.Drop(result.Payload.Object);
        result = (TyeTaskReclaimV1){0}; result.StructSize = sizeof(result);
        if (host.ReclaimPayload(host.Header.Context, handle, &result, error) || result.Payload.Object) return 0;
        if (!host.ReleaseGroup(host.Header.Context, group, error)) return 0;
    }
    return 1;
}
