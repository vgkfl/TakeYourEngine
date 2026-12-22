#ifndef TYE_EXECUTION_LOCATION_C_API_H
#define TYE_EXECUTION_LOCATION_C_API_H

#include <ModuleManager/include/Interface/tye/module/ModuleProtocolCApi.h>

/* Independent v1 contracts. These declarations do not grant runtime support.
 * Host admits this required protocol through the separate Source/owner/lifecycle
 * route; the ordinary protocol selector alone is insufficient. Plan1 is unchanged.
 * LP64 only, like Root15; all outputs require the complete advertised record.
 * Failure leaves outputs untouched. Providers never write beyond their floor. */
#define TYE_LOCATION_VERSION 1u
#define TYE_LOCATION_ANY_WORKER 0u
#define TYE_LOCATION_SCHEDULER_THREAD 1u
#define TYE_LOCATION_NAMED 2u
#define TYE_LOCATION_CAPTURE_ONLY 1u
#define TYE_LOCATION_SCOPE_HOST 256u
#define TYE_LOCATION_LIFETIME_REGISTRATION 256u
#define TYE_LOCATION_LIFETIME_DIRECTORY 257u
#define TYE_LOCATION_READY 1u
#define TYE_LOCATION_CLOSING 2u
#define TYE_LOCATION_EXITED 3u
#define TYE_LOCATION_HEALTHY 1u
#define TYE_LOCATION_BLOCKED 2u
#define TYE_LOCATION_SOURCE_NONE 0u
#define TYE_LOCATION_SOURCE_PLAN1 1u
#define TYE_LOCATION_SOURCE_PLACEMENT1 2u

#define TYE_LOCATION_SOURCE_DECLARATION_ID UINT64_C(0xd1969d951da85a2d)
#define TYE_LOCATION_SOURCE_DECLARATION_SPEC "tye.execution-location.source-declaration/1;lp64;align8;size80;size:u32,version:u32,hash:u64,source-id:u64,source-hash:u64,source-version:u32,source-floor:u32,view-hash:u64,view-version:u32,view-floor:u32,min-snapshot:u64,min-generation:u64,min-snapshot-records:u32,min-generation-records:u32;full-output-floor;call=TYE_ABI_CALL"
#define TYE_LOCATION_SOURCE_DECLARATION_HASH UINT64_C(0x37a70b0ee1a53d3e)

#define TYE_LOCATION_OBJECT_RULE_ID UINT64_C(0x1993e70ad8d46357)
#define TYE_LOCATION_OBJECT_RULE_SPEC "tye.execution-location.object-rule/1;lp64;align8;size24;kind:u32,flags:u32,type:u64,role:u64;flags=0;role-nonzero;full-output-floor;call=TYE_ABI_CALL"
#define TYE_LOCATION_OBJECT_RULE_HASH UINT64_C(0xe2ba1d89e6348a0b)

#define TYE_LOCATION_SOURCE_OBJECT_ID UINT64_C(0x04f8dce2b6a5fda0)
#define TYE_LOCATION_SOURCE_OBJECT_SPEC "tye.execution-location.source-object/1;lp64;align8;size16;kind:u32,flags:u32,type:u64;flags=0;unique-kind-type;full-output-floor;call=TYE_ABI_CALL"
#define TYE_LOCATION_SOURCE_OBJECT_HASH UINT64_C(0x10770bf9191a024f)

#define TYE_LOCATION_REQUIREMENTS_ID TYE_MODULE_LOCATION_REQUIREMENTS_ID
#define TYE_LOCATION_REQUIREMENTS_SPEC "tye.execution-location.requirements/1;lp64;align8;size88;header40,declaration:ptr,objects:ptr,object-count:u32,source-count:u32,source-objects:ptr,fingerprint:u64,get-source:fn;required;module-load;generation;unique-source;no-fallback;full-output-floor;call=TYE_ABI_CALL"
#define TYE_LOCATION_REQUIREMENTS_HASH UINT64_C(0x8d0d91bd2656f1c8)

#define TYE_LOCATION_PLAN_COMMAND_ID UINT64_C(0x784be64a13be301e)
#define TYE_LOCATION_PLAN_COMMAND_VERSION 2u
#define TYE_LOCATION_PLAN_COMMAND_SPEC "tye.execution-location.plan-command/2;lp64;align8;size112;size:u32,version:u32,hash:u64,identity:command,name:string,placement:u32,flags:u32,role:u64,before:ptr,before-count:u32,after-count:u32,after:ptr,context:ptr,bind:fn,run:fn;full-output-floor;call=TYE_ABI_CALL;bind-host:v2;run-host:v1;preflight-before-callback"
#define TYE_LOCATION_PLAN_COMMAND_HASH UINT64_C(0x240455406ab7ff22)

