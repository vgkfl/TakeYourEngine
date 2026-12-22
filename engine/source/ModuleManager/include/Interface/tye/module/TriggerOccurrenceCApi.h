#ifndef TYE_MODULE_TRIGGER_OCCURRENCE_C_API_H
#define TYE_MODULE_TRIGGER_OCCURRENCE_C_API_H

#include <ModuleManager/include/Interface/tye/module/RuntimeModuleCApi.h>

#define TYE_TRIGGER_OCCURRENCE_INTERFACE_ID UINT64_C(0x8052dd7542c55001)
#define TYE_TRIGGER_OCCURRENCE_VERSION 1u
#define TYE_TRIGGER_OCCURRENCE_CONTRACT_HASH UINT64_C(0xcb6562b0cebabbed)
#define TYE_TRIGGER_OCCURRENCE_CONTRACT_SPEC "tye.trigger-occurrence/1;lp64:size48,align8;header:host40,query:fn@40;query(context,trigger:u64,view:AsyncTriggerView*,error*)->u32;command-run,callback;selected-occurrence-stable;read-only;exact-sequence;result-identity-requires-result-borrow;output-unchanged-on-failure;single-trigger"
#define TYE_ABI_ASYNC_FEATURE_TRIGGER_OCCURRENCE UINT64_C(0x100)

#pragma pack(push, 8)
#ifdef __cplusplus
extern "C" {
#endif

/* COMMAND_RUN/callback only. The full 48-byte table is the minimum prefix.
 * Query projects the immutable occurrence selected for this Target callback;
 * it neither claims nor queries latest. State and PendingTargets are selection
 * observations. Claim may subsequently fail; never retry a different sequence.
 * Output requires StructSize == sizeof(TyeAbiAsyncTriggerView). Failure leaves
 * output unchanged; success clears Reserved and hides Result unless granted.
 * Result identity does not grant payload access. Commit consumes this selection;
 * Abort preserves it. No authority survives the original callback. */
typedef struct TyeTriggerOccurrenceHostV1 {
    TyeHostTableHeaderV1 Header;
    uint32_t (TYE_ABI_CALL *Query)(void* context, uint64_t declaredTrigger,
        TyeAbiAsyncTriggerView* output, TyeAbiModuleError* error);
} TyeTriggerOccurrenceHostV1;

#ifdef __cplusplus
}
#endif
#pragma pack(pop)
#endif
