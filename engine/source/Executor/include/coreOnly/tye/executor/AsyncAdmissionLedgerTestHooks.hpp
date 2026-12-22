#ifndef TYE_CORE_EXECUTOR_ASYNC_ADMISSION_LEDGER_TEST_HOOKS_HPP
#define TYE_CORE_EXECUTOR_ASYNC_ADMISSION_LEDGER_TEST_HOOKS_HPP

namespace tye::async_admission_ledger_test {

void FailNextEntryAllocation() noexcept;
void SetMutexAcquireHook(void (*hook)(const void*)) noexcept;

}  // namespace tye::async_admission_ledger_test

#endif  // TYE_CORE_EXECUTOR_ASYNC_ADMISSION_LEDGER_TEST_HOOKS_HPP
