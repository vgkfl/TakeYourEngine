#define main ScriptParticipantFixtureMain
#include "../Stage2EcsScript/PreparedAuthoringTest.cpp"
#undef main
#include <SceneContent/include/Support/tye/scene_content/DomainParticipants.hpp>
#include <SceneDocument/include/Support/tye/scene_document/ContentJson.hpp>
#include <SceneContent/include/Support/tye/scene_content/WorldContentSession.hpp>
#include <SceneContent/include/Support/tye/scene_content/SourceAuthoring.hpp>
#include <Transform/base/TransformWorld.hpp>
#include <TransformEcs/include/Support/tye/transform_ecs/WorldApi.hpp>

namespace scenario {
using namespace tye;
using namespace scene_content;
bool Same(TyeEcsEntityV1 a,TyeEcsEntityV1 b){return a.WorldIndex==b.WorldIndex && a.WorldGeneration==b.WorldGeneration && a.Slot==b.Slot && a.Generation==b.Generation;}
struct Config {float Gain=.25f;std::uint32_t Scratch=17;};
struct Definition {
    static constexpr TypeId Type=600,Layout=991;
    static constexpr std::uint32_t Version=1;
    static constexpr std::array Fields{
        ecs::data::Field{"Gain",ecs::data::FieldKind::Float32,offsetof(Config,Gain),1,true,false,0},
        ecs::data::Field{"Scratch",ecs::data::FieldKind::Unsigned32,offsetof(Config,Scratch),2,false,true,0}};
    static bool Validate(std::span<const std::byte> bytes){Config v;std::memcpy(&v,bytes.data(),sizeof(v));return v.Gain>=0 && v.Gain<=1;}
};
using Adapter=ComponentAdapter<Config,Definition>;
template<unsigned K> struct Role {};
template<unsigned K> struct RoleDefinition {
    static constexpr TypeId Type=700+K,Layout=1700+K;
    static constexpr std::uint32_t Version=1,Kind=K;
    static constexpr const char* Name=K==TYE_ECS_COMPONENT_TAG_V1?"Tag":K==TYE_ECS_COMPONENT_LAYER_V1?"Layer":"Marker";
};
Config ReadConfig(ecs::World&,TyeEcsEntityV1);
std::shared_ptr<ContentSource> Source(AssetId,const ContentTypeContract&,float);
void TestMarkerDefaults(){
    const auto native=[]<unsigned K>(){using D=RoleDefinition<K>;return ecs::MakeMarkerType<Role<K>>(D::Type,D::Layout,D::Version,D::Kind,D::Name,D::Name);};
    const std::array types{native.template operator()<TYE_ECS_COMPONENT_MARKER_V1>(),native.template operator()<TYE_ECS_COMPONENT_TAG_V1>(),native.template operator()<TYE_ECS_COMPONENT_LAYER_V1>()};
    ecs::World entities(18,1,types);
    const ecs::EcsControlApi api{ecs::ReadApi(),ecs::WriteApi(),nullptr,&ecs::ReadEntities,ecs::QueryApi(),ecs::EntityRefApi(),ecs::AuthoringApi()};
    const std::array bindings{MarkerAdapter<Role<1>,RoleDefinition<1>>::Binding(),MarkerAdapter<Role<2>,RoleDefinition<2>>::Binding(),MarkerAdapter<Role<3>,RoleDefinition<3>>::Binding()};
    auto source=std::make_shared<ContentSource>();source->Asset={{710,1},{}};source->Revision=1;
    ContentEntity entity{{1,1},{},"Roles",{}};
    std::vector<ContentTypeContract> catalog;
    for(const auto& binding:bindings){auto record=binding.Contract.CreateRecord();
        Check(record && record.Value().Kind>=RecordKind::Marker && record.Value().Fields.empty(),"marker owner default fabricated component bytes");
        entity.Records.push_back(std::move(record).Value());catalog.push_back(binding.Contract);}
    source->Document.Entities.push_back(std::move(entity));
    auto text=EncodeContentText(source->Document);Check(bool(text),"marker defaults did not encode");
    auto document=DecodeContentText(text.Value());Check(document && ValidateContentTypes(document.Value(),catalog,{}),"marker defaults did not survive portable text");
    source->Document=std::move(document).Value();
    BorrowedOwners owners{&api,&entities,nullptr,bindings,{},{}};SceneRuntime runtime(18,1);
    auto loaded=runtime.Load(owners,source);Check(bool(loaded),"marker defaults did not enter the original ECS author transaction");
    const auto member=runtime.Find(loaded.Value())->Members.front().Entity;
    for(const auto& binding:bindings){std::uint32_t present=0;Check(entities.Contains(binding.Contract.Type,member,&present)==0 && present,"authored marker/tag/layer presence was lost");}
    Check(runtime.Unload(owners,loaded.Value()) && entities.Count()==0,"marker default content did not unload");
}
void TestPreparedCapacity(){
    ecs::World entities(41,1);
    const ecs::EcsControlApi api{ecs::ReadApi(),ecs::WriteApi(),nullptr,&ecs::ReadEntities,ecs::QueryApi(),ecs::EntityRefApi(),ecs::AuthoringApi()};
    const BorrowedOwners owners{&api,&entities,nullptr,{},{},{}};SceneRuntime runtime(41,1);
    auto source=std::make_shared<ContentSource>();source->Asset={{810,1},{}};source->Revision=1;
    source->Document.Entities={{{1,1},{},"Capacity member",{}}};
    std::vector<LoadInput> initial(MaxInstances-1,LoadInput{source,{},false});
    auto loaded=runtime.LoadMany(owners,initial);Check(loaded && entities.Count()==MaxInstances-1,"prepare near-capacity original content instances");
    const auto original=runtime.Find(loaded.Value().front())->Members.front();
    const std::array overflow{LoadInput{source,{},false},LoadInput{source,{},false}};
    Check(!runtime.LoadMany(owners,overflow) && entities.Count()==MaxInstances-1 && runtime.Instances().size()==MaxInstances-1 &&
        entities.Alive(original.Entity),"content capacity refusal published a partial multi-instance batch");
    auto aborted=runtime.PrepareLoad(owners,{source,{},false});Check(aborted && aborted.Value().Change->Ready() && entities.Count()==MaxInstances-1,
        "capacity refusal retained an author claim or adopted an unpublished member");
    const auto abortedHandle=aborted.Value().Handle;aborted.Value().Change->Abort();
    auto filled=runtime.Load(owners,source);Check(filled && filled.Value()!=abortedHandle && entities.Count()==MaxInstances &&
        !runtime.PrepareLoad(owners,{source,{},false}) && entities.Count()==MaxInstances,"aborted or refused instance capacity was reused incorrectly");
    TyeEcsEntityRefV1 reference{};Check(entities.GetRef(original.Entity,&reference)==0 && reference.High==original.Reference.High && reference.Low==original.Reference.Low,
        "capacity refusal changed an existing member's native reference");
    for(const auto handle:loaded.Value())Check(bool(runtime.Unload(owners,handle)),"retire retained capacity fixture member");
    Check(runtime.Unload(owners,filled.Value()) && entities.Count()==0,"content capacity fixture did not return all original members");
}
void TestEditRestore(){
    const std::array native{ecs::MakeComponentType<Config>(Definition::Type,Definition::Layout)};
    ecs::World entities(43,1,native);transform::World transforms(43,1);ecs_script::World scripts(43,1);
    auto script=::Type();Check(scripts.RegisterType(&script)==0,"register playback restore script owner");
    const ecs::EcsControlApi ecsApi{ecs::ReadApi(),ecs::WriteApi(),nullptr,&ecs::ReadEntities,ecs::QueryApi(),ecs::EntityRefApi(),ecs::AuthoringApi()};
    const transform::TransformControlApi transformApi{transform::Api(),nullptr,transform::AuthoringApi()};
    const ecs_script::EcsScriptControlApi scriptApi{ecs_script::Api(),nullptr,ecs_script::AuthoringApi()};
    TransformParticipant tr{&transformApi,&transforms,{}};ScriptParticipant sc{&scriptApi,&scripts,{}};
    const std::array participants{tr.Interface(),sc.Interface()};const std::array<TypeId,2> ports{MakeTypeId("tye.transform.command.propagate"),ecs_script::TickCommandPort};
    const auto fields=Adapter::Fields();const auto scriptFields=ScriptFields({script.Authoring->Fields,script.Authoring->FieldCount});
    const std::array bindings{Adapter::Binding(fields),TypeBinding{LocalTransformContract(std::span(ports).first(1)),1,nullptr,{}},
        TypeBinding{{42,1,99,RecordKind::Script,scriptFields,std::span(ports).last(1)},2,nullptr,{}}};
    const BorrowedOwners owners{&ecsApi,&entities,nullptr,bindings,ports,participants};SceneRuntime runtime(43,1);
    auto source=Source({811,2},bindings[0].Contract,.2f);auto loaded=runtime.Load(owners,source);Check(bool(loaded),"seed authored edit state");
    const std::vector<Instance> baseline(runtime.Instances().begin(),runtime.Instances().end());
    const auto root=FindMember(runtime.Find(loaded.Value())->Members,{1,1})->Entity;
    const auto child=FindMember(runtime.Find(loaded.Value())->Members,{1,2})->Entity;
    const Config runtimeValue{.8f,99};TyeEcsEntityV1 spawned{};
    Check(entities.QueueSetComponent(Definition::Type,root,&runtimeValue,sizeof(runtimeValue))==0 && entities.QueueDestroy(child)==0 &&
        entities.QueueCreate({},&spawned)==0 && entities.Commit()==0,"simulate runtime component, destruction and spawn");
    Check(scripts.Tick(ecs::ReadApi(),ecs::WriteApi(),&entities,&ecs::EntityRefApi())==0,"advance runtime scripts before stop");
    auto prepared=runtime.PrepareEditRestore(owners,baseline);Check(prepared && prepared.Value()->Ready() && entities.Alive(root) && entities.Alive(spawned) && ReadConfig(entities,root).Gain==.8f,
        "preparing stop restored or retired runtime data before adoption");
    prepared.Value()->Abort();Check(entities.Alive(root) && entities.Alive(spawned) && ReadConfig(entities,root).Gain==.8f,"aborting stop lost its runtime state or owner claim");
    prepared=runtime.PrepareEditRestore(owners,baseline);Check(bool(prepared),"retry aborted edit state restoration");prepared.Value()->Adopt();prepared.Value()->Finish();
    const auto restoredRoot=FindMember(runtime.Find(loaded.Value())->Members,{1,1})->Entity;
    const auto restoredChild=FindMember(runtime.Find(loaded.Value())->Members,{1,2})->Entity;
    TyeEcsEntityV1 parent{};TyeScriptInstanceInfoV1 state{};std::uint32_t needed=0;TyeScriptValueV1 reference{};
    Check(!entities.Alive(root) && !entities.Alive(child) && !entities.Alive(spawned) && entities.Count()==2 && ReadConfig(entities,restoredRoot).Gain==.2f && ReadConfig(entities,restoredRoot).Scratch==17 &&
        entities.Parent(restoredChild,&parent)==0 && Same(parent,restoredRoot) && scripts.ReadScope(&restoredRoot,1,&state,1,&needed)==0 && needed==1 &&
        Amount(scripts,state.Instance)==100 && scripts.ReadValue(state.Instance,2,&reference)==0 &&
        reference.Entity.High==FindMember(runtime.Find(loaded.Value())->Members,{1,2})->Reference.High && reference.Entity.Low==FindMember(runtime.Find(loaded.Value())->Members,{1,2})->Reference.Low,
        "stopping playback lost author values, hierarchy or remapped script references, or revived runtime identities");
    Check(runtime.Unload(owners,loaded.Value()) && entities.Count()==0 && scripts.Count()==0,"retire restored edit state through original owners");
}
Config ReadConfig(ecs::World& world,TyeEcsEntityV1 entity){
    struct Read {TyeEcsEntityV1 Entity;Config Value;bool Found=false;} state{entity,{},false};
    const auto code=world.VisitReadPage(Definition::Type,true,[](void* p,const TyeEcsEntityV1* ids,const void* rows,std::uint32_t count,std::uint32_t stride){
        auto& s=*static_cast<Read*>(p);
        for(unsigned i=0;i<count;++i)if(Same(ids[i],s.Entity)){std::memcpy(&s.Value,static_cast<const std::byte*>(rows)+i*stride,sizeof(s.Value));s.Found=true;}
        return std::uint32_t{1};
    },&state);
    Check(code==0 && state.Found,"read actual content component");return state.Value;
}
std::shared_ptr<ContentSource> Source(AssetId asset,const ContentTypeContract& config,float gain){
    auto source=std::make_shared<ContentSource>();source->Asset={asset,{}};source->Revision=1;
    ContentRecord cfg{config.Type,config.Version,config.Schema,RecordKind::Component,true,{{1,gain}}};
    ContentRecord rootScript{42,1,99,RecordKind::Script,true,{{1,100.f},{2,EntityReference{{1,2}}}}};
    ContentRecord childScript{42,1,99,RecordKind::Script,true,{{1,200.f},{2,EntityReference{{1,1}}}}};
    const TyeTransformTrsV3 root{{5,0,0},{0,0,0,1},{1,1,1}},child{{2,0,0},{0,0,0,1},{1,1,1}};
    source->Document.Entities={{{1,1}, {},"Root",{cfg,LocalTransformRecord(root),rootScript}},
        {{1,2},{1,1},"Child",{LocalTransformRecord(child),childScript}}};
    source->Document.Exemptions={{{1,1},Definition::Type}};return source;
}
void Test(){
    const std::array native{ecs::MakeComponentType<Config>(Definition::Type,Definition::Layout)};
    ecs::World entities(9,2,native);transform::World transforms(9,2);ecs_script::World scripts(9,2);
    auto script=::Type();Check(scripts.RegisterType(&script)==0,"register project script type");
    const ecs::EcsControlApi ecsApi{ecs::ReadApi(),ecs::WriteApi(),nullptr,&ecs::ReadEntities,ecs::QueryApi(),ecs::EntityRefApi(),ecs::AuthoringApi()};
    const transform::TransformControlApi transformApi{transform::Api(),nullptr,transform::AuthoringApi()};
    const ecs_script::EcsScriptControlApi scriptApi{ecs_script::Api(),nullptr,ecs_script::AuthoringApi()};
    TransformParticipant tr{&transformApi,&transforms,{}};ScriptParticipant sc{&scriptApi,&scripts,{}};
    const std::array participants{tr.Interface(),sc.Interface()};
    const std::array<TypeId,2> ports{MakeTypeId("tye.transform.command.propagate"),ecs_script::TickCommandPort};
    const auto fields=Adapter::Fields();const auto scriptFields=ScriptFields({script.Authoring->Fields,script.Authoring->FieldCount});
    const std::array bindings{Adapter::Binding(fields),TypeBinding{LocalTransformContract(std::span(ports).first(1)),1,nullptr,{}},
        TypeBinding{{42,1,99,RecordKind::Script,scriptFields,std::span(ports).last(1)},2,nullptr,{}}};
    BorrowedOwners owners{&ecsApi,&entities,nullptr,bindings,ports,participants};
    TyeEcsEntityV1 loose{};Check(entities.QueueCreate({},&loose)==0,"create World-owned entity");Config looseValue{.8f,77};
    Check(entities.QueueSetComponent(Definition::Type,loose,&looseValue,sizeof(looseValue))==0 && entities.Commit()==0,"commit World-owned entity");
    SceneRuntime runtime(9,2);
    const auto a=Source({101,1},bindings[0].Contract,.2f),b=Source({101,2},bindings[0].Contract,.4f);
    auto first=runtime.Load(owners,a),second=runtime.Load(owners,a),other=runtime.Load(owners,b);
    Check(first && second && other && entities.Count()==7 && scripts.Count()==6,"multi-scene load did not preserve World-owned entities");
    const auto firstRoot=FindMember(runtime.Find(first.Value())->Members,{1,1})->Entity;
    const auto secondRoot=FindMember(runtime.Find(second.Value())->Members,{1,1})->Entity;
    Check(!Same(firstRoot,secondRoot),"same source reused runtime entity identities");
    const auto& firstMembers=runtime.Find(first.Value())->Members;
    const auto* firstChild=FindMember(firstMembers,{1,2});
    TyeScriptInstanceInfoV1 info{};std::uint32_t count=0;
    Check(scripts.ReadScope(&firstRoot,1,&info,1,&count)==0 && count==1,"find first content script");
    TyeScriptValueV1 target{};Check(scripts.ReadValue(info.Instance,2,&target)==0 && target.Entity.High==firstChild->Reference.High && target.Entity.Low==firstChild->Reference.Low,"internal reference did not bind its own instance");
    TyeTransformTrsV3 pose{};const auto ta=transform_ecs::WorldApi(transform::Api());
    Check(ta.GetWorld(&transforms,&ecs::ReadApi(),&entities,firstChild->Entity,&pose)==0 && pose.Position.X==7,"composite content Transform was not prepared");
    Check(scripts.Tick(ecs::ReadApi(),ecs::WriteApi(),&entities,&ecs::EntityRefApi())==0,"tick loaded content");
    const auto firstScript=info.Instance;
    auto local=*FindRecord(*FindEntity(a->Document,{1,1}),Definition::Type);local.Fields[0].Value=.75f;
    Check(bool(runtime.EditComponent(owners,first.Value(),{1,1},local)),"edit exempt component");
    Check(Same(FindMember(runtime.Find(first.Value())->Members,{1,1})->Entity,firstRoot) && scripts.Alive(firstScript) && Amount(scripts,firstScript)==101,"local component edit reconstructed unrelated script state");
    const auto childEntity=FindMember(runtime.Find(first.Value())->Members,{1,2})->Entity;
    auto reversed=std::make_shared<ContentSource>(*a);reversed->Revision=11;
    reversed->Document.Entities[0].Parent={1,2};reversed->Document.Entities[1].Parent={};
    const auto startsBeforeParent=Started,discardsBeforeParent=Discarded;
    Check(runtime.ReplaceSource(owners,reversed,1) && Same(FindMember(runtime.Find(first.Value())->Members,{1,1})->Entity,firstRoot) &&
        Same(FindMember(runtime.Find(first.Value())->Members,{1,2})->Entity,childEntity) && scripts.Alive(firstScript) && Amount(scripts,firstScript)==101 &&
        Started==startsBeforeParent && Discarded==discardsBeforeParent &&
        ta.GetWorld(&transforms,&ecs::ReadApi(),&entities,firstRoot,&pose)==0 && pose.Position.X==7 &&
        ta.GetWorld(&transforms,&ecs::ReadApi(),&entities,childEntity,&pose)==0 && pose.Position.X==2,
        "valid hierarchy reversal recreated scripts, lost native identity, or failed Transform propagation");
    Check(runtime.ReplaceSource(owners,a,11) && scripts.ReadValue(firstScript,2,&target)==0 &&
        target.Entity.High==FindMember(runtime.Find(first.Value())->Members,{1,2})->Reference.High &&
        target.Entity.Low==FindMember(runtime.Find(first.Value())->Members,{1,2})->Reference.Low &&
        ta.GetWorld(&transforms,&ecs::ReadApi(),&entities,childEntity,&pose)==0 && pose.Position.X==7,
        "restoring an authored hierarchy lost local transforms or internal script references");
    auto updated=std::make_shared<ContentSource>(*a);updated->Revision=2;
    for(auto& entity:updated->Document.Entities)for(auto& record:entity.Records)if(record.Type==Definition::Type)record.Fields[0].Value=.6f;
    Check(bool(runtime.ReplaceSource(owners,updated,1)),"source update to all loaded instances");
    const auto nowFirst=FindMember(runtime.Find(first.Value())->Members,{1,1})->Entity;
    const auto nowSecond=FindMember(runtime.Find(second.Value())->Members,{1,1})->Entity;
    Check(ReadConfig(entities,nowFirst).Gain==.75f && ReadConfig(entities,nowSecond).Gain==.6f,"source update lost override/inheritance policy");
    Check(Same(nowFirst,firstRoot) && scripts.Alive(firstScript) && Amount(scripts,firstScript)==101,"ordinary source value update rebuilt an unchanged script or entity");
    Check(ReadConfig(entities,loose).Gain==.8f && ReadConfig(entities,loose).Scratch==77,"content publication changed World-owned state");
    const auto before=entities.Count();auto bad=std::make_shared<ContentSource>(*updated);bad->Revision=3;
    bad->Document.Exemptions.clear();
    Check(!runtime.ReplaceSource(owners,bad,2) && entities.Count()==before && entities.Alive(nowFirst),"used exemption removal changed live instances");
    bad=std::make_shared<ContentSource>(*updated);bad->Revision=3;
    for(auto& entity:bad->Document.Entities)for(auto& record:entity.Records)if(record.Type==TrsDefinition::Type)
        for(auto& field:record.Fields)if(field.Id==MakeTypeId("tye.transform.trs.Rotation.W"))field.Value=0.f;
    Check(!runtime.ReplaceSource(owners,bad,2) && entities.Alive(nowFirst) && ReadConfig(entities,nowFirst).Gain==.75f,"invalid owner values changed active ECS content");
    auto refusingParts=participants;
    refusingParts[1].Prepare=[](void*,const PreparedEcs&,std::span<const TyeEcsEntityV1>,std::span<const PreparedRecord>,std::span<const RemovedRecord>){return Result<void>::Failure("test.script_prepare_rejected","Final domain participant rejected its candidate.");};
    auto refusingOwners=owners;refusingOwners.Participants=refusingParts;
    auto late=std::make_shared<ContentSource>(*updated);late->Revision=3;
    for(auto& member:late->Document.Entities)for(auto& record:member.Records)if(record.Type==Definition::Type)record.Fields[0].Value=.65f;
    Check(!runtime.ReplaceSource(refusingOwners,late,2) && entities.Alive(nowFirst) && ReadConfig(entities,nowFirst).Gain==.75f &&
        ReadConfig(entities,nowSecond).Gain==.6f && runtime.Find(second.Value())->Source->Revision==2,
        "late domain failure did not abort the already prepared ECS and Transform owners");
    auto missing=owners;missing.AvailablePorts={};Check(!runtime.Load(missing,a) && entities.Count()==before,"missing commands were installed implicitly");
    auto combined=std::make_shared<ContentSource>(*updated);combined->Revision=3;
    std::uint32_t publications=0;const SourcePublication publication{&publications,[](void* p){++*static_cast<std::uint32_t*>(p);return Result<void>::Success();}};
    auto combinedLocal=local;combinedLocal.Fields[0].Value=2.f;
    Check(!runtime.ReplaceSource(owners,combined,2,publication,second.Value(),ComponentOverride{{1,1},combinedLocal}) && publications==0 &&
        runtime.Find(second.Value())->Source->Revision==2 && ReadConfig(entities,nowSecond).Gain==.6f,"invalid local candidate published a source exemption before validating the whole update");
    combinedLocal.Fields[0].Value=.85f;
    Check(bool(runtime.ReplaceSource(owners,combined,2,publication,second.Value(),ComponentOverride{{1,1},combinedLocal})) && publications==1 &&
        ReadConfig(entities,nowSecond).Gain==.85f && ReadConfig(entities,nowFirst).Gain==.75f,"combined source/local publication lost independent overrides");
    auto appended=std::make_shared<ContentSource>(*combined);appended->Revision=4;
    appended->Document.Entities.push_back({{1,3},{1,1},"Added child",{LocalTransformRecord({{1,0,0},{0,0,0,1},{1,1,1}})}});
    const auto liveScriptValue=Amount(scripts,firstScript);
    Check(bool(runtime.ReplaceSource(owners,appended,3)) && Same(FindMember(runtime.Find(first.Value())->Members,{1,1})->Entity,nowFirst) &&
        scripts.Alive(firstScript) && Amount(scripts,firstScript)==liveScriptValue,"adding a content member rebuilt existing scripts or ECS identities");
    const auto added=FindMember(runtime.Find(first.Value())->Members,{1,3})->Entity;
    auto removed=std::make_shared<ContentSource>(*combined);removed->Revision=5;
    Check(bool(runtime.ReplaceSource(owners,removed,4)) && !entities.Alive(added) && entities.Alive(nowFirst) && scripts.Alive(firstScript) &&
        Amount(scripts,firstScript)==liveScriptValue,"removing an appended member retired unrelated script state");
    const auto otherRoot=FindMember(runtime.Find(other.Value())->Members,{1,1})->Entity;
    Check(bool(runtime.Unload(owners,first.Value())) && !runtime.Find(first.Value()) && entities.Alive(nowSecond) && entities.Alive(otherRoot) && entities.Alive(loose),"content unload touched another instance");
    auto encoded=EncodeContentText(updated->Document);Check(bool(encoded),"save canonical source");
    auto reopened=DecodeContentText(encoded.Value());Check(reopened && reopened.Value()==DecodeContentText(EncodeContentText(reopened.Value()).Value()).Value(),"source did not survive restart encoding");
    Check(bool(runtime.Unload(owners,second.Value())) && bool(runtime.Unload(owners,other.Value())) && entities.Count()==1 && scripts.Count()==0,"content did not fully unload");
    auto owned=Source({201,1},bindings[0].Contract,.3f);owned->Document.Exemptions.clear();
    const LoadInput ownedInput{owned,{},true};auto ownedHandles=runtime.LoadMany(owners,std::span(&ownedInput,1));
    Check(bool(ownedHandles),"load saved World-owned content");
    const auto ownedHandle=ownedHandles.Value()[0];const auto ownedRoot=FindMember(runtime.Find(ownedHandle)->Members,{1,1})->Entity;
    auto ownedValue=*FindRecord(*FindEntity(owned->Document,{1,1}),Definition::Type);ownedValue.Fields[0].Value=.55f;
    Check(bool(runtime.EditWorldComponent(owners,ownedHandle,{1,1},ownedValue)) && runtime.Find(ownedHandle)->WorldOwned &&
        runtime.Find(ownedHandle)->Overrides.empty() && ReadConfig(entities,ownedRoot).Gain==.55f &&
        Same(ownedRoot,FindMember(runtime.Find(ownedHandle)->Members,{1,1})->Entity),"World-owned value edit lost ownership, identity or author value");
    const auto ownedChild=FindMember(runtime.Find(ownedHandle)->Members,{1,2})->Entity;
    TyeScriptInstanceInfoV1 rootState{},childState{};
    Check(scripts.ReadScope(&ownedRoot,1,&rootState,1,&count)==0 && count==1 &&
        scripts.ReadScope(&ownedChild,1,&childState,1,&count)==0 && count==1 &&
        scripts.Tick(ecs::ReadApi(),ecs::WriteApi(),&entities,&ecs::EntityRefApi())==0,"start scoped membership scripts");
    const auto originalScriptValue=Amount(scripts,rootState.Instance);const auto membershipStarts=Started,membershipDiscards=Discarded,membershipRetired=DestroyedStarted;
    const auto membershipBase=runtime.Find(ownedHandle)->Source;
    auto withoutDomains=std::make_shared<ContentSource>(*membershipBase);withoutDomains->Revision=21;
    std::erase_if(withoutDomains->Document.Entities[1].Records,[](const auto& record){return record.Kind==RecordKind::Script || record.Type==TrsDefinition::Type;});
    auto removedDomains=runtime.PrepareReassociate(owners,ownedHandle,withoutDomains,{},true);Check(bool(removedDomains),"prepare original domain membership removal");
    removedDomains.Value()->Adopt();removedDomains.Value()->Finish();
    Check(entities.Alive(ownedRoot) && entities.Alive(ownedChild) &&
        scripts.Alive(rootState.Instance) && !scripts.Alive(childState.Instance) && Amount(scripts,rootState.Instance)==originalScriptValue &&
        ta.GetLocal(&transforms,&ecs::ReadApi(),&entities,ownedChild,&pose)==TYE_TRANSFORM_MISSING_V3 &&
        Started==membershipStarts && Discarded==membershipDiscards && DestroyedStarted==membershipRetired+1,
        "removing Transform/script membership rebuilt native members or unrelated running scripts");
    auto restoreDomains=std::make_shared<ContentSource>(*membershipBase);restoreDomains->Revision=22;
    auto restoredDomains=runtime.PrepareReassociate(owners,ownedHandle,restoreDomains,{},true);Check(bool(restoredDomains),"prepare original domain membership restoration");
    restoredDomains.Value()->Adopt();restoredDomains.Value()->Finish();
    Check(entities.Alive(ownedRoot) && entities.Alive(ownedChild) &&
        scripts.Alive(rootState.Instance) && Amount(scripts,rootState.Instance)==originalScriptValue && !scripts.Alive(childState.Instance) &&
        scripts.ReadScope(&ownedChild,1,&childState,1,&count)==0 && count==1 &&
        ta.GetWorld(&transforms,&ecs::ReadApi(),&entities,ownedChild,&pose)==0 && pose.Position.X==7,
        "adding scoped domain records lost owner defaults, current entity mappings or retained script state");
    Check(bool(runtime.Unload(owners,ownedHandle)),"unload World-owned validation domain");
}
void TestPreparedAcrossWorlds(){
    const std::array native{ecs::MakeComponentType<Config>(Definition::Type,Definition::Layout)};
    ecs::World first(11,1,native),second(12,1,native);
    const ecs::EcsControlApi api{ecs::ReadApi(),ecs::WriteApi(),nullptr,&ecs::ReadEntities,ecs::QueryApi(),ecs::EntityRefApi(),ecs::AuthoringApi()};
    const auto fields=Adapter::Fields();const std::array bindings{Adapter::Binding(fields)};
    BorrowedOwners a{&api,&first,nullptr,bindings,{},{}},b{&api,&second,nullptr,bindings,{},{}};
    auto source=std::make_shared<ContentSource>();source->Asset={{500,1},{}};source->Revision=1;
    source->Document.Entities={{{1,1},{},"Shared",{Adapter::Capture(Config{.2f,0})}}};
    SceneRuntime worldA(11,1),worldB(12,1);
    auto loadedA=worldA.Load(a,source),loadedB=worldB.Load(b,source);Check(loadedA && loadedB,"seed two real World participants");
    const auto entityA=worldA.Find(loadedA.Value())->Members[0].Entity,entityB=worldB.Find(loadedB.Value())->Members[0].Entity;
    auto candidate=std::make_shared<ContentSource>(*source);candidate->Revision=2;candidate->Document.Entities[0].Records[0]=Adapter::Capture(Config{.7f,0});
    auto preparedA=worldA.PrepareSourceUpdate(a,candidate,1);Check(preparedA && preparedA.Value()->Ready(),"prepare first World before publishing the shared source");
    auto rejecting=bindings;rejecting[0].Stage=[](void*,const PreparedEcs&,const PreparedRecord&){return Result<void>::Failure("test.domain_rejected","Second World rejected its domain candidate.");};
    auto failedOwner=b;failedOwner.Types=rejecting;auto rejected=worldB.PrepareSourceUpdate(failedOwner,candidate,1);
    Check(!rejected && ReadConfig(first,entityA).Gain==.2f && ReadConfig(second,entityB).Gain==.2f &&
        worldA.Find(loadedA.Value())->Source->Revision==1 && !worldA.Dissolve(loadedA.Value()),"a partially prepared multi-World update changed live content or lost its claim");
    preparedA.Value()->Abort();
    auto readyA=worldA.PrepareSourceUpdate(a,candidate,1),readyB=worldB.PrepareSourceUpdate(b,candidate,1);
    Check(readyA && readyB && readyA.Value()->Ready() && readyB.Value()->Ready(),"aborted source update did not release every original owner");
    readyA.Value()->Adopt();readyB.Value()->Adopt();readyA.Value()->Finish();readyB.Value()->Finish();
    Check(ReadConfig(first,entityA).Gain==.7f && ReadConfig(second,entityB).Gain==.7f &&
        worldA.Find(loadedA.Value())->Source->Revision==2 && worldB.Find(loadedB.Value())->Source->Revision==2,
        "complete multi-World candidate adoption lost author values or source identity");
    Check(bool(worldA.Unload(a,loadedA.Value())) && bool(worldB.Unload(b,loadedB.Value())),"finished multi-World source candidate retained its author claim");
}
void TestStableWorldRoutes(){
    const std::array native{ecs::MakeComponentType<Config>(Definition::Type,Definition::Layout)};
    ecs::World entities(18,1,native);
    const ecs::EcsControlApi api{ecs::ReadApi(),ecs::WriteApi(),nullptr,&ecs::ReadEntities,ecs::QueryApi(),ecs::EntityRefApi(),ecs::AuthoringApi()};
    const auto fields=Adapter::Fields();const std::array bindings{Adapter::Binding(fields)};
    const BorrowedOwners owners{&api,&entities,nullptr,bindings,{},{}};
    auto source=std::make_shared<ContentSource>();source->Asset={{700,1},{}};source->Revision=1;
    source->Document.Entities={{{1,1},{},"Shared",{Adapter::Capture(Config{.2f,0})}}};source->Document.Exemptions={{{1,1},Definition::Type}};
    WorldContentSession session;session.Runtime=std::make_unique<SceneRuntime>(18,1);
    auto a=session.Runtime->Load(owners,source),b=session.Runtime->Load(owners,source);Check(a && b,"load stable author route instances");
    Check(bool(session.Runtime->EditComponent(owners,a.Value(),{1,1},Adapter::Capture(Config{.4f,0}))) &&
        bool(session.Runtime->EditComponent(owners,b.Value(),{1,1},Adapter::Capture(Config{.8f,0}))),"prepare independent route overrides");
    WorldContentBinding binding;binding.Document.Instances={{{8,2},source->Asset,{}},{{8,1},source->Asset,{}}};
    session.LinkedRoutes.emplace(IdKey({8,2}),a.Value());session.LinkedRoutes.emplace(IdKey({8,1}),b.Value());
    Check(bool(session.CopyWorldAuthorValues(binding)) && std::get<float>(binding.Document.Instances[0].Overrides[0].Record.Fields[0].Value)==.4f,
        "author route did not use the original instance identity");
    std::swap(binding.Document.Instances[0],binding.Document.Instances[1]);
    Check(bool(session.CopyWorldAuthorValues(binding)) && std::get<float>(binding.Document.Instances[0].Overrides[0].Record.Fields[0].Value)==.8f &&
        std::get<float>(binding.Document.Instances[1].Overrides[0].Record.Fields[0].Value)==.4f,"canonical World reordering assigned local overrides to another instance");
    session.LinkedRoutes.erase(IdKey({8,1}));
    Check(!session.CopyWorldAuthorValues(binding) && std::get<float>(binding.Document.Instances[0].Overrides[0].Record.Fields[0].Value)==.8f,
        "a missing stable author route changed the saved candidate");
    auto pending=session.Runtime->PrepareLoad(owners,{source,{},true});
    Check(pending && pending.Value().Change->Ready() && entities.Count()==2 && !session.Runtime->Find(pending.Value().Handle),
        "preparing an instance published its members before the author file could commit");
    Check(!session.Runtime->Unload(owners,a.Value()) && entities.Count()==2,"another lifecycle operation bypassed the prepared author claim");
    pending.Value().Change->Abort();
    auto adopted=session.Runtime->PrepareLoad(owners,{source,{},true});Check(adopted && adopted.Value().Change->Ready(),"aborted load retained an owner claim");
    const auto ownedHandle=adopted.Value().Handle;adopted.Value().Change->Adopt();adopted.Value().Change->Finish();
    Check(entities.Count()==3 && session.Runtime->Find(ownedHandle)->WorldOwned,"prepared load lost its World ownership at adoption");
    auto removal=session.Runtime->PrepareUnload(owners,ownedHandle);
    Check(removal && removal.Value()->Ready() && entities.Count()==3 && session.Runtime->Find(ownedHandle),"preparing unload retired live members before author publication");
    removal.Value()->Abort();
    auto retry=session.Runtime->PrepareUnload(owners,ownedHandle);Check(retry && retry.Value()->Ready(),"aborted unload retained an owner claim");
    retry.Value()->Adopt();retry.Value()->Finish();
    Check(entities.Count()==2 && !session.Runtime->Find(ownedHandle),"prepared unload did not retire exactly the selected instance");
    Check(bool(session.Runtime->Unload(owners,a.Value())) && bool(session.Runtime->Unload(owners,b.Value())) && entities.Count()==0,"stable route cleanup retained members");
}
void TestSourceAuthorProtocol(){
    const std::array native{ecs::MakeComponentType<Config>(Definition::Type,Definition::Layout)};
    ecs::World entities(15,1,native);
    const ecs::EcsControlApi api{ecs::ReadApi(),ecs::WriteApi(),[](void* p)noexcept->void*{return p;},&ecs::ReadEntities,ecs::QueryApi(),ecs::EntityRefApi(),ecs::AuthoringApi()};
    const auto fields=Adapter::Fields();const std::array bindings{Adapter::Binding(fields)};
    BorrowedOwners owners{&api,&entities,nullptr,bindings,{},{}};
    auto source=std::make_shared<ContentSource>();source->Asset={{700,1},{}};source->Revision=1;
    source->Document.Entities={{{1,1},{},"Author",{Adapter::Capture(Config{.2f,0})}}};
    WorldContentSession session;session.Runtime=std::make_unique<SceneRuntime>(15,1);session.Seeded=true;
    auto loaded=session.Runtime->Load(owners,source);Check(bool(loaded),"seed source author protocol owner");
    const auto entity=session.Runtime->Find(loaded.Value())->Members[0].Entity;
    const ModuleGenerationOwner provider{{3,1},2};WorldSourceAuthoring author;author.Initialize(session,{15,1},provider,41,73);
    auto candidate=source->Document;candidate.Entities[0].Records[0]=Adapter::Capture(Config{.6f,0});
    auto text=EncodeContentText(candidate);Check(bool(text),"encode source author candidate");
    ContentSourceOwners input;input.World={15,1};input.Provider=41;input.Gate={9,1};input.Ecs=&api;input.EcsInstance=&entities;
    ContentSourceCandidate bytes;bytes.AssetHigh=700;bytes.AssetLow=1;bytes.Text=text.Value().data();bytes.Bytes=text.Value().size();
    Check(!author.Prepare(input,bytes,bindings),"source API prepared without its original lifecycle gate");
    abi::ObjectQuiesceContext gate;gate.StructSize=sizeof(gate);gate.Owner=provider;gate.World={15,1};gate.Transaction=input.Gate;
    Check(author.BeginGate(gate)==1,"begin source author gate");
    auto foreign=input;foreign.Provider=42;
    Check(!author.Prepare(foreign,bytes,bindings),"source API accepted another Host provider namespace");
    auto prepared=author.Prepare(input,bytes,bindings);Check(prepared && author.Ready(prepared.Value()) && ReadConfig(entities,entity).Gain==.2f,
        "source API preparation changed its active World");
    const auto token=prepared.Value();Check(author.Abort(token)==1 && !author.Ready(token),"source API Abort did not retire its exact cookie");
    prepared=author.Prepare(input,bytes,bindings);Check(prepared && author.Adopt(prepared.Value())==1 &&
        ReadConfig(entities,entity).Gain==.6f && session.PublishedSources.size()==1,"source API adoption lost source propagation responsibility");
    Check(author.Finish(prepared.Value())==1 && author.EndGate(input.Gate)==1 && !author.Ready(prepared.Value()),"source API Finish/gate release retained a stale author transaction");
    candidate.Exemptions={{{1,1},Definition::Type}};text=EncodeContentText(candidate);Check(bool(text),"encode source exemption candidate");
    bytes.Text=text.Value().data();bytes.Bytes=text.Value().size();
    auto localRecord=Adapter::Capture(Config{.8f,0});std::string localText;json::AppendJson(localText,content_json::WriteRecord(localRecord));
    ContentSourceLocalChange local;local.World={15,1};local.Controller=73;local.Instance=loaded.Value().Value;
    local.ComponentType=Definition::Type;
    local.ExpectedRevision=session.Runtime->Find(loaded.Value())->Source->Revision;local.EntityHigh=1;local.EntityLow=1;local.ExpectedEntity=entity;
    local.Record=localText.data();local.Bytes=localText.size();bytes.Local=&local;
    gate.Transaction={10,1};input.Gate=gate.Transaction;Check(author.BeginGate(gate)==1,"prepare linked exemption author gate");
    local.Controller=74;Check(!author.Prepare(input,bytes,bindings),"source API accepted a reconstructed or foreign content controller");local.Controller=73;
    prepared=author.Prepare(input,bytes,bindings);Check(prepared && author.Adopt(prepared.Value())==1 && ReadConfig(entities,entity).Gain==.8f &&
        session.Runtime->Find(loaded.Value())->Overrides.size()==1 && session.Dirty,"source/local atomic adoption lost the World override save responsibility");
    Check(author.Finish(prepared.Value())==1 && author.EndGate(input.Gate)==1,"release combined source/local author scope");
    auto second= session.Runtime->Load(owners,session.Runtime->Find(loaded.Value())->Source);Check(bool(second),"load second source impact fixture instance");
    const auto secondEntity=session.Runtime->Find(second.Value())->Members[0].Entity;
    Check(bool(session.Runtime->EditComponent(owners,second.Value(),{1,1},Adapter::Capture(Config{.7f,0}))),"prepare independent source impact override");
    candidate.Exemptions.clear();text=EncodeContentText(candidate);Check(bool(text),"encode source exemption undo candidate");
    bytes.Text=text.Value().data();bytes.Bytes=text.Value().size();local.ExpectedRevision=session.Runtime->Find(loaded.Value())->Source->Revision;
    local.Action=ContentSourceLocalChange::Operation::ResetOverride;local.Record=nullptr;local.Bytes=0;
    gate.Transaction={11,1};input.Gate=gate.Transaction;Check(author.BeginGate(gate)==1,"prepare focused source override reset gate");
    auto pendingSave=author.Prepare(input,bytes,bindings);
    Check(!pendingSave && pendingSave.GetError().Code()=="content.world_save_pending","a new source update displaced an unresolved World override save");
    local.ComponentType=Definition::Type+1;
    Check(!author.Prepare(input,bytes,bindings) && ReadConfig(entities,entity).Gain==.8f,"invalid focused reset changed source association or native values");
    local.ComponentType=Definition::Type;session.Dirty=false;
    Check(!author.Prepare(input,bytes,bindings) && ReadConfig(entities,entity).Gain==.8f && ReadConfig(entities,secondEntity).Gain==.7f,
        "another instance's used exemption was lost by a focused source reset");
    std::array<ContentSourceImpact,128> impacts{};std::uint32_t impactCount=0;
    Check(author.Impacts(impacts.data(),impacts.size(),&impactCount) && impactCount==1 && impacts[0].Instance==second.Value().Value && impacts[0].Ordinal==2,
        "source impact report omitted or misidentified an independently overridden instance");
    Check(author.EndGate(input.Gate)==1 && !author.Impacts(impacts.data(),impacts.size(),&impactCount),"a released source gate exposed stale impact results");
    Check(bool(session.Runtime->EditComponent(owners,second.Value(),{1,1},Adapter::Capture(Config{.6f,0}))),"resolve second instance override explicitly");
    gate.Transaction={12,1};input.Gate=gate.Transaction;Check(author.BeginGate(gate)==1,"retry source reset after explicit impact resolution");
    prepared=author.Prepare(input,bytes,bindings);
    Check(prepared && author.Ready(prepared.Value()) && ReadConfig(entities,entity).Gain==.8f && author.Adopt(prepared.Value())==1 &&
        ReadConfig(entities,entity).Gain==.6f && session.Runtime->Find(loaded.Value())->Overrides.empty() && session.Runtime->Find(loaded.Value())->Source->Document.Exemptions.empty() && session.Dirty,
        "source exemption undo did not atomically reset its focused local override before source validation");
    Check(author.Finish(prepared.Value())==1 && author.EndGate(input.Gate)==1,"finish focused source override reset");
    Check(bool(session.Runtime->Unload(owners,loaded.Value())) && bool(session.Runtime->Unload(owners,second.Value())),"source protocol did not release original ECS ownership");
}
void TestContentSessionHandoff(){
    const std::array native{ecs::MakeComponentType<Config>(Definition::Type,Definition::Layout)};
    ecs::World entities(27,3,native);transform::World transforms(27,3);ecs_script::World scripts(27,3);
    auto script=::Type();Check(scripts.RegisterType(&script)==0,"register handoff script type");
    const ecs::EcsControlApi ecsApi{ecs::ReadApi(),ecs::WriteApi(),nullptr,&ecs::ReadEntities,ecs::QueryApi(),ecs::EntityRefApi(),ecs::AuthoringApi()};
    const transform::TransformControlApi transformApi{transform::Api(),nullptr,transform::AuthoringApi()};
    const ecs_script::EcsScriptControlApi scriptApi{ecs_script::Api(),nullptr,ecs_script::AuthoringApi()};
    TransformParticipant tr{&transformApi,&transforms,{}};ScriptParticipant sc{&scriptApi,&scripts,{}};
    const std::array participants{tr.Interface(),sc.Interface()};
    const std::array<TypeId,2> ports{MakeTypeId("tye.transform.command.propagate"),ecs_script::TickCommandPort};
    const auto fields=Adapter::Fields();const auto scriptFields=ScriptFields({script.Authoring->Fields,script.Authoring->FieldCount});
    auto config=Adapter::Binding(fields);config.RebuildAfterRestore=true;
    const std::array bindings{config,TypeBinding{LocalTransformContract(std::span(ports).first(1)),1,nullptr,{}},
        TypeBinding{{42,1,99,RecordKind::Script,scriptFields,std::span(ports).last(1)},2,nullptr,{}}};
    std::vector<ContentTypeContract> catalog;for(const auto& binding:bindings)catalog.push_back(binding.Contract);
    const BorrowedOwners owners{&ecsApi,&entities,nullptr,bindings,ports,participants};
    WorldContentSession original;original.Runtime=std::make_unique<SceneRuntime>(27,3);
    const auto source=Source({810,1},config.Contract,.2f);source->Name="共享 Scene";
    auto a=original.Runtime->Load(owners,source),b=original.Runtime->Load(owners,source);Check(a && b,"seed repeated Scene handoff");
    original.LinkedRoutes.emplace(IdKey({8,1}),a.Value());original.LinkedRoutes.emplace(IdKey({8,2}),b.Value());original.Seeded=true;
    auto changed=Adapter::Capture(Config{.8f,0});Check(bool(original.Runtime->EditComponent(owners,b.Value(),{1,1},changed)),"seed handoff local override");
    const auto root=original.Runtime->Find(a.Value())->Members[0].Entity;
    const auto transformView=transform_ecs::WorldApi(transform::Api());const TyeTransformTrsV3 runtimePose{{19,0,0},{0,0,0,1},{1,1,1}};
    Check(transformView.SetLocal(&transforms,&ecs::ReadApi(),&entities,root,&runtimePose)==0,"change owner runtime Transform before handoff");
    TyeScriptInstanceInfoV1 info{};std::uint32_t needed=0;Check(scripts.ReadScope(&root,1,&info,1,&needed)==0 && needed==1,"read original handoff script");
    Check(scripts.Tick(ecs::ReadApi(),ecs::WriteApi(),&entities,&ecs::EntityRefApi())==0,"tick handoff original scripts");
    const auto started=Started,discarded=Discarded;const auto scriptValue=Amount(scripts,info.Instance);
    WorldSourceAuthoring author;author.Initialize(original,{27,3},{{3,1},1},41,73);
    abi::ObjectQuiesceContext gate;gate.StructSize=sizeof(gate);gate.World={27,3};gate.Owner={{3,1},1};gate.Transaction={9,1};
    std::string bytes;abi::ObjectStateWriter writer{&bytes,[](void* raw,const void* data,std::size_t size)noexcept->std::uint32_t{
        try{static_cast<std::string*>(raw)->append(static_cast<const char*>(data),size);return 1;}catch(...){return 0;}}};abi::ModuleError error{};
    Check(!author.CaptureState(writer,&error) && author.BeginGate(gate),"handoff capture bypassed its original prepared gate");
    original.Dirty=true;Check(!author.CaptureState(writer,&error) && bytes.empty(),"handoff dropped an unsaved World edit");original.Dirty=false;
    Check(author.CaptureState(writer,&error) && author.EndGate(gate.Transaction) && !bytes.empty(),"capture settled original content controller");
    WorldContentSession restored;WorldSourceAuthoring replacement;replacement.Initialize(restored,{27,3},{{3,1},2},41,91);
    Check(replacement.RestoreState({bytes.data(),bytes.size()},catalog,ports,&error) && restored.RestorePending && restored.LinkedRoutes==original.LinkedRoutes &&
        entities.Count()==4 && scripts.Count()==4,"restore changed native domain members or lost repeated instance routes");
    Check(bool(restored.Runtime->RebuildRestoredBindings(owners)) && entities.Count()==4 && scripts.Alive(info.Instance) &&
        Amount(scripts,info.Instance)==scriptValue && Started==started && Discarded==discarded && ReadConfig(entities,root).Gain==.2f,
        "restored bindings recreated scripts, members or author state");
    TyeTransformTrsV3 retainedPose{};
    Check(transformView.GetLocal(&transforms,&ecs::ReadApi(),&entities,root,&retainedPose)==0 && retainedPose.Position.X==19,
        "content metadata handoff overwrote the original Transform owner's runtime state");
    const auto secondRoot=FindMember(restored.Runtime->Find(b.Value())->Members,{1,1})->Entity;
    Check(ReadConfig(entities,secondRoot).Gain==.8f,"restored derived component lost its local override");
    const auto next=restored.Runtime->Load(owners,source);
    if(!next)throw std::runtime_error("handoff next load: "+std::string(next.GetError().Code())+" "+std::string(next.GetError().Message()));
    Check(next.Value().Value>b.Value().Value,"restored instance counter reused an existing identity");
    auto parsed=scene_document::DecodeContentText(EncodeContentText(source->Document).Value());Check(bool(parsed),"handoff source remained portable");
    json::Json state(nullptr);std::string parseError;Check(json::Parser(bytes).Parse(state,parseError),"parse actual handoff fixture");
    const auto reject=[&](json::Json candidate){std::string text;json::AppendJson(text,candidate);WorldContentSession fresh;WorldSourceAuthoring owner;owner.Initialize(fresh,{27,3},{{3,1},3},41,99);
        Check(!owner.RestoreState({text.data(),text.size()},catalog,ports,&error) && !fresh.Runtime && entities.Count()==6,"rejected handoff changed live content or published partial metadata");};
    auto invalid=state;invalid.AsObject()->insert_or_assign("worldGeneration",scene_document::content_json::Number(4));reject(invalid);
    invalid=state;invalid.AsObject()->insert_or_assign("nextInstance",json::Json(std::string("2")));reject(invalid);
    invalid=state;invalid.AsObject()->insert_or_assign("routes",json::Json(json::Json::Array{}));reject(invalid);
    invalid=state;invalid.AsObject()->insert_or_assign("schemaVersion",scene_document::content_json::Number(99));reject(invalid);
    auto* instanceRows=state.AsObject()->at("instances").AsArray();
    instanceRows->at(0).AsObject()->at("members").AsArray()->at(0).AsObject()->insert_or_assign("reference",json::Json(std::string("00000000000000110000000000000022")));
    std::string staleBytes;json::AppendJson(staleBytes,state);WorldContentSession stale;
    Check(bool(RestoreContentSession(stale,{27,3},staleBytes,catalog,ports)) && !stale.Runtime->RebuildRestoredBindings(owners) &&
        scripts.Alive(info.Instance) && Amount(scripts,info.Instance)==scriptValue && entities.Count()==6,"stale member reference reconstructed or destroyed original native state");
    Check(bool(restored.Runtime->Unload(owners,a.Value())) && bool(restored.Runtime->Unload(owners,b.Value())) && bool(restored.Runtime->Unload(owners,next.Value())) &&
        entities.Count()==0 && scripts.Count()==0,"restored controller could not independently retire its original member domains");
}
void TestWorldOwnedSessionHandoff(){
    ecs::World entities(28,2);const ecs::EcsControlApi api{ecs::ReadApi(),ecs::WriteApi(),nullptr,&ecs::ReadEntities,ecs::QueryApi(),ecs::EntityRefApi(),ecs::AuthoringApi()};
    const BorrowedOwners owners{&api,&entities,nullptr,{},{},{}};
    auto source=std::make_shared<ContentSource>();source->Asset={{9,1},{}};source->Revision=1;source->Document.Entities={{{1,1},{},"Dissolved member",{}}};
    WorldContentSession original;original.Runtime=std::make_unique<SceneRuntime>(28,2);original.Seeded=true;
    const LoadInput owned{source,{},true};auto loaded=original.Runtime->LoadMany(owners,std::span(&owned,1));Check(bool(loaded),"seed World-owned handoff domain");
    original.WorldMappings[loaded.Value()[0].Value].emplace(IdKey({1,1}),AuthoredId{8,7});original.NextInstanceRequest=8;
    original.LastInstance.Request=7;original.LastInstance.Instance=loaded.Value()[0].Value;original.LastInstance.State=ContentInstanceOperationState::Completed;
    auto state=CaptureContentSession(original,{28,2});Check(bool(state),"capture dissolved member author mapping");
    WorldContentSession restored;WorldSourceAuthoring author;author.Initialize(restored,{28,2},{{3,1},2},41,99);abi::ModuleError error{};
    Check(author.RestoreState({state.Value().data(),state.Value().size()},{},{},&error) && restored.WorldMappings==original.WorldMappings &&
        restored.LastInstance.Controller==99 && restored.LastInstance.Owner==restored.Producer && restored.NextInstanceRequest==8,
        "World handoff lost dissolved author IDs, terminal receipt or operation counter");
    WorldContentBinding binding;Check(bool(restored.CopyWorldAuthorValues(binding)) && binding.Document.Loose.Entities[0].Id==AuthoredId{8,7},
        "restored dissolved member exported another persistent author identity");
    auto stale=restored.LastInstance;stale.Owner.CodeGeneration=1;
    Check(!restored.AcknowledgeInstance(&stale,&error) && restored.LastInstance.Request==7 &&
        restored.AcknowledgeInstance(&restored.LastInstance,&error),"an old controller receipt cleared new-generation metadata");
    Check(bool(restored.Runtime->RebuildRestoredBindings(owners)) && bool(restored.Runtime->Unload(owners,loaded.Value()[0])) && entities.Count()==0,
        "restored World-owned metadata did not retain its exact domain ownership");
}
void TestPreparedDerivedBindings(){
    const std::array native{ecs::MakeComponentType<Config>(Definition::Type,Definition::Layout)};ecs::World entities(44,1,native);
    const ecs::EcsControlApi api{ecs::ReadApi(),ecs::WriteApi(),+[](void* p)noexcept->void*{return p;},&ecs::ReadEntities,ecs::QueryApi(),ecs::EntityRefApi(),ecs::AuthoringApi()};
    struct Recipe {float Factor=1;bool Reject=false;} recipe;
    const auto fields=Adapter::Fields();auto binding=Adapter::Binding(fields);binding.RebuildAfterRestore=true;
    binding.Stage=+[](void* raw,const PreparedEcs& ecs,const PreparedRecord& input)->Result<void>{
        const auto& recipe=*static_cast<Recipe*>(raw);if(recipe.Reject)return Result<void>::Failure("fixture.dependency_rejected","Original derived adapter rejected its candidate.");
        auto decoded=Adapter::Decode(*input.Record);if(!decoded)return Result<void>::Failure(decoded.GetError());auto value=decoded.Value();value.Gain*=recipe.Factor;
        return ecs.Api->Set(ecs.World,ecs.Token,Definition::Type,input.Target->Entity,&value,sizeof(value))==TYE_ECS_OK_V1?Result<void>::Success():Result<void>::Failure("fixture.derived_set_rejected","Original ECS rejected its derived candidate.");
    };
    const std::array bindings{binding};const BorrowedOwners borrowed{&api,&entities,&recipe,bindings,{},{}};
    auto source=std::make_shared<ContentSource>();source->Asset={{844,1},{}};source->Revision=7;source->Document.Entities={{{1,1},{},"Derived member",{Adapter::Capture(Config{.2f,17})}}};
    WorldContentSession session;session.Runtime=std::make_unique<SceneRuntime>(44,1);session.Seeded=true;
    auto loaded=session.Runtime->Load(borrowed,source);Check(bool(loaded),"seed original derived member");const auto member=session.Runtime->Find(loaded.Value())->Members.front();
    WorldSourceAuthoring author;const ModuleGenerationOwner owner{{3,1},2};author.Initialize(session,{44,1},owner,41,99);
    abi::ObjectQuiesceContext gate;gate.StructSize=sizeof(gate);gate.Owner=owner;gate.World={44,1};gate.Transaction={991,1};Check(author.BeginGate(gate),"prepare exact derived author gate");
    ContentSourceOwners owners;owners.World={44,1};owners.Provider=41;owners.Gate=gate.Transaction;owners.Ecs=&api;owners.EcsInstance=&entities;
    recipe.Factor=3;auto wrong=owners;++wrong.Gate.Generation;
    Check(!author.PrepareDependencies(wrong,bindings,&recipe) && ReadConfig(entities,member.Entity).Gain==.2f,"foreign derived gate changed the live component");
    session.PendingInstance.emplace();
    Check(!author.PrepareDependencies(owners,bindings,&recipe) && !session.Runtime->HasPreparedAuthoring() && ReadConfig(entities,member.Entity).Gain==.2f,"derived dependency publication bypassed an original pending content request");
    session.PendingInstance.reset();
    auto candidate=author.PrepareDependencies(owners,bindings,&recipe);Check(candidate && author.Ready(candidate.Value()) && session.Runtime->HasPreparedAuthoring() && ReadConfig(entities,member.Entity).Gain==.2f && entities.Count()==1,
        "derived preparation published native data before adoption or lost its original claim");
    Check(author.Abort(candidate.Value()) && !session.Runtime->HasPreparedAuthoring() && ReadConfig(entities,member.Entity).Gain==.2f,"derived cancellation lost native data or the author claim");
    recipe.Reject=true;Check(!author.PrepareDependencies(owners,bindings,&recipe) && !session.Runtime->HasPreparedAuthoring() && ReadConfig(entities,member.Entity).Gain==.2f,"failed derived adapter retained an unpublished candidate");
    recipe.Reject=false;candidate=author.PrepareDependencies(owners,bindings,&recipe);Check(candidate && author.Adopt(candidate.Value()) && author.Finish(candidate.Value()),"retry and adopt original derived binding");
    TyeEcsEntityRefV1 reference{};Check(entities.GetRef(member.Entity,&reference)==0 && reference.High==member.Reference.High && reference.Low==member.Reference.Low &&
        Same(session.Runtime->Find(loaded.Value())->Members.front().Entity,member.Entity) && std::abs(ReadConfig(entities,member.Entity).Gain-.6f)<.00001f &&
        session.Runtime->Find(loaded.Value())->Source==source && source->Revision==7 && !session.Runtime->HasPreparedAuthoring() && !author.Adopt(candidate.Value()),
        "derived publication replaced a member/reference/source, revived a stale token or retained its claim");
    Check(author.EndGate(gate.Transaction) && session.Runtime->Unload(borrowed,loaded.Value()) && entities.Count()==0,"retire original derived author scope");
}
void TestDerivedComponentStagingOrder(){
    struct Slot{std::uint32_t Value=0;};constexpr TypeId slotType=599,slotLayout=1599;
    const std::array native{ecs::MakeComponentType<Config>(Definition::Type,Definition::Layout),ecs::MakeComponentType<Slot>(slotType,slotLayout)};ecs::World entities(47,1,native);
    const ecs::EcsControlApi api{ecs::ReadApi(),ecs::WriteApi(),nullptr,&ecs::ReadEntities,ecs::QueryApi(),ecs::EntityRefApi(),ecs::AuthoringApi()};
    const auto fields=Adapter::Fields();const std::array<FieldContract,1> slotFields{{{1,ValueKind::Uint32,0,0,true,"Slot"}}};
    const std::array bindings{TypeBinding{{slotType,1,1599,RecordKind::Component,slotFields,{},"Derived slot"},0,+[](void*,const PreparedEcs& ecs,const PreparedRecord& input)->Result<void>{
            const Slot slot{std::get<std::uint32_t>(input.Record->Fields[0].Value)};const Config renderer{.8f,17};
            return ecs.Api->Set(ecs.World,ecs.Token,599,input.Target->Entity,&slot,sizeof(slot))==0 && ecs.Api->Set(ecs.World,ecs.Token,Definition::Type,input.Target->Entity,&renderer,sizeof(renderer))==0?
                Result<void>::Success():Result<void>::Failure("fixture.derived_slot_rejected","The original ECS owner rejected a derived renderer slot.");
        },{slotType,slotLayout,1,sizeof(Slot)},false,true},Adapter::Binding(fields)};
    const BorrowedOwners owners{&api,&entities,nullptr,bindings,{},{}};SceneRuntime runtime(47,1);
    auto source=std::make_shared<ContentSource>();source->Asset={{847,1},{}};source->Revision=1;
    source->Document.Entities={{{1,1},{},"Derived renderer",{{slotType,1,1599,RecordKind::Component,true,{{1,std::uint32_t{4}}}},Adapter::Capture(Config{.2f,17})}}};
    CanonicalizeContent(source->Document);auto prepared=runtime.PrepareLoad(owners,{source,{},false});Check(prepared && prepared.Value().Change->Ready() && entities.Count()==0,"derived slot staging published a native renderer during preparation");
    prepared.Value().Change->Abort();Check(entities.Count()==0 && !runtime.HasPreparedAuthoring(),"derived slot cancellation retained an original native candidate");
    auto loaded=runtime.Load(owners,source);Check(loaded && entities.Count()==1 && ReadConfig(entities,runtime.Find(loaded.Value())->Members.front().Entity).Gain==.8f,
        "a normal component adapter overwrote its prepared derived renderer slot after staging");
    Check(runtime.Unload(owners,loaded.Value()) && entities.Count()==0,"retire derived slot renderer through the original ECS owner");
}
}
int main(){scenario::Test();scenario::TestMarkerDefaults();scenario::TestPreparedCapacity();scenario::TestEditRestore();scenario::TestPreparedAcrossWorlds();scenario::TestStableWorldRoutes();scenario::TestSourceAuthorProtocol();scenario::TestContentSessionHandoff();scenario::TestWorldOwnedSessionHandoff();scenario::TestPreparedDerivedBindings();scenario::TestDerivedComponentStagingOrder();Check(Pins==0,"content owner leaked script code pin");}
