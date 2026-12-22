#ifndef TYE_REAL_ECS_API_HPP
#define TYE_REAL_ECS_API_HPP

#include <cstdint>

#include <ModuleSdk/include/Support/tye/common/Handle.hpp>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>
#include <Ecs/include/Data/tye/ecs/SceneResource.hpp>

namespace tye::real {

struct EntityId final {
    std::uint64_t Value = 0;
    friend constexpr bool operator==(const EntityId&, const EntityId&) = default;
};

struct EntityTag;
using EntityHandle = Handle<EntityTag>;

struct Position final {
    float X = 0.0f;
    float Y = 0.0f;
    float Z = 0.0f;
};

struct ComponentSchema final {
    TypeId Component = 0;
    std::uint32_t Version = 0;
    std::uint32_t Size = 0;
    std::uint64_t LayoutHash = 0;
};

struct QueryDescription final {
    TypeId RequiredComponent = 0;
    std::uint32_t MinimumVersion = 0;
    std::uint32_t Reserved = 0;
};

struct EcsControlApi final {
    static constexpr TypeId TyeControlType =
        MakeTypeId("tye.real.ecs.control");
    static constexpr std::uint32_t TyeInterfaceVersion = 1;
    static constexpr std::uint64_t TyeContractHash =
        0x697c94f74679be11ull;

    EntityHandle (*Create)(void*) noexcept = nullptr;
    std::uint64_t (*Count)(const void*) noexcept = nullptr;
    std::uint32_t (*Generation)(const void*) noexcept = nullptr;
};

}  // namespace tye::real

#endif  // TYE_REAL_ECS_API_HPP
