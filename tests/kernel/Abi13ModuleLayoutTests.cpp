#include <cstddef>
#include <cstdint>
#include <type_traits>
#include "../fixtures/StructuredTaskV1RejectionFixture.h"

#include <ModuleManager/include/Interface/tye/module/ModuleProtocolCApi.h>
#include <ModuleManager/include/Interface/tye/module/AccessTaskCApi.h>
#include <ModuleManager/include/Interface/tye/module/TriggerOccurrenceCApi.h>
static_assert(sizeof(TyeTriggerOccurrenceHostV1) == 48, "occurrence table size");
static_assert(alignof(TyeTriggerOccurrenceHostV1) == 8, "occurrence table alignment");
static_assert(offsetof(TyeTriggerOccurrenceHostV1, Header) == 0, "occurrence Header");
static_assert(offsetof(TyeTriggerOccurrenceHostV1, Query) == 40, "occurrence Query");
static_assert(sizeof(TyeAbiAsyncTriggerView) == 88, "occurrence view size");
static_assert(alignof(TyeAbiAsyncTriggerView) == 8, "occurrence view alignment");
#include <ResourceManager/include/Interface/tye/resource/ResourceBindingCApi.h>
#include <ResourceManager/include/Interface/tye/resource/ResourceBorrowQueryCApi.h>
static_assert(sizeof(TyeResourceBorrowViewV1) == 104, "Resource query view");
static_assert(alignof(TyeResourceBorrowViewV1) == 8, "Resource query alignment");
static_assert(sizeof(TyeResourceBorrowQueryHostV1) == 48, "Resource query table");
static_assert(offsetof(TyeResourceBorrowQueryHostV1, Query) == 40, "Resource query function");
static_assert(offsetof(TyeResourceBorrowViewV1, StructSize) == 0, "Resource query StructSize");
static_assert(offsetof(TyeResourceBorrowViewV1, Mode) == 4, "Resource query Mode");
static_assert(offsetof(TyeResourceBorrowViewV1, Borrow) == 8, "Resource query Borrow");
static_assert(offsetof(TyeResourceBorrowViewV1, Resource) == 24, "Resource query Resource");
static_assert(offsetof(TyeResourceBorrowViewV1, StableType) == 32, "Resource query StableType");
static_assert(offsetof(TyeResourceBorrowViewV1, Owner) == 40, "Resource query Owner");
static_assert(offsetof(TyeResourceBorrowViewV1, PayloadRevision) == 56, "Resource query PayloadRevision");
static_assert(offsetof(TyeResourceBorrowViewV1, ReadData) == 64, "Resource query ReadData");
static_assert(offsetof(TyeResourceBorrowViewV1, WriteData) == 72, "Resource query WriteData");
static_assert(offsetof(TyeResourceBorrowViewV1, ByteExtent) == 80, "Resource query ByteExtent");
static_assert(offsetof(TyeResourceBorrowViewV1, PayloadAlignment) == 88, "Resource query PayloadAlignment");
static_assert(offsetof(TyeResourceBorrowViewV1, Reserved) == 92, "Resource query Reserved");
static_assert(offsetof(TyeResourceBorrowViewV1, LayoutRevision) == 96, "Resource query LayoutRevision");
static_assert(sizeof(TyeResourceBindingRequestV1) == 96, "binding request size");
static_assert(alignof(TyeResourceBindingRequestV1) == 8, "binding request alignment");
static_assert(offsetof(TyeResourceBindingRequestV1, StructSize) == 0, "binding request StructSize");
static_assert(offsetof(TyeResourceBindingRequestV1, Mode) == 4, "binding request Mode");
static_assert(offsetof(TyeResourceBindingRequestV1, Provider) == 8, "binding request Provider");
static_assert(offsetof(TyeResourceBindingRequestV1, StableType) == 16, "binding request StableType");
static_assert(offsetof(TyeResourceBindingRequestV1, Resource) == 24, "binding request Resource");
static_assert(offsetof(TyeResourceBindingRequestV1, ExpectedPayloadRevision) == 32, "binding request ExpectedPayloadRevision");
static_assert(offsetof(TyeResourceBindingRequestV1, ExpectedLayoutRevision) == 40, "binding request ExpectedLayoutRevision");
static_assert(offsetof(TyeResourceBindingRequestV1, Representation) == 48, "binding request Representation");
static_assert(offsetof(TyeResourceBindingRequestV1, VersionPolicy) == 52, "binding request VersionPolicy");
static_assert(offsetof(TyeResourceBindingRequestV1, NativeType) == 56, "binding request NativeType");
static_assert(offsetof(TyeResourceBindingRequestV1, PayloadSize) == 64, "binding request PayloadSize");
static_assert(offsetof(TyeResourceBindingRequestV1, PayloadAlignment) == 68, "binding request PayloadAlignment");
static_assert(offsetof(TyeResourceBindingRequestV1, ViewKey) == 72, "binding request ViewKey");
static_assert(sizeof(TyeResourceBindingHostV1) == 48, "binding table size");
static_assert(alignof(TyeResourceBindingHostV1) == 8, "binding table alignment");
static_assert(offsetof(TyeResourceBindingHostV1, Header) == 0, "binding header");
static_assert(offsetof(TyeResourceBindingHostV1, Declare) == 40, "binding Declare");

