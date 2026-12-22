#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <pthread.h>
#endif

#include <ModuleManager/include/Interface/tye/module/ModuleProtocolCApi.h>
#include <ModuleManager/include/Interface/tye/module/AccessTaskCApi.h>
#include <ModuleManager/include/Interface/tye/module/TriggerOccurrenceCApi.h>
_Static_assert(sizeof(TyeTriggerOccurrenceHostV1) == 48, "occurrence table size");
_Static_assert(_Alignof(TyeTriggerOccurrenceHostV1) == 8, "occurrence table alignment");
_Static_assert(offsetof(TyeTriggerOccurrenceHostV1, Header) == 0, "occurrence Header");
_Static_assert(offsetof(TyeTriggerOccurrenceHostV1, Query) == 40, "occurrence Query");
_Static_assert(sizeof(TyeAbiAsyncTriggerView) == 88, "occurrence view size");
_Static_assert(_Alignof(TyeAbiAsyncTriggerView) == 8, "occurrence view alignment");
#include <ResourceManager/include/Interface/tye/resource/ResourceBindingCApi.h>
#include <ResourceManager/include/Interface/tye/resource/ResourceBorrowQueryCApi.h>
_Static_assert(sizeof(TyeResourceBorrowViewV1) == 104, "Resource query view");
_Static_assert(_Alignof(TyeResourceBorrowViewV1) == 8, "Resource query alignment");
_Static_assert(sizeof(TyeResourceBorrowQueryHostV1) == 48, "Resource query table");
_Static_assert(offsetof(TyeResourceBorrowQueryHostV1, Query) == 40, "Resource query function");
_Static_assert(offsetof(TyeResourceBorrowViewV1, StructSize) == 0, "Resource query StructSize");
_Static_assert(offsetof(TyeResourceBorrowViewV1, Mode) == 4, "Resource query Mode");
_Static_assert(offsetof(TyeResourceBorrowViewV1, Borrow) == 8, "Resource query Borrow");
_Static_assert(offsetof(TyeResourceBorrowViewV1, Resource) == 24, "Resource query Resource");
_Static_assert(offsetof(TyeResourceBorrowViewV1, StableType) == 32, "Resource query StableType");
_Static_assert(offsetof(TyeResourceBorrowViewV1, Owner) == 40, "Resource query Owner");
_Static_assert(offsetof(TyeResourceBorrowViewV1, PayloadRevision) == 56, "Resource query PayloadRevision");
_Static_assert(offsetof(TyeResourceBorrowViewV1, ReadData) == 64, "Resource query ReadData");
_Static_assert(offsetof(TyeResourceBorrowViewV1, WriteData) == 72, "Resource query WriteData");
_Static_assert(offsetof(TyeResourceBorrowViewV1, ByteExtent) == 80, "Resource query ByteExtent");
_Static_assert(offsetof(TyeResourceBorrowViewV1, PayloadAlignment) == 88, "Resource query PayloadAlignment");
_Static_assert(offsetof(TyeResourceBorrowViewV1, Reserved) == 92, "Resource query Reserved");
_Static_assert(offsetof(TyeResourceBorrowViewV1, LayoutRevision) == 96, "Resource query LayoutRevision");
_Static_assert(sizeof(TyeResourceBindingRequestV1) == 96, "binding request size");
_Static_assert(_Alignof(TyeResourceBindingRequestV1) == 8, "binding request alignment");
_Static_assert(offsetof(TyeResourceBindingRequestV1, StructSize) == 0, "binding request StructSize");
_Static_assert(offsetof(TyeResourceBindingRequestV1, Mode) == 4, "binding request Mode");
_Static_assert(offsetof(TyeResourceBindingRequestV1, Provider) == 8, "binding request Provider");
_Static_assert(offsetof(TyeResourceBindingRequestV1, StableType) == 16, "binding request StableType");
_Static_assert(offsetof(TyeResourceBindingRequestV1, Resource) == 24, "binding request Resource");
_Static_assert(offsetof(TyeResourceBindingRequestV1, ExpectedPayloadRevision) == 32, "binding request ExpectedPayloadRevision");
_Static_assert(offsetof(TyeResourceBindingRequestV1, ExpectedLayoutRevision) == 40, "binding request ExpectedLayoutRevision");
_Static_assert(offsetof(TyeResourceBindingRequestV1, Representation) == 48, "binding request Representation");
_Static_assert(offsetof(TyeResourceBindingRequestV1, VersionPolicy) == 52, "binding request VersionPolicy");
_Static_assert(offsetof(TyeResourceBindingRequestV1, NativeType) == 56, "binding request NativeType");
_Static_assert(offsetof(TyeResourceBindingRequestV1, PayloadSize) == 64, "binding request PayloadSize");
_Static_assert(offsetof(TyeResourceBindingRequestV1, PayloadAlignment) == 68, "binding request PayloadAlignment");
_Static_assert(offsetof(TyeResourceBindingRequestV1, ViewKey) == 72, "binding request ViewKey");
_Static_assert(sizeof(TyeResourceBindingHostV1) == 48, "binding table size");
_Static_assert(_Alignof(TyeResourceBindingHostV1) == 8, "binding table alignment");
_Static_assert(offsetof(TyeResourceBindingHostV1, Header) == 0, "binding header");
_Static_assert(offsetof(TyeResourceBindingHostV1, Declare) == 40, "binding Declare");

_Static_assert(TYE_MODULE_ABI_VERSION == 15u, "root ABI version");
_Static_assert(sizeof(TyeAsyncRequirementsV1) == 80, "async requirement size");
_Static_assert(offsetof(TyeAsyncRequirementsV1, MaxAdmittedTasks) == 24, "admitted offset");
_Static_assert(offsetof(TyeAsyncRequirementsV1, MaxExecutingTasks) == 28, "executing offset");
_Static_assert(sizeof(TyeHostTableHeaderV1) == 40, "source header size");
_Static_assert(_Alignof(TyeWorkSourceHostV1) == 8, "source alignment");
_Static_assert(sizeof(TyeWorkSourceHostV1) == 56, "source size");
_Static_assert(offsetof(TyeWorkSourceHostV1, Arm) == 48, "source Arm offset");

