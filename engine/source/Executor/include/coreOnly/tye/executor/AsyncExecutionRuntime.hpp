#ifndef TYE_CORE_EXECUTOR_ASYNC_EXECUTION_RUNTIME_HPP
#define TYE_CORE_EXECUTOR_ASYNC_EXECUTION_RUNTIME_HPP

// Internal host-only asynchronous execution state. This header is never
// installed for runtime modules.

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <span>

#include <Executor/include/coreOnly/tye/execution/AsyncRuntimeTypes.hpp>
#include <ModuleSdk/include/Support/tye/common/Result.hpp>

namespace tye {
namespace identity_test { struct Access; }

class AsyncAdmissionLedger;
class WorkLifecycle;
class AsyncTaskGroupRuntime;
class ExecutionTraceSession;

class AsyncProgressSignal final {
public:
    [[nodiscard]] std::uint64_t Revision() const noexcept {
        return _revision.load(std::memory_order_acquire);
    }

    void Notify() noexcept {
        _revision.fetch_add(1, std::memory_order_release);
        _condition.notify_all();
    }

    void WaitFor(
        std::uint64_t observed,
        std::chrono::nanoseconds maximum) noexcept;

private:
    std::atomic<std::uint64_t> _revision{1};
    std::mutex _mutex;
    std::condition_variable _condition;
};

class AsyncResultBorrow final {
public:
    AsyncResultBorrow() noexcept = default;
    ~AsyncResultBorrow() = default;

    AsyncResultBorrow(const AsyncResultBorrow&) = delete;
    AsyncResultBorrow& operator=(const AsyncResultBorrow&) = delete;
    AsyncResultBorrow(AsyncResultBorrow&&) noexcept = default;
    AsyncResultBorrow& operator=(AsyncResultBorrow&&) noexcept = default;

    [[nodiscard]] explicit operator bool() const noexcept {
        return static_cast<bool>(_release);
    }
    [[nodiscard]] TypeId Type() const noexcept { return _type; }
    [[nodiscard]] std::uint32_t Version() const noexcept { return _version; }
    [[nodiscard]] std::uint64_t Sequence() const noexcept { return _sequence; }
    [[nodiscard]] AsyncResultHandle Handle() const noexcept { return _handle; }
    [[nodiscard]] std::span<const std::byte> Bytes() const noexcept {
        return _bytes == nullptr
                   ? std::span<const std::byte>{}
                   : std::span<const std::byte>{*_bytes};
    }

private:
    friend class AsyncExecutionRuntime;

    TypeId _type = 0;
    std::uint32_t _version = 0;
    std::uint64_t _sequence = 0;
    AsyncResultHandle _handle;
    std::shared_ptr<const std::vector<std::byte>> _bytes;
    std::shared_ptr<const void> _release;
};

class AsyncCompletionReservation final {
public:
    AsyncCompletionReservation() noexcept = default;
    AsyncCompletionReservation(const AsyncCompletionReservation&) = delete;
    AsyncCompletionReservation& operator=(
        const AsyncCompletionReservation&) = delete;
    AsyncCompletionReservation(AsyncCompletionReservation&&) noexcept = default;
    AsyncCompletionReservation& operator=(
        AsyncCompletionReservation&&) noexcept = default;

    [[nodiscard]] bool IsValid() const noexcept {
        return _provider != 0 && _reservation != 0 && _work.IsValid() &&
               _sequence != 0;
    }

private:
    friend class AsyncExecutionRuntime;

    std::uint64_t _provider = 0;
    std::uint64_t _reservation = 0;
    AsyncWorkToken _work;
    std::uint64_t _sequence = 0;
    TypeId _type = 0;
    std::uint32_t _version = 0;
    std::size_t _bytes = 0;
    bool _failed = false;
    bool _resultReserved = false;
};

class AsyncExecutionRuntime final {
public:
    void SetExecutionTrace(std::shared_ptr<ExecutionTraceSession> trace, std::uint64_t graph) noexcept;
    explicit AsyncExecutionRuntime(
        std::uint64_t provider,
        AsyncRuntimeConfig config = {},
        std::shared_ptr<AsyncProgressSignal> progressSignal = {},
        std::shared_ptr<AsyncAdmissionLedger> admission = {});
    ~AsyncExecutionRuntime();

    AsyncExecutionRuntime(const AsyncExecutionRuntime&) = delete;
    AsyncExecutionRuntime& operator=(const AsyncExecutionRuntime&) = delete;
    AsyncExecutionRuntime(AsyncExecutionRuntime&&) = delete;
    AsyncExecutionRuntime& operator=(AsyncExecutionRuntime&&) = delete;

    [[nodiscard]] std::uint64_t Provider() const noexcept;

    Result<AsyncTriggerBindingHandle> RegisterTriggerBinding(
        AsyncTriggerBindingSpec binding);
    Result<AsyncLocalStateHandle> BindLocalState(
        AsyncLocalStateBinding binding);

