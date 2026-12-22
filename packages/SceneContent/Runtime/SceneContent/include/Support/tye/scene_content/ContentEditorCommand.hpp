#pragma once
#include <SceneContent/include/Support/tye/scene_content/ContentEditorModel.hpp>
#include <Editor/include/Interface/tye/editor/EditorProjectAuthorApi.hpp>
#include <SceneContent/include/Interface/tye/scene_content/ContentPublishApi.hpp>
#include <Editor/include/Support/tye/editor/EditorPanel.hpp>
#include <ProjectManager/include/Interface/tye/project/ProjectAssetIndexApi.hpp>
#include <WorldManager/include/Interface/tye/world/StaticContext.hpp>
#include <deque>
#include <atomic>

namespace tye::scene_content {
inline constexpr TypeId ContentEditorPort=MakeTypeId("tye.scene_content.editor.publish");
// Same-image project composition: one Static transport owns source and other
// asset drafts, so navigation and exit observe their combined author state.
struct ContentEditorExtension {
protected:
    bool WritesAllowed=true;
public:
    virtual ~ContentEditorExtension()=default;
    virtual Result<void> Bind(project::AuthoringAccess)=0;
    virtual Result<void> BindCommand(CommandBindContext&){return Result<void>::Success();}
    virtual void AssetIdentityRegistered(std::string_view){}
    virtual void BindCatalog(std::span<const ContentTypeContract>){}
    virtual void BindPublication(const ContentPublishApi&,ModuleGenerationOwner){}
    virtual void Update(){}
    virtual void SetWritePermission(bool allowed)noexcept{WritesAllowed=allowed;}
    virtual bool Handles(std::string_view)const noexcept=0;
    virtual void Select(std::string_view)=0;
    virtual bool OnEvent(const editor::ButtonEvent&)=0;
    virtual void Build(editor::EditorWindowFrame&)=0;
    virtual void BuildCreation(editor::EditorWindowFrame&){}
    virtual editor::AuthorState State()const noexcept=0;
    virtual std::string_view RequestedSelection()const noexcept{return {};}
    virtual void CompleteSelection()noexcept{}
};
struct ContentEditorLifecycle final {
    std::atomic_bool Unsaved{false},Pending{false};
    std::uint32_t Prepare(const abi::ObjectQuiesceContext& context,abi::ModuleError* error)const noexcept{
        if(context.Reason!=abi::ObjectQuiesceReason::Stop && (Unsaved.load(std::memory_order_acquire) || Pending.load(std::memory_order_acquire))){
            abi::SetModuleError(error,"content.author_draft_busy","Save or discard the source draft and finish its original publication before replacing or removing its author tools.");return 0;}
        return 1;
    }
};
struct ContentEditorCommand final {
    struct FieldTarget {AuthoredId Entity;TypeId Type,Field;ValueKind Kind;AuthoredId Prefab{};};
    struct AssetFieldSelection {FieldTarget Target;AssetReference Before;std::string Source;};
    enum class StructureAction {AddChild,RemoveEntity,MakeRoot,SelectParent,Reparent,AddComponent,RemoveComponent,SelectEntity,PreviousFields,NextFields,ToggleScriptEnabled,DuplicateEntity,PrefabExtra,PrefabPrimary,RemovePrefabReference,SelectPrefabReference,SelectNestedMember,ResetNestedComponent,NestedPreviousFields,NestedNextFields,DissolvePrefabReference};
    struct StructureTarget {StructureAction Action;AuthoredId Entity;TypeId Type=0;};
    std::vector<ContentTypeContract> Catalog;
    std::vector<TypeId> Ports;
    ModuleGenerationOwner Producer;
    ControlBinding<editor::EditorProjectAuthorApi> Editor;
    project::AuthoringBinding Project;
    std::unique_ptr<ContentEditorModel> Model;
    ContentPublishApi Publisher;
    ContentPublishTicket PendingSave;
    std::array<ContentPublishTicket,16> AdmissionProbeTickets{};
    std::optional<ContentEditorModel::Publication> Submitted;
    bool Rebased=false;
    std::vector<ContentPublishImpact> Impacts;
    AssetReference ImpactAsset;
    std::uint32_t ImpactPage=0;
    std::uint64_t DeferredNavigation=0;
    editor::ProjectAuthorToken Token{};
    editor::ProjectAuthorSelection Selection{};
    std::map<std::uint64_t,FieldTarget> Targets;
    std::map<std::uint64_t,ComponentExemption> Exemptions;
    std::map<std::uint64_t,StructureTarget> StructureTargets;
    AuthoredId SelectedParent;
    AuthoredId SelectedEntity;
    std::uint32_t MemberPage=0,RecordPage=0,AddPage=0;
    static constexpr std::size_t MembersPerPage=12,RecordsPerPage=4,TypesPerPage=8,FieldsPerPage=32;
    std::array<std::uint32_t,RecordsPerPage> FieldPages{};
    std::string NewEntityName="Entity";
    std::string NewPrefabPath;
    std::set<std::pair<std::uint64_t,std::uint64_t>> PrefabExtras;
    static constexpr std::uint64_t PrefabPath=0x78001,CreatePrefab=0x78002,ExportPrefab=0x78003;
    std::string ReferencePrefabPath;
    std::uint32_t PrefabReferencePage=0;
    static constexpr std::uint64_t ReferencePath=0x79001,AddReference=0x79002,PreviousReference=0x79003,NextReference=0x79004;
    AuthoredId NestedReference{},NestedMember{};
    std::optional<ContentDocument> NestedDocument;
    std::shared_ptr<const ContentDocument> NestedBaseline;
    std::uint32_t NestedMemberPage=0,NestedRecordPage=0;
    std::array<std::uint32_t,RecordsPerPage> NestedFieldPages{};
    static constexpr std::uint64_t RefreshNested=0x79f10,NestedPrevious=0x79f11,NestedNext=0x79f12,NestedRecordsPrevious=0x79f13,NestedRecordsNext=0x79f14;
    std::string PendingPath,Status;
    std::string NewPath="Source/Assets/Scenes/New.scene";
    ContentDocument (*MakeDefault)()=nullptr;
    std::shared_ptr<ContentEditorLifecycle> Lifecycle;
    std::shared_ptr<ContentEditorExtension> Extension;
    CapabilityLeaseData AssetIndexLease;
    project::abi::ProjectAssetIndexApi AssetIndex;
    project::abi::ProjectAssetIndexPage AssetPage;
    std::vector<project::abi::ProjectAssetLocation> AssetRows;
    bool AssetIndexExpanded=false,AssetIndexRequested=false,AssetIndexUsable=false;
    static constexpr std::uint64_t IndexToggle=0x73000,IndexRefresh=0x73001,IndexPrevious=0x73002,IndexNext=0x73003,IndexCancel=0x73005,IndexDefault=0x73007,IndexRow=0x73010;
    std::optional<AssetFieldSelection> AssetField;
    std::map<std::pair<std::uint64_t,std::uint64_t>,std::string> AssetLabels;
    struct AssetMove {std::array<std::optional<ObservedFile>,4> Files;ContentPublishTicket Ticket;editor::ProjectAuthorSelection Selection;std::string Destination;bool Navigated=false;};
    std::optional<AssetMove> Moving;
    std::string MovePath,MoveStatus;
    static constexpr std::uint64_t MovePathId=0x74000,MoveSubmit=0x74001,MoveCancel=0x74002;
    static constexpr std::uint64_t RegisterIdentity=0x74010;
    std::string IdentityStatus;
    Result<void> (*ValidateMetadata)(const ContentDocument&)=nullptr;
    ContentEditorCommand(std::span<const ContentTypeContract> catalog,std::span<const TypeId> ports,ModuleGenerationOwner producer,ContentDocument(*makeDefault)()=nullptr,std::string newPath="Source/Assets/Scenes/New.scene",std::shared_ptr<ContentEditorLifecycle> lifecycle={},Result<void>(*validateMetadata)(const ContentDocument&)=nullptr,std::shared_ptr<ContentEditorExtension> extension={})
        :Catalog(catalog.begin(),catalog.end()),Ports(ports.begin(),ports.end()),Producer(producer),NewPrefabPath((std::filesystem::path(newPath).parent_path().parent_path()/"Prefabs/New.prefab").generic_string()),ReferencePrefabPath((std::filesystem::path(newPath).parent_path().parent_path()/"Prefabs/New.prefab").generic_string()),NewPath(std::move(newPath)),MakeDefault(makeDefault),Lifecycle(std::move(lifecycle)),Extension(std::move(extension)),ValidateMetadata(validateMetadata){}
    Result<void> Bind(CommandBindContext& bind){
        if(!Producer.IsValid())return Result<void>::Failure("content.editor_owner_invalid","A project author producer needs its actual module generation.");
        auto project=Project.Bind(bind);if(!project)return project;
        const auto* authorContext=static_cast<const project::abi::ProjectAuthorContextV1*>(bind.Resolve(StableTypeIdOf<project::abi::ProjectAuthorContextV1>()));
        auto* capabilities=static_cast<CapabilityContext*>(bind.Resolve(StableTypeIdOf<CapabilityContext>()));
        if(!authorContext || !capabilities)return Result<void>::Failure("project.asset_index_context_missing","Asset author tools require their original project capability context.");
        auto index=capabilities->AcquireDataForOwner({project::abi::ProjectAssetIndexApi::TyeCapabilityId,project::abi::ProjectAssetIndexApi::TyeCapabilityVersion,
            sizeof(project::abi::ProjectAssetIndexApi),project::abi::ProjectAssetIndexApi::TyeCapabilityContractHash},authorContext->Manager);
        if(!index)return Result<void>::Failure(index.GetError());
        AssetIndexLease=std::move(index).Value();
        if(AssetIndexLease.Owner!=authorContext->Manager || !AssetIndexLease.Lifetime || !AssetIndexLease.Interface || AssetIndexLease.InterfaceSize<sizeof(AssetIndex) ||
            AssetIndexLease.Version!=project::abi::ProjectAssetIndexApi::TyeCapabilityVersion || AssetIndexLease.ContractHash!=project::abi::ProjectAssetIndexApi::TyeCapabilityContractHash)
            return Result<void>::Failure("project.asset_index_provider_mismatch","Asset index capability differs from the original project session provider.");
        AssetIndex=*static_cast<const project::abi::ProjectAssetIndexApi*>(AssetIndexLease.Interface);
        if(AssetIndex.StructSize<sizeof(AssetIndex) || AssetIndex.Reserved || !AssetIndex.Context || !AssetIndex.Read)return Result<void>::Failure("project.asset_index_provider_invalid","The original asset index table is incomplete.");
        if(Extension){auto command=Extension->BindCommand(bind);if(!command)return command;auto bound=Extension->Bind(Project.Access());if(!bound)return bound;Extension->BindCatalog(Catalog);}
        const auto* publisher=static_cast<const ContentPublishApi*>(bind.Resolve(StableTypeIdOf<ContentPublishApi>()));
        if(!publisher || publisher->StructSize<sizeof(*publisher) || publisher->InterfaceVersion!=ContentPublishApi::Version ||
            publisher->InterfaceHash!=ContentPublishApi::ContractHash || !publisher->Context || !publisher->Submit || !publisher->Poll || !publisher->Cancel || !publisher->Release || !publisher->ReadImpacts || !publisher->Relocate || !publisher->PublishAsset || !publisher->PublishInstance || !publisher->RefreshSource)
            return Result<void>::Failure("content.publish_context_missing","Content author tools require the Host's project source publication service.");
        Publisher=*publisher;
        if(Extension)Extension->BindPublication(Publisher,Producer);
        auto editor=bind.Write(bind.Get<StaticContext>().Get<editor::EditorProjectAuthorApi>());if(!editor)return Result<void>::Failure(editor.GetError());
        Editor=std::move(editor).Value();Model=std::make_unique<ContentEditorModel>(Project.Access(),Catalog,Ports,ValidateMetadata);return Result<void>::Success();
    }
    static std::string FieldText(const FieldValue& value){
        std::string text;json::AppendJson(text,scene_document::content_json::WriteValue(value));
        if(const auto* string=std::get_if<std::string>(&value))return *string;
        return text;
    }
    void RefreshNestedMembers(){
        NestedBaseline=Model->Snapshot();NestedDocument.reset();if(!NestedReference.IsValid())return;
        auto prepared=Model->PrefabContent(NestedReference);if(prepared)NestedDocument=std::move(prepared).Value();else Status=std::string(prepared.GetError().Message());
        if(NestedDocument && !FindEntity(*NestedDocument,NestedMember)){NestedMember=NestedDocument->Entities.empty()?AuthoredId{}:NestedDocument->Entities.front().Id;NestedRecordPage=0;}
    }
    const ContentRecord* TargetRecord(const FieldTarget& target)const noexcept{
        const auto* document=target.Prefab.IsValid()?(target.Prefab==NestedReference && NestedDocument?&*NestedDocument:nullptr):Model->Document();
        const auto* member=document?FindEntity(*document,target.Entity):nullptr;return member?FindRecord(*member,target.Type):nullptr;
    }
    Result<void> SetTargetField(const FieldTarget& target,FieldValue value){
        return target.Prefab.IsValid()?Model->EditPrefabField(target.Prefab,target.Entity,target.Type,target.Field,std::move(value)):Model->EditField(target.Entity,target.Type,target.Field,std::move(value));
    }
    static std::uint64_t Widget(AuthoredId entity,TypeId type,TypeId field,TypeId seed=MakeTypeId("tye.content.editor.field")){
        auto value=seed;
        for(const auto item:{entity.High,entity.Low,type,field}){value^=item;value*=1099511628211ull;}
        return value|0x8000000000000000ull;
    }
    static std::uint64_t ActionWidget(AuthoredId entity,TypeId type,std::uint64_t action){return Widget(entity,type,action,MakeTypeId("tye.content.editor.action"));}
    bool Editable(const ContentRecord& record,const ContentField& field)const{
        const auto type=std::find_if(Catalog.begin(),Catalog.end(),[&](const auto& row){return row.Type==record.Type;});
        if(type==Catalog.end())return false;
        const auto found=std::find_if(type->Fields.begin(),type->Fields.end(),[&](const auto& row){return row.Id==field.Id;});
        return found!=type->Fields.end() && found->Editable;
    }
    std::string_view TypeName(const ContentRecord& record)const{
        const auto type=std::find_if(Catalog.begin(),Catalog.end(),[&](const auto& row){return row.Type==record.Type;});
        return type!=Catalog.end() && !type->Name.empty()?type->Name:std::string_view("组件");
    }
    std::string_view FieldName(const ContentRecord& record,const ContentField& field)const{
        const auto type=std::find_if(Catalog.begin(),Catalog.end(),[&](const auto& row){return row.Type==record.Type;});
        if(type!=Catalog.end()){const auto found=std::find_if(type->Fields.begin(),type->Fields.end(),[&](const auto& row){return row.Id==field.Id;});if(found!=type->Fields.end() && !found->Name.empty())return found->Name;}
        return "字段";
    }
    void ResultStatus(Result<void> result,std::string_view success){Status=result?std::string(success):std::string(result.GetError().Message());}
    static bool Movable(std::string_view path){auto extension=std::filesystem::path(path).extension().string();for(auto& c:extension)if(c>='A' && c<='Z')c+=char('a'-'A');return extension==".scene" || extension==".prefab" || extension==".material" || extension==".shader" || extension==".tyedata";}
    void QueueMove(const editor::EditorProjectAuthorApi& api,void* instance){
        const auto extra=Extension?Extension->State():editor::AuthorState{};
        if(Moving || PendingSave.IsValid() || DeferredNavigation || Model->Dirty() || extra.Unsaved || extra.Pending){MoveStatus="先保存或放弃草稿，并等待当前作者操作完成";return;}
        editor::ProjectAuthorSelection selected;
        if(api.Selection(instance,&selected)!=editor::Ok || selected.Revision!=Selection.Revision || std::string_view(selected.Path)!=Selection.Path){MoveStatus="所选资产已变化；移动已取消";return;}
        if(!Movable(selected.Path) || !Movable(MovePath) || MovePath==selected.Path){MoveStatus="输入不同的同类型资产路径";return;}
        auto sourceLocation=project::abi::ProjectAssetPath{},destinationLocation=project::abi::ProjectAssetPath{};abi::ModuleError error{};const auto access=Project.Access();
        if(!access.Assets.LocatePath(access.Assets.Context,access.Session,{selected.Path,std::strlen(selected.Path)},&sourceLocation,&error) ||
            !access.Assets.LocatePath(access.Assets.Context,access.Session,{MovePath.data(),MovePath.size()},&destinationLocation,&error)){MoveStatus=std::string(FileError(error,"Asset relocation paths must belong to this project asset root.").Message());return;}
        if(!std::memchr(sourceLocation.ProjectPath,0,sizeof(sourceLocation.ProjectPath)) || !std::memchr(destinationLocation.ProjectPath,0,sizeof(destinationLocation.ProjectPath))){MoveStatus="资产位置超出路径合同";return;}
        AssetMove candidate;candidate.Selection=selected;candidate.Destination=destinationLocation.ProjectPath;
        const std::array paths{std::string(sourceLocation.ProjectPath),std::string(sourceLocation.ProjectPath)+".tyemeta",candidate.Destination,candidate.Destination+".tyemeta"};
        for(std::size_t i=0;i<paths.size();++i){auto file=ObservedFile::Read(access,paths[i]);if(!file){MoveStatus=std::string(file.GetError().Message());return;}candidate.Files[i].emplace(std::move(file).Value());}
        if(!candidate.Files[0]->Exists || !candidate.Files[1]->Exists || candidate.Files[2]->Exists || candidate.Files[3]->Exists){MoveStatus="原资产需要完整身份元数据，目标文件和元数据必须都不存在";return;}
        auto identity=project::DecodeProjectAssetMetadata(candidate.Files[1]->Bytes);if(!identity){MoveStatus=std::string(identity.GetError().Message());return;}
        AssetRelocateRequest request;request.Producer=Producer;request.Asset=identity.Value();
        for(std::size_t i=0;i<candidate.Files.size();++i)request.Inputs[i]=candidate.Files[i]->Observation();
        std::snprintf(request.Source,sizeof(request.Source),"%s",paths[0].c_str());std::snprintf(request.Destination,sizeof(request.Destination),"%s",candidate.Destination.c_str());
        request.Bytes=reinterpret_cast<const std::uint8_t*>(candidate.Files[0]->Bytes.data());request.Count=candidate.Files[0]->Bytes.size();
        request.Metadata=reinterpret_cast<const std::uint8_t*>(candidate.Files[1]->Bytes.data());request.MetadataCount=candidate.Files[1]->Bytes.size();
        if(!Publisher.Relocate(Publisher.Context,&request,&candidate.Ticket,&error)){MoveStatus=std::string(FileError(error,"The original asset relocation request was rejected.").Message());return;}
        Moving.emplace(std::move(candidate));MoveStatus="移动已排队";
    }
    void PollMove(const editor::EditorProjectAuthorApi& api,void* instance){
        if(!Moving)return;auto& move=*Moving;abi::ModuleError error{};
        if(move.Ticket.IsValid()){
            ContentPublishResult result;
            if(!Publisher.Poll(Publisher.Context,move.Ticket,&result,&error)){MoveStatus=std::string(FileError(error,"Asset relocation receipt is unavailable.").Message());return;}
            if(!ContentPublishTerminal(result.Phase))return;
            if(result.Phase==ContentPublishPhase::Completed){
                MoveStatus="资产已移动，身份和引用已保留";
                if(!move.Navigated){api.SelectFile(instance,Token,&move.Selection,{move.Destination.data(),static_cast<std::uint32_t>(move.Destination.size())});move.Navigated=true;AssetLabels.clear();AssetPage={};AssetIndexRequested=true;}
            }else MoveStatus=result.Phase==ContentPublishPhase::Cancelled?"已取消移动；原资产保留":std::string(FileError(result.Error,"Asset relocation failed; original files are retained.").Message());
            if(!Publisher.Release(Publisher.Context,move.Ticket,&error))return;move.Ticket={};
        }
        for(auto& file:move.Files)if(file){auto closed=file->Close();if(!closed){MoveStatus=std::string(closed.GetError().Message());return;}file.reset();}Moving.reset();
    }
    void BuildMove(editor::EditorWindowFrame& frame){
        if(!Movable(Selection.Path) || frame.RemainingWidgets()<6)return;editor::EditorPanel ui(frame);const auto extra=Extension?Extension->State():editor::AuthorState{};
        ui.Section(0x74003,"移动与改名");ui.TextField(MovePathId,"目标资产路径",MovePath,{.Enabled=!Moving});
        ui.Button(MoveSubmit,"移动资产，保留身份",!Moving && !PendingSave.IsValid() && !DeferredNavigation && !Model->Dirty() && !extra.Unsaved && !extra.Pending);
        if(Moving)ui.Button(MoveCancel,"取消资产移动");if(!MoveStatus.empty())ui.Label(0x74004,MoveStatus);
    }
    void ReplayHistory(bool redo){
        if(PendingSave.IsValid() || Moving){Status="等待原作者操作完成后撤销或重做";return;}
        const bool changed=redo?Model->Redo():Model->Undo();
        Status=changed?(redo?"已重做":"已撤销"):Model->HistoryError().empty()?(redo?"没有可重做的修改":"没有可撤销的修改"):std::string(Model->HistoryError());
    }
    void Focus(AuthoredId entity,TypeId type=0){
        AssetField.reset();
        SelectedEntity=entity;RecordPage=0;AddPage=0;FieldPages.fill(0);
        if(const auto* document=Model->Document())for(std::size_t i=0;i<document->Entities.size();++i)if(document->Entities[i].Id==entity){
            MemberPage=static_cast<std::uint32_t>(i/MembersPerPage);
            const auto& records=document->Entities[i].Records;
            for(std::size_t r=0;r<records.size();++r)if(records[r].Type==type)RecordPage=static_cast<std::uint32_t>(r/RecordsPerPage);
            break;
        }
    }
    static std::string_view Clip(std::string_view value){
        auto size=std::min(value.size(),std::size_t{editor::MaxTextBytes});
        if(size<value.size())while(size && (static_cast<unsigned char>(value[size])&0xc0u)==0x80u)--size;
        return value.substr(0,size);
    }
    std::string AssetLabel(const AssetReference& reference){
        const auto key=IdKey(reference.Asset);if(const auto found=AssetLabels.find(key);found!=AssetLabels.end())return found->second;
        project::abi::ProjectAssetId id{reference.Asset.High,reference.Asset.Low};project::abi::ProjectAssetLocation location;abi::ModuleError error{};
        std::string label=content_json::IdText(reference.Asset);
        if(Project.Assets().Resolve(Project.Assets().Context,Project.Session(),&id,1,&location,1,&error) && location.Asset==id && std::memchr(location.ResourcePath,0,sizeof(location.ResourcePath)))label=location.ResourcePath;
        if(AssetLabels.size()>=256)AssetLabels.clear();AssetLabels.emplace(key,label);return label;
    }
    static bool AssetMatches(std::string_view subresource,std::string_view path){
        auto extension=std::filesystem::path(path).extension().string();for(auto& c:extension)if(c>='A' && c<='Z')c+=char('a'-'A');
        return (subresource!="Material" || extension==".material") && (subresource!="Shader" || extension==".shader");
    }
    void Navigate(){
        auto closed=Model->Close(true);if(!closed){Status=std::string(closed.GetError().Message());return;}
        Status="已放弃草稿并重新读取所选内容";Selection.Revision=0;PendingPath.clear();DeferredNavigation=0;SelectedParent={};SelectedEntity={};MemberPage=RecordPage=AddPage=0;FieldPages.fill(0);Impacts.clear();ImpactAsset={};ImpactPage=0;
    }
    void PollSave(){
        if(!PendingSave.IsValid())return;
        for(auto& ticket:AdmissionProbeTickets)if(ticket.IsValid()){
            ContentPublishResult result;abi::ModuleError error{};
            if(!Publisher.Poll(Publisher.Context,ticket,&result,&error) || !ContentPublishTerminal(result.Phase) ||
                !Publisher.Release(Publisher.Context,ticket,&error))return;
            ticket={};
        }
        ContentPublishResult result;abi::ModuleError error{};
        if(!Publisher.Poll(Publisher.Context,PendingSave,&result,&error)){Status=std::string(FileError(error,"Content publication receipt is unavailable.").Message());return;}
        const bool current=Submitted && Model->Opened() && Model->Asset()==Submitted->Asset;
        if(!ContentPublishTerminal(result.Phase)){
            if(current)Status=result.SourceSaved?"源已保存；正在完成实例采用":"正在准备所有已加载实例";
            return;
        }
        if(result.Phase==ContentPublishPhase::Completed && current && !Rebased){
            auto adopted=Model->AdoptPublication(*Submitted);
            if(!adopted){Status=std::string(adopted.GetError().Message());return;}
            Rebased=true;Status=Model->Stale()?"源已保存并完成采用；文件随后发生外部修改，请重新载入":"源已保存，全部已加载实例已采用";
        }else if(result.Phase!=ContentPublishPhase::Completed && current){
            if(std::string_view(result.Error.Code)=="content.source_conflict")Model->MarkStale();
            Status=result.Phase==ContentPublishPhase::Cancelled?"已取消保存；草稿保留":std::string(FileError(result.Error,"Content source publication failed; draft retained.").Message());
        }
        if(current && !DeferredNavigation && result.AffectedInstances){
            if(result.AffectedInstances>64u*MaxInstances){Status="受影响实例报告超过容量；原保存回执仍保留";return;}
            if(Impacts.size()<result.AffectedInstances){std::array<ContentPublishImpact,128> rows{};ContentPublishImpactPage page;
                const auto first=static_cast<std::uint32_t>(Impacts.size());
                if(!Publisher.ReadImpacts(Publisher.Context,PendingSave,first,rows.data(),rows.size(),&page,&error) || page.First!=first || !page.Count ||
                    page.Count>rows.size() || page.Total!=result.AffectedInstances || page.Count>page.Total-first){Status="正在读取受影响实例，原保存回执仍保留";return;}
                for(std::uint32_t i=0;i<page.Count;++i)if(!std::memchr(rows[i].WorldName,0,sizeof(rows[i].WorldName)) || !std::memchr(rows[i].SourceName,0,sizeof(rows[i].SourceName))){Status="受影响实例报告无效";return;}
                Impacts.reserve(page.Total);Impacts.insert(Impacts.end(),rows.begin(),rows.begin()+page.Count);ImpactAsset=Submitted->Asset;
                if(Impacts.size()<page.Total)return;
            }
        }
        if(!Publisher.Release(Publisher.Context,PendingSave,&error))return;
        PendingSave={};Submitted.reset();Rebased=false;
        if(DeferredNavigation)Navigate();
    }
    void Save(){
        if(PendingSave.IsValid() || Moving){Status="作者操作仍在处理";return;}
        auto candidate=Model->PreparePublication();if(!candidate){Status=std::string(candidate.GetError().Message());return;}
        bool cancelForTest=false,admissionForTest=false;
        // Native integration can corrupt the outgoing copy after caller-side
        // validation, proving that the Host invokes the real producer codec.
        // The author draft stays untouched; normal runs have no fault path.
        if(const auto* path=std::getenv("TYE_TEST_CONTENT_PUBLICATION_FAULT_PATH"))if(auto* file=std::fopen(path,"r")){
            char mode[32]{};const auto read=std::fscanf(file,"%31s",mode);std::fclose(file);
            cancelForTest=read==1 && !std::strcmp(mode,"cancel");
            admissionForTest=read==1 && !std::strcmp(mode,"admission");
            if(read==1 && std::strcmp(mode,"none") && !cancelForTest && !admissionForTest){
                auto fault=DecodeContentText(candidate.Value().Text);
                if(!fault || fault.Value().Entities.empty()){Status="Source validation fault fixture is incomplete";return;}
                if(!std::strcmp(mode,"name")){
                    json::Json raw(nullptr);std::string error;
                    if(!json::Parser(candidate.Value().Text).Parse(raw,error)){Status="Source validation fault JSON is invalid";return;}
                    auto* entities=raw.AsObject()->at("entities").AsArray();
                    entities->front().AsObject()->insert_or_assign("name",json::Json(std::string(64,'N')));
                    candidate.Value().Text.clear();json::AppendJson(candidate.Value().Text,raw);
                }else if(!fault.Value().Entities.front().Records.empty()){
                    auto& record=fault.Value().Entities.front().Records.front();
                    if(!std::strcmp(mode,"type"))record.Type=0xdeadbeef00112233ull;
                    else if(!std::strcmp(mode,"schema"))record.Schema^=1;
                    else {Status="Unknown source validation fault fixture";return;}
                }
                if(std::strcmp(mode,"name")){auto text=EncodeContentText(fault.Value());if(!text){Status=std::string(text.GetError().Message());return;}
                    candidate.Value().Text=std::move(text).Value();}
            }
        }
        ContentPublishRequest request;request.Producer=Producer;request.ExpectedRevision=candidate.Value().ExpectedRevision;
        request.Candidate.AssetHigh=candidate.Value().Asset.Asset.High;request.Candidate.AssetLow=candidate.Value().Asset.Asset.Low;
        request.Candidate.Text=candidate.Value().Text.data();request.Candidate.Bytes=candidate.Value().Text.size();
        abi::ModuleError error{};ContentPublishTicket ticket;
        if(!Publisher.Submit(Publisher.Context,&request,&ticket,&error)){Status=std::string(FileError(error,"Content source request was rejected.").Message());return;}
        if(admissionForTest){
            std::uint32_t accepted=1;bool refused=false;
            for(auto& extra:std::span(AdmissionProbeTickets).first(15)){if(!Publisher.Submit(Publisher.Context,&request,&extra,&error)){refused=true;break;}++accepted;}
            if(!refused){auto& excess=AdmissionProbeTickets.back();refused=!Publisher.Submit(Publisher.Context,&request,&excess,&error);
                // Retain even unexpected acceptance until original cleanup;
                // the native assertion can fail without leaking its ticket.
                if(excess.IsValid())++accepted;
            }
            if(const auto* path=std::getenv("TYE_TEST_CONTENT_ADMISSION_TRACE"))if(auto* trace=std::fopen(path,"a")){
                std::fprintf(trace,"accepted=%u refused=%u code=%s\n",accepted,unsigned(refused),error.Code);std::fclose(trace);}
            for(const auto extra:AdmissionProbeTickets)if(extra.IsValid())Publisher.Cancel(Publisher.Context,extra,&error);
            cancelForTest=true;
        }
        if(cancelForTest && !Publisher.Cancel(Publisher.Context,ticket,&error))Status=std::string(FileError(error,"The original queued source cancellation was rejected.").Message());
        Submitted.emplace(std::move(candidate).Value());PendingSave=ticket;Rebased=false;Status="保存已排队";Impacts.clear();ImpactAsset={};ImpactPage=0;
    }
    CommandResult Run(CommandRunContext& run)noexcept{
        struct LifecycleExit {
            ContentEditorCommand& Owner;
            ~LifecycleExit(){if(Owner.Lifecycle){
                const auto extra=Owner.Extension?Owner.Extension->State():editor::AuthorState{};
                Owner.Lifecycle->Unsaved.store((Owner.Model && Owner.Model->Dirty()) || extra.Unsaved,std::memory_order_release);
                Owner.Lifecycle->Pending.store(Owner.PendingSave.IsValid() || Owner.Moving.has_value() || Owner.DeferredNavigation!=0 || extra.Pending,std::memory_order_release);
            }}
        } lifecycleExit{*this};
        try{
            auto borrowed=run.Write(Editor);if(!borrowed)return CommandResult::Failure(Severity::RecoverableError,borrowed.GetError());
            auto lease=std::move(borrowed).Value();const auto& api=lease.Api();
            if(!Token.Value && api.Create(lease.Instance(),Producer,&Token)!=editor::Ok)return CommandResult::Failure(Severity::RecoverableError,"content.editor_create_failed","Project author transport could not create an instance.");
            if(Extension){
                Extension->SetWritePermission(api.CanWrite && api.CanWrite(lease.Instance(),Token)==editor::Ok);
                Extension->Update();
            }
            editor::SnapshotInfo current;api.Describe(lease.Instance(),Token,&current);
            PollSave();
            PollMove(api,lease.Instance());
            if(DeferredNavigation && !PendingSave.IsValid())Navigate();
            editor::ButtonEvent event;
            while(api.Pop(lease.Instance(),Token,&event)==editor::Ok){
                if(event.Stamp.Instance!=Token.Value || event.Stamp.Owner!=Producer)continue;
                const bool writesAllowed=api.CanWrite && api.CanWrite(lease.Instance(),Token)==editor::Ok;
                if(Extension)Extension->SetWritePermission(writesAllowed);
                if(event.WidgetId==RegisterIdentity && event.Kind==editor::ButtonEvent::Action::Activate){
                    if(!writesAllowed){IdentityStatus="停止播放后再登记资产身份";continue;}
                    editor::ProjectAuthorSelection selected;const auto extra=Extension?Extension->State():editor::AuthorState{};
                    if(Moving || PendingSave.IsValid() || Model->Dirty() || extra.Unsaved || extra.Pending){IdentityStatus="先完成当前作者操作后登记资产身份";continue;}
                    if(api.Selection(lease.Instance(),&selected)!=editor::Ok || selected.Revision!=Selection.Revision || std::string_view(selected.Path)!=Selection.Path){IdentityStatus="选择已变化；登记已取消";continue;}
                    const auto& assets=Project.Assets();project::abi::ProjectAssetLocation registered;abi::ModuleError error{};
                    if(!assets.EnsureIdentity(assets.Context,Project.Session(),{selected.Path,std::strlen(selected.Path)},&registered,&error)){IdentityStatus=std::string(FileError(error,"Identity registration failed; original files are retained.").Message());continue;}
                    IdentityStatus="资产身份："+project::AssetIdText(registered.Asset);AssetLabels.clear();AssetPage={};AssetIndexRequested=true;
                    if(Extension && std::memchr(registered.ProjectPath,0,sizeof(registered.ProjectPath)) && std::string_view(registered.ProjectPath)==selected.Path)Extension->AssetIdentityRegistered(registered.ProjectPath);
                    continue;
                }
                if(event.WidgetId==MovePathId && event.Kind==editor::ButtonEvent::Action::EditText){if(!Moving)MovePath.assign(event.Text,event.TextSize);continue;}
                if(event.WidgetId==MoveSubmit && event.Kind==editor::ButtonEvent::Action::Activate){QueueMove(api,lease.Instance());continue;}
                if(event.WidgetId==MoveCancel && event.Kind==editor::ButtonEvent::Action::Activate){if(Moving && Moving->Ticket.IsValid()){abi::ModuleError error{};if(!Publisher.Cancel(Publisher.Context,Moving->Ticket,&error))MoveStatus=std::string(FileError(error,"The original asset relocation already committed.").Message());}continue;}
                if(Moving)continue;
                if(event.Kind==editor::ButtonEvent::Action::Activate && event.WidgetId>=IndexToggle && event.WidgetId<IndexRow+8){
                    if(event.WidgetId==IndexToggle){AssetIndexExpanded=!AssetIndexExpanded;if(AssetIndexExpanded){AssetPage.Revision=0;AssetPage.First=0;AssetIndexRequested=true;}}
                    else if(event.WidgetId==IndexRefresh){AssetLabels.clear();AssetPage.Revision=0;AssetPage.First=0;AssetIndexRequested=true;}
                    else if(event.WidgetId==IndexCancel){AssetField.reset();}
                    else if(event.WidgetId==IndexDefault && AssetField){
                        const auto pending=*AssetField;const auto type=std::find_if(Catalog.begin(),Catalog.end(),[&](const auto& value){return value.Type==pending.Target.Type;});
                        if(type==Catalog.end() || !type->CreateRecord){Status="原组件没有作者默认配方";continue;}
                        auto defaults=type->CreateRecord();if(!defaults){Status=std::string(defaults.GetError().Message());continue;}
                        const auto field=std::find_if(defaults.Value().Fields.begin(),defaults.Value().Fields.end(),[&](const auto& value){return value.Id==pending.Target.Field;});
                        const auto* record=TargetRecord(pending.Target);
                        const ContentField* current=nullptr;if(record){const auto found=std::find_if(record->Fields.begin(),record->Fields.end(),[&](const auto& value){return value.Id==pending.Target.Field;});if(found!=record->Fields.end())current=&*found;}
                        if(field==defaults.Value().Fields.end() || KindOf(field->Value)!=ValueKind::Asset || !current || current->Value!=FieldValue(pending.Before) || Model->Path()!=pending.Source){Status="原资源字段或默认配方已变化；恢复已取消";AssetField.reset();continue;}
                        ResultStatus(SetTargetField(pending.Target,field->Value),"已恢复原组件的默认资源草稿");AssetField.reset();
                    }
                    else if(event.WidgetId==IndexPrevious){AssetPage.First=AssetPage.First>=8?AssetPage.First-8:0;AssetIndexRequested=true;}
                    else if(event.WidgetId==IndexNext){if(AssetPage.First+AssetPage.Count<AssetPage.Total)AssetPage.First+=AssetPage.Count;AssetIndexRequested=true;}
                    else if(event.WidgetId>=IndexRow && AssetIndexUsable && event.WidgetId-IndexRow<AssetRows.size()){
                        const auto& row=AssetRows[event.WidgetId-IndexRow];project::abi::ProjectAssetLocation current;abi::ModuleError error{};
                        if(!Project.Assets().Resolve(Project.Assets().Context,Project.Session(),&row.Asset,1,&current,1,&error))Status=std::string(FileError(error,"The selected asset is no longer indexed.").Message());
                        else if(std::strcmp(current.ProjectPath,row.ProjectPath)){Status="资产位置已变化；请刷新资产索引";AssetIndexUsable=false;}
                        else if(AssetField){
                            const auto pending=*AssetField;const auto* record=TargetRecord(pending.Target);
                            const auto field=record?std::find_if(record->Fields.begin(),record->Fields.end(),[&](const auto& value){return value.Id==pending.Target.Field;}):std::vector<ContentField>::const_iterator{};
                            if(!record || field==record->Fields.end() || KindOf(field->Value)!=ValueKind::Asset || std::get<AssetReference>(field->Value)!=pending.Before || Model->Path()!=pending.Source){Status="原资源字段或草稿已变化；选择已取消";AssetField.reset();continue;}
                            const std::string_view path(row.ProjectPath);
                            if(!AssetMatches(pending.Before.Subresource,path)){Status="请选择匹配的资源类型";continue;}
                            auto value=pending.Before;value.Asset={row.Asset.High,row.Asset.Low};ResultStatus(SetTargetField(pending.Target,value),"已修改资源引用草稿");AssetField.reset();
                        }else if(!api.SelectFile || api.SelectFile(lease.Instance(),Token,&Selection,{row.ProjectPath,static_cast<std::uint32_t>(std::strlen(row.ProjectPath))})!=editor::Ok)Status="当前选择已变化；资产导航已取消";
                    }
                    continue;
                }
                if(Extension && Extension->OnEvent(event))continue;
                if(event.Kind==editor::ButtonEvent::Action::EditText && event.WidgetId==PrefabPath){NewPrefabPath.assign(event.Text,event.TextSize);continue;}
                if(event.Kind==editor::ButtonEvent::Action::EditText && event.WidgetId==ReferencePath){ReferencePrefabPath.assign(event.Text,event.TextSize);continue;}
                if(event.Kind==editor::ButtonEvent::Action::Activate && event.WidgetId==AddReference){auto added=Model->AddPrefabReference(ReferencePrefabPath);Status=added?"已添加 Prefab 引用草稿":std::string(added.GetError().Message());continue;}
                if(event.Kind==editor::ButtonEvent::Action::Activate && event.WidgetId==PreviousReference){if(PrefabReferencePage)--PrefabReferencePage;continue;}
                if(event.Kind==editor::ButtonEvent::Action::Activate && event.WidgetId==NextReference){++PrefabReferencePage;continue;}
                if(event.Kind==editor::ButtonEvent::Action::Activate && event.WidgetId==RefreshNested){RefreshNestedMembers();continue;}
                if(event.Kind==editor::ButtonEvent::Action::Activate && event.WidgetId==NestedPrevious){if(NestedMemberPage)--NestedMemberPage;continue;}
                if(event.Kind==editor::ButtonEvent::Action::Activate && event.WidgetId==NestedNext){++NestedMemberPage;continue;}
                if(event.Kind==editor::ButtonEvent::Action::Activate && event.WidgetId==NestedRecordsPrevious){if(NestedRecordPage)--NestedRecordPage;continue;}
                if(event.Kind==editor::ButtonEvent::Action::Activate && event.WidgetId==NestedRecordsNext){++NestedRecordPage;continue;}
                if(event.Kind==editor::ButtonEvent::Action::Activate && (event.WidgetId==CreatePrefab || event.WidgetId==ExportPrefab)){
                    if(!writesAllowed || PendingSave.IsValid()){Status="停止播放并完成当前保存后再创建 Prefab";continue;}
                    std::vector<AuthoredId> additional;for(const auto& id:PrefabExtras)additional.push_back({id.first,id.second});
                    auto created=event.WidgetId==CreatePrefab?Model->NewPrefab(NewPrefabPath,NewEntityName):Model->SavePrefabAs(NewPrefabPath,SelectedEntity,additional);
                    if(created){PrefabExtras.clear();SelectedEntity=Model->Document()->Primary;SelectedParent={};MemberPage=RecordPage=AddPage=0;FieldPages.fill(0);
                        if(api.SelectFile)api.SelectFile(lease.Instance(),Token,&Selection,{NewPrefabPath.data(),static_cast<std::uint32_t>(NewPrefabPath.size())});}
                    ResultStatus(std::move(created),"已创建独立 Prefab；主实体与显式成员已保存");continue;
                }
                if(event.Kind==editor::ButtonEvent::Action::Activate)if(const auto target=Targets.find(event.WidgetId);target!=Targets.end() && target->second.Kind==ValueKind::Asset){
                    const auto* record=TargetRecord(target->second);
                    if(record){const auto field=std::find_if(record->Fields.begin(),record->Fields.end(),[&](const auto& value){return value.Id==target->second.Field;});
                        if(field!=record->Fields.end() && Editable(*record,*field)){AssetField=AssetFieldSelection{target->second,std::get<AssetReference>(field->Value),std::string(Model->Path())};AssetPage={};AssetIndexRequested=true;}}
                    continue;
                }
                if(event.Kind==editor::ButtonEvent::Action::Undo){ReplayHistory(false);continue;}
                if(event.Kind==editor::ButtonEvent::Action::Redo){ReplayHistory(true);continue;}
                if(event.Kind==editor::ButtonEvent::Action::Activate){
                    if(event.WidgetId==40){if(ImpactPage)--ImpactPage;continue;}
                    if(event.WidgetId==41){if((ImpactPage+1)*16<Impacts.size())++ImpactPage;continue;}
                    if(event.WidgetId==50){if(MemberPage)--MemberPage;continue;}
                    if(event.WidgetId==51){++MemberPage;continue;}
                    if(event.WidgetId==52){if(RecordPage)--RecordPage;FieldPages.fill(0);continue;}
                    if(event.WidgetId==53){++RecordPage;FieldPages.fill(0);continue;}
                    if(event.WidgetId==54){if(AddPage)--AddPage;continue;}
                    if(event.WidgetId==55){++AddPage;continue;}
                    if(event.WidgetId==31){auto added=Model->CreateEntity(NewEntityName);if(added)Focus(added.Value());Status=added?"已添加根实体":std::string(added.GetError().Message());continue;}
                    if(const auto target=StructureTargets.find(event.WidgetId);target!=StructureTargets.end()){
                        const auto action=target->second;
                        if(action.Action==StructureAction::SelectPrefabReference){NestedReference=action.Entity;NestedMember={};NestedMemberPage=NestedRecordPage=0;NestedFieldPages.fill(0);RefreshNestedMembers();continue;}
                        if(action.Action==StructureAction::SelectNestedMember){NestedMember=action.Entity;NestedRecordPage=0;NestedFieldPages.fill(0);continue;}
                        if(action.Action==StructureAction::ResetNestedComponent){ResultStatus(Model->ResetPrefabOverride(NestedReference,action.Entity,action.Type),"已重置嵌套组件为原源值草稿");continue;}
                        if(action.Action==StructureAction::NestedPreviousFields || action.Action==StructureAction::NestedNextFields){if(NestedDocument)if(const auto* member=FindEntity(*NestedDocument,action.Entity))for(std::size_t r=0;r<member->Records.size();++r)if(member->Records[r].Type==action.Type && r/RecordsPerPage==NestedRecordPage){auto& page=NestedFieldPages[r%RecordsPerPage];if(action.Action==StructureAction::NestedPreviousFields){if(page)--page;}else ++page;break;}continue;}
                        if(action.Action==StructureAction::RemovePrefabReference){ResultStatus(Model->RemovePrefabReference(action.Entity),"已移除 Prefab 引用草稿");continue;}
                        if(action.Action==StructureAction::DissolvePrefabReference){ResultStatus(Model->DissolvePrefabReference(action.Entity),"已解散 Prefab 引用；有效成员保留在当前源草稿");continue;}
                        if(action.Action==StructureAction::PrefabExtra){const auto id=IdKey(action.Entity);if(PrefabExtras.contains(id))PrefabExtras.erase(id);else PrefabExtras.insert(id);Status="已更新 Prefab 额外成员选择";continue;}
                        if(action.Action==StructureAction::PrefabPrimary){ResultStatus(Model->SetPrefabPrimary(action.Entity),"已修改 Prefab 主实体草稿");continue;}
                        if(action.Action==StructureAction::SelectEntity){Focus(action.Entity);continue;}
                        if(action.Action==StructureAction::PreviousFields || action.Action==StructureAction::NextFields){
                            if(const auto* document=Model->Document())if(const auto* member=FindEntity(*document,action.Entity))
                                for(std::size_t r=0;r<member->Records.size();++r)if(member->Records[r].Type==action.Type && r/RecordsPerPage==RecordPage){
                                    auto& page=FieldPages[r%RecordsPerPage];if(action.Action==StructureAction::PreviousFields){if(page)--page;}else ++page;break;}
                            continue;
                        }
                        if(action.Action==StructureAction::SelectParent){SelectedParent=action.Entity;Status="已选择父实体";continue;}
                        if(action.Action==StructureAction::AddChild){auto added=Model->CreateEntity(NewEntityName,action.Entity);if(added)Focus(added.Value());Status=added?"已添加子实体":std::string(added.GetError().Message());continue;}
                        if(action.Action==StructureAction::DuplicateEntity){auto copied=Model->DuplicateEntity(action.Entity);if(copied)Focus(copied.Value());Status=copied?"已复制实体子树；内部引用已重映射":std::string(copied.GetError().Message());continue;}
                        Result<void> changed=Result<void>::Success();
                        switch(action.Action){
                        case StructureAction::RemoveEntity:changed=Model->RemoveEntity(action.Entity);break;
                        case StructureAction::MakeRoot:changed=Model->ReparentEntity(action.Entity,{});break;
                        case StructureAction::Reparent:changed=Model->ReparentEntity(action.Entity,SelectedParent);break;
                        case StructureAction::AddComponent:changed=Model->AddDefaultRecord(action.Entity,action.Type);break;
                        case StructureAction::RemoveComponent:changed=Model->RemoveRecord(action.Entity,action.Type);break;
                        case StructureAction::ToggleScriptEnabled:changed=Model->ToggleScriptEnabled(action.Entity,action.Type);break;
                        default:break;
                        }
                        if(changed && action.Action==StructureAction::AddComponent)Focus(action.Entity,action.Type);
                        ResultStatus(std::move(changed),"已修改内容结构草稿");continue;
                    }
                    if(event.WidgetId==20 || (event.WidgetId==22 && MakeDefault)){
                        if(!writesAllowed){Status="停止播放后再创建源资产";continue;}
                        auto created=Model->New(NewPath,event.WidgetId==22?MakeDefault():ContentDocument{});
                        if(created && api.SelectFile)api.SelectFile(lease.Instance(),Token,&Selection,{NewPath.data(),static_cast<std::uint32_t>(NewPath.size())});
                        if(created){SelectedParent={};SelectedEntity={};MemberPage=RecordPage=AddPage=0;FieldPages.fill(0);}ResultStatus(std::move(created),"已创建新 Scene 源资产");continue;
                    }
                    if(event.WidgetId==1)Save();
                    else if(event.WidgetId==2 || event.WidgetId==3){if(writesAllowed)ReplayHistory(event.WidgetId==3);else Status="停止播放后再重放资产历史";}
                    else if(event.WidgetId==4 || (event.WidgetId==5 && !PendingPath.empty()) || event.WidgetId==6){
                        if(PendingSave.IsValid()){DeferredNavigation=event.WidgetId;abi::ModuleError error{};Publisher.Cancel(Publisher.Context,PendingSave,&error);Status="等待原保存事务退出后切换内容";}
                        else {DeferredNavigation=event.WidgetId;Navigate();}
                    }
                    continue;
                }
                if(event.Kind!=editor::ButtonEvent::Action::EditText)continue;
                const std::string text(event.Text,event.TextSize);
                if(event.WidgetId==21){NewPath=text;continue;}
                if(event.WidgetId==30){NewEntityName=text;continue;}
                if(const auto exemption=Exemptions.find(event.WidgetId);exemption!=Exemptions.end()){
                    ResultStatus(Model->SetExemption(exemption->second.Entity,exemption->second.Type,text=="1" || text=="true"),"已修改组件豁免");continue;
                }
                const auto target=Targets.find(event.WidgetId);if(target==Targets.end())continue;
                if(!target->second.Type){ResultStatus(Model->RenameEntity(target->second.Entity,text),"已修改实体名称");continue;}
                FieldValue value;bool parsed=false;
                if(target->second.Kind==ValueKind::Text){value=text;parsed=true;}
                else {
                    json::Json input(nullptr);std::string error;
                    parsed=json::Parser(text).Parse(input,error) && scene_document::content_json::ReadValue(
                        scene_document::content_json::ValueNames[static_cast<unsigned>(target->second.Kind)],input,value);
                }
                if(!parsed){Status="字段值格式无效";continue;}
                ResultStatus(SetTargetField(target->second,std::move(value)),"已修改源资产草稿");
            }
            editor::ProjectAuthorSelection selected;
            if(api.Selection(lease.Instance(),&selected)!=editor::Ok)return CommandResult::Success();
            if(AssetField && AssetField->Source!=selected.Path)AssetField.reset();
            if(AssetIndexRequested){
                std::vector<project::abi::ProjectAssetLocation> rows(8);project::abi::ProjectAssetIndexPage page;abi::ModuleError error{};
                AssetIndexRequested=false;
                if(!AssetIndex.Read(AssetIndex.Context,Project.Session(),AssetPage.Revision,AssetPage.First,rows.data(),rows.size(),&page,&error)){AssetIndexUsable=false;Status=std::string(FileError(error,"Asset index observation failed; refresh to retry.").Message());}
                else if(page.Count>rows.size() || page.First!=AssetPage.First || page.First>page.Total || page.Count>page.Total-page.First || !page.Revision ||
                    std::any_of(rows.begin(),rows.begin()+page.Count,[](const auto& row){return !row.Asset.IsValid() || !std::memchr(row.ProjectPath,0,sizeof(row.ProjectPath)) || !*row.ProjectPath || !std::memchr(row.ResourcePath,0,sizeof(row.ResourcePath));})){
                    AssetIndexUsable=false;Status="资产索引返回了无效目录页";
                }else {rows.resize(page.Count);AssetRows.swap(rows);AssetPage=page;AssetIndexUsable=true;}
            }
            if(Extension && !Extension->RequestedSelection().empty()){
                const auto path=Extension->RequestedSelection();
                if(selected.Revision==Selection.Revision && std::string_view(selected.Path)==Selection.Path && api.SelectFile &&
                    api.SelectFile(lease.Instance(),Token,&selected,{path.data(),static_cast<std::uint32_t>(path.size())})==editor::Ok)
                    api.Selection(lease.Instance(),&selected);
                Extension->CompleteSelection();
            }
            if(selected.Revision!=Selection.Revision || std::string_view(selected.Path)!=Selection.Path){
                NestedReference={};NestedMember={};NestedDocument.reset();NestedBaseline.reset();NestedMemberPage=NestedRecordPage=0;
                PrefabExtras.clear();
                IdentityStatus.clear();
                MovePath=selected.Path;
                const std::string path(selected.Path);auto extension=std::filesystem::path(path).extension().string();for(char& c:extension)if(c>='A'&&c<='Z')c+=char('a'-'A');
                if(extension==".scene" || extension==".prefab"){
                    if(Model->Dirty() && path!=Model->Path()){PendingPath=path;Status="当前内容有未保存修改；保存或放弃后再切换";}
                    else if(path!=Model->Path()){auto opened=Model->OpenPath(path);if(opened){SelectedParent={};SelectedEntity={};MemberPage=RecordPage=AddPage=0;FieldPages.fill(0);}ResultStatus(std::move(opened),"已打开内容源");}
                }
                Selection=selected;
            }
            auto extension=std::filesystem::path(selected.Path).extension().string();for(char& c:extension)if(c>='A'&&c<='Z')c+=char('a'-'A');
            if(Extension)Extension->Select(selected.Path);
            if(NestedReference.IsValid() && NestedBaseline!=Model->Snapshot())RefreshNestedMembers();
            editor::AuthorState authorState;authorState.Unsaved=Model->Dirty();authorState.Pending=PendingSave.IsValid() || Moving.has_value() || DeferredNavigation!=0;
            if(Extension){const auto extra=Extension->State();authorState.Unsaved|=extra.Unsaved;authorState.Pending|=extra.Pending;}
            if(Lifecycle){Lifecycle->Unsaved.store(authorState.Unsaved!=0,std::memory_order_release);Lifecycle->Pending.store(authorState.Pending!=0,std::memory_order_release);}
            if(!api.SetAuthorState || api.SetAuthorState(lease.Instance(),Token,&authorState)!=editor::Ok)return CommandResult::Failure(Severity::RecoverableError,"content.author_state_unavailable","The source author cannot publish its current unsaved state.");
            if(Extension && Extension->Handles(selected.Path)){
                editor::EditorFrameBuilder builder(1);Extension->Build(builder.Frame());
                if(!IdentityStatus.empty() && (extension==".png" || extension==".fbx" || extension==".wav")){
                    auto count=std::min(IdentityStatus.size(),std::size_t{editor::MaxTextBytes});if(count<IdentityStatus.size())while(count && (static_cast<unsigned char>(IdentityStatus[count])&0xc0u)==0x80u)--count;
                    editor::EditorPanel ui(builder.Frame());ui.Label(0x74013,std::string_view(IdentityStatus).substr(0,count));
                }
                BuildMove(builder.Frame());
                editor::WindowInput window;window.Id=1;window.Title={"Inspector",9};window.Layout=editor::WindowLayout::Inspector;window.Dock=editor::WindowDockHint::Right;window.ContentIdentity=MakeTypeId(std::string_view(selected.Path));
                auto input=builder.Input();editor::FrameInput submitted{&window,1,input.data(),static_cast<std::uint32_t>(input.size()),{}};
                if(builder.Status()!=editor::Ok)return CommandResult::Failure(Severity::RecoverableError,"project.asset_author_frame_invalid","Asset author widgets exceeded their copied frame contract.");
                if(api.Submit(lease.Instance(),Token,&selected,&submitted)!=editor::Ok)return CommandResult::Failure(Severity::RecoverableError,"project.asset_author_submit_failed","The original Static author transport rejected its asset frame.");
                return CommandResult::Success();
            }
            if(extension==".png" || extension==".fbx" || extension==".wav"){
                editor::EditorFrameBuilder builder(1);editor::EditorPanel ui(builder.Frame());
                ui.Heading(0x74011,"导入资产");ui.Property(0x74012,"项目路径",std::string_view(selected.Path));
                ui.Button(RegisterIdentity,"登记资产身份",!Moving && !PendingSave.IsValid() && !authorState.Unsaved && !authorState.Pending);
                if(!IdentityStatus.empty())ui.Label(0x74013,IdentityStatus);
                editor::WindowInput window;window.Id=1;window.Title={"Inspector",9};window.Layout=editor::WindowLayout::Inspector;window.Dock=editor::WindowDockHint::Right;window.ContentIdentity=MakeTypeId(std::string_view(selected.Path));
                auto input=builder.Input();editor::FrameInput submitted{&window,1,input.data(),static_cast<std::uint32_t>(input.size()),{}};
                if(builder.Status()!=editor::Ok || api.Submit(lease.Instance(),Token,&selected,&submitted)!=editor::Ok)return CommandResult::Failure(Severity::RecoverableError,"project.asset_registration_frame_failed","The original Static author rejected its asset registration frame.");return CommandResult::Success();
            }
            if(extension!=".scene" && extension!=".prefab" && *selected.Path)return CommandResult::Success();
            editor::EditorFrameBuilder builder(1);auto& frame=builder.Frame();editor::EditorPanel ui(frame);std::deque<std::string> strings;
            const auto own=[&](std::string value)->std::string_view{strings.push_back(std::move(value));return strings.back();};
            ui.Heading(10,Model->Opened()?own(std::filesystem::path(Model->Path()).filename().string()):std::string_view("内容资产"),Model->Dirty()?"未保存":"源资产");
            ui.TextField(21,"新 Scene 路径",NewPath);ui.Button(20,"新建 Scene",!Model->Dirty() && !PendingSave.IsValid());
            ui.TextField(PrefabPath,"新 Prefab 路径",NewPrefabPath);ui.Button(CreatePrefab,"新建 Prefab",!Model->Dirty() && !PendingSave.IsValid());
            if(Model->Opened())ui.Button(ExportPrefab,"将主实体子树与额外成员另存 Prefab",!Model->Dirty() && !PendingSave.IsValid() && SelectedEntity.IsValid());
            if(MakeDefault)ui.Button(22,"新建默认内容",!Model->Dirty() && !PendingSave.IsValid());
            if(Extension && !*selected.Path)Extension->BuildCreation(frame);
            if(!*selected.Path){
                ui.Button(IndexToggle,AssetIndexExpanded?"收起资产索引":"资产索引");
                if(AssetIndexExpanded){
                    ui.Button(IndexRefresh,"刷新资产索引");ui.Label(0x73004,own(std::to_string(AssetPage.Total)+" 个有身份的资产"));
                    for(std::size_t i=0;i<AssetRows.size();++i)ui.Button(IndexRow+i,own(std::string(Clip("打开 "+std::string(AssetRows[i].ProjectPath)))),AssetIndexUsable);
                    ui.Button(IndexPrevious,"上一页资产",AssetIndexUsable && AssetPage.First!=0);ui.Button(IndexNext,"下一页资产",AssetIndexUsable && AssetPage.First+AssetPage.Count<AssetPage.Total);
                }
            }
            ui.Button(1,"保存源资产",Model->Opened() && !PendingSave.IsValid());ui.Button(2,"撤销",Model->CanUndo() && !PendingSave.IsValid());ui.Button(3,"重做",Model->CanRedo() && !PendingSave.IsValid());ui.Button(4,"放弃草稿",Model->Dirty());
            if(Model->Stale())ui.Button(6,Model->Dirty()?"放弃草稿并重新载入":"重新载入源");
            if(!PendingPath.empty())ui.Button(5,"放弃并打开所选内容");
            if(!Impacts.empty() && Model->Asset()==ImpactAsset){
                ui.Section(42,"上次保存受影响实例",own(std::to_string(Impacts.size())+" 个实例；请先重置覆盖、解散关联或保留豁免"));
                ImpactPage=std::min(ImpactPage,static_cast<std::uint32_t>((Impacts.size()-1)/16));
                const auto end=std::min(Impacts.size(),static_cast<std::size_t>((ImpactPage+1)*16));
                const auto clip=[](std::string_view value){auto size=std::min(value.size(),std::size_t{90});if(size<value.size())while(size && (static_cast<unsigned char>(value[size])&0xc0u)==0x80u)--size;return value.substr(0,size);};
                for(std::size_t i=ImpactPage*16;i<end;++i){const auto& impact=Impacts[i];
                    ui.Label(0x36000+i,own(std::string(clip(impact.WorldName))+" · "+std::string(clip(impact.SourceName))+"（实例 "+std::to_string(impact.Ordinal)+"）"));}
                if(Impacts.size()>16){ui.Button(40,"上一页受影响实例",ImpactPage!=0);ui.Button(41,"下一页受影响实例",end<Impacts.size());}
            }
            ui.TextField(30,"新实体名称",NewEntityName);ui.Button(31,"新建根实体",Model->Opened());
            if(SelectedParent.IsValid() && (!Model->Document() || !FindEntity(*Model->Document(),SelectedParent)))SelectedParent={};
            if(SelectedParent.IsValid())ui.Label(32,own(std::string(Clip("已选父实体："+FindEntity(*Model->Document(),SelectedParent)->Name))));
            std::map<std::uint64_t,FieldTarget> targets;std::map<std::uint64_t,ComponentExemption> exemptions;
            std::map<std::uint64_t,StructureTarget> structures;
            const auto action=[&](std::uint64_t key,std::string_view label,StructureTarget target,bool enabled=true){
                if(frame.RemainingWidgets()<2)return;
                structures.emplace(key,target);ui.Button(key,label,enabled);
            };
            if(const auto* document=Model->Document()){
                ui.Section(0x79000,"内容引用",own(std::to_string(document->References.size())+" 个独立内容域"));ui.TextField(ReferencePath,"引用 Prefab 路径",ReferencePrefabPath);ui.Button(AddReference,"添加 Prefab 引用",!PendingSave.IsValid());
                PrefabReferencePage=std::min(PrefabReferencePage,static_cast<std::uint32_t>(document->References.empty()?0:(document->References.size()-1)/8));const auto referenceEnd=std::min(document->References.size(),std::size_t{(PrefabReferencePage+1)*8});
                for(std::size_t i=PrefabReferencePage*8;i<referenceEnd;++i){const auto& reference=document->References[i];
                    ui.Label(ActionWidget(reference.Id,0,14),own(std::string(Clip(AssetLabel(reference.Asset)+" · "+content_json::IdText(reference.Id)))));
                    action(ActionWidget(reference.Id,0,16),own("查看引用成员（引用 "+std::to_string(i+1)+"）"),{StructureAction::SelectPrefabReference,reference.Id});
                    action(ActionWidget(reference.Id,0,15),"移除内容引用",{StructureAction::RemovePrefabReference,reference.Id});
                    action(ActionWidget(reference.Id,0,21),"解散内容引用并保留成员",{StructureAction::DissolvePrefabReference,reference.Id});
                    if(reference.Kind==Prefab)
                        action(ActionWidget(reference.Id,0,12),PrefabExtras.contains(IdKey(reference.Id))?"取消额外 Prefab 成员":"追加额外 Prefab 成员",{StructureAction::PrefabExtra,reference.Id});
                }
                if(document->References.size()>8){ui.Button(PreviousReference,"上一页内容引用",PrefabReferencePage!=0);ui.Button(NextReference,"下一页内容引用",referenceEnd<document->References.size());}
                if(NestedReference.IsValid()){
                    const auto reference=std::find_if(document->References.begin(),document->References.end(),[&](const auto& value){return value.Id==NestedReference;});
                    ui.Section(0x79f00,"嵌套成员");ui.Button(RefreshNested,"刷新嵌套成员");
                    if(reference!=document->References.end() && NestedDocument){
                        NestedMemberPage=std::min(NestedMemberPage,static_cast<std::uint32_t>(NestedDocument->Entities.empty()?0:(NestedDocument->Entities.size()-1)/MembersPerPage));const auto end=std::min(NestedDocument->Entities.size(),std::size_t{(NestedMemberPage+1)*MembersPerPage});
                        for(std::size_t i=NestedMemberPage*MembersPerPage;i<end;++i){const auto& member=NestedDocument->Entities[i];action(ActionWidget(ComposedMemberId(NestedReference,member.Id),0,17),own(std::string(Clip("选择嵌套实体 "+member.Name))),{StructureAction::SelectNestedMember,member.Id});}
                        if(NestedDocument->Entities.size()>MembersPerPage){ui.Button(NestedPrevious,"上一页嵌套实体",NestedMemberPage!=0);ui.Button(NestedNext,"下一页嵌套实体",end<NestedDocument->Entities.size());}
                        if(const auto* entity=FindEntity(*NestedDocument,NestedMember)){
                            const auto id=ComposedMemberId(NestedReference,entity->Id);ui.Section(Widget(id,0,0),own(std::string(Clip("嵌套实体："+entity->Name))));
                            NestedRecordPage=std::min(NestedRecordPage,static_cast<std::uint32_t>(entity->Records.empty()?0:(entity->Records.size()-1)/RecordsPerPage));const auto last=std::min(entity->Records.size(),std::size_t{(NestedRecordPage+1)*RecordsPerPage});
                            if(entity->Records.size()>RecordsPerPage){ui.Button(NestedRecordsPrevious,"上一页嵌套组件",NestedRecordPage!=0);ui.Button(NestedRecordsNext,"下一页嵌套组件",last<entity->Records.size());}
                            for(std::size_t r=NestedRecordPage*RecordsPerPage;r<last && frame.RemainingWidgets()>6;++r){const auto& record=entity->Records[r];const bool allowed=IsExempt(*NestedDocument,entity->Id,record.Type);
                                ui.Section(Widget(id,record.Type,0),TypeName(record));if(!allowed)ui.Label(Widget(id,record.Type,0x7800),"先在原内容资产中允许此组件独立修改");
                                auto& page=NestedFieldPages[r%RecordsPerPage];page=std::min(page,static_cast<std::uint32_t>(record.Fields.empty()?0:(record.Fields.size()-1)/FieldsPerPage));const auto fieldEnd=std::min(record.Fields.size(),std::size_t{(page+1)*FieldsPerPage});
                                if(record.Fields.size()>FieldsPerPage){action(ActionWidget(id,record.Type,19),"上一页嵌套字段",{StructureAction::NestedPreviousFields,entity->Id,record.Type},page!=0);action(ActionWidget(id,record.Type,20),"下一页嵌套字段",{StructureAction::NestedNextFields,entity->Id,record.Type},fieldEnd<record.Fields.size());}
                                for(std::size_t f=page*FieldsPerPage;f<fieldEnd && frame.RemainingWidgets()>3;++f){const auto& field=record.Fields[f];const auto key=Widget(id,record.Type,field.Id,MakeTypeId("tye.content.nested.editor.field"));const auto text=FieldText(field.Value);const bool editable=allowed && Editable(record,field) && text.size()<=editor::MaxTextBytes;
                                    targets.emplace(key,FieldTarget{entity->Id,record.Type,field.Id,KindOf(field.Value),NestedReference});const auto label=FieldName(record,field);
                                    if(editable && KindOf(field.Value)==ValueKind::Asset)ui.Button(key,own(std::string(Clip(std::string(label)+"："+AssetLabel(std::get<AssetReference>(field.Value))))));
                                    else if(editable)ui.TextField(key,label,own(text));else ui.Property(key,label,own(std::string(Clip(text))),{.Enabled=false});
                                }
                                const bool overridden=std::any_of(reference->Overrides.begin(),reference->Overrides.end(),[&](const auto& local){return local.Entity==entity->Id && local.Record.Type==record.Type;});
                                action(ActionWidget(id,record.Type,18),"重置嵌套组件覆盖",{StructureAction::ResetNestedComponent,entity->Id,record.Type},overridden);
                            }
                        }
                    }
                }
                if(!FindEntity(*document,SelectedEntity))SelectedEntity=document->Entities.empty()?AuthoredId{}:document->Entities.front().Id;
                MemberPage=std::min(MemberPage,static_cast<std::uint32_t>(document->Entities.empty()?0:(document->Entities.size()-1)/MembersPerPage));
                ui.Section(33,"实体集合",own(std::to_string(document->Entities.size())+" 个实体"));
                if(document->Kind==Prefab)if(const auto* primary=FindEntity(*document,document->Primary))ui.Property(0x78004,"Prefab 主实体",primary->Name);
                ui.Label(0x78005,"另存 Prefab 默认包含所选主实体子树；其他成员需显式选择");
                const auto memberEnd=std::min(document->Entities.size(),(MemberPage+1)*MembersPerPage);
                for(std::size_t i=MemberPage*MembersPerPage;i<memberEnd;++i){const auto& member=document->Entities[i];
                    action(ActionWidget(member.Id,0,6),own(std::string(Clip("选择实体 "+member.Name))),{StructureAction::SelectEntity,member.Id});
                    action(ActionWidget(member.Id,0,12),own(std::string(Clip((PrefabExtras.contains(IdKey(member.Id))?"取消额外成员 ":"追加额外成员 ")+member.Name))),{StructureAction::PrefabExtra,member.Id});}
                if(document->Entities.size()>MembersPerPage){ui.Button(50,"上一页实体",MemberPage!=0);ui.Button(51,"下一页实体",memberEnd<document->Entities.size());}
                if(const auto* chosen=FindEntity(*document,SelectedEntity)){
                const auto& entity=*chosen;
                if(document->Kind==Prefab)action(ActionWidget(entity.Id,0,13),"设为 Prefab 主实体",{StructureAction::PrefabPrimary,entity.Id},document->Primary!=entity.Id);
                ui.Section(Widget(entity.Id,0,0),own(std::string(Clip(entity.Name))),own(scene_document::content_json::IdText(entity.Id)));
                if(const auto* parent=FindEntity(*document,entity.Parent))ui.Label(34,own(std::string(Clip("父实体："+parent->Name))));
                const auto nameWidget=Widget(entity.Id,0,1);targets.emplace(nameWidget,FieldTarget{entity.Id,0,0,ValueKind::Text});
                if(entity.Name.size()<=editor::MaxTextBytes)ui.TextField(nameWidget,"名称",entity.Name);
                else ui.Property(nameWidget,"名称",own(std::string(Clip(entity.Name))),{.Enabled=false});
                RecordPage=std::min(RecordPage,static_cast<std::uint32_t>(entity.Records.empty()?0:(entity.Records.size()-1)/RecordsPerPage));
                const auto recordEnd=std::min(entity.Records.size(),(RecordPage+1)*RecordsPerPage);
                if(entity.Records.size()>RecordsPerPage){ui.Button(52,"上一页组件",RecordPage!=0);ui.Button(53,"下一页组件",recordEnd<entity.Records.size());}
                for(std::size_t r=RecordPage*RecordsPerPage;r<recordEnd;++r){const auto& record=entity.Records[r];
                    if(frame.RemainingWidgets()<4)break;
                    ui.Section(Widget(entity.Id,record.Type,0),TypeName(record));
                    if(record.Kind<RecordKind::Marker){const auto key=ActionWidget(entity.Id,record.Type,1);exemptions.emplace(key,ComponentExemption{entity.Id,record.Type});
                        ui.ValueField(key,"允许实例独立修改",editor::PropertyValueType::Boolean,IsExempt(*document,entity.Id,record.Type)?"1":"0");}
                    auto& fieldPage=FieldPages[r%RecordsPerPage];fieldPage=std::min(fieldPage,static_cast<std::uint32_t>(record.Fields.empty()?0:(record.Fields.size()-1)/FieldsPerPage));
                    const auto fieldEnd=std::min(record.Fields.size(),(fieldPage+1)*FieldsPerPage);
                    if(record.Fields.size()>FieldsPerPage){
                        action(ActionWidget(entity.Id,record.Type,7),"上一页字段",{StructureAction::PreviousFields,entity.Id,record.Type},fieldPage!=0);
                        action(ActionWidget(entity.Id,record.Type,8),"下一页字段",{StructureAction::NextFields,entity.Id,record.Type},fieldEnd<record.Fields.size());
                    }
                    for(std::size_t f=fieldPage*FieldsPerPage;f<fieldEnd;++f){const auto& field=record.Fields[f];
                        if(frame.RemainingWidgets()<2)break;
                        const auto key=Widget(entity.Id,record.Type,field.Id);const auto label=FieldName(record,field);
                        const auto text=FieldText(field.Value);const auto value=own(std::string(Clip(text)));const bool enabled=Editable(record,field) && text.size()<=editor::MaxTextBytes;
                        targets.emplace(key,FieldTarget{entity.Id,record.Type,field.Id,KindOf(field.Value)});
                        if(enabled && KindOf(field.Value)==ValueKind::Asset)ui.Button(key,own(std::string(Clip(std::string(label)+"："+AssetLabel(std::get<AssetReference>(field.Value))))));
                        else if(enabled)ui.TextField(key,label,value);else ui.Property(key,label,value,{.Enabled=false});
                    }
                    action(ActionWidget(entity.Id,record.Type,2),own("移除 "+std::string(TypeName(record))),{StructureAction::RemoveComponent,entity.Id,record.Type});
                    if(record.Kind==RecordKind::Script)action(ActionWidget(entity.Id,record.Type,9),record.Enabled?"停用脚本":"启用脚本",{StructureAction::ToggleScriptEnabled,entity.Id,record.Type});
                }
                const auto available=std::count_if(Catalog.begin(),Catalog.end(),[&](const auto& type){return type.CreateRecord && !FindRecord(entity,type.Type);});
                AddPage=std::min(AddPage,static_cast<std::uint32_t>(available?(available-1)/TypesPerPage:0));
                std::size_t ordinal=0;
                for(const auto& type:Catalog)if(type.CreateRecord && !FindRecord(entity,type.Type)){
                    if(ordinal/TypesPerPage==AddPage)action(ActionWidget(entity.Id,type.Type,3),own(std::string(Clip("添加 "+std::string(type.Name.empty()?"组件":type.Name)))),{StructureAction::AddComponent,entity.Id,type.Type});
                    ++ordinal;
                }
                if(static_cast<std::size_t>(available)>TypesPerPage){ui.Button(54,"上一页可添加组件",AddPage!=0);ui.Button(55,"下一页可添加组件",(AddPage+1)*TypesPerPage<static_cast<std::size_t>(available));}
                action(ActionWidget(entity.Id,0,1),"添加子实体",{StructureAction::AddChild,entity.Id});
                action(ActionWidget(entity.Id,0,2),"选择为父实体",{StructureAction::SelectParent,entity.Id});
                if(SelectedParent.IsValid() && SelectedParent!=entity.Id)action(ActionWidget(entity.Id,0,3),"移到所选父实体",{StructureAction::Reparent,entity.Id});
                if(entity.Parent.IsValid())action(ActionWidget(entity.Id,0,4),"设为根实体",{StructureAction::MakeRoot,entity.Id});
                action(ActionWidget(entity.Id,0,5),"删除实体子树",{StructureAction::RemoveEntity,entity.Id});
                action(ActionWidget(entity.Id,0,10),"复制实体子树",{StructureAction::DuplicateEntity,entity.Id});
                }
            }
            if(AssetField){
                ui.Section(0x73006,"选择资源");ui.Button(IndexCancel,"取消资源选择");ui.Button(IndexRefresh,"刷新资源列表");
                if(const auto type=std::find_if(Catalog.begin(),Catalog.end(),[&](const auto& value){return value.Type==AssetField->Target.Type;});type!=Catalog.end() && type->CreateRecord)ui.Button(IndexDefault,"恢复组件默认资源");
                for(std::size_t i=0;i<AssetRows.size();++i){const std::string_view path(AssetRows[i].ProjectPath);const auto& key=AssetField->Before.Subresource;
                    const bool type=AssetMatches(key,path);
                    ui.Button(IndexRow+i,own(std::string(Clip("使用 "+std::string(path)))),AssetIndexUsable && type);}
                ui.Button(IndexPrevious,"上一页资源",AssetIndexUsable && AssetPage.First!=0);ui.Button(IndexNext,"下一页资源",AssetIndexUsable && AssetPage.First+AssetPage.Count<AssetPage.Total);
            }
            BuildMove(frame);
            if(!Status.empty())ui.Label(12,own(std::string(Clip(Status))));
            editor::WindowInput window;window.Id=1;window.Title={"Inspector",9};window.Layout=editor::WindowLayout::Inspector;window.Dock=editor::WindowDockHint::Right;window.ContentIdentity=MakeTypeId(std::string_view(selected.Path));
            auto input=builder.Input();editor::FrameInput submitted{&window,1,input.data(),static_cast<std::uint32_t>(input.size()),{}};
            if(builder.Status()!=editor::Ok)return CommandResult::Failure(Severity::RecoverableError,"content.editor_frame_invalid","Content author widgets exceeded their copied frame contract.");
            if(api.Submit(lease.Instance(),Token,&selected,&submitted)==editor::Ok){Targets.swap(targets);Exemptions.swap(exemptions);StructureTargets.swap(structures);}
            return CommandResult::Success();
        }catch(const std::exception& error){return CommandResult::Failure(Severity::RecoverableError,"content.editor_failed",error.what());}
    }
};
} // namespace tye::scene_content
