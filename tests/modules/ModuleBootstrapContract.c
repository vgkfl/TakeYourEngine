#include <ModuleManager/include/Interface/tye/module/ModuleProtocolCApi.h>
#include <string.h>

_Static_assert(sizeof(TyeModuleBootstrapV1) == 64, "bootstrap size");
_Static_assert(_Alignof(TyeModuleBootstrapV1) == 8, "bootstrap alignment");
_Static_assert(offsetof(TyeModuleBootstrapV1, RootVersion) == 40, "root version");
_Static_assert(offsetof(TyeModuleBootstrapV1, RootContractHash) == 48, "root hash");
_Static_assert(offsetof(TyeModuleBootstrapV1, QueryHostProtocol) == 56, "query");
_Static_assert(sizeof(TyeModuleRootV15) == 72, "root size");
_Static_assert(sizeof(TyePlanBindInstanceV1)==56, "binding instance size");
_Static_assert(offsetof(TyePlanBindInstanceV1,Acquire)==40, "binding acquire offset");
_Static_assert(offsetof(TyePlanBindInstanceV1,Release)==48, "binding release offset");
_Static_assert(sizeof(TyePlanBindInstancesViewV1)==32, "binding instances view size");
_Static_assert(offsetof(TyeModuleRootV15, Protocols) == 56, "directory");
_Static_assert(sizeof(TyeModuleProtocolEntryV1) == 56, "entry size");
_Static_assert(offsetof(TyeModuleProtocolEntryV1, Table) == 48, "table");
_Static_assert(sizeof(TyeAsyncRequirementsV1) == 80, "async requirements");
_Static_assert(sizeof(TyeObjectLifecycleV2) == 120, "lifecycle without plan accessor");
_Static_assert(sizeof(TyeObjectDescriptorV2) == 216, "object descriptor");
_Static_assert(offsetof(TyeObjectDescriptorV2, PlanRole) == 72, "explicit object role");
_Static_assert(sizeof(TyeLauncherDescriptorV2) == 232, "launcher descriptor");
_Static_assert(offsetof(TyeLauncherDescriptorV2, PlanRole) == 84, "explicit launcher role");
_Static_assert(sizeof(TyeMetadataProtocolV2) == 48, "metadata protocol");
_Static_assert(sizeof(TyeRuntimeMetadataV2) == 496, "metadata record");
_Static_assert(sizeof(TyeHostRequestV1) == 72 && _Alignof(TyeHostRequestV1) == 8, "request layout");
_Static_assert(offsetof(TyeHostRequestV1, Feature) == 16, "request feature");
_Static_assert(offsetof(TyeHostRequestV1, Flags) == 32, "request flags");
_Static_assert(offsetof(TyeHostRequestV1, Scope) == 36, "request scope");
_Static_assert(offsetof(TyeHostRequestV1, InterfaceId) == 40, "request id");
_Static_assert(offsetof(TyeHostRequestV1, ContractHash) == 48, "request hash");
_Static_assert(offsetof(TyeHostRequestV1, InterfaceVersion) == 56, "request version");
_Static_assert(offsetof(TyeHostRequestV1, MinimumPrefixSize) == 60, "request prefix");
_Static_assert(offsetof(TyeHostRequestV1, Lifetime) == 64, "request lifetime");
_Static_assert(offsetof(TyeHostRequestV1, Reserved) == 68, "request reserved");
_Static_assert(offsetof(TyeRuntimeMetadataV2, HostRequests) == 480, "metadata requests");
_Static_assert(offsetof(TyeRuntimeMetadataV2, HostRequestCount) == 488, "metadata count");
_Static_assert(offsetof(TyeRuntimeMetadataV2, ReservedHostRequests) == 492, "metadata reserved");
_Static_assert(offsetof(TyeRuntimeMetadataV2, AsyncPresent) == 232, "async presence");
_Static_assert(offsetof(TyeRuntimeMetadataV2, PackageRevision) == 416, "top-level identity");
_Static_assert(sizeof(TyePlanDeclarationV1) == 56, "plan declaration");
_Static_assert(sizeof(TyeObjectPlanSourceV1) == 56, "plan source");
_Static_assert(sizeof(TyeObjectPlanProtocolV1) == 56, "plan protocol");
_Static_assert(sizeof(TyePlanViewV1) == 112, "plan view");
_Static_assert(sizeof(TyePlanDependencyV1) == 56, "plan dependency");
_Static_assert(sizeof(TyePlanExportV1) == 64, "plan export");
_Static_assert(sizeof(TyePlanHostV1) == 56, "plan host");
_Static_assert(sizeof(TyePlanCommandV2) == 104, "plan command");
_Static_assert(sizeof(TyePlanPointV1) == 72, "plan point");
_Static_assert(sizeof(TyePlanTargetV1) == 40, "plan target");
_Static_assert(sizeof(TyePlanTriggerV1) == 80, "plan trigger");

