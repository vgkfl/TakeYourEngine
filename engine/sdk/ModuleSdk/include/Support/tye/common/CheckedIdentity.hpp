#ifndef TYE_MODULE_SDK_COMMON_CHECKED_IDENTITY_HPP
#define TYE_MODULE_SDK_COMMON_CHECKED_IDENTITY_HPP

#include <concepts>
#include <atomic>
#include <limits>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace tye {
// Revisions describe different states; wrapping or reusing MAX would make a
// stale state current again. Fallible owners check before changing state.
inline constexpr bool CanAddRevision(std::uint64_t value, std::uint64_t amount) noexcept {
    return amount <= std::numeric_limits<std::uint64_t>::max() - value;
}
[[noreturn]] inline void FailRevisionExhausted() noexcept {
    std::fputs("Host revision exhausted\n", stderr);
    std::abort();
}
inline std::uint64_t CheckedRevisionAdd(std::uint64_t value, std::uint64_t amount) noexcept {
    if (!CanAddRevision(value, amount)) FailRevisionExhausted();
    return value + amount;
}
inline std::uint64_t NextRevision(std::uint64_t value) noexcept {
    return CheckedRevisionAdd(value, 1);
}
inline void AdvanceRevision(std::atomic<std::uint64_t>& value, std::memory_order order) noexcept {
    auto current = value.load(std::memory_order_relaxed);
    while (!value.compare_exchange_weak(current, NextRevision(current), order, std::memory_order_relaxed)) {}
}

// Zero is a sticky exhausted sentinel, never an issued identity. Owners retain
// their own counters/slots and serialize access; this helper owns only arithmetic.
template<std::unsigned_integral T>
constexpr bool AdvanceIdentity(T& value) noexcept {
    if (value == 0) return false;
    value = value == std::numeric_limits<T>::max() ? 0 : value + 1;
    return value != 0;
}

template<std::unsigned_integral T>
constexpr T TakeIdentity(T& next) noexcept {
    const auto result = next;
    AdvanceIdentity(next);
    return result;
}

// Concurrent owners use the same final-value/sticky-zero arithmetic. The
// counter remains at its original owner; this helper introduces no namespace.
template<std::unsigned_integral T>
T TakeIdentity(std::atomic<T>& source) noexcept {
    auto current = source.load(std::memory_order_relaxed);
    while (current != 0) {
        auto next = current;
        const auto identity = TakeIdentity(next);
        if (source.compare_exchange_weak(current, next, std::memory_order_relaxed)) return identity;
    }
    return 0;
}

// For last-issued counters (zero means none yet), exhaustion keeps MAX sticky.
template<std::unsigned_integral T>
constexpr bool TryAdvanceIdentity(T& last) noexcept {
    if (last == std::numeric_limits<T>::max()) return false;
    ++last;
    return true;
}

// A finite composite namespace: index excludes its all-ones sentinel.
template<std::unsigned_integral T>
constexpr bool AdvanceIdentityIndex(T& index, T& generation) noexcept {
    if (generation == 0) return false;
    if (index == std::numeric_limits<T>::max() - 1) {
        index = 0;
        return AdvanceIdentity(generation);
    }
    ++index;
    return true;
}
} // namespace tye
#endif