/* New extension layouts are verified independently in C and C++. */
_Static_assert(sizeof(TyeAccessRangeV1) == 16, "TyeAccessRangeV1 size");
_Static_assert(_Alignof(TyeAccessRangeV1) == 8, "TyeAccessRangeV1 alignment");
_Static_assert(offsetof(TyeAccessRangeV1, Begin) == 0, "TyeAccessRangeV1.Begin");
_Static_assert(offsetof(TyeAccessRangeV1, End) == 8, "TyeAccessRangeV1.End");
_Static_assert(sizeof(TyeAccessConsumerV1) == 72, "TyeAccessConsumerV1 size");
_Static_assert(_Alignof(TyeAccessConsumerV1) == 8, "TyeAccessConsumerV1 alignment");
_Static_assert(offsetof(TyeAccessConsumerV1, StructSize) == 0, "TyeAccessConsumerV1.StructSize");
_Static_assert(offsetof(TyeAccessConsumerV1, RequestedMode) == 4, "TyeAccessConsumerV1.RequestedMode");
_Static_assert(offsetof(TyeAccessConsumerV1, Owner) == 8, "TyeAccessConsumerV1.Owner");
_Static_assert(offsetof(TyeAccessConsumerV1, Scope) == 24, "TyeAccessConsumerV1.Scope");
_Static_assert(offsetof(TyeAccessConsumerV1, CommandHost) == 56, "TyeAccessConsumerV1.CommandHost");
_Static_assert(offsetof(TyeAccessConsumerV1, CommandSlot) == 64, "TyeAccessConsumerV1.CommandSlot");
_Static_assert(offsetof(TyeAccessConsumerV1, CommandGeneration) == 68, "TyeAccessConsumerV1.CommandGeneration");
_Static_assert(sizeof(TyeNativeBackingV1) == 80, "TyeNativeBackingV1 size");
_Static_assert(_Alignof(TyeNativeBackingV1) == 8, "TyeNativeBackingV1 alignment");
_Static_assert(offsetof(TyeNativeBackingV1, StructSize) == 0, "TyeNativeBackingV1.StructSize");
_Static_assert(offsetof(TyeNativeBackingV1, PartitionCount) == 4, "TyeNativeBackingV1.PartitionCount");
_Static_assert(offsetof(TyeNativeBackingV1, IndependencePolicy) == 8, "TyeNativeBackingV1.IndependencePolicy");
_Static_assert(offsetof(TyeNativeBackingV1, Flags) == 12, "TyeNativeBackingV1.Flags");
_Static_assert(offsetof(TyeNativeBackingV1, LayoutRevision) == 16, "TyeNativeBackingV1.LayoutRevision");
_Static_assert(offsetof(TyeNativeBackingV1, ByteExtent) == 24, "TyeNativeBackingV1.ByteExtent");
_Static_assert(offsetof(TyeNativeBackingV1, Alignment) == 32, "TyeNativeBackingV1.Alignment");
_Static_assert(offsetof(TyeNativeBackingV1, Base) == 40, "TyeNativeBackingV1.Base");
_Static_assert(offsetof(TyeNativeBackingV1, Partitions) == 48, "TyeNativeBackingV1.Partitions");
_Static_assert(offsetof(TyeNativeBackingV1, StorageOwner) == 56, "TyeNativeBackingV1.StorageOwner");
_Static_assert(offsetof(TyeNativeBackingV1, DropStorageOwner) == 64, "TyeNativeBackingV1.DropStorageOwner");
_Static_assert(offsetof(TyeNativeBackingV1, Authorize) == 72, "TyeNativeBackingV1.Authorize");
_Static_assert(sizeof(TyeResourceGrantSourceV1) == 32, "TyeResourceGrantSourceV1 size");
_Static_assert(_Alignof(TyeResourceGrantSourceV1) == 8, "TyeResourceGrantSourceV1 alignment");
_Static_assert(offsetof(TyeResourceGrantSourceV1, StructSize) == 0, "TyeResourceGrantSourceV1.StructSize");
_Static_assert(offsetof(TyeResourceGrantSourceV1, Kind) == 4, "TyeResourceGrantSourceV1.Kind");
_Static_assert(offsetof(TyeResourceGrantSourceV1, Token) == 8, "TyeResourceGrantSourceV1.Token");
_Static_assert(offsetof(TyeResourceGrantSourceV1, Token.Acquisition) == 8, "Resource source nested Acquisition");
_Static_assert(offsetof(TyeResourceGrantSourceV1, Token.Lease.Provider) == 8, "Resource source nested Lease.Provider");
_Static_assert(offsetof(TyeResourceGrantSourceV1, Token.Lease.Id) == 16, "Resource source nested Lease.Id");
_Static_assert(offsetof(TyeResourceGrantSourceV1, Token.Lease.Generation) == 24, "Resource source nested Lease.Generation");
_Static_assert(sizeof(TyeAccessRequestV1) == 72, "TyeAccessRequestV1 size");
_Static_assert(_Alignof(TyeAccessRequestV1) == 8, "TyeAccessRequestV1 alignment");
_Static_assert(offsetof(TyeAccessRequestV1, StructSize) == 0, "TyeAccessRequestV1.StructSize");
_Static_assert(offsetof(TyeAccessRequestV1, Mode) == 4, "TyeAccessRequestV1.Mode");
_Static_assert(offsetof(TyeAccessRequestV1, Backing) == 8, "TyeAccessRequestV1.Backing");
_Static_assert(offsetof(TyeAccessRequestV1, LayoutRevision) == 24, "TyeAccessRequestV1.LayoutRevision");
_Static_assert(offsetof(TyeAccessRequestV1, PartitionOrdinal) == 32, "TyeAccessRequestV1.PartitionOrdinal");
_Static_assert(offsetof(TyeAccessRequestV1, Flags) == 36, "TyeAccessRequestV1.Flags");
_Static_assert(offsetof(TyeAccessRequestV1, Representation) == 40, "TyeAccessRequestV1.Representation");
_Static_assert(offsetof(TyeAccessRequestV1, ReservedRepresentation) == 44, "TyeAccessRequestV1.ReservedRepresentation");
_Static_assert(offsetof(TyeAccessRequestV1, ViewKey) == 48, "TyeAccessRequestV1.ViewKey");
_Static_assert(sizeof(TyeBatchViewV1) == 56, "TyeBatchViewV1 size");
_Static_assert(_Alignof(TyeBatchViewV1) == 8, "TyeBatchViewV1 alignment");
_Static_assert(offsetof(TyeBatchViewV1, StructSize) == 0, "TyeBatchViewV1.StructSize");
_Static_assert(offsetof(TyeBatchViewV1, Mode) == 4, "TyeBatchViewV1.Mode");
_Static_assert(offsetof(TyeBatchViewV1, Borrow) == 8, "TyeBatchViewV1.Borrow");
_Static_assert(offsetof(TyeBatchViewV1, ReadData) == 24, "TyeBatchViewV1.ReadData");
_Static_assert(offsetof(TyeBatchViewV1, WriteData) == 32, "TyeBatchViewV1.WriteData");
_Static_assert(offsetof(TyeBatchViewV1, ByteExtent) == 40, "TyeBatchViewV1.ByteExtent");
_Static_assert(offsetof(TyeBatchViewV1, LayoutRevision) == 48, "TyeBatchViewV1.LayoutRevision");
_Static_assert(sizeof(TyeAccessProviderV1) == 72, "TyeAccessProviderV1 size");
_Static_assert(_Alignof(TyeAccessProviderV1) == 8, "TyeAccessProviderV1 alignment");
_Static_assert(offsetof(TyeAccessProviderV1, Header) == 0, "TyeAccessProviderV1.Header");
_Static_assert(offsetof(TyeAccessProviderV1, RegisterNative) == 40, "TyeAccessProviderV1.RegisterNative");
_Static_assert(offsetof(TyeAccessProviderV1, Alias) == 48, "TyeAccessProviderV1.Alias");
_Static_assert(offsetof(TyeAccessProviderV1, Revoke) == 56, "TyeAccessProviderV1.Revoke");
_Static_assert(offsetof(TyeAccessProviderV1, Release) == 64, "TyeAccessProviderV1.Release");
_Static_assert(sizeof(TyeAccessBindV1) == 56, "TyeAccessBindV1 size");
_Static_assert(_Alignof(TyeAccessBindV1) == 8, "TyeAccessBindV1 alignment");
_Static_assert(offsetof(TyeAccessBindV1, Header) == 0, "TyeAccessBindV1.Header");
_Static_assert(offsetof(TyeAccessBindV1, FromResource) == 40, "TyeAccessBindV1.FromResource");
_Static_assert(offsetof(TyeAccessBindV1, Bind) == 48, "TyeAccessBindV1.Bind");
_Static_assert(sizeof(TyeAccessRunV1) == 80, "TyeAccessRunV1 size");
_Static_assert(_Alignof(TyeAccessRunV1) == 8, "TyeAccessRunV1 alignment");
_Static_assert(offsetof(TyeAccessRunV1, Header) == 0, "TyeAccessRunV1.Header");
_Static_assert(offsetof(TyeAccessRunV1, Borrow) == 40, "TyeAccessRunV1.Borrow");
_Static_assert(offsetof(TyeAccessRunV1, ReleaseBorrow) == 48, "TyeAccessRunV1.ReleaseBorrow");
_Static_assert(offsetof(TyeAccessRunV1, BorrowView) == 56, "TyeAccessRunV1.BorrowView");
_Static_assert(offsetof(TyeAccessRunV1, QueryView) == 64, "TyeAccessRunV1.QueryView");
_Static_assert(offsetof(TyeAccessRunV1, ReleaseView) == 72, "TyeAccessRunV1.ReleaseView");
_Static_assert(sizeof(TyeGrantUseV1) == 24, "TyeGrantUseV1 size");
_Static_assert(_Alignof(TyeGrantUseV1) == 8, "TyeGrantUseV1 alignment");
_Static_assert(offsetof(TyeGrantUseV1, Grant) == 0, "TyeGrantUseV1.Grant");
_Static_assert(offsetof(TyeGrantUseV1, Mode) == 16, "TyeGrantUseV1.Mode");
_Static_assert(offsetof(TyeGrantUseV1, Flags) == 20, "TyeGrantUseV1.Flags");
_Static_assert(sizeof(TyeTaskPayloadV1) == 32, "TyeTaskPayloadV1 size");
_Static_assert(_Alignof(TyeTaskPayloadV1) == 8, "TyeTaskPayloadV1 alignment");
_Static_assert(offsetof(TyeTaskPayloadV1, StructSize) == 0, "TyeTaskPayloadV1.StructSize");
_Static_assert(offsetof(TyeTaskPayloadV1, Flags) == 4, "TyeTaskPayloadV1.Flags");
_Static_assert(offsetof(TyeTaskPayloadV1, Object) == 8, "TyeTaskPayloadV1.Object");
_Static_assert(offsetof(TyeTaskPayloadV1, Drop) == 16, "TyeTaskPayloadV1.Drop");
_Static_assert(offsetof(TyeTaskPayloadV1, BudgetBytes) == 24, "TyeTaskPayloadV1.BudgetBytes");
_Static_assert(sizeof(TyeTaskRequestV2) == 64, "TyeTaskRequestV2 size");
_Static_assert(_Alignof(TyeTaskRequestV2) == 8, "TyeTaskRequestV2 alignment");
_Static_assert(offsetof(TyeTaskRequestV2, StructSize) == 0, "TyeTaskRequestV2.StructSize");
_Static_assert(offsetof(TyeTaskRequestV2, Flags) == 4, "TyeTaskRequestV2.Flags");
_Static_assert(offsetof(TyeTaskRequestV2, Payload) == 8, "TyeTaskRequestV2.Payload");
_Static_assert(offsetof(TyeTaskRequestV2, Access) == 40, "TyeTaskRequestV2.Access");
_Static_assert(offsetof(TyeTaskRequestV2, AccessCount) == 48, "TyeTaskRequestV2.AccessCount");
_Static_assert(offsetof(TyeTaskRequestV2, AccessMode) == 52, "TyeTaskRequestV2.AccessMode");
_Static_assert(offsetof(TyeTaskRequestV2, Invoke) == 56, "TyeTaskRequestV2.Invoke");
_Static_assert(sizeof(TyeTaskGroupRequestV1) == 48, "TyeTaskGroupRequestV1 size");
_Static_assert(_Alignof(TyeTaskGroupRequestV1) == 8, "TyeTaskGroupRequestV1 alignment");
_Static_assert(offsetof(TyeTaskGroupRequestV1, StructSize) == 0, "TyeTaskGroupRequestV1.StructSize");
_Static_assert(offsetof(TyeTaskGroupRequestV1, AccessMode) == 4, "TyeTaskGroupRequestV1.AccessMode");
_Static_assert(offsetof(TyeTaskGroupRequestV1, Parent) == 8, "TyeTaskGroupRequestV1.Parent");
_Static_assert(offsetof(TyeTaskGroupRequestV1, Access) == 24, "TyeTaskGroupRequestV1.Access");
_Static_assert(offsetof(TyeTaskGroupRequestV1, AccessCount) == 32, "TyeTaskGroupRequestV1.AccessCount");
_Static_assert(offsetof(TyeTaskGroupRequestV1, Flags) == 36, "TyeTaskGroupRequestV1.Flags");
_Static_assert(offsetof(TyeTaskGroupRequestV1, ExtraBudgetBytes) == 40, "TyeTaskGroupRequestV1.ExtraBudgetBytes");
_Static_assert(sizeof(TyeTaskReclaimV1) == 40, "TyeTaskReclaimV1 size");
_Static_assert(_Alignof(TyeTaskReclaimV1) == 8, "TyeTaskReclaimV1 alignment");
_Static_assert(offsetof(TyeTaskReclaimV1, StructSize) == 0, "TyeTaskReclaimV1.StructSize");
_Static_assert(offsetof(TyeTaskReclaimV1, Status) == 4, "TyeTaskReclaimV1.Status");
_Static_assert(offsetof(TyeTaskReclaimV1, Payload) == 8, "TyeTaskReclaimV1.Payload");
_Static_assert(sizeof(TyeTaskGroupStatusV1) == 40, "TyeTaskGroupStatusV1 size");
_Static_assert(_Alignof(TyeTaskGroupStatusV1) == 8, "TyeTaskGroupStatusV1 alignment");
_Static_assert(offsetof(TyeTaskGroupStatusV1, StructSize) == 0, "TyeTaskGroupStatusV1.StructSize");
_Static_assert(offsetof(TyeTaskGroupStatusV1, State) == 4, "TyeTaskGroupStatusV1.State");
_Static_assert(offsetof(TyeTaskGroupStatusV1, Queued) == 8, "TyeTaskGroupStatusV1.Queued");
_Static_assert(offsetof(TyeTaskGroupStatusV1, Running) == 16, "TyeTaskGroupStatusV1.Running");
_Static_assert(offsetof(TyeTaskGroupStatusV1, LogicallyTerminal) == 24, "TyeTaskGroupStatusV1.LogicallyTerminal");
_Static_assert(offsetof(TyeTaskGroupStatusV1, PhysicallyExited) == 32, "TyeTaskGroupStatusV1.PhysicallyExited");
_Static_assert(sizeof(TyeStructuredTaskHostV2) == 96, "TyeStructuredTaskHostV2 size");
_Static_assert(_Alignof(TyeStructuredTaskHostV2) == 8, "TyeStructuredTaskHostV2 alignment");
_Static_assert(offsetof(TyeStructuredTaskHostV2, Header) == 0, "TyeStructuredTaskHostV2.Header");
_Static_assert(offsetof(TyeStructuredTaskHostV2, Begin) == 40, "TyeStructuredTaskHostV2.Begin");
_Static_assert(offsetof(TyeStructuredTaskHostV2, Submit) == 48, "TyeStructuredTaskHostV2.Submit");
_Static_assert(offsetof(TyeStructuredTaskHostV2, Join) == 56, "TyeStructuredTaskHostV2.Join");
_Static_assert(offsetof(TyeStructuredTaskHostV2, Cancel) == 64, "TyeStructuredTaskHostV2.Cancel");
_Static_assert(offsetof(TyeStructuredTaskHostV2, Query) == 72, "TyeStructuredTaskHostV2.Query");
_Static_assert(offsetof(TyeStructuredTaskHostV2, ReclaimPayload) == 80, "TyeStructuredTaskHostV2.ReclaimPayload");
_Static_assert(offsetof(TyeStructuredTaskHostV2, ReleaseGroup) == 88, "TyeStructuredTaskHostV2.ReleaseGroup");
_Static_assert(sizeof(TyeTaskInvocationV2) == 160, "TyeTaskInvocationV2 size");
_Static_assert(offsetof(TyeTaskInvocationV2, Extensions) == 80, "Task extension discovery");
_Static_assert(_Alignof(TyeTaskInvocationV2) == 8, "TyeTaskInvocationV2 alignment");
_Static_assert(offsetof(TyeTaskInvocationV2, StructSize) == 0, "TyeTaskInvocationV2.StructSize");
_Static_assert(offsetof(TyeTaskInvocationV2, Flags) == 4, "TyeTaskInvocationV2.Flags");
_Static_assert(offsetof(TyeTaskInvocationV2, Self) == 8, "TyeTaskInvocationV2.Self");
_Static_assert(offsetof(TyeTaskInvocationV2, Tasks) == 32, "TyeTaskInvocationV2.Tasks");
_Static_assert(offsetof(TyeTaskInvocationV2, Access) == 40, "TyeTaskInvocationV2.Access");
_Static_assert(offsetof(TyeTaskInvocationV2, Cancellation) == 48, "TyeTaskInvocationV2.Cancellation");
_Static_assert(offsetof(TyeTaskInvocationV2, Payload) == 72, "TyeTaskInvocationV2.Payload");

