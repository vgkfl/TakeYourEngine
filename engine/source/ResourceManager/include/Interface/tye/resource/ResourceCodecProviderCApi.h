#ifndef TYE_RESOURCE_CODEC_PROVIDER_C_API_H
#define TYE_RESOURCE_CODEC_PROVIDER_C_API_H

#include <ModuleManager/include/Interface/tye/module/RuntimeModuleCApi.h>
#include <ResourceManager/include/Interface/tye/resource/ResourceCatalogCApi.h>

#define TYE_ABI_RESOURCE_CODEC_PROVIDER_ID UINT64_C(0x09db4f672ac65381)
#define TYE_ABI_RESOURCE_CODEC_PROVIDER_HASH UINT64_C(0x31e80dc9b65274af)
#define TYE_ABI_RESOURCE_CODEC_PROVIDER_VERSION 1u

#ifdef __cplusplus
extern "C" {
#endif

/* Register only during module load. Host derives module identity/generation;
 * no owner asserted by the module is accepted. Metadata is copied before
 * return. Context and operations remain owned by the module instance; Host
 * protects that instance until every admitted object's Destroy has returned.
 * Registration alone does not retain the module. NativeType is an owner-local
 * token, not a globally comparable type or a grant to another module. Null
 * NativeType disables native typed borrowing without disabling C operations. */
typedef struct TyeAbiResourceCodecRegistrationV1 {
    uint32_t StructSize;
    uint32_t Reserved;
    uint64_t CodecId;
    uint64_t Representation;
    uint64_t Recipe;
    const void* NativeType;
    TyeResourceCodecV1 Codec;
    uint64_t ReservedTail[4];
} TyeAbiResourceCodecRegistrationV1;

typedef struct TyeAbiResourceCodecProviderHostV1 {
    uint32_t StructSize;
    uint32_t InterfaceVersion;
    uint64_t InterfaceId;
    uint64_t ContractHash;
    uint32_t Scope;
    uint32_t Lifetime;
    void* Context;
    uint32_t (TYE_ABI_CALL *Register)(void*, const TyeAbiResourceCodecRegistrationV1*, TyeAbiModuleError*);
} TyeAbiResourceCodecProviderHostV1;

#define TYE_ABI_RESOURCE_CODEC_PROVIDER_PREFIX_SIZE \
    ((uint32_t)offsetof(TyeAbiResourceCodecProviderHostV1, Register))

#ifdef __cplusplus
}
#endif
#endif
