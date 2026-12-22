#include "AssetResources.hpp"
#include <ResourceManager/include/Support/tye/resource/ResourceImporterAuthor.hpp>
#include <new>

namespace tye::render {
namespace {
static_assert(sizeof(ShaderData)==152 && alignof(ShaderData)==8);
static_assert(sizeof(AssetIdentityReference)==144 && sizeof(MaterialParameters)==76 && sizeof(MaterialData)==2392 && alignof(MaterialData)==8);
static_assert(offsetof(MaterialData,Parameters)==152 && offsetof(MaterialData,Textures)==232 &&
              offsetof(MaterialData,Alpha)==1096 && offsetof(MaterialData,DoubleSided)==1100);
static_assert(std::is_standard_layout_v<ShaderData> && std::is_trivially_copyable_v<ShaderData> &&
              std::is_standard_layout_v<MaterialData> && std::is_trivially_copyable_v<MaterialData>);
template<class Data>
TyeResourceViewContractV1 View(TypeId id,TypeId layout) {
    TyeResourceViewContractV1 view{};view.StructSize=sizeof(view);view.ArrayCount=1;
    view.Key={id,layout,std::is_same_v<Data,ShaderData>?AssetViewVersion:MaterialViewVersion,0};
    view.Arrays[0]={AssetRecordId,layout,sizeof(Data),alignof(Data)};
    view.Export=[](void*,const void* object,TyeResourceViewExportV1* output,TyeResourceError*) noexcept->std::uint32_t {
        if(!object||!output||output->StructSize<sizeof(*output))return 0;
        auto* copy=new(std::nothrow) Data(*static_cast<const Data*>(object));if(!copy)return 0;
        constexpr auto layout=std::is_same_v<Data,ShaderData>?ShaderViewLayout:MaterialViewLayout;
        *output={};output->StructSize=sizeof(*output);output->ArrayCount=1;output->Guard=copy;
        output->Arrays[0]={{AssetRecordId,layout,sizeof(Data),alignof(Data)},copy,sizeof(Data),1,sizeof(Data)};
        return 1;
    };
    view.ReleaseGuard=[](void*,void* guard) noexcept {delete static_cast<Data*>(guard);};return view;
}
class Reader final:public ResourceReader {
    const std::byte* _data;std::size_t _size,_offset=0;std::uint32_t _version;
public:
    explicit Reader(TyeResourceBytes b,std::uint32_t version):_data(static_cast<const std::byte*>(b.Data)),_size(b.Size),_version(version){}
    bool ReadBytes(void* p,std::size_t size) noexcept override {
        if(size>Remaining())return false;
        if(size)std::memcpy(p,_data+_offset,size);_offset+=size;return true;
    }
    std::size_t Remaining() const noexcept override{return _size-_offset;}
    std::uint32_t SourceSchemaVersion() const noexcept override{return _version;}
};
template<class Data>
std::uint32_t ImportAsset(const TyeResourceImportRequestV1& r,const TyeResourceImportSinkV1& sink,TyeResourceError* error) {
    AssetCodec<Data> codec;
    Data data{};
    if constexpr (std::is_same_v<Data,ShaderData>) {
        const auto input = std::string_view(static_cast<const char*>(r.SourceContents.Data),r.SourceContents.Size);
        auto decoded = DecodeShaderSource(input);
        if (!decoded) {
            SetResourceModuleError(error,decoded.GetError().Code(),decoded.GetError().Message());
            return 0;
        }
        data = decoded.Value();
    } else {
        Reader reader(r.SourceContents,2);
        if(!codec.Deserialize(reader,{&data,sizeof(data),alignof(Data)},error))return 0;
    }
    if(resource_author::Cancelled(r)) {
        SetResourceModuleError(error,"resource.import_cancelled","Render asset import cancelled.");return 0;
    }
    return resource_author::AddEncoded(sink,std::is_same_v<Data,ShaderData>?"Shader":"Material",codec,&data,error);
}
} // namespace
AssetResources::AssetResources():ShaderView(View<ShaderData>(ShaderViewId,ShaderViewLayout)),
    MaterialView(View<MaterialData>(MaterialViewId,MaterialViewLayout)){}
bool AssetResources::Register(const TyeAbiModuleLoadHost& host,TyeAbiModuleError* error) noexcept {
    TyeAbiResourceViewProviderHostV1 provider{};TyeAbiHostExtensionRequest request{};
    request.StructSize=sizeof(request);request.MinimumVersion=TYE_ABI_RESOURCE_VIEW_VERSION;
    request.MinimumStructSize=sizeof(provider);request.Scope=TYE_ABI_HOST_SCOPE_MODULE_LOAD;
    request.InterfaceId=TYE_ABI_RESOURCE_VIEW_PROVIDER_ID;request.ContractHash=TYE_ABI_RESOURCE_VIEW_PROVIDER_HASH;
    if(!host.Extensions.QueryExtension || !host.Extensions.QueryExtension(host.Extensions.Context,&request,&provider,sizeof(provider),error) ||
        provider.StructSize<sizeof(provider)||provider.InterfaceVersion!=TYE_ABI_RESOURCE_VIEW_VERSION||
        provider.InterfaceId!=request.InterfaceId||provider.ContractHash!=request.ContractHash||
        provider.Scope!=request.Scope||provider.Lifetime!=TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK||!provider.Context||!provider.Register)return false;
    for(unsigned i=0;i<2;++i) {
        TyeAbiResourceViewRegistrationV1 registration{};registration.StructSize=sizeof(registration);registration.ContractCount=1;
        registration.Codec.StructSize=sizeof(registration.Codec);
        registration.Codec.CodecId=i?MaterialCodecId:ShaderCodecId;
        registration.Codec.Representation=AssetRepresentation;registration.Codec.Recipe=AssetRecipe;
        registration.Codec.Codec=i?MaterialAdapter.Api():ShaderAdapter.Api();registration.Contracts=i?&MaterialView:&ShaderView;
        if(!provider.Register(provider.Context,&registration,error))return false;
    }
    return true;
}
} // namespace tye::render

