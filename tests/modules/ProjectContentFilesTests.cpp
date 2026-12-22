#define main ProjectContentFixtureMain
#include "ProjectManagerIdentityTests.cpp"
#undef main
#include <SceneContent/include/Support/tye/scene_content/ContentFiles.hpp>
#include <SceneContent/include/Support/tye/scene_content/ContentEditorModel.hpp>
#include <SceneContent/include/Support/tye/scene_content/ContentEditorCommand.hpp>
#include <SceneContent/include/Support/tye/scene_content/ContentResourceBinding.hpp>
#include <SceneContent/include/Support/tye/scene_content/ContentValidation.hpp>
#include <sys/wait.h>

namespace {
using namespace tye;
using namespace tye::scene_content;
project::AuthoringAccess Access(ProjectManagerState& owner,project_abi::ProjectSessionHandle session){
    auto files=AuthorFileProvider;files.Context=&owner;auto assets=AssetProvider;assets.Context=&owner;
    return {files,assets,session,{},{}};
}
ContentDocument Document(){
    ContentDocument document;
    document.Entities={{{1,1},{},"Root",{{42,1,99,RecordKind::Component,true,{{1,.25f},{2,EntityReference{{1,2}}}}}}},
        {{1,2},{1,1},"Child",{{42,1,99,RecordKind::Component,true,{{1,.5f},{2,EntityReference{{1,1}}}}}}}};
    document.Exemptions={{{1,1},42}};return document;
}
const std::array<FieldContract,2> Fields{{{1,ValueKind::Float32,0,0},{2,ValueKind::Entity,0,0}}};
const std::array Catalog{ContentTypeContract{42,1,99,RecordKind::Component,Fields,{},"Configuration",
    +[](const ContentRecord& record){
        const auto found=std::find_if(record.Fields.begin(),record.Fields.end(),[](const auto& field){return field.Id==1;});
        return found!=record.Fields.end() && std::get<float>(found->Value)>=0 && std::get<float>(found->Value)<=1?
            Result<void>::Success():Result<void>::Failure("test.config_limit","Configuration gain must stay between zero and one.");
    }}};
int Reopen(const char* root,const char* identity){
    ProjectManagerState owner;project_abi::ProjectOpenRequest request;request.ProjectRoot=View(root);
    IdentityFixture callbacks;project_abi::ProjectSessionHandle session;tye::abi::ModuleError error{};
    RequireIdentity(OpenProject(&owner,&request,&session,&callbacks.Sink,&error)==1,"new process opens the saved project");
    const auto id=tye::project::ParseAssetId(identity);RequireIdentity(bool(id),"new process parses persistent asset identity");
    auto loaded=ReadContentSource(Access(owner,session),{{id.Value().High,id.Value().Low},{}});
    RequireIdentity(loaded && loaded.Value().Source->Document.Entities.size()==2 &&
        std::get<float>(FindRecord(*FindEntity(loaded.Value().Source->Document,{1,1}),42)->Fields[0].Value)==.75f,"new process restores saved typed fields");
    RequireIdentity(bool(loaded.Value().File.Close()) && CloseProject(&owner,session,&error)==1,"new process closes its independent source owner");
    return 0;
}
}
int main(int argc,char** argv){
    if(argc==4 && std::string_view(argv[1])=="--reopen")return Reopen(argv[2],argv[3]);
    IdentityFixture f;const auto session=f.Open();const auto access=Access(f.Owner,session);
    ContentEditorLifecycle lifecycle;abi::ObjectQuiesceContext authorQuiesce;abi::ModuleError authorError{};
    lifecycle.Unsaved=true;authorQuiesce.Reason=abi::ObjectQuiesceReason::Reload;
    RequireIdentity(!lifecycle.Prepare(authorQuiesce,&authorError) && std::string_view(authorError.Code)=="content.author_draft_busy","code replacement discarded an unsaved source author");
    lifecycle.Unsaved=false;lifecycle.Pending=true;authorQuiesce.Reason=abi::ObjectQuiesceReason::Uninstall;
    RequireIdentity(!lifecycle.Prepare(authorQuiesce,&authorError),"source author removal abandoned its original publication");
    lifecycle.Pending=false;RequireIdentity(lifecycle.Prepare(authorQuiesce,&authorError),"settled source author could not retire");
    auto document=Document();
    {
        auto leaf=document;leaf.Kind=Prefab;leaf.Primary={1,1};auto child=CreateContentFile(access,"Assets/NestedLeaf.prefab",leaf,Catalog,{});RequireIdentity(bool(child),"create original nested leaf through the PM owner");
        ContentDocument wrapper;wrapper.Kind=Prefab;wrapper.Primary={8,1};wrapper.Entities={{{8,1},{},"Wrapper",{}}};wrapper.References={{{6,1},child.Value(),{}}};
        auto parent=CreateContentFile(access,"Assets/NestedWrapper.prefab",wrapper,Catalog,{});RequireIdentity(bool(parent),"create original nested wrapper source");
        ContentDocument scene;scene.References={{{7,1},parent.Value(),{}},{{7,2},parent.Value(),{}}};auto assembled=CreateContentFile(access,"Assets/Nested.scene",scene,Catalog,{});RequireIdentity(bool(assembled),"create a real Scene with repeated nested Prefab references");
        auto prepared=PrepareContentComposition(access,assembled.Value(),scene);RequireIdentity(prepared && prepared.Value().Value.Document.Entities.size()==6 && prepared.Value().Inputs.size()==2 && prepared.Value().GuardInputs(),"original PM composition did not retain exactly its distinct source observations");
        auto immutable=ReadComposedContentSource(access,assembled.Value());RequireIdentity(immutable && immutable.Value()->Composition && immutable.Value()->Document.References.empty() && immutable.Value()->Document.Entities.size()==6 && AuthoredContent(*immutable.Value()).References.size()==2 && ContentDependencyRevision(*immutable.Value(),child.Value().Asset)!=0 && ContentDependencyRevision(*immutable.Value(),AssetId{999,999})==0,"prepared source snapshot lost authored references, expanded members or original dependency revisions");
        auto contender=ObservedFile::Read(access,"Assets/NestedLeaf.prefab");RequireIdentity(contender && !contender.Value().Prepare(contender.Value().Bytes),"nested source preparation did not retain the original file writer exclusion");
        prepared=Result<PreparedContentComposition>::Failure("fixture.release","release only owned composition guards");
        RequireIdentity(contender.Value().Prepare(contender.Value().Bytes) && contender.Value().CancelPreparation() && contender.Value().Close(),"nested composition guard did not release its original writer for retry");
        ContentEditorModel nested(access,Catalog,{});RequireIdentity(nested.OpenPath("Assets/Nested.scene") && nested.Document()->References.size()==2,"source editor lost authored Prefab references while validating composed member types");
        auto invalid=scene;invalid.References[0].Asset={{999,999},{}};RequireIdentity(!nested.ReplaceDraft(invalid) && !nested.Dirty() && *nested.Document()==scene,"missing nested source changed the valid author draft");
        auto wrapped=PrepareContentComposition(access,parent.Value(),wrapper);RequireIdentity(bool(wrapped),"prepare the original wrapped member override target");const auto member=ComposedMemberId({6,1},{1,1});
        auto record=FindEntity(wrapped.Value().Value.Document,member)->Records[0];record.Fields[0].Value=.9f;
        RequireIdentity(nested.SetPrefabOverride({7,1},member,record) && nested.Dirty() && nested.Document()->References[0].Overrides.size()==1 && nested.Undo() && !nested.Dirty() && nested.Redo() && nested.Save(),"nested component override lost typed source ownership, undo or saved references");
        auto effective=PrepareContentComposition(access,assembled.Value(),*nested.Document());RequireIdentity(effective && std::get<float>(FindEntity(effective.Value().Value.Document,ComposedMemberId({7,1},member))->Records[0].Fields[0].Value)==.9f && std::get<float>(FindEntity(effective.Value().Value.Document,ComposedMemberId({7,2},member))->Records[0].Fields[0].Value)==.25f,"real saved nested override leaked into another reference domain");
        {
            WorldContentDocument authored;
            authored.Loose.Entities.push_back({{9,1},{},"World camera",{}});
            authored.Instances.push_back({{9,2},assembled.Value(),{}});
            auto prefabOverride=leaf.Entities[0].Records[0];
            prefabOverride.Fields[0].Value=.6f;
            authored.Instances.push_back({{9,3},child.Value(),{{{1,1},prefabOverride}}});
            auto exported=MakeWorldScene(authored,[&](const WorldContentInstance& route){
                return Result<DocumentKind>::Success(route.Asset==assembled.Value()?Scene:Prefab);
            });
            RequireIdentity(exported && exported.Value().References.size()==2,"World Scene omitted an original content route");
            auto published=CreateContentFile(access,"Assets/WholeWorld.scene",exported.Value(),Catalog,{});
            RequireIdentity(bool(published),"World Scene export rejected a complete mixed set of content routes");
            auto raw=ReadContentSource(access,published.Value());
            RequireIdentity(raw && raw.Value().Source->Document==exported.Value() && raw.Value().File.Close(),
                "saved World Scene did not retain its original local entities, reference kinds and overrides");
            auto reopen=ReadComposedContentSource(access,published.Value());
            RequireIdentity(reopen && reopen.Value()->Document.Entities.size()==9 &&
                FindEntity(reopen.Value()->Document,{9,1}),"World Scene reopen did not materialize all author content");
            const auto first=ComposedMemberId({9,2},ComposedMemberId({7,1},member));
            const auto second=ComposedMemberId({9,3},{1,1});
            RequireIdentity(std::get<float>(FindEntity(reopen.Value()->Document,first)->Records[0].Fields[0].Value)==.9f &&
                std::get<float>(FindEntity(reopen.Value()->Document,second)->Records[0].Fields[0].Value)==.6f,
                "World Scene round-trip dropped a nested or direct instance override");
            auto wrong=exported.Value();wrong.References[0].Kind=Prefab;
            auto rejected=CreateContentFile(access,"Assets/InvalidWorld.scene",wrong,Catalog,{});
            RequireIdentity(!rejected && rejected.GetError().Code()=="content.prefab_source_kind" &&
                !std::filesystem::exists(f.Root/"Assets/InvalidWorld.scene") &&
                !std::filesystem::exists(f.Root/"Assets/InvalidWorld.scene.tyemeta"),
                "invalid nested source kind published half of a World Scene export");
            const std::array extra{AuthoredId{9,2}};
            RequireIdentity(!SelectPrefabMembers(exported.Value(),{9,1},extra),"Prefab captured a complete nested Scene as a member");
        }
        auto added=nested.AddPrefabReference("Assets/NestedLeaf.prefab");RequireIdentity(added && nested.Document()->References.size()==3 && nested.Undo() && nested.Document()->References.size()==2 && nested.Redo() && std::any_of(nested.Document()->References.begin(),nested.Document()->References.end(),[&](const auto& row){return row.Id==added.Value();}) && nested.RemovePrefabReference(added.Value()) && nested.Document()->References.size()==2,"nested reference add/remove history regenerated identities or lost the source draft");
        const auto linkedDraft=*nested.Document();const auto linkedFile=ObservedFile::Read(access,"Assets/Nested.scene").Value().Bytes;
        auto linkedContent=ReadComposedContentSource(access,assembled.Value());RequireIdentity(bool(linkedContent),"capture original effective nested members before dissolving one reference");
        RequireIdentity(nested.DissolvePrefabReference({7,1}) && nested.Document()->References.size()==1 && nested.Document()->Entities.size()==3 && nested.Undo() && *nested.Document()==linkedDraft && nested.Redo() && nested.Save(),"nested reference dissolve lost effective members, original identities, draft history or source saving");
        auto dissolved=ReadComposedContentSource(access,assembled.Value());RequireIdentity(dissolved && dissolved.Value()->Document==linkedContent.Value()->Document && ObservedFile::Read(access,"Assets/Nested.scene").Value().Bytes!=linkedFile,"nested reference dissolve changed effective values, member identities or internal references");
        RequireIdentity(nested.ReplaceDraft(linkedDraft) && nested.Save(),"restore the owned nested reference fixture through its original author transaction");
        auto original=ReadContentSource(access,child.Value());RequireIdentity(bool(original),"observe leaf before cyclic source save");const auto oldBytes=original.Value().File.Bytes;
        leaf.References={{{9,1},parent.Value(),{}}};auto cycle=SaveContentSource(original.Value().File,leaf,Catalog,{});
        RequireIdentity(!cycle && cycle.GetError().Code()=="content.prefab_cycle" && ObservedFile::Read(access,"Assets/NestedLeaf.prefab").Value().Bytes==oldBytes,"cyclic nested source was published before complete composition validation");
    }
    {
        auto all=document;all.Entities.push_back({{9,9},{},"Explicit external root",{}});
        auto prefab=SelectPrefabMembers(all,{1,1});RequireIdentity(prefab && prefab.Value().Kind==Prefab && prefab.Value().Primary==AuthoredId{1,1} && prefab.Value().Entities.size()==2,"Prefab default membership did not select exactly the primary subtree");
        RequireIdentity(!SelectPrefabMembers(all,{1,2}),"Prefab selection silently absorbed an external reference target");
        const std::array extras{AuthoredId{1,1},AuthoredId{9,9}};prefab=SelectPrefabMembers(all,{1,2},extras);
        RequireIdentity(prefab && prefab.Value().Primary==AuthoredId{1,2} && prefab.Value().Entities.size()==3 && FindEntity(prefab.Value(),{9,9})->Parent==AuthoredId{},"Prefab explicit membership was forced into one subtree");
        ContentEditorModel author(access,Catalog,{});
        RequireIdentity(author.New("Assets/PrefabSource.scene",all) && author.SavePrefabAs("Assets/Explicit.prefab",{1,2},extras) && author.Document()->Kind==Prefab && author.Document()->Entities.size()==3,"explicit Prefab author did not publish its original source/metadata pair");
        const auto identity=author.Asset();RequireIdentity(author.SetPrefabPrimary({9,9}) && author.Dirty() && author.Undo() && author.Document()->Primary==AuthoredId{1,2} && author.Redo() && author.Save(),"Prefab primary editing lost original undo/save ownership");
        auto saved=ReadContentSource(access,identity);RequireIdentity(saved && saved.Value().Source->Document.Primary==AuthoredId{9,9} && saved.Value().Source->Document.Entities.size()==3 && saved.Value().File.Close(),"Prefab primary/explicit members did not survive source reopen");
        RequireIdentity(!author.RemoveEntity({9,9}) && author.Document()->Primary==AuthoredId{9,9},"Prefab primary removal silently orphaned its source");
        RequireIdentity(author.Close() && author.NewPrefab("Assets/Empty.prefab","主实体") && author.Document()->Kind==Prefab && author.Document()->Entities.size()==1 && author.Document()->Entities.front().Id==author.Document()->Primary && author.CanUndo() && author.Undo() && !std::filesystem::exists(f.Root/"Assets/Empty.prefab") && author.Redo() && author.Document()->Kind==Prefab,"new Prefab did not retain paired-file history and its unique primary member");
    }
    {
        auto runtimeAccess=access;runtimeAccess.RuntimeInstance=true;
        auto refused=CreateContentFile(runtimeAccess,"Assets/RuntimeOnly.scene",document,Catalog,{});
        RequireIdentity(!refused && refused.GetError().Code()=="content.runtime_author_write_refused" &&
            !std::filesystem::exists(f.Root/"Assets/RuntimeOnly.scene") && !std::filesystem::exists(f.Root/"Assets/RuntimeOnly.scene.tyemeta"),
            "transient execution created author assets through its copied project access");
    }
    const auto sourceText=EncodeContentText(document).Value();abi::ModuleError validationError{};
    {
        ContentEditorModel creator(access,Catalog,{});
        RequireIdentity(creator.New("Assets/New.scene",document) && creator.CanUndo(),"create a reversible native content asset");
        const auto createdId=creator.Asset();const auto createdBytes=ObservedFile::Read(access,"Assets/New.scene").Value().Bytes;
        f.Write("Assets/Using.scene","{\"asset\":\""+project::AssetIdText({createdId.Asset.High,createdId.Asset.Low})+"\"}");
        RequireIdentity(!creator.Undo() && !creator.HistoryError().empty() && creator.CanUndo() && std::filesystem::exists(f.Root/"Assets/New.scene"),
            "referenced creation undo deleted an asset or consumed its retry record");
        std::filesystem::remove(f.Root/"Assets/Using.scene");
        RequireIdentity(creator.Undo() && !creator.Opened() && creator.CanRedo() && !std::filesystem::exists(f.Root/"Assets/New.scene") &&
            !std::filesystem::exists(f.Root/"Assets/New.scene.tyemeta"),"creation undo did not retire both source and metadata");
        f.Write("Assets/New.scene","external");
        RequireIdentity(!creator.Redo() && creator.CanRedo() && !creator.Opened(),"creation redo overwrote a newly occupied path or consumed history");
        std::filesystem::remove(f.Root/"Assets/New.scene");
        RequireIdentity(creator.Redo() && creator.Asset()==createdId && creator.Document() && creator.CanUndo() &&
            ObservedFile::Read(access,"Assets/New.scene").Value().Bytes==createdBytes,"creation redo changed stable identity or file values");
        RequireIdentity(creator.Undo() && creator.Redo() && creator.Close(),"repeat asset creation history or final owner cleanup failed");
    }
    RequireIdentity(ValidateSourceText(sourceText.data(),sourceText.size(),Catalog,{},63,&validationError)==1,"actual source owner rejected its supported document");
    auto unknownType=document;unknownType.Exemptions.clear();unknownType.Entities[0].Records[0].Type=0x12345678;const auto unknownText=EncodeContentText(unknownType).Value();
    RequireIdentity(!ValidateSourceText(unknownText.data(),unknownText.size(),Catalog,{},63,&validationError) && std::string_view(validationError.Code)=="content.type_missing" &&
        std::string_view(validationError.Message).find("type=305419896")!=std::string_view::npos,
        "source owner accepted an unknown type or omitted the rejected record identity");
    auto wrongSchema=document;wrongSchema.Entities[0].Records[0].Schema^=1;const auto wrongSchemaText=EncodeContentText(wrongSchema).Value();
    RequireIdentity(!ValidateSourceText(wrongSchemaText.data(),wrongSchemaText.size(),Catalog,{},63,&validationError) && std::string_view(validationError.Code)=="content.schema_mismatch",
        "source owner accepted another component schema without a World");
    auto invalidName=document;invalidName.Entities[0].Name=std::string(64,'N');
    RequireIdentity(!ValidateSourceText(sourceText.data(),sourceText.size(),Catalog,{},3,&validationError) && std::string_view(validationError.Code)=="content.entity_name_capacity",
        "a source with no active World bypassed its project name owner capacity");
    RequireIdentity(!ValidateSourceText(nullptr,1,Catalog,{},63,&validationError),"source validation accepted a missing byte range");
    auto outside=CreateContentFile(access,"Other/Outside.scene",document,Catalog,{});
    RequireIdentity(!outside && outside.GetError().Code()=="project.asset_path_outside_root" && !std::filesystem::exists(f.Root/"Other"),
        "new content published an asset or metadata outside its resolvable asset root");
    auto hidden=CreateContentFile(access,"Assets/.Hidden.scene",document,Catalog,{});
    RequireIdentity(!hidden && hidden.GetError().Code()=="project.asset_path_unindexed" && !std::filesystem::exists(f.Root/"Assets/.Hidden.scene.tyemeta"),
        "new content published a persistent identity that the metadata resolver skips");
    auto created=CreateContentFile(access,"Assets/Scenes/示例.scene",document,Catalog,{});
    RequireIdentity(bool(created),"create a complete Scene source and persistent identity");
    RequireIdentity(!CreateContentFile(access,"Assets/Scenes/示例.scene",document,Catalog,{}),"new content replaced an existing source");
    auto loaded=ReadContentSource(access,created.Value());RequireIdentity(bool(loaded),"open Scene by persistent identity");
    const auto before=loaded.Value().Source->Revision;
    auto invalid=document;invalid.Entities[0].Records[0].Fields[0].Value=1.5f;
    auto refused=SaveContentSource(loaded.Value().File,invalid,Catalog,{});
    auto unchanged=ReadContentSource(access,created.Value());
    RequireIdentity(!refused && refused.GetError().Code()=="test.config_limit" && unchanged && unchanged.Value().Source->Revision==before,
        "owner validation without any World published an invalid source or lost the original file");
    RequireIdentity(bool(unchanged.Value().File.Close()),"close owner validation observation");
    for(auto& entity:document.Entities)if(entity.Id==AuthoredId{1,1})entity.Records[0].Fields[0].Value=.75f;
    auto saved=SaveContentSource(loaded.Value().File,document,Catalog,{});
    RequireIdentity(saved && saved.Value().Status==project_abi::AuthorFileWriteStatus::Committed,"save typed Scene source");
    RequireIdentity(bool(loaded.Value().File.Close()),"release saved source observation");
    auto fresh=ReadContentSource(access,created.Value());RequireIdentity(fresh && fresh.Value().Source->Revision!=before,"saved source revision did not change");
    const auto identity=tye::project::AssetIdText({created.Value().Asset.High,created.Value().Asset.Low});
    const auto pid=::fork();RequireIdentity(pid>=0,"spawn independent reopen process");
    if(pid==0){::execl(argv[0],argv[0],"--reopen",f.RootText.c_str(),identity.c_str(),static_cast<char*>(nullptr));::_exit(127);}
    int status=0;while(::waitpid(pid,&status,0)<0 && errno==EINTR){}
    RequireIdentity(WIFEXITED(status) && WEXITSTATUS(status)==0,"independent process failed to reopen the same content");
    auto external=document;external.Entities[0].Name="External";f.Write("Assets/Scenes/示例.scene",EncodeContentText(external).Value());
    auto conflicted=SaveContentSource(fresh.Value().File,document,Catalog,{});
    RequireIdentity(!conflicted,"stale Scene editor overwrote an external source change");
    RequireIdentity(bool(fresh.Value().File.Close()),"release stale editor source");
    ContentEditorModel editor(access,Catalog,{});
    RequireIdentity(bool(editor.OpenPath("Assets/Scenes/示例.scene")) && !editor.Dirty(),"open independent source editor model");
    ContentEditorModel names(access,Catalog,{},+[](const ContentDocument& doc){return ValidateEntityNames(doc,63);});
    RequireIdentity(bool(names.OpenPath("Assets/Scenes/示例.scene")) && !names.RenameEntity({1,1},std::string(64,'X')) && !names.Dirty(),
        "invalid entity metadata replaced a valid source draft");
    RequireIdentity(!names.New("Assets/invalid-name.scene",invalidName) && !std::filesystem::exists(f.Root/"Assets/invalid-name.scene") && names.Opened(),
        "invalid new source metadata published files or lost the current source");
    const auto beforeRejectedPath=*names.Document();const auto openPath=std::string(names.Path());
    RequireIdentity(!names.New("Other/NoAsset.scene",Document()) && names.Opened() && names.Path()==openPath && !names.Dirty() &&
        *names.Document()==beforeRejectedPath && !std::filesystem::exists(f.Root/"Other/NoAsset.scene.tyemeta"),
        "rejected new asset path discarded the existing source model or published metadata");
    RequireIdentity(bool(names.Close()),"release validated metadata source input");
    auto scriptCatalog=Catalog;scriptCatalog[0].Kind=RecordKind::Script;auto scriptDocument=Document();
    for(auto& member:scriptDocument.Entities)for(auto& record:member.Records)record.Kind=RecordKind::Script;
    ContentEditorModel scriptEditor(access,scriptCatalog,{});
    RequireIdentity(scriptEditor.New("Assets/Scenes/Scripts.scene",scriptDocument) && scriptEditor.ToggleScriptEnabled({1,1},42) &&
        !FindRecord(*FindEntity(*scriptEditor.Document(),{1,1}),42)->Enabled && scriptEditor.Undo() &&
        FindRecord(*FindEntity(*scriptEditor.Document(),{1,1}),42)->Enabled && scriptEditor.Redo() && scriptEditor.Save(),
        "source script enable editing lost undo/redo or could not save its owner-validated record");
    auto savedScript=ObservedFile::Read(access,"Assets/Scenes/Scripts.scene");
    RequireIdentity(savedScript && !FindRecord(*FindEntity(DecodeContentText(savedScript.Value().Bytes).Value(),{1,1}),42)->Enabled &&
        savedScript.Value().Close() && scriptEditor.Close(),"source script enable state did not survive its real author file transaction");
    RequireIdentity(!editor.EditField({1,1},42,1,1.5f) && !editor.Dirty(),"rejected domain value destroyed the valid author draft");
    RequireIdentity(bool(editor.EditField({1,1},42,1,.9f)) && editor.Dirty(),"source editor field edit did not mark dirty");
    RequireIdentity(!editor.Close() && editor.Opened(),"unsaved source editor closed without a decision");
    RequireIdentity(editor.Undo() && !editor.Dirty() && editor.Redo() && editor.Dirty(),"source editor undo/redo lost save baseline");
    auto editorSaved=editor.Save();RequireIdentity(editorSaved && editorSaved.Value().Status==project_abi::AuthorFileWriteStatus::Committed && !editor.Dirty(),"source editor save did not adopt new observation");
    RequireIdentity(bool(editor.SetExemption({1,1},42,false)) && editor.Dirty() && editor.Undo() && !editor.Dirty(),"exemption edit was not undoable");
    auto added=editor.CreateEntity("新成员",{1,2});
    RequireIdentity(added && editor.Dirty() && FindEntity(*editor.Document(),added.Value())->Parent==AuthoredId{1,2},"new author member lost its stable identity or parent");
    const auto structure=*editor.Document();
    auto duplicated=editor.DuplicateEntity({1,1});
    RequireIdentity(duplicated && duplicated.Value()!=AuthoredId{1,1} && editor.Document()->Entities.size()>structure.Entities.size() &&
        FindEntity(*editor.Document(),duplicated.Value())->Name==FindEntity(structure,{1,1})->Name+" (Copy)","source duplicate reused its author identity or lost the root name");
    RequireIdentity(editor.Undo() && *editor.Document()==structure && editor.Redo() && FindEntity(*editor.Document(),duplicated.Value()) &&
        editor.Undo() && *editor.Document()==structure,"source duplicate undo/redo lost its exact draft baseline or generated another identity");
    RequireIdentity(!editor.ReparentEntity({1,1},added.Value()) && *editor.Document()==structure,"cyclic reparent changed the author draft");
    RequireIdentity(bool(editor.ReparentEntity(added.Value(),{})) && editor.Undo() && *editor.Document()==structure,"reparent was not one undoable author transaction");
    RequireIdentity(bool(editor.AddRecord(added.Value(),Document().Entities[0].Records[0])) &&
        !editor.AddRecord(added.Value(),Document().Entities[0].Records[0]),"component addition accepted a duplicate type");
    RequireIdentity(bool(editor.SetExemption(added.Value(),42,true)) && bool(editor.RemoveRecord(added.Value(),42)) &&
        !IsExempt(*editor.Document(),added.Value(),42) && editor.Undo() && IsExempt(*editor.Document(),added.Value(),42),"component removal lost the exemption or undo contract");
    RequireIdentity(bool(editor.RemoveEntity(added.Value())) && editor.Undo() && FindEntity(*editor.Document(),added.Value()),"member subtree removal was not undoable");
    const auto referenced=*editor.Document();
    RequireIdentity(!editor.RemoveEntity({1,2}) && *editor.Document()==referenced,"member deletion silently erased another member's reference");
    while(editor.Dirty())RequireIdentity(editor.Undo(),"structural history could not return to the saved author baseline");
    RequireIdentity(bool(editor.EditField({1,1},42,1,.8f)),"prepare a source draft for Host publication");
    auto publication=editor.PreparePublication();RequireIdentity(bool(publication),"snapshot a stable source publication draft");
    RequireIdentity(bool(editor.EditField({1,1},42,1,.85f)),"continue editing while the submitted draft is pending");
    auto hostFile=ReadContentSource(access,created.Value());RequireIdentity(bool(hostFile),"Host reads the submitted source identity");
    auto hostSaved=SaveContentSource(hostFile.Value().File,*publication.Value().Document,Catalog,{});
    RequireIdentity(hostSaved && hostSaved.Value().Status==project_abi::AuthorFileWriteStatus::Committed,"Host publishes the exact submitted draft");
    RequireIdentity(bool(hostFile.Value().File.Close()) && bool(editor.AdoptPublication(publication.Value())) && editor.Dirty() &&
        std::get<float>(FindRecord(*FindEntity(*editor.Document(),{1,1}),42)->Fields[0].Value)==.85f,
        "late source completion overwrote edits made after submission");
    auto newer=editor.Save();RequireIdentity(newer && newer.Value().Status==project_abi::AuthorFileWriteStatus::Committed && !editor.Dirty(),"new draft did not use the published baseline observation");
    RequireIdentity(bool(editor.Close()),"close saved source editor model");
    const std::string worldText=R"({"schemaVersion":2,"name":"Author World","validation":"safe","install":[],"optionalCommands":[],"commandPortDependencies":[],"entities":[],"instances":[]})";
    f.Write("Assets/Worlds/Author.world",worldText);
    WorldContentBinding world;world.Path="Assets/Worlds/Author.world";
    auto definition=project::ParseWorldDocument(worldText);RequireIdentity(bool(definition),"parse the real author World fixture");
    world.Definition=definition.Value();world.Document.Loose=Document();
    RequireIdentity(!world.SaveWorld(access),"World save silently discarded source component exemptions");
    world.Document.Loose.Exemptions.clear();
    RequireIdentity(bool(world.SaveWorld(access)),"save World-owned content through the original PM file transaction");
    auto worldFile=ObservedFile::Read(access,world.Path);RequireIdentity(bool(worldFile),"read the saved World source");
    auto savedWorld=project::ParseWorldDocument(worldFile.Value().Bytes);
    auto savedContent=savedWorld?DecodeWorldContent(savedWorld.Value()):Result<WorldContentDocument>::Failure(savedWorld.GetError());
    RequireIdentity(savedContent && savedContent.Value().Loose==world.Document.Loose,"World save did not preserve its prepared author values");
    RequireIdentity(bool(worldFile.Value().Close()),"release the World source observation");
    auto externalWorld=*world.Definition;externalWorld.Object.insert_or_assign("name",json::Json(std::string("External World")));
    auto externalWorldText=EncodeWorldContent(externalWorld,world.Document);RequireIdentity(bool(externalWorldText),"encode an external World edit");
    f.Write(world.Path,externalWorldText.Value());world.Document.Loose.Entities[0].Name="Local World Draft";
    auto worldConflict=world.SaveWorld(access);
    RequireIdentity(!worldConflict && worldConflict.GetError().Code()=="content.world_conflict" &&
        world.Document.Loose.Entities[0].Name=="Local World Draft","a stale World writer lost its draft or overwrote external content");
    project_abi::ProjectAssetId reserved;
    auto assets=AssetProvider;assets.Context=&f.Owner;
    RequireIdentity(assets.Generate(assets.Context,session,&reserved,&f.Error)==1,"propose interrupted-creation identity");
    f.Write("Assets/resumed.scene.tyemeta",tye::project::EncodeProjectAssetMetadata(reserved).Value());
    auto resumed=CreateContentFile(access,"Assets/resumed.scene",Document(),Catalog,{});
    RequireIdentity(resumed && resumed.Value().Asset==AssetId{reserved.High,reserved.Low},"metadata-only creation lost its persistent identity on retry");
    const auto duplicateMetadata=tye::project::EncodeProjectAssetMetadata({created.Value().Asset.High,created.Value().Asset.Low}).Value();
    f.Write("Assets/duplicate-recovery.scene.tyemeta",duplicateMetadata);
    auto duplicateRecovery=CreateContentFile(access,"Assets/duplicate-recovery.scene",Document(),Catalog,{});
    RequireIdentity(!duplicateRecovery && duplicateRecovery.GetError().Code()=="project.asset_identity_duplicate" &&
        !std::filesystem::exists(f.Root/"Assets/duplicate-recovery.scene"),"metadata recovery published a second source for an existing asset identity");
    auto preservedMetadata=ObservedFile::Read(access,"Assets/duplicate-recovery.scene.tyemeta");
    RequireIdentity(preservedMetadata && preservedMetadata.Value().Bytes==duplicateMetadata && preservedMetadata.Value().Close(),"refused metadata recovery overwrote the original input");
    std::filesystem::remove(f.Root/"Assets/duplicate-recovery.scene.tyemeta");
    auto dependencyDocument=Document();dependencyDocument.Entities[0].Records[0].Fields.push_back({3,AssetReference{created.Value().Asset,"Content"}});
    auto dependencyFields=std::vector<FieldContract>(Fields.begin(),Fields.end());dependencyFields.push_back({3,ValueKind::Asset,0,0,true,"Dependency"});
    auto dependencyTypes=Catalog;dependencyTypes[0].Fields=dependencyFields;
    dependencyDocument.Entities[1].Records[0].Fields.push_back({3,AssetReference{created.Value().Asset,"Content"}});
    struct ResolutionCounter {project::abi::ProjectAssetApi Original;std::uint32_t Calls=0;} resolver{access.Assets};
    auto countedAccess=access;countedAccess.Assets.Context=&resolver;
    countedAccess.Assets.Resolve=+[](void* context,project::abi::ProjectSessionHandle session,const project::abi::ProjectAssetId* ids,std::uint32_t count,
        project::abi::ProjectAssetLocation* output,std::uint32_t capacity,abi::ModuleError* error)noexcept{
        auto& counter=*static_cast<ResolutionCounter*>(context);++counter.Calls;
        return counter.Original.Resolve(counter.Original.Context,session,ids,count,output,capacity,error);
    };
    RequireIdentity(bool(ValidateAssetReferences(countedAccess,dependencyDocument)) && resolver.Calls==1,
        "duplicate author asset references repeated project scans or bypassed the original resolver");
    auto dependencyAsset=CreateContentFile(access,"Assets/dependencies.scene",dependencyDocument,dependencyTypes,{});
    RequireIdentity(bool(dependencyAsset),"save a real source with persistent asset dependencies");
    auto dependencyFile=ReadContentSource(access,dependencyAsset.Value());RequireIdentity(bool(dependencyFile),"load real persistent asset dependencies");
    const auto dependencyOriginal=dependencyFile.Value().File.Bytes;
    auto missingDependency=dependencyDocument;
    missingDependency.Entities[0].Records[0].Fields.back().Value=AssetReference{{0xdeadbeef,0x12345678},"Content"};
    auto dependencyRefused=SaveContentSource(dependencyFile.Value().File,missingDependency,dependencyTypes,{});
    auto dependencyUnchanged=ObservedFile::Read(access,"Assets/dependencies.scene");
    RequireIdentity(!dependencyRefused && dependencyRefused.GetError().Message().find("field 0000000000000003")!=std::string_view::npos &&
        dependencyRefused.GetError().Message().find("component 000000000000002a")!=std::string_view::npos &&
        dependencyUnchanged && dependencyUnchanged.Value().Bytes==dependencyOriginal,"missing dependency save omitted record context or overwrote the original source");
    RequireIdentity(bool(dependencyUnchanged.Value().Close()),"release rejected dependency verification input");
    RequireIdentity(bool(dependencyFile.Value().File.Close()),"release dependency save input");
    f.Write("Assets/dependencies.scene",EncodeContentText(missingDependency).Value());
    auto invalidDependencyLoad=ReadContentSource(access,dependencyAsset.Value());
    RequireIdentity(!invalidDependencyLoad && invalidDependencyLoad.GetError().Message().find("field 0000000000000003")!=std::string_view::npos,
        "a missing author dependency was accepted on source load");
    f.Write("Assets/dependencies.scene",dependencyOriginal);
    auto dependencyRetry=ReadContentSource(access,dependencyAsset.Value());RequireIdentity(dependencyRetry && dependencyRetry.Value().File.Close(),"failed dependency validation retained observations or prevented retry");
    RequireIdentity(CloseProject(&f.Owner,session,&f.Error)==1,"close content file fixture");
    return 0;
}
