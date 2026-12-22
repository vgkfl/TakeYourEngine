#include "base/SceneDocumentWorld.hpp"
#include "base/ContentResources.hpp"
#include <ResourceManager/include/Support/tye/resource/ResourceImporterAuthor.hpp>

#include <ModuleManager/include/Support/tye/module/RuntimeModuleDescriptorBuilder.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include <SceneDocument/include/Interface/tye/scene_document/SceneDocumentControlApi.hpp>

#include <array>
#include <stdexcept>

namespace {

using namespace tye;

class SceneDocumentControl final {
public:
    explicit SceneDocumentControl(const abi::ObjectHostContext& context)
        : _world(context.World) {
        if (!_world.IsValid())
            throw std::invalid_argument("SceneDocument requires a World");
    }

    std::uint32_t BindControl(const abi::ControlBindContext& context,
                              abi::ModuleError*) noexcept {
        return context.Scope == abi::ObjectScope::World &&
                       context.World == _world ? 1u : 0u;
    }
    std::uint32_t PrepareQuiesce(const abi::ObjectQuiesceContext&,
                                 abi::ModuleError*) noexcept { return 1; }
    std::uint32_t CommitQuiesce(abi::QuiesceTransactionHandle,
                                abi::ModuleError*) noexcept {
        _document.Reset();
        return 1;
    }
    std::uint32_t AbortQuiesce(abi::QuiesceTransactionHandle,
                               abi::ModuleError*) noexcept { return 1; }

    scene_document::World& Domain() noexcept { return _document; }

private:
    WorldHandle _world;
    scene_document::World _document;
};

const scene_document::SceneDocumentControlApi SceneDocumentInterface{
    [](void* instance, const scene_document::DocumentInput* input) noexcept
        -> std::uint32_t {
        return instance ? static_cast<SceneDocumentControl*>(instance)->Domain().Replace(input)
                        : scene_document::Invalid;
    },
    [](void* instance, const std::uint8_t* bytes, std::uint32_t size) noexcept
        -> std::uint32_t {
        return instance ? static_cast<SceneDocumentControl*>(instance)->Domain().Import(bytes, size)
                        : scene_document::Invalid;
    },
    [](void* instance, scene_document::SnapshotInfo* info) noexcept
        -> std::uint32_t {
        return instance ? static_cast<SceneDocumentControl*>(instance)->Domain().Describe(info)
                        : scene_document::Invalid;
    },
    [](void* instance, std::uint8_t* bytes, std::uint32_t capacity,
       scene_document::SnapshotInfo* info) noexcept -> std::uint32_t {
        return instance ? static_cast<SceneDocumentControl*>(instance)->Domain().Export(
                              bytes, capacity, info)
                        : scene_document::Invalid;
    },
};

constexpr std::array<abi::ModuleDependencyDescriptor, 0> Dependencies{};
constexpr std::array<abi::StringView, 0> HostServices{};
constexpr std::array<abi::DataTypeDescriptor, 0> DataTypes{};
const std::array Controls{
    abi::MakeHostInjectedTypedControlDescriptor<SceneDocumentControl>(
        scene_document::SceneDocumentControlApi::TyeControlType,
        {"Scene Document World Control", sizeof("Scene Document World Control") - 1},
        abi::ObjectScope::World,
        abi::ControlAccessWrite,
        scene_document::SceneDocumentControlApi::TyeInterfaceVersion,
        sizeof(scene_document::SceneDocumentControlApi),
        scene_document::SceneDocumentControlApi::TyeContractHash,
        &SceneDocumentInterface),
};
constexpr std::array<abi::LauncherDescriptor, 0> Launchers{};
constexpr std::array<abi::ResourceLoaderDescriptor, 0> ResourceLoaders{};
constexpr std::array<abi::CapabilityDescriptor, 0> Capabilities{};

const auto Descriptor = abi::MakeRuntimeModuleDescriptor(
    abi::RuntimeModuleKind::Ordinary,
    {"tye.scene_document", sizeof("tye.scene_document") - 1},
    {"SceneDocument", sizeof("SceneDocument") - 1},
    {"0.1.0", sizeof("0.1.0") - 1},
    Dependencies, HostServices, DataTypes, Controls,
    Launchers, ResourceLoaders, Capabilities);

} // namespace

TYE_RUNTIME_MODULE_EXPORT std::uint32_t TYE_ABI_CALL TYE_LoadModuleBootstrap_v1(
    const TyeModuleBootstrapV1* bootstrap,TyeModuleRootV15* module,std::uint32_t bytes,TyeAbiModuleError* error){
    if(!TyeValidateModuleBootstrapV1(bootstrap,module,bytes) || !abi::ExportRuntimeModuleC(bootstrap,module,bytes,error,Descriptor,TYE_RUNTIME_MODULE_BUILD_ID))return 0;
    const auto* host=TyeQueryModuleLoadServicesV1(bootstrap,error);if(!host){*module={};return 0;}
    try{auto resources=std::make_unique<scene_document::DocumentResources>();if(!resources->Register(*host,error)){*module={};return 0;}
        module->Instance=resources.release();module->Destroy=[](void* p){delete static_cast<scene_document::DocumentResources*>(p);};return 1;
    }catch(...){*module={};abi::SetCAbiModuleError(error,"content.resource_allocation_failed","Content resource provider could not be retained.");return 0;}
}

