#ifndef TYE_CORE_EXECUTOR_ASYNC_TASK_GROUP_RUNTIME_TEST_HOOKS_HPP
#define TYE_CORE_EXECUTOR_ASYNC_TASK_GROUP_RUNTIME_TEST_HOOKS_HPP

// Internal deterministic failure injection. This header is never installed.
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>

namespace tye::async_task_group_runtime_test {

// Fixed passive counters, captured only by runtimes constructed on this thread.
// No authority or callback. Disabled runtimes do not read clocks or allocate.
enum class Cost : unsigned {
    DelegatedCalls, DelegatedSlots, DelegatedNs,
    CompleteCalls, CompleteSlots, CompleteNs,
    SettleCalls, SettleRounds, SettleSlots, SettleLocks, SettleNs,
    ParentCalls, ParentSlots, ParentNs,
    DispatchCalls, DispatchQueueNs, ClaimCalls, ClaimQueueNs,
    InvokeCalls, InvokeNs, EpilogueNs, JoinCalls, JoinWaitNs, ReadyToJoinNs,
    EnqueueNs, AfterEnqueueNs, DispatchBeforeReturn, DispatchEntryToLockNs,
    NativeAccessAllocations, NativeAccessReservedBytes, Count
};
struct CostObservation {
    std::array<std::atomic<std::uint64_t>, static_cast<unsigned>(Cost::Count)> Values{};
};
void ObserveNewRuntimes(std::shared_ptr<CostObservation>) noexcept;
// Cost reference only: one backend graph node, no Executor/Command adapter.
// oneTBB remains implemented solely inside the existing Executor boundary.
void RunCostControlInBackendGraph(void (*body)(void*), void* context);

void FailNextTaskRecordPublish() noexcept;
void FailNextTaskDispatcherPublish() noexcept;
void FailNextQuiesceCommit() noexcept;
void SetTaskDispatcherIdleHook(void (*hook)() noexcept) noexcept;
void SetTaskDispatcherRefundHook(void (*hook)() noexcept) noexcept;
// Original arena mutex acquisition only; no module callback or authority.
void SetMutexAcquireHook(void (*hook)(const void*)) noexcept;

}  // namespace tye::async_task_group_runtime_test

#endif  // TYE_CORE_EXECUTOR_ASYNC_TASK_GROUP_RUNTIME_TEST_HOOKS_HPP