static int Fail(const char* message) {
    fprintf(stderr, "ABI 13 C module test failed: %s\n", message);
    return 1;
}

static void SetStubError(TyeAbiModuleError* error) {
    if (error == NULL) return;
    memset(error, 0, sizeof(*error));
    memcpy(error->Code, "test.stub_unavailable", sizeof("test.stub_unavailable") - 1u);
    memcpy(error->Message, "The standalone C host stub is unavailable.", sizeof("The standalone C host stub is unavailable.") - 1u);
}

static uint32_t TYE_ABI_CALL StubResourceDeclare(
    void* context,
    const TyeAbiResourceRequest* request,
    TyeAbiOpaqueHandle* output,
    TyeAbiModuleError* error) {
    (void)context;
    (void)request;
    if (output != NULL) *output = (TyeAbiOpaqueHandle){0u, 0u, 0u};
    SetStubError(error);
    return 0u;
}

static uint32_t TYE_ABI_CALL StubCapabilityAcquire(
    void* context,
    const TyeAbiCapabilityRequest* request,
    TyeAbiOpaqueHandle* token,
    const void** interfaceValue,
    uint32_t* interfaceSize,
    TyeAbiGenerationOwner* owner,
    uint64_t* revision,
    TyeAbiModuleError* error) {
    (void)context;
    (void)request;
    if (token != NULL) *token = (TyeAbiOpaqueHandle){0u, 0u, 0u};
    if (interfaceValue != NULL) *interfaceValue = NULL;
    if (interfaceSize != NULL) *interfaceSize = 0u;
    if (owner != NULL) *owner = (TyeAbiGenerationOwner){{0u, 0u}, 0u};
    if (revision != NULL) *revision = 0u;
    SetStubError(error);
    return 0u;
}

static uint32_t TYE_ABI_CALL StubControlDeclare(
    void* context,
    const TyeAbiControlAccessRequest* request,
    TyeAbiOpaqueHandle* output,
    TyeAbiModuleError* error) {
    (void)context;
    (void)request;
    if (output != NULL) *output = (TyeAbiOpaqueHandle){0u, 0u, 0u};
    SetStubError(error);
    return 0u;
}

static uint32_t TYE_ABI_CALL StubPortRegister(
    void* context,
    const TyeAbiHostPortRegistration* request,
    TyeAbiOpaqueHandle* output,
    TyeAbiModuleError* error) {
    (void)context;
    (void)request;
    if (output != NULL) *output = (TyeAbiOpaqueHandle){0u, 0u, 0u};
    SetStubError(error);
    return 0u;
}

typedef struct TaskGroupSlot {
    TyeAbiOpaqueHandle Handle;
    TyeAbiOpaqueHandle Parent;
    TyeTaskPayloadV1 Payloads[8];
    uint32_t Outcomes[8];
    uint32_t TaskCount;
    uint32_t Active;
    uint32_t Terminal;
    uint32_t Cancelled;
    uint32_t Failed;
} TaskGroupSlot;