TYE_RESOURCE_EXPORT std::uint32_t TYE_RESOURCE_CALL TYE_GetResourceCatalogV1(
    TyeResourceCatalogV1* output,TyeResourceError* error) noexcept {
    static const tye::render::ShaderCodec shader;
    static const tye::render::MaterialCodec material;
    static const std::array entries{
        tye::resource_author::LocalCatalogEntry{&shader,tye::RuntimeTypeRequestOf<tye::render::ShaderData>(),shader.Schema().Name},
        tye::resource_author::LocalCatalogEntry{&material,tye::RuntimeTypeRequestOf<tye::render::MaterialData>(),material.Schema().Name}};
    return tye::resource_author::Catalog<2>::Publish(output,error,{"tye.render.catalog",18},{"tye-render-assets-1",19},entries);
}
TYE_RESOURCE_EXPORT std::uint32_t TYE_RESOURCE_CALL TYE_GetResourceImporterV1(
    TyeResourceImporterV1* output,TyeResourceError* error) noexcept {
    if(!output||output->StructSize<sizeof(*output)) {
        tye::SetResourceModuleError(error,"render.asset_host_invalid","Render importer output is incomplete.");return 0;
    }
    static constexpr TyeResourceString extensions[]{{".shader",7},{".material",9}};
    *output={sizeof(*output),TYE_RESOURCE_IMPORTER_VERSION,TYE_RESOURCE_IMPORTER_HASH,nullptr,
        {"tye.render.assets",17},{"tye-render-assets-1",19},{"1.0.0",5},extensions,2,0,
        [](void*,const TyeResourceImportRequestV1* request,const TyeResourceImportSinkV1* sink,TyeResourceError* e) noexcept->std::uint32_t {
            if(!request||!sink||request->StructSize<sizeof(*request)||request->InterfaceVersion!=TYE_RESOURCE_IMPORTER_VERSION||
                !request->SourceContents.Data||request->SourceContents.Size>4096||
                sink->StructSize<sizeof(*sink)||sink->InterfaceVersion!=TYE_RESOURCE_IMPORTER_VERSION||
                !tye::resource_boundary::Text(request->RelativePath)) {
                tye::SetResourceModuleError(e,"render.asset_request_invalid","Render asset request is invalid.");return 0;
            }
            if(tye::resource_author::Cancelled(*request)) {
                tye::SetResourceModuleError(e,"resource.import_cancelled","Render asset import cancelled.");return 0;
            }
            auto settings=tye::resource_author::ImportSettings(*request,"tye.render.assets",{});
            if(!settings){tye::SetResourceModuleError(e,settings.GetError().Code(),settings.GetError().Message());return 0;}
            const auto path=tye::resource_author::Text(request->RelativePath);
            const auto extension=[&](std::string_view suffix) noexcept {
                if(path.size()<suffix.size())return false;
                const auto tail=path.substr(path.size()-suffix.size());
                for(std::size_t i=0;i<tail.size();++i){
                    const char lower=tail[i]>='A'&&tail[i]<='Z'?tail[i]+('a'-'A'):tail[i];
                    if(lower!=suffix[i])return false;
                }
                return true;
            };
            if(extension(".shader"))return tye::render::ImportAsset<tye::render::ShaderData>(*request,*sink,e);
            if(extension(".material"))return tye::render::ImportAsset<tye::render::MaterialData>(*request,*sink,e);
            tye::SetResourceModuleError(e,"render.asset_extension_invalid","Expected .shader or .material.");return 0;
        },[](void*) noexcept {}};
    return 1;
}
