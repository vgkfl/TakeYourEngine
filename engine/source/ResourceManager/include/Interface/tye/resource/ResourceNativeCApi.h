#ifndef TYE_RESOURCE_NATIVE_C_API_H
#define TYE_RESOURCE_NATIVE_C_API_H
#include <ResourceManager/include/Interface/tye/resource/ResourceLoadCApi.h>
#pragma pack(push, 8)

/* Owner-local native access. The acquisition and real callback owner select
 * the payload; no caller-supplied owner or execution identity is accepted.
 * NativeType must be the token registered by that exact codec generation.
 * This is not the cross-DSO stable C view capability. */
#define TYE_ABI_RESOURCE_NATIVE_ID UINT64_C(0x71a573069ee42c18)
#define TYE_ABI_RESOURCE_NATIVE_HASH UINT64_C(0x42bc661ead938027)
#define TYE_ABI_RESOURCE_NATIVE_VERSION 1u
#ifdef __cplusplus
extern "C" {
#endif
typedef struct TyeAbiResourceNativeRequestV1 {
    uint32_t StructSize;
    uint32_t Access;
    TyeAbiOpaqueHandle Acquisition;
    uint64_t StableType;
    const void* NativeType;
    uint32_t PayloadSize;
    uint32_t PayloadAlignment;
    uint64_t Reserved[4];
} TyeAbiResourceNativeRequestV1;
typedef struct TyeAbiResourceNativeTokenV1 {
    uint64_t Id;
    uint64_t Provider;
} TyeAbiResourceNativeTokenV1;
typedef struct TyeAbiResourceNativeViewV1 {
    uint32_t StructSize;
    uint32_t Access;
    TyeAbiResourceNativeTokenV1 Token;
    TyeAbiHandle Resource;
    uint64_t StableType;
    uint64_t PayloadRevision;
    const void* Payload;
    uint32_t PayloadSize;
    uint32_t PayloadAlignment;
    uint64_t Reserved[4];
} TyeAbiResourceNativeViewV1;
typedef struct TyeAbiResourceNativeHostV1 {
    uint32_t StructSize;
    uint32_t InterfaceVersion;
    uint64_t InterfaceId;
    uint64_t ContractHash;
    uint32_t Scope;
    uint32_t Lifetime;
    void* Context;
    uint32_t (TYE_ABI_CALL *Declare)(void*, const TyeAbiResourceNativeRequestV1*, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *Borrow)(void*, TyeAbiOpaqueHandle, TyeAbiResourceNativeViewV1*, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *Query)(void*, TyeAbiResourceNativeTokenV1, TyeAbiResourceNativeViewV1*, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *Release)(void*, TyeAbiResourceNativeTokenV1, TyeAbiModuleError*);
} TyeAbiResourceNativeHostV1;
#define TYE_ABI_RESOURCE_NATIVE_PREFIX_SIZE ((uint32_t)offsetof(TyeAbiResourceNativeHostV1, Declare))
#ifdef __cplusplus
}
#endif
#pragma pack(pop)
#endif
