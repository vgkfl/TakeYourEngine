#pragma once
#include <RenderEcs/include/Support/tye/render_ecs/MaterialRecipeBinding.hpp>
#include <SceneContent/include/Interface/tye/scene_content/ContentResourcePrepareApi.hpp>
#include <map>
#include <tuple>
#include <type_traits>
#include <cstdio>

namespace tye::render_ecs {
template<class T>Result<T> ReadPreparedMaterialRecord(const scene_content::ContentResourcePrepareApi& resources,project::abi::ProjectAssetId asset,const char* output,TypeId view,TypeId layout,std::uint32_t version){
    scene_content::ContentResourceRequest request;request.AssetHigh=asset.High;request.AssetLow=asset.Low;request.StableType=MakeTypeId(T::TyeStableTypeName);
    std::snprintf(request.Subresource,sizeof(request.Subresource),"%s",output);request.View={view,layout,version,0};T result;abi::ModuleError error{};
    if(resources.StructSize<sizeof(resources) || resources.InterfaceVersion!=scene_content::ContentResourcePrepareApi::Version || resources.ContractHash!=scene_content::ContentResourcePrepareApi::Contract || !resources.Context || !resources.Read)
        return Result<T>::Failure("render.material_prepare_service_invalid","Material preparation requires its complete original Host resource capture service.");
    if(!resources.Read(resources.Context,&request,&result,+[](void* raw,const TyeResourceViewExportV1* view,std::uint64_t revision,abi::ModuleError* error)noexcept->std::uint32_t{
        constexpr auto format=std::is_same_v<T,render::MaterialData>?render::MaterialViewLayout:render::ShaderViewLayout;
        if(!view || view->StructSize<sizeof(*view) || !revision || view->ArrayCount!=1 || view->Arrays[0].Layout.ArrayId!=render::AssetRecordId || !view->Arrays[0].Data || view->Arrays[0].Count!=1 || view->Arrays[0].StrideBytes!=sizeof(T) || view->Arrays[0].ExtentBytes!=sizeof(T) ||
            view->Arrays[0].Layout.ElementFormat!=format || view->Arrays[0].Layout.ElementBytes!=sizeof(T) || view->Arrays[0].Layout.Alignment!=alignof(T)){
            abi::SetModuleError(error,"render.material_prepare_view_invalid","The original material or Shader provider returned an incompatible portable record.");return 0;}
        std::memcpy(raw,view->Arrays[0].Data,sizeof(T));return 1;
    },&error))return Result<T>::Failure(Error::FromBuffers(error.Code,error.Message,"render.material_prepare_failed","The original material dependency could not prepare."));
    return Result<T>::Success(result);
}
struct PreparedMaterialImages final {
    std::map<std::tuple<std::uint64_t,std::uint64_t,std::string>,std::shared_ptr<const MaterialImage>> Values;
    std::uint64_t Bytes=0;
};
inline Result<PreparedMaterial> PrepareMaterialRecipe(const scene_content::ContentResourcePrepareApi& resources,const render::MaterialData& material,PreparedMaterialImages& images){
    using Output=Result<PreparedMaterial>;
    auto shader=ReadPreparedMaterialRecord<render::ShaderData>(resources,{material.Shader.High,material.Shader.Low},material.Shader.Subresource,render::ShaderViewId,render::ShaderViewLayout,render::AssetViewVersion);
    if(!shader)return Output::Failure(shader.GetError());PreparedMaterial result;
    for(std::uint32_t slot=0;slot<render::TextureSlotCount;++slot)if(material.Textures[slot].IsValid()){
        const auto& asset=material.Textures[slot];const auto output=render::SlotFormat(slot)==render::ImageFormat::Rgba8Srgb?"Image":"LinearImage";
        if(std::string_view(asset.Subresource)!=output)return Output::Failure("render.material_image_output_invalid","A material slot requires its explicitly declared color or linear image output.");
#ifdef TYE_RENDER_ECS_MATERIAL_IMAGE_VIEW
        const auto key=std::tuple{asset.High,asset.Low,std::string(asset.Subresource)};auto found=images.Values.find(key);
        if(found==images.Values.end()){
            if(images.Values.size()>=64)return Output::Failure("render.material_image_capacity","The prepared material union exceeds 64 distinct image outputs.");
            struct Capture {render::AssetIdentityReference Asset;std::uint64_t Capacity;std::shared_ptr<const MaterialImage> Value;};Capture capture{asset,render::MaxResidentImageBytes-images.Bytes,{}};
            scene_content::ContentResourceRequest request;request.AssetHigh=asset.High;request.AssetLow=asset.Low;request.StableType=MakeTypeId(MaterialImageResource::TyeStableTypeName);
            std::snprintf(request.Subresource,sizeof(request.Subresource),"%s",asset.Subresource);request.View={TYE_IMAGE_VIEW_ID,TYE_IMAGE_VIEW_LAYOUT_HASH,TYE_IMAGE_VIEW_VERSION,0};abi::ModuleError error{};
            if(!resources.Read(resources.Context,&request,&capture,+[](void* raw,const TyeResourceViewExportV1* view,std::uint64_t revision,abi::ModuleError* error)noexcept->std::uint32_t{
                try{auto& capture=*static_cast<Capture*>(raw);if(!view)return 0;auto image=CopyPreparedImage(capture.Asset,*view,revision,capture.Capacity);
                    if(!image){abi::SetModuleError(error,image.GetError().Code(),image.GetError().Message());return 0;}capture.Value=std::move(image).Value();return 1;
                }catch(...){abi::SetModuleError(error,"render.material_image_copy_failed","Could not retain the original bounded material image candidate.");return 0;}
            },&error))return Output::Failure(Error::FromBuffers(error.Code,error.Message,"render.material_image_prepare_failed","The original image dependency could not prepare."));
            if(!capture.Value)return Output::Failure("render.material_image_capture_invalid","The original image capture did not retain its complete CPU pixels.");
            images.Bytes+=capture.Value->Pixels.size();found=images.Values.emplace(key,std::move(capture.Value)).first;
        }
        result.Images[slot]=found->second;
#else
        return Output::Failure("render.material_image_provider_missing","Enable the Image package and rebuild this material consumer before assigning textures.");
#endif
    }
    const auto views=ImageViews(result.Images);
    if(!render::BuildMaterialSourceBinding(shader.Value(),material,views,result.Binding))return Output::Failure("render.material_prepare_binding_invalid","The original Shader/material/image recipe is unsupported or invalid.");
    return Output::Success(std::move(result));
}
}
