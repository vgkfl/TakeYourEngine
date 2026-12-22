#ifndef TYE_CORE_MODULE_MANAGER_BASE_FOUNDATION_TYPE_IDS_HPP
#define TYE_CORE_MODULE_MANAGER_BASE_FOUNDATION_TYPE_IDS_HPP

// Internal kernel contract. This header is never installed for modules.

#include <cstdint>
#include <type_traits>

#include <ModuleSdk/include/Support/tye/common/Handle.hpp>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>

namespace tye {

template <typename T>
struct FoundationTypeId;

template <typename T>
struct FoundationTypeId<Handle<T>> {
    static_assert(
        HasStableTypeId<T>,
        "A boundary Handle target must declare TyeStableTypeName.");
    static constexpr TypeId Value =
        StableTypeIdOf<T>() ^ 0xD6E8FEB86659FD93ull;
};

#define TYE_FOUNDATION_TYPE_ID(TYPE, NAME) \
    template <>                             \
    struct FoundationTypeId<TYPE> {         \
        static constexpr TypeId Value = MakeTypeId(NAME); \
    }

TYE_FOUNDATION_TYPE_ID(bool, "tye.foundation.bool");
TYE_FOUNDATION_TYPE_ID(std::int8_t, "tye.foundation.i8");
TYE_FOUNDATION_TYPE_ID(std::uint8_t, "tye.foundation.u8");
TYE_FOUNDATION_TYPE_ID(std::int16_t, "tye.foundation.i16");
TYE_FOUNDATION_TYPE_ID(std::uint16_t, "tye.foundation.u16");
TYE_FOUNDATION_TYPE_ID(std::int32_t, "tye.foundation.i32");
TYE_FOUNDATION_TYPE_ID(std::uint32_t, "tye.foundation.u32");
TYE_FOUNDATION_TYPE_ID(std::int64_t, "tye.foundation.i64");
TYE_FOUNDATION_TYPE_ID(std::uint64_t, "tye.foundation.u64");
TYE_FOUNDATION_TYPE_ID(float, "tye.foundation.f32");
TYE_FOUNDATION_TYPE_ID(double, "tye.foundation.f64");
TYE_FOUNDATION_TYPE_ID(ModuleHandle, "tye.foundation.module_handle");
TYE_FOUNDATION_TYPE_ID(WorldHandle, "tye.foundation.world_handle");

#undef TYE_FOUNDATION_TYPE_ID

template <typename T>
[[nodiscard]] constexpr TypeId SchemaTypeId() noexcept {
    using Value = std::remove_cv_t<std::remove_reference_t<T>>;
    return FoundationTypeId<Value>::Value;
}

}  // namespace tye

#endif  // TYE_CORE_MODULE_MANAGER_BASE_FOUNDATION_TYPE_IDS_HPP
