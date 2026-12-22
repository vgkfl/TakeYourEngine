#include <WorldAdapters/include/Support/tye/world_adapters/Batch.hpp>
#include <Animation/include/Support/tye/animation/PosePipeline.hpp>
#include <AnimationEcs/include/Support/tye/animation_ecs/ComponentDefinitions.hpp>
#include <SceneContent/include/Support/tye/scene_content/ContentSourceProjection.hpp>
#include <SceneContent/include/Support/tye/scene_content/SourceAuthoring.hpp>
#include <ModuleManager/include/Interface/tye/module/ModuleProtocolCApi.h>
static_assert(sizeof(TyePlanBindInstanceV1)==56 && offsetof(TyePlanBindInstanceV1,Release)==48);
static_assert(sizeof(TyePlanBindInstancesViewV1)==32);
#include <EcsScript/include/Support/tye/ecs_script/Script.hpp>
#include <EcsScript/include/Interface/tye/ecs_script/EcsScriptControlApi.hpp>
#include <SceneDocument/include/Interface/tye/scene_document/SceneDocumentControlApi.hpp>
#include <SceneContent/include/Interface/tye/scene_content/SceneContentControlApi.hpp>
#include <SceneContent/include/Interface/tye/scene_content/ContentValidationApi.hpp>
#include <SceneContent/include/Interface/tye/scene_content/ContentPublishApi.hpp>
#include <SceneContent/include/Interface/tye/scene_content/ContentResourcePrepareApi.hpp>
#include <FBXClipView/include/Interface/tye/fbx/ClipView.h>
#include <FBXMeshView/include/Interface/tye/fbx/MeshView.h>
#include <FBXSkinView/include/Interface/tye/fbx/SkinView.h>
#include <FBXMaterialView/include/Interface/tye/fbx/MaterialView.h>
#include <Ui/include/Support/tye/ui/EcsUiRuntime.hpp>
#include <Math/include/Support/tye/math/Math.hpp>
#include <WorldAdapters/include/Support/tye/world_adapters/Systems.hpp>
#include <RenderEcs/include/Support/tye/render_ecs/RenderPreparation.hpp>
#include <RenderEcs/include/Support/tye/render_ecs/ComponentDefinitions.hpp>
#include <RenderEcs/include/Support/tye/render_ecs/PreparedMaterialRecipe.hpp>
#include <SceneContent/include/Support/tye/scene_content/DataAssetBinding.hpp>
template class tye::scene_content::DataAssetBinding<tye::render::Light,tye::render_ecs::Definition<tye::render::Light>>;
static_assert(!tye::scene_content::TypeBinding{}.StageAfterComponents);
#include <Render/include/Interface/tye/render/AssetResourceView.hpp>
#include <Render/include/Interface/tye/render/RenderSourceAuthorApi.hpp>
#include <InputWindow/include/Support/tye/input_window/WindowInput.hpp>
#include <Editor/include/Interface/tye/editor/EditorPlaybackHostApi.hpp>
#include <Editor/include/Interface/tye/editor/EditorProjectAuthorApi.hpp>
#include <Editor/include/Interface/tye/editor/EditorSimulationApi.hpp>
#include <WorldManager/include/Interface/tye/world/WorldInstanceContext.hpp>
#include <WorldManager/include/Support/tye/world/WorldSystemHost.hpp>
static_assert(tye::input::InputCaptureApi::TyeInterfaceVersion==2);
static_assert(tye::transform::TransformControlApi::TyeInterfaceVersion==5);
static_assert(tye::scene_content::SceneContentControlApi::TyeInterfaceVersion==14);
static_assert(tye::scene_content::ContentValidationApi::TyeCapabilityVersion==2);
static_assert(tye::scene_content::ContentPublishApi::Version==7);
static_assert(tye::scene_content::ContentResourcePrepareApi::Version==2 && sizeof(tye::scene_content::ContentResourcePrepareApi)==16+3*sizeof(void*));
static_assert(sizeof(tye::scene_content::ContentSourceReadRequest)==32 && offsetof(tye::scene_content::ContentSourceReadRequest,ExpectedRevision)==24);
static_assert(std::is_standard_layout_v<tye::scene_content::ContentDomainOwner>);
static_assert(tye::editor::EditorPlaybackHostApi::TyeCapabilityVersion==1);
static_assert(tye::editor::EditorProjectAuthorApi::TyeInterfaceVersion==4);
static_assert(tye::editor::EditorSimulationRequestApi::TyeInterfaceVersion==2);
static_assert(tye::WorldInstanceContextV1{}.Version==1);
static_assert(tye::render::MaterialViewVersion==3);
static_assert(sizeof(tye::render::AssetIdentityReference)==144 && sizeof(tye::render::MaterialData)==2392);
static_assert(tye::render::RenderControlApi::TyeInterfaceVersion==31 && tye::render::RenderSourceAuthorApi::Version==1);
static_assert(sizeof(tye::render::GpuGraphView)==88 && offsetof(tye::render::GpuGraphView,Buffers)==72);
static_assert(sizeof(tye::render::GpuPass)==448 && offsetof(tye::render::GpuPass,MeshTag)==240);
static_assert(sizeof(tye::render::ShaderData)==152 && offsetof(tye::render::ShaderData,PassTags)==16);
static_assert(sizeof(tye::render::NativeGpuPassApi)==16);
static_assert(sizeof(tye::render::NativeGpuPassContext)==672 &&
              offsetof(tye::render::NativeGpuPassContext,Encoder)==40);
