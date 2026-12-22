#ifndef TYE_MODULE_RUNTIME_MODULE_C_API_H
#define TYE_MODULE_RUNTIME_MODULE_C_API_H

#include <stddef.h>
#include <stdint.h>
#include <ModuleSdk/include/Interface/tye/common/WorkCApi.h>

#if defined(_WIN32)
#define TYE_ABI_CALL __cdecl
#define TYE_ABI_EXPORT __declspec(dllexport)
#else
#define TYE_ABI_CALL
#define TYE_ABI_EXPORT __attribute__((visibility("default")))
#endif

#if defined(__cplusplus)
#define TYE_ABI_EXTERN_C extern "C"
#else
#define TYE_ABI_EXTERN_C extern
#endif

#if defined(_MSC_VER)
#pragma pack(push, 8)
#else
#pragma pack(push, 8)
#endif

#define TYE_MODULE_ABI_VERSION 15u
#define TYE_RUNTIME_MODULE_INTERFACE_VERSION 15u
#define TYE_RUNTIME_MODULE_INTERFACE_ID UINT64_C(0xc6bef8e1cdaf32f4)
#define TYE_ABI_MODULE_HOST_CONTRACT_HASH UINT64_C(0xe3a8f8d8147c5b21)
/* ABI15 root specification is defined in ModuleProtocolCApi.h. Runtime
 * Access/Task/Work table identities are independently versioned. */
#define TYE_ABI_RUNTIME_MODULE_CONTRACT_HASH UINT64_C(0x46ea90851ab9c069)
#define TYE_ABI_OBJECT_LIFECYCLE_CONTRACT_HASH UINT64_C(0x54ba783d3fa4cf12)
#define TYE_ABI_SYSTEM_HOST_CONTRACT_HASH UINT64_C(0xb476cb7db5995068)
#define TYE_ABI_SYSTEM_PLAN_CONTRACT_HASH UINT64_C(0x791e24c1a60df337)
#define TYE_ABI_COMMAND_CONTRACT_HASH UINT64_C(0x93af771ce414ae2b)
#define TYE_ABI_COMMAND_BIND_HOST_CONTRACT_SPEC "tye.command.bind-host/2;lp64:size176,align8;StructSize@0:u32,InterfaceVersion@4:u32,ContractHash@8:u64,Context@16:opaque-callback;DeclareAccess@24:fn,AssociateWorld@32:fn,BindControl@40:fn,BindResource@48:fn,BindCapability@56:fn,Extensions@64:HostExtensionQuery80,GetEnvironment@144:fn,CopyCapabilityProviders@152:fn,CopyNativeContexts@160:fn,DeclareNativeAccess@168:fn;scope:CommandBind;all-operations-current-thread-owner-open-callback;same-callback-reusable;copied-values-no-authority;old-v1-rejected;Run-unchanged"
#define TYE_ABI_COMMAND_BIND_HOST_CONTRACT_HASH UINT64_C(0x88fc10ee06e260c6)
#define TYE_ABI_COMMAND_BIND_ENVIRONMENT_CONTRACT_SPEC "tye.command.bind-environment/2;lp64:size96,align8;StructSize@0:u32,InterfaceVersion@4:u32,ContractHash@8:u64,Command@16:CommandIdentity16,Owner@32:GenerationOwner16,CapabilityProviderCount@48:u32,CapabilityProviderScopeSpecified@52:u32,NativeContractHash@56:u64,NativeContextsSize@64:u32,NativeContextsAlignment@68:u32,NativeAccessSize@72:u32,NativeAccessAlignment@76:u32,Reserved@80:u64[2];read-only-value;contexts-copy-owned;providers-copy-value;query-does-not-grant"
#define TYE_ABI_COMMAND_BIND_ENVIRONMENT_CONTRACT_HASH UINT64_C(0x5b7e2b3fdda8e83d)
#define TYE_ABI_COMMAND_BIND_NATIVE_CONTRACT_SPEC "tye.command.bind-native/1;contexts:constructed-empty-shared_ptr<const-CommandContextTable>;access:const-CommandAccessDeclaration;hash-mix:u64le(native-base,sizeof-align-context-owner,sizeof-align-access,sizeof-align-context-table,sizeof-align-generation-owner,stdlib-family,stdlib-abi);sizes-and-alignment-exact;context-copy-no-allocation;access-command-matches;complete-layout-proof;actual-callback-authorizes-not-this-hash"
#define TYE_ABI_COMMAND_BIND_NATIVE_CONTRACT_HASH UINT64_C(0xd30096000d232e57)
#define TYE_ABI_COMMAND_RUN_HOST_CONTRACT_HASH UINT64_C(0x5f1694c0e37a28bd)
#define TYE_ABI_CAPABILITY_HOST_CONTRACT_HASH UINT64_C(0x4f4a3c2d91e7b806)
#define TYE_ABI_HOST_EXTENSION_QUERY_INTERFACE_ID UINT64_C(0x37cb7d301e4f8259)
#define TYE_ABI_HOST_EXTENSION_QUERY_CONTRACT_HASH UINT64_C(0xa15d8f3c62b947e0)
#define TYE_ABI_ASYNC_WORK_HOST_INTERFACE_ID UINT64_C(0xa6c28910d34f57be)
#define TYE_ABI_ASYNC_WORK_HOST_CONTRACT_HASH UINT64_C(0x589d31e7a40bc2f6)
#define TYE_ABI_ASYNC_TASK_GROUP_HOST_INTERFACE_ID UINT64_C(0xd1497ba6c8325ef0)
#define TYE_ABI_ASYNC_TASK_GROUP_HOST_CONTRACT_HASH UINT64_C(0xa36e901fd58c247b)
#define TYE_ABI_ASYNC_COMPLETION_INTERFACE_ID UINT64_C(0x71e8c4a93b526df0)
#define TYE_ABI_ASYNC_COMPLETION_CONTRACT_HASH UINT64_C(0xc2d5078b49a13ef6)
#define TYE_MODULE_ENTRY_POINT "TYE_LoadModuleBootstrap_v1"
#define TYE_ABI_INVALID_INDEX UINT32_C(0xffffffff)
#define TYE_ABI_MODULE_ERROR_CODE_CAPACITY 64u
#define TYE_ABI_MODULE_ERROR_MESSAGE_CAPACITY 384u

