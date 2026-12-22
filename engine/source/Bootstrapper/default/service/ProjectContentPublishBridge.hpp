#pragma once
#include <SceneContent/include/Interface/tye/scene_content/ContentValidationApi.hpp>
#include "ProjectSession.hpp"
#include <SceneContent/include/Interface/tye/scene_content/ContentPublishApi.hpp>
#include <SceneContent/include/Support/tye/scene_content/ContentFiles.hpp>
#include <SceneContent/include/Support/tye/scene_content/WorldContent.hpp>
#include <Ecs/include/Interface/tye/ecs/EcsControlApi.hpp>
#include <Transform/include/Interface/tye/transform/TransformControlApi.hpp>
#include <EcsScript/include/Interface/tye/ecs_script/EcsScriptControlApi.hpp>
#include <Editor/include/Interface/tye/editor/EditorSimulationApi.hpp>
#include <Executor/include/coreOnly/tye/execution/AsyncCAbiHostBridge.hpp>
#include <Executor/include/coreOnly/tye/execution/CommandRunContextHostAccess.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/Scheduler.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldManager.hpp>
#include <common/include/coreOnly/tye/common/BudgetLedger.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeControl.hpp>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <optional>

namespace tye::service {
class ProjectContentPublishBridge final {
    using Api=scene_content::ContentPublishApi;
    using Phase=scene_content::ContentPublishPhase;
    using Ticket=scene_content::ContentPublishTicket;
    using ResultRecord=scene_content::ContentPublishResult;
    static constexpr std::size_t Capacity=16,MaximumWorlds=64;
    static constexpr std::uint64_t MaximumQueuedBytes=32ull*1024*1024;
    struct WorldRow final {
        WorldHandle World;
        bool Resume=false,Used=false,Adopted=false,Finished=false,BindingsReady=false;
        RuntimeChangeTicket BindingTicket;
        WorldManager::AuthorControlInfo SourceInfo,EcsInfo;
        std::optional<WorldManager::AuthorControlInfo> TransformInfo,ScriptInfo,SimulationInfo,RenderInfo;
        std::optional<WorldManager::QuiescedControlView> Source,Ecs,Transform,Scripts,Simulation,Render;
        std::shared_ptr<AsyncQuiesceTransaction> Async;
        scene_content::ContentSourceToken Token;
    };
    struct Operation final {
        BudgetReservation Storage;
        Ticket Handle;
        ModuleGenerationOwner Producer;
        WorldHandle Origin;
        std::uint64_t Expected=0,AssetHigh=0,AssetLow=0,Bytes=0;
        std::string Text,LocalText;
        bool Relocating=false;
        bool Refreshing=false;
        TypeId AssetType=0;
        std::optional<scene_content::ContentInstanceIntent> InstanceIntent;
        project::abi::AuthorFileObservation WorldObservation;
        std::string WorldText,WorldCandidateText;
        std::optional<scene_content::ObservedFile> WorldFile;
        std::string SourcePath,DestinationPath;
        std::array<project::abi::AuthorFileObservation,4> FileInputs{};
        std::optional<scene_content::ContentSourceLocalChange> Local;
        ResultRecord Status;
        bool Cancel=false,Started=false,Failure=false,Cleanup=false,Prepared=false,Closing=false;
        std::optional<scene_content::LoadedContentFile> File;
        std::optional<scene_content::PreparedContentComposition> Composition;
        struct SourceRead {scene_document::AssetId Asset;scene_content::LoadedContentFile Input;};
        std::vector<SourceRead> SourceInputs;
        std::uint64_t SourceInputBytes=0;
        bool CompositionStorage=false;
        std::optional<scene_content::ObservedFile> AssetFile;
        project::abi::AuthorFileObservation AssetObservation;
        project::abi::AuthorFileDraft AssetDraft;
        std::optional<WorldQuiesceTransaction> Gate;
        std::vector<WorldRow> Worlds;
        std::vector<scene_content::ContentPublishImpact> Impacts;
        struct ResourceRead {scene_content::ContentResourceRequest Request;std::string Address;std::shared_ptr<detail::ResourceLoadRequest> Acquisition;};
        std::vector<ResourceRead> Resources;
        Error FailureError;
    };
    struct DeleteOperation final {
        void operator()(Operation* operation)const noexcept{auto storage=std::move(operation->Storage);delete operation;}
    };
    WorldManager& _worlds;
    ModuleManager& _modules;
    Scheduler& _scheduler;
    ResourceManager& _resources;
    BudgetLedger& _budget;
    RuntimeControl& _runtime;
    project::AuthoringBinding _project;
    Api _api;
    std::mutex _mutex;
    std::array<std::shared_ptr<Operation>,Capacity> _operations;
    std::uint64_t _provider=0,_next=1,_bytes=0;
    bool _closing=false;

    struct ResourceContext {ProjectContentPublishBridge* Owner;Operation* Value;};
    Result<void> AdmitCompositionStorage(Operation& operation){
        if(operation.CompositionStorage)return Result<void>::Success();
        constexpr std::uint64_t bytes=4ull*scene_document::MaxEncodedBytes+scene_document::MaxNodes*(sizeof(scene_document::ComposedMemberOrigin)+2ull*scene_document::MaxPrefabDepth*sizeof(scene_document::AuthoredId));
        auto classified=operation.Storage.ReclassifyValue(BudgetValueKind::Estimated,2);if(!classified)return classified;
        auto admitted=operation.Storage.Resize(operation.Storage.Bytes()+bytes);if(!admitted)return admitted;operation.CompositionStorage=true;return Result<void>::Success();
    }
    std::uint32_t ReadSource(Operation& operation,const scene_content::ContentSourceReadRequest* input,void* captured,
        scene_content::ContentSourceTextCapture capture,abi::ModuleError* error)noexcept{
        try{
            if(!input || input->StructSize<sizeof(*input) || input->Reserved || !(input->AssetHigh|input->AssetLow) || !capture){SetError(error,{"content.source_read_invalid","Source preparation requires a complete source identity, expected raw revision and lexical capture."});return 0;}
            const scene_document::AssetId asset{input->AssetHigh,input->AssetLow};
            if(asset==scene_document::AssetId{operation.AssetHigh,operation.AssetLow}){SetError(error,{"content.source_read_candidate","Use the original supplied candidate for the source being published."});return 0;}
            auto admitted=AdmitCompositionStorage(operation);if(!admitted){SetError(error,admitted.GetError());return 0;}
            if(operation.Composition)for(const auto& dependency:operation.Composition->Value.Dependencies)if(dependency.Asset.Asset==asset){
                if(input->ExpectedRevision && dependency.Revision!=input->ExpectedRevision){SetError(error,{"content.source_dependency_stale","An original composed source input changed before preparation."});return 0;}
                const project::abi::ProjectAssetId id{asset.High,asset.Low};project::abi::ProjectAssetLocation location;
                if(!_project.Assets().Resolve(_project.Assets().Context,_project.Session(),&id,1,&location,1,error) || location.Asset!=id || !std::memchr(location.ProjectPath,0,sizeof(location.ProjectPath)))return 0;
                for(const auto& file:operation.Composition->Inputs)if(file.Path==location.ProjectPath)return capture(captured,file.Bytes.data(),file.Bytes.size(),dependency.Revision,error);
            }
            auto found=std::find_if(operation.SourceInputs.begin(),operation.SourceInputs.end(),[&](const auto& value){return value.Asset==asset;});
            if(found==operation.SourceInputs.end()){
                if(operation.SourceInputs.size()>=scene_document::MaxPrefabReferences){SetError(error,{"content.source_read_capacity","One source publication exceeds its bounded original input capacity."});return 0;}
                auto source=scene_content::ReadContentSource(_project.Access(),{asset,{}});if(!source){SetError(error,source.GetError());return 0;}
                if(source.Value().File.Bytes.size()>scene_document::MaxEncodedBytes-operation.SourceInputBytes){SetError(error,{"content.source_read_capacity","The original source input text union exceeds its bounded capacity."});return 0;}
                if(input->ExpectedRevision && source.Value().Source->Revision!=input->ExpectedRevision){SetError(error,{"content.source_dependency_stale","An original live source differs from its current project input; settle that update before saving."});return 0;}
                auto guarded=source.Value().File.Prepare(source.Value().File.Bytes);if(!guarded){SetError(error,guarded.GetError());return 0;}
                const auto bytes=source.Value().File.Bytes.size();operation.SourceInputs.push_back({asset,std::move(source).Value()});operation.SourceInputBytes+=bytes;found=std::prev(operation.SourceInputs.end());
            }
            if(input->ExpectedRevision && found->Input.Source->Revision!=input->ExpectedRevision){SetError(error,{"content.source_dependency_stale","Two affected root snapshots disagree on an original source revision."});return 0;}
            return capture(captured,found->Input.File.Bytes.data(),found->Input.File.Bytes.size(),found->Input.Source->Revision,error);
        }catch(const std::exception& exception){SetError(error,{"content.source_read_failed",exception.what()});return 0;}
        catch(...){SetError(error,{"content.source_read_failed","Could not retain the original bounded source preparation inputs."});return 0;}
    }
    std::uint32_t ReadResource(Operation& operation,const scene_content::ContentResourceRequest* input,void* captured,
        scene_content::ContentResourceCapture capture,abi::ModuleError* error)noexcept{
        try{
            if(!input || input->StructSize<sizeof(*input) || input->Reserved || !(input->AssetHigh|input->AssetLow) || !input->StableType || !capture ||
                !std::memchr(input->Subresource,0,sizeof(input->Subresource)) || !*input->Subresource || !input->View.ViewId || !input->View.LayoutHash || !input->View.Version || input->View.Reserved){
                SetError(error,{"content.resource_prepare_invalid","Resource preparation needs a complete asset identity, subasset, View contract and lexical capture."});return 0;}
            const std::string_view subresource(input->Subresource);
            if(subresource.find_first_of("#?\\")!=subresource.npos || std::any_of(subresource.begin(),subresource.end(),[](unsigned char c){return c<32 || c==127;})){
                SetError(error,{"content.resource_subasset_invalid","Resource preparation subasset key is invalid."});return 0;}
            const project::abi::ProjectAssetId id{input->AssetHigh,input->AssetLow};project::abi::ProjectAssetLocation location;
            if(!_project.Assets().Resolve(_project.Assets().Context,_project.Session(),&id,1,&location,1,error))return 0;
            if(location.Asset!=id || !std::memchr(location.ResourcePath,0,sizeof(location.ResourcePath)) || !*location.ResourcePath){SetError(error,{"content.resource_location_invalid","The original asset resolver returned an incomplete resource address."});return 0;}
            std::string address(location.ResourcePath);
            if(address.find('#')!=address.npos || address.find('?')!=address.npos){
                SetError(error,{"content.resource_location_invalid","Resource preparation source paths with address separators require an explicit importer locator contract."});return 0;
            }
            address+="#";address+=input->Subresource;
            auto found=std::find_if(operation.Resources.begin(),operation.Resources.end(),[&](const auto& row){return row.Request.AssetHigh==input->AssetHigh && row.Request.AssetLow==input->AssetLow && row.Request.StableType==input->StableType &&
                !std::strcmp(row.Request.Subresource,input->Subresource) && row.Request.View.ViewId==input->View.ViewId && row.Request.View.LayoutHash==input->View.LayoutHash && row.Request.View.Version==input->View.Version;});
            if(found==operation.Resources.end()){
                if(operation.Resources.size()>=64){SetError(error,{"content.resource_prepare_capacity","One source publication exceeds its original 64 resource preparation capacity."});return 0;}
                operation.Resources.reserve(64);
                TyeAbiResourceLoadRequestV1 request{};request.StructSize=sizeof(request);request.Policy=TYE_ABI_RESOURCE_LOAD_SHARED_READ_ONLY;request.StableType=input->StableType;request.Address={address.data(),address.size()};
                auto declared=_resources.DeclareScopedLoad(request);if(!declared){SetError(error,declared.GetError());return 0;}
                operation.Resources.push_back({*input,address,std::move(declared).Value()});found=std::prev(operation.Resources.end());
                auto prepared=_resources.PrepareScopedLoad(found->Acquisition);if(!prepared){SetError(error,prepared.GetError());return 0;}
            }else if(found->Address!=address){SetError(error,{"content.resource_location_changed","Resource location changed during its original source preparation."});return 0;}
            struct Capture {void* User;scene_content::ContentResourceCapture Function;};Capture callback{captured,capture};
            const auto acquisition=found->Acquisition;
            auto result=_resources.ReadPreparedView(acquisition,input->View,&callback,+[](void* raw,const TyeResourceViewExportV1& view,Revision revision)->Result<void>{
                auto& callback=*static_cast<Capture*>(raw);abi::ModuleError error{};
                return callback.Function(callback.User,&view,revision,&error)?Result<void>::Success():Result<void>::Failure(NativeError(error,"The original domain rejected its prepared resource View."));
            });
            if(!result){SetError(error,result.GetError());return 0;}if(error)*error={};return 1;
        }catch(const std::exception& exception){SetError(error,{"content.resource_prepare_failed",exception.what()});return 0;}
        catch(...){SetError(error,{"content.resource_prepare_failed","The original Host resource preparation could not retain its complete candidate."});return 0;}
    }

