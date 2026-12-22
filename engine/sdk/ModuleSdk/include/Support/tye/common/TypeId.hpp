#ifndef TYE_CORE_COMMON_TYPE_ID_HPP
#define TYE_CORE_COMMON_TYPE_ID_HPP

#include <concepts>
#include <cstdint>
#include <string_view>

namespace tye {

using TypeId = std::uint64_t;

constexpr TypeId MakeTypeId(std::string_view name) noexcept {
    TypeId value = 1469598103934665603ull;
    for (const char character : name) {
        value ^= static_cast<unsigned char>(character);
        value *= 1099511628211ull;
    }
    return value;
}

template <typename T>
inline constexpr bool HasStableTypeId = requires {
    { T::TyeStableTypeName } -> std::convertible_to<std::string_view>;
};

template <typename T>
constexpr TypeId TypeIdOf() noexcept {
    if constexpr (HasStableTypeId<T>) {
        return MakeTypeId(std::string_view(T::TyeStableTypeName));
    } else {
#if defined(_MSC_VER)
        return MakeTypeId(__FUNCSIG__);
#else
        return MakeTypeId(__PRETTY_FUNCTION__);
#endif
    }
}

template <typename T>
consteval TypeId StableTypeIdOf() noexcept {
    static_assert(
        HasStableTypeId<T>,
        "Boundary types must declare static constexpr TyeStableTypeName.");
    return MakeTypeId(std::string_view(T::TyeStableTypeName));
}

}  // namespace tye

#endif  // TYE_CORE_COMMON_TYPE_ID_HPP
