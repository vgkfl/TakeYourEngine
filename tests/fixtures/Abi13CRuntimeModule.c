#include <stdlib.h>
#include <string.h>
#include <stdio.h>

static void PlanLifetimeTrace(char event) {
    const char* path = getenv("TYE_TEST_PLAN_LIFETIME_TRACE");
    if (path) {
        FILE* file = fopen(path, "a");
        if (file) { fputc(event, file); fclose(file); }
    }
}

#include <ModuleManager/include/Interface/tye/module/ModuleProtocolCApi.h>
#include <ModuleManager/include/Interface/tye/module/ExecutionLocationCApi.h>
#include <ModuleManager/include/Support/tye/module/ModuleDeclarationIdentity.h>
#include <ModuleManager/include/Support/tye/module/HostRequestAuthor.h>
#include <ModuleManager/include/Interface/tye/module/AccessTaskCApi.h>
#ifdef TYE_RESOURCE_CODEC_PROVIDER_FIXTURE
#include <ResourceManager/include/Interface/tye/resource/ResourceCodecProviderCApi.h>
#include <ResourceManager/include/Interface/tye/resource/ResourceNativeCApi.h>
#include "ResourceNativeOwnerFixture.h"
_Static_assert(sizeof(TyeAbiResourceNativeRequestV1) == 80, "native request layout");
_Static_assert(sizeof(TyeAbiResourceNativeViewV1) == 96, "native view layout");
_Static_assert(sizeof(TyeAbiResourceNativeHostV1) == 72, "native host layout");

uint32_t ResourceCodecRegisterFromC(const TyeAbiModuleLoadHost* host,
    const TyeAbiResourceCodecRegistrationV1* registration, TyeAbiModuleError* error) {
    TyeAbiHostExtensionRequest request = {0};
    TyeAbiResourceCodecProviderHostV1 api = {0};
    TyeAbiModuleError rejected = {0};
    unsigned char prefix[sizeof(api) + 8];
    size_t i;
    request.StructSize = sizeof(request);
    request.MinimumVersion = 1;
    request.MinimumStructSize = TYE_ABI_RESOURCE_CODEC_PROVIDER_PREFIX_SIZE;
    request.Scope = TYE_ABI_HOST_SCOPE_MODULE_LOAD;
    request.InterfaceId = TYE_ABI_RESOURCE_CODEC_PROVIDER_ID;
    request.ContractHash = TYE_ABI_RESOURCE_CODEC_PROVIDER_HASH;
    memset(prefix, 0x5a, sizeof(prefix));
    if (!host->Extensions.QueryExtension(host->Extensions.Context, &request, prefix,
            TYE_ABI_RESOURCE_CODEC_PROVIDER_PREFIX_SIZE, error)) return 0;
    for (i = TYE_ABI_RESOURCE_CODEC_PROVIDER_PREFIX_SIZE; i < sizeof(prefix); ++i)
        if (prefix[i] != 0x5a) return 0;
    request.MinimumStructSize = sizeof(api);
    if (!host->Extensions.QueryExtension(host->Extensions.Context, &request, &api, sizeof(api), error)) return 0;
    request.ContractHash ^= 1;
    if (host->Extensions.QueryExtension(host->Extensions.Context, &request, prefix, sizeof(prefix), &rejected)) return 0;
    if (!api.Register(api.Context, registration, error)) return 0;
    if (api.Register(api.Context, registration, &rejected) || strcmp(rejected.Code, "resource.codec_duplicate") != 0) return 0;
    return 1;
}
#endif
#ifdef TYE_RESOURCE_LOAD_FIXTURE
#include <ResourceManager/include/Interface/tye/resource/ResourceLoadCApi.h>
#include "ResourceViewFixture.h"
_Static_assert(sizeof(TyeResourceViewKeyV1) == 24, "view key layout");
_Static_assert(sizeof(TyeResourceViewArrayV1) == 56, "view array layout");
_Static_assert(sizeof(TyeResourceViewExportV1) == 496, "view export layout");
_Static_assert(sizeof(TyeResourceViewContractV1) == 280, "view contract layout");
_Static_assert(sizeof(TyeAbiResourceViewRequestV1) == 88, "view request layout");
_Static_assert(sizeof(TyeAbiResourceViewV1) == 552, "view layout");
_Static_assert(offsetof(TyeAbiResourceViewV1, Arrays) == 72, "view arrays offset");
_Static_assert(sizeof(TyeAbiResourceViewHostV1) == 72, "view host layout");
#endif

typedef struct FixtureSystem {
    TyeAbiGenerationOwner Owner;
    TyeAbiHandle World;
    TyeAbiOpaqueHandle Transaction;
    TyeAbiAsyncCompletionAdapter Completion;
    TyeAbiOpaqueHandle CompletionWork;
    uint64_t CompletionSequence;
    uint32_t CompletionStage;
    uint32_t Prepared;
    uint32_t BindServices;
    uint32_t Runs;
#ifdef TYE_RESOURCE_LOAD_FIXTURE
    TyeAbiOpaqueHandle ResourceLoads[2];
    uint32_t ResourceRuns;
    TyeAbiResourceViewTokenV1 PreviousView;
#ifdef TYE_RESOURCE_CODEC_PROVIDER_FIXTURE
    void* NativeBindings;
#endif
#endif
} FixtureSystem;

static const char CommandName[] = "Abi13C.Command";
static const char SystemName[] = "ABI 13 C System";
#ifdef TYE_RESOURCE_VIEW_CONSUMER_FIXTURE
static const char ModuleId[] = "test.resource.view.consumer";
#else
static const char ModuleId[] = "test.abi13.c_fixture";
#endif
static const char DisplayName[] = "ABI 13 C Fixture";
static const char ModuleVersion[] = "1.0.0";
static const char FeatureWork[] = "work-token";
static const char FeatureTrigger[] = "trigger";
static const char FeatureResult[] = "result-borrow";
static const char FeatureLocal[] = "local-state";
static const char FeatureTaskGroup[] = "structured-task";
static const char FeatureCompletion[] = "completion-adapter";

static void SetError(
    TyeAbiModuleError* error,
    const char* code,
    const char* message) {
    if (error == NULL) return;
    memset(error, 0, sizeof(*error));
    strncpy(error->Code, code, sizeof(error->Code) - 1u);
    strncpy(error->Message, message, sizeof(error->Message) - 1u);
}

static uint64_t DiagnosticCode(const char* text) {
    uint64_t value = UINT64_C(1469598103934665603);
    const unsigned char* cursor = (const unsigned char*)text;
    while (*cursor != 0u) {
        value ^= (uint64_t)*cursor++;
        value *= UINT64_C(1099511628211);
    }
    return value;
}

static uint32_t ExerciseLoadDiagnostic(
    const TyeAbiModuleLoadHost* host) {
    static const char codeName[] = "test.abi13.c_fixture.load";
    static const char message[] = "ABI 13 C fixture load diagnostic.";
    const char* mode = getenv("TYE_TEST_C_DIAGNOSTIC_CASE");
    TyeAbiDiagnosticSubject subject;
    TyeAbiDiagnosticEvent event;
    TyeAbiModuleError error;
    uint32_t emitted;

    if (mode == NULL || mode[0] == '\0') return 1u;
    if (host->Diagnostics.StructSize < sizeof(TyeAbiDiagnosticHostApi) ||
        host->Diagnostics.Context == NULL || host->Diagnostics.Emit == NULL) {
        return 0u;
    }

    memset(&subject, 0, sizeof(subject));
    subject.StructSize = (uint32_t)sizeof(subject);
    subject.Kind = 3u;
    subject.Values[0] = UINT64_C(1);
    subject.Values[1] = (UINT64_C(1) << 32u) | UINT64_C(1);

    memset(&event, 0, sizeof(event));
    event.StructSize = (uint32_t)sizeof(event);
    event.Severity = 1u;
    event.Code = DiagnosticCode(codeName);
    event.CodeName.Data = codeName;
    event.CodeName.Size = sizeof(codeName) - 1u;
    event.Message.Data = message;
    event.Message.Size = sizeof(message) - 1u;
    event.Subjects = &subject;
    event.SubjectCount = 1u;

    if (strcmp(mode, "event-size") == 0) {
        event.StructSize -= 1u;
    } else if (strcmp(mode, "null-subjects") == 0) {
        event.Subjects = NULL;
    } else if (strcmp(mode, "subject-limit") == 0) {
        event.SubjectCount = 9u;
    } else if (strcmp(mode, "event-reserved0") == 0) {
        event.Reserved0 = 1u;
    } else if (strcmp(mode, "event-reserved") == 0) {
        event.Reserved[1] = 1u;
    } else if (strcmp(mode, "severity") == 0) {
        event.Severity = UINT32_MAX;
    } else if (strcmp(mode, "code-zero") == 0) {
        event.Code = 0u;
    } else if (strcmp(mode, "code-null") == 0) {
        event.CodeName.Data = NULL;
    } else if (strcmp(mode, "code-limit") == 0) {
        event.CodeName.Size = UINT64_C(65);
    } else if (strcmp(mode, "message-null") == 0) {
        event.Message.Data = NULL;
    } else if (strcmp(mode, "message-limit") == 0) {
        event.Message.Size = UINT64_C(385);
    } else if (strcmp(mode, "subject-size") == 0) {
        subject.StructSize -= 1u;
    } else if (strcmp(mode, "subject-kind") == 0) {
        subject.Kind = UINT32_MAX;
    } else if (strcmp(mode, "subject-reserved") == 0) {
        subject.Reserved[0] = 1u;
    } else if (strcmp(mode, "valid") != 0) {
        return 0u;
    }

    memset(&error, 0, sizeof(error));
    emitted = host->Diagnostics.Emit(
        host->Diagnostics.Context, &event, &error);
    if (strcmp(mode, "valid") == 0) {
        if (emitted == 0u) return 0u;
    } else if (emitted != 0u || error.Code[0] == '\0') {
        return 0u;
    }
#ifdef TYE_DIAGNOSTIC_ONLY_FIXTURE
    {
        static const char reached[] = "test.abi14.c_fixture.diagnostic_case_reached";
        TyeAbiDiagnosticEvent receipt = {0};
        receipt.StructSize = sizeof(receipt);
        receipt.Severity = 1u;
        receipt.Code = DiagnosticCode(reached);
        receipt.CodeName = (TyeAbiStringView){reached, sizeof(reached) - 1u};
        receipt.Message = (TyeAbiStringView){mode, strlen(mode)};
        if (!host->Diagnostics.Emit(host->Diagnostics.Context, &receipt, &error)) return 0u;
    }
#endif
    return 1u;
}


typedef struct FixtureTaskPayload { uint32_t Value, Nested; } FixtureTaskPayload;
static void TYE_ABI_CALL DropFixtureTask(void* owner) { free(owner); }

