#ifndef TYE_CORE_EXECUTOR_ASYNC_C_ABI_VALIDATION_HPP
#define TYE_CORE_EXECUTOR_ASYNC_C_ABI_VALIDATION_HPP

// Internal fail-closed policy for records entering the ABI 13 async bridge.
// This header is coreOnly and is never installed for runtime modules.

#include <cstddef>
#include <cstdint>
#include <vector>

#include <Executor/include/coreOnly/tye/executor/AsyncCommandContext.hpp>
#include <ModuleManager/include/Interface/tye/module/RuntimeModuleCApi.h>

namespace tye::detail {

struct ValidatedCAbiWorkRequest final {
    AsyncWorkKind Kind = AsyncWorkKind::ExternalCompletion;
    std::size_t BudgetBytes = 0;
    bool DrainBeforeCommit = false;
};

struct ValidatedCAbiTaskGroupRequest final {
    std::vector<AsyncAccessPartition> ParentAccess;
    std::size_t BudgetBytes = 0;
};

struct ValidatedCAbiTaskRequest final {
    std::vector<AsyncAccessPartition> Access;
    std::size_t BudgetBytes = 0;
    bool RequiresSchedulerThread = false;
};

class AsyncCAbiValidator final {
public:
    template <typename T>
    [[nodiscard]] static bool OutputRecord(const T* value) noexcept {
        return value != nullptr && value->StructSize >= sizeof(T);
    }

    [[nodiscard]] static Result<void> Execution(
        const AsyncCommandInvocationBinding& binding,
        const TyeAbiExecutionIdentity& execution) noexcept;
    [[nodiscard]] static Result<ValidatedCAbiWorkRequest> WorkRequest(
        const TyeAbiAsyncWorkRequest* request) noexcept;
    [[nodiscard]] static Result<std::size_t> LocalStateRequest(
        const AsyncCommandInvocationBinding& binding,
        const TyeAbiAsyncLocalStateRequest* request) noexcept;
    [[nodiscard]] static Result<AsyncAccessPartition> AccessPartition(
        const TyeAbiAsyncAccessPartition& partition) noexcept;
    [[nodiscard]] static Result<std::vector<AsyncAccessPartition>> AccessTable(
        const TyeAbiAsyncAccessPartition* partitions,
        std::uint32_t count) noexcept;
    [[nodiscard]] static Result<ValidatedCAbiTaskGroupRequest> TaskGroupRequest(
        const AsyncCommandInvocationBinding& binding,
        const TyeAbiAsyncTaskGroupRequest* request) noexcept;
    [[nodiscard]] static Result<ValidatedCAbiTaskRequest> TaskRequest(
        const TyeAbiAsyncTaskRequest* request) noexcept;
    [[nodiscard]] static Result<AsyncTriggerClaim> TriggerClaim(
        const TyeAbiAsyncTriggerClaim& claim) noexcept;
    [[nodiscard]] static Result<AsyncCancelReason> CancelReason(
        std::uint32_t reason) noexcept;
    [[nodiscard]] static Result<void> ResultBorrow(
        const AsyncCommandInvocationBinding& binding,
        TyeAbiOpaqueHandle result,
        const TyeAbiExecutionIdentity* execution,
        const TyeAbiAsyncResultView* output) noexcept;

    [[nodiscard]] static bool IsNull(TyeAbiOpaqueHandle handle) noexcept;
    [[nodiscard]] static bool IsValid(TyeAbiOpaqueHandle handle) noexcept;

private:
    [[nodiscard]] static Result<std::size_t> Budget(
        std::uint64_t bytes) noexcept;
};

}  // namespace tye::detail

#endif  // TYE_CORE_EXECUTOR_ASYNC_C_ABI_VALIDATION_HPP
