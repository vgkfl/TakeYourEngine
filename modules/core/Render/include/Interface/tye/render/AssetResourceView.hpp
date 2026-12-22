#pragma once
#include <Render/include/Data/tye/render/Material.hpp>

namespace tye::render {
// C resource views carry one standard-layout, pointer-free record. Borrowed
// only under the ResourceManager guard; consumers must not cast owner objects.
inline constexpr TypeId ShaderViewId=MakeTypeId("tye.render.shader.view");
inline constexpr TypeId MaterialViewId=MakeTypeId("tye.render.material.view");
inline constexpr TypeId ShaderViewLayout=MakeTypeId("tye.render.shader.view.v2|u32,pad4,u64,passTags136|size152,align8");
inline constexpr TypeId MaterialViewLayout=MakeTypeId("tye.render.material.view.v3|asset128-subkey128,u64,surface76,pad4,asset128-subkey128x6,u32,u32|passValues1288|size2392,align8");
inline constexpr TypeId ShaderCodecId=MakeTypeId("tye.render.shader.codec");
inline constexpr TypeId MaterialCodecId=MakeTypeId("tye.render.material.codec");
inline constexpr TypeId AssetRepresentation=MakeTypeId("tye.render.asset.data");
inline constexpr TypeId AssetRecipe=MakeTypeId("tye.render.asset.v1");
inline constexpr TypeId AssetRecordId=MakeTypeId("tye.render.asset.record");
inline constexpr std::uint32_t AssetViewVersion=2;
inline constexpr std::uint32_t MaterialViewVersion=3;
} // namespace tye::render
