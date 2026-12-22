#define main ProjectIdentityFixtureMain
#include "ProjectManagerIdentityTests.cpp"
#undef main
#include <Ecs/control/EcsWorld.hpp>
#include <SceneContent/include/Support/tye/scene_content/WorldContentSession.hpp>
#include <SceneContent/include/Support/tye/scene_content/SourceAuthoring.hpp>
#include <SceneContent/include/Support/tye/scene_content/ContentSourceProjection.hpp>

namespace {
struct HistoryConfig {float Gain=.25f;};
constexpr tye::TypeId ConfigType=44001,ConfigLayout=55001;
struct HistoryLinks {TyeEcsEntityRefV1 Child{},Outside{};};
constexpr tye::TypeId LinksType=44002,LinksLayout=55002;
HistoryLinks ReadLinks(tye::ecs::World& world,TyeEcsEntityV1 entity){
    struct Capture {TyeEcsEntityV1 Entity;HistoryLinks Value;bool Found=false;} capture{entity};
    const auto result=world.VisitReadPage(LinksType,true,[](void* raw,const TyeEcsEntityV1* ids,const void* data,std::uint32_t count,std::uint32_t stride){auto& value=*static_cast<Capture*>(raw);
        for(std::uint32_t i=0;i<count;++i)if(ids[i].Slot==value.Entity.Slot && ids[i].Generation==value.Entity.Generation){value.Value=*reinterpret_cast<const HistoryLinks*>(static_cast<const char*>(data)+i*stride);value.Found=true;}return 1u;},&capture);
    RequireIdentity(result==0 && capture.Found,"read actual duplicated entity references");return capture.Value;
}
float ReadGain(tye::ecs::World& world,TyeEcsEntityV1 entity){
    struct Value {TyeEcsEntityV1 Entity;float Gain=0;bool Found=false;} value{entity};
    const auto result=world.VisitReadPage(ConfigType,true,[](void* raw,const TyeEcsEntityV1* ids,const void* data,std::uint32_t count,std::uint32_t stride){auto& value=*static_cast<Value*>(raw);
        for(std::uint32_t i=0;i<count;++i)if(ids[i].Slot==value.Entity.Slot && ids[i].Generation==value.Entity.Generation){value.Gain=reinterpret_cast<const HistoryConfig*>(static_cast<const char*>(data)+i*stride)->Gain;value.Found=true;}return 1u;},&value);
    RequireIdentity(result==0 && value.Found,"read actual history component");return value.Gain;
}
}

