#ifndef TYE_COMMON_READ_ONLY_HANDLE_HPP
#define TYE_COMMON_READ_ONLY_HANDLE_HPP

#include <cstdint>
#include <limits>

namespace tye {

// Identity only. Acquisition ownership and temporary borrows belong to their
// Host scopes; copying this value does not acquire or release either one.
// There is deliberately no conversion to or from a mutable Handle.
template <typename Tag>
struct ReadOnlyHandle final {
    static constexpr std::uint32_t InvalidIndex =
        std::numeric_limits<std::uint32_t>::max();

    std::uint32_t Index = InvalidIndex;
    std::uint32_t Generation = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Index != InvalidIndex && Generation != 0;
    }

    friend constexpr bool operator==(
        const ReadOnlyHandle&, const ReadOnlyHandle&) = default;
};

} // namespace tye
#endif
