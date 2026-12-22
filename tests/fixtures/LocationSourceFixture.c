/* Reuse the real C bootstrap metadata author, then export a stateful Source
 * fixture through the same production Root protocol. No alternate Host loader. */
#define TYE_RESOURCE_LOAD_FIXTURE
#define TYE_LoadModuleBootstrap_v1 LocationSourceBaseBootstrap
#include "Abi13CRuntimeModule.c"
#undef TYE_LoadModuleBootstrap_v1
#include "LocationSourceFixture.h"
#include <ModuleManager/include/Interface/tye/module/AccessTaskCApi.h>
#include <string.h>
typedef struct SourceRoot {
    LocationSourceEvidence* Evidence;
    TyeRuntimeMetadataV2 Metadata;
    TyeAbiDependencyDescriptor Dependency;
    TyeMetadataProtocolV2 MetadataTable;
    TyeObjectDescriptorV2 Object;
    TyeModuleProtocolEntryV1 Entries[3];
    TyeObjectPlanProtocolV1 Old;
    TyePlanDeclarationV1 OldDeclaration;
    TyeLocationRequirementsV1 New;
    TyeLocationSourceDeclarationV1 Declaration;
    TyeLocationSourceObjectV1 SourceObject;
    TyePlanHostV1 Host;
    TyePlanCommandV2 OldCommand;
    TyePlanCommandV2 OrdinaryCommands[2];
    TyeLocationPlanCommandV2 NewCommand;
    TyeLocationPlanCommandV2 TopologyCommands[2];
    TyePlanDependencyV1 TopologyDependency;
    TyeLocationObjectRuleV1 Rule;
    TyeLauncherDescriptorV2 Launcher;
    TyeAbiHostPortDescriptor Port;
    TyeAbiHostPortRequirementDescriptor Requirement;
    const TyeAbiObjectHostContext* ObjectHost;
    TyeAbiHostPortRegistration PortRequest;
    TyeAbiOpaqueHandle RegisteredPort;
    uint32_t RestoredValue;
    TyeObjectDescriptorV2 Provider;
    TyeLocationSourceObjectV1 BorrowSources[2];
    TyeLocationObjectRuleV1 BorrowRules[2];
    TyeHostRequestV1 ResourceRequests[8];
} SourceRoot;
typedef struct SourceObject { SourceRoot* Root; TyeAbiOpaqueHandle QuiesceToken; } SourceObject;
typedef struct BorrowObject BorrowObject;
typedef struct BorrowCommand { BorrowObject* Object; uint32_t Slot; TyeAbiOpaqueHandle Binding, Borrow, Resource; } BorrowCommand;
struct BorrowObject {
    SourceRoot* Root;
    const TyeAbiObjectHostContext* Host;
    uint32_t Value, Provider;
    BorrowCommand Commands[2];
    TyeAbiExecutionIdentity Execution;
    TyeAbiOpaqueHandle QuiesceToken;
};
static TyeAbiOpaqueHandle* ObjectQuiesceToken(SourceRoot* root, void* object) {
    return root->Evidence->ControlBorrow ? &((BorrowObject*)object)->QuiesceToken : &((SourceObject*)object)->QuiesceToken;
}
static uint32_t BorrowRead(const void* p) { return ((const BorrowObject*)p)->Value; }
static void BorrowWrite(void* p, uint32_t value) { ((BorrowObject*)p)->Value = value; }
static const LocationControlApi BorrowApi = {BorrowRead, BorrowWrite};
static uint32_t CheckBorrowExpired(void* p) {
    BorrowObject* o = p; TyeAbiModuleError error = {0}; TyeAbiGenerationOwner owner;
    TyeAbiControlAccessView view = {0}; view.StructSize = sizeof(view);
    return !o->Host->Controls.QueryOwner(o->Host->Controls.Context, o->Commands[1].Borrow, &owner, &error) &&
        !o->Host->Controls.Resolve(o->Host->Controls.Context, o->Commands[1].Binding, &o->Execution, &view, &error);
}
static LocationSourceEvidence DefaultSourceEvidence = {.Mode = 1, .Executable = 1,
    .Installation = 1, .QuiesceMode = 1};
static LocationSourceEvidence* SourceEvidence = &DefaultSourceEvidence;
static uint32_t OrdinaryProviderRebuilt;
TYE_ABI_EXPORT void ConfigureLocationSource(LocationSourceEvidence* evidence) {
    SourceEvidence = evidence;
    OrdinaryProviderRebuilt = 0;
}
TYE_ABI_EXPORT uint32_t RebuildOrdinarySource(void) {
    if (!SourceEvidence->Ordinary || !SourceEvidence->ControlBorrow) return 0;
    OrdinaryProviderRebuilt = 1;
    return 1;
}
TYE_ABI_EXPORT LocationSourceEvidence* DefaultLocationSourceEvidence(void) { return &DefaultSourceEvidence; }
static uint32_t TYE_ABI_CALL SourceConstruct(void* p, void* storage, uint64_t bytes, const TyeAbiObjectHostContext* host, TyeAbiModuleError* error) {
    SourceRoot* r = p; (void)bytes; (void)host; (void)error;
    ++r->Evidence->Constructs;
    if (r->Evidence->Failure == 7) {
        if (r->Evidence->Observe) r->Evidence->Observe(r->Evidence->Host, 16);
        return 0;
    }
    ++r->Evidence->Live; *(SourceRoot**)storage = r;
    *ObjectQuiesceToken(r, storage) = (TyeAbiOpaqueHandle){0};
    LocationProjectTrace("construct", r->Evidence);
    if (r->Evidence->Mixed && r->Evidence->Observe) r->Evidence->Observe(r->Evidence->Host, 0);
    if (r->Evidence->ControlBorrow) {
        BorrowObject* o = storage; *o = (BorrowObject){0}; o->Root = r; o->Host = host;
        for (unsigned i = 0; i != 2; ++i) { o->Commands[i].Object = o; o->Commands[i].Slot = i; }
        r->Evidence->Consumer = o; r->Evidence->CheckExpired = CheckBorrowExpired;
    }
    r->ObjectHost = host;
    if (r->Evidence->Launcher) {
        r->ObjectHost = host;
        r->PortRequest = (TyeAbiHostPortRegistration){0};
        r->PortRequest.StructSize = sizeof(r->PortRequest); r->PortRequest.Scope = TYE_ABI_OBJECT_SCOPE_STATIC;
        r->PortRequest.Port = r->Port.Port; r->PortRequest.ProviderObject = r->Launcher.Launcher;
        r->PortRequest.World = host->World; r->PortRequest.Owner = host->Owner;
        r->PortRequest.ContractVersion = 1; r->PortRequest.CommandFormatVersion = 1;
        r->PortRequest.ContractHash = r->Port.ContractHash; r->PortRequest.CommandFormatHash = r->Port.CommandFormatHash;
        if (!host->Ports.Register || !host->Ports.Register(host->Ports.Context, &r->PortRequest, &r->RegisteredPort, error)) ++r->Evidence->BadOrder;
        else ++r->Evidence->PortRegisters;
    }
    if (r->Evidence->Failure == 12 && r->Evidence->Observe) r->Evidence->Observe(r->Evidence->Host, 12);
    return 1;
}

/* One real generation exposes two location Sources and an ordinary CPU
 * Source. Each object retains its own callback context; the generation owns
 * one metadata/protocol declaration, not three Host-side synthetic modules. */