#define TYE_LOCATION_PLAN_VIEW_ID UINT64_C(0x4bc485b97d8fe12c)
#define TYE_LOCATION_PLAN_VIEW_SPEC "tye.execution-location.plan-view/1;lp64;align8;size112;size:u32,version:u32,hash:u64,revision:u64,name:string,hosts:ptr,host-count:u32,command-count:u32,commands:ptr,dependencies:ptr,dependency-count:u32,export-count:u32,exports:ptr,points:ptr,point-count:u32,trigger-count:u32,triggers:ptr;full-output-floor;call=TYE_ABI_CALL"
#define TYE_LOCATION_PLAN_VIEW_HASH UINT64_C(0xb2dad694959cb8cc)

#define TYE_LOCATION_PLAN_SOURCE_ID UINT64_C(0x668f4cf850ce2d6c)
#define TYE_LOCATION_PLAN_SOURCE_SPEC "tye.execution-location.plan-source/1;lp64;align8;size56;header40,snapshot:fn(ctx,version,hash,view*,capacity,error*),release:fn(ctx,const-view*);object;release-once;full-output-floor;call=TYE_ABI_CALL"
#define TYE_LOCATION_PLAN_SOURCE_HASH UINT64_C(0xe1caf65468d2dd0c)

#define TYE_LOCATION_OBSERVATION_ID UINT64_C(0x9a469219f463f409)
#define TYE_LOCATION_OBSERVATION_SPEC "tye.execution-location.observation/1;lp64;align8;size48;size:u32,version:u32,hash:u64,role:u64,location:opaque16,is-current:u32,stop-requested:u32;full-output-floor;call=TYE_ABI_CALL"
#define TYE_LOCATION_OBSERVATION_HASH UINT64_C(0x2a2f8436238f865b)

#define TYE_LOCATION_CONTEXT_ID UINT64_C(0x99a81149128f5940)
#define TYE_LOCATION_CONTEXT_SPEC "tye.execution-location.context/1;lp64;align8;size48;header40,inspect:fn(ctx,role,observation*,capacity,error*);callback;object-or-command-bind-or-command-run;observe-only;full-output-floor;call=TYE_ABI_CALL"
#define TYE_LOCATION_CONTEXT_HASH UINT64_C(0xe7681918051b66d8)

#define TYE_LOCATION_SERVICE_ID UINT64_C(0x536767cda5e803a8)
#define TYE_LOCATION_SERVICE_SPEC "tye.execution-location.service/1;lp64;align8;size104;header40,flags:u32,reserved:u32,wake:fn(ctx,error*),poll-events:fn(ctx,max-events,deadline,serviced*,error*),capture-only:fn(ctx,max-events,deadline,serviced*,error*),probe:fn(ctx,nonce,deadline,echo*,error*),begin-stop:fn(ctx,error*),poll-exited:fn(ctx,exited*,error*),release:fn(ctx);owner-except-wake;no-business-callback;bounded;full-output-floor;call=TYE_ABI_CALL"
#define TYE_LOCATION_SERVICE_HASH UINT64_C(0xb98c84d7426a7273)

#define TYE_LOCATION_REGISTRATION_ID UINT64_C(0x836cab03825cf25c)
#define TYE_LOCATION_REGISTRATION_SPEC "tye.execution-location.registration/1;lp64;align8;size152;size:u32,version:u32,hash:u64,role:u64,queue-bytes:u64,queue-entries:u32,cleanup-entries:u32,max-idle-ns:u64,service:service104;complete-service;success-transfers;failure-caller-owns;full-output-floor;call=TYE_ABI_CALL"
#define TYE_LOCATION_REGISTRATION_HASH UINT64_C(0x26a80969c94ffa04)

#define TYE_LOCATION_DRIVE_REQUEST_ID UINT64_C(0x6393a2194c458b9f)
#define TYE_LOCATION_DRIVE_REQUEST_SPEC "tye.execution-location.drive-request/1;lp64;align8;size40;size:u32,version:u32,hash:u64,max-callbacks:u32,max-events:u32,flags:u32,reserved:u32,deadline:u64;flags=0;owner-top-level-only;full-output-floor;call=TYE_ABI_CALL"
#define TYE_LOCATION_DRIVE_REQUEST_HASH UINT64_C(0x23b599795dd3e7a8)

#define TYE_LOCATION_DRIVE_REPORT_ID UINT64_C(0x46e48ae662880268)
#define TYE_LOCATION_DRIVE_REPORT_SPEC "tye.execution-location.drive-report/1;lp64;align8;size40;size:u32,version:u32,hash:u64,callbacks:u32,events:u32,state:u32,health:u32,progress:u64;full-output-floor;call=TYE_ABI_CALL"
#define TYE_LOCATION_DRIVE_REPORT_HASH UINT64_C(0xd111402627ebe0a9)

#define TYE_LOCATION_HEALTH_ID UINT64_C(0x495be3e7fb21b63b)
#define TYE_LOCATION_HEALTH_SPEC "tye.execution-location.health/1;lp64;align8;size64;size:u32,version:u32,hash:u64,state:u32,health:u32,progress:u64,last-wake-failure:u64,queued:u32,running:u32,cleanup:u32,wake-in-flight:u32,service-in-flight:u32,reserved:u32;full-output-floor;call=TYE_ABI_CALL"
#define TYE_LOCATION_HEALTH_HASH UINT64_C(0xd15902729f13d019)

