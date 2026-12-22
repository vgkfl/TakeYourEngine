#pragma once
#include <Render/include/Support/tye/render/AssetCodec.hpp>
#include <Render/include/Interface/tye/render/AssetResourceView.hpp>
#include <ResourceManager/include/Support/tye/resource/ResourceCatalogAuthor.hpp>
#include <ResourceManager/include/Interface/tye/resource/ResourceViewCApi.h>

namespace tye::render {
struct AssetResources final {
    ShaderCodec Shader;
    MaterialCodec Material;
    resource_author::CatalogCodec ShaderAdapter{Shader,RuntimeTypeRequestOf<ShaderData>(),Shader.Schema().Name};
    resource_author::CatalogCodec MaterialAdapter{Material,RuntimeTypeRequestOf<MaterialData>(),Material.Schema().Name};
    TyeResourceViewContractV1 ShaderView{},MaterialView{};
    AssetResources();
    bool Register(const TyeAbiModuleLoadHost&,TyeAbiModuleError*) noexcept;
};
} // namespace tye::render