typedef struct MixedSourceRoot {
    SourceRoot* Parts[3];
    TyeRuntimeMetadataV2 Metadata;
    TyeMetadataProtocolV2 MetadataTable;
    TyeObjectDescriptorV2 Systems[3];
    TyeModuleProtocolEntryV1 Entries[3];
    TyeObjectPlanProtocolV1 Ordinary;
    TyeLocationRequirementsV1 Locations;
    TyeLocationSourceObjectV1 Sources[2];
    TyeLocationObjectRuleV1 Rules[2];
} MixedSourceRoot;
static uint32_t TYE_ABI_CALL MixedOldGet(void* p, uint32_t kind, uint64_t id, void* object,
    const TyeAbiHostExtensionRequest* request, void* out, uint32_t bytes, TyeAbiModuleError* error);
static uint32_t TYE_ABI_CALL MixedNewGet(void* p, uint32_t kind, uint64_t id, void* object,
    const TyeAbiHostExtensionRequest* request, void* out, uint32_t bytes, TyeAbiModuleError* error);
static void TYE_ABI_CALL MixedDestroy(void* p);
static uint32_t TYE_ABI_CALL BorrowProviderConstruct(void* p, void* storage, uint64_t bytes,
    const TyeAbiObjectHostContext* host, TyeAbiModuleError* error) {
    if (!SourceConstruct(p, storage, bytes, host, error)) return 0;
    ((BorrowObject*)storage)->Provider = 1; return 1;
}
static uint32_t TYE_ABI_CALL BorrowBind(void* p, const TyeAbiCommandBindHostApi* host, TyeAbiModuleError* error) {
    BorrowCommand* c = p; BorrowObject* o = c->Object; ++o->Root->Evidence->CommandBinds;
    if (o->Provider) return o->Root->Evidence->RuntimeFailure != 2;
    TyeAbiControlAccessRequest request = {0}; request.StructSize = sizeof(request);
    request.Scope = o->Root->Evidence->StaticControl ? TYE_ABI_OBJECT_SCOPE_STATIC : TYE_ABI_OBJECT_SCOPE_WORLD;
    request.Access = c->Slot && !o->Root->Evidence->StaticMultiRead ?
        TYE_ABI_ACCESS_WRITE : TYE_ABI_ACCESS_READ;
    request.Type = 9901;
    request.World = o->Root->Evidence->StaticControl ?
        (TyeAbiHandle){UINT32_MAX, 0} : o->Host->World;
    if (o->Root->Evidence->CrossWorldDenied) {
        if (!request.World.Index) return 0;
        --request.World.Index;
    }
    request.InterfaceVersion = 1;
    request.InterfaceSize = sizeof(BorrowApi); request.ContractHash = 9902;
    TyeAbiGenerationOwner owner;
    // The object and Command bridges must reject before narrowing runtime
    // identity fields, and leave no token behind. All requests use valid storage.
    for (uint32_t fault = 0; fault != 9; ++fault) {
        TyeAbiControlAccessRequest invalid = request;
        switch (fault) {
        case 0: invalid.Execution.ExecutionSet = 1; break;
        case 1: invalid.Execution.PlanGeneration = 1; break;
        case 2: invalid.Execution.Partition = 1; break;
        case 3: invalid.Execution.Epoch = 1; break;
        case 4: invalid.Execution.CommandSlot = 1; break;
        case 5: invalid.Reserved0 = 1; break;
        case 6: invalid.Reserved[0] = 1; break;
        case 7: invalid.Scope = UINT8_MAX; break;
        case 8: invalid.Access = UINT8_MAX; break;
        }
        TyeAbiOpaqueHandle token = {1, 1, 1};
        TyeAbiModuleError commandError = {0}, objectError = {0};
        if (host->BindControl(host->Context, &invalid, &token, &owner, &commandError) ||
            token.Index || token.Generation || token.Provider) return 0;
        token = (TyeAbiOpaqueHandle){1, 1, 1};
        if (o->Host->Controls.Declare(o->Host->Controls.Context, &invalid, &token, &objectError) ||
            token.Index || token.Generation || token.Provider ||
            !commandError.Code[0] || strcmp(commandError.Code, objectError.Code)) return 0;
    }
    // Both public entry points accept the SDK's omitted bind identity; the
    // active Host window supplies the mapped identity, not the Source identity.
    const uint32_t bound = c->Slot ?
        o->Host->Controls.Declare(o->Host->Controls.Context, &request, &c->Binding, error) :
        host->BindControl(host->Context, &request, &c->Binding, &owner, error);
    if (!bound) {
        if (o->Root->Evidence->BindDenialExpected) {
            if (error && strcmp(error->Code, "control.location_binding_mismatch") == 0) {
                ++o->Root->Evidence->Denied;
                LocationProjectTrace("bind-denied", o->Root->Evidence);
                return !o->Root->Evidence->BindDenialFatal;
            } else ++o->Root->Evidence->BadOrder;
        }
        return 0;
    }
    if (o->Root->Evidence->BindDenialExpected) {
        ++o->Root->Evidence->BadOrder;
        return 0;
    }
    if (!c->Slot && o->Root->Evidence->CrossModule &&
        (!owner.CodeGeneration ||
         (owner.Module.Index == o->Host->Owner.Module.Index &&
          owner.Module.Generation == o->Host->Owner.Module.Generation))) {
        ++o->Root->Evidence->BadOrder;
        return 0;
    }
    if (!c->Slot && o->Root->Evidence->CrossModule) {
        o->Root->Evidence->BoundProviderIndex = owner.Module.Index;
        o->Root->Evidence->BoundProviderCodeGeneration = owner.CodeGeneration;
        o->Root->Evidence->BoundConsumerIndex = o->Host->Owner.Module.Index;
        o->Root->Evidence->BoundConsumerCodeGeneration = o->Host->Owner.CodeGeneration;
    }
    if (o->Root->Evidence->RemoteContextChecks && o->Root->Evidence->Observe)
        o->Root->Evidence->Observe(o->Root->Evidence->Host, 15);
    if (o->Root->Evidence->ResourceMode) {
        TyeAbiResourceLoadHostV1 loads = {0};
        TyeAbiResourceLoadRequestV1 load = {0};
        load.StructSize = sizeof(load); load.Policy = TYE_ABI_RESOURCE_LOAD_INDEPENDENT;
        load.StableType = o->Root->Evidence->ResourceStableType;
        load.Address = (TyeAbiStringView){"remote.fbx", 10};
        if (!QueryResourceLoad(&host->Extensions, &loads, error) ||
            !loads.Declare(loads.Context, &load, &c->Resource, error)) return 0;
        if (o->Root->Evidence->ResourceMode >= 6) {
            TyeAbiHostExtensionRequest query = {0}; TyeAccessBindV1 access = {0};
            query.StructSize = sizeof(query); query.MinimumVersion = TYE_ACCESS_BIND_VERSION;
            query.MinimumStructSize = sizeof(access); query.Scope = host->Extensions.Scope;
            query.InterfaceId = TYE_ACCESS_BIND_INTERFACE_ID; query.ContractHash = TYE_ACCESS_BIND_CONTRACT_HASH;
            TyeResourceGrantSourceV1 source = {0}; TyeBacking backing = {0};
            source.StructSize = sizeof(source); source.Kind = 1; source.Token.Acquisition = c->Resource;
            if (!loads.DeclareAccess(loads.Context, c->Resource, TYE_ABI_ACCESS_READ, error) ||
                !host->Extensions.QueryExtension(host->Extensions.Context, &query, &access, sizeof(access), error) ||
                !access.FromResource(access.Header.Context, &source, &backing, error)) return 0;
        }
    }
    return o->Root->Evidence->RuntimeFailure != 2;
}
static TyeAbiCommandResult TYE_ABI_CALL BorrowRun(void* p, const TyeAbiCommandRunHostApi* host) {
    BorrowCommand* c = p; BorrowObject* o = c->Object; LocationSourceEvidence* e = o->Root->Evidence;
    TyeAbiCommandResult result = {0}; result.StructSize = sizeof(result); ++e->Runs;
    if (o->Provider) return result;
    if (e->BindDenialExpected) {
        LocationProjectTraceWorld("run", e, o->Host->World.Index, o->Host->World.Generation);
        return result;
    }
    if (e->ResourceMode) {
        TyeAbiResourceLoadHostV1 loads = {0}; TyeAbiModuleError loadError = {0};
        TyeAbiResourceLoadResultV1 resource = {0}; resource.StructSize = sizeof(resource);
        if (!QueryResourceLoad(&host->Extensions, &loads, &loadError) ||
            !loads.Resolve(loads.Context, c->Resource, &resource, &loadError) || !resource.Resource.Generation) ++e->BadOrder;
        else ++e->ResourceResolved;
    }
    if (host->Execution.CommandHost != 1) ++e->MappedIdentity;
    o->Execution = host->Execution;
    TyeAbiControlAccessView view = {0}; view.StructSize = sizeof(view); TyeAbiModuleError error = {0};
    if (e->ExpectedDenied) {
        if (!host->ResolveControl(host->Context, c->Binding, &view, &error) &&
            strcmp(error.Code, "control.location_execution_mismatch") == 0) ++e->Denied;
        else ++e->BadOrder;
        return result;
    }
    TyeAbiExecutionIdentity wrong = host->Execution; ++wrong.Epoch;
    if (!o->Host->Controls.Resolve(o->Host->Controls.Context, c->Binding, &wrong, &view, &error) &&
        strcmp(error.Code, "control.location_execution_mismatch") == 0) ++e->Refusals;
    else ++e->BadOrder;
    view.StructSize = sizeof(view);
    if (!o->Host->Controls.Resolve(o->Host->Controls.Context, c->Binding, &host->Execution, &view, &error) ||
        !o->Host->Controls.Release(o->Host->Controls.Context, view.Borrow, &error)) ++e->BadOrder;
    if (!host->ResolveControl(host->Context, c->Binding, &view, &error)) {
        result.Status = TYE_ABI_COMMAND_FAILURE; result.Severity = 2;
        result.Code = (TyeAbiStringView){"fixture.borrow_failed", 21};
        result.Message = (TyeAbiStringView){"Control borrow refused", 22}; return result;
    }
    c->Borrow = view.Borrow;
    e->LastProvider = view.Instance;
    const LocationControlApi* api = view.Interface;
    if (c->Slot && !e->StaticMultiRead) {
        if (!(e->CrossModule && e->StaticControl) && api->Read(view.Instance) != o->Value)
            ++e->BadOrder;
        o->Value = api->Read(view.Instance) + 1;
        api->Write(view.Instance, o->Value); ++e->Writes;
        if (api->Read(view.Instance) != o->Value || view.Instance == o) ++e->BadOrder;
    }
    else { if (!(e->CrossModule && e->StaticControl) && api->Read(view.Instance) != o->Value)
            ++e->BadOrder;
        if (view.Instance == o) ++e->BadOrder;
        o->Value = api->Read(view.Instance);
        ++e->Reads; if (!host->ReleaseBorrow(host->Context, view.Borrow, &error)) ++e->BadOrder; }
    if (e->RuntimeFailure == 3 && c->Slot) {
        result.Status = TYE_ABI_COMMAND_FAILURE; result.Severity = 2;
        result.Code = (TyeAbiStringView){"fixture.borrow_return", 21}; result.Message = result.Code;
    }
    if (e->RuntimeFailure == 7 && c->Slot) result.Severity = 99;
    LocationProjectTraceWorld("run", e, o->Host->World.Index, o->Host->World.Generation);
    return result;
}
static uint32_t TYE_ABI_CALL SourceBind(void* p, void* storage, const TyeAbiObjectHostContext* host, TyeAbiModuleError* error) {
    (void)storage; SourceRoot* r = p; ++r->Evidence->Binds;
    if (r->Evidence->Candidate && r->Evidence->Releases != (r->Evidence->Control && !r->Evidence->Launcher ? 1u : 0u)) ++r->Evidence->BadOrder;
    if (r->Evidence->Launcher) {
        if (host->Ports.Context != r->ObjectHost->Ports.Context ||
            host->Owner.Module.Index != r->ObjectHost->Owner.Module.Index ||
            host->Owner.Module.Generation != r->ObjectHost->Owner.Module.Generation ||
            host->Owner.CodeGeneration != r->ObjectHost->Owner.CodeGeneration ||
            host->World.Index != r->ObjectHost->World.Index || host->World.Generation != r->ObjectHost->World.Generation)
            ++r->Evidence->BadOrder;
        TyeAbiHostPortRegistration wrong = r->PortRequest; ++wrong.Owner.CodeGeneration;
        TyeAbiOpaqueHandle output = {0};
        if (host->Ports.Register(host->Ports.Context, &wrong, &output, error)) ++r->Evidence->BadOrder;
        else ++r->Evidence->PortRejects;
    }
    if (r->Evidence->Observe) r->Evidence->Observe(r->Evidence->Host, 5);
    return r->Evidence->Failure != 8;
}
static void TYE_ABI_CALL SourceDestroy(void* p, void* storage) {
    SourceRoot* r = p; (void)storage;
    if (r->Evidence->Mixed && r->Evidence->Observe) r->Evidence->Observe(r->Evidence->Host, 6);
    if (r->Evidence->Snapshots != r->Evidence->Releases) ++r->Evidence->BadOrder;
    if (r->Evidence->Candidate && !r->Evidence->Launcher && r->Evidence->Observe)
        r->Evidence->Observe(r->Evidence->Host, 6);
    if (r->Evidence->Launcher) {
        TyeAbiModuleError error = {0};
        if (r->Evidence->Observe) r->Evidence->Observe(r->Evidence->Host, 6);
        if (!r->ObjectHost->Ports.Unregister(r->ObjectHost->Ports.Context, r->RegisteredPort, &error)) ++r->Evidence->BadOrder;
        else ++r->Evidence->PortUnregisters;
    }
    ++r->Evidence->Destroys; --r->Evidence->Live;
    LocationProjectTrace("destroy", r->Evidence);
}
static uint32_t TYE_ABI_CALL SourcePrepare(void* p, void* object, const TyeAbiObjectQuiesceContext* q, TyeAbiModuleError* e) {
    SourceRoot* r = p; (void)e;
    if (!r->Evidence->QuiesceMode) return 1;
    ++r->Evidence->Prepares;
    LocationRecordPrepare(r->Evidence, object);
    if (*(SourceRoot**)object != r || !q) ++r->Evidence->BadOrder;
    if (r->Evidence->Observe) r->Evidence->Observe(r->Evidence->Host, 8);
    if (r->Evidence->QuiesceMode == 4 || (r->Evidence->QuiesceMode == 10 && r->Evidence->Prepares == 2) ||
        (r->Evidence->QuiesceMode >= 12 && r->Evidence->Prepares == 3) ||
        (r->Evidence->QuiesceMode == 16 && r->Evidence->Prepares == 5)) return 0;
    *ObjectQuiesceToken(r, object) = q->Transaction;
    return 1;
}
static uint32_t TYE_ABI_CALL SourceCommit(void* p, void* object, TyeAbiOpaqueHandle q, TyeAbiModuleError* e) {
    SourceRoot* r = p; (void)e;
    if (!r->Evidence->QuiesceMode) return 1;
    ++r->Evidence->Commits;
    LocationRecordFinish(r->Evidence, object, 1);
    TyeAbiOpaqueHandle* token = ObjectQuiesceToken(r, object);
    if (*(SourceRoot**)object != r || !token->Provider || memcmp(&q, token, sizeof(q))) ++r->Evidence->BadOrder;
    if (r->Evidence->Observe) r->Evidence->Observe(r->Evidence->Host, 10);
    if (r->Evidence->QuiesceMode == 11 && r->Evidence->Commits == 2) return 0;
    if (r->Evidence->CommitFailures) { --r->Evidence->CommitFailures; return 0; }
    memset(token, 0, sizeof(*token));
    return 1;
}
static uint32_t TYE_ABI_CALL SourceAbort(void* p, void* object, TyeAbiOpaqueHandle q, TyeAbiModuleError* e) {
    SourceRoot* r = p; (void)e;
    if (!r->Evidence->QuiesceMode) return 1;
    ++r->Evidence->Aborts;
    LocationRecordFinish(r->Evidence, object, 0);
    TyeAbiOpaqueHandle* token = ObjectQuiesceToken(r, object);
    if (*(SourceRoot**)object != r || !token->Provider || memcmp(&q, token, sizeof(q))) ++r->Evidence->BadOrder;
    if (r->Evidence->Observe) r->Evidence->Observe(r->Evidence->Host, 11);
    if (r->Evidence->QuiesceMode == 6 && e)
        strcpy(e->Code, "world.location_quiesce_pending");
    if (r->Evidence->QuiesceMode == 6 || (r->Evidence->QuiesceMode >= 12 &&
        r->Evidence->PreparedObjects[0] == (uintptr_t)object) ||
        (r->Evidence->QuiesceMode == 16 && r->Evidence->Aborts == 3)) return 0;
    memset(token, 0, sizeof(*token));
    return 1;
}
static uint32_t TYE_ABI_CALL SourceCapture(void* p, const void* object, TyeAbiStateWriter* w, TyeAbiModuleError* e) {
    SourceRoot* r = p; const uint8_t value = 73; (void)e;
    if (!r->Evidence->QuiesceMode) return 0;
    ++r->Evidence->Captures;
    if (*(SourceRoot* const*)object != r) ++r->Evidence->BadOrder;
    if (r->Evidence->Observe) r->Evidence->Observe(r->Evidence->Host, 9);
    if (r->Evidence->QuiesceMode == 5) return 0;
    { const uint32_t written = w->Write(w->Context, &value, sizeof(value));
      return r->Evidence->QuiesceMode == 9 ? 1 : written; }
}
static uint32_t TYE_ABI_CALL SourceRestore(void* p, void* object, const TyeAbiStateReader* r, TyeAbiModuleError* e) {
    SourceRoot* root = p; (void)e;
    if (root->Evidence->Ordinary || root->Evidence->Installation) {
        ++root->Evidence->Restores;
        if (*(SourceRoot**)object != root ||
            !((!r->Size && !r->Data) ||
                (root->Evidence->QuiesceMode && r->Size == 1 && r->Data)))
            ++root->Evidence->BadOrder;
        if (root->Evidence->Installation && (!root->Evidence->Binds ||
            root->Evidence->Releases != root->Evidence->Snapshots)) ++root->Evidence->BadOrder;
        if (root->Evidence->Installation && root->Evidence->Observe) root->Evidence->Observe(root->Evidence->Host, 7);
        return 1;
    }
    if (!root->Evidence->Candidate) return 0;
    ++root->Evidence->Restores;
    if (*(SourceRoot**)object != root || !root->ObjectHost || !root->Evidence->Binds ||
        root->Evidence->Releases != 1 || r->Size > 1 || (r->Size == 0 && r->Data != 0)) ++root->Evidence->BadOrder;
    root->RestoredValue = r->Size ? *(const uint8_t*)r->Data : 0;
    root->Evidence->RestoredValue = root->RestoredValue;
    if (root->Evidence->Observe) root->Evidence->Observe(root->Evidence->Host, 7);
    return root->Evidence->RestoreMode != 3 && root->Evidence->RestoreMode != 5;
}
static TyeAbiCommandResult TYE_ABI_CALL SourceRun(void* p, const TyeAbiCommandRunHostApi* host) {
    (void)host; TyeAbiCommandResult result = {0}; result.StructSize = sizeof(result);
    SourceRoot* r = *(SourceRoot**)p;
    if (!r->Evidence->Live || ((r->Evidence->Topology || r->Evidence->Installation) ? r->Evidence->Releases != r->Evidence->Snapshots : r->Evidence->Releases != 1)) ++r->Evidence->BadOrder;
    ++r->Evidence->Runs;
    LocationProjectTrace("run", r->Evidence);
    if (r->Evidence->Candidate && r->RestoredValue != (r->Evidence->RestoreMode == 0 ? 42u : 0u)) ++r->Evidence->BadOrder;
    if (r->Evidence->Observe) r->Evidence->Observe(r->Evidence->Host, 4);
    if (r->Evidence->RuntimeFailure == 4) {
        result.Status = TYE_ABI_COMMAND_FAILURE; result.Severity = 3; result.FailureImpact = 3;
        result.Code = (TyeAbiStringView){"fixture.named_fatal", 19};
        result.Message = (TyeAbiStringView){"fatal before cancel finish", 26};
    }
    return result;
}
static uint32_t TYE_ABI_CALL SourceCommandBind(void* p, const TyeAbiCommandBindHostApi* host, TyeAbiModuleError* error) {
    (void)host; (void)error; SourceRoot* r = *(SourceRoot**)p;
    if (!r->Evidence->Live || ((r->Evidence->Topology || r->Evidence->Installation) ? r->Evidence->Releases != r->Evidence->Snapshots : r->Evidence->Releases != 1)) ++r->Evidence->BadOrder;
    ++r->Evidence->CommandBinds;
    if (r->Evidence->Observe) r->Evidence->Observe(r->Evidence->Host, 3);
    if (r->Evidence->Mixed && r->Evidence->RuntimeFailure == 2 && error) {
        strcpy(error->Code, "fixture.mixed_bind_rejected");
        strcpy(error->Message, "The selected mixed-generation Command rejected Bind.");
    }
    return r->Evidence->RuntimeFailure != 2;
}
static uint32_t TYE_ABI_CALL SourceOldSnapshot(void* p, uint32_t version, uint64_t hash, TyePlanViewV1* out, uint32_t bytes, TyeAbiModuleError* error) {
    if (!p || !out || version != 1 || hash != TYE_PLAN_VIEW_HASH || bytes < sizeof(*out)) return 0;
    SourceRoot* r = p; (void)error;
    if (r->Evidence->Failure == 2) return 0;
    ++r->Evidence->Snapshots;
    if (r->Evidence->Candidate && r->Evidence->Binds != (r->Evidence->Control && !r->Evidence->Launcher ? 0u : 1u)) ++r->Evidence->BadOrder;
    *out = (TyePlanViewV1){0}; out->StructSize = sizeof(*out); out->InterfaceVersion = 1;
    out->ContractHash = TYE_PLAN_VIEW_HASH; out->Revision = r->Evidence->Failure == 3 ? 0 : 1;
    out->Name = (TyeAbiStringView){"source", 6}; out->Hosts = &r->Host; out->HostCount = 1;
    out->Commands = &r->OldCommand; out->CommandCount = 1;
    if (r->Evidence->Ordinary && r->Evidence->ControlBorrow) {
        BorrowObject* object = r->OldCommand.Context;
        for (unsigned i = 0; i != 2; ++i) {
            r->OrdinaryCommands[i] = r->OldCommand;
            r->OrdinaryCommands[i].Identity.Slot = i;
            r->OrdinaryCommands[i].Context = &object->Commands[i];
            r->OrdinaryCommands[i].Bind = BorrowBind;
            r->OrdinaryCommands[i].Run = BorrowRun;
        }
        r->TopologyDependency = (TyePlanDependencyV1){sizeof(TyePlanDependencyV1), 1, TYE_PLAN_DEPENDENCY_HASH,
            r->OrdinaryCommands[1].Identity, r->OrdinaryCommands[0].Identity, 0, 0};
        const int active = !object->Provider || OrdinaryProviderRebuilt;
        out->Commands = r->OrdinaryCommands; out->CommandCount = active ? 2 : 0;
        out->Dependencies = &r->TopologyDependency; out->DependencyCount = active ? 1 : 0;
    }
    if (r->Evidence->Observe) r->Evidence->Observe(r->Evidence->Host, 1);
    return 1;
}
static uint32_t TYE_ABI_CALL SourceNewSnapshot(void* p, uint32_t version, uint64_t hash, TyeLocationPlanViewV1* out, uint32_t bytes, TyeAbiModuleError* error) {
    if (!p || !out || version != 1 || hash != TYE_LOCATION_PLAN_VIEW_HASH || bytes < sizeof(*out)) return 0;
    TyePlanViewV1 old; SourceRoot* r = p;
    if (!SourceOldSnapshot(p, 1, TYE_PLAN_VIEW_HASH, &old, sizeof(old), error)) return 0;
    *out = (TyeLocationPlanViewV1){0}; out->StructSize = sizeof(*out); out->InterfaceVersion = 1;
    out->ContractHash = TYE_LOCATION_PLAN_VIEW_HASH; out->Revision = old.Revision;
    out->Name = old.Name; out->Hosts = old.Hosts; out->HostCount = 1; out->Commands = &r->NewCommand; out->CommandCount = 1;
    if (r->Evidence->Topology) {
        r->TopologyCommands[0] = r->NewCommand; r->TopologyCommands[1] = r->NewCommand;
        r->TopologyCommands[1].Identity.Slot = 1;
        if (r->Evidence->ControlBorrow) {
            BorrowObject* object = r->NewCommand.Context;
            for (unsigned i = 0; i != 2; ++i) {
                r->TopologyCommands[i].Context = &object->Commands[i];
                r->TopologyCommands[i].Bind = BorrowBind; r->TopologyCommands[i].Run = BorrowRun;
            }
        }
        r->TopologyDependency = (TyePlanDependencyV1){sizeof(TyePlanDependencyV1), 1, TYE_PLAN_DEPENDENCY_HASH,
            r->TopologyCommands[1].Identity, r->TopologyCommands[0].Identity, 0, 0};
        out->Commands = r->TopologyCommands; out->CommandCount = 2;
        out->Dependencies = &r->TopologyDependency; out->DependencyCount = 1;
        if (r->Evidence->ControlBorrow && ((BorrowObject*)r->NewCommand.Context)->Provider) {
            out->CommandCount = 0; out->DependencyCount = 0;
        }
    }
    return 1;
}
static void SourceReleased(SourceRoot* r) {
    if (r->Evidence->Observe) r->Evidence->Observe(r->Evidence->Host, 2);
    ++r->Evidence->Releases;
}
static void TYE_ABI_CALL SourceOldRelease(void* p, const TyePlanViewV1* view) { (void)view; SourceReleased(p); }
static void TYE_ABI_CALL SourceNewRelease(void* p, const TyeLocationPlanViewV1* view) { (void)view; SourceReleased(p); }
static uint32_t TYE_ABI_CALL SourceOldGet(void* p, uint32_t kind, uint64_t id, void* object, const TyeAbiHostExtensionRequest* request, void* out, uint32_t bytes, TyeAbiModuleError* error) {
    SourceRoot* r = p; (void)kind; (void)id; (void)object; (void)request; (void)bytes; (void)error;
    ++r->Evidence->GetsOld; if (r->Evidence->Failure == 1) return 0;
    r->OldCommand.Context = object;
    *(TyeObjectPlanSourceV1*)out = (TyeObjectPlanSourceV1){
        {sizeof(TyeObjectPlanSourceV1), 1, TYE_MODULE_PLAN_SOURCE_ID, TYE_MODULE_PLAN_SOURCE_HASH,
         TYE_ABI_HOST_SCOPE_OBJECT, TYE_PROTOCOL_LIFETIME_OBJECT, r}, SourceOldSnapshot, SourceOldRelease};
    return 1;
}
static uint32_t TYE_ABI_CALL SourceNewGet(void* p, uint32_t kind, uint64_t id, void* object, const TyeAbiHostExtensionRequest* request, void* out, uint32_t bytes, TyeAbiModuleError* error) {
    SourceRoot* r = p; (void)kind; (void)id; (void)object; (void)request; (void)bytes; (void)error;
    ++r->Evidence->GetsNew; if (r->Evidence->Failure == 1) return 0;
    if ((!r->Evidence->ControlBorrow && (kind != r->SourceObject.ObjectKind || id != r->SourceObject.ObjectType)) || *(SourceRoot**)object != r) { ++r->Evidence->BadOrder; return 0; }
    r->NewCommand.Context = object;
    *(TyeLocationPlanSourceV1*)out = (TyeLocationPlanSourceV1){
        {sizeof(TyeLocationPlanSourceV1), 1, TYE_LOCATION_PLAN_SOURCE_ID, TYE_LOCATION_PLAN_SOURCE_HASH,
         TYE_ABI_HOST_SCOPE_OBJECT, TYE_PROTOCOL_LIFETIME_OBJECT, r}, SourceNewSnapshot, SourceNewRelease};
    return 1;
}
static void TYE_ABI_CALL SourceRootDestroy(void* p) {
    SourceRoot* r = p;
    if (r->Evidence->Live || r->Evidence->Snapshots != r->Evidence->Releases) ++r->Evidence->BadOrder;
    ++r->Evidence->RootDestroys; free(r);
}
static uint64_t SourceWordHash(const uint64_t* words, unsigned count) {
    uint64_t hash = UINT64_C(1469598103934665603);
    for (unsigned i = 0; i != count; ++i) hash = (hash ^ words[i]) * UINT64_C(1099511628211);
    return hash;
}
TYE_ABI_EXPORT uint32_t TYE_ABI_CALL TYE_LoadModuleBootstrap_v1(const TyeModuleBootstrapV1* bootstrap,
    TyeModuleRootV15* root, uint32_t bytes, TyeAbiModuleError* error) {
    if (!SourceEvidence || !LocationSourceBaseBootstrap(bootstrap, root, bytes, error)) return 0;
    if (SourceEvidence == &DefaultSourceEvidence) {
        const char* role = getenv("TYE_LOCATION_PROJECT_ROLE");
        DefaultSourceEvidence.Role = role && strcmp(role, "37") == 0 ? 37 : 0;
        if (getenv("TYE_LOCATION_PROJECT_CROSS_MODULE")) {
            DefaultSourceEvidence.ControlBorrow = 1;
            DefaultSourceEvidence.StaticControl = getenv("TYE_LOCATION_PROJECT_CROSS_STATIC") != NULL;
            DefaultSourceEvidence.StaticMultiRead = getenv("TYE_LOCATION_PROJECT_CROSS_STATIC_MULTI_READ") != NULL;
            DefaultSourceEvidence.Topology = 1;
            DefaultSourceEvidence.CrossModule = 1;
            DefaultSourceEvidence.CrossWorldDenied = getenv("TYE_LOCATION_PROJECT_CROSS_WORLD_DENIED") != NULL;
            DefaultSourceEvidence.BindDenialExpected = DefaultSourceEvidence.CrossWorldDenied ||
                getenv("TYE_LOCATION_PROJECT_CONSUMER_ROLE_37") != NULL;
            DefaultSourceEvidence.BindDenialFatal =
                getenv("TYE_LOCATION_PROJECT_BIND_DENIAL_FATAL") != NULL;
            if (getenv("TYE_LOCATION_PROJECT_CONSUMER_ROLE_37"))
                DefaultSourceEvidence.Role = 37;
        }
    }
    SourceRoot* r = calloc(1, sizeof(*r)); if (!r) return 0;
    r->Evidence = SourceEvidence; r->Metadata = Descriptor; r->MetadataTable = MetadataProtocol;
    if (r->Evidence->CrossModule) {
        r->Dependency = (TyeAbiDependencyDescriptor){sizeof(r->Dependency), 0,
            {"fixture.location.sdk", 20}, {"1.0.0", 5}, {"2.0.0", 5}, {0, 0}};
        r->Metadata.Dependencies = &r->Dependency;
        r->Metadata.DependencyCount = 1;
    }
    r->MetadataTable.Descriptor = &r->Metadata; r->Object = Systems[0];
    r->Object.Size = sizeof(SourceObject); r->Object.Alignment = _Alignof(SourceObject);
    r->Object.Lifecycle.Context = r; r->Object.Lifecycle.Construct = SourceConstruct;
    r->Object.Lifecycle.Bind = SourceBind; r->Object.Lifecycle.Destroy = SourceDestroy;
    /* No unused state callbacks may interpret this fixture's smaller object. */
    r->Object.Lifecycle.PrepareQuiesce = SourcePrepare; r->Object.Lifecycle.CommitQuiesce = SourceCommit;
    r->Object.Lifecycle.AbortQuiesce = SourceAbort; r->Object.Lifecycle.Capture = SourceCapture; r->Object.Lifecycle.Restore = SourceRestore;
    r->Metadata.Systems = &r->Object;
    if (r->Evidence->Control) {
        r->Metadata.Systems = NULL; r->Metadata.SystemCount = 0;
        r->Metadata.Controls = &r->Object; r->Metadata.ControlCount = 1;
        r->Metadata.Contracts.ExportedSystemCount = 0; r->Metadata.Contracts.ExportedSystemHash = 0;
    } else {
        uint64_t h = UINT64_C(1469598103934665603);
        const uint64_t v[] = {r->Object.Type, r->Object.ContractHash, r->Object.Size, r->Object.Alignment};
        for (unsigned i = 0; i != 4; ++i) h = (h ^ v[i]) * UINT64_C(1099511628211);
        r->Metadata.Contracts.ExportedSystemHash = h;
    }
    r->Entries[0] = Protocols[0]; r->Entries[0].Table = &r->MetadataTable;
    r->Old = PlanProtocol; r->Old.Header.Context = r; r->Old.GetSource = SourceOldGet;
    r->OldDeclaration = PlanDeclaration;
    r->OldDeclaration.MinSourceSnapshotBytes = 256; r->OldDeclaration.MinGenerationPlanBytes = 1024;
    r->OldDeclaration.MinSourceRecords = 2; r->OldDeclaration.MinGenerationRecords = 8;
    r->Old.Declaration = &r->OldDeclaration;
    r->Declaration = (TyeLocationSourceDeclarationV1){sizeof(r->Declaration), 1, TYE_LOCATION_SOURCE_DECLARATION_HASH,
        TYE_LOCATION_PLAN_SOURCE_ID, TYE_LOCATION_PLAN_SOURCE_HASH, 1, sizeof(TyeLocationPlanSourceV1),
        TYE_LOCATION_PLAN_VIEW_HASH, 1, sizeof(TyeLocationPlanViewV1), 256, 1024, 2, 8};
    if (r->Evidence->Launcher) {
        r->Metadata.Kind = TYE_ABI_RUNTIME_MODULE_KIND_LAUNCHER;
        r->Metadata.Systems = NULL; r->Metadata.SystemCount = 0;
        r->Metadata.Contracts.ExportedSystemCount = 0; r->Metadata.Contracts.ExportedSystemHash = 0;
        r->Object.Construction = TYE_ABI_CONSTRUCTION_HOST_INJECTED;
        r->Object.PlanRole = TYE_PLAN_ROLE_NONE;
        r->Metadata.Controls = &r->Object; r->Metadata.ControlCount = 1;
        r->Launcher = (TyeLauncherDescriptorV2){0};
        r->Launcher.StructSize = sizeof(r->Launcher); r->Launcher.DescriptorVersion = 1;
        r->Launcher.DescriptorHash = 711; r->Launcher.Launcher = r->Object.Type;
        r->Launcher.Control = r->Object.Type; r->Launcher.Name = (TyeAbiStringView){"launcher", 8};
        r->Launcher.BindingContractVersion = 1; r->Launcher.BindingContractHash = 712;
        r->Launcher.RequiredPort = 713; r->Launcher.Construction = TYE_ABI_CONSTRUCTION_HOST_INJECTED;
        if (r->Evidence->Installation) r->Launcher.Activation = TYE_ABI_LAUNCHER_ALWAYS_ACTIVE;
        r->Launcher.Size = r->Object.Size; r->Launcher.Alignment = r->Object.Alignment;
        r->Launcher.PlanRole = TYE_PLAN_ROLE_PLAN; r->Launcher.Lifecycle = r->Object.Lifecycle;
        r->Metadata.Launchers = &r->Launcher; r->Metadata.LauncherCount = 1;
        r->Port = (TyeAbiHostPortDescriptor){0};
        r->Port.StructSize = sizeof(r->Port); r->Port.DescriptorVersion = 1; r->Port.ContractHash = 714;
        r->Port.Port = 713; r->Port.Name = (TyeAbiStringView){"port", 4}; r->Port.ProviderObject = r->Object.Type;
        r->Port.Scope = TYE_ABI_OBJECT_SCOPE_STATIC; r->Port.ContractVersion = 1;
        r->Port.CommandFormatVersion = 1; r->Port.CommandFormatHash = 715;
        r->Requirement = (TyeAbiHostPortRequirementDescriptor){0};
        r->Requirement.StructSize = sizeof(r->Requirement); r->Requirement.DescriptorVersion = 1;
        r->Requirement.ContractHash = 714; r->Requirement.Port = 713; r->Requirement.Name = r->Port.Name;
        r->Requirement.ConsumerObject = r->Object.Type; r->Requirement.Scope = TYE_ABI_OBJECT_SCOPE_STATIC;
        if (r->Evidence->Installation) {
            /* A published pairing uses distinct author types; the observation
               fixture's equal ids would also declare a requirement on Launcher. */
            r->Provider = r->Object; r->Provider.Type = r->Object.Type + 1;
            r->Metadata.Controls = &r->Provider;
            r->Launcher.Control = r->Provider.Type;
            r->Requirement.ConsumerObject = r->Provider.Type;
        }
        r->Requirement.ContractVersion = 1; r->Requirement.CommandFormatVersion = 1; r->Requirement.CommandFormatHash = 715;
        r->Metadata.HostPorts = &r->Port; r->Metadata.HostPortCount = 1;
        r->Metadata.RequiredHostPorts = &r->Requirement; r->Metadata.RequiredHostPortCount = 1;
        const uint64_t portWords[] = {713, r->Object.Type, TYE_ABI_OBJECT_SCOPE_STATIC, 0, 1, 1, 714, 715};
        const uint64_t requiredWords[] = {713, r->Requirement.ConsumerObject, TYE_ABI_OBJECT_SCOPE_STATIC, 0, 1, 1, 714, 715};
        const uint64_t launcherWords[] = {r->Launcher.Launcher, r->Launcher.Control, 1, 1, 711, 712, 713, 0, r->Launcher.Activation};
        r->Metadata.Contracts.ExportedHostPortCount = 1; r->Metadata.Contracts.ExportedHostPortHash = SourceWordHash(portWords, 8);
        r->Metadata.Contracts.RequiredHostPortCount = 1; r->Metadata.Contracts.RequiredHostPortHash = SourceWordHash(requiredWords, 8);
        r->Metadata.Contracts.LauncherPairingCount = 1; r->Metadata.Contracts.LauncherPairingHash = SourceWordHash(launcherWords, 9);
    }
    r->SourceObject = (TyeLocationSourceObjectV1){r->Evidence->Launcher ? TYE_PLAN_OBJECT_LAUNCHER :
        r->Evidence->Control ? TYE_PLAN_OBJECT_CONTROL : TYE_PLAN_OBJECT_SYSTEM, 0, r->Object.Type};
    r->New = (TyeLocationRequirementsV1){{sizeof(r->New), 1, TYE_LOCATION_REQUIREMENTS_ID, TYE_LOCATION_REQUIREMENTS_HASH,
        TYE_ABI_HOST_SCOPE_MODULE_LOAD, TYE_PROTOCOL_LIFETIME_GENERATION, r}, &r->Declaration, NULL, 0, 1, &r->SourceObject, 0, SourceNewGet};
    if (r->Evidence->Executable || r->Evidence->Launcher) {
        r->Rule = (TyeLocationObjectRuleV1){r->SourceObject.ObjectKind, 0, r->Object.Type, r->Evidence->Failure == 10 ? 10 : r->Evidence->Role ? r->Evidence->Role : 9};
        r->New.Objects = &r->Rule; r->New.ObjectCount = 1;
    }
    r->New.DeclarationFingerprint = TyeLocationDeclarationFingerprintV1(&r->New);
    if (r->Evidence->ControlBorrow) {
        r->Object.Size = sizeof(BorrowObject); r->Object.Alignment = _Alignof(BorrowObject);
        r->Provider = r->Object; r->Provider.Type = 9901; r->Provider.ContractHash = 9902;
        r->Provider.Scope = r->Evidence->StaticControl ? TYE_ABI_OBJECT_SCOPE_STATIC : TYE_ABI_OBJECT_SCOPE_WORLD;
        r->Provider.AllowedAccess = 3; r->Provider.InterfaceVersion = 1;
        r->Provider.InterfaceSize = sizeof(BorrowApi); r->Provider.Interface = &BorrowApi;
        r->Provider.Lifecycle.Construct = BorrowProviderConstruct;
        if (!r->Evidence->CrossModule) {
            r->Metadata.Controls = &r->Provider; r->Metadata.ControlCount = 1;
            const uint64_t controlWords[] = {9901, r->Provider.Scope, 3, 1, sizeof(BorrowApi), 9902};
            r->Metadata.Contracts.ExportedControlCount = 1;
            r->Metadata.Contracts.ExportedControlHash = SourceWordHash(controlWords, 6);
        }
        const uint64_t systemWords[] = {r->Object.Type, r->Object.ContractHash, r->Object.Size, r->Object.Alignment};
        r->Metadata.Contracts.ExportedSystemHash = SourceWordHash(systemWords, 4);
        r->BorrowSources[0] = (TyeLocationSourceObjectV1){TYE_PLAN_OBJECT_CONTROL, 0, 9901};
        r->BorrowSources[1] = r->SourceObject;
        r->BorrowRules[0] = (TyeLocationObjectRuleV1){TYE_PLAN_OBJECT_CONTROL, 0, 9901, r->Evidence->Role ? r->Evidence->Role : 9};
        r->BorrowRules[1] = r->Rule;
        r->New.SourceObjects = r->Evidence->CrossModule ? &r->BorrowSources[1] : r->BorrowSources;
        r->New.SourceObjectCount = r->Evidence->CrossModule ? 1 : 2;
        r->New.Objects = r->Evidence->CrossModule ? &r->BorrowRules[1] : r->BorrowRules;
        r->New.ObjectCount = r->Evidence->CrossModule ? 1 : 2;
        r->New.DeclarationFingerprint = TyeLocationDeclarationFingerprintV1(&r->New);
    }
    uint32_t count = 1;
    if (r->Evidence->ResourceMode >= 6) {
        static const TyeAbiStringView feature = {"access-grant", 12};
        r->Metadata.AsyncPresent = 1;
        r->Metadata.Async.StructSize = sizeof(r->Metadata.Async); r->Metadata.Async.Version = 1;
        r->Metadata.Async.ContractHash = TYE_ASYNC_REQUIREMENTS_HASH;
        r->Metadata.Async.QueueDepth = 1;
        r->Metadata.Async.MaxAdmittedTasks = r->Metadata.Async.MaxExecutingTasks = r->Metadata.Async.MaxNestedDepth = 1;
        r->Metadata.Async.WorkBudgetBytes = r->Metadata.Async.ResultBudgetBytes = 4096;
        r->Metadata.Async.RequiredFeatures = &feature; r->Metadata.Async.RequiredFeatureCount = 1;
        r->Metadata.HostRequestCount = TyeAuthorHostRequestsV1(feature, TYE_PROTOCOL_REQUIRED, r->ResourceRequests, 8);
        r->Metadata.HostRequests = r->ResourceRequests;
    }
    if (r->Evidence->Mode != 1) { r->Entries[count] = Protocols[1]; r->Entries[count++].Table = &r->Old; }
    if (r->Evidence->Mode != 0) r->Entries[count++] = (TyeModuleProtocolEntryV1){sizeof(TyeModuleProtocolEntryV1), TYE_PROTOCOL_REQUIRED,
        TYE_LOCATION_REQUIREMENTS_ID, TYE_LOCATION_REQUIREMENTS_HASH, 1, sizeof(r->New), sizeof(r->New),
        TYE_ABI_HOST_SCOPE_MODULE_LOAD, TYE_PROTOCOL_LIFETIME_GENERATION, 0, &r->New};
    uint32_t scratch[32];
    if (!TyeComputeModuleDeclarationV2(&r->Metadata, r->Entries, count, r->Evidence->Mode != 1 ? &r->OldDeclaration : NULL,
        scratch, sizeof(scratch), &r->Metadata.DeclarationHash)) { free(r); return 0; }
    r->Metadata.PlanInputFingerprint = TyeComputeModulePlanInputV2(r->Metadata.DeclarationHash);
    r->Host = (TyePlanHostV1){sizeof(r->Host), 1, TYE_PLAN_HOST_HASH, 1, 0, {"root", 4}, 0, 0};
    r->OldCommand.StructSize = sizeof(r->OldCommand); r->OldCommand.DescriptorVersion = TYE_PLAN_COMMAND_VERSION;
    r->OldCommand.ContractHash = TYE_PLAN_COMMAND_HASH; r->OldCommand.Identity = (TyeAbiCommandIdentity){1, 0, 1};
    r->OldCommand.Name = (TyeAbiStringView){"work", 4}; r->OldCommand.Run = SourceRun;
    r->NewCommand.StructSize = sizeof(r->NewCommand); r->NewCommand.Version = TYE_LOCATION_PLAN_COMMAND_VERSION;
    r->NewCommand.ContractHash = TYE_LOCATION_PLAN_COMMAND_HASH; r->NewCommand.Identity = r->OldCommand.Identity;
    r->NewCommand.Name = r->OldCommand.Name; r->NewCommand.Run = SourceRun;
    if (r->Evidence->Executable || r->Evidence->Launcher) {
        r->NewCommand.PlacementKind = TYE_LOCATION_NAMED; r->NewCommand.RoleId = r->Evidence->RuntimeFailure == 1 ? 10 : r->Evidence->Role ? r->Evidence->Role : 9;
        r->NewCommand.Bind = SourceCommandBind;
    }
    root->Instance = r; root->Destroy = SourceRootDestroy; root->Protocols = r->Entries; root->ProtocolCount = count;
    return 1;
}

