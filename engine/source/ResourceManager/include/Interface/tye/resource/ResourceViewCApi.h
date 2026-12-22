#ifndef TYE_RESOURCE_VIEW_C_API_H
#define TYE_RESOURCE_VIEW_C_API_H

#include <ResourceManager/include/Interface/tye/resource/ResourceCodecProviderCApi.h>
#include <ResourceManager/include/Interface/tye/resource/ResourceLoadCApi.h>
#pragma pack(push, 8)
#define TYE_ABI_RESOURCE_VIEW_ID UINT64_C(0xcab0a708bde34621)
#define TYE_ABI_RESOURCE_VIEW_HASH UINT64_C(0x63cc5908ef0a7612)
#define TYE_ABI_RESOURCE_VIEW_PROVIDER_ID UINT64_C(0x2bf0bc2de390546a)
#define TYE_ABI_RESOURCE_VIEW_PROVIDER_HASH UINT64_C(0x45e1907cbdf13628)
#define TYE_ABI_RESOURCE_VIEW_VERSION 1u
#define TYE_ABI_RESOURCE_VIEW_MAX_ARRAYS 8u
#define TYE_ABI_RESOURCE_VIEW_MAX_CONTRACTS 8u
#ifdef __cplusplus
extern "C" {
#endif

/* ViewId/version/hash describe an immutable C data contract, never a native
 * object layout. Each array has its own stable format and element layout. */
typedef struct TyeResourceViewKeyV1 {
    uint64_t ViewId;
    uint64_t LayoutHash;
    uint32_t Version;
    uint32_t Reserved;
} TyeResourceViewKeyV1;
typedef struct TyeResourceViewArrayLayoutV1 {
    uint64_t ArrayId;
    uint64_t ElementFormat;
    uint32_t ElementBytes;
    uint32_t Alignment;
} TyeResourceViewArrayLayoutV1;
typedef struct TyeResourceViewArrayV1 {
    TyeResourceViewArrayLayoutV1 Layout;
    const void* Data;
    uint64_t ExtentBytes;
    uint64_t Count;
    uint64_t StrideBytes;
} TyeResourceViewArrayV1;
typedef struct TyeResourceViewExportV1 {
    uint32_t StructSize;
    uint32_t ArrayCount;
    void* Guard;
    TyeResourceViewArrayV1 Arrays[TYE_ABI_RESOURCE_VIEW_MAX_ARRAYS];
    uint64_t Reserved[4];
} TyeResourceViewExportV1;
/* Export writes descriptors into Host-owned storage. A nonnull Guard protects
 * every actual backing buffer and its contents until ReleaseGuard returns.
 * Export must not retain output storage. Failure must also return any created
 * guard for Host cleanup. ReleaseGuard must not throw or call Host registry
 * operations requiring the same payload lock. Native/C writers, resize,
 * reserve, swap, clear and destruction must respect this protection. */
typedef struct TyeResourceViewContractV1 {
    uint32_t StructSize;
    uint32_t ArrayCount;
    TyeResourceViewKeyV1 Key;
    TyeResourceViewArrayLayoutV1 Arrays[TYE_ABI_RESOURCE_VIEW_MAX_ARRAYS];
    void* Context;
    uint32_t (TYE_ABI_CALL *Export)(void*, const void*, TyeResourceViewExportV1*, TyeResourceError*);
    void (TYE_ABI_CALL *ReleaseGuard)(void*, void*);
    uint64_t Reserved[4];
} TyeResourceViewContractV1;
/* Atomic codec + immutable view registration during actual module-load. Host
 * copies the bounded contract metadata; no second registration/retirement
 * registry is introduced. The existing CodecProvider v1 remains unchanged. */
typedef struct TyeAbiResourceViewRegistrationV1 {
    uint32_t StructSize;
    uint32_t ContractCount;
    TyeAbiResourceCodecRegistrationV1 Codec;
    const TyeResourceViewContractV1* Contracts;
    uint64_t Reserved[4];
} TyeAbiResourceViewRegistrationV1;
typedef struct TyeAbiResourceViewProviderHostV1 {
    uint32_t StructSize;
    uint32_t InterfaceVersion;
    uint64_t InterfaceId;
    uint64_t ContractHash;
    uint32_t Scope;
    uint32_t Lifetime;
    void* Context;
    uint32_t (TYE_ABI_CALL *Register)(void*, const TyeAbiResourceViewRegistrationV1*, TyeAbiModuleError*);
} TyeAbiResourceViewProviderHostV1;

typedef struct TyeAbiResourceViewRequestV1 {
    uint32_t StructSize;
    uint32_t Access; /* Must be READ; no writable view exists. */
    TyeAbiOpaqueHandle Acquisition;
    uint64_t StableType;
    TyeResourceViewKeyV1 Key;
    uint64_t Reserved[4];
} TyeAbiResourceViewRequestV1;
typedef struct TyeAbiResourceViewTokenV1 {
    uint64_t Id;
    uint64_t Provider;
} TyeAbiResourceViewTokenV1;
typedef struct TyeAbiResourceViewV1 {
    uint32_t StructSize;
    uint32_t ArrayCount;
    TyeAbiResourceViewTokenV1 Token;
    TyeAbiHandle Resource;
    uint64_t StableType;
    uint64_t PayloadRevision;
    TyeResourceViewKeyV1 Key;
    TyeResourceViewArrayV1 Arrays[TYE_ABI_RESOURCE_VIEW_MAX_ARRAYS];
    uint64_t Reserved[4];
} TyeAbiResourceViewV1;
/* Declare only in Bind; Borrow/Query/Release only in the actual Run callback.
 * Tokens and pointers expire at Release or callback exit. Copying a descriptor
 * does not extend its lifetime. Loop over arrays locally without Host calls. */
typedef struct TyeAbiResourceViewHostV1 {
    uint32_t StructSize;
    uint32_t InterfaceVersion;
    uint64_t InterfaceId;
    uint64_t ContractHash;
    uint32_t Scope;
    uint32_t Lifetime;
    void* Context;
    uint32_t (TYE_ABI_CALL *Declare)(void*, const TyeAbiResourceViewRequestV1*, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *Borrow)(void*, TyeAbiOpaqueHandle, TyeAbiResourceViewV1*, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *Query)(void*, TyeAbiResourceViewTokenV1, TyeAbiResourceViewV1*, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *Release)(void*, TyeAbiResourceViewTokenV1, TyeAbiModuleError*);
} TyeAbiResourceViewHostV1;
#define TYE_ABI_RESOURCE_VIEW_PREFIX_SIZE ((uint32_t)offsetof(TyeAbiResourceViewHostV1, Declare))
#define TYE_ABI_RESOURCE_VIEW_PROVIDER_PREFIX_SIZE ((uint32_t)offsetof(TyeAbiResourceViewProviderHostV1, Register))
#ifdef __cplusplus
}
#endif
#pragma pack(pop)
#endif
