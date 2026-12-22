#ifndef TYE_MODULE_PROTOCOL_C_API_H
#define TYE_MODULE_PROTOCOL_C_API_H

#include <ModuleManager/include/Interface/tye/module/RuntimeModuleCApi.h>

/* Bootstrap v1 is a function-call contract, not the metadata version.
 * Never resolve any historical TYE_LoadModule symbol as this function type. */
#define TYE_MODULE_BOOTSTRAP_ENTRY "TYE_LoadModuleBootstrap_v1"
#define TYE_MODULE_ROOT_VERSION 15u
#define TYE_PROTOCOL_REQUIRED 1u
#define TYE_PROTOCOL_OPTIONAL 2u
#define TYE_PROTOCOL_LIFETIME_GENERATION 3u
#define TYE_PROTOCOL_LIFETIME_OBJECT 4u
#define TYE_PLAN_ROLE_NONE 0u
#define TYE_PLAN_ROLE_PLAN 1u
#define TYE_PLAN_OBJECT_CONTROL 1u
#define TYE_PLAN_OBJECT_SYSTEM 2u
#define TYE_PLAN_OBJECT_LAUNCHER 3u

#define TYE_BOOTSTRAP_SPEC "tye.module.bootstrap/1;call=u32(const-BootstrapV1*,RootV15*,u32,ModuleError*);Bootstrap:header40,RootVersion@40:u32,RootStructSize@44:u32,RootContractHash@48:u64,QueryHostProtocol@56:fn;size64;preflight-before-effects;failure-module-cleans;success-host-owns"
#define TYE_ROOT_SPEC "tye.module.root/15;size:u32,version:u32,hash:u64,build:u64,instance:ptr,destroy:fn,capture:fn,restore:fn,protocols:ptr,count:u32,flags:u32;directory-required-metadata;no-legacy-entry"
#define TYE_METADATA_PROTOCOL_SPEC "tye.module.metadata/2;table-header,descriptor:runtime-metadata-v2-ptr;immutable-generation;host-copies;explicit-host-requests;declaration-canonical-v2-excludes-host-selection"
#define TYE_MODULE_METADATA_VERSION 2u
#define TYE_HOST_REQUEST_SPEC "tye.module.host-request/1;lp64:size72,align8;size:u32@0,record-version:u32@4,record-hash:u64@8,feature:string@16,flags:u32@32,scope:u32@36,interface-id:u64@40,contract-hash:u64@48,interface-version:u32@56,minimum-prefix:u32@60,lifetime:u32@64,reserved:u32@68;immutable-generation;no-table;key=feature,id,scope;explicit-input"
#define TYE_HOST_REQUEST_HASH UINT64_C(0xd6462a003dcea6cd)
#define TYE_PLAN_PROTOCOL_SPEC "tye.module.plan/1;table-header,declaration:ptr,get-source:fn(context,kind,id,object,request,output,capacity,error);host-owned-object;no-construct-registration"
#define TYE_PLAN_SOURCE_SPEC "tye.module.plan-source/1;table-header,snapshot:fn(context,version,hash,output,capacity,error),release:fn(context,view);object-lifetime;successful-snapshot-release-once"
#define TYE_LOAD_SERVICES_SPEC "tye.module.load-services/1;table-header,services:ptr;actual-load-query-only;generation-owned-services"

/* Same documented FNV seed as the existing contract generator. C consumers and
 * layout tests calculate these from the specification, not platform addresses. */
