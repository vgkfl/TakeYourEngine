#pragma once
#include <SceneContent/include/Support/tye/scene_content/WorldContentSession.hpp>
#include <SceneContent/include/Support/tye/scene_content/ContentSessionState.hpp>
#include <SceneContent/include/Support/tye/scene_content/DomainParticipants.hpp>
#include <SceneContent/include/Support/tye/scene_content/ContentSourceProjection.hpp>

namespace tye::scene_content {
// Same-image owner composition. The public method table carries only fixed
// copied records; these native participant contexts stay in their own provider.
class WorldSourceAuthoring final {
    struct Prepared final {
        TransformParticipant Transform;
        ScriptParticipant Scripts;
        std::array<Participant,2> Parts;
        std::shared_ptr<const ContentSource> Source;
        std::vector<std::shared_ptr<const ContentSource>> Published;
        std::unique_ptr<SceneRuntime::PreparedUpdate> Change;
        bool Adopted=false,HasLocal=false,SourceChanged=false;
        std::optional<WorldContentSession::PreparedInstanceLoad> Load;
    };
    WorldContentSession* _session=nullptr;
    WorldHandle _world;
    ModuleGenerationOwner _owner;
    std::uint64_t _provider=0,_instance=0,_next=1;
    abi::QuiesceTransactionHandle _gate;
    ContentSourceToken _token;
    std::unique_ptr<Prepared> _prepared;
    std::optional<SourceClosureProjection> _projection;
    bool _projectionInstance=false;
    std::array<ContentSourceImpact,MaxInstances> _impacts{};
    std::uint32_t _impactCount=0;
    static Participant MissingParticipant(void* context){
        return {context,
            [](void*,const PreparedEcs&,std::span<const TyeEcsEntityV1>,std::span<const PreparedRecord> records,std::span<const RemovedRecord> removals){
                return records.empty() && removals.empty()?Result<void>::Success():Result<void>::Failure("content.provider_missing","The World lacks a required original domain owner.");
            },[](const void*)noexcept{return true;},[](void*)noexcept{},[](void*)noexcept{},[](void*)noexcept{}};
    }
    bool Matches(ContentSourceToken token)const noexcept{
        return _prepared && token.Value && token.Value==_token.Value && token.Instance==_instance && _gate.Id;
    }
public:
    std::uint32_t Impacts(ContentSourceImpact* output,std::uint32_t capacity,std::uint32_t* count)const noexcept{
        if(!_gate.Id || !count || capacity>MaxInstances || (capacity && !output))return 0;
        *count=_impactCount;for(std::uint32_t i=0;i<std::min(capacity,_impactCount);++i)output[i]=_impacts[i];return 1;
    }
    std::uint32_t CaptureState(abi::ObjectStateWriter& writer,abi::ModuleError* error)const noexcept{
        if(!_session || !_gate.Id || _prepared || _projection || !writer.Write){abi::SetModuleError(error,"content.capture_gate_required","Content capture needs its exact prepared lifecycle gate and settled author candidate.");return 0;}
        auto state=CaptureContentSession(*_session,_world);
        if(!state){abi::SetModuleError(error,state.GetError().Code(),state.GetError().Message());return 0;}
        return writer.Write(writer.UserData,state.Value().data(),state.Value().size());
    }
    std::uint32_t RestoreState(const abi::ObjectStateReader& reader,std::span<const ContentTypeContract> catalog,std::span<const TypeId> ports,abi::ModuleError* error)noexcept{
        if(!_session || !reader.Data || !reader.Size || reader.Size>MaxSessionStateBytes){abi::SetModuleError(error,"content.restore_invalid","Content state is absent or exceeds its handoff capacity.");return 0;}
        auto restored=RestoreContentSession(*_session,_world,{static_cast<const char*>(reader.Data),reader.Size},catalog,ports);
        if(!restored){abi::SetModuleError(error,restored.GetError().Code(),restored.GetError().Message());return 0;}
        return 1;
    }
    void Initialize(WorldContentSession& session,WorldHandle world,ModuleGenerationOwner owner,
        std::uint64_t provider,std::uint64_t instance){
        if(_session || !world.IsValid() || !owner.IsValid() || !provider || !instance)
            throw std::invalid_argument("Source authoring requires one exact original World, provider and content instance.");
        _session=&session;_world=world;_owner=owner;_provider=provider;_instance=instance;
        _session->ControllerInstance=instance;
        _session->Producer=owner;
    }
    std::uint32_t BeginGate(const abi::ObjectQuiesceContext& context)noexcept{
        if(!_session || context.StructSize<sizeof(context) || context.Owner!=_owner || context.World!=_world ||
            !context.Transaction.Id || !context.Transaction.Generation || (_gate.Id && _gate!=context.Transaction))return 0;
        _gate=context.Transaction;_impactCount=0;return 1;
    }
    std::uint32_t EndGate(abi::QuiesceTransactionHandle gate)noexcept{
        if(!_gate.Id || _gate!=gate)return 0;
        if(_prepared){if(_prepared->Adopted)Finish(_token);else Abort(_token);}
        _projection.reset();_gate={};_impactCount=0;return 1;
    }
    std::uint32_t Usage(std::uint64_t high,std::uint64_t low,ContentSourceUsage* output)const noexcept{
        if(!_session || !output || output->StructSize<sizeof(*output))return 0;
        ContentSourceUsage info;info.Seeded=_session->Seeded && !_session->RestorePending;
        if(_session->Runtime)for(const auto& instance:_session->Runtime->Instances())
            if(!instance.WorldOwned){const auto revision=ContentDependencyRevision(*instance.Source,{high,low});if(!revision)continue;
                if(info.Instances && info.Revision!=revision)info.MixedRevisions=1;
                if(!info.Instances)info.Revision=revision;++info.Instances;
            }
        *output=info;return 1;
    }
    std::span<const SourceReplacement> ProjectedSources()const noexcept{return _projection?std::span<const SourceReplacement>(_projection->Roots):std::span<const SourceReplacement>{};}
    Result<void> PrepareProjection(const ContentSourceOwners& owners,const ContentSourceCandidate& input){
        if(!_session || !_session->Runtime || !_gate.Id || _prepared || owners.StructSize<sizeof(owners) || owners.Reserved || owners.World!=_world || owners.Provider!=_provider || owners.Gate!=_gate || input.StructSize<sizeof(input) || input.Reserved || !(input.AssetHigh|input.AssetLow) || input.ResourceType || !input.Text || !input.Bytes || input.Bytes>MaxEncodedBytes)
            return Result<void>::Failure("content.source_projection_context","Source projection requires its exact original settled World author gate and complete candidate.");
        auto decoded=DecodeContentText({input.Text,static_cast<std::size_t>(input.Bytes)});if(!decoded)return Result<void>::Failure(decoded.GetError());auto encoded=EncodeContentText(decoded.Value());if(!encoded)return Result<void>::Failure(encoded.GetError());
        const auto revision=MakeTypeId(encoded.Value());const AssetReference asset{{input.AssetHigh,input.AssetLow},{}};
        if(_projection)return _projection->Changed==asset && _projection->Edited->Revision==(revision?revision:1) && _projectionInstance==bool(input.Instance)?Result<void>::Success():Result<void>::Failure("content.source_projection_busy","An original source projection already owns this World preparation.");
        const auto read=[&](AssetReference source,std::uint64_t expected)->Result<ContentDocument>{
            const auto* api=owners.Resources;
            if(!api || api->StructSize<sizeof(*api) || api->InterfaceVersion!=ContentResourcePrepareApi::Version || api->ContractHash!=ContentResourcePrepareApi::Contract || !api->Context || !api->ReadSource)
                return Result<ContentDocument>::Failure("content.source_read_service_missing","Nested source preparation requires its original Host source input service.");
            ContentSourceReadRequest request;request.AssetHigh=source.Asset.High;request.AssetLow=source.Asset.Low;request.ExpectedRevision=expected;std::optional<ContentDocument> document;abi::ModuleError error{};
            if(!api->ReadSource(api->Context,&request,&document,+[](void* raw,const char* text,std::uint64_t bytes,std::uint64_t revision,abi::ModuleError* error)noexcept->std::uint32_t{
                try{if(!text || !bytes || bytes>MaxEncodedBytes || !revision){abi::SetModuleError(error,"content.source_read_extent","The original source input is incomplete or exceeds its bound.");return 0;}
                    auto decoded=DecodeContentText({text,static_cast<std::size_t>(bytes)});if(!decoded){abi::SetModuleError(error,decoded.GetError().Code(),decoded.GetError().Message());return 0;}static_cast<std::optional<ContentDocument>*>(raw)->emplace(std::move(decoded).Value());return 1;
                }catch(...){abi::SetModuleError(error,"content.source_read_capture_failed","Could not retain the original bounded source document.");return 0;}
            },&error))return Result<ContentDocument>::Failure(FileError(error,"The original source input could not prepare."));
            return document?Result<ContentDocument>::Success(std::move(*document)):Result<ContentDocument>::Failure("content.source_read_capture_missing","The original source input callback did not provide its complete document.");
        };
        if(input.Instance){
            if(!std::memchr(input.Instance->SourcePath,0,sizeof(input.Instance->SourcePath)))return Result<void>::Failure("content.instance_source_path","A new content instance requires a complete original source path.");
            auto edited=std::make_shared<ContentSource>();edited->Asset=asset;edited->Revision=revision?revision:1;edited->Document=decoded.Value();edited->Name=std::filesystem::path(input.Instance->SourcePath).stem().string();
            std::shared_ptr<const ContentSource> root=edited;
            if(!decoded.Value().References.empty()){auto composition=ComposeContent(asset,decoded.Value(),[&](AssetReference dependency){return read(dependency,0);});if(!composition)return Result<void>::Failure(composition.GetError());root=MakeComposedSource(*edited,std::move(composition).Value());}
            SourceClosureProjection projection;projection.Changed=asset;projection.Edited=edited;projection.Roots.push_back({std::move(root),0});_projection=std::move(projection);
        }else{auto projection=ProjectSourceClosure(_session->Runtime->Instances(),asset,decoded.Value(),read);if(!projection)return Result<void>::Failure(projection.GetError());_projection=std::move(projection).Value();}
        _projectionInstance=input.Instance!=nullptr;return Result<void>::Success();
    }
    Result<ContentSourceToken> Prepare(const ContentSourceOwners& owners,const ContentSourceCandidate& input,
        std::span<const TypeBinding> bindings,void* componentContext=nullptr,StageEntity entityStage=nullptr){
        using Output=Result<ContentSourceToken>;
        if(!_session || _prepared || !_gate.Id || owners.StructSize<sizeof(owners) || owners.Reserved ||
            owners.World!=_world || owners.Provider!=_provider || owners.Gate!=_gate ||
            input.StructSize<sizeof(input) || input.Reserved || input.ResourceType || input.Instance || input.WorldText || input.WorldBytes || !(input.AssetHigh|input.AssetLow) ||
            !input.Text || !input.Bytes || input.Bytes>MaxEncodedBytes || !owners.Ecs || !owners.EcsInstance || !owners.Ecs->GetWorld)
            return Output::Failure("content.source_author_context_invalid","Source author context differs from its original gate. World="+
                std::to_string(owners.World.Index)+":"+std::to_string(owners.World.Generation)+" expected="+std::to_string(_world.Index)+":"+std::to_string(_world.Generation)+
                " provider="+std::to_string(owners.Provider)+"/"+std::to_string(_provider)+" gate="+std::to_string(owners.Gate.Id)+":"+std::to_string(owners.Gate.Generation)+
                "/"+std::to_string(_gate.Id)+":"+std::to_string(_gate.Generation)+" ecs="+std::to_string(bool(owners.Ecs && owners.EcsInstance && owners.Ecs->GetWorld))+
                " sizes="+std::to_string(owners.StructSize)+"/"+std::to_string(sizeof(owners))+","+std::to_string(input.StructSize)+"/"+std::to_string(sizeof(input))+
                " bytes="+std::to_string(input.Bytes));
        if(_session->RuntimeInstance)return Output::Failure("content.runtime_source_update_refused","Transient execution content does not adopt author source edits while its play instance is live.");
        if(_session->EditPlayBaseline)return Output::Failure("content.play_session_active","Stop the original play session before applying source changes to its author content.");
        if(_session->Dirty)return Output::Failure("content.world_save_pending","Resolve the World override save before publishing another linked source update; current values remain unsaved.");
        ContentSourceUsage usage;if(!Usage(input.AssetHigh,input.AssetLow,&usage) || !usage.Seeded)
            return Output::Failure("content.source_world_not_ready","The World has not adopted its initial author content yet.");
        if(!usage.Instances)return Output::Failure("content.source_unused","This World has no linked instances of the selected source.");
        if(usage.MixedRevisions)return Output::Failure("content.source_versions_pending","Wait for the current source revisions to settle before saving another source update.");
        _impactCount=0;
        const auto identity=TakeIdentity(_next);if(!identity)return Output::Failure("content.source_token_exhausted","Source author transaction identity is exhausted.");
        try{
            auto projected=PrepareProjection(owners,input);if(!projected)return Output::Failure(projected.GetError());const auto source=_projection->Edited;
            const bool composed=_projection->Roots.size()!=1 || _projection->Roots.front().Source->Asset!=source->Asset || bool(_projection->Roots.front().Source->Composition);
            InstanceHandle edited{};std::optional<ComponentOverride> local;std::optional<ComponentExemption> reset;
            if(input.Local){
                if(input.Local->StructSize<sizeof(ContentSourceLocalChange) || input.Local->Reserved || input.Local->Reserved1 || !input.Local->ComponentType ||
                    static_cast<unsigned>(input.Local->Action)>static_cast<unsigned>(ContentSourceLocalChange::Operation::ResetOverride))
                    return Output::Failure("content.source_local_invalid","Local source edit record is incomplete.");
                if(input.Local->World==_world){
                    const auto& change=*input.Local;
                    if(change.Controller!=_instance || change.Bytes>MaxEncodedBytes)
                        return Output::Failure("content.source_instance_stale","The selected local edit no longer belongs to this original content controller and source revision.");
                    edited={change.Instance,_world.Index,_world.Generation};const auto* instance=_session->Runtime->Find(edited);
                    const AuthoredId entity{change.EntityHigh,change.EntityLow};const auto* member=instance?FindMember(instance->Members,entity):nullptr;
                    const auto* origin=instance?FindSourceOrigin(*instance->Source,entity):nullptr;
                    if(!member || instance->WorldOwned || change.ExpectedRevision!=instance->Source->Revision || (origin?origin->Source:instance->Source->Asset)!=source->Asset || std::memcmp(&member->Entity,&change.ExpectedEntity,sizeof(change.ExpectedEntity))!=0)
                        return Output::Failure("content.source_instance_stale","The selected entity changed before its associated source update.");
                    if(change.Action==ContentSourceLocalChange::Operation::ResetOverride){
                        if(change.Record || change.Bytes)return Output::Failure("content.source_local_invalid","A local reset does not contain component bytes.");
                        reset=ComponentExemption{entity,change.ComponentType};
                    }else {json::Json value(nullptr);std::string error;ContentRecord record;
                        if(!change.Record || !change.Bytes || !json::Parser({change.Record,static_cast<std::size_t>(change.Bytes)}).Parse(value,error) ||
                            !content_json::ReadRecord(value,record) || record.Type!=change.ComponentType)return Output::Failure("content.source_local_invalid","The local component record differs from the selected component.");
                        local=ComponentOverride{entity,std::move(record)};
                    }
                }
            }
            std::uint32_t ordinal=0;
            for(const auto& instance:_session->Runtime->Instances())if(!instance.WorldOwned){
                const auto replacement=std::find_if(_projection->Roots.begin(),_projection->Roots.end(),[&](const auto& value){return value.Source->Asset==instance.Source->Asset;});if(replacement==_projection->Roots.end())continue;
                const auto& document=replacement->Source->Document;
                ++ordinal;bool conflict=false;
                for(const auto& value:instance.Overrides){
                    if(instance.Handle==edited && ((reset && reset->Entity==value.Entity && reset->Type==value.Record.Type) ||
                        (local && local->Entity==value.Entity && local->Record.Type==value.Record.Type)))continue;
                    const auto* entity=FindEntity(document,value.Entity);const auto* record=entity?FindRecord(*entity,value.Record.Type):nullptr;
                    if(!entity || !record || !IsExempt(document,value.Entity,value.Record.Type) || !SameRecordShape(*record,value.Record))conflict=true;
                }
                if(conflict)_impacts[_impactCount++]={instance.Handle.Value,ordinal,0};
            }
            if(_impactCount)return Output::Failure("content.override_conflict","Source changes affect local overrides in "+std::to_string(_impactCount)+" loaded instances; reset, detach, or retain their exemptions before saving.");
            auto prepared=std::make_unique<Prepared>();prepared->Source=source;prepared->SourceChanged=true;
            prepared->Published=_session->PublishedSources;
            for(const auto& replacement:_projection->Roots){const auto previous=std::find_if(prepared->Published.begin(),prepared->Published.end(),[&](const auto& entry){return entry->Asset==replacement.Source->Asset;});
                if(previous==prepared->Published.end())prepared->Published.push_back(replacement.Source);else *previous=replacement.Source;}
            prepared->Parts={MissingParticipant(prepared.get()),MissingParticipant(prepared.get())};
            if(owners.Transform && owners.TransformInstance && owners.Transform->GetWorld){
                prepared->Transform={owners.Transform,owners.Transform->GetWorld(owners.TransformInstance),{}};
                prepared->Parts[0]=prepared->Transform.Interface();
            }
            if(owners.Scripts && owners.ScriptsInstance && owners.Scripts->GetWorld){
                prepared->Scripts={owners.Scripts,owners.Scripts->GetWorld(owners.ScriptsInstance),{}};
                prepared->Parts[1]=prepared->Scripts.Interface();
            }
            const BorrowedOwners borrowed{owners.Ecs,owners.Ecs->GetWorld(owners.EcsInstance),componentContext,
                bindings,_session->ConsumerPorts,prepared->Parts,entityStage,{},_session->ValidateWorld};
            auto change=composed?_session->Runtime->PrepareSourceUpdates(borrowed,_projection->Roots,edited,std::move(local),reset):_session->Runtime->PrepareSourceUpdate(borrowed,source,usage.Revision,edited,std::move(local),reset);
            if(!change)return Output::Failure(change.GetError());prepared->Change=std::move(change).Value();
            if(edited.Value){const auto* before=_session->Runtime->Find(edited);const auto after=std::find_if(prepared->Change->AfterInstances().begin(),prepared->Change->AfterInstances().end(),[=](const auto& value){return value.Handle==edited;});
                prepared->HasLocal=before && after!=prepared->Change->AfterInstances().end() && before->Overrides!=after->Overrides;}
            _token={identity,_instance};_prepared=std::move(prepared);return Output::Success(_token);
        }catch(const std::bad_alloc&){return Output::Failure("content.prepare_allocation_failed","Source author preparation could not allocate its complete candidate.");}
        catch(const std::exception& error){return Output::Failure("content.source_author_failed",error.what());}
    }
    Result<ContentSourceToken> PrepareDependencies(const ContentSourceOwners& owners,std::span<const TypeBinding> bindings,void* componentContext){
        using Output=Result<ContentSourceToken>;
        if(!_session || _prepared || !_gate.Id || owners.StructSize<sizeof(owners) || owners.Reserved || owners.World!=_world || owners.Provider!=_provider || owners.Gate!=_gate ||
            !owners.Ecs || !owners.EcsInstance || !owners.Ecs->GetWorld || !_session->Seeded || !_session->Runtime || _session->RestorePending || _session->Dirty || _session->RuntimeInstance || _session->EditPlayBaseline)
            return Output::Failure("content.dependency_author_context_invalid","Dependency preparation requires its exact settled author World and original gate.");
        if(_session->SourceTicket.IsValid() || _session->PendingInstance || !_session->Edits.empty() || _session->Runtime->HasPreparedAuthoring())
            return Output::Failure("content.dependency_author_pending","Finish the original content author request before preparing derived resource dependencies.");
        const auto identity=TakeIdentity(_next);if(!identity)return Output::Failure("content.source_token_exhausted","Source author token identity is exhausted.");
        try{
            auto prepared=std::make_unique<Prepared>();
            const BorrowedOwners borrowed{owners.Ecs,owners.Ecs->GetWorld(owners.EcsInstance),componentContext,bindings,_session->ConsumerPorts,{},{}};
            auto change=_session->Runtime->PrepareDerivedBindings(borrowed);if(!change)return Output::Failure(change.GetError());
            prepared->Change=std::move(change).Value();_token={identity,_instance};_prepared=std::move(prepared);return Output::Success(_token);
        }catch(const std::bad_alloc&){return Output::Failure("content.prepare_allocation_failed","Dependency preparation could not retain its original owner candidate.");}
    }
    Result<ContentSourceToken> PrepareInstance(const ContentSourceOwners& owners,const ContentSourceCandidate& input,
        project::AuthoringAccess access,std::span<const TypeBinding> bindings,void* componentContext=nullptr,StageEntity entityStage=nullptr){
        using Output=Result<ContentSourceToken>;
        if(!_session || _prepared || !_gate.Id || owners.StructSize<sizeof(owners) || owners.Reserved || owners.World!=_world || owners.Provider!=_provider || owners.Gate!=_gate ||
            !owners.Ecs || !owners.EcsInstance || !owners.Ecs->GetWorld || !input.Instance || input.ResourceType || input.Local || !input.Text || !input.Bytes || input.Bytes>MaxEncodedBytes ||
            !input.WorldText || !input.WorldBytes || input.WorldBytes>MaxEncodedBytes || !_session->Seeded || !_session->Runtime || _session->Dirty || _session->RestorePending || _session->RuntimeInstance || _session->EditPlayBaseline || _session->PendingInstance || !_session->Edits.empty())
            return Output::Failure("content.instance_author_context_invalid","Instance preparation requires its exact settled original author World, dependency source and gate.");
        const auto& intent=*input.Instance;
        if(intent.StructSize<sizeof(intent) || intent.Reserved || intent.Reserved1 || intent.Action!=ContentInstanceAction::LoadScene || intent.Instance || intent.ExpectedSourceRevision || intent.ComponentCount || *intent.MemberName ||
            intent.Parent.Slot || intent.Parent.Generation || intent.Parent.WorldIndex || intent.Parent.WorldGeneration || intent.Entity.Slot || intent.Entity.Generation || intent.Entity.WorldIndex || intent.Entity.WorldGeneration ||
            !std::memchr(intent.SourcePath,0,sizeof(intent.SourcePath)) || !*intent.SourcePath || intent.Controller!=_instance || intent.ControllerOwner!=_owner || intent.ExpectedHistoryRevision!=_session->History.Revision())
            return Output::Failure("content.instance_author_stale","The original instance request or author history changed before dependency preparation.");
        const auto identity=TakeIdentity(_next);if(!identity)return Output::Failure("content.source_token_exhausted","Content author token identity is exhausted.");
        try{
            auto definition=project::ParseWorldDocument({input.WorldText,static_cast<std::size_t>(input.WorldBytes)});if(!definition)return Output::Failure(definition.GetError());
            auto document=DecodeWorldContent(definition.Value());if(!document)return Output::Failure(document.GetError());
            auto projected=PrepareProjection(owners,input);if(!projected)return Output::Failure(projected.GetError());auto source=_projection->Roots.front().Source;
            WorldContentBinding binding;binding.Definition=std::move(definition).Value();binding.Document=std::move(document).Value();
            auto prepared=std::make_unique<Prepared>();prepared->Parts={MissingParticipant(prepared.get()),MissingParticipant(prepared.get())};
            if(owners.Transform && owners.TransformInstance && owners.Transform->GetWorld){prepared->Transform={owners.Transform,owners.Transform->GetWorld(owners.TransformInstance),{}};prepared->Parts[0]=prepared->Transform.Interface();}
            if(owners.Scripts && owners.ScriptsInstance && owners.Scripts->GetWorld){prepared->Scripts={owners.Scripts,owners.Scripts->GetWorld(owners.ScriptsInstance),{}};prepared->Parts[1]=prepared->Scripts.Interface();}
            const BorrowedOwners borrowed{owners.Ecs,owners.Ecs->GetWorld(owners.EcsInstance),componentContext,bindings,_session->ConsumerPorts,prepared->Parts,entityStage,{},_session->ValidateWorld};
            auto change=_session->PrepareInstanceLoad(borrowed,binding,std::move(source),std::move(access));if(!change)return Output::Failure(change.GetError());
            prepared->Load.emplace(std::move(change).Value());prepared->Change=std::move(prepared->Load->Change);_token={identity,_instance};_prepared=std::move(prepared);return Output::Success(_token);
        }catch(const std::bad_alloc&){return Output::Failure("content.prepare_allocation_failed","Could not retain the complete original instance dependency candidate.");}
        catch(const std::exception& error){return Output::Failure("content.instance_prepare_failed",error.what());}
    }
    std::uint32_t Publication(ContentSourceToken token,void* context,std::uint32_t(*capture)(void*,const char*,std::uint64_t)noexcept,abi::ModuleError* error)const noexcept{
        if(!Matches(token) || !_prepared->Load || !capture){abi::SetModuleError(error,"content.instance_publication_missing","The original prepared instance World publication is unavailable.");return 0;}
        const auto& text=_prepared->Load->WorldText;return capture(context,text.data(),text.size());
    }
    std::uint32_t Ready(ContentSourceToken token)const noexcept{return Matches(token) && !_prepared->Adopted && _prepared->Change->Ready();}
    std::uint32_t Adopt(ContentSourceToken token)noexcept{
        if(!Ready(token))return 0;
        _prepared->Change->Adopt();if(_prepared->SourceChanged)_session->PublishedSources.swap(_prepared->Published);
        if(_prepared->Load){auto& load=*_prepared->Load;_session->LinkedRoutes.swap(load.Routes);_session->History=std::move(load.History);_session->LastInstance.Instance=load.Handle.Value;}
        _session->Dirty|=_prepared->HasLocal;_prepared->Adopted=true;return 1;
    }
    std::uint32_t Abort(ContentSourceToken token)noexcept{
        if(!Matches(token) || _prepared->Adopted)return 0;
        _prepared->Change->Abort();_prepared.reset();_projection.reset();_token={};return 1;
    }
    bool CanFinish(ContentSourceToken token)const noexcept{return Matches(token) && _prepared->Adopted;}
    std::uint32_t Finish(ContentSourceToken token)noexcept{
        if(!Matches(token) || !_prepared->Adopted)return 0;
        _prepared->Change->Finish();_prepared.reset();_projection.reset();_token={};return 1;
    }
};
inline std::uint32_t SourceAuthorResult(Result<ContentSourceToken> result,ContentSourceToken* output,abi::ModuleError* error)noexcept{
    if(!result){if(error){*error={};const auto code=result.GetError().Code(),message=result.GetError().Message();
        std::memcpy(error->Code,code.data(),std::min(code.size(),sizeof(error->Code)-1));
        std::memcpy(error->Message,message.data(),std::min(message.size(),sizeof(error->Message)-1));}return 0;}
    if(!output)return 0;*output=result.Value();if(error)*error={};return 1;
}
} // namespace tye::scene_content