static uint32_t effects;

static uint32_t TYE_ABI_CALL Snapshot(void* context, uint32_t version,
    uint64_t hash, TyePlanViewV1* output, uint32_t bytes, TyeAbiModuleError* error) {
    (void)context; (void)error;
    if (!output || version != 1 || hash != TYE_PLAN_VIEW_HASH ||
        bytes < sizeof(*output)) return 0;
    memset(output, 0, sizeof(*output));
    output->StructSize = sizeof(*output);
    output->InterfaceVersion = 1;
    output->ContractHash = TYE_PLAN_VIEW_HASH;
    output->Revision = 1;
    return 1;
}
static void TYE_ABI_CALL ReleaseSnapshot(void* context, const TyePlanViewV1* view) {
    (void)context; (void)view;
}
static int CheckPlanPrefix(void) {
    struct { TyeObjectPlanSourceV1 Source; unsigned char Tail[16]; } output;
    struct { TyePlanViewV1 View; unsigned char Tail[16]; } snapshot;
    TyeAbiHostExtensionRequest request = {
        sizeof(request), 1, sizeof(output.Source), TYE_ABI_HOST_SCOPE_OBJECT,
        TYE_MODULE_PLAN_SOURCE_ID, TYE_MODULE_PLAN_SOURCE_HASH, {0, 0}};
    TyeObjectPlanSourceV1 source = {
        {sizeof(source), 1, TYE_MODULE_PLAN_SOURCE_ID, TYE_MODULE_PLAN_SOURCE_HASH,
         TYE_ABI_HOST_SCOPE_OBJECT, TYE_PROTOCOL_LIFETIME_OBJECT, NULL},
        &Snapshot, &ReleaseSnapshot};
    memset(&output, 0x5a, sizeof(output));
    memset(&snapshot, 0x5a, sizeof(snapshot));
    if (!TyeValidatePlanSourceRequestV1(&request, &output, sizeof(output))) return 20;
    memcpy(&output.Source, &source, sizeof(source));
    if (!TyeValidateObjectPlanSourceV1(&output.Source)) return 21;
    for (unsigned i = 0; i < sizeof(output.Tail); ++i)
        if (output.Tail[i] != 0x5a) return 22;
    if (!source.Snapshot(NULL, 1, TYE_PLAN_VIEW_HASH, &snapshot.View,
                         sizeof(snapshot), NULL)) return 23;
    for (unsigned i = 0; i < sizeof(snapshot.Tail); ++i)
        if (snapshot.Tail[i] != 0x5a) return 24;
    if (TyeValidatePlanSourceRequestV1(&request, &output, sizeof(source) - 1)) return 25;
    request.MinimumStructSize--;
    if (TyeValidatePlanSourceRequestV1(&request, &output, sizeof(output))) return 26;
    source.ReleaseSnapshot = NULL;
    if (TyeValidateObjectPlanSourceV1(&source)) return 27;
    return 0;
}

