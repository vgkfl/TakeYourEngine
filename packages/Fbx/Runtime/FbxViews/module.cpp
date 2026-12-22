#include "base/ClipViewCodec.hpp"
#include "base/MeshViewCodec.hpp"
#include "base/MaterialViewCodec.hpp"
#include "base/SkinViewCodec.hpp"
#include <ModuleManager/include/Support/tye/module/RuntimeModuleDescriptorBuilder.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include <ResourceManager/include/Support/tye/resource/ResourceCatalogAuthor.hpp>
#include <array>
#include <memory>

namespace {
using namespace tye;
constexpr std::array<abi::ModuleDependencyDescriptor,0> Dependencies{};
constexpr std::array<abi::StringView,0> HostServices{};
constexpr std::array<abi::DataTypeDescriptor,0> DataTypes{};
constexpr std::array<abi::ControlDescriptor,0> Controls{};
constexpr std::array<abi::LauncherDescriptor,0> Launchers{};
constexpr std::array<abi::ResourceLoaderDescriptor,0> ResourceLoaders{};
constexpr std::array<abi::CapabilityDescriptor,0> Capabilities{};
const auto Descriptor=abi::MakeRuntimeModuleDescriptor(abi::RuntimeModuleKind::Ordinary,
    {"tye.fbx.views",13},{"FBX resource views",18},{"1.0.0",5},Dependencies,HostServices,
    DataTypes,Controls,Launchers,ResourceLoaders,Capabilities);

template<class Data,class Payload> struct ViewOwner {
    Data Encoding;
    resource_author::CatalogCodec Codec{Encoding,RuntimeTypeRequestOf<Payload>(),Encoding.Schema().Name};
    TyeResourceViewContractV1 View;
    std::uint64_t Id,Representation,Recipe;
    ViewOwner(TyeResourceViewContractV1 view,std::uint64_t id,std::uint64_t representation,std::uint64_t recipe)
        :View(view),Id(id),Representation(representation),Recipe(recipe){}
    TyeAbiResourceViewRegistrationV1 Registration() noexcept {
        TyeAbiResourceViewRegistrationV1 result{};
        result.StructSize=sizeof(result);result.ContractCount=1;result.Contracts=&View;
        result.Codec.StructSize=sizeof(result.Codec);result.Codec.CodecId=Id;
        result.Codec.Representation=Representation;result.Codec.Recipe=Recipe;result.Codec.Codec=Codec.Api();
        return result;
    }
};
struct ModuleState {
    ViewOwner<fbx_clip_view::ClipViewData,fbx_clip_view::Payload> Clip{fbx_clip_view::ClipViewContract(),TYE_FBX_CLIP_CODEC_ID,TYE_FBX_CLIP_REPRESENTATION,TYE_FBX_CLIP_RECIPE};
    ViewOwner<fbx_mesh_view::MeshViewData,fbx_mesh_view::Payload> Mesh{fbx_mesh_view::MeshViewContract(),TYE_FBX_MESH_CODEC_ID,TYE_FBX_MESH_REPRESENTATION,TYE_FBX_MESH_RECIPE};
    ViewOwner<fbx_material_view::MaterialViewData,fbx_material_view::Payload> Material{fbx_material_view::MaterialViewContract(),TYE_FBX_MATERIAL_CODEC_ID,TYE_FBX_MATERIAL_REPRESENTATION,TYE_FBX_MATERIAL_RECIPE};
    ViewOwner<fbx_skin_view::SkeletonViewData,fbx_skin_view::SkeletonPayload> Skeleton{fbx_skin_view::SkeletonViewContract(),TYE_FBX_SKELETON_CODEC_ID,TYE_FBX_SKELETON_REPRESENTATION,TYE_FBX_SKELETON_RECIPE};
    ViewOwner<fbx_skin_view::SkinViewData,fbx_skin_view::SkinPayload> Skin{fbx_skin_view::SkinViewContract(),TYE_FBX_SKIN_CODEC_ID,TYE_FBX_SKIN_REPRESENTATION,TYE_FBX_SKIN_RECIPE};
    auto Registrations() noexcept {return std::array{Clip.Registration(),Mesh.Registration(),Material.Registration(),Skeleton.Registration(),Skin.Registration()};}
};
}

TYE_RUNTIME_MODULE_EXPORT std::uint32_t TYE_ABI_CALL TYE_LoadModuleBootstrap_v1(
    const TyeModuleBootstrapV1* bootstrap,TyeModuleRootV15* module,std::uint32_t bytes,TyeAbiModuleError* error) {
    if(!TyeValidateModuleBootstrapV1(bootstrap,module,bytes) ||
        !abi::ExportRuntimeModuleC(bootstrap,module,bytes,error,Descriptor,TYE_RUNTIME_MODULE_BUILD_ID))return 0;
    const auto* host=TyeQueryModuleLoadServicesV1(bootstrap,error);
    if(!host){*module={};return 0;}
    try {
        auto state=std::make_unique<ModuleState>();
        TyeAbiResourceViewProviderHostV1 provider{};
        TyeAbiHostExtensionRequest request{};
        request.StructSize=sizeof(request);request.MinimumVersion=TYE_ABI_RESOURCE_VIEW_VERSION;
        request.MinimumStructSize=sizeof(provider);request.Scope=TYE_ABI_HOST_SCOPE_MODULE_LOAD;
        request.InterfaceId=TYE_ABI_RESOURCE_VIEW_PROVIDER_ID;request.ContractHash=TYE_ABI_RESOURCE_VIEW_PROVIDER_HASH;
        if(!host->Extensions.QueryExtension || !host->Extensions.QueryExtension(host->Extensions.Context,
            &request,&provider,sizeof(provider),error) || provider.StructSize<sizeof(provider) ||
            provider.InterfaceVersion!=TYE_ABI_RESOURCE_VIEW_VERSION || provider.InterfaceId!=TYE_ABI_RESOURCE_VIEW_PROVIDER_ID ||
            provider.ContractHash!=TYE_ABI_RESOURCE_VIEW_PROVIDER_HASH || provider.Scope!=TYE_ABI_HOST_SCOPE_MODULE_LOAD ||
            provider.Lifetime!=TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK || !provider.Context || !provider.Register) {
            *module={};return 0;
        }
        for(const auto& registration:state->Registrations())
            if(!provider.Register(provider.Context,&registration,error)){*module={};return 0;}
        module->Instance=state.release();module->Destroy=[](void* p){delete static_cast<ModuleState*>(p);};
        return 1;
    } catch(...) {
        *module={};abi::SetCAbiModuleError(error,"fbx.views_allocation_failed","FBX resource view owner allocation failed.");return 0;
    }
}