#define TYE_ABI_RUNTIME_MODULE_KIND_CORE 0u
#define TYE_ABI_RUNTIME_MODULE_KIND_LAUNCHER 1u
#define TYE_ABI_RUNTIME_MODULE_KIND_ORDINARY 2u

#define TYE_ABI_OBJECT_SCOPE_WORLD 0u
#define TYE_ABI_OBJECT_SCOPE_STATIC 1u
#define TYE_ABI_ACCESS_READ 0u
#define TYE_ABI_ACCESS_WRITE 1u
#define TYE_ABI_ASYNC_ACCESS_PARTITION_LIMIT 64u
#define TYE_ABI_CONSTRUCTION_DEFAULT 0u
#define TYE_ABI_CONSTRUCTION_HOST_INJECTED 1u
#define TYE_ABI_CONSTRUCTION_PROJECT_FACTORY 2u
#define TYE_ABI_QUIESCE_RELOAD 1u
#define TYE_ABI_QUIESCE_SCOPED_RELOAD 2u
#define TYE_ABI_QUIESCE_WORLD_DESTROY 3u
#define TYE_ABI_QUIESCE_UNINSTALL 4u
#define TYE_ABI_QUIESCE_STOP 5u
#define TYE_ABI_LAUNCHER_ON_DEMAND 0u
#define TYE_ABI_LAUNCHER_ALWAYS_ACTIVE 1u
#define TYE_ABI_BINDING_REQUIRED 0u
#define TYE_ABI_BINDING_OPTIONAL 1u
#define TYE_ABI_HOST_PORT_SINGLE 0u
#define TYE_ABI_HOST_PORT_MULTIPLE 1u
#define TYE_ABI_LAUNCHER_EXECUTION_IN_PROCESS 0u
#define TYE_ABI_EXECUTION_ANY_WORKER 0u
#define TYE_ABI_EXECUTION_SCHEDULER_THREAD 1u
#define TYE_ABI_EDGE_DEPENDENCY 0u
#define TYE_ABI_EDGE_ORDERING 1u
#define TYE_ABI_COMMAND_SUCCESS 0u
#define TYE_ABI_COMMAND_WAITING 1u
#define TYE_ABI_COMMAND_FAILURE 2u
#define TYE_ABI_HOST_SCOPE_MODULE_LOAD 1u
#define TYE_ABI_HOST_SCOPE_OBJECT 2u
#define TYE_ABI_HOST_SCOPE_COMMAND_BIND 3u
#define TYE_ABI_HOST_SCOPE_COMMAND_RUN 4u
/* Query-returned callback tables and their Context die with that callback. */
#define TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK 1u
#define TYE_ABI_HOST_EXTENSION_LIFETIME_OBJECT 2u
#define TYE_ABI_HOST_EXTENSION_LIFETIME_MODULE 3u
/* Handle/adapter tables remain valid until their Host-owned handle retires. */
#define TYE_ABI_HOST_EXTENSION_LIFETIME_HANDLE 4u
#define TYE_ABI_ASYNC_SCOPE_INVALID 0u
#define TYE_ABI_ASYNC_SCOPE_WORLD 1u
#define TYE_ABI_ASYNC_SCOPE_STATIC 2u
#define TYE_ABI_ASYNC_SCOPE_CORE 3u
#define TYE_ABI_ASYNC_WORK_CPU 0u
#define TYE_ABI_ASYNC_WORK_EXTERNAL_COMPLETION 1u
#define TYE_ABI_ASYNC_WORK_STATE_REGISTERED 0u
#define TYE_ABI_ASYNC_WORK_STATE_RUNNING 1u
#define TYE_ABI_ASYNC_WORK_STATE_COMPLETING 2u
#define TYE_ABI_ASYNC_WORK_STATE_CANCELLING 3u
#define TYE_ABI_ASYNC_WORK_STATE_COMPLETED 4u
#define TYE_ABI_ASYNC_WORK_STATE_CANCELLED 5u
#define TYE_ABI_ASYNC_WORK_STATE_FAILED 6u
#define TYE_ABI_ASYNC_TRIGGER_STATE_IDLE 0u
#define TYE_ABI_ASYNC_TRIGGER_STATE_ARMED 1u
#define TYE_ABI_ASYNC_TRIGGER_STATE_OPEN 2u
#define TYE_ABI_ASYNC_TASK_GROUP_STATE_OPEN 0u
#define TYE_ABI_ASYNC_TASK_GROUP_STATE_JOINING 1u
#define TYE_ABI_ASYNC_TASK_GROUP_STATE_CANCELLING 2u
#define TYE_ABI_ASYNC_TASK_GROUP_STATE_COMPLETED 3u
#define TYE_ABI_ASYNC_TASK_GROUP_STATE_CANCELLED 4u
#define TYE_ABI_ASYNC_TASK_GROUP_STATE_FAILED 5u
#define TYE_ABI_ASYNC_CANCEL_EXPLICIT 0u
#define TYE_ABI_ASYNC_CANCEL_QUIESCE 1u
#define TYE_ABI_ASYNC_CANCEL_STOP 2u
#define TYE_ABI_ASYNC_CANCEL_WORLD_DESTROY 3u
#define TYE_ABI_ASYNC_CANCEL_DEADLINE 4u
#define TYE_ABI_ASYNC_CANCEL_NO_PROGRESS 5u
#define TYE_ABI_ASYNC_TASK_FLAG_NONE 0u
#define TYE_ABI_ASYNC_TASK_FLAG_SCHEDULER_THREAD 1u
#define TYE_ABI_ASYNC_TASK_FLAG_ALL TYE_ABI_ASYNC_TASK_FLAG_SCHEDULER_THREAD
#define TYE_ABI_ASYNC_TERMINAL_NONE 0u
#define TYE_ABI_ASYNC_TERMINAL_COMPLETED 1u
#define TYE_ABI_ASYNC_TERMINAL_CANCELLED 2u
#define TYE_ABI_ASYNC_TERMINAL_FAILED 3u
#define TYE_ABI_ASYNC_FEATURE_WORK_TOKEN UINT64_C(0x01)
#define TYE_ABI_ASYNC_FEATURE_TRIGGER UINT64_C(0x02)
#define TYE_ABI_ASYNC_FEATURE_RESULT_BORROW UINT64_C(0x04)
#define TYE_ABI_ASYNC_FEATURE_LOCAL_STATE UINT64_C(0x08)
#define TYE_ABI_ASYNC_FEATURE_TASK_GROUP UINT64_C(0x10)
#define TYE_ABI_ASYNC_FEATURE_COMPLETION_ADAPTER UINT64_C(0x20)
#define TYE_ABI_ASYNC_WORK_FEATURES \
    (TYE_ABI_ASYNC_FEATURE_WORK_TOKEN | TYE_ABI_ASYNC_FEATURE_TRIGGER | \
     TYE_ABI_ASYNC_FEATURE_RESULT_BORROW | TYE_ABI_ASYNC_FEATURE_LOCAL_STATE | \
     TYE_ABI_ASYNC_FEATURE_COMPLETION_ADAPTER)
