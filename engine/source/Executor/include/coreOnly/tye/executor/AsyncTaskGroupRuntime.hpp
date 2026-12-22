#ifndef TYE_CORE_EXECUTOR_ASYNC_TASK_GROUP_RUNTIME_HPP
#define TYE_CORE_EXECUTOR_ASYNC_TASK_GROUP_RUNTIME_HPP

// Host-owned CPU structured concurrency. This header is never installed for
// runtime modules.

#include <memory>

#include <Executor/include/coreOnly/tye/execution/AsyncTaskGroupTypes.hpp>
#include <ModuleSdk/include/Support/tye/common/Result.hpp>

namespace tye {
namespace identity_test { struct Access; }
namespace detail { class AsyncCommandInvocationScope; }

class AsyncAdmissionLedger;

class AsyncTaskGroupRuntime final {
public:
    explicit AsyncTaskGroupRuntime(
        std::uint64_t provider,
        AsyncTaskGroupRuntimeConfig config = {},
        std::shared_ptr<AsyncAdmissionLedger> admission = {});
    ~AsyncTaskGroupRuntime();

    AsyncTaskGroupRuntime(const AsyncTaskGroupRuntime&) = delete;
    AsyncTaskGroupRuntime& operator=(const AsyncTaskGroupRuntime&) = delete;
    AsyncTaskGroupRuntime(AsyncTaskGroupRuntime&&) = delete;
    AsyncTaskGroupRuntime& operator=(AsyncTaskGroupRuntime&&) = delete;

    Result<AsyncTaskGroupHandle> BeginTaskGroup(
        AsyncTaskGroupRequest request);
    Result<AsyncTaskHandle> Submit(
        AsyncTaskGroupHandle group,
        AsyncTaskRequest request);
    Result<void> Cancel(
        AsyncTaskGroupHandle group,
        AsyncCancelReason reason = AsyncCancelReason::Explicit) noexcept;
    Result<void> Join(
        AsyncTaskGroupHandle group,
        std::uint64_t maxWaitNanoseconds = 0);
    Result<void> JoinFromTask(const AsyncTaskContext&, AsyncTaskGroupHandle,
        std::uint64_t maxWaitNanoseconds);
    [[nodiscard]] std::size_t GroupCapacity() const noexcept;
    Result<void> ReleaseTaskGroup(AsyncTaskGroupHandle group) noexcept;
    Result<AsyncTaskPayloadReclaim> ReclaimPayload(
        AsyncTaskHandle task, AsyncTaskSubmitter submitter) noexcept;
    Result<HostNativeBatchView> BorrowNative(const AsyncTaskContext&, const std::shared_ptr<const void>&,
        std::uint64_t offset, std::uint64_t bytes, CommandAccessMode);
    Result<void> ReleaseNative(const AsyncTaskContext&, HostNativeBorrowToken);
    Result<TyeAbiResourceViewV1> BorrowView(const AsyncTaskContext&, const std::shared_ptr<const void>&);
    Result<TyeAbiResourceViewV1> QueryView(const AsyncTaskContext&, TyeAbiResourceViewTokenV1);
    Result<TyeResourceBorrowViewV1> QueryResource(const AsyncTaskContext&, HostNativeBorrowToken);
    bool HasTaskAccess(const AsyncTaskContext&, bool resourceNativeOnly) const;
    Result<void> ReleaseView(const AsyncTaskContext&, TyeAbiResourceViewTokenV1);
    bool HasNativeDelegation(const std::shared_ptr<HostNativeClaimOwner>&,
        AsyncTaskSubmitter, const HostNativeGrantUse&) const;
    static bool HasActiveTaskInvocation() noexcept;
    static bool IsCurrentTaskInvocation(const AsyncTaskContext&) noexcept;
    bool CurrentTaskOwnsGroup(const AsyncTaskContext&, AsyncTaskGroupHandle) const;
    Result<HostResolvedGrant> ResolveGrant(const AsyncTaskContext&, TyeAbiOpaqueHandle) const;
    std::uint64_t CurrentTaskFeatures(const AsyncTaskContext&) const;
    std::shared_ptr<const HostContractSelection> CurrentTaskSelection(const AsyncTaskContext&) const;
    Result<AsyncQuiesceToken> PrepareQuiesce(
        ModuleGenerationOwner owner = {},
        AsyncWorldIdentity world = {},
        AsyncCancelReason reason = AsyncCancelReason::Quiesce) noexcept;
    Result<AsyncQuiesceReport> CommitQuiesce(
        AsyncQuiesceToken token) noexcept;
    Result<void> AbortQuiesce(AsyncQuiesceToken token) noexcept;
    Result<AsyncQuiesceReport> BeginQuiesce(
        ModuleGenerationOwner owner = {},
        AsyncWorldIdentity world = {},
        AsyncCancelReason reason = AsyncCancelReason::Quiesce) noexcept;

