#include <ResourceManager/include/Interface/tye/resource/ResourceCatalogCApi.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#if defined(_WIN32)
#define EXPORT __declspec(dllexport)
#else
#define EXPORT __attribute__((visibility("default")))
#endif
struct Owner {
    char Log[1024];
    TyeResourceCodecV1 Codec;
    TyeResourceFieldV1 Field;
};
static uint64_t hash(const char* text) {
    uint64_t result = UINT64_C(1469598103934665603);
    while (*text) { result ^= (unsigned char)*text++; result *= UINT64_C(1099511628211); }
    return result;
}
static void log_event(struct Owner* owner, const char* event) {
    FILE* stream = owner->Log[0] ? fopen(owner->Log, "a") : NULL;
    if (stream) { fputs(event, stream); fclose(stream); }
}
static uint32_t TYE_RESOURCE_CALL decode(void* context, TyeResourceBytes bytes, uint32_t version,
                                         void** output, TyeResourceError* error) {
    struct Owner* owner = (struct Owner*)context;
    (void)error;
    *output = NULL;
    if (bytes.Size != 8 || !bytes.Data || version != 1) return 0;
    *output = malloc(8);
    if (!*output) return 0;
    memcpy(*output, bytes.Data, 8);
    log_event(owner, "O");
    return 1;
}
static uint32_t TYE_RESOURCE_CALL clone(void* context, const void* object, void** output, TyeResourceError* error) {
    return decode(context, (TyeResourceBytes){object, 8}, 1, output, error);
}
static uint32_t TYE_RESOURCE_CALL encode(void* context, const void* object,
                                         const TyeResourceByteSinkV1* sink, TyeResourceError* error) {
    (void)context;
    return sink->Write(sink->Context, (TyeResourceBytes){object, 8}, error);
}
static void TYE_RESOURCE_CALL destroy(void* context, void* object) {
    log_event((struct Owner*)context, "D");
    free(object);
}
static void TYE_RESOURCE_CALL release(void* context) {
    log_event((struct Owner*)context, "R");
    free(context);
}
#if defined(TYE_CATALOG_OLD_ENTRY)
EXPORT uint32_t TYE_RESOURCE_CALL TYE_GetResourceDataCatalogInterface(void) { return 0; }
#else
EXPORT uint32_t TYE_RESOURCE_CALL TYE_GetResourceCatalogV1(TyeResourceCatalogV1* output, TyeResourceError* error) {
    struct Owner* owner;
    TyeResourceCodecV1* codec;
    const char* mode = getenv("TYE_TEST_CATALOG_MODE");
    const char* log = getenv("TYE_TEST_CATALOG_LOG");
    if (!output || output->StructSize < sizeof(*output)) return 0;
    if (mode && strcmp(mode, "entry-error") == 0) {
        memset(error->Code, 'C', sizeof(error->Code));
        memset(error->Message, 'M', sizeof(error->Message));
        return 0;
    }
    if (mode && strcmp(mode, "hash") == 0) {
        memset(output, 0, sizeof(*output));
        output->StructSize = sizeof(*output);
        output->InterfaceVersion = TYE_RESOURCE_CATALOG_VERSION;
        output->ContractHash = TYE_RESOURCE_CATALOG_HASH ^ 1;
        return 1;
    }
    owner = (struct Owner*)calloc(1, sizeof(*owner));
    if (!owner) return 0;
    if (log) strncpy(owner->Log, log, sizeof(owner->Log) - 1);
    log_event(owner, "A");
    codec = &owner->Codec;
    codec->StructSize = sizeof(*codec);
    codec->RuntimeName = (TyeResourceString){"tye::real::SceneResource", sizeof("tye::real::SceneResource") - 1};
    codec->RuntimeType = hash(codec->RuntimeName.Data);
    codec->NativeSize = 8;
    codec->NativeAlignment = 4;
    codec->StableName = (TyeResourceString){"tye.real.ecs.scene_resource", sizeof("tye.real.ecs.scene_resource") - 1};
    codec->Encoding = (TyeResourceEncodingV1){sizeof(TyeResourceEncodingV1), 1, hash(codec->StableName.Data),
        hash("tye.real.ecs.scene_resource@1|SpawnCount:u32|SceneVersion:u32"), 1, 1,
        hash("tye.real.scene.serialization.v1"), 0};
    codec->Context = owner;
    codec->Decode = decode;
    codec->Clone = clone;
    codec->Encode = encode;
    codec->Destroy = destroy;
    *output = (TyeResourceCatalogV1){sizeof(*output), TYE_RESOURCE_CATALOG_VERSION, TYE_RESOURCE_CATALOG_HASH,
        {"tye.c.catalog", 13}, {"c-catalog-1", 11}, codec, 1, 0, owner, release};
    if (mode) {
        if (strcmp(mode, "manifest") == 0) output->BuildId = (TyeResourceString){"wrong", 5};
        if (strcmp(mode, "text") == 0) output->CatalogId.Size = UINT64_MAX;
        if (strcmp(mode, "entries") == 0) output->Entries = NULL;
        if (strcmp(mode, "codec-text") == 0) codec->RuntimeName.Size = UINT64_MAX;
        if (strcmp(mode, "codec-callback") == 0) codec->Destroy = NULL;
        if (strcmp(mode, "field") == 0) {
            owner->Field.Name = (TyeResourceString){NULL, 1};
            codec->Fields = &owner->Field;
            codec->FieldCount = 1;
        }
    }
    return 1;
}
#endif