static uint32_t TYE_ABI_CALL MixedOldGet(void* p, uint32_t kind, uint64_t id, void* object,
    const TyeAbiHostExtensionRequest* request, void* out, uint32_t bytes, TyeAbiModuleError* error) {
    MixedSourceRoot* r = p;
    if (kind != TYE_PLAN_OBJECT_SYSTEM || id != r->Systems[2].Type) return 0;
    return SourceOldGet(r->Parts[2], kind, id, object, request, out, bytes, error);
}
static uint32_t TYE_ABI_CALL MixedNewGet(void* p, uint32_t kind, uint64_t id, void* object,
    const TyeAbiHostExtensionRequest* request, void* out, uint32_t bytes, TyeAbiModuleError* error) {
    MixedSourceRoot* r = p;
    for (unsigned i = 0; i != 2; ++i)
        if (kind == TYE_PLAN_OBJECT_SYSTEM && id == r->Systems[i].Type)
            return SourceNewGet(r->Parts[i], kind, id, object, request, out, bytes, error);
    return 0;
}
static void TYE_ABI_CALL MixedDestroy(void* p) {
    MixedSourceRoot* r = p;
    for (unsigned i = 0; i != 3; ++i) if (r->Parts[i]) SourceRootDestroy(r->Parts[i]);
    free(r);
}
TYE_ABI_EXPORT uint32_t TYE_ABI_CALL OpenMixedLocationSource(const TyeModuleBootstrapV1* bootstrap,
    TyeModuleRootV15* root, LocationSourceEvidence* evidence, TyeAbiModuleError* error) {
    MixedSourceRoot* r = calloc(1, sizeof(*r)); if (!r) return 0;
    for (unsigned i = 0; i != 3; ++i) {
        TyeModuleRootV15 part = {0};
        SourceEvidence = &evidence[i];
        if (!TYE_LoadModuleBootstrap_v1(bootstrap, &part, sizeof(part), error)) { MixedDestroy(r); return 0; }
        r->Parts[i] = part.Instance;
        r->Parts[i]->Object.Type += i;
        r->Parts[i]->SourceObject.ObjectType = r->Parts[i]->Object.Type;
        r->Systems[i] = r->Parts[i]->Object;
        const TyeAbiStringView name = i == 0 ? (TyeAbiStringView){"mixed-main", 10} :
            i == 1 ? (TyeAbiStringView){"mixed-remote", 12} : (TyeAbiStringView){"mixed-cpu", 9};
        r->Parts[i]->NewCommand.Name = r->Parts[i]->OldCommand.Name = name;
        if (i == 2) r->Parts[i]->OldCommand.Bind = SourceCommandBind;
    }
    SourceRoot* first = r->Parts[0];
    r->Metadata = first->Metadata; r->MetadataTable = first->MetadataTable;
    r->MetadataTable.Descriptor = &r->Metadata;
    r->Metadata.Systems = r->Systems; r->Metadata.SystemCount = 3;
    uint64_t words[12];
    for (unsigned i = 0; i != 3; ++i) {
        words[i * 4] = r->Systems[i].Type; words[i * 4 + 1] = r->Systems[i].ContractHash;
        words[i * 4 + 2] = r->Systems[i].Size; words[i * 4 + 3] = r->Systems[i].Alignment;
    }
    r->Metadata.Contracts.ExportedSystemCount = 3;
    r->Metadata.Contracts.ExportedSystemHash = SourceWordHash(words, 12);
    r->Ordinary = first->Old; r->Ordinary.Header.Context = r; r->Ordinary.GetSource = MixedOldGet;
    r->Locations = first->New; r->Locations.Header.Context = r; r->Locations.GetSource = MixedNewGet;
    for (unsigned i = 0; i != 2; ++i) {
        r->Sources[i] = r->Parts[i]->SourceObject;
        r->Rules[i] = r->Parts[i]->Rule; r->Rules[i].ObjectType = r->Systems[i].Type;
    }
    r->Locations.SourceObjects = r->Sources; r->Locations.SourceObjectCount = 2;
    r->Locations.Objects = r->Rules; r->Locations.ObjectCount = 2;
    r->Locations.DeclarationFingerprint = TyeLocationDeclarationFingerprintV1(&r->Locations);
    r->Entries[0] = first->Entries[0]; r->Entries[0].Table = &r->MetadataTable;
    r->Entries[1] = first->Entries[1]; r->Entries[1].Table = &r->Ordinary;
    r->Entries[2] = first->Entries[2]; r->Entries[2].Table = &r->Locations;
    uint32_t scratch[32];
    if (!TyeComputeModuleDeclarationV2(&r->Metadata, r->Entries, 3, r->Ordinary.Declaration,
        scratch, sizeof(scratch), &r->Metadata.DeclarationHash)) { MixedDestroy(r); return 0; }
    r->Metadata.PlanInputFingerprint = TyeComputeModulePlanInputV2(r->Metadata.DeclarationHash);
    *root = (TyeModuleRootV15){0}; root->StructSize = sizeof(*root);
    root->AbiVersion = TYE_MODULE_ROOT_VERSION; root->ContractHash = TYE_MODULE_ROOT_HASH;
    root->BuildId = UINT64_C(0x1300000000000001);
    root->Instance = r; root->Destroy = MixedDestroy; root->Protocols = r->Entries; root->ProtocolCount = 3;
    return 1;
}
