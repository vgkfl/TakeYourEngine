#ifndef TYE_RESOURCE_LOAD_C_API_H
#define TYE_RESOURCE_LOAD_C_API_H

#include <ModuleManager/include/Interface/tye/module/RuntimeModuleCApi.h>

/* Independent extension: no field is appended to a published Host v1 table.
 * A declaration does not perform I/O. Host prepares all required declarations
 * before publishing the Command graph. Resolve only observes prepared state;
 * it never starts loading or waits for an importer during Command Run. */
#define TYE_ABI_RESOURCE_LOAD_INTERFACE_ID UINT64_C(0x74de421fa9b70831)
#define TYE_ABI_RESOURCE_LOAD_CONTRACT_HASH UINT64_C(0xba94186dc762f350)
#define TYE_ABI_RESOURCE_LOAD_VERSION 1u
#define TYE_ABI_RESOURCE_LOAD_INDEPENDENT 1u
#define TYE_ABI_RESOURCE_LOAD_SHARED_READ_ONLY 2u

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TyeAbiResourceLoadRequestV1 {
    uint32_t StructSize;
    uint32_t Policy;
    uint64_t StableType;
    TyeAbiStringView Address;
    uint64_t Reserved[4];
} TyeAbiResourceLoadRequestV1;

/* Acquisition identifies one declaration, not the shared resource. Two
 * acquisitions can resolve to the same Resource. Each is released separately;
 * copying either token does not acquire another holding. Tokens are scoped to
 * the actual Host Command/owner, never to an owner asserted by the consumer. */
typedef struct TyeAbiResourceLoadResultV1 {
    uint32_t StructSize;
    uint32_t Policy;
    TyeAbiHandle Resource;
    uint64_t Domain;
    uint64_t DomainGeneration;
    uint64_t Representation;
    uint64_t Recipe;
    uint64_t PayloadRevision;
    uint64_t Reserved[4];
} TyeAbiResourceLoadResultV1;

typedef struct TyeAbiResourceLoadHostV1 {
    uint32_t StructSize;
    uint32_t InterfaceVersion;
    uint64_t InterfaceId;
    uint64_t ContractHash;
    uint32_t Scope;
    uint32_t Lifetime;
    void* Context;
    uint32_t (TYE_ABI_CALL *Declare)(void*, const TyeAbiResourceLoadRequestV1*,
        TyeAbiOpaqueHandle* acquisition, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *DeclareAccess)(void*, TyeAbiOpaqueHandle acquisition,
        uint32_t access, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *Resolve)(void*, TyeAbiOpaqueHandle acquisition,
        TyeAbiResourceLoadResultV1*, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *Release)(void*, TyeAbiOpaqueHandle acquisition,
        TyeAbiModuleError*);
} TyeAbiResourceLoadHostV1;

/* Metadata prefix accepted by QueryExtension. StructSize reports the complete
 * table; only min(output capacity, complete size) bytes may be written. */
#define TYE_ABI_RESOURCE_LOAD_V1_PREFIX_SIZE \
    ((uint32_t)offsetof(TyeAbiResourceLoadHostV1, Declare))

#ifdef __cplusplus
}
#endif
#endif
