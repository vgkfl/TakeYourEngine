#include <ModuleManager/include/Support/tye/module/ModuleDeclarationIdentity.h>
#include <stdio.h>
#include <string.h>

#define CHECK(value) do { if (!(value)) { fprintf(stderr, "identity check failed at %d\n", __LINE__); return 1; } } while (0)
static TyeAbiStringView Text(const char* text) {
    TyeAbiStringView value = {text, (uint64_t)strlen(text)};
    return value;
}
static uint32_t Compute(const TyeRuntimeMetadataV2* metadata,
    const TyeModuleProtocolEntryV1* protocols, uint32_t count, uint64_t* output) {
    uint32_t scratch[5];
    return TyeComputeModuleDeclarationV2(metadata, protocols, count, NULL, scratch, sizeof(scratch), output);
}

int main(void) {
    TyeRuntimeMetadataV2 metadata = {0};
    TyeModuleProtocolEntryV1 protocols[5] = {{0}};
    TyeAbiDependencyDescriptor dependencies[3] = {{0}};
    TyeAbiStringView services[4];
    TyeAbiHostPortRequirementDescriptor ports[4] = {{0}};
    TyeAbiDataTypeDescriptor types[2] = {{0}};
    TyeAbiFieldDescriptor fields[2] = {{0}};
    TyeAbiStringView required[3], optional[2];
    uint64_t golden = 0, value = 0;
    const uint64_t keys[5] = {UINT64_MAX, 7, 0, 99, 2};
    uint32_t i;
    {
        TyeModuleProtocolEntryV1 input[33] = {{0}};
        uint32_t indices[33], count, j;
        for (count = 0; count <= 33; ++count) {
            for (j = 0; j < count; ++j) input[j].InterfaceId = count - j;
            CHECK(TyeDeclarationSort(input, count, indices, &TyeDeclarationCompareTyeModuleProtocolEntryV1));
            for (j = 0; j < count; ++j) CHECK(indices[j] == count - j - 1 && input[j].InterfaceId == count - j);
        }
    }
    metadata.StructSize = sizeof(metadata);
    metadata.InterfaceVersion = TYE_MODULE_METADATA_VERSION; metadata.ContractHash = TYE_RUNTIME_METADATA_HASH;
    metadata.PackageRevision = 7;
    metadata.ModuleId = Text("test.identity"); metadata.DisplayName = Text("Identity");
    metadata.Version = Text("1.0.0");
    for (i = 0; i < 5; ++i) {
        protocols[i].StructSize = sizeof(protocols[i]);
        protocols[i].InterfaceId = keys[i]; protocols[i].ContractHash = keys[i] ^ 37;
    }
    dependencies[0].ModuleId = Text("z"); dependencies[1].ModuleId = Text("ab");
    dependencies[2].ModuleId = Text("a");
    for (i = 0; i < 3; ++i) {
        dependencies[i].StructSize = sizeof(dependencies[i]);
        dependencies[i].MinInclusive = Text("1.0.0"); dependencies[i].MaxExclusive = Text("2.0.0");
    }
    services[0] = Text("z"); services[1] = Text("aa"); services[2] = Text(""); services[3] = Text("a");
    for (i = 0; i < 4; ++i) { ports[i].StructSize = sizeof(ports[i]); ports[i].Name = Text("port"); }
    ports[0].ConsumerObject = 2; ports[0].Port = 1; ports[0].Scope = 0;
    ports[1].ConsumerObject = 1; ports[1].Port = 2; ports[1].Scope = 2;
    ports[2].ConsumerObject = 1; ports[2].Port = 2; ports[2].Scope = 1;
    ports[3].ConsumerObject = 1; ports[3].Port = 1; ports[3].Scope = 2;
    fields[0].StructSize = sizeof(fields[0]); fields[0].Name = Text("left"); fields[0].Offset = 0;
    fields[1].StructSize = sizeof(fields[1]); fields[1].Name = Text("right"); fields[1].Offset = 4;
    types[0].StructSize = sizeof(types[0]); types[0].Type = 9; types[0].Name = Text("payload");
    types[0].Fields = fields; types[0].FieldCount = 2;
    types[1].StructSize = sizeof(types[1]); types[1].Type = 3; types[1].Name = Text("empty");
    required[0] = Text("z"); required[1] = Text("b"); required[2] = Text("a");
    optional[0] = Text("ab"); optional[1] = Text("a");
    metadata.Dependencies = dependencies; metadata.DependencyCount = 3;
    metadata.HostServices = services; metadata.HostServiceCount = 4;
    metadata.RequiredHostPorts = ports; metadata.RequiredHostPortCount = 4;
    metadata.DataTypes = types; metadata.DataTypeCount = 2;
    metadata.AsyncPresent = 1;
    metadata.Async.RequiredFeatures = required; metadata.Async.RequiredFeatureCount = 3;
    metadata.Async.OptionalFeatures = optional; metadata.Async.OptionalFeatureCount = 2;
    CHECK(Compute(&metadata, protocols, 5, &golden));
    printf("canonical golden=%llu\n", (unsigned long long)golden);
    /* V1 golden in 3516074 was 13733187343157909048. V2 changes the
     * metadata size/version/hash inputs and appends the request directory. */
    CHECK(golden == UINT64_C(10912361357560434009));
    {
        uint32_t scratch[5] = {91, 92, 93, 94, 95};
        const uint32_t before[5] = {91, 92, 93, 94, 95};
        size_t bytes = 0;
        CHECK(TyeModuleDeclarationScratchBytesV2(&metadata, 5, &bytes) && bytes == sizeof(scratch));
        value = 123;
        CHECK(!TyeComputeModuleDeclarationV2(&metadata, protocols, 5, NULL, scratch, bytes - 1, &value));
        CHECK(value == 123 && !memcmp(before, scratch, sizeof(scratch)));
        CHECK(!TyeComputeModuleDeclarationV2(&metadata, protocols, 5, NULL, NULL, bytes, &value) && value == 123);
    }
    {
        TyeModuleProtocolEntryV1 beforeProtocols[5];
        TyeAbiDependencyDescriptor beforeDependencies[3];
        TyeAbiHostPortRequirementDescriptor beforePorts[4];
        TyeRuntimeMetadataV2 beforeMetadata;
        TyeAbiStringView beforeServices[4], beforeRequired[3], beforeOptional[2];
        TyeAbiDataTypeDescriptor beforeTypes[2];
        TyeAbiFieldDescriptor beforeFields[2];
        memcpy(&beforeMetadata, &metadata, sizeof(metadata));
        memcpy(beforeServices, services, sizeof(services));
        memcpy(beforeRequired, required, sizeof(required));
        memcpy(beforeOptional, optional, sizeof(optional));
        memcpy(beforeTypes, types, sizeof(types));
        memcpy(beforeFields, fields, sizeof(fields));
        memcpy(beforeProtocols, protocols, sizeof(protocols));
        memcpy(beforeDependencies, dependencies, sizeof(dependencies));
        memcpy(beforePorts, ports, sizeof(ports));
        CHECK(Compute(&metadata, protocols, 5, &value) && value == golden);
        CHECK(!memcmp(beforeProtocols, protocols, sizeof(protocols)) &&
            !memcmp(beforeDependencies, dependencies, sizeof(dependencies)) &&
            !memcmp(beforePorts, ports, sizeof(ports)) &&
            !memcmp(&beforeMetadata, &metadata, sizeof(metadata)) &&
            !memcmp(beforeServices, services, sizeof(services)) &&
            !memcmp(beforeRequired, required, sizeof(required)) &&
            !memcmp(beforeOptional, optional, sizeof(optional)) &&
            !memcmp(beforeTypes, types, sizeof(types)) &&
            !memcmp(beforeFields, fields, sizeof(fields)));
    }
#define SWAP(TYPE, ARRAY, A, B) do { TYPE saved = ARRAY[A]; ARRAY[A] = ARRAY[B]; ARRAY[B] = saved; } while (0)
    SWAP(TyeModuleProtocolEntryV1, protocols, 0, 4);
    SWAP(TyeAbiDependencyDescriptor, dependencies, 0, 2);
    SWAP(TyeAbiStringView, services, 0, 3);
    SWAP(TyeAbiHostPortRequirementDescriptor, ports, 0, 3);
    SWAP(TyeAbiDataTypeDescriptor, types, 0, 1);
    SWAP(TyeAbiStringView, required, 0, 2);
    SWAP(TyeAbiStringView, optional, 0, 1);
    CHECK(Compute(&metadata, protocols, 5, &value) && value == golden);
    SWAP(TyeAbiFieldDescriptor, fields, 0, 1);
    CHECK(Compute(&metadata, protocols, 5, &value) && value != golden);
    SWAP(TyeAbiFieldDescriptor, fields, 0, 1);
#define DUPLICATE(TYPE, ARRAY) do { TYPE saved = ARRAY[1]; ARRAY[1] = ARRAY[0]; value = 123; \
    CHECK(!Compute(&metadata, protocols, 5, &value) && value == 123); ARRAY[1] = saved; } while (0)
    DUPLICATE(TyeModuleProtocolEntryV1, protocols);
    DUPLICATE(TyeAbiDependencyDescriptor, dependencies);
    DUPLICATE(TyeAbiStringView, services);
    DUPLICATE(TyeAbiHostPortRequirementDescriptor, ports);
    DUPLICATE(TyeAbiStringView, required);
    DUPLICATE(TyeAbiStringView, optional);
    CHECK(Compute(&metadata, protocols, 5, &value) && value == golden);
    {
        uint64_t occurrenceHash, reorderedHash, optionalHash;
        TyeAbiStringView saved = required[0];
        required[0] = Text("trigger-occurrence");
        CHECK(Compute(&metadata, protocols, 5, &occurrenceHash) && occurrenceHash != golden);
        SWAP(TyeAbiStringView, required, 0, 2);
        CHECK(Compute(&metadata, protocols, 5, &reorderedHash) && reorderedHash == occurrenceHash);
        SWAP(TyeAbiStringView, required, 0, 2);
        required[0] = saved;
        saved = optional[0]; optional[0] = Text("trigger-occurrence");
        CHECK(Compute(&metadata, protocols, 5, &optionalHash) && optionalHash != golden && optionalHash != occurrenceHash);
        SWAP(TyeAbiStringView, optional, 0, 1);
        CHECK(Compute(&metadata, protocols, 5, &reorderedHash) && reorderedHash == optionalHash);
        SWAP(TyeAbiStringView, optional, 0, 1);
        optional[0] = saved;
        CHECK(Compute(&metadata, protocols, 5, &value) && value == golden);
    }
    {
        TyeHostRequestV1 requests[2] = {
            {sizeof(TyeHostRequestV1), 1, TYE_HOST_REQUEST_HASH, {0}, TYE_PROTOCOL_OPTIONAL, 901, 17, 19, 2, 48, 902, 0},
            {sizeof(TyeHostRequestV1), 1, TYE_HOST_REQUEST_HASH, {0}, TYE_PROTOCOL_OPTIONAL, 903, 17, 19, 2, 48, 902, 0}
        };
        uint64_t baseline;
        requests[0].Feature = requests[1].Feature = Text("future-unknown");
        metadata.HostRequests = requests; metadata.HostRequestCount = 2;
        CHECK(Compute(&metadata, protocols, 5, &baseline) && baseline != golden);
        /* Independently serialized fixed LP64 vector, including all tuple fields. */
        CHECK(baseline == UINT64_C(18091664521503415277));
        CHECK(TyeComputeModulePlanInputV2(baseline) == UINT64_C(4446028686655178507));
        SWAP(TyeHostRequestV1, requests, 0, 1);
        CHECK(Compute(&metadata, protocols, 5, &value) && value == baseline);
#define CHANGE_REQUEST(FIELD) do { requests[0].FIELD++; \
    CHECK(Compute(&metadata, protocols, 5, &value) && value != baseline); requests[0].FIELD--; } while (0)
        CHANGE_REQUEST(Scope); CHANGE_REQUEST(InterfaceId); CHANGE_REQUEST(ContractHash);
        CHANGE_REQUEST(InterfaceVersion); CHANGE_REQUEST(MinimumPrefixSize); CHANGE_REQUEST(Lifetime);
#undef CHANGE_REQUEST
        { TyeHostRequestV1 saved = requests[1]; requests[1] = requests[0]; value = 123;
          CHECK(!Compute(&metadata, protocols, 5, &value) && value == 123); requests[1] = saved; }
        requests[0].Reserved = 1; value = 123;
        CHECK(!Compute(&metadata, protocols, 5, &value) && value == 123); requests[0].Reserved = 0;
        metadata.HostRequests = NULL;
        CHECK(!Compute(&metadata, protocols, 5, &value) && value == 123);
        metadata.HostRequestCount = 0;
        CHECK(Compute(&metadata, protocols, 5, &value) && value == golden);
    }
    return 0;
}
