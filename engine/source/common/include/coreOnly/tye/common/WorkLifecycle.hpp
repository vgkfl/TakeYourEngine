#ifndef TYE_CORE_COMMON_WORK_LIFECYCLE_HPP
#define TYE_CORE_COMMON_WORK_LIFECYCLE_HPP

#include <atomic>
#include <cstdint>
#include <limits>

namespace tye {

enum class WorkOutcome : std::uint8_t { Pending, Succeeded, Failed, Cancelled };

// One rule, owned separately by each domain. Identity, admission policy, budgets,
// borrows and code pins remain with that owner. Moving requires exclusive owner
// access and no published pointer to this object (e.g. record-vector relocation).
class WorkLifecycle final {
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free,
                  "Epoch lifecycle return must not fall back to a mutex");
public:
    WorkLifecycle() noexcept = default;
    WorkLifecycle(const WorkLifecycle&) = delete;
    WorkLifecycle& operator=(const WorkLifecycle&) = delete;
    WorkLifecycle(WorkLifecycle&& other) noexcept : _state(other._state.load()) {}
    WorkLifecycle& operator=(WorkLifecycle&& other) noexcept {
        _state.store(other._state.load());
        return *this;
    }

    void RequestCancellation() noexcept { _state.fetch_or(CancelBit, std::memory_order_acq_rel); }
    [[nodiscard]] bool IsCancellationRequested() const noexcept {
        return (_state.load(std::memory_order_acquire) & CancelBit) != 0;
    }
    // Owner must hold the code pin before admitting an executor. Cancellation,
    // final result and admission share one linearization point.
    [[nodiscard]] bool TryBeginExecution() noexcept {
        auto state = _state.load(std::memory_order_acquire);
        for (;;) {
            if ((state & (CancelBit | OutcomeMask)) != 0 ||
                state > std::numeric_limits<std::uint64_t>::max() - ExecutorUnit) return false;
            if (_state.compare_exchange_weak(state, state + ExecutorUnit,
                    std::memory_order_acq_rel)) return true;
        }
    }
    // INTERNAL trusted-owner operation, never an external self-report. Caller
    // supplies the proof: callback returned to Host, or verified join/fence/drain.
    [[nodiscard]] bool ConfirmExecutionExited() noexcept {
        auto state = _state.load(std::memory_order_acquire);
        for (;;) {
            if (state < ExecutorUnit) return false;
            if (_state.compare_exchange_weak(state, state - ExecutorUnit,
                    std::memory_order_acq_rel)) return true;
        }
    }
    [[nodiscard]] bool TryFinish(WorkOutcome outcome) noexcept {
        // Only the defined terminal values belong to the packed outcome bits.
        // An unknown enum representation must not spill into executor count.
        if (outcome != WorkOutcome::Succeeded && outcome != WorkOutcome::Failed &&
            outcome != WorkOutcome::Cancelled) return false;
        auto state = _state.load(std::memory_order_acquire);
        for (;;) {
            if ((state & OutcomeMask) != 0) return false;
            const auto resolved = (state & CancelBit) != 0 ? WorkOutcome::Cancelled : outcome;
            auto desired = state | (static_cast<std::uint64_t>(resolved) << 1);
            if (resolved == WorkOutcome::Cancelled) desired |= CancelBit;
            if (_state.compare_exchange_weak(state, desired, std::memory_order_acq_rel)) return true;
        }
    }
    [[nodiscard]] WorkOutcome Outcome() const noexcept {
        return static_cast<WorkOutcome>((_state.load(std::memory_order_acquire) & OutcomeMask) >> 1);
    }
    [[nodiscard]] std::uint64_t ActiveExecutors() const noexcept {
        return _state.load(std::memory_order_acquire) / ExecutorUnit;
    }
    // This only closes the execution/result axes, not outstanding borrows or pins.
    [[nodiscard]] bool IsExecutionSettled() const noexcept {
        const auto state = _state.load(std::memory_order_acquire);
        return (state & OutcomeMask) != 0 && state < ExecutorUnit;
    }
private:
    static constexpr std::uint64_t CancelBit = 1;
    static constexpr std::uint64_t OutcomeMask = 6;
    static constexpr std::uint64_t ExecutorUnit = 8;
    std::atomic<std::uint64_t> _state{0};
};

} // namespace tye
#endif