static uint32_t TYE_ABI_CALL RunFixtureTask(const TyeTaskInvocationV2* invocation) {
    FixtureTaskPayload* owner = (FixtureTaskPayload*)invocation->Payload;
    const TyeStructuredTaskHostV2* tasks = invocation->Tasks;
    TyeAbiModuleError error = {0};
    if (!owner || !tasks || invocation->Access ||
        tasks->Header.Scope != TYE_ABI_HOST_SCOPE_TASK_RUN) return TYE_TASK_FAILED;
    if (!invocation->Cancellation.IsCancellationRequested) return TYE_TASK_FAILED;
    if (invocation->Cancellation.IsCancellationRequested(invocation->Cancellation.Context)) return TYE_TASK_CANCELLED;
    if (owner->Nested) {
        TyeTaskGroupRequestV1 groupRequest = {0}; TyeTaskGroup group = {0};
        TyeTaskRequestV2 request = {0}; TyeAbiTaskHandle task = {0};
        TyeTaskReclaimV1 reclaimed = {0}; FixtureTaskPayload* child;
        groupRequest.StructSize = sizeof(groupRequest);
        groupRequest.AccessMode = TYE_TASK_NO_SHARED_ACCESS;
        groupRequest.Parent = invocation->Self.Group;
        ++groupRequest.Parent.Generation;
        if (tasks->Begin(tasks->Header.Context, &groupRequest, &group, &error)) return TYE_TASK_FAILED;
        groupRequest.Parent = invocation->Self.Group;
        if (!tasks->Begin(tasks->Header.Context, &groupRequest, &group, &error)) return TYE_TASK_FAILED;
        child = (FixtureTaskPayload*)calloc(1, sizeof(*child)); if (!child) return TYE_TASK_FAILED;
        request.StructSize = sizeof(request); request.AccessMode = TYE_TASK_NO_SHARED_ACCESS;
        request.Invoke = &RunFixtureTask;
        request.Payload = (TyeTaskPayloadV1){sizeof(TyeTaskPayloadV1), 0, child, &DropFixtureTask, sizeof(*child)};
        if (!tasks->Submit(tasks->Header.Context, group, &request, &task, &error)) { free(child); return TYE_TASK_FAILED; }
        if (!tasks->Join(tasks->Header.Context, group, 0, &error)) return TYE_TASK_FAILED;
        reclaimed.StructSize = sizeof(reclaimed);
        if (!tasks->ReclaimPayload(tasks->Header.Context, task, &reclaimed, &error)) return TYE_TASK_FAILED;
        owner->Value = ((FixtureTaskPayload*)reclaimed.Payload.Object)->Value;
        if (reclaimed.Payload.Object != child || reclaimed.Status != TYE_TASK_SUCCESS) {
            reclaimed.Payload.Drop(reclaimed.Payload.Object); return TYE_TASK_FAILED;
        }
        reclaimed.Payload.Drop(reclaimed.Payload.Object);
        if (!tasks->ReleaseGroup(tasks->Header.Context, group, &error)) return TYE_TASK_FAILED;
    } else ++owner->Value;
    return TYE_TASK_SUCCESS;
}

static uint32_t ExerciseTaskGroups(
    const TyeAbiCommandRunHostApi* host,
    const TyeStructuredTaskHostV2* tasks) {
    unsigned index, total = 0;
    TyeAbiModuleError error = {0};
    (void)host;
    if (!tasks || !tasks->Begin || !tasks->Submit || !tasks->Join || !tasks->Cancel ||
        !tasks->Query || !tasks->ReclaimPayload || !tasks->ReleaseGroup) return 0;
    for (index = 0; index < 4; ++index) {
        TyeTaskGroupRequestV1 groupRequest = {0}; TyeTaskGroup group = {0};
        TyeTaskRequestV2 request = {0}; TyeAbiTaskHandle task = {0}, unchanged = task;
        TyeTaskReclaimV1 reclaimed = {0}; TyeTaskGroupStatusV1 status = {0};
        FixtureTaskPayload* owner = (FixtureTaskPayload*)calloc(1, sizeof(*owner)); if (!owner) return 0;
        owner->Nested = index == 0;
        groupRequest.StructSize = sizeof(groupRequest); groupRequest.AccessMode = TYE_TASK_NO_SHARED_ACCESS;
        if (!tasks->Begin(tasks->Header.Context, &groupRequest, &group, &error)) { free(owner); return 0; }
        request.StructSize = sizeof(request); request.AccessMode = TYE_TASK_NO_SHARED_ACCESS;
        request.Invoke = &RunFixtureTask; request.Flags = 1;
        request.Payload = (TyeTaskPayloadV1){sizeof(TyeTaskPayloadV1), 0, owner, &DropFixtureTask, sizeof(*owner)};
        if (tasks->Submit(tasks->Header.Context, group, &request, &task, &error) ||
            memcmp(&task, &unchanged, sizeof(task))) { free(owner); return 0; }
        request.Flags = 0;
        if (!tasks->Submit(tasks->Header.Context, group, &request, &task, &error)) { free(owner); return 0; }
        if (!tasks->Join(tasks->Header.Context, group, 0, &error)) return 0;
        status.StructSize = sizeof(status);
        if (!tasks->Query(tasks->Header.Context, group, &status, &error) ||
            status.State != TYE_TASK_GROUP_COMPLETED || status.Queued || status.Running ||
            status.LogicallyTerminal != 1 || status.PhysicallyExited != 1) return 0;
        reclaimed.StructSize = sizeof(reclaimed);
        if (!tasks->ReclaimPayload(tasks->Header.Context, task, &reclaimed, &error)) return 0;
        if (reclaimed.Payload.Object != owner || reclaimed.Status != TYE_TASK_SUCCESS ||
            ((FixtureTaskPayload*)reclaimed.Payload.Object)->Value != 1) {
            reclaimed.Payload.Drop(reclaimed.Payload.Object); return 0;
        }
        total += ((FixtureTaskPayload*)reclaimed.Payload.Object)->Value;
        reclaimed.Payload.Drop(reclaimed.Payload.Object);
        reclaimed = (TyeTaskReclaimV1){0}; reclaimed.StructSize = sizeof(reclaimed);
        if (tasks->ReclaimPayload(tasks->Header.Context, task, &reclaimed, &error) || reclaimed.Payload.Object) return 0;
        if (!tasks->ReleaseGroup(tasks->Header.Context, group, &error) ||
            tasks->Query(tasks->Header.Context, group, &status, &error)) return 0;
    }
    {
        TyeTaskGroupRequestV1 request = {0}; TyeTaskGroup group = {0};
        request.StructSize = sizeof(request); request.AccessMode = TYE_TASK_NO_SHARED_ACCESS;
        if (!tasks->Begin(tasks->Header.Context, &request, &group, &error) ||
            !tasks->Cancel(tasks->Header.Context, group, TYE_TASK_CANCEL_EXPLICIT, &error) ||
            tasks->Join(tasks->Header.Context, group, 0, &error) ||
            !tasks->ReleaseGroup(tasks->Header.Context, group, &error)) return 0;
    }
    return total == 4;
}

static uint32_t ExerciseExtensionPrefix(
    const TyeAbiCommandRunHostApi* host) {
    const uint32_t prefixSize =
        (uint32_t)offsetof(TyeAbiAsyncWorkHostApi, WorkComplete);
    union {
        uint64_t Alignment;
        unsigned char Bytes[
            offsetof(TyeAbiAsyncWorkHostApi, WorkComplete) + sizeof(uint64_t)];
    } storage;
    TyeAbiHostExtensionRequest request;
    TyeAbiAsyncWorkHostApi* prefix =
        (TyeAbiAsyncWorkHostApi*)(void*)storage.Bytes;
    TyeAbiModuleError error;
    static const unsigned char canary[sizeof(uint64_t)] = {
        0xa5u, 0x5au, 0xc3u, 0x3cu, 0x96u, 0x69u, 0xf0u, 0x0fu};

    memset(&request, 0, sizeof(request));
    request.StructSize = (uint32_t)sizeof(request);
    request.MinimumVersion = TYE_ABI_ASYNC_WORK_HOST_VERSION;
    request.MinimumStructSize = prefixSize;
    request.Scope = TYE_ABI_HOST_SCOPE_COMMAND_RUN;
    request.InterfaceId = TYE_ABI_ASYNC_WORK_HOST_INTERFACE_ID;
    request.ContractHash = TYE_ABI_ASYNC_WORK_HOST_CONTRACT_HASH;

    memset(&storage, 0, sizeof(storage));
    memcpy(storage.Bytes + prefixSize, canary, sizeof(canary));
    memset(&error, 0, sizeof(error));
    if (host->Extensions.QueryExtension(
            host->Extensions.Context, &request, prefix, prefixSize,
            &error) == 0u ||
        prefix->StructSize != sizeof(TyeAbiAsyncWorkHostApi) ||
        prefix->InterfaceVersion != TYE_ABI_ASYNC_WORK_HOST_VERSION ||
        prefix->InterfaceId != TYE_ABI_ASYNC_WORK_HOST_INTERFACE_ID ||
        prefix->ContractHash != TYE_ABI_ASYNC_WORK_HOST_CONTRACT_HASH ||
        prefix->Scope != TYE_ABI_HOST_SCOPE_COMMAND_RUN ||
        memcmp(storage.Bytes + prefixSize, canary, sizeof(canary)) != 0) {
        return 0u;
    }

    ++request.MinimumVersion;
    memset(&error, 0, sizeof(error));
    if (host->Extensions.QueryExtension(
            host->Extensions.Context, &request, prefix, prefixSize,
            &error) != 0u || error.Code[0] == '\0') {
        return 0u;
    }
    --request.MinimumVersion;
    request.ContractHash ^= UINT64_C(1);
    memset(&error, 0, sizeof(error));
    if (host->Extensions.QueryExtension(
            host->Extensions.Context, &request, prefix, prefixSize,
            &error) != 0u || error.Code[0] == '\0') {
        return 0u;
    }
    request.ContractHash ^= UINT64_C(1);
    request.MinimumStructSize = (uint32_t)sizeof(TyeAbiAsyncWorkHostApi) + 1u;
    memset(&error, 0, sizeof(error));
    if (host->Extensions.QueryExtension(
            host->Extensions.Context, &request, prefix, prefixSize,
            &error) != 0u || error.Code[0] == '\0') {
        return 0u;
    }
    request.MinimumStructSize = prefixSize;
    memset(&error, 0, sizeof(error));
    if (host->Extensions.QueryExtension(
            host->Extensions.Context, &request, prefix, prefixSize - 1u,
            &error) != 0u || error.Code[0] == '\0') {
        return 0u;
    }
    return 1u;
}

