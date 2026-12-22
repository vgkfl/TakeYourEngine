#ifndef TYE_REAL_FOUNDATION_API_HPP
#define TYE_REAL_FOUNDATION_API_HPP

#include <cstdint>

#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>

namespace tye::real {

struct FoundationCapabilityApi final {
    static constexpr TypeId TyeCapabilityId =
        MakeTypeId("tye.real.foundation.capability");
    static constexpr std::uint32_t TyeCapabilityVersion = 1;
    static constexpr std::uint64_t TyeCapabilityContractHash =
        0x4b18337fb570f9d1ull;

    std::uint32_t StructSize = sizeof(FoundationCapabilityApi);
    std::uint32_t Generation = 0;
    std::uint64_t (*ReadTicks)() noexcept = nullptr;
};

struct FoundationControlApi final {
    static constexpr TypeId TyeControlType =
        MakeTypeId("tye.real.foundation.control");
    static constexpr std::uint32_t TyeInterfaceVersion = 1;
    static constexpr std::uint64_t TyeContractHash =
        0x39b70953d813ee27ull;

    std::uint32_t (*Generation)(const void*) noexcept = nullptr;
    std::uint64_t (*Ticks)(const void*) noexcept = nullptr;
};

}  // namespace tye::real

#endif  // TYE_REAL_FOUNDATION_API_HPP
