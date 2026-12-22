#include "Source.h"
#include <ModuleManager/include/Support/tye/module/ModuleDeclarationIdentity.h>
#include <ModuleManager/include/Support/tye/module/HostRequestAuthor.h>
#include <stdio.h>
#include <string.h>
#define TEXT(s) {s, sizeof(s)-1}
#define OBJECT_ID UINT64_C(0x17556321)
typedef struct Command { unsigned Lane, Producer, Submitted; } Command;
typedef struct System {
    Command State[4];
    TyePlanHostV1 Hosts[2];
    TyePlanPointRefV1 Refs[2];
    TyePlanPointV1 Points[2];
    TyePlanCommandV2 Commands[4];
    TyePlanTargetV1 Targets[2];
    TyePlanTriggerV1 Triggers[2];
    TyeAbiOpaqueHandle Transaction;
    unsigned SnapshotHeld;
} System;
static uint32_t Query(const TyeAbiHostExtensionQueryApi* q, uint64_t id, uint64_t hash, void* table, uint32_t bytes) {
    TyeAbiHostExtensionRequest r = {0}; TyeAbiModuleError error = {0};
    r.StructSize = sizeof(r); r.MinimumVersion = 1; r.MinimumStructSize = bytes;
    r.Scope = TYE_ABI_HOST_SCOPE_COMMAND_RUN; r.InterfaceId = id; r.ContractHash = hash;
    return q->QueryExtension(q->Context, &r, table, bytes, &error);
}
static uint32_t TYE_ABI_CALL BindCommand(void* p, const TyeAbiCommandBindHostApi* h, TyeAbiModuleError* e) {
    (void)p; (void)e; return h != NULL;
}
static TyeAbiCommandResult TYE_ABI_CALL RunCommand(void* p, const TyeAbiCommandRunHostApi* host) {
    Command* c = (Command*)p;
    TyeAbiCommandResult result = {0}; result.StructSize = sizeof(result); result.Status = TYE_ABI_COMMAND_FAILURE;
    TyeAbiModuleError error = {0};
    TyeTriggerOccurrenceHostV1 occurrenceApi = {0};
    if (c->Producer) {
        if (c->Submitted) { result.Status = TYE_ABI_COMMAND_SUCCESS; return result; }
        if (Query(&host->Extensions, TYE_TRIGGER_OCCURRENCE_INTERFACE_ID, TYE_TRIGGER_OCCURRENCE_CONTRACT_HASH,
            &occurrenceApi, sizeof(occurrenceApi))) return result;
        TyeWorkSourceHostV1 api = {0}; TyeWorkSourceV1 source = {0}; TyeAbiExternalWorkV1 work = {0};
        work.StructSize = sizeof(work);
        TyeAbiAsyncWorkRequest request = {0}; request.StructSize = sizeof(request);
        request.Kind = TYE_ABI_ASYNC_WORK_EXTERNAL_COMPLETION; request.BudgetBytes = 256;
        if (!Query(&host->Extensions, TYE_WORK_SOURCE_HOST_INTERFACE_ID, TYE_WORK_SOURCE_HOST_CONTRACT_HASH, &api, sizeof(api)) ||
            !TriggerSourceCreate(c->Lane, &source)) return result;
        if (!api.Arm(api.Header.Context, TEST_TRIGGER, &request, &source, &work, &error)) {
            TriggerSourceDiscard(source.Context); return result;
        }
        c->Submitted = 1; TriggerTrace("armed", c->Lane, work.Sequence);
        if (!TriggerSourceStart(source.Context, &work)) return result;
    } else {
        TyeAbiAsyncWorkHostApi api = {0}; TyeAbiAsyncTriggerView view = {0}; TyeAbiAsyncTriggerClaim claim = {0};
        view.StructSize = sizeof(view);
        if (!Query(&host->Extensions, TYE_TRIGGER_OCCURRENCE_INTERFACE_ID, TYE_TRIGGER_OCCURRENCE_CONTRACT_HASH,
                &occurrenceApi, sizeof(occurrenceApi)) ||
            !Query(&host->Extensions, TYE_ABI_ASYNC_WORK_HOST_INTERFACE_ID, TYE_ABI_ASYNC_WORK_HOST_CONTRACT_HASH, &api, sizeof(api)) ||
            !occurrenceApi.Query(occurrenceApi.Header.Context, TEST_TRIGGER, &view, &error) ||
            !api.TriggerClaim(api.Context, TEST_TRIGGER, view.Sequence, &claim, &error)) return result;
        if (view.Terminal == TYE_ABI_ASYNC_TERMINAL_COMPLETED) {
            TyeAbiAsyncResultView borrowed = {0}; borrowed.StructSize = sizeof(borrowed);
            uint64_t value = 0;
            if (!api.ResultBorrow(api.Context, view.Result, &host->Execution, TEST_RESULT, 1, &borrowed, &error) ||
                borrowed.Size != sizeof(value) || borrowed.Sequence != view.Sequence) return result;
            memcpy(&value, borrowed.Data, sizeof(value));
            if (value != 40 + c->Lane || !api.ResultRelease(api.Context, borrowed.Borrow, &error)) return result;
        }
        if (!api.TriggerCommit(api.Context, claim, &error)) return result;
        const TyeAbiAsyncTriggerView previous = view;
        if (occurrenceApi.Query(occurrenceApi.Header.Context, TEST_TRIGGER, &view, &error) || memcmp(&previous, &view, sizeof(view))) return result;
        TriggerTrace("target", c->Lane, view.Terminal);
    }
    result.Status = TYE_ABI_COMMAND_SUCCESS; return result;
}
static uint32_t TYE_ABI_CALL Construct(void* p, void* memory, uint64_t bytes,
    const TyeAbiObjectHostContext* host, TyeAbiModuleError* error) {
    (void)p; (void)error;
    if (!memory || bytes < sizeof(System) || !host) return 0;
    System* s = (System*)memory; memset(s, 0, sizeof(*s));
    TriggerTrace("construct", 0, 1);
    for (unsigned i = 0; i < 2; ++i) {
        s->Hosts[i] = (TyePlanHostV1){sizeof(TyePlanHostV1), 1, TYE_PLAN_HOST_HASH, i+1, i ? 1 : 0, TEXT("C Trigger Host"), 0, 0};
        s->Refs[i] = (TyePlanPointRefV1){i+1, 101};
        s->Points[i] = (TyePlanPointV1){sizeof(TyePlanPointV1), 1, TYE_PLAN_POINT_HASH,
            s->Refs[i], TEXT("C Trigger Release"), NULL, 0, 0, NULL};
        for (unsigned j = 0; j < 2; ++j) {
            unsigned index = i*2+j;
            s->State[index] = (Command){i+1, j == 0, 0};
            TyePlanCommandV2* command = &s->Commands[index];
            command->StructSize = sizeof(*command); command->DescriptorVersion = TYE_PLAN_COMMAND_VERSION; command->ContractHash = TYE_PLAN_COMMAND_HASH;
            command->Identity = (TyeAbiCommandIdentity){i+1, j+1, 1}; command->Name = (TyeAbiStringView)TEXT("C Trigger Command");
            command->Context = &s->State[index]; command->Bind = BindCommand; command->Run = RunCommand;
            if (j == 0) { command->Before = &s->Refs[i]; command->BeforeCount = 1; }
            else { command->After = &s->Refs[i]; command->AfterCount = 1; }
        }
        s->Targets[i] = (TyePlanTargetV1){sizeof(TyePlanTargetV1), 1, TYE_PLAN_TARGET_HASH, s->Commands[i*2+1].Identity, 1, 0};
        // Deliberately different from Producer.Host: the declaration scope is independent.
        s->Triggers[i] = (TyePlanTriggerV1){sizeof(TyePlanTriggerV1), 1, TYE_PLAN_TRIGGER_HASH,
            2-i, TEST_TRIGGER, s->Commands[i*2].Identity, s->Refs[i], &s->Targets[i], 1, 1};
    }
    return 1;
}
static void TYE_ABI_CALL Destroy(void* p, void* memory) { (void)p; (void)memory; TriggerTrace("destroy", 0, 1); }
static uint32_t TYE_ABI_CALL Bind(void* p, void* memory, const TyeAbiObjectHostContext* h, TyeAbiModuleError* e) {
    (void)p; (void)e; return memory && h;
}
static uint32_t TYE_ABI_CALL Prepare(void* p, void* memory, const TyeAbiObjectQuiesceContext* q, TyeAbiModuleError* e) {
    (void)p; (void)e; if (!memory || !q) return 0; ((System*)memory)->Transaction = q->Transaction; return 1;
}
static uint32_t TYE_ABI_CALL Finish(void* p, void* memory, TyeAbiOpaqueHandle transaction, TyeAbiModuleError* e) {
    (void)p; (void)e; return memory && !memcmp(&((System*)memory)->Transaction, &transaction, sizeof(transaction));
}
static uint32_t TYE_ABI_CALL Capture(void* p, const void* memory, TyeAbiStateWriter* writer, TyeAbiModuleError* e) {
    (void)p; (void)memory; (void)writer; (void)e; return 1;
}
static uint32_t TYE_ABI_CALL Restore(void* p, void* memory, const TyeAbiStateReader* reader, TyeAbiModuleError* e) {
    (void)p; (void)memory; (void)reader; (void)e; return 1;
}
static uint32_t TYE_ABI_CALL Snapshot(void* p, uint32_t version, uint64_t hash, TyePlanViewV1* view, uint32_t bytes, TyeAbiModuleError* e) {
    (void)e; System* s = (System*)p;
    if (!s || s->SnapshotHeld || version != 1 || hash != TYE_PLAN_VIEW_HASH || !view || bytes < sizeof(*view)) return 0;
    memset(view, 0, sizeof(*view)); s->SnapshotHeld = 1;
    view->StructSize = sizeof(*view); view->InterfaceVersion = 1; view->ContractHash = TYE_PLAN_VIEW_HASH;
    view->Revision = 1; view->Name = (TyeAbiStringView)TEXT("C Trigger Plan");
    view->Hosts = s->Hosts; view->HostCount = 2; view->Commands = s->Commands; view->CommandCount = 4;
    view->Points = s->Points; view->PointCount = 2; view->Triggers = s->Triggers; view->TriggerCount = 2;
    TriggerTrace("snapshot", 0, 1); return 1;
}
static void TYE_ABI_CALL ReleaseSnapshot(void* p, const TyePlanViewV1* view) {
    (void)view; System* s = (System*)p; TriggerTrace("snapshot-release", 0, s->SnapshotHeld); s->SnapshotHeld = 0;
}
static uint32_t TYE_ABI_CALL Source(void* p, uint32_t kind, uint64_t id, void* memory,
    const TyeAbiHostExtensionRequest* request, void* output, uint32_t bytes, TyeAbiModuleError* e) {
    (void)p; (void)e;
    if (!memory || kind != TYE_PLAN_OBJECT_SYSTEM || id != OBJECT_ID || !TyeValidatePlanSourceRequestV1(request, output, bytes)) return 0;
    const TyeObjectPlanSourceV1 source = {{sizeof(TyeObjectPlanSourceV1), 1, TYE_MODULE_PLAN_SOURCE_ID, TYE_MODULE_PLAN_SOURCE_HASH,
        TYE_ABI_HOST_SCOPE_OBJECT, TYE_PROTOCOL_LIFETIME_OBJECT, memory}, Snapshot, ReleaseSnapshot};
    memcpy(output, &source, sizeof(source)); TriggerTrace("get-source", 0, 1); return 1;
}
static const TyeObjectDescriptorV2 Object = {
    .StructSize = sizeof(TyeObjectDescriptorV2), .DescriptorVersion = 2, .ContractHash = UINT64_C(0x987321),
    .Type = OBJECT_ID, .Name = TEXT("C Trigger System"), .Construction = TYE_ABI_CONSTRUCTION_HOST_INJECTED,
    .Scope = TYE_ABI_OBJECT_SCOPE_WORLD, .AllowedAccess = TYE_ABI_CONTROL_ACCESS_NONE, .Size = sizeof(System), .Alignment = _Alignof(System),
    .PlanRole = TYE_PLAN_ROLE_PLAN, .Lifecycle = {sizeof(TyeObjectLifecycleV2), 2, TYE_OBJECT_LIFECYCLE_V2_HASH,
        NULL, Construct, Destroy, Bind, Prepare, Finish, Finish, Capture, Restore, {0}}
};
static const TyePlanDeclarationV1 Plan = {sizeof(TyePlanDeclarationV1), 1, TYE_PLAN_DECLARATION_HASH,
    1, sizeof(TyePlanViewV1), TYE_PLAN_VIEW_HASH, 0, 0, 0, 0};
