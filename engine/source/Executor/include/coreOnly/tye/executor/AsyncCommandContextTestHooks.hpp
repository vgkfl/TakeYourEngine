#ifndef TYE_CORE_EXECUTOR_ASYNC_COMMAND_CONTEXT_TEST_HOOKS_HPP
#define TYE_CORE_EXECUTOR_ASYNC_COMMAND_CONTEXT_TEST_HOOKS_HPP

// Internal deterministic failure injection. This header is never installed.

namespace tye::async_command_context_test {

void SetExternalArmAcceptedHook(void (*hook)(void*) noexcept, void* context) noexcept;

void FailNextCompletionPayloadCopy() noexcept;
void FailNextCallbackLedgerReservation() noexcept;
void FailNextTriggerClaimLedgerPublish() noexcept;
void FailNextResultBorrowLedgerPublish() noexcept;
void FailNextLocalClaimLedgerPublish() noexcept;
void FailNextChildGroupLedgerPublish() noexcept;

}  // namespace tye::async_command_context_test

#endif  // TYE_CORE_EXECUTOR_ASYNC_COMMAND_CONTEXT_TEST_HOOKS_HPP
