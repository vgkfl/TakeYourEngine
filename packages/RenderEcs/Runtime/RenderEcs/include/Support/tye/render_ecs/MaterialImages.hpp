#pragma once
#include <Render/include/Support/tye/render/MaterialBinding.hpp>
#include <ResourceManager/include/Support/tye/resource/ResourceView.hpp>
#include <ProjectManager/include/Support/tye/project/AuthoringBinding.hpp>
#include <array>
#include <memory>
#include <vector>
#include <cstring>
#include <limits>
#include <cstddef>

#if __has_include(<ImageView/include/Interface/tye/image/ImageView.h>)
#include <ImageView/include/Interface/tye/image/ImageView.h>
#define TYE_RENDER_ECS_MATERIAL_IMAGE_VIEW 1
namespace tye::render_ecs {
struct MaterialPixelByte {std::uint8_t Value;};
struct MaterialImageInfo {TyeImageInfoV1 Value;};
static_assert(sizeof(MaterialImageInfo)==sizeof(TyeImageInfoV1) && alignof(MaterialImageInfo)==alignof(TyeImageInfoV1) && offsetof(MaterialImageInfo,Value)==0);
}
namespace tye {
template<> struct ResourceViewElementTraits<render_ecs::MaterialImageInfo> {static constexpr auto ElementFormat=TYE_IMAGE_INFO_FORMAT;};
template<> struct ResourceViewElementTraits<render_ecs::MaterialPixelByte> {static constexpr auto ElementFormat=TYE_IMAGE_PIXEL_FORMAT;};
}
#endif

