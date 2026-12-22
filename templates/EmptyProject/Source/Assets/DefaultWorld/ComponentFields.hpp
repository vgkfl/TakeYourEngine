#pragma once
#include "Components.hpp"
#include <RenderEcs/include/Support/tye/render_ecs/ComponentDefinitions.hpp>
#if defined(TYE_PROJECT_DISCOVERY_COMPONENTS)
#include <PackageComponents.generated.hpp>
#endif

namespace workspace {
namespace data=tye::ecs::data;
struct ComponentFieldSchema {
    TyeEcsComponentContractV1 Contract;
    std::span<const data::Field> Fields;
    data::ValidateComponent Validate=nullptr;
    std::string_view Note;
};
// Editor conveniences alias the package's contracts and validation.
inline constexpr auto& LightFields=tye::render_ecs::Definition<tye::render::Light>::Fields;
inline constexpr auto& EnvironmentFields=tye::render_ecs::Definition<tye::render::Environment>::Fields;
inline bool ValidateLight(std::span<const std::byte> b)noexcept{return tye::render_ecs::Definition<tye::render::Light>::Validate(b);}
inline bool ValidateEnvironment(std::span<const std::byte> b)noexcept{return tye::render_ecs::Definition<tye::render::Environment>::Validate(b);}
inline const auto ComponentFieldSchemas=[] {
    std::vector<ComponentFieldSchema> result;
#if defined(TYE_PROJECT_DISCOVERY_COMPONENTS)
    for(const auto& s:tye::package_components::Schemas)result.push_back({s.Contract,s.Fields,s.Validate,s.Note});
#else
    // Standalone editor unit consumers select these source packages directly.
    std::apply([&]<class... Ts>(Ts...){
        const auto add=[&]<class T>() {
            using D=tye::render_ecs::Definition<T>;
            ComponentFieldSchema s{{D::Type,D::Layout,D::Version,sizeof(T)},D::Fields,nullptr,D::Help()};
            if constexpr(requires{D::Validate(std::span<const std::byte>{});})s.Validate=&D::Validate;
            result.push_back(s);
        };(add.template operator()<Ts>(),...);
    },tye::render_ecs::ComponentTypes{});
    for(const auto& s:tye::ui::components::UiSchemas)result.push_back({s.Contract,s.Fields,s.Validate,s.Help});
#endif
    return result;
}();
inline const ComponentFieldSchema* FindComponentFields(std::uint64_t type)noexcept {
    for(const auto& s:ComponentFieldSchemas)if(s.Contract.TypeId==type)return &s;
    return nullptr;
}
}
