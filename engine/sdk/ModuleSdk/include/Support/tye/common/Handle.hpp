#ifndef TYE_CORE_COMMON_HANDLE_HPP
#define TYE_CORE_COMMON_HANDLE_HPP

#include <cstddef>
#include <cstdint>
#include <limits>

namespace tye {

template <typename Tag>
struct Handle {
    static constexpr std::uint32_t InvalidIndex =
        std::numeric_limits<std::uint32_t>::max();

    std::uint32_t Index = InvalidIndex;
    std::uint32_t Generation = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Index != InvalidIndex && Generation != 0;
    }

    friend constexpr bool operator==(const Handle&, const Handle&) = default;
};

template <typename HandleType>
struct HandleHash {
    std::size_t operator()(const HandleType& handle) const noexcept {
        const auto high = static_cast<std::uint64_t>(handle.Generation) << 32u;
        return static_cast<std::size_t>(high | handle.Index);
    }
};

struct WorldTag;
struct ModuleTag;

using WorldHandle = Handle<WorldTag>;
using CodeOwnerHandle = Handle<ModuleTag>;
using ModuleHandle = CodeOwnerHandle;

struct ModuleGenerationOwner final {
    ModuleHandle Module;
    std::uint64_t CodeGeneration = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Module.IsValid() && CodeGeneration != 0;
    }

    friend constexpr bool operator==(
        const ModuleGenerationOwner&,
        const ModuleGenerationOwner&) = default;
};

}  // namespace tye

#endif  // TYE_CORE_COMMON_HANDLE_HPP
