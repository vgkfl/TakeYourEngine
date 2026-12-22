#ifndef TYE_HOST_REQUEST_AUTHOR_H
#define TYE_HOST_REQUEST_AUTHOR_H
#include <string.h>
#include <ModuleManager/include/Support/tye/module/ModuleDeclarationIdentity.h>
#include <ModuleManager/include/Interface/tye/module/AccessTaskCApi.h>
#include <ModuleManager/include/Interface/tye/module/TriggerOccurrenceCApi.h>
#include <ResourceManager/include/Interface/tye/resource/ResourceBindingCApi.h>
#include <ResourceManager/include/Interface/tye/resource/ResourceBorrowQueryCApi.h>
/* Contract requirements, not evidence of Host implementation. Host validation
 * may compare these with explicit input, but must never fill missing input. */
static inline uint32_t TyeKnownFeatureContractRequirementsV1(TyeAbiStringView feature, uint32_t flags,
    TyeHostRequestV1* output, uint32_t capacity) {
    TyeHostRequestV1 rows[7]; uint32_t count = 0;
#define TYE_FEATURE(TEXT) (feature.Size == sizeof(TEXT)-1 && memcmp(feature.Data, TEXT, sizeof(TEXT)-1) == 0)
#define TYE_REQUEST(ID,HASH,VERSION,SCOPE,LIFE,PREFIX) \
    { const TyeHostRequestV1 row = {sizeof(TyeHostRequestV1),1,TYE_HOST_REQUEST_HASH,feature,flags,SCOPE,ID,HASH,VERSION,PREFIX,LIFE,0}; rows[count++] = row; }
#define TYE_WORK(PREFIX) TYE_REQUEST(TYE_ABI_ASYNC_WORK_HOST_INTERFACE_ID,TYE_ABI_ASYNC_WORK_HOST_CONTRACT_HASH,1,4,1,PREFIX)
    if (!feature.Data) return 0;
    if (TYE_FEATURE("work-token")) { TYE_WORK(88); }
    else if (TYE_FEATURE("trigger")) { TYE_WORK(128); }
    else if (TYE_FEATURE("result-borrow")) { TYE_WORK(144); }
    else if (TYE_FEATURE("local-state")) { TYE_WORK(192); }
    else if (TYE_FEATURE("completion-adapter")) {
        TYE_WORK(96);
        TYE_REQUEST(TYE_WORK_SOURCE_HOST_INTERFACE_ID,TYE_WORK_SOURCE_HOST_CONTRACT_HASH,1,4,1,56);
        TYE_REQUEST(TYE_ABI_ASYNC_COMPLETION_INTERFACE_ID,TYE_ABI_ASYNC_COMPLETION_CONTRACT_HASH,1,4,4,88);
    } else if (TYE_FEATURE("trigger-occurrence")) {
        TYE_REQUEST(TYE_TRIGGER_OCCURRENCE_INTERFACE_ID,TYE_TRIGGER_OCCURRENCE_CONTRACT_HASH,1,4,1,48);
    } else if (TYE_FEATURE("structured-task")) {
        TYE_REQUEST(TYE_STRUCTURED_TASK_INTERFACE_ID,TYE_STRUCTURED_TASK_CONTRACT_HASH,2,4,1,96);
        TYE_REQUEST(TYE_STRUCTURED_TASK_INTERFACE_ID,TYE_STRUCTURED_TASK_CONTRACT_HASH,2,5,1,96);
        TYE_REQUEST(TYE_ABI_HOST_EXTENSION_QUERY_INTERFACE_ID,TYE_ABI_HOST_EXTENSION_QUERY_CONTRACT_HASH,1,5,1,80);
    } else if (TYE_FEATURE("access-grant")) {
        TYE_REQUEST(TYE_ACCESS_PROVIDER_INTERFACE_ID,TYE_ACCESS_PROVIDER_CONTRACT_HASH,1,2,4,72);
        TYE_REQUEST(TYE_ACCESS_BIND_INTERFACE_ID,TYE_ACCESS_BIND_CONTRACT_HASH,1,3,1,56);
        TYE_REQUEST(TYE_RESOURCE_BINDING_INTERFACE_ID,TYE_RESOURCE_BINDING_CONTRACT_HASH,1,3,1,48);
        TYE_REQUEST(TYE_ACCESS_RUN_INTERFACE_ID,TYE_ACCESS_RUN_CONTRACT_HASH,1,4,1,80);
        TYE_REQUEST(TYE_ACCESS_RUN_INTERFACE_ID,TYE_ACCESS_RUN_CONTRACT_HASH,1,5,1,80);
        TYE_REQUEST(TYE_RESOURCE_BORROW_QUERY_INTERFACE_ID,TYE_RESOURCE_BORROW_QUERY_CONTRACT_HASH,1,4,1,48);
        TYE_REQUEST(TYE_RESOURCE_BORROW_QUERY_INTERFACE_ID,TYE_RESOURCE_BORROW_QUERY_CONTRACT_HASH,1,5,1,48);
    }
    if (capacity < count || (count && !output)) return 0;
    if (count) memcpy(output, rows, count * sizeof(*rows));
    return count;
#undef TYE_WORK
#undef TYE_REQUEST
#undef TYE_FEATURE
}
/* Explicit author-side convenience; unknown features need explicit records. */
static inline uint32_t TyeAuthorHostRequestsV1(TyeAbiStringView feature, uint32_t flags,
    TyeHostRequestV1* output, uint32_t capacity) {
    return TyeKnownFeatureContractRequirementsV1(feature, flags, output, capacity);
}
#endif