    Result<AsyncWorkToken> BeginWork(AsyncWorkRequest request);
    Result<void> StartWork(AsyncWorkToken token);
    const WorkLifecycle* ExternalCancellationContext(AsyncWorkToken token, std::uint64_t sequence) const noexcept;
    Result<void> RequestExternalExit(AsyncWorkToken token, std::uint64_t sequence);
    Result<AsyncArmResult> ArmTrigger(
        AsyncTriggerBindingHandle binding,
        AsyncArmRequest request,
        AsyncTaskGroupRuntime* sourceArena = nullptr);
    Result<AsyncCompletionReservation> ReserveCompletion(
        AsyncWorkToken token,
        std::uint64_t sequence,
        TypeId type,
        std::uint32_t version,
        std::size_t bytes,
        bool failed = false);
    Result<void> CommitCompletion(
        AsyncCompletionReservation reservation,
        AsyncResultPayload result = {});
    Result<void> AbortCompletion(
        AsyncCompletionReservation reservation) noexcept;
    Result<void> SignalCompletion(
        AsyncWorkToken token,
        std::uint64_t sequence,
        AsyncResultPayload result = {});
    Result<void> SignalFailure(
        AsyncWorkToken token,
        std::uint64_t sequence);
    Result<void> CancelWork(
        AsyncWorkToken token,
        AsyncCancelReason reason = AsyncCancelReason::Explicit);
    AsyncCompletionDrainReport DrainCompletions(
        std::size_t maximum = static_cast<std::size_t>(-1)) noexcept;
    Result<AsyncProgressReport> InspectProgress(std::uint64_t currentEpoch);

    Result<AsyncWorkSnapshot> QueryWork(AsyncWorkToken token) const;
    Result<AsyncTriggerSnapshot> QueryTrigger(
        AsyncTriggerBindingHandle binding, ExecutionNodeId selectedTarget = {}) const;
    Result<AsyncTriggerOutcome> ConsumeTrigger(
        AsyncTriggerBindingHandle binding,
        ExecutionNodeId target,
        std::uint64_t sequence);
    Result<std::pair<AsyncTriggerClaim, AsyncTriggerOutcome>> ClaimTrigger(
        AsyncTriggerBindingHandle binding,
        ExecutionNodeId target,
        std::uint64_t sequence);
    Result<void> CommitTrigger(AsyncTriggerClaim claim) noexcept;
    Result<void> AbortTrigger(AsyncTriggerClaim claim) noexcept;
    Result<void> DismissTrigger(
        AsyncTriggerBindingHandle binding,
        ExecutionNodeId target,
        std::uint64_t sequence) noexcept;
    Result<AsyncResultBorrow> BorrowResult(
        AsyncResultHandle handle,
        ModuleGenerationOwner owner,
        AsyncWorldIdentity world,
        TypeId type,
        std::uint32_t version);
    Result<void> ReapWork(AsyncWorkToken token);
    Result<void> ReleaseTriggerBinding(
        AsyncTriggerBindingHandle binding) noexcept;

    Result<AsyncLocalStateSnapshot> ObserveLocalState(
        AsyncLocalStateHandle handle,
        ModuleGenerationOwner owner,
        AsyncWorldIdentity world,
        LogicalCommandId command) const;
    Result<AsyncLocalStateClaim> ClaimLocalState(
        AsyncLocalStateHandle handle,
        ModuleGenerationOwner owner,
        AsyncWorldIdentity world,
        LogicalCommandId command,
        std::uint64_t expectedRevision);
    Result<void> CommitLocalState(
        AsyncLocalStateClaim claim,
        std::uint64_t value);
    Result<void> CancelLocalStateClaim(AsyncLocalStateClaim claim) noexcept;
    Result<void> ReleaseLocalState(AsyncLocalStateHandle handle) noexcept;

    Result<AsyncQuiesceToken> PrepareQuiesce(
        ModuleGenerationOwner owner = {},
        AsyncWorldIdentity world = {},
        AsyncCancelReason reason = AsyncCancelReason::Quiesce);
    Result<AsyncQuiesceReport> CommitQuiesce(AsyncQuiesceToken token) noexcept;
    Result<void> AbortQuiesce(AsyncQuiesceToken token) noexcept;

    Result<AsyncQuiesceReport> BeginQuiesce(
        ModuleGenerationOwner owner = {},
        AsyncWorldIdentity world = {},
        AsyncCancelReason reason = AsyncCancelReason::Quiesce);

    AsyncRetirementPumpReport PumpRetirement(
        ModuleGenerationOwner owner = {},
        AsyncWorldIdentity world = {},
        std::size_t maximum = static_cast<std::size_t>(-1),
        bool force = true,
        std::uint64_t executionSet = 0,
        std::uint64_t planGeneration = 0,
        std::uint64_t partition = 0) noexcept;

    [[nodiscard]] bool HasRetirementBlocker(
        ModuleGenerationOwner owner,
        AsyncWorldIdentity world = {},
        std::uint64_t executionSet = 0,
        std::uint64_t planGeneration = 0,
        std::uint64_t partition = 0) const noexcept;
    [[nodiscard]] AsyncRuntimeSnapshot Snapshot() const;

private:
    friend struct identity_test::Access;
    struct SharedState;
    void PollExternalSources() noexcept;
    std::shared_ptr<SharedState> _state;
};

// The preparation owns exactly one existing reservation until Commit returns.
// It is stack-bound to a live runtime; it creates no registry or extra budget.
class AsyncCompletionPreparation final {
public:
    AsyncCompletionPreparation(AsyncExecutionRuntime& runtime,
                               AsyncCompletionReservation reservation) noexcept
        : _runtime(runtime), _reservation(std::move(reservation)) {}
    ~AsyncCompletionPreparation() {
        if (_pending) static_cast<void>(_runtime.AbortCompletion(std::move(_reservation)));
    }
    AsyncCompletionPreparation(const AsyncCompletionPreparation&) = delete;
    AsyncCompletionPreparation& operator=(const AsyncCompletionPreparation&) = delete;
    Result<void> Commit(AsyncResultPayload payload = {}) {
        auto result = _runtime.CommitCompletion(std::move(_reservation), std::move(payload));
        _pending = false;
        return result;
    }
private:
    AsyncExecutionRuntime& _runtime;
    AsyncCompletionReservation _reservation;
    bool _pending = true;
};

}  // namespace tye

#endif  // TYE_CORE_EXECUTOR_ASYNC_EXECUTION_RUNTIME_HPP
