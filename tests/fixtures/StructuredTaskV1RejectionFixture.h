#ifndef TYE_TEST_STRUCTURED_TASK_V1_REJECTION_H
#define TYE_TEST_STRUCTURED_TASK_V1_REJECTION_H
/* Historical layout/identity only; never installed or dispatched by the Host. */
#include <ModuleManager/include/Interface/tye/module/AccessTaskCApi.h>
#include <stddef.h>
#define TYE_TEST_STRUCTURED_TASK_V1_ID UINT64_C(0x82870244a6f436b6)
#define TYE_TEST_STRUCTURED_TASK_V1_HASH UINT64_C(0x84a40f7637eb081a)
#pragma pack(push, 8)
typedef struct TyeTestTaskInvocationV1 TyeTestTaskInvocationV1;
typedef struct TyeTestStructuredTaskHostV1 TyeTestStructuredTaskHostV1;
typedef struct TyeTestTaskRequestV1 {
    uint32_t StructSize, Flags;
    TyeTaskPayloadV1 Payload;
    const TyeGrantUseV1* Access;
    uint32_t AccessCount, AccessMode;
    uint32_t (TYE_ABI_CALL *Invoke)(const TyeTestTaskInvocationV1*);
} TyeTestTaskRequestV1;
struct TyeTestStructuredTaskHostV1 {
    TyeHostTableHeaderV1 Header;
    uint32_t (TYE_ABI_CALL *Begin)(void*, const TyeTaskGroupRequestV1*, TyeTaskGroup*, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *Submit)(void*, TyeTaskGroup, const TyeTestTaskRequestV1*, TyeAbiTaskHandle*, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *Join)(void*, TyeTaskGroup, uint64_t, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *Cancel)(void*, TyeTaskGroup, uint32_t, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *Query)(void*, TyeTaskGroup, TyeTaskGroupStatusV1*, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *ReclaimPayload)(void*, TyeAbiTaskHandle, TyeTaskReclaimV1*, TyeAbiModuleError*);
    uint32_t (TYE_ABI_CALL *ReleaseGroup)(void*, TyeTaskGroup, TyeAbiModuleError*);
};
struct TyeTestTaskInvocationV1 {
    uint32_t StructSize, Flags;
    TyeAbiTaskHandle Self;
    const TyeTestStructuredTaskHostV1* Tasks;
    const TyeAccessRunV1* Access;
    TyeWorkCancellationV1 Cancellation;
    void* Payload;
};
#pragma pack(pop)
#ifdef __cplusplus
#define TYE_TEST_HISTORY_ASSERT static_assert
#else
#define TYE_TEST_HISTORY_ASSERT _Static_assert
#endif
TYE_TEST_HISTORY_ASSERT(sizeof(TyeTestTaskRequestV1) == 64, "historical request64");
TYE_TEST_HISTORY_ASSERT(sizeof(TyeTestStructuredTaskHostV1) == 96, "historical table96");
TYE_TEST_HISTORY_ASSERT(sizeof(TyeTestTaskInvocationV1) == 80, "historical invocation80");
TYE_TEST_HISTORY_ASSERT(offsetof(TyeTestTaskInvocationV1, Payload) == 72, "historical payload72");
#undef TYE_TEST_HISTORY_ASSERT
#endif