#define TYE_LOCATION_RESUME_REQUEST_ID UINT64_C(0xf11425b4e4ac694e)
#define TYE_LOCATION_RESUME_REQUEST_SPEC "tye.execution-location.resume-request/1;lp64;align8;size40;size:u32,version:u32,hash:u64,expected-failure:u64,probe-nonce:u64,deadline:u64;owner-same-generation;probe-echo;recheck-failure-under-lock;closing-drains-only;full-output-floor;call=TYE_ABI_CALL"
#define TYE_LOCATION_RESUME_REQUEST_HASH UINT64_C(0x9fd321213fc7f103)

#define TYE_LOCATION_HOST_ID UINT64_C(0x8e7eb608ba57e533)
#define TYE_LOCATION_HOST_SPEC "tye.execution-location.host/1;lp64;align8;size88;header40,register-current:fn(ctx,const-registration*,handle*,capacity,error*),drive:fn(ctx,handle,const-request*,report*,capacity,error*),request-close:fn(ctx,handle,error*),inspect:fn(ctx,handle,health*,capacity,error*),resume-current:fn(ctx,handle,const-resume*,error*),unregister:fn(ctx,handle,error*);host-only;no-module-query;accepted-before-wake;release-after-inflight;full-output-floor;call=TYE_ABI_CALL"
#define TYE_LOCATION_HOST_HASH UINT64_C(0xa04367e9e641abce)

#define TYE_LOCATION_FACTORY_ID UINT64_C(0xfc8a798ab85f8d81)
#define TYE_LOCATION_FACTORY_SPEC "tye.execution-location.factory/1;lp64;align8;size48;header40,open:fn(ctx,role,service*,capacity,error*);trusted-host-only;owner;success-transfers;full-output-floor;call=TYE_ABI_CALL"
#define TYE_LOCATION_FACTORY_HASH UINT64_C(0xb1f943bd7545b7ff)

#pragma pack(push, 8)
typedef struct TyeLocationSourceDeclarationV1 {
    uint32_t StructSize, Version;
    uint64_t ContractHash, SourceInterfaceId, SourceContractHash;
    uint32_t SourceVersion, SourceMinimumPrefixBytes;
    uint64_t ViewContractHash;
    uint32_t ViewVersion, ViewMinimumPrefixBytes;
    uint64_t MinSourceSnapshotBytes, MinGenerationPlanBytes;
    uint32_t MinSourceRecords, MinGenerationRecords;
} TyeLocationSourceDeclarationV1;
typedef struct TyeLocationObjectRuleV1 {
    uint32_t ObjectKind, Flags;
    uint64_t ObjectType, RoleId;
} TyeLocationObjectRuleV1;
typedef struct TyeLocationSourceObjectV1 {
    uint32_t ObjectKind, Flags;
    uint64_t ObjectType;
} TyeLocationSourceObjectV1;
typedef struct TyeLocationRequirementsV1 {
    TyeHostTableHeaderV1 Header;
    const TyeLocationSourceDeclarationV1* Declaration;
    const TyeLocationObjectRuleV1* Objects;
    uint32_t ObjectCount, SourceObjectCount;
    const TyeLocationSourceObjectV1* SourceObjects;
    uint64_t DeclarationFingerprint;
    uint32_t (TYE_ABI_CALL *GetSource)(void*, uint32_t, uint64_t, void*,
        const TyeAbiHostExtensionRequest*, void*, uint32_t, TyeAbiModuleError*);
} TyeLocationRequirementsV1;
typedef struct TyeLocationPlanCommandV2 {
    uint32_t StructSize, Version;
    uint64_t ContractHash;
    TyeAbiCommandIdentity Identity;
    TyeAbiStringView Name;
    uint32_t PlacementKind, Flags;
    uint64_t RoleId;
    const TyePlanPointRefV1* Before;
    uint32_t BeforeCount, AfterCount;
    const TyePlanPointRefV1* After;
    void* Context;
    uint32_t (TYE_ABI_CALL *Bind)(void*, const TyeAbiCommandBindHostApi*, TyeAbiModuleError*);
    TyeAbiCommandResult (TYE_ABI_CALL *Run)(void*, const TyeAbiCommandRunHostApi*);
} TyeLocationPlanCommandV2;
typedef struct TyeLocationPlanViewV1 {
    uint32_t StructSize, InterfaceVersion;
    uint64_t ContractHash, Revision;
    TyeAbiStringView Name;
    const TyePlanHostV1* Hosts;
    uint32_t HostCount, CommandCount;
    const TyeLocationPlanCommandV2* Commands;
    const TyePlanDependencyV1* Dependencies;
    uint32_t DependencyCount, ExportCount;
    const TyePlanExportV1* Exports;
    const TyePlanPointV1* Points;
    uint32_t PointCount, TriggerCount;
    const TyePlanTriggerV1* Triggers;
} TyeLocationPlanViewV1;
typedef struct TyeLocationPlanSourceV1 {
    TyeHostTableHeaderV1 Header;
    uint32_t (TYE_ABI_CALL *Snapshot)(void*, uint32_t, uint64_t,
        TyeLocationPlanViewV1*, uint32_t, TyeAbiModuleError*);
    void (TYE_ABI_CALL *ReleaseSnapshot)(void*, const TyeLocationPlanViewV1*);
} TyeLocationPlanSourceV1;
typedef struct TyeLocationObservationV1 {
    uint32_t StructSize, Version;
    uint64_t ContractHash, RoleId;
    TyeAbiOpaqueHandle Location;
    uint32_t IsCurrent, StopRequested;
} TyeLocationObservationV1;
typedef struct TyeLocationContextV1 {
    TyeHostTableHeaderV1 Header;
    uint32_t (TYE_ABI_CALL *Inspect)(void*, uint64_t, TyeLocationObservationV1*,
        uint32_t, TyeAbiModuleError*);
} TyeLocationContextV1;