typedef struct LocalHostState {
    TyeAbiExecutionIdentity Execution;
    TyeAbiOpaqueHandle Handle;
    uint64_t StateType;
    uint64_t Value;
    uint64_t StateRevision;
    uint64_t ClaimRevision;
    uint32_t Active;
    uint32_t Claimed;
    TaskGroupSlot Groups[8];
    uint32_t GroupGenerations[8];
    const TyeStructuredTaskHostV2* TaskTable;
    TyeAbiOpaqueHandle CompletionWork;
    TyeAbiOpaqueHandle CompletionResult;
    uint64_t CompletionSequence;
    uint64_t CompletionType;
    uint64_t CompletionSize;
    unsigned char CompletionBytes[8];
    uint32_t CompletionArmed;
    uint32_t CompletionSignals;
    uint32_t TriggerClaimed;
    uint64_t TriggerClaimRevision;
} LocalHostState;

typedef struct StubAsyncExtensions {
    const TyeAbiAsyncWorkHostApi* Work;
    const TyeStructuredTaskHostV2* TaskGroup;
} StubAsyncExtensions;

typedef struct CommandThreadInvocation {
    const TyePlanCommandV2* Command;
    const TyeAbiCommandRunHostApi* Host;
    TyeAbiCommandResult Result;
} CommandThreadInvocation;

static uint32_t SameExecution(
    const TyeAbiExecutionIdentity* left,
    const TyeAbiExecutionIdentity* right) {
    return memcmp(left, right, sizeof(*left)) == 0;
}

static uint32_t SameOpaque(
    TyeAbiOpaqueHandle left,
    TyeAbiOpaqueHandle right) {
    return left.Index == right.Index && left.Generation == right.Generation &&
           left.Provider == right.Provider;
}

#if defined(_WIN32)
static DWORD WINAPI RunCommandThread(void* context) {
    CommandThreadInvocation* invocation = (CommandThreadInvocation*)context;
    invocation->Result = invocation->Command->Run(
        invocation->Command->Context, invocation->Host);
    return 0u;
}

static uint32_t RunCommandOnAnotherThread(CommandThreadInvocation* invocation) {
    HANDLE thread = CreateThread(NULL, 0u, &RunCommandThread, invocation, 0u, NULL);
    if (thread == NULL) return 0u;
    if (WaitForSingleObject(thread, INFINITE) != WAIT_OBJECT_0) {
        CloseHandle(thread);
        return 0u;
    }
    CloseHandle(thread);
    return 1u;
}
#else
static void* RunCommandThread(void* context) {
    CommandThreadInvocation* invocation = (CommandThreadInvocation*)context;
    invocation->Result = invocation->Command->Run(
        invocation->Command->Context, invocation->Host);
    return NULL;
}

static uint32_t RunCommandOnAnotherThread(CommandThreadInvocation* invocation) {
    pthread_t thread;
    if (pthread_create(&thread, NULL, &RunCommandThread, invocation) != 0) {
        return 0u;
    }
    return pthread_join(thread, NULL) == 0 ? 1u : 0u;
}
#endif

static uint32_t TYE_ABI_CALL StubExternalComplete(
    void*, TyeAbiOpaqueHandle, uint64_t, uint64_t, uint32_t,
    const void*, uint64_t, TyeAbiModuleError*);
static uint32_t TYE_ABI_CALL StubExternalFail(
    void*, TyeAbiOpaqueHandle, uint64_t, TyeAbiModuleError*);

static uint32_t TYE_ABI_CALL StubTriggerArm(
    void* context,
    uint64_t trigger,
    const TyeAbiAsyncWorkRequest* request,
    TyeAbiOpaqueHandle* work,
    uint64_t* sequence,
    TyeAbiAsyncCompletionAdapter* completion,
    TyeAbiModuleError* error) {
    LocalHostState* state = (LocalHostState*)context;
    if (state == NULL || request == NULL || work == NULL || sequence == NULL ||
        completion == NULL ||
        request->StructSize < sizeof(*request) || request->Kind != 1u ||
        trigger != UINT64_C(0xc1301004) || state->CompletionArmed != 0u) {
        SetStubError(error);
        return 0u;
    }
    state->CompletionWork =
        (TyeAbiOpaqueHandle){5u, 3u, UINT64_C(0xc1303)};
    state->CompletionSequence = UINT64_C(23);
    state->CompletionArmed = 1u;
    *work = state->CompletionWork;
    *sequence = state->CompletionSequence;
    memset(completion, 0, sizeof(*completion));
    completion->StructSize = (uint32_t)sizeof(*completion);
    completion->InterfaceVersion = TYE_ABI_ASYNC_COMPLETION_VERSION;
    completion->InterfaceId = TYE_ABI_ASYNC_COMPLETION_INTERFACE_ID;
    completion->ContractHash = TYE_ABI_ASYNC_COMPLETION_CONTRACT_HASH;
    completion->Scope = TYE_ABI_HOST_SCOPE_COMMAND_RUN;
    completion->Lifetime = TYE_ABI_HOST_EXTENSION_LIFETIME_HANDLE;
    completion->Context = state;
    completion->Complete = &StubExternalComplete;
    completion->Fail = &StubExternalFail;
    return 1u;
}

static uint32_t TYE_ABI_CALL StubExternalComplete(
    void* context,
    TyeAbiOpaqueHandle work,
    uint64_t sequence,
    uint64_t type,
    uint32_t version,
    const void* data,
    uint64_t size,
    TyeAbiModuleError* error) {
    LocalHostState* state = (LocalHostState*)context;
    if (state == NULL || state->CompletionArmed == 0u ||
        state->CompletionSignals != 0u ||
        !SameOpaque(state->CompletionWork, work) ||
        state->CompletionSequence != sequence ||
        type != UINT64_C(0xc1301003) || version != 2u || data == NULL ||
        size != 3u || size > sizeof(state->CompletionBytes)) {
        SetStubError(error);
        return 0u;
    }
    memcpy(state->CompletionBytes, data, (size_t)size);
    state->CompletionType = type;
    state->CompletionSize = size;
    state->CompletionResult =
        (TyeAbiOpaqueHandle){6u, 2u, UINT64_C(0xc1303)};
    state->CompletionSignals = 1u;
    return 1u;
}

static uint32_t TYE_ABI_CALL StubExternalFail(
    void* context,
    TyeAbiOpaqueHandle work,
    uint64_t sequence,
    TyeAbiModuleError* error) {
    LocalHostState* state = (LocalHostState*)context;
    if (state == NULL || state->CompletionArmed == 0u ||
        state->CompletionSignals != 0u ||
        !SameOpaque(state->CompletionWork, work) ||
        state->CompletionSequence != sequence) {
        SetStubError(error);
        return 0u;
    }
    state->CompletionSignals = 1u;
    return 1u;
}

static uint32_t TYE_ABI_CALL StubWorkQuery(
    void* context,
    TyeAbiOpaqueHandle work,
    TyeAbiAsyncWorkView* output,
    TyeAbiModuleError* error) {
    LocalHostState* state = (LocalHostState*)context;
    if (state == NULL || output == NULL || output->StructSize < sizeof(*output) ||
        state->CompletionSignals == 0u ||
        !SameOpaque(state->CompletionWork, work)) {
        SetStubError(error);
        return 0u;
    }
    memset(output, 0, sizeof(*output));
    output->StructSize = (uint32_t)sizeof(*output);
    output->State = 4u;
    output->Work = state->CompletionWork;
    output->Execution = state->Execution;
    output->Trigger = UINT64_C(0xc1301004);
    output->Sequence = state->CompletionSequence;
    output->ResultBytes = state->CompletionSize;
    output->Terminal = TYE_ABI_ASYNC_TERMINAL_COMPLETED;
    output->Result = state->CompletionResult;
    return 1u;
}

static uint32_t TYE_ABI_CALL StubTriggerClaim(
    void* context,
    uint64_t trigger,
    uint64_t sequence,
    TyeAbiAsyncTriggerClaim* output,
    TyeAbiModuleError* error) {
    LocalHostState* state = (LocalHostState*)context;
    if (state == NULL || output == NULL || state->CompletionSignals == 0u ||
        state->TriggerClaimed != 0u || trigger != UINT64_C(0xc1301004) ||
        sequence != state->CompletionSequence) {
        SetStubError(error);
        return 0u;
    }
    ++state->TriggerClaimRevision;
    if (state->TriggerClaimRevision == 0u) ++state->TriggerClaimRevision;
    state->TriggerClaimed = 1u;
    memset(output, 0, sizeof(*output));
    output->Trigger =
        (TyeAbiOpaqueHandle){7u, 1u, UINT64_C(0xc1303)};
    output->TargetHost = state->Execution.CommandHost;
    output->TargetSlot = state->Execution.CommandSlot;
    output->TargetGeneration = state->Execution.CommandGeneration;
    output->Sequence = sequence;
    output->ClaimRevision = state->TriggerClaimRevision;
    return 1u;
}