    AsyncRetirementPumpReport PumpRetirement(
        ModuleGenerationOwner owner = {},
        AsyncWorldIdentity world = {},
        std::size_t maximum = static_cast<std::size_t>(-1),
        std::uint64_t executionSet = 0,
        std::uint64_t planGeneration = 0,
        std::uint64_t partition = 0) noexcept;

    Result<AsyncTaskGroupSnapshot> Query(
        AsyncTaskGroupHandle group) const;
    [[nodiscard]] bool HasRetirementBlocker(
        ModuleGenerationOwner owner,
        AsyncWorldIdentity world = {},
        std::uint64_t executionSet = 0,
        std::uint64_t planGeneration = 0,
        std::uint64_t partition = 0) const noexcept;
    [[nodiscard]] AsyncTaskGroupRuntimeSnapshot Snapshot() const;
    [[nodiscard]] static AsyncRetainedArenaRegistrySnapshot
    RetainedArenaRegistrySnapshot() noexcept;
    static Result<void> ConfigureRetainedArenaHostPolicy(
        AsyncRetainedArenaHostPolicy policy) noexcept;
    static void PumpRetainedArenaRegistry() noexcept;
    static Result<void> ShutdownHostLifecycle() noexcept;
    static Result<void> ShutdownRetainedHostLifecycle() noexcept;

private:
    struct SharedState;
    // Stack-only invocation view of the original shared state. It never owns
    // runtime shutdown/retirement; the executing dispatcher already pins State.
    struct InvocationViewTag {};
    AsyncTaskGroupRuntime(std::shared_ptr<SharedState>, InvocationViewTag);
    Result<HostNativeBatchView> BorrowAccess(const AsyncTaskContext&, const std::shared_ptr<const void>&,
        std::uint64_t, std::uint64_t, CommandAccessMode, TyeAbiResourceViewV1*);
    Result<void> ReleaseAccess(const AsyncTaskContext&, HostNativeBorrowToken, HostAccessGuardToken, bool);
    friend struct identity_test::Access;
    friend class ExternalWorkSource;
    friend class AsyncCommandContext;
    friend class detail::AsyncCommandInvocationScope;
    enum class ReleaseDisposition { NotTransferred, Retired, DeferredPayload };
    Result<void> ReleaseTaskGroupImpl(AsyncTaskGroupHandle, ReleaseDisposition*) noexcept;
    Result<void> JoinFromCommand(AsyncTaskGroupHandle, std::uint64_t wait,
        std::uint64_t invocation, ExecutionAffinity affinity,
        EffectiveInvocationPlacement placement = EffectiveInvocationPlacement::LegacyAffinity);
    [[nodiscard]] bool HasCompletedJoin(AsyncTaskGroupHandle) const noexcept;
    Result<void> JoinImpl(AsyncTaskGroupHandle, std::uint64_t wait,
        std::uint64_t commandInvocation, ExecutionAffinity affinity,
        EffectiveInvocationPlacement placement = EffectiveInvocationPlacement::LegacyAffinity,
        bool explicitJoin = false);
    Result<AsyncTaskGroupHandle> BeginTaskGroupImpl(AsyncTaskGroupRequest request, bool retirementCallback);
    Result<bool> ReleaseRetirementCallbacks(AsyncTaskGroupHandle group) noexcept;
    std::shared_ptr<SharedState> _state;
    bool _invocationView = false;
};

}  // namespace tye

#endif  // TYE_CORE_EXECUTOR_ASYNC_TASK_GROUP_RUNTIME_HPP
