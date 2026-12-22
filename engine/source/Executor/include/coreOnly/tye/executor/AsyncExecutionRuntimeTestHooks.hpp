#ifndef TYE_CORE_EXECUTOR_ASYNC_EXECUTION_RUNTIME_TEST_HOOKS_HPP
#define TYE_CORE_EXECUTOR_ASYNC_EXECUTION_RUNTIME_TEST_HOOKS_HPP

// Internal deterministic failure injection. This header is never installed.

namespace tye { class AsyncProgressSignal; }
namespace tye::async_execution_runtime_test {

enum class ProgressWaitPhase { Lock, Wait };
// Default null, actual signal/phase only. Isolated Host facility probes.
using ProgressWaitHook = void (*)(const AsyncProgressSignal*, ProgressWaitPhase);
void SetProgressWaitHook(ProgressWaitHook hook) noexcept;

void FailNextQuiesceCommit() noexcept;
// Runs after Abort claims its phase and before participant cleanup/Idle.
void SetExecutionAbortClaimedHook(void (*hook)() noexcept) noexcept;

}  // namespace tye::async_execution_runtime_test

#endif  // TYE_CORE_EXECUTOR_ASYNC_EXECUTION_RUNTIME_TEST_HOOKS_HPP
