#ifndef TYE_CORE_COMMON_ASYNC_HOST_POLICY_HPP
#define TYE_CORE_COMMON_ASYNC_HOST_POLICY_HPP

// Process Host policy. These values are internal and versioned independently
// from private C++ record layouts.

#include <cstddef>
#include <cstdint>
#include <limits>

namespace tye {

inline constexpr std::uint64_t AsyncHostPolicyRevision = 6;
inline constexpr std::size_t AsyncHostWorkTokenBaseChargeBytes = 64;
inline constexpr std::size_t AsyncHostLocalStateBaseChargeBytes = 32;
inline constexpr std::size_t AsyncHostTaskGroupBaseChargeBytes = 64;
inline constexpr std::size_t AsyncHostTaskBaseChargeBytes = 32;
inline constexpr std::size_t AsyncHostSingleResultLimitBytes = 1u << 20u;

enum class AsyncHostWorkChargeKind : std::uint8_t {
    WorkToken,
    LocalState,
    TaskGroup,
    Task,
};

enum class AsyncHostCapabilityRoundTrip : std::uint8_t {
    WorkCompletion,
    LocalState,
    TaskGroup,
};

[[nodiscard]] constexpr std::size_t AsyncHostBaseChargeBytes(
    AsyncHostWorkChargeKind kind) noexcept {
    switch (kind) {
        case AsyncHostWorkChargeKind::WorkToken:
            return AsyncHostWorkTokenBaseChargeBytes;
        case AsyncHostWorkChargeKind::LocalState:
            return AsyncHostLocalStateBaseChargeBytes;
        case AsyncHostWorkChargeKind::TaskGroup:
            return AsyncHostTaskGroupBaseChargeBytes;
        case AsyncHostWorkChargeKind::Task:
            return AsyncHostTaskBaseChargeBytes;
    }
    return 0;
}

[[nodiscard]] constexpr bool TryComputeAsyncHostWorkCharge(
    AsyncHostWorkChargeKind kind,
    std::size_t declaredBytes,
    std::size_t& chargedBytes) noexcept {
    const auto base = AsyncHostBaseChargeBytes(kind);
    if (base == 0 ||
        declaredBytes > std::numeric_limits<std::size_t>::max() - base) {
        chargedBytes = 0;
        return false;
    }
    chargedBytes = base + declaredBytes;
    return true;
}

[[nodiscard]] constexpr std::size_t AsyncHostMinimumWorkBudgetBytes(
    AsyncHostCapabilityRoundTrip capability) noexcept {
    switch (capability) {
        case AsyncHostCapabilityRoundTrip::WorkCompletion:
            return AsyncHostWorkTokenBaseChargeBytes;
        case AsyncHostCapabilityRoundTrip::LocalState:
            return AsyncHostLocalStateBaseChargeBytes;
        case AsyncHostCapabilityRoundTrip::TaskGroup:
            return AsyncHostTaskGroupBaseChargeBytes +
                AsyncHostTaskBaseChargeBytes;
    }
    return 0;
}

static_assert(
    AsyncHostMinimumWorkBudgetBytes(
        AsyncHostCapabilityRoundTrip::TaskGroup) == 96);

}  // namespace tye

#endif  // TYE_CORE_COMMON_ASYNC_HOST_POLICY_HPP