#ifdef TYE_RESOURCE_LOAD_FIXTURE
static uint32_t QueryResourceLoad(const TyeAbiHostExtensionQueryApi* query,
    TyeAbiResourceLoadHostV1* api, TyeAbiModuleError* error) {
    TyeAbiHostExtensionRequest request = {0};
    request.StructSize = sizeof(request);
    request.MinimumVersion = TYE_ABI_RESOURCE_LOAD_VERSION;
    request.MinimumStructSize = sizeof(*api);
    request.Scope = query->Scope;
    request.InterfaceId = TYE_ABI_RESOURCE_LOAD_INTERFACE_ID;
    request.ContractHash = TYE_ABI_RESOURCE_LOAD_CONTRACT_HASH;
    {
        unsigned char buffer[sizeof(TyeAbiResourceLoadHostV1) + 16];
        const uint32_t prefix = TYE_ABI_RESOURCE_LOAD_V1_PREFIX_SIZE;
        uint32_t fullSize = 0;
        size_t i;
        unsigned variant;
        request.MinimumStructSize = prefix;
        memset(buffer, 0xA5, sizeof(buffer));
        if (!query->QueryExtension(query->Context, &request, buffer, prefix, error)) {
            SetError(error, "resource.c_fixture.prefix_rejected", "ResourceLoad must accept its valid metadata prefix in Bind and Run.");
            return 0u;
        }
        memcpy(&fullSize, buffer, sizeof(fullSize));
        if (fullSize != sizeof(*api)) return 0u;
        for (i = prefix; i < sizeof(buffer); ++i) if (buffer[i] != 0xA5) return 0u;
        memset(buffer, 0xA5, sizeof(buffer));
        if (!query->QueryExtension(query->Context, &request, buffer, sizeof(buffer), error)) return 0u;
        for (i = sizeof(*api); i < sizeof(buffer); ++i) if (buffer[i] != 0xA5) return 0u;
        for (variant = 0; variant != 9; ++variant) {
            TyeAbiHostExtensionRequest rejected = request;
            uint32_t capacity = prefix;
            memset(buffer, 0xA5, sizeof(buffer));
            switch (variant) {
                case 0: ++rejected.ContractHash; break;
                case 1: rejected.Scope = TYE_ABI_HOST_SCOPE_MODULE_LOAD; break;
                case 2: rejected.MinimumVersion = 2; break;
                case 3: capacity = prefix - 1; break;
                case 4: rejected.MinimumStructSize = prefix - 1; break;
                case 5: rejected.MinimumVersion = 0; break;
                case 6: ++rejected.InterfaceId; break;
                case 7: rejected.MinimumStructSize = sizeof(*api) + 1; capacity = sizeof(buffer); break;
                default: rejected.Reserved[0] = 1; break;
            }
            if (query->QueryExtension(query->Context, &rejected, buffer, capacity, error)) return 0u;
            for (i = 0; i < sizeof(buffer); ++i) if (buffer[i] != 0xA5) return 0u;
        }
    }
    request.MinimumStructSize = sizeof(*api);
    return query->QueryExtension(query->Context, &request, api, sizeof(*api), error);
}
static uint32_t QueryStableView(const TyeAbiHostExtensionQueryApi* query,
    TyeAbiResourceViewHostV1* api, TyeAbiModuleError* error) {
    TyeAbiHostExtensionRequest request = {0};
    request.StructSize = sizeof(request); request.MinimumVersion = 1;
    request.MinimumStructSize = sizeof(*api); request.InterfaceId = TYE_ABI_RESOURCE_VIEW_ID;
    request.ContractHash = TYE_ABI_RESOURCE_VIEW_HASH; request.Scope = query->Scope;
    {
        unsigned char prefix[sizeof(*api) + 8];
        size_t i;
        memset(prefix, 0x5a, sizeof(prefix));
        request.MinimumStructSize = TYE_ABI_RESOURCE_VIEW_PREFIX_SIZE;
        if (!query->QueryExtension(query->Context, &request, prefix, TYE_ABI_RESOURCE_VIEW_PREFIX_SIZE, error)) return 0u;
        for (i = TYE_ABI_RESOURCE_VIEW_PREFIX_SIZE; i < sizeof(prefix); ++i) if (prefix[i] != 0x5a) return 0u;
        request.MinimumStructSize = sizeof(*api);
        request.ContractHash ^= 1;
        memset(prefix, 0x5a, sizeof(prefix));
        if (query->QueryExtension(query->Context, &request, prefix, sizeof(prefix), error)) return 0u;
        for (i = 0; i < sizeof(prefix); ++i) if (prefix[i] != 0x5a) return 0u;
        request.ContractHash ^= 1;
    }
    return query->QueryExtension(query->Context, &request, api, sizeof(*api), error);
}
static uint32_t BindResourceLoads(FixtureSystem* system, const TyeAbiCommandBindHostApi* host, TyeAbiModuleError* error) {
    system->ResourceRuns = 0u;
    const char* address = getenv("TYE_TEST_RESOURCE_LOAD_ADDRESS");
    const char* type = getenv("TYE_TEST_RESOURCE_LOAD_TYPE");
    TyeAbiResourceLoadHostV1 api = {0};
    TyeAbiResourceLoadRequestV1 request = {0};
    if (!address || !type || !QueryResourceLoad(&host->Extensions, &api, error)) return 0u;
    request.StructSize = sizeof(request);
    #ifdef TYE_RESOURCE_CODEC_PROVIDER_FIXTURE
    request.Policy = getenv("TYE_TEST_NATIVE_OWNER")
        ? TYE_ABI_RESOURCE_LOAD_INDEPENDENT
        : TYE_ABI_RESOURCE_LOAD_SHARED_READ_ONLY;
    #else
    request.Policy = TYE_ABI_RESOURCE_LOAD_SHARED_READ_ONLY;
    #endif
    request.StableType = DiagnosticCode(type);
    request.Address.Data = address;
    request.Address.Size = strlen(address);
    const uint32_t nativeOwner =
        #ifdef TYE_RESOURCE_CODEC_PROVIDER_FIXTURE
        getenv("TYE_TEST_NATIVE_OWNER") != NULL;
        #else
        0u;
        #endif
    if (nativeOwner) {
        if (!api.Declare(api.Context, &request, &system->ResourceLoads[1], error)) return 0u;
    } else if (!api.Declare(api.Context, &request, &system->ResourceLoads[0], error) ||
               !api.Declare(api.Context, &request, &system->ResourceLoads[1], error)) return 0u;
    if (!nativeOwner && api.DeclareAccess(api.Context, system->ResourceLoads[0], TYE_ABI_ACCESS_WRITE, error) != 0u) return 0u;
    if (getenv("TYE_TEST_STABLE_VIEW")) {
        TyeAbiResourceViewHostV1 views = {0};
        TyeAbiResourceViewRequestV1 view = {0};
        if (!QueryStableView(&host->Extensions, &views, error)) return 0u;
        view.StructSize = sizeof(view); view.Acquisition = system->ResourceLoads[1]; view.StableType = request.StableType;
        view.Key = getenv("TYE_TEST_VIEW_SHAPE")
            ? (TyeResourceViewKeyV1){TEST_MESH_VIEW_ID, TEST_MESH_VIEW_HASH_V2, 2, 0}
            : (TyeResourceViewKeyV1){TEST_MESH_VIEW_ID, TEST_MESH_VIEW_HASH, 1, 0};
        view.Access = TYE_ABI_ACCESS_WRITE;
        if (!nativeOwner && views.Declare(views.Context, &view, error)) return 0u;
        view.Access = TYE_ABI_ACCESS_READ;
        if (!views.Declare(views.Context, &view, error)) return 0u;
    }
    #ifdef TYE_RESOURCE_CODEC_PROVIDER_FIXTURE
    if (getenv("TYE_TEST_NATIVE_PREPARED")) {
        extern uint32_t ResourceCodecBindNative(void**, const TyeAbiCommandBindHostApi*, TyeAbiOpaqueHandle, TyeAbiModuleError*);
        if (!ResourceCodecBindNative(&system->NativeBindings, host, system->ResourceLoads[1], error)) return 0u;
    }
    #endif
    if (nativeOwner)
        return api.DeclareAccess(api.Context, system->ResourceLoads[1], TYE_ABI_ACCESS_READ, error);
    return api.DeclareAccess(api.Context, system->ResourceLoads[0], TYE_ABI_ACCESS_READ, error) &&
        api.DeclareAccess(api.Context, system->ResourceLoads[1], TYE_ABI_ACCESS_READ, error);
}
static int ViewBenchCValid(const TyeAbiResourceViewV1* view, uint64_t count) {
    return view->PayloadRevision && view->ArrayCount == 3 && view->Key.LayoutHash == TEST_MESH_VIEW_HASH_V2 &&
        view->Arrays[0].Count == count && view->Arrays[0].StrideBytes == sizeof(TestViewVertex) &&
        view->Arrays[0].Layout.ElementFormat == TEST_VERTEX_FORMAT && view->Arrays[0].Data &&
        view->Arrays[0].ExtentBytes == count * sizeof(TestViewVertex);
}
static int RunViewBenchC(FixtureSystem* system, const TyeAbiCommandRunHostApi* host) {
    TyeAbiResourceViewHostV1 api = {0}; TyeAbiModuleError error = {0};
    const char* size = getenv("TYE_TEST_VIEW_ELEMENTS");
    const uint64_t count = size ? strtoull(size, NULL, 10) : 0;
    if ((count != 64 && count != 4096 && count != 65536) || !QueryStableView(&host->Extensions, &api, &error)) return 0;
    TyeAbiResourceViewV1 initial = {0}; initial.StructSize = sizeof(initial);
    if (!api.Borrow(api.Context, system->ResourceLoads[1], &initial, &error)) return 0;
    TestViewVertex* local = (TestViewVertex*)malloc((size_t)count * sizeof(TestViewVertex));
    int ok = local && ViewBenchCValid(&initial, count);
    if (ok) memcpy(local, initial.Arrays[0].Data, (size_t)count * sizeof(TestViewVertex));
    ok = api.Release(api.Context, initial.Token, &error) && ok;
    for (uint64_t i = 0; ok && i < count; ++i)
        ok = local[i].X == (float)i && local[i].Y == (float)(2 * i) && local[i].Z == (float)(3 * i);
    ViewBenchSample samples[48]; unsigned used = 0;
    const uint64_t operations = ViewBenchOperations(count);
    const double expected = (double)(3 * count * (count - 1));
    for (unsigned batch = 0; ok && batch < 12; ++batch) for (unsigned order = 0; ok && order < 4; ++order) {
        const unsigned mode = (batch + order) % 4;
        TyeAbiResourceViewV1 held = {0}; held.StructSize = sizeof(held);
        if (mode == 1) {
            if (!api.Borrow(api.Context, system->ResourceLoads[1], &held, &error)) { ok = 0; break; }
            if (!ViewBenchCValid(&held, count)) { (void)api.Release(api.Context, held.Token, &error); ok = 0; break; }
        }
        double sum = 0;
        const uint64_t start = ViewBenchNow();
        for (uint64_t operation = 0; operation < operations; ++operation) {
            if (mode == 0) sum += ViewBenchDirect(local, count);
            else if (mode == 1) sum += ViewBenchDirect((const TestViewVertex*)held.Arrays[0].Data, count);
            else {
                TyeAbiResourceViewV1 view = {0}; view.StructSize = sizeof(view);
                if (!api.Borrow(api.Context, system->ResourceLoads[1], &view, &error)) { ok = 0; break; }
                const int valid = ViewBenchCValid(&view, count);
                if (valid) sum += mode == 2 ? ViewBenchDirect((const TestViewVertex*)view.Arrays[0].Data, count) : (double)count;
                const int released = api.Release(api.Context, view.Token, &error);
                if (!valid || !released) { ok = 0; break; }
            }
        }
        const uint64_t end = ViewBenchNow();
        if (mode == 1) ok = api.Release(api.Context, held.Token, &error) && ok;
        samples[used++] = (ViewBenchSample){count, operations, end - start, batch, mode, sum};
        ok = ok && start && end > start && sum == (mode == 3 ? (double)count : expected) * (double)operations;
    }
    free(local);
    return ViewBenchWrite("C", samples, used) && ok && used == 48;
}
static TyeAbiCommandResult RunResourceLoads(FixtureSystem* system, const TyeAbiCommandRunHostApi* host) {
    TyeAbiCommandResult result = {0};
    result.StructSize = sizeof(result);
    if (getenv("TYE_TEST_VIEW_BENCHMARK")) {
        const int ok = RunViewBenchC(system, host);
        static const char code[] = "resource.c_view_benchmark_failed";
        result.Status = ok ? TYE_ABI_COMMAND_SUCCESS : TYE_ABI_COMMAND_FAILURE;
        if (!ok) { result.Code = (TyeAbiStringView){code, sizeof(code) - 1}; result.Message = result.Code; }
        return result;
    }
    TyeAbiResourceLoadHostV1 api = {0};
    TyeAbiResourceLoadResultV1 first = {0}, second = {0};
    TyeAbiModuleError error = {0};
#ifdef TYE_RESOURCE_CODEC_PROVIDER_FIXTURE
    if (system->NativeBindings) {
        extern uint32_t ResourceCodecRunNative(void*, const TyeAbiCommandRunHostApi*, TestNativeMutationResult*);
        TestNativeMutationResult nativeResult = {0};
        const uint32_t nativeCall = ResourceCodecRunNative(system->NativeBindings, host, &nativeResult);
        if (!nativeCall ||
            (getenv("TYE_TEST_NATIVE_OWNER") &&
                (!nativeResult.Succeeded || nativeResult.TwoReaderBusy == 0u || nativeResult.OneReaderBusy == 0u ||
                 nativeResult.VertexCount <= 1u || nativeResult.IndexCount != 3u || nativeResult.PayloadRevision == 0u ||
                 nativeResult.PayloadAddress == 0u || nativeResult.ResourceIndex == TYE_ABI_INVALID_INDEX ||
                 nativeResult.ResourceGeneration == 0u))) {
            static const char nativeCode[] = "resource.native_fixture_failed";
            result.Status = TYE_ABI_COMMAND_FAILURE;
            result.Code = (TyeAbiStringView){nativeCode, sizeof(nativeCode) - 1};
            result.Message = result.Code;
            return result;
        }
        if (getenv("TYE_TEST_NATIVE_OWNER")) {
            const char* path = getenv("TYE_TEST_NATIVE_RESULT_TRACE");
            FILE* file = path ? fopen(path, "ab") : NULL;
            if (file) {
                fprintf(file, "%u %u %u %u %u %llu %llu %llu %llu\n",
                    nativeResult.Succeeded, nativeResult.TwoReaderBusy, nativeResult.OneReaderBusy,
                    nativeResult.VertexCount, nativeResult.IndexCount,
                    (unsigned long long)nativeResult.PayloadRevision,
                    (unsigned long long)nativeResult.PayloadAddress,
                    (unsigned long long)nativeResult.ResourceIndex,
                    (unsigned long long)nativeResult.ResourceGeneration);
                fclose(file);
            }
            ++system->Runs;
            ++system->ResourceRuns;
            result.Status = TYE_ABI_COMMAND_SUCCESS;
            return result;
        }
    }
    #endif
    first.StructSize = sizeof(first); second.StructSize = sizeof(second);
    if (getenv("TYE_TEST_STABLE_VIEW") && !getenv("TYE_TEST_NATIVE_OWNER")) {
        TyeAbiResourceViewHostV1 views = {0};
        TyeAbiResourceViewV1 view = {0}, another = {0}, old = {0};
        uint32_t ok;
        uint32_t dataOk;
        uint32_t cleanupOk = 1u;
        uint32_t viewBorrowed = 0u;
        uint32_t anotherBorrowed = 0u;
        uint32_t viewReleased = 0u;
        uint64_t i;
        double checksum = 0;
        view.StructSize = sizeof(view); another.StructSize = sizeof(another); old.StructSize = sizeof(old);
        ViewEvidence("consumer-borrow-begin", 0, 0, 0, 0);
        dataOk = QueryStableView(&host->Extensions, &views, &error);
        if (dataOk && system->PreviousView.Id) dataOk = !views.Query(views.Context, system->PreviousView, &old, &error);
        if (dataOk) {
            dataOk = views.Borrow(views.Context, system->ResourceLoads[1], &view, &error);
            viewBorrowed = dataOk;
        }
        if (dataOk) {
            dataOk = views.Borrow(views.Context, system->ResourceLoads[1], &another, &error);
            anotherBorrowed = dataOk;
        }
        if (dataOk && getenv("TYE_TEST_VIEW_SHAPE"))
            dataOk = view.ArrayCount == 3 && view.Key.ViewId == TEST_MESH_VIEW_ID &&
                view.Key.LayoutHash == TEST_MESH_VIEW_HASH_V2 && view.Key.Version == 2 &&
                view.Arrays[0].Layout.ElementFormat == TEST_VERTEX_FORMAT &&
                view.Arrays[0].StrideBytes == sizeof(TestViewVertex) &&
                view.Arrays[1].Layout.ElementFormat == TEST_INDEX_FORMAT &&
                view.Arrays[1].StrideBytes == sizeof(uint32_t) * 2 && view.Arrays[1].Count == 2 &&
                view.Arrays[2].Count == 0 && view.Arrays[2].Data == NULL && view.Arrays[2].ExtentBytes == 0;
        if (dataOk && !getenv("TYE_TEST_VIEW_SHAPE"))
            dataOk = view.ArrayCount == 2 && view.Key.ViewId == TEST_MESH_VIEW_ID &&
                view.Key.LayoutHash == TEST_MESH_VIEW_HASH && view.Key.Version == 1 &&
                view.Arrays[0].Layout.ElementFormat == TEST_VERTEX_FORMAT && view.Arrays[0].Layout.ElementBytes == sizeof(TestViewVertex) &&
                view.Arrays[1].Layout.ElementFormat == TEST_INDEX_FORMAT;
        if (dataOk) dataOk = view.Arrays[0].Data == another.Arrays[0].Data && view.PayloadRevision == another.PayloadRevision;
        if (dataOk) {
            /* This loop performs no Host calls and reads the owner buffer directly. */
            ViewEvidence("consumer-array", (uintptr_t)view.Arrays[0].Data, view.Arrays[0].ExtentBytes,
                view.Arrays[0].Count, view.PayloadRevision);
            ViewEvidence("loop-begin", view.Arrays[0].Count, 0, 0, 0);
            for (i = 0; i < view.Arrays[0].Count; ++i) {
                const TestViewVertex* vertex = (const TestViewVertex*)((const unsigned char*)view.Arrays[0].Data + i * view.Arrays[0].StrideBytes);
                checksum += vertex->X + vertex->Y + vertex->Z;
            }
            ViewEvidence("loop-end", view.Arrays[0].Count, (uint64_t)checksum, 0, 0);
            if (getenv("TYE_TEST_VIEW_SHAPE")) {
                uint64_t indexSum = 0;
                for (i = 0; i < view.Arrays[1].Count; ++i) {
                    const uint32_t* index = (const uint32_t*)((const unsigned char*)view.Arrays[1].Data + i * view.Arrays[1].StrideBytes);
                    indexSum += *index;
                }
                dataOk = indexSum == 2;
            }
        }
        if (viewBorrowed) {
            const uint32_t released = views.Release(views.Context, view.Token, &error);
            cleanupOk = released && cleanupOk;
            viewReleased = released;
            if (released) {
                const uint32_t duplicate = views.Release(views.Context, view.Token, &error);
                const uint32_t queried = views.Query(views.Context, view.Token, &old, &error);
                cleanupOk = !duplicate && cleanupOk;
                cleanupOk = !queried && cleanupOk;
            }
        }
        if (anotherBorrowed && dataOk && viewReleased) {
            const uint32_t queried = views.Query(views.Context, another.Token, &old, &error);
            cleanupOk = queried && cleanupOk;
            if (queried && cleanupOk) {
                const char* path = getenv("TYE_TEST_VIEW_CONSUMER_TRACE");
                FILE* file = path ? fopen(path, "ab") : 0;
                if (file) {
                    fprintf(file, "%u %u %llu %p %.0f\n", another.Resource.Index, another.Resource.Generation,
                        (unsigned long long)another.PayloadRevision, another.Arrays[0].Data, checksum);
                    fclose(file);
                }
                system->PreviousView = another.Token; /* Host Finish reclaims omitted release. */
            }
        } else if (anotherBorrowed) {
            const uint32_t released = views.Release(views.Context, another.Token, &error);
            cleanupOk = released && cleanupOk;
        }
        ok = dataOk && cleanupOk;
        if (!ok) {
            static const char code[] = "resource.c_view_fixture_failed";
            result.Status = TYE_ABI_COMMAND_FAILURE; result.Code = (TyeAbiStringView){code, sizeof(code) - 1};
            result.Message = result.Code; return result;
        }
    }
    if (!QueryResourceLoad(&host->Extensions, &api, &error) ||
        (system->ResourceRuns == 0u && (!api.Resolve(api.Context, system->ResourceLoads[0], &first, &error) ||
            !api.Release(api.Context, system->ResourceLoads[0], &error))) ||
        !api.Resolve(api.Context, system->ResourceLoads[1], &second, &error) ||
        (system->ResourceRuns == 0u && !getenv("TYE_TEST_NATIVE_OWNER") &&
            (first.Resource.Index != second.Resource.Index || first.Resource.Generation != second.Resource.Generation)) ||
        api.Resolve(api.Context, system->ResourceLoads[0], &first, &error) != 0u ||
        api.Release(api.Context, system->ResourceLoads[0], &error) != 0u) {
        static const char code[] = "resource.c_fixture_load_failed";
        static const char message[] = "The pure C module could not resolve and independently release prepared acquisitions.";
        result.Status = TYE_ABI_COMMAND_FAILURE;
        result.Code = (TyeAbiStringView){code, sizeof(code) - 1};
        result.Message = (TyeAbiStringView){message, sizeof(message) - 1};
        return result;
    }
    ++system->Runs;
    ++system->ResourceRuns;
    result.Status = TYE_ABI_COMMAND_SUCCESS;
    return result;
}
#endif

