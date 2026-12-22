#ifndef TYE_CORE_EXECUTION_EXECUTION_PLAN_HPP
#define TYE_CORE_EXECUTION_EXECUTION_PLAN_HPP

// Neutral internal contract shared by Scheduler and Executor. This header is
// never installed for runtime modules.

#include <cstdint>
#include <memory>
#include <vector>

#include <Executor/include/coreOnly/tye/execution/RuntimePlan.hpp>

namespace tye {

enum class ExecutionMode : std::uint8_t { Parallel, StrictStable };
inline constexpr std::uint64_t StrictOrderVersion = 1;
inline constexpr std::uint64_t StrictFingerprintSeed = 14695981039346656037ull;
inline void AppendStrictFingerprint(std::uint64_t& hash, std::uint64_t value) noexcept {
    for (unsigned shift = 0; shift < 64; shift += 8) {
        hash = (hash ^ ((value >> shift) & 0xffu)) * 1099511628211ull;
    }
}
[[nodiscard]] constexpr bool IsValidExecutionMode(ExecutionMode mode) noexcept {
    return mode == ExecutionMode::Parallel || mode == ExecutionMode::StrictStable;
}
[[nodiscard]] constexpr const char* ExecutionModeName(ExecutionMode mode) noexcept {
    return mode == ExecutionMode::StrictStable ? "strictStable" :
        mode == ExecutionMode::Parallel ? "parallel" : "invalid";
}

struct ExecutionPartitionId final {
    std::uint64_t Value = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Value != 0;
    }

    friend constexpr bool operator==(
        const ExecutionPartitionId&,
        const ExecutionPartitionId&) = default;
};

struct ExecutionPartitionFingerprint final {
    std::uint64_t Value = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Value != 0;
    }

    friend constexpr bool operator==(
        const ExecutionPartitionFingerprint&,
        const ExecutionPartitionFingerprint&) = default;
};

struct ExecutionPartitionPlan final {
    ExecutionPartitionId Id;
    ExecutionPartitionFingerprint Fingerprint;
    std::vector<std::shared_ptr<const RuntimePlanUnit>> Units;
    CommandPackage<SchedulerCommand> Commands;
    std::vector<AsyncTriggerBindingSpec> AsyncTriggers;
    AmbiguousAccessPolicy AccessPolicy = AmbiguousAccessPolicy::Reject;
    bool DetailedConflictDiagnostics = false;
    ExecutionMode Mode = ExecutionMode::Parallel;

    [[nodiscard]] bool Contains(PlanUnitId unit) const noexcept;
};

}  // namespace tye

#endif  // TYE_CORE_EXECUTION_EXECUTION_PLAN_HPP