int main(){
    using namespace tye;using namespace scene_content;
    IdentityFixture fixture;const auto session=fixture.Open();
    auto files=AuthorFileProvider;files.Context=&fixture.Owner;
    auto assets=AssetProvider;assets.Context=&fixture.Owner;
    const project::AuthoringAccess access{files,assets,session,{},{}};
    const std::string definitionText=R"({"schemaVersion":2,"name":"Lifecycle","validation":"safe","install":[],"optionalCommands":[],"commandPortDependencies":[],"entities":[],"instances":[]})";
    WorldContentBinding binding;binding.Path="Assets/Worlds/Lifecycle.world";
    binding.WorldAsset={9,9};
    fixture.Write(binding.Path,definitionText);binding.Definition=project::ParseWorldDocument(definitionText).Value();
    const std::array native{ecs::MakeComponentType<HistoryConfig>(ConfigType,ConfigLayout),ecs::MakeComponentType<HistoryLinks>(LinksType,LinksLayout)};ecs::World entities(31,1,native);
    const ecs::EcsControlApi api{ecs::ReadApi(),ecs::WriteApi(),nullptr,&ecs::ReadEntities,ecs::QueryApi(),ecs::EntityRefApi(),ecs::AuthoringApi()};
    const std::array<FieldContract,1> fields{{{1,ValueKind::Float32,0,0,true,"Gain"}}};
    const std::array<FieldContract,2> linkFields{{{1,ValueKind::Entity,0,0,true,"Child"},{2,ValueKind::Entity,0,0,true,"Outside"}}};
    const std::array catalog{ContentTypeContract{ConfigType,1,99,RecordKind::Component,fields,{},"Configuration",nullptr,
        +[](){return Result<ContentRecord>::Success({ConfigType,1,99,RecordKind::Component,true,{{1,.25f}}});}},
        ContentTypeContract{LinksType,1,100,RecordKind::Component,linkFields,{},"Links",nullptr,
        +[](){return Result<ContentRecord>::Success({LinksType,1,100,RecordKind::Component,true,{{1,EntityReference{}},{2,EntityReference{}}}});}}};
    const std::array bindings{TypeBinding{catalog[0],0,+[](void*,const PreparedEcs& ecs,const PreparedRecord& input){const HistoryConfig value{std::get<float>(input.Record->Fields[0].Value)};
        return ecs.Api->Set(ecs.World,ecs.Token,ConfigType,input.Target->Entity,&value,sizeof(value))==0?Result<void>::Success():Result<void>::Failure("test.history_component_rejected","History component candidate failed.");},{ConfigType,ConfigLayout,1,sizeof(HistoryConfig)}},
        TypeBinding{catalog[1],0,+[](void*,const PreparedEcs& ecs,const PreparedRecord& input){HistoryLinks value;
            for(const auto& field:input.Record->Fields){const auto local=std::get<EntityReference>(field.Value).Entity;
                const auto* member=local.IsValid()?FindMember(input.Members,local):nullptr;
                if(local.IsValid() && !member)return Result<void>::Failure("test.reference_missing","Prepared reference member is absent.");
                (field.Id==1?value.Child:value.Outside)=member?member->Reference:TyeEcsEntityRefV1{};}
            return ecs.Api->Set(ecs.World,ecs.Token,LinksType,input.Target->Entity,&value,sizeof(value))==0?Result<void>::Success():Result<void>::Failure("test.reference_rejected","Prepared references were rejected.");},{LinksType,LinksLayout,1,sizeof(HistoryLinks)}}};
    const BorrowedOwners owners{&api,&entities,nullptr,bindings,{},{}};
    WorldContentSession content;content.Runtime=std::make_unique<SceneRuntime>(31,1);
    WorldSourceAuthoring author;author.Initialize(content,{31,1},{{3,1},2},41,73);
    auto loose=std::make_shared<ContentSource>();loose->Asset={{9,9},{}};loose->Revision=1;
    loose->Document.Entities={{{8,8},{},"World-owned",{}}};binding.Document.Loose=loose->Document;
    const LoadInput owned{loose,{},true};auto initial=content.Runtime->LoadMany(owners,std::span(&owned,1));
    RequireIdentity(bool(initial),"seed the original World-owned domain");content.Seeded=true;
    RequireIdentity(bool(binding.SaveWorld(access)),"save the original World-owned domain");
    ContentDocument a,b;a.Entities={{{1,1},{},"A",{}},{{1,2},{1,1},"A child",{}}};b.Entities={{{2,1},{},"B",{}}};
    b.Entities[0].Records={{ConfigType,1,99,RecordKind::Component,true,{{1,.25f}}}};b.Exemptions={{{2,1},ConfigType}};
    auto assetA=CreateContentFile(access,"Assets/A.scene",a,catalog,{}),assetB=CreateContentFile(access,"Assets/B.scene",b,catalog,{});
    RequireIdentity(assetA && assetB,"create two actual Scene assets");
    auto sourceA=ReadContentSource(access,assetA.Value()),sourceB=ReadContentSource(access,assetB.Value());
    RequireIdentity(sourceA && sourceB,"read complete Scene source candidates");
    {
        ecs::World pendingEntities(46,1,native);auto pendingApi=api;pendingApi.GetWorld=+[](void* p)noexcept->void*{return p;};
        WorldContentSession pendingSession;pendingSession.Runtime=std::make_unique<SceneRuntime>(46,1);pendingSession.Seeded=true;
        WorldSourceAuthoring pendingAuthor;pendingAuthor.Initialize(pendingSession,{46,1},{{3,1},2},41,99);
        const auto path="Assets/Worlds/PreparedLoad.world";fixture.Write(path,definitionText);auto observation=ObservedFile::Read(access,path);RequireIdentity(bool(observation),"observe original prepared-load World");
        ContentSourceOwners originalOwners;originalOwners.World={46,1};originalOwners.Provider=41;originalOwners.Gate={991,1};originalOwners.Ecs=&pendingApi;originalOwners.EcsInstance=&pendingEntities;
        abi::ObjectQuiesceContext gate;gate.StructSize=sizeof(gate);gate.Owner=pendingSession.Producer;gate.World={46,1};gate.Transaction=originalOwners.Gate;
        RequireIdentity(pendingAuthor.BeginGate(gate),"prepare exact instance author gate");
        const auto text=EncodeContentText(sourceA.Value().Source->Document).Value();ContentInstanceIntent intent;intent.Controller=99;intent.ControllerOwner=pendingSession.Producer;
        intent.ExpectedHistoryRevision=pendingSession.History.Revision();std::strcpy(intent.SourcePath,"Assets/A.scene");
        ContentSourceCandidate input;input.AssetHigh=assetA.Value().Asset.High;input.AssetLow=assetA.Value().Asset.Low;input.Text=text.data();input.Bytes=text.size();input.Instance=&intent;input.WorldText=definitionText.data();input.WorldBytes=definitionText.size();
        auto foreign=originalOwners;++foreign.Gate.Generation;
        RequireIdentity(!pendingAuthor.PrepareInstance(foreign,input,access,bindings) && pendingEntities.Count()==0,"instance candidate accepted a foreign owner gate");
        auto prepared=pendingAuthor.PrepareInstance(originalOwners,input,access,bindings);RequireIdentity(prepared && pendingAuthor.Ready(prepared.Value()) && pendingEntities.Count()==0 && pendingSession.LinkedRoutes.empty(),"instance preparation published members or routes before the World file");
        std::string publication;abi::ModuleError error{};const auto capture=+[](void* raw,const char* text,std::uint64_t bytes)noexcept->std::uint32_t{try{static_cast<std::string*>(raw)->assign(text,bytes);return 1;}catch(...){return 0;}};
        RequireIdentity(pendingAuthor.Publication(prepared.Value(),&publication,capture,&error) && DecodeWorldContent(project::ParseWorldDocument(publication).Value()).Value().Instances.size()==1 &&
            pendingAuthor.Abort(prepared.Value()) && pendingEntities.Count()==0 && pendingSession.History.UndoCount()==0 && !pendingSession.Runtime->HasPreparedAuthoring() &&
            ObservedFile::Read(access,path).Value().Bytes==definitionText,"aborted instance publication changed original World/native state or retained the author claim");
        prepared=pendingAuthor.PrepareInstance(originalOwners,input,access,bindings);RequireIdentity(prepared && pendingAuthor.Publication(prepared.Value(),&publication,capture,&error),"retry original prepared instance after cancellation");
        RequireIdentity(observation.Value().Prepare(publication) && observation.Value().Commit().Value().Status==project::abi::AuthorFileWriteStatus::Committed && pendingEntities.Count()==0,
            "original World file publication adopted runtime members before the original owner");
        RequireIdentity(pendingAuthor.Adopt(prepared.Value()) && pendingAuthor.Finish(prepared.Value()) && pendingEntities.Count()==2 && pendingSession.LinkedRoutes.size()==1 && pendingSession.History.UndoCount()==1 &&
            pendingSession.LastInstance.Instance && !pendingSession.Runtime->HasPreparedAuthoring() && !pendingAuthor.Adopt(prepared.Value()),"prepared instance adoption lost route/history/receipt or revived an expired token");
        const auto instance=pendingSession.Runtime->Instances().front();TyeEcsEntityV1 parent{};
        RequireIdentity(pendingEntities.Parent(instance.Members[1].Entity,&parent)==0 && parent.Slot==instance.Members[0].Entity.Slot && parent.Generation==instance.Members[0].Entity.Generation &&
            pendingAuthor.EndGate(gate.Transaction) && observation.Value().Close(),"prepared instance lost internal parenting or original gate/file cleanup");
        const BorrowedOwners pendingOwners{&pendingApi,&pendingEntities,nullptr,bindings,{},{}};
        RequireIdentity(pendingSession.Runtime->Unload(pendingOwners,instance.Handle) && pendingEntities.Count()==0,"retire prepared instance through the original ECS owner");
    }
    {
        auto prefab=b;prefab.Kind=Prefab;prefab.Primary={2,1};prefab.Entities.push_back({{3,1},{},"Explicit extra root",{}});
        prefab.Entities[0].Records.push_back({LinksType,1,100,RecordKind::Component,true,{{1,EntityReference{{3,1}}},{2,EntityReference{}}}});
        prefab.Exemptions.push_back({{2,1},LinksType});
        auto asset=CreateContentFile(access,"Assets/Explicit.prefab",prefab,catalog,{});RequireIdentity(bool(asset),"create a real primary/explicit-members Prefab");
        auto source=ReadContentSource(access,asset.Value());RequireIdentity(bool(source),"read original Prefab source owner");
        const auto before=entities.Count();auto rejectedOwners=owners;
        rejectedOwners.ValidateWorld=+[](void*,std::span<const ContentDocument* const> documents){
            const auto explicitMembers=std::count_if(documents.begin(),documents.end(),[](const auto* document){return document && document->Kind==Prefab && document->Entities.size()==2;});
            return explicitMembers?Result<void>::Failure("fixture.project_role_conflict","The original project rejected the complete candidate domain set."):Result<void>::Success();};
        const auto worldBefore=ObservedFile::Read(access,binding.Path).Value().Bytes;auto rejected=content.LoadScene(rejectedOwners,binding,source.Value().Source,access);
        RequireIdentity(!rejected && rejected.GetError().Code()=="fixture.project_role_conflict" && entities.Count()==before && binding.Document.Instances.empty() && !content.Runtime->HasPreparedAuthoring() && ObservedFile::Read(access,binding.Path).Value().Bytes==worldBefore,"project-wide candidate rejection published native members, World text or retained the original claim");
        auto one=content.LoadScene(owners,binding,source.Value().Source,access),two=content.LoadScene(owners,binding,source.Value().Source,access);
        RequireIdentity(one && two && one.Value()!=two.Value() && entities.Count()==before+4 && binding.Document.Instances.size()==2,"Prefab World load did not preserve independent explicit member domains");
        RequireIdentity(content.Runtime->Find(one.Value())->Source->Document.Primary==prefab.Primary && content.Runtime->Find(one.Value())->Members.front().Entity.Slot!=content.Runtime->Find(two.Value())->Members.front().Entity.Slot,"repeated Prefab reused an entity mapping or lost the primary identity");
        RequireIdentity(content.UnloadScene(owners,binding,one.Value(),access) && entities.Count()==before+2 && content.Runtime->Find(two.Value()) && content.UnloadScene(owners,binding,two.Value(),access) && entities.Count()==before && binding.Document.Instances.empty(),"Prefab independent unload changed another instance or leaked explicit members");
        ContentDocument parent;parent.Entities={{{11,1},{},"Parent local",{}}};parent.References={{{12,1},asset.Value(),{}},{{12,2},asset.Value(),{}}};
        auto parentAsset=CreateContentFile(access,"Assets/Composed.scene",parent,catalog,{});RequireIdentity(bool(parentAsset),"create original composed Scene source for native member staging");auto composed=ReadComposedContentSource(access,parentAsset.Value());RequireIdentity(bool(composed),"prepare immutable composed source through original PM inputs");
        auto loaded=content.LoadScene(owners,binding,composed.Value(),access);RequireIdentity(loaded && entities.Count()==before+5 && content.Runtime->Find(loaded.Value())->Source->Composition && content.Runtime->Find(loaded.Value())->Members.size()==5,"resolved nested content did not stage all independent members in the original ECS transaction");
        content.RebindRequested=false;auto captured=CaptureContentSession(content,{31,1});RequireIdentity(bool(captured),"capture resolved nested sources with original closed input provenance");WorldContentSession restored;
        RequireIdentity(RestoreContentSession(restored,{31,1},captured.Value(),catalog,{}) && restored.Runtime && restored.Runtime->Find(loaded.Value()) && restored.Runtime->Find(loaded.Value())->Source->Composition && restored.Runtime->Find(loaded.Value())->Source->Composition->Origins.size()==5 && AuthoredContent(*restored.Runtime->Find(loaded.Value())->Source).References.size()==2 && restored.Runtime->Find(loaded.Value())->Members.size()==5,"nested state handoff lost original source inputs, origins, references or native member identities");
        json::Json state(nullptr);std::string parseError;RequireIdentity(json::Parser(captured.Value()).Parse(state,parseError),"parse actual nested state handoff for rejection checks");
        auto legacy=state;legacy.AsObject()->insert_or_assign("schemaVersion",json::Json(json::Json::Number{5,"5"}));std::string oldText;json::AppendJson(oldText,legacy);WorldContentSession denied;
        RequireIdentity(!RestoreContentSession(denied,{31,1},oldText,catalog,{}) && !denied.Runtime && !denied.Seeded,"old content state schema was accepted without original nested provenance");
        auto invalidState=state;auto* rows=invalidState.AsObject()->at("instances").AsArray();auto target=std::find_if(rows->begin(),rows->end(),[](const auto& row){const auto* value=json::Find(*row.AsObject(),"composition");return value && value->AsArray();});RequireIdentity(target!=rows->end(),"captured nested instance omitted its input closure");
        auto* inputs=target->AsObject()->at("composition").AsArray();inputs->pop_back();std::string broken;json::AppendJson(broken,invalidState);
        RequireIdentity(!RestoreContentSession(denied,{31,1},broken,catalog,{}) && !denied.Runtime && !denied.Seeded,"incomplete nested input closure published a partial restored controller");
        auto standalone=content.LoadScene(owners,binding,source.Value().Source,access);RequireIdentity(bool(standalone),"load the same changed leaf as an independent original source");
        const auto nestedEntity=FindMember(content.Runtime->Find(loaded.Value())->Members,ComposedMemberId({12,1},{2,1}))->Entity;const auto directEntity=FindMember(content.Runtime->Find(standalone.Value())->Members,{2,1})->Entity;
        auto changedLeaf=prefab;changedLeaf.Entities[0].Records[0].Fields[0].Value=.75f;
        auto projection=ProjectSourceClosure(content.Runtime->Instances(),asset.Value(),changedLeaf,[&](AssetReference asset,std::uint64_t expected)->Result<ContentDocument>{auto original=ReadContentSource(access,asset);if(!original)return Result<ContentDocument>::Failure(original.GetError());if(expected && original.Value().Source->Revision!=expected)return Result<ContentDocument>::Failure("fixture.source_stale","The original source observation changed.");return Result<ContentDocument>::Success(original.Value().Source->Document);});
        RequireIdentity(projection && projection.Value().Roots.size()==2 && projection.Value().ExpectedRevision==source.Value().Source->Revision,"leaf update projection omitted dependent root instances or lost the original raw source revision");
        auto sourceUpdate=content.Runtime->PrepareSourceUpdates(owners,projection.Value().Roots);RequireIdentity(sourceUpdate && sourceUpdate.Value()->Ready() && ReadGain(entities,nestedEntity)==.25f && ReadGain(entities,directEntity)==.25f,"source closure preparation published partial native component values");sourceUpdate.Value()->Abort();sourceUpdate.Value().reset();
        RequireIdentity(!content.Runtime->HasPreparedAuthoring() && ReadGain(entities,nestedEntity)==.25f && ReadGain(entities,directEntity)==.25f,"source closure abort retained a claim or changed an original member");
        sourceUpdate=content.Runtime->PrepareSourceUpdates(owners,projection.Value().Roots);RequireIdentity(sourceUpdate && sourceUpdate.Value()->Ready(),"source closure did not retry after original owner abort");sourceUpdate.Value()->Adopt();sourceUpdate.Value()->Finish();sourceUpdate.Value().reset();
        RequireIdentity(ReadGain(entities,nestedEntity)==.75f && ReadGain(entities,directEntity)==.75f && FindMember(content.Runtime->Find(loaded.Value())->Members,ComposedMemberId({12,1},{2,1}))->Entity.Slot==nestedEntity.Slot,"one source closure adoption failed to update both dependent/direct instances or replaced original member identities");
        const auto nestedId=ComposedMemberId({12,1},{2,1});const auto originalRoot=content.Runtime->Find(loaded.Value())->Source;
        auto links=*FindRecord(*FindEntity(originalRoot->Document,nestedId),LinksType);
        auto mapped=EditOriginComponent(*originalRoot,nestedId,links,false);
        RequireIdentity(mapped && std::get<EntityReference>(FindRecord(*FindEntity(*FindSourceDocument(*mapped.Value(),asset.Value()),{2,1}),LinksType)->Fields[0].Value).Entity==AuthoredId{3,1},"nested source component did not restore its original internal entity reference");
        links.Fields[0].Value=EntityReference{ComposedMemberId({12,2},{3,1})};
        RequireIdentity(!EditOriginComponent(*originalRoot,nestedId,links,false),"nested source component introduced a reference into another repeated content domain");
        const auto beforeCrossDomain=ObservedFile::Read(access,binding.Path).Value().Bytes;
        const auto localCross=EditLocalComponent(originalRoot->Document,{},nestedId,links);RequireIdentity(bool(localCross),"prepare structurally valid cross-domain override rejection input");
        auto referenceLoad=content.Runtime->PrepareReassociate(owners,loaded.Value(),originalRoot,localCross.Value(),false);
        RequireIdentity(!referenceLoad && referenceLoad.GetError().Code()=="content.override_reference_domain" && ObservedFile::Read(access,binding.Path).Value().Bytes==beforeCrossDomain && !content.Runtime->HasPreparedAuthoring() && entities.Alive(nestedEntity),"cross-domain World override published native members, a World file or an author claim");
        auto crossState=state;auto* crossInstances=crossState.AsObject()->at("instances").AsArray();auto crossInstance=std::find_if(crossInstances->begin(),crossInstances->end(),[](const auto& row){const auto* value=json::Find(*row.AsObject(),"composition");return value && value->AsArray();});
        crossInstance->AsObject()->insert_or_assign("overrides",json::Json(json::Json::Array{json::Json(json::Json::Object{{"entity",session_state::Id(nestedId)},{"record",content_json::WriteRecord(links)}})}));
        std::string crossText;json::AppendJson(crossText,crossState);WorldContentSession referenceDenied;auto rejectedRestore=RestoreContentSession(referenceDenied,{31,1},crossText,catalog,{});
        RequireIdentity(!rejectedRestore && rejectedRestore.GetError().Code()=="content.override_reference_domain" && !referenceDenied.Runtime && !referenceDenied.Seeded,"cross-domain override handoff published a partially restored content controller");
        auto originValue=*FindRecord(*FindEntity(originalRoot->Document,nestedId),ConfigType);originValue.Fields[0].Value=.85f;
        auto originCandidate=EditOriginComponent(*originalRoot,nestedId,originValue,false);
        RequireIdentity(originCandidate && AuthoredContent(*originCandidate.Value())==parent && FindSourceDocument(*originCandidate.Value(),asset.Value())->References.empty(),"origin edit flattened or rewrote an original parent source");
        const auto text=EncodeContentText(*FindSourceDocument(*originCandidate.Value(),asset.Value())).Value();
        ContentResourcePrepareApi resources;resources.Context=const_cast<project::AuthoringAccess*>(&access);
        resources.ReadSource=+[](void* raw,const ContentSourceReadRequest* request,void* context,ContentSourceTextCapture capture,abi::ModuleError* error)noexcept->std::uint32_t{
            try{auto source=ReadContentSource(*static_cast<project::AuthoringAccess*>(raw),{{request->AssetHigh,request->AssetLow},{}});if(!source || (request->ExpectedRevision && request->ExpectedRevision!=source.Value().Source->Revision))return 0;
                return capture(context,source.Value().File.Bytes.data(),source.Value().File.Bytes.size(),source.Value().Source->Revision,error);}catch(...){return 0;}};
        auto authorApi=api;authorApi.GetWorld=+[](void* raw)noexcept->void*{return raw;};
        ContentSourceOwners sourceOwners;sourceOwners.World={31,1};sourceOwners.Provider=41;sourceOwners.Gate={992,1};sourceOwners.Ecs=&authorApi;sourceOwners.EcsInstance=&entities;sourceOwners.Resources=&resources;
        abi::ObjectQuiesceContext gate;gate.StructSize=sizeof(gate);gate.Owner=content.Producer;gate.World={31,1};gate.Transaction=sourceOwners.Gate;
        RequireIdentity(author.BeginGate(gate),"begin original nested source author gate");
        auto localValue=originValue;localValue.Fields[0].Value=.95f;std::string localText;json::AppendJson(localText,content_json::WriteRecord(localValue));
        ContentSourceLocalChange local;local.World={31,1};local.Controller=73;local.Instance=loaded.Value().Value;local.ExpectedRevision=originalRoot->Revision;local.EntityHigh=nestedId.High;local.EntityLow=nestedId.Low;local.ExpectedEntity=nestedEntity;local.ComponentType=ConfigType;local.Record=localText.data();local.Bytes=localText.size();
        ContentSourceCandidate candidate;candidate.AssetHigh=asset.Value().Asset.High;candidate.AssetLow=asset.Value().Asset.Low;candidate.Text=text.data();candidate.Bytes=text.size();candidate.Local=&local;
        auto prepared=author.Prepare(sourceOwners,candidate,bindings);RequireIdentity(prepared && author.Ready(prepared.Value()) && ReadGain(entities,nestedEntity)==.75f && author.Abort(prepared.Value()) && !content.Runtime->HasPreparedAuthoring(),"nested source/local prepare or Abort published members or retained the native claim");
        local.ExpectedRevision=ContentDependencyRevision(*originalRoot,asset.Value().Asset);
        RequireIdentity(!author.Prepare(sourceOwners,candidate,bindings) && ReadGain(entities,nestedEntity)==.75f,"raw leaf revision was accepted as the focused original root revision");local.ExpectedRevision=originalRoot->Revision;
        prepared=author.Prepare(sourceOwners,candidate,bindings);RequireIdentity(prepared && author.Adopt(prepared.Value()) && author.Finish(prepared.Value()) && author.EndGate(gate.Transaction) && content.Dirty && ReadGain(entities,nestedEntity)==.95f && ReadGain(entities,directEntity)==.85f,"nested source/local adoption lost its focused override, independent source update or original World save responsibility");
        RequireIdentity(content.Runtime->Find(loaded.Value())->Overrides.size()==1 && content.RetryPendingWorldSave(binding,access),"nested source/local adoption failed to save only the focused World override");
        struct RequestCapture {AssetReference Asset;std::uint64_t Revision=0,LocalRevision=0;ContentDocument Document;};RequestCapture copied;
        ContentPublishApi publisher;publisher.Context=&copied;publisher.Submit=+[](void* raw,const ContentPublishRequest* request,ContentPublishTicket* ticket,abi::ModuleError*)noexcept->std::uint32_t{
            try{auto document=DecodeContentText({request->Candidate.Text,static_cast<std::size_t>(request->Candidate.Bytes)});if(!document || !request->Candidate.Local)return 0;auto& value=*static_cast<RequestCapture*>(raw);value.Asset={{request->Candidate.AssetHigh,request->Candidate.AssetLow},{}};value.Revision=request->ExpectedRevision;value.LocalRevision=request->Candidate.Local->ExpectedRevision;value.Document=std::move(document).Value();*ticket={17,41};return 1;}catch(...){return 0;}};
        const auto live=content.Runtime->Find(loaded.Value());const auto targetState=content.DomainState(*live,content.WorldMappings);
        RequireIdentity(content.SubmitSourceHistory(&publisher,{31,1},loaded.Value(),targetState,{nestedId,ConfigType},content.History,false) && copied.Asset==asset.Value() && copied.Document==*FindSourceDocument(*live->Source,asset.Value()) && copied.Revision==ContentDependencyRevision(*live->Source,asset.Value().Asset) && copied.LocalRevision==live->Source->Revision,"nested source history submitted an expanded root, wrong original source or wrong raw/root revision");
        content.SourceTicket={};content.PublicationHistory.reset();content.PublicationIsHistoryReplay=false;
        local.ExpectedRevision=live->Source->Revision;local.Action=ContentSourceLocalChange::Operation::ResetOverride;local.Record=nullptr;local.Bytes=0;
        sourceOwners.Gate={993,1};gate.Transaction=sourceOwners.Gate;RequireIdentity(author.BeginGate(gate),"prepare nested focused override reset gate");
        prepared=author.Prepare(sourceOwners,candidate,bindings);RequireIdentity(prepared && author.Adopt(prepared.Value()) && author.Finish(prepared.Value()) && author.EndGate(gate.Transaction) && ReadGain(entities,nestedEntity)==.85f && content.Runtime->Find(loaded.Value())->Overrides.empty() && content.RetryPendingWorldSave(binding,access),"nested focused reset failed to retain inherited value, clear its original override or finish World persistence");
        ContentHistoryEdit nestedHistory{content.DomainRoute(loaded.Value()),ContentDomainState{originalRoot,{},false,{}},content.DomainState(*content.Runtime->Find(loaded.Value()),content.WorldMappings),"Nested source update",0};nestedHistory.PublishesSource=true;nestedHistory.Focus={nestedId,ConfigType};
        auto nextHistory=content.History.PreparePush(std::move(nestedHistory));RequireIdentity(bool(nextHistory),"retain original before/after source closures in nested source history");content.History=std::move(nextHistory).Value();content.RebindRequested=false;
        auto historyState=CaptureContentSession(content,{31,1});WorldContentSession historyRestored;
        RequireIdentity(historyState && RestoreContentSession(historyRestored,{31,1},historyState.Value(),catalog,{}) && historyRestored.History.Next(false) && historyRestored.History.Next(false)->PublishesSource && historyRestored.History.Next(false)->Before->Source->Composition && historyRestored.History.Next(false)->After->Source->Composition && FindSourceOrigin(*historyRestored.History.Next(false)->After->Source,nestedId)->Source==asset.Value(),"nested source history handoff lost its original input closures or originating member identity");
        RequireIdentity(content.UnloadScene(owners,binding,loaded.Value(),access) && content.UnloadScene(owners,binding,standalone.Value(),access) && entities.Count()==before && binding.Document.Instances.empty(),"resolved nested member unload leaked or replaced unrelated original ECS members");
        auto cleared=content.History.PrepareClear(content.History.Revision());RequireIdentity(bool(cleared),"clear only owned Prefab fixture history");content.History=std::move(cleared).Value();
    }
    auto first=content.LoadScene(owners,binding,sourceA.Value().Source,access);
    auto second=content.LoadScene(owners,binding,sourceA.Value().Source,access);
    RequireIdentity(first && second && first.Value()!=second.Value() && entities.Count()==5 && binding.Document.Instances.size()==2,
        "repeated Scene load did not publish independent members and persistent routes");
    const auto secondEntity=content.Runtime->Find(second.Value())->Members[0].Entity;
    const auto firstEntity=content.Runtime->Find(first.Value())->Members[0].Entity;
    const std::array ownershipEntities{firstEntity,secondEntity,TyeEcsEntityV1{32,1,1,1},firstEntity};
    std::array<EntityAssociation,4> ownership;
    RequireIdentity(content.ReadOwnership(ownershipEntities.data(),ownership.data(),ownership.size())==1 &&
        ownership[0].Instance==first.Value().Value && ownership[1].Instance==second.Value().Value && !ownership[2].Controller &&
        ownership[3].Instance==ownership[0].Instance && ownership[0].ControllerOwner==content.Producer,
        "batched ownership merged repeated instances, lost duplicate inputs, or exposed a foreign World");
    auto external=*binding.Definition;external.Object.insert_or_assign("name",json::Json(std::string("External")));
    const auto externalText=EncodeWorldContent(external,binding.Document).Value();fixture.Write(binding.Path,externalText);
    auto failed=content.LoadScene(owners,binding,sourceB.Value().Source,access);
    RequireIdentity(!failed && failed.GetError().Code()=="content.world_conflict" && entities.Count()==5 &&
        binding.Document.Instances.size()==2 && content.LinkedRoutes.size()==2,"failed World publication left half-loaded content or a route");
    binding.Definition=project::ParseWorldDocument(externalText).Value();
    binding.Document=DecodeWorldContent(*binding.Definition).Value(); // Canonical file order may differ from runtime load order.
    auto third=content.LoadScene(owners,binding,sourceB.Value().Source,access);
    RequireIdentity(third && entities.Count()==6 && binding.Document.Instances.size()==3,"failed Scene load did not permit a clean retry");
    const auto valueEntity=content.Runtime->Find(third.Value())->Members[0].Entity;
    auto edited=b.Entities[0].Records[0];edited.Fields[0].Value=.8f;
    RequireIdentity(bool(content.EditAuthorValue(owners,binding,access,third.Value(),{2,1},edited)) && ReadGain(entities,valueEntity)==.8f,
        "author value transaction did not adopt its original ECS candidate");
    RequireIdentity(bool(content.ReplayHistory(owners,binding,access,false,content.History.Revision())) && ReadGain(entities,valueEntity)==.25f && entities.Alive(valueEntity),
        "component undo lost native entity identity or inherited author value");
    RequireIdentity(bool(content.ReplayHistory(owners,binding,access,true,content.History.Revision())) && ReadGain(entities,valueEntity)==.8f,
        "component redo did not restore its local override");
    RequireIdentity(bool(content.EditAuthorValue(owners,binding,access,third.Value(),{2,1},b.Entities[0].Records[0],"Reset")) && content.Runtime->Find(third.Value())->Overrides.empty(),
        "component inheritance reset did not clear exactly its own override");
    RequireIdentity(bool(content.ReplayHistory(owners,binding,access,false,content.History.Revision())) && ReadGain(entities,valueEntity)==.8f &&
        bool(content.ReplayHistory(owners,binding,access,true,content.History.Revision())) && ReadGain(entities,valueEntity)==.25f,
        "reset undo/redo did not preserve its override/inheritance semantics");
    // A shared source publication has already adopted its local override.
    // A later World file conflict must retain that value and its retry owner.
    const auto pendingBefore=ObservedFile::Read(access,binding.Path).Value().Bytes;
    auto pendingExternal=*binding.Definition;pendingExternal.Object.insert_or_assign("name",json::Json(std::string("External pending save")));
    fixture.Write(binding.Path,EncodeWorldContent(pendingExternal,binding.Document).Value());
    auto pendingValue=b.Entities[0].Records[0];pendingValue.Fields[0].Value=.65f;
    RequireIdentity(bool(content.Runtime->EditComponent(owners,third.Value(),{2,1},pendingValue)),"prepare adopted source/local World save retry");
    content.Dirty=true;content.CanAuthorStructure=true;
    const auto pendingHistory=content.History.Revision();
    auto refusedSave=content.RetryPendingWorldSave(binding,access);
    ContentInstanceSnapshot pendingInfo;std::array<ContentInstanceRow,128> pendingRows{};
    RequireIdentity(!refusedSave && refusedSave.GetError().Code()=="content.world_conflict" && content.Dirty &&
        ReadGain(entities,valueEntity)==.65f && content.History.Revision()==pendingHistory &&
        content.ReadInstances(0,pendingRows.data(),pendingRows.size(),&pendingInfo) && !pendingInfo.CanAuthor && pendingInfo.WorldDirty &&
        std::string_view(pendingInfo.SourceError.Code)=="content.world_conflict", "pending save lost its copied error, native state or author admission gate");
    ContentInstanceIntent pendingIntent;pendingIntent.Controller=content.ControllerInstance;pendingIntent.ControllerOwner=content.Producer;
    std::strcpy(pendingIntent.SourcePath,"Assets/A.scene");ContentInstanceReceipt pendingReceipt;abi::ModuleError pendingError{};
    RequireIdentity(!content.QueueInstance(&pendingIntent,&pendingReceipt,&pendingError) && std::string_view(pendingError.Code)=="content.world_save_pending",
        "a new author operation replaced an unresolved World save");
    fixture.Write(binding.Path,pendingBefore);
    RequireIdentity(bool(content.RetryPendingWorldSave(binding,access)) && !content.Dirty && !content.WorldSaveError &&
        ReadGain(entities,valueEntity)==.65f && content.History.Revision()==pendingHistory,
        "pending save did not retry the same adopted values without advancing unrelated history");
    content.CanAuthorStructure=false;
    RequireIdentity(!content.UnloadScene(owners,binding,initial.Value()[0],access),"linked unload removed World-owned members");
    RequireIdentity(bool(content.UnloadScene(owners,binding,first.Value(),access)) && entities.Count()==4 && entities.Alive(secondEntity),
        "unloading one repeated instance damaged another Scene");
    RequireIdentity(!content.UnloadScene(owners,binding,first.Value(),access),"a stale content handle unloaded another instance");
    RequireIdentity(bool(content.UnloadScene(owners,binding,second.Value(),access)) &&
        bool(content.UnloadScene(owners,binding,third.Value(),access)) && entities.Count()==1 && binding.Document.Instances.empty() && content.LinkedRoutes.empty(),
        "Scene unload did not preserve exactly the original World-owned domain");
    auto saved=ObservedFile::Read(access,binding.Path);RequireIdentity(bool(saved),"read lifecycle publication");
    auto final=DecodeWorldContent(project::ParseWorldDocument(saved.Value().Bytes).Value());
    RequireIdentity(final && final.Value().Instances.empty() && final.Value().Loose.Entities==loose->Document.Entities,"persisted World retained unloaded routes or lost its own members");
    const auto historyBefore=content.History.Revision();
    auto undone=content.ReplayHistory(owners,binding,access,false,historyBefore);
    RequireIdentity(undone && entities.Count()==2 && binding.Document.Instances.size()==1 && !entities.Alive(firstEntity) && !entities.Alive(secondEntity),
        "unload undo revived an old entity handle or failed to restore the persistent route");
    const auto restoredB=undone.Value();
    auto restoredA=content.ReplayHistory(owners,binding,access,false,content.History.Revision());
    RequireIdentity(restoredA && entities.Count()==4 && binding.Document.Instances.size()==2 && !entities.Alive(secondEntity),
        "repeated-instance undo lost isolation or revived a retired entity generation");
    auto redoA=content.ReplayHistory(owners,binding,access,true,content.History.Revision());
    RequireIdentity(redoA && entities.Count()==2 && content.Runtime->Find(restoredB),"redo unload removed the wrong restored instance");
    auto redoB=content.ReplayHistory(owners,binding,access,true,content.History.Revision());
    RequireIdentity(redoB && entities.Count()==1 && binding.Document.Instances.empty() &&
        !content.ReplayHistory(owners,binding,access,false,historyBefore),"stale history intent replayed a different author operation");
    auto conflictDefinition=*binding.Definition;conflictDefinition.Object.insert_or_assign("name",json::Json(std::string("History conflict")));
    const auto conflictText=EncodeWorldContent(conflictDefinition,binding.Document).Value();fixture.Write(binding.Path,conflictText);
    const auto beforeRejectedUndo=content.History.Revision();
    auto rejectedUndo=content.ReplayHistory(owners,binding,access,false,beforeRejectedUndo);
    RequireIdentity(!rejectedUndo && rejectedUndo.GetError().Code()=="content.world_conflict" && content.History.Revision()==beforeRejectedUndo &&
        entities.Count()==1 && binding.Document.Instances.empty(),"World conflict consumed history or left a half-restored instance");
    binding.Definition=project::ParseWorldDocument(conflictText).Value();
    auto retryUndo=content.ReplayHistory(owners,binding,access,false,content.History.Revision());
    RequireIdentity(retryUndo && entities.Count()==2 && content.ReplayHistory(owners,binding,access,true,content.History.Revision()) && entities.Count()==1,
        "a refused undo did not keep its original retry responsibility");
    auto changedSource=b;changedSource.Entities[0].Records[0].Fields[0].Value=.5f;
    fixture.Write("Assets/B.scene",EncodeContentText(changedSource).Value());const auto sourceHistoryRevision=content.History.Revision();
    auto sourceConflict=content.ReplayHistory(owners,binding,access,false,sourceHistoryRevision);
    RequireIdentity(!sourceConflict && sourceConflict.GetError().Code()=="content.history_source_changed" && entities.Count()==1 && content.History.Revision()==sourceHistoryRevision,
        "an external source change was silently replaced or consumed the undo record");fixture.Write("Assets/B.scene",sourceB.Value().File.Bytes);
    content.RebindRequested=false;auto handoff=CaptureContentSession(content,{31,1});RequireIdentity(bool(handoff),"capture bounded author undo history");
    WorldContentSession restored;WorldSourceAuthoring replacement;replacement.Initialize(restored,{31,1},{{3,1},3},41,91);
    RequireIdentity(replacement.RestoreState({handoff.Value().data(),handoff.Value().size()},catalog,{},&fixture.Error) &&
        restored.History.UndoCount()==content.History.UndoCount() && restored.History.Revision()==content.History.Revision() &&
        bool(restored.Runtime->RebuildRestoredBindings(owners)),"code handoff lost author undo history or recreated native domain state");
    RequireIdentity(bool(restored.ReplayHistory(owners,binding,access,false,restored.History.Revision())) && entities.Count()==2 &&
        bool(restored.ReplayHistory(owners,binding,access,true,restored.History.Revision())) && entities.Count()==1,
        "restored author history could not replay through the current original owners");
    ContentInstanceSnapshot info;std::array<ContentInstanceRow,128> rows{};
    RequireIdentity(content.ReadInstances(0,rows.data(),rows.size(),&info)==1 && info.Controller==73 && info.Total==1 && rows[0].WorldOwned,
        "copied instance snapshot lost its original controller or World ownership");
    ContentInstanceIntent request;request.Controller=info.Controller;request.ControllerOwner=info.Owner;std::strcpy(request.SourcePath,"Assets/A.scene");
    ContentInstanceReceipt receipt;abi::ModuleError error{};
    RequireIdentity(!content.QueueInstance(&request,&receipt,&error) && std::string_view(error.Code)=="content.author_mode_running",
        "instance intent bypassed the original editor author mode");
    content.CanAuthorStructure=true;auto stale=request;++stale.ControllerOwner.CodeGeneration;
    RequireIdentity(!content.QueueInstance(&stale,&receipt,&error) && !content.PendingInstance,"a different controller code generation queued an instance intent");
    RequireIdentity(content.QueueInstance(&request,&receipt,&error)==1 && receipt.Request && receipt.State==ContentInstanceOperationState::Queued &&
        !content.AcknowledgeInstance(&receipt,&error),"queued instance receipt was not retained until actual adoption");
    const auto oldReceipt=receipt;
    RequireIdentity(bool(content.ProcessInstance(owners,binding,access)) && content.LastInstance.State==ContentInstanceOperationState::Completed && entities.Count()==3,
        "queued instance load did not adopt through the original ECS/PM owners");
    RequireIdentity(!content.QueueInstance(&request,&receipt,&error) && content.LastInstance.Request==oldReceipt.Request &&
        content.AcknowledgeInstance(&oldReceipt,&error)==1,"an unclaimed receipt was overwritten or could not be acknowledged");
    request.Action=ContentInstanceAction::UnloadScene;request.SourcePath[0]=0;
    content.ReadInstances(0,rows.data(),rows.size(),&info);
    const auto linked=std::find_if(rows.begin(),rows.begin()+info.Count,[](const auto& row){return !row.WorldOwned;});
    RequireIdentity(linked!=rows.begin()+info.Count,"loaded instance missing from the copied snapshot");
    request.Instance=linked->Instance;request.ExpectedSourceRevision=linked->SourceRevision;
    RequireIdentity(content.QueueInstance(&request,&receipt,&error)==1,"queue selected instance unload");
    content.CanAuthorStructure=false;
    RequireIdentity(bool(content.ProcessInstance(owners,binding,access)) && content.LastInstance.State==ContentInstanceOperationState::Rejected && entities.Count()==3 &&
        content.AcknowledgeInstance(&receipt,&error)==1,"late playback transition published an old structural author intent");
    content.CanAuthorStructure=true;
    RequireIdentity(content.QueueInstance(&request,&receipt,&error)==1 && !content.AcknowledgeInstance(&oldReceipt,&error) && content.PendingInstance &&
        bool(content.ProcessInstance(owners,binding,access)) && entities.Count()==1 && content.AcknowledgeInstance(&receipt,&error)==1,
        "late receipt cleanup cleared a newer operation or queued unload lost World-owned members");
    auto associated=content.LoadScene(owners,binding,sourceB.Value().Source,access);RequireIdentity(bool(associated),"load association undo fixture");
    const auto associatedEntity=content.Runtime->Find(associated.Value())->Members[0].Entity;
    auto newDocument=b;newDocument.Entities[0].Records[0].Fields[0].Value=.6f;
    auto newFiles=PrepareNewContentAsset(access,"Assets/Reversible.scene",newDocument,catalog,{});RequireIdentity(bool(newFiles),"prepare new association asset without publishing files");
    auto reversible=std::make_shared<ContentSource>();reversible->Asset=newFiles.Value()->Asset;reversible->Document=newDocument;
    reversible->Revision=MakeTypeId(newFiles.Value()->Text);reversible->Name="Reversible";
    const auto beforeSaveAsFile=ObservedFile::Read(access,binding.Path).Value().Bytes;const auto beforeSaveAsHistory=content.History.Revision();
    project::detail::AuthorBatchPublicationTestHook=+[](std::uint32_t phase){if(phase==1)throw std::bad_alloc();};
    auto refusedNewAsset=content.ReassociateAuthor(owners,binding,access,associated.Value(),reversible,false,newFiles.Value());
    project::detail::AuthorBatchPublicationTestHook=nullptr;
    RequireIdentity(!refusedNewAsset && refusedNewAsset.GetError().Code()=="project.author_allocation_failed" &&
        !std::filesystem::exists(fixture.Root/"Assets/Reversible.scene") && !std::filesystem::exists(fixture.Root/"Assets/Reversible.scene.tyemeta") &&
        ObservedFile::Read(access,binding.Path).Value().Bytes==beforeSaveAsFile && content.History.Revision()==beforeSaveAsHistory &&
        ReadGain(entities,associatedEntity)==.25f,"late file publication failure did not recover the entire asset, World and native author candidate");
    RequireIdentity(content.ReassociateAuthor(owners,binding,access,associated.Value(),reversible,false,newFiles.Value()) &&
        std::filesystem::exists(fixture.Root/"Assets/Reversible.scene") && ReadGain(entities,associatedEntity)==.6f,
        "save-as did not publish the new asset and World source route together");
    fixture.Write("Assets/UsingReversible.scene","{\"asset\":\""+project::AssetIdText({reversible->Asset.Asset.High,reversible->Asset.Asset.Low})+"\"}");
    const auto beforeFileUndo=content.History.Revision();const auto worldBeforeFileUndo=ObservedFile::Read(access,binding.Path).Value().Bytes;
    auto blockedFileUndo=content.ReplayHistory(owners,binding,access,false,beforeFileUndo);
    RequireIdentity(!blockedFileUndo && blockedFileUndo.GetError().Code()=="project.asset_referenced" && content.History.Revision()==beforeFileUndo &&
        ReadGain(entities,associatedEntity)==.6f && ObservedFile::Read(access,binding.Path).Value().Bytes==worldBeforeFileUndo &&
        std::filesystem::exists(fixture.Root/"Assets/Reversible.scene.tyemeta"),"referenced save-as undo partially adopted files, history or native state");
    std::filesystem::remove(fixture.Root/"Assets/UsingReversible.scene");
    RequireIdentity(content.ReplayHistory(owners,binding,access,false,content.History.Revision()) && ReadGain(entities,associatedEntity)==.25f &&
        !std::filesystem::exists(fixture.Root/"Assets/Reversible.scene") && !std::filesystem::exists(fixture.Root/"Assets/Reversible.scene.tyemeta") &&
        content.ReplayHistory(owners,binding,access,true,content.History.Revision()) && ReadGain(entities,associatedEntity)==.6f &&
        std::filesystem::exists(fixture.Root/"Assets/Reversible.scene"),"save-as file replay lost the paired asset, route or retained entity identity");
    content.RebindRequested=false;
    auto fileHistoryState=CaptureContentSession(content,{31,1});RequireIdentity(bool(fileHistoryState),"capture created asset file history");
    WorldContentSession fileHistoryRestore;
    RequireIdentity(RestoreContentSession(fileHistoryRestore,{31,1},fileHistoryState.Value(),catalog,{}) &&
        fileHistoryRestore.History.Next(false)->CreatedAsset && fileHistoryRestore.History.Next(false)->CreatedAsset->Text==newFiles.Value()->Text,
        "content handoff lost created asset identity or recoverable author file values");
    RequireIdentity(content.ReplayHistory(owners,binding,access,false,content.History.Revision()) && ReadGain(entities,associatedEntity)==.25f,
        "restore original association after reversible file history fixture");
    auto newAsset=CreateContentFile(access,"Assets/Separate.scene",newDocument,catalog,{});RequireIdentity(bool(newAsset),"save independent association target asset");
    auto newSource=ReadContentSource(access,newAsset.Value());RequireIdentity(bool(newSource),"read saved association target asset");
    RequireIdentity(bool(content.ReassociateAuthor(owners,binding,access,associated.Value(),newSource.Value().Source,false)) && ReadGain(entities,associatedEntity)==.6f &&
        content.ReplayHistory(owners,binding,access,false,content.History.Revision()) && ReadGain(entities,associatedEntity)==.25f &&
        content.ReplayHistory(owners,binding,access,true,content.History.Revision()) && ReadGain(entities,associatedEntity)==.6f,
        "save-as association undo/redo replaced an entity or lost its original source values");
    auto dissolved=std::make_shared<ContentSource>(*newSource.Value().Source);dissolved->Asset={binding.WorldAsset,{}};
    RequireIdentity(bool(content.ReassociateAuthor(owners,binding,access,associated.Value(),dissolved,true)) && binding.Document.Instances.empty() && binding.Document.Loose.Entities.size()==2 &&
        content.ReplayHistory(owners,binding,access,false,content.History.Revision()) && binding.Document.Instances.size()==1 && binding.Document.Loose.Entities.size()==1 && entities.Alive(associatedEntity) &&
        content.ReplayHistory(owners,binding,access,true,content.History.Revision()) && binding.Document.Instances.empty() && entities.Alive(associatedEntity),
        "dissolve undo/redo lost World-owned content or revived a different member domain");
    RequireIdentity(bool(content.ReplayHistory(owners,binding,access,false,content.History.Revision())) && bool(content.UnloadScene(owners,binding,associated.Value(),access)),
        "restore linked association before retiring the native fixture");
    auto bounded=content.LoadScene(owners,binding,sourceB.Value().Source,access);RequireIdentity(bool(bounded),"load bounded native history fixture");
    const auto boundedEntity=content.Runtime->Find(bounded.Value())->Members[0].Entity;
    for(std::uint32_t i=1;i<=ContentEditHistory::Capacity+4;++i){auto value=b.Entities[0].Records[0];value.Fields[0].Value=static_cast<float>(i)/1000.f;
        RequireIdentity(bool(content.EditAuthorValue(owners,binding,access,bounded.Value(),{2,1},std::move(value))),"bounded history native value edit failed");}
    RequireIdentity(content.History.UndoCount()==ContentEditHistory::Capacity && content.History.RetainedBytes()<=ContentEditHistory::MaximumBytes,
        "native author edits exceeded the bounded history record or payload budget");
    for(std::size_t i=0;i<ContentEditHistory::Capacity;++i)RequireIdentity(bool(content.ReplayHistory(owners,binding,access,false,content.History.Revision())),"pruned history could not undo its retained native author values");
    RequireIdentity(std::abs(ReadGain(entities,boundedEntity)-.004f)<.000001f && !content.ReplayHistory(owners,binding,access,false,content.History.Revision()) && entities.Alive(boundedEntity),
        "history eviction crossed its retained baseline or replayed an unretained edit");
    RequireIdentity(bool(content.UnloadScene(owners,binding,bounded.Value(),access)) && entities.Count()==1 && bool(newSource.Value().File.Close()),"bounded history left native content or a file observation alive");
    const std::array createdRecords{b.Entities[0].Records[0]};
    auto created=content.CreateWorldMember(owners,binding,access,"Created World member",{},createdRecords);
    RequireIdentity(created && entities.Count()==2 && ReadGain(entities,created.Value().Entity)==.25f && binding.Document.Loose.Entities.size()==2,
        "World member creation bypassed author persistence or its original component owner");
    const auto createdId=created.Value().Local;
    InstanceHandle createdDomain;
    for(const auto& instance:content.Runtime->Instances())if(FindMember(instance.Members,createdId))createdDomain=instance.Handle;
    const auto createdRef=created.Value().Reference;
    RequireIdentity(bool(content.EditWorldComponentMembership(owners,binding,access,createdDomain,createdId,ConfigType,false)) && entities.Alive(created.Value().Entity),
        "native component removal recreated its World author member");
    std::uint32_t componentPresent=1;entities.Contains(ConfigType,created.Value().Entity,&componentPresent);
    RequireIdentity(!componentPresent && content.ReplayHistory(owners,binding,access,false,content.History.Revision()) &&
        ReadGain(entities,created.Value().Entity)==.25f && content.ReplayHistory(owners,binding,access,true,content.History.Revision()),
        "component membership undo/redo lost its original value or entity identity");
    RequireIdentity(bool(content.EditWorldComponentMembership(owners,binding,access,createdDomain,createdId,ConfigType,true)) &&
        ReadGain(entities,created.Value().Entity)==.25f && content.ReplayHistory(owners,binding,access,false,content.History.Revision()),
        "adding a native component bypassed its owner default recipe or lost reversible membership");
    RequireIdentity(bool(content.ReplayHistory(owners,binding,access,false,content.History.Revision())) &&
        FindMember(content.Runtime->Find(createdDomain)->Members,createdId)->Reference.High==createdRef.High &&
        FindMember(content.Runtime->Find(createdDomain)->Members,createdId)->Reference.Low==createdRef.Low,
        "component membership changed a persistent entity reference");
    auto child=content.CreateWorldMember(owners,binding,access,"Created child",created.Value().Entity,{});
    if(!child)throw std::runtime_error(std::string(child.GetError().Code())+": "+std::string(child.GetError().Message()));
    TyeEcsEntityV1 parent{};
    RequireIdentity(child && entities.Parent(child.Value().Entity,&parent)==0 && parent.Slot==created.Value().Entity.Slot &&
        parent.Generation==created.Value().Entity.Generation && binding.Document.Loose.Entities.size()==3,
        "World author child did not keep its same-domain parent mapping");
    const auto originalWorldEntity=content.Runtime->Find(initial.Value()[0])->Members[0].Entity;
    RequireIdentity(bool(content.EditWorldComponentMembership(owners,binding,access,createdDomain,createdId,LinksType,true)),"add original subtree reference component");
    auto links=catalog[1].CreateRecord().Value();links.Fields[0].Value=EntityReference{child.Value().Local};links.Fields[1].Value=EntityReference{{8,8}};
    RequireIdentity(bool(content.EditAuthorValue(owners,binding,access,createdDomain,createdId,links)),"set same-domain internal and external subtree references");
    auto duplicate=content.DuplicateWorldMember(owners,binding,access,createdDomain,createdId);
    RequireIdentity(duplicate && duplicate.Value().Local!=createdId && entities.Count()==5 && entities.Alive(created.Value().Entity) && entities.Alive(child.Value().Entity) &&
        FindEntity(binding.Document.Loose,duplicate.Value().Local)->Name=="Created World member (Copy)","subtree duplication reused its original author or runtime identity");
    const auto* duplicateDomain=content.Runtime->Find(createdDomain);
    const auto copyChild=std::find_if(duplicateDomain->Source->Document.Entities.begin(),duplicateDomain->Source->Document.Entities.end(),[&](const auto& value){return value.Parent==duplicate.Value().Local;});
    const auto refs=ReadLinks(entities,duplicate.Value().Entity),originalRefs=ReadLinks(entities,created.Value().Entity);
    const auto* copiedChildMember=copyChild==duplicateDomain->Source->Document.Entities.end()?nullptr:FindMember(duplicateDomain->Members,copyChild->Id);
    RequireIdentity(copiedChildMember && refs.Child.High==copiedChildMember->Reference.High && refs.Child.Low==copiedChildMember->Reference.Low &&
        (refs.Child.High!=originalRefs.Child.High || refs.Child.Low!=originalRefs.Child.Low) && refs.Outside.High==originalRefs.Outside.High && refs.Outside.Low==originalRefs.Outside.Low,
        "subtree duplication failed to remap its internal reference or changed its existing same-domain external target");
    RequireIdentity(copyChild!=duplicateDomain->Source->Document.Entities.end() && copyChild->Id!=child.Value().Local &&
        ReadGain(entities,duplicate.Value().Entity)==.25f && content.ReplayHistory(owners,binding,access,false,content.History.Revision()) &&
        entities.Count()==3 && !entities.Alive(duplicate.Value().Entity) && entities.Alive(created.Value().Entity) && entities.Alive(originalWorldEntity),
        "duplicate undo lost original values, hierarchy or unaffected members");
    RequireIdentity(content.ReplayHistory(owners,binding,access,true,content.History.Revision()) && entities.Count()==5 &&
        std::memcmp(&FindMember(content.Runtime->Find(createdDomain)->Members,duplicate.Value().Local)->Entity,&duplicate.Value().Entity,sizeof(TyeEcsEntityV1))!=0 &&
        content.ReplayHistory(owners,binding,access,false,content.History.Revision()) && entities.Count()==3,
        "duplicate redo revived a retired runtime handle or changed its stable author identity");
    RequireIdentity(content.ReplayHistory(owners,binding,access,false,content.History.Revision()) &&
        content.ReplayHistory(owners,binding,access,false,content.History.Revision()),"retire the additional reference fixture through its original author history");
    RequireIdentity(content.EditWorldMember(owners,binding,access,createdDomain,createdId,ContentInstanceAction::RenameWorldMember,"Renamed World member") &&
        FindEntity(binding.Document.Loose,createdId)->Name=="Renamed World member" && entities.Alive(created.Value().Entity) &&
        content.ReplayHistory(owners,binding,access,false,content.History.Revision()) && FindEntity(binding.Document.Loose,createdId)->Name=="Created World member" &&
        content.ReplayHistory(owners,binding,access,true,content.History.Revision()) && content.ReplayHistory(owners,binding,access,false,content.History.Revision()),
        "World rename did not persist, retain identity, or replay its original author name");
    RequireIdentity(content.EditWorldMember(owners,binding,access,createdDomain,child.Value().Local,ContentInstanceAction::ReparentWorldMember) &&
        entities.Parent(child.Value().Entity,&parent)==0 && !parent.Slot && entities.Alive(created.Value().Entity) &&
        content.ReplayHistory(owners,binding,access,false,content.History.Revision()) && entities.Parent(child.Value().Entity,&parent)==0 &&
        parent.Slot==created.Value().Entity.Slot && parent.Generation==created.Value().Entity.Generation,
        "World reparent recreated an unchanged member or failed to restore its parent");
    const auto beforeCycle=content.History.Revision();
    auto cycle=content.EditWorldMember(owners,binding,access,createdDomain,createdId,ContentInstanceAction::ReparentWorldMember,{},child.Value().Entity);
    RequireIdentity(!cycle && content.History.Revision()==beforeCycle && entities.Count()==3 && entities.Parent(child.Value().Entity,&parent)==0 && parent.Slot==created.Value().Entity.Slot,
        "a cyclic World parent edit changed author history or native members");
    auto foreignParent=content.LoadScene(owners,binding,sourceB.Value().Source,access);RequireIdentity(bool(foreignParent),"load cross-domain parent fixture");
    auto crossed=content.EditWorldMember(owners,binding,access,createdDomain,createdId,ContentInstanceAction::ReparentWorldMember,{},content.Runtime->Find(foreignParent.Value())->Members[0].Entity);
    RequireIdentity(!crossed && crossed.GetError().Code()=="content.parent_domain" && content.UnloadScene(owners,binding,foreignParent.Value(),access) &&
        content.ReplayHistory(owners,binding,access,false,content.History.Revision()) && content.ReplayHistory(owners,binding,access,false,content.History.Revision()),
        "World parent editing accepted another content domain or changed its members");
    const auto structuralFile=ObservedFile::Read(access,binding.Path).Value().Bytes;
    auto conflictingStructure=*binding.Definition;conflictingStructure.Object.insert_or_assign("name",json::Json(std::string("Structure conflict")));
    fixture.Write(binding.Path,EncodeWorldContent(conflictingStructure,binding.Document).Value());const auto structuralRevision=content.History.Revision();
    auto refusedStructure=content.EditWorldMember(owners,binding,access,createdDomain,child.Value().Local,ContentInstanceAction::ReparentWorldMember);
    RequireIdentity(!refusedStructure && refusedStructure.GetError().Code()=="content.world_conflict" && content.History.Revision()==structuralRevision &&
        entities.Parent(child.Value().Entity,&parent)==0 && parent.Slot==created.Value().Entity.Slot && entities.Alive(originalWorldEntity),
        "World structural save conflict adopted a partial parent or consumed history");
    fixture.Write(binding.Path,structuralFile);
    RequireIdentity(content.EditWorldMember(owners,binding,access,createdDomain,createdId,ContentInstanceAction::DeleteWorldMember) && entities.Count()==1 &&
        entities.Alive(originalWorldEntity) && !entities.Alive(created.Value().Entity) && !entities.Alive(child.Value().Entity),
        "World subtree deletion touched another member or retained deleted children");
    auto restoredDelete=content.ReplayHistory(owners,binding,access,false,content.History.Revision());
    const auto* restoredRoot=restoredDelete?FindMember(content.Runtime->Find(restoredDelete.Value())->Members,createdId):nullptr;
    const auto* restoredChild=restoredDelete?FindMember(content.Runtime->Find(restoredDelete.Value())->Members,child.Value().Local):nullptr;
    RequireIdentity(restoredRoot && restoredChild && entities.Count()==3 && entities.Alive(originalWorldEntity) &&
        entities.Parent(restoredChild->Entity,&parent)==0 && parent.Slot==restoredRoot->Entity.Slot && parent.Generation==restoredRoot->Entity.Generation &&
        !entities.Alive(created.Value().Entity) && !entities.Alive(child.Value().Entity) &&
        content.ReplayHistory(owners,binding,access,true,content.History.Revision()) && entities.Count()==1 &&
        content.ReplayHistory(owners,binding,access,false,content.History.Revision()) && entities.Count()==3,
        "World delete replay revived old generations or lost the restored parent mapping");
    RequireIdentity(bool(content.ReplayHistory(owners,binding,access,false,content.History.Revision())) && entities.Count()==2 &&
        bool(content.ReplayHistory(owners,binding,access,false,content.History.Revision())) && entities.Count()==1,
        "World member creation undo changed an existing member or retained a new child");
    auto recreated=content.ReplayHistory(owners,binding,access,true,content.History.Revision());
    const auto* recreatedMember=recreated?FindMember(content.Runtime->Find(recreated.Value())->Members,createdId):nullptr;
    RequireIdentity(recreatedMember && entities.Alive(recreatedMember->Entity) && !entities.Alive(created.Value().Entity) &&
        binding.Document.Loose.Entities.size()==2 && bool(content.ReplayHistory(owners,binding,access,true,content.History.Revision())) && entities.Count()==3,
        "World creation redo lost its persistent identity or revived an old runtime generation");
    auto invalidParent=content.CreateWorldMember(owners,binding,access,"Invalid parent",created.Value().Entity,{});
    RequireIdentity(!invalidParent && invalidParent.GetError().Code()=="content.parent_domain" && entities.Count()==3,
        "a retired runtime parent was reused by author creation");
    auto createConflict=*binding.Definition;createConflict.Object.insert_or_assign("name",json::Json(std::string("Create conflict")));
    const auto beforeCreateConflict=ObservedFile::Read(access,binding.Path).Value().Bytes;
    fixture.Write(binding.Path,EncodeWorldContent(createConflict,binding.Document).Value());const auto beforeCreateHistory=content.History.Revision();
    auto failedCreate=content.CreateWorldMember(owners,binding,access,"Refused World member",{},createdRecords);
    RequireIdentity(!failedCreate && failedCreate.GetError().Code()=="content.world_conflict" && entities.Count()==3 && content.History.Revision()==beforeCreateHistory,
        "World create conflict published partial members or consumed its author history");
    fixture.Write(binding.Path,beforeCreateConflict);
    RequireIdentity(bool(content.ReplayHistory(owners,binding,access,false,content.History.Revision())) &&
        bool(content.ReplayHistory(owners,binding,access,false,content.History.Revision())) && entities.Count()==1,
        "World create conflict displaced earlier reversible member edits");
    content.CanAuthorStructure=true;
    ContentInstanceIntent createIntent;createIntent.Action=ContentInstanceAction::CreateWorldMember;
    createIntent.Controller=content.ControllerInstance;createIntent.ControllerOwner=content.Producer;
    createIntent.ExpectedHistoryRevision=content.History.Revision();std::strcpy(createIntent.MemberName,"Queued World member");
    ContentInstanceReceipt createdReceipt;
    RequireIdentity(content.QueueInstance(&createIntent,&createdReceipt,&error) &&
        content.ProcessInstance(owners,binding,access,nullptr,{31,1},catalog) &&
        content.LastInstance.State==ContentInstanceOperationState::Completed && entities.Alive(content.LastInstance.CreatedEntity),
        "copied World creation did not return its adopted current entity generation");
    const auto queuedEntity=content.LastInstance.CreatedEntity;content.RebindRequested=false;
    auto createdState=CaptureContentSession(content,{31,1});RequireIdentity(bool(createdState),"capture completed member creation receipt");
    WorldContentSession receiptRestore;WorldSourceAuthoring receiptAuthor;receiptAuthor.Initialize(receiptRestore,{31,1},{{3,1},4},41,101);
    RequireIdentity(receiptAuthor.RestoreState({createdState.Value().data(),createdState.Value().size()},catalog,{},&error) &&
        receiptRestore.LastInstance.CreatedEntity.Slot==queuedEntity.Slot && receiptRestore.LastInstance.CreatedEntity.Generation==queuedEntity.Generation &&
        receiptRestore.LastInstance.CreatedEntity.WorldIndex==31 && receiptRestore.LastInstance.Owner==receiptRestore.Producer,
        "controller handoff lost its copied created-entity receipt or restored another controller owner");
    RequireIdentity(content.AcknowledgeInstance(&content.LastInstance,&error),"acknowledge queued create before copied member edits");
    EntityAssociation queuedOwner;RequireIdentity(content.Inspect(queuedEntity,0,&queuedOwner),"inspect copied member edit ownership");
    ContentInstanceIntent renameIntent;renameIntent.Action=ContentInstanceAction::RenameWorldMember;renameIntent.Entity=queuedEntity;
    renameIntent.Controller=content.ControllerInstance;renameIntent.ControllerOwner=content.Producer;renameIntent.Instance=queuedOwner.Instance;
    renameIntent.ExpectedSourceRevision=queuedOwner.SourceRevision;renameIntent.ExpectedHistoryRevision=content.History.Revision();std::strcpy(renameIntent.MemberName,"Queued rename");
    auto staleRename=renameIntent;++staleRename.Entity.Generation;
    RequireIdentity(!content.QueueInstance(&staleRename,&receipt,&error) && std::string_view(error.Code)=="content.member_stale" &&
        content.QueueInstance(&renameIntent,&receipt,&error),"copied member editing accepted another entity generation or refused its current member");
    content.CanAuthorStructure=false;
    RequireIdentity(content.ProcessInstance(owners,binding,access) && content.LastInstance.State==ContentInstanceOperationState::Rejected &&
        FindEntity(binding.Document.Loose,{queuedOwner.EntityHigh,queuedOwner.EntityLow})->Name=="Queued World member" && content.AcknowledgeInstance(&receipt,&error),
        "a queued member edit survived an intervening playback transition");
    content.CanAuthorStructure=true;
    RequireIdentity(content.QueueInstance(&renameIntent,&receipt,&error) && content.ProcessInstance(owners,binding,access) &&
        content.LastInstance.State==ContentInstanceOperationState::Completed && content.AcknowledgeInstance(&receipt,&error) &&
        FindEntity(binding.Document.Loose,{queuedOwner.EntityHigh,queuedOwner.EntityLow})->Name=="Queued rename" && entities.Alive(queuedEntity) &&
        content.ReplayHistory(owners,binding,access,false,content.History.Revision()) &&
        content.ReplayHistory(owners,binding,access,false,content.History.Revision()) && !entities.Alive(queuedEntity) && entities.Count()==1,
        "queued World member could not acknowledge and undo through its original owners");
    content.RebindRequested=false;const auto authorBeforePlay=ObservedFile::Read(access,binding.Path).Value().Bytes;const auto historyBeforePlay=content.History.Revision();
    auto play=content.BeginPlayContent();RequireIdentity(play && !content.BeginPlayContent() && !CaptureContentSession(content,{31,1}),"entering playback lost its original baseline or permitted capture of an active play responsibility");
    content.CanAuthorStructure=true;ContentInstanceSnapshot runningSnapshot;
    RequireIdentity(content.ReadInstances(0,nullptr,0,&runningSnapshot) && !runningSnapshot.CanAuthor,"active play baseline admitted author edits after a mode flag change");
    TyeEcsEntityV1 runtimeSpawn{};
    RequireIdentity(entities.QueueCreate({},&runtimeSpawn)==0 && entities.Commit()==0 && entities.Count()==2,"create runtime-only member outside the original content domains");
    auto wrongPlay=content.PrepareStopPlayContent(owners,play.Value()+1);auto stop=content.PrepareStopPlayContent(owners,play.Value());
    RequireIdentity(!wrongPlay && stop && stop.Value()->Ready() && entities.Alive(runtimeSpawn),"play restoration accepted another session or changed runtime state before adoption");
    stop.Value()->Abort();RequireIdentity(content.PlaySession==play.Value() && content.EditPlayBaseline && entities.Alive(runtimeSpawn),"aborting play restoration abandoned its original baseline or runtime members");
    stop=content.PrepareStopPlayContent(owners,play.Value());RequireIdentity(bool(stop),"retry the original aborted stop");stop.Value()->Adopt();stop.Value()->Finish();
    RequireIdentity(!content.EditPlayBaseline && !content.PlaySession && !entities.Alive(runtimeSpawn) && entities.Count()==1 && content.History.Revision()==historyBeforePlay &&
        ObservedFile::Read(access,binding.Path).Value().Bytes==authorBeforePlay && !content.PrepareStopPlayContent(owners,play.Value()),
        "play content restoration persisted runtime data, consumed author history, revived a stale stop or retained ephemeral entities");
    content.RebindRequested=false;content.CanAuthorStructure=true;auto nextPlay=content.BeginPlayContent();
    RequireIdentity(nextPlay && nextPlay.Value()!=play.Value() && !content.PrepareStopPlayContent(owners,play.Value()) && content.PlaySession==nextPlay.Value(),
        "a late stop from an earlier play session consumed the new baseline");
    auto nextStop=content.PrepareStopPlayContent(owners,nextPlay.Value());RequireIdentity(bool(nextStop),"prepare the next independent play stop");nextStop.Value()->Adopt();
    nextStop.Value().reset(); // The adopted candidate still owns Finish on scope exit.
    RequireIdentity(!content.EditPlayBaseline && !content.PlaySession && content.History.Revision()==historyBeforePlay && entities.Count()==1,
        "releasing an adopted stop candidate abandoned its original finish responsibility");
    RequireIdentity(content.EditWorldMember(owners,binding,access,initial.Value()[0],{8,8},ContentInstanceAction::DeleteWorldMember) &&
        entities.Count()==0 && content.Runtime->Instances().empty() && binding.Document.Loose.Entities.empty(),
        "deleting the last World member retained an ambiguous empty author domain");
    auto restoredLast=content.ReplayHistory(owners,binding,access,false,content.History.Revision());
    RequireIdentity(restoredLast && entities.Count()==1 && !entities.Alive(originalWorldEntity) &&
        FindEntity(binding.Document.Loose,{8,8}) && content.ReplayHistory(owners,binding,access,true,content.History.Revision()) && entities.Count()==0,
        "last-member deletion replay lost its author identity or revived the retired native generation");
    RequireIdentity(bool(saved.Value().Close()) && bool(sourceA.Value().File.Close()) && bool(sourceB.Value().File.Close()) &&
        CloseProject(&fixture.Owner,session,&fixture.Error)==1,"lifecycle operations retained original PM observations");
}
