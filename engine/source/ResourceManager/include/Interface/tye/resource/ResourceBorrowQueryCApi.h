#ifndef TYE_RESOURCE_BORROW_QUERY_C_API_H
#define TYE_RESOURCE_BORROW_QUERY_C_API_H
#include <ModuleManager/include/Interface/tye/module/AccessTaskCApi.h>
#pragma pack(push, 8)
#ifdef __cplusplus
extern "C" {
#endif
#define TYE_RESOURCE_BORROW_QUERY_VERSION 1u
#define TYE_RESOURCE_BORROW_QUERY_INTERFACE_ID UINT64_C(0xa217bae79e015016)
#define TYE_RESOURCE_BORROW_QUERY_CONTRACT_HASH UINT64_C(0xdf535ea774d13101)
#define TYE_RESOURCE_BORROW_QUERY_CONTRACT_SPEC "tye.resource.borrow-query.v1;native64:ptr8,align8,pack8;header40:StructSize0:u32,InterfaceVersion4:u32,InterfaceId8:u64,ContractHash16:u64,Scope24:u32,Lifetime28:u32,Context32:ptr;table48:Query40:u32(ctx,BatchBorrow,ResourceBorrowView*,ModuleError*);view104:StructSize0:u32,Mode4:u32,Borrow8:Opaque16,Resource24:Handle8,StableType32:u64,Owner40:GenerationOwner16,PayloadRevision56:u64,ReadData64:const-ptr,WriteData72:ptr,ByteExtent80:u64,PayloadAlignment88:u32,Reserved92:u32,LayoutRevision96:u64;scope:CommandRun4/TaskRun5;lifetime:Callback1;mode-read0/write1;reserved0;exact-record-size;prefix-complete-fields;bool1/0;callback-no-throw;failure-output-unchanged;actual-thread-invocation-and-original-borrow-only;resource-native-only;no-original-lease-token-export;owner-resource-not-codec;revision-borrow-not-layout;exact-borrow-range-and-live-guard;no-latest-lookup;query-no-admission-or-reservation;admitted-use-survives-prepare/revoke;finish-invalidates;access-grant-no-task-dependency"
typedef struct TyeResourceBorrowViewV1 {
    uint32_t StructSize, Mode;
    TyeBatchBorrow Borrow;
    TyeAbiHandle Resource;
    uint64_t StableType;
    TyeAbiGenerationOwner Owner;
    uint64_t PayloadRevision;
    const void* ReadData;
    void* WriteData;
    uint64_t ByteExtent;
    uint32_t PayloadAlignment, Reserved;
    uint64_t LayoutRevision;
} TyeResourceBorrowViewV1;
typedef struct TyeResourceBorrowQueryHostV1 {
    TyeHostTableHeaderV1 Header;
    uint32_t (TYE_ABI_CALL *Query)(void*, TyeBatchBorrow, TyeResourceBorrowViewV1*, TyeAbiModuleError*);
} TyeResourceBorrowQueryHostV1;
#ifdef __cplusplus
}
#endif
#pragma pack(pop)
#endif