#define TYE_ABI_ASYNC_FEATURE_ALL \
    (TYE_ABI_ASYNC_WORK_FEATURES | TYE_ABI_ASYNC_FEATURE_TASK_GROUP)
#define TYE_ABI_OBJECT_LIFECYCLE_VERSION 1u
#define TYE_ABI_SYSTEM_HOST_VERSION 1u
#define TYE_ABI_SYSTEM_PLAN_VERSION 1u
#define TYE_ABI_COMMAND_DESCRIPTOR_VERSION 2u
#define TYE_ABI_COMMAND_BIND_HOST_VERSION 2u
#define TYE_ABI_COMMAND_RUN_HOST_VERSION 1u
#define TYE_ABI_COMMAND_BIND_ENVIRONMENT_VERSION 2u
#define TYE_ABI_CAPABILITY_HOST_VERSION 1u
#define TYE_ABI_ASYNC_WORK_HOST_VERSION 1u
#define TYE_ABI_ASYNC_TASK_GROUP_HOST_VERSION 1u
#define TYE_ABI_ASYNC_COMPLETION_VERSION 1u
#define TYE_ABI_WORK_LIFECYCLE_INTERFACE_ID UINT64_C(0x463be907ad8251fc)
#define TYE_ABI_WORK_LIFECYCLE_CONTRACT_HASH UINT64_C(0x10e3f794bc628ad5)
#define TYE_ABI_WORK_LIFECYCLE_VERSION 1u
/* Replaces the mixed TaskSubmit/Arm table; the old ID is never queried. */
#define TYE_WORK_SOURCE_HOST_INTERFACE_ID UINT64_C(0xc2b6da83c47894e1)
#define TYE_WORK_SOURCE_HOST_CONTRACT_HASH UINT64_C(0x4cf32355b06fe46f)
#define TYE_WORK_SOURCE_HOST_VERSION 1u
#define TYE_ABI_HOST_EXTENSION_QUERY_VERSION 1u

#define TYE_ABI_CONTROL_ACCESS_NONE 0u
#define TYE_ABI_CONTROL_ACCESS_READ 1u
#define TYE_ABI_CONTROL_ACCESS_WRITE 2u
#define TYE_ABI_DATA_TYPE_NONE 0u
#define TYE_ABI_DATA_TYPE_STANDARD_LAYOUT 1u
#define TYE_ABI_DATA_TYPE_TRIVIALLY_COPYABLE 2u
#define TYE_ABI_DATA_TYPE_TRIVIALLY_DESTRUCTIBLE 4u

typedef struct TyeAbiHandle {
    uint32_t Index;
    uint32_t Generation;
} TyeAbiHandle;

typedef struct TyeAbiGenerationOwner {
    TyeAbiHandle Module;
    uint64_t CodeGeneration;
} TyeAbiGenerationOwner;

typedef struct TyeAbiAsyncScopeIdentity {
    uint32_t Kind;
    uint32_t Reserved0;
    uint64_t Identity;
    uint64_t Generation;
    uint64_t Reserved[1];
} TyeAbiAsyncScopeIdentity;

typedef struct TyeAbiOpaqueHandle {
    uint32_t Index;
    uint32_t Generation;
    uint64_t Provider;
} TyeAbiOpaqueHandle;

typedef struct TyeAbiTaskHandle {
    TyeAbiOpaqueHandle Group;
    uint32_t Index;
    uint32_t Generation;
} TyeAbiTaskHandle;

typedef struct TyeAbiModuleError {
    char Code[TYE_ABI_MODULE_ERROR_CODE_CAPACITY];
    char Message[TYE_ABI_MODULE_ERROR_MESSAGE_CAPACITY];
} TyeAbiModuleError;

typedef struct TyeAbiCapabilityRequest {
    uint32_t StructSize;
    uint32_t MinimumVersion;
    uint32_t InterfaceSize;
    uint32_t Reserved0;
    uint64_t Capability;
    uint64_t ContractHash;
    TyeAbiGenerationOwner Owner;
    uint64_t Reserved[2];
} TyeAbiCapabilityRequest;

typedef struct TyeAbiCapabilityHostApi {
    uint32_t StructSize;
    uint32_t InterfaceVersion;
    uint64_t ContractHash;
    void* Context;
    uint32_t (TYE_ABI_CALL *Acquire)(
        void*, const TyeAbiCapabilityRequest*, TyeAbiOpaqueHandle*,
        const void**, uint32_t*, TyeAbiGenerationOwner*, uint64_t*,
        TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *AcquireForOwner)(
        void*, const TyeAbiCapabilityRequest*, TyeAbiGenerationOwner,
        TyeAbiOpaqueHandle*, const void**, uint32_t*,
        TyeAbiGenerationOwner*, uint64_t*, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *Release)(
        void*, TyeAbiOpaqueHandle, TyeAbiModuleError*);
    uint64_t Reserved[4];
} TyeAbiCapabilityHostApi;

typedef struct TyeAbiStringView {
    const char* Data;
    uint64_t Size;
} TyeAbiStringView;

typedef struct TyeAbiCommandIdentity {
    uint64_t Host;
    uint32_t Slot;
    uint32_t Generation;
} TyeAbiCommandIdentity;