static uint32_t TYE_ABI_CALL StubTriggerCommit(
    void* context,
    TyeAbiAsyncTriggerClaim claim,
    TyeAbiModuleError* error) {
    LocalHostState* state = (LocalHostState*)context;
    if (state == NULL || state->TriggerClaimed == 0u ||
        claim.TargetHost != state->Execution.CommandHost ||
        claim.TargetSlot != state->Execution.CommandSlot ||
        claim.TargetGeneration != state->Execution.CommandGeneration ||
        claim.Sequence != state->CompletionSequence ||
        claim.ClaimRevision != state->TriggerClaimRevision) {
        SetStubError(error);
        return 0u;
    }
    state->TriggerClaimed = 0u;
    return 1u;
}

static uint32_t TYE_ABI_CALL StubResultBorrow(
    void* context,
    TyeAbiOpaqueHandle result,
    const TyeAbiExecutionIdentity* execution,
    uint64_t type,
    uint32_t version,
    TyeAbiAsyncResultView* output,
    TyeAbiModuleError* error) {
    LocalHostState* state = (LocalHostState*)context;
    if (state == NULL || execution == NULL || output == NULL ||
        output->StructSize < sizeof(*output) ||
        !SameExecution(&state->Execution, execution) ||
        !SameOpaque(state->CompletionResult, result) ||
        type != state->CompletionType || version != 2u ||
        state->CompletionSignals == 0u || state->TriggerClaimed == 0u) {
        SetStubError(error);
        return 0u;
    }
    memset(output, 0, sizeof(*output));
    output->StructSize = (uint32_t)sizeof(*output);
    output->Version = version;
    output->Type = type;
    output->Borrow = result;
    output->Data = state->CompletionBytes;
    output->Size = state->CompletionSize;
    output->Sequence = state->CompletionSequence;
    return 1u;
}

static uint32_t TYE_ABI_CALL StubResultRelease(
    void* context,
    TyeAbiOpaqueHandle result,
    TyeAbiModuleError* error) {
    LocalHostState* state = (LocalHostState*)context;
    if (state == NULL || !SameOpaque(state->CompletionResult, result)) {
        SetStubError(error);
        return 0u;
    }
    return 1u;
}

static void FillLocalView(
    const LocalHostState* state,
    TyeAbiAsyncLocalStateView* output) {
    memset(output, 0, sizeof(*output));
    output->StructSize = (uint32_t)sizeof(*output);
    output->Claimed = state->Claimed;
    output->State = state->Handle;
    output->StateType = state->StateType;
    output->Value = state->Value;
    output->StateRevision = state->StateRevision;
    output->ClaimRevision = state->ClaimRevision;
}

static uint32_t TYE_ABI_CALL StubLocalBind(
    void* context,
    const TyeAbiAsyncLocalStateRequest* request,
    TyeAbiOpaqueHandle* output,
    TyeAbiModuleError* error) {
    LocalHostState* state = (LocalHostState*)context;
    if (state == NULL || request == NULL || output == NULL ||
        request->StructSize < sizeof(*request) ||
        !SameExecution(&state->Execution, &request->Execution) ||
        request->BudgetBytes == 0u || state->Active != 0u) {
        SetStubError(error);
        return 0u;
    }
    state->Handle = (TyeAbiOpaqueHandle){3u, 1u, UINT64_C(0xc1301)};
    state->StateType = request->StateType;
    state->Value = request->InitialValue;
    state->StateRevision = 1u;
    state->ClaimRevision = 0u;
    state->Active = 1u;
    state->Claimed = 0u;
    *output = state->Handle;
    return 1u;
}

static uint32_t TYE_ABI_CALL StubLocalQuery(
    void* context,
    TyeAbiOpaqueHandle handle,
    TyeAbiAsyncLocalStateView* output,
    TyeAbiModuleError* error) {
    LocalHostState* state = (LocalHostState*)context;
    if (state == NULL || output == NULL ||
        output->StructSize < sizeof(*output) || state->Active == 0u ||
        !SameOpaque(state->Handle, handle)) {
        SetStubError(error);
        return 0u;
    }
    FillLocalView(state, output);
    return 1u;
}

static uint32_t TYE_ABI_CALL StubLocalClaim(
    void* context,
    TyeAbiOpaqueHandle handle,
    uint64_t expectedRevision,
    TyeAbiAsyncLocalStateView* output,
    TyeAbiModuleError* error) {
    LocalHostState* state = (LocalHostState*)context;
    if (state == NULL || output == NULL ||
        output->StructSize < sizeof(*output) || state->Active == 0u ||
        state->Claimed != 0u || !SameOpaque(state->Handle, handle) ||
        state->StateRevision != expectedRevision) {
        SetStubError(error);
        return 0u;
    }
    state->Claimed = 1u;
    ++state->ClaimRevision;
    FillLocalView(state, output);
    return 1u;
}

static uint32_t TYE_ABI_CALL StubLocalCommit(
    void* context,
    TyeAbiOpaqueHandle handle,
    uint64_t stateRevision,
    uint64_t claimRevision,
    uint64_t value,
    TyeAbiModuleError* error) {
    LocalHostState* state = (LocalHostState*)context;
    if (state == NULL || state->Active == 0u || state->Claimed == 0u ||
        !SameOpaque(state->Handle, handle) ||
        state->StateRevision != stateRevision ||
        state->ClaimRevision != claimRevision) {
        SetStubError(error);
        return 0u;
    }
    state->Value = value;
    ++state->StateRevision;
    state->Claimed = 0u;
    return 1u;
}

static uint32_t TYE_ABI_CALL StubLocalCancelClaim(
    void* context,
    TyeAbiOpaqueHandle handle,
    uint64_t stateRevision,
    uint64_t claimRevision,
    TyeAbiModuleError* error) {
    LocalHostState* state = (LocalHostState*)context;
    if (state == NULL || state->Active == 0u || state->Claimed == 0u ||
        !SameOpaque(state->Handle, handle) ||
        state->StateRevision != stateRevision ||
        state->ClaimRevision != claimRevision) {
        SetStubError(error);
        return 0u;
    }
    state->Claimed = 0u;
    return 1u;
}

static uint32_t TYE_ABI_CALL StubLocalRelease(
    void* context,
    TyeAbiOpaqueHandle handle,
    TyeAbiModuleError* error) {
    LocalHostState* state = (LocalHostState*)context;
    if (state == NULL || state->Active == 0u || state->Claimed != 0u ||
        !SameOpaque(state->Handle, handle)) {
        SetStubError(error);
        return 0u;
    }
    state->Active = 0u;
    return 1u;
}

/* Synchronous C boundary double only. Authority, delegation and concurrent
 * lifetime assertions live in the actual Host/DSO tests, not this model. */
