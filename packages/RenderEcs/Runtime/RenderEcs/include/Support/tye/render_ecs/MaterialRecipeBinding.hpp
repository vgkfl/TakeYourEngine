#pragma once
#include <Render/include/Interface/tye/render/AssetResourceView.hpp>
#include <Render/include/Support/tye/render/MaterialBinding.hpp>
#include <ResourceManager/include/Support/tye/resource/ResourceView.hpp>
#include <ProjectManager/include/Support/tye/project/AuthoringBinding.hpp>
#include <SceneContent/include/Support/tye/scene_content/ContentFiles.hpp>
#include <Render/include/Support/tye/render/AssetCodec.hpp>
#include <RenderEcs/include/Support/tye/render_ecs/MaterialImages.hpp>
#include <stdexcept>
#include <array>
#include <string>
#include <string_view>

namespace tye {
template<> struct ResourceViewElementTraits<render::ShaderData> {
    static constexpr auto ElementFormat=render::ShaderViewLayout;
};
template<> struct ResourceViewElementTraits<render::MaterialData> {
    static constexpr auto ElementFormat=render::MaterialViewLayout;
};
}
namespace tye::render_ecs {
struct PreparedMaterial final {tye::render::MaterialBinding Binding;MaterialImageValues Images;};
// Default scene preparation uses the same guarded resource path as user
// assets. Only the accepted values escape the callback-local resource lease.
struct MaterialRecipeBinding {
    tye::ResourcePreparedViewBinding<tye::render::ShaderData> Shader;
    tye::ResourcePreparedViewBinding<tye::render::MaterialData> Material;
    std::string MaterialAddress,ShaderAddress;
    tye::project::abi::ProjectAssetId Identity;
    tye::render::AssetIdentityReference ShaderIdentity;
    tye::render::MaterialData AcceptedMaterial;
    std::array<tye::render::AssetIdentityReference,tye::render::TextureSlotCount> TextureReferences{};
    std::array<std::uint32_t,tye::render::TextureSlotCount> ImageIndices{};
    std::array<std::string,tye::render::TextureSlotCount> TextureAddresses{};
    tye::Result<void> Bind(tye::CommandBindContext& context,const tye::project::AuthoringAccess& access,MaterialImageBindings& images,tye::project::abi::ProjectAssetId identity) {
        using namespace tye;
        project::abi::ProjectAssetLocation materialLocation;abi::ModuleError error{};
        if(!access.Assets.Resolve || !access.Assets.Resolve(access.Assets.Context,access.Session,&identity,1,&materialLocation,1,&error))
            return Result<void>::Failure(Error::FromBuffers(error.Code,error.Message,"default_world.material_identity_missing","The material requires its persistent asset identity."));
        if(materialLocation.Asset!=identity || !std::memchr(materialLocation.ProjectPath,0,sizeof(materialLocation.ProjectPath)))return Result<void>::Failure("default_world.material_location_invalid","The original asset resolver returned an invalid material location.");
        auto file=scene_content::ObservedFile::Read(access,materialLocation.ProjectPath);if(!file || !file.Value().Exists)return file?Result<void>::Failure("default_world.material_missing","The material source is missing."):Result<void>::Failure(file.GetError());
        struct Reader final:ResourceReader {
            std::string_view Bytes;std::size_t Offset=0;explicit Reader(std::string_view bytes):Bytes(bytes){}
            bool ReadBytes(void* output,std::size_t count)noexcept override{if(count>Remaining())return false;if(count)std::memcpy(output,Bytes.data()+Offset,count);Offset+=count;return true;}
            std::size_t Remaining()const noexcept override{return Bytes.size()-Offset;}
            std::uint32_t SourceSchemaVersion()const noexcept override{return 2;}
        } reader(file.Value().Bytes);
        render::MaterialData data;render::MaterialCodec codec;ResourceModuleError decodeError{};
        if(!codec.Deserialize(reader,{&data,sizeof(data),alignof(decltype(data))},&decodeError))return Result<void>::Failure(Error::FromBuffers(decodeError.Code,decodeError.Message,"default_world.material_invalid","The material author source is invalid."));
        ShaderIdentity=data.Shader;Identity=identity;AcceptedMaterial=data;
        const std::array ids{project::abi::ProjectAssetId{data.Shader.High,data.Shader.Low},identity};std::array<project::abi::ProjectAssetLocation,2> locations{};
        if(!access.Assets.Resolve || !access.Assets.Resolve(access.Assets.Context,access.Session,ids.data(),ids.size(),locations.data(),locations.size(),&error))
            return Result<void>::Failure(Error::FromBuffers(error.Code,error.Message,"default_world.material_identity_missing","The default material and Shader require their persistent asset identities."));
        for(std::size_t i=0;i<locations.size();++i)if(locations[i].Asset!=ids[i] || !std::memchr(locations[i].ResourcePath,0,sizeof(locations[i].ResourcePath)) || !*locations[i].ResourcePath)
            return Result<void>::Failure("default_world.material_identity_invalid","The original asset resolver returned an incomplete material resource address.");
        ShaderAddress=std::string(locations[0].ResourcePath)+"#"+data.Shader.Subresource;MaterialAddress=std::string(locations[1].ResourcePath)+"#Material";
        auto shader=context.DeclareLoadToRead<render::ShaderData>(ShaderAddress);
        if(!shader)return Result<void>::Failure(shader.GetError());
        auto shaderView=context.DeclareView(shader.Value(),{render::ShaderViewId,render::ShaderViewLayout,render::AssetViewVersion,0});
        if(!shaderView)return Result<void>::Failure(shaderView.GetError());
        auto material=context.DeclareLoadToRead<render::MaterialData>(MaterialAddress);
        if(!material)return Result<void>::Failure(material.GetError());
        auto materialView=context.DeclareView(material.Value(),{render::MaterialViewId,render::MaterialViewLayout,render::MaterialViewVersion,0});
        if(!materialView)return Result<void>::Failure(materialView.GetError());
        ImageIndices.fill(MaterialImageBindings::None);
        for(std::uint32_t slot=0;slot<render::TextureSlotCount;++slot){TextureReferences[slot]=data.Textures[slot];if(!data.Textures[slot].IsValid())continue;
            const auto key=render::SlotFormat(slot)==render::ImageFormat::Rgba8Srgb?"Image":"LinearImage";
            if(std::string_view(data.Textures[slot].Subresource)!=key)return Result<void>::Failure("default_world.material_image_output","A texture slot requires its explicit sRGB Image or linear LinearImage output.");
            auto declared=images.Bind(context,access,data.Textures[slot]);if(!declared)return Result<void>::Failure(declared.GetError());ImageIndices[slot]=declared.Value();TextureAddresses[slot]=images.Address(declared.Value());
        }
        Shader=std::move(shaderView).Value();Material=std::move(materialView).Value();return Result<void>::Success();
    }
    template<class Data>
    static Data Read(tye::CommandRunContext& context,tye::ResourcePreparedViewBinding<Data>& binding,tye::TypeId layout) {
        auto borrowed=context.BorrowView(binding);
        if(!borrowed)throw std::runtime_error(std::string(borrowed.GetError().Message()));
        auto view=std::move(borrowed).Value();auto array=view.template Array<Data>(tye::render::AssetRecordId,layout);
        if(!array)throw std::runtime_error(std::string(array.GetError().Message()));
        auto count=array.Value().Count();Data output{};
        if(!count||count.Value()!=1)throw std::runtime_error("Default material record count is invalid.");
        auto copied=array.Value().CopyTo(std::span<Data>(&output,1));
        if(!copied)throw std::runtime_error(std::string(copied.GetError().Message()));
        auto released=view.Release();if(!released)throw std::runtime_error(std::string(released.GetError().Message()));
        return output;
    }
    PreparedMaterial Read(tye::CommandRunContext& context,const MaterialImageBindings& images) {
        using namespace tye::render;
        const auto shader=Read(context,Shader,ShaderViewLayout);
        const auto current=Read(context,Material,MaterialViewLayout);
        // Source publication can precede the original graph's binding refresh.
        // Each immutable command keeps its accepted recipe until its declared
        // Shader/image inputs match the current resource again.
        if(current.Shader==ShaderIdentity && std::equal(std::begin(current.Textures),std::end(current.Textures),std::begin(TextureReferences)))AcceptedMaterial=current;
        const auto& material=AcceptedMaterial;
        PreparedMaterial result{};
        for(std::uint32_t slot=0;slot<TextureSlotCount;++slot){if(material.Textures[slot]!=TextureReferences[slot])throw std::runtime_error("Material texture recipe differs from its original declared image outputs.");
            if(ImageIndices[slot]!=MaterialImageBindings::None){result.Images[slot]=images.Get(ImageIndices[slot]);if(!result.Images[slot])throw std::runtime_error("The original material image union has not been prepared.");}}
        const auto views=ImageViews(result.Images);
        if(!BuildMaterialSourceBinding(shader,material,views,result.Binding))throw std::runtime_error("Default material source binding failed.");
        return result;
    }
};
}
