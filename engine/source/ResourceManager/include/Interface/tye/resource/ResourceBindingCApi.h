#ifndef TYE_RESOURCE_BINDING_C_API_H
#define TYE_RESOURCE_BINDING_C_API_H

#include <ModuleManager/include/Interface/tye/module/AccessTaskCApi.h>

#define TYE_RESOURCE_BINDING_VERSION 1u
#define TYE_RESOURCE_BINDING_INTERFACE_ID UINT64_C(0xbf6f26d728c22aa7)
#define TYE_RESOURCE_BINDING_CONTRACT_SPEC "tye.resource.binding.v1;native64:ptr8,align8,pack8;header40:StructSize0:u32,InterfaceVersion4:u32,InterfaceId8:u64,ContractHash16:u64,Scope24:u32,Lifetime28:u32,Context32:ptr;table48:Declare40:u32(ctx,const-Request*,AccessGrant*,ModuleError*);request96:StructSize0:u32,Mode4:u32,Provider8:u64,StableType16:u64,Resource24:Handle8,ExpectedPayloadRevision32:u64,ExpectedLayoutRevision40:u64,Representation48:u32,VersionPolicy52:u32,NativeType56:const-ptr,PayloadSize64:u32,PayloadAlignment68:u32,ViewKey72:24;scope:CommandBind3;lifetime:Callback1;version-capture1/exact2;capture-expected-both-zero;exact-expected-both-nonzero;mode-read0/write1;representation-native1/view2;native-view-key-zero;view-read-only-native-fields-zero;actual-consumer-owner-native-token-validated;provider-exact;single-payload-content-layout-candidate-capture;no-latest-fallback;original-binding-and-budget;scope-owns-binding-not-grant;failure-output-and-prior-declarations-unchanged;original-grant-borrow-task-finish-retirement;callback-no-throw;exact-record-size;unknown-enum-reject;access-grant-no-task-dependency"
#define TYE_RESOURCE_BINDING_CONTRACT_HASH UINT64_C(0xfef8c63c28976eb6)
#define TYE_RESOURCE_VERSION_CAPTURE 1u
#define TYE_RESOURCE_VERSION_REQUIRE_EXACT 2u

/* A fresh declaration, not a runtime borrow or a request to refresh a stale grant.
 * NativeType is an opaque identity claim; only the actual codec owner may use it.
 * Current supported ABI is native64. No owner identity is supplied by the module. */
typedef struct TyeResourceBindingRequestV1 {
    uint32_t StructSize, Mode;
    uint64_t Provider, StableType;
    TyeAbiHandle Resource;
    uint64_t ExpectedPayloadRevision, ExpectedLayoutRevision;
    uint32_t Representation, VersionPolicy;
    const void* NativeType;
    uint32_t PayloadSize, PayloadAlignment;
    TyeResourceViewKeyV1 ViewKey;
} TyeResourceBindingRequestV1;

typedef struct TyeResourceBindingHostV1 {
    TyeHostTableHeaderV1 Header;
    uint32_t (TYE_ABI_CALL *Declare)(void*, const TyeResourceBindingRequestV1*,
        TyeAccessGrant*, TyeAbiModuleError*);
} TyeResourceBindingHostV1;

#endif
