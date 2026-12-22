#ifndef TYE_RESOURCE_IMPORTER_C_API_H
#define TYE_RESOURCE_IMPORTER_C_API_H

#include <stdint.h>

#if defined(_WIN32)
#define TYE_RESOURCE_CALL __cdecl
#else
#define TYE_RESOURCE_CALL
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define TYE_RESOURCE_IMPORTER_VERSION 2u
#define TYE_RESOURCE_IMPORTER_HASH UINT64_C(0x4ca6d851f9158db2)
#define TYE_RESOURCE_IMPORTER_ENTRY "TYE_GetResourceImporterV1"

typedef struct TyeResourceString {
    const char* Data;
    uint64_t Size;
} TyeResourceString;

typedef struct TyeResourceBytes {
    const void* Data;
    uint64_t Size;
} TyeResourceBytes;

typedef struct TyeResourceError {
    char Code[64];
    char Message[384];
} TyeResourceError;

/* Bytes are encoded by the importing owner. No native object is passed to
 * the Host or another codec. The Host copies these bytes before returning. */
typedef struct TyeResourceEncodingV1 {
    uint32_t StructSize;
    uint32_t SchemaVersion;
    uint64_t StableType;
    uint64_t SchemaLayoutHash;
    uint32_t SerializationVersion;
    uint32_t Portability;
    uint64_t SerializationHash;
    uint64_t ProducerLayoutHash;
} TyeResourceEncodingV1;

typedef struct TyeResourceEncodedOutputV1 {
    uint32_t StructSize;
    uint32_t Reserved;
    TyeResourceString Name;
    TyeResourceEncodingV1 Encoding;
    TyeResourceBytes Bytes;
} TyeResourceEncodedOutputV1;

typedef struct TyeResourceImportSinkV1 {
    uint32_t StructSize;
    uint32_t InterfaceVersion;
    void* Context;
    /* Preparation-only metadata. An author must independently support the
     * returned encoding before emitting it; this does not serialize an object. */
    uint32_t (TYE_RESOURCE_CALL *GetEncoding)(
        void*, uint64_t, TyeResourceEncodingV1*, TyeResourceError*);
    uint32_t (TYE_RESOURCE_CALL *AddEncoded)(
        void*, const TyeResourceEncodedOutputV1*, TyeResourceError*);
} TyeResourceImportSinkV1;

typedef struct TyeResourceImportRequestV1 {
    uint32_t StructSize;
    uint32_t InterfaceVersion;
    TyeResourceString SourcePath;
    TyeResourceString RelativePath;
    TyeResourceBytes SourceContents;
    /* Live cancellation; valid only until Import returns. */
    void* CancellationContext;
    uint32_t (TYE_RESOURCE_CALL *IsCancellationRequested)(void*);
    /* Same Host observation and callback lifetime as SourceContents.
     * Present=1 also distinguishes an invalid empty metadata file from absence. */
    TyeResourceBytes SourceMetadata;
    uint32_t SourceMetadataPresent;
    uint32_t Reserved0;
} TyeResourceImportRequestV1;

/* Import is synchronous Host work. Request, source bytes, sink and cancellation
 * context expire when Import returns. Sink callbacks may only be called from
 * that Import invocation's thread; do not retain them or schedule later calls.
 * Author workers must stop accessing this invocation before Import returns.
 * Release is called once after the last Import returns, before unloading code.
 * All metadata pointers remain valid until Release completes. Context may be
 * null for a stateless owner. Every callback must return without throwing. */
typedef struct TyeResourceImporterV1 {
    uint32_t StructSize;
    uint32_t InterfaceVersion;
    uint64_t ContractHash;
    void* Context;
    TyeResourceString ModuleId;
    TyeResourceString BuildId;
    TyeResourceString Version;
    const TyeResourceString* Extensions;
    uint32_t ExtensionCount;
    uint32_t Reserved;
    uint32_t (TYE_RESOURCE_CALL *Import)(
        void*, const TyeResourceImportRequestV1*,
        const TyeResourceImportSinkV1*, TyeResourceError*);
    void (TYE_RESOURCE_CALL *Release)(void*);
} TyeResourceImporterV1;

/* Caller initializes StructSize; entry writes a complete table on success.
 * Success returns a fully valid version/hash/table and transfers its Context
 * ownership to the caller. Failure retains no allocation or ownership and must
 * leave no callable table. A malformed success violates the contract: the Host
 * must not invoke an unknown hash/version's Release. No callback may throw. */
typedef uint32_t (TYE_RESOURCE_CALL *TyeGetResourceImporterV1)(
    TyeResourceImporterV1*, TyeResourceError*);

#ifdef __cplusplus
}
#endif
#endif