/* Host-only service/driver/factory: never returned by module QueryExtension.
 * Wake is thread-safe/nonblocking; all other service callbacks run on owner.
 * CaptureEventsOnly is optional and must not call any business callback.
 * Probe must echo a nonzero nonce only after checking its durable wake source.
 * Deadline uses Host monotonic nanoseconds. No callback is forcibly preempted. */
typedef struct TyeLocationServiceV1 {
    TyeHostTableHeaderV1 Header;
    uint32_t ServiceFlags, Reserved;
    uint32_t (TYE_ABI_CALL *Wake)(void*, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *PollEvents)(void*, uint32_t, uint64_t, uint32_t*, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *CaptureEventsOnly)(void*, uint32_t, uint64_t, uint32_t*, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *Probe)(void*, uint64_t, uint64_t, uint64_t*, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *BeginStop)(void*, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *PollExited)(void*, uint32_t*, TyeAbiModuleError*);
    void (TYE_ABI_CALL *Release)(void*);
} TyeLocationServiceV1;
typedef struct TyeLocationRegistrationV1 {
    uint32_t StructSize, Version;
    uint64_t ContractHash, RoleId, QueueBytes;
    uint32_t QueueEntries, CleanupEntries;
    uint64_t MaxIdleSliceNs;
    TyeLocationServiceV1 Service;
} TyeLocationRegistrationV1;
typedef struct TyeLocationDriveRequestV1 {
    uint32_t StructSize, Version;
    uint64_t ContractHash;
    uint32_t MaxCallbacks, MaxEvents, Flags, Reserved;
    uint64_t DeadlineNs;
} TyeLocationDriveRequestV1;
typedef struct TyeLocationDriveReportV1 {
    uint32_t StructSize, Version;
    uint64_t ContractHash;
    uint32_t Callbacks, Events, State, Health;
    uint64_t ProgressRevision;
} TyeLocationDriveReportV1;
typedef struct TyeLocationHealthV1 {
    uint32_t StructSize, Version;
    uint64_t ContractHash;
    uint32_t State, Health;
    uint64_t ProgressRevision, LastWakeFailureRevision;
    uint32_t Queued, Running, CleanupPending, WakeInFlight, ServiceInFlight, Reserved;
} TyeLocationHealthV1;
typedef struct TyeLocationResumeRequestV1 {
    uint32_t StructSize, Version;
    uint64_t ContractHash, ExpectedFailureRevision, ProbeNonce, DeadlineNs;
} TyeLocationResumeRequestV1;
typedef struct TyeLocationHostV1 {
    TyeHostTableHeaderV1 Header;
    uint32_t (TYE_ABI_CALL *RegisterCurrent)(void*, const TyeLocationRegistrationV1*,
        TyeAbiOpaqueHandle*, uint32_t, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *Drive)(void*, TyeAbiOpaqueHandle, const TyeLocationDriveRequestV1*,
        TyeLocationDriveReportV1*, uint32_t, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *RequestClose)(void*, TyeAbiOpaqueHandle, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *Inspect)(void*, TyeAbiOpaqueHandle, TyeLocationHealthV1*,
        uint32_t, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *ResumeCurrent)(void*, TyeAbiOpaqueHandle,
        const TyeLocationResumeRequestV1*, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *Unregister)(void*, TyeAbiOpaqueHandle, TyeAbiModuleError*);
} TyeLocationHostV1;
typedef struct TyeLocationFactoryV1 {
    TyeHostTableHeaderV1 Header;
    uint32_t (TYE_ABI_CALL *Open)(void*, uint64_t, TyeLocationServiceV1*, uint32_t, TyeAbiModuleError*);
} TyeLocationFactoryV1;
#pragma pack(pop)

/* Resume linearizes on owner after Probe returns the nonce, while holding the
 * directory lock: registration/generation and ExpectedFailureRevision must
 * still match. A new failure during Probe rejects recovery; revision wrap is
 * rejected, never reused. Closing recovers draining only. No ticket revival.
 * Release closes service-call admission and waits for all in-flight leases.
 * A failed Wake never converts an already Accepted ticket to NotAdmitted. */