typedef struct TyeAbiStateWriter {
    void* Context;
    uint32_t (TYE_ABI_CALL *Write)(
        void* context,
        const void* data,
        uint64_t size);
} TyeAbiStateWriter;

typedef struct TyeAbiStateReader {
    const void* Data;
    uint64_t Size;
} TyeAbiStateReader;

typedef struct TyeAbiExecutionIdentity {
    uint64_t ExecutionSet;
    uint64_t PlanGeneration;
    uint64_t Partition;
    uint64_t Epoch;
    uint64_t CommandHost;
    uint32_t CommandSlot;
    uint32_t CommandGeneration;
    TyeAbiGenerationOwner Owner;
    TyeAbiHandle World;
    TyeAbiAsyncScopeIdentity AsyncScope;
} TyeAbiExecutionIdentity;

typedef struct TyeAbiHostExtensionRequest {
    uint32_t StructSize;
    uint32_t MinimumVersion;
    uint32_t MinimumStructSize;
    uint32_t Scope;
    uint64_t InterfaceId;
    uint64_t ContractHash;
    uint64_t Reserved[2];
} TyeAbiHostExtensionRequest;

typedef struct TyeAbiHostExtensionQueryApi {
    uint32_t StructSize;
    uint32_t InterfaceVersion;
    uint64_t InterfaceId;
    uint64_t ContractHash;
    uint32_t Scope;
    uint32_t Lifetime;
    void* Context;
    uint32_t (TYE_ABI_CALL *QueryExtension)(
        void*, const TyeAbiHostExtensionRequest*, void*, uint32_t,
        TyeAbiModuleError*);
    uint64_t Reserved[4];
} TyeAbiHostExtensionQueryApi;

typedef struct TyeAbiDiagnosticSubject {
    uint32_t StructSize;
    uint32_t Kind;
    uint64_t Values[4];
    uint64_t Reserved[2];
} TyeAbiDiagnosticSubject;

typedef struct TyeAbiDiagnosticEvent {
    uint32_t StructSize;
    uint32_t Severity;
    uint64_t Code;
    TyeAbiStringView CodeName;
    TyeAbiStringView Message;
    const TyeAbiDiagnosticSubject* Subjects;
    uint32_t SubjectCount;
    uint32_t Reserved0;
    uint64_t Reserved[2];
} TyeAbiDiagnosticEvent;

typedef struct TyeAbiDiagnosticHostApi {
    uint32_t StructSize;
    uint32_t InterfaceVersion;
    uint64_t ContractHash;
    void* Context;
    uint32_t (TYE_ABI_CALL *Emit)(
        void* context,
        const TyeAbiDiagnosticEvent* event,
        TyeAbiModuleError* error);
    uint64_t Reserved[4];
} TyeAbiDiagnosticHostApi;

typedef struct TyeAbiControlAccessRequest {
    uint32_t StructSize;
    uint8_t Scope;
    uint8_t Access;
    uint16_t Reserved0;
    uint64_t Type;
    TyeAbiHandle World;
    uint32_t InterfaceVersion;
    uint32_t InterfaceSize;
    uint64_t ContractHash;
    TyeAbiExecutionIdentity Execution;
    uint64_t Reserved[2];
} TyeAbiControlAccessRequest;

typedef struct TyeAbiControlAccessView {
    uint32_t StructSize;
    uint32_t Reserved0;
    TyeAbiOpaqueHandle Borrow;
    TyeAbiGenerationOwner Owner;
    const void* Interface;
    void* Instance;
    uint32_t InterfaceVersion;
    uint32_t InterfaceSize;
    uint64_t ContractHash;
    uint64_t Reserved[2];
} TyeAbiControlAccessView;

typedef struct TyeAbiControlAccessHostApi {
    uint32_t StructSize;
    uint32_t InterfaceVersion;
    uint64_t ContractHash;
    uint64_t ProviderIdentity;
    void* Context;
    uint32_t (TYE_ABI_CALL *Declare)(
        void*, const TyeAbiControlAccessRequest*, TyeAbiOpaqueHandle*,
        TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *Resolve)(
        void*, TyeAbiOpaqueHandle, const TyeAbiExecutionIdentity*,
        TyeAbiControlAccessView*, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *Release)(
        void*, TyeAbiOpaqueHandle, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *QueryOwner)(
        void*, TyeAbiOpaqueHandle, TyeAbiGenerationOwner*,
        TyeAbiModuleError*);
    void (TYE_ABI_CALL *EndExecution)(
        void*, const TyeAbiExecutionIdentity*);
    uint64_t Reserved[3];
} TyeAbiControlAccessHostApi;

typedef struct TyeAbiResourceRequest {
    uint32_t StructSize;
    uint8_t Access;
    uint8_t Reserved0;
    uint16_t Reserved1;
    uint64_t Type;
    TyeAbiHandle Resource;
    uint64_t ExpectedPayloadRevision;
    uint32_t PayloadSize;
    uint32_t PayloadAlignment;
    TyeAbiExecutionIdentity Execution;
    uint64_t Reserved[2];
} TyeAbiResourceRequest;

typedef struct TyeAbiResourceView {
    uint32_t StructSize;
    uint8_t Access;
    uint8_t Reserved0;
    uint16_t Reserved1;
    uint64_t Type;
    TyeAbiOpaqueHandle Borrow;
    TyeAbiHandle Resource;
    TyeAbiGenerationOwner Owner;
    const void* Payload;
    uint64_t PayloadRevision;
    uint32_t PayloadSize;
    uint32_t PayloadAlignment;
    uint64_t Reserved[2];
} TyeAbiResourceView;

typedef struct TyeAbiResourceHostApi {
    uint32_t StructSize;
    uint32_t InterfaceVersion;
    uint64_t ContractHash;
    uint64_t ProviderIdentity;
    void* Context;
    uint32_t (TYE_ABI_CALL *Allocate)(
        void*, uint64_t, TyeAbiHandle*, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *Release)(
        void*, uint64_t, TyeAbiHandle, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *RetainForReload)(
        void*, uint64_t, TyeAbiHandle, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *IsActive)(void*, uint64_t, TyeAbiHandle);
    uint32_t (TYE_ABI_CALL *Declare)(
        void*, const TyeAbiResourceRequest*, TyeAbiOpaqueHandle*,
        TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *Borrow)(
        void*, TyeAbiOpaqueHandle, const TyeAbiResourceRequest*,
        TyeAbiResourceView*, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *ReleaseBorrow)(
        void*, TyeAbiOpaqueHandle, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *QueryBorrow)(
        void*, TyeAbiOpaqueHandle, TyeAbiResourceView*, TyeAbiModuleError*);
    void (TYE_ABI_CALL *EndExecution)(
        void*, const TyeAbiExecutionIdentity*);
    uint64_t Reserved[4];
} TyeAbiResourceHostApi;

