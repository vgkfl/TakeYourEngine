#include "control/DefaultWorldControl.hpp"
#include "../../../Assets/DefaultWorld/ContentDefinitions.hpp"
#include <EcsScript/include/Support/tye/ecs_script/Script.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleDescriptorBuilder.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include <array>
#if __has_include("PassNative.hpp")
#include "PassNative.hpp"
#endif
namespace {
using namespace tye;
constexpr std::array Dependencies{
    abi::ModuleDependencyDescriptor{{"tye.ecs",7},{"2.0.0",5},{"3.0.0",5}},
    abi::ModuleDependencyDescriptor{{"tye.transform",13},{"4.0.0",5},{"5.0.0",5}},
    abi::ModuleDependencyDescriptor{{"tye.render",10},{"1.0.0",5},{"2.0.0",5}},
    abi::ModuleDependencyDescriptor{{"tye.window.sdl3",15},{"1.0.0",5},{"2.0.0",5}},
    abi::ModuleDependencyDescriptor{{"tye.ui",6},{"0.2.0",5},{"1.0.0",5}},
};
const scene_content::ContentSourceAuthorApi SourceInterface{
    [](const void* p,std::uint64_t high,std::uint64_t low,scene_content::ContentSourceUsage* out)noexcept{return p?workspace::ReadContentSourceUsage(static_cast<const workspace::DefaultWorldControl<false>*>(p)->Content(),high,low,out):0u;},
    [](void* p,const scene_content::ContentSourceOwners* owners,const scene_content::ContentSourceCandidate* input,scene_content::ContentSourceToken* out,abi::ModuleError* error)noexcept{return p?workspace::PrepareContentSource(static_cast<workspace::DefaultWorldControl<false>*>(p)->Content(),owners,input,out,error):0u;},
    [](const void* p,scene_content::ContentSourceToken token)noexcept{return p?workspace::ContentSourceReady(static_cast<const workspace::DefaultWorldControl<false>*>(p)->Content(),token):0u;},
    [](void* p,scene_content::ContentSourceToken token)noexcept{return p?workspace::AdoptContentSource(static_cast<workspace::DefaultWorldControl<false>*>(p)->Content(),token):0u;},
    [](void* p,scene_content::ContentSourceToken token)noexcept{return p?workspace::AbortContentSource(static_cast<workspace::DefaultWorldControl<false>*>(p)->Content(),token):0u;},
    [](void* p,scene_content::ContentSourceToken token)noexcept{return p?workspace::FinishContentSource(static_cast<workspace::DefaultWorldControl<false>*>(p)->Content(),token):0u;},
    [](const void* p,scene_content::ContentSourceImpact* output,std::uint32_t capacity,std::uint32_t* count)noexcept{return p?workspace::ReadContentSourceImpacts(static_cast<const workspace::DefaultWorldControl<false>*>(p)->Content(),output,capacity,count):0u;},
    [](const void* p,scene_content::ContentSourceToken token,void* context,std::uint32_t(*capture)(void*,const char*,std::uint64_t)noexcept,abi::ModuleError* error)noexcept{return p?workspace::ReadContentPublication(static_cast<const workspace::DefaultWorldControl<false>*>(p)->Content(),token,context,capture,error):0u;}
};
const scene_content::ContentInstanceAuthorApi InstanceInterface{
    [](const void* p,std::uint32_t first,scene_content::ContentInstanceRow* rows,std::uint32_t count,scene_content::ContentInstanceSnapshot* snapshot)noexcept{return p?workspace::ReadContentInstances(static_cast<const workspace::DefaultWorldControl<false>*>(p)->Content(),first,rows,count,snapshot):0u;},
    [](void* p,const scene_content::ContentInstanceIntent* input,scene_content::ContentInstanceReceipt* output,abi::ModuleError* error)noexcept{return p?workspace::QueueContentInstance(static_cast<workspace::DefaultWorldControl<false>*>(p)->Content(),input,output,error):0u;},
    [](void* p,const scene_content::ContentInstanceReceipt* input,abi::ModuleError* error)noexcept{return p?workspace::AcknowledgeContentInstance(static_cast<workspace::DefaultWorldControl<false>*>(p)->Content(),input,error):0u;},
    [](const void* p,const TyeEcsEntityV1* entities,scene_content::EntityAssociation* output,std::uint32_t count)noexcept{return p?workspace::ReadContentOwnership(static_cast<const workspace::DefaultWorldControl<false>*>(p)->Content(),entities,output,count):0u;}
};
const scene_content::SceneContentControlApi ContentInterface{
    [](const void* p,TyeEcsEntityV1 entity,std::uint64_t type,scene_content::EntityAssociation* out)noexcept{return p?workspace::InspectContent(static_cast<const workspace::DefaultWorldControl<false>*>(p)->Content(),entity,type,out):0u;},
    [](void* p,const scene_content::ContentEditIntent* intent)noexcept{return p?workspace::EditContent(static_cast<workspace::DefaultWorldControl<false>*>(p)->Content(),intent):0u;},
    &SourceInterface,&InstanceInterface
};
const std::array Controls{
    abi::MakeHostInjectedTypedControlDescriptor<workspace::DefaultWorldControl<false>>(scene_content::SceneContentControlApi::TyeControlType,{"Default World content",21},
        abi::ObjectScope::World,abi::ControlAccessRead|abi::ControlAccessWrite,scene_content::SceneContentControlApi::TyeInterfaceVersion,sizeof(ContentInterface),scene_content::SceneContentControlApi::TyeContractHash,&ContentInterface),
    abi::MakeHostInjectedControlDescriptor<workspace::DefaultWorldControl<true>>(MakeTypeId("tye.project.default_world.views"),{"Default Views",13},MakeTypeId("tye.project.default_world.views.v1")),
};
constexpr std::array<abi::StringView,0> Services{};
constexpr std::array<abi::DataTypeDescriptor,0> Data{};
constexpr std::array<abi::LauncherDescriptor,0> Launchers{};
constexpr std::array<abi::ResourceLoaderDescriptor,0> Loaders{};
#if defined(TYE_PROJECT_DISCOVERY_SCRIPTS)
const auto& RuntimeScripts = generated_script_data::Catalog;
#else
const ecs_script::ScriptCatalogApi RuntimeScripts{
    []() noexcept -> std::uint32_t { return 0; },
    [](std::uint32_t, TyeEcsScriptTypeV1*) noexcept -> std::uint32_t { return 0; },
};
#endif
const std::array Capabilities{
#if __has_include("PassNative.inc")
#include "PassNative.inc"
#endif
    abi::CapabilityDescriptor{ecs_script::ScriptCatalogApi::TyeCapabilityId, {"Project scripts",15},
        ecs_script::ScriptCatalogApi::TyeCapabilityVersion, sizeof(ecs_script::ScriptCatalogApi),
        ecs_script::ScriptCatalogApi::TyeCapabilityContractHash, &RuntimeScripts},
};
constexpr TyeLocationSourceDeclarationV1 LocationSource{sizeof(TyeLocationSourceDeclarationV1),1,TYE_LOCATION_SOURCE_DECLARATION_HASH,
    TYE_LOCATION_PLAN_SOURCE_ID,TYE_LOCATION_PLAN_SOURCE_HASH,1,sizeof(TyeLocationPlanSourceV1),TYE_LOCATION_PLAN_VIEW_HASH,
    1,sizeof(TyeLocationPlanViewV1),1024,8192,4,32};
const auto Descriptor=[]{
    auto d=abi::MakeRuntimeModuleDescriptor(abi::RuntimeModuleKind::Ordinary,{"tye.project.default_world",25},
        {"Default World",13},{"1.0.0",5},Dependencies,Services,Data,Controls,Launchers,Loaders,Capabilities);
    d.LocationSourceDeclaration=&LocationSource;return d;
}();
}
TYE_DEFINE_RUNTIME_MODULE(Descriptor)