    static void SetError(abi::ModuleError* output,const Error& error)noexcept{
        if(!output)return;*output={};const auto code=error.Code(),message=error.Message();
        std::memcpy(output->Code,code.data(),std::min(code.size(),sizeof(output->Code)-1));
        std::memcpy(output->Message,message.data(),std::min(message.size(),sizeof(output->Message)-1));
    }
    static Error NativeError(const abi::ModuleError& error,std::string_view fallback){
        return Error::FromBuffers(error.Code,error.Message,"project.content_publish_failed",fallback);
    }
    template<std::size_t N>static void CopyName(char (&output)[N],std::string_view input)noexcept{
        auto size=std::min(input.size(),N-1);if(size<input.size())while(size && (static_cast<unsigned char>(input[size])&0xc0u)==0x80u)--size;
        if(size)std::memcpy(output,input.data(),size);output[size]=0;
    }
    bool Caller(ModuleGenerationOwner producer,WorldHandle origin)const noexcept{
        const auto evidence=CurrentCommandCallbackEvidence();if(!evidence.Context || !evidence.Context->Execution().IsValid())return false;
        const auto metadata=detail::CommandRunContextHostAccess::Inspect(*evidence.Context);
        const auto* context=static_cast<const Api*>(evidence.Context->Resolve(StableTypeIdOf<Api>()));
        return context && context->Context==this && context->InterfaceHash==Api::ContractHash && metadata.Owner==producer && metadata.World==origin;
    }
    std::shared_ptr<Operation> Find(Ticket handle){
        if(!handle.IsValid() || handle.Provider!=_provider)return {};
        for(const auto& operation:_operations)if(operation && operation->Handle.Value==handle.Value)return operation;
        return {};
    }
    void Status(Operation& operation,Phase phase,const Error* error=nullptr){
        std::lock_guard lock(_mutex);operation.Status.Phase=phase;
        if(error)SetError(&operation.Status.Error,*error);
        else if(phase==Phase::Completed)operation.Status.Error={};
        if(const auto* path=std::getenv("TYE_TEST_CONTENT_PUBLICATION_TRACE"))if(auto* trace=std::fopen(path,"a")){
            std::fprintf(trace,"ticket=%llu phase=%u saved=%u worlds=%u adopted=%u code=%s message=%s impacts=%u\n",
                static_cast<unsigned long long>(operation.Handle.Value),static_cast<unsigned>(phase),operation.Status.SourceSaved,
                operation.Status.Worlds,operation.Status.AdoptedWorlds,operation.Status.Error.Code,operation.Status.Error.Message,operation.Status.AffectedInstances);std::fclose(trace);
        }
    }
    void Fail(Operation& operation,Error error){operation.Failure=true;operation.FailureError=std::move(error);operation.Cleanup=true;}
    bool Saved(const Operation& operation)const noexcept{return operation.Status.SourceSaved!=0;}
    bool ProducerCurrent(const Operation& operation)const noexcept{
        return _modules.IsActive(operation.Producer.Module) &&
            _modules.GetCodeGeneration(operation.Producer.Module)==operation.Producer.CodeGeneration &&
            (!operation.Origin.IsValid() || _worlds.Get(operation.Origin));
    }
    template<class T> Result<WorldManager::QuiescedControlView> Read(const Operation& operation,const WorldManager::AuthorControlInfo& info,abi::AccessMode access=abi::AccessMode::Write){
        return _worlds.ReadQuiescedControl(*operation.Gate,info.Target,T::TyeInterfaceVersion,sizeof(T),T::TyeContractHash,access);
    }
    template<class T> Result<std::optional<WorldManager::AuthorControlInfo>> Optional(WorldHandle world){
        auto info=_worlds.FindAuthorControl(world,T::TyeControlType);
        if(!info){if(info.GetError().Code()=="control.provider_unavailable")return Result<std::optional<WorldManager::AuthorControlInfo>>::Success({});
            return Result<std::optional<WorldManager::AuthorControlInfo>>::Failure(info.GetError());}
        return Result<std::optional<WorldManager::AuthorControlInfo>>::Success(info.Value());
    }
    static const scene_content::ContentSourceAuthorApi* SourceApi(const WorldRow& row)noexcept{
        return row.Source?static_cast<const scene_content::SceneContentControlApi*>(row.Source->Interface)->Source:nullptr;
    }
    Result<void> StartAsset(Operation& operation){
        const project::abi::ProjectAssetId id{operation.AssetHigh,operation.AssetLow};project::abi::ProjectAssetLocation location;abi::ModuleError error{};
        const auto& assets=_project.Assets();
        if(!assets.Resolve(assets.Context,_project.Session(),&id,1,&location,1,&error))return Result<void>::Failure(NativeError(error,"The original asset identity is unavailable."));
        if(location.Asset!=id || !std::memchr(location.ProjectPath,0,sizeof(location.ProjectPath)))return Result<void>::Failure("content.asset_location_invalid","The asset resolver returned an incomplete original source location.");
        operation.SourcePath=location.ProjectPath;
        project::abi::AuthorFileObservationInfo observed;
        const auto& files=_project.Files();
        if(!files.Describe(files.Context,_project.Session(),operation.AssetObservation,&observed,&error))return Result<void>::Failure(NativeError(error,"The original material author observation is no longer live."));
        if(!std::memchr(observed.ProjectPath,0,sizeof(observed.ProjectPath)) || operation.SourcePath!=observed.ProjectPath || !observed.Exists || observed.Bytes!=operation.LocalText.size())
            return Result<void>::Failure("content.asset_observation_invalid","The asset publication must retain the exact original file observation and source location.");
        const auto extension=std::filesystem::path(operation.SourcePath).extension().string();
        if(extension!=".material")return Result<void>::Failure("content.asset_type_unsupported","Dependency publication currently requires a material source.");
        auto file=scene_content::ObservedFile::Read(_project.Access(),operation.SourcePath);if(!file)return Result<void>::Failure(file.GetError());
        if(!file.Value().Exists || file.Value().Bytes!=operation.LocalText)return Result<void>::Failure("content.asset_conflict","The asset changed after its original draft was opened; retain the draft and reload before saving.");
        operation.AssetFile.emplace(std::move(file).Value());
        if(!files.Prepare(files.Context,_project.Session(),operation.AssetObservation,reinterpret_cast<const std::uint8_t*>(operation.Text.data()),operation.Text.size(),&operation.AssetDraft,&error))
            return Result<void>::Failure(NativeError(error,"The original material observation changed before dependency publication."));
        auto acquired=_modules.Capabilities().AcquireData({scene_content::ContentValidationApi::TyeCapabilityId,scene_content::ContentValidationApi::TyeCapabilityVersion,
            sizeof(scene_content::ContentValidationApi),scene_content::ContentValidationApi::TyeCapabilityContractHash});
        if(!acquired)return Result<void>::Failure(acquired.GetError());auto validation=std::move(acquired).Value();
        if(!validation.Owner.IsValid() || !_modules.IsActive(validation.Owner.Module) || _modules.GetCodeGeneration(validation.Owner.Module)!=validation.Owner.CodeGeneration ||
            !validation.Lifetime || !validation.Interface || validation.InterfaceSize<sizeof(scene_content::ContentValidationApi) || validation.Version!=scene_content::ContentValidationApi::TyeCapabilityVersion || validation.ContractHash!=scene_content::ContentValidationApi::TyeCapabilityContractHash)
            return Result<void>::Failure("content.validation_provider_mismatch","Asset validation must keep its actual project catalog generation alive.");
        const auto& api=*static_cast<const scene_content::ContentValidationApi*>(validation.Interface);
        if(api.StructSize<sizeof(api) || api.Version!=scene_content::ContentValidationApi::TyeCapabilityVersion || api.ContractHash!=scene_content::ContentValidationApi::TyeCapabilityContractHash || !api.ValidateAsset)
            return Result<void>::Failure("content.asset_validation_missing","The original project author provider has no compatible asset dependency validator.");
        ResourceContext context{this,&operation};scene_content::ContentResourcePrepareApi resources;resources.Context=&context;
        resources.Read=[](void* raw,const scene_content::ContentResourceRequest* request,void* captured,scene_content::ContentResourceCapture capture,abi::ModuleError* error)noexcept->std::uint32_t{
            if(!raw)return 0;auto& value=*static_cast<ResourceContext*>(raw);return value.Owner->ReadResource(*value.Value,request,captured,capture,error);
        };
        resources.ReadSource=[](void* raw,const scene_content::ContentSourceReadRequest* input,void* captured,scene_content::ContentSourceTextCapture capture,abi::ModuleError* error)noexcept->std::uint32_t{if(!raw)return 0;auto& value=*static_cast<ResourceContext*>(raw);return value.Owner->ReadSource(*value.Value,input,captured,capture,error);};
        if(!api.ValidateAsset(operation.AssetType,operation.Text.data(),operation.Text.size(),&resources,&error))return Result<void>::Failure(NativeError(error,"The original project rejected the material dependency candidate."));
        return StartWorlds(operation);
    }
    Result<void> Start(Operation& operation){
        auto loaded=scene_content::ReadContentSource(_project.Access(),{{operation.AssetHigh,operation.AssetLow},{}});
        if(!loaded)return Result<void>::Failure(loaded.GetError());
        if(operation.InstanceIntent){operation.Expected=loaded.Value().Source->Revision;operation.Text=loaded.Value().File.Bytes;}
        if(operation.InstanceIntent && loaded.Value().File.Path!=operation.InstanceIntent->SourcePath)return Result<void>::Failure("content.instance_source_location_changed","The selected instance source identity moved before preparation; original World and members are retained.");
        if(loaded.Value().Source->Revision!=operation.Expected)return Result<void>::Failure("content.source_conflict","The source changed after this draft was opened; reload or resolve the draft conflict.");
        auto document=scene_document::DecodeContentText(operation.Text);if(!document)return Result<void>::Failure(document.GetError());
        const auto* capabilities=_modules.Capabilities().IsValid()?&_modules.Capabilities():nullptr;
        if(!capabilities)return Result<void>::Failure("content.validation_provider_missing","The source producer has no active validation capability context.");
        // This is a new author operation's preparation, not a rebind of any
        // resident command. The registry keeps exactly one project catalog.
        auto validator=capabilities->AcquireData({scene_content::ContentValidationApi::TyeCapabilityId,scene_content::ContentValidationApi::TyeCapabilityVersion,
            sizeof(scene_content::ContentValidationApi),scene_content::ContentValidationApi::TyeCapabilityContractHash});
        if(!validator)return Result<void>::Failure(validator.GetError());
        auto validation=std::move(validator).Value();
        if(!validation.Owner.IsValid() || !_modules.IsActive(validation.Owner.Module) || _modules.GetCodeGeneration(validation.Owner.Module)!=validation.Owner.CodeGeneration ||
            !validation.Interface || !validation.Lifetime || validation.InterfaceSize<sizeof(scene_content::ContentValidationApi) ||
            validation.Version<scene_content::ContentValidationApi::TyeCapabilityVersion || validation.ContractHash!=scene_content::ContentValidationApi::TyeCapabilityContractHash)
            return Result<void>::Failure("content.validation_provider_mismatch","Source validation must keep its actual project catalog generation alive.");
        const auto& api=*static_cast<const scene_content::ContentValidationApi*>(validation.Interface);
        if(api.StructSize<sizeof(api) || api.Version!=scene_content::ContentValidationApi::TyeCapabilityVersion || api.ContractHash!=scene_content::ContentValidationApi::TyeCapabilityContractHash || !api.Validate)
            return Result<void>::Failure("content.validation_provider_invalid","The source producer validation table is incomplete or incompatible.");
        abi::ModuleError validationError{};
        if(!api.Validate(operation.Text.data(),operation.Text.size(),&validationError))return Result<void>::Failure(scene_content::FileError(validationError,"The source producer rejected its author document."));
        if(document.Value().Kind!=loaded.Value().Source->Document.Kind)return Result<void>::Failure("content.source_kind_mismatch","A source save cannot change Scene/Prefab kind.");
        auto dependencies=scene_content::ValidateAssetReferences(_project.Access(),document.Value());if(!dependencies)return dependencies;
        if(!document.Value().References.empty()){
            // The original operation owns the bounded preparation peak and
            // every dependent file observation through native adoption/abort.
            auto admitted=AdmitCompositionStorage(operation);if(!admitted)return admitted;
            auto composed=scene_content::PrepareContentComposition(_project.Access(),{{operation.AssetHigh,operation.AssetLow},{}},document.Value());if(!composed)return Result<void>::Failure(composed.GetError());
            auto expanded=scene_document::EncodeContentText(composed.Value().Value.Document);if(!expanded)return Result<void>::Failure(expanded.GetError());
            if(!api.Validate(expanded.Value().data(),expanded.Value().size(),&validationError))return Result<void>::Failure(scene_content::FileError(validationError,"The original project rejected a composed Prefab member or consumer port."));
            auto guarded=composed.Value().GuardInputs();if(!guarded)return guarded;operation.Composition.emplace(std::move(composed).Value());
        }
        if(operation.Local && operation.Local->Action==scene_content::ContentSourceLocalChange::Operation::SetOverride){
            json::Json value(nullptr);std::string error;scene_document::ContentRecord record;
            if(!json::Parser(operation.LocalText).Parse(value,error) || !scene_document::content_json::ReadRecord(value,record))
                return Result<void>::Failure("content.source_local_invalid","The focused local component candidate could not be decoded.");
            scene_document::ContentDocument local;
            local.Entities.push_back({{operation.Local->EntityHigh,operation.Local->EntityLow},{},"",{std::move(record)}});
            auto localDependencies=scene_content::ValidateAssetReferences(_project.Access(),local);if(!localDependencies)return localDependencies;
        }
        auto canonical=scene_document::EncodeContentText(document.Value());if(!canonical)return Result<void>::Failure(canonical.GetError());
        operation.Text=std::move(canonical).Value();operation.File.emplace(std::move(loaded).Value());
        if(operation.InstanceIntent){
            const auto* host=_worlds.GetWorldSystemHost(operation.Origin);
            if(!host || !*host->BindingKey().Key)return Result<void>::Failure("content.instance_world_stale","The original World route retired before instance preparation.");
            const auto& assets=_project.Assets();project::abi::ProjectWorldFileRoute route;abi::ModuleError error{};
            if(!assets.WorldFile(assets.Context,_project.Session(),{},{host->BindingKey().Key,std::strlen(host->BindingKey().Key)},&route,&error))return Result<void>::Failure(NativeError(error,"The original World route is unavailable."));
            if(!std::memchr(route.Path,0,sizeof(route.Path)))return Result<void>::Failure("content.instance_world_path_invalid","The original World route is incomplete.");
            project::abi::AuthorFileObservationInfo observed;const auto& files=_project.Files();
            if(!files.Describe(files.Context,_project.Session(),operation.WorldObservation,&observed,&error))return Result<void>::Failure(NativeError(error,"The original instance World observation is unavailable."));
            if(!std::memchr(observed.ProjectPath,0,sizeof(observed.ProjectPath)) || std::string_view(observed.ProjectPath)!=route.Path || !observed.Exists || observed.Bytes!=operation.WorldText.size())
                return Result<void>::Failure("content.instance_world_observation_invalid","The original instance observation differs from its exact World route.");
            auto original=scene_content::ObservedFile::Read(_project.Access(),route.Path);if(!original)return Result<void>::Failure(original.GetError());
            if(original.Value().Bytes!=operation.WorldText)return Result<void>::Failure("content.instance_world_conflict","The original World changed before instance preparation; no member was adopted.");
            operation.WorldFile.emplace(std::move(original).Value());return StartWorlds(operation);
        }
        auto file=operation.File->File.Prepare(operation.Text);if(!file)return file;
        return StartWorlds(operation);
    }
    Result<void> StartWorlds(Operation& operation){
        std::vector<WorldManager::AuthorControlTarget> targets;
        for(const auto world:_worlds.AuthoringWorlds()){
            if(operation.InstanceIntent && world!=operation.Origin)continue;
            auto source=Optional<scene_content::SceneContentControlApi>(world);if(!source)return Result<void>::Failure(source.GetError());
            if(!source.Value()){
                if(operation.AssetType){auto render=_worlds.FindAuthorControl(world,MakeTypeId("tye.render.control"));
                    if(render)return Result<void>::Failure("content.asset_consumer_unsupported","A loaded Render World has no original content dependency author participant; close it before changing this asset recipe.");
                    if(render.GetError().Code()!="control.provider_unavailable")return Result<void>::Failure(render.GetError());}
                continue;
            }
            if(operation.Worlds.size()>=MaximumWorlds)return Result<void>::Failure("content.author_world_capacity","Too many loaded author Worlds for one source publication.");
            WorldRow row;row.World=world;row.SourceInfo=*source.Value();
            auto ecs=_worlds.FindAuthorControl(world,ecs::EcsControlApi::TyeControlType);if(!ecs)return Result<void>::Failure(ecs.GetError());row.EcsInfo=ecs.Value();
            auto transform=Optional<transform::TransformControlApi>(world);auto scripts=Optional<ecs_script::EcsScriptControlApi>(world);
            auto simulation=Optional<editor::EditorSimulationRequestApi>(world);
            if(!transform || !scripts || !simulation)return Result<void>::Failure(!transform?transform.GetError():!scripts?scripts.GetError():simulation.GetError());
            row.TransformInfo=transform.Value();row.ScriptInfo=scripts.Value();row.SimulationInfo=simulation.Value();
            auto render=_worlds.FindAuthorControl(world,MakeTypeId("tye.render.control"));
            if(render)row.RenderInfo=render.Value();else if(render.GetError().Code()!="control.provider_unavailable")return Result<void>::Failure(render.GetError());
            const auto* value=_worlds.Get(world);row.Resume=value && value->State==WorldState::Running;
            operation.Worlds.push_back(std::move(row));
        }
        for(auto& row:operation.Worlds){
            auto paused=_worlds.RequestPause(row.World,"project.content_author_pause","Preparing a project content source update.",Severity::Info);if(!paused)return paused;
        }
        _worlds.FinalizePauses();
        for(const auto& row:operation.Worlds){
            targets.push_back(row.SourceInfo.Target);targets.push_back(row.EcsInfo.Target);
            for(const auto* info:{&row.TransformInfo,&row.ScriptInfo,&row.SimulationInfo,&row.RenderInfo})if(*info)targets.push_back((*info)->Target);
        }
        if(!targets.empty()){
            auto gate=_worlds.PrepareAuthoringQuiescence(targets);if(!gate)return Result<void>::Failure(gate.GetError());operation.Gate.emplace(std::move(gate).Value());
        }
        bool localFound=!operation.Local;
        for(auto& row:operation.Worlds){
            auto source=Read<scene_content::SceneContentControlApi>(operation,row.SourceInfo);if(!source)return Result<void>::Failure(source.GetError());row.Source.emplace(std::move(source).Value());
            const auto* api=SourceApi(row);if(!api || !api->Usage || !api->Prepare || !api->Ready || !api->Adopt || !api->Abort || !api->Finish || !api->Impacts)
                return Result<void>::Failure("content.source_author_missing","A loaded content provider has no compatible source author transaction.");
            scene_content::ContentSourceUsage usage;if(!api->Usage(row.Source->Instance,operation.AssetHigh,operation.AssetLow,&usage) || !usage.Seeded)
                return Result<void>::Failure("content.source_world_not_ready","Wait for the World to adopt its initial content before saving a shared source.");
            row.Used=operation.InstanceIntent.has_value() || usage.Instances!=0;if(!row.Used)continue;
            if(operation.Local && operation.Local->World==row.World)localFound=true;
            if(!row.SimulationInfo)return Result<void>::Failure("content.author_mode_missing","Close a World without an editor author mode before publishing its linked source.");
            auto simulation=Read<editor::EditorSimulationRequestApi>(operation,*row.SimulationInfo);
            if(!simulation)return Result<void>::Failure(simulation.GetError());row.Simulation.emplace(std::move(simulation).Value());
            editor::SimulationState state;const auto* control=static_cast<const editor::EditorSimulationRequestApi*>(row.Simulation->Interface);
            if(!control->ReadState || !control->ReadState(row.Simulation->Instance,&state) || state.Mode==editor::SimulationMode::Running || state.StepPending || state.AuthoringBlocked)
                return Result<void>::Failure("content.author_mode_running","Pause or stop playback before publishing linked author content.");
            auto ecs=Read<ecs::EcsControlApi>(operation,row.EcsInfo);if(!ecs)return Result<void>::Failure(ecs.GetError());row.Ecs.emplace(std::move(ecs).Value());
            if(row.TransformInfo){auto view=Read<transform::TransformControlApi>(operation,*row.TransformInfo);if(!view)return Result<void>::Failure(view.GetError());row.Transform.emplace(std::move(view).Value());}
            if(row.ScriptInfo){auto view=Read<ecs_script::EcsScriptControlApi>(operation,*row.ScriptInfo);if(!view)return Result<void>::Failure(view.GetError());row.Scripts.emplace(std::move(view).Value());}
            if(row.RenderInfo){const auto& info=*row.RenderInfo;auto view=_worlds.ReadQuiescedControl(*operation.Gate,info.Target,info.InterfaceVersion,info.InterfaceSize,info.ContractHash);
                if(!view)return Result<void>::Failure(view.GetError());row.Render.emplace(std::move(view).Value());}
        }
        if(!localFound)return Result<void>::Failure("content.source_instance_stale","The selected instance World closed before its source update.");
        operation.Started=true;
        {std::lock_guard lock(_mutex);operation.Status.Worlds=static_cast<std::uint32_t>(std::count_if(operation.Worlds.begin(),operation.Worlds.end(),[](const auto& row){return row.Used;}));}
        return Result<void>::Success();
    }
    Result<bool> Drain(Operation& operation){
        // One execution set owns one quiesce operation at a time. The World
        // author gates already close every selected scope, so drain them in
        // order without broadening cancellation to unrelated Worlds/Statics.
        for(auto& row:operation.Worlds)if(row.Used){
            if(!row.Async){
                auto async=_scheduler.PrepareAsyncQuiesce({},AsyncWorldIdentity{row.World.Index,row.World.Generation},AsyncCancelReason::Quiesce);
                if(!async)return Result<bool>::Failure(async.GetError());row.Async=std::move(async).Value();
            }
            const auto phase=row.Async->Phase.load(std::memory_order_acquire);
            if(phase==AsyncQuiesceTransactionPhase::Prepared || phase==AsyncQuiesceTransactionPhase::ResidentRetiring){
                auto committed=_scheduler.CommitAsyncQuiesce(row.Async);if(!committed)return Result<bool>::Failure(committed.GetError());
            }
            _scheduler.PumpAsyncRetirements();
            if(row.Async->Phase.load(std::memory_order_acquire)!=AsyncQuiesceTransactionPhase::Retired)return Result<bool>::Success(false);
        }
        return Result<bool>::Success(true);
    }
    Result<void> Prepare(Operation& operation){
        ResourceContext resourceContext{this,&operation};scene_content::ContentResourcePrepareApi resourceApi;
        resourceApi.Context=&resourceContext;resourceApi.Read=[](void* raw,const scene_content::ContentResourceRequest* input,void* captured,scene_content::ContentResourceCapture capture,abi::ModuleError* error)noexcept->std::uint32_t{
            if(!raw)return 0;auto& context=*static_cast<ResourceContext*>(raw);return context.Owner->ReadResource(*context.Value,input,captured,capture,error);
        };
        resourceApi.ReadSource=[](void* raw,const scene_content::ContentSourceReadRequest* input,void* captured,scene_content::ContentSourceTextCapture capture,abi::ModuleError* error)noexcept->std::uint32_t{if(!raw)return 0;auto& context=*static_cast<ResourceContext*>(raw);return context.Owner->ReadSource(*context.Value,input,captured,capture,error);};
        auto local=operation.Local;if(local){local->Record=operation.LocalText.empty()?nullptr:operation.LocalText.data();local->Bytes=operation.LocalText.size();}
        const scene_content::ContentSourceCandidate input{sizeof(scene_content::ContentSourceCandidate),0,operation.AssetHigh,operation.AssetLow,
            operation.Text.data(),operation.Text.size(),local?&*local:nullptr,operation.AssetType,operation.InstanceIntent?&*operation.InstanceIntent:nullptr,
            operation.InstanceIntent?operation.WorldText.data():nullptr,operation.InstanceIntent?operation.WorldText.size():0};
        std::optional<Error> firstFailure;std::string rejected;
        operation.Impacts.reserve(operation.Worlds.size()*scene_content::MaxInstances);
        for(auto& row:operation.Worlds)if(row.Used){
            scene_content::ContentSourceOwners owners;owners.World=row.World;owners.Provider=_provider;owners.Gate=row.Source->Gate;
            owners.Ecs=static_cast<const ecs::EcsControlApi*>(row.Ecs->Interface);owners.EcsInstance=row.Ecs->Instance;
            if(row.Transform){owners.Transform=static_cast<const transform::TransformControlApi*>(row.Transform->Interface);owners.TransformInstance=row.Transform->Instance;}
            if(row.Scripts){owners.Scripts=static_cast<const ecs_script::EcsScriptControlApi*>(row.Scripts->Interface);owners.ScriptsInstance=row.Scripts->Instance;}
            owners.Resources=&resourceApi;
            if(row.Render){const auto& info=row.Render->Info;owners.Render={info.Target.Type,info.InterfaceVersion,info.InterfaceSize,info.ContractHash,row.Render->Interface,row.Render->Instance,row.Render->Gate};}
            abi::ModuleError error{};
            if(!SourceApi(row)->Prepare(row.Source->Instance,&owners,&input,&row.Token,&error)){
                auto failure=NativeError(error,"A World rejected the shared source candidate.");if(!firstFailure)firstFailure=failure;
                std::array<scene_content::ContentSourceImpact,128> impacts{};std::uint32_t count=0;
                if(!SourceApi(row)->Impacts(row.Source->Instance,impacts.data(),impacts.size(),&count) || count>impacts.size())
                    return Result<void>::Failure("content.source_impacts_invalid","A source provider returned an invalid impact report.");
                {
                    const auto* world=_worlds.Get(row.World);
                    for(std::uint32_t i=0;i<count;++i){if(!impacts[i].Instance || !impacts[i].Ordinal)return Result<void>::Failure("content.source_impacts_invalid","A source impact record is missing its original instance identity.");
                        scene_content::ContentPublishImpact impact;impact.World=row.World;impact.Instance=impacts[i].Instance;impact.Ordinal=impacts[i].Ordinal;
                        if(world)CopyName(impact.WorldName,world->Name);CopyName(impact.SourceName,operation.File?operation.File->Source->Name:operation.SourcePath);operation.Impacts.push_back(impact);}
                }
                if(rejected.size()<400){if(!rejected.empty())rejected+="; ";const auto* world=_worlds.Get(row.World);
                    rejected+="World ";if(world)rejected+=world->Name;
                    rejected+=" ("+std::to_string(row.World.Index)+":"+std::to_string(row.World.Generation)+"): "+std::string(failure.Message());}
            }
        }
        {std::lock_guard lock(_mutex);operation.Status.AffectedInstances=static_cast<std::uint32_t>(operation.Impacts.size());}
        if(firstFailure)return Result<void>::Failure(firstFailure->Code(),rejected);
        for(const auto& row:operation.Worlds)if(row.Used && !SourceApi(row)->Ready(row.Source->Instance,row.Token))
            return Result<void>::Failure("content.source_candidate_stale","A prepared World source candidate is no longer ready.");
        if(operation.InstanceIntent){
            if(operation.Worlds.size()!=1 || !operation.Worlds.front().Used)return Result<void>::Failure("content.instance_world_missing","The original World content owner is unavailable for instance preparation.");
            const auto& row=operation.Worlds.front();const auto* api=SourceApi(row);abi::ModuleError error{};
            if(!api->Publication || !api->Publication(row.Source->Instance,row.Token,&operation.WorldCandidateText,+[](void* raw,const char* bytes,std::uint64_t size)noexcept->std::uint32_t{
                try{if(!bytes || !size || size>scene_document::MaxEncodedBytes)return 0;static_cast<std::string*>(raw)->assign(bytes,size);return 1;}catch(...){return 0;}
            },&error))return Result<void>::Failure(NativeError(error,"The original content owner did not provide its complete prepared World publication."));
            auto before=project::ParseWorldDocument(operation.WorldText);auto after=project::ParseWorldDocument(operation.WorldCandidateText);
            if(!before || !after)return Result<void>::Failure("content.instance_world_candidate_invalid","The prepared instance publication is not a complete original World document.");
            auto beforeEnvironment=before.Value().Object,afterEnvironment=after.Value().Object;
            beforeEnvironment.erase("entities");beforeEnvironment.erase("instances");afterEnvironment.erase("entities");afterEnvironment.erase("instances");
            std::string beforeEnvironmentText,afterEnvironmentText;json::AppendJson(beforeEnvironmentText,json::Json(std::move(beforeEnvironment)));json::AppendJson(afterEnvironmentText,json::Json(std::move(afterEnvironment)));
            if(beforeEnvironmentText!=afterEnvironmentText)return Result<void>::Failure("content.instance_world_environment_changed","An instance publication cannot modify the original World execution environment.");
            auto beforeContent=scene_content::DecodeWorldContent(before.Value()),afterContent=scene_content::DecodeWorldContent(after.Value());
            if(!beforeContent || !afterContent || beforeContent.Value().Loose!=afterContent.Value().Loose || afterContent.Value().Instances.size()!=beforeContent.Value().Instances.size()+1)
                return Result<void>::Failure("content.instance_world_membership_invalid","Instance load publication must preserve World-owned content and append exactly one original source route.");
            const auto& old=beforeContent.Value().Instances;const auto& next=afterContent.Value().Instances;std::size_t appended=0;
            for(const auto& instance:next){const auto found=std::find_if(old.begin(),old.end(),[&](const auto& value){return value.Id==instance.Id;});
                if(found!=old.end()){if(*found!=instance)return Result<void>::Failure("content.instance_world_route_changed","Instance publication changed an existing original route or override.");}
                else {++appended;if(instance.Asset.Asset!=scene_document::AssetId{operation.AssetHigh,operation.AssetLow} || !instance.Asset.Subresource.empty() || !instance.Overrides.empty())return Result<void>::Failure("content.instance_world_route_invalid","The new instance route differs from its original selected source.");}}
            if(appended!=1)return Result<void>::Failure("content.instance_world_route_invalid","The prepared World did not append exactly one new persistent source route.");
            // Revalidate and retain the selected Scene's original file lock
            // through the World publication. This draft contains identical
            // source bytes and is cancelled during cleanup; it is never saved.
            auto sourceCurrent=operation.File->File.Prepare(operation.File->File.Bytes);if(!sourceCurrent)return sourceCurrent;
            const auto& files=_project.Files();
            if(!files.Prepare(files.Context,_project.Session(),operation.WorldObservation,reinterpret_cast<const std::uint8_t*>(operation.WorldCandidateText.data()),operation.WorldCandidateText.size(),&operation.AssetDraft,&error))
                return Result<void>::Failure(NativeError(error,"The original World changed before its prepared instance could publish."));
        }
        operation.Prepared=true;return Result<void>::Success();
    }
    bool Cleanup(Operation& operation){
        for(auto it=operation.Worlds.rbegin();it!=operation.Worlds.rend();++it)if(it->Token.Value){
            const auto* api=SourceApi(*it);
            const auto released=it->Adopted?api->Finish(it->Source->Instance,it->Token):api->Abort(it->Source->Instance,it->Token);
            if(!released)return false;it->Token={};it->Finished=true;
        }
        for(auto& row:operation.Worlds)if(row.Async){
            const auto phase=row.Async->Phase.load(std::memory_order_acquire);
            if(phase==AsyncQuiesceTransactionPhase::Prepared){if(!_scheduler.AbortAsyncQuiesce(row.Async))return false;}
            else if(phase!=AsyncQuiesceTransactionPhase::Retired && phase!=AsyncQuiesceTransactionPhase::Aborted){_scheduler.PumpAsyncRetirements();if(_scheduler.HasAsyncRetirementBlocker({},AsyncWorldIdentity{row.World.Index,row.World.Generation}))return false;}
            row.Async.reset();
        }
        if(operation.Gate){auto released=_worlds.AbortInstanceQuiescence(*operation.Gate);if(!released)return false;operation.Gate.reset();}
        for(auto& row:operation.Worlds)if(row.Resume){const auto* value=_worlds.Get(row.World);if(value && value->State==WorldState::Paused && !_worlds.Resume(row.World))return false;row.Resume=false;}
        if(operation.File){auto closed=operation.File->File.Close();if(!closed)return false;operation.File.reset();}
        if(operation.Composition){for(auto& file:operation.Composition->Inputs){auto closed=file.Close();if(!closed)return false;}operation.Composition.reset();}
        for(auto& source:operation.SourceInputs){auto closed=source.Input.File.Close();if(!closed)return false;}operation.SourceInputs.clear();operation.SourceInputBytes=0;
        if(operation.AssetDraft.Value){abi::ModuleError error{};const auto& files=_project.Files();if(!files.Cancel(files.Context,_project.Session(),operation.AssetDraft,&error))return false;operation.AssetDraft={};}
        if(operation.WorldFile){auto closed=operation.WorldFile->Close();if(!closed)return false;operation.WorldFile.reset();}
        if(operation.AssetFile){auto closed=operation.AssetFile->Close();if(!closed)return false;operation.AssetFile.reset();}
        for(auto& resource:operation.Resources)if(resource.Acquisition){auto released=_resources.ReleaseScopedLoad(resource.Acquisition);if(!released)return false;resource.Acquisition.reset();}
        operation.Resources.clear();
        for(auto& row:operation.Worlds){row.Source.reset();row.Ecs.reset();row.Transform.reset();row.Scripts.reset();row.Simulation.reset();row.Render.reset();}
        return true;
    }
    bool FinishBindings(Operation& operation){
        for(auto& row:operation.Worlds)if(row.Used && !row.BindingsReady){
            if(_closing || !_worlds.Get(row.World)){row.BindingsReady=true;continue;}
            auto current=_worlds.FindAuthorControl(row.World,row.SourceInfo.Target.Type);
            if(!current || current.Value().Target.Owner!=row.SourceInfo.Target.Owner){row.BindingsReady=true;continue;}
            if(!row.BindingTicket.IsValid()){
                auto requested=_runtime.RefreshControlSource(row.World,row.SourceInfo.Target.Type,row.SourceInfo.Target.Owner);
                if(!requested){
                    if(requested.GetError().Code()=="world.source_refresh_unchanged"){row.BindingsReady=true;continue;}
                    Status(operation,Phase::InstancesPending,&requested.GetError());return false;
                }
                row.BindingTicket=requested.Value();
            }
            const auto status=_runtime.Query(row.BindingTicket);
            if(status.State==RuntimeChangeState::Published){row.BindingsReady=true;continue;}
            if(status.State==RuntimeChangeState::Failed || status.State==RuntimeChangeState::Cancelled){row.BindingTicket={};}
            return false;
        }
        return true;
    }
    void Advance(Operation& operation){
        bool cancelled;{std::lock_guard lock(_mutex);cancelled=operation.Cancel;}
        if(operation.Refreshing){
            if(_closing || !_worlds.Get(operation.Origin)){operation.Worlds.clear();Status(operation,Phase::Completed);return;}
            if(!operation.Started){
                auto source=_worlds.FindAuthorControl(operation.Origin,scene_content::SceneContentControlApi::TyeControlType);
                if(!source || source.Value().Target.Owner!=operation.Producer){operation.Worlds.clear();Status(operation,Phase::Completed);return;}
                WorldRow row;row.World=operation.Origin;row.Used=true;row.SourceInfo=source.Value();operation.Worlds.push_back(std::move(row));operation.Started=true;
                {std::lock_guard lock(_mutex);operation.Status.Worlds=1;}
            }
            Status(operation,Phase::InstancesPending);
            if(!FinishBindings(operation))return;
            {std::lock_guard lock(_mutex);operation.Status.AdoptedWorlds=1;}
            operation.Worlds.clear();Status(operation,Phase::Completed);return;
        }
        if(operation.Relocating){
            if(cancelled){Status(operation,Phase::Cancelled);return;}
            Status(operation,Phase::Preparing);auto moved=RelocateFiles(operation);
            if(!moved){Status(operation,Phase::Failed,&moved.GetError());return;}
            {std::lock_guard lock(_mutex);operation.Status.SourceSaved=1;}
            Status(operation,Phase::Completed);return;
        }
        if(cancelled && !Saved(operation))operation.Cleanup=true;
        if(!operation.Cleanup && !operation.Started){Status(operation,Phase::Preparing);auto started=operation.AssetType?StartAsset(operation):Start(operation);if(!started)Fail(operation,started.GetError());}
        if(!operation.Cleanup && !Saved(operation)){
            auto drained=Drain(operation);if(!drained)Fail(operation,drained.GetError());else if(!drained.Value())return;
            if(!operation.Cleanup){auto prepared=Prepare(operation);if(!prepared)Fail(operation,prepared.GetError());}
            if(!operation.Cleanup && operation.AssetFile){
                const project::abi::ProjectAssetId id{operation.AssetHigh,operation.AssetLow};project::abi::ProjectAssetLocation current;abi::ModuleError error{};const auto& assets=_project.Assets();
                if(!assets.Resolve(assets.Context,_project.Session(),&id,1,&current,1,&error))Fail(operation,NativeError(error,"The original asset identity changed before source publication."));
                else if(current.Asset!=id || !std::memchr(current.ProjectPath,0,sizeof(current.ProjectPath)) || operation.SourcePath!=current.ProjectPath)Fail(operation,{"content.asset_location_changed","The original material identity moved before source publication; original files are retained."});
            }
            if(!operation.Cleanup){auto committed=[&]()->Result<project::abi::AuthorFileCommit>{
                    if(!operation.AssetFile && !operation.InstanceIntent)return operation.File->File.Commit();
                    const auto& files=_project.Files();project::abi::AuthorFileCommit receipt;abi::ModuleError error{};
                    if(!files.Commit(files.Context,_project.Session(),operation.AssetDraft,&receipt,&error))return Result<project::abi::AuthorFileCommit>::Failure(NativeError(error,"The original material draft could not commit."));
                    if(!receipt.DraftLive)operation.AssetDraft={};return Result<project::abi::AuthorFileCommit>::Success(receipt);
                }();
                if(!committed)Fail(operation,committed.GetError());
                else if(committed.Value().Status!=project::abi::AuthorFileWriteStatus::Committed)Fail(operation,Error{"content.source_not_saved","Source save conflicted or failed; original World instances were retained."});
                else {std::lock_guard lock(_mutex);operation.Status.SourceSaved=1;operation.Status.Phase=Phase::SourceSaved;}
            }
        }
        if(Saved(operation) && !operation.Cleanup){
            Status(operation,Phase::InstancesPending);
            for(auto& row:operation.Worlds)if(row.Used && !row.Adopted){
                if(!SourceApi(row)->Adopt(row.Source->Instance,row.Token))return;
                row.Adopted=true;{std::lock_guard lock(_mutex);++operation.Status.AdoptedWorlds;}
            }
            operation.Cleanup=true;
        }
        if(operation.Cleanup && Cleanup(operation)){
            if(Saved(operation) && !FinishBindings(operation))return;
            operation.Worlds.clear();Status(operation,Saved(operation)?Phase::Completed:operation.Failure?Phase::Failed:Phase::Cancelled,
                operation.Failure?&operation.FailureError:nullptr);
        }
    }
    Result<void> RelocateFiles(Operation& operation){
        const auto worlds=_worlds.DiagnosticSnapshot();
        if(!worlds.Complete || !worlds.Worlds.empty())return Result<void>::Failure("project.asset_worlds_loaded","请在打开 World 前移动或改名资产；原文件保持不变。");
        const auto resources=_resources.DiagnosticSnapshot();
        if(!resources.Complete || resources.ActivePayloadBindings || resources.ActivePayloadLeases || resources.ActivePayloadOccupations || resources.PendingUpdates)
            return Result<void>::Failure("project.asset_resources_in_use","等待当前资源使用者和更新完成后再移动资产；原文件保持不变。");
        const project::abi::ProjectAssetId id{operation.AssetHigh,operation.AssetLow};project::abi::ProjectAssetLocation source;project::abi::ProjectAssetPath target;abi::ModuleError error{};
        const auto& assets=_project.Assets();
        if(!assets.Resolve(assets.Context,_project.Session(),&id,1,&source,1,&error) ||
            !assets.LocatePath(assets.Context,_project.Session(),{operation.DestinationPath.data(),operation.DestinationPath.size()},&target,&error))return Result<void>::Failure(NativeError(error,"The asset relocation address is no longer valid."));
        if(source.Asset!=id || !std::memchr(source.ProjectPath,0,sizeof(source.ProjectPath)) || operation.SourcePath!=source.ProjectPath ||
            !std::memchr(target.ProjectPath,0,sizeof(target.ProjectPath)) || operation.DestinationPath!=target.ProjectPath)
            return Result<void>::Failure("project.asset_location_changed","The original asset or destination location changed before relocation.");
        const std::array paths{operation.SourcePath,operation.SourcePath+".tyemeta",operation.DestinationPath,operation.DestinationPath+".tyemeta"};
        const auto& files=_project.Files();
        for(std::size_t i=0;i<paths.size();++i){project::abi::AuthorFileObservationInfo original;
            if(!files.Describe(files.Context,_project.Session(),operation.FileInputs[i],&original,&error))return Result<void>::Failure(NativeError(error,"An original asset relocation observation is no longer live."));
            if(!std::memchr(original.ProjectPath,0,sizeof(original.ProjectPath)) || paths[i]!=original.ProjectPath || original.Exists!=(i<2?1u:0u) ||
                original.Bytes!=(i==0?operation.Text.size():i==1?operation.LocalText.size():0u))
                return Result<void>::Failure("project.asset_relocation_input_invalid","Relocation observations must match the exact original and unused destination pair.");
        }
        auto metadata=project::DecodeProjectAssetMetadata(operation.LocalText);
        if(!metadata || metadata.Value()!=id)return Result<void>::Failure("project.asset_relocation_identity_invalid","Relocation metadata must retain the selected asset identity.");
        const std::array changes{
            project::abi::AuthorFileChange{operation.FileInputs[0],project::abi::AuthorFileChangeKind::Remove},
            project::abi::AuthorFileChange{operation.FileInputs[1],project::abi::AuthorFileChangeKind::Remove},
            project::abi::AuthorFileChange{operation.FileInputs[2],project::abi::AuthorFileChangeKind::Write,0,reinterpret_cast<const std::uint8_t*>(operation.Text.data()),operation.Text.size()},
            project::abi::AuthorFileChange{operation.FileInputs[3],project::abi::AuthorFileChangeKind::Write,0,reinterpret_cast<const std::uint8_t*>(operation.LocalText.data()),operation.LocalText.size()}};
        project::abi::AuthorFileCommit receipt;
        if(!files.ApplyBatch(files.Context,_project.Session(),changes.data(),changes.size(),&receipt,&error))return Result<void>::Failure(NativeError(error,"The original asset relocation transaction was rejected."));
        return receipt.Status==project::abi::AuthorFileWriteStatus::Committed?Result<void>::Success():Result<void>::Failure("project.asset_relocation_not_saved","The original relocation batch did not commit.");
    }
    Result<std::shared_ptr<Operation>> NewOperation(ModuleGenerationOwner producer,WorldHandle origin,std::uint64_t bytes){
        using Output=Result<std::shared_ptr<Operation>>;std::uint64_t identity;
        {std::lock_guard lock(_mutex);if(_closing || bytes>MaximumQueuedBytes-_bytes || std::none_of(_operations.begin(),_operations.end(),[](const auto& operation){return !operation;}))
            return Output::Failure("content.publish_capacity","The bounded project author queue is busy.");identity=TakeIdentity(_next);}
        if(!identity)return Output::Failure("content.publish_identity_exhausted","Project author operation identity is exhausted.");
        auto reserved=_budget.Reserve({BudgetSubsystem::Runtime,BudgetAdmissionCategory::Ordinary,BudgetValueKind::Estimated,
            sizeof(Operation)+2*bytes+64*(sizeof(Operation::ResourceRead)+4224)+MaximumWorlds*(sizeof(WorldRow)+6*sizeof(WorldManager::AuthorControlTarget)+128*sizeof(scene_content::ContentPublishImpact)),1,
            {MakeTypeId("tye.project.content_publish"),_provider,identity}});
        if(!reserved)return Output::Failure(reserved.GetError());auto committed=reserved.Value().Commit();if(!committed)return Output::Failure(committed.GetError());
        auto operation=std::shared_ptr<Operation>(new Operation{},DeleteOperation{});operation->Storage=std::move(reserved).Value();
        operation->Handle={identity,_provider};operation->Producer=producer;operation->Origin=origin;operation->Bytes=bytes;return Output::Success(std::move(operation));
    }
    std::uint32_t Enqueue(const std::shared_ptr<Operation>& operation,Ticket* output,abi::ModuleError* error){
        {std::lock_guard lock(_mutex);auto slot=std::find_if(_operations.begin(),_operations.end(),[](const auto& value){return !value;});
            if(_closing || slot==_operations.end() || operation->Bytes>MaximumQueuedBytes-_bytes){SetError(error,{"content.publish_capacity","Project author queue admission changed before submission."});return 0;}
            *slot=operation;_bytes+=operation->Bytes;}
        *output=operation->Handle;if(error)*error={};return 1;
    }
public:
    ProjectContentPublishBridge(WorldManager& worlds,ModuleManager& modules,Scheduler& scheduler,ResourceManager& resources,BudgetLedger& budget,RuntimeControl& runtime)
        :_worlds(worlds),_modules(modules),_scheduler(scheduler),_resources(resources),_budget(budget),_runtime(runtime),_provider(worlds.AuthoringProviderIdentity()){
        _api.Context=this;
        _api.Submit=[](void* p,const scene_content::ContentPublishRequest* request,Ticket* out,abi::ModuleError* error)noexcept{return p?static_cast<ProjectContentPublishBridge*>(p)->Submit(request,out,error):0u;};
        _api.Poll=[](void* p,Ticket ticket,ResultRecord* out,abi::ModuleError* error)noexcept{return p?static_cast<ProjectContentPublishBridge*>(p)->Poll(ticket,out,error):0u;};
        _api.Cancel=[](void* p,Ticket ticket,abi::ModuleError* error)noexcept{return p?static_cast<ProjectContentPublishBridge*>(p)->Cancel(ticket,error):0u;};
        _api.Release=[](void* p,Ticket ticket,abi::ModuleError* error)noexcept{return p?static_cast<ProjectContentPublishBridge*>(p)->Release(ticket,error):0u;};
        _api.ReadImpacts=[](void* p,Ticket ticket,std::uint32_t first,scene_content::ContentPublishImpact* rows,std::uint32_t capacity,scene_content::ContentPublishImpactPage* page,abi::ModuleError* error)noexcept{return p?static_cast<ProjectContentPublishBridge*>(p)->ReadImpacts(ticket,first,rows,capacity,page,error):0u;};
        _api.Relocate=[](void* p,const scene_content::AssetRelocateRequest* request,Ticket* out,abi::ModuleError* error)noexcept{return p?static_cast<ProjectContentPublishBridge*>(p)->Relocate(request,out,error):0u;};
        _api.PublishAsset=[](void* p,const scene_content::AssetDependencyPublishRequest* request,Ticket* out,abi::ModuleError* error)noexcept{return p?static_cast<ProjectContentPublishBridge*>(p)->PublishAsset(request,out,error):0u;};
        _api.PublishInstance=[](void* p,const scene_content::ContentInstancePublishRequest* request,Ticket* out,abi::ModuleError* error)noexcept{return p?static_cast<ProjectContentPublishBridge*>(p)->PublishInstance(request,out,error):0u;};
        _api.RefreshSource=[](void* p,ModuleGenerationOwner producer,WorldHandle world,Ticket* out,abi::ModuleError* error)noexcept{return p?static_cast<ProjectContentPublishBridge*>(p)->RefreshSource(producer,world,out,error):0u;};
    }
    Result<void> Bind(ProjectSession& project){return _project.BindContext(project.AuthorContext(),_modules.Capabilities());}
    Api& Interface()noexcept{return _api;}
    std::uint32_t Submit(const scene_content::ContentPublishRequest* request,Ticket* output,abi::ModuleError* error)noexcept{
        try{
            if(!request || request->StructSize<sizeof(*request) || request->Reserved || !output || !Caller(request->Producer,request->OriginWorld) ||
                request->Candidate.StructSize<sizeof(request->Candidate) || request->Candidate.Reserved || !request->ExpectedRevision ||
                request->Candidate.ResourceType || request->Candidate.Instance || request->Candidate.WorldText || request->Candidate.WorldBytes ||
                !(request->Candidate.AssetHigh|request->Candidate.AssetLow) || !request->Candidate.Text || !request->Candidate.Bytes || request->Candidate.Bytes>scene_document::MaxEncodedBytes)
                {SetError(error,{"content.publish_request_invalid","Source publication requires a current project author command and bounded source candidate."});return 0;}
            const auto* local=request->Candidate.Local;
            if(local && (local->StructSize<sizeof(*local) || local->Reserved || local->Reserved1 || !local->ComponentType ||
                local->World!=request->OriginWorld || !local->World.IsValid() || local->Bytes>scene_document::MaxEncodedBytes ||
                static_cast<unsigned>(local->Action)>static_cast<unsigned>(scene_content::ContentSourceLocalChange::Operation::ResetOverride) ||
                (local->Action==scene_content::ContentSourceLocalChange::Operation::SetOverride?(!local->Record || !local->Bytes):(local->Record || local->Bytes))))
                {SetError(error,{"content.publish_request_invalid","Local source edit does not belong to the calling World."});return 0;}
            const auto bytes=request->Candidate.Bytes+(local?local->Bytes:0);
            auto allocated=NewOperation(request->Producer,request->OriginWorld,bytes);if(!allocated){SetError(error,allocated.GetError());return 0;}auto operation=std::move(allocated).Value();
            operation->Expected=request->ExpectedRevision;operation->AssetHigh=request->Candidate.AssetHigh;operation->AssetLow=request->Candidate.AssetLow;
            operation->Text.assign(request->Candidate.Text,request->Candidate.Bytes);
            if(local){operation->Local=*local;if(local->Bytes)operation->LocalText.assign(local->Record,local->Bytes);operation->Local->Record=nullptr;}
            return Enqueue(operation,output,error);
        }catch(...){SetError(error,{"content.publish_allocation_failed","Could not copy the bounded content source request."});return 0;}
    }
    std::uint32_t Relocate(const scene_content::AssetRelocateRequest* request,Ticket* output,abi::ModuleError* error)noexcept{
        try{
            if(!request || request->StructSize<sizeof(*request) || request->Reserved || !output || !Caller(request->Producer,{}) || !request->Asset.IsValid() ||
                !std::memchr(request->Source,0,sizeof(request->Source)) || !*request->Source || !std::memchr(request->Destination,0,sizeof(request->Destination)) || !*request->Destination ||
                request->Count>project::abi::MaxAuthorFileBytes || (request->Count && !request->Bytes) || !request->Metadata || !request->MetadataCount || request->MetadataCount>65536){
                SetError(error,{"project.asset_relocation_request_invalid","Relocation requires a current Static author and a bounded original source/metadata pair."});return 0;}
            const std::filesystem::path source(request->Source),destination(request->Destination);
            const auto extensionOf=[](const auto& path){auto value=path.extension().string();for(auto& c:value)if(c>='A' && c<='Z')c+=char('a'-'A');return value;};const auto extension=extensionOf(source);
            if(source==destination || extension!=extensionOf(destination) || (extension!=".scene" && extension!=".prefab" && extension!=".material" && extension!=".shader" && extension!=".tyedata")){
                SetError(error,{"project.asset_relocation_type_invalid","Choose an unused Scene, Prefab, Material or Shader path of the same source type."});return 0;}
            const auto bytes=request->Count+request->MetadataCount+std::strlen(request->Source)+std::strlen(request->Destination);
            auto allocated=NewOperation(request->Producer,{},bytes);if(!allocated){SetError(error,allocated.GetError());return 0;}auto operation=std::move(allocated).Value();
            operation->Relocating=true;operation->AssetHigh=request->Asset.High;operation->AssetLow=request->Asset.Low;
            operation->SourcePath=request->Source;operation->DestinationPath=request->Destination;
            std::copy(std::begin(request->Inputs),std::end(request->Inputs),operation->FileInputs.begin());
            if(request->Count)operation->Text.assign(reinterpret_cast<const char*>(request->Bytes),request->Count);
            operation->LocalText.assign(reinterpret_cast<const char*>(request->Metadata),request->MetadataCount);return Enqueue(operation,output,error);
        }catch(...){SetError(error,{"project.asset_relocation_allocation_failed","Could not retain the original bounded relocation request."});return 0;}
    }
    std::uint32_t PublishAsset(const scene_content::AssetDependencyPublishRequest* request,Ticket* output,abi::ModuleError* error)noexcept{
        try{
            if(!request || request->StructSize<sizeof(*request) || request->Reserved || !output || !Caller(request->Producer,{}) || !request->Asset.IsValid() || !request->ResourceType ||
                !request->Observation.Value || request->Observation.Session!=_project.Session().Value || !request->Expected || !request->ExpectedBytes || request->ExpectedBytes>4096 || !request->Candidate || !request->CandidateBytes || request->CandidateBytes>4096){
                SetError(error,{"content.asset_request_invalid","Asset dependency publication requires a current Static author and complete bounded original/candidate portable sources."});return 0;}
            auto allocated=NewOperation(request->Producer,{},request->ExpectedBytes+request->CandidateBytes);if(!allocated){SetError(error,allocated.GetError());return 0;}
            auto operation=std::move(allocated).Value();operation->AssetType=request->ResourceType;operation->AssetHigh=request->Asset.High;operation->AssetLow=request->Asset.Low;operation->AssetObservation=request->Observation;
            operation->Text.assign(request->Candidate,request->CandidateBytes);operation->LocalText.assign(request->Expected,request->ExpectedBytes);
            return Enqueue(operation,output,error);
        }catch(...){SetError(error,{"content.asset_publication_failed","Could not retain the complete original asset dependency request."});return 0;}
    }
    std::uint32_t PublishInstance(const scene_content::ContentInstancePublishRequest* request,Ticket* output,abi::ModuleError* error)noexcept{
        try{
            if(!request || request->StructSize<sizeof(*request) || request->Reserved || !output || !request->World.IsValid() || !Caller(request->Producer,request->World) || !request->Asset.IsValid() ||
                request->Intent.StructSize<sizeof(request->Intent) || request->Intent.Reserved || request->Intent.Action!=scene_content::ContentInstanceAction::LoadScene ||
                request->Intent.Instance || request->Intent.ExpectedSourceRevision || request->Intent.ComponentCount || request->Intent.Reserved1 || *request->Intent.MemberName ||
                request->Intent.Parent.Slot || request->Intent.Parent.Generation || request->Intent.Parent.WorldIndex || request->Intent.Parent.WorldGeneration ||
                request->Intent.Entity.Slot || request->Intent.Entity.Generation || request->Intent.Entity.WorldIndex || request->Intent.Entity.WorldGeneration ||
                request->Intent.ControllerOwner!=request->Producer || !request->Intent.Controller || !std::memchr(request->Intent.SourcePath,0,sizeof(request->Intent.SourcePath)) || !*request->Intent.SourcePath ||
                !request->WorldObservation.Value || request->WorldObservation.Session!=_project.Session().Value || !request->WorldText || !request->WorldBytes || request->WorldBytes>scene_document::MaxEncodedBytes){
                SetError(error,{"content.instance_publication_invalid","Instance publication requires its exact original World command, source identity and complete World observation."});return 0;}
            auto allocated=NewOperation(request->Producer,request->World,request->WorldBytes+scene_document::MaxEncodedBytes);if(!allocated){SetError(error,allocated.GetError());return 0;}
            auto operation=std::move(allocated).Value();operation->InstanceIntent=request->Intent;operation->AssetHigh=request->Asset.High;operation->AssetLow=request->Asset.Low;
            operation->WorldObservation=request->WorldObservation;operation->WorldText.assign(request->WorldText,request->WorldBytes);return Enqueue(operation,output,error);
        }catch(...){SetError(error,{"content.instance_publication_failed","Could not retain the complete original instance dependency publication."});return 0;}
    }
    std::uint32_t RefreshSource(ModuleGenerationOwner producer,WorldHandle world,Ticket* output,abi::ModuleError* error)noexcept{
        try{
            if(!output || !world.IsValid() || !Caller(producer,world)){SetError(error,{"content.source_refresh_invalid","Saved source refresh requires its original live World author command."});return 0;}
            auto source=_worlds.FindAuthorControl(world,scene_content::SceneContentControlApi::TyeControlType);
            if(!source || source.Value().Target.Owner!=producer){SetError(error,source?Error{"content.source_owner_changed","The source refresh caller is not its original content owner."}:source.GetError());return 0;}
            auto allocated=NewOperation(producer,world,0);if(!allocated){SetError(error,allocated.GetError());return 0;}
            auto operation=std::move(allocated).Value();operation->Refreshing=true;operation->Status.SourceSaved=1;return Enqueue(operation,output,error);
        }catch(...){SetError(error,{"content.source_refresh_failed","Could not retain the original saved source binding responsibility."});return 0;}
    }
    std::uint32_t Poll(Ticket handle,ResultRecord* output,abi::ModuleError* error)noexcept{
        std::lock_guard lock(_mutex);auto operation=Find(handle);
        if(!output || output->StructSize<sizeof(*output) || !operation || !Caller(operation->Producer,operation->Origin))
            {SetError(error,{"content.publish_ticket_stale","Content publication ticket is not owned by this live author command."});return 0;}
        *output=operation->Status;if(error)*error={};return 1;
    }
    std::uint32_t Cancel(Ticket handle,abi::ModuleError* error)noexcept{
        std::lock_guard lock(_mutex);auto operation=Find(handle);
        if(!operation || !Caller(operation->Producer,operation->Origin)){SetError(error,{"content.publish_ticket_stale","Content publication ticket is not live."});return 0;}
        if(operation->Status.SourceSaved){SetError(error,{"content.publish_already_saved","The source is saved; original owner adoption must finish."});return 0;}
        operation->Cancel=true;if(error)*error={};return 1;
    }
    std::uint32_t ReadImpacts(Ticket handle,std::uint32_t first,scene_content::ContentPublishImpact* rows,std::uint32_t capacity,scene_content::ContentPublishImpactPage* output,abi::ModuleError* error)noexcept{
        std::lock_guard lock(_mutex);auto operation=Find(handle);
        if(!operation || !Caller(operation->Producer,operation->Origin) || !scene_content::ContentPublishTerminal(operation->Status.Phase) ||
            !output || output->StructSize<sizeof(*output) || capacity>128 || (capacity && !rows) || first>operation->Impacts.size()){
            SetError(error,{"content.publish_impacts_invalid","Impact queries require the original terminal publication ticket and a bounded page."});return 0;
        }
        scene_content::ContentPublishImpactPage page;page.First=first;page.Total=static_cast<std::uint32_t>(operation->Impacts.size());
        page.Count=std::min(capacity,page.Total-first);for(std::uint32_t i=0;i<page.Count;++i)rows[i]=operation->Impacts[first+i];
        *output=page;if(error)*error={};return 1;
    }
    std::uint32_t Release(Ticket handle,abi::ModuleError* error)noexcept{
        std::shared_ptr<Operation> released;
        {std::lock_guard lock(_mutex);auto operation=Find(handle);
            if(!operation || !Caller(operation->Producer,operation->Origin) || !scene_content::ContentPublishTerminal(operation->Status.Phase))
                {SetError(error,{"content.publish_release_pending","The original content author operation must finish before Release."});return 0;}
            for(auto& slot:_operations)if(slot==operation){released=std::move(slot);_bytes-=operation->Bytes;break;}}
        if(error)*error={};return 1;
    }
    void Update()noexcept{
        // A command can disappear with its World or code generation before it
        // receives the terminal receipt. Keep saved work until adoption exits,
        // then return its original queue slot and storage outside the mutex.
        std::array<std::shared_ptr<Operation>,Capacity> observed,retired;
        {std::lock_guard lock(_mutex);observed=_operations;}
        for(std::size_t i=0;i<observed.size();++i)if(observed[i] && !ProducerCurrent(*observed[i])){
            std::lock_guard lock(_mutex);
            if(_operations[i]!=observed[i])continue;
            if(scene_content::ContentPublishTerminal(observed[i]->Status.Phase)){
                _bytes-=observed[i]->Bytes;retired[i]=std::move(_operations[i]);
            }else if(!Saved(*observed[i]))observed[i]->Cancel=true;
        }
        std::shared_ptr<Operation> operation;
        {std::lock_guard lock(_mutex);for(const auto& candidate:_operations)if(candidate && !scene_content::ContentPublishTerminal(candidate->Status.Phase) &&
            (!operation || candidate->Handle.Value<operation->Handle.Value))operation=candidate;}
        if(!operation)return;
        try{
            Advance(*operation);
        }catch(const std::exception& error){
            const Error failure{"content.publish_failed",error.what()};
            if(!Saved(*operation))Fail(*operation,failure);else Status(*operation,Phase::InstancesPending,&failure);
        }catch(...){
            const Error failure{"content.publish_failed","Content publication must retry its original owner adoption or cleanup."};
            if(!Saved(*operation))Fail(*operation,failure);else Status(*operation,Phase::InstancesPending,&failure);
        }
    }
    Result<void> Close(){
        {std::lock_guard lock(_mutex);_closing=true;for(auto& operation:_operations)if(operation && !operation->Status.SourceSaved)operation->Cancel=true;}
        Update();
        std::array<std::shared_ptr<Operation>,Capacity> retired;
        {std::lock_guard lock(_mutex);for(const auto& operation:_operations)if(operation && !scene_content::ContentPublishTerminal(operation->Status.Phase))
                return Result<void>::Failure("project.content_cleanup_pending","The original content author operation is still adopting or draining its owner scopes.");
            retired.swap(_operations);_bytes=0;}
        _project=project::AuthoringBinding{};return Result<void>::Success();
    }
};
} // namespace tye::service
