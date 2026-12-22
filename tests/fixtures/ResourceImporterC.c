#include <ResourceManager/include/Interface/tye/resource/ResourceImporterCApi.h>
#include <stdio.h>
#include <inttypes.h>
#include <string.h>
#include <stdlib.h>
#include <stddef.h>

#if defined(_WIN32)
#define EXPORT __declspec(dllexport)
#else
#define EXPORT __attribute__((visibility("default")))
#endif

#ifndef TYE_IMPORTER_FIXTURE_KIND
#define TYE_IMPORTER_FIXTURE_KIND 0
#endif

static uint64_t type_id(const char* text) {
    uint64_t hash = UINT64_C(1469598103934665603);
    while (*text) { hash ^= (unsigned char)*text++; hash *= UINT64_C(1099511628211); }
    return hash;
}

static uint32_t import_scene(void* context, const TyeResourceImportRequestV1* request,
                             const TyeResourceImportSinkV1* sink, TyeResourceError* error) {
    char source[64] = {0};
    uint32_t values[2] = {5, 2};
    TyeResourceEncodedOutputV1 output = {0};
    uint32_t result;
    (void)context;
    if (!request || request->StructSize < sizeof(*request) ||
        request->InterfaceVersion != TYE_RESOURCE_IMPORTER_VERSION ||
        !sink || sink->StructSize < sizeof(*sink) ||
        !sink->GetEncoding || !sink->AddEncoded ||
        !request->SourceContents.Data || request->SourceContents.Size >= sizeof(source)) return 0;
    memcpy(source, request->SourceContents.Data, (size_t)request->SourceContents.Size);
    if (strcmp(source, "!error-full") == 0) {
        memset(error->Code, 'C', sizeof(error->Code));
        memset(error->Message, 'M', sizeof(error->Message));
        return 0;
    }
    output.StructSize = sizeof(output);
    output.Name.Data = "Main";
    output.Name.Size = 4;
    output.Encoding.StructSize = sizeof(output.Encoding);
    if (!sink->GetEncoding(sink->Context, type_id("tye.real.ecs.scene_resource"), &output.Encoding, error)) return 0;
    /* The author verifies its supported byte encoding, rather than accepting
       arbitrary metadata as authority to serialize an unknown type. */
    if (output.Encoding.SchemaVersion != 1 || output.Encoding.SerializationVersion != 1 ||
        output.Encoding.Portability != 1 ||
        output.Encoding.SerializationHash != type_id("tye.real.scene.serialization.v1") ||
        output.Encoding.SchemaLayoutHash != type_id("tye.real.ecs.scene_resource@1|SpawnCount:u32|SceneVersion:u32")) return 0;
    if (sscanf(source, "%" SCNu32 ":%" SCNu32, &values[0], &values[1]) != 2 && source[0] != '!') return 0;
    output.Bytes.Data = values;
    output.Bytes.Size = sizeof(values);
    if (strcmp(source, "!bad-layout") == 0) output.Encoding.SchemaLayoutHash ^= 1;
    if (strcmp(source, "!bad-size") == 0) output.StructSize = 0;
    if (strcmp(source, "!bad-range") == 0) output.Bytes.Size = UINT64_MAX;
    if (strcmp(source, "!name-max") == 0) output.Name.Size = UINT64_MAX;
    if (strcmp(source, "!name-null") == 0) output.Name.Data = NULL;
    if (strcmp(source, "!name-overflow") == 0) output.Name.Data = (const char*)(UINTPTR_MAX - 1);
    if (strcmp(source, "!partial-name") == 0) {
        (void)sink->AddEncoded(sink->Context, &output, error);
        output.Name.Size = UINT64_MAX;
        (void)sink->AddEncoded(sink->Context, &output, error);
        return 1;
    }
    result = sink->AddEncoded(sink->Context, &output, error);
    if (strcmp(source, "!partial-ignore") == 0) {
        output.Encoding.SchemaLayoutHash ^= 1;
        (void)sink->AddEncoded(sink->Context, &output, error);
        return 1; /* Host must retain the sink's failure, even when ignored. */
    }
    return result;
}

struct Owner { char Log[1024]; };
static void log_owner(const struct Owner* owner, const char* event) {
    FILE* file;
    if (!owner || !owner->Log[0]) return;
    file = fopen(owner->Log, "a");
    if (file) { fputs(event, file); fclose(file); }
}
static void release_importer(void* context) {
    struct Owner* owner = (struct Owner*)context;
    log_owner(owner, "R");
    free(owner);
}

#if TYE_IMPORTER_FIXTURE_KIND == 2
EXPORT uint32_t TYE_RESOURCE_CALL TYE_GetResourceImporterInterface(void) { return 0; }
#else
EXPORT uint32_t TYE_RESOURCE_CALL TYE_GetResourceImporterV1(TyeResourceImporterV1* output,
                                                          TyeResourceError* error) {
    static TyeResourceString extensions[] = {{".scene", 6}};
    const char* bad = getenv("TYE_TEST_IMPORTER_BAD_TEXT");
    TyeResourceImporterV1 result = {0};
    (void)error;
    if (!output || output->StructSize < sizeof(*output)) return 0;
    if (bad && strcmp(bad, "entry-error") == 0) {
        memset(error->Code, 'C', sizeof(error->Code));
        memset(error->Message, 'M', sizeof(error->Message));
        return 0;
    }
    extensions[0].Data = ".scene";
    extensions[0].Size = 6;
    result.StructSize = sizeof(result);
    result.InterfaceVersion = TYE_RESOURCE_IMPORTER_VERSION;
    result.ContractHash = TYE_RESOURCE_IMPORTER_HASH;
#if TYE_IMPORTER_FIXTURE_KIND == 1
    result.ContractHash ^= 1;
#endif
    result.ModuleId.Data = "tye.pure.scene";
    result.ModuleId.Size = sizeof("tye.pure.scene") - 1;
    result.BuildId.Data = "pure-scene-1";
    result.BuildId.Size = sizeof("pure-scene-1") - 1;
    result.Version.Data = "1.0.0";
    result.Version.Size = 5;
    result.Extensions = extensions;
    result.ExtensionCount = 1;
    result.Import = import_scene;
    result.Release = release_importer;
#if TYE_IMPORTER_FIXTURE_KIND == 0
    {
        struct Owner* owner = (struct Owner*)calloc(1, sizeof(struct Owner));
        const char* log = getenv("TYE_TEST_IMPORTER_OWNER_LOG");
        if (!owner) return 0;
        if (log) { strncpy(owner->Log, log, sizeof(owner->Log) - 1); }
        log_owner(owner, "A");
        result.Context = owner;
    }
#elif TYE_IMPORTER_FIXTURE_KIND == 3
    result.StructSize = (uint32_t)offsetof(TyeResourceImporterV1, Import);
#endif
    if (bad) {
        if (strcmp(bad, "module-max") == 0) result.ModuleId.Size = UINT64_MAX;
        if (strcmp(bad, "build-null") == 0) result.BuildId.Data = NULL;
        if (strcmp(bad, "version-overflow") == 0) result.Version.Data = (const char*)(UINTPTR_MAX - 1);
        if (strcmp(bad, "extensions-null") == 0) result.Extensions = NULL;
        if (strcmp(bad, "extensions-overflow") == 0) result.Extensions = (const TyeResourceString*)(UINTPTR_MAX - 15);
        if (strcmp(bad, "extension-max") == 0) extensions[0].Size = UINT64_MAX;
        if (strcmp(bad, "extension-null") == 0) extensions[0].Data = NULL;
    }
    *output = result;
    return 1;
}
#endif