#ifdef TYE_GENERIC_CAPABILITY_PROBE
/* Installed public C consumer: private owned Tasks need no shared grant.
 * A provider identity is not a grant; shared access still fails closed. */
static TyeAbiCommandResult RunGenericProbe(const TyeAbiCommandRunHostApi* host) {
    TyeStructuredTaskHostV2 tasks = {0};
    TyeAbiAsyncTaskGroupHostApi legacy = {0}, legacyBefore = {0};
    TyeAbiWorkLifecycleHostV1 lifecycle = {0}, lifecycleBefore = {0};
    TyeAbiHostExtensionRequest query = {0};
    TyeTaskGroupRequestV1 group = {0};
    TyeTaskGroup output = {0};
    TyeAbiModuleError error = {0};
    TyeAbiCommandResult result = {0};
    static const char failed[] = "generic.probe.unexpected_admission";
    result.StructSize = sizeof(result);
    result.Status = TYE_ABI_COMMAND_FAILURE;
    result.Code = (TyeAbiStringView){failed, sizeof(failed) - 1};
    result.Message = result.Code;
    query.StructSize = sizeof(query);
    query.MinimumVersion = TYE_ABI_ASYNC_TASK_GROUP_HOST_VERSION;
    query.MinimumStructSize = sizeof(legacy);
    query.Scope = TYE_ABI_HOST_SCOPE_COMMAND_RUN;
    query.InterfaceId = TYE_ABI_ASYNC_TASK_GROUP_HOST_INTERFACE_ID;
    query.ContractHash = TYE_ABI_ASYNC_TASK_GROUP_HOST_CONTRACT_HASH;
    if (host->Extensions.QueryExtension(host->Extensions.Context, &query,
            &legacy, sizeof(legacy), &error) || !error.Code[0] ||
        memcmp(&legacy, &legacyBefore, sizeof(legacy))) return result;
    query.MinimumVersion = TYE_ABI_WORK_LIFECYCLE_VERSION;
    query.MinimumStructSize = sizeof(lifecycle);
    query.InterfaceId = TYE_ABI_WORK_LIFECYCLE_INTERFACE_ID;
    query.ContractHash = TYE_ABI_WORK_LIFECYCLE_CONTRACT_HASH;
    error = (TyeAbiModuleError){0};
    if (host->Extensions.QueryExtension(host->Extensions.Context, &query,
            &lifecycle, sizeof(lifecycle), &error) || !error.Code[0] ||
        memcmp(&lifecycle, &lifecycleBefore, sizeof(lifecycle))) return result;
    query.MinimumVersion = TYE_STRUCTURED_TASK_VERSION;
    query.MinimumStructSize = sizeof(tasks);
    query.InterfaceId = TYE_STRUCTURED_TASK_INTERFACE_ID;
    query.ContractHash = TYE_STRUCTURED_TASK_CONTRACT_HASH;
    if (!host->Extensions.QueryExtension(host->Extensions.Context, &query,
            &tasks, sizeof(tasks), &error) ||
        tasks.Header.Scope != TYE_ABI_HOST_SCOPE_COMMAND_RUN ||
        tasks.Header.Lifetime != TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK) return result;
    group.StructSize = sizeof(group);
    group.AccessMode = TYE_TASK_GRANTED_ACCESS;
    if (tasks.Begin(tasks.Header.Context, &group, &output, &error) ||
        strcmp(error.Code, "access.task_grant_invalid") ||
        output.Provider || output.Index || output.Generation) return result;
    if (!ExerciseTaskGroups(host, &tasks)) return result;
    printf("C1 installed Command: private owned Task/nested/reclaim/cancel passed; shared without grant refused; legacy tables refused\n");
    result.Status = TYE_ABI_COMMAND_SUCCESS;
    result.Code = (TyeAbiStringView){0};
    result.Message = (TyeAbiStringView){0};
    return result;
}
#endif

