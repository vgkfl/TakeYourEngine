#ifndef TYE_CORE_EXECUTOR_ASYNC_COMMAND_CONTEXT_HPP
#define TYE_CORE_EXECUTOR_ASYNC_COMMAND_CONTEXT_HPP

// Internal command admission bridge. This header is never installed for
// runtime modules and does not alter CommandRunContext's public layout.

#include <memory>
#include <span>
#include <vector>

#include <Executor/include/coreOnly/tye/executor/AsyncExecutionRuntime.hpp>
#include <Executor/include/coreOnly/tye/executor/AsyncTaskGroupRuntime.hpp>
#include <Executor/include/coreOnly/tye/execution/CommandAccessGrantSet.hpp>
#include <Executor/include/coreOnly/tye/execution/AsyncCAbiHostBridge.hpp>
#include <Scheduler/include/Interface/tye/system/CommandContext.hpp>

namespace tye {
class HostCommandPlacementGrant;

struct AsyncCommandProducerBinding final {
    TypeId Trigger = 0;
    AsyncTriggerBindingHandle Binding;
    ModuleGenerationOwner Owner;
    AsyncWorldIdentity World;
    std::shared_ptr<const void> CodeLifetime;
};

struct AsyncCommandTargetBinding final {
    TypeId Trigger = 0;
    AsyncTriggerBindingHandle Binding;
    ExecutionNodeId Target;
    AsyncTargetActivationPolicy Activation =
        AsyncTargetActivationPolicy::RequireSuccess;
    AsyncTriggerSnapshot SelectedOccurrence;
    bool OccurrenceConsumed = false;
};

struct AsyncCommandInvocationBinding final {
    std::shared_ptr<AsyncExecutionRuntime> Runtime;
    AsyncTaskGroupRuntime* WorkerArena = nullptr;
    ExecutionNodeId Node;
    ModuleGenerationOwner Owner;
    AsyncWorldIdentity World;
    std::uint64_t ExecutionSet = 0;
    std::uint64_t PlanGeneration = 0;
    std::uint64_t Partition = 0;
    std::uint64_t Epoch = 0;
    std::uint64_t GrantedFeatures = 0;
    AsyncRuntimeGrant Grant;
    ExecutionAffinity Affinity = ExecutionAffinity::AnyWorker;
    std::shared_ptr<const void> CodeLifetime;
    std::vector<AsyncAccessPartition> ParentAccess;
    std::vector<AsyncCommandProducerBinding> Producers;
    std::vector<AsyncCommandTargetBinding> Targets;
    HostNativeCommandInvocation* NativeAccess = nullptr;
    EffectiveInvocationPlacement Placement = EffectiveInvocationPlacement::LegacyAffinity;
};

class AsyncCompletionAdapter final {
public:
    AsyncCompletionAdapter() noexcept = default;
    AsyncCompletionAdapter(AsyncCompletionAdapter&&) noexcept = default;
    AsyncCompletionAdapter& operator=(AsyncCompletionAdapter&&) noexcept = default;
    AsyncCompletionAdapter(const AsyncCompletionAdapter&) = delete;
    AsyncCompletionAdapter& operator=(const AsyncCompletionAdapter&) = delete;

    [[nodiscard]] bool IsValid() const noexcept { return _runtime != nullptr; }
    Result<void> Signal(AsyncResultPayload result = {});
    Result<void> Fail();

private:
    friend class AsyncCommandContext;
    std::shared_ptr<AsyncExecutionRuntime> _runtime;
    AsyncArmResult _arm;
};

struct AsyncCommandTargetOutcome final {
    AsyncTerminalState Terminal = AsyncTerminalState::None;
    std::uint64_t Sequence = 0;
    TypeId Type = 0;
    std::uint32_t Version = 0;
    std::span<const std::byte> Bytes;
};

namespace detail {

// Uses the existing invocation owners; does not create a second callback identity.
bool HasActiveExecutorInvocation() noexcept;

AsyncTaskOutcome InvokeStructuredTaskC(AsyncTaskGroupRuntime&, const AsyncTaskContext&,
    void*, std::uint32_t (TYE_ABI_CALL *)(const TyeTaskInvocationV2*)) noexcept;

class AsyncCommandInvocationScope final {
public:
    AsyncCommandInvocationScope(
        CommandRunContext& context,
        AsyncCommandInvocationBinding binding);
    ~AsyncCommandInvocationScope();