static int CheckDirectory(void) {
    TyeRuntimeMetadataV2 descriptor = {0};
    TyeMetadataProtocolV2 metadata = {
        {sizeof(metadata), TYE_MODULE_METADATA_VERSION, TYE_MODULE_METADATA_ID, TYE_MODULE_METADATA_HASH,
         TYE_ABI_HOST_SCOPE_MODULE_LOAD, TYE_PROTOCOL_LIFETIME_GENERATION, NULL},
        &descriptor};
    /* Valid storage, deliberately not a supported table: optional selection
     * must not interpret these bytes even for a familiar InterfaceId. */
    TyeHostTableHeaderV1 unused = {0};
    TyeModuleProtocolEntryV1 entries[2] = {
        {sizeof(entries[0]), TYE_PROTOCOL_REQUIRED,
         TYE_MODULE_METADATA_ID, TYE_MODULE_METADATA_HASH, TYE_MODULE_METADATA_VERSION,
         sizeof(metadata), sizeof(metadata), TYE_ABI_HOST_SCOPE_MODULE_LOAD,
         TYE_PROTOCOL_LIFETIME_GENERATION, 0, &metadata},
        {sizeof(entries[0]), TYE_PROTOCOL_OPTIONAL,
         TYE_MODULE_PLAN_ID, 123, 2, sizeof(unused), sizeof(unused),
         TYE_ABI_HOST_SCOPE_OBJECT, TYE_PROTOCOL_LIFETIME_GENERATION, 0, &unused}};
    TyeModuleRootV15 root = {0};
    TyeModuleProtocolSelectionV1 selected = {0};
    root.StructSize = sizeof(root);
    root.AbiVersion = TYE_MODULE_ROOT_VERSION;
    root.ContractHash = TYE_MODULE_ROOT_HASH;
    root.Protocols = entries;
    root.ProtocolCount = 2;
    if (!TyeSelectModuleProtocolsV1(&root, 2, &selected) ||
        selected.Metadata != &metadata || selected.Plan) return 10;
    if (TyeSelectModuleProtocolsV1(&root, 1, &selected)) return 11;
    entries[1].Flags = TYE_PROTOCOL_REQUIRED;
    if (TyeSelectModuleProtocolsV1(&root, 2, &selected)) return 12;
    entries[1].Flags = TYE_PROTOCOL_OPTIONAL;
    entries[1].InterfaceId = TYE_MODULE_METADATA_ID;
    if (TyeSelectModuleProtocolsV1(&root, 2, &selected)) return 13;
    entries[1].InterfaceId = TYE_MODULE_PLAN_ID;
    entries[1].Reserved = 1;
    if (TyeSelectModuleProtocolsV1(&root, 2, &selected)) return 14;
    entries[1].Reserved = 0;
    entries[0].Flags = TYE_PROTOCOL_OPTIONAL;
    if (TyeSelectModuleProtocolsV1(&root, 2, &selected)) return 15;
    entries[0].Flags = TYE_PROTOCOL_REQUIRED;
    root.Flags = 1;
    if (TyeSelectModuleProtocolsV1(&root, 2, &selected)) return 16;
    return 0;
}
static uint32_t TYE_ABI_CALL Query(void* c, const TyeAbiHostExtensionRequest* r,
    void* o, uint32_t n, TyeAbiModuleError* e) {
    (void)c; (void)r; (void)o; (void)n; (void)e;
    ++effects;
    return 0;
}

/* A bounded pure-C producer; preflight is shared with production exports. */
static uint32_t TYE_ABI_CALL Produce(const TyeModuleBootstrapV1* host,
    TyeModuleRootV15* root, uint32_t capacity, TyeAbiModuleError* error) {
    (void)error;
    if (!TyeValidateModuleBootstrapV1(host, root, capacity)) return 0;
    ++effects; /* stand-in for allocating an instance or registering a codec */
    memset(root, 0, sizeof(*root));
    root->StructSize = sizeof(*root);
    root->AbiVersion = TYE_MODULE_ROOT_VERSION;
    root->ContractHash = TYE_MODULE_ROOT_HASH;
    return 1;
}

int CheckModuleBootstrapC(void) {
    struct { TyeModuleRootV15 Root; unsigned char Tail[32]; } output;
    TyeModuleBootstrapV1 host = {
        {sizeof(host), 1, TYE_MODULE_BOOTSTRAP_ID, TYE_MODULE_BOOTSTRAP_HASH,
         TYE_ABI_HOST_SCOPE_MODULE_LOAD, TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK, &effects},
        TYE_MODULE_ROOT_VERSION, sizeof(TyeModuleRootV15), TYE_MODULE_ROOT_HASH, &Query};
    TyeModuleBootstrapFunctionV1 call = &Produce;
    if (TyeProtocolContractHash(TYE_BOOTSTRAP_SPEC) != TYE_MODULE_BOOTSTRAP_HASH ||
        TyeProtocolContractHash(TYE_ROOT_SPEC) != TYE_MODULE_ROOT_HASH) return 1;
    for (unsigned i = 0; i != 6; ++i) {
        TyeModuleBootstrapV1 invalid = host;
        uint32_t capacity = sizeof(output);
        memset(&output, 0x5a, sizeof(output));
        if (i == 0) ++invalid.RootVersion;
        if (i == 1) ++invalid.RootContractHash;
        if (i == 2) --invalid.RootStructSize;
        if (i == 3) ++invalid.Header.ContractHash;
        if (i == 4) capacity = sizeof(output.Root) - 1;
        if (i == 5) invalid.QueryHostProtocol = NULL;
        if (call(&invalid, &output.Root, capacity, NULL) || effects) return 2;
        for (unsigned j = 0; j != sizeof(output); ++j)
            if (((unsigned char*)&output)[j] != 0x5a) return 3;
    }
    if (!call(&host, &output.Root, sizeof(output), NULL) || effects != 1) return 4;
    for (unsigned j = 0; j != sizeof(output.Tail); ++j)
        if (output.Tail[j] != 0x5a) return 5;
    {
        const int directory = CheckDirectory();
        return directory ? directory : CheckPlanPrefix();
    }
}
