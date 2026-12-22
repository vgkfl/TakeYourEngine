#ifndef TYE_ECS_CATALOG_API_HPP
#define TYE_ECS_CATALOG_API_HPP

#include <Ecs/include/Interface/tye/ecs/EcsWorldApi.h>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>

namespace tye::ecs {

struct EcsCatalogEntry final {
    TyeEcsComponentContractV1 Contract{};
    std::uint32_t ElementAlignment = 0;
    std::uint32_t Kind = TYE_ECS_COMPONENT_DATA_V1;
    // Copied metadata; no borrowed string pointers survive module retirement.
    char StableName[128]{};
    char DisplayName[128]{};
};

// Immutable metadata from the same ECS module generation that owns the World
// Control. Commands inspect this only while binding; Run borrows the World.
struct EcsCatalogApi final {
    static constexpr TypeId TyeCapabilityId =
        MakeTypeId("tye.ecs.component.catalog");
    static constexpr std::uint32_t TyeCapabilityVersion = 2;
    static constexpr std::uint64_t TyeCapabilityContractHash =
        0x6b2cc0575acbd821ull;

    std::uint32_t StructSize = sizeof(EcsCatalogApi);
    std::uint32_t (*Lookup)(TypeId, EcsCatalogEntry*) noexcept = nullptr;
    std::uint32_t (*Count)() noexcept = nullptr;
    // Index is local to this catalog generation, never a persistent identity.
    std::uint32_t (*ReadEntry)(std::uint32_t, EcsCatalogEntry*) noexcept = nullptr;
};

}  // namespace tye::ecs

#endif