static inline uint32_t TyeLocationHeaderValidV1(const TyeHostTableHeaderV1* h,
    uint32_t bytes, uint64_t id, uint64_t hash, uint32_t scope, uint32_t lifetime) {
    return h && h->StructSize == bytes && h->InterfaceVersion == 1 &&
        h->InterfaceId == id && h->ContractHash == hash &&
        h->Scope == scope && h->Lifetime == lifetime;
}
static inline uint32_t TyeValidateLocationSourceDeclarationV1(
    const TyeLocationSourceDeclarationV1* d) {
    return d && d->StructSize == sizeof(*d) && d->Version == 1 &&
        d->ContractHash == TYE_LOCATION_SOURCE_DECLARATION_HASH &&
        d->SourceInterfaceId == TYE_LOCATION_PLAN_SOURCE_ID &&
        d->SourceContractHash == TYE_LOCATION_PLAN_SOURCE_HASH &&
        d->SourceVersion == 1 && d->SourceMinimumPrefixBytes == sizeof(TyeLocationPlanSourceV1) &&
        d->ViewContractHash == TYE_LOCATION_PLAN_VIEW_HASH && d->ViewVersion == 1 &&
        d->ViewMinimumPrefixBytes == sizeof(TyeLocationPlanViewV1) &&
        d->MinSourceSnapshotBytes >= sizeof(TyeLocationPlanViewV1) &&
        d->MinGenerationPlanBytes >= d->MinSourceSnapshotBytes &&
        d->MinSourceRecords && d->MinGenerationRecords >= d->MinSourceRecords;
}
static inline uint32_t TyeValidateLocationSourceRequestV1(
    const TyeAbiHostExtensionRequest* r, const void* output, uint32_t capacity) {
    return r && output && capacity >= sizeof(TyeLocationPlanSourceV1) &&
        r->StructSize == sizeof(*r) && r->MinimumVersion == 1 &&
        r->MinimumStructSize == sizeof(TyeLocationPlanSourceV1) &&
        r->InterfaceId == TYE_LOCATION_PLAN_SOURCE_ID &&
        r->ContractHash == TYE_LOCATION_PLAN_SOURCE_HASH &&
        r->Scope == TYE_ABI_HOST_SCOPE_OBJECT && !r->Reserved[0] && !r->Reserved[1];
}
static inline uint32_t TyeValidateLocationPlanSourceV1(const TyeLocationPlanSourceV1* s) {
    return s && TyeLocationHeaderValidV1(&s->Header, sizeof(*s),
        TYE_LOCATION_PLAN_SOURCE_ID, TYE_LOCATION_PLAN_SOURCE_HASH,
        TYE_ABI_HOST_SCOPE_OBJECT, TYE_PROTOCOL_LIFETIME_OBJECT) &&
        s->Snapshot && s->ReleaseSnapshot;
}
static inline uint32_t TyeValidateLocationServiceV1(const TyeLocationServiceV1* s) {
    return s && TyeLocationHeaderValidV1(&s->Header, sizeof(*s),
        TYE_LOCATION_SERVICE_ID, TYE_LOCATION_SERVICE_HASH,
        TYE_LOCATION_SCOPE_HOST, TYE_LOCATION_LIFETIME_REGISTRATION) &&
        s->Header.Context && !s->Reserved && !(s->ServiceFlags & ~TYE_LOCATION_CAPTURE_ONLY) &&
        (!!s->CaptureEventsOnly == !!(s->ServiceFlags & TYE_LOCATION_CAPTURE_ONLY)) &&
        s->Wake && s->PollEvents && s->Probe && s->BeginStop && s->PollExited && s->Release;
}
static inline uint32_t TyeValidateLocationRegistrationV1(const TyeLocationRegistrationV1* r) {
    return r && r->StructSize == sizeof(*r) && r->Version == 1 &&
        r->ContractHash == TYE_LOCATION_REGISTRATION_HASH && r->RoleId &&
        r->QueueBytes && r->QueueEntries && r->CleanupEntries &&
        r->CleanupEntries <= r->QueueEntries && r->MaxIdleSliceNs &&
        TyeValidateLocationServiceV1(&r->Service);
}
static inline uint32_t TyeValidateLocationResumeRequestV1(
    const TyeLocationResumeRequestV1* r, uint64_t nowNs) {
    return r && r->StructSize == sizeof(*r) && r->Version == 1 &&
        r->ContractHash == TYE_LOCATION_RESUME_REQUEST_HASH &&
        r->ExpectedFailureRevision && r->ProbeNonce && r->DeadlineNs > nowNs;
}

static inline uint32_t TyeValidateLocationDriveRequestV1(
    const TyeLocationDriveRequestV1* r, uint64_t nowNs) {
    return r && r->StructSize == sizeof(*r) && r->Version == 1 &&
        r->ContractHash == TYE_LOCATION_DRIVE_REQUEST_HASH &&
        !r->Flags && !r->Reserved && r->MaxCallbacks && r->MaxEvents &&
        r->DeadlineNs > nowNs;
}

