#pragma once
#include <SceneDocument/include/Interface/tye/scene_document/ContentResourceView.hpp>
#include <SceneDocument/include/Support/tye/scene_document/ContentJson.hpp>
#include <SceneDocument/include/Support/tye/scene_document/DataAssetDocument.hpp>
#include <ResourceManager/include/Support/tye/resource/ResourceCatalogAuthor.hpp>
#include <ResourceManager/include/Interface/tye/resource/ResourceViewCApi.h>
#include <type_traits>

namespace tye::scene_document {
template<class Tag>struct PortableValuePayload final {std::shared_ptr<const std::string> Text;};
using ContentPayload=PortableValuePayload<ContentResource>;
using DataAssetPayload=PortableValuePayload<DataAssetResource>;
template<class Tag>class PortableValueCodec final:public IResourceData {
    using ContentPayload=PortableValuePayload<Tag>;
    static bool Storage(ResourceObjectStorage storage)noexcept{return storage.Data && storage.Size>=sizeof(ContentPayload) && storage.Alignment>=alignof(ContentPayload) &&
        reinterpret_cast<std::uintptr_t>(storage.Data)%alignof(ContentPayload)==0;}
public:
    TypeId Type()const noexcept override{return MakeTypeId(Tag::TyeStableTypeName);}
    ResourceSchemaView Schema()const noexcept override{
        constexpr auto layout=std::is_same_v<Tag,DataAssetResource>?MakeTypeId("tye.data_asset.document.text.encoding.v1;canonical-value-record"):MakeTypeId("tye.content.document.text.encoding.v1;canonical-utf8");
        return {{Tag::TyeStableTypeName,std::strlen(Tag::TyeStableTypeName)},1,layout,nullptr,0,{1,layout,0,ResourceSerializationPortability::Portable}};
    }
    std::size_t Size()const noexcept override{return sizeof(ContentPayload);}
    std::size_t Alignment()const noexcept override{return alignof(ContentPayload);}
    std::uint32_t Serialize(const void* object,ResourceWriter& writer,ResourceModuleError*)const noexcept override{
        if(!object)return 0;const auto& payload=*static_cast<const ContentPayload*>(object);
        return payload.Text && writer.WriteBytes(payload.Text->data(),payload.Text->size());
    }
    std::uint32_t Deserialize(ResourceReader& reader,ResourceObjectStorage storage,ResourceModuleError* error)const noexcept override{
        if(!Storage(storage) || reader.SourceSchemaVersion()!=1 || !reader.Remaining() || reader.Remaining()>MaxEncodedBytes){SetResourceModuleError(error,"content.decode_invalid","Invalid content resource extent, schema or storage.");return 0;}
        try{
            std::string bytes(reader.Remaining(),'\0');if(!reader.ReadBytes(bytes.data(),bytes.size()))return 0;
            auto canonical=[&]()->Result<std::string>{if constexpr(std::is_same_v<Tag,DataAssetResource>){auto document=DecodeDataAsset(bytes);return document?EncodeDataAsset(std::move(document).Value()):Result<std::string>::Failure(document.GetError());}
                else {auto document=DecodeContentText(bytes);return document?EncodeContentText(std::move(document).Value()):Result<std::string>::Failure(document.GetError());}}();
            if(!canonical){SetResourceModuleError(error,canonical.GetError().Code(),canonical.GetError().Message());return 0;}
            std::construct_at(static_cast<ContentPayload*>(storage.Data),ContentPayload{std::make_shared<const std::string>(std::move(canonical).Value())});return 1;
        }catch(...){SetResourceModuleError(error,"content.decode_allocation_failed","Content resource candidate could not be retained.");return 0;}
    }
    std::uint32_t CopyConstruct(const void* object,ResourceObjectStorage storage,ResourceModuleError*)const noexcept override{
        if(!object || !Storage(storage))return 0;
        std::construct_at(static_cast<ContentPayload*>(storage.Data),*static_cast<const ContentPayload*>(object));return 1;
    }
    std::uint32_t MoveConstruct(void* object,ResourceObjectStorage storage,ResourceModuleError* error)const noexcept override{return CopyConstruct(object,storage,error);}
    void Destroy(void* object)const noexcept override{if(object)std::destroy_at(static_cast<ContentPayload*>(object));}
};
using ContentCodec=PortableValueCodec<ContentResource>;
using DataAssetCodec=PortableValueCodec<DataAssetResource>;
template<class Tag>struct PortableValueResources final {
    using ContentPayload=PortableValuePayload<Tag>;
    static constexpr bool Data=std::is_same_v<Tag,DataAssetResource>;
    static constexpr TypeId Array=Data?DataAssetTextArray:ContentTextArray;
    PortableValueCodec<Tag> Encoding;
    resource_author::CatalogCodec Adapter{Encoding,RuntimeTypeRequestOf<ContentPayload>(),Encoding.Schema().Name};
    TyeResourceViewContractV1 View{};
    PortableValueResources(){
        View.StructSize=sizeof(View);View.ArrayCount=1;View.Key={Data?DataAssetViewId:ContentViewId,Data?DataAssetViewLayout:ContentViewLayout,1,0};
        View.Arrays[0]={Array,ContentTextFormat,1,1};
        View.Export=[](void*,const void* object,TyeResourceViewExportV1* output,TyeResourceError*)noexcept->std::uint32_t{
            if(!object || !output || output->StructSize<sizeof(*output))return 0;
            const auto& payload=*static_cast<const ContentPayload*>(object);if(!payload.Text)return 0;
            auto* guard=new(std::nothrow) std::shared_ptr<const std::string>(payload.Text);if(!guard)return 0;
            *output={};output->StructSize=sizeof(*output);output->ArrayCount=1;output->Guard=guard;
            output->Arrays[0]={{Array,ContentTextFormat,1,1},payload.Text->data(),payload.Text->size(),payload.Text->size(),1};return 1;
        };
        View.ReleaseGuard=[](void*,void* guard)noexcept{delete static_cast<std::shared_ptr<const std::string>*>(guard);};
    }
    TyeAbiResourceViewRegistrationV1 Registration()noexcept{
        TyeAbiResourceViewRegistrationV1 registration{};registration.StructSize=sizeof(registration);registration.ContractCount=1;registration.Contracts=&View;
        registration.Codec.StructSize=sizeof(registration.Codec);registration.Codec.CodecId=Data?DataAssetCodecId:ContentCodecId;registration.Codec.Representation=Data?DataAssetRepresentation:ContentRepresentation;registration.Codec.Recipe=Data?DataAssetRecipe:ContentRecipe;registration.Codec.Codec=Adapter.Api();
        return registration;
    }
    bool Register(const TyeAbiModuleLoadHost& host,TyeAbiModuleError* error)noexcept{
        TyeAbiResourceViewProviderHostV1 provider{};TyeAbiHostExtensionRequest request{};
        request.StructSize=sizeof(request);request.MinimumVersion=TYE_ABI_RESOURCE_VIEW_VERSION;request.MinimumStructSize=sizeof(provider);request.Scope=TYE_ABI_HOST_SCOPE_MODULE_LOAD;
        request.InterfaceId=TYE_ABI_RESOURCE_VIEW_PROVIDER_ID;request.ContractHash=TYE_ABI_RESOURCE_VIEW_PROVIDER_HASH;
        if(!host.Extensions.QueryExtension || !host.Extensions.QueryExtension(host.Extensions.Context,&request,&provider,sizeof(provider),error) ||
            provider.StructSize<sizeof(provider) || provider.InterfaceVersion!=TYE_ABI_RESOURCE_VIEW_VERSION || provider.InterfaceId!=request.InterfaceId || provider.ContractHash!=request.ContractHash ||
            provider.Scope!=request.Scope || provider.Lifetime!=TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK || !provider.Context || !provider.Register)return false;
        const auto registration=Registration();
        return provider.Register(provider.Context,&registration,error)!=0;
    }
};
using ContentResources=PortableValueResources<ContentResource>;
using DataAssetResources=PortableValueResources<DataAssetResource>;
struct DocumentResources final {
    ContentResources Content;
    DataAssetResources Data;
    bool Register(const TyeAbiModuleLoadHost& host,TyeAbiModuleError* error)noexcept{return Content.Register(host,error) && Data.Register(host,error);}
};
} // namespace tye::scene_document