typedef struct TyeAbiHostPortRegistration {
    uint32_t StructSize;
    uint8_t Scope;
    uint8_t Multiplicity;
    uint16_t Reserved0;
    uint64_t Port;
    uint64_t ProviderObject;
    TyeAbiHandle World;
    uint32_t ContractVersion;
    uint32_t CommandFormatVersion;
    uint64_t ContractHash;
    uint64_t CommandFormatHash;
    TyeAbiGenerationOwner Owner;
    uint64_t Reserved[2];
} TyeAbiHostPortRegistration;

typedef struct TyeAbiHostPortConnection {
    uint32_t StructSize;
    uint8_t Scope;
    uint8_t Policy;
    uint16_t Reserved0;
    uint64_t Port;
    TyeAbiHandle World;
    uint32_t ContractVersion;
    uint32_t CommandFormatVersion;
    uint64_t ContractHash;
    uint64_t CommandFormatHash;
    TyeAbiGenerationOwner Owner;
    uint64_t Reserved[2];
} TyeAbiHostPortConnection;

typedef struct TyeAbiHostPortHostApi {
    uint32_t StructSize;
    uint32_t InterfaceVersion;
    uint64_t ContractHash;
    void* Context;
    uint32_t (TYE_ABI_CALL *Register)(
        void*, const TyeAbiHostPortRegistration*, TyeAbiOpaqueHandle*,
        TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *Unregister)(
        void*, TyeAbiOpaqueHandle, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *Connect)(
        void*, const TyeAbiHostPortConnection*, TyeAbiOpaqueHandle*,
        TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *Disconnect)(
        void*, TyeAbiOpaqueHandle, TyeAbiModuleError*);
    uint64_t Reserved[4];
} TyeAbiHostPortHostApi;

typedef struct TyeAbiWorldLauncherBindingView {
    uint32_t StructSize;
    uint8_t Activation;
    uint8_t Policy;
    uint8_t State;
    uint8_t Reserved0;
    TyeAbiHandle Binding;
    uint64_t Revision;
    TyeAbiHandle World;
    uint64_t Launcher;
    uint64_t Control;
    TyeAbiGenerationOwner Owner;
    TyeAbiHandle Port;
    uint32_t Reserved1;
    uint64_t Reserved[2];
} TyeAbiWorldLauncherBindingView;

typedef struct TyeAbiLauncherBindingContext {
    uint32_t StructSize;
    uint32_t InterfaceVersion;
    uint64_t ContractHash;
    TyeAbiWorldLauncherBindingView Binding;
    TyeAbiHostPortHostApi Ports;
    uint64_t Reserved[4];
} TyeAbiLauncherBindingContext;

typedef struct TyeAbiAsyncWorkRequest {
    uint32_t StructSize;
    uint32_t Kind;
    uint64_t BudgetBytes;
    uint32_t DrainBeforeCommit;
    uint32_t Reserved0;
    uint64_t Reserved[2];
} TyeAbiAsyncWorkRequest;

typedef struct TyeAbiAsyncWorkView {
    uint32_t StructSize;
    uint32_t State;
    TyeAbiOpaqueHandle Work;
    TyeAbiExecutionIdentity Execution;
    uint64_t Trigger;
    uint64_t Sequence;
    uint64_t ResultBytes;
    uint32_t Terminal;
    uint32_t CancelReason;
    TyeAbiOpaqueHandle Result;
} TyeAbiAsyncWorkView;

typedef struct TyeAbiAsyncTriggerView {
    uint32_t StructSize;
    uint32_t State;
    TyeAbiOpaqueHandle Trigger;
    TyeAbiOpaqueHandle Work;
    TyeAbiOpaqueHandle Result;
    uint64_t Sequence;
    uint32_t Terminal;
    uint32_t PendingTargets;
    uint64_t Reserved[2];
} TyeAbiAsyncTriggerView;

typedef struct TyeAbiAsyncTriggerClaim {
    TyeAbiOpaqueHandle Trigger;
    uint64_t TargetHost;
    uint32_t TargetSlot;
    uint32_t TargetGeneration;
    uint64_t Sequence;
    uint64_t ClaimRevision;
} TyeAbiAsyncTriggerClaim;

typedef struct TyeAbiAsyncResultView {
    uint32_t StructSize;
    uint32_t Version;
    uint64_t Type;
    TyeAbiOpaqueHandle Borrow;
    const void* Data;
    uint64_t Size;
    uint64_t Sequence;
    uint64_t Reserved[2];
} TyeAbiAsyncResultView;

typedef struct TyeAbiAsyncLocalStateRequest {
    uint32_t StructSize;
    uint32_t Reserved0;
    TyeAbiExecutionIdentity Execution;
    uint64_t StateType;
    uint64_t InitialValue;
    uint64_t BudgetBytes;
    uint64_t Reserved[2];
} TyeAbiAsyncLocalStateRequest;

typedef struct TyeAbiAsyncLocalStateView {
    uint32_t StructSize;
    uint32_t Claimed;
    TyeAbiOpaqueHandle State;
    uint64_t StateType;
    uint64_t Value;
    uint64_t StateRevision;
    uint64_t ClaimRevision;
    uint64_t Reserved[2];
} TyeAbiAsyncLocalStateView;

typedef struct TyeAbiAsyncAccessPartition {
    uint32_t StructSize;
    uint32_t Mode;
    uint64_t Domain;
    uint64_t Provider;
    uint64_t Object;
    uint64_t Type;
    uint64_t Begin;
    uint64_t End;
    uint64_t Reserved[2];
} TyeAbiAsyncAccessPartition;

