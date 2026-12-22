#include <RenderEcs/include/Data/tye/render_ecs/MeshRenderer.hpp>
#include "Components.hpp"
#include "EcsComponentCatalog.hpp"
#if defined(TYE_PROJECT_DISCOVERY_COMPONENTS)
#include <ProjectComponents.generated.hpp>
#include <PackageComponents.generated.hpp>
#endif
namespace tye::ecs {
ComponentCatalog ProjectCatalog() noexcept {
    static const auto types = [] {
        std::vector<ComponentType> result;
#if defined(TYE_PROJECT_DISCOVERY_COMPONENTS)
        std::apply([&]<class... Ts>(Ts...){
            const auto add=[&]<class T>() {
                using D=generated_component_data::Definition<T>;
                auto type=[] {
                    if constexpr(std::is_empty_v<T>)return MakeMarkerType<T>(D::Type,D::Layout,D::Version,D::Kind,D::StableName,D::Name);
                    else return MakeComponentType<T,D>(D::Type,D::Layout,D::Version,ComponentSnapshotMode::StableFields);
                }();
                type.StableName=D::StableName;type.DisplayName=D::Name;result.push_back(type);
            };
            (add.template operator()<Ts>(),...);
        },generated_component_data::Types{});
#endif
        const auto add=[&]<class T,class D>() {
            auto type=[] {
                if constexpr(requires{D::StableFieldsSnapshot;})
                    return MakeComponentType<T,D>(D::Type,D::Layout,D::Version,ComponentSnapshotMode::StableFields);
                else return MakeComponentType<T>(D::Type,D::Layout,D::Version);
            }();
            type.StableName=D::StableName;type.DisplayName=D::Name;result.push_back(type);
        };
#if defined(TYE_PROJECT_DISCOVERY_COMPONENTS)
        package_components::Visit(add);
#else
        // Engine template fixtures select source packages before a project
        // identity/profile exists. Their type lists remain package-owned.
        const auto visit=[&]<template<class>class D,class... Ts>(std::tuple<Ts...>){
            (add.template operator()<Ts,D<Ts>>(),...);
        };
        visit.template operator()<render_ecs::Definition>(render_ecs::ComponentTypes{});
        visit.template operator()<ui::components::UiDefinition>(ui::components::AllUiComponentTypes{});
        visit.template operator()<workspace::Definition>(workspace::ComponentTypes{});
#endif
        return result;
    }();
    return types;
}
}