static uint32_t TYE_ABI_CALL BindCommand(
    void* context,
    const TyeAbiCommandBindHostApi* host,
    TyeAbiModuleError* error) {
#ifdef TYE_GENERIC_CAPABILITY_PROBE
    if (!getenv("TYE_GENERIC_UNKNOWN_DOMAIN")) return 1u;
#endif
#ifdef TYE_RESOURCE_LOAD_FIXTURE
    return BindResourceLoads((FixtureSystem*)context, host, error);
#endif
    TyeAbiHostExtensionRequest extensionRequest;
    TyeAbiAsyncWorkHostApi async;
    TyeAbiModuleError extensionError;
    (void)context;
    if (host == NULL || host->StructSize < sizeof(*host) ||
        host->InterfaceVersion != TYE_ABI_COMMAND_BIND_HOST_VERSION ||
        host->ContractHash != TYE_ABI_COMMAND_BIND_HOST_CONTRACT_HASH ||
        host->DeclareAccess == NULL ||
        host->DeclareAccess(
            host->Context,
            UINT64_C(0xa1301001),
            UINT64_C(1),
            UINT64_C(1),
            UINT64_C(0xa1301002),
            TYE_ABI_ACCESS_WRITE,
            error) == 0u) {
        SetError(
            error,
            "abi13.c_fixture.command_bind_failed",
            "The ABI 13 C fixture could not declare its TaskGroup parent domain.");
        return 0u;
    }
    memset(&extensionRequest, 0, sizeof(extensionRequest));
    extensionRequest.StructSize = (uint32_t)sizeof(extensionRequest);
    extensionRequest.MinimumVersion = TYE_ABI_ASYNC_WORK_HOST_VERSION;
    extensionRequest.MinimumStructSize = (uint32_t)sizeof(async);
    extensionRequest.Scope = TYE_ABI_HOST_SCOPE_COMMAND_BIND;
    extensionRequest.InterfaceId = TYE_ABI_ASYNC_WORK_HOST_INTERFACE_ID;
    extensionRequest.ContractHash = TYE_ABI_ASYNC_WORK_HOST_CONTRACT_HASH;
    memset(&async, 0, sizeof(async));
    memset(&extensionError, 0, sizeof(extensionError));
    if (host->Extensions.StructSize < sizeof(host->Extensions) ||
        host->Extensions.Scope != TYE_ABI_HOST_SCOPE_COMMAND_BIND ||
        host->Extensions.QueryExtension == NULL ||
        host->Extensions.QueryExtension(
            host->Extensions.Context, &extensionRequest, &async,
            (uint32_t)sizeof(async), &extensionError) != 0u ||
        extensionError.Code[0] == '\0') {
        SetError(
            error,
            "abi13.c_fixture.command_bind_extension_scope_failed",
            "CommandBind exposed a CommandRun-scoped Host extension.");
        return 0u;
    }
    return 1u;
}

static TyeAbiCommandResult TYE_ABI_CALL RunCommand(
    void* context,
    const TyeAbiCommandRunHostApi* host) {
#ifdef TYE_GENERIC_CAPABILITY_PROBE
    return RunGenericProbe(host);
#endif
#ifdef TYE_RESOURCE_LOAD_FIXTURE
    return RunResourceLoads((FixtureSystem*)context, host);
#endif
    FixtureSystem* system = (FixtureSystem*)context;
    TyeAbiCommandResult result;
    TyeAbiAsyncLocalStateRequest request;
    TyeAbiAsyncLocalStateView observed;
    TyeAbiAsyncLocalStateView claimed;
    TyeAbiAsyncLocalStateView updated;
    TyeAbiAsyncLocalStateView stale;
    TyeAbiAsyncWorkRequest workRequest;
    TyeAbiAsyncWorkHostApi async;
    TyeStructuredTaskHostV2 tasks;
    TyeAbiHostExtensionRequest extensionRequest;
    TyeAbiHostExtensionRequest taskExtensionRequest;
    TyeAbiAsyncWorkView workView;
    TyeAbiAsyncResultView resultView;
    TyeAbiAsyncTriggerClaim triggerClaim;
    TyeAbiOpaqueHandle state;
    TyeAbiModuleError error;
    memset(&async, 0, sizeof(async));
    memset(&extensionRequest, 0, sizeof(extensionRequest));
    extensionRequest.StructSize = (uint32_t)sizeof(extensionRequest);
    extensionRequest.MinimumVersion = TYE_ABI_ASYNC_WORK_HOST_VERSION;
    extensionRequest.MinimumStructSize = (uint32_t)sizeof(async);
    extensionRequest.Scope = TYE_ABI_HOST_SCOPE_COMMAND_RUN;
    extensionRequest.InterfaceId = TYE_ABI_ASYNC_WORK_HOST_INTERFACE_ID;
    extensionRequest.ContractHash = TYE_ABI_ASYNC_WORK_HOST_CONTRACT_HASH;
    memset(&tasks, 0, sizeof(tasks));
    memset(&taskExtensionRequest, 0, sizeof(taskExtensionRequest));
    taskExtensionRequest.StructSize = (uint32_t)sizeof(taskExtensionRequest);
    taskExtensionRequest.MinimumVersion =
        TYE_STRUCTURED_TASK_VERSION;
    taskExtensionRequest.MinimumStructSize = (uint32_t)sizeof(tasks);
    taskExtensionRequest.Scope = TYE_ABI_HOST_SCOPE_COMMAND_RUN;
    taskExtensionRequest.InterfaceId =
        TYE_STRUCTURED_TASK_INTERFACE_ID;
    taskExtensionRequest.ContractHash =
        TYE_STRUCTURED_TASK_CONTRACT_HASH;
    memset(&result, 0, sizeof(result));
    result.StructSize = (uint32_t)sizeof(result);
    if (system == NULL || system->Prepared != 0u || host == NULL ||
        host->StructSize < sizeof(*host) ||
        host->InterfaceVersion != TYE_ABI_COMMAND_RUN_HOST_VERSION ||
        host->ContractHash != TYE_ABI_COMMAND_RUN_HOST_CONTRACT_HASH ||
        host->Extensions.StructSize < sizeof(host->Extensions) ||
        host->Extensions.Scope != TYE_ABI_HOST_SCOPE_COMMAND_RUN ||
        host->Extensions.QueryExtension == NULL ||
        !ExerciseExtensionPrefix(host) ||
        host->Extensions.QueryExtension(
            host->Extensions.Context, &extensionRequest, &async,
            (uint32_t)sizeof(async), &error) == 0u ||
        host->Extensions.QueryExtension(
            host->Extensions.Context, &taskExtensionRequest, &tasks,
            (uint32_t)sizeof(tasks), &error) == 0u ||
        async.StructSize < sizeof(async) ||
        async.InterfaceId != TYE_ABI_ASYNC_WORK_HOST_INTERFACE_ID ||
        async.ContractHash != TYE_ABI_ASYNC_WORK_HOST_CONTRACT_HASH ||
        (async.GrantedFeatures & TYE_ABI_ASYNC_WORK_FEATURES) !=
            TYE_ABI_ASYNC_WORK_FEATURES ||
        async.Scope != TYE_ABI_HOST_SCOPE_COMMAND_RUN ||
        async.Lifetime != TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK ||
        async.Context == NULL || async.LocalBind == NULL ||
        async.LocalQuery == NULL || async.LocalClaim == NULL ||
        async.LocalCommit == NULL || async.LocalRelease == NULL ||
        async.TriggerArm == NULL || async.WorkQuery == NULL ||
        async.TriggerClaim == NULL || async.TriggerCommit == NULL ||
        async.ResultBorrow == NULL || async.ResultRelease == NULL ||
        tasks.Header.StructSize < sizeof(tasks) ||
        tasks.Header.InterfaceId != TYE_STRUCTURED_TASK_INTERFACE_ID ||
        tasks.Header.ContractHash != TYE_STRUCTURED_TASK_CONTRACT_HASH ||
        tasks.Header.Scope != TYE_ABI_HOST_SCOPE_COMMAND_RUN ||
        tasks.Header.Lifetime != TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK) {
        static const char code[] = "abi13.c_fixture.not_admitted";
        static const char message[] =
            "The C fixture Command is quiesced or lacks its Async Host table.";
        result.Status = TYE_ABI_COMMAND_FAILURE;
        result.Code.Data = code;
        result.Code.Size = sizeof(code) - 1u;
        result.Message.Data = message;
        result.Message.Size = sizeof(message) - 1u;
        return result;
    }

    if (system->CompletionStage == 1u) {
        static const unsigned char payload[] = {0x41u, 0x42u, 0x43u};
        TyeAbiModuleError wrongSequenceError;
        memset(&wrongSequenceError, 0, sizeof(wrongSequenceError));
        memset(&error, 0, sizeof(error));
        if (system->Completion.Complete(
                system->Completion.Context,
                system->CompletionWork,
                system->CompletionSequence + UINT64_C(1),
                UINT64_C(0xc1301003),
                2u,
                payload,
                sizeof(payload),
                &wrongSequenceError) != 0u ||
            wrongSequenceError.Code[0] == '\0' ||
            system->Completion.Complete(
                system->Completion.Context,
                system->CompletionWork,
                system->CompletionSequence,
                UINT64_C(0xc1301003),
                2u,
                payload,
                sizeof(payload),
                &error) == 0u) {
            static const char code[] = "abi13.c_fixture.completion_failed";
            static const char message[] =
                "The saved ABI 13 Completion adapter rejected a cross-callback completion.";
            result.Status = TYE_ABI_COMMAND_FAILURE;
            result.Code.Data = code;
            result.Code.Size = sizeof(code) - 1u;
            result.Message.Data = message;
            result.Message.Size = sizeof(message) - 1u;
            return result;
        }
        memset(&workView, 0, sizeof(workView));
        workView.StructSize = (uint32_t)sizeof(workView);
        memset(&resultView, 0, sizeof(resultView));
        resultView.StructSize = (uint32_t)sizeof(resultView);
        memset(&triggerClaim, 0, sizeof(triggerClaim));
        if (async.WorkQuery(
                async.Context,
                system->CompletionWork,
                &workView,
                &error) == 0u ||
            workView.Trigger != UINT64_C(0xc1301004) ||
            workView.Sequence != system->CompletionSequence ||
            workView.ResultBytes != sizeof(payload) ||
            workView.Result.Provider == 0u ||
            async.TriggerClaim(
                async.Context,
                workView.Trigger,
                workView.Sequence,
                &triggerClaim,
                &error) == 0u ||
            async.ResultBorrow(
                async.Context,
                workView.Result,
                &host->Execution,
                UINT64_C(0xc1301003),
                2u,
                &resultView,
                &error) == 0u ||
            resultView.Sequence != system->CompletionSequence ||
            resultView.Type != UINT64_C(0xc1301003) ||
            resultView.Version != 2u || resultView.Size != sizeof(payload) ||
            resultView.Data == NULL ||
            memcmp(resultView.Data, payload, sizeof(payload)) != 0 ||
            async.ResultRelease(
                async.Context, resultView.Borrow, &error) == 0u ||
            async.TriggerCommit(
                async.Context, triggerClaim, &error) == 0u) {
            static const char code[] = "abi13.c_fixture.async_view_failed";
            static const char message[] =
                "The ABI 13 Work/Result views omitted completion metadata.";
            result.Status = TYE_ABI_COMMAND_FAILURE;
            result.Code.Data = code;
            result.Code.Size = sizeof(code) - 1u;
            result.Message.Data = message;
            result.Message.Size = sizeof(message) - 1u;
            return result;
        }
        system->CompletionStage = 2u;
    }

    memset(&request, 0, sizeof(request));
    request.StructSize = (uint32_t)sizeof(request);
    request.Execution = host->Execution;
    request.StateType = UINT64_C(0xc1301001);
    request.InitialValue = UINT64_C(7);
    request.BudgetBytes = UINT64_C(8);
    memset(&state, 0, sizeof(state));
    memset(&error, 0, sizeof(error));
    memset(&observed, 0, sizeof(observed));
    observed.StructSize = (uint32_t)sizeof(observed);
    memset(&claimed, 0, sizeof(claimed));
    claimed.StructSize = (uint32_t)sizeof(claimed);
    memset(&updated, 0, sizeof(updated));
    updated.StructSize = (uint32_t)sizeof(updated);
    memset(&stale, 0, sizeof(stale));
    stale.StructSize = (uint32_t)sizeof(stale);
    if (async.LocalBind(
            async.Context, &request, &state, &error) == 0u ||
        async.LocalQuery(
            async.Context, state, &observed, &error) == 0u ||
        observed.Value != UINT64_C(7) ||
        async.LocalClaim(
            async.Context, state, observed.StateRevision,
            &claimed, &error) == 0u ||
        async.LocalCommit(
            async.Context, state, claimed.StateRevision,
            claimed.ClaimRevision, UINT64_C(37), &error) == 0u ||
        async.LocalQuery(
            async.Context, state, &updated, &error) == 0u ||
        updated.Value != UINT64_C(37) ||
        updated.StateRevision == observed.StateRevision ||
        async.LocalCommit(
            async.Context, state, claimed.StateRevision,
            claimed.ClaimRevision, UINT64_C(41), &error) != 0u ||
        async.LocalClaim(
            async.Context, state, observed.StateRevision,
            &stale, &error) != 0u ||
        async.LocalRelease(async.Context, state, &error) == 0u ||
        async.LocalQuery(
            async.Context, state, &updated, &error) != 0u) {
        static const char code[] = "abi13.c_fixture.local_state_failed";
        static const char message[] =
            "The ABI 13 LocalState non-zero round-trip failed.";
        result.Status = TYE_ABI_COMMAND_FAILURE;
        result.Code.Data = code;
        result.Code.Size = sizeof(code) - 1u;
        result.Message.Data = message;
        result.Message.Size = sizeof(message) - 1u;
        return result;
    }
    if (ExerciseTaskGroups(host, &tasks) == 0u) {
        static const char code[] = "abi13.c_fixture.task_group_failed";
        static const char message[] =
            "The ABI 13 TaskGroup identity/access/release round-trip failed.";
        result.Status = TYE_ABI_COMMAND_FAILURE;
        result.Code.Data = code;
        result.Code.Size = sizeof(code) - 1u;
        result.Message.Data = message;
        result.Message.Size = sizeof(message) - 1u;
        return result;
    }
    if (system->CompletionStage == 0u) {
        memset(&workRequest, 0, sizeof(workRequest));
        workRequest.StructSize = (uint32_t)sizeof(workRequest);
        workRequest.Kind = TYE_ABI_ASYNC_WORK_EXTERNAL_COMPLETION;
        workRequest.BudgetBytes = UINT64_C(8);
        memset(&error, 0, sizeof(error));
        if (async.TriggerArm(
                async.Context,
                UINT64_C(0xc1301004),
                &workRequest,
                &system->CompletionWork,
                &system->CompletionSequence,
                &system->Completion,
                &error) == 0u ||
            system->CompletionWork.Provider == 0u ||
            system->CompletionSequence == 0u) {
            static const char code[] = "abi13.c_fixture.completion_arm_failed";
            static const char message[] =
                "The ABI 13 C fixture could not arm external completion work.";
            result.Status = TYE_ABI_COMMAND_FAILURE;
            result.Code.Data = code;
            result.Code.Size = sizeof(code) - 1u;
            result.Message.Data = message;
            result.Message.Size = sizeof(message) - 1u;
            return result;
        }
        if (system->Completion.InterfaceId !=
                TYE_ABI_ASYNC_COMPLETION_INTERFACE_ID ||
            system->Completion.ContractHash !=
                TYE_ABI_ASYNC_COMPLETION_CONTRACT_HASH ||
            system->Completion.Lifetime !=
                TYE_ABI_HOST_EXTENSION_LIFETIME_HANDLE) {
            result.Status = TYE_ABI_COMMAND_FAILURE;
            return result;
        }
        system->CompletionStage = 1u;
    }
    ++system->Runs;
    result.Status = TYE_ABI_COMMAND_SUCCESS;
    return result;
}

