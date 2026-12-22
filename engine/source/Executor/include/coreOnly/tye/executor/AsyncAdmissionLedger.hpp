#ifndef TYE_CORE_EXECUTOR_ASYNC_ADMISSION_LEDGER_HPP
#define TYE_CORE_EXECUTOR_ASYNC_ADMISSION_LEDGER_HPP

// Executor-owned accounting shared by every async runtime and WorkerArena.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include <Executor/include/coreOnly/tye/execution/AsyncRuntimeTypes.hpp>
#include <ModuleSdk/include/Support/tye/common/Result.hpp>

namespace tye {

namespace detail {
struct AsyncAdmissionLedgerState;
}

struct AsyncAdmissionUsageSnapshot final {
    ModuleGenerationOwner Owner;
    AsyncScopeIdentity Scope;
    std::uint64_t PlanFingerprint = 0;
    std::uint64_t WorkBudgetBytes = 0;
    std::uint64_t WorkBytes = 0;
    std::uint64_t ResultBudgetBytes = 0;
    std::uint64_t ResultBytes = 0;
    std::uint32_t MaxAdmittedTasks = 0;
    std::uint32_t ConcurrentTasks = 0;
    std::size_t ActiveReservations = 0;
    std::uint32_t MaxExecutingTasks = 0;
    std::uint32_t ReservedExecutionPermits = 0;
    std::size_t WaitingExecutionGroups = 0;
};

class AsyncAdmissionReservation final {
public:
    AsyncAdmissionReservation() noexcept = default;
    ~AsyncAdmissionReservation();

    AsyncAdmissionReservation(const AsyncAdmissionReservation&) = delete;
    AsyncAdmissionReservation& operator=(
        const AsyncAdmissionReservation&) = delete;
    AsyncAdmissionReservation(AsyncAdmissionReservation&& other) noexcept;
    AsyncAdmissionReservation& operator=(
        AsyncAdmissionReservation&& other) noexcept;

    [[nodiscard]] bool IsValid() const noexcept { return _state != nullptr; }
    void Reset() noexcept;

private:
    friend class AsyncAdmissionLedger;

    std::shared_ptr<detail::AsyncAdmissionLedgerState> _state;
    ModuleGenerationOwner _owner;
    AsyncScopeIdentity _scope;
    std::uint64_t _planFingerprint = 0;
    AsyncAdmissionResource _resource = AsyncAdmissionResource::WorkBytes;
    std::uint64_t _amount = 0;
};

class AsyncAdmissionLedger final {
public:
    // Host-only notification; implementations must not invoke module code.
    struct ExecutionWake {
        virtual ~ExecutionWake() = default;
        virtual void Ready() noexcept = 0;
    };
    explicit AsyncAdmissionLedger(std::size_t maximumGrants = 4096);

    Result<AsyncAdmissionReservation> Reserve(
        ModuleGenerationOwner owner,
        const AsyncRuntimeGrant& grant,
        AsyncAdmissionResource resource,
        std::uint64_t amount,
        AsyncAdmissionBackpressure* backpressure = nullptr,
        const std::shared_ptr<ExecutionWake>& executionWake = {}) noexcept;

    void CancelExecutionWait(ModuleGenerationOwner owner, const AsyncRuntimeGrant& grant,
                             const ExecutionWake* wake) noexcept;

    Result<void> ValidateNesting(
        ModuleGenerationOwner owner,
        const AsyncRuntimeGrant& grant,
        std::uint32_t parentDepth,
        AsyncAdmissionBackpressure* backpressure = nullptr) const noexcept;

    [[nodiscard]] std::vector<AsyncAdmissionUsageSnapshot> Snapshot() const;

private:
    std::shared_ptr<detail::AsyncAdmissionLedgerState> _state;
};

}  // namespace tye

#endif  // TYE_CORE_EXECUTOR_ASYNC_ADMISSION_LEDGER_HPP
