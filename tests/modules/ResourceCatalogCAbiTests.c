#include <ResourceManager/include/Interface/tye/resource/ResourceCatalogCApi.h>
#include <ResourceManager/include/Interface/tye/resource/ResourceCodecProviderCApi.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stddef.h>

#if UINTPTR_MAX == UINT64_MAX
_Static_assert(sizeof(TyeAbiResourceCodecRegistrationV1) == 240, "provider registration layout");
_Static_assert(offsetof(TyeAbiResourceCodecRegistrationV1, Codec) == 40, "provider codec offset");
_Static_assert(sizeof(TyeAbiResourceCodecProviderHostV1) == 48, "provider Host layout");
_Static_assert(TYE_ABI_RESOURCE_CODEC_PROVIDER_PREFIX_SIZE == 40, "provider prefix layout");
_Static_assert(sizeof(TyeResourceFieldV1) == 24, "field layout");
_Static_assert(sizeof(TyeResourceByteSinkV1) == 24, "sink layout");
_Static_assert(sizeof(TyeResourceCodecV1) == 168, "codec layout");
_Static_assert(offsetof(TyeResourceCodecV1, Encoding) == 64, "encoding offset");
_Static_assert(offsetof(TyeResourceCodecV1, Decode) == 136, "operation offset");
_Static_assert(sizeof(TyeResourceCatalogV1) == 80, "catalog layout");
_Static_assert(offsetof(TyeResourceCatalogV1, Release) == 72, "owner release offset");
#endif
#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#endif

struct Buffer { unsigned char Data[64]; uint64_t Size; int Reject; };
static uint32_t TYE_RESOURCE_CALL write_bytes(void* context, TyeResourceBytes bytes, TyeResourceError* error) {
    struct Buffer* buffer = (struct Buffer*)context;
    (void)error;
    if (buffer->Reject || bytes.Size > sizeof(buffer->Data) - buffer->Size) return 0;
    if (bytes.Size) memcpy(buffer->Data + buffer->Size, bytes.Data, (size_t)bytes.Size);
    buffer->Size += bytes.Size;
    return 1;
}
#define CHECK(condition) do { if (!(condition)) { fprintf(stderr, "C catalog check failed at line %d\n", __LINE__); return 1; } } while (0)

int main(int argc, char** argv) {
    int index;
    CHECK(argc == 3);
    for (index = 1; index < argc; ++index) {
        TyeGetResourceCatalogV1 entry = NULL;
        TyeResourceCatalogV1 catalog = {0};
        TyeResourceError error = {0};
        const TyeResourceCodecV1* codec;
        uint32_t values[3] = {7, 3, 0};
        void* object = NULL;
        void* copy = NULL;
        struct Buffer buffer = {{0}, 0, 0};
        TyeResourceByteSinkV1 sink = {sizeof(sink), 0, &buffer, write_bytes};
#if defined(_WIN32)
        HMODULE library = LoadLibraryA(argv[index]);
        FARPROC symbol;
        CHECK(library != NULL);
        symbol = GetProcAddress(library, TYE_RESOURCE_CATALOG_ENTRY);
#else
        void* library = dlopen(argv[index], RTLD_NOW | RTLD_LOCAL);
        void* symbol;
        CHECK(library != NULL);
        symbol = dlsym(library, TYE_RESOURCE_CATALOG_ENTRY);
#endif
        CHECK(symbol != NULL && sizeof(entry) == sizeof(symbol));
        memcpy(&entry, &symbol, sizeof(entry));
        catalog.StructSize = sizeof(catalog);
        CHECK(entry(&catalog, &error));
        CHECK(catalog.InterfaceVersion == TYE_RESOURCE_CATALOG_VERSION && catalog.ContractHash == TYE_RESOURCE_CATALOG_HASH);
        CHECK(catalog.EntryCount == 1 && catalog.Release != NULL);
        codec = &catalog.Entries[0];
        CHECK(codec->Encoding.SchemaVersion == (uint32_t)index);
        CHECK(codec->Decode(codec->Context, (TyeResourceBytes){values, 8}, codec->Encoding.SchemaVersion, &object, &error) && object != NULL);
        CHECK(codec->Clone(codec->Context, object, &copy, &error) && copy != NULL && copy != object);
        CHECK(codec->Encode(codec->Context, object, &sink, &error));
        CHECK(buffer.Size == 8 && memcmp(buffer.Data, values, 8) == 0);
        buffer.Size = 0;
        CHECK(codec->Encode(codec->Context, copy, &sink, &error));
        CHECK(buffer.Size == 8 && memcmp(buffer.Data, values, 8) == 0);
        buffer.Reject = 1;
        CHECK(!codec->Encode(codec->Context, object, &sink, &error));
        codec->Destroy(codec->Context, object);
        codec->Destroy(codec->Context, copy);
        object = values;
        CHECK(!codec->Decode(codec->Context, (TyeResourceBytes){values, 12}, codec->Encoding.SchemaVersion, &object, &error) && object == NULL);
        CHECK(!codec->Decode(codec->Context, (TyeResourceBytes){values, 3}, codec->Encoding.SchemaVersion, &object, &error) && object == NULL);
        CHECK(!codec->Decode(codec->Context, (TyeResourceBytes){NULL, 8}, codec->Encoding.SchemaVersion, &object, &error) && object == NULL);
        CHECK(!codec->Decode(codec->Context, (TyeResourceBytes){values, UINT64_MAX}, codec->Encoding.SchemaVersion, &object, &error) && object == NULL);
        catalog.Release(catalog.Context);
#if defined(_WIN32)
        CHECK(FreeLibrary(library));
#else
        CHECK(dlclose(library) == 0);
#endif
    }
    return 0;
}
