#ifndef TYE_MODULE_ACCESS_TASK_C_API_H
#define TYE_MODULE_ACCESS_TASK_C_API_H

#include <ModuleManager/include/Interface/tye/module/RuntimeModuleCApi.h>
#include <ResourceManager/include/Interface/tye/resource/ResourceViewCApi.h>
#pragma pack(push, 8)
#ifdef __cplusplus
extern "C" {
#endif

/* Access v1 / StructuredTask v2 contracts. These declarations do not imply Host availability.
 * IDs and contract hashes use the repository FNV-1a seed. Specifications include
 * native64 layouts, prototypes and ownership; Query must still grant the complete chain. */
#define TYE_ACCESS_PROVIDER_VERSION 1u
#define TYE_ACCESS_PROVIDER_INTERFACE_ID UINT64_C(0xc7b2523341497b47)
#define TYE_ACCESS_PROVIDER_CONTRACT_SPEC "tye.access.provider.v1;native64:ptr8,align8,pack8;header40:StructSize0:u32,InterfaceVersion4:u32,InterfaceId8:u64,ContractHash16:u64,Scope24:u32,Lifetime28:u32,Context32:ptr;bool-return1/0;C-calling-convention;errors:ModuleError*;exact-record-size;unknown-enum/flags-reject;failure-output-and-ownership-unchanged;callback-no-throw;scope:Object2;lifetime:Handle4;table72:RegisterNative40:u32(ctx,const-NativeBacking*,Backing*,err),Alias48:u32(ctx,Backing,u64,u64,Backing*,err),Revoke56:u32(ctx,Backing,err),Release64:u32(ctx,Backing,err);NativeBacking80:StructSize0:u32,PartitionCount4:u32,IndependencePolicy8:u32,Flags12:u32,LayoutRevision16:u64,ByteExtent24:u64,Alignment32:u64,Base40:ptr,Partitions48:const-Range*,StorageOwner56:ptr,DropStorageOwner64:void(ptr),Authorize72:u32(const-ptr,const-Consumer*,u32);Range16:Begin0:u64,End8:u64;Consumer72:StructSize0:u32,RequestedMode4:u32,Owner8:GenerationOwner16,Scope24:AsyncScope32,CommandHost56:u64,CommandSlot64:u32,CommandGeneration68:u32;Backing16:Index0:u32,Generation4:u32,Provider8:u64;independent-root1;mode-read0/write1/structure2;flags0;Authorize0/1;registered-code-generation-pin;success-transfers-independent-storage-owner;owner-drop-outside-host-lock;canonical-alias;prepare/abort/commit;revoke-closes-new-not-admitted-use;session-owner-thread-only;no-object-cycle"
#define TYE_ACCESS_PROVIDER_CONTRACT_HASH UINT64_C(0x234de35f2f61c9a7)
#define TYE_ACCESS_BIND_VERSION 1u
#define TYE_ACCESS_BIND_INTERFACE_ID UINT64_C(0x58bccd12dac36cbd)
#define TYE_ACCESS_BIND_CONTRACT_SPEC "tye.access.bind.v1;native64:ptr8,align8,pack8;header40:StructSize0:u32,InterfaceVersion4:u32,InterfaceId8:u64,ContractHash16:u64,Scope24:u32,Lifetime28:u32,Context32:ptr;bool-return1/0;C-calling-convention;errors:ModuleError*;exact-record-size;unknown-enum/flags-reject;failure-output-and-ownership-unchanged;callback-no-throw;scope:CommandBind3;lifetime:Callback1;table56:FromResource40:u32(ctx,const-ResourceGrantSource*,Backing*,err),Bind48:u32(ctx,const-AccessRequest*,Grant*,err);ResourceGrantSource32:StructSize0:u32,Kind4:u32,Token8:union{Acquisition:Opaque16,Lease{Provider0:u64,Id8:u64,Generation16:u64}};kind-load1/lease2;unused-union-zero;AccessRequest72:StructSize0:u32,Mode4:u32,Backing8:Opaque16,LayoutRevision24:u64,PartitionOrdinal32:u32,Flags36:u32,Representation40:u32,ReservedRepresentation44:u32,ViewKey48:ResourceViewKey24;mode-read0/write1/structure2;representation-inherit0/native1/view2;flags/reserved0;inherit-unique-original-declaration-set;source-retains-token;native-view-same-canonical-resource;bind-intersection-scope-provider-closure;publication-admission-before-swap;host-discriminates-resource-source;resource-partition-zero;resource-layout-zero-retains-source-proof-nonzero-exact;stale-proof-never-latest-fallback;provider-native-layout-nonzero-exact"
#define TYE_ACCESS_BIND_CONTRACT_HASH UINT64_C(0xebf2f6dda903c485)
#define TYE_ACCESS_RUN_VERSION 1u
#define TYE_ACCESS_RUN_INTERFACE_ID UINT64_C(0x99f308782e7a3d89)
#define TYE_ACCESS_RUN_CONTRACT_SPEC "tye.access.run.v1;native64:ptr8,align8,pack8;header40:StructSize0:u32,InterfaceVersion4:u32,InterfaceId8:u64,ContractHash16:u64,Scope24:u32,Lifetime28:u32,Context32:ptr;bool-return1/0;C-calling-convention;errors:ModuleError*;exact-record-size;unknown-enum/flags-reject;failure-output-and-ownership-unchanged;callback-no-throw;scope:CommandRun4/TaskRun5;lifetime:Callback1;table80:Borrow40:u32(ctx,Grant,BatchView*,err),ReleaseBorrow48:u32(ctx,Borrow,err),BorrowView56:u32(ctx,Grant,ResourceViewV1*,err),QueryView64:u32(ctx,ResourceViewTokenV1,ResourceViewV1*,err),ReleaseView72:u32(ctx,ResourceViewTokenV1,err);BatchView56:StructSize0:u32,Mode4:u32,Borrow8:Opaque16,ReadData24:const-ptr,WriteData32:ptr,ByteExtent40:u64,LayoutRevision48:u64;mode-read0/write1/structure2;original-ResourceView-v1-layout-and-token;view-read-only;native-view-disjoint-representation;actual-thread-invocation-only;admitted-use-survives-prepare/revoke;delegated-range-unavailable-until-descendants-exit;one-original-borrow-ledger;finish-release-original-guard"
#define TYE_ACCESS_RUN_CONTRACT_HASH UINT64_C(0xa875bdf0dc653832)
#define TYE_STRUCTURED_TASK_VERSION 2u
#define TYE_STRUCTURED_TASK_INTERFACE_ID UINT64_C(0x82870144a6f43503)
#define TYE_STRUCTURED_TASK_CONTRACT_SPEC "tye.task.structured.v2;native64:ptr8,align8,pack8;header40:StructSize0:u32,InterfaceVersion4:u32,InterfaceId8:u64,ContractHash16:u64,Scope24:u32,Lifetime28:u32,Context32:ptr;bool-return1/0;C-calling-convention;errors:ModuleError*;exact-record-size;unknown-enum/flags-reject;failure-output-and-ownership-unchanged;callback-no-throw;scope:CommandRun4/TaskRun5;lifetime:Callback1;table96:Begin40:u32(ctx,const-GroupRequest*,Group*,err),Submit48:u32(ctx,Group,const-TaskRequestV2*,TaskHandle*,err),Join56:u32(ctx,Group,u64,err),Cancel64:u32(ctx,Group,u32,err),Query72:u32(ctx,Group,GroupStatus*,err),ReclaimPayload80:u32(ctx,TaskHandle,Reclaim*,err),ReleaseGroup88:u32(ctx,Group,err);Payload32:StructSize0:u32,Flags4:u32,Object8:ptr,Drop16:void(ptr),BudgetBytes24:u64;TaskRequestV2-64:StructSize0:u32,Flags4:u32,Payload8:Payload32,Access40:const-GrantUse*,AccessCount48:u32,AccessMode52:u32,Invoke56:u32(const-InvocationV2*);GroupRequest48:StructSize0:u32,AccessMode4:u32,Parent8:Opaque16,Access24:const-GrantUse*,AccessCount32:u32,Flags36:u32,ExtraBudgetBytes40:u64;GrantUse24:Grant0:Opaque16,Mode16:u32,Flags20:u32;Reclaim40:StructSize0:u32,Status4:u32,Payload8:Payload32;GroupStatus40:StructSize0:u32,State4:u32,Queued8:u64,Running16:u64,LogicallyTerminal24:u64,PhysicallyExited32:u64;InvocationV2-160:StructSize0:u32,Flags4:u32,Self8:TaskHandle24,Tasks32:const-TaskTableV2*,Access40:const-AccessTable*,Cancellation48:WorkCancellation24,Payload72:ptr,Extensions80:HostExtensionQueryApi80;query-api80:StructSize0:u32,InterfaceVersion4:u32,InterfaceId8:u64,ContractHash16:u64,Scope24:u32,Lifetime28:u32,Context32:ptr,QueryExtension40:u32(ctx,const-ExtensionRequest*,ptr,u32,err),Reserved48:4xu64;query-request48:StructSize0:u32,MinimumVersion4:u32,MinimumStructSize8:u32,Scope12:u32,InterfaceId16:u64,ContractHash24:u64,Reserved32:2xu64;access-none1/granted2;outcome-success1/failed2/cancelled3;group-open1/joining2/cancelling3/completed4/failed5/cancelled6;cancel-explicit1;flags0;private-requires-null-access-zero-count;granted-requires-nonempty-original-grants;success-transfers-same-payload-to-original-TaskRecord;failure-no-drop;original-invocation-reclaim-once-after-use-exited;join-retains-reclaim;release-pending-retains-reclaim;finish-cancel-descendants;drop-outside-lock-before-pin-refund;queued-prepare/revoke-rights-preserved;cancel-before-claim-no-invoke;helping-same-thread-one-permit;one-admission-ledger;v1-id-rejected-no-compat-invoke;task-query-actual-tls-only;task-extension-registry-explicit-per-interface-no-command-union;query-granted-features-intersect-delegated-access;private-no-resource-or-access-table;query-no-admission;task-query-scope5-lifetime1;query-failure-output-unchanged;table-prefix-complete-fields;parent-child-helping-context-isolation;restore-previous-tls-after-invoke"
#define TYE_STRUCTURED_TASK_CONTRACT_HASH UINT64_C(0x2e09f3a25012f091)
#define TYE_ABI_HOST_SCOPE_TASK_RUN 5u
#define TYE_ABI_ASYNC_FEATURE_STRUCTURED_TASK UINT64_C(0x40)
#define TYE_ABI_ASYNC_FEATURE_ACCESS_GRANT UINT64_C(0x80)
#define TYE_ACCESS_INDEPENDENT_ROOT 1u
#define TYE_ACCESS_STRUCTURE_WRITE 2u
#define TYE_ACCESS_SOURCE_LOAD 1u
#define TYE_ACCESS_SOURCE_LEASE 2u
#define TYE_ACCESS_REPRESENTATION_INHERIT 0u
#define TYE_ACCESS_REPRESENTATION_NATIVE 1u
#define TYE_ACCESS_REPRESENTATION_STABLE_VIEW 2u
#define TYE_TASK_NO_SHARED_ACCESS 1u
#define TYE_TASK_GRANTED_ACCESS 2u
#define TYE_TASK_SUCCESS 1u
#define TYE_TASK_FAILED 2u
#define TYE_TASK_CANCELLED 3u
#define TYE_TASK_GROUP_OPEN 1u
#define TYE_TASK_GROUP_JOINING 2u
#define TYE_TASK_GROUP_CANCELLING 3u
#define TYE_TASK_GROUP_COMPLETED 4u
#define TYE_TASK_GROUP_FAILED 5u
#define TYE_TASK_GROUP_CANCELLED 6u
#define TYE_TASK_CANCEL_EXPLICIT 1u


typedef TyeAbiOpaqueHandle TyeBacking;
typedef TyeAbiOpaqueHandle TyeAccessGrant;
typedef TyeAbiOpaqueHandle TyeBatchBorrow;
typedef TyeAbiOpaqueHandle TyeTaskGroup;

typedef struct TyeAccessRangeV1 {
    uint64_t Begin, End;             /* offsets in the canonical root */
} TyeAccessRangeV1;
typedef struct TyeAccessConsumerV1 {
    uint32_t StructSize, RequestedMode;
    TyeAbiGenerationOwner Owner;    /* authenticated by Host, not caller input */
    TyeAbiAsyncScopeIdentity Scope;
    uint64_t CommandHost;
    uint32_t CommandSlot, CommandGeneration;
} TyeAccessConsumerV1;
typedef struct TyeNativeBackingV1 {
    uint32_t StructSize, PartitionCount;
    uint32_t IndependencePolicy, Flags; /* INDEPENDENT_ROOT=1 only; Flags=0 */
    uint64_t LayoutRevision, ByteExtent, Alignment;
    void* Base;                     /* stable through last physical borrow */
    const TyeAccessRangeV1* Partitions; /* copied before successful return */
    void* StorageOwner;             /* independent owning reference */
    void (TYE_ABI_CALL *DropStorageOwner)(void*);
    uint32_t (TYE_ABI_CALL *Authorize)(const void*, const TyeAccessConsumerV1*, uint32_t partition);
} TyeNativeBackingV1;
typedef struct TyeResourceGrantSourceV1 {
    uint32_t StructSize, Kind;      /* LOAD_ACQUISITION=1, PAYLOAD_LEASE=2 */
    union {
        TyeAbiOpaqueHandle Acquisition;
        struct { uint64_t Provider, Id, Generation; } Lease;
    } Token;                       /* Host validates the selected source */
} TyeResourceGrantSourceV1;
typedef struct TyeAccessRequestV1 {
    uint32_t StructSize, Mode;      /* READ=0, WRITE=1, STRUCTURE_WRITE=2 */
    TyeBacking Backing;
    uint64_t LayoutRevision; /* Resource: 0 retains source proof, nonzero exact; Provider native: nonzero exact */
    uint32_t PartitionOrdinal, Flags; /* Flags=0; Resource/structure ordinal=0 */
    uint32_t Representation, ReservedRepresentation; /* INHERIT=0, NATIVE=1, STABLE_VIEW=2; reserved=0 */
    TyeResourceViewKeyV1 ViewKey;    /* zero unless explicitly STABLE_VIEW */
} TyeAccessRequestV1;
typedef struct TyeBatchViewV1 {
    uint32_t StructSize, Mode;
    TyeBatchBorrow Borrow;
    const void* ReadData;
    void* WriteData;                /* null unless writable */
    uint64_t ByteExtent, LayoutRevision;
} TyeBatchViewV1;

typedef struct TyeAccessProviderV1 {
    TyeHostTableHeaderV1 Header;
    uint32_t (TYE_ABI_CALL *RegisterNative)(void*, const TyeNativeBackingV1*, TyeBacking*, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *Alias)(void*, TyeBacking, uint64_t, uint64_t, TyeBacking*, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *Revoke)(void*, TyeBacking, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *Release)(void*, TyeBacking, TyeAbiModuleError*);
} TyeAccessProviderV1;
typedef struct TyeAccessBindV1 {
    TyeHostTableHeaderV1 Header;
    uint32_t (TYE_ABI_CALL *FromResource)(void*, const TyeResourceGrantSourceV1*, TyeBacking*, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *Bind)(void*, const TyeAccessRequestV1*, TyeAccessGrant*, TyeAbiModuleError*);
} TyeAccessBindV1;
typedef struct TyeAccessRunV1 {
    TyeHostTableHeaderV1 Header;
    uint32_t (TYE_ABI_CALL *Borrow)(void*, TyeAccessGrant, TyeBatchViewV1*, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *ReleaseBorrow)(void*, TyeBatchBorrow, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *BorrowView)(void*, TyeAccessGrant, TyeAbiResourceViewV1*, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *QueryView)(void*, TyeAbiResourceViewTokenV1, TyeAbiResourceViewV1*, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *ReleaseView)(void*, TyeAbiResourceViewTokenV1, TyeAbiModuleError*);
} TyeAccessRunV1;

typedef struct TyeTaskInvocationV2 TyeTaskInvocationV2;
typedef struct TyeStructuredTaskHostV2 TyeStructuredTaskHostV2;
typedef struct TyeGrantUseV1 {
    TyeAccessGrant Grant;
    uint32_t Mode, Flags;           /* READ/WRITE subset; Flags=0 */
} TyeGrantUseV1;
typedef struct TyeTaskPayloadV1 {
    uint32_t StructSize, Flags;     /* Flags=0 */
    void* Object;                   /* independent owning reference */
    void (TYE_ABI_CALL *Drop)(void*);
    uint64_t BudgetBytes;
} TyeTaskPayloadV1;
typedef struct TyeTaskRequestV2 {
    uint32_t StructSize, Flags;    /* Flags=0 */
    TyeTaskPayloadV1 Payload;
    const TyeGrantUseV1* Access; uint32_t AccessCount, AccessMode;
    /* AccessMode: NO_SHARED_ACCESS=1 or GRANTED_ACCESS=2 */
    uint32_t (TYE_ABI_CALL *Invoke)(const TyeTaskInvocationV2*);
} TyeTaskRequestV2;
typedef struct TyeTaskGroupRequestV1 {
    uint32_t StructSize, AccessMode;
    TyeTaskGroup Parent;           /* Command: null; Task: Invocation.Self.Group */
    const TyeGrantUseV1* Access; uint32_t AccessCount, Flags;
    uint64_t ExtraBudgetBytes;
} TyeTaskGroupRequestV1;
typedef struct TyeTaskReclaimV1 {
    uint32_t StructSize, Status;
    TyeTaskPayloadV1 Payload;       /* same owner moved back, not a new output */
} TyeTaskReclaimV1;
typedef struct TyeTaskGroupStatusV1 {
    uint32_t StructSize, State;
    uint64_t Queued, Running, LogicallyTerminal, PhysicallyExited;
} TyeTaskGroupStatusV1;
struct TyeStructuredTaskHostV2 {
    TyeHostTableHeaderV1 Header;
    uint32_t (TYE_ABI_CALL *Begin)(void*, const TyeTaskGroupRequestV1*, TyeTaskGroup*, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *Submit)(void*, TyeTaskGroup, const TyeTaskRequestV2*, TyeAbiTaskHandle*, TyeAbiModuleError*);
    /* One completed wait per creating invocation. Task failure/cancellation is
     * still a completed wait; a repeated call rejects without changing state.
     * A deadline before physical exit permits retry. Query observes status;
     * ReclaimPayload and ReleaseGroup retain their separate ownership roles. */
    uint32_t (TYE_ABI_CALL *Join)(void*, TyeTaskGroup, uint64_t maxWaitNs, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *Cancel)(void*, TyeTaskGroup, uint32_t reason, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *Query)(void*, TyeTaskGroup, TyeTaskGroupStatusV1*, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *ReclaimPayload)(void*, TyeAbiTaskHandle, TyeTaskReclaimV1*, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *ReleaseGroup)(void*, TyeTaskGroup, TyeAbiModuleError*);
};
struct TyeTaskInvocationV2 {
    uint32_t StructSize, Flags;     /* Flags=0 */
    TyeAbiTaskHandle Self;
    const TyeStructuredTaskHostV2* Tasks;
    const TyeAccessRunV1* Access;
    TyeWorkCancellationV1 Cancellation;
    void* Payload;                 /* owned by Host TaskRecord during Invoke */
    TyeAbiHostExtensionQueryApi Extensions; /* actual Task callback; never parent context */
};


#ifdef __cplusplus
}
#endif
#pragma pack(pop)
#endif
