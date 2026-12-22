#pragma once

#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>
#include <Render/include/Data/tye/render/SourceHandle.hpp>

namespace tye::render {

// Preserve the native type names, layout and stable component IDs.
// Source handles are transient runtime identities, not persistent asset paths.
struct StaticMeshRenderer final { SourceHandle Source{}; };
struct SkinMeshRenderer final { SourceHandle Source{}; };
inline constexpr TypeId StaticMeshRendererType = MakeTypeId("tye.render.component.static_mesh_renderer");
inline constexpr TypeId SkinMeshRendererType = MakeTypeId("tye.render.component.skin_mesh_renderer");
inline constexpr std::uint64_t StaticMeshRendererLayout = MakeTypeId("tye.render.StaticMeshRenderer.v1|Source:SourceHandle32");
inline constexpr std::uint64_t SkinMeshRendererLayout = MakeTypeId("tye.render.SkinMeshRenderer.v1|Source:SourceHandle32");
static_assert(sizeof(StaticMeshRenderer) == 32 && sizeof(SkinMeshRenderer) == 32);

} // namespace tye::render