    AsyncCommandInvocationScope(const AsyncCommandInvocationScope&) = delete;
    AsyncCommandInvocationScope& operator=(
        const AsyncCommandInvocationScope&) = delete;

    Result<void> Finish() noexcept;
    Result<void> ClaimNativeAccess();
    void BeginCallback(const HostCommandPlacementGrant*) noexcept;
    void EndCallback() noexcept;
    struct CallbackScope {
        AsyncCommandInvocationScope& Owner;
        CallbackScope(AsyncCommandInvocationScope& owner, const HostCommandPlacementGrant* placement) noexcept : Owner(owner) { Owner.BeginCallback(placement); }
        ~CallbackScope() { Owner.EndCallback(); }
        CallbackScope(const CallbackScope&) = delete;
        CallbackScope& operator=(const CallbackScope&) = delete;
    };

private:
    struct State;
    std::unique_ptr<State> _state;
};

}  // namespace detail

class AsyncCommandContext final {
public:
    static Result<HostNativeBatchView> BorrowNative(CommandRunContext&,
        const std::shared_ptr<const void>& grant, std::uint64_t offset, std::uint64_t bytes, CommandAccessMode);
    static Result<void> ReleaseNative(CommandRunContext&, HostNativeBorrowToken);
    static Result<TyeAbiResourceViewV1> BorrowView(CommandRunContext&, const std::shared_ptr<const void>& grant);
    static Result<TyeAbiResourceViewV1> QueryView(CommandRunContext&, TyeAbiResourceViewTokenV1);
    static Result<void> ReleaseView(CommandRunContext&, TyeAbiResourceViewTokenV1);
    static Result<AsyncTaskGroupHandle> BeginNativeTaskGroup(CommandRunContext&,
        std::vector<HostNativeGrantUse>, std::size_t budgetBytes = 0);
    static Result<AsyncTaskPayloadReclaim> ReclaimNativePayload(CommandRunContext&, AsyncTaskHandle);
    static Result<AsyncArmResult> Arm(
        CommandRunContext& context,
        TypeId trigger,
        AsyncWorkKind kind = AsyncWorkKind::ExternalCompletion,
        std::size_t budgetBytes = 0,
        bool drainBeforeCommit = false,
        const TyeWorkSourceV1* externalSource = nullptr);

    static Result<AsyncCompletionAdapter> ArmExternal(
        CommandRunContext& context,
        TypeId trigger,
        std::size_t budgetBytes = 0,
        bool drainBeforeCommit = false);

    static Result<void> Complete(
        CommandRunContext& context,
        AsyncArmResult arm,
        AsyncResultPayload result = {});

    static Result<void> Fail(
        CommandRunContext& context,
        AsyncArmResult arm);

    static Result<AsyncCommandTargetOutcome> AcceptTarget(
        CommandRunContext& context,
        TypeId resultType = 0,
        std::uint32_t resultVersion = 0);

    static Result<AsyncTaskGroupHandle> BeginTaskGroup(
        CommandRunContext& context,
        std::vector<AsyncAccessPartition> parentAccess = {},
        std::size_t budgetBytes = 0,
        AsyncWorkToken parentWork = {},
        AsyncTaskGroupHandle parentGroup = {});

    static Result<AsyncTaskHandle> Submit(
        CommandRunContext& context,
        AsyncTaskGroupHandle group,
        AsyncTaskRequest request);

    static Result<void> Join(
        CommandRunContext& context,
        AsyncTaskGroupHandle group,
        std::uint64_t maxWaitNanoseconds = 0);
};

}  // namespace tye

#endif  // TYE_CORE_EXECUTOR_ASYNC_COMMAND_CONTEXT_HPP
