#include <RenderEcs/include/Data/tye/render_ecs/MeshRenderer.hpp>
#include <RenderEcs/include/Support/tye/render_ecs/CameraPreparation.hpp>
#include <Render/include/Interface/tye/render/RenderSourceAuthorApi.hpp>
#include <RenderPipeline/include/Support/tye/render_pipeline/Pipeline.hpp>
#include "DefaultPipeline.hpp"
#include "PassPreview.hpp"
#include "RenderPreparation.hpp"
#include "DefaultWorld.hpp"
#include "Components.hpp"
#include "DefaultMaterial.hpp"
#include "ContentDefinitions.hpp"
#include <SceneContent/include/Support/tye/scene_content/WorldContentSession.hpp>
#include <SceneContent/include/Support/tye/scene_content/SourceAuthoring.hpp>
#include "UiPresentation.hpp"
#include <Transform/include/Interface/tye/transform/TransformControlApi.hpp>
#include <Editor/include/Interface/tye/editor/EditorSimulationApi.hpp>
#include <EcsScript/include/Support/tye/ecs_script/Script.hpp>
#include <TransformEcs/include/Support/tye/transform_ecs/TransformDataBinding.hpp>
#include <WindowSDL3/include/Interface/tye/window/WindowSDL3Api.hpp>
#include <ModuleSdk/include/Support/tye/module/ClientRetirementToken.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <type_traits>
#include <optional>
#include <stdexcept>
#include <vector>