static_assert(sizeof(tye::render::GpuBufferResource)==16);
static_assert(sizeof(tye::render::GpuPassRequest)==24 && offsetof(tye::render::GpuPassRequest,Generation)==8);
static_assert(sizeof(tye::render::FullscreenShader)==24 && offsetof(tye::render::FullscreenShader,Format)==16);
static_assert(std::uint32_t(tye::render::GpuProgramFormat::MetalSource)==0 &&
              std::uint32_t(tye::render::GpuProgramFormat::MetalFullscreenLibrary)==1 &&
              std::uint32_t(tye::render::GpuProgramFormat::MetalMeshDeformationV1)==2);
static_assert(sizeof(tye::render::GpuResource)==24 && offsetof(tye::render::GpuResource,ScaleDivisor)==16);
static_assert(sizeof(tye::render::SourceAuthorToken)==40 && sizeof(tye::render::RenderSourceAuthorApi)==16+5*sizeof(void*));
namespace {
bool AddFullscreen(tye::render::ForwardGraph& graph) noexcept {
    static constexpr char shader[] = "float4 tye_fullscreen(float2 uv, texture2d<float> s, float4 p) { return p; }";
    return graph.AddFullscreen({1,sizeof(shader)-1,shader});
}
}
int main(){
    tye::WorldCommandSystemHost host("Installed fullscreen recipe", tye::ModuleHandle{});
    auto update = host.BeginUpdate();
    const auto command = update.Bind<tye::render_ecs::PrepareCommand>(
        tye::CommandSpec{.Name="Prepare"}, &AddFullscreen, std::uint64_t{7});
    if(!command || !update.Commit())return 7;
    tye::render::ForwardGraph graph(true);
    if(!AddFullscreen(graph) || graph.View().PassCount!=6 || graph.View().ShaderCount!=1)return 8;
    using namespace tye::animation;const std::array<BoneId,1> bones{1};const std::array<std::int32_t,1> parents{-1};Sample sample;sample.Scale={1,1,1};sample.Translation={1,2,3};const std::array reference{sample};
    auto rig=PoseSkeleton::Prepare(5,7,bones,parents,reference);if(!rig)return 2;auto pipeline=PosePipeline::Prepare(rig.Value(),{});if(!pipeline)return 3;ProcessedPose pose;
    if(!pipeline.Value().Evaluate(5,7,1,reference,{},pose)||pose.Model.size()!=1||pose.Model[0][13]!=2)return 4;
    if(pipeline.Value().Evaluate(5,8,2,reference,{},pose)||pose.Tick!=1)return 5;
    tye::animation_ecs::BoneBinding binding;std::vector<std::uint8_t> bytes;
    if(!tye::animation_ecs::Definition<tye::animation_ecs::BoneBinding>::Encode(binding,bytes))return 6;
    return tye::ecs_script::EcsScriptControlApi::TyeInterfaceVersion==9 ? 0 : 1;
}