static TaskGroupSlot* FindTaskGroup(LocalHostState* state, TyeTaskGroup handle) {
    if (!state || handle.Provider != UINT64_C(0xc1302) || handle.Index >= 8) return NULL;
    return state->Groups[handle.Index].Active && SameOpaque(state->Groups[handle.Index].Handle, handle)
        ? &state->Groups[handle.Index] : NULL;
}
static uint32_t TYE_ABI_CALL StubTaskGroupBegin(void* context, const TyeTaskGroupRequestV1* request,
    TyeTaskGroup* output, TyeAbiModuleError* error) {
    LocalHostState* state = context; uint32_t index;
    if (!state || !request || !output || request->StructSize != sizeof(*request) ||
        request->Flags || request->AccessMode != TYE_TASK_NO_SHARED_ACCESS || request->Access || request->AccessCount ||
        ((request->Parent.Provider || request->Parent.Generation || request->Parent.Index) &&
            !FindTaskGroup(state, request->Parent))) { SetStubError(error); return 0; }
    for (index = 0; index < 8 && state->Groups[index].Active; ++index) {}
    if (index == 8) { SetStubError(error); return 0; }
    if (!state->GroupGenerations[index]) state->GroupGenerations[index] = 1;
    memset(&state->Groups[index], 0, sizeof(state->Groups[index]));
    state->Groups[index].Handle = (TyeTaskGroup){index, state->GroupGenerations[index], UINT64_C(0xc1302)};
    state->Groups[index].Parent = request->Parent; state->Groups[index].Active = 1;
    *output = state->Groups[index].Handle; return 1;
}
static uint32_t TYE_ABI_CALL StubTaskCancellation(const void* context) {
    const TaskGroupSlot* group = context;
    return group == NULL || group->Cancelled;
}
static uint32_t TYE_ABI_CALL StubTaskSubmit(void* context, TyeTaskGroup handle,
    const TyeTaskRequestV2* request, TyeAbiTaskHandle* output, TyeAbiModuleError* error) {
    LocalHostState* state = context; TaskGroupSlot* group = FindTaskGroup(state, handle);
    TyeTaskInvocationV2 invocation = {0}; TyeStructuredTaskHostV2 table; uint32_t index;
    if (!group || !request || !output || request->StructSize != sizeof(*request) || request->Flags ||
        !request->Invoke || request->AccessMode != TYE_TASK_NO_SHARED_ACCESS || request->Access ||
        request->AccessCount || group->Terminal || group->Cancelled || group->TaskCount == 8 ||
        request->Payload.StructSize != sizeof(request->Payload) || request->Payload.Flags ||
        !request->Payload.Object || !request->Payload.Drop) { SetStubError(error); return 0; }
    index = group->TaskCount++;
    *output = (TyeAbiTaskHandle){handle, index, 1};
    group->Payloads[index] = request->Payload;
    table = *state->TaskTable; table.Header.Scope = TYE_ABI_HOST_SCOPE_TASK_RUN;
    invocation.StructSize = sizeof(invocation); invocation.Self = *output;
    invocation.Tasks = &table; invocation.Payload = request->Payload.Object;
    invocation.Cancellation = (TyeWorkCancellationV1){sizeof(TyeWorkCancellationV1), 1, group, &StubTaskCancellation};
    group->Outcomes[index] = request->Invoke(&invocation);
    if (group->Outcomes[index] != TYE_TASK_SUCCESS) group->Failed = 1;
    return 1; /* Successful admission transfers owner even if Invoke fails. */
}
static uint32_t TYE_ABI_CALL StubTaskGroupCancel(void* context, TyeTaskGroup handle,
    uint32_t reason, TyeAbiModuleError* error) {
    TaskGroupSlot* group = FindTaskGroup(context, handle); (void)reason;
    if (!group || group->Terminal) { SetStubError(error); return 0; }
    group->Cancelled = 1; return 1;
}
static uint32_t TYE_ABI_CALL StubTaskGroupJoin(void* context, TyeTaskGroup handle,
    uint64_t maxWaitNanoseconds, TyeAbiModuleError* error) {
    TaskGroupSlot* group = FindTaskGroup(context, handle); (void)maxWaitNanoseconds;
    if (!group) { SetStubError(error); return 0; }
    group->Terminal = 1;
    if (group->Cancelled || group->Failed) { SetStubError(error); return 0; }
    return 1;
}
static uint32_t TYE_ABI_CALL StubTaskGroupQuery(void* context, TyeTaskGroup handle,
    TyeTaskGroupStatusV1* output, TyeAbiModuleError* error) {
    TaskGroupSlot* group = FindTaskGroup(context, handle);
    if (!group || !output || output->StructSize != sizeof(*output)) { SetStubError(error); return 0; }
    *output = (TyeTaskGroupStatusV1){0}; output->StructSize = sizeof(*output);
    output->State = group->Cancelled ? TYE_TASK_GROUP_CANCELLED : group->Failed ? TYE_TASK_GROUP_FAILED :
        group->Terminal ? TYE_TASK_GROUP_COMPLETED : TYE_TASK_GROUP_OPEN;
    output->LogicallyTerminal = group->TaskCount; output->PhysicallyExited = group->TaskCount;
    return 1;
}
static uint32_t TYE_ABI_CALL StubTaskReclaim(void* context, TyeAbiTaskHandle task,
    TyeTaskReclaimV1* output, TyeAbiModuleError* error) {
    TaskGroupSlot* group = FindTaskGroup(context, task.Group);
    if (!group || task.Generation != 1 || task.Index >= group->TaskCount || !output ||
        output->StructSize != sizeof(*output) || !group->Payloads[task.Index].Object) { SetStubError(error); return 0; }
    output->Status = group->Outcomes[task.Index]; output->Payload = group->Payloads[task.Index];
    group->Payloads[task.Index] = (TyeTaskPayloadV1){0}; return 1;
}
static uint32_t TYE_ABI_CALL StubTaskGroupRelease(void* context, TyeTaskGroup handle, TyeAbiModuleError* error) {
    LocalHostState* state = context; TaskGroupSlot* group = FindTaskGroup(state, handle); uint32_t index;
    if (!group || !group->Terminal) { SetStubError(error); return 0; }
    for (index = 0; index < 8; ++index) {
        if (state->Groups[index].Active && SameOpaque(state->Groups[index].Parent, handle)) {
            SetStubError(error); return 0;
        }
    }
    for (index = 0; index < group->TaskCount; ++index)
        if (group->Payloads[index].Object) group->Payloads[index].Drop(group->Payloads[index].Object);
    group->Active = 0; ++state->GroupGenerations[handle.Index]; return 1;
}

static uint32_t TYE_ABI_CALL StubDiagnosticEmit(
    void* context,
    const TyeAbiDiagnosticEvent* event,
    TyeAbiModuleError* error) {
    (void)context;
    (void)event;
    SetStubError(error);
    return 0u;
}

static uint32_t TYE_ABI_CALL StubCommandDeclareAccess(
    void* context,
    uint64_t domain,
    uint64_t provider,
    uint64_t object,
    uint64_t type,
    uint32_t mode,
    TyeAbiModuleError* error) {
    (void)context;
    (void)error;
    return domain == UINT64_C(0xa1301001) && provider == UINT64_C(1) &&
                   object == UINT64_C(1) && type == UINT64_C(0xa1301002) &&
                   mode == TYE_ABI_ACCESS_WRITE
               ? 1u
               : 0u;
}

static uint32_t TYE_ABI_CALL StubUnavailableExtension(
    void* context,
    const TyeAbiHostExtensionRequest* request,
    void* output,
    uint32_t outputSize,
    TyeAbiModuleError* error) {
    (void)context;
    (void)request;
    (void)output;
    (void)outputSize;
    SetStubError(error);
    return 0u;
}

static uint32_t TYE_ABI_CALL StubQueryExtension(
    void* context,
    const TyeAbiHostExtensionRequest* request,
    void* output,
    uint32_t outputSize,
    TyeAbiModuleError* error) {
    const StubAsyncExtensions* extensions =
        (const StubAsyncExtensions*)context;
    if (extensions == NULL || request == NULL || output == NULL ||
        request->StructSize < sizeof(*request) ||
        request->MinimumVersion == 0u ||
        request->Scope != TYE_ABI_HOST_SCOPE_COMMAND_RUN) {
        SetStubError(error);
        return 0u;
    }
    if (request->InterfaceId == TYE_ABI_ASYNC_WORK_HOST_INTERFACE_ID &&
        request->ContractHash == TYE_ABI_ASYNC_WORK_HOST_CONTRACT_HASH &&
        request->MinimumVersion <= TYE_ABI_ASYNC_WORK_HOST_VERSION &&
        request->MinimumStructSize >=
            TYE_ABI_ASYNC_WORK_HOST_V1_PREFIX_SIZE &&
        request->MinimumStructSize <= sizeof(*extensions->Work) &&
        outputSize >= request->MinimumStructSize) {
        const size_t copySize = outputSize < sizeof(*extensions->Work)
                                    ? outputSize
                                    : sizeof(*extensions->Work);
        memcpy(output, extensions->Work, copySize);
        return 1u;
    }
    if (request->InterfaceId ==
            TYE_STRUCTURED_TASK_INTERFACE_ID &&
        request->ContractHash ==
            TYE_STRUCTURED_TASK_CONTRACT_HASH &&
        request->MinimumVersion <= TYE_STRUCTURED_TASK_VERSION &&
        request->MinimumStructSize >=
            sizeof(TyeHostTableHeaderV1) &&
        request->MinimumStructSize <= sizeof(*extensions->TaskGroup) &&
        outputSize >= request->MinimumStructSize) {
        const size_t copySize = outputSize < sizeof(*extensions->TaskGroup)
                                    ? outputSize
                                    : sizeof(*extensions->TaskGroup);
        memcpy(output, extensions->TaskGroup, copySize);
        return 1u;
    }
    SetStubError(error);
    return 0u;
}

static uint64_t ResourceBindingContractTextHash(const char* text) {
    uint64_t hash = UINT64_C(1469598103934665603);
    while (*text) { hash ^= (unsigned char)*text++; hash *= UINT64_C(1099511628211); }
    return hash;
}

static uint32_t TYE_ABI_CALL QueryLoadServices(void* context,
    const TyeAbiHostExtensionRequest* request, void* output, uint32_t bytes,
    TyeAbiModuleError* error) {
    TyeModuleLoadServicesV1 services = {
        {sizeof(services), 1, TYE_MODULE_LOAD_SERVICES_ID, TYE_MODULE_LOAD_SERVICES_HASH,
         TYE_ABI_HOST_SCOPE_MODULE_LOAD, TYE_PROTOCOL_LIFETIME_GENERATION, context},
        (const TyeAbiModuleLoadHost*)context
    };
    (void)error;
    if (!request || request->StructSize != sizeof(*request) ||
        request->InterfaceId != TYE_MODULE_LOAD_SERVICES_ID ||
        request->ContractHash != TYE_MODULE_LOAD_SERVICES_HASH ||
        request->MinimumVersion != 1 || request->MinimumStructSize != sizeof(services) ||
        request->Scope != TYE_ABI_HOST_SCOPE_MODULE_LOAD || !output || bytes < sizeof(services)) return 0;
    memcpy(output, &services, sizeof(services)); return 1;
}