namespace workspace {
using namespace tye;
void TraceMaterialRecipe(const char* phase,WorldHandle world,std::size_t materials,std::size_t images,std::string_view error={})noexcept{
    if(const auto* path=std::getenv("TYE_TEST_DEFAULT_RECIPE_TRACE"))if(auto* file=std::fopen(path,"a")){std::fprintf(file,"%s world=%u:%u materials=%zu images=%zu error=%.*s\n",phase,world.Index,world.Generation,materials,images,static_cast<int>(error.size()),error.data()?error.data():"");std::fclose(file);}
}
struct SceneState:std::enable_shared_from_this<SceneState> {
    using MaterialKey=std::pair<std::uint64_t,std::uint64_t>;
    struct MaterialSource {render::SourceHandle Source;render::MaterialBinding Binding;MaterialImageStamps Images;std::string MaterialAddress,ShaderAddress;std::array<std::string,render::TextureSlotCount> TextureAddresses;};
    std::map<MaterialKey,MaterialSource> Materials;
    module::ClientRetirementToken* Owner = module::CreateClientRetirementToken();
    bool Initialized=false, Traced=false;
    std::uint64_t ContentBindingRevision=1;
    std::uint64_t ContentTraceRevision=0;
    scene_content::WorldContentSession Session;
    scene_content::WorldSourceAuthoring Author;
    project::AuthoringAccess ProjectAccess;
    struct PreparedRender {
        render::RenderSourceAuthorApi Api;
        WorldHandle World;
        void* Instance=nullptr;
        std::vector<render::SourceAuthorToken> Tokens;
        std::map<MaterialKey,MaterialSource> Materials;
        scene_content::ContentSourceToken ContentToken;
        bool Adopted=false,ContentEnded=false,Dependency=false;
    };
    std::optional<PreparedRender> PendingRender;
    std::weak_ptr<WorldCommandSystemHost> Host;
    std::array<CommandRef,4> Commands{};
    SceneState() { if (!Owner) throw std::bad_alloc(); }
    ~SceneState() { module::RetireClientRetirementToken(Owner); module::ReleaseClientRetirementToken(Owner); }
};
std::shared_ptr<SceneState> CreateSceneState(const std::shared_ptr<WorldCommandSystemHost>& host){auto state=std::make_shared<SceneState>();state->Host=host;return state;}
void InitializeContentAuthor(SceneState& state,const abi::ObjectHostContext& context){
    auto host=state.Host.lock();if(!host)throw std::invalid_argument("Original content host is required.");
    state.Author.Initialize(state.Session,context.World,{context.Owner,context.CodeGeneration},context.Controls.ProviderIdentity,host->Id());
}
std::uint32_t BeginContentAuthorGate(SceneState& state,const abi::ObjectQuiesceContext& context)noexcept{return state.Author.BeginGate(context);}
std::uint32_t EndContentAuthorGate(SceneState& state,abi::QuiesceTransactionHandle token)noexcept{
    if(state.PendingRender)return 0;
    return state.Author.EndGate(token);
}
std::uint32_t CaptureContentState(const SceneState& state,abi::ObjectStateWriter& writer,abi::ModuleError* error)noexcept{return state.Author.CaptureState(writer,error);}
std::uint32_t RestoreContentState(SceneState& state,const abi::ObjectStateReader& reader,abi::ModuleError* error)noexcept{
    try{const auto& definitions=ContentDefinitions::Get();return state.Author.RestoreState(reader,definitions.Types,definitions.Ports,error);}
    catch(...){abi::SetModuleError(error,"content.restore_failed","Could not prepare the current project content contracts.");return 0;}
}
std::uint32_t ReadContentSourceUsage(const SceneState& state,std::uint64_t high,std::uint64_t low,scene_content::ContentSourceUsage* output)noexcept{
    if(!state.Author.Usage(high,low,output))return 0;
    if(output->Instances || !state.Session.Runtime)return 1;
    for(const auto& instance:state.Session.Runtime->Instances()){
        bool used=false;
        for(const auto& entity:instance.Source->Document.Entities)for(const auto& record:entity.Records)if(record.Type==render::StaticMeshRendererType){
            const auto local=std::find_if(instance.Overrides.begin(),instance.Overrides.end(),[&](const auto& value){return value.Entity==entity.Id && value.Record.Type==record.Type;});
            const auto asset=ContentDefinitions::CubeMaterial(local==instance.Overrides.end()?record:local->Record);
            used|=asset.Asset.High==high && asset.Asset.Low==low;
        }
        if(used)++output->Instances;
    }
    return 1;
}
namespace {
Result<void> StageCube(void* raw,const scene_content::PreparedEcs& ecs,const scene_content::PreparedRecord& input){
    const auto& state=*static_cast<SceneState*>(raw);auto valid=ContentDefinitions::ValidateCube(*input.Record);if(!valid)return valid;
    const auto asset=ContentDefinitions::CubeMaterial(*input.Record);const SceneState::MaterialKey key{asset.Asset.High,asset.Asset.Low};
    const auto& materials=state.PendingRender?state.PendingRender->Materials:state.Materials;const auto material=materials.find(key);
    if(material==materials.end())return Result<void>::Failure("default_world.material_not_prepared","The renderer material needs its original World resource preparation before adoption.");
    const render::StaticMeshRenderer value{material->second.Source};
    return ecs.Api->Set(ecs.World,ecs.Token,render::StaticMeshRendererType,input.Target->Entity,&value,sizeof(value))==TYE_ECS_OK_V1?
        Result<void>::Success():Result<void>::Failure("default_world.renderer_rejected","ECS rejected the prepared Cube renderer.");
}
Result<void> StageAuthorName(void*,const scene_content::PreparedEcs& ecs,const scene_document::ContentEntity& input,const scene_content::Member& member){
    if(input.Name.size()>=sizeof(ObjectName::Value))return Result<void>::Failure("default_world.name_capacity","Entity name exceeds this project's name component capacity.");
    ObjectName name{};std::memcpy(name.Value,input.Name.data(),input.Name.size());
    return ecs.Api->Set(ecs.World,ecs.Token,NameType,member.Entity,&name,sizeof(name))==TYE_ECS_OK_V1?
        Result<void>::Success():Result<void>::Failure("default_world.name_rejected","ECS rejected an authored entity name.");
}
auto AuthorBindings(){
    const auto& definitions=ContentDefinitions::Get();
    std::vector<scene_content::TypeBinding> bindings{
        scene_content::TypeBinding{definitions.Types[0],1,nullptr,{}},
        ContentDefinitions::LightAdapter::Binding(definitions.LightFields),
        ContentDefinitions::EnvironmentAdapter::Binding(definitions.EnvironmentFields),
        ContentDefinitions::CameraAdapter::Binding(definitions.CameraFields,definitions.UiPorts),
        scene_content::TypeBinding{definitions.Types[3],0,&StageCube,{render::StaticMeshRendererType,render::StaticMeshRendererLayout,1,sizeof(render::StaticMeshRenderer)},true}};
    bindings.insert(bindings.end(),definitions.UiBindings.begin(),definitions.UiBindings.end());
    bindings.insert(bindings.end(),definitions.ScriptBindings.begin(),definitions.ScriptBindings.end());
    return bindings;
}
}
namespace {
render::Status PrepareCube(const render::RenderSourceAuthorApi&,void*,module::ClientRetirementToken*,const render::MaterialBinding&,const MaterialImageValues&,std::string_view,std::string_view,const std::array<std::string,render::TextureSlotCount>&,project::abi::ProjectAssetId,abi::QuiesceTransactionHandle,render::SourceAuthorToken&);
using MaterialSet=std::set<SceneState::MaterialKey>;
Result<void> CollectMaterials(const scene_document::ContentDocument& document,MaterialSet& materials){
    for(const auto& entity:document.Entities)if(const auto* record=scene_document::FindRecord(entity,render::StaticMeshRendererType)){
        auto valid=ContentDefinitions::ValidateCube(*record);if(!valid)return valid;const auto asset=ContentDefinitions::CubeMaterial(*record);materials.emplace(asset.Asset.High,asset.Asset.Low);}
    return materials.size()<=16?Result<void>::Success():Result<void>::Failure("default_world.material_capacity","This primitive World accepts at most 16 material recipes per content binding.");
}
template<class T>Result<T> ReadPreparedDomain(const scene_content::ContentResourcePrepareApi& resources,project::abi::ProjectAssetId asset,const char* subresource,TypeId view,TypeId layout,std::uint32_t version){
    scene_content::ContentResourceRequest request;request.AssetHigh=asset.High;request.AssetLow=asset.Low;request.StableType=MakeTypeId(T::TyeStableTypeName);std::snprintf(request.Subresource,sizeof(request.Subresource),"%s",subresource);request.View={view,layout,version,0};
    T result{};abi::ModuleError error{};
    if(!resources.Read(resources.Context,&request,&result,[](void* raw,const TyeResourceViewExportV1* view,std::uint64_t revision,abi::ModuleError* error)noexcept->std::uint32_t{
        constexpr auto format=std::is_same_v<T,render::MaterialData>?render::MaterialViewLayout:render::ShaderViewLayout;
        if(!view || view->StructSize<sizeof(*view) || !revision || view->ArrayCount!=1 || !view->Arrays[0].Data || view->Arrays[0].Count!=1 || view->Arrays[0].ExtentBytes!=sizeof(T) || view->Arrays[0].StrideBytes!=sizeof(T) ||
            view->Arrays[0].Layout.ElementFormat!=format || view->Arrays[0].Layout.ElementBytes!=sizeof(T) || view->Arrays[0].Layout.Alignment!=alignof(T)){
            abi::SetModuleError(error,"default_world.resource_view_invalid","The original prepared domain View does not match its material/Shader record.");return 0;}
        std::memcpy(raw,view->Arrays[0].Data,sizeof(T));return 1;
    },&error))return Result<T>::Failure(scene_content::FileError(error,"The original material dependency preparation was rejected."));
    return Result<T>::Success(result);
}
Result<void> PrepareRenderDependency(SceneState& state,const scene_content::ContentSourceOwners& owners,const scene_content::ContentSourceCandidate& input){
    const bool dependency=input.ResourceType!=0;std::optional<render::MaterialData> replacement;
    MaterialSet materials;auto collected=Result<void>::Success();
    if(dependency){
        if(input.ResourceType!=MakeTypeId(render::MaterialData::TyeStableTypeName) || input.Local || input.Bytes>4096)return Result<void>::Failure("default_world.dependency_type_unsupported","This World accepts a complete portable material dependency candidate.");
        struct Reader final:ResourceReader{std::string_view Bytes;std::size_t At=0;explicit Reader(std::string_view bytes):Bytes(bytes){}bool ReadBytes(void* out,std::size_t size)noexcept override{if(size>Remaining())return false;std::memcpy(out,Bytes.data()+At,size);At+=size;return true;}std::size_t Remaining()const noexcept override{return Bytes.size()-At;}std::uint32_t SourceSchemaVersion()const noexcept override{return 2;}} reader({input.Text,static_cast<std::size_t>(input.Bytes)});
        render::MaterialData data;render::MaterialCodec codec;ResourceModuleError error{};
        if(!codec.Deserialize(reader,{&data,sizeof(data),alignof(decltype(data))},&error))return Result<void>::Failure(Error::FromBuffers(error.Code,error.Message,"default_world.material_invalid","The material dependency source is invalid."));
        if(state.ContentBindingRevision==std::numeric_limits<std::uint64_t>::max())return Result<void>::Failure("default_world.material_recipe_exhausted","Material binding revision is exhausted.");
        replacement=data;
    }else {
        const auto projected=state.Author.ProjectedSources();if(projected.empty())return Result<void>::Failure("default_world.source_projection_missing","Prepare the original complete source projection before its materials.");
        for(const auto& source:projected){collected=CollectMaterials(source.Source->Document,materials);if(!collected)return collected;}
    }
    const bool local=input.Local && input.Local->World==owners.World;
    if(local && input.Local->Record && input.Local->Bytes){
        json::Json local(nullptr);std::string message;scene_document::ContentRecord record;
        if(!json::Parser({input.Local->Record,static_cast<std::size_t>(input.Local->Bytes)}).Parse(local,message) || !scene_document::content_json::ReadRecord(local,record))return Result<void>::Failure("default_world.material_local_invalid","The local material candidate is invalid.");
        if(record.Type==render::StaticMeshRendererType){auto valid=ContentDefinitions::ValidateCube(record);if(!valid)return valid;const auto asset=ContentDefinitions::CubeMaterial(record);materials.emplace(asset.Asset.High,asset.Asset.Low);}
    }
    MaterialSet worldMaterials=materials;
    if(state.Session.Runtime)for(const auto& instance:state.Session.Runtime->Instances()){
        const auto projected=state.Author.ProjectedSources();const bool changed=!dependency && !input.Instance && !instance.WorldOwned && std::any_of(projected.begin(),projected.end(),[&](const auto& value){return value.Source->Asset==instance.Source->Asset;});
        if(!changed){collected=CollectMaterials(instance.Source->Document,worldMaterials);if(!collected)return collected;}
        for(const auto& override:instance.Overrides)if(override.Record.Type==render::StaticMeshRendererType){
            if(local && instance.Handle.Value==input.Local->Instance && override.Entity.High==input.Local->EntityHigh && override.Entity.Low==input.Local->EntityLow && override.Record.Type==input.Local->ComponentType)continue;
            auto valid=ContentDefinitions::ValidateCube(override.Record);if(!valid)return valid;const auto asset=ContentDefinitions::CubeMaterial(override.Record);worldMaterials.emplace(asset.Asset.High,asset.Asset.Low);
        }
    }
    if(dependency || input.Instance)materials=worldMaterials;
    if(worldMaterials.size()>16)return Result<void>::Failure("default_world.material_capacity","The complete World content binding would exceed 16 material recipes; original content is retained.");
    if(materials.empty())return Result<void>::Success();
    if(materials.size()>16)return Result<void>::Failure("default_world.material_capacity","The source candidate exceeds its 16 material recipe capacity.");
    if(state.PendingRender)return Result<void>::Failure("default_world.render_prepare_busy","The original source author candidate has not completed.");
    const auto* resources=owners.Resources;
    if(!resources || resources->StructSize<sizeof(*resources) || resources->InterfaceVersion!=scene_content::ContentResourcePrepareApi::Version || resources->ContractHash!=scene_content::ContentResourcePrepareApi::Contract || !resources->Context || !resources->Read)
        return Result<void>::Failure("default_world.resource_prepare_missing","Cube content needs its original Host material preparation service.");
    const auto& owner=owners.Render;
    if(owner.Type!=render::RenderControlApi::TyeControlType || owner.InterfaceVersion!=render::RenderControlApi::TyeInterfaceVersion || owner.InterfaceSize<sizeof(render::RenderControlApi) || owner.ContractHash!=render::RenderControlApi::TyeContractHash || !owner.Interface || !owner.Instance || !owner.Gate.IsValid())
        return Result<void>::Failure("default_world.render_author_missing","Cube content needs its exact prepared Render owner.");
    const auto* api=static_cast<const render::RenderControlApi*>(owner.Interface)->SourceAuthoring;
    if(!api || api->StructSize<sizeof(*api) || api->InterfaceVersion!=render::RenderSourceAuthorApi::Version || api->ContractHash!=render::RenderSourceAuthorApi::Contract || !api->Prepare || !api->Ready || !api->Adopt || !api->Abort || !api->Finish)
        return Result<void>::Failure("default_world.render_author_invalid","The original Render source author table is incomplete.");
    SceneState::PreparedRender candidate;candidate.Api=*api;candidate.World=owners.World;candidate.Instance=owner.Instance;candidate.Materials=state.Materials;candidate.Tokens.reserve(materials.size());candidate.Dependency=dependency;
    struct Cleanup {SceneState::PreparedRender& Value;bool Active=true;~Cleanup(){if(Active)for(const auto token:Value.Tokens)Value.Api.Abort(Value.Instance,token);}} cleanup{candidate};
#ifdef TYE_TEMPLATE_MATERIAL_IMAGE_VIEW
    std::map<std::tuple<std::uint64_t,std::uint64_t,std::string>,std::shared_ptr<const MaterialImage>> preparedImages;std::uint64_t imageBytes=0;
#endif
    for(const auto key:materials){const project::abi::ProjectAssetId id{key.first,key.second};
        auto material=dependency && key==SceneState::MaterialKey{input.AssetHigh,input.AssetLow}?Result<render::MaterialData>::Success(*replacement):ReadPreparedDomain<render::MaterialData>(*resources,id,"Material",render::MaterialViewId,render::MaterialViewLayout,render::MaterialViewVersion);if(!material)return Result<void>::Failure(material.GetError());
        auto shader=ReadPreparedDomain<render::ShaderData>(*resources,{material.Value().Shader.High,material.Value().Shader.Low},material.Value().Shader.Subresource,render::ShaderViewId,render::ShaderViewLayout,render::AssetViewVersion);if(!shader)return Result<void>::Failure(shader.GetError());
        MaterialImageValues imageValues{};std::array<std::string,render::TextureSlotCount> textureAddresses{};
        for(std::uint32_t slot=0;slot<render::TextureSlotCount;++slot)if(material.Value().Textures[slot].IsValid()){
            const auto& reference=material.Value().Textures[slot];const auto output=render::SlotFormat(slot)==render::ImageFormat::Rgba8Srgb?"Image":"LinearImage";
            if(std::string_view(reference.Subresource)!=output)return Result<void>::Failure("default_world.material_image_output","A material slot requires its explicit color or linear image output.");
#ifdef TYE_TEMPLATE_MATERIAL_IMAGE_VIEW
            const auto imageKey=std::tuple{reference.High,reference.Low,std::string(reference.Subresource)};auto cached=preparedImages.find(imageKey);
            if(cached==preparedImages.end()){
                if(preparedImages.size()>=64)return Result<void>::Failure("default_world.image_capacity","The complete prepared material union exceeds 64 distinct image outputs; original content is retained.");
                struct Capture {render::AssetIdentityReference Asset;std::uint64_t Capacity;std::shared_ptr<const MaterialImage> Value;};Capture capture{reference,render::MaxResidentImageBytes-imageBytes,{}};
                scene_content::ContentResourceRequest request;request.AssetHigh=reference.High;request.AssetLow=reference.Low;request.StableType=MakeTypeId(MaterialImageResource::TyeStableTypeName);std::snprintf(request.Subresource,sizeof(request.Subresource),"%s",reference.Subresource);request.View={TYE_IMAGE_VIEW_ID,TYE_IMAGE_VIEW_LAYOUT_HASH,TYE_IMAGE_VIEW_VERSION,0};abi::ModuleError error{};
                if(!resources->Read(resources->Context,&request,&capture,+[](void* raw,const TyeResourceViewExportV1* view,std::uint64_t revision,abi::ModuleError* error)noexcept->std::uint32_t{
                    try{auto& capture=*static_cast<Capture*>(raw);if(!view)return 0;auto image=CopyPreparedImage(capture.Asset,*view,revision,capture.Capacity);if(!image){abi::SetModuleError(error,image.GetError().Code().data(),image.GetError().Message().data());return 0;}capture.Value=std::move(image).Value();return 1;}
                    catch(...){abi::SetModuleError(error,"default_world.image_copy_failed","Could not retain the bounded material image candidate.");return 0;}
                },&error))return Result<void>::Failure(scene_content::FileError(error,"The original material image preparation was rejected."));
                if(!capture.Value)return Result<void>::Failure("default_world.image_view_invalid","The original image capture did not return its owned candidate.");
                imageBytes+=capture.Value->Pixels.size();cached=preparedImages.emplace(imageKey,std::move(capture.Value)).first;
            }
            imageValues[slot]=cached->second;
            const project::abi::ProjectAssetId imageId{reference.High,reference.Low};project::abi::ProjectAssetLocation location;abi::ModuleError locationError{};
            if(!state.ProjectAccess.Assets.Resolve(state.ProjectAccess.Assets.Context,state.ProjectAccess.Session,&imageId,1,&location,1,&locationError) || location.Asset!=imageId || !std::memchr(location.ResourcePath,0,sizeof(location.ResourcePath)))return Result<void>::Failure(scene_content::FileError(locationError,"The original texture display address is unavailable."));
            textureAddresses[slot]=std::string(location.ResourcePath)+"#"+reference.Subresource;
#else
            return Result<void>::Failure("default_world.image_provider_missing","Enable the Image package and rebuild this World before preparing material textures.");
#endif
        }
        render::MaterialBinding binding;const auto imageViews=ImageViews(imageValues);const auto imageStamps=ImageStamps(imageValues);
        if(!render::BuildMaterialSourceBinding(shader.Value(),material.Value(),imageViews,binding))return Result<void>::Failure("default_world.material_prepare_invalid","The original material/Shader/image dependency recipe is unsupported or invalid.");
        const auto old=state.Materials.find(key);
        if(old!=state.Materials.end() && !(dependency && key==SceneState::MaterialKey{input.AssetHigh,input.AssetLow}) && (!render::SameBinding(old->second.Binding,binding) || old->second.Images!=imageStamps))return Result<void>::Failure("default_world.material_update_pending","Wait for the original material/image resource update to finish before applying content changes.");
        std::array<project::abi::ProjectAssetId,2> ids{id,{material.Value().Shader.High,material.Value().Shader.Low}};std::array<project::abi::ProjectAssetLocation,2> locations{};abi::ModuleError error{};
        if(!state.ProjectAccess.Assets.Resolve || !state.ProjectAccess.Assets.Resolve(state.ProjectAccess.Assets.Context,state.ProjectAccess.Session,ids.data(),ids.size(),locations.data(),locations.size(),&error))return Result<void>::Failure(scene_content::FileError(error,"The material preparation addresses are unavailable."));
        for(std::size_t i=0;i<locations.size();++i)if(locations[i].Asset!=ids[i] || !std::memchr(locations[i].ResourcePath,0,sizeof(locations[i].ResourcePath)))return Result<void>::Failure("default_world.material_location_invalid","The original material resolver returned an invalid address.");
        auto materialAddress=std::string(locations[0].ResourcePath)+"#Material";
        auto shaderAddress=std::string(locations[1].ResourcePath)+"#"+material.Value().Shader.Subresource;
        render::SourceAuthorToken token;
        if(PrepareCube(candidate.Api,candidate.Instance,state.Owner,binding,imageValues,materialAddress,shaderAddress,textureAddresses,id,owner.Gate,token)!=render::Status::Ok)return Result<void>::Failure("default_world.render_prepare_rejected","The original Render owner rejected a complete primitive material/image source candidate.");
        candidate.Tokens.push_back(token);
        if(!candidate.Materials.contains(key) && candidate.Materials.size()>=64)return Result<void>::Failure("default_world.material_cache_capacity","The original primitive World material cache reached its bounded capacity.");
        candidate.Materials.insert_or_assign(key,SceneState::MaterialSource{token.Source,binding,imageStamps,std::move(materialAddress),std::move(shaderAddress),std::move(textureAddresses)});
    }
    cleanup.Active=false;state.PendingRender.emplace(std::move(candidate));return Result<void>::Success();
}
}
std::uint32_t PrepareContentSource(SceneState& state,const scene_content::ContentSourceOwners* owners,const scene_content::ContentSourceCandidate* input,scene_content::ContentSourceToken* output,abi::ModuleError* error)noexcept{
    if(!owners || !input || !output)return 0;
    struct FailureCleanup {SceneState& State;bool Own=false,Committed=false;~FailureCleanup(){if(Own && !Committed && State.PendingRender){auto& pending=*State.PendingRender;for(const auto token:pending.Tokens)pending.Api.Abort(pending.Instance,token);State.PendingRender.reset();}}} cleanup{state};
    try{
        if(owners->StructSize<sizeof(*owners) || input->StructSize<sizeof(*input) || !input->Text || !input->Bytes || input->Bytes>scene_document::MaxEncodedBytes)return 0;
        if(state.ContentBindingRevision==std::numeric_limits<std::uint64_t>::max())return scene_content::SourceAuthorResult(Result<scene_content::ContentSourceToken>::Failure("default_world.content_binding_exhausted","Content binding revision is exhausted."),output,error);
        if(input->Local && (input->Local->StructSize<sizeof(*input->Local) || input->Local->Reserved || input->Local->Reserved1)){abi::SetModuleError(error,"content.source_local_invalid","Local source preparation requires its complete original record.");return 0;}
        if(!input->ResourceType){auto projected=state.Author.PrepareProjection(*owners,*input);if(!projected)return scene_content::SourceAuthorResult(Result<scene_content::ContentSourceToken>::Failure(projected.GetError()),output,error);}
        auto render=PrepareRenderDependency(state,*owners,*input);if(!render)return scene_content::SourceAuthorResult(Result<scene_content::ContentSourceToken>::Failure(render.GetError()),output,error);
        cleanup.Own=state.PendingRender.has_value();
        const auto bindings=AuthorBindings();auto prepared=input->ResourceType?state.Author.PrepareDependencies(*owners,bindings,&state):input->Instance?state.Author.PrepareInstance(*owners,*input,state.ProjectAccess,bindings,&state,&StageAuthorName):state.Author.Prepare(*owners,*input,bindings,&state,&StageAuthorName);
        if(prepared){cleanup.Committed=true;if(state.PendingRender)state.PendingRender->ContentToken=prepared.Value();}
        return scene_content::SourceAuthorResult(std::move(prepared),output,error);
    }
    catch(const std::exception& e){return scene_content::SourceAuthorResult(Result<scene_content::ContentSourceToken>::Failure("content.source_author_failed",e.what()),output,error);}
}
std::uint32_t ContentSourceReady(const SceneState& state,scene_content::ContentSourceToken token)noexcept{return state.Author.Ready(token) && (!state.PendingRender ||
    (state.PendingRender->ContentToken.Value==token.Value && state.PendingRender->ContentToken.Instance==token.Instance && std::all_of(state.PendingRender->Tokens.begin(),state.PendingRender->Tokens.end(),[&](const auto& value){return state.PendingRender->Api.Ready(state.PendingRender->Instance,value)!=0;})));}
std::uint32_t AdoptContentSource(SceneState& state,scene_content::ContentSourceToken token)noexcept{
    if(!ContentSourceReady(state,token))return 0;
    if(state.PendingRender && !state.PendingRender->Adopted){auto& pending=*state.PendingRender;for(const auto value:pending.Tokens)if(!pending.Api.Adopt(pending.Instance,value))return 0;state.Materials.swap(pending.Materials);pending.Adopted=true;
        if(const auto* path=std::getenv("TYE_TEST_DEFAULT_MATERIAL_TRACE"))if(auto* file=std::fopen(path,"a")){
            for(const auto& [key,source]:state.Materials){const auto& material=source.Binding;const auto& stamps=source.Images;
                std::fprintf(file,"world=%u:%u roughness=%.9g color=%.9g,%.9g,%.9g shader=%u asset=%016llx%016llx image0=%llu image3=%llu\n",pending.World.Index,pending.World.Generation,
                    static_cast<double>(material.Parameters.Roughness),static_cast<double>(material.Parameters.BaseColorFactor[0]),static_cast<double>(material.Parameters.BaseColorFactor[1]),static_cast<double>(material.Parameters.BaseColorFactor[2]),static_cast<unsigned>(material.Shader),
                    static_cast<unsigned long long>(key.first),static_cast<unsigned long long>(key.second),static_cast<unsigned long long>(stamps[0].Version),static_cast<unsigned long long>(stamps[3].Version));}
            std::fclose(file);}
    }
    const auto adopted=state.Author.Adopt(token);if(adopted)++state.ContentBindingRevision;return adopted;
}
std::uint32_t AbortContentSource(SceneState& state,scene_content::ContentSourceToken token)noexcept{
    if(!state.PendingRender)return state.Author.Abort(token);
    auto& pending=*state.PendingRender;
    if(pending.ContentToken.Value!=token.Value || pending.ContentToken.Instance!=token.Instance || pending.Adopted)return 0;
    if(!pending.ContentEnded){if(!state.Author.Abort(token))return 0;pending.ContentEnded=true;}
    while(!pending.Tokens.empty()){if(!pending.Api.Abort(pending.Instance,pending.Tokens.back()))return 0;pending.Tokens.pop_back();}state.PendingRender.reset();return 1;
}
std::uint32_t FinishContentSource(SceneState& state,scene_content::ContentSourceToken token)noexcept{
    if(!state.PendingRender){
        if(!state.Author.CanFinish(token))return 0;
        try{auto host=state.Host.lock();if(!host)return 0;RegisterDefaultWorld(*host,state.shared_from_this());}catch(...){return 0;}
        if(!state.Author.Finish(token))return 0;state.Session.RebindRequested=false;return 1;
    }
    auto& pending=*state.PendingRender;
    if(pending.ContentToken.Value!=token.Value || pending.ContentToken.Instance!=token.Instance || !pending.Adopted)return 0;
    if(!pending.ContentEnded){
        if(!state.Author.CanFinish(token))return 0;
        try{auto host=state.Host.lock();if(!host)return 0;RegisterDefaultWorld(*host,state.shared_from_this());}catch(...){return 0;}
        if(!state.Author.Finish(token))return 0;pending.ContentEnded=true;
    }
    while(!pending.Tokens.empty()){if(!pending.Api.Finish(pending.Instance,pending.Tokens.back()))return 0;pending.Tokens.pop_back();}state.PendingRender.reset();state.Session.RebindRequested=false;return 1;
}
std::uint32_t ReadContentSourceImpacts(const SceneState& state,scene_content::ContentSourceImpact* output,std::uint32_t capacity,std::uint32_t* count)noexcept{return state.Author.Impacts(output,capacity,count);}
std::uint32_t ReadContentPublication(const SceneState& state,scene_content::ContentSourceToken token,void* context,std::uint32_t(*capture)(void*,const char*,std::uint64_t)noexcept,abi::ModuleError* error)noexcept{return state.Author.Publication(token,context,capture,error);}
std::uint32_t InspectContent(const SceneState& state,TyeEcsEntityV1 entity,std::uint64_t type,scene_content::EntityAssociation* output)noexcept{return state.Session.Inspect(entity,type,output);}
std::uint32_t EditContent(SceneState& state,const scene_content::ContentEditIntent* input)noexcept{return state.Session.Queue(input);}
std::uint32_t ReadContentInstances(const SceneState& state,std::uint32_t first,scene_content::ContentInstanceRow* rows,std::uint32_t count,scene_content::ContentInstanceSnapshot* snapshot)noexcept{return state.Session.ReadInstances(first,rows,count,snapshot);}
std::uint32_t QueueContentInstance(SceneState& state,const scene_content::ContentInstanceIntent* input,scene_content::ContentInstanceReceipt* output,abi::ModuleError* error)noexcept{return state.Session.QueueInstance(input,output,error);}
std::uint32_t AcknowledgeContentInstance(SceneState& state,const scene_content::ContentInstanceReceipt* input,abi::ModuleError* error)noexcept{return state.Session.AcknowledgeInstance(input,error);}
std::uint32_t ReadContentOwnership(const SceneState& state,const TyeEcsEntityV1* entities,scene_content::EntityAssociation* output,std::uint32_t count)noexcept{return state.Session.ReadOwnership(entities,output,count);}
namespace {
std::array<float,16> Matrix(const TyeTransformTrsV3& t) {
    const auto q=t.Rotation; const float x=q.X,y=q.Y,z=q.Z,w=q.W;
    return {(1-2*(y*y+z*z))*t.Scale.X,2*(x*y+w*z)*t.Scale.X,2*(x*z-w*y)*t.Scale.X,0,
        2*(x*y-w*z)*t.Scale.Y,(1-2*(x*x+z*z))*t.Scale.Y,2*(y*z+w*x)*t.Scale.Y,0,
        2*(x*z+w*y)*t.Scale.Z,2*(y*z-w*x)*t.Scale.Z,(1-2*(x*x+y*y))*t.Scale.Z,0,
        t.Position.X,t.Position.Y,t.Position.Z,1};
}
template<class Publish>render::Status CubeSource(const render::MaterialBinding& material,const MaterialImageValues& images,std::string_view materialAddress,std::string_view shaderAddress,const std::array<std::string,render::TextureSlotCount>& textureAddresses,project::abi::ProjectAssetId materialIdentity,Publish&& publish){
    // Four vertices per face preserve hard normals; both cubes share one GPU mesh/material.
    std::array<render::Vertex,24> vertices{};
    std::array<std::uint32_t,36> indices{};
    const std::array<std::array<float,3>,6> normals{{{1,0,0},{-1,0,0},{0,1,0},{0,-1,0},{0,0,1},{0,0,-1}}};
    for (unsigned f=0;f<6;++f) {
        const auto n=normals[f];
        const std::array<float,3> a = f<2 ? std::array<float,3>{0,1,0} : std::array<float,3>{1,0,0};
        const std::array<float,3> b{n[1]*a[2]-n[2]*a[1],n[2]*a[0]-n[0]*a[2],n[0]*a[1]-n[1]*a[0]};
        for (unsigned v=0;v<4;++v) {
            const float u=(v==1 || v==2) ? .5f : -.5f, t=v>=2 ? .5f : -.5f;
            vertices[f*4+v]={n[0]*.5f+a[0]*u+b[0]*t,n[1]*.5f+a[1]*u+b[1]*t,n[2]*.5f+a[2]*u+b[2]*t,
                1,1,1,1,u+.5f,t+.5f,n[0],n[1],n[2]};
        }
        const std::array<unsigned,6> face{0,1,2,0,2,3};
        for(unsigned i=0;i<6;++i) indices[f*6+i]=f*4+face[i];
    }
    const render::DrawRange range{0,36,0};
    std::uint64_t revision=14695981039346656037ull;render::AppendMaterialRevision(material,[&](std::uint64_t value){revision^=value;revision*=1099511628211ull;});if(!revision)revision=1;
    for(std::size_t i=0;i<images.size();++i)if(images[i])for(const auto field:{std::uint64_t{i},images[i]->Identity,images[i]->Version}){revision^=field;revision*=1099511628211ull;}if(!revision)revision=1;
    auto identity=MakeTypeId("tye.project.default.cube.material");identity^=materialIdentity.High;identity*=1099511628211ull;identity^=materialIdentity.Low;identity*=1099511628211ull;if(!identity)identity=1;
    render::SourceView source{}; source.ResourceNamespace=MakeTypeId("tye.project.default.assets"); source.Identity=identity;source.Version=revision;
    source.Mesh.Identity=MakeTypeId("tye.project.default.cube");source.Mesh.Version=1;
    source.Mesh.Vertices=vertices.data();source.Mesh.VertexCount=24;
    source.Mesh.Indices=indices.data();source.Mesh.IndexCount=36;
    source.Mesh.DrawRanges=&range;source.Mesh.DrawRangeCount=1;
    source.Materials=&material;source.MaterialCount=1;
    render::MaterialAssetDescription asset{};
    if(materialAddress.size()>=sizeof(asset.Asset.Source) || shaderAddress.size()>=sizeof(asset.Shader.Source))throw std::runtime_error("Material preview address exceeds its copied display contract.");
    std::memcpy(asset.Asset.Source,materialAddress.data(),materialAddress.size());
    const auto assetPath=materialAddress.substr(0,materialAddress.rfind('#'));const auto assetName=std::filesystem::path(assetPath).stem().string();
    auto nameSize=std::min(assetName.size(),sizeof(asset.Name)-1);if(nameSize<assetName.size())while(nameSize && (static_cast<unsigned char>(assetName[nameSize])&0xc0u)==0x80u)--nameSize;
    std::memcpy(asset.Name,assetName.data(),nameSize);
    std::memcpy(asset.Shader.Source,shaderAddress.data(),shaderAddress.size());
    for(std::uint32_t slot=0;slot<render::TextureSlotCount;++slot){if(textureAddresses[slot].size()>=sizeof(asset.Textures[slot].Source))throw std::runtime_error("Texture preview address exceeds its copied display contract.");std::memcpy(asset.Textures[slot].Source,textureAddresses[slot].data(),textureAddresses[slot].size());}
    source.MaterialAssets=&asset;source.MaterialAssetCount=1;
    const auto imageViews=ImageViews(images);if(std::any_of(images.begin(),images.end(),[](const auto& value){return bool(value);})){source.Images=imageViews.data();source.ImageCount=render::TextureSlotCount;}
    return publish(source);
}
render::SourceHandle RegisterCube(const render::RenderControlApi& api,void* instance,module::ClientRetirementToken* owner,const render::MaterialBinding& material,const MaterialImageValues& images,std::string_view materialAddress,std::string_view shaderAddress,const std::array<std::string,render::TextureSlotCount>& textureAddresses,project::abi::ProjectAssetId materialIdentity){
    render::SourceHandle result{};
    if(CubeSource(material,images,materialAddress,shaderAddress,textureAddresses,materialIdentity,[&](const auto& source){return api.RegisterSource(instance,&source,owner,&result);})!=render::Status::Ok)throw std::runtime_error("Default cube registration failed.");
    return result;
}
render::Status PrepareCube(const render::RenderSourceAuthorApi& api,void* instance,module::ClientRetirementToken* owner,const render::MaterialBinding& material,const MaterialImageValues& images,std::string_view materialAddress,std::string_view shaderAddress,const std::array<std::string,render::TextureSlotCount>& textureAddresses,project::abi::ProjectAssetId materialIdentity,abi::QuiesceTransactionHandle gate,render::SourceAuthorToken& token){
    return CubeSource(material,images,materialAddress,shaderAddress,textureAddresses,materialIdentity,[&](const auto& source){return api.Prepare(instance,&source,owner,gate,&token);});
}
template<unsigned Phase> struct SceneCommand {
    std::shared_ptr<SceneState> State;
    explicit SceneCommand(std::shared_ptr<SceneState> state):State(std::move(state)){}
    std::shared_ptr<SceneCommand> PrepareBindingInstance()const{return std::make_shared<SceneCommand>(State);}
    ControlBinding<ecs::EcsControlApi> Ecs;
    transform::TransformDataBinding Transform;
    ControlBinding<render::RenderControlApi> Render;
    std::vector<DefaultMaterial> Materials;
    MaterialImageBindings Images;
    scene_content::WorldContentBinding Content;
    WorldHandle WorldId;
    std::uint64_t ContentBindingRevision=0;
    ControlBinding<transform::TransformControlApi> TransformAuthor;
    ControlBinding<scene_content::SceneContentControlApi> ContentOwner;
    ControlBinding<editor::EditorSimulationRequestApi> AuthorMode;
    ControlBinding<ecs_script::EcsScriptControlApi> Scripts;
    CapabilityLeaseData ScriptCatalog;
    bool ScriptsRegistered = false;
    Result<void> Bind(CommandBindContext& context) {
        auto& world=context.Get<WorldContext>();WorldId=world.GetWorld();
        auto ecs = Phase==0 ? context.Write(world.Get<ecs::EcsControlApi>()) : context.Read(world.Get<ecs::EcsControlApi>());
        if(!ecs) return Result<void>::Failure(ecs.GetError());
        Ecs=std::move(ecs).Value();
        if constexpr(Phase!=0){auto transform=Transform.Bind(context,Phase==1);if(!transform)return Result<void>::Failure(transform.GetError());}
        auto render=context.Write(world.Get<render::RenderControlApi>());
        if(!render)return Result<void>::Failure(render.GetError());
        Render=std::move(render).Value();
        if constexpr(Phase==0){
            ContentBindingRevision=State->ContentBindingRevision;
            auto own=context.Write(world.Get<scene_content::SceneContentControlApi>());if(!own)return Result<void>::Failure(own.GetError());ContentOwner=std::move(own).Value();
            auto author=context.Write(world.Get<transform::TransformControlApi>());if(!author)return Result<void>::Failure(author.GetError());TransformAuthor=std::move(author).Value();
            auto content=Content.Bind(context);if(!content)return content;
            auto mode=context.Write(world.Get<editor::EditorSimulationRequestApi>());
            if(mode)AuthorMode=std::move(mode).Value();else if(mode.GetError().Code()!="control.provider_unavailable")return Result<void>::Failure(mode.GetError());
            if (!ContentDefinitions::Get().ScriptBindings.empty() &&
                std::find(Content.Ports.begin(), Content.Ports.end(), ecs_script::TickCommandPort) != Content.Ports.end()) {
                auto scripts = context.Write(world.Get<ecs_script::EcsScriptControlApi>());
                if (!scripts) return Result<void>::Failure(Error::Compose(scripts.GetError().Code(),
                    {"Default World binding its script owner. ", scripts.GetError().Message()}));
                Scripts = std::move(scripts).Value();
                auto* capabilities = static_cast<CapabilityContext*>(context.Resolve(StableTypeIdOf<CapabilityContext>()));
                if (!capabilities)
                    return Result<void>::Failure("default_world.script_catalog_missing", "World content requires its project script catalog.");
                auto catalog = capabilities->AcquireDataForOwner({ecs_script::ScriptCatalogApi::TyeCapabilityId,
                    ecs_script::ScriptCatalogApi::TyeCapabilityVersion, sizeof(ecs_script::ScriptCatalogApi),
                    ecs_script::ScriptCatalogApi::TyeCapabilityContractHash}, State->Session.Producer);
                if (!catalog) return Result<void>::Failure(catalog.GetError());
                ScriptCatalog = std::move(catalog).Value();
            }
            State->ProjectAccess=Content.Project.Access();MaterialSet required;
            auto collected=CollectMaterials(Content.Document.Loose,required);if(!collected)return collected;
            for(const auto& source:Content.Sources){auto file=scene_content::ReadComposedContentSource(Content.Project.Access(),source.Asset());if(!file)return Result<void>::Failure(file.GetError());
                collected=CollectMaterials(file.Value()->Document,required);if(!collected)return collected;}
            for(const auto& instance:Content.Document.Instances)for(const auto& overridden:instance.Overrides)if(overridden.Record.Type==render::StaticMeshRendererType){
                auto valid=ContentDefinitions::ValidateCube(overridden.Record);if(!valid)return valid;const auto asset=ContentDefinitions::CubeMaterial(overridden.Record);required.emplace(asset.Asset.High,asset.Asset.Low);}
            if(required.empty())required.emplace(DefaultMaterial::MaterialAsset.High,DefaultMaterial::MaterialAsset.Low);
            if(required.size()>16)return Result<void>::Failure("default_world.material_capacity","The original World content binding exceeds 16 material recipes.");
            Materials.reserve(required.size());for(const auto key:required){Materials.emplace_back();auto material=Materials.back().Bind(context,Content.Project.Access(),Images,{key.first,key.second});if(!material)return material;}
            TraceMaterialRecipe("bound",WorldId,Materials.size(),Images.Count());
        }
        return Result<void>::Success();
    }
    CommandResult Run(CommandRunContext& context) noexcept {
        try {
            if constexpr(Phase==0) {
                if(ContentBindingRevision!=State->ContentBindingRevision)return CommandResult::Success();
                auto contentOwner=context.Write(ContentOwner);if(!contentOwner)return CommandResult::Fatal(contentOwner.GetError().Code(),contentOwner.GetError().Message());
                auto eb=context.Write(Ecs);auto tb=context.Write(TransformAuthor);auto rb=context.Write(Render);
                if(!eb || !tb || !rb)return CommandResult::Fatal("default_world.content_borrow","Content owner borrows failed.");
                auto e=std::move(eb).Value();auto t=std::move(tb).Value();auto r=std::move(rb).Value();
                auto imagesReady=Images.Read(context);if(!imagesReady){TraceMaterialRecipe("image-error",WorldId,Materials.size(),Images.Count(),imagesReady.GetError().Message());return CommandResult::Failure(Severity::RecoverableError,imagesReady.GetError());}
                for(auto& declared:Materials){const auto prepared=declared.Read(context,Images);const auto& material=prepared.Binding;const auto stamps=ImageStamps(prepared.Images);const SceneState::MaterialKey key{declared.Identity.High,declared.Identity.Low};const auto old=State->Materials.find(key);
                if(old==State->Materials.end() || !render::SameBinding(old->second.Binding,material) || old->second.Images!=stamps){
                    if(old==State->Materials.end() && State->Materials.size()>=64)return CommandResult::Failure(Severity::RecoverableError,"default_world.material_cache_capacity","The original primitive World material cache reached its bounded capacity.");
                    auto source=RegisterCube(r.Api(),r.Instance(),State->Owner,material,prepared.Images,declared.MaterialAddress,declared.ShaderAddress,declared.TextureAddresses,declared.Identity);
                    if(old!=State->Materials.end()){
                        struct Replacement {render::SourceHandle Before,After;} replacement{old->second.Source,source};
                        const auto updated=e.Api().Write.VisitPage(e.Api().GetWorld(e.Instance()),render::StaticMeshRendererType,0,
                            [](void* raw,const TyeEcsEntityV1*,void* data,std::uint32_t count,std::uint32_t stride){const auto& replacement=*static_cast<const Replacement*>(raw);
                                for(std::uint32_t i=0;i<count;++i){auto& renderer=*reinterpret_cast<render::StaticMeshRenderer*>(static_cast<char*>(data)+i*stride);if(renderer.Source==replacement.Before)renderer.Source=replacement.After;}return 1u;},&replacement);
                        if(updated!=TYE_ECS_OK_V1)return CommandResult::Fatal("default_world.material_instances_rejected","The original ECS owner rejected prepared material bindings.");
                    }
                    State->Materials.insert_or_assign(key,SceneState::MaterialSource{source,material,stamps,declared.MaterialAddress,declared.ShaderAddress,declared.TextureAddresses});
                    if(const auto* path=std::getenv("TYE_TEST_DEFAULT_MATERIAL_TRACE"))if(auto* file=std::fopen(path,"a")){
                        std::fprintf(file,"world=%u:%u roughness=%.9g color=%.9g,%.9g,%.9g shader=%u asset=%016llx%016llx image0=%llu image3=%llu\n",WorldId.Index,WorldId.Generation,
                            static_cast<double>(material.Parameters.Roughness),static_cast<double>(material.Parameters.BaseColorFactor[0]),static_cast<double>(material.Parameters.BaseColorFactor[1]),static_cast<double>(material.Parameters.BaseColorFactor[2]),static_cast<unsigned>(material.Shader),
                            static_cast<unsigned long long>(key.first),static_cast<unsigned long long>(key.second),static_cast<unsigned long long>(stamps[0].Version),static_cast<unsigned long long>(stamps[3].Version));std::fclose(file);}
                }}
                const auto& definitions=ContentDefinitions::Get();
                scene_content::TransformParticipant transform{&t.Api(),t.Api().GetWorld(t.Instance()),{}};
                scene_content::ScriptParticipant scripts;
                std::optional<ControlLease<ecs_script::EcsScriptControlApi>> scriptLease;
                if (Scripts.IsValid()) {
                    auto acquired = context.Write(Scripts);
                    if (!acquired) return CommandResult::Failure(Severity::RecoverableError, acquired.GetError());
                    scriptLease.emplace(std::move(acquired).Value());
                    scripts.Api = &scriptLease->Api();
                    scripts.World = scripts.Api->GetWorld(scriptLease->Instance());
                    if (!ScriptsRegistered) {
                        auto synced = ecs_script::SynchronizeScriptCatalog(ScriptCatalog, *scripts.Api, scripts.World,
                            e.Api().Read, e.Api().EntityRefs, e.Api().GetWorld(e.Instance()));
                        if (!synced) return CommandResult::Failure(Severity::RecoverableError, synced.GetError());
                        ScriptsRegistered = true;
                    }
                }
                const std::array participants{transform.Interface(), scripts.Interface()};
                auto bindings=AuthorBindings();
                if (!scriptLease) std::erase_if(bindings, [](const auto& binding) {
                    return binding.Contract.Kind == scene_document::RecordKind::Script;
                });
                const scene_content::BorrowedOwners owners{&e.Api(),e.Api().GetWorld(e.Instance()),State.get(),bindings,Content.Ports,
                    std::span(participants).first(scriptLease ? 2 : 1),&StageAuthorName};
                bool canAuthor=false;
                if(AuthorMode.IsValid()){
                    auto acquired=context.Write(AuthorMode);if(!acquired)return CommandResult::Failure(Severity::RecoverableError,acquired.GetError());
                    auto mode=std::move(acquired).Value();editor::SimulationState state;
                    canAuthor=mode.Api().ReadState && mode.Api().ReadState(mode.Instance(),&state) && state.Mode!=editor::SimulationMode::Running && !state.StepPending && !state.AuthoringBlocked;
                }
                auto applied=State->Session.Step(context,owners,Content,definitions.Types,WorldId,canAuthor);
                if(!applied){TraceMaterialRecipe("content-error",WorldId,Materials.size(),Images.Count(),applied.GetError().Message());return CommandResult::Failure(Severity::RecoverableError,applied.GetError());}
                if(State->Session.RebindRequested && !State->Session.Dirty){TraceMaterialRecipe("rebind",WorldId,Materials.size(),Images.Count());auto host=State->Host.lock();if(!host)return CommandResult::Fatal("content.source_host_retired","The original content SystemHost is no longer live.");RegisterDefaultWorld(*host,State);auto refreshed=State->Session.RequestBindingRefresh(context,WorldId);if(!refreshed)return CommandResult::Failure(Severity::RecoverableError,refreshed.GetError());State->Session.RebindRequested=false;}
                return CommandResult::Success();
            }
            auto eb=Phase==0 ? context.Write(Ecs) : context.Read(Ecs);
            auto tb=Transform.Borrow(context);
            auto rb=context.Write(Render);
            if(!eb || !tb || !rb) return CommandResult::Fatal("default_world.borrow","Default World borrow failed.");
            auto e=std::move(eb).Value();auto t=std::move(tb).Value();auto r=std::move(rb).Value();
            auto* ew=e.Api().GetWorld(e.Instance());
            if constexpr(Phase==1) {
                State->Initialized=true;
            } else {
                struct Update { const transform::TransformDataLease* T;const ControlLease<ecs::EcsControlApi>* E; };
                Update update{&t,&e};
                struct Lighting { Update* U;std::vector<render::Light> Lights;render::Environment Sky{};unsigned Skies=0; } lights{&update,{}, {},0};
                if(e.Api().Read.VisitPage(ew,LightType,1,
                    [](void* p,const TyeEcsEntityV1* entities,const void* data,std::uint32_t count,std::uint32_t stride)->std::uint32_t{
                        auto& out=*static_cast<Lighting*>(p);auto& u=*out.U;
                        for(unsigned i=0;i<count;++i){
                            if(out.Lights.size()==render::MaxLights)throw std::length_error("Light budget exceeded.");
                            auto light=*reinterpret_cast<const render::Light*>(static_cast<const char*>(data)+i*stride);
                            TyeTransformTrsV3 world{};
                            if(u.T->GetWorld(*u.E,entities[i],world)==TYE_TRANSFORM_OK_V3){
                                auto m=Matrix(world);light.Position[0]=m[12];light.Position[1]=m[13];light.Position[2]=m[14];
                                light.Direction[0]=-m[8];light.Direction[1]=-m[9];light.Direction[2]=-m[10];
                            }out.Lights.push_back(light);
                        }return 1;
                    },&lights)!=TYE_ECS_OK_V1)throw std::runtime_error("Light extraction failed.");
                if(e.Api().Read.VisitPage(ew,EnvironmentType,0,
                    [](void* p,const TyeEcsEntityV1*,const void* data,std::uint32_t count,std::uint32_t stride)->std::uint32_t{
                        auto& out=*static_cast<Lighting*>(p);
                        for(unsigned i=0;i<count;++i){if(++out.Skies>1)throw std::runtime_error("Only one active World environment is supported.");
                            out.Sky=*reinterpret_cast<const render::Environment*>(static_cast<const char*>(data)+i*stride);}return 1;
                    },&lights)!=TYE_ECS_OK_V1)throw std::runtime_error("Sky extraction failed.");
                render::LightingView view{};view.Sky=lights.Sky;view.Lights=lights.Lights.data();view.Count=lights.Lights.size();
                if(r.Api().PublishLighting(r.Instance(),&view)!=render::Status::Ok)throw std::runtime_error("Lighting publication failed.");
                render::DirectionalShadow shadow{.Enabled=0};
                for(unsigned i=0;i<lights.Lights.size();++i)
                    if(render::BuildDirectionalShadow(lights.Lights[i],i,{0,0,0},24,shadow))break;
                for(std::uint64_t identity=1;identity<=2;++identity) {
                    const auto status=r.Api().PublishShadow(r.Instance(),identity,&shadow);
                    if(status!=render::Status::Ok && status!=render::Status::NotFound)
                        throw std::runtime_error("Directional shadow publication failed.");
                }
                if(const auto* path=std::getenv("TYE_TEST_DEFAULT_WORLD_CONTENT_TRACE")){
                    std::uint64_t revision=14695981039346656037ull;
                    if(State->Session.Runtime)for(const auto& instance:State->Session.Runtime->Instances()){
                        revision^=instance.Source->Revision;revision*=1099511628211ull;
                        revision^=instance.Overrides.size();revision*=1099511628211ull;
                    }
                    if(revision!=State->ContentTraceRevision){
                        State->ContentTraceRevision=revision;
                        if(auto* file=std::fopen(path,"a")){
                            std::fprintf(file,"world=%u:%u revision=%llu entities=%u lights=",WorldId.Index,WorldId.Generation,
                                static_cast<unsigned long long>(revision),e.Api().Read.Count(ew));
                            for(const auto& light:lights.Lights)std::fprintf(file,"%.9g,",static_cast<double>(light.Intensity));
                            std::fputs(" members=",file);
                            for(const auto& instance:State->Session.Runtime->Instances())for(const auto& member:instance.Members)
                                std::fprintf(file,"%llu:%u:%u:%llu:%llu,",static_cast<unsigned long long>(instance.Handle.Value),member.Entity.Slot,member.Entity.Generation,
                                    static_cast<unsigned long long>(member.Reference.High),static_cast<unsigned long long>(member.Reference.Low));
                            std::fputc('\n',file);std::fclose(file);
                        }
                    }
                }
                if(!State->Traced) {
                    State->Traced=true;
                    if(const auto* path=std::getenv("TYE_TEST_RENDER_RESOURCE_STATS")) {
                        render::WorldRenderId id{};render::ResourceStats stats{};
                        if(r.Api().ReadRenderId(r.Instance(),&id)!=render::Status::Ok ||
                           r.Api().ReadResourceStats(r.Instance(),&stats)!=render::Status::Ok)
                            throw std::runtime_error("Render identity/cache diagnostics are unavailable.");
                        if(auto* file=std::fopen(path,"a")) {
                            std::fprintf(file,"world=%u generation=%u render_id=%llu mesh_uploads=%llu image_uploads=%llu meshes=%u images=%u\n",
                                id.World.Index,id.World.Generation,static_cast<unsigned long long>(id.Registration),
                                static_cast<unsigned long long>(stats.MeshUploads),static_cast<unsigned long long>(stats.ImageUploads),
                                stats.ResidentMeshes,stats.ResidentImages);std::fclose(file);
                        }
                    }
                    if(const auto* path=std::getenv("TYE_TEST_DEFAULT_WORLD_TRACE"))
                        if(auto* file=std::fopen(path,"a")){std::fprintf(file,"entities=%u sky=%u lights=%zu cubes=%u\n",
                            e.Api().Read.Count(ew),lights.Skies,lights.Lights.size(),e.Api().Read.ComponentCount(ew,render::StaticMeshRendererType));std::fclose(file);}
                }
            }
            return CommandResult::Success();
        } catch(const std::exception& error){TraceMaterialRecipe("run-error",WorldId,Materials.size(),Images.Count(),error.what());return CommandResult::Fatal("default_world.failed",error.what());}
        catch(...){return CommandResult::Fatal("default_world.failed","Default World raised an exception.");}
    }
};
struct ViewCommand {
    ControlBinding<window::WindowControlApi> Window;ControlBinding<render::RenderControlApi> Render;
    ControlBinding<ui::GameUiControlApi> Ui;
    ControlBinding<window::WindowPointerApi> Pointer;
    UiPresentation UiView;
    render_ecs::CameraPreparation Cameras;
    PassPreview Preview;
    std::vector<render_pipeline::PreparedPipeline> Pipelines;
    std::array<std::vector<render_pipeline::PreparedPipeline::Locals>,2> Instances;
    std::size_t DefaultPipelineIndex = 0;
    std::array<std::optional<std::size_t>,2> Published{};
    std::array<float,3> Eye{4,3,6};float Yaw=.588f,Pitch=.395f;
    double MotionX=0,MotionY=0;bool HasMotion=false;
    std::chrono::steady_clock::time_point Last=std::chrono::steady_clock::now();
    Result<void> Bind(CommandBindContext& context){
        auto& world=context.Get<WorldContext>();auto w=context.Write(world.Get<window::WindowControlApi>());auto r=context.Write(world.Get<render::RenderControlApi>());
        if(!w || !r)return Result<void>::Failure("default_world.view_bind","Default World view providers are unavailable.");
        Window=std::move(w).Value();Render=std::move(r).Value();
        auto e=UiView.Runtime.Bind(context);auto u=context.Write(world.Get<ui::GameUiControlApi>());
        auto p=context.Write(world.Get<window::WindowPointerApi>());
        if(!e)return Result<void>::Failure(e.GetError());
        if(!u)return Result<void>::Failure(u.GetError());
        if(!p)return Result<void>::Failure(p.GetError());
        Preview.Bind(context);
        auto cameras = Cameras.Bind(context);
        if (!cameras) return cameras;
        std::vector<render_pipeline::PreparedPipeline> pipelines;
        for (const auto& asset : default_pipeline::Pipelines) {
            const auto source = default_pipeline::Resource(asset.Name);
            if (!source)
                return Result<void>::Failure("default_world.pipeline_missing","Missing render configuration source.");
            auto pipeline = render_pipeline::PreparedPipeline::Prepare(*source,
                MakeTypeId(std::string(default_pipeline::Revision) + std::string(asset.Name)),
                1, default_pipeline::Resource, default_pipeline::Types(), {asset.High,asset.Low});
            if (!pipeline) return Result<void>::Failure(pipeline.GetError());
            auto native = pipeline.Value().BindNativeProviders(context);
            if (!native) return native;
            if (asset.Name == "StandardForward.pipeline.json") DefaultPipelineIndex = pipelines.size();
            pipelines.push_back(std::move(pipeline).Value());
        }
        for (auto& view:Instances) {
            view.clear();
            view.resize(pipelines.size());
            for (std::size_t i=0;i<pipelines.size();++i) {
                auto bound=pipelines[i].BindInstances(context,view[i]);
                if (!bound) return bound;
            }
        }
        Pipelines = std::move(pipelines);
        Ui=std::move(u).Value();Pointer=std::move(p).Value();return Result<void>::Success();
    }
    CommandResult Run(CommandRunContext& context) noexcept {
        auto wb=context.Write(Window);auto rb=context.Write(Render);
        if(!wb || !rb)return CommandResult::Fatal("default_world.view_borrow","Default World view borrow failed.");
        auto w=std::move(wb).Value();auto r=std::move(rb).Value();
        const auto now=std::chrono::steady_clock::now();const float dt=std::clamp(std::chrono::duration<float>(now-Last).count(),0.f,.1f);Last=now;
        window::InputSnapshot route{};
        if(!w.Api().ReadInput(w.Instance(),&route)){HasMotion=false;return CommandResult::Success();}
        std::array<std::optional<render_ecs::CameraPreparation::CameraView>,2> authored{};
        std::array<std::size_t,2> pipelineIndices{DefaultPipelineIndex,DefaultPipelineIndex};
        auto collected = Cameras.Read(context,[&](const auto& camera) {
            const auto id = camera.View.Identity;
            if (id > authored.size() || authored[id-1])
                return Result<void>::Failure("default_world.camera_route","A template view must have at most one assigned camera.");
            if (camera.Component.Enabled) {
                const auto& assets = default_pipeline::Pipelines;
                const auto found = std::find_if(assets.begin(),assets.end(),[&](const auto& asset) {
                    return asset.High == camera.Component.PipelineHigh && asset.Low == camera.Component.PipelineLow;
                });
                if (found == assets.end())
                    return Result<void>::Failure("default_world.camera_pipeline_missing","The selected camera pipeline is absent from this project build.");
                pipelineIndices[id-1] = static_cast<std::size_t>(found-assets.begin());
            }
            authored[id-1] = camera;
            return Result<void>::Success();
        });
        if (!collected) return CommandResult::Failure(Severity::RecoverableError,collected.GetError());
        for(std::uint64_t identity=1;identity<=2;++identity){
            const auto& camera = authored[identity-1];
            if (camera && !camera->Component.Enabled) {
                const auto status = r.Api().RemoveView(r.Instance(),identity);
                if (status != render::Status::Ok && status != render::Status::NotFound)
                    return CommandResult::Fatal("default_world.camera_retire","Could not retire the disabled camera view.");
                Published[identity-1].reset();
                continue;
            }
            if(!w.Api().OpenEmbeddedView(w.Instance(),identity))return CommandResult::Fatal("default_world.view_open","Embedded view open failed.");
            window::PresentationTarget target{};if(!w.Api().ReadViewTarget(w.Instance(),identity,&target))continue;
            if(target.DrawableWidth<=0 || target.DrawableHeight<=0)continue;
            render::View view{};view.Identity=identity;view.Projection=render::ViewProjection::Camera;
            view.Lens.Aspect=float(target.DrawableWidth)/float(target.DrawableHeight);
            view.Pose.Eye={4,3,6};view.Pose.Forward={-4,-3,-6};
            if(identity==2){
                window::InputSnapshot input{};
                if(w.Api().ReadViewInput(w.Instance(),identity,&input)){
                    if(HasMotion){Yaw-=float(input.MouseRightDragTotalX-MotionX)*.004f;Pitch=std::clamp(Pitch+float(input.MouseRightDragTotalY-MotionY)*.004f,-1.5f,1.5f);}
                    MotionX=input.MouseRightDragTotalX;MotionY=input.MouseRightDragTotalY;HasMotion=true;
                    const std::array<float,3> forward{-std::sin(Yaw)*std::cos(Pitch),-std::sin(Pitch),-std::cos(Yaw)*std::cos(Pitch)};
                    if(input.MouseButtons&window::MouseRightButton){
                        const float speed=dt*((input.Keys&window::KeyRun)?10.f:4.f);
                        const float f=float(bool(input.Keys&window::KeyForward))-float(bool(input.Keys&window::KeyBackward));
                        const float s=float(bool(input.Keys&window::KeyRight))-float(bool(input.Keys&window::KeyLeft));
                        Eye[0]+=speed*(forward[0]*f+std::cos(Yaw)*s);Eye[1]+=speed*forward[1]*f;
                        Eye[2]+=speed*(forward[2]*f-std::sin(Yaw)*s);
                        Eye[1]+=speed*(float(bool(input.Keys&window::KeyAscend))-float(bool(input.Keys&window::KeyDescend)));
                    }view.Pose.Forward=forward;
                }view.Pose.Eye=Eye;
            }
            if (camera) {
                const float aspect = view.Lens.Aspect;
                view = camera->View;
                view.Lens.Aspect = aspect;
            }
            auto& published = Published[identity-1];
            if (!published && r.Api().PublishView(r.Instance(),&view) != render::Status::Ok)
                return CommandResult::Fatal("default_world.camera","Default camera publication failed.");
            const auto pipeline = pipelineIndices[identity-1];
            const auto& plan=Preview.Read(pipeline,Pipelines[pipeline],r.Api(),r.Instance(),identity,bool(published));
            auto collectedPasses=plan.Collect(Instances[identity-1][pipeline],context,r.Api(),r.Instance(),identity);
            if (!collectedPasses) return CommandResult::Failure(Severity::RecoverableError,collectedPasses.GetError());
            if (published != pipeline) {
                if (plan.Publish(r.Api(),r.Instance(),identity) != render::Status::Ok) {
                    if (!published) r.Api().RemoveView(r.Instance(),identity);
                    return CommandResult::Failure(Severity::RecoverableError,
                        Error("default_world.pipeline","Camera pipeline publication failed."));
                }
                published = pipeline;
            }
            if (r.Api().PublishView(r.Instance(),&view) != render::Status::Ok)
                return CommandResult::Fatal("default_world.camera","Default camera publication failed.");
            if(identity==window::GameViewIdentity) {
                try {
                    auto ub=context.Write(Ui);auto pb=context.Write(Pointer);
                    if(!ub || !pb)return CommandResult::Fatal("default_world.ui_borrow","Game UI borrow unavailable.");
                    auto u=std::move(ub).Value();auto p=std::move(pb).Value();
                    UiView.Tick(context,u.Api(),u.Instance(),p.Api(),p.Instance(),r.Api(),r.Instance(),target,dt);
                } catch(const std::exception& error) {
                    return CommandResult::Fatal("default_world.ui_failed",error.what());
                }
            }
            if(identity==2){
                render::RenderDispatchToken token{};
                if(r.Api().ReadDispatchToken(r.Instance(),&token)!=render::Status::Ok ||
                    !w.Api().QueuePresentation(w.Instance(),identity,0,&token,sizeof(token)))
                    return CommandResult::Fatal("default_world.presentation","World presentation queue failed.");
            }
        }return CommandResult::Success();
    }
};
}
void RegisterDefaultWorld(WorldCommandSystemHost& host,std::shared_ptr<SceneState> state){
    auto u=host.BeginUpdate();
    for(const auto command:state->Commands)if(command.IsValid() && !u.Remove(command))throw std::runtime_error("Could not replace the original content binding commands.");
    auto seed=u.Bind<SceneCommand<0>>(CommandSpec{.Name="DefaultWorld.Seed"},state);
    auto init=u.Bind<SceneCommand<1>>(CommandSpec{.Name="DefaultWorld.Initialize"},state);
    auto publish=u.Bind<SceneCommand<2>>(CommandSpec{.Name="DefaultWorld.Publish"},state);
    using Prepare = tye::project_render::PrepareCommand;
    auto prepare=u.Bind<Prepare>(CommandSpec{.Name="DefaultWorld.RenderPrepare"},
        nullptr, std::uint64_t{1}, Prepare::GraphPublication::PerView);
    if(!seed || !init || !publish || !prepare ||
        !u.DependsOn(prepare.Value(),publish.Value()) || !u.Export(tye::project_render::PreparePort,prepare.Value()) || !u.DependsOn(init.Value(),seed.Value()) || !u.DependsOn(publish.Value(),init.Value()) ||
        !u.Export(SeedPort,seed.Value()) || !u.Export(InitializePort,init.Value()) || !u.Export(PublishPort,publish.Value()) || !u.Commit())
        throw std::runtime_error("Default World command publication failed.");
    state->Commands={seed.Value(),init.Value(),publish.Value(),prepare.Value()};
}
void RegisterDefaultViews(WorldCommandSystemHost& host){
    auto u=host.BeginUpdate();auto views=u.Bind<ViewCommand>(CommandSpec{.Name="DefaultWorld.Views"});
    if(!views || !u.Export(ViewsPort,views.Value()) || !u.Commit())throw std::runtime_error("Default view command publication failed.");
}
}
