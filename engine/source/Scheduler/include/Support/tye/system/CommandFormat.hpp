#ifndef TYE_CORE_SCHEDULER_CORE_HOST_COMMAND_FORMAT_HPP
#define TYE_CORE_SCHEDULER_CORE_HOST_COMMAND_FORMAT_HPP

// Public Scheduler contract, aggregated by TYE::ModuleSdk.

#include <concepts>
#include <cstdint>
#include <string_view>

#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>

namespace tye {

struct CommandFormatView final {
    TypeId Type = 0;
    std::uint32_t Version = 0;
    std::uint64_t ContractHash = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Type != 0 && Version != 0 && ContractHash != 0;
    }

    friend constexpr bool operator==(
        const CommandFormatView&,
        const CommandFormatView&) = default;
};

template <typename T>
concept CommandFormat = requires {
    { T::TyeStableTypeName } -> std::convertible_to<std::string_view>;
    { T::TyeCommandFormatVersion } -> std::convertible_to<std::uint32_t>;
    { T::TyeCommandFormatHash } -> std::convertible_to<std::uint64_t>;
};

template <CommandFormat T>
constexpr CommandFormatView CommandFormatOf() noexcept {
    return CommandFormatView{
        StableTypeIdOf<T>(),
        static_cast<std::uint32_t>(T::TyeCommandFormatVersion),
        static_cast<std::uint64_t>(T::TyeCommandFormatHash),
    };
}

}  // namespace tye

#endif  // TYE_CORE_SCHEDULER_CORE_HOST_COMMAND_FORMAT_HPP
