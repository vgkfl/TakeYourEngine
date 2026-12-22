#ifndef TYE_TEST_TRIGGER_SOURCE_H
#define TYE_TEST_TRIGGER_SOURCE_H
#include <ModuleManager/include/Interface/tye/module/TriggerOccurrenceCApi.h>
#ifdef __cplusplus
extern "C" {
#endif
#define TEST_TRIGGER UINT64_C(505)
#define TEST_RESULT UINT64_C(0x875923ab)
#define TEST_LOADER_CONTRACT UINT64_C(0x721adc64e950fb37)
void TriggerTrace(const char* event, unsigned lane, uint64_t value);
uint32_t TriggerSourceCreate(unsigned lane, TyeWorkSourceV1* source);
uint32_t TriggerSourceStart(void* source, const TyeAbiExternalWorkV1* work);
void TriggerSourceDiscard(void* source);
#ifdef __cplusplus
}
#endif
#endif
