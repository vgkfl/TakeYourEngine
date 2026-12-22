#ifndef TYE_REAL_GAMEPLAY_API_HPP
#define TYE_REAL_GAMEPLAY_API_HPP

#include <cstdint>

#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>

namespace tye::real {

struct GameplayTelemetryApi final {
    static constexpr TypeId TyeCapabilityId =
        MakeTypeId("tye.real.gameplay.telemetry");
    static constexpr std::uint32_t TyeCapabilityVersion = 1;
    static constexpr std::uint64_t TyeCapabilityContractHash =
        0xf1ed6c82b44573a9ull;

    std::uint32_t StructSize = sizeof(GameplayTelemetryApi);
    std::uint32_t Generation = 0;
    std::uint64_t (*Runs)() noexcept = nullptr;
    std::uint64_t (*EntitiesCreated)() noexcept = nullptr;
    std::uint64_t (*LastSceneVersion)() noexcept = nullptr;
};

}  // namespace tye::real

#endif  // TYE_REAL_GAMEPLAY_API_HPP
