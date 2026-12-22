#pragma once
#include <SceneContent/include/Support/tye/scene_content/SceneRuntime.hpp>
#include <SceneContent/include/Support/tye/scene_content/ContentResourceBinding.hpp>
#include <SceneContent/include/Interface/tye/scene_content/SceneContentControlApi.hpp>
#include <SceneContent/include/Interface/tye/scene_content/ContentPublishApi.hpp>
#include <SceneContent/include/Support/tye/scene_content/ContentEditHistory.hpp>
#include <cstdio>
#include <cstdlib>

namespace tye::scene_content {
class WorldContentSession final {
public:
    ValidateWorldContent ValidateWorld=nullptr;
    std::unique_ptr<SceneRuntime> Runtime;
    std::map<std::pair<std::uint64_t,std::uint64_t>,InstanceHandle> LinkedRoutes;
    std::vector<ContentEditIntent> Edits;
    std::vector<TypeId> ConsumerPorts;
    std::vector<std::shared_ptr<const ContentSource>> PublishedSources;
    std::uint64_t ControllerInstance=0;
    ModuleGenerationOwner Producer;
    ContentPublishTicket SourceTicket;
    std::optional<ObservedFile> InstanceWorldObservation;
    ContentPublishResult LastPublication;
    std::optional<Error> WorldSaveError;
    std::optional<ContentEditHistory> PublicationHistory;
    bool PublicationIsHistoryReplay=false;
    std::optional<ContentInstanceIntent> PendingInstance;
    ContentInstanceReceipt LastInstance;
    std::uint64_t NextInstanceRequest=1;
    bool CanAuthorStructure=false;
    ContentEditHistory History;
    std::map<std::uint64_t,std::map<std::pair<std::uint64_t,std::uint64_t>,AuthoredId>> WorldMappings;
    bool Seeded=false,RebindRequested=false,Dirty=false,RestorePending=false;
    bool RuntimeInstance=false;
    std::optional<std::vector<Instance>> EditPlayBaseline;
    std::uint64_t PlaySession=0,NextPlaySession=1;
    Result<void> RequestBindingRefresh(CommandRunContext& context,WorldHandle world){
        if(SourceTicket.IsValid())return Result<void>::Failure("content.binding_refresh_pending","The original publication already retains this binding refresh.");
        const auto* publisher=static_cast<const ContentPublishApi*>(context.Resolve(StableTypeIdOf<ContentPublishApi>()));abi::ModuleError error{};
        if(!publisher || publisher->StructSize<sizeof(*publisher) || publisher->InterfaceVersion!=ContentPublishApi::Version || publisher->InterfaceHash!=ContentPublishApi::ContractHash || !publisher->RefreshSource ||
            !publisher->RefreshSource(publisher->Context,Producer,world,&SourceTicket,&error))return Result<void>::Failure(FileError(error,"The saved content source could not queue its original binding refresh."));
        return Result<void>::Success();
    }
    Result<std::uint64_t> BeginPlayContent(){
        using Output=Result<std::uint64_t>;
        if(!Seeded || !Runtime || !CanAuthorStructure || EditPlayBaseline || RebindRequested || Dirty || RestorePending || PendingInstance || SourceTicket.IsValid() || !Edits.empty() || Runtime->HasPreparedAuthoring())
            return Output::Failure("content.play_begin_pending","Finish the original content edit and file adoption before entering a new play session.");
        std::size_t bytes=0;
        for(const auto& instance:Runtime->Instances()){
            auto effective=EffectiveContent(instance.Source->Document,instance.Overrides);if(!effective)return Output::Failure(effective.GetError());
            auto encoded=EncodeContentText(effective.Value());if(!encoded)return Output::Failure(encoded.GetError());
            if(encoded.Value().size()>ContentEditHistory::MaximumBytes-bytes)return Output::Failure("content.play_baseline_capacity","The complete edit baseline exceeds its bounded author capacity.");
            bytes+=encoded.Value().size();
        }
        std::vector<Instance> baseline(Runtime->Instances().begin(),Runtime->Instances().end());
        const auto serial=TakeIdentity(NextPlaySession);if(!serial)return Output::Failure("content.play_session_exhausted","Content play session identity is exhausted.");
        EditPlayBaseline.emplace(std::move(baseline));PlaySession=serial;CanAuthorStructure=false;return Output::Success(serial);
    }
    class PreparedPlayStop final {
        WorldContentSession* _owner;
        std::uint64_t _session;
        std::unique_ptr<SceneRuntime::PreparedUpdate> _change;
        bool _adopted=false;
        friend class WorldContentSession;
        PreparedPlayStop(WorldContentSession* owner,std::uint64_t session,std::unique_ptr<SceneRuntime::PreparedUpdate> change)
            :_owner(owner),_session(session),_change(std::move(change)){}
    public:
        ~PreparedPlayStop(){if(_adopted && _owner)Finish();}
        bool Ready()const noexcept{return !_adopted && _owner && _owner->PlaySession==_session && _owner->EditPlayBaseline && _change && _change->Ready();}
        void Adopt()noexcept{if(!Ready())std::terminate();_change->Adopt();_adopted=true;}
        void Finish()noexcept{
            if(!_owner)return;
            if(_owner->PlaySession!=_session || !_change || !_adopted)std::terminate();
            _change->Finish();_change.reset();_owner->EditPlayBaseline.reset();_owner->PlaySession=0;_owner->RebindRequested=true;_owner=nullptr;
        }
        void Abort()noexcept{if(!_owner)return;if(_adopted){Finish();return;}if(_change){_change->Abort();_change.reset();}_owner=nullptr;}
    };
    Result<std::unique_ptr<PreparedPlayStop>> PrepareStopPlayContent(const BorrowedOwners& owners,std::uint64_t expected){
        using Output=Result<std::unique_ptr<PreparedPlayStop>>;
        if(!expected || expected!=PlaySession || !EditPlayBaseline || !Runtime)return Output::Failure("content.play_session_stale","Only the original active play session can restore its edit content.");
        auto holder=std::unique_ptr<PreparedPlayStop>(new PreparedPlayStop(this,expected,{}));
        auto restored=Runtime->PrepareEditRestore(owners,*EditPlayBaseline);if(!restored)return Output::Failure(restored.GetError());
        holder->_change=std::move(restored).Value();return Output::Success(std::move(holder));
    }
    std::uint32_t ReadOwnership(const TyeEcsEntityV1* entities,EntityAssociation* output,std::uint32_t count)const noexcept{
        if(count>256 || (count && (!entities || !output)))return 0;
        if(!count)return 1;
        struct Key {std::array<std::uint32_t,4> Entity;std::uint32_t Index;};std::array<Key,256> selected{};
        const auto key=[](TyeEcsEntityV1 e){return std::array{e.WorldIndex,e.WorldGeneration,e.Slot,e.Generation};};
        for(std::uint32_t i=0;i<count;++i)selected[i]={key(entities[i]),i};
        for(std::uint32_t i=0;i<count;++i)output[i]={};
        std::sort(selected.begin(),selected.begin()+count,[](const auto& a,const auto& b){return a.Entity<b.Entity;});
        if(Runtime)for(const auto& instance:Runtime->Instances())for(const auto& member:instance.Members){
            const auto entity=key(member.Entity);auto found=std::lower_bound(selected.begin(),selected.begin()+count,entity,[](const auto& item,const auto& value){return item.Entity<value;});
            if(found==selected.begin()+count || found->Entity!=entity)continue;
            EntityAssociation association;association.Instance=instance.Handle.Value;association.SourceRevision=instance.Source->Revision;
            association.EntityHigh=member.Local.High;association.EntityLow=member.Local.Low;association.AssetHigh=instance.Source->Asset.Asset.High;association.AssetLow=instance.Source->Asset.Asset.Low;
            association.Linked=!instance.WorldOwned;association.Controller=ControllerInstance;association.ControllerOwner=Producer;
            const auto* origin=FindSourceOrigin(*instance.Source,member.Local);
            association.IsPrefab=(!instance.WorldOwned && instance.Source->Document.Kind==Prefab) ||
                (origin && !origin->InstancePath.empty());
            do{output[found->Index]=association;++found;}while(found!=selected.begin()+count && found->Entity==entity);
        }
        return 1;
    }
    std::uint32_t ReadInstances(std::uint32_t first,ContentInstanceRow* rows,std::uint32_t capacity,ContentInstanceSnapshot* output)const noexcept{
        if(!output || output->StructSize<sizeof(*output) || capacity>MaxInstances || (capacity && !rows))return 0;
        ContentInstanceSnapshot snapshot;snapshot.First=first;snapshot.Controller=ControllerInstance;snapshot.Owner=Producer;
        snapshot.CanAuthor=Seeded && !EditPlayBaseline && !RestorePending && !Dirty && CanAuthorStructure && !SourceTicket.IsValid() && !PendingInstance && Edits.empty() && LastInstance.State==ContentInstanceOperationState::Idle;snapshot.WorldDirty=Dirty;snapshot.Last=LastInstance;
        snapshot.HistoryRevision=History.Revision();snapshot.UndoCount=History.UndoCount();snapshot.RedoCount=History.RedoCount();
        snapshot.AuthorPending=SourceTicket.IsValid() || bool(PendingInstance) || !Edits.empty() || RestorePending || (Runtime && Runtime->HasPreparedAuthoring());
        snapshot.SourceError=LastPublication.Error;snapshot.SourceImpactCount=LastPublication.AffectedInstances;
        if(WorldSaveError)abi::SetModuleError(&snapshot.SourceError,WorldSaveError->Code(),WorldSaveError->Message());
        if(Runtime){const auto instances=Runtime->Instances();snapshot.Total=static_cast<std::uint32_t>(instances.size());
            for(std::size_t i=first;i<instances.size() && snapshot.Count<capacity;++i){const auto& instance=instances[i];ContentInstanceRow row;
                row.Instance=instance.Handle.Value;row.SourceRevision=instance.Source->Revision;row.AssetHigh=instance.Source->Asset.Asset.High;row.AssetLow=instance.Source->Asset.Asset.Low;
                row.IsPrefab=!instance.WorldOwned && instance.Source->Document.Kind==Prefab;
                row.WorldOwned=instance.WorldOwned;row.Members=static_cast<std::uint32_t>(instance.Members.size());row.Overrides=static_cast<std::uint32_t>(instance.Overrides.size());
                std::string_view name=instance.WorldOwned?std::string_view("World"):std::string_view(instance.Source->Name);
                if(name.empty())name="Scene";auto size=std::min(name.size(),sizeof(row.Name)-1);
                if(size<name.size())while(size && (static_cast<unsigned char>(name[size])&0xc0u)==0x80u)--size;
                name=name.substr(0,size);if(!ValidContentText(name,sizeof(row.Name)-1))name="Scene";
                std::memcpy(row.Name,name.data(),name.size());rows[snapshot.Count++]=row;
            }
        }
        *output=snapshot;return 1;
    }
    std::uint32_t QueueInstance(const ContentInstanceIntent* input,ContentInstanceReceipt* output,abi::ModuleError* error)noexcept{
        const auto fail=[&](const char* code,const char* message){abi::SetModuleError(error,code,message);return 0u;};
        if(!input || !output || input->StructSize<sizeof(*input) || input->Reserved || !ControllerInstance || input->Controller!=ControllerInstance || input->ControllerOwner!=Producer ||
            static_cast<unsigned>(input->Action)>static_cast<unsigned>(ContentInstanceAction::SaveWorldScene) || input->Reserved1 ||
            input->ComponentCount>std::size(input->ComponentTypes) || !std::memchr(input->MemberName,0,sizeof(input->MemberName)) || !std::memchr(input->SourcePath,0,sizeof(input->SourcePath)))
            return fail("content.instance_intent_invalid","The instance action does not belong to this original content controller.");
        if(!Seeded || EditPlayBaseline || RestorePending || !CanAuthorStructure)return fail("content.author_mode_running","Wait for content restoration, then stop playback before changing author content membership.");
        if(Dirty)return fail("content.world_save_pending","Resolve the pending World save before starting another author operation; current instance values are retained.");
        if(PendingInstance || SourceTicket.IsValid() || !Edits.empty() || LastInstance.State!=ContentInstanceOperationState::Idle)return fail("content.authoring_pending","Finish and acknowledge the original content author operation first.");
        const auto emptyEntity=[](TyeEcsEntityV1 entity){return !entity.WorldIndex && !entity.WorldGeneration && !entity.Slot && !entity.Generation;};
        const bool memberEdit=input->Action>=ContentInstanceAction::RenameWorldMember &&
            input->Action<=ContentInstanceAction::DuplicateWorldMember;
        if(memberEdit){
            if(input->ComponentCount || *input->SourcePath || input->ExpectedHistoryRevision!=History.Revision() ||
                (input->Action!=ContentInstanceAction::ReparentWorldMember && !emptyEntity(input->Parent)) ||
                (input->Action==ContentInstanceAction::RenameWorldMember?(!*input->MemberName || !ValidContentText(input->MemberName,63)):bool(*input->MemberName)))
                return fail("content.member_intent_invalid","A member edit needs its current history, source revision and action-specific author values.");
            const auto instances=Runtime?Runtime->Instances():std::span<const Instance>{};
            const auto target=std::find_if(instances.begin(),instances.end(),[&](const auto& row){return row.Handle.Value==input->Instance;});
            if(target==instances.end() || target->Source->Revision!=input->ExpectedSourceRevision ||
                std::none_of(target->Members.begin(),target->Members.end(),[&](const auto& member){return std::memcmp(&member.Entity,&input->Entity,sizeof(input->Entity))==0;}))
                return fail("content.member_stale","The selected author member or its source changed before this action.");
            if(!target->WorldOwned)return fail("content.structure_linked","Edit the linked Scene source or dissolve its association before changing members.");
        }else if(!emptyEntity(input->Entity))return fail("content.instance_intent_invalid","This action does not accept a selected member.");
        if(input->Action==ContentInstanceAction::CreateWorldMember){
            if(input->Instance || input->ExpectedSourceRevision || *input->SourcePath || input->ExpectedHistoryRevision!=History.Revision() ||
                !*input->MemberName || !ValidContentText(input->MemberName,sizeof(input->MemberName)-1))return fail("content.member_intent_invalid","A World member needs its current history revision, valid name and original parent identity.");
            for(std::uint32_t i=0;i<input->ComponentCount;++i)if(!input->ComponentTypes[i] || std::find(input->ComponentTypes,input->ComponentTypes+i,input->ComponentTypes[i])!=input->ComponentTypes+i)
                return fail("content.member_intent_invalid","Initial component types must be nonzero and unique.");
        }else if(!memberEdit && (input->ComponentCount || *input->MemberName || !emptyEntity(input->Parent)))
            return fail("content.instance_intent_invalid","This action does not accept a member creation recipe.");
        if(input->Action==ContentInstanceAction::CreateWorldMember || memberEdit){}
        else if(input->Action==ContentInstanceAction::LoadScene){
            if(input->Instance || input->ExpectedSourceRevision || input->ExpectedHistoryRevision || !*input->SourcePath)return fail("content.instance_intent_invalid","Choose a project-relative Scene source path for the new instance.");
        }else if(input->Action==ContentInstanceAction::SaveWorldScene){
            if(input->Instance || input->ExpectedSourceRevision || input->ExpectedHistoryRevision!=History.Revision() ||
                !*input->SourcePath)return fail("content.scene_export_intent","Choose a new .scene path for the current authored World.");
        }else if(input->Action==ContentInstanceAction::UnloadScene){
            if(input->ExpectedHistoryRevision)return fail("content.instance_intent_invalid","Unload requires only its selected source revision.");
            if(!Runtime || *input->SourcePath)return fail("content.instance_intent_invalid","Unload requires an existing linked Scene instance.");
            const auto instances=Runtime->Instances();const auto target=std::find_if(instances.begin(),instances.end(),[&](const auto& row){return row.Handle.Value==input->Instance;});
            if(target==instances.end() || target->WorldOwned || target->Source->Revision!=input->ExpectedSourceRevision)return fail("content.instance_stale","The selected linked Scene instance changed before unload.");
        }else {
            if(input->Instance || input->ExpectedSourceRevision || *input->SourcePath || input->ExpectedHistoryRevision!=History.Revision())return fail("content.history_stale","The author history changed after this action was shown.");
            if(input->Action!=ContentInstanceAction::ClearHistory && !History.Next(input->Action==ContentInstanceAction::Redo))return fail("content.history_empty","There is no matching author edit to replay.");
        }
        const auto serial=TakeIdentity(NextInstanceRequest);if(!serial)return fail("content.instance_request_exhausted","Content instance operation identity is exhausted.");
        PendingInstance=*input;LastInstance={};LastInstance.Request=serial;LastInstance.Instance=input->Instance;
        LastInstance.Controller=ControllerInstance;LastInstance.Owner=Producer;LastInstance.State=ContentInstanceOperationState::Queued;*output=LastInstance;
        if(error)*error={};return 1;
    }
    std::uint32_t AcknowledgeInstance(const ContentInstanceReceipt* expected,abi::ModuleError* error)noexcept{
        if(!expected || !expected->Request || expected->Controller!=ControllerInstance || expected->Owner!=Producer ||
            expected->Request!=LastInstance.Request || PendingInstance || (LastInstance.State!=ContentInstanceOperationState::Completed && LastInstance.State!=ContentInstanceOperationState::Rejected)){
            abi::SetModuleError(error,"content.instance_receipt_stale","Only the exact completed original content operation can be acknowledged.");return 0;
        }
        LastInstance={};if(error)*error={};return 1;
    }
    Result<void> ProcessInstance(const BorrowedOwners& owners,WorldContentBinding& binding,project::AuthoringAccess access,
        const ContentPublishApi* publisher=nullptr,WorldHandle world={},std::span<const ContentTypeContract> catalog={}){
        if(!PendingInstance || SourceTicket.IsValid())return Result<void>::Success();
        const auto intent=*PendingInstance;PendingInstance.reset();
        const auto execute=[&]()->Result<InstanceHandle>{
            if(!CanAuthorStructure || intent.Controller!=ControllerInstance || intent.ControllerOwner!=Producer)return Result<InstanceHandle>::Failure("content.author_mode_running","The original edit mode or content controller changed before adoption.");
            if (intent.Action == ContentInstanceAction::SaveWorldScene) {
                if (intent.ExpectedHistoryRevision != History.Revision())
                    return Result<InstanceHandle>::Failure("content.history_stale", "The World changed before the Scene could be saved.");
                auto saved = SaveWorldScene(binding, access, intent.SourcePath, catalog);
                if (!saved) return Result<InstanceHandle>::Failure(saved.GetError());
                return Result<InstanceHandle>::Success({});
            }
            if(intent.Action>=ContentInstanceAction::RenameWorldMember){
                if(intent.ExpectedHistoryRevision!=History.Revision())return Result<InstanceHandle>::Failure("content.history_stale","The World author history changed before the member edit.");
                const auto instances=Runtime?Runtime->Instances():std::span<const Instance>{};
                const auto instance=std::find_if(instances.begin(),instances.end(),[&](const auto& row){return row.Handle.Value==intent.Instance;});
                if(instance==instances.end() || instance->Source->Revision!=intent.ExpectedSourceRevision)return Result<InstanceHandle>::Failure("content.member_stale","The selected member's source changed before adoption.");
                const auto member=std::find_if(instance->Members.begin(),instance->Members.end(),[&](const auto& value){return std::memcmp(&value.Entity,&intent.Entity,sizeof(intent.Entity))==0;});
                if(member==instance->Members.end())return Result<InstanceHandle>::Failure("content.member_stale","The selected member generation is no longer live.");
                const auto handle=instance->Handle;
                if(intent.Action==ContentInstanceAction::DuplicateWorldMember){
                    auto copied=DuplicateWorldMember(owners,binding,access,handle,member->Local);if(!copied)return Result<InstanceHandle>::Failure(copied.GetError());
                    LastInstance.CreatedEntity=copied.Value().Entity;return Result<InstanceHandle>::Success(handle);
                }
                auto edited=EditWorldMember(owners,binding,access,handle,member->Local,intent.Action,intent.MemberName,intent.Parent);
                return edited?Result<InstanceHandle>::Success(handle):Result<InstanceHandle>::Failure(edited.GetError());
            }
            if(intent.Action==ContentInstanceAction::CreateWorldMember){
                if(intent.ExpectedHistoryRevision!=History.Revision())return Result<InstanceHandle>::Failure("content.history_stale","The World author history changed before member creation.");
                std::vector<ContentRecord> records;records.reserve(intent.ComponentCount);
                for(std::uint32_t i=0;i<intent.ComponentCount;++i){const auto type=std::find_if(catalog.begin(),catalog.end(),[&](const auto& entry){return entry.Type==intent.ComponentTypes[i];});
                    if(type==catalog.end() || !type->CreateRecord)return Result<InstanceHandle>::Failure("content.component_default_missing","An initial component has no installed author default recipe.");
                    auto record=type->CreateRecord();if(!record)return Result<InstanceHandle>::Failure(record.GetError());
                    if(record.Value().Type!=type->Type)return Result<InstanceHandle>::Failure("content.component_default_invalid","The component owner returned another type's default record.");
                    records.push_back(std::move(record).Value());}
                auto member=CreateWorldMember(owners,binding,access,intent.MemberName,intent.Parent,records);if(!member)return Result<InstanceHandle>::Failure(member.GetError());
                LastInstance.CreatedEntity=member.Value().Entity;
                for(const auto& instance:Runtime->Instances())if(FindMember(instance.Members,member.Value().Local) &&
                    std::memcmp(&FindMember(instance.Members,member.Value().Local)->Entity,&member.Value().Entity,sizeof(member.Value().Entity))==0)return Result<InstanceHandle>::Success(instance.Handle);
                std::terminate();
            }
            if(intent.Action==ContentInstanceAction::Undo || intent.Action==ContentInstanceAction::Redo){
                const bool redo=intent.Action==ContentInstanceAction::Redo;const auto* edit=History.Next(redo);
                if(edit && edit->PublishesSource){
                    auto next=History.PrepareReplay(redo,intent.ExpectedHistoryRevision);if(!next)return Result<InstanceHandle>::Failure(next.GetError());
                    const auto& before=redo?edit->Before:edit->After;const auto& target=redo?edit->After:edit->Before;
                    if(!before || !target)return Result<InstanceHandle>::Failure("content.history_state_invalid","A source history edit needs complete before and after states.");
                    auto handle=FindHistoryDomain(edit->Route,*before);if(!handle)return handle;
                    const auto* instance=Runtime->Find(handle.Value());
                    if(!instance || !SameDomain(DomainState(*instance,WorldMappings),*before))return Result<InstanceHandle>::Failure("content.history_conflict","The associated source, component or local override changed after this edit.");
                    auto submitted=SubmitSourceHistory(publisher,world,handle.Value(),*target,edit->Focus,std::move(next).Value(),true);
                    return submitted?handle:Result<InstanceHandle>::Failure(submitted.GetError());
                }
                return ReplayHistory(owners,binding,access,redo,intent.ExpectedHistoryRevision);
            }
            if(intent.Action==ContentInstanceAction::ClearHistory){auto next=History.PrepareClear(intent.ExpectedHistoryRevision);if(!next)return Result<InstanceHandle>::Failure(next.GetError());History=std::move(next).Value();return Result<InstanceHandle>::Success({});}
            if(intent.Action==ContentInstanceAction::LoadScene){
                auto metadata=ObservedFile::Read(access,std::string(intent.SourcePath)+".tyemeta");
                if(!metadata)return Result<InstanceHandle>::Failure(metadata.GetError());
                if(!metadata.Value().Exists)return Result<InstanceHandle>::Failure("content.metadata_missing","The selected Scene has no persistent asset identity.");
                auto id=project::DecodeProjectAssetMetadata(metadata.Value().Bytes);if(!id)return Result<InstanceHandle>::Failure(id.GetError());
                auto closed=metadata.Value().Close();if(!closed)return Result<InstanceHandle>::Failure(closed.GetError());
                auto source=ReadContentSource(access,{{id.Value().High,id.Value().Low},{}});if(!source)return Result<InstanceHandle>::Failure(source.GetError());
                closed=source.Value().File.Close();if(!closed)return Result<InstanceHandle>::Failure(closed.GetError());
                if(publisher && publisher->PublishInstance && world.IsValid()){
                    auto original=ObservedFile::Read(access,binding.Path);if(!original)return Result<InstanceHandle>::Failure(original.GetError());
                    ContentInstancePublishRequest request;request.Producer=Producer;request.World=world;request.Intent=intent;request.Intent.ExpectedHistoryRevision=History.Revision();request.Asset=id.Value();
                    request.WorldObservation=original.Value().Observation();request.WorldText=original.Value().Bytes.data();request.WorldBytes=original.Value().Bytes.size();abi::ModuleError error{};ContentPublishTicket ticket;
                    if(!publisher->PublishInstance(publisher->Context,&request,&ticket,&error))return Result<InstanceHandle>::Failure(FileError(error,"The original instance dependency publication was rejected."));
                    InstanceWorldObservation.emplace(std::move(original).Value());SourceTicket=ticket;PublicationIsHistoryReplay=true;LastPublication={};return Result<InstanceHandle>::Success({});
                }
                return LoadScene(owners,binding,source.Value().Source,access);
            }
            if(!Runtime)return Result<InstanceHandle>::Failure("content.instance_stale","The original content runtime is unavailable.");
            const auto instances=Runtime->Instances();const auto found=std::find_if(instances.begin(),instances.end(),[&](const auto& row){return row.Handle.Value==intent.Instance;});
            if(found==instances.end() || found->Source->Revision!=intent.ExpectedSourceRevision)return Result<InstanceHandle>::Failure("content.instance_stale","The selected Scene changed before unload.");
            const auto handle=found->Handle;auto unloaded=UnloadScene(owners,binding,handle,access);
            return unloaded?Result<InstanceHandle>::Success(handle):Result<InstanceHandle>::Failure(unloaded.GetError());
        };
        const auto reject=[&](const Error& error){LastInstance.State=ContentInstanceOperationState::Rejected;
            LastInstance.Error={};const auto code=error.Code(),message=error.Message();
            std::memcpy(LastInstance.Error.Code,code.data(),std::min(code.size(),sizeof(LastInstance.Error.Code)-1));
            std::memcpy(LastInstance.Error.Message,message.data(),std::min(message.size(),sizeof(LastInstance.Error.Message)-1));};
        try{auto result=execute();if(!result)reject(result.GetError());else if(!SourceTicket.IsValid()){LastInstance.State=ContentInstanceOperationState::Completed;LastInstance.Instance=result.Value().Value;LastInstance.Error={};}}
        catch(const std::exception& error){reject({"content.instance_operation_failed",error.what()});}
        return Result<void>::Success();
    }
    Result<InstanceHandle> LoadScene(const BorrowedOwners& owners,WorldContentBinding& binding,
        std::shared_ptr<const ContentSource> source,project::AuthoringAccess access){
        using Output=Result<InstanceHandle>;
        if(!Seeded || !Runtime || SourceTicket.IsValid())return Output::Failure("content.authoring_pending","Wait for the original World author operation to finish before loading another Scene.");
        if(!source || (source->Document.Kind!=Scene && source->Document.Kind!=Prefab))return Output::Failure("content.source_required","This operation requires a complete Scene or Prefab source.");
        auto dependencies=ValidateAssetReferences(access,source->Document);if(!dependencies)return Output::Failure(dependencies.GetError());
        auto copied=CopyWorldAuthorValues(binding);if(!copied)return Output::Failure(copied.GetError());
        project::abi::ProjectAssetId proposed;abi::ModuleError error{};
        if(!access.Assets.Generate || !access.Assets.Generate(access.Assets.Context,access.Session,&proposed,&error))
            return Output::Failure(FileError(error,"Could not propose a persistent content instance identity."));
        const AuthoredId id{proposed.High,proposed.Low};
        auto routes=LinkedRoutes;
        if(!id.IsValid() || !routes.emplace(IdKey(id),InstanceHandle{}).second)return Output::Failure("content.instance_identity_conflict","The proposed instance identity is already used by this World.");
        auto next=binding.Document;next.Instances.push_back({id,source->Asset,{}});
        auto prepared=Runtime->PrepareLoad(owners,{std::move(source),{},false});if(!prepared)return Output::Failure(prepared.GetError());
        const auto handle=prepared.Value().Handle;routes.find(IdKey(id))->second=handle;
        const auto after=std::find_if(prepared.Value().Change->AfterInstances().begin(),prepared.Value().Change->AfterInstances().end(),[=](const auto& value){return value.Handle==handle;});
        auto history=History.PreparePush({id,{},DomainState(*after,WorldMappings),"装载 Scene",0});if(!history)return Output::Failure(history.GetError());
        auto saved=CommitAuthorCandidate(binding,std::move(access),*prepared.Value().Change,std::move(next),std::move(routes),WorldMappings,std::move(history).Value(),true);
        return saved?Output::Success(handle):Output::Failure(saved.GetError());
    }
    struct PreparedInstanceLoad final {
        std::unique_ptr<SceneRuntime::PreparedUpdate> Change;
        InstanceHandle Handle;
        decltype(LinkedRoutes) Routes;
        ContentEditHistory History;
        std::string WorldText;
    };
    Result<PreparedInstanceLoad> PrepareInstanceLoad(const BorrowedOwners& owners,WorldContentBinding& binding,
        std::shared_ptr<const ContentSource> source,project::AuthoringAccess access){
        using Output=Result<PreparedInstanceLoad>;
        if(!Seeded || !Runtime || !source || (source->Document.Kind!=Scene && source->Document.Kind!=Prefab))return Output::Failure("content.instance_source_invalid","Instance preparation requires a settled World and complete Scene or Prefab source.");
        auto dependencies=ValidateAssetReferences(access,source->Document);if(!dependencies)return Output::Failure(dependencies.GetError());
        auto copied=CopyWorldAuthorValues(binding);if(!copied)return Output::Failure(copied.GetError());
        project::abi::ProjectAssetId proposed;abi::ModuleError error{};
        if(!access.Assets.Generate(access.Assets.Context,access.Session,&proposed,&error))return Output::Failure(FileError(error,"Could not propose a persistent instance identity."));
        const AuthoredId id{proposed.High,proposed.Low};auto routes=LinkedRoutes;
        if(!id.IsValid() || !routes.emplace(IdKey(id),InstanceHandle{}).second)return Output::Failure("content.instance_identity_conflict","The proposed persistent instance identity is already in use.");
        auto next=binding.Document;next.Instances.push_back({id,source->Asset,{}});
        auto prepared=Runtime->PrepareLoad(owners,{std::move(source),{},false});if(!prepared)return Output::Failure(prepared.GetError());
        const auto handle=prepared.Value().Handle;routes.find(IdKey(id))->second=handle;
        const auto after=std::find_if(prepared.Value().Change->AfterInstances().begin(),prepared.Value().Change->AfterInstances().end(),[=](const auto& value){return value.Handle==handle;});
        auto history=History.PreparePush({id,{},DomainState(*after,WorldMappings),"装载 Scene",0});if(!history)return Output::Failure(history.GetError());
        auto authored=MakeWorldAuthorValues(next,prepared.Value().Change->AfterInstances(),routes,WorldMappings);if(!authored)return Output::Failure(authored.GetError());
        if(!binding.Definition)return Output::Failure("content.world_unbound","The original World definition is required for instance preparation.");
        auto text=EncodeWorldContent(*binding.Definition,authored.Value());if(!text)return Output::Failure(text.GetError());
        return Output::Success({std::move(prepared.Value().Change),handle,std::move(routes),std::move(history).Value(),std::move(text).Value()});
    }
    Result<void> UnloadScene(const BorrowedOwners& owners,WorldContentBinding& binding,
        InstanceHandle handle,project::AuthoringAccess access){
        if(!Seeded || !Runtime || SourceTicket.IsValid())return Result<void>::Failure("content.authoring_pending","Wait for the original World author operation to finish before unloading a Scene.");
        const auto* instance=Runtime->Find(handle);
        if(!instance || instance->WorldOwned)return Result<void>::Failure("content.instance_stale","Only a live linked Scene instance can be unloaded.");
        auto copied=CopyWorldAuthorValues(binding);if(!copied)return copied;
        auto routes=LinkedRoutes;const auto route=std::find_if(routes.begin(),routes.end(),[=](const auto& entry){return entry.second==handle;});
        if(route==routes.end())return Result<void>::Failure("content.instance_route_missing","The selected instance has no persistent World route.");
        const auto id=route->first;routes.erase(route);auto next=binding.Document;
        std::erase_if(next.Instances,[=](const auto& entry){return IdKey(entry.Id)==id;});
        auto prepared=Runtime->PrepareUnload(owners,handle);if(!prepared)return Result<void>::Failure(prepared.GetError());
        auto history=History.PreparePush({{id.first,id.second},DomainState(*instance,WorldMappings),{},"卸载 Scene",0});if(!history)return Result<void>::Failure(history.GetError());
        return CommitAuthorCandidate(binding,std::move(access),*prepared.Value(),std::move(next),std::move(routes),WorldMappings,std::move(history).Value(),true);
    }
    using RouteMap=decltype(LinkedRoutes);
    using MappingMap=decltype(WorldMappings);
    static Result<WorldContentDocument> MakeWorldAuthorValues(const WorldContentDocument& base,std::span<const Instance> instances,
        const RouteMap& routes,const MappingMap& mappings){
        auto authored=base;
        ContentDocument loose;
        for(const auto& instance:instances)if(instance.WorldOwned){
            auto document=EffectiveContent(instance.Source->Document,instance.Overrides);if(!document)return Result<WorldContentDocument>::Failure(document.GetError());
            const auto mapping=mappings.find(instance.Handle.Value);
            if(mapping!=mappings.end()){auto remapped=RemapContent(document.Value(),mapping->second);if(!remapped)return Result<WorldContentDocument>::Failure(remapped.GetError());document=std::move(remapped);}
            for(auto& entity:document.Value().Entities)loose.Entities.push_back(std::move(entity));
        }
        if(routes.size()!=authored.Instances.size())return Result<WorldContentDocument>::Failure("content.instance_routes_invalid","World content routes no longer match their instance owners.");
        for(auto& route:authored.Instances){const auto found=routes.find(IdKey(route.Id));
            const auto instance=found==routes.end()?instances.end():std::find_if(instances.begin(),instances.end(),[&](const auto& value){return value.Handle==found->second;});
            if(instance==instances.end() || instance->WorldOwned)return Result<WorldContentDocument>::Failure("content.instance_route_missing","A persistent linked instance route is unavailable.");
            route.Asset=instance->Source->Asset;route.Overrides=instance->Overrides;
        }
        auto valid=ValidateContent(loose);if(!valid)return Result<WorldContentDocument>::Failure(valid.GetError());CanonicalizeContent(loose);authored.Loose=std::move(loose);
        return Result<WorldContentDocument>::Success(std::move(authored));
    }
    Result<void> CopyWorldAuthorValues(WorldContentBinding& binding)const{
        auto authored=MakeWorldAuthorValues(binding.Document,Runtime?Runtime->Instances():std::span<const Instance>{},LinkedRoutes,WorldMappings);
        if(!authored)return Result<void>::Failure(authored.GetError());binding.Document=std::move(authored).Value();return Result<void>::Success();
    }
    Result<AssetReference> SaveWorldScene(const WorldContentBinding& binding, project::AuthoringAccess access,
        std::string path, std::span<const ContentTypeContract> catalog) const {
        if (!Runtime || RuntimeInstance || EditPlayBaseline || Dirty || RebindRequested || RestorePending)
            return Result<AssetReference>::Failure("content.scene_export_pending", "Wait for the author World to finish adopting or saving content.");
        const auto instances = Runtime->Instances();
        auto authored = MakeWorldAuthorValues(binding.Document, instances, LinkedRoutes, WorldMappings);
        if (!authored) return Result<AssetReference>::Failure(authored.GetError());
        auto scene = MakeWorldScene(authored.Value(), [&](const WorldContentInstance& route) -> Result<DocumentKind> {
            const auto linked = LinkedRoutes.find(IdKey(route.Id));
            const auto* instance = linked == LinkedRoutes.end() ? nullptr : Runtime->Find(linked->second);
            if (!instance || !instance->Source)
                return Result<DocumentKind>::Failure("content.instance_route_missing", "An original linked content instance is unavailable.");
            return Result<DocumentKind>::Success(instance->Source->Document.Kind);
        });
        if (!scene) return Result<AssetReference>::Failure(scene.GetError());
        return CreateContentFile(std::move(access), std::move(path), scene.Value(), catalog, ConsumerPorts);
    }
    Result<void> RetryPendingWorldSave(WorldContentBinding& binding,project::AuthoringAccess access){
        if(!Dirty){WorldSaveError.reset();return Result<void>::Success();}
        try {
        auto saved=CopyWorldAuthorValues(binding);
        if(saved)saved=binding.SaveWorld(std::move(access));
        if(!saved){WorldSaveError=saved.GetError();return saved;}
        Dirty=false;WorldSaveError.reset();
        if(!SourceTicket.IsValid() && PublicationHistory && LastPublication.Phase==ContentPublishPhase::Completed)FinishPublicationHistory();
        return Result<void>::Success();
        }catch(const std::bad_alloc&){WorldSaveError=Error{"content.world_save_allocation_failed","World override save could not prepare its complete candidate; current values and retry responsibility are retained."};}
        catch(const std::exception& error){WorldSaveError=Error{"content.world_save_retry_failed",error.what()};}
        catch(...){WorldSaveError=Error{"content.world_save_retry_failed","World override save failed; current values remain unsaved."};}
        return Result<void>::Failure(*WorldSaveError);
    }
    void FinishPublicationHistory()noexcept{
        if(LastPublication.Phase==ContentPublishPhase::Completed && PublicationHistory)History=std::move(*PublicationHistory);
        if(PublicationIsHistoryReplay){
            LastInstance.State=LastPublication.Phase==ContentPublishPhase::Completed?ContentInstanceOperationState::Completed:ContentInstanceOperationState::Rejected;
            LastInstance.Error=LastPublication.Error;
            if(LastPublication.Phase==ContentPublishPhase::Cancelled)abi::SetModuleError(&LastInstance.Error,"content.history_cancelled","The source history operation was cancelled before publication.");
        }
        PublicationHistory.reset();PublicationIsHistoryReplay=false;
    }
    ContentDomainState DomainState(const Instance& instance,const MappingMap& mappings)const{
        ContentDomainState state{instance.Source,instance.Overrides,instance.WorldOwned,{}};
        if(const auto found=mappings.find(instance.Handle.Value);found!=mappings.end())state.AuthorIds=found->second;
        return state;
    }
    AuthoredId DomainRoute(InstanceHandle handle)const noexcept{
        for(const auto& [id,value]:LinkedRoutes)if(value==handle)return {id.first,id.second};return {};
    }
    Result<void> CommitAuthorCandidate(WorldContentBinding& binding,project::AuthoringAccess access,
        SceneRuntime::PreparedUpdate& candidate,WorldContentDocument base,RouteMap routes,MappingMap mappings,ContentEditHistory history,bool rebind,
        const ContentAssetFiles* files=nullptr,bool restoreFiles=false){
        if(EditPlayBaseline)return Result<void>::Failure("content.play_session_active","Stop the original play session before committing author content changes.");
        auto authored=MakeWorldAuthorValues(base,candidate.AfterInstances(),routes,mappings);if(!authored)return Result<void>::Failure(authored.GetError());
        auto previous=std::move(authored).Value();std::swap(binding.Document,previous);
        struct Restore {WorldContentDocument& Current;WorldContentDocument& Before;bool Active=true;~Restore(){if(Active)std::swap(Current,Before);}} guard{binding.Document,previous};
        std::optional<PreparedAssetFiles> fileCandidate;
        if(files){auto prepared=PrepareAssetFileReplay(access,*files,restoreFiles);if(!prepared)return Result<void>::Failure(prepared.GetError());fileCandidate.emplace(std::move(prepared).Value());}
        auto saved=binding.SaveWorld(std::move(access),fileCandidate?std::span<const project::abi::AuthorFileChange>(fileCandidate->Changes):std::span<const project::abi::AuthorFileChange>{});if(!saved)return saved;
        guard.Active=false;candidate.Adopt();candidate.Finish();LinkedRoutes.swap(routes);WorldMappings.swap(mappings);
        History=std::move(history);Dirty=false;WorldSaveError.reset();RebindRequested|=rebind;return Result<void>::Success();
    }
    Result<InstanceHandle> FindHistoryDomain(AuthoredId route,const ContentDomainState& expected)const{
        if(!Runtime)return Result<InstanceHandle>::Failure("content.history_instance_missing","The author history's content runtime is unavailable.");
        if(route.IsValid() && !expected.WorldOwned){const auto found=LinkedRoutes.find(IdKey(route));
            if(found==LinkedRoutes.end())return Result<InstanceHandle>::Failure("content.history_instance_missing","The author history's linked instance is no longer loaded.");
            return Result<InstanceHandle>::Success(found->second);
        }
        InstanceHandle handle;
        for(const auto& instance:Runtime->Instances())if(instance.WorldOwned && instance.Source->Asset==expected.Source->Asset){
            const auto state=DomainState(instance,WorldMappings);
            if(state.AuthorIds!=expected.AuthorIds || state.Source->Document.Entities.size()!=expected.Source->Document.Entities.size())continue;
            bool matches=true;for(const auto& entity:expected.Source->Document.Entities)matches&=FindEntity(state.Source->Document,entity.Id)!=nullptr;
            if(!matches)continue;
            if(handle.Value)return Result<InstanceHandle>::Failure("content.history_instance_ambiguous","More than one World-owned domain matches this author history entry.");handle=instance.Handle;
        }
        if(!handle.Value)return Result<InstanceHandle>::Failure("content.history_instance_missing","The author history's World-owned members changed.");
        return Result<InstanceHandle>::Success(handle);
    }
    static bool SameDomain(const ContentDomainState& a,const ContentDomainState& b){
        if(a.WorldOwned!=b.WorldOwned || a.AuthorIds!=b.AuthorIds || a.Source->Asset!=b.Source->Asset || a.Source->Revision!=b.Source->Revision)return false;
        auto ad=EffectiveContent(a.Source->Document,a.Overrides),bd=EffectiveContent(b.Source->Document,b.Overrides);
        return ad && bd && ad.Value()==bd.Value() && a.Overrides==b.Overrides;
    }
    Result<InstanceHandle> ReplayHistory(const BorrowedOwners& owners,WorldContentBinding& binding,project::AuthoringAccess access,bool redo,std::uint64_t expected){
        auto nextHistory=History.PrepareReplay(redo,expected);if(!nextHistory)return Result<InstanceHandle>::Failure(nextHistory.GetError());
        const auto& edit=*History.Next(redo);const auto& before=redo?edit.Before:edit.After;const auto& target=redo?edit.After:edit.Before;
        if(edit.PublishesSource)return Result<InstanceHandle>::Failure("content.history_requires_publisher","Shared source undo must use the original project publication transaction.");
        auto routes=LinkedRoutes;auto mappings=WorldMappings;auto next=binding.Document;InstanceHandle handle;
        if(before){auto found=FindHistoryDomain(edit.Route,*before);if(!found)return Result<InstanceHandle>::Failure(found.GetError());handle=found.Value();
            const auto* instance=Runtime->Find(handle);
            if(!instance || !SameDomain(DomainState(*instance,mappings),*before))return Result<InstanceHandle>::Failure("content.history_conflict","The content source, values or ownership changed after this author edit.");
        }else if(routes.contains(IdKey(edit.Route)))return Result<InstanceHandle>::Failure("content.history_conflict","The persistent instance identity is already loaded.");
        if(target && !target->WorldOwned && !(redo && edit.CreatedAsset && target->Source->Asset==edit.CreatedAsset->Asset)){auto source=ReadContentSource(access,target->Source->Asset);if(!source)return Result<InstanceHandle>::Failure(source.GetError());
            const bool current=source.Value().Source->Revision==target->Source->Revision;auto closed=source.Value().File.Close();if(!closed)return Result<InstanceHandle>::Failure(closed.GetError());
            if(!current)return Result<InstanceHandle>::Failure("content.history_source_changed","The source asset changed; resolve it before replaying this association edit.");
        }
        std::unique_ptr<SceneRuntime::PreparedUpdate> prepared;
        if(!target){auto removed=Runtime->PrepareUnload(owners,handle);if(!removed)return Result<InstanceHandle>::Failure(removed.GetError());prepared=std::move(removed).Value();}
        else if(handle.Value){auto changed=Runtime->PrepareReassociate(owners,handle,target->Source,target->Overrides,target->WorldOwned);if(!changed)return Result<InstanceHandle>::Failure(changed.GetError());prepared=std::move(changed).Value();}
        else {auto loaded=Runtime->PrepareLoad(owners,{target->Source,target->Overrides,target->WorldOwned});if(!loaded)return Result<InstanceHandle>::Failure(loaded.GetError());handle=loaded.Value().Handle;prepared=std::move(loaded.Value().Change);}
        if(edit.Route.IsValid()){routes.erase(IdKey(edit.Route));std::erase_if(next.Instances,[&](const auto& value){return value.Id==edit.Route;});}
        mappings.erase(handle.Value);
        if(target){if(target->WorldOwned){if(!target->AuthorIds.empty())mappings.emplace(handle.Value,target->AuthorIds);}
            else {routes.emplace(IdKey(edit.Route),handle);next.Instances.push_back({edit.Route,target->Source->Asset,target->Overrides});}}
        auto saved=CommitAuthorCandidate(binding,std::move(access),*prepared,std::move(next),std::move(routes),std::move(mappings),std::move(nextHistory).Value(),true,edit.CreatedAsset.get(),redo);
        return saved?Result<InstanceHandle>::Success(handle):Result<InstanceHandle>::Failure(saved.GetError());
    }
    Result<Member> CreateWorldMember(const BorrowedOwners& owners,WorldContentBinding& binding,project::AuthoringAccess access,
        std::string name,TyeEcsEntityV1 parent,std::span<const ContentRecord> records){
        using Output=Result<Member>;
        if(!Seeded || !Runtime || Dirty || SourceTicket.IsValid() || RestorePending)
            return Output::Failure("content.authoring_pending","Finish the original content adoption and World save before creating a member.");
        const Instance* domain=nullptr;AuthoredId parentId;
        if(parent.Slot || parent.Generation){
            for(const auto& instance:Runtime->Instances())for(const auto& member:instance.Members)
                if(std::memcmp(&member.Entity,&parent,sizeof(parent))==0){domain=&instance;parentId=member.Local;}
            if(!domain || !domain->WorldOwned)return Output::Failure("content.parent_domain","A new World member needs a World-owned parent; edit a linked Scene's source or dissolve it first.");
        }else for(const auto& instance:Runtime->Instances())if(instance.WorldOwned){domain=&instance;break;}
        project::abi::ProjectAssetId proposed;abi::ModuleError error{};
        if(!access.Assets.Generate || !access.Assets.Generate(access.Assets.Context,access.Session,&proposed,&error))
            return Output::Failure(FileError(error,"Could not propose an author member identity."));
        const AuthoredId id{proposed.High,proposed.Low};
        if(!id.IsValid())return Output::Failure("content.entity_identity_conflict","The proposed World member identity is invalid.");
        for(const auto& instance:Runtime->Instances())if(instance.WorldOwned){
            const auto mapping=WorldMappings.find(instance.Handle.Value);
            for(const auto& member:instance.Source->Document.Entities){
                auto authored=member.Id;
                if(mapping!=WorldMappings.end()){const auto found=mapping->second.find(IdKey(member.Id));if(found!=mapping->second.end())authored=found->second;}
                if(authored==id || (domain==&instance && member.Id==id))return Output::Failure("content.entity_identity_conflict","The proposed World member identity is already in use.");
            }
        }
        auto source=domain?std::make_shared<ContentSource>(*domain->Source):std::make_shared<ContentSource>();
        if(!domain){source->Asset={binding.WorldAsset,{}};source->Name="World";}
        source->Document.Entities.push_back({id,parentId,std::move(name),{records.begin(),records.end()}});
        CanonicalizeContent(source->Document);
        auto encoded=EncodeContentText(source->Document);if(!encoded)return Output::Failure(encoded.GetError());
        source->Revision=MakeTypeId(encoded.Value());if(!source->Revision)source->Revision=1;
        auto mappings=WorldMappings;std::optional<ContentDomainState> before;
        InstanceHandle handle;std::unique_ptr<SceneRuntime::PreparedUpdate> prepared;
        if(domain){
            handle=domain->Handle;before=DomainState(*domain,WorldMappings);
            if(const auto found=mappings.find(handle.Value);found!=mappings.end())found->second.emplace(IdKey(id),id);
            auto change=Runtime->PrepareReassociate(owners,handle,source,{},true);if(!change)return Output::Failure(change.GetError());prepared=std::move(change).Value();
        }else {
            auto load=Runtime->PrepareLoad(owners,{source,{},true});if(!load)return Output::Failure(load.GetError());
            handle=load.Value().Handle;prepared=std::move(load.Value().Change);
        }
        const auto after=std::find_if(prepared->AfterInstances().begin(),prepared->AfterInstances().end(),[=](const auto& instance){return instance.Handle==handle;});
        if(after==prepared->AfterInstances().end())return Output::Failure("content.member_candidate_missing","The original owner did not prepare its World member.");
        const auto* member=FindMember(after->Members,id);if(!member)return Output::Failure("content.member_candidate_missing","The prepared World member identity is unavailable.");
        const Member result=*member;
        auto history=History.PreparePush({{},std::move(before),DomainState(*after,mappings),"新建 World 实体",0});if(!history)return Output::Failure(history.GetError());
        auto saved=CommitAuthorCandidate(binding,std::move(access),*prepared,binding.Document,LinkedRoutes,std::move(mappings),std::move(history).Value(),true);
        return saved?Output::Success(result):Output::Failure(saved.GetError());
    }
    Result<Member> DuplicateWorldMember(const BorrowedOwners& owners,WorldContentBinding& binding,project::AuthoringAccess access,
        InstanceHandle handle,AuthoredId entity){
        using Output=Result<Member>;
        if(!Seeded || !Runtime || Dirty || SourceTicket.IsValid() || RestorePending)return Output::Failure("content.authoring_pending","Finish the original content adoption before duplicating members.");
        const auto* instance=Runtime->Find(handle);
        if(!instance || !instance->WorldOwned)return Output::Failure("content.structure_linked","Edit the linked Scene source or dissolve its association before duplicating members.");
        const auto* selected=FindEntity(instance->Source->Document,entity);if(!selected)return Output::Failure("content.entity_missing","The original member is no longer present.");
        std::set<std::pair<std::uint64_t,std::uint64_t>> subtree{IdKey(entity)},used;
        bool changed=true;while(changed){changed=false;for(const auto& value:instance->Source->Document.Entities)if(subtree.contains(IdKey(value.Parent)))changed|=subtree.insert(IdKey(value.Id)).second;}
        if(subtree.size()>MaxNodes-instance->Source->Document.Entities.size())return Output::Failure("content.entity_capacity","Duplicating this subtree exceeds the content entity capacity.");
        for(const auto& domain:Runtime->Instances())if(domain.WorldOwned)for(const auto& value:domain.Source->Document.Entities){
            used.insert(IdKey(value.Id));auto authored=value.Id;
            if(const auto found=WorldMappings.find(domain.Handle.Value);found!=WorldMappings.end())if(const auto id=found->second.find(IdKey(value.Id));id!=found->second.end())authored=id->second;
            used.insert(IdKey(authored));
        }
        std::map<std::pair<std::uint64_t,std::uint64_t>,AuthoredId> mapping;
        for(const auto& value:instance->Source->Document.Entities){
            if(!subtree.contains(IdKey(value.Id))){mapping.emplace(IdKey(value.Id),value.Id);continue;}
            project::abi::ProjectAssetId proposed;abi::ModuleError error{};
            if(!access.Assets.Generate || !access.Assets.Generate(access.Assets.Context,access.Session,&proposed,&error))return Output::Failure(FileError(error,"Could not generate a duplicated author identity."));
            AuthoredId id{proposed.High,proposed.Low};if(!id.IsValid() || !used.insert(IdKey(id)).second)return Output::Failure("content.entity_identity_conflict","The duplicated author identity is invalid or already in use.");
            mapping.emplace(IdKey(value.Id),id);
        }
        auto remapped=RemapContent(instance->Source->Document,mapping);if(!remapped)return Output::Failure(remapped.GetError());
        auto source=std::make_shared<ContentSource>(*instance->Source);auto mappings=WorldMappings;
        for(auto& value:remapped.Value().Entities)if(!FindEntity(instance->Source->Document,value.Id)){
            if(value.Id==mapping.at(IdKey(entity))){
                constexpr std::string_view suffix=" (Copy)";auto size=std::min(value.Name.size(),63-suffix.size());
                if(size<value.Name.size())while(size && (static_cast<unsigned char>(value.Name[size])&0xc0u)==0x80u)--size;
                value.Name.resize(size);value.Name+=suffix;
            }
            if(auto found=mappings.find(handle.Value);found!=mappings.end())found->second.emplace(IdKey(value.Id),value.Id);
            source->Document.Entities.push_back(std::move(value));
        }
        for(const auto& exemption:remapped.Value().Exemptions)if(!FindEntity(instance->Source->Document,exemption.Entity))source->Document.Exemptions.push_back(exemption);
        CanonicalizeContent(source->Document);auto encoded=EncodeContentText(source->Document);if(!encoded)return Output::Failure(encoded.GetError());
        source->Revision=MakeTypeId(encoded.Value());if(!source->Revision)source->Revision=1;
        auto prepared=Runtime->PrepareReassociate(owners,handle,source,{},true);if(!prepared)return Output::Failure(prepared.GetError());
        const auto after=std::find_if(prepared.Value()->AfterInstances().begin(),prepared.Value()->AfterInstances().end(),[=](const auto& value){return value.Handle==handle;});
        const auto* member=after==prepared.Value()->AfterInstances().end()?nullptr:FindMember(after->Members,mapping.at(IdKey(entity)));
        if(!member)return Output::Failure("content.member_candidate_missing","The original owner did not prepare the duplicated member.");
        const auto result=*member;
        auto history=History.PreparePush({{},DomainState(*instance,WorldMappings),DomainState(*after,mappings),"复制 World 实体子树",0});if(!history)return Output::Failure(history.GetError());
        auto saved=CommitAuthorCandidate(binding,std::move(access),*prepared.Value(),binding.Document,LinkedRoutes,std::move(mappings),std::move(history).Value(),true);
        return saved?Output::Success(result):Output::Failure(saved.GetError());
    }
    Result<void> EditWorldMember(const BorrowedOwners& owners,WorldContentBinding& binding,project::AuthoringAccess access,
        InstanceHandle handle,AuthoredId entity,ContentInstanceAction action,std::string name={},TyeEcsEntityV1 parent={}){
        if(!Seeded || !Runtime || Dirty || SourceTicket.IsValid() || RestorePending)
            return Result<void>::Failure("content.authoring_pending","Finish the original content adoption and World save before editing a member.");
        const auto* instance=Runtime->Find(handle);
        if(!instance || !instance->WorldOwned)return Result<void>::Failure("content.structure_linked","Edit the linked Scene source or dissolve its association before changing members.");
        auto source=std::make_shared<ContentSource>(*instance->Source);
        auto member=std::find_if(source->Document.Entities.begin(),source->Document.Entities.end(),[=](const auto& value){return value.Id==entity;});
        if(member==source->Document.Entities.end())return Result<void>::Failure("content.entity_missing","The World author member is no longer present.");
        auto mappings=WorldMappings;std::string label;
        if(action==ContentInstanceAction::RenameWorldMember){
            if(name.empty() || !ValidContentText(name,63))return Result<void>::Failure("content.member_name_invalid","An author member name needs 1 to 63 valid UTF-8 bytes.");
            if(member->Name==name)return Result<void>::Success();
            member->Name=std::move(name);label="重命名 World 实体";
        }else if(action==ContentInstanceAction::ReparentWorldMember){
            AuthoredId parentId;
            if(parent.WorldIndex || parent.WorldGeneration || parent.Slot || parent.Generation){
                const auto found=std::find_if(instance->Members.begin(),instance->Members.end(),[&](const auto& value){return std::memcmp(&value.Entity,&parent,sizeof(parent))==0;});
                if(found==instance->Members.end())return Result<void>::Failure("content.parent_domain","The parent must be a live member of this same author domain.");
                parentId=found->Local;
            }
            if(member->Parent==parentId)return Result<void>::Success();
            member->Parent=parentId;label="修改 World 实体父级";
        }else if(action==ContentInstanceAction::DeleteWorldMember){
            std::set<std::pair<std::uint64_t,std::uint64_t>> removed{IdKey(entity)};bool changed=true;
            while(changed){changed=false;for(const auto& value:source->Document.Entities)if(removed.contains(IdKey(value.Parent)))changed|=removed.insert(IdKey(value.Id)).second;}
            std::erase_if(source->Document.Entities,[&](const auto& value){return removed.contains(IdKey(value.Id));});
            std::erase_if(source->Document.Exemptions,[&](const auto& value){return removed.contains(IdKey(value.Entity));});
            if(auto found=mappings.find(handle.Value);found!=mappings.end())for(const auto& id:removed)found->second.erase(id);
            label="删除 World 实体子树";
        }else return Result<void>::Failure("content.member_intent_invalid","This operation is not a member name, parent or subtree edit.");
        // Validation rejects cycles and references from surviving members into
        // the deleted subtree before any native state or file is published.
        CanonicalizeContent(source->Document);auto encoded=EncodeContentText(source->Document);if(!encoded)return Result<void>::Failure(encoded.GetError());
        source->Revision=MakeTypeId(encoded.Value());if(!source->Revision)source->Revision=1;
        const auto before=DomainState(*instance,WorldMappings);std::optional<ContentDomainState> after;
        if(!source->Document.Entities.empty()){
            after=ContentDomainState{source,{},true,{}};
            if(const auto found=mappings.find(handle.Value);found!=mappings.end())after->AuthorIds=found->second;
        }else mappings.erase(handle.Value);
        auto history=History.PreparePush({{},before,after,std::move(label),0});if(!history)return Result<void>::Failure(history.GetError());
        auto prepared=after?Runtime->PrepareReassociate(owners,handle,source,{},true):Runtime->PrepareUnload(owners,handle);if(!prepared)return Result<void>::Failure(prepared.GetError());
        return CommitAuthorCandidate(binding,std::move(access),*prepared.Value(),binding.Document,LinkedRoutes,std::move(mappings),std::move(history).Value(),true);
    }
    Result<void> EditWorldComponentMembership(const BorrowedOwners& owners,WorldContentBinding& binding,project::AuthoringAccess access,
        InstanceHandle handle,AuthoredId entity,TypeId type,bool add){
        const auto* instance=Runtime?Runtime->Find(handle):nullptr;
        if(!instance || !instance->WorldOwned)return Result<void>::Failure("content.structure_linked","Edit the linked source or dissolve its association before changing component membership.");
        const auto bindingType=std::find_if(owners.Types.begin(),owners.Types.end(),[=](const auto& entry){return entry.Contract.Type==type;});
        if(bindingType==owners.Types.end())return Result<void>::Failure("content.component_membership_unsupported","This operation needs its installed original author adapter.");
        auto source=std::make_shared<ContentSource>(*instance->Source);
        auto member=std::find_if(source->Document.Entities.begin(),source->Document.Entities.end(),[=](const auto& value){return value.Id==entity;});
        if(member==source->Document.Entities.end())return Result<void>::Failure("content.entity_missing","The World author member is no longer present.");
        const bool present=FindRecord(*member,type)!=nullptr;
        if(present==add)return Result<void>::Failure("content.component_membership_stale","The component membership changed after this operation was shown.");
        if(add){if(!bindingType->Contract.CreateRecord)return Result<void>::Failure("content.component_default_missing","The component owner has no author default recipe.");
            auto record=bindingType->Contract.CreateRecord();if(!record)return Result<void>::Failure(record.GetError());
            if(record.Value().Type!=type)return Result<void>::Failure("content.component_default_invalid","The component owner returned another type's default record.");
            member->Records.push_back(std::move(record).Value());
        }else std::erase_if(member->Records,[=](const auto& record){return record.Type==type;});
        CanonicalizeContent(source->Document);auto encoded=EncodeContentText(source->Document);if(!encoded)return Result<void>::Failure(encoded.GetError());
        source->Revision=MakeTypeId(encoded.Value());if(!source->Revision)source->Revision=1;
        const auto before=DomainState(*instance,WorldMappings);const ContentDomainState after{source,{},true,before.AuthorIds};
        auto history=History.PreparePush({{},before,after,add?"添加组件":"移除组件",0});if(!history)return Result<void>::Failure(history.GetError());
        auto prepared=Runtime->PrepareReassociate(owners,handle,source,{},true);if(!prepared)return Result<void>::Failure(prepared.GetError());
        return CommitAuthorCandidate(binding,std::move(access),*prepared.Value(),binding.Document,LinkedRoutes,WorldMappings,std::move(history).Value(),bindingType->Participant!=0);
    }
    Result<void> EditAuthorValue(const BorrowedOwners& owners,WorldContentBinding& binding,project::AuthoringAccess access,
        InstanceHandle handle,AuthoredId entity,ContentRecord value,std::string label="修改组件值"){
        const auto* instance=Runtime?Runtime->Find(handle):nullptr;
        if(!instance)return Result<void>::Failure("content.instance_stale","The edited author instance is no longer live.");
        auto source=instance->Source;auto overrides=instance->Overrides;
        if(instance->WorldOwned){auto changed=std::make_shared<ContentSource>(*source);bool found=false;
            for(auto& member:changed->Document.Entities)if(member.Id==entity)for(auto& record:member.Records)if(record.Type==value.Type){record=std::move(value);found=true;}
            if(!found)return Result<void>::Failure("content.component_missing","The edited World-owned component is no longer present.");
            auto encoded=EncodeContentText(changed->Document);if(!encoded)return Result<void>::Failure(encoded.GetError());changed->Revision=MakeTypeId(encoded.Value());if(!changed->Revision)changed->Revision=1;source=std::move(changed);
        }else {auto changed=EditLocalComponent(source->Document,overrides,entity,std::move(value));if(!changed)return Result<void>::Failure(changed.GetError());overrides=std::move(changed).Value();}
        const ContentDomainState after{source,overrides,instance->WorldOwned,DomainState(*instance,WorldMappings).AuthorIds};
        auto before=DomainState(*instance,WorldMappings);if(SameDomain(before,after))return Result<void>::Success();
        auto history=History.PreparePush({DomainRoute(handle),std::move(before),after,std::move(label),0});if(!history)return Result<void>::Failure(history.GetError());
        auto prepared=Runtime->PrepareReassociate(owners,handle,source,overrides,instance->WorldOwned);if(!prepared)return Result<void>::Failure(prepared.GetError());
        return CommitAuthorCandidate(binding,std::move(access),*prepared.Value(),binding.Document,LinkedRoutes,WorldMappings,std::move(history).Value(),false);
    }
    Result<void> ReassociateAuthor(const BorrowedOwners& owners,WorldContentBinding& binding,project::AuthoringAccess access,
        InstanceHandle handle,std::shared_ptr<const ContentSource> source,bool worldOwned,std::shared_ptr<const ContentAssetFiles> createdAsset={}){
        const auto* instance=Runtime?Runtime->Find(handle):nullptr;const auto route=DomainRoute(handle);
        if(!instance || instance->WorldOwned || !route.IsValid() || !source)return Result<void>::Failure("content.instance_stale","Association authoring requires an original live linked content instance.");
        auto next=binding.Document;auto routes=LinkedRoutes;auto mappings=WorldMappings;
        const auto persistent=std::find_if(next.Instances.begin(),next.Instances.end(),[&](const auto& entry){return entry.Id==route;});
        if(persistent==next.Instances.end())return Result<void>::Failure("content.instance_route_missing","The associated instance has no persistent World route.");
        if(worldOwned){AuthorMemberMapping mapping;for(const auto& member:instance->Members)mapping.emplace(IdKey(member.Local),AuthoredId{member.Reference.High,member.Reference.Low});
            mappings.insert_or_assign(handle.Value,std::move(mapping));routes.erase(IdKey(route));next.Instances.erase(persistent);
        }else {persistent->Asset=source->Asset;persistent->Overrides.clear();}
        auto prepared=Runtime->PrepareReassociate(owners,handle,std::move(source),{},worldOwned);if(!prepared)return Result<void>::Failure(prepared.GetError());
        const auto after=std::find_if(prepared.Value()->AfterInstances().begin(),prepared.Value()->AfterInstances().end(),[=](const auto& value){return value.Handle==handle;});
        ContentHistoryEdit edit{route,DomainState(*instance,WorldMappings),DomainState(*after,mappings),worldOwned?"解散内容关联":"另存内容资产",0};edit.CreatedAsset=createdAsset;
        auto history=History.PreparePush(std::move(edit));if(!history)return Result<void>::Failure(history.GetError());
        return CommitAuthorCandidate(binding,std::move(access),*prepared.Value(),std::move(next),std::move(routes),std::move(mappings),std::move(history).Value(),true,createdAsset.get(),true);
    }
    Result<void> SubmitSourceHistory(const ContentPublishApi* publisher,WorldHandle world,InstanceHandle handle,
        const ContentDomainState& target,ComponentExemption focus,ContentEditHistory history,bool replay){
        if(!publisher || publisher->StructSize<sizeof(*publisher) || publisher->InterfaceVersion!=ContentPublishApi::Version || publisher->InterfaceHash!=ContentPublishApi::ContractHash ||
            !publisher->Context || !publisher->Submit || !Producer.IsValid() || !world.IsValid() || SourceTicket.IsValid())
            return Result<void>::Failure("content.publish_context_missing","Shared source author history requires its original Host publication context.");
        const auto* instance=Runtime?Runtime->Find(handle):nullptr;const auto* member=instance?FindMember(instance->Members,focus.Entity):nullptr;
        if(!instance || instance->WorldOwned || target.WorldOwned || instance->Source->Asset!=target.Source->Asset || !member || !focus.Type)
            return Result<void>::Failure("content.history_state_invalid","The focused source edit no longer belongs to this linked content domain.");
        auto effective=EffectiveContent(target.Source->Document,target.Overrides);if(!effective)return Result<void>::Failure(effective.GetError());
        const auto* origin=FindSourceOrigin(*target.Source,focus.Entity);const auto sourceAsset=origin?origin->Source:target.Source->Asset;
        const auto* authored=FindSourceDocument(*target.Source,sourceAsset);const auto expected=ContentDependencyRevision(*instance->Source,sourceAsset.Asset);
        if(!authored || !expected)return Result<void>::Failure("content.source_origin_missing","The source history omitted its original focused input and revision.");
        auto encoded=EncodeContentText(*authored);if(!encoded)return Result<void>::Failure(encoded.GetError());
        ContentSourceLocalChange local;local.World=world;local.Controller=ControllerInstance;local.Instance=handle.Value;
        local.ExpectedRevision=instance->Source->Revision;local.EntityHigh=focus.Entity.High;local.EntityLow=focus.Entity.Low;local.ExpectedEntity=member->Entity;local.ComponentType=focus.Type;
        const auto override=std::find_if(target.Overrides.begin(),target.Overrides.end(),[&](const auto& value){return value.Entity==focus.Entity && value.Record.Type==focus.Type;});
        std::string record;
        if(override!=target.Overrides.end()){json::AppendJson(record,content_json::WriteRecord(override->Record));local.Record=record.data();local.Bytes=record.size();}
        else local.Action=ContentSourceLocalChange::Operation::ResetOverride;
        ContentPublishRequest request;request.Producer=Producer;request.OriginWorld=world;request.ExpectedRevision=expected;
        request.Candidate.AssetHigh=sourceAsset.Asset.High;request.Candidate.AssetLow=sourceAsset.Asset.Low;
        request.Candidate.Text=encoded.Value().data();request.Candidate.Bytes=encoded.Value().size();request.Candidate.Local=&local;
        abi::ModuleError error{};ContentPublishTicket ticket;
        if(!publisher->Submit(publisher->Context,&request,&ticket,&error))return Result<void>::Failure(FileError(error,"The shared source history request was rejected."));
        PublicationHistory=std::move(history);PublicationIsHistoryReplay=replay;SourceTicket=ticket;LastPublication={};
        if(replay)LastInstance.Instance=handle.Value;
        return Result<void>::Success();
    }
std::uint32_t Inspect(TyeEcsEntityV1 entity,std::uint64_t type,scene_content::EntityAssociation* output)const noexcept{
    if(!output || !Runtime)return 0;
    for(const auto& instance:Runtime->Instances())for(const auto& member:instance.Members)if(std::memcmp(&member.Entity,&entity,sizeof(entity))==0){
        scene_content::EntityAssociation association;association.Instance=instance.Handle.Value;association.SourceRevision=instance.Source->Revision;
        association.EntityHigh=member.Local.High;association.EntityLow=member.Local.Low;association.AssetHigh=instance.Source->Asset.Asset.High;association.AssetLow=instance.Source->Asset.Asset.Low;
        association.Linked=!instance.WorldOwned;association.Exempt=scene_document::IsExempt(instance.Source->Document,member.Local,type);
        association.Controller=ControllerInstance;
        association.ControllerOwner=Producer;
        association.Overridden=std::any_of(instance.Overrides.begin(),instance.Overrides.end(),[&](const auto& o){return o.Entity==member.Local && o.Record.Type==type;});
        *output=association;return 1;
    }
    return 0;
}
std::uint32_t Queue(const scene_content::ContentEditIntent* input)noexcept{
    if(!input || input->ValueBytes>256 || input->Value[input->ValueBytes] || !std::memchr(input->NewAssetPath,0,sizeof(input->NewAssetPath)) ||
        input->NumericCount>4 || input->Reserved || EditPlayBaseline || !CanAuthorStructure || Dirty || SourceTicket.IsValid() || !ControllerInstance || input->Controller!=ControllerInstance || input->ControllerOwner!=Producer || PendingInstance || Edits.size()>=128 ||
        static_cast<unsigned>(input->Action)>static_cast<unsigned>(scene_content::AssociationAction::SetComponentEnabled))return 0;
    if(!input->Type && (input->Action!=AssociationAction::Dissolve || input->Field || input->ValueBytes || input->NumericCount || *input->NewAssetPath))return 0;
    scene_content::EntityAssociation association;if(!Inspect(input->Entity,input->Type,&association) || association.SourceRevision!=input->ExpectedSourceRevision ||
        (!association.Linked && input->Action!=AssociationAction::EditLocal && input->Action!=AssociationAction::AddDefaultComponent && input->Action!=AssociationAction::RemoveComponent && input->Action!=AssociationAction::SetComponentEnabled) ||
        (association.Linked && (input->Action==AssociationAction::AddDefaultComponent || input->Action==AssociationAction::RemoveComponent || input->Action==AssociationAction::SetComponentEnabled)) ||
        (input->Action==AssociationAction::ResetLocal && !association.Overridden))return 0;
    try{Edits.push_back(*input);return 1;}catch(...){return 0;}
}

Result<void> Step(CommandRunContext& context,const BorrowedOwners& owners,WorldContentBinding& binding,
    std::span<const ContentTypeContract> catalog,WorldHandle world,bool canAuthorStructure=false){
    RuntimeInstance=binding.Project.RuntimeInstance();CanAuthorStructure=canAuthorStructure && !RuntimeInstance;
    const auto* publisher=static_cast<const ContentPublishApi*>(context.Resolve(StableTypeIdOf<ContentPublishApi>()));
    const bool publisherValid=publisher && publisher->StructSize>=sizeof(*publisher) && publisher->InterfaceVersion==ContentPublishApi::Version &&
        publisher->InterfaceHash==ContentPublishApi::ContractHash && publisher->Context && publisher->Submit && publisher->Poll && publisher->Release;
    if(SourceTicket.IsValid()){
        if(!publisherValid)return Result<void>::Failure("content.publish_context_missing","The original Host content publisher is unavailable.");
        abi::ModuleError error{};ContentPublishResult result;
        if(!publisher->Poll(publisher->Context,SourceTicket,&result,&error))return Result<void>::Failure(FileError(error,"Content source receipt is unavailable."));
        LastPublication=result;
        if(ContentPublishTerminal(result.Phase)){
            if(InstanceWorldObservation){auto closed=InstanceWorldObservation->Close();if(!closed)return closed;InstanceWorldObservation.reset();}
            if(!publisher->Release(publisher->Context,SourceTicket,&error))return Result<void>::Failure(FileError(error,"Content source ticket release is pending."));
            SourceTicket={};
            if(result.Phase!=ContentPublishPhase::Completed || !Dirty)FinishPublicationHistory();
            if(result.Phase==ContentPublishPhase::Failed)return Result<void>::Failure(FileError(result.Error,"Shared source publication failed; original instances were preserved."));
        }
    }
    if(ConsumerPorts!=binding.Ports)ConsumerPorts=binding.Ports;
    if(RestorePending){auto restored=Runtime->RebuildRestoredBindings(owners);if(!restored)return restored;RestorePending=false;}
    if(Dirty){auto saved=RetryPendingWorldSave(binding,binding.Project.Access());if(!saved){
        // Native source adoption has already completed. Keep its file retry
        // responsibility and copied error visible without blocking dependent
        // editor frames, and admit no additional author changes meanwhile.
        return Result<void>::Success();}}
    if(PendingInstance && !SourceTicket.IsValid())return ProcessInstance(owners,binding,binding.Project.Access(),publisherValid?publisher:nullptr,world,catalog);
    if(!Runtime)Runtime=std::make_unique<SceneRuntime>(world.Index,world.Generation);
    std::vector<std::shared_ptr<const scene_content::ContentSource>> sources;
    for(const auto& saved:PublishedSources)for(auto& source:binding.Sources)source.AdoptSavedSource(saved);
    PublishedSources.clear();
    for(auto& source:binding.Sources){auto candidate=source.Candidate(context);if(!candidate){
        if(source.NeedsRebind() && Seeded && CanAuthorStructure && !SourceTicket.IsValid()){RebindRequested=true;return Result<void>::Success();}
        return Result<void>::Failure(candidate.GetError());}sources.push_back(std::move(candidate).Value());}
    if(!Seeded){
        std::vector<scene_content::LoadInput> inputs;
        decltype(LinkedRoutes) routes;
        for(const auto& instance:binding.Document.Instances)if(!routes.emplace(IdKey(instance.Id),InstanceHandle{}).second)
            return Result<void>::Failure("content.instance_route_duplicate","World content contains duplicate persistent instance identities.");
        if(!binding.Document.Loose.Entities.empty()){
            auto loose=std::make_shared<scene_content::ContentSource>();loose->Asset={binding.WorldAsset,{}};loose->Revision=1;loose->Document=binding.Document.Loose;
            inputs.push_back({loose,{},true});
        }
        for(std::size_t i=0;i<binding.Document.Instances.size();++i)inputs.push_back({sources[binding.SourceIndices[i]],binding.Document.Instances[i].Overrides,false});
        auto loaded=Runtime->LoadMany(owners,inputs);if(!loaded)return Result<void>::Failure(loaded.GetError());
        const auto offset=binding.Document.Loose.Entities.empty()?0u:1u;
        for(std::size_t i=0;i<binding.Document.Instances.size();++i)routes.find(IdKey(binding.Document.Instances[i].Id))->second=loaded.Value()[offset+i];
        LinkedRoutes.swap(routes);Seeded=true;
    }else for(const auto& source:sources){
        const auto live=std::find_if(Runtime->Instances().begin(),Runtime->Instances().end(),[&](const auto& i){return i.Source->Asset==source->Asset;});
        if(live==Runtime->Instances().end() || live->Source->Revision==source->Revision)continue;
        if(!CanAuthorStructure)return Result<void>::Failure("content.author_mode_running","Pause or stop playback before adopting changed author content.");
        auto updated=Runtime->ReplaceSource(owners,source,live->Source->Revision);
        if(!updated)return Result<void>::Failure(updated.GetError());
    }
    while(!Edits.empty() && !SourceTicket.IsValid()){
        if(!CanAuthorStructure){Edits.clear();return Result<void>::Failure("content.author_mode_running","The editor left author mode before adopting its component edits.");}
        const auto intent=Edits.front();Edits.erase(Edits.begin());
        scene_content::EntityAssociation association;
        const auto inspected=Inspect(intent.Entity,intent.Type,&association);
        if(intent.Action==AssociationAction::ResetLocal)if(const auto* path=std::getenv("TYE_TEST_COMPONENT_FIELD_EDITS"))if(auto* trace=std::fopen(path,"a")){std::fprintf(trace,"association-reset inspected=%u source=%llu expected=%llu override=%u\n",inspected,static_cast<unsigned long long>(association.SourceRevision),static_cast<unsigned long long>(intent.ExpectedSourceRevision),association.Overridden);std::fclose(trace);}
        if(!inspected || association.SourceRevision!=intent.ExpectedSourceRevision)continue;
        const auto foundInstance=std::find_if(Runtime->Instances().begin(),Runtime->Instances().end(),[&](const auto& row){return row.Handle.Value==association.Instance;});
        if(foundInstance==Runtime->Instances().end())continue;
        const auto* instance=&*foundInstance;
        const auto handle=instance->Handle;const scene_document::AuthoredId entity{association.EntityHigh,association.EntityLow};
        if(intent.Action==AssociationAction::AddDefaultComponent || intent.Action==AssociationAction::RemoveComponent){
            auto changed=EditWorldComponentMembership(owners,binding,binding.Project.Access(),handle,entity,intent.Type,intent.Action==AssociationAction::AddDefaultComponent);
            if(!changed)return changed;continue;
        }
        auto effective=scene_document::EffectiveContent(instance->Source->Document,instance->Overrides);if(!effective)return Result<void>::Failure(effective.GetError());
        if(intent.Action==AssociationAction::Dissolve && !intent.Type){
            auto candidate=std::make_shared<ContentSource>();candidate->Asset={binding.WorldAsset,{}};candidate->Document=std::move(effective).Value();
            candidate->Document.Exemptions.clear();
            auto encoded=EncodeContentText(candidate->Document);if(!encoded)return Result<void>::Failure(encoded.GetError());
            candidate->Revision=MakeTypeId(encoded.Value());if(!candidate->Revision)candidate->Revision=1;
            auto transferred=ReassociateAuthor(owners,binding,binding.Project.Access(),handle,candidate,true);if(!transferred)return transferred;
            continue;
        }
        const auto* member=scene_document::FindEntity(effective.Value(),entity);const auto* record=member?scene_document::FindRecord(*member,intent.Type):nullptr;
        if(!record)continue;
        if(intent.Action==AssociationAction::SetComponentEnabled){
            if(record->Kind!=RecordKind::Script || intent.Field || intent.NumericCount || intent.ValueBytes!=1 || (intent.Value[0]!='0' && intent.Value[0]!='1'))
                return Result<void>::Failure("content.script_enable_invalid","A World-owned script enable edit requires a single boolean author value.");
            auto changed=*record;changed.Enabled=intent.Value[0]=='1';
            auto edited=EditAuthorValue(owners,binding,binding.Project.Access(),handle,entity,std::move(changed),"修改脚本启用状态");if(!edited)return edited;continue;
        }
        if(intent.Action==AssociationAction::ResetLocal){
            const auto* baseMember=FindEntity(instance->Source->Document,entity);const auto* base=baseMember?FindRecord(*baseMember,intent.Type):nullptr;
            if(!base)return Result<void>::Failure("content.component_missing","The inherited component is no longer present.");
            auto reset=EditAuthorValue(owners,binding,binding.Project.Access(),handle,entity,*base,"重置组件继承");
            if(const auto* path=std::getenv("TYE_TEST_COMPONENT_FIELD_EDITS"))if(auto* trace=std::fopen(path,"a")){std::fprintf(trace,"association-reset-result accepted=%u code=%s\n",unsigned(bool(reset)),reset?"":reset.GetError().Code().data());std::fclose(trace);}
            if(!reset)return reset;continue;
        }
        const auto contract=std::find_if(catalog.begin(),catalog.end(),[&](const auto& row){return row.Type==intent.Type;});
        if(contract==catalog.end())return Result<void>::Failure("content.edit_type_missing","The selected author type is unavailable.");
        const auto editable=[&](TypeId id){const auto field=std::find_if(contract->Fields.begin(),contract->Fields.end(),[&](const auto& row){return row.Id==id;});return field!=contract->Fields.end() && field->Editable;};
        const bool applyCurrent=intent.Action==AssociationAction::ApplyCurrentComponent;
        if(!applyCurrent && !intent.NumericCount && !editable(intent.Field))return Result<void>::Failure("content.field_readonly","The selected field is read-only or transient.");
        for(std::uint32_t i=0;i<intent.NumericCount;++i)if(!editable(intent.NumericFields[i]))return Result<void>::Failure("content.field_readonly","The selected field is read-only or transient.");
        scene_document::ContentRecord changed=*record;
        const auto field=std::find_if(changed.Fields.begin(),changed.Fields.end(),[&](const auto& row){return row.Id==intent.Field;});
        if(!applyCurrent && !intent.NumericCount && field==changed.Fields.end())continue;
        json::Json value(nullptr);std::string error;
        const std::string_view text(intent.Value,intent.ValueBytes);
        if(!applyCurrent && intent.NumericCount){
            bool valid=true;
            for(std::uint32_t i=0;i<intent.NumericCount;++i){const auto target=std::find_if(changed.Fields.begin(),changed.Fields.end(),[&](const auto& f){return f.Id==intent.NumericFields[i];});
                if(target==changed.Fields.end() || !std::holds_alternative<float>(target->Value) || !std::isfinite(intent.NumericValues[i])){valid=false;break;}target->Value=intent.NumericValues[i];}
            if(!valid)continue;
        }else if(!applyCurrent && scene_document::KindOf(field->Value)==scene_document::ValueKind::Text)field->Value=std::string(text);
        else if(!applyCurrent && (!json::Parser(text).Parse(value,error) || !scene_document::content_json::ReadValue(
            scene_document::content_json::ValueNames[static_cast<unsigned>(scene_document::KindOf(field->Value))],value,field->Value)))continue;
        if(intent.Action==scene_content::AssociationAction::EditLocal){
            auto edited=EditAuthorValue(owners,binding,binding.Project.Access(),handle,entity,std::move(changed));if(!edited)return edited;continue;
        }else if(intent.Action==scene_content::AssociationAction::ApplyToSource || intent.Action==scene_content::AssociationAction::ExemptAndEdit || applyCurrent){
            auto projected=EditOriginComponent(*instance->Source,entity,changed,intent.Action==scene_content::AssociationAction::ExemptAndEdit);
            if(!projected)return Result<void>::Failure(projected.GetError());auto candidate=std::move(projected).Value();
            auto valid=ValidateContentTypes(candidate->Document,catalog,binding.Ports);if(!valid)return valid;
            auto overrides=instance->Overrides;
            if(IsExempt(candidate->Document,entity,intent.Type)){auto edited=EditLocalComponent(candidate->Document,overrides,entity,changed);
                if(!edited)return Result<void>::Failure(edited.GetError());overrides=std::move(edited).Value();}
            ContentHistoryEdit edit{DomainRoute(handle),DomainState(*instance,WorldMappings),ContentDomainState{candidate,std::move(overrides),false,{}},
                intent.Action==AssociationAction::ExemptAndEdit?"组件豁免修改":"应用到全部实例",0};
            edit.PublishesSource=true;edit.Focus={entity,intent.Type};
            if(SameDomain(*edit.Before,*edit.After))continue;
            auto history=History.PreparePush(std::move(edit));if(!history)return Result<void>::Failure(history.GetError());
            const auto target=*history.Value().Next(false)->After;
            return SubmitSourceHistory(publisherValid?publisher:nullptr,world,handle,target,{entity,intent.Type},std::move(history).Value(),false);
        }else if(intent.Action==scene_content::AssociationAction::Dissolve || intent.Action==scene_content::AssociationAction::SaveAs){
            for(auto& e:effective.Value().Entities)if(e.Id==entity)for(auto& r:e.Records)if(r.Type==intent.Type)r=changed;
            auto candidate=std::make_shared<scene_content::ContentSource>();candidate->Document=effective.Value();
            const bool owned=intent.Action==AssociationAction::Dissolve;
            std::shared_ptr<const ContentAssetFiles> createdFiles;
            if(!owned){
                auto created=PrepareNewContentAsset(binding.Project.Access(),intent.NewAssetPath,candidate->Document,catalog,binding.Ports);
                if(!created)return Result<void>::Failure(created.GetError());createdFiles=std::move(created).Value();candidate->Asset=createdFiles->Asset;
                candidate->Name=std::filesystem::path(intent.NewAssetPath).stem().string();
            }else candidate->Asset={binding.WorldAsset,{}};
            auto encoded=EncodeContentText(candidate->Document);if(!encoded)return Result<void>::Failure(encoded.GetError());
            candidate->Revision=MakeTypeId(encoded.Value());if(!candidate->Revision)candidate->Revision=1;
            auto transferred=ReassociateAuthor(owners,binding,binding.Project.Access(),handle,candidate,owned,std::move(createdFiles));
            if(!transferred)return transferred;
            continue;
        }
        auto copied=CopyWorldAuthorValues(binding);if(!copied)return copied;
        auto saved=binding.SaveWorld();if(!saved)return Result<void>::Failure(saved.GetError());Dirty=false;
    }

    return Result<void>::Success();
}
};
} // namespace tye::scene_content
