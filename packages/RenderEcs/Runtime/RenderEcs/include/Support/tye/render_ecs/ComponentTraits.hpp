#pragma once

#include <Ecs/include/Support/tye/ecs/EcsJob.hpp>
#include <RenderEcs/include/Data/tye/render_ecs/MeshRenderer.hpp>
#include <RenderEcs/include/Data/tye/render_ecs/Camera.hpp>

namespace tye::ecs {
template<> struct EcsComponentTraits<render_ecs::Camera> {
    static constexpr TypeId Type = render_ecs::CameraType;
    static constexpr std::uint64_t LayoutHash = render_ecs::CameraLayout;
    static constexpr std::uint32_t Version = 1;
};
template<> struct EcsComponentTraits<render::StaticMeshRenderer> {
    static constexpr TypeId Type = render::StaticMeshRendererType;
    static constexpr std::uint64_t LayoutHash = render::StaticMeshRendererLayout;
    static constexpr std::uint32_t Version = 1;
};
template<> struct EcsComponentTraits<render::SkinMeshRenderer> {
    static constexpr TypeId Type = render::SkinMeshRendererType;
    static constexpr std::uint64_t LayoutHash = render::SkinMeshRendererLayout;
    static constexpr std::uint32_t Version = 1;
};
}
