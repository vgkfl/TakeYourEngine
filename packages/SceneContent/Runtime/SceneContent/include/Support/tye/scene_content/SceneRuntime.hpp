#pragma once
#include <SceneDocument/include/Support/tye/scene_document/ContentOverrides.hpp>
#include <SceneDocument/include/Support/tye/scene_document/ContentJson.hpp>
#include <SceneContent/include/Support/tye/scene_content/ContentSource.hpp>
#include <Ecs/include/Interface/tye/ecs/EcsControlApi.hpp>
#include <ModuleSdk/include/Support/tye/common/CheckedIdentity.hpp>
#include <memory>
#include <stdexcept>
#include <exception>
#include <optional>

namespace tye::scene_content {
using namespace scene_document;
struct InstanceHandle final {
    std::uint64_t Value=0;
    std::uint32_t WorldIndex=0,WorldGeneration=0;
    friend bool operator==(const InstanceHandle&,const InstanceHandle&)=default;
};
struct Member final {
    AuthoredId Local{};
    TyeEcsEntityV1 Entity{};
    TyeEcsEntityRefV1 Reference{};
};
inline const Member* FindMember(std::span<const Member> members,AuthoredId id) noexcept {
    const auto found=std::find_if(members.begin(),members.end(),[=](const auto& m){return m.Local==id;});
    return found==members.end()?nullptr:&*found;
}
struct Instance final {
    InstanceHandle Handle;
    std::shared_ptr<const ContentSource> Source;
    std::vector<ComponentOverride> Overrides;
    std::vector<Member> Members;
    bool WorldOwned=false;
};
struct PreparedRecord final {
    const ContentRecord* Record=nullptr;
    const Member* Target=nullptr;
    std::span<const Member> Members;
    std::uint32_t Participant=0; // Zero means the ECS owner.
};
struct RemovedRecord final {
    const ContentRecord* Record=nullptr;
    const Member* Target=nullptr;
    std::uint32_t Participant=0;
};
struct PreparedEcs final {
    const TyeEcsAuthoringApiV1* Api=nullptr;
    void* World=nullptr;
    TyeEcsAuthoringTokenV1 Token{};
};
// Same-image composition only, like other adapter-package Support helpers.
// Contexts are supplied from current Run borrows, never stored in SceneRuntime.
// Cross-module calls inside each participant use its original versioned API.
struct Participant final {
    void* Context=nullptr;
    Result<void> (*Prepare)(void*,const PreparedEcs&,std::span<const TyeEcsEntityV1>,std::span<const PreparedRecord>,std::span<const RemovedRecord>)=nullptr;
    bool (*Ready)(const void*) noexcept=nullptr;
    void (*Adopt)(void*) noexcept=nullptr;
    void (*Abort)(void*) noexcept=nullptr;
    void (*Finish)(void*) noexcept=nullptr;
};
using StageComponent=Result<void>(*)(void*,const PreparedEcs&,const PreparedRecord&);
using StageEntity=Result<void>(*)(void*,const PreparedEcs&,const ContentEntity&,const Member&);
using ValidateWorldContent=Result<void>(*)(void*,std::span<const ContentDocument* const>);
struct SourcePublication final {void* Context=nullptr;Result<void>(*Publish)(void*)=nullptr;};
struct TypeBinding final {
    ContentTypeContract Contract;
    std::uint32_t Participant=0;
    StageComponent Stage=nullptr;
    TyeEcsComponentContractV1 Native{};
    bool RebuildAfterRestore=false;
    bool StageAfterComponents=false;
};
struct BorrowedOwners final {
    const ecs::EcsControlApi* Ecs=nullptr;
    void* EcsWorld=nullptr;
    void* ComponentContext=nullptr;
    std::span<const TypeBinding> Types;
    std::span<const TypeId> AvailablePorts;
    std::span<const Participant> Participants;
    StageEntity EntityStage=nullptr;
    std::span<const TyeEcsEntityV1> RetireEntities{};
    ValidateWorldContent ValidateWorld=nullptr;
};
struct LoadInput final {std::shared_ptr<const ContentSource> Source;std::vector<ComponentOverride> Overrides;bool WorldOwned=false;};
struct SourceReplacement final {std::shared_ptr<const ContentSource> Source;std::uint64_t ExpectedRevision=0;};

class SceneRuntime final {
public:
    // A lexical author transaction. Its original owner borrows and participant
    // contexts must remain live until Abort or Finish; it never crosses a Run.
    class PreparedUpdate final {
        friend class SceneRuntime;
        SceneRuntime* Runtime;
        PreparedEcs Ecs;
        std::vector<Participant> Parts;
        std::vector<Instance> Next;
        std::size_t Prepared=0;
        bool Active=false,Adopted=false,Finished=false,OwnsClaim=false;
        PreparedUpdate(SceneRuntime* runtime,std::span<const Participant> parts):Runtime(runtime),Parts(parts.begin(),parts.end()){}
    public:
        PreparedUpdate(const PreparedUpdate&)=delete;
        PreparedUpdate& operator=(const PreparedUpdate&)=delete;
        std::span<const Instance> AfterInstances()const noexcept{return Next;}
        ~PreparedUpdate(){if(Adopted)Finish();else Abort();}
        bool Ready()const noexcept{
            if(Finished || Adopted)return false;
            if(!Active)return true;
            if(Ecs.Api->Ready(Ecs.World,Ecs.Token)!=TYE_ECS_OK_V1)return false;
            for(const auto& part:Parts)if(!part.Ready(part.Context))return false;
            return true;
        }
        void Adopt()noexcept{
            if(!Ready())std::terminate();
            if(Active){
                if(Ecs.Api->Adopt(Ecs.World,Ecs.Token)!=TYE_ECS_OK_V1)std::terminate();
                for(const auto& part:Parts)part.Adopt(part.Context);
                Runtime->_instances.swap(Next);
            }
            Adopted=true;
        }
        void Finish()noexcept{
            if(Finished)return;if(!Adopted)std::terminate();
            if(Active)for(const auto& part:Parts)part.Finish(part.Context);
            if(OwnsClaim)Runtime->_preparedUpdate=false;
            Finished=true;
        }
        void Abort()noexcept{
            if(Finished)return;if(Adopted){Finish();return;}
            if(Active){while(Prepared){const auto& part=Parts[--Prepared];part.Abort(part.Context);}Ecs.Api->Abort(Ecs.World,Ecs.Token);}
            if(OwnsClaim)Runtime->_preparedUpdate=false;
            Finished=true;
        }
    };
    struct PreparedLoad final {InstanceHandle Handle;std::unique_ptr<PreparedUpdate> Change;};
private:
    static bool SameSourceContent(ContentDocument a,ContentDocument b){CanonicalizeContent(a);CanonicalizeContent(b);return a==b;}
    struct Request {
        InstanceHandle Handle;
        std::shared_ptr<const ContentSource> Source;
        std::vector<ComponentOverride> Overrides;
        std::optional<ComponentExemption> ValueEdit{};
        std::optional<bool> WorldOwned{};
        bool RecreateMembers=false;
    };
    std::uint32_t _worldIndex,_worldGeneration;
    std::uint64_t _nextInstance=1;
    std::vector<Instance> _instances;
    bool _preparedUpdate=false;