static inline uint32_t TyeValidateLocationContextRequestV1(
    const TyeAbiHostExtensionRequest* r, const void* output, uint32_t capacity) {
    return r && output && capacity >= sizeof(TyeLocationContextV1) &&
        r->StructSize == sizeof(*r) && r->MinimumVersion == 1 &&
        r->MinimumStructSize == sizeof(TyeLocationContextV1) &&
        r->InterfaceId == TYE_LOCATION_CONTEXT_ID && r->ContractHash == TYE_LOCATION_CONTEXT_HASH &&
        (r->Scope == TYE_ABI_HOST_SCOPE_OBJECT || r->Scope == TYE_ABI_HOST_SCOPE_COMMAND_BIND ||
         r->Scope == TYE_ABI_HOST_SCOPE_COMMAND_RUN) && !r->Reserved[0] && !r->Reserved[1];
}

static inline uint32_t TyeValidateLocationPlanCommandV2(const TyeLocationPlanCommandV2* c) {
    return c && c->StructSize == sizeof(*c) && c->Version == TYE_LOCATION_PLAN_COMMAND_VERSION &&
        c->ContractHash == TYE_LOCATION_PLAN_COMMAND_HASH && !c->Flags && c->Run &&
        c->Identity.Host != 0 && c->Identity.Slot != TYE_ABI_INVALID_INDEX &&
        c->Identity.Generation != 0 &&
        c->PlacementKind <= TYE_LOCATION_NAMED &&
        ((c->PlacementKind == TYE_LOCATION_NAMED) == (c->RoleId != 0)) &&
        (!c->BeforeCount || c->Before) && (!c->AfterCount || c->After);
}

static inline uint32_t TyeValidateLocationHostV1(const TyeLocationHostV1* h) {
    return h && TyeLocationHeaderValidV1(&h->Header, sizeof(*h),
        TYE_LOCATION_HOST_ID, TYE_LOCATION_HOST_HASH, TYE_LOCATION_SCOPE_HOST,
        TYE_LOCATION_LIFETIME_DIRECTORY) && h->Header.Context &&
        h->RegisterCurrent && h->Drive && h->RequestClose && h->Inspect && h->ResumeCurrent && h->Unregister;
}

static inline uint32_t TyeValidateLocationFactoryV1(const TyeLocationFactoryV1* f) {
    return f && TyeLocationHeaderValidV1(&f->Header, sizeof(*f),
        TYE_LOCATION_FACTORY_ID, TYE_LOCATION_FACTORY_HASH, TYE_LOCATION_SCOPE_HOST,
        TYE_PROTOCOL_LIFETIME_GENERATION) && f->Header.Context && f->Open;
}

/* Scalar outputs (Register handle, event count, exit flag, probe echo) require
 * sizeof(TyeAbiOpaqueHandle), sizeof(uint32_t), sizeof(uint32_t), sizeof(uint64_t)
 * respectively; no partial writes. Structured outputs require full sizeof of
 * Source/View/Observation/Service/DriveReport/Health. Failed operations leave
 * the caller storage untouched, including short-prefix/capacity rejection. */

static inline uint32_t TyeValidateLocationResumeEvidenceV1(
    const TyeLocationResumeRequestV1* r, uint64_t currentFailureRevision,
    uint64_t probeEcho, uint64_t nowNs) {
    return TyeValidateLocationResumeRequestV1(r, nowNs) &&
        r->ExpectedFailureRevision == currentFailureRevision && r->ProbeNonce == probeEcho;
}

/* Bounded contract validation only, never runtime admission. Call after Host
 * admits the pointed arrays against its own byte/record limit. Metadata is
 * separately validated. Helpers below never call author code or mutate output
 * on failure. */
static inline uint32_t TyeLocationObjectPlanRoleV1(const TyeRuntimeMetadataV2* m,
    uint32_t kind, uint64_t type, uint32_t* role) {
    uint32_t i;
    if (!m || !role || !type) return 0;
    if (kind == TYE_PLAN_OBJECT_LAUNCHER) {
        for (i = 0; i < m->LauncherCount; ++i)
            if (m->Launchers[i].Launcher == type) { *role = m->Launchers[i].PlanRole; return 1; }
    } else {
        const TyeObjectDescriptorV2* objects;
        uint32_t count;
        if (kind == TYE_PLAN_OBJECT_CONTROL) { objects = m->Controls; count = m->ControlCount; }
        else if (kind == TYE_PLAN_OBJECT_SYSTEM) { objects = m->Systems; count = m->SystemCount; }
        else return 0;
        for (i = 0; i < count; ++i)
            if (objects[i].Type == type) { *role = objects[i].PlanRole; return 1; }
    }
    return 0;
}
static inline uint32_t TyeLocationHasSourceV1(const TyeLocationRequirementsV1* p,
    uint32_t kind, uint64_t type) {
    uint32_t i;
    for (i = 0; i < p->SourceObjectCount; ++i)
        if (p->SourceObjects[i].ObjectKind == kind && p->SourceObjects[i].ObjectType == type) return 1;
    return 0;
}