namespace {

constexpr std::uint64_t ContractTextHash(const char* text) {
    std::uint64_t hash = 1469598103934665603ull;
    while (*text) { hash ^= static_cast<unsigned char>(*text++); hash *= 1099511628211ull; }
    return hash;
}
static_assert(TYE_ABI_COMMAND_BIND_HOST_VERSION == 2 && TYE_ABI_COMMAND_RUN_HOST_VERSION == 1);
static_assert(TYE_ABI_COMMAND_BIND_HOST_CONTRACT_HASH == ContractTextHash(TYE_ABI_COMMAND_BIND_HOST_CONTRACT_SPEC));
static_assert(TYE_ABI_COMMAND_BIND_ENVIRONMENT_CONTRACT_HASH == ContractTextHash(TYE_ABI_COMMAND_BIND_ENVIRONMENT_CONTRACT_SPEC));
static_assert(TYE_ABI_COMMAND_BIND_NATIVE_CONTRACT_HASH == ContractTextHash(TYE_ABI_COMMAND_BIND_NATIVE_CONTRACT_SPEC));
static_assert(sizeof(TyeAbiCommandBindEnvironmentV2) == 96 && alignof(TyeAbiCommandBindEnvironmentV2) == 8);
static_assert(offsetof(TyeAbiCommandBindEnvironmentV2, Command) == 16);
static_assert(offsetof(TyeAbiCommandBindEnvironmentV2, Owner) == 32);
static_assert(offsetof(TyeAbiCommandBindEnvironmentV2, NativeContractHash) == 56);
static_assert(offsetof(TyeAbiCommandBindEnvironmentV2, Reserved) == 80);
static_assert(offsetof(TyeAbiCommandBindHostApi, GetEnvironment) == 144);
static_assert(offsetof(TyeAbiCommandBindHostApi, CopyCapabilityProviders) == 152);
static_assert(offsetof(TyeAbiCommandBindHostApi, CopyNativeContexts) == 160);
static_assert(offsetof(TyeAbiCommandBindHostApi, DeclareNativeAccess) == 168);
static_assert(TYE_WORK_SOURCE_HOST_INTERFACE_ID == ContractTextHash("tye.work.source-host.v1"));
static_assert(TYE_TRIGGER_OCCURRENCE_INTERFACE_ID == ContractTextHash("tye.trigger-occurrence"));
static_assert(TYE_TRIGGER_OCCURRENCE_CONTRACT_HASH == ContractTextHash(TYE_TRIGGER_OCCURRENCE_CONTRACT_SPEC));
static_assert(TYE_WORK_SOURCE_HOST_CONTRACT_HASH == ContractTextHash(
    "tye.work.source-host.v1;header:size40,align8,StructSize@0:u32,InterfaceVersion@4:u32,InterfaceId@8:u64,ContractHash@16:u64,Scope@24:u32,Lifetime@28:u32,Context@32:ptr;table:size56,align8,GrantedFeatures@40:u64,Arm@48:u32(Context,trigger:u64,const-AsyncWorkRequest*,const-WorkSourceV1*,ExternalWorkV1*,ModuleError*);scope:CommandRun4;lifetime:Callback1;Arm:success-transfers-source,failure-retains-source;ConfirmExit:last-access-not-physical-exit;Completion-and-WorkSource:unchanged"));

/* New extension layouts are verified independently in C and C++. */
static_assert(sizeof(TyeAccessRangeV1) == 16, "TyeAccessRangeV1 size");
static_assert(alignof(TyeAccessRangeV1) == 8, "TyeAccessRangeV1 alignment");
static_assert(offsetof(TyeAccessRangeV1, Begin) == 0, "TyeAccessRangeV1.Begin");
static_assert(offsetof(TyeAccessRangeV1, End) == 8, "TyeAccessRangeV1.End");
static_assert(sizeof(TyeAccessConsumerV1) == 72, "TyeAccessConsumerV1 size");
static_assert(alignof(TyeAccessConsumerV1) == 8, "TyeAccessConsumerV1 alignment");
static_assert(offsetof(TyeAccessConsumerV1, StructSize) == 0, "TyeAccessConsumerV1.StructSize");
static_assert(offsetof(TyeAccessConsumerV1, RequestedMode) == 4, "TyeAccessConsumerV1.RequestedMode");
static_assert(offsetof(TyeAccessConsumerV1, Owner) == 8, "TyeAccessConsumerV1.Owner");
static_assert(offsetof(TyeAccessConsumerV1, Scope) == 24, "TyeAccessConsumerV1.Scope");
static_assert(offsetof(TyeAccessConsumerV1, CommandHost) == 56, "TyeAccessConsumerV1.CommandHost");
static_assert(offsetof(TyeAccessConsumerV1, CommandSlot) == 64, "TyeAccessConsumerV1.CommandSlot");
static_assert(offsetof(TyeAccessConsumerV1, CommandGeneration) == 68, "TyeAccessConsumerV1.CommandGeneration");
static_assert(sizeof(TyeNativeBackingV1) == 80, "TyeNativeBackingV1 size");
static_assert(alignof(TyeNativeBackingV1) == 8, "TyeNativeBackingV1 alignment");
static_assert(offsetof(TyeNativeBackingV1, StructSize) == 0, "TyeNativeBackingV1.StructSize");
static_assert(offsetof(TyeNativeBackingV1, PartitionCount) == 4, "TyeNativeBackingV1.PartitionCount");
static_assert(offsetof(TyeNativeBackingV1, IndependencePolicy) == 8, "TyeNativeBackingV1.IndependencePolicy");
static_assert(offsetof(TyeNativeBackingV1, Flags) == 12, "TyeNativeBackingV1.Flags");
static_assert(offsetof(TyeNativeBackingV1, LayoutRevision) == 16, "TyeNativeBackingV1.LayoutRevision");
static_assert(offsetof(TyeNativeBackingV1, ByteExtent) == 24, "TyeNativeBackingV1.ByteExtent");
static_assert(offsetof(TyeNativeBackingV1, Alignment) == 32, "TyeNativeBackingV1.Alignment");
static_assert(offsetof(TyeNativeBackingV1, Base) == 40, "TyeNativeBackingV1.Base");
static_assert(offsetof(TyeNativeBackingV1, Partitions) == 48, "TyeNativeBackingV1.Partitions");
static_assert(offsetof(TyeNativeBackingV1, StorageOwner) == 56, "TyeNativeBackingV1.StorageOwner");
static_assert(offsetof(TyeNativeBackingV1, DropStorageOwner) == 64, "TyeNativeBackingV1.DropStorageOwner");
static_assert(offsetof(TyeNativeBackingV1, Authorize) == 72, "TyeNativeBackingV1.Authorize");
static_assert(sizeof(TyeResourceGrantSourceV1) == 32, "TyeResourceGrantSourceV1 size");
static_assert(alignof(TyeResourceGrantSourceV1) == 8, "TyeResourceGrantSourceV1 alignment");
static_assert(offsetof(TyeResourceGrantSourceV1, StructSize) == 0, "TyeResourceGrantSourceV1.StructSize");
static_assert(offsetof(TyeResourceGrantSourceV1, Kind) == 4, "TyeResourceGrantSourceV1.Kind");
static_assert(offsetof(TyeResourceGrantSourceV1, Token) == 8, "TyeResourceGrantSourceV1.Token");
static_assert(offsetof(TyeResourceGrantSourceV1, Token.Acquisition) == 8, "Resource source nested Acquisition");
static_assert(offsetof(TyeResourceGrantSourceV1, Token.Lease.Provider) == 8, "Resource source nested Lease.Provider");
static_assert(offsetof(TyeResourceGrantSourceV1, Token.Lease.Id) == 16, "Resource source nested Lease.Id");
static_assert(offsetof(TyeResourceGrantSourceV1, Token.Lease.Generation) == 24, "Resource source nested Lease.Generation");
static_assert(sizeof(TyeAccessRequestV1) == 72, "TyeAccessRequestV1 size");
static_assert(alignof(TyeAccessRequestV1) == 8, "TyeAccessRequestV1 alignment");
static_assert(offsetof(TyeAccessRequestV1, StructSize) == 0, "TyeAccessRequestV1.StructSize");
static_assert(offsetof(TyeAccessRequestV1, Mode) == 4, "TyeAccessRequestV1.Mode");
static_assert(offsetof(TyeAccessRequestV1, Backing) == 8, "TyeAccessRequestV1.Backing");
static_assert(offsetof(TyeAccessRequestV1, LayoutRevision) == 24, "TyeAccessRequestV1.LayoutRevision");
static_assert(offsetof(TyeAccessRequestV1, PartitionOrdinal) == 32, "TyeAccessRequestV1.PartitionOrdinal");
static_assert(offsetof(TyeAccessRequestV1, Flags) == 36, "TyeAccessRequestV1.Flags");
static_assert(offsetof(TyeAccessRequestV1, Representation) == 40, "TyeAccessRequestV1.Representation");
static_assert(offsetof(TyeAccessRequestV1, ReservedRepresentation) == 44, "TyeAccessRequestV1.ReservedRepresentation");
static_assert(offsetof(TyeAccessRequestV1, ViewKey) == 48, "TyeAccessRequestV1.ViewKey");
static_assert(sizeof(TyeBatchViewV1) == 56, "TyeBatchViewV1 size");
static_assert(alignof(TyeBatchViewV1) == 8, "TyeBatchViewV1 alignment");
static_assert(offsetof(TyeBatchViewV1, StructSize) == 0, "TyeBatchViewV1.StructSize");
static_assert(offsetof(TyeBatchViewV1, Mode) == 4, "TyeBatchViewV1.Mode");
static_assert(offsetof(TyeBatchViewV1, Borrow) == 8, "TyeBatchViewV1.Borrow");
static_assert(offsetof(TyeBatchViewV1, ReadData) == 24, "TyeBatchViewV1.ReadData");
static_assert(offsetof(TyeBatchViewV1, WriteData) == 32, "TyeBatchViewV1.WriteData");
static_assert(offsetof(TyeBatchViewV1, ByteExtent) == 40, "TyeBatchViewV1.ByteExtent");
static_assert(offsetof(TyeBatchViewV1, LayoutRevision) == 48, "TyeBatchViewV1.LayoutRevision");
static_assert(sizeof(TyeAccessProviderV1) == 72, "TyeAccessProviderV1 size");
static_assert(alignof(TyeAccessProviderV1) == 8, "TyeAccessProviderV1 alignment");
static_assert(offsetof(TyeAccessProviderV1, Header) == 0, "TyeAccessProviderV1.Header");
static_assert(offsetof(TyeAccessProviderV1, RegisterNative) == 40, "TyeAccessProviderV1.RegisterNative");
static_assert(offsetof(TyeAccessProviderV1, Alias) == 48, "TyeAccessProviderV1.Alias");
static_assert(offsetof(TyeAccessProviderV1, Revoke) == 56, "TyeAccessProviderV1.Revoke");
static_assert(offsetof(TyeAccessProviderV1, Release) == 64, "TyeAccessProviderV1.Release");
static_assert(sizeof(TyeAccessBindV1) == 56, "TyeAccessBindV1 size");
static_assert(alignof(TyeAccessBindV1) == 8, "TyeAccessBindV1 alignment");
static_assert(offsetof(TyeAccessBindV1, Header) == 0, "TyeAccessBindV1.Header");
static_assert(offsetof(TyeAccessBindV1, FromResource) == 40, "TyeAccessBindV1.FromResource");
static_assert(offsetof(TyeAccessBindV1, Bind) == 48, "TyeAccessBindV1.Bind");
static_assert(sizeof(TyeAccessRunV1) == 80, "TyeAccessRunV1 size");
static_assert(alignof(TyeAccessRunV1) == 8, "TyeAccessRunV1 alignment");
static_assert(offsetof(TyeAccessRunV1, Header) == 0, "TyeAccessRunV1.Header");
static_assert(offsetof(TyeAccessRunV1, Borrow) == 40, "TyeAccessRunV1.Borrow");
static_assert(offsetof(TyeAccessRunV1, ReleaseBorrow) == 48, "TyeAccessRunV1.ReleaseBorrow");
static_assert(offsetof(TyeAccessRunV1, BorrowView) == 56, "TyeAccessRunV1.BorrowView");
static_assert(offsetof(TyeAccessRunV1, QueryView) == 64, "TyeAccessRunV1.QueryView");
static_assert(offsetof(TyeAccessRunV1, ReleaseView) == 72, "TyeAccessRunV1.ReleaseView");
static_assert(sizeof(TyeGrantUseV1) == 24, "TyeGrantUseV1 size");
static_assert(alignof(TyeGrantUseV1) == 8, "TyeGrantUseV1 alignment");
static_assert(offsetof(TyeGrantUseV1, Grant) == 0, "TyeGrantUseV1.Grant");
static_assert(offsetof(TyeGrantUseV1, Mode) == 16, "TyeGrantUseV1.Mode");
static_assert(offsetof(TyeGrantUseV1, Flags) == 20, "TyeGrantUseV1.Flags");
static_assert(sizeof(TyeTaskPayloadV1) == 32, "TyeTaskPayloadV1 size");
static_assert(alignof(TyeTaskPayloadV1) == 8, "TyeTaskPayloadV1 alignment");
static_assert(offsetof(TyeTaskPayloadV1, StructSize) == 0, "TyeTaskPayloadV1.StructSize");
static_assert(offsetof(TyeTaskPayloadV1, Flags) == 4, "TyeTaskPayloadV1.Flags");
static_assert(offsetof(TyeTaskPayloadV1, Object) == 8, "TyeTaskPayloadV1.Object");
static_assert(offsetof(TyeTaskPayloadV1, Drop) == 16, "TyeTaskPayloadV1.Drop");
static_assert(offsetof(TyeTaskPayloadV1, BudgetBytes) == 24, "TyeTaskPayloadV1.BudgetBytes");
static_assert(sizeof(TyeTaskRequestV2) == 64, "TyeTaskRequestV2 size");
static_assert(alignof(TyeTaskRequestV2) == 8, "TyeTaskRequestV2 alignment");
static_assert(offsetof(TyeTaskRequestV2, StructSize) == 0, "TyeTaskRequestV2.StructSize");
static_assert(offsetof(TyeTaskRequestV2, Flags) == 4, "TyeTaskRequestV2.Flags");
static_assert(offsetof(TyeTaskRequestV2, Payload) == 8, "TyeTaskRequestV2.Payload");
static_assert(offsetof(TyeTaskRequestV2, Access) == 40, "TyeTaskRequestV2.Access");
static_assert(offsetof(TyeTaskRequestV2, AccessCount) == 48, "TyeTaskRequestV2.AccessCount");
static_assert(offsetof(TyeTaskRequestV2, AccessMode) == 52, "TyeTaskRequestV2.AccessMode");
static_assert(offsetof(TyeTaskRequestV2, Invoke) == 56, "TyeTaskRequestV2.Invoke");
static_assert(sizeof(TyeTaskGroupRequestV1) == 48, "TyeTaskGroupRequestV1 size");
static_assert(alignof(TyeTaskGroupRequestV1) == 8, "TyeTaskGroupRequestV1 alignment");
static_assert(offsetof(TyeTaskGroupRequestV1, StructSize) == 0, "TyeTaskGroupRequestV1.StructSize");
static_assert(offsetof(TyeTaskGroupRequestV1, AccessMode) == 4, "TyeTaskGroupRequestV1.AccessMode");
static_assert(offsetof(TyeTaskGroupRequestV1, Parent) == 8, "TyeTaskGroupRequestV1.Parent");
static_assert(offsetof(TyeTaskGroupRequestV1, Access) == 24, "TyeTaskGroupRequestV1.Access");
static_assert(offsetof(TyeTaskGroupRequestV1, AccessCount) == 32, "TyeTaskGroupRequestV1.AccessCount");
static_assert(offsetof(TyeTaskGroupRequestV1, Flags) == 36, "TyeTaskGroupRequestV1.Flags");
static_assert(offsetof(TyeTaskGroupRequestV1, ExtraBudgetBytes) == 40, "TyeTaskGroupRequestV1.ExtraBudgetBytes");
static_assert(sizeof(TyeTaskReclaimV1) == 40, "TyeTaskReclaimV1 size");
static_assert(alignof(TyeTaskReclaimV1) == 8, "TyeTaskReclaimV1 alignment");
static_assert(offsetof(TyeTaskReclaimV1, StructSize) == 0, "TyeTaskReclaimV1.StructSize");
static_assert(offsetof(TyeTaskReclaimV1, Status) == 4, "TyeTaskReclaimV1.Status");
static_assert(offsetof(TyeTaskReclaimV1, Payload) == 8, "TyeTaskReclaimV1.Payload");
static_assert(sizeof(TyeTaskGroupStatusV1) == 40, "TyeTaskGroupStatusV1 size");
static_assert(alignof(TyeTaskGroupStatusV1) == 8, "TyeTaskGroupStatusV1 alignment");
static_assert(offsetof(TyeTaskGroupStatusV1, StructSize) == 0, "TyeTaskGroupStatusV1.StructSize");
static_assert(offsetof(TyeTaskGroupStatusV1, State) == 4, "TyeTaskGroupStatusV1.State");
static_assert(offsetof(TyeTaskGroupStatusV1, Queued) == 8, "TyeTaskGroupStatusV1.Queued");
static_assert(offsetof(TyeTaskGroupStatusV1, Running) == 16, "TyeTaskGroupStatusV1.Running");
static_assert(offsetof(TyeTaskGroupStatusV1, LogicallyTerminal) == 24, "TyeTaskGroupStatusV1.LogicallyTerminal");
static_assert(offsetof(TyeTaskGroupStatusV1, PhysicallyExited) == 32, "TyeTaskGroupStatusV1.PhysicallyExited");
static_assert(sizeof(TyeStructuredTaskHostV2) == 96, "TyeStructuredTaskHostV2 size");
static_assert(alignof(TyeStructuredTaskHostV2) == 8, "TyeStructuredTaskHostV2 alignment");
static_assert(offsetof(TyeStructuredTaskHostV2, Header) == 0, "TyeStructuredTaskHostV2.Header");
static_assert(offsetof(TyeStructuredTaskHostV2, Begin) == 40, "TyeStructuredTaskHostV2.Begin");
static_assert(offsetof(TyeStructuredTaskHostV2, Submit) == 48, "TyeStructuredTaskHostV2.Submit");
static_assert(offsetof(TyeStructuredTaskHostV2, Join) == 56, "TyeStructuredTaskHostV2.Join");
static_assert(offsetof(TyeStructuredTaskHostV2, Cancel) == 64, "TyeStructuredTaskHostV2.Cancel");
static_assert(offsetof(TyeStructuredTaskHostV2, Query) == 72, "TyeStructuredTaskHostV2.Query");
static_assert(offsetof(TyeStructuredTaskHostV2, ReclaimPayload) == 80, "TyeStructuredTaskHostV2.ReclaimPayload");
static_assert(offsetof(TyeStructuredTaskHostV2, ReleaseGroup) == 88, "TyeStructuredTaskHostV2.ReleaseGroup");
static_assert(sizeof(TyeTaskInvocationV2) == 160, "TyeTaskInvocationV2 size");
static_assert(offsetof(TyeTaskInvocationV2, Extensions) == 80, "Task extension discovery");
static_assert(alignof(TyeTaskInvocationV2) == 8, "TyeTaskInvocationV2 alignment");
static_assert(offsetof(TyeTaskInvocationV2, StructSize) == 0, "TyeTaskInvocationV2.StructSize");
static_assert(offsetof(TyeTaskInvocationV2, Flags) == 4, "TyeTaskInvocationV2.Flags");
static_assert(offsetof(TyeTaskInvocationV2, Self) == 8, "TyeTaskInvocationV2.Self");
static_assert(offsetof(TyeTaskInvocationV2, Tasks) == 32, "TyeTaskInvocationV2.Tasks");
static_assert(offsetof(TyeTaskInvocationV2, Access) == 40, "TyeTaskInvocationV2.Access");
static_assert(offsetof(TyeTaskInvocationV2, Cancellation) == 48, "TyeTaskInvocationV2.Cancellation");
static_assert(offsetof(TyeTaskInvocationV2, Payload) == 72, "TyeTaskInvocationV2.Payload");
static_assert(TYE_ACCESS_PROVIDER_INTERFACE_ID == ContractTextHash("tye.access.provider.v1"));
static_assert(TYE_RESOURCE_BINDING_INTERFACE_ID == ContractTextHash("tye.resource.binding.v1"));
static_assert(TYE_RESOURCE_BINDING_CONTRACT_HASH == ContractTextHash(TYE_RESOURCE_BINDING_CONTRACT_SPEC));
static_assert(TYE_ACCESS_PROVIDER_CONTRACT_HASH == ContractTextHash(TYE_ACCESS_PROVIDER_CONTRACT_SPEC));
static_assert(TYE_ACCESS_BIND_INTERFACE_ID == ContractTextHash("tye.access.bind.v1"));
static_assert(TYE_ACCESS_BIND_CONTRACT_HASH == ContractTextHash(TYE_ACCESS_BIND_CONTRACT_SPEC));
static_assert(TYE_ACCESS_RUN_INTERFACE_ID == ContractTextHash("tye.access.run.v1"));
static_assert(TYE_ACCESS_RUN_CONTRACT_HASH == ContractTextHash(TYE_ACCESS_RUN_CONTRACT_SPEC));
static_assert(TYE_STRUCTURED_TASK_INTERFACE_ID == ContractTextHash("tye.task.structured.v2"));
static_assert(TYE_RESOURCE_BORROW_QUERY_INTERFACE_ID == ContractTextHash("tye.resource.borrow-query.v1"));
static_assert(TYE_RESOURCE_BORROW_QUERY_CONTRACT_HASH == ContractTextHash(TYE_RESOURCE_BORROW_QUERY_CONTRACT_SPEC));
static_assert(TYE_STRUCTURED_TASK_CONTRACT_HASH == ContractTextHash(TYE_STRUCTURED_TASK_CONTRACT_SPEC));

#define TYE_ABI_RECORD(TYPE)                                                   \
    static_assert(std::is_standard_layout_v<TYPE>);                            \
    static_assert(std::is_trivially_copyable_v<TYPE>)

TYE_ABI_RECORD(TyeAbiHandle);
TYE_ABI_RECORD(TyeAbiGenerationOwner);
TYE_ABI_RECORD(TyeAbiAsyncScopeIdentity);
TYE_ABI_RECORD(TyeAbiOpaqueHandle);
TYE_ABI_RECORD(TyeAbiTaskHandle);
TYE_ABI_RECORD(TyeAbiModuleError);
TYE_ABI_RECORD(TyeAbiStringView);
TYE_ABI_RECORD(TyeAbiStateWriter);
TYE_ABI_RECORD(TyeAbiStateReader);
TYE_ABI_RECORD(TyeAbiExecutionIdentity);
TYE_ABI_RECORD(TyeAbiHostExtensionRequest);
TYE_ABI_RECORD(TyeAbiHostExtensionQueryApi);
TYE_ABI_RECORD(TyeHostTableHeaderV1);
TYE_ABI_RECORD(TyeWorkSourceHostV1);
TYE_ABI_RECORD(TyeAbiDiagnosticSubject);
TYE_ABI_RECORD(TyeAbiDiagnosticEvent);
TYE_ABI_RECORD(TyeAbiDiagnosticHostApi);
TYE_ABI_RECORD(TyeAbiControlAccessRequest);
TYE_ABI_RECORD(TyeAbiControlAccessView);
TYE_ABI_RECORD(TyeAbiControlAccessHostApi);
TYE_ABI_RECORD(TyeAbiResourceRequest);
TYE_ABI_RECORD(TyeAbiResourceView);
TYE_ABI_RECORD(TyeAbiResourceHostApi);
TYE_ABI_RECORD(TyeAbiHostPortRegistration);
TYE_ABI_RECORD(TyeAbiHostPortConnection);
TYE_ABI_RECORD(TyeAbiHostPortHostApi);
TYE_ABI_RECORD(TyeAbiWorldLauncherBindingView);
TYE_ABI_RECORD(TyeAbiLauncherBindingContext);
TYE_ABI_RECORD(TyeAbiAsyncWorkRequest);
TYE_ABI_RECORD(TyeAbiAsyncWorkView);
TYE_ABI_RECORD(TyeAbiAsyncTriggerView);
TYE_ABI_RECORD(TyeAbiAsyncTriggerClaim);
TYE_ABI_RECORD(TyeAbiAsyncResultView);
TYE_ABI_RECORD(TyeAbiAsyncLocalStateRequest);
TYE_ABI_RECORD(TyeAbiAsyncLocalStateView);
TYE_ABI_RECORD(TyeAbiAsyncAccessPartition);
TYE_ABI_RECORD(TyeAbiAsyncTaskGroupRequest);
TYE_ABI_RECORD(TyeAbiAsyncTaskRequest);
TYE_ABI_RECORD(TyeAbiAsyncTaskGroupView);
TYE_ABI_RECORD(TyeAbiAsyncCompletionAdapter);
TYE_ABI_RECORD(TyeAbiAsyncWorkHostApi);
TYE_ABI_RECORD(TyeAbiAsyncTaskGroupHostApi);
TYE_ABI_RECORD(TyeAbiCommandBindHostApi);
TYE_ABI_RECORD(TyeAbiCommandRunHostApi);
TYE_ABI_RECORD(TyeAbiCommandResult);
TYE_ABI_RECORD(TyeAbiObjectQuiesceContext);
TYE_ABI_RECORD(TyeAbiObjectHostContext);
TYE_ABI_RECORD(TyeObjectLifecycleV2);
TYE_ABI_RECORD(TyeAbiFieldDescriptor);
TYE_ABI_RECORD(TyeAbiDataTypeDescriptor);
TYE_ABI_RECORD(TyeObjectDescriptorV2);
TYE_ABI_RECORD(TyeAbiHostPortDescriptor);
TYE_ABI_RECORD(TyeAbiHostPortRequirementDescriptor);
TYE_ABI_RECORD(TyeLauncherDescriptorV2);
TYE_ABI_RECORD(TyeAbiResourceLoaderDescriptor);
TYE_ABI_RECORD(TyeAbiDependencyDescriptor);
TYE_ABI_RECORD(TyeAbiCapabilityDescriptor);
TYE_ABI_RECORD(TyeAbiRuntimeContractSummary);
TYE_ABI_RECORD(TyeRuntimeMetadataV2);
TYE_ABI_RECORD(TyeAbiModuleLoadHost);

#undef TYE_ABI_RECORD

#define TYE_ABI_LAYOUT(TYPE, SIZE, ALIGNMENT)                                  \
    static_assert(sizeof(void*) != 8 || sizeof(TYPE) == (SIZE));               \
    static_assert(sizeof(void*) != 8 || alignof(TYPE) == (ALIGNMENT))
#define TYE_ABI_OFFSET(TYPE, FIELD, OFFSET)                                    \
    static_assert(sizeof(void*) != 8 || offsetof(TYPE, FIELD) == (OFFSET))

static_assert(TYE_MODULE_ABI_VERSION == 15u);
static_assert(TYE_RUNTIME_MODULE_INTERFACE_VERSION == 15u);
static_assert(TYE_ABI_HOST_EXTENSION_QUERY_INTERFACE_ID != 0);
static_assert(TYE_ABI_ASYNC_WORK_HOST_INTERFACE_ID != 0);
static_assert(TYE_ABI_ASYNC_TASK_GROUP_HOST_INTERFACE_ID != 0);
static_assert(TYE_ABI_ASYNC_COMPLETION_INTERFACE_ID != 0);
static_assert(
    TYE_ABI_ASYNC_WORK_HOST_INTERFACE_ID !=
    TYE_ABI_ASYNC_COMPLETION_INTERFACE_ID);
static_assert(
    TYE_ABI_ASYNC_WORK_HOST_INTERFACE_ID !=
    TYE_ABI_ASYNC_TASK_GROUP_HOST_INTERFACE_ID);
static_assert(TYE_ABI_HOST_SCOPE_MODULE_LOAD != TYE_ABI_HOST_SCOPE_OBJECT);
static_assert(TYE_ABI_HOST_SCOPE_OBJECT != TYE_ABI_HOST_SCOPE_COMMAND_BIND);
static_assert(
    TYE_ABI_HOST_SCOPE_COMMAND_BIND != TYE_ABI_HOST_SCOPE_COMMAND_RUN);
static_assert(
    TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK !=
    TYE_ABI_HOST_EXTENSION_LIFETIME_HANDLE);
static_assert(TYE_ABI_ASYNC_SCOPE_WORLD != TYE_ABI_ASYNC_SCOPE_STATIC);

TYE_ABI_LAYOUT(TyeAbiHandle, 8, 4);
TYE_ABI_LAYOUT(TyeAbiGenerationOwner, 16, 8);
TYE_ABI_LAYOUT(TyeAbiAsyncScopeIdentity, 32, 8);
TYE_ABI_OFFSET(TyeAbiAsyncScopeIdentity, Identity, 8);
TYE_ABI_OFFSET(TyeAbiAsyncScopeIdentity, Generation, 16);
TYE_ABI_LAYOUT(TyeAbiOpaqueHandle, 16, 8);
TYE_ABI_LAYOUT(TyeAbiTaskHandle, 24, 8);
TYE_ABI_LAYOUT(TyeAbiModuleError, 448, 1);
TYE_ABI_LAYOUT(TyeAbiStringView, 16, 8);

TYE_ABI_LAYOUT(TyeAbiExecutionIdentity, 104, 8);
TYE_ABI_OFFSET(TyeAbiExecutionIdentity, ExecutionSet, 0);
TYE_ABI_OFFSET(TyeAbiExecutionIdentity, PlanGeneration, 8);
TYE_ABI_OFFSET(TyeAbiExecutionIdentity, Partition, 16);
TYE_ABI_OFFSET(TyeAbiExecutionIdentity, Epoch, 24);
TYE_ABI_OFFSET(TyeAbiExecutionIdentity, CommandHost, 32);
TYE_ABI_OFFSET(TyeAbiExecutionIdentity, CommandSlot, 40);
TYE_ABI_OFFSET(TyeAbiExecutionIdentity, CommandGeneration, 44);
TYE_ABI_OFFSET(TyeAbiExecutionIdentity, Owner, 48);
TYE_ABI_OFFSET(TyeAbiExecutionIdentity, World, 64);
TYE_ABI_OFFSET(TyeAbiExecutionIdentity, AsyncScope, 72);
TYE_ABI_LAYOUT(TyeAbiHostExtensionRequest, 48, 8);
TYE_ABI_LAYOUT(TyeAbiHostExtensionQueryApi, 80, 8);
TYE_ABI_OFFSET(TyeAbiHostExtensionQueryApi, InterfaceId, 8);
TYE_ABI_OFFSET(TyeAbiHostExtensionQueryApi, QueryExtension, 40);

TYE_ABI_LAYOUT(TyeAbiControlAccessRequest, 160, 8);
TYE_ABI_LAYOUT(TyeAbiControlAccessView, 88, 8);
TYE_ABI_LAYOUT(TyeAbiControlAccessHostApi, 96, 8);
TYE_ABI_OFFSET(TyeAbiControlAccessHostApi, ContractHash, 8);
TYE_ABI_OFFSET(TyeAbiControlAccessHostApi, ProviderIdentity, 16);
TYE_ABI_OFFSET(TyeAbiControlAccessHostApi, Reserved, 72);

TYE_ABI_LAYOUT(TyeAbiResourceRequest, 160, 8);
TYE_ABI_LAYOUT(TyeAbiResourceView, 96, 8);
TYE_ABI_LAYOUT(TyeAbiResourceHostApi, 136, 8);
TYE_ABI_OFFSET(TyeAbiResourceHostApi, ContractHash, 8);
TYE_ABI_OFFSET(TyeAbiResourceHostApi, ProviderIdentity, 16);
TYE_ABI_OFFSET(TyeAbiResourceHostApi, EndExecution, 96);

TYE_ABI_LAYOUT(TyeAbiHostPortRegistration, 88, 8);
TYE_ABI_LAYOUT(TyeAbiHostPortConnection, 80, 8);
TYE_ABI_LAYOUT(TyeAbiHostPortHostApi, 88, 8);
TYE_ABI_LAYOUT(TyeAbiWorldLauncherBindingView, 96, 8);
TYE_ABI_LAYOUT(TyeAbiLauncherBindingContext, 232, 8);
TYE_ABI_OFFSET(TyeAbiLauncherBindingContext, Binding, 16);
TYE_ABI_OFFSET(TyeAbiLauncherBindingContext, Ports, 112);

TYE_ABI_LAYOUT(TyeAbiAsyncWorkRequest, 40, 8);
TYE_ABI_LAYOUT(TyeAbiAsyncWorkView, 176, 8);
TYE_ABI_OFFSET(TyeAbiAsyncWorkView, Result, 160);
TYE_ABI_LAYOUT(TyeAbiAsyncTriggerView, 88, 8);
TYE_ABI_LAYOUT(TyeAbiAsyncTriggerClaim, 48, 8);
TYE_ABI_LAYOUT(TyeAbiAsyncResultView, 72, 8);
TYE_ABI_LAYOUT(TyeAbiAsyncAccessPartition, 72, 8);
TYE_ABI_OFFSET(TyeAbiAsyncAccessPartition, Domain, 8);
TYE_ABI_OFFSET(TyeAbiAsyncAccessPartition, Begin, 40);
TYE_ABI_LAYOUT(TyeAbiAsyncLocalStateRequest, 152, 8);
TYE_ABI_LAYOUT(TyeAbiAsyncTaskGroupRequest, 184, 8);
TYE_ABI_OFFSET(TyeAbiAsyncTaskGroupRequest, ParentAccess, 144);
TYE_ABI_OFFSET(TyeAbiAsyncTaskGroupRequest, BudgetBytes, 160);
TYE_ABI_LAYOUT(TyeAbiAsyncTaskRequest, 72, 8);
TYE_ABI_OFFSET(TyeAbiAsyncTaskRequest, Access, 24);
TYE_ABI_OFFSET(TyeAbiAsyncTaskRequest, BudgetBytes, 40);
TYE_ABI_LAYOUT(TyeAbiAsyncTaskGroupView, 160, 8);
TYE_ABI_LAYOUT(TyeAbiAsyncCompletionAdapter, 88, 8);
TYE_ABI_OFFSET(TyeAbiAsyncCompletionAdapter, InterfaceId, 8);
TYE_ABI_OFFSET(TyeAbiAsyncCompletionAdapter, Complete, 40);
TYE_ABI_LAYOUT(TyeAbiAsyncWorkHostApi, 224, 8);
TYE_ABI_OFFSET(TyeAbiAsyncWorkHostApi, WorkComplete, 48);
TYE_ABI_OFFSET(TyeAbiAsyncWorkHostApi, TriggerArm, 88);
TYE_ABI_OFFSET(TyeAbiAsyncWorkHostApi, ResultBorrow, 128);
TYE_ABI_OFFSET(TyeAbiAsyncWorkHostApi, LocalBind, 144);
TYE_ABI_OFFSET(TyeAbiAsyncWorkHostApi, LocalCancelClaim, 176);
static_assert(
    TYE_ABI_ASYNC_WORK_HOST_V1_PREFIX_SIZE ==
    offsetof(TyeAbiAsyncWorkHostApi, WorkComplete));
TYE_ABI_LAYOUT(TyeAbiAsyncTaskGroupHostApi, 128, 8);
TYE_ABI_OFFSET(TyeAbiAsyncTaskGroupHostApi, TaskGroupBegin, 48);
TYE_ABI_OFFSET(TyeAbiAsyncTaskGroupHostApi, TaskGroupRelease, 88);
static_assert(
    TYE_ABI_ASYNC_TASK_GROUP_HOST_V1_PREFIX_SIZE ==
    offsetof(TyeAbiAsyncTaskGroupHostApi, TaskGroupBegin));

TYE_ABI_LAYOUT(TyeAbiCommandBindHostApi, 176, 8);
TYE_ABI_LAYOUT(TyeAbiCommandRunHostApi, 272, 8);
TYE_ABI_OFFSET(TyeAbiCommandRunHostApi, Execution, 24);
TYE_ABI_OFFSET(TyeAbiCommandRunHostApi, Extensions, 160);
TYE_ABI_LAYOUT(TyeAbiCommandResult, 64, 8);

TYE_ABI_LAYOUT(TyeAbiObjectQuiesceContext, 64, 8);
TYE_ABI_LAYOUT(TyeAbiObjectHostContext, 624, 8);
TYE_ABI_OFFSET(TyeAbiObjectHostContext, Resources, 40);
TYE_ABI_OFFSET(TyeAbiObjectHostContext, Capabilities, 176);
TYE_ABI_OFFSET(TyeAbiObjectHostContext, Controls, 256);
TYE_ABI_OFFSET(TyeAbiObjectHostContext, Ports, 352);
TYE_ABI_OFFSET(TyeAbiObjectHostContext, Extensions, 440);
TYE_ABI_OFFSET(TyeAbiObjectHostContext, Diagnostics, 520);
TYE_ABI_OFFSET(TyeAbiObjectHostContext, LauncherBinding, 584);
TYE_ABI_LAYOUT(TyeObjectLifecycleV2, 120, 8);
TYE_ABI_OFFSET(TyeObjectLifecycleV2, PrepareQuiesce, 48);
TYE_ABI_OFFSET(TyeObjectLifecycleV2, CommitQuiesce, 56);
TYE_ABI_OFFSET(TyeObjectLifecycleV2, AbortQuiesce, 64);

TYE_ABI_LAYOUT(TyeObjectDescriptorV2, 216, 8);
TYE_ABI_LAYOUT(TyeAsyncRequirementsV1, 80, 8);
TYE_ABI_LAYOUT(TyeModuleRootV15, 72, 8);
TYE_ABI_LAYOUT(TyePlanCommandV2, 104, 8);
TYE_ABI_LAYOUT(TyePlanViewV1, 112, 8);
TYE_ABI_LAYOUT(TyePlanBindInstanceV1, 56, 8);
TYE_ABI_LAYOUT(TyePlanBindInstancesViewV1, 32, 8);
TYE_ABI_OFFSET(TyeObjectDescriptorV2, Lifecycle, 80);
TYE_ABI_LAYOUT(TyeLauncherDescriptorV2, 232, 8);
TYE_ABI_OFFSET(TyeLauncherDescriptorV2, Lifecycle, 96);
TYE_ABI_LAYOUT(TyeHostTableHeaderV1, 40, 8);
TYE_ABI_OFFSET(TyeHostTableHeaderV1, Context, 32);
TYE_ABI_LAYOUT(TyeWorkSourceHostV1, 56, 8);
TYE_ABI_OFFSET(TyeWorkSourceHostV1, GrantedFeatures, 40);
TYE_ABI_OFFSET(TyeWorkSourceHostV1, Arm, 48);
TYE_ABI_LAYOUT(TyeAbiRuntimeContractSummary, 96, 8);
TYE_ABI_LAYOUT(TyeRuntimeMetadataV2, 496, 8);
TYE_ABI_OFFSET(TyeRuntimeMetadataV2, Controls, 120);
TYE_ABI_OFFSET(TyeRuntimeMetadataV2, Systems, 136);
TYE_ABI_OFFSET(TyeRuntimeMetadataV2, SystemCount, 144);
TYE_ABI_OFFSET(TyeRuntimeMetadataV2, Async, 240);
TYE_ABI_OFFSET(TyeRuntimeMetadataV2, Contracts, 320);
TYE_ABI_LAYOUT(TyeAbiModuleLoadHost, 528, 8);
TYE_ABI_OFFSET(TyeAbiModuleLoadHost, Extensions, 352);

#undef TYE_ABI_OFFSET
#undef TYE_ABI_LAYOUT

static_assert(std::is_pointer_v<TyeModuleBootstrapFunctionV1>);

}  // namespace

int main() { return 0; }