int main(int argc, char** argv) {
    void* library;
    void* symbol;
    TyeModuleBootstrapFunctionV1 load = NULL;
    TyeAbiModuleLoadHost host;
    TyeModuleBootstrapV1 bootstrap;
    TyeModuleRootV15 module;
    TyeModuleProtocolSelectionV1 selected;
    const TyeRuntimeMetadataV2* descriptor;
    TyeAbiHostExtensionRequest sourceRequest;
    TyeAbiModuleError error;
    const TyeObjectDescriptorV2* system;
    TyeAbiObjectHostContext objectHost;
    TyeObjectPlanSourceV1 systemHost;
    TyePlanViewV1 plan;
    TyeAbiCommandBindHostApi bindHost;
    TyeAbiCommandRunHostApi runHost;
    TyeAbiAsyncWorkHostApi asyncHost;
    TyeStructuredTaskHostV2 taskGroupHost;
    StubAsyncExtensions asyncExtensions;
    TyeAbiCommandResult result;
    CommandThreadInvocation threadedRun;
    LocalHostState localHost;
    TyeAbiObjectQuiesceContext quiesce;
    TyeAbiOpaqueHandle first = {1u, 1u, UINT64_C(0x1301)};
    TyeAbiOpaqueHandle second = {2u, 1u, UINT64_C(0x1301)};
    void* storage;

    if (TYE_RESOURCE_BINDING_INTERFACE_ID != ResourceBindingContractTextHash("tye.resource.binding.v1") ||
        TYE_TRIGGER_OCCURRENCE_INTERFACE_ID != ResourceBindingContractTextHash("tye.trigger-occurrence") ||
        TYE_TRIGGER_OCCURRENCE_CONTRACT_HASH != ResourceBindingContractTextHash(TYE_TRIGGER_OCCURRENCE_CONTRACT_SPEC) ||
        TYE_RESOURCE_BORROW_QUERY_INTERFACE_ID != ResourceBindingContractTextHash("tye.resource.borrow-query.v1") ||
        TYE_RESOURCE_BORROW_QUERY_CONTRACT_HASH != ResourceBindingContractTextHash(TYE_RESOURCE_BORROW_QUERY_CONTRACT_SPEC) ||
        TYE_STRUCTURED_TASK_INTERFACE_ID != ResourceBindingContractTextHash("tye.task.structured.v2") ||
        TYE_STRUCTURED_TASK_CONTRACT_HASH != ResourceBindingContractTextHash(TYE_STRUCTURED_TASK_CONTRACT_SPEC) ||
        TYE_RESOURCE_BINDING_CONTRACT_HASH != ResourceBindingContractTextHash(TYE_RESOURCE_BINDING_CONTRACT_SPEC)) {
        return Fail("Resource Binding interface identity or contract hash differs from the published specification");
    }
    if (argc != 2) {
        return Fail("expected the C fixture shared-library path");
    }
    library = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (library == NULL) {
        return Fail(dlerror());
    }
    symbol = dlsym(library, TYE_MODULE_ENTRY_POINT);
    memcpy(&load, &symbol, sizeof(load));
    if (load == NULL) {
        dlclose(library);
        return Fail("TYE_LoadModuleBootstrap_v1 was not exported");
    }

    memset(&host, 0, sizeof(host));
    host.StructSize = (uint32_t)sizeof(host);
    host.AbiVersion = TYE_MODULE_ABI_VERSION;
    host.ContractHash = TYE_ABI_MODULE_HOST_CONTRACT_HASH;
    host.Owner.Module.Index = 4u;
    host.Owner.Module.Generation = 2u;
    host.Owner.CodeGeneration = 7u;
    host.Extensions.StructSize = (uint32_t)sizeof(host.Extensions);
    host.Extensions.InterfaceVersion = TYE_ABI_HOST_EXTENSION_QUERY_VERSION;
    host.Extensions.InterfaceId = TYE_ABI_HOST_EXTENSION_QUERY_INTERFACE_ID;
    host.Extensions.ContractHash = TYE_ABI_HOST_EXTENSION_QUERY_CONTRACT_HASH;
    host.Extensions.Scope = TYE_ABI_HOST_SCOPE_MODULE_LOAD;
    host.Extensions.Lifetime = TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK;
    host.Extensions.Context = &host;
    host.Extensions.QueryExtension = &StubUnavailableExtension;
    memset(&bootstrap, 0, sizeof(bootstrap));
    bootstrap.Header = (TyeHostTableHeaderV1){sizeof(bootstrap), 1, TYE_MODULE_BOOTSTRAP_ID,
        TYE_MODULE_BOOTSTRAP_HASH, TYE_ABI_HOST_SCOPE_MODULE_LOAD,
        TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK, &host};
    bootstrap.RootVersion = TYE_MODULE_ROOT_VERSION;
    bootstrap.RootStructSize = sizeof(module);
    bootstrap.RootContractHash = TYE_MODULE_ROOT_HASH;
    bootstrap.QueryHostProtocol = &QueryLoadServices;
    memset(&module, 0, sizeof(module));
    memset(&error, 0, sizeof(error));
    if (load(&bootstrap, &module, sizeof(module), &error) == 0u ||
        module.AbiVersion != TYE_MODULE_ABI_VERSION ||
        !TyeSelectModuleProtocolsV1(&module, 2, &selected) || !selected.Plan) {
        dlclose(library);
        return Fail("the C descriptor was rejected or incomplete");
    }
    descriptor = selected.Metadata->Descriptor;
    if (descriptor->SystemCount != 1u || descriptor->ControlCount != 0u ||
        !descriptor->AsyncPresent || descriptor->Async.WorkBudgetBytes < 96u ||
        descriptor->ReservedManifestFingerprint != 0u) {
        dlclose(library); return Fail("the C metadata is incomplete");
    }
    system = &descriptor->Systems[0];
    if (system->PlanRole != TYE_PLAN_ROLE_PLAN ||
        system->Lifecycle.PrepareQuiesce == NULL ||
        system->Lifecycle.AbortQuiesce == NULL ||
        system->Lifecycle.CommitQuiesce == NULL) {
        dlclose(library);
        return Fail("the C System lifecycle is incomplete");
    }

    storage = malloc(system->Size);
    if (storage == NULL) {
        dlclose(library);
        return Fail("could not allocate fixture storage");
    }
    memset(&objectHost, 0, sizeof(objectHost));
    objectHost.StructSize = (uint32_t)sizeof(objectHost);
    objectHost.InterfaceVersion = 1u;
    objectHost.ContractHash = TYE_ABI_MODULE_HOST_CONTRACT_HASH;
    objectHost.Owner = host.Owner;
    objectHost.World.Index = 3u;
    objectHost.World.Generation = 9u;
    objectHost.Resources.StructSize = (uint32_t)sizeof(objectHost.Resources);
    objectHost.Resources.Context = &objectHost;
    objectHost.Resources.Declare = &StubResourceDeclare;
    objectHost.Capabilities.StructSize = (uint32_t)sizeof(objectHost.Capabilities);
    objectHost.Capabilities.Context = &objectHost;
    objectHost.Capabilities.Acquire = &StubCapabilityAcquire;
    objectHost.Controls.StructSize = (uint32_t)sizeof(objectHost.Controls);
    objectHost.Controls.Context = &objectHost;
    objectHost.Controls.Declare = &StubControlDeclare;
    objectHost.Ports.StructSize = (uint32_t)sizeof(objectHost.Ports);
    objectHost.Ports.Context = &objectHost;
    objectHost.Ports.Register = &StubPortRegister;
    objectHost.Extensions = host.Extensions;
    objectHost.Extensions.Scope = TYE_ABI_HOST_SCOPE_OBJECT;
    objectHost.Extensions.Context = &objectHost;
    objectHost.Diagnostics.StructSize = (uint32_t)sizeof(objectHost.Diagnostics);
    objectHost.Diagnostics.Context = &objectHost;
    objectHost.Diagnostics.Emit = &StubDiagnosticEmit;
    if (system->Lifecycle.Construct(
            system->Lifecycle.Context, storage, system->Size,
            &objectHost, &error) == 0u ||
        system->Lifecycle.Bind(
            system->Lifecycle.Context, storage, &objectHost, &error) == 0u) {
        free(storage);
        dlclose(library);
        return Fail("the C System could not construct and bind");
    }
    memset(&systemHost, 0, sizeof(systemHost));
    sourceRequest = (TyeAbiHostExtensionRequest){sizeof(sourceRequest), 1,
        sizeof(systemHost), TYE_ABI_HOST_SCOPE_OBJECT, TYE_MODULE_PLAN_SOURCE_ID,
        TYE_MODULE_PLAN_SOURCE_HASH, {0, 0}};
    if (!selected.Plan->GetSource(selected.Plan->Header.Context, TYE_PLAN_OBJECT_SYSTEM,
            system->Type, storage, &sourceRequest, &systemHost, sizeof(systemHost), &error) ||
        !TyeValidateObjectPlanSourceV1(&systemHost)) {
        system->Lifecycle.Destroy(system->Lifecycle.Context, storage);
        free(storage);
        dlclose(library);
        return Fail("the C System host was not exported");
    }
    memset(&plan, 0, sizeof(plan));
    if (systemHost.Snapshot(systemHost.Header.Context, 1, TYE_PLAN_VIEW_HASH,
            &plan, sizeof(plan), &error) == 0u ||
        plan.CommandCount != 1u || plan.Commands == NULL ||
        plan.Commands[0].Bind == NULL || plan.Commands[0].Run == NULL) {
        system->Lifecycle.Destroy(system->Lifecycle.Context, storage);
        free(storage);
        dlclose(library);
        return Fail("the exported C System plan is incomplete");
    }
    memset(&bindHost, 0, sizeof(bindHost));
    bindHost.StructSize = (uint32_t)sizeof(bindHost);
    bindHost.InterfaceVersion = TYE_ABI_COMMAND_BIND_HOST_VERSION;
    bindHost.ContractHash = TYE_ABI_COMMAND_BIND_HOST_CONTRACT_HASH;
    bindHost.DeclareAccess = &StubCommandDeclareAccess;
    bindHost.Extensions = host.Extensions;
    bindHost.Extensions.Scope = TYE_ABI_HOST_SCOPE_COMMAND_BIND;
    bindHost.Extensions.Context = &bindHost;
    if (plan.Commands[0].Bind(
            plan.Commands[0].Context, &bindHost, &error) == 0u) {
        system->Lifecycle.Destroy(system->Lifecycle.Context, storage);
        free(storage);
        dlclose(library);
        return Fail("the exported C Command did not bind its access domain");
    }
    memset(&runHost, 0, sizeof(runHost));
    memset(&asyncHost, 0, sizeof(asyncHost));
    memset(&taskGroupHost, 0, sizeof(taskGroupHost));
    memset(&asyncExtensions, 0, sizeof(asyncExtensions));
    memset(&localHost, 0, sizeof(localHost));
    runHost.StructSize = (uint32_t)sizeof(runHost);
    runHost.InterfaceVersion = TYE_ABI_COMMAND_RUN_HOST_VERSION;
    runHost.ContractHash = TYE_ABI_COMMAND_RUN_HOST_CONTRACT_HASH;
    runHost.Execution.ExecutionSet = UINT64_C(11);
    runHost.Execution.PlanGeneration = UINT64_C(13);
    runHost.Execution.Partition = UINT64_C(17);
    runHost.Execution.Epoch = UINT64_C(19);
    runHost.Execution.CommandHost = 1u;
    runHost.Execution.CommandSlot = 1u;
    runHost.Execution.CommandGeneration = 1u;
    runHost.Execution.Owner = host.Owner;
    runHost.Execution.World = objectHost.World;
    localHost.Execution = runHost.Execution;
    asyncHost.StructSize = (uint32_t)sizeof(asyncHost);
    asyncHost.InterfaceVersion = TYE_ABI_ASYNC_WORK_HOST_VERSION;
    asyncHost.InterfaceId = TYE_ABI_ASYNC_WORK_HOST_INTERFACE_ID;
    asyncHost.ContractHash = TYE_ABI_ASYNC_WORK_HOST_CONTRACT_HASH;
    asyncHost.Scope = TYE_ABI_HOST_SCOPE_COMMAND_RUN;
    asyncHost.Lifetime = TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK;
    asyncHost.GrantedFeatures = TYE_ABI_ASYNC_WORK_FEATURES;
    asyncHost.Context = &localHost;
    asyncHost.LocalBind = &StubLocalBind;
    asyncHost.LocalQuery = &StubLocalQuery;
    asyncHost.LocalClaim = &StubLocalClaim;
    asyncHost.LocalCommit = &StubLocalCommit;
    asyncHost.LocalCancelClaim = &StubLocalCancelClaim;
    asyncHost.LocalRelease = &StubLocalRelease;
    asyncHost.TriggerArm = &StubTriggerArm;
    asyncHost.TriggerClaim = &StubTriggerClaim;
    asyncHost.TriggerCommit = &StubTriggerCommit;
    asyncHost.TriggerAbort = &StubTriggerCommit;
    asyncHost.WorkQuery = &StubWorkQuery;
    asyncHost.ResultBorrow = &StubResultBorrow;
    asyncHost.ResultRelease = &StubResultRelease;
    taskGroupHost.Header = (TyeHostTableHeaderV1){sizeof(taskGroupHost), TYE_STRUCTURED_TASK_VERSION,
        TYE_STRUCTURED_TASK_INTERFACE_ID, TYE_STRUCTURED_TASK_CONTRACT_HASH,
        TYE_ABI_HOST_SCOPE_COMMAND_RUN, TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK, &localHost};
    taskGroupHost.Begin = &StubTaskGroupBegin;
    taskGroupHost.Submit = &StubTaskSubmit;
    taskGroupHost.Cancel = &StubTaskGroupCancel;
    taskGroupHost.Join = &StubTaskGroupJoin;
    taskGroupHost.Query = &StubTaskGroupQuery;
    taskGroupHost.ReclaimPayload = &StubTaskReclaim;
    taskGroupHost.ReleaseGroup = &StubTaskGroupRelease;
    localHost.TaskTable = &taskGroupHost;
    asyncExtensions.Work = &asyncHost;
    asyncExtensions.TaskGroup = &taskGroupHost;
    runHost.Extensions = host.Extensions;
    runHost.Extensions.Scope = TYE_ABI_HOST_SCOPE_COMMAND_RUN;
    runHost.Extensions.Context = &asyncExtensions;
    runHost.Extensions.QueryExtension = &StubQueryExtension;
    result = plan.Commands[0].Run(plan.Commands[0].Context, &runHost);
    if (result.Status != TYE_ABI_COMMAND_SUCCESS ||
        localHost.CompletionArmed == 0u ||
        localHost.CompletionSignals != 0u) {
        system->Lifecycle.Destroy(system->Lifecycle.Context, storage);
        free(storage);
        dlclose(library);
        return Fail("the exported C Command did not run");
    }
    memset(&threadedRun, 0, sizeof(threadedRun));
    threadedRun.Command = &plan.Commands[0];
    threadedRun.Host = &runHost;
    if (RunCommandOnAnotherThread(&threadedRun) == 0u ||
        threadedRun.Result.Status != TYE_ABI_COMMAND_SUCCESS ||
        localHost.CompletionSignals != 1u ||
        localHost.CompletionType != UINT64_C(0xc1301003) ||
        localHost.CompletionSize != 3u ||
        localHost.CompletionBytes[0] != 0x41u ||
        localHost.CompletionBytes[1] != 0x42u ||
        localHost.CompletionBytes[2] != 0x43u) {
        system->Lifecycle.Destroy(system->Lifecycle.Context, storage);
        free(storage);
        dlclose(library);
        return Fail(
            "the C DSO completion adapter did not survive callback/thread scope");
    }

    memset(&quiesce, 0, sizeof(quiesce));
    quiesce.StructSize = (uint32_t)sizeof(quiesce);
    quiesce.Owner = host.Owner;
    quiesce.World = objectHost.World;
    quiesce.Transaction = first;
    if (system->Lifecycle.PrepareQuiesce(
            system->Lifecycle.Context, storage, &quiesce, &error) == 0u ||
        system->Lifecycle.AbortQuiesce(
            system->Lifecycle.Context, storage, first, &error) == 0u) {
        system->Lifecycle.Destroy(system->Lifecycle.Context, storage);
        free(storage);
        dlclose(library);
        return Fail("Prepare/Abort did not restore the C System");
    }
    result = plan.Commands[0].Run(plan.Commands[0].Context, &runHost);
    if (result.Status != TYE_ABI_COMMAND_SUCCESS) {
        system->Lifecycle.Destroy(system->Lifecycle.Context, storage);
        free(storage);
        dlclose(library);
        return Fail("Abort did not restore Command admission");
    }
    quiesce.Transaction = second;
    if (system->Lifecycle.PrepareQuiesce(
            system->Lifecycle.Context, storage, &quiesce, &error) == 0u ||
        system->Lifecycle.CommitQuiesce(
            system->Lifecycle.Context, storage, second, &error) == 0u) {
        system->Lifecycle.Destroy(system->Lifecycle.Context, storage);
        free(storage);
        dlclose(library);
        return Fail("Prepare/Commit did not close the C System");
    }
    result = plan.Commands[0].Run(plan.Commands[0].Context, &runHost);
    if (result.Status != TYE_ABI_COMMAND_FAILURE) {
        system->Lifecycle.Destroy(system->Lifecycle.Context, storage);
        free(storage);
        dlclose(library);
        return Fail("Committed quiescence did not reject Command admission");
    }

    systemHost.ReleaseSnapshot(systemHost.Header.Context, &plan);
    system->Lifecycle.Destroy(system->Lifecycle.Context, storage);
    free(storage);
    dlclose(library);
    return 0;
}