static TyeRuntimeMetadataV2 Metadata;
static const TyeAbiResourceLoaderDescriptor Loader = {sizeof(TyeAbiResourceLoaderDescriptor), 3,
    TEST_LOADER_CONTRACT, 0x4141, 0x4242, TEXT("User loader"), {0, 0}};
static TyeHostRequestV1 Requests[16];
static const TyeMetadataProtocolV2 MetadataProtocol = {{sizeof(TyeMetadataProtocolV2), TYE_MODULE_METADATA_VERSION, TYE_MODULE_METADATA_ID, TYE_MODULE_METADATA_HASH,
    TYE_ABI_HOST_SCOPE_MODULE_LOAD, TYE_PROTOCOL_LIFETIME_GENERATION, NULL}, &Metadata};
static const TyeObjectPlanProtocolV1 PlanProtocol = {{sizeof(TyeObjectPlanProtocolV1), 1, TYE_MODULE_PLAN_ID, TYE_MODULE_PLAN_HASH,
    TYE_ABI_HOST_SCOPE_OBJECT, TYE_PROTOCOL_LIFETIME_GENERATION, NULL}, &Plan, Source};
static const TyeModuleProtocolEntryV1 Protocols[] = {
    {sizeof(TyeModuleProtocolEntryV1), TYE_PROTOCOL_REQUIRED, TYE_MODULE_METADATA_ID, TYE_MODULE_METADATA_HASH, TYE_MODULE_METADATA_VERSION, sizeof(TyeMetadataProtocolV2), sizeof(TyeMetadataProtocolV2), TYE_ABI_HOST_SCOPE_MODULE_LOAD, TYE_PROTOCOL_LIFETIME_GENERATION, 0, &MetadataProtocol},
    {sizeof(TyeModuleProtocolEntryV1), TYE_PROTOCOL_REQUIRED, TYE_MODULE_PLAN_ID, TYE_MODULE_PLAN_HASH,
     1, sizeof(TyeObjectPlanProtocolV1), sizeof(TyeObjectPlanProtocolV1), TYE_ABI_HOST_SCOPE_OBJECT, TYE_PROTOCOL_LIFETIME_GENERATION, 0, &PlanProtocol}
};
static const TyeAbiStringView Features[] = {TEXT("work-token"), TEXT("trigger"), TEXT("completion-adapter"), TEXT("trigger-occurrence"), TEXT("result-borrow")};
TYE_ABI_EXPORT uint32_t TYE_ABI_CALL TYE_LoadModuleBootstrap_v1(const TyeModuleBootstrapV1* bootstrap,
    TyeModuleRootV15* module, uint32_t bytes, TyeAbiModuleError* e) {
    if (!TyeValidateModuleBootstrapV1(bootstrap, module, bytes) || !TyeQueryModuleLoadServicesV1(bootstrap, e)) return 0;
    memset(&Metadata, 0, sizeof(Metadata)); Metadata.StructSize = sizeof(Metadata); Metadata.InterfaceVersion = TYE_MODULE_METADATA_VERSION;
    Metadata.ContractHash = TYE_RUNTIME_METADATA_HASH; Metadata.Kind = TYE_ABI_RUNTIME_MODULE_KIND_ORDINARY;
    Metadata.ModuleId = (TyeAbiStringView)TEXT("test.trigger.c"); Metadata.DisplayName = (TyeAbiStringView)TEXT("C Trigger");
    Metadata.Version = (TyeAbiStringView)TEXT("1.0.0"); Metadata.PackageRevision = 1; Metadata.Systems = &Object; Metadata.SystemCount = 1;
    Metadata.ResourceLoaders = &Loader; Metadata.ResourceLoaderCount = 1;
    Metadata.Contracts.StructSize = sizeof(Metadata.Contracts); Metadata.Contracts.SummaryVersion = 1;
    Metadata.Contracts.ContractHash = TYE_ABI_RUNTIME_MODULE_CONTRACT_HASH; Metadata.Contracts.ExportedSystemCount = 1;
    uint64_t hash = UINT64_C(1469598103934665603);
    const uint64_t parts[] = {OBJECT_ID, Object.ContractHash, sizeof(System), _Alignof(System)};
    for (unsigned i = 0; i < 4; ++i) TyeDeclarationAppend(&hash, parts[i]); Metadata.Contracts.ExportedSystemHash = hash;
    Metadata.AsyncPresent = 1; Metadata.Async.StructSize = sizeof(Metadata.Async); Metadata.Async.Version = 1;
    Metadata.Async.ContractHash = TYE_ASYNC_REQUIREMENTS_HASH; Metadata.Async.QueueDepth = 1;
    Metadata.Async.MaxAdmittedTasks = 8; Metadata.Async.MaxExecutingTasks = 2; Metadata.Async.MaxNestedDepth = 2;
    Metadata.Async.WorkBudgetBytes = 4096; Metadata.Async.ResultBudgetBytes = 128;
    Metadata.Async.RequiredFeatures = Features; Metadata.Async.RequiredFeatureCount = 5;
    for (unsigned i = 0; i < 5; ++i) Metadata.HostRequestCount += TyeAuthorHostRequestsV1(
        Features[i], TYE_PROTOCOL_REQUIRED, Requests + Metadata.HostRequestCount, 16 - Metadata.HostRequestCount);
    Metadata.HostRequests = Requests;
    uint32_t scratch[8];
    if (!TyeComputeModuleDeclarationV2(&Metadata, Protocols, 2, &Plan, scratch, sizeof(scratch), &Metadata.DeclarationHash)) return 0;
    Metadata.PlanInputFingerprint = TyeComputeModulePlanInputV2(Metadata.DeclarationHash);
    memset(module, 0, sizeof(*module)); module->StructSize = sizeof(*module); module->AbiVersion = TYE_MODULE_ROOT_VERSION;
    module->ContractHash = TYE_MODULE_ROOT_HASH; module->BuildId = 1; module->Protocols = Protocols; module->ProtocolCount = 2;
    return 1;
}