typedef struct TyeAbiAsyncTaskGroupRequest {
    uint32_t StructSize;
    uint32_t Reserved0;
    TyeAbiExecutionIdentity Execution;
    TyeAbiOpaqueHandle ParentWork;
    TyeAbiOpaqueHandle ParentGroup;
    const TyeAbiAsyncAccessPartition* ParentAccess;
    uint32_t ParentAccessCount;
    uint32_t Reserved1;
    uint64_t BudgetBytes;
    uint64_t Reserved[2];
} TyeAbiAsyncTaskGroupRequest;

typedef struct TyeAbiAsyncTaskRequest {
    uint32_t StructSize;
    uint32_t Flags;
    void* Context;
    uint32_t (TYE_ABI_CALL *Invoke)(
        void* context,
        uint32_t cancellationRequested);
    const TyeAbiAsyncAccessPartition* Access;
    uint32_t AccessCount;
    uint32_t Reserved0;
    uint64_t BudgetBytes;
    uint64_t Reserved[3];
} TyeAbiAsyncTaskRequest;

typedef struct TyeAbiAsyncTaskGroupView {
    uint32_t StructSize;
    uint32_t State;
    TyeAbiOpaqueHandle Group;
    TyeAbiExecutionIdentity Execution;
    uint64_t PendingTasks;
    uint64_t StateRevision;
    uint64_t Reserved[2];
} TyeAbiAsyncTaskGroupView;

typedef struct TyeAbiAsyncCompletionAdapter {
    uint32_t StructSize;
    uint32_t InterfaceVersion;
    uint64_t InterfaceId;
    uint64_t ContractHash;
    uint32_t Scope;
    uint32_t Lifetime;
    void* Context;
    uint32_t (TYE_ABI_CALL *Complete)(
        void*, TyeAbiOpaqueHandle, uint64_t, uint64_t, uint32_t,
        const void*, uint64_t, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *Fail)(
        void*, TyeAbiOpaqueHandle, uint64_t, TyeAbiModuleError*);
    uint64_t Reserved[4];
} TyeAbiAsyncCompletionAdapter;

/* Independent lifecycle extension. The published async-v1 tables above and
 * below are unchanged. Source adapter ownership transfers only on successful Arm.
 * Exit is a last-work-access declaration, NOT a physical exit proof. */
typedef struct TyeAbiAsyncTaskRequestV2 {
    uint32_t StructSize;
    uint32_t Flags;
    void* Context;
    uint32_t (TYE_ABI_CALL *Invoke)(void*, const TyeWorkCancellationV1*);
    const TyeAbiAsyncAccessPartition* Access;
    uint32_t AccessCount;
    uint32_t Reserved0;
    uint64_t BudgetBytes;
    uint64_t Reserved[3];
} TyeAbiAsyncTaskRequestV2;

typedef struct TyeAbiExternalWorkV1 {
    uint32_t StructSize;
    uint32_t InterfaceVersion;
    TyeAbiOpaqueHandle Work;
    uint64_t Sequence;
    TyeAbiAsyncCompletionAdapter Completion;
    TyeWorkCancellationV1 Cancellation;
    uint32_t (TYE_ABI_CALL *ConfirmExit)(void*, TyeAbiOpaqueHandle, uint64_t, TyeAbiModuleError*);
} TyeAbiExternalWorkV1;

/* Common header for the new access/task/source interfaces. Context belongs to
 * the scope and lifetime specified by Host, never to the copying consumer. */
typedef struct TyeHostTableHeaderV1 {
    uint32_t StructSize, InterfaceVersion;
    uint64_t InterfaceId, ContractHash;
    uint32_t Scope, Lifetime;
    void* Context;
} TyeHostTableHeaderV1;

/* Arm preserves the existing WorkSource/Completion ownership contract. */
typedef struct TyeWorkSourceHostV1 {
    TyeHostTableHeaderV1 Header;
    uint64_t GrantedFeatures;
    uint32_t (TYE_ABI_CALL *Arm)(void*, uint64_t, const TyeAbiAsyncWorkRequest*,
        const TyeWorkSourceV1*, TyeAbiExternalWorkV1*, TyeAbiModuleError*);
} TyeWorkSourceHostV1;

typedef struct TyeAbiWorkLifecycleHostV1 {
    uint32_t StructSize;
    uint32_t InterfaceVersion;
    uint64_t InterfaceId;
    uint64_t ContractHash;
    uint32_t Scope;
    uint32_t Lifetime;
    uint64_t GrantedFeatures;
    void* Context;
    uint32_t (TYE_ABI_CALL *TaskSubmit)(void*, TyeAbiOpaqueHandle,
        const TyeAbiAsyncTaskRequestV2*, TyeAbiTaskHandle*, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *Arm)(void*, uint64_t, const TyeAbiAsyncWorkRequest*,
        const TyeWorkSourceV1*, TyeAbiExternalWorkV1*, TyeAbiModuleError*);
} TyeAbiWorkLifecycleHostV1;