static uint32_t TYE_ABI_CALL ConstructSystem(
    void* lifecycleContext,
    void* storage,
    uint64_t storageSize,
    const TyeAbiObjectHostContext* host,
    TyeAbiModuleError* error) {
    FixtureSystem* system;
    (void)lifecycleContext;
    (void)error;
    if (storage == NULL || storageSize < sizeof(FixtureSystem) ||
        host == NULL || host->StructSize < sizeof(TyeAbiObjectHostContext) ||
        host->Owner.CodeGeneration == 0u ||
        (host->World.Generation == 0u
#ifdef TYE_RESOURCE_CODEC_PROVIDER_FIXTURE
         && getenv("TYE_TEST_CODEC_STATIC") == NULL
#endif
        )) {
        return 0u;
    }
    system = (FixtureSystem*)storage;
    memset(system, 0, sizeof(*system));
    system->Owner = host->Owner;
    system->World = host->World;
    PlanLifetimeTrace('C');
    return 1u;
}

static void TYE_ABI_CALL DestroySystem(
    void* lifecycleContext,
    void* storage) {
    (void)lifecycleContext;
    if (storage != NULL) {
        PlanLifetimeTrace('D');
        #ifdef TYE_RESOURCE_CODEC_PROVIDER_FIXTURE
        extern void ResourceCodecDestroyNative(void*);
        ResourceCodecDestroyNative(((FixtureSystem*)storage)->NativeBindings);
        #endif
        memset(storage, 0, sizeof(FixtureSystem));
    }
}

static uint32_t TYE_ABI_CALL BindSystem(
    void* lifecycleContext,
    void* storage,
    const TyeAbiObjectHostContext* host,
    TyeAbiModuleError* error) {
    const FixtureSystem* system = (const FixtureSystem*)storage;
    TyeAbiHostExtensionRequest request;
    TyeAbiAsyncWorkHostApi async;
    TyeAbiModuleError asyncError;
    (void)lifecycleContext;
#ifdef TYE_RESOURCE_LOAD_FIXTURE
    if (host != NULL && host->Capabilities.Context == NULL) {
        SetError(error, "resource.c_fixture.capability_context_missing", "Object Bind has no Capability context.");
        return 0u;
    }
    if (host != NULL && host->Controls.Context == NULL) {
        SetError(error, "resource.c_fixture.control_context_missing", "Object Bind has no Control context.");
        return 0u;
    }
#endif
    if (system == NULL || host == NULL ||
        system->World.Index != host->World.Index ||
        system->World.Generation != host->World.Generation ||
        host->Resources.StructSize < sizeof(TyeAbiResourceHostApi) ||
        host->Resources.Context == NULL ||
        host->Resources.Declare == NULL ||
        host->Capabilities.StructSize < sizeof(TyeAbiCapabilityHostApi) ||
        host->Capabilities.Context == NULL ||
        host->Capabilities.Acquire == NULL ||
        host->Controls.StructSize < sizeof(TyeAbiControlAccessHostApi) ||
        host->Controls.Context == NULL ||
        host->Controls.Declare == NULL ||
#if !defined(TYE_RESOURCE_LOAD_FIXTURE) && !defined(TYE_GENERIC_CAPABILITY_PROBE)
        (!getenv("TYE_TEST_PLAN_POINTS") && (host->Ports.StructSize < sizeof(TyeAbiHostPortHostApi) ||
        host->Ports.Context == NULL ||
        host->Ports.Register == NULL)) ||
#endif
        host->Extensions.StructSize < sizeof(TyeAbiHostExtensionQueryApi) ||
        host->Extensions.Scope != TYE_ABI_HOST_SCOPE_OBJECT ||
        host->Extensions.QueryExtension == NULL ||
        host->Diagnostics.StructSize < sizeof(TyeAbiDiagnosticHostApi) ||
        host->Diagnostics.Context == NULL ||
        host->Diagnostics.Emit == NULL) {
        SetError(
            error,
            "abi13.c_fixture.bind_services_missing",
            "The ABI 13 C fixture did not receive the complete Bind host table.");
        return 0u;
    }
    memset(&request, 0, sizeof(request));
    request.StructSize = (uint32_t)sizeof(request);
    request.MinimumVersion = TYE_ABI_ASYNC_WORK_HOST_VERSION;
    request.MinimumStructSize = (uint32_t)sizeof(async);
    request.Scope = TYE_ABI_HOST_SCOPE_OBJECT;
    request.InterfaceId = TYE_ABI_ASYNC_WORK_HOST_INTERFACE_ID;
    request.ContractHash = TYE_ABI_ASYNC_WORK_HOST_CONTRACT_HASH;
    memset(&async, 0, sizeof(async));
    memset(&asyncError, 0, sizeof(asyncError));
    if (host->Extensions.QueryExtension(
            host->Extensions.Context, &request, &async,
            (uint32_t)sizeof(async), &asyncError) != 0u ||
        asyncError.Code[0] == '\0') {
        SetError(
            error,
            "abi13.c_fixture.bind_async_not_fail_closed",
            "Bind-time Async service must reject work without an execution identity.");
        return 0u;
    }
    ((FixtureSystem*)storage)->BindServices = 1u;
    PlanLifetimeTrace('B');
#ifdef TYE_GENERIC_CAPABILITY_PROBE
    if (!host->Resources.ProviderIdentity) return 0u;
    printf("G1 object Resource provider identity visible: %llu; identity is not a partition grant\n",
        (unsigned long long)host->Resources.ProviderIdentity);
#endif
    return 1u;
}

