#ifndef TYE_RESOURCE_CATALOG_C_API_H
#define TYE_RESOURCE_CATALOG_C_API_H

#include <ResourceManager/include/Interface/tye/resource/ResourceImporterCApi.h>

#define TYE_RESOURCE_CATALOG_ENTRY "TYE_GetResourceCatalogV1"
#define TYE_RESOURCE_CATALOG_VERSION 1u
#define TYE_RESOURCE_CATALOG_HASH UINT64_C(0xd9a6431b07fc852e)

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TyeResourceFieldV1 {
    TyeResourceString Name;
    uint64_t Type;
} TyeResourceFieldV1;

typedef struct TyeResourceByteSinkV1 {
    uint32_t StructSize;
    uint32_t Reserved;
    void* Context;
    uint32_t (TYE_RESOURCE_CALL *Write)(void* context, TyeResourceBytes bytes, TyeResourceError* error);
} TyeResourceByteSinkV1;

/* Metadata lives until Catalog.Release. Runtime identity and native layout are
 * diagnostics/compatibility constraints, never permission to cast an object.
 * Objects are opaque to Host and consumers. Only these owner operations may
 * interpret, allocate or destroy their native representation. Decode/Clone
 * return one fully constructed object on success; on failure output is null
 * and the owner reclaims all partial state. Every successful object must be
 * destroyed exactly once before Catalog.Release and unloading owner code.
 * Encode and Decode are synchronous: bytes/sinks cannot be retained. Calls on
 * different objects may overlap. Host serializes writes/destruction against
 * all reads of the same object. No C++ exceptions may cross this boundary. */
typedef struct TyeResourceCodecV1 {
    uint32_t StructSize;
    uint32_t Reserved;
    TyeResourceString RuntimeName;
    uint64_t RuntimeType;
    uint64_t NativeSize;
    uint64_t NativeAlignment;
    TyeResourceString StableName;
    TyeResourceEncodingV1 Encoding;
    const TyeResourceFieldV1* Fields;
    uint32_t FieldCount;
    uint32_t Reserved2;
    void* Context;
    uint32_t (TYE_RESOURCE_CALL *Decode)(void* context, TyeResourceBytes bytes, uint32_t sourceSchemaVersion,
                       void** object, TyeResourceError* error);
    uint32_t (TYE_RESOURCE_CALL *Clone)(void* context, const void* object, void** copy, TyeResourceError* error);
    uint32_t (TYE_RESOURCE_CALL *Encode)(void* context, const void* object,
                       const TyeResourceByteSinkV1* sink, TyeResourceError* error);
    void (TYE_RESOURCE_CALL *Destroy)(void* context, void* object);
} TyeResourceCodecV1;

/* A failed entry call retains no ownership in Host. A successful, complete,
 * version/hash-matching table transfers Context to Host immediately, including
 * if later metadata validation fails. Malformed/unknown tables must not
 * transfer state and Host must not invoke their unnegotiated callbacks. */
typedef struct TyeResourceCatalogV1 {
    uint32_t StructSize;
    uint32_t InterfaceVersion;
    uint64_t ContractHash;
    TyeResourceString CatalogId;
    TyeResourceString BuildId;
    const TyeResourceCodecV1* Entries;
    uint32_t EntryCount;
    uint32_t Reserved;
    void* Context;
    void (TYE_RESOURCE_CALL *Release)(void* context);
} TyeResourceCatalogV1;

typedef uint32_t (TYE_RESOURCE_CALL *TyeGetResourceCatalogV1)(TyeResourceCatalogV1* output, TyeResourceError* error);

#ifdef __cplusplus
}
#endif
#endif