TYE_RESOURCE_EXPORT std::uint32_t TYE_RESOURCE_CALL TYE_GetResourceCatalogV1(TyeResourceCatalogV1* output,TyeResourceError* error)noexcept{
    static const scene_document::ContentCodec codec;
    static const scene_document::DataAssetCodec data;
    static const std::array entries{resource_author::LocalCatalogEntry{&codec,RuntimeTypeRequestOf<scene_document::ContentPayload>(),codec.Schema().Name},resource_author::LocalCatalogEntry{&data,RuntimeTypeRequestOf<scene_document::DataAssetPayload>(),data.Schema().Name}};
    return resource_author::Catalog<2>::Publish(output,error,{"tye.content.catalog",19},{"tye-content-text-1",18},entries);
}
TYE_RESOURCE_EXPORT std::uint32_t TYE_RESOURCE_CALL TYE_GetResourceImporterV1(TyeResourceImporterV1* output,TyeResourceError* error)noexcept{
    if(!output || output->StructSize<sizeof(*output)){SetResourceModuleError(error,"content.importer_output_invalid","A complete importer output is required.");return 0;}
    static constexpr TyeResourceString extensions[]{{".scene",6},{".prefab",7},{".tyedata",8}};
    *output={sizeof(*output),TYE_RESOURCE_IMPORTER_VERSION,TYE_RESOURCE_IMPORTER_HASH,nullptr,
        {"tye.content.assets",18},{"tye-content-text-1",18},{"1.0.0",5},extensions,3,0,
        [](void*,const TyeResourceImportRequestV1* request,const TyeResourceImportSinkV1* sink,TyeResourceError* e)noexcept->std::uint32_t{
            try{
                if(!request || !sink || request->StructSize<sizeof(*request) || request->InterfaceVersion!=TYE_RESOURCE_IMPORTER_VERSION ||
                    sink->StructSize<sizeof(*sink) || sink->InterfaceVersion!=TYE_RESOURCE_IMPORTER_VERSION || !request->SourceContents.Data ||
                    !request->SourceContents.Size || request->SourceContents.Size>scene_document::MaxEncodedBytes || !resource_boundary::Text(request->RelativePath))return 0;
                auto settings=resource_author::ImportSettings(*request,"tye.content.assets",{});
                if(!settings){SetResourceModuleError(e,settings.GetError().Code(),settings.GetError().Message());return 0;}
                if(resource_author::Cancelled(*request)){SetResourceModuleError(e,"resource.import_cancelled","Content import was cancelled.");return 0;}
                std::string path(resource_author::Text(request->RelativePath));for(char& c:path)if(c>='A'&&c<='Z')c+=char('a'-'A');
                if(path.ends_with(".tyedata")){
                    auto document=scene_document::DecodeDataAsset({static_cast<const char*>(request->SourceContents.Data),request->SourceContents.Size});if(!document){SetResourceModuleError(e,document.GetError().Code(),document.GetError().Message());return 0;}
                    auto bytes=scene_document::EncodeDataAsset(std::move(document).Value());if(!bytes)return 0;
                    scene_document::DataAssetPayload payload{std::make_shared<const std::string>(std::move(bytes).Value())};scene_document::DataAssetCodec codec;
                    return resource_author::AddEncoded(*sink,"Data",codec,&payload,e);
                }
                const bool scene=path.ends_with(".scene"),prefab=path.ends_with(".prefab");if(!scene && !prefab)return 0;
                auto document=scene_document::DecodeContentText({static_cast<const char*>(request->SourceContents.Data),request->SourceContents.Size});
                if(!document){SetResourceModuleError(e,document.GetError().Code(),document.GetError().Message());return 0;}
                if(document.Value().Kind!=(scene?scene_document::Scene:scene_document::Prefab)){SetResourceModuleError(e,"content.source_kind_mismatch","Content extension differs from its document kind.");return 0;}
                auto bytes=scene_document::EncodeContentText(std::move(document).Value());if(!bytes)return 0;
                scene_document::ContentPayload payload{std::make_shared<const std::string>(std::move(bytes).Value())};scene_document::ContentCodec codec;
                return resource_author::AddEncoded(*sink,"Content",codec,&payload,e);
            }catch(...){SetResourceModuleError(e,"content.import_allocation_failed","Content import candidate could not be retained.");return 0;}
        },[](void*)noexcept{}};
    return 1;
}