static uint32_t TYE_ABI_CALL SnapshotPlan(
    void* context,
    uint32_t version, uint64_t hash, TyePlanViewV1* plan, uint32_t bytes,
    TyeAbiModuleError* error) {
    FixtureSystem* system = (FixtureSystem*)context;
    static TyePlanCommandV2 command;
    static TyePlanHostV1 planHost;
    static TyePlanHostV1 tree[3];
    static TyePlanCommandV2 scopedCommands[3];
    static TyePlanExportV1 scopedExports[3];
    static TyePlanDependencyV1 scopedDependency;
    static TyePlanPointV1 points[2];
    static TyePlanPointRefV1 pointRefs[2];
    static TyePlanCommandV2 triggerCommands[4];
    static TyePlanTriggerV1 triggers[2];
    static TyePlanTargetV1 targets[2];
    (void)error;
    if (system == NULL || plan == NULL || version != 1 ||
        hash != TYE_PLAN_VIEW_HASH || bytes < sizeof(*plan)) {
        return 0u;
    }
    PlanLifetimeTrace('S');
    if (getenv("TYE_TEST_PLAN_SNAPSHOT_FAIL")) return 0u;
    memset(&command, 0, sizeof(command));
    command.StructSize = (uint32_t)sizeof(command);
    command.DescriptorVersion = TYE_PLAN_COMMAND_VERSION;
    command.ContractHash = TYE_PLAN_COMMAND_HASH;
    command.Identity.Host = 1u;
    command.Identity.Slot = 1u;
    command.Identity.Generation = 1u;
    command.Name.Data = CommandName;
    command.Name.Size = sizeof(CommandName) - 1u;
    command.Affinity = TYE_ABI_EXECUTION_ANY_WORKER;
    command.Context = system;
    command.Bind = &BindCommand;
    command.Run = &RunCommand;

    memset(plan, 0, sizeof(*plan));
    plan->StructSize = (uint32_t)sizeof(*plan);
    plan->InterfaceVersion = 1;
    plan->ContractHash = TYE_PLAN_VIEW_HASH;
    plan->Revision = 1u;
    plan->Name.Data = SystemName;
    plan->Name.Size = sizeof(SystemName) - 1u;
    memset(&planHost, 0, sizeof(planHost));
    planHost.StructSize = sizeof(planHost);
    planHost.Version = 1;
    planHost.ContractHash = TYE_PLAN_HOST_HASH;
    planHost.LocalHost = 1;
    planHost.Name = plan->Name;
    planHost.Affinity = TYE_ABI_EXECUTION_ANY_WORKER;
    plan->Hosts = &planHost;
    plan->HostCount = 1;
    plan->Commands = &command;
    plan->CommandCount = 1u;
    if (getenv("TYE_TEST_PLAN_TREE")) {
        unsigned i;
        const char* shape = getenv("TYE_TEST_PLAN_TREE");
        /* Scoped mapping tests have no Resource work or Bind requirements. */
        if (!strcmp(shape, "child-affinity") || !strcmp(shape, "root-affinity") ||
            !strcmp(shape, "exports") || !strcmp(shape, "duplicate-export")) command.Bind = NULL;
        for (i = 0; i < 3; ++i) {
            tree[i] = planHost;
            tree[i].LocalHost = 3 - i;
            tree[i].ParentHost = 2 - i;
        }
        if (!strcmp(shape, "cycle")) tree[1].ParentHost = 3;
        if (!strcmp(shape, "missing")) tree[0].ParentHost = 99;
        if (!strcmp(shape, "duplicate")) tree[1].LocalHost = 3;
        if (!strcmp(shape, "roots")) tree[1].ParentHost = 0;
        if (!strcmp(shape, "noroot")) tree[2].ParentHost = 3;
        if (!strcmp(shape, "self")) tree[0].ParentHost = 3;
        if (!strcmp(shape, "shared")) tree[0].ParentHost = 1;
        if (!strcmp(shape, "child-affinity")) tree[0].Affinity = TYE_ABI_EXECUTION_SCHEDULER_THREAD;
        if (!strcmp(shape, "root-affinity")) tree[2].Affinity = TYE_ABI_EXECUTION_SCHEDULER_THREAD;
        plan->Hosts = tree; plan->HostCount = 3;
        command.Identity.Host = !strcmp(shape, "command") ? 99 : 3;
        if (!strcmp(shape, "exports") || !strcmp(shape, "duplicate-export")) {
            tree[0].ParentHost = 1;
            for (i = 0; i < 3; ++i) {
                scopedCommands[i] = command;
                scopedCommands[i].Identity.Host = 3 - i;
                scopedCommands[i].Name.Data = i == 2 ? "scoped-root" : i ? "scoped-second" : "scoped-first";
                scopedCommands[i].Name.Size = i == 2 ? 11 : i ? 13 : 12;
                memset(&scopedExports[i], 0, sizeof(scopedExports[i]));
                scopedExports[i].StructSize = sizeof(scopedExports[i]);
                scopedExports[i].Version = 1; scopedExports[i].ContractHash = TYE_PLAN_EXPORT_HASH;
                scopedExports[i].SourceHost = scopedCommands[i].Identity.Host;
                scopedExports[i].Port = 12345;
                scopedExports[i].Command = scopedCommands[i].Identity;
            }
            memset(&scopedDependency, 0, sizeof(scopedDependency));
            scopedDependency.StructSize = sizeof(scopedDependency); scopedDependency.Version = 1;
            scopedDependency.ContractHash = TYE_PLAN_DEPENDENCY_HASH;
            scopedDependency.Command = scopedCommands[1].Identity;
            scopedDependency.Dependency = scopedCommands[0].Identity;
            scopedDependency.Kind = TYE_ABI_EDGE_DEPENDENCY;
            if (!strcmp(shape, "duplicate-export")) scopedExports[1] = scopedExports[0];
            plan->Commands = scopedCommands; plan->CommandCount = 3;
            plan->Exports = scopedExports; plan->ExportCount = 3;
            plan->Dependencies = &scopedDependency; plan->DependencyCount = 1;
        }
    }
    if (getenv("TYE_TEST_PLAN_EMPTY")) { plan->Commands = NULL; plan->CommandCount = 0; }
    if (getenv("TYE_TEST_PLAN_POINTS")) {
        unsigned i;
        const int mode = atoi(getenv("TYE_TEST_PLAN_POINTS"));
        command.Bind = NULL;
        tree[0] = planHost; tree[1] = planHost;
        tree[1].LocalHost = 2; tree[1].ParentHost = 1;
        plan->Hosts = tree; plan->HostCount = 2;
        for (i = 0; i < 2; ++i) {
            memset(&points[i], 0, sizeof(points[i]));
            points[i].StructSize = sizeof(points[i]); points[i].Version = 1;
            points[i].ContractHash = TYE_PLAN_POINT_HASH;
            points[i].Identity.Host = i + 1; points[i].Identity.Point = 101;
            points[i].Name.Data = "scoped-point"; points[i].Name.Size = 12;
            pointRefs[i] = points[i].Identity;
        }
        plan->Points = points; plan->PointCount = 2;
        points[1].After = &pointRefs[0]; points[1].AfterCount = 1;
        command.After = &pointRefs[0]; command.AfterCount = 1;
        command.Before = &pointRefs[1]; command.BeforeCount = 1;
        if (mode == 29) points[1].Identity = points[0].Identity;
        if (mode == 30) pointRefs[1].Point = 999;
        if (mode == 31) pointRefs[1].Host = 999;
        if (mode == 32) { points[0].After = &pointRefs[1]; points[0].AfterCount = 1; }
        if (mode >= 34) {
            points[1].After = NULL; points[1].AfterCount = 0;
            for (i = 0; i < 4; ++i) {
                triggerCommands[i] = command;
                triggerCommands[i].Identity.Host = 1 + i / 2;
                triggerCommands[i].Identity.Slot = 1 + i % 2;
                triggerCommands[i].Before = i % 2 ? NULL : &pointRefs[i / 2];
                triggerCommands[i].BeforeCount = i % 2 ? 0 : 1;
                triggerCommands[i].After = i % 2 ? &pointRefs[i / 2] : NULL;
                triggerCommands[i].AfterCount = i % 2 ? 1 : 0;
            }
            for (i = 0; i < 2; ++i) {
                memset(&targets[i], 0, sizeof(targets[i]));
                targets[i].StructSize = sizeof(targets[i]); targets[i].Version = 1; targets[i].ContractHash = TYE_PLAN_TARGET_HASH;
                targets[i].Command = triggerCommands[2 * i + 1].Identity;
                targets[i].Policy = 1;
                memset(&triggers[i], 0, sizeof(triggers[i]));
                triggers[i].StructSize = sizeof(triggers[i]); triggers[i].Version = 1; triggers[i].ContractHash = TYE_PLAN_TRIGGER_HASH;
                triggers[i].LocalHost = 2 - i; triggers[i].Trigger = 505;
                triggers[i].Producer = triggerCommands[2 * i].Identity;
                triggers[i].ReleasePoint = pointRefs[i]; triggers[i].Targets = &targets[i];
                triggers[i].TargetCount = 1; triggers[i].QueueDepth = 1;
            }
            if (mode == 35 || mode == 42) triggers[1].LocalHost = triggers[0].LocalHost;
            if (mode == 36 || mode == 37 || mode == 41) {
                triggers[1].Producer = triggers[0].Producer;
                triggers[1].ReleasePoint = triggers[0].ReleasePoint;
                triggerCommands[3].After = &pointRefs[0];
            }
            if (mode == 41) triggers[1].Trigger = 506;
            if (mode == 38) triggers[0].Producer.Slot = 99;
            if (mode == 39) targets[0].Policy = 99;
            if (mode == 40) targets[1].Command = targets[0].Command;
            if (mode == 37 || mode == 42) { TyePlanTriggerV1 temp = triggers[0]; triggers[0] = triggers[1]; triggers[1] = temp; }
            plan->Commands = triggerCommands; plan->CommandCount = 4;
            plan->Triggers = triggers; plan->TriggerCount = 2;
        }
    }
    if (getenv("TYE_TEST_PLAN_SNAPSHOT_INVALID")) plan->Revision = 0;
#ifdef TYE_RESOURCE_CODEC_PROVIDER_FIXTURE
    /* This installed provider variant supplies the codec only. The independent
       Access consumer owns the Resource workload and its guard assertions. */
    if (getenv("TYE_TEST_ACCESS_LOAD_VIEW")) plan->CommandCount = 0u;
#endif
    return 1u;
}

static void TYE_ABI_CALL ReleasePlan(
    void* context,
    const TyePlanViewV1* plan) {
    (void)context;
    (void)plan;
    PlanLifetimeTrace('R');
}

static uint32_t TYE_ABI_CALL GetPlanSource(
    void* protocolContext, uint32_t kind, uint64_t id, void* storage,
    const TyeAbiHostExtensionRequest* request, void* output, uint32_t outputBytes,
    TyeAbiModuleError* error) {
    TyeObjectPlanSourceV1* host = (TyeObjectPlanSourceV1*)output;
    (void)protocolContext;
    (void)error;
    if (storage == NULL || kind != (getenv("TYE_TEST_PLAN_CONTROL") ?
            TYE_PLAN_OBJECT_CONTROL : TYE_PLAN_OBJECT_SYSTEM) ||
#ifdef TYE_RESOURCE_VIEW_CONSUMER_FIXTURE
        id != UINT64_C(0x8960aaf4801d8152) ||
#else
        id != UINT64_C(0x8960aaf4801d8151) ||
#endif
        !TyeValidatePlanSourceRequestV1(request, output, outputBytes)) {
        return 0u;
    }
    memset(host, 0, sizeof(*host));
    host->Header.StructSize = (uint32_t)sizeof(*host);
    host->Header.InterfaceVersion = 1;
    host->Header.InterfaceId = TYE_MODULE_PLAN_SOURCE_ID;
    host->Header.ContractHash = TYE_MODULE_PLAN_SOURCE_HASH;
    host->Header.Scope = TYE_ABI_HOST_SCOPE_OBJECT;
    host->Header.Lifetime = TYE_PROTOCOL_LIFETIME_OBJECT;
    host->Header.Context = storage;
    host->Snapshot = &SnapshotPlan;
    host->ReleaseSnapshot = &ReleasePlan;
    PlanLifetimeTrace('G');
    return 1u;
}

static uint32_t TYE_ABI_CALL PrepareQuiesce(
    void* lifecycleContext,
    void* storage,
    const TyeAbiObjectQuiesceContext* context,
    TyeAbiModuleError* error) {
    FixtureSystem* system = (FixtureSystem*)storage;
    (void)lifecycleContext;
    (void)error;
    if (system == NULL || context == NULL || system->Prepared != 0u ||
        context->Transaction.Provider == 0u) {
        return 0u;
    }
    system->Prepared = 1u;
    system->Transaction = context->Transaction;
    return 1u;
}

static uint32_t SameOpaque(
    TyeAbiOpaqueHandle left,
    TyeAbiOpaqueHandle right) {
    return left.Index == right.Index && left.Generation == right.Generation &&
           left.Provider == right.Provider;
}

static uint32_t TYE_ABI_CALL CommitQuiesce(
    void* lifecycleContext,
    void* storage,
    TyeAbiOpaqueHandle transaction,
    TyeAbiModuleError* error) {
    FixtureSystem* system = (FixtureSystem*)storage;
    (void)lifecycleContext;
    (void)error;
    return system != NULL && system->Prepared != 0u &&
                   SameOpaque(system->Transaction, transaction)
               ? 1u
               : 0u;
}

static uint32_t TYE_ABI_CALL AbortQuiesce(
    void* lifecycleContext,
    void* storage,
    TyeAbiOpaqueHandle transaction,
    TyeAbiModuleError* error) {
    FixtureSystem* system = (FixtureSystem*)storage;
    (void)lifecycleContext;
    (void)error;
    if (system == NULL || system->Prepared == 0u ||
        !SameOpaque(system->Transaction, transaction)) {
        return 0u;
    }
    system->Prepared = 0u;
    memset(&system->Transaction, 0, sizeof(system->Transaction));
    return 1u;
}

static uint32_t TYE_ABI_CALL CaptureSystem(
    void* lifecycleContext,
    const void* storage,
    TyeAbiStateWriter* writer,
    TyeAbiModuleError* error) {
    const FixtureSystem* system = (const FixtureSystem*)storage;
    (void)lifecycleContext;
    (void)error;
    return system != NULL && writer != NULL && writer->Write != NULL
               ? writer->Write(writer->Context, &system->Runs,
                               sizeof(system->Runs))
               : 0u;
}

static uint32_t TYE_ABI_CALL RestoreSystem(
    void* lifecycleContext,
    void* storage,
    const TyeAbiStateReader* reader,
    TyeAbiModuleError* error) {
    FixtureSystem* system = (FixtureSystem*)storage;
    (void)lifecycleContext;
    (void)error;
    if (system == NULL || reader == NULL) {
        return 0u;
    }
    if (reader->Size == 0u) {
        system->Runs = 0u;
        return 1u;
    }
    if (reader->Data == NULL || reader->Size != sizeof(system->Runs)) {
        return 0u;
    }
    memcpy(&system->Runs, reader->Data, sizeof(system->Runs));
    return 1u;
}

