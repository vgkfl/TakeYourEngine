#include "control/RenderControls.hpp"
#include "base/AssetResources.hpp"
#include <Render/include/Interface/tye/render/RenderDispatchApi.hpp>

#include <ModuleManager/include/Support/tye/module/RuntimeModuleDescriptorBuilder.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <vector>

namespace {

namespace abi = tye::abi;

using tye::render::RenderDispatchToken;
using tye::render::RenderControl;
using tye::render::RenderDispatchControl;
using tye::render::Status;

const tye::render::RenderSourceAuthorApi SourceAuthorInterface{
    sizeof(tye::render::RenderSourceAuthorApi),tye::render::RenderSourceAuthorApi::Version,tye::render::RenderSourceAuthorApi::Contract,
    [](void* instance,const tye::render::SourceView* input,tye::module::ClientRetirementToken* owner,abi::QuiesceTransactionHandle gate,tye::render::SourceAuthorToken* output)noexcept{
        return instance && input && input->StructSize==sizeof(*input) && output?static_cast<RenderControl*>(instance)->Scene().PrepareSource(*input,owner,gate,*output):Status::Invalid;
    },
    [](const void* instance,tye::render::SourceAuthorToken token)noexcept{return instance && const_cast<RenderControl*>(static_cast<const RenderControl*>(instance))->Scene().SourceReady(token)?1u:0u;},
    [](void* instance,tye::render::SourceAuthorToken token)noexcept{return instance && static_cast<RenderControl*>(instance)->Scene().AdoptSource(token)?1u:0u;},
    [](void* instance,tye::render::SourceAuthorToken token)noexcept{return instance && static_cast<RenderControl*>(instance)->Scene().AbortSource(token)?1u:0u;},
    [](void* instance,tye::render::SourceAuthorToken token)noexcept{return instance && static_cast<RenderControl*>(instance)->Scene().FinishSource(token)?1u:0u;}
};
const tye::render::RenderControlApi RenderInterface{
    [](void* instance, const tye::render::Frame* frame,
       tye::render::Ticket* ticket) noexcept -> tye::render::Status {
        return instance && frame && ticket
            ? static_cast<RenderControl*>(instance)->Diagnostic([&](auto& backend) {
                return backend.Submit(*frame, *ticket); })
            : tye::render::Status::Invalid;
    },
    [](void* instance, tye::render::Ticket ticket,
       tye::render::Completion* result) noexcept -> tye::render::Status {
        return instance && result
            ? static_cast<RenderControl*>(instance)->Diagnostic([&](auto& backend) {
                return backend.Poll(ticket, *result); })
            : tye::render::Status::Invalid;
    },
    [](void* instance, tye::render::Ticket ticket) noexcept -> tye::render::Status {
        return instance
            ? static_cast<RenderControl*>(instance)->Diagnostic([&](auto& backend) {
                return backend.Release(ticket); })
            : tye::render::Status::Invalid;
    },
    [](void* instance, const tye::render::ImageView* image,
       tye::render::ImageHandle* handle) noexcept -> tye::render::Status {
        return instance && image && handle
            ? static_cast<RenderControl*>(instance)->Diagnostic([&](auto& backend) {
                return backend.UploadImage(*image, *handle); })
            : tye::render::Status::Invalid;
    },
    [](void* instance, tye::render::ImageHandle handle) noexcept -> tye::render::Status {
        return instance
            ? static_cast<RenderControl*>(instance)->Diagnostic([&](auto& backend) {
                return backend.ReleaseImage(handle); })
            : tye::render::Status::Invalid;
    },
    [](void* instance, const tye::render::ResidentMeshView* mesh,
       tye::render::MeshHandle* handle) noexcept -> tye::render::Status {
        return instance && mesh && handle
            ? static_cast<RenderControl*>(instance)->Diagnostic([&](auto& backend) {
                return backend.UploadMesh(*mesh, *handle); })
            : tye::render::Status::Invalid;
    },
    [](void* instance, tye::render::MeshHandle handle) noexcept -> tye::render::Status {
        return instance
            ? static_cast<RenderControl*>(instance)->Diagnostic([&](auto& backend) {
                return backend.ReleaseMesh(handle); })
            : tye::render::Status::Invalid;
    },
    [](void* instance, const tye::render::ImageView* image,
       tye::module::ClientRetirementToken* owner,
       tye::render::ImageHandle* handle) noexcept -> tye::render::Status {
        return instance && image && owner && handle
            ? static_cast<RenderControl*>(instance)->Diagnostic([&](auto& backend) {
                return backend.UploadImage(*image, *handle, owner); })
            : tye::render::Status::Invalid;
    },
    [](void* instance, const tye::render::ResidentMeshView* mesh,
       tye::module::ClientRetirementToken* owner,
       tye::render::MeshHandle* handle) noexcept -> tye::render::Status {
        return instance && mesh && owner && handle
            ? static_cast<RenderControl*>(instance)->Diagnostic([&](auto& backend) {
                return backend.UploadMesh(*mesh, *handle, owner); })
            : tye::render::Status::Invalid;
    },
    [](void* instance, const tye::render::SourceView* view,
       tye::module::ClientRetirementToken* owner,
       tye::render::SourceHandle* handle) noexcept {
        return instance && view && handle
            ? static_cast<RenderControl*>(instance)->Scene().Register(*view, owner, *handle)
            : tye::render::Status::Invalid;
    },
    [](void* instance, const tye::render::View* view) noexcept {
        return instance && view
            ? static_cast<RenderControl*>(instance)->Scene().PublishView(*view)
            : tye::render::Status::Invalid;
    },
    [](void* instance, const tye::render::Surface* surface,
       std::uint64_t viewIdentity,
       tye::render::Presentation* result) noexcept {
        return instance && surface && result
            ? static_cast<RenderControl*>(instance)->Scene().Present(
                *surface, viewIdentity, *result)
            : tye::render::Status::Invalid;
    },
    [](void* instance) noexcept {
        return instance ? static_cast<RenderControl*>(instance)->Scene().Drain()
                        : tye::render::Status::Invalid;
    },
    [](void* instance, std::uint64_t viewIdentity,
       const tye::render::OverlayView* overlay) noexcept {
        return instance && overlay
            ? static_cast<RenderControl*>(instance)->Scene().PublishOverlay(
                viewIdentity, *overlay)
            : tye::render::Status::Invalid;
    },
    [](void* instance, RenderDispatchToken* output) noexcept {
        if (output) *output = {};
        return instance && output
            ? static_cast<RenderControl*>(instance)->ReadDispatchToken(*output)
            : Status::Invalid;
    },
    [](void* instance, std::uint64_t identity, const tye::render::ViewRestrictions* restrictions) noexcept {
        return instance && restrictions ? static_cast<RenderControl*>(instance)->Scene().PublishViewRestrictions(
            identity, *restrictions) : Status::Invalid;
    },
    [](void* instance, std::uint64_t identity, float x, float y, tye::render::InstanceTarget* output) noexcept {
        return instance && output ? static_cast<RenderControl*>(instance)->Scene().PickPrepared(
            identity, x, y, *output) : Status::Invalid;
    },
    [](void* instance, const tye::render::LightingView* view) noexcept {
        return instance && view ? static_cast<RenderControl*>(instance)->Scene().PublishLighting(*view)
                                : Status::Invalid;
    },
    [](void* instance, tye::render::WorldRenderId* output) noexcept {
        if (output) *output = {};
        return instance && output
            ? static_cast<RenderControl*>(instance)->ReadRenderId(*output) : Status::Invalid;
    },
    [](void* instance, const tye::render::PreparedSnapshot* input) noexcept {
        return instance && input
            ? static_cast<RenderControl*>(instance)->Scene().PublishSnapshot(*input) : Status::Invalid;
    },
    [](void* instance, tye::render::ResourceStats* output) noexcept {
        return instance && output
            ? static_cast<RenderControl*>(instance)->Scene().ReadResourceStats(*output) : Status::Invalid;
    },
    [](void* instance,const tye::render::GpuGraphView* input) noexcept {
        return instance && input?static_cast<RenderControl*>(instance)->Scene().PublishGpuGraph(*input):Status::Invalid;
    },
    [](void* instance,tye::render::GpuGraphInfo* output) noexcept {
        return instance && output?static_cast<RenderControl*>(instance)->Scene().ReadGpuGraph(*output):Status::Invalid;
    },
    [](void* instance,std::uint64_t view,const tye::render::DirectionalShadow* input) noexcept {
        return instance && input?static_cast<RenderControl*>(instance)->Scene().PublishShadow(view,*input):Status::Invalid;
    },
    [](const void* instance, const tye::render::SourceInspectionRequest* input,
       tye::render::SourceInspection* output) noexcept {
        return instance && input && output
            ? const_cast<RenderControl*>(static_cast<const RenderControl*>(instance))->Scene().InspectSource(*input, *output)
            : Status::Invalid;
    },
    [](const void* instance, const tye::render::MaterialAssetInspectionRequest* input,
       tye::render::MaterialAssetInspection* output) noexcept {
        return instance && input && output
            ? const_cast<RenderControl*>(static_cast<const RenderControl*>(instance))->Scene().InspectMaterialAsset(*input, *output)
            : Status::Invalid;
    },
    [](void* instance,std::uint64_t identity,const tye::render::UiDrawData* data) noexcept {
        return instance && data?static_cast<RenderControl*>(instance)->Scene().PublishUi(identity,*data):Status::Invalid;
    },
    &SourceAuthorInterface,
    [](void* instance, std::uint64_t view, const tye::render::GpuGraphView* input) noexcept {
        return instance && input ? static_cast<RenderControl*>(instance)->PublishViewGraph(view,*input) : Status::Invalid;
    },
    [](void* instance, std::uint64_t view, tye::render::GpuGraphInfo* output) noexcept {
        return instance && output ? static_cast<RenderControl*>(instance)->Scene().ReadViewGpuGraph(view,*output) : Status::Invalid;
    },
    [](void* instance, std::uint64_t view) noexcept {
        return instance ? static_cast<RenderControl*>(instance)->Scene().RemoveView(view) : Status::Invalid;
    },
    [](void* instance, std::uint64_t view, const tye::render::GpuPassRequest* input) noexcept {
        return instance && input ? static_cast<RenderControl*>(instance)->Scene().RequestViewGpuPass(view,*input) : Status::Invalid;
    },
};

const tye::render::RenderDispatchApi DispatchInterface{
    [](void* instance, RenderDispatchToken token,
       const tye::render::Surface* surface, std::uint64_t viewIdentity,
       tye::render::Presentation* output) noexcept {
        if (output) *output = {};
        return instance && surface && output
            ? static_cast<RenderDispatchControl*>(instance)->Present(
                token, *surface, viewIdentity, *output)
            : Status::Invalid;
    },
    [](void* instance, RenderDispatchToken token) noexcept {
        return instance
            ? static_cast<RenderDispatchControl*>(instance)->Drain(token)
            : Status::Invalid;
    },
    [](void* instance, tye::WorldHandle world, std::uint64_t view,
       const tye::render::ImageReadback* image) noexcept {
        return instance && image
            ? static_cast<RenderDispatchControl*>(instance)->Capture(world, view, *image)
            : Status::Invalid;
    },
    [](void* instance, const tye::render::SourcePreviewRequest* request,
       const tye::render::ImageReadback* image) noexcept {
        return instance && request && image ? static_cast<RenderDispatchControl*>(instance)->SourcePreview(*request,image) : Status::Invalid;
    },
    [](void* instance, const tye::render::SourcePreviewRequest* request) noexcept {
        return instance && request ? static_cast<RenderDispatchControl*>(instance)->SourcePreview(*request,nullptr) : Status::Invalid;
    },
};

constexpr std::array<abi::ModuleDependencyDescriptor, 0> Dependencies{};
constexpr std::array<abi::StringView, 0> HostServices{};
constexpr std::array<abi::DataTypeDescriptor, 0> DataTypes{};
const std::array Controls{
    abi::MakeHostInjectedTypedControlDescriptor<RenderControl>(
        tye::render::RenderControlApi::TyeControlType,
        {"Render World Control", sizeof("Render World Control") - 1},
        abi::ObjectScope::World,
        abi::ControlAccessRead | abi::ControlAccessWrite,
        tye::render::RenderControlApi::TyeInterfaceVersion,
        sizeof(tye::render::RenderControlApi),
        tye::render::RenderControlApi::TyeContractHash,
        &RenderInterface),
    abi::MakeHostInjectedTypedControlDescriptor<RenderDispatchControl>(
        tye::render::RenderDispatchApi::TyeControlType,
        {"Render Static Dispatch Control", sizeof("Render Static Dispatch Control") - 1},
        abi::ObjectScope::Static,
        abi::ControlAccessRead | abi::ControlAccessWrite,
        tye::render::RenderDispatchApi::TyeInterfaceVersion,
        sizeof(tye::render::RenderDispatchApi),
        tye::render::RenderDispatchApi::TyeContractHash,
        &DispatchInterface),
};
constexpr std::array<abi::LauncherDescriptor, 0> Launchers{};
constexpr std::array<abi::ResourceLoaderDescriptor, 0> ResourceLoaders{};
constexpr std::array<abi::CapabilityDescriptor, 0> Capabilities{};

const auto Descriptor = abi::MakeRuntimeModuleDescriptor(
    abi::RuntimeModuleKind::Core,
    {"tye.render", sizeof("tye.render") - 1},
    {"Render", sizeof("Render") - 1},
    {"1.0.0", sizeof("1.0.0") - 1},
    Dependencies, HostServices, DataTypes, Controls,
    Launchers, ResourceLoaders, Capabilities);

} // namespace

TYE_RUNTIME_MODULE_EXPORT std::uint32_t TYE_ABI_CALL TYE_LoadModuleBootstrap_v1(
    const TyeModuleBootstrapV1* bootstrap,TyeModuleRootV15* module,std::uint32_t bytes,TyeAbiModuleError* error) {
    if(!TyeValidateModuleBootstrapV1(bootstrap,module,bytes)||
       !tye::abi::ExportRuntimeModuleC(bootstrap,module,bytes,error,Descriptor,TYE_RUNTIME_MODULE_BUILD_ID))return 0;
    const auto* host=TyeQueryModuleLoadServicesV1(bootstrap,error);
    if(!host){*module={};return 0;}
    try {
        auto assets=std::make_unique<tye::render::AssetResources>();
        if(!assets->Register(*host,error)){*module={};return 0;}
        module->Instance=assets.release();
        module->Destroy=[](void* object){delete static_cast<tye::render::AssetResources*>(object);};return 1;
    }catch(...){*module={};return 0;}
}