/* CommandRun-scoped table. Do not retain this table or Context after Run. */
typedef struct TyeAbiAsyncWorkHostApi {
    uint32_t StructSize;
    uint32_t InterfaceVersion;
    uint64_t InterfaceId;
    uint64_t ContractHash;
    uint32_t Scope;
    uint32_t Lifetime;
    uint64_t GrantedFeatures;
    void* Context;
    uint32_t (TYE_ABI_CALL *WorkComplete)(
        void*, TyeAbiOpaqueHandle, uint64_t, uint64_t, uint32_t,
        const void*, uint64_t, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *WorkFail)(
        void*, TyeAbiOpaqueHandle, uint64_t, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *WorkCancel)(
        void*, TyeAbiOpaqueHandle, uint32_t, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *WorkQuery)(
        void*, TyeAbiOpaqueHandle, TyeAbiAsyncWorkView*,
        TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *WorkReap)(
        void*, TyeAbiOpaqueHandle, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *TriggerArm)(
        void*, uint64_t, const TyeAbiAsyncWorkRequest*, TyeAbiOpaqueHandle*,
        uint64_t*, TyeAbiAsyncCompletionAdapter*, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *TriggerQuery)(
        void*, TyeAbiOpaqueHandle, TyeAbiAsyncTriggerView*,
        TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *TriggerClaim)(
        void*, uint64_t, uint64_t,
        TyeAbiAsyncTriggerClaim*, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *TriggerCommit)(
        void*, TyeAbiAsyncTriggerClaim, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *TriggerAbort)(
        void*, TyeAbiAsyncTriggerClaim, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *ResultBorrow)(
        void*, TyeAbiOpaqueHandle, const TyeAbiExecutionIdentity*, uint64_t,
        uint32_t, TyeAbiAsyncResultView*, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *ResultRelease)(
        void*, TyeAbiOpaqueHandle, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *LocalBind)(
        void*, const TyeAbiAsyncLocalStateRequest*, TyeAbiOpaqueHandle*,
        TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *LocalQuery)(
        void*, TyeAbiOpaqueHandle, TyeAbiAsyncLocalStateView*,
        TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *LocalClaim)(
        void*, TyeAbiOpaqueHandle, uint64_t, TyeAbiAsyncLocalStateView*,
        TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *LocalCommit)(
        void*, TyeAbiOpaqueHandle, uint64_t, uint64_t, uint64_t,
        TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *LocalCancelClaim)(
        void*, TyeAbiOpaqueHandle, uint64_t, uint64_t, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *LocalRelease)(
        void*, TyeAbiOpaqueHandle, TyeAbiModuleError*);
    uint64_t Reserved[4];
} TyeAbiAsyncWorkHostApi;

/* CommandRun-scoped table. Do not retain this table or Context after Run. */
typedef struct TyeAbiAsyncTaskGroupHostApi {
    uint32_t StructSize;
    uint32_t InterfaceVersion;
    uint64_t InterfaceId;
    uint64_t ContractHash;
    uint32_t Scope;
    uint32_t Lifetime;
    uint64_t GrantedFeatures;
    void* Context;
    uint32_t (TYE_ABI_CALL *TaskGroupBegin)(
        void*, const TyeAbiAsyncTaskGroupRequest*, TyeAbiOpaqueHandle*,
        TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *TaskSubmit)(
        void*, TyeAbiOpaqueHandle, const TyeAbiAsyncTaskRequest*,
        TyeAbiTaskHandle*, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *TaskGroupCancel)(
        void*, TyeAbiOpaqueHandle, uint32_t, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *TaskGroupJoin)(
        void*, TyeAbiOpaqueHandle, uint64_t, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *TaskGroupQuery)(
        void*, TyeAbiOpaqueHandle, TyeAbiAsyncTaskGroupView*,
        TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *TaskGroupRelease)(
        void*, TyeAbiOpaqueHandle, TyeAbiModuleError*);
    uint64_t Reserved[4];
} TyeAbiAsyncTaskGroupHostApi;

/* Minimum version-1 prefixes accepted by QueryExtension. */
#define TYE_ABI_ASYNC_WORK_HOST_V1_PREFIX_SIZE \
    ((uint32_t)offsetof(TyeAbiAsyncWorkHostApi, WorkComplete))
#define TYE_ABI_ASYNC_TASK_GROUP_HOST_V1_PREFIX_SIZE \
    ((uint32_t)offsetof(TyeAbiAsyncTaskGroupHostApi, TaskGroupBegin))

/* Read-only values from one actual Bind. Native copy operations below use an
 * explicitly negotiated C++ representation; this record exposes no Core
 * context pointer or authority. All calls authenticate the original callback. */
typedef struct TyeAbiCommandBindEnvironmentV2 {
    uint32_t StructSize, InterfaceVersion;
    uint64_t ContractHash;
    TyeAbiCommandIdentity Command;
    TyeAbiGenerationOwner Owner;
    uint32_t CapabilityProviderCount, CapabilityProviderScopeSpecified;
    uint64_t NativeContractHash;
    uint32_t NativeContextsSize, NativeContextsAlignment;
    uint32_t NativeAccessSize, NativeAccessAlignment;
    uint64_t Reserved[2];
} TyeAbiCommandBindEnvironmentV2;

typedef struct TyeAbiCommandBindHostApi {
    uint32_t StructSize;
    uint32_t InterfaceVersion;
    uint64_t ContractHash;
    void* Context;
    uint32_t (TYE_ABI_CALL *DeclareAccess)(
        void*, uint64_t, uint64_t, uint64_t, uint64_t, uint32_t,
        TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *AssociateWorld)(
        void*, TyeAbiHandle, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *BindControl)(
        void*, const TyeAbiControlAccessRequest*, TyeAbiOpaqueHandle*,
        TyeAbiGenerationOwner*, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *BindResource)(
        void*, const TyeAbiResourceRequest*, TyeAbiOpaqueHandle*,
        TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *BindCapability)(
        void*, uint64_t, uint32_t, uint32_t, uint64_t, TyeAbiOpaqueHandle*,
        TyeAbiModuleError*);
    TyeAbiHostExtensionQueryApi Extensions;
    /* v2 replaces the old reserved tail; v1 is not a callable fallback.
     * Output buffers stay unchanged on failure. CopyNativeContexts requires
     * a constructed empty C++ context owner of the exact advertised type.
     * Native declarations are borrowed constructed C++ objects, never tokens. */
    uint32_t (TYE_ABI_CALL *GetEnvironment)(
        void*, TyeAbiCommandBindEnvironmentV2*, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *CopyCapabilityProviders)(
        void*, TyeAbiGenerationOwner*, uint32_t, uint32_t*, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *CopyNativeContexts)(
        void*, uint64_t, void*, uint32_t, uint32_t, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *DeclareNativeAccess)(
        void*, uint64_t, const void*, uint32_t, uint32_t, TyeAbiModuleError*);
} TyeAbiCommandBindHostApi;

typedef struct TyeAbiCommandRunHostApi {
    uint32_t StructSize;
    uint32_t InterfaceVersion;
    uint64_t ContractHash;
    void* Context;
    TyeAbiExecutionIdentity Execution;
    uint32_t (TYE_ABI_CALL *ResolveControl)(
        void*, TyeAbiOpaqueHandle, TyeAbiControlAccessView*,
        TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *ResolveResource)(
        void*, TyeAbiOpaqueHandle, TyeAbiResourceView*,
        TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *ResolveCapability)(
        void*, TyeAbiOpaqueHandle, const void**, uint32_t*, uint64_t*,
        TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *ReleaseBorrow)(
        void*, TyeAbiOpaqueHandle, TyeAbiModuleError*);
    TyeAbiHostExtensionQueryApi Extensions;
    uint64_t Reserved[4];
} TyeAbiCommandRunHostApi;