    Result<void> Apply(const BorrowedOwners& owners,std::span<const Request> requests,SourcePublication publication={}) {
        if(_preparedUpdate)return Result<void>::Failure("content.authoring_pending","An original source candidate still owns this content author scope.");
        try{return ApplyPrepared(owners,requests,publication);}
        catch(const std::bad_alloc&){return Result<void>::Failure("content.prepare_allocation_failed","Content preparation could not allocate its candidate; live content is retained.");}
        catch(const std::exception& error){return Result<void>::Failure("content.adapter_failed",error.what());}
    }
    Result<void> ApplyPrepared(const BorrowedOwners& owners,std::span<const Request> requests,SourcePublication publication,PreparedUpdate* deferred=nullptr) {
        const auto fail=[](std::string_view message){return Result<void>::Failure("content.prepare_failed",message);};
        if(!owners.Ecs || !owners.EcsWorld || !owners.Ecs->Read.Alive || !owners.Ecs->Authoring.Begin || !owners.Ecs->Authoring.Create ||
            !owners.Ecs->Authoring.Reference || !owners.Ecs->Authoring.Seal || !owners.Ecs->Authoring.Ready ||
            !owners.Ecs->Authoring.Adopt || !owners.Ecs->Authoring.Abort || !owners.Ecs->Authoring.Destroy ||
            !owners.Ecs->Authoring.Reparent || !owners.Ecs->Authoring.AddMarker || !owners.Ecs->Authoring.Alive ||
            !owners.Ecs->Authoring.Parent || !owners.Ecs->Authoring.Count || !owners.Ecs->Authoring.Remove)return fail("World lacks the prepared ECS authoring contract.");
        for(const auto& participant:owners.Participants)
            if(!participant.Context || !participant.Prepare || !participant.Ready || !participant.Adopt || !participant.Abort || !participant.Finish)
                return fail("Content participant is incomplete.");
        std::vector<ContentTypeContract> catalog;
        std::map<TypeId,const TypeBinding*> bindings;
        for(const auto& type:owners.Types) {
            if(type.Participant>owners.Participants.size() || !bindings.emplace(type.Contract.Type,&type).second)
                return fail("Content adapter bindings have duplicate or invalid identities.");
            catalog.push_back(type.Contract);
        }
        struct Work {const Request* Input;ContentDocument Effective;ContentDocument Before;std::vector<Member> Members;bool Reuse;};
        std::vector<Work> work;work.reserve(requests.size());
        auto next=_instances;
        std::vector<TyeEcsEntityV1> scope;
        std::vector<TyeEcsEntityV1> retired;
        std::set<std::uint64_t> seen;
        std::set<TypeId> checkedNative;
        for(const auto& request:requests) {
            if(!request.Handle.Value || request.Handle.WorldIndex!=_worldIndex || request.Handle.WorldGeneration!=_worldGeneration ||
                !seen.insert(request.Handle.Value).second)return fail("Invalid or duplicate content instance request.");
            const auto old=std::find_if(_instances.begin(),_instances.end(),[&](const auto& i){return i.Handle==request.Handle;});
            if(old!=_instances.end())for(const auto& member:old->Members)scope.push_back(member.Entity);
            if(!request.Source) {
                if(old==_instances.end())return fail("Content instance is no longer live.");
                for(const auto& member:old->Members)retired.push_back(member.Entity);
                std::erase_if(next,[&](const auto& i){return i.Handle==request.Handle;});continue;
            }
            if(!request.Source->Asset.Asset.IsValid() || !request.Source->Revision)return fail("Content source requires asset identity and revision.");
            if(request.Source->Composition){auto references=ValidateComposedOverrides(*request.Source->Composition,request.Overrides);if(!references)return references;}
            auto effective=EffectiveContent(request.Source->Document,request.Overrides);
            if(!effective)return Result<void>::Failure(effective.GetError().Code(),"Instance "+std::to_string(request.Handle.Value)+": "+std::string(effective.GetError().Message()));
            if(!effective.Value().References.empty())return Result<void>::Failure("content.composition_required","Resolve every nested Prefab through the original content source preparation before staging native members.");
            auto validated=ValidateContentTypes(effective.Value(),catalog,owners.AvailablePorts);
            if(!validated)return validated;
            for(const auto& entity:effective.Value().Entities)for(const auto& record:entity.Records) {
                const auto& binding=*bindings.at(record.Type);
                if(binding.Participant || !checkedNative.insert(record.Type).second)continue;
                TyeEcsComponentContractV1 actual{};
                if(!owners.Ecs->Read.ComponentContract || binding.Native.TypeId!=record.Type ||
                    owners.Ecs->Read.ComponentContract(owners.EcsWorld,record.Type,&actual)!=TYE_ECS_OK_V1 ||
                    actual.TypeId!=binding.Native.TypeId || actual.LayoutHash!=binding.Native.LayoutHash ||
                    actual.Version!=binding.Native.Version || actual.ElementBytes!=binding.Native.ElementBytes)
                    return fail("An ECS adapter differs from its installed native owner contract.");
            }
            ContentDocument before;bool reuse=old!=_instances.end() && !request.RecreateMembers;
            if(reuse){auto previous=EffectiveContent(old->Source->Document,old->Overrides);if(!previous)return Result<void>::Failure(previous.GetError());before=std::move(previous).Value();
                for(const auto& entity:effective.Value().Entities){const auto* previous=FindEntity(before,entity.Id);
                    if(!previous)continue; // Newly authored members do not replace existing identities.
                    const auto* member=FindMember(old->Members,entity.Id);
                    if(!member || !owners.Ecs->Read.Alive(owners.EcsWorld,member->Entity)){reuse=false;break;}
                    for(const auto& record:entity.Records){const auto* oldRecord=FindRecord(*previous,record.Type);
                        if(oldRecord && !SameRecordShape(*oldRecord,record)){reuse=false;break;}}
                }
            }
            if(old!=_instances.end() && !reuse)for(const auto& member:old->Members)retired.push_back(member.Entity);
            std::vector<Member> retained;
            if(reuse)for(const auto& member:old->Members){if(FindEntity(effective.Value(),member.Local))retained.push_back(member);else retired.push_back(member.Entity);}
            work.push_back({&request,std::move(effective).Value(),std::move(before),std::move(retained),reuse});
        }
        if(!owners.RetireEntities.empty()){
            const auto key=[](TyeEcsEntityV1 value){return std::array{value.WorldIndex,value.WorldGeneration,value.Slot,value.Generation};};
            std::set<std::array<std::uint32_t,4>> scoped,removed;
            for(const auto entity:scope)scoped.insert(key(entity));for(const auto entity:retired)removed.insert(key(entity));
            for(const auto entity:owners.RetireEntities){
                if(scoped.insert(key(entity)).second)scope.push_back(entity);
                if(removed.insert(key(entity)).second)retired.push_back(entity);
            }
        }
        const auto additions=std::count_if(work.begin(),work.end(),[&](const auto& w){return !Find(w.Input->Handle);});
        if(next.size()+static_cast<std::size_t>(additions)>MaxInstances)return fail("World content instance capacity exceeded.");
        next.reserve(next.size()+static_cast<std::size_t>(additions));
        if(owners.ValidateWorld){
            std::vector<ContentDocument> unchanged;unchanged.reserve(next.size());std::vector<const ContentDocument*> documents;documents.reserve(next.size()+work.size());
            for(const auto& instance:next)if(!seen.contains(instance.Handle.Value)){auto value=EffectiveContent(instance.Source->Document,instance.Overrides);if(!value)return Result<void>::Failure(value.GetError());unchanged.push_back(std::move(value).Value());documents.push_back(&unchanged.back());}
            for(const auto& item:work)documents.push_back(&item.Effective);
            auto validated=owners.ValidateWorld(owners.ComponentContext,documents);if(!validated)return validated;
        }
        PreparedEcs ecs{&owners.Ecs->Authoring,owners.EcsWorld,{}};
        if(ecs.Api->Begin(ecs.World,&ecs.Token)!=TYE_ECS_OK_V1)return fail("ECS rejected content preparation.");
        std::size_t prepared=0;
        struct Guard {
            PreparedEcs& Ecs;std::span<const Participant> Parts;std::size_t& Prepared;bool Adopted=false;
            ~Guard(){if(!Adopted){while(Prepared){const auto& p=Parts[--Prepared];p.Abort(p.Context);}Ecs.Api->Abort(Ecs.World,Ecs.Token);}}
        } guard{ecs,owners.Participants,prepared};
        std::vector<PreparedRecord> records;
        std::vector<PreparedRecord> derivedRecords;
        std::vector<RemovedRecord> removedRecords;
        for(auto& item:work) {
            item.Members.reserve(item.Effective.Entities.size());
            for(const auto& entity:item.Effective.Entities) {
                if(FindMember(item.Members,entity.Id))continue;
                Member member;member.Local=entity.Id;
                if(ecs.Api->Create(ecs.World,ecs.Token,&member.Entity)!=TYE_ECS_OK_V1 ||
                    ecs.Api->Reference(ecs.World,ecs.Token,member.Entity,&member.Reference)!=TYE_ECS_OK_V1)return fail("ECS rejected a prepared member identity.");
                if(member.Entity.WorldIndex!=_worldIndex || member.Entity.WorldGeneration!=_worldGeneration)
                    return fail("The original ECS author owner belongs to another World.");
                item.Members.push_back(member);
            }
            // Detach every changed edge first. A valid final hierarchy may
            // reverse an old ancestor relationship; intermediate edges must
            // not create a false cycle in the original ECS candidate.
            if(item.Reuse)for(const auto& entity:item.Effective.Entities){
                const auto* before=FindEntity(item.Before,entity.Id);
                const auto* member=FindMember(item.Members,entity.Id);
                if(before && before->Parent!=entity.Parent &&
                    ecs.Api->Reparent(ecs.World,ecs.Token,member->Entity,{})!=TYE_ECS_OK_V1)return fail("ECS rejected detaching a changed content parent.");
            }
            for(const auto& entity:item.Effective.Entities) {
                const auto* member=FindMember(item.Members,entity.Id);
                if(item.Reuse)if(const auto* before=FindEntity(item.Before,entity.Id))for(const auto& record:before->Records)if(!FindRecord(entity,record.Type)){
                    const auto participant=bindings.at(record.Type)->Participant;
                    if(participant)removedRecords.push_back({&record,member,participant});
                    else if(ecs.Api->Remove(ecs.World,ecs.Token,record.Type,member->Entity)!=TYE_ECS_OK_V1)return fail("ECS rejected removal of an authored component.");
                }
                if(!item.Input->ValueEdit && owners.EntityStage){auto named=owners.EntityStage(owners.ComponentContext,ecs,entity,*member);if(!named)return named;}
                const auto* before=FindEntity(item.Before,entity.Id);
                if((!item.Reuse || !before || before->Parent!=entity.Parent) && entity.Parent.IsValid()) {
                    const auto* parent=FindMember(item.Members,entity.Parent);
                    if(!parent || ecs.Api->Reparent(ecs.World,ecs.Token,member->Entity,parent->Entity)!=TYE_ECS_OK_V1)return fail("ECS rejected a content parent.");
                }
                for(const auto& record:entity.Records) {
                    if(item.Reuse){
                        if(item.Input->ValueEdit && (item.Input->ValueEdit->Entity!=entity.Id || item.Input->ValueEdit->Type!=record.Type))continue;
                        if(!item.Input->ValueEdit){const auto* previous=FindEntity(item.Before,entity.Id);const auto* oldRecord=previous?FindRecord(*previous,record.Type):nullptr;if(oldRecord && *oldRecord==record)continue;}
                    }
                    const auto& binding=*bindings.at(record.Type);
                    PreparedRecord stage{&record,member,item.Members,binding.Participant};
                    if(binding.Participant==0) {
                        if(record.Kind>=RecordKind::Marker) {
                            if(ecs.Api->AddMarker(ecs.World,ecs.Token,record.Type,member->Entity)!=TYE_ECS_OK_V1)return fail("ECS rejected a content marker.");
                        }else {
                            if(!binding.Stage)return fail("A component has no native authoring adapter.");
                            if(binding.StageAfterComponents)derivedRecords.push_back(stage);
                            else {auto result=binding.Stage(owners.ComponentContext,ecs,stage);if(!result)return result;}
                        }
                    }else records.push_back(stage);
                }
            }
        }
        for(const auto& stage:derivedRecords){const auto& binding=*bindings.at(stage.Record->Type);auto result=binding.Stage(owners.ComponentContext,ecs,stage);if(!result)return result;}
        // Retire old members only after all new identities have been reserved.
        for(const auto entity:retired)if(owners.Ecs->Read.Alive && owners.Ecs->Read.Alive(owners.EcsWorld,entity) &&
            ecs.Api->Destroy(ecs.World,ecs.Token,entity)!=TYE_ECS_OK_V1)return fail("ECS rejected removal of a content member.");
        if(ecs.Api->Seal(ecs.World,ecs.Token)!=TYE_ECS_OK_V1)return fail("ECS rejected the complete content batch.");
        for(const auto& item:work)for(const auto& member:item.Members)
            if(!owners.Ecs->Read.Alive(owners.EcsWorld,member.Entity))scope.push_back(member.Entity);
        for(std::size_t i=0;i<owners.Participants.size();++i) {
            const auto& participant=owners.Participants[i];
            std::vector<PreparedRecord> selected;
            std::vector<RemovedRecord> removals;
            for(const auto& record:records)if(record.Participant==i+1)selected.push_back(record);
            for(const auto& record:removedRecords)if(record.Participant==i+1)removals.push_back(record);
            auto result=participant.Prepare(participant.Context,ecs,scope,selected,removals);
            if(!result){participant.Abort(participant.Context);return result;}
            ++prepared;
        }
        for(auto& item:work) {
            Instance replacement{item.Input->Handle,item.Input->Source,item.Input->Overrides,std::move(item.Members),false};
            const auto found=std::find_if(next.begin(),next.end(),[&](const auto& i){return i.Handle==replacement.Handle;});
            replacement.WorldOwned=item.Input->WorldOwned.value_or(found!=next.end() && found->WorldOwned);
            if(found==next.end())next.push_back(std::move(replacement));else *found=std::move(replacement);
        }
        if(ecs.Api->Ready(ecs.World,ecs.Token)!=TYE_ECS_OK_V1)return fail("Prepared ECS content became invalid.");
        for(const auto& participant:owners.Participants)if(!participant.Ready(participant.Context))return fail("Prepared content participant became invalid.");
        if(deferred){
            deferred->Ecs=ecs;deferred->Next.swap(next);deferred->Prepared=prepared;deferred->Active=true;
            guard.Adopted=true;return Result<void>::Success();
        }
        if(publication.Publish){auto published=publication.Publish(publication.Context);if(!published)return published;}
        // The current exclusive borrows cover this complete publication fence.
        // Ready participants promise non-failing, allocation-free adoption.
        if(ecs.Api->Adopt(ecs.World,ecs.Token)!=TYE_ECS_OK_V1)std::terminate();
        for(const auto& participant:owners.Participants)participant.Adopt(participant.Context);
        _instances.swap(next);guard.Adopted=true;
        for(const auto& participant:owners.Participants)participant.Finish(participant.Context);
        return Result<void>::Success();
    }
    Result<std::unique_ptr<PreparedUpdate>> PrepareRequests(const BorrowedOwners& owners,std::span<const Request> requests){
        using Output=Result<std::unique_ptr<PreparedUpdate>>;
        if(_preparedUpdate)return Output::Failure("content.authoring_pending","An original author candidate still owns this content scope.");
        try{
            auto prepared=std::unique_ptr<PreparedUpdate>(new PreparedUpdate(this,owners.Participants));
            auto applied=ApplyPrepared(owners,requests,{},prepared.get());if(!applied)return Output::Failure(applied.GetError());
            _preparedUpdate=true;prepared->OwnsClaim=true;return Output::Success(std::move(prepared));
        }catch(const std::bad_alloc&){return Output::Failure("content.prepare_allocation_failed","Could not prepare the complete content lifecycle candidate; live instances were preserved.");}
        catch(const std::exception& error){return Output::Failure("content.adapter_failed",error.what());}
    }
public:
    SceneRuntime(std::uint32_t worldIndex,std::uint32_t worldGeneration):_worldIndex(worldIndex),_worldGeneration(worldGeneration) {
        if(!worldGeneration)throw std::invalid_argument("Content runtime requires a live World generation.");
    }
    SceneRuntime(const SceneRuntime&)=delete;
    SceneRuntime& operator=(const SceneRuntime&)=delete;
    std::span<const Instance> Instances() const noexcept{return _instances;}
    std::uint64_t NextInstance()const noexcept{return _nextInstance;}
    bool HasPreparedAuthoring()const noexcept{return _preparedUpdate;}
    Result<std::unique_ptr<PreparedUpdate>> PrepareEditRestore(const BorrowedOwners& owners,std::span<const Instance> baseline){
        using Output=Result<std::unique_ptr<PreparedUpdate>>;
        if(!owners.Ecs || !owners.Ecs->ReadEntities)return Output::Failure("content.play_restore_owner_missing","Stopping playback needs the original complete ECS member inventory.");
        std::uint32_t count=0;const auto counted=owners.Ecs->ReadEntities(owners.EcsWorld,nullptr,0,&count);
        if((counted!=TYE_ECS_OK_V1 && counted!=TYE_ECS_CAPACITY_V1) || count>65536)return Output::Failure("content.play_restore_extent","The runtime World member inventory is unavailable or exceeds its bound.");
        std::vector<TyeEcsEntityV1> entities(count);std::uint32_t actual=0;
        if(owners.Ecs->ReadEntities(owners.EcsWorld,entities.data(),entities.size(),&actual)!=TYE_ECS_OK_V1 || actual!=count)return Output::Failure("content.play_restore_inventory_changed","The runtime World changed during its original exclusive author borrow.");
        std::vector<Request> requests;requests.reserve(_instances.size()+baseline.size());
        for(const auto& old:_instances)if(std::none_of(baseline.begin(),baseline.end(),[&](const auto& entry){return entry.Handle==old.Handle;}))requests.push_back({old.Handle,{},{}});
        for(const auto& entry:baseline)requests.push_back({entry.Handle,entry.Source,entry.Overrides,{},entry.WorldOwned,true});
        auto original=owners;original.RetireEntities=entities;
        return PrepareRequests(original,requests);
    }
    Result<void> RestoreInstances(std::uint64_t next,std::vector<Instance> instances){
        if(_preparedUpdate || !_instances.empty())return Result<void>::Failure("content.restore_busy","Restore requires a fresh content controller.");
        if(instances.size()>MaxInstances)return Result<void>::Failure("content.restore_extent","Too many restored content instances.");
        std::set<std::uint64_t> handles;
        for(const auto& instance:instances)if(!instance.Handle.Value || instance.Handle.WorldIndex!=_worldIndex || instance.Handle.WorldGeneration!=_worldGeneration ||
            (next && instance.Handle.Value>=next) || !handles.insert(instance.Handle.Value).second || !instance.Source)
            return Result<void>::Failure("content.restore_identity","Restored instance identities differ from their original World or counter.");
        for(const auto& instance:instances)if(!instance.Source->Document.References.empty())return Result<void>::Failure("content.composition_required","Restored runtime member mappings require a completely resolved Prefab source snapshot.");
        _instances.swap(instances);_nextInstance=next;return Result<void>::Success();
    }
    Result<std::unique_ptr<PreparedUpdate>> PrepareDerivedBindings(const BorrowedOwners& owners){
        using Output=Result<std::unique_ptr<PreparedUpdate>>;
        if(_preparedUpdate)return Output::Failure("content.authoring_pending","An original author candidate still owns the derived bindings.");
        try{
            auto prepared=std::unique_ptr<PreparedUpdate>(new PreparedUpdate(this,{}));
            auto result=PrepareDerivedBindingsImpl(owners,*prepared);if(!result)return Output::Failure(result.GetError());
            _preparedUpdate=true;prepared->OwnsClaim=true;return Output::Success(std::move(prepared));
        }catch(const std::bad_alloc&){return Output::Failure("content.prepare_allocation_failed","Could not prepare the original derived bindings; live members are preserved.");}
        catch(const std::exception& error){return Output::Failure("content.adapter_failed",error.what());}
    }
    Result<void> RebuildRestoredBindings(const BorrowedOwners& owners){
        auto prepared=PrepareDerivedBindings(owners);if(!prepared)return Result<void>::Failure(prepared.GetError());
        prepared.Value()->Adopt();prepared.Value()->Finish();return Result<void>::Success();
    }
private:
    Result<void> PrepareDerivedBindingsImpl(const BorrowedOwners& owners,PreparedUpdate& change){
        if(_preparedUpdate || !owners.Ecs || !owners.EcsWorld || !owners.Ecs->Read.Alive || !owners.Ecs->Read.Parent || !owners.Ecs->EntityRefs.Get)
            return Result<void>::Failure("content.restore_owners_missing","Restore needs the original ECS author owner and reference contract.");
        std::vector<ContentTypeContract> catalog;for(const auto& binding:owners.Types)catalog.push_back(binding.Contract);
        struct Work {const Instance* InstanceValue;ContentDocument Effective;};std::vector<Work> work;
        for(const auto& instance:_instances){
            auto effective=EffectiveContent(instance.Source->Document,instance.Overrides);if(!effective)return Result<void>::Failure(effective.GetError());
            auto valid=ValidateContentTypes(effective.Value(),catalog,owners.AvailablePorts);if(!valid)return valid;
            if(instance.Members.size()!=effective.Value().Entities.size())return Result<void>::Failure("content.restore_members_invalid","Restored content has an incomplete original member mapping.");
            for(const auto& entity:effective.Value().Entities){const auto* member=FindMember(instance.Members,entity.Id);TyeEcsEntityRefV1 reference{};TyeEcsEntityV1 parent{};
                const auto* expectedParent=entity.Parent.IsValid()?FindMember(instance.Members,entity.Parent):nullptr;
                if(!member || !owners.Ecs->Read.Alive(owners.EcsWorld,member->Entity) ||
                    owners.Ecs->EntityRefs.Get(owners.EcsWorld,member->Entity,&reference)!=TYE_ECS_OK_V1 ||
                    reference.High!=member->Reference.High || reference.Low!=member->Reference.Low ||
                    owners.Ecs->Read.Parent(owners.EcsWorld,member->Entity,&parent)!=TYE_ECS_OK_V1 ||
                    (expectedParent?std::memcmp(&parent,&expectedParent->Entity,sizeof(parent))!=0:parent.Slot!=0))
                    return Result<void>::Failure("content.restore_member_stale","An original member identity, reference or parent changed before content restore.");
            }
            work.push_back({&instance,std::move(effective).Value()});
        }
        auto next=_instances;
        const auto& api=owners.Ecs->Authoring;TyeEcsAuthoringTokenV1 token{};
        if(!api.Begin || !api.Abort || !api.Seal || !api.Ready || !api.Adopt || api.Begin(owners.EcsWorld,&token)!=TYE_ECS_OK_V1)return Result<void>::Failure("content.restore_prepare_rejected","ECS rejected the derived-binding restore candidate.");
        struct Guard {const TyeEcsAuthoringApiV1& Api;void* World;TyeEcsAuthoringTokenV1 Token;bool Adopted=false;~Guard(){if(!Adopted)Api.Abort(World,Token);}} guard{api,owners.EcsWorld,token};
        const PreparedEcs prepared{&api,owners.EcsWorld,token};
        for(const auto& item:work)for(const auto& entity:item.Effective.Entities)for(const auto& record:entity.Records){
            const auto binding=std::find_if(owners.Types.begin(),owners.Types.end(),[&](const auto& value){return value.Contract.Type==record.Type;});
            if(binding==owners.Types.end() || !binding->RebuildAfterRestore)continue;
            TyeEcsComponentContractV1 native{};
            if(binding->Participant || !binding->Stage || !owners.Ecs->Read.ComponentContract ||
                owners.Ecs->Read.ComponentContract(owners.EcsWorld,record.Type,&native)!=TYE_ECS_OK_V1 ||
                native.TypeId!=binding->Native.TypeId || native.LayoutHash!=binding->Native.LayoutHash || native.Version!=binding->Native.Version || native.ElementBytes!=binding->Native.ElementBytes)
                return Result<void>::Failure("content.restore_binding_mismatch","A derived author adapter differs from its current ECS component contract.");
            const PreparedRecord input{&record,FindMember(item.InstanceValue->Members,entity.Id),item.InstanceValue->Members,0};
            auto staged=binding->Stage(owners.ComponentContext,prepared,input);if(!staged)return staged;
        }
        if(api.Seal(owners.EcsWorld,token)!=TYE_ECS_OK_V1 || api.Ready(owners.EcsWorld,token)!=TYE_ECS_OK_V1)
            return Result<void>::Failure("content.restore_prepare_rejected","The complete derived-binding restore candidate was rejected.");
        change.Ecs=prepared;change.Next.swap(next);change.Active=true;
        guard.Adopted=true;return Result<void>::Success();
    }
public:
    const Instance* Find(InstanceHandle handle) const noexcept {
        const auto found=std::find_if(_instances.begin(),_instances.end(),[=](const auto& i){return i.Handle==handle;});
        return found==_instances.end()?nullptr:&*found;
    }
    Result<PreparedLoad> PrepareLoad(const BorrowedOwners& owners,LoadInput input){
        using Output=Result<PreparedLoad>;
        if(!input.Source || !input.Source->Asset.Asset.IsValid() || !input.Source->Revision || !ValidContentText(input.Source->Asset.Subresource,511))
            return Output::Failure("content.source_invalid","A content source requires a valid asset and revision.");
        if(_preparedUpdate)return Output::Failure("content.authoring_pending","An original author candidate still owns this content scope.");
        for(const auto& instance:_instances)if(instance.Source->Asset==input.Source->Asset && instance.Source->Revision==input.Source->Revision &&
            !SameSourceContent(instance.Source->Document,input.Source->Document))return Output::Failure("content.source_identity_collision","The same source identity/revision has different content.");
        const auto serial=TakeIdentity(_nextInstance);if(!serial)return Output::Failure("content.instance_exhausted","World content instance identity is exhausted.");
        const InstanceHandle handle{serial,_worldIndex,_worldGeneration};
        const Request request{handle,std::move(input.Source),std::move(input.Overrides),{},input.WorldOwned};
        auto prepared=PrepareRequests(owners,std::span(&request,1));if(!prepared)return Output::Failure(prepared.GetError());
        return Output::Success({handle,std::move(prepared).Value()});
    }
    Result<std::unique_ptr<PreparedUpdate>> PrepareUnload(const BorrowedOwners& owners,InstanceHandle handle){
        const Request request{handle,{},{}};return PrepareRequests(owners,std::span(&request,1));
    }
    Result<std::unique_ptr<PreparedUpdate>> PrepareReassociate(const BorrowedOwners& owners,InstanceHandle handle,
        std::shared_ptr<const ContentSource> source,std::span<const ComponentOverride> overrides,bool worldOwned){
        if(!Find(handle) || !source)return Result<std::unique_ptr<PreparedUpdate>>::Failure("content.instance_stale","A live original instance and complete author source are required.");
        const Request request{handle,std::move(source),{overrides.begin(),overrides.end()},{},worldOwned};return PrepareRequests(owners,std::span(&request,1));
    }
    Result<InstanceHandle> Load(const BorrowedOwners& owners,std::shared_ptr<const ContentSource> source,std::span<const ComponentOverride> overrides={}) {
        if(!source || !source->Asset.Asset.IsValid() || !source->Revision || !ValidContentText(source->Asset.Subresource,511))
            return Result<InstanceHandle>::Failure("content.source_invalid","A content source requires a valid asset and revision.");
        for(const auto& instance:_instances)if(instance.Source->Asset==source->Asset && instance.Source->Revision==source->Revision &&
            !SameSourceContent(instance.Source->Document,source->Document))return Result<InstanceHandle>::Failure("content.source_identity_collision","The same source identity/revision has different content.");
        const auto serial=TakeIdentity(_nextInstance);
        if(!serial)return Result<InstanceHandle>::Failure("content.instance_exhausted","World content instance identity is exhausted.");
        const InstanceHandle handle{serial,_worldIndex,_worldGeneration};
        const Request request{handle,std::move(source),{overrides.begin(),overrides.end()}};
        auto result=Apply(owners,std::span(&request,1));
        if(!result)return Result<InstanceHandle>::Failure(result.GetError());
        return Result<InstanceHandle>::Success(handle);
    }
    Result<std::vector<InstanceHandle>> LoadMany(const BorrowedOwners& owners,std::span<const LoadInput> input){
        try{
            std::vector<Request> requests;std::vector<InstanceHandle> handles;requests.reserve(input.size());handles.reserve(input.size());
            for(const auto& load:input){
                if(!load.Source)return Result<std::vector<InstanceHandle>>::Failure("content.source_invalid","A complete content source is required.");
                const auto serial=TakeIdentity(_nextInstance);if(!serial)return Result<std::vector<InstanceHandle>>::Failure("content.instance_exhausted","Content instance identity is exhausted.");
                const InstanceHandle handle{serial,_worldIndex,_worldGeneration};handles.push_back(handle);requests.push_back({handle,load.Source,load.Overrides,{}});
            }
            auto applied=Apply(owners,requests);if(!applied)return Result<std::vector<InstanceHandle>>::Failure(applied.GetError());
            for(std::size_t i=0;i<input.size();++i)if(input[i].WorldOwned)for(auto& instance:_instances)if(instance.Handle==handles[i])instance.WorldOwned=true;
            return Result<std::vector<InstanceHandle>>::Success(std::move(handles));
        }catch(const std::bad_alloc&){return Result<std::vector<InstanceHandle>>::Failure("content.prepare_allocation_failed","Could not prepare the complete initial content batch.");}
    }
    Result<void> Unload(const BorrowedOwners& owners,InstanceHandle handle) {
        const Request request{handle,{},{}};return Apply(owners,std::span(&request,1));
    }
    Result<void> ReplaceSource(const BorrowedOwners& owners,std::shared_ptr<const ContentSource> source,std::uint64_t expectedRevision,SourcePublication publication={},InstanceHandle edited={},std::optional<ComponentOverride> localEdit={}) {
        auto prepared=PrepareSourceUpdate(owners,std::move(source),expectedRevision,edited,std::move(localEdit));
        if(!prepared)return Result<void>::Failure(prepared.GetError());
        if(publication.Publish){auto published=publication.Publish(publication.Context);if(!published)return published;}
        prepared.Value()->Adopt();prepared.Value()->Finish();return Result<void>::Success();
    }
    Result<std::unique_ptr<PreparedUpdate>> PrepareSourceUpdate(const BorrowedOwners& owners,std::shared_ptr<const ContentSource> source,
        std::uint64_t expectedRevision,InstanceHandle edited={},std::optional<ComponentOverride> localEdit={},std::optional<ComponentExemption> resetLocal={}){
        using Output=Result<std::unique_ptr<PreparedUpdate>>;
        if(_preparedUpdate)return Output::Failure("content.authoring_pending","An original source candidate still owns this content author scope.");
        try{
            auto prepared=std::unique_ptr<PreparedUpdate>(new PreparedUpdate(this,owners.Participants));
            std::vector<Request> requests;auto result=CollectSourceUpdateRequests(std::move(source),expectedRevision,edited,std::move(localEdit),resetLocal,requests);
            if(result && !requests.empty())result=ApplyPrepared(owners,requests,{},prepared.get());
            if(!result)return Output::Failure(result.GetError());
            _preparedUpdate=true;prepared->OwnsClaim=true;
            return Output::Success(std::move(prepared));
        }catch(const std::bad_alloc&){return Output::Failure("content.prepare_allocation_failed","Could not prepare the complete source transaction; live instances were preserved.");}
        catch(const std::exception& error){return Output::Failure("content.adapter_failed",error.what());}
    }
private:
    Result<void> CollectSourceUpdateRequests(std::shared_ptr<const ContentSource> source,std::uint64_t expectedRevision,
        InstanceHandle edited,std::optional<ComponentOverride> localEdit,std::optional<ComponentExemption> resetLocal,std::vector<Request>& requests){
        if(!source)return Result<void>::Failure("content.source_invalid","A source update requires a complete immutable candidate.");
        if(localEdit && resetLocal)return Result<void>::Failure("content.source_local_invalid","A source change cannot set and reset the same local override.");
        if(localEdit || resetLocal){const auto* instance=Find(edited);if(!instance || instance->WorldOwned || instance->Source->Asset!=source->Asset)return Result<void>::Failure("content.instance_stale","The local edit does not belong to this source update.");}
        for(const auto& instance:_instances)if(!instance.WorldOwned && instance.Source->Asset==source->Asset) {
            if(instance.Source->Revision==source->Revision) {
                if(!SameSourceContent(instance.Source->Document,source->Document))return Result<void>::Failure("content.source_identity_collision","The same source revision has different content.");
                if((!localEdit && !resetLocal) || instance.Handle!=edited)continue;
            }
            if(instance.Source->Revision!=expectedRevision)return Result<void>::Failure("content.source_stale","A newer source is already used by a content instance.");
            auto overrides=instance.Overrides;
            if(resetLocal && instance.Handle==edited){const auto* entity=FindEntity(source->Document,resetLocal->Entity);
                if(!entity || !FindRecord(*entity,resetLocal->Type))return Result<void>::Failure("content.source_local_invalid","The inherited component no longer exists in the source candidate.");
                std::erase_if(overrides,[&](const auto& value){return value.Entity==resetLocal->Entity && value.Record.Type==resetLocal->Type;});}
            if(localEdit && instance.Handle==edited){auto prepared=EditLocalComponent(source->Document,overrides,localEdit->Entity,localEdit->Record);
                if(!prepared)return Result<void>::Failure(prepared.GetError());overrides=std::move(prepared).Value();}
            requests.push_back({instance.Handle,source,std::move(overrides)});
        }
        return Result<void>::Success();
    }
public:
    Result<std::unique_ptr<PreparedUpdate>> PrepareSourceUpdates(const BorrowedOwners& owners,std::span<const SourceReplacement> replacements,
        InstanceHandle edited={},std::optional<ComponentOverride> localEdit={},std::optional<ComponentExemption> resetLocal={}){
        using Output=Result<std::unique_ptr<PreparedUpdate>>;
        if(_preparedUpdate)return Output::Failure("content.authoring_pending","An original source candidate still owns this content author scope.");
        if(replacements.empty() || replacements.size()>MaxInstances)return Output::Failure("content.source_update_extent","A source closure update requires a bounded nonempty replacement set.");
        try{
            std::vector<Request> requests;std::set<decltype(IdKey(AssetId{}))> sources;const auto* selected=Find(edited);bool selectedSource=false;
            for(const auto& replacement:replacements){if(!replacement.Source || !replacement.ExpectedRevision || !sources.insert(IdKey(replacement.Source->Asset.Asset)).second)return Output::Failure("content.source_update_duplicate","A source closure update repeats or omits an original root source and revision.");
                const bool focused=selected && selected->Source->Asset==replacement.Source->Asset;selectedSource|=focused;
                auto collected=CollectSourceUpdateRequests(replacement.Source,replacement.ExpectedRevision,focused?edited:InstanceHandle{},focused?localEdit:std::optional<ComponentOverride>{},focused?resetLocal:std::optional<ComponentExemption>{},requests);if(!collected)return Output::Failure(collected.GetError());}
            if((localEdit || resetLocal) && !selectedSource)return Output::Failure("content.source_local_invalid","The focused override does not belong to an affected original root source.");
            return PrepareRequests(owners,requests);
        }catch(const std::bad_alloc&){return Output::Failure("content.prepare_allocation_failed","Could not prepare the complete source closure transaction; live instances were retained.");}
        catch(const std::exception& error){return Output::Failure("content.source_closure_failed",error.what());}
    }
    Result<Instance> Dissolve(InstanceHandle handle){
        if(_preparedUpdate)return Result<Instance>::Failure("content.authoring_pending","The prepared source candidate retains this association until Adopt or Abort.");
        const auto found=std::find_if(_instances.begin(),_instances.end(),[=](const auto& i){return i.Handle==handle;});
        if(found==_instances.end() || found->WorldOwned)return Result<Instance>::Failure("content.instance_stale","Only a live linked instance can be dissolved.");
        Instance transferred=*found;_instances.erase(found);return Result<Instance>::Success(std::move(transferred));
    }
    Result<void> Reassociate(const BorrowedOwners& owners,InstanceHandle handle,std::shared_ptr<const ContentSource> source,
        std::span<const ComponentOverride> overrides,bool worldOwned,SourcePublication publication={}){
        if(!Find(handle) || !source)return Result<void>::Failure("content.instance_stale","A live instance and complete new source are required.");
        const Request request{handle,std::move(source),{overrides.begin(),overrides.end()},{}};
        auto applied=Apply(owners,std::span(&request,1),publication);if(!applied)return applied;
        for(auto& instance:_instances)if(instance.Handle==handle)instance.WorldOwned=worldOwned;
        return Result<void>::Success();
    }
    Result<void> EditComponent(const BorrowedOwners& owners,InstanceHandle handle,AuthoredId entity,ContentRecord value) {
        const auto* instance=Find(handle);
        if(!instance)return Result<void>::Failure("content.instance_stale","The edited content instance is no longer live.");
        const auto type=value.Type;
        auto edits=EditLocalComponent(instance->Source->Document,instance->Overrides,entity,std::move(value));
        if(!edits)return Result<void>::Failure(edits.GetError());
        const Request request{handle,instance->Source,std::move(edits).Value(),ComponentExemption{entity,type}};return Apply(owners,std::span(&request,1));
    }
    Result<void> EditWorldComponent(const BorrowedOwners& owners,InstanceHandle handle,AuthoredId entity,ContentRecord value){
        const auto* instance=Find(handle);
        if(!instance || !instance->WorldOwned)return Result<void>::Failure("content.instance_stale","World author edits require a live World-owned member.");
        auto source=std::make_shared<ContentSource>(*instance->Source);bool found=false;
        for(auto& member:source->Document.Entities)if(member.Id==entity)for(auto& record:member.Records)if(record.Type==value.Type){
            if(!SameRecordShape(record,value))return Result<void>::Failure("content.component_shape_changed","A value edit cannot change component structure.");
            record=value;found=true;
        }
        if(!found)return Result<void>::Failure("content.component_missing","The World author component is no longer present.");
        auto encoded=EncodeContentText(source->Document);if(!encoded)return Result<void>::Failure(encoded.GetError());
        source->Revision=MakeTypeId(encoded.Value());if(!source->Revision)source->Revision=1;
        const Request request{handle,std::move(source),{},ComponentExemption{entity,value.Type}};
        return Apply(owners,std::span(&request,1));
    }
};
} // namespace tye::scene_content