namespace tye::render_ecs {
struct MaterialImageResource {static constexpr const char* TyeStableTypeName="tye.image.rgba8";};
struct MaterialImage final {
    tye::render::AssetIdentityReference Asset;
    std::uint64_t Revision=0,Identity=0,Version=0;
    std::uint32_t Width=0,Height=0,RowBytes=0;
    tye::render::ImageFormat Format=tye::render::ImageFormat::Rgba8Srgb;
    std::vector<std::uint8_t> Pixels;
    tye::render::ImageView View()const noexcept{
        tye::render::ImageView value;value.Identity=Identity;value.Version=Version;value.Width=Width;value.Height=Height;value.RowBytes=RowBytes;value.Format=Format;value.Pixels=Pixels.data();return value;
    }
    void Seal()noexcept{
        Identity=tye::MakeTypeId(std::string_view(Asset.Subresource));Identity^=Asset.High;Identity*=1099511628211ull;Identity^=Asset.Low;Identity*=1099511628211ull;if(!Identity)Identity=1;
        Version=tye::MakeTypeId(std::string_view(reinterpret_cast<const char*>(Pixels.data()),Pixels.size()));
        for(const auto field:{Width,Height,RowBytes,static_cast<std::uint32_t>(Format)}){Version^=field;Version*=1099511628211ull;}if(!Version)Version=1;
    }
};
struct MaterialImageStamp final {
    tye::render::AssetIdentityReference Asset;
    std::uint64_t Version=0;
    std::uint32_t Width=0,Height=0,RowBytes=0;
    tye::render::ImageFormat Format=tye::render::ImageFormat::Rgba8Srgb;
    friend bool operator==(const MaterialImageStamp&,const MaterialImageStamp&)=default;
};
using MaterialImageValues=std::array<std::shared_ptr<const MaterialImage>,tye::render::TextureSlotCount>;
using MaterialImageStamps=std::array<MaterialImageStamp,tye::render::TextureSlotCount>;
inline MaterialImageStamps ImageStamps(const MaterialImageValues& images){
    MaterialImageStamps output{};for(std::size_t i=0;i<images.size();++i)if(images[i]){const auto& image=*images[i];output[i]={image.Asset,image.Version,image.Width,image.Height,image.RowBytes,image.Format};}return output;
}
inline std::array<tye::render::ImageView,tye::render::TextureSlotCount> ImageViews(const MaterialImageValues& images){
    std::array<tye::render::ImageView,tye::render::TextureSlotCount> output{};for(std::size_t i=0;i<images.size();++i)if(images[i])output[i]=images[i]->View();return output;
}
#ifdef TYE_RENDER_ECS_MATERIAL_IMAGE_VIEW
inline tye::Result<void> ValidateMaterialImage(const TyeImageInfoV1& info,std::uint64_t bytes,const tye::render::AssetIdentityReference& asset,std::uint64_t revision){
    const auto expected=std::string_view(asset.Subresource)=="Image"?TYE_IMAGE_FORMAT_RGBA8_SRGB:std::string_view(asset.Subresource)=="LinearImage"?TYE_IMAGE_FORMAT_RGBA8_LINEAR:0u;
    if(!revision || !expected || !info.Width || !info.Height || info.RowBytes!=std::uint64_t{info.Width}*4 || bytes!=std::uint64_t{info.RowBytes}*info.Height ||
        bytes>tye::render::MaxResidentImageBytes || info.Format!=expected)return tye::Result<void>::Failure("default_world.image_invalid","Material image extent, revision or explicit color-space output is invalid.");
    return tye::Result<void>::Success();
}
inline std::shared_ptr<MaterialImage> NewMaterialImage(const TyeImageInfoV1& info,const tye::render::AssetIdentityReference& asset,std::uint64_t revision,std::size_t bytes){
    auto value=std::make_shared<MaterialImage>();value->Asset=asset;value->Revision=revision;value->Width=info.Width;value->Height=info.Height;value->RowBytes=info.RowBytes;value->Format=static_cast<tye::render::ImageFormat>(info.Format);value->Pixels.resize(bytes);return value;
}
inline tye::Result<std::shared_ptr<const MaterialImage>> CopyPreparedImage(const tye::render::AssetIdentityReference& asset,const TyeResourceViewExportV1& view,std::uint64_t revision,std::uint64_t capacity){
    using Output=tye::Result<std::shared_ptr<const MaterialImage>>;
    if(view.StructSize<sizeof(view) || view.ArrayCount!=2)return Output::Failure("default_world.image_view_invalid","The original Image provider requires its complete two-array View.");
    const TyeResourceViewArrayV1* info=nullptr;const TyeResourceViewArrayV1* pixels=nullptr;
    for(std::uint32_t i=0;i<view.ArrayCount;++i){const auto& array=view.Arrays[i];if(array.Layout.ArrayId==TYE_IMAGE_INFO_ARRAY_ID)info=&array;else if(array.Layout.ArrayId==TYE_IMAGE_PIXEL_ARRAY_ID)pixels=&array;}
    if(!info || !pixels || !info->Data || !pixels->Data || info->Layout.ElementFormat!=TYE_IMAGE_INFO_FORMAT || info->Layout.ElementBytes!=sizeof(TyeImageInfoV1) || info->Layout.Alignment!=alignof(TyeImageInfoV1) ||
        info->Count!=1 || info->StrideBytes!=sizeof(TyeImageInfoV1) || info->ExtentBytes!=sizeof(TyeImageInfoV1) || pixels->Layout.ElementFormat!=TYE_IMAGE_PIXEL_FORMAT || pixels->Layout.ElementBytes!=1 || pixels->Layout.Alignment!=1 ||
        pixels->StrideBytes!=1 || pixels->Count!=pixels->ExtentBytes)return Output::Failure("default_world.image_view_invalid","The prepared Image arrays do not match their declared public contracts.");
    TyeImageInfoV1 header;std::memcpy(&header,info->Data,sizeof(header));auto valid=ValidateMaterialImage(header,pixels->Count,asset,revision);if(!valid)return Output::Failure(valid.GetError());
    if(pixels->Count>capacity)return Output::Failure("default_world.image_budget","Prepared material images exceed their shared CPU image capacity.");
    auto output=NewMaterialImage(header,asset,revision,static_cast<std::size_t>(pixels->Count));std::memcpy(output->Pixels.data(),pixels->Data,output->Pixels.size());output->Seal();return Output::Success(std::move(output));
}
#endif
class MaterialImageBindings final {
    static constexpr std::size_t Capacity=64;
    struct Entry {tye::render::AssetIdentityReference Asset;std::string Address;tye::ResourcePreparedViewBinding<MaterialImageResource> View;std::shared_ptr<const MaterialImage> Current;TyeAbiHandle Resource{};};
    std::vector<Entry> Entries;
public:
    static constexpr std::uint32_t None=std::numeric_limits<std::uint32_t>::max();
    tye::Result<std::uint32_t> Bind(tye::CommandBindContext& context,const tye::project::AuthoringAccess& access,const tye::render::AssetIdentityReference& asset){
        using namespace tye;using Output=Result<std::uint32_t>;
        for(std::size_t i=0;i<Entries.size();++i)if(Entries[i].Asset==asset)return Output::Success(static_cast<std::uint32_t>(i));
#ifdef TYE_RENDER_ECS_MATERIAL_IMAGE_VIEW
        if(!asset.IsValid() || (std::string_view(asset.Subresource)!="Image" && std::string_view(asset.Subresource)!="LinearImage"))return Output::Failure("default_world.image_output_invalid","Material textures require the explicit Image or LinearImage output.");
        if(Entries.size()>=Capacity)return Output::Failure("default_world.image_capacity","The primitive World accepts at most 64 distinct image outputs.");
        const project::abi::ProjectAssetId id{asset.High,asset.Low};project::abi::ProjectAssetLocation location;abi::ModuleError error{};
        if(!access.Assets.Resolve(access.Assets.Context,access.Session,&id,1,&location,1,&error))return Output::Failure(Error::FromBuffers(error.Code,error.Message,"default_world.image_missing","The material texture identity is unavailable."));
        if(location.Asset!=id || !std::memchr(location.ResourcePath,0,sizeof(location.ResourcePath)) || !*location.ResourcePath)return Output::Failure("default_world.image_location_invalid","The material texture location is incomplete.");
        std::string address(location.ResourcePath);if(address.find_first_of("#?")!=address.npos)return Output::Failure("default_world.image_location_invalid","Texture source paths with address separators require an explicit importer locator.");address+="#";address+=asset.Subresource;
        auto load=context.DeclareLoadToRead<MaterialImageResource>(address);if(!load)return Output::Failure(load.GetError());
        auto view=context.DeclareView(load.Value(),{TYE_IMAGE_VIEW_ID,TYE_IMAGE_VIEW_LAYOUT_HASH,TYE_IMAGE_VIEW_VERSION,0});if(!view)return Output::Failure(view.GetError());
        const auto index=static_cast<std::uint32_t>(Entries.size());Entries.push_back({asset,std::move(address),std::move(view).Value(),{}});return Output::Success(index);
#else
        (void)context;(void)access;(void)asset;return Output::Failure("default_world.image_provider_missing","Enable the Image package and rebuild this World before using material textures.");
#endif
    }
    tye::Result<void> Read(tye::CommandRunContext& context){
#ifdef TYE_RENDER_ECS_MATERIAL_IMAGE_VIEW
        using namespace tye;std::array<std::shared_ptr<const MaterialImage>,Capacity> next{};std::array<TyeAbiHandle,Capacity> identities{};std::uint64_t bytes=0;
        for(std::size_t i=0;i<Entries.size();++i){auto& entry=Entries[i];auto borrowed=context.BorrowView(entry.View);if(!borrowed)return Result<void>::Failure(borrowed.GetError());auto view=std::move(borrowed).Value();
            auto revision=view.Revision();if(!revision)return Result<void>::Failure(revision.GetError());auto identity=view.Identity();if(!identity)return Result<void>::Failure(identity.GetError());identities[i]=identity.Value();
            if(entry.Current && entry.Current->Revision==revision.Value() && entry.Resource.Index==identity.Value().Index && entry.Resource.Generation==identity.Value().Generation)next[i]=entry.Current;
            else {auto info=view.Array<MaterialImageInfo>(TYE_IMAGE_INFO_ARRAY_ID,TYE_IMAGE_INFO_FORMAT);auto pixels=view.Array<MaterialPixelByte>(TYE_IMAGE_PIXEL_ARRAY_ID,TYE_IMAGE_PIXEL_FORMAT);
                if(!info || !pixels)return Result<void>::Failure(!info?info.GetError():pixels.GetError());auto count=info.Value().Count();auto pixelCount=pixels.Value().Count();MaterialImageInfo copiedInfo;
                if(!count || count.Value()!=1 || !pixelCount)return Result<void>::Failure("default_world.image_view_invalid","The Image View requires one info record and a bounded pixel array.");
                auto copied=info.Value().CopyTo(std::span<MaterialImageInfo>(&copiedInfo,1));if(!copied)return copied;const auto& header=copiedInfo.Value;auto valid=ValidateMaterialImage(header,pixelCount.Value(),entry.Asset,revision.Value());if(!valid)return valid;
                if(pixelCount.Value()>render::MaxResidentImageBytes-bytes)return Result<void>::Failure("default_world.image_budget","The primitive World image copies exceed their shared 128 MiB capacity.");
                auto image=NewMaterialImage(header,entry.Asset,revision.Value(),static_cast<std::size_t>(pixelCount.Value()));copied=pixels.Value().CopyBytesTo(std::as_writable_bytes(std::span(image->Pixels)));if(!copied)return copied;image->Seal();next[i]=std::move(image);
            }
            if(next[i]->Pixels.size()>render::MaxResidentImageBytes-bytes)return Result<void>::Failure("default_world.image_budget","The primitive World image copies exceed their shared 128 MiB capacity.");bytes+=next[i]->Pixels.size();
            auto released=view.Release();if(!released)return released;
        }
        for(std::size_t i=0;i<Entries.size();++i){Entries[i].Current=std::move(next[i]);Entries[i].Resource=identities[i];}return Result<void>::Success();
#else
        (void)context;return tye::Result<void>::Success();
#endif
    }
    const std::shared_ptr<const MaterialImage>& Get(std::uint32_t index)const{return Entries.at(index).Current;}
    std::size_t Count()const noexcept{return Entries.size();}
    const std::string& Address(std::uint32_t index)const{return Entries.at(index).Address;}
};
}
