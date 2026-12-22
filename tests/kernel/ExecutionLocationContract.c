#include "../fixtures/ExecutionLocationLayout.h"
#include <string.h>
#include <stdio.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "location contract line %d: %s\n", __LINE__, #x); return 1; } } while (0)

static unsigned callbacks;
static TyeAbiCommandResult TYE_ABI_CALL CommandRun(void* context,
    const TyeAbiCommandRunHostApi* host) {
    TyeAbiCommandResult result = {0};
    (void)context; (void)host; ++callbacks;
    return result;
}
static uint32_t TYE_ABI_CALL GetSource(void* ctx, uint32_t kind, uint64_t type,
    void* object, const TyeAbiHostExtensionRequest* request, void* output,
    uint32_t capacity, TyeAbiModuleError* error) {
    (void)ctx; (void)kind; (void)type; (void)object; (void)request;
    (void)output; (void)capacity; (void)error;
    ++callbacks;
    return 0;
}
static uint32_t TYE_ABI_CALL Snapshot(void* ctx, uint32_t version, uint64_t hash,
    TyeLocationPlanViewV1* output, uint32_t capacity, TyeAbiModuleError* error) {
    TyeLocationPlanViewV1 view = {0};
    (void)ctx; (void)error;
    if (!output || version != 1 || hash != TYE_LOCATION_PLAN_VIEW_HASH ||
        capacity < sizeof(view)) return 0;
    view.StructSize = sizeof(view); view.InterfaceVersion = 1;
    view.ContractHash = TYE_LOCATION_PLAN_VIEW_HASH; view.Revision = 1;
    memcpy(output, &view, sizeof(view));
    return 1;
}
static void TYE_ABI_CALL Release(void* ctx, const TyeLocationPlanViewV1* view) {
    (void)ctx; (void)view;
}
/* Contract-only callback signatures, never registered or runtime-granted. */
static uint32_t TYE_ABI_CALL Wake(void* ctx, TyeAbiModuleError* error) {
    (void)ctx; (void)error; return 0;
}
static uint32_t TYE_ABI_CALL Events(void* ctx, uint32_t count, uint64_t deadline,
    uint32_t* serviced, TyeAbiModuleError* error) {
    (void)ctx; (void)count; (void)deadline; (void)serviced; (void)error; return 0;
}
static uint32_t TYE_ABI_CALL Probe(void* ctx, uint64_t nonce, uint64_t deadline,
    uint64_t* echo, TyeAbiModuleError* error) {
    (void)ctx; (void)nonce; (void)deadline; (void)echo; (void)error; return 0;
}
static uint32_t TYE_ABI_CALL Exited(void* ctx, uint32_t* exited, TyeAbiModuleError* error) {
    (void)ctx; (void)exited; (void)error; return 0;
}
static void TYE_ABI_CALL ServiceRelease(void* ctx) { (void)ctx; }
int CheckExecutionLocationC(void) {
    {
        TyeLocationPlanCommandV2 command = {0};
        command.StructSize = sizeof(command); command.Version = TYE_LOCATION_PLAN_COMMAND_VERSION;
        command.ContractHash = TYE_LOCATION_PLAN_COMMAND_HASH;
        command.Identity.Host = 7; command.Identity.Slot = 0; command.Identity.Generation = 1;
        command.PlacementKind = TYE_LOCATION_ANY_WORKER; command.Run = &CommandRun;
        CHECK(TyeValidateLocationPlanCommandV2(&command));
        command.Identity.Host = 0;
        CHECK(!TyeValidateLocationPlanCommandV2(&command));
        command.Identity.Host = 7; command.Identity.Slot = TYE_ABI_INVALID_INDEX;
        CHECK(!TyeValidateLocationPlanCommandV2(&command));
        command.Identity.Slot = 0; command.Identity.Generation = 0;
        CHECK(!TyeValidateLocationPlanCommandV2(&command));
        command.Identity.Generation = 1;
        CHECK(TyeValidateLocationPlanCommandV2(&command));
        CHECK(callbacks == 0);
    }
    TyeLocationSourceDeclarationV1 declaration = {
        sizeof(declaration), 1, TYE_LOCATION_SOURCE_DECLARATION_HASH,
        TYE_LOCATION_PLAN_SOURCE_ID, TYE_LOCATION_PLAN_SOURCE_HASH,
        1, sizeof(TyeLocationPlanSourceV1), TYE_LOCATION_PLAN_VIEW_HASH,
        1, sizeof(TyeLocationPlanViewV1), 256, 1024, 2, 8};
    TyeObjectDescriptorV2 objects[3] = {{0}, {0}, {0}};
    TyeRuntimeMetadataV2 metadata = {0};
    TyeLocationSourceObjectV1 sourceObjects[2] = {{TYE_PLAN_OBJECT_CONTROL, 0, 11},
        {TYE_PLAN_OBJECT_CONTROL, 0, 11}};
    TyeLocationObjectRuleV1 rules[2] = {{TYE_PLAN_OBJECT_CONTROL, 0, 11, 77},
        {TYE_PLAN_OBJECT_CONTROL, 0, 13, 77}};
    TyeLocationRequirementsV1 requirements = {
        {sizeof(requirements), 1, TYE_LOCATION_REQUIREMENTS_ID, TYE_LOCATION_REQUIREMENTS_HASH,
         TYE_ABI_HOST_SCOPE_MODULE_LOAD, TYE_PROTOCOL_LIFETIME_GENERATION, NULL},
        &declaration, rules, 2, 1, sourceObjects, 1, &GetSource};
    TyePlanDeclarationV1 oldDeclaration = {sizeof(oldDeclaration), 1,
        TYE_PLAN_DECLARATION_HASH, 1, sizeof(TyePlanViewV1), TYE_PLAN_VIEW_HASH, 128, 512, 1, 4};
    TyeObjectPlanProtocolV1 oldPlan = {{0}, &oldDeclaration, &GetSource};
    uint32_t selected = 99, records = 99;
    uint64_t bytes = 99;
    objects[0].Type = 11; objects[0].PlanRole = TYE_PLAN_ROLE_PLAN;
    objects[1].Type = 12; objects[1].PlanRole = TYE_PLAN_ROLE_PLAN;
    objects[2].Type = 13; objects[2].PlanRole = TYE_PLAN_ROLE_NONE;
    metadata.Controls = objects; metadata.ControlCount = 3;
    requirements.DeclarationFingerprint = TyeLocationDeclarationFingerprintV1(&requirements);
    CHECK(requirements.DeclarationFingerprint == UINT64_C(0xbf72959bf2b45594));

    CHECK(TyeValidateLocationRequirementsV1(&requirements, &metadata, 3));
    ++declaration.MinGenerationPlanBytes;
    CHECK(!TyeValidateLocationRequirementsV1(&requirements, &metadata, 3));
    --declaration.MinGenerationPlanBytes;
    CHECK(!TyeValidateLocationRequirementsV1(&requirements, &metadata, 2));
    CHECK(TyeSelectLocationObjectSourceV1(&requirements, NULL, 1, 11, 1, &selected));
    CHECK(selected == TYE_LOCATION_SOURCE_PLACEMENT1); /* no unused old GetSource */
    CHECK(TyeSelectLocationObjectSourceV1(&requirements, &oldPlan, 1, 11, 1, &selected));
    CHECK(selected == TYE_LOCATION_SOURCE_PLACEMENT1); /* mixed chooses once */
    CHECK(TyeSelectLocationObjectSourceV1(&requirements, &oldPlan, 1, 12, 1, &selected));
    CHECK(selected == TYE_LOCATION_SOURCE_PLAN1);
    selected = 99;
    CHECK(!TyeSelectLocationObjectSourceV1(&requirements, NULL, 1, 12, 1, &selected));
    CHECK(selected == 99);
    CHECK(TyeSelectLocationObjectSourceV1(&requirements, NULL, 1, 13, 0, &selected));
    CHECK(selected == TYE_LOCATION_SOURCE_NONE); /* lifecycle-only object */
    requirements.SourceObjectCount = 2;
    CHECK(!TyeValidateLocationRequirementsV1(&requirements, &metadata, 4));
    requirements.SourceObjectCount = 1;
    rules[0].RoleId = 0;
    CHECK(!TyeValidateLocationRequirementsV1(&requirements, &metadata, 3));
    rules[0].RoleId = 77;
    sourceObjects[0].ObjectType = 13;
    CHECK(!TyeValidateLocationRequirementsV1(&requirements, &metadata, 3));
    sourceObjects[0].ObjectType = 11;
    CHECK(callbacks == 0);
    CHECK(TyeLocationGenerationFloorV1(&oldDeclaration, &declaration, &bytes, &records));
    CHECK(bytes == 1536 && records == 12);
    declaration.MinGenerationPlanBytes = UINT64_MAX;
    bytes = 99; records = 99;
    CHECK(!TyeLocationGenerationFloorV1(&oldDeclaration, &declaration, &bytes, &records));
    CHECK(bytes == 99 && records == 99);
    declaration.MinGenerationPlanBytes = 1024;
    declaration.MinGenerationRecords = UINT32_MAX;
    CHECK(!TyeLocationGenerationFloorV1(&oldDeclaration, &declaration, &bytes, &records));
    declaration.MinGenerationRecords = 8;
    declaration.MinSourceRecords = 0;
    CHECK(!TyeValidateLocationSourceDeclarationV1(&declaration));
    declaration.MinSourceRecords = 2;
    declaration.ViewContractHash = TYE_PLAN_VIEW_HASH;
    CHECK(!TyeValidateLocationSourceDeclarationV1(&declaration));
    declaration.ViewContractHash = TYE_LOCATION_PLAN_VIEW_HASH;
    --declaration.SourceMinimumPrefixBytes;
    CHECK(!TyeValidateLocationSourceDeclarationV1(&declaration));
    ++declaration.SourceMinimumPrefixBytes;

    {
        TyeLocationServiceV1 service = {
            {sizeof(service), 1, TYE_LOCATION_SERVICE_ID, TYE_LOCATION_SERVICE_HASH,
             TYE_LOCATION_SCOPE_HOST, TYE_LOCATION_LIFETIME_REGISTRATION, &callbacks},
            0, 0, &Wake, &Events, NULL, &Probe, &Wake, &Exited, &ServiceRelease};
        TyeLocationRegistrationV1 registration = {sizeof(registration), 1,
            TYE_LOCATION_REGISTRATION_HASH, 77, 4096, 8, 2, 1000000, service};
        CHECK(TyeValidateLocationServiceV1(&service));
        CHECK(TyeValidateLocationRegistrationV1(&registration));
        service.ServiceFlags = TYE_LOCATION_CAPTURE_ONLY;
        CHECK(!TyeValidateLocationServiceV1(&service));
        service.CaptureEventsOnly = &Events;
        CHECK(TyeValidateLocationServiceV1(&service));
        service.Probe = NULL;
        CHECK(!TyeValidateLocationServiceV1(&service));
        registration.MaxIdleSliceNs = 0;
        CHECK(!TyeValidateLocationRegistrationV1(&registration));
    }
    {
        TyeLocationPlanSourceV1 source = {
            {sizeof(source), 1, TYE_LOCATION_PLAN_SOURCE_ID, TYE_LOCATION_PLAN_SOURCE_HASH,
             TYE_ABI_HOST_SCOPE_OBJECT, TYE_PROTOCOL_LIFETIME_OBJECT, NULL}, &Snapshot, &Release};
        struct { TyeLocationPlanSourceV1 Value; unsigned char Tail[16]; } output;
        struct { TyeLocationPlanViewV1 Value; unsigned char Tail[16]; } snapshot;
        TyeAbiHostExtensionRequest request = {
            sizeof(request), 1, sizeof(source), TYE_ABI_HOST_SCOPE_OBJECT,
            TYE_LOCATION_PLAN_SOURCE_ID, TYE_LOCATION_PLAN_SOURCE_HASH, {0, 0}};
        memset(&output, 0x5a, sizeof(output));
        memset(&snapshot, 0x5a, sizeof(snapshot));
        CHECK(TyeValidateLocationSourceRequestV1(&request, &output, sizeof(output)));
        CHECK(!TyeValidateLocationSourceRequestV1(&request, &output, sizeof(source)-1));
        CHECK(!TyeValidatePlanSourceRequestV1(&request, &output, sizeof(output)));
        --request.MinimumStructSize;
        CHECK(!TyeValidateLocationSourceRequestV1(&request, &output, sizeof(output)));
        ++request.MinimumStructSize;
        memcpy(&output.Value, &source, sizeof(source));
        CHECK(TyeValidateLocationPlanSourceV1(&output.Value));
        CHECK(!Snapshot(NULL, 1, TYE_LOCATION_PLAN_VIEW_HASH, &snapshot.Value,
            sizeof(snapshot.Value)-1, NULL));
        CHECK(((unsigned char*)&snapshot)[0] == 0x5a);
        CHECK(Snapshot(NULL, 1, TYE_LOCATION_PLAN_VIEW_HASH, &snapshot.Value, sizeof(snapshot), NULL));
        for (unsigned i=0; i<16; ++i) CHECK(output.Tail[i] == 0x5a && snapshot.Tail[i] == 0x5a);
    }
    {
        TyeLocationResumeRequestV1 resume = {sizeof(resume), 1,
            TYE_LOCATION_RESUME_REQUEST_HASH, 4, 88, 100};
        CHECK(TyeValidateLocationResumeRequestV1(&resume, 99));
        CHECK(TyeValidateLocationResumeEvidenceV1(&resume, 4, 88, 99));
        CHECK(!TyeValidateLocationResumeEvidenceV1(&resume, 5, 88, 99));
        CHECK(!TyeValidateLocationResumeEvidenceV1(&resume, 4, 89, 99));
        CHECK(!TyeValidateLocationResumeRequestV1(&resume, 100));
        resume.ExpectedFailureRevision = 0;
        CHECK(!TyeValidateLocationResumeRequestV1(&resume, 99));
        TyeLocationDriveRequestV1 drive = {sizeof(drive), 1, TYE_LOCATION_DRIVE_REQUEST_HASH,
            4, 4, 0, 0, 100};
        CHECK(TyeValidateLocationDriveRequestV1(&drive, 99));
        drive.Flags = 1;
        CHECK(!TyeValidateLocationDriveRequestV1(&drive, 99));
    }
    {
        /* Actual production selector must not admit an unwired requirement,
         * including optional misuse, and must leave output untouched. */
        TyeMetadataProtocolV2 metadataProtocol = {
            {sizeof(metadataProtocol), TYE_MODULE_METADATA_VERSION, TYE_MODULE_METADATA_ID,
             TYE_MODULE_METADATA_HASH, TYE_ABI_HOST_SCOPE_MODULE_LOAD,
             TYE_PROTOCOL_LIFETIME_GENERATION, NULL}, &metadata};
        TyeModuleProtocolEntryV1 entries[2] = {
            {sizeof(TyeModuleProtocolEntryV1), TYE_PROTOCOL_REQUIRED,
             TYE_MODULE_METADATA_ID, TYE_MODULE_METADATA_HASH, TYE_MODULE_METADATA_VERSION,
             sizeof(metadataProtocol), sizeof(metadataProtocol), TYE_ABI_HOST_SCOPE_MODULE_LOAD,
             TYE_PROTOCOL_LIFETIME_GENERATION, 0, &metadataProtocol},
            {sizeof(TyeModuleProtocolEntryV1), TYE_PROTOCOL_REQUIRED,
             TYE_LOCATION_REQUIREMENTS_ID, TYE_LOCATION_REQUIREMENTS_HASH, 1,
             sizeof(requirements), sizeof(requirements), TYE_ABI_HOST_SCOPE_MODULE_LOAD,
             TYE_PROTOCOL_LIFETIME_GENERATION, 0, &requirements}};
        TyeModuleRootV15 root = {0};
        TyeModuleProtocolSelectionV1 result, saved;
        root.StructSize = sizeof(root); root.AbiVersion = TYE_MODULE_ROOT_VERSION;
        root.ContractHash = TYE_MODULE_ROOT_HASH; root.Protocols = entries; root.ProtocolCount = 1;
        CHECK(TyeSelectModuleProtocolsV1(&root, 2, &result));
        saved = result; root.ProtocolCount = 2;
        CHECK(TyeValidateLocationRequirementsEntryV1(&entries[1], &metadata, 3));
        CHECK(!TyeSelectModuleProtocolsV1(&root, 2, &result));
        entries[1].Flags = TYE_PROTOCOL_OPTIONAL;
        CHECK(!TyeValidateLocationRequirementsEntryV1(&entries[1], &metadata, 3));
        CHECK(!TyeSelectModuleProtocolsV1(&root, 2, &result));
        CHECK(memcmp(&result, &saved, sizeof(result)) == 0);
    }
    return 0;
}