#ifdef __cplusplus
static inline constexpr uint64_t TyeProtocolContractHash(const char* text) {
#else
static inline uint64_t TyeProtocolContractHash(const char* text) {
#endif
    uint64_t hash = UINT64_C(1469598103934665603);
    while (*text) { hash ^= (uint8_t)*text++; hash *= UINT64_C(1099511628211); }
    return hash ? hash : 1;
}

#define TYE_MODULE_BOOTSTRAP_ID UINT64_C(0xcaf209346312e8bb)
#define TYE_MODULE_BOOTSTRAP_HASH UINT64_C(0x7e1f1e35444d253e)
#define TYE_MODULE_ROOT_HASH UINT64_C(0x46ea90851ab9c069)
#define TYE_MODULE_METADATA_ID UINT64_C(0x93664c473de71b6a)
#define TYE_MODULE_PLAN_ID UINT64_C(0x749230e65390d9f0)
#define TYE_MODULE_PLAN_SOURCE_ID UINT64_C(0x34ec5caa577d9992)
#define TYE_MODULE_LOCATION_REQUIREMENTS_ID UINT64_C(0xa1972af0e5ec74fd)
#define TYE_MODULE_LOAD_SERVICES_ID UINT64_C(0x3695e94aeeeec0ca)

#define TYE_ASYNC_REQUIREMENTS_SPEC "tye.module.async-requirements/1;size80;size:u32,version:u32,hash:u64,fallback:u32,queue:u32,admitted:u32,executing:u32,depth:u32,work:u32,result:u32,reserved:u32,required:ptr,count:u32,reserved:u32,optional:ptr,count:u32,reserved:u32;identity-in-metadata"
#define TYE_ASYNC_REQUIREMENTS_HASH UINT64_C(0x3ff70acb43b69379)
#define TYE_OBJECT_LIFECYCLE_V2_SPEC "tye.module.object-lifecycle/2;size120;size:u32,version:u32,hash:u64,context:ptr,construct:fn,destroy:fn,bind:fn,prepare:fn,commit:fn,abort:fn,capture:fn,restore:fn,reserved:u64[4];plan-source-separate"
#define TYE_OBJECT_LIFECYCLE_V2_HASH UINT64_C(0x9d325e45af01b5ca)
#define TYE_PLAN_DECLARATION_SPEC "tye.module.plan-declaration/1;size56;size:u32,version:u32,hash:u64,view-version:u32,view-prefix:u32,view-hash:u64,min-source-bytes:u64,min-generation-bytes:u64,min-source-records:u32,min-generation-records:u32"
#define TYE_PLAN_DECLARATION_HASH UINT64_C(0x185abb22aeec94be)
#define TYE_PLAN_VIEW_SPEC "tye.module.plan-view/1;size112;size:u32,version:u32,hash:u64,revision:u64,name:string,hosts:ptr,host-count:u32,command-count:u32,commands:ptr,dependencies:ptr,dependency-count:u32,export-count:u32,exports:ptr,points:ptr,point-count:u32,trigger-count:u32,triggers:ptr;no-module-owner"
#define TYE_PLAN_VIEW_HASH UINT64_C(0xbfb02175ff19179b)
#define TYE_PLAN_HOST_SPEC "tye.module.plan-host/1;size56;size:u32,version:u32,hash:u64,host:u64,parent:u64,name:string,affinity:u32,flags:u32"
#define TYE_PLAN_HOST_HASH UINT64_C(0x5abe08322e798544)
#define TYE_PLAN_COMMAND_VERSION 2u
#define TYE_PLAN_COMMAND_SPEC "tye.module.plan-command/2;size104;size:u32,version:u32,hash:u64,identity:command,name:string,affinity:u32,before-count:u32,before:scoped-point-ptr,after-count:u32,flags:u32,after:scoped-point-ptr,context:ptr,bind:fn,run:fn;bind-host:v2;run-host:v1;preflight-before-callback"
#define TYE_PLAN_COMMAND_HASH UINT64_C(0x50d6c43b3c735cbd)
#define TYE_PLAN_COMMAND_REGISTRATION_SPEC "tye.module.plan-command-registration/1;size56;size:u32,version:u32,hash:u64,identity:command,key:string,history:u32,flags:u32"
#define TYE_PLAN_COMMAND_REGISTRATION_HASH UINT64_C(0xeb35318e50fbd360)
#define TYE_PLAN_COMMAND_REGISTRY_VIEW_SPEC "tye.module.plan-command-registry-view/1;size32;size:u32,version:u32,hash:u64,entries:ptr,count:u32,reserved:u32"
#define TYE_PLAN_COMMAND_REGISTRY_VIEW_HASH UINT64_C(0xa1cb014bab915a3d)
#define TYE_PLAN_COMMAND_REGISTRY_SNAPSHOT_VERSION 2u
#define TYE_PLAN_BIND_INSTANCES_SNAPSHOT_VERSION 3u
#define TYE_PLAN_BIND_INSTANCES_VIEW_SPEC "tye.module.plan-bind-instances-view/1;size32;size:u32,version:u32,hash:u64,entries:ptr,count:u32,reserved:u32"
#define TYE_PLAN_BIND_INSTANCES_VIEW_HASH UINT64_C(0xd4bdd0da6d96acc6)
#define TYE_PLAN_BIND_INSTANCE_SPEC "tye.module.plan-bind-instance/1;size56;size:u32,version:u32,hash:u64,identity:{host:u64,slot:u32,generation:u32},context:ptr,acquire:fn,release:fn;acquire-retains-actual-instance;release-retains-code"
#define TYE_PLAN_BIND_INSTANCE_HASH UINT64_C(0xd01fab63386447bb)
#define TYE_PLAN_COMMAND_REGISTRATION_OPTIONAL 1u
#define TYE_PLAN_POINT_SPEC "tye.module.plan-point/1;size72;size:u32,version:u32,hash:u64,identity:scoped-point,name:string,before:ptr,before-count:u32,after-count:u32,after:ptr"
#define TYE_PLAN_POINT_HASH UINT64_C(0xb53c5c7fd70ec6c4)
#define TYE_PLAN_TARGET_SPEC "tye.module.plan-target/1;size40;size:u32,version:u32,hash:u64,command:command,policy:u32,flags:u32"
#define TYE_PLAN_TARGET_HASH UINT64_C(0x8775e92848ce4ac4)
#define TYE_PLAN_TRIGGER_SPEC "tye.module.plan-trigger/1;size80;size:u32,version:u32,hash:u64,host:u64,trigger:u64,producer:command,release:scoped-point,targets:ptr,count:u32,queue:u32"
#define TYE_PLAN_TRIGGER_HASH UINT64_C(0xa3b785fa1736952d)

#define TYE_MODULE_METADATA_HASH UINT64_C(0x65feea55334ab4ae)
#define TYE_MODULE_PLAN_HASH UINT64_C(0x4cfbed3ad7994748)
#define TYE_MODULE_PLAN_SOURCE_HASH UINT64_C(0xbbe033c047d5111c)
#define TYE_MODULE_LOAD_SERVICES_HASH UINT64_C(0xa66dd656d7a106a7)

#define TYE_PLAN_DEPENDENCY_SPEC "tye.module.plan-dependency/1;size56;size:u32,version:u32,hash:u64,command:command,dependency:command,kind:u32,flags:u32"
#define TYE_PLAN_DEPENDENCY_HASH UINT64_C(0x5a5da255eb591eab)
#define TYE_PLAN_EXPORT_SPEC "tye.module.plan-export/1;size64;size:u32,version:u32,hash:u64,source-host:u64,port:u64,name:string,command:command"
#define TYE_PLAN_EXPORT_HASH UINT64_C(0x16bb543fa5f36a85)
#define TYE_RUNTIME_METADATA_SPEC "tye.module.runtime-metadata/2;size496;header16,kind:u8,reserved:u8+u16+u32,module-id:string,display-name:string,version:string,dependencies:ptr+u32+reserved,host-services:ptr+u32+reserved,data-types:ptr+u32+reserved,controls:object-v2-ptr+u32+reserved,systems:object-v2-ptr+u32+reserved,host-ports:ptr+u32+reserved,required-host-ports:ptr+u32+reserved,launchers:launcher-v2-ptr+u32+reserved,resource-loaders:ptr+u32+reserved,capabilities:ptr+u32+reserved,async-present:u32,reserved:u32,async:requirements-v1,contracts:summary,package-revision:u32,reserved:u32,declaration:u64,reserved-manifest:u64,plan-input:u64,reserved:u64[4];host-requests:request-v1-ptr@480,count:u32@488,reserved:u32@492;canonical-v2-explicit-input"
#define TYE_RUNTIME_METADATA_HASH UINT64_C(0x936207d57f271210)

#pragma pack(push, 8)
typedef struct TyeModuleBootstrapV1 {
    TyeHostTableHeaderV1 Header;
    uint32_t RootVersion;
    uint32_t RootStructSize;
    uint64_t RootContractHash;
    uint32_t (TYE_ABI_CALL *QueryHostProtocol)(void*,
        const TyeAbiHostExtensionRequest*, void*, uint32_t, TyeAbiModuleError*);
} TyeModuleBootstrapV1;

typedef struct TyeModuleProtocolEntryV1 {
    uint32_t StructSize;
    uint32_t Flags;
    uint64_t InterfaceId;
    uint64_t ContractHash;
    uint32_t InterfaceVersion;
    uint32_t MinimumPrefixSize;
    uint32_t TableBytes;
    uint32_t Scope;
    uint32_t Lifetime;
    uint32_t Reserved;
    const void* Table;
} TyeModuleProtocolEntryV1;

typedef struct TyeModuleRootV15 {
    uint32_t StructSize;
    uint32_t AbiVersion;
    uint64_t ContractHash;
    uint64_t BuildId;
    void* Instance;
    void (TYE_ABI_CALL *Destroy)(void*);
    uint32_t (TYE_ABI_CALL *CaptureInstance)(const void*, TyeAbiStateWriter*, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *RestoreInstance)(void*, const TyeAbiStateReader*, TyeAbiModuleError*);
    const TyeModuleProtocolEntryV1* Protocols;
    uint32_t ProtocolCount;
    uint32_t Flags;
} TyeModuleRootV15;

typedef uint32_t (TYE_ABI_CALL *TyeModuleBootstrapFunctionV1)(
    const TyeModuleBootstrapV1*, TyeModuleRootV15*, uint32_t, TyeAbiModuleError*);

TYE_ABI_EXTERN_C TYE_ABI_EXPORT uint32_t TYE_ABI_CALL TYE_LoadModuleBootstrap_v1(
    const TyeModuleBootstrapV1*, TyeModuleRootV15*, uint32_t, TyeAbiModuleError*);

typedef struct TyeModuleLoadServicesV1 {
    TyeHostTableHeaderV1 Header;
    const TyeAbiModuleLoadHost* Services;
} TyeModuleLoadServicesV1;

typedef struct TyeAsyncRequirementsV1 {
    uint32_t StructSize, Version;
    uint64_t ContractHash;
    uint32_t SynchronousFallback, QueueDepth;
    uint32_t MaxAdmittedTasks, MaxExecutingTasks, MaxNestedDepth;
    uint32_t WorkBudgetBytes, ResultBudgetBytes, Reserved;
    const TyeAbiStringView* RequiredFeatures;
    uint32_t RequiredFeatureCount, ReservedRequired;
    const TyeAbiStringView* OptionalFeatures;
    uint32_t OptionalFeatureCount, ReservedOptional;
} TyeAsyncRequirementsV1;

typedef struct TyeObjectLifecycleV2 {
    uint32_t StructSize, InterfaceVersion;
    uint64_t ContractHash;
    void* Context;
    uint32_t (TYE_ABI_CALL *Construct)(void*, void*, uint64_t,
        const TyeAbiObjectHostContext*, TyeAbiModuleError*);
    void (TYE_ABI_CALL *Destroy)(void*, void*);
    uint32_t (TYE_ABI_CALL *Bind)(void*, void*, const TyeAbiObjectHostContext*, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *PrepareQuiesce)(void*, void*, const TyeAbiObjectQuiesceContext*, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *CommitQuiesce)(void*, void*, TyeAbiOpaqueHandle, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *AbortQuiesce)(void*, void*, TyeAbiOpaqueHandle, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *Capture)(void*, const void*, TyeAbiStateWriter*, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *Restore)(void*, void*, const TyeAbiStateReader*, TyeAbiModuleError*);
    uint64_t Reserved[4];
} TyeObjectLifecycleV2;

typedef struct TyeObjectDescriptorV2 {
    uint32_t StructSize, DescriptorVersion;
    uint64_t ContractHash, Type;
    TyeAbiStringView Name;
    /* Systems require Scope=0; their installation chooses Static/World.
       Controls retain the declared Scope semantics. */
    uint8_t Construction, Scope, AllowedAccess, Reserved0;
    uint32_t Size, Alignment, InterfaceVersion, InterfaceSize;
    const void* Interface;
    uint32_t PlanRole, ReservedPlan;
    TyeObjectLifecycleV2 Lifecycle;
    uint64_t Reserved[2];
} TyeObjectDescriptorV2;

typedef struct TyeLauncherDescriptorV2 {
    uint32_t StructSize, DescriptorVersion;
    uint64_t DescriptorHash, Launcher, Control;
    TyeAbiStringView Name;
    uint32_t BindingContractVersion, Execution;
    uint64_t BindingContractHash, RequiredPort;
    uint8_t Activation, Construction;
    uint16_t Reserved0;
    uint32_t Size, Alignment, PlanRole, ReservedPlan;
    TyeObjectLifecycleV2 Lifecycle;
    uint64_t Reserved[2];
} TyeLauncherDescriptorV2;

typedef struct TyeHostRequestV1 {
    uint32_t StructSize, RecordVersion;
    uint64_t RecordContractHash;
    TyeAbiStringView Feature;
    uint32_t Flags, Scope;
    uint64_t InterfaceId, ContractHash;
    uint32_t InterfaceVersion, MinimumPrefixSize;
    uint32_t Lifetime, Reserved;
} TyeHostRequestV1;

typedef struct TyeRuntimeMetadataV2 {
    uint32_t StructSize, InterfaceVersion;
    uint64_t ContractHash;
    uint8_t Kind, Reserved0;
    uint16_t Reserved1;
    uint32_t Reserved2;
    TyeAbiStringView ModuleId, DisplayName, Version;
    const TyeAbiDependencyDescriptor* Dependencies;
    uint32_t DependencyCount, Reserved3;
    const TyeAbiStringView* HostServices;
    uint32_t HostServiceCount, Reserved4;
    const TyeAbiDataTypeDescriptor* DataTypes;
    uint32_t DataTypeCount, Reserved5;
    const TyeObjectDescriptorV2* Controls;
    uint32_t ControlCount, Reserved6;
    const TyeObjectDescriptorV2* Systems;
    uint32_t SystemCount, Reserved7;
    const TyeAbiHostPortDescriptor* HostPorts;
    uint32_t HostPortCount, Reserved8;
    const TyeAbiHostPortRequirementDescriptor* RequiredHostPorts;
    uint32_t RequiredHostPortCount, Reserved9;
    const TyeLauncherDescriptorV2* Launchers;
    uint32_t LauncherCount, Reserved10;
    const TyeAbiResourceLoaderDescriptor* ResourceLoaders;
    uint32_t ResourceLoaderCount, Reserved11;
    const TyeAbiCapabilityDescriptor* Capabilities;
    uint32_t CapabilityCount, Reserved12;
    uint32_t AsyncPresent, ReservedAsync;
    TyeAsyncRequirementsV1 Async;
    TyeAbiRuntimeContractSummary Contracts;
    uint32_t PackageRevision, ReservedIdentity;
    uint64_t DeclarationHash, ReservedManifestFingerprint, PlanInputFingerprint;
    uint64_t Reserved[4];
    const TyeHostRequestV1* HostRequests;
    uint32_t HostRequestCount, ReservedHostRequests;
} TyeRuntimeMetadataV2;

typedef struct TyeMetadataProtocolV2 {
    TyeHostTableHeaderV1 Header;
    const TyeRuntimeMetadataV2* Descriptor;
} TyeMetadataProtocolV2;

typedef struct TyePlanDeclarationV1 {
    uint32_t StructSize, Version;
    uint64_t ContractHash;
    uint32_t ViewVersion, ViewPrefixBytes;
    uint64_t ViewHash, MinSourceSnapshotBytes, MinGenerationPlanBytes;
    uint32_t MinSourceRecords, MinGenerationRecords;
} TyePlanDeclarationV1;

typedef struct TyePlanPointRefV1 { uint64_t Host, Point; } TyePlanPointRefV1;
typedef struct TyePlanHostV1 {
    uint32_t StructSize, Version;
    uint64_t ContractHash, LocalHost, ParentHost;
    TyeAbiStringView Name;
    uint32_t Affinity, Flags;
} TyePlanHostV1;
typedef struct TyePlanCommandV2 {
    uint32_t StructSize, DescriptorVersion;
    uint64_t ContractHash;
    TyeAbiCommandIdentity Identity;
    TyeAbiStringView Name;
    uint32_t Affinity, BeforeCount;
    const TyePlanPointRefV1* Before;
    uint32_t AfterCount, Flags;
    const TyePlanPointRefV1* After;
    void* Context;
    uint32_t (TYE_ABI_CALL *Bind)(void*, const TyeAbiCommandBindHostApi*, TyeAbiModuleError*);
    TyeAbiCommandResult (TYE_ABI_CALL *Run)(void*, const TyeAbiCommandRunHostApi*);
} TyePlanCommandV2;
/* Optional second Snapshot view for an already borrowed Plan. Entries are
 * borrowed until ReleaseSnapshot and keyed by the Plan's local command ID. */
typedef struct TyePlanCommandRegistrationV1 {
    uint32_t StructSize, Version;
    uint64_t ContractHash;
    TyeAbiCommandIdentity Identity;
    TyeAbiStringView StableKey;
    uint32_t HistoryNumber, Flags;
} TyePlanCommandRegistrationV1;
typedef struct TyePlanCommandRegistryViewV1 {
    uint32_t StructSize, Version;
    uint64_t ContractHash;
    const TyePlanCommandRegistrationV1* Entries;
    uint32_t Count, Reserved;
} TyePlanCommandRegistryViewV1;
/* Optional source snapshot. Acquire returns a retained actual binding instance,
 * not the callback Context. The Host retains it through binding/retirement and
 * rejects aliasing with resident instances. Release uses the issuing code. */
typedef struct TyePlanBindInstanceV1 {
    uint32_t StructSize, Version;
    uint64_t ContractHash;
    TyeAbiCommandIdentity Identity;
    void* Context;
    uint32_t (TYE_ABI_CALL *Acquire)(void*, void**, const void**, TyeAbiModuleError*);
    void (TYE_ABI_CALL *Release)(void*);
} TyePlanBindInstanceV1;
typedef struct TyePlanBindInstancesViewV1 {
    uint32_t StructSize, Version;
    uint64_t ContractHash;
    const TyePlanBindInstanceV1* Entries;
    uint32_t Count, Reserved;
} TyePlanBindInstancesViewV1;
typedef struct TyePlanPointV1 {
    uint32_t StructSize, Version;
    uint64_t ContractHash;
    TyePlanPointRefV1 Identity;
    TyeAbiStringView Name;
    const TyePlanPointRefV1* Before;
    uint32_t BeforeCount, AfterCount;
    const TyePlanPointRefV1* After;
} TyePlanPointV1;
typedef struct TyePlanDependencyV1 {
    uint32_t StructSize, Version;
    uint64_t ContractHash;
    TyeAbiCommandIdentity Command, Dependency;
    uint32_t Kind, Flags;
} TyePlanDependencyV1;
typedef struct TyePlanExportV1 {
    uint32_t StructSize, Version;
    uint64_t ContractHash, SourceHost, Port;
    TyeAbiStringView Name;
    TyeAbiCommandIdentity Command;
} TyePlanExportV1;
typedef struct TyePlanTargetV1 {
    uint32_t StructSize, Version;
    uint64_t ContractHash;
    TyeAbiCommandIdentity Command;
    uint32_t Policy, Flags;
} TyePlanTargetV1;
typedef struct TyePlanTriggerV1 {
    uint32_t StructSize, Version;
    uint64_t ContractHash, LocalHost, Trigger;
    TyeAbiCommandIdentity Producer;
    TyePlanPointRefV1 ReleasePoint;
    const TyePlanTargetV1* Targets;
    uint32_t TargetCount, QueueDepth;
} TyePlanTriggerV1;
typedef struct TyePlanViewV1 {
    uint32_t StructSize, InterfaceVersion;
    uint64_t ContractHash, Revision;
    TyeAbiStringView Name;
    const TyePlanHostV1* Hosts;
    uint32_t HostCount, CommandCount;
    const TyePlanCommandV2* Commands;
    const TyePlanDependencyV1* Dependencies;
    uint32_t DependencyCount, ExportCount;
    const TyePlanExportV1* Exports;
    const TyePlanPointV1* Points;
    uint32_t PointCount, TriggerCount;
    const TyePlanTriggerV1* Triggers;
} TyePlanViewV1;
typedef struct TyeObjectPlanSourceV1 {
    TyeHostTableHeaderV1 Header;
    uint32_t (TYE_ABI_CALL *Snapshot)(void*, uint32_t, uint64_t,
        TyePlanViewV1*, uint32_t, TyeAbiModuleError*);
    void (TYE_ABI_CALL *ReleaseSnapshot)(void*, const TyePlanViewV1*);
} TyeObjectPlanSourceV1;
typedef struct TyeObjectPlanProtocolV1 {
    TyeHostTableHeaderV1 Header;
    const TyePlanDeclarationV1* Declaration;
    uint32_t (TYE_ABI_CALL *GetSource)(void*, uint32_t, uint64_t, void*,
        const TyeAbiHostExtensionRequest*, void*, uint32_t, TyeAbiModuleError*);
} TyeObjectPlanProtocolV1;
#pragma pack(pop)

/* Pure contract checks. Directory traversal is permitted only after the Host
 * has admitted ProtocolCount against its own record and byte budget. The
 * selected table values remain borrowed from the owning module generation. */
typedef struct TyeModuleProtocolSelectionV1 {
    const TyeMetadataProtocolV2* Metadata;
    const TyeObjectPlanProtocolV1* Plan;
} TyeModuleProtocolSelectionV1;

static inline uint32_t TyeValidatePlanDeclarationV1(
    const TyePlanDeclarationV1* plan) {
    return plan && plan->StructSize == sizeof(*plan) && plan->Version == 1 &&
        plan->ContractHash == TYE_PLAN_DECLARATION_HASH &&
        plan->ViewVersion == 1 && plan->ViewHash == TYE_PLAN_VIEW_HASH &&
        plan->ViewPrefixBytes == sizeof(TyePlanViewV1);
}

static inline uint32_t TyeValidatePlanSourceRequestV1(
    const TyeAbiHostExtensionRequest* request, const void* output,
    uint32_t outputBytes) {
    return request && output && request->StructSize == sizeof(*request) &&
        request->MinimumVersion == 1 &&
        request->MinimumStructSize == sizeof(TyeObjectPlanSourceV1) &&
        request->InterfaceId == TYE_MODULE_PLAN_SOURCE_ID &&
        request->ContractHash == TYE_MODULE_PLAN_SOURCE_HASH &&
        request->Scope == TYE_ABI_HOST_SCOPE_OBJECT &&
        request->Reserved[0] == 0 && request->Reserved[1] == 0 &&
        outputBytes >= sizeof(TyeObjectPlanSourceV1);
}

static inline uint32_t TyeValidateObjectPlanSourceV1(
    const TyeObjectPlanSourceV1* source) {
    return source && source->Header.StructSize == sizeof(*source) &&
        source->Header.InterfaceVersion == 1 &&
        source->Header.InterfaceId == TYE_MODULE_PLAN_SOURCE_ID &&
        source->Header.ContractHash == TYE_MODULE_PLAN_SOURCE_HASH &&
        source->Header.Scope == TYE_ABI_HOST_SCOPE_OBJECT &&
        source->Header.Lifetime == TYE_PROTOCOL_LIFETIME_OBJECT &&
        source->Snapshot && source->ReleaseSnapshot;
}

static inline uint32_t TyeValidateModuleRootV15(const TyeModuleRootV15* root) {
    return root && root->StructSize == sizeof(*root) &&
        root->AbiVersion == TYE_MODULE_ROOT_VERSION &&
        root->ContractHash == TYE_MODULE_ROOT_HASH && root->Flags == 0 &&
        ((root->Instance != NULL) == (root->Destroy != NULL)) &&
        ((root->CaptureInstance != NULL) == (root->RestoreInstance != NULL)) &&
        (!root->CaptureInstance || root->Instance);
}

static inline uint32_t TyeSelectModuleProtocolsV1(
    const TyeModuleRootV15* root, uint32_t admittedRecords,
    TyeModuleProtocolSelectionV1* output) {
    TyeModuleProtocolSelectionV1 selected = {NULL, NULL};
    uint32_t i, j;
    if (!output || !TyeValidateModuleRootV15(root) ||
        !root->ProtocolCount || root->ProtocolCount > admittedRecords ||
        !root->Protocols) return 0;
    for (i = 0; i < root->ProtocolCount; ++i) {
        const TyeModuleProtocolEntryV1* entry = &root->Protocols[i];
        uint64_t supportedHash = 0;
        uint32_t prefix = 0, scope = 0, version = 1;
        const TyeHostTableHeaderV1* header;
        /* Location requirements need the Host's separate Source/owner/lifecycle
         * preflight. Reject even an optional entry in this ordinary selector;
         * never fall back to constructing a thread-bound object elsewhere. */
        if (entry->InterfaceId == TYE_MODULE_LOCATION_REQUIREMENTS_ID) return 0;
        if (entry->StructSize != sizeof(*entry) || entry->Reserved ||
            (entry->Flags != TYE_PROTOCOL_REQUIRED &&
             entry->Flags != TYE_PROTOCOL_OPTIONAL) ||
            !entry->InterfaceId || !entry->ContractHash || !entry->InterfaceVersion ||
            entry->MinimumPrefixSize < sizeof(TyeHostTableHeaderV1) ||
            entry->TableBytes < entry->MinimumPrefixSize ||
            !entry->Scope || !entry->Lifetime || !entry->Table) return 0;
        for (j = 0; j < i; ++j)
            if (root->Protocols[j].InterfaceId == entry->InterfaceId) return 0;
        if (entry->InterfaceId == TYE_MODULE_METADATA_ID) {
            supportedHash = TYE_MODULE_METADATA_HASH;
            version = TYE_MODULE_METADATA_VERSION;
            prefix = sizeof(TyeMetadataProtocolV2);
            scope = TYE_ABI_HOST_SCOPE_MODULE_LOAD;
        } else if (entry->InterfaceId == TYE_MODULE_PLAN_ID) {
            supportedHash = TYE_MODULE_PLAN_HASH;
            prefix = sizeof(TyeObjectPlanProtocolV1);
            scope = TYE_ABI_HOST_SCOPE_OBJECT;
        }
        /* Even a familiar ID may describe a future, unsupported protocol.
         * Do not read Table until this declaration is known compatible. */
        if (!supportedHash || entry->InterfaceVersion != version ||
            entry->ContractHash != supportedHash) {
            if (entry->Flags == TYE_PROTOCOL_REQUIRED) return 0;
            continue;
        }
        if (entry->MinimumPrefixSize != prefix || entry->TableBytes != prefix ||
            entry->Scope != scope ||
            entry->Lifetime != TYE_PROTOCOL_LIFETIME_GENERATION) return 0;
        header = (const TyeHostTableHeaderV1*)entry->Table;
        if (header->StructSize != prefix || header->InterfaceVersion != version ||
            header->InterfaceId != entry->InterfaceId ||
            header->ContractHash != entry->ContractHash ||
            header->Scope != entry->Scope || header->Lifetime != entry->Lifetime) return 0;
        if (entry->InterfaceId == TYE_MODULE_METADATA_ID) {
            if (entry->Flags != TYE_PROTOCOL_REQUIRED) return 0;
            selected.Metadata = (const TyeMetadataProtocolV2*)entry->Table;
            if (!selected.Metadata->Descriptor) return 0;
        } else {
            selected.Plan = (const TyeObjectPlanProtocolV1*)entry->Table;
            if (!TyeValidatePlanDeclarationV1(selected.Plan->Declaration) ||
                !selected.Plan->GetSource) return 0;
        }
    }
    if (!selected.Metadata) return 0;
    *output = selected;
    return 1;
}

/* No effects, no writes, no callback invocation. Call before allocating a
 * module instance or registering a codec. A larger output buffer is legal. */
static inline uint32_t TyeValidateModuleBootstrapV1(
    const TyeModuleBootstrapV1* host, const void* output, uint32_t capacity) {
    return host && output && capacity >= sizeof(TyeModuleRootV15) &&
        host->Header.StructSize == sizeof(TyeModuleBootstrapV1) &&
        host->Header.InterfaceVersion == 1 &&
        host->Header.InterfaceId == TYE_MODULE_BOOTSTRAP_ID &&
        host->Header.ContractHash == TYE_MODULE_BOOTSTRAP_HASH &&
        host->Header.Scope == TYE_ABI_HOST_SCOPE_MODULE_LOAD &&
        host->Header.Lifetime == TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK &&
        host->Header.Context && host->QueryHostProtocol &&
        host->RootVersion == TYE_MODULE_ROOT_VERSION &&
        host->RootStructSize == sizeof(TyeModuleRootV15) &&
        host->RootContractHash == TYE_MODULE_ROOT_HASH;
}

/* Call only within a successfully preflighted module-load invocation. */
static inline const TyeAbiModuleLoadHost* TyeQueryModuleLoadServicesV1(
    const TyeModuleBootstrapV1* bootstrap, TyeAbiModuleError* error) {
    TyeModuleLoadServicesV1 services = {{0, 0, 0, 0, 0, 0, NULL}, NULL};
    TyeAbiHostExtensionRequest request = {
        sizeof(request), 1, sizeof(services), TYE_ABI_HOST_SCOPE_MODULE_LOAD,
        TYE_MODULE_LOAD_SERVICES_ID, TYE_MODULE_LOAD_SERVICES_HASH, {0, 0}};
    if (!bootstrap || !bootstrap->QueryHostProtocol ||
        !bootstrap->QueryHostProtocol(bootstrap->Header.Context, &request,
            &services, sizeof(services), error)) return NULL;
    if (services.Header.StructSize != sizeof(services) ||
        services.Header.InterfaceVersion != 1 ||
        services.Header.InterfaceId != TYE_MODULE_LOAD_SERVICES_ID ||
        services.Header.ContractHash != TYE_MODULE_LOAD_SERVICES_HASH ||
        services.Header.Scope != TYE_ABI_HOST_SCOPE_MODULE_LOAD ||
        services.Header.Lifetime != TYE_PROTOCOL_LIFETIME_GENERATION) return NULL;
    return services.Services;
}

#endif