static const TyeObjectDescriptorV2 Systems[] = {
    {
        .StructSize = sizeof(TyeObjectDescriptorV2),
        .DescriptorVersion = 2,
        .ContractHash = UINT64_C(0xa0ed41a9da39fe02),
#ifdef TYE_RESOURCE_VIEW_CONSUMER_FIXTURE
        .Type = UINT64_C(0x8960aaf4801d8152),
#else
        .Type = UINT64_C(0x8960aaf4801d8151),
#endif
        .Name = {SystemName, sizeof(SystemName) - 1u},
        .Construction = TYE_ABI_CONSTRUCTION_HOST_INJECTED,
        .Scope = TYE_ABI_OBJECT_SCOPE_WORLD,
        .AllowedAccess = TYE_ABI_CONTROL_ACCESS_NONE,
        .Size = sizeof(FixtureSystem),
        .Alignment = _Alignof(FixtureSystem),
        .PlanRole = TYE_PLAN_ROLE_PLAN,
        .Lifecycle = {
            .StructSize = sizeof(TyeObjectLifecycleV2),
            .InterfaceVersion = 2,
            .ContractHash = TYE_OBJECT_LIFECYCLE_V2_HASH,
            .Construct = &ConstructSystem,
            .Destroy = &DestroySystem,
            .Bind = &BindSystem,
            .PrepareQuiesce = &PrepareQuiesce,
            .CommitQuiesce = &CommitQuiesce,
            .AbortQuiesce = &AbortQuiesce,
            .Capture = &CaptureSystem,
            .Restore = &RestoreSystem,
        },
    },
};

static const TyeAbiStringView RequiredFeatures[] = {
    {FeatureCompletion, sizeof(FeatureCompletion) - 1u},
    {FeatureLocal, sizeof(FeatureLocal) - 1u},
    {FeatureResult, sizeof(FeatureResult) - 1u},
    {FeatureTaskGroup, sizeof(FeatureTaskGroup) - 1u},
    {FeatureTrigger, sizeof(FeatureTrigger) - 1u},
    {FeatureWork, sizeof(FeatureWork) - 1u},
};

static const TyePlanDeclarationV1 PlanDeclaration = {
    sizeof(TyePlanDeclarationV1), 1, TYE_PLAN_DECLARATION_HASH,
    1, sizeof(TyePlanViewV1), TYE_PLAN_VIEW_HASH, 0, 0, 0, 0
};
/* Rejection fixture only: no old Plan adapter stands in for the new Source.
 * Production must reject before requesting any source from this module. */
static uint32_t TYE_ABI_CALL RejectedLocationSource(void* context, uint32_t kind, uint64_t type,
    void* object, const TyeAbiHostExtensionRequest* request, void* output,
    uint32_t bytes, TyeAbiModuleError* error) {
    (void)context; (void)kind; (void)type; (void)object; (void)request;
    (void)output; (void)bytes; (void)error;
    PlanLifetimeTrace('G');
    return 0;
}
static const TyeObjectPlanProtocolV1 PlanProtocol = {
    {sizeof(TyeObjectPlanProtocolV1), 1, TYE_MODULE_PLAN_ID, TYE_MODULE_PLAN_HASH,
     TYE_ABI_HOST_SCOPE_OBJECT, TYE_PROTOCOL_LIFETIME_GENERATION, NULL},
    &PlanDeclaration, &GetPlanSource
};

/* Immutable after the load call; this image is loaded once per generation.
 * Identity is computed from the same records that the Host independently reads. */
static TyeRuntimeMetadataV2 Descriptor;
static TyeHostRequestV1 Requests[32];
static TyeObjectDescriptorV2 PlanControl;
static const TyeMetadataProtocolV2 MetadataProtocol = {
    {sizeof(TyeMetadataProtocolV2), TYE_MODULE_METADATA_VERSION, TYE_MODULE_METADATA_ID, TYE_MODULE_METADATA_HASH,
     TYE_ABI_HOST_SCOPE_MODULE_LOAD, TYE_PROTOCOL_LIFETIME_GENERATION, NULL},
    &Descriptor
};
static TyeModuleProtocolEntryV1 Protocols[] = {
    {sizeof(TyeModuleProtocolEntryV1), TYE_PROTOCOL_REQUIRED, TYE_MODULE_METADATA_ID,
     TYE_MODULE_METADATA_HASH, TYE_MODULE_METADATA_VERSION, sizeof(TyeMetadataProtocolV2), sizeof(TyeMetadataProtocolV2),
     TYE_ABI_HOST_SCOPE_MODULE_LOAD, TYE_PROTOCOL_LIFETIME_GENERATION, 0, &MetadataProtocol},
    {sizeof(TyeModuleProtocolEntryV1), TYE_PROTOCOL_REQUIRED, TYE_MODULE_PLAN_ID,
     TYE_MODULE_PLAN_HASH, 1, sizeof(TyeObjectPlanProtocolV1), sizeof(TyeObjectPlanProtocolV1),
     TYE_ABI_HOST_SCOPE_OBJECT, TYE_PROTOCOL_LIFETIME_GENERATION, 0, &PlanProtocol}
};

#ifndef TYE_RESOURCE_CODEC_PROVIDER_FIXTURE
TYE_ABI_EXTERN_C TYE_ABI_EXPORT
#endif
uint32_t TYE_ABI_CALL TYE_LoadModuleBootstrap_v1(
    const TyeModuleBootstrapV1* bootstrap, TyeModuleRootV15* module,
    uint32_t outputBytes, TyeAbiModuleError* error) {
    const TyeAbiModuleLoadHost* host;
    uint32_t protocolCount = 2;
    uint64_t systemHash = UINT64_C(1469598103934665603);
    const uint64_t systemParts[] = {Systems[0].Type, Systems[0].ContractHash,
                                    sizeof(FixtureSystem), _Alignof(FixtureSystem)};
    size_t i;
    if (!TyeValidateModuleBootstrapV1(bootstrap, module, outputBytes)) return 0;
    PlanLifetimeTrace('L');
    (void)RequiredFeatures;
    memset(module, 0, sizeof(*module));
    host = TyeQueryModuleLoadServicesV1(bootstrap, error);
    if (!host || !ExerciseLoadDiagnostic(host)) return 0;
    memset(&Descriptor, 0, sizeof(Descriptor));
    Descriptor.StructSize = sizeof(Descriptor);
    Descriptor.InterfaceVersion = TYE_MODULE_METADATA_VERSION;
    Descriptor.ContractHash = TYE_RUNTIME_METADATA_HASH;
    Descriptor.Kind = TYE_ABI_RUNTIME_MODULE_KIND_ORDINARY;
    Descriptor.ModuleId.Data = ModuleId; Descriptor.ModuleId.Size = sizeof(ModuleId) - 1;
    Descriptor.DisplayName.Data = DisplayName; Descriptor.DisplayName.Size = sizeof(DisplayName) - 1;
    Descriptor.Version.Data = ModuleVersion; Descriptor.Version.Size = sizeof(ModuleVersion) - 1;
    Descriptor.Systems = Systems; Descriptor.SystemCount = 1;
    Descriptor.PackageRevision = 1;
    Descriptor.Contracts.StructSize = sizeof(Descriptor.Contracts);
    Descriptor.Contracts.SummaryVersion = 1;
    Descriptor.Contracts.ContractHash = TYE_ABI_RUNTIME_MODULE_CONTRACT_HASH;
    Descriptor.Contracts.ExportedSystemCount = 1;
    for (i = 0; i < sizeof(systemParts) / sizeof(systemParts[0]); ++i)
        systemHash = (systemHash ^ systemParts[i]) * UINT64_C(1099511628211);
    Descriptor.Contracts.ExportedSystemHash = systemHash;
    if (getenv("TYE_TEST_PLAN_CONTROL")) {
        PlanControl = Systems[0];
        PlanControl.PlanRole = getenv("TYE_TEST_PLAN_NONE") ? TYE_PLAN_ROLE_NONE : TYE_PLAN_ROLE_PLAN;
        Descriptor.Systems = NULL; Descriptor.SystemCount = 0;
        Descriptor.Controls = &PlanControl; Descriptor.ControlCount = 1;
        Descriptor.Contracts.ExportedSystemCount = 0;
        Descriptor.Contracts.ExportedSystemHash = 0;
    }
#if !defined(TYE_DIAGNOSTIC_ONLY_FIXTURE) && !defined(TYE_RESOURCE_LOAD_FIXTURE)
    Descriptor.AsyncPresent = 1;
    Descriptor.Async.StructSize = sizeof(Descriptor.Async);
    Descriptor.Async.Version = 1;
    Descriptor.Async.ContractHash = TYE_ASYNC_REQUIREMENTS_HASH;
    Descriptor.Async.QueueDepth = 1;
    Descriptor.Async.MaxAdmittedTasks = 8;
    Descriptor.Async.MaxExecutingTasks = 8;
    Descriptor.Async.MaxNestedDepth = 2;
    Descriptor.Async.WorkBudgetBytes = 256;
    Descriptor.Async.ResultBudgetBytes = 8;
    Descriptor.Async.RequiredFeatures = RequiredFeatures;
    Descriptor.Async.RequiredFeatureCount = 6;
#endif
#ifdef TYE_DIAGNOSTIC_ONLY_FIXTURE
    protocolCount = 1;
    Descriptor.Systems = NULL; Descriptor.SystemCount = 0;
    Descriptor.Contracts.ExportedSystemCount = 0;
    Descriptor.Contracts.ExportedSystemHash = 0;
#endif
    {
        for (uint32_t i = 0; i < Descriptor.Async.RequiredFeatureCount; ++i)
            Descriptor.HostRequestCount += TyeAuthorHostRequestsV1(Descriptor.Async.RequiredFeatures[i],
                TYE_PROTOCOL_REQUIRED, Requests + Descriptor.HostRequestCount, 32 - Descriptor.HostRequestCount);
        Descriptor.HostRequests = Descriptor.HostRequestCount ? Requests : NULL;
        uint32_t scratch[32];
        if (!TyeComputeModuleDeclarationV2(&Descriptor, Protocols, protocolCount,
                protocolCount == 2 ? &PlanDeclaration : NULL,
                scratch, sizeof(scratch), &Descriptor.DeclarationHash)) return 0;
    }
    Descriptor.PlanInputFingerprint = TyeComputeModulePlanInputV2(Descriptor.DeclarationHash);
    if (getenv("TYE_TEST_LOCATION_PREFLIGHT")) {
        static const TyeLocationSourceDeclarationV1 declaration = {
            sizeof(TyeLocationSourceDeclarationV1), 1, TYE_LOCATION_SOURCE_DECLARATION_HASH,
            TYE_LOCATION_PLAN_SOURCE_ID, TYE_LOCATION_PLAN_SOURCE_HASH, 1, sizeof(TyeLocationPlanSourceV1),
            TYE_LOCATION_PLAN_VIEW_HASH, 1, sizeof(TyeLocationPlanViewV1), 256, 1024, 2, 8};
        static TyeLocationSourceObjectV1 object;
        static TyeLocationRequirementsV1 requirements;
        uint32_t scratch[32];
        object = (TyeLocationSourceObjectV1){TYE_PLAN_OBJECT_SYSTEM, 0, Systems[0].Type};
        requirements = (TyeLocationRequirementsV1){
            {sizeof(requirements), 1, TYE_LOCATION_REQUIREMENTS_ID, TYE_LOCATION_REQUIREMENTS_HASH,
             TYE_ABI_HOST_SCOPE_MODULE_LOAD, TYE_PROTOCOL_LIFETIME_GENERATION, NULL},
            &declaration, NULL, 0, 1, &object, 0, &RejectedLocationSource};
        requirements.DeclarationFingerprint = TyeLocationDeclarationFingerprintV1(&requirements);
        Protocols[1] = (TyeModuleProtocolEntryV1){sizeof(TyeModuleProtocolEntryV1), TYE_PROTOCOL_REQUIRED,
            TYE_LOCATION_REQUIREMENTS_ID, TYE_LOCATION_REQUIREMENTS_HASH, 1, sizeof(requirements), sizeof(requirements),
            TYE_ABI_HOST_SCOPE_MODULE_LOAD, TYE_PROTOCOL_LIFETIME_GENERATION, 0, &requirements};
        if (!TyeComputeModuleDeclarationV2(&Descriptor, Protocols, protocolCount, NULL,
                scratch, sizeof(scratch), &Descriptor.DeclarationHash)) return 0;
        Descriptor.PlanInputFingerprint = TyeComputeModulePlanInputV2(Descriptor.DeclarationHash);
    }
    module->StructSize = sizeof(*module);
    module->AbiVersion = TYE_MODULE_ROOT_VERSION;
    module->ContractHash = TYE_MODULE_ROOT_HASH;
    module->BuildId = UINT64_C(0x1300000000000001);
    module->Protocols = Protocols;
    module->ProtocolCount = protocolCount;
    return 1;
}