typedef struct TyeAbiCommandResult {
    uint32_t StructSize;
    uint32_t Status;
    uint32_t Severity;
    uint32_t FailureImpact;
    TyeAbiStringView Code;
    TyeAbiStringView Message;
    uint64_t Reserved[2];
} TyeAbiCommandResult;






typedef struct TyeAbiObjectQuiesceContext {
    uint32_t StructSize;
    uint32_t Reason;
    TyeAbiOpaqueHandle Transaction;
    TyeAbiGenerationOwner Owner;
    TyeAbiHandle World;
    uint64_t Reserved[2];
} TyeAbiObjectQuiesceContext;

typedef struct TyeAbiObjectHostContext {
    uint32_t StructSize;
    uint32_t InterfaceVersion;
    uint64_t ContractHash;
    TyeAbiGenerationOwner Owner;
    TyeAbiHandle World;
    TyeAbiResourceHostApi Resources;
    TyeAbiCapabilityHostApi Capabilities;
    TyeAbiControlAccessHostApi Controls;
    TyeAbiHostPortHostApi Ports;
    TyeAbiHostExtensionQueryApi Extensions;
    TyeAbiDiagnosticHostApi Diagnostics;
    const TyeAbiLauncherBindingContext* LauncherBinding;
    uint64_t Reserved[4];
} TyeAbiObjectHostContext;


typedef struct TyeAbiFieldDescriptor {
    uint32_t StructSize;
    uint32_t Reserved0;
    TyeAbiStringView Name;
    uint64_t Type;
    uint32_t Offset;
    uint32_t Size;
    uint32_t ArrayExtent;
    uint32_t Reserved1;
    uint64_t Reserved[2];
} TyeAbiFieldDescriptor;

typedef struct TyeAbiDataTypeDescriptor {
    uint32_t StructSize;
    uint32_t DescriptorVersion;
    uint64_t ContractHash;
    uint64_t Type;
    TyeAbiStringView Name;
    uint32_t SchemaVersion;
    uint32_t Size;
    uint32_t Alignment;
    uint32_t Flags;
    uint64_t LayoutHash;
    const TyeAbiFieldDescriptor* Fields;
    uint32_t FieldCount;
    uint32_t Reserved0;
    uint64_t Reserved[2];
} TyeAbiDataTypeDescriptor;


typedef struct TyeAbiHostPortDescriptor {
    uint32_t StructSize;
    uint32_t DescriptorVersion;
    uint64_t ContractHash;
    uint64_t Port;
    TyeAbiStringView Name;
    uint64_t ProviderObject;
    uint8_t Scope;
    uint8_t Multiplicity;
    uint16_t Reserved0;
    uint32_t ContractVersion;
    uint32_t CommandFormatVersion;
    uint64_t CommandFormatHash;
    uint64_t Reserved[2];
} TyeAbiHostPortDescriptor;

typedef struct TyeAbiHostPortRequirementDescriptor {
    uint32_t StructSize;
    uint32_t DescriptorVersion;
    uint64_t ContractHash;
    uint64_t Port;
    TyeAbiStringView Name;
    uint64_t ConsumerObject;
    uint8_t Scope;
    uint8_t Policy;
    uint16_t Reserved0;
    uint32_t ContractVersion;
    uint32_t CommandFormatVersion;
    uint64_t CommandFormatHash;
    uint64_t Reserved[2];
} TyeAbiHostPortRequirementDescriptor;


typedef struct TyeAbiResourceLoaderDescriptor {
    uint32_t StructSize;
    int32_t Priority;
    /* Nonzero user-defined Loader/ResourceType contract identity. The Host
       preserves it in declaration validation; it is not an importer ABI hash
       or permission to invoke a loader without its actual capability. */
    uint64_t ContractHash;
    uint64_t Loader;
    uint64_t ResourceType;
    TyeAbiStringView Name;
    uint64_t Reserved[2];
} TyeAbiResourceLoaderDescriptor;

typedef struct TyeAbiDependencyDescriptor {
    uint32_t StructSize;
    uint32_t Reserved0;
    TyeAbiStringView ModuleId;
    TyeAbiStringView MinInclusive;
    TyeAbiStringView MaxExclusive;
    uint64_t Reserved[2];
} TyeAbiDependencyDescriptor;

typedef struct TyeAbiCapabilityDescriptor {
    uint32_t StructSize;
    uint32_t Version;
    uint64_t ContractHash;
    uint64_t Capability;
    TyeAbiStringView Name;
    uint32_t InterfaceSize;
    uint32_t Reserved0;
    const void* Interface;
    uint64_t Reserved[2];
} TyeAbiCapabilityDescriptor;


typedef struct TyeAbiRuntimeContractSummary {
    uint32_t StructSize;
    uint32_t SummaryVersion;
    uint64_t ContractHash;
    uint32_t ExportedControlCount;
    uint32_t ExportedSystemCount;
    uint32_t ExportedHostPortCount;
    uint32_t RequiredHostPortCount;
    uint32_t LauncherPairingCount;
    uint32_t Reserved0;
    uint64_t ExportedControlHash;
    uint64_t ExportedSystemHash;
    uint64_t ExportedHostPortHash;
    uint64_t RequiredHostPortHash;
    uint64_t LauncherPairingHash;
    uint64_t Reserved[2];
} TyeAbiRuntimeContractSummary;


typedef struct TyeAbiModuleLoadHost {
    uint32_t StructSize;
    uint32_t AbiVersion;
    uint64_t ContractHash;
    TyeAbiGenerationOwner Owner;
    TyeAbiResourceHostApi Resources;
    TyeAbiControlAccessHostApi Controls;
    TyeAbiHostPortHostApi Ports;
    TyeAbiHostExtensionQueryApi Extensions;
    TyeAbiDiagnosticHostApi Diagnostics;
    uint64_t Reserved[4];
} TyeAbiModuleLoadHost;



#pragma pack(pop)


#endif
