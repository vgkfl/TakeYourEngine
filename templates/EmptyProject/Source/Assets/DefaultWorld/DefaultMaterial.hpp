#pragma once
#include <RenderEcs/include/Support/tye/render_ecs/MaterialRecipeBinding.hpp>
#include "MaterialImages.hpp"
namespace workspace {
struct DefaultMaterial final:tye::render_ecs::MaterialRecipeBinding {
    static constexpr tye::project::abi::ProjectAssetId MaterialAsset{0xdff31a89219c4d05ull,0x914c0876a1ecd082ull},ShaderAsset{0x188f87f6a5b64d92ull,0x839dd893586d5e71ull};
    tye::Result<void> Bind(tye::CommandBindContext& context,const tye::project::AuthoringAccess& access,MaterialImageBindings& images,tye::project::abi::ProjectAssetId identity=MaterialAsset){
        return tye::render_ecs::MaterialRecipeBinding::Bind(context,access,images,identity);
    }
};
}