/* Canonical placement identity v1: FNV seed and multiplier match the protocol
 * hashes. Every scalar below is encoded as eight little-endian bytes, including
 * counts/versions. Arrays use the required kind/type sort. No pointer, padding,
 * runtime grant or Host selection enters this declaration identity. */
static inline uint64_t TyeLocationIdentityWordV1(uint64_t hash, uint64_t value) {
    uint32_t i;
    for (i = 0; i < 8; ++i) {
        hash ^= (uint8_t)value; hash *= UINT64_C(1099511628211); value >>= 8;
    }
    return hash;
}
/* Requires validated arrays and declaration; validation does not recursively
 * call this function. Author and loader independently apply the same encoding. */
static inline uint64_t TyeLocationDeclarationFingerprintV1(const TyeLocationRequirementsV1* p) {
    uint64_t h = TyeProtocolContractHash("tye.execution-location.declaration-canonical/1");
    uint32_t i;
    const TyeLocationSourceDeclarationV1* d = p->Declaration;
#define TYE_LOCATION_ID_WORD(v) h = TyeLocationIdentityWordV1(h, (uint64_t)(v))
    TYE_LOCATION_ID_WORD(TYE_LOCATION_REQUIREMENTS_HASH);
    TYE_LOCATION_ID_WORD(d != NULL);
    if (d) {
        TYE_LOCATION_ID_WORD(d->StructSize); TYE_LOCATION_ID_WORD(d->Version);
        TYE_LOCATION_ID_WORD(d->ContractHash); TYE_LOCATION_ID_WORD(d->SourceInterfaceId);
        TYE_LOCATION_ID_WORD(d->SourceContractHash); TYE_LOCATION_ID_WORD(d->SourceVersion);
        TYE_LOCATION_ID_WORD(d->SourceMinimumPrefixBytes); TYE_LOCATION_ID_WORD(d->ViewContractHash);
        TYE_LOCATION_ID_WORD(d->ViewVersion); TYE_LOCATION_ID_WORD(d->ViewMinimumPrefixBytes);
        TYE_LOCATION_ID_WORD(d->MinSourceSnapshotBytes); TYE_LOCATION_ID_WORD(d->MinGenerationPlanBytes);
        TYE_LOCATION_ID_WORD(d->MinSourceRecords); TYE_LOCATION_ID_WORD(d->MinGenerationRecords);
    }
    TYE_LOCATION_ID_WORD(p->ObjectCount);
    for (i = 0; i < p->ObjectCount; ++i) {
        TYE_LOCATION_ID_WORD(p->Objects[i].ObjectKind); TYE_LOCATION_ID_WORD(p->Objects[i].Flags);
        TYE_LOCATION_ID_WORD(p->Objects[i].ObjectType); TYE_LOCATION_ID_WORD(p->Objects[i].RoleId);
    }
    TYE_LOCATION_ID_WORD(p->SourceObjectCount);
    for (i = 0; i < p->SourceObjectCount; ++i) {
        TYE_LOCATION_ID_WORD(p->SourceObjects[i].ObjectKind); TYE_LOCATION_ID_WORD(p->SourceObjects[i].Flags);
        TYE_LOCATION_ID_WORD(p->SourceObjects[i].ObjectType);
    }
#undef TYE_LOCATION_ID_WORD
    return h ? h : 1;
}
static inline uint32_t TyeValidateLocationRequirementsV1(const TyeLocationRequirementsV1* p,
    const TyeRuntimeMetadataV2* metadata, uint32_t admittedRecords) {
    uint32_t i, role;
    if (!p || !TyeLocationHeaderValidV1(&p->Header, sizeof(*p),
        TYE_LOCATION_REQUIREMENTS_ID, TYE_LOCATION_REQUIREMENTS_HASH,
        TYE_ABI_HOST_SCOPE_MODULE_LOAD, TYE_PROTOCOL_LIFETIME_GENERATION) ||
        !p->DeclarationFingerprint || p->ObjectCount > admittedRecords ||
        p->SourceObjectCount > admittedRecords - p->ObjectCount ||
        (p->ObjectCount && !p->Objects) || (p->SourceObjectCount && !p->SourceObjects) ||
        (!p->ObjectCount && !p->SourceObjectCount)) return 0;
    if (p->SourceObjectCount) {
        if (!p->GetSource || !TyeValidateLocationSourceDeclarationV1(p->Declaration)) return 0;
    } else if (p->Declaration || p->GetSource) return 0;
    for (i = 0; i < p->SourceObjectCount; ++i) {
        const TyeLocationSourceObjectV1* o = &p->SourceObjects[i];
        if (o->Flags || !TyeLocationObjectPlanRoleV1(metadata, o->ObjectKind, o->ObjectType, &role) ||
            role != TYE_PLAN_ROLE_PLAN) return 0;
        if (i && (p->SourceObjects[i-1].ObjectKind > o->ObjectKind ||
            (p->SourceObjects[i-1].ObjectKind == o->ObjectKind &&
             p->SourceObjects[i-1].ObjectType >= o->ObjectType))) return 0;
    }
    for (i = 0; i < p->ObjectCount; ++i) {
        const TyeLocationObjectRuleV1* o = &p->Objects[i];
        if (o->Flags || !o->RoleId ||
            !TyeLocationObjectPlanRoleV1(metadata, o->ObjectKind, o->ObjectType, &role) ||
            (role != TYE_PLAN_ROLE_NONE && role != TYE_PLAN_ROLE_PLAN) ||
            (role == TYE_PLAN_ROLE_PLAN && !TyeLocationHasSourceV1(p, o->ObjectKind, o->ObjectType))) return 0;
        if (i && (p->Objects[i-1].ObjectKind > o->ObjectKind ||
            (p->Objects[i-1].ObjectKind == o->ObjectKind &&
             p->Objects[i-1].ObjectType >= o->ObjectType))) return 0;
    }
    return p->DeclarationFingerprint == TyeLocationDeclarationFingerprintV1(p);
}
static inline uint32_t TyeSelectLocationObjectSourceV1(const TyeLocationRequirementsV1* location,
    const TyeObjectPlanProtocolV1* oldPlan, uint32_t kind, uint64_t type, uint32_t planRole,
    uint32_t* selected) {
    uint32_t choice;
    if (!selected || !type || kind < TYE_PLAN_OBJECT_CONTROL || kind > TYE_PLAN_OBJECT_LAUNCHER ||
        (planRole != TYE_PLAN_ROLE_NONE && planRole != TYE_PLAN_ROLE_PLAN)) return 0;
    if (location && TyeLocationHasSourceV1(location, kind, type)) {
        if (planRole != TYE_PLAN_ROLE_PLAN) return 0;
        choice = TYE_LOCATION_SOURCE_PLACEMENT1;
    } else if (planRole == TYE_PLAN_ROLE_NONE) choice = TYE_LOCATION_SOURCE_NONE;
    else {
        if (!oldPlan || !oldPlan->GetSource || !TyeValidatePlanDeclarationV1(oldPlan->Declaration)) return 0;
        choice = TYE_LOCATION_SOURCE_PLAN1;
    }
    *selected = choice;
    return 1;
}

