#pragma once
#include "RenderComponentTraits.hpp"
#include <Render/include/Data/tye/render/Lighting.hpp>
#include <Ui/include/Support/tye/ui/ComponentSchema.hpp>
#include <RenderEcs/include/Support/tye/render_ecs/ComponentDefinitions.hpp>
#include <array>
#include <tuple>

namespace workspace {
inline constexpr auto NameType = tye::MakeTypeId("tye.project.default.name");
inline constexpr auto LightType = tye::MakeTypeId("tye.render.component.light");
inline constexpr auto EnvironmentType = tye::MakeTypeId("tye.render.component.environment");
struct ObjectName { char Value[64]{}; };
template<class T>struct Definition;
template<>struct Definition<ObjectName> {
    static constexpr auto Type=NameType,Layout=tye::MakeTypeId("tye.project.default.name.v1");
    static constexpr std::uint32_t Version=1;
    static constexpr auto StableName="tye.project.default.name",Name="Name";
    static constexpr bool NativeSnapshot=false;
    static constexpr std::array<tye::ecs::data::Field,0> Fields{};
};
using ComponentTypes=std::tuple<ObjectName>;
}
#if defined(TYE_ECS_COMPONENT_CATALOG)
TYE_ECS_COMPONENT_CATALOG(workspace::ComponentTypes,workspace::Definition)
#endif