/* Inspect one already bounded directory entry. This is a structural check,
 * not permission to instantiate: Host must also complete Source/budget admission
 * and route every object lifecycle callback through its original owner. */
static inline uint32_t TyeValidateLocationRequirementsEntryV1(
    const TyeModuleProtocolEntryV1* e, const TyeRuntimeMetadataV2* metadata,
    uint32_t admittedRecords) {
    return e && e->StructSize == sizeof(*e) && e->Flags == TYE_PROTOCOL_REQUIRED &&
        e->InterfaceId == TYE_LOCATION_REQUIREMENTS_ID &&
        e->ContractHash == TYE_LOCATION_REQUIREMENTS_HASH && e->InterfaceVersion == 1 &&
        e->MinimumPrefixSize == sizeof(TyeLocationRequirementsV1) &&
        e->TableBytes == sizeof(TyeLocationRequirementsV1) &&
        e->Scope == TYE_ABI_HOST_SCOPE_MODULE_LOAD && e->Lifetime == TYE_PROTOCOL_LIFETIME_GENERATION &&
        !e->Reserved && e->Table && TyeValidateLocationRequirementsV1(
            (const TyeLocationRequirementsV1*)e->Table, metadata, admittedRecords);
}
/* One aggregate floor, not one reservation per object. Runtime reservation is
 * performed by the Host ledger, not by these pure checked arithmetic helpers. */
static inline uint32_t TyeLocationGenerationFloorV1(const TyePlanDeclarationV1* oldPlan,
    const TyeLocationSourceDeclarationV1* location, uint64_t* bytes, uint32_t* records) {
    uint64_t b = 0;
    uint32_t r = 0;
    if (!bytes || !records) return 0;
    if (oldPlan) {
        if (!TyeValidatePlanDeclarationV1(oldPlan) || !oldPlan->MinSourceSnapshotBytes ||
            oldPlan->MinGenerationPlanBytes < oldPlan->MinSourceSnapshotBytes ||
            !oldPlan->MinSourceRecords ||
            oldPlan->MinGenerationRecords < oldPlan->MinSourceRecords) return 0;
        b = oldPlan->MinGenerationPlanBytes; r = oldPlan->MinGenerationRecords;
    }
    if (location) {
        if (!TyeValidateLocationSourceDeclarationV1(location) ||
            UINT64_MAX - b < location->MinGenerationPlanBytes ||
            UINT32_MAX - r < location->MinGenerationRecords) return 0;
        b += location->MinGenerationPlanBytes; r += location->MinGenerationRecords;
    }
    *bytes = b; *records = r;
    return 1;
}
#endif
