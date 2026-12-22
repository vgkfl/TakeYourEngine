#pragma once
#include <SceneContent/include/Interface/tye/scene_content/SceneContentControlApi.hpp>
#include <Editor/include/Support/tye/editor/EditorPanel.hpp>
#include <array>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include <set>
#include <cstdio>
#include <cstdlib>

namespace tye::scene_content {
// Copied presentation state only. All mutation goes back through the current
// World Control lease; the panel never retains native owner pointers.
struct ContentInstancePanel final {
    static constexpr std::uint64_t Toggle=0x35000,Path=0x35001,Load=0x35002,Previous=0x35003,Next=0x35004,Confirm=0x35007,Unload=0x35100;
    static constexpr std::uint64_t Undo=0x3500a,Redo=0x3500b,ClearHistory=0x3500c;
    static constexpr std::uint64_t SceneExportPath=0x3500f,SaveWorldScene=0x35010;
    static constexpr std::uint64_t CreateEntity=0x3500e,MemberName=0x35300,CreateChild=0x3530e,MakeRoot=0x35302,
        DeleteMember=0x35304,ConfirmDelete=0x35305,CancelDelete=0x35306,DissolveMember=0x35307,TransformMembership=0x3530c,DuplicateMember=0x3530d;
    static constexpr std::uint32_t PageSize=8,Capacity=128;
    ContentInstanceSnapshot Snapshot;
    std::array<ContentInstanceRow,Capacity> Rows{};
    std::optional<ContentInstanceReceipt> Waiting,Acknowledgment;
    std::optional<ContentInstanceIntent> Intent;
    std::optional<ContentInstanceIntent> DeleteConfirmation;
    std::optional<ContentEditIntent> AssociationIntent;
    std::optional<TyeEcsEntityV1> CreatedEntity;
    struct OutlineRow {
        TyeEcsEntityV1 Entity{};
        EntityAssociation Owner{};
        std::uint32_t Depth=0;
    };
    std::vector<OutlineRow> Outline;
    std::set<std::uint64_t> CollapsedScenes;
    TyeEcsEntityV1 SelectedMember{},OutlineSelection{};
    EntityAssociation MemberOwner;
    bool HasMemberTransform=false;
    std::string SelectedName,OutlineName;
    std::string SourcePath="Source/Assets/Scenes/Default.scene",ExportPath="Source/Assets/Scenes/World.scene",Status;
    bool Available=false,Expanded=false;
    std::uint32_t Page=0;
    ContentInstancePanel()=default;
    explicit ContentInstancePanel(std::string path):SourcePath(std::move(path)){}
    static bool Same(const ContentInstanceReceipt& a,const ContentInstanceReceipt& b)noexcept{
        return a.Request==b.Request && a.Controller==b.Controller && a.Owner==b.Owner;
    }
    static std::string_view Clip(std::string_view text,std::size_t limit){
        auto size=std::min(text.size(),limit);if(size<text.size())while(size && (static_cast<unsigned char>(text[size])&0xc0u)==0x80u)--size;
        return text.substr(0,size);
    }
    void Capture(const SceneContentControlApi* control,const void* world){
        Outline.clear();OutlineSelection={};OutlineName.clear();
        ContentInstanceSnapshot next;std::array<ContentInstanceRow,Capacity> rows{};
        const auto* api=control?control->Instances:nullptr;
        Available=api && api->Read && api->Request && api->Acknowledge && api->ReadOwnership &&
            api->Read(world,0,rows.data(),rows.size(),&next) && next.First==0 && next.Count==next.Total && next.Total<=Capacity;
        if(!Available){CollapsedScenes.clear();Snapshot={};Waiting.reset();Acknowledgment.reset();Intent.reset();CreatedEntity.reset();DeleteConfirmation.reset();AssociationIntent.reset();SelectedMember={};OutlineSelection={};MemberOwner={};return;}
        for(std::uint32_t i=0;i<next.Count;++i)if(!std::memchr(rows[i].Name,0,sizeof(rows[i].Name))){Available=false;return;}
        if(!std::memchr(next.Last.Error.Code,0,sizeof(next.Last.Error.Code)) || !std::memchr(next.Last.Error.Message,0,sizeof(next.Last.Error.Message)) ||
            !std::memchr(next.SourceError.Code,0,sizeof(next.SourceError.Code)) || !std::memchr(next.SourceError.Message,0,sizeof(next.SourceError.Message))){Available=false;return;}
        if(next.Controller!=Snapshot.Controller || next.CanAuthor!=Snapshot.CanAuthor || next.WorldDirty!=Snapshot.WorldDirty || next.UndoCount!=Snapshot.UndoCount ||
            std::strcmp(next.SourceError.Code,Snapshot.SourceError.Code)!=0 || next.Last.Request!=Snapshot.Last.Request || next.Last.State!=Snapshot.Last.State)
            if(const auto* path=std::getenv("TYE_TEST_CONTENT_INSTANCE_TRACE"))if(auto* trace=std::fopen(path,"a")){
                std::fprintf(trace,"snapshot controller=%llu can=%u total=%u request=%llu state=%u code=%s dirty=%u undo=%u sourceCode=%s\n",static_cast<unsigned long long>(next.Controller),next.CanAuthor,next.Total,static_cast<unsigned long long>(next.Last.Request),unsigned(next.Last.State),next.Last.Error.Code,next.WorldDirty,next.UndoCount,next.SourceError.Code);std::fclose(trace);}
        if(Snapshot.Controller && (Snapshot.Controller!=next.Controller || Snapshot.Owner!=next.Owner)){
            CollapsedScenes.clear();
            Waiting.reset();Acknowledgment.reset();Intent.reset();CreatedEntity.reset();DeleteConfirmation.reset();AssociationIntent.reset();SelectedMember={};OutlineSelection={};MemberOwner={};Status="内容控制器已更新";
        }
        if(Waiting && next.Last.Request!=Waiting->Request){Waiting.reset();Status="原操作回执已被收取";}
        const auto state=next.Last.State;
        if(state==ContentInstanceOperationState::Completed || state==ContentInstanceOperationState::Rejected){
            if(Waiting && Same(*Waiting,next.Last)){
                Status=state==ContentInstanceOperationState::Completed?
                    (next.Last.Instance?"内容实例已保存并采用":"内容操作已完成"):std::string(next.Last.Error.Message);
                if(state==ContentInstanceOperationState::Completed && next.Last.CreatedEntity.Slot)CreatedEntity=next.Last.CreatedEntity;
                Waiting.reset();Acknowledgment=next.Last;
            }
        }
        std::erase_if(CollapsedScenes,[&](auto id){
            return std::none_of(rows.begin(),rows.begin()+next.Count,[&](const auto& row){
                return row.Instance==id && !row.WorldOwned && !row.IsPrefab;
            });
        });
        Snapshot=next;Rows=rows;Page=std::min(Page,Snapshot.Count?(Snapshot.Count-1)/PageSize:0u);
    }
    std::string Label(std::uint32_t index)const{
        const auto& row=Rows[index];if(row.WorldOwned)return "World 自有实体";
        std::uint32_t ordinal=1;for(std::uint32_t i=0;i<index;++i)if(!Rows[i].WorldOwned && Rows[i].AssetHigh==row.AssetHigh && Rows[i].AssetLow==row.AssetLow)++ordinal;
        return std::string(Clip(row.Name,128))+"（实例 "+std::to_string(ordinal)+"）";
    }
    std::string OwnershipLabel(const EntityAssociation& owner)const{
        if(!owner.Controller)return "运行时实体";
        if(!owner.Linked)return "World 自有实体";
        for(std::uint32_t i=0;i<Snapshot.Count;++i)if(Rows[i].Instance==owner.Instance)return Label(i);
        return "关联内容";
    }
    // Older projects can use the shared panel with their original author API.
    template<class Action=ContentInstanceAction>
    static constexpr std::optional<Action> SceneExportAction() noexcept {
        if constexpr(requires { Action::SaveWorldScene; })return Action::SaveWorldScene;
        else return std::nullopt;
    }
    static std::uint64_t SceneWidget(std::uint64_t instance){
        return editor::EditorUi::Id("Hierarchy/Scene/"+std::to_string(instance));
    }
    // Group the already copied page by live instance. Keep ECS pre-order and
    // the original member references intact for picking and authoring.
    template<class Range,class Emit>
    void BuildOutline(editor::EditorPanel& ui,const Range& entities,Emit emit) const {
        std::array<std::vector<std::size_t>,Capacity> groups;
        for(std::size_t i=0;i<entities.size();++i){
            const auto* member=i<Outline.size()?&Outline[i]:nullptr;
            if(member && member->Owner.Linked){
                auto end=Rows.begin()+Snapshot.Count;
                const auto found=std::find_if(Rows.begin(),end,[&](const auto& row){
                    return row.Instance==member->Owner.Instance && !row.WorldOwned && !row.IsPrefab;
                });
                if(found!=end){groups[found-Rows.begin()].push_back(i);continue;}
            }
            emit(entities[i],member,0u);
        }
        for(std::uint32_t i=0;i<Snapshot.Count;++i){
            const auto& scene=Rows[i];
            if(scene.WorldOwned || scene.IsPrefab || (groups[i].empty() && scene.Members))continue;
            const auto repeated=std::count_if(Rows.begin(),Rows.begin()+Snapshot.Count,[&](const auto& other){
                return !other.WorldOwned && !other.IsPrefab && std::string_view(other.Name)==scene.Name;
            })>1;
            const auto label=repeated?Label(i):std::string(Clip(scene.Name,128));
            const bool expanded=!CollapsedScenes.contains(scene.Instance);
            ui.TreeItem({.Id=SceneWidget(scene.Instance),.Label=label,.Detail="Scene",
                .HasChildren=!groups[i].empty(),.Expanded=expanded,.Icon=editor::WidgetIcon::Scene});
            if(expanded)for(const auto index:groups[i])emit(entities[index],&Outline[index],1u);
        }
    }
    bool OnEvent(const editor::ButtonEvent& event){
        if(event.Kind==editor::ButtonEvent::Action::ToggleExpanded || event.Kind==editor::ButtonEvent::Action::Activate){
            for(std::uint32_t i=0;i<Snapshot.Count;++i){
                const auto& scene=Rows[i];
                if(scene.WorldOwned || scene.IsPrefab || event.WidgetId!=SceneWidget(scene.Instance))continue;
                if(!CollapsedScenes.erase(scene.Instance))CollapsedScenes.insert(scene.Instance);
                return true;
            }
        }
        if(DropMember(event) || OnMemberEvent(event))return true;
        if(event.WidgetId==Path && event.Kind==editor::ButtonEvent::Action::EditText){SourcePath.assign(event.Text,event.TextSize);return true;}
        if(event.WidgetId==SceneExportPath && event.Kind==editor::ButtonEvent::Action::EditText){ExportPath.assign(event.Text,event.TextSize);return true;}
        if(event.Kind!=editor::ButtonEvent::Action::Activate)return false;
        if(event.WidgetId==Toggle){Expanded=!Expanded;return true;}
        if(event.WidgetId==Previous){if(Page)--Page;return true;}
        if(event.WidgetId==Next){if((Page+1)*PageSize<Snapshot.Count)++Page;return true;}
        if(event.WidgetId==Confirm){
            if(event.TargetLow==Snapshot.Last.Request && event.TargetHigh==Snapshot.Controller &&
                (Snapshot.Last.State==ContentInstanceOperationState::Completed || Snapshot.Last.State==ContentInstanceOperationState::Rejected))Acknowledgment=Snapshot.Last;
            return true;
        }
        if(event.WidgetId==CreateEntity){QueueCreate("Entity",{},{});return true;}
        if(event.WidgetId!=Load && event.WidgetId!=SaveWorldScene && event.WidgetId!=Undo && event.WidgetId!=Redo && event.WidgetId!=ClearHistory && (event.WidgetId<Unload || event.WidgetId>=Unload+Capacity))return false;
        if(const auto* path=std::getenv("TYE_TEST_CONTENT_INSTANCE_TRACE"))if(auto* trace=std::fopen(path,"a")){
            std::fprintf(trace,"panel widget=%llu available=%u can=%u waiting=%u controller=%llu last=%u\n",static_cast<unsigned long long>(event.WidgetId),Available,Snapshot.CanAuthor,unsigned(bool(Waiting)),static_cast<unsigned long long>(Snapshot.Controller),unsigned(Snapshot.Last.State));std::fclose(trace);}
        if(!Available || !Snapshot.CanAuthor || Waiting || Intent){Status="等待原操作完成，或先暂停/停止运行";return true;}
        ContentInstanceIntent input;input.Controller=Snapshot.Controller;input.ControllerOwner=Snapshot.Owner;
        if(event.WidgetId==Undo || event.WidgetId==Redo || event.WidgetId==ClearHistory){
            input.Action=event.WidgetId==Undo?ContentInstanceAction::Undo:event.WidgetId==Redo?ContentInstanceAction::Redo:ContentInstanceAction::ClearHistory;
            input.ExpectedHistoryRevision=Snapshot.HistoryRevision;
        }else if(event.WidgetId==Load){
            if(SourcePath.empty() || SourcePath.size()>=sizeof(input.SourcePath)){Status="请选择项目内的 Scene 路径";return true;}
            std::memcpy(input.SourcePath,SourcePath.data(),SourcePath.size());
        }else if(event.WidgetId==SaveWorldScene){
            const auto action=SceneExportAction();
            if(!action)return false;
            if(ExportPath.empty() || ExportPath.size()>=sizeof(input.SourcePath)){Status="请输入项目内的新 .scene 路径";return true;}
            input.Action=*action;
            input.ExpectedHistoryRevision=Snapshot.HistoryRevision;
            std::memcpy(input.SourcePath,ExportPath.data(),ExportPath.size());
        }else {
            const auto index=static_cast<std::uint32_t>(event.WidgetId-Unload);if(index>=Snapshot.Count)return true;
            const auto& row=Rows[index];
            if(row.WorldOwned || event.TargetLow!=row.Instance || event.TargetHigh!=Snapshot.Controller){Status="所选内容实例已变化";return true;}
            input.Action=ContentInstanceAction::UnloadScene;input.Instance=row.Instance;input.ExpectedSourceRevision=row.SourceRevision;
        }
        Intent=input;return true;
    }
    bool QueueCreate(std::string_view name,TyeEcsEntityV1 parent,std::span<const TypeId> types){
        if(!Ready() || name.empty() || name.size()>256 || types.size()>8){Status="等待原操作完成，或先暂停/停止运行";return false;}
        ContentInstanceIntent intent;intent.Action=ContentInstanceAction::CreateWorldMember;intent.Controller=Snapshot.Controller;intent.ControllerOwner=Snapshot.Owner;
        intent.ExpectedHistoryRevision=Snapshot.HistoryRevision;intent.Parent=parent;intent.ComponentCount=types.size();
        std::copy(types.begin(),types.end(),intent.ComponentTypes);std::memcpy(intent.MemberName,name.data(),name.size());Intent=intent;return true;
    }
    static std::uint64_t EntityLow(TyeEcsEntityV1 entity)noexcept{return (std::uint64_t(entity.Slot)<<32)|entity.Generation;}
    static std::uint64_t EntityHigh(TyeEcsEntityV1 entity)noexcept{return (std::uint64_t(entity.WorldIndex)<<32)|entity.WorldGeneration;}
    void CaptureMember(const SceneContentControlApi* control,const void* world,TyeEcsEntityV1 entity,std::string_view name,bool hasTransform=false){
        EntityAssociation owner;
        if(!Available || !entity.Slot || !control || !control->Instances || !control->Instances->ReadOwnership ||
            !control->Instances->ReadOwnership(world,&entity,&owner,1))owner={};
        SelectedMember=entity;MemberOwner=owner;SelectedName=name;HasMemberTransform=hasTransform;
    }
    bool Ready()const noexcept{return Available && Snapshot.CanAuthor && !Waiting && !Intent && !AssociationIntent;}
    const OutlineRow* FindRow(std::uint64_t low,std::uint64_t high)const noexcept{
        for(const auto& row:Outline)
            if(EntityLow(row.Entity)==low && EntityHigh(row.Entity)==high)return &row;
        return nullptr;
    }
    void AddOutlineRow(TyeEcsEntityV1 entity,const EntityAssociation& owner,std::uint32_t depth,
                       bool selected,std::string_view name){
        Outline.push_back({entity,owner,depth});
        if(selected){OutlineSelection=entity;OutlineName=name;}
    }
    bool CanParent(const EntityAssociation& owner)const noexcept{
        return Ready() && owner.Controller && owner.Controller==Snapshot.Controller &&
            owner.ControllerOwner==Snapshot.Owner && !owner.Linked;
    }
    bool DropMember(const editor::ButtonEvent& event){
        if(event.Kind!=editor::ButtonEvent::Action::Drop || event.Payload.Kind!=editor::DragEntity)return false;
        if(event.Payload.Source.World!=event.Stamp.World || event.Payload.Source.Owner!=event.Stamp.Owner ||
           event.Payload.Source.Instance!=event.Stamp.Instance)return true;
        const auto* source=FindRow(event.Payload.Low,event.Payload.High);
        const auto* parent=FindRow(event.TargetLow,event.TargetHigh);
        const bool root=!event.TargetLow && !event.TargetHigh;
        if(!source || !CanParent(source->Owner) || (!root && (!parent || !CanParent(parent->Owner) ||
            source->Owner.Instance!=parent->Owner.Instance || source->Owner.SourceRevision!=parent->Owner.SourceRevision))){
            Status="只能移动同一 World 内可编辑的实体";return true;
        }
        // The copied rows are in pre-order. The World also validates the full
        // graph at commit, including ancestors hidden by pagination.
        if(parent && parent>=source){
            auto end=source+1;
            while(end<Outline.data()+Outline.size() && end->Depth>source->Depth)++end;
            if(parent<end){Status="不能把实体移到自身或其子级下";return true;}
        }
        ContentInstanceIntent input;
        input.Action=ContentInstanceAction::ReparentWorldMember;
        input.Entity=source->Entity;
        if(parent)input.Parent=parent->Entity;
        input.Controller=Snapshot.Controller;input.ControllerOwner=Snapshot.Owner;
        input.Instance=source->Owner.Instance;input.ExpectedSourceRevision=source->Owner.SourceRevision;
        input.ExpectedHistoryRevision=Snapshot.HistoryRevision;
        Intent=input;DeleteConfirmation.reset();return true;
    }
    bool OnMemberEvent(const editor::ButtonEvent& event){
        switch(event.WidgetId){
            case MemberName:case CreateChild:case MakeRoot:case DeleteMember:case ConfirmDelete:case CancelDelete:
            case DissolveMember:case TransformMembership:case DuplicateMember:break;
            default:return false;
        }
        const bool rename=event.WidgetId==MemberName && event.Kind==editor::ButtonEvent::Action::EditText;
        if(!rename && event.Kind!=editor::ButtonEvent::Action::Activate)return true;
        const auto* row=FindRow(event.TargetLow,event.TargetHigh);
        const auto entity=rename?SelectedMember:OutlineSelection;
        if(event.TargetLow!=EntityLow(entity) || event.TargetHigh!=EntityHigh(entity) || (!rename && !row)){
            Status="所选作者实体已变化";return true;
        }
        const auto& owner=rename?MemberOwner:row->Owner;
        if(!owner.Controller || owner.Controller!=Snapshot.Controller || owner.ControllerOwner!=Snapshot.Owner){Status="所选作者实体已变化";return true;}
        if(event.WidgetId==CancelDelete){DeleteConfirmation.reset();Status.clear();return true;}
        if(!Ready()){Status="等待原操作完成，或先暂停/停止运行";return true;}
        if(event.WidgetId==DissolveMember){
            if(!owner.Linked)return true;
            ContentEditIntent intent;intent.Entity=entity;intent.Controller=Snapshot.Controller;intent.ControllerOwner=Snapshot.Owner;
            intent.ExpectedSourceRevision=owner.SourceRevision;intent.Action=AssociationAction::Dissolve;AssociationIntent=intent;return true;
        }
        if(owner.Linked){Status="请编辑 Scene 源资产，或先解散当前实例关联";return true;}
        if(event.WidgetId==CreateChild){QueueCreate("Entity",entity,{});return true;}
        if(event.WidgetId==TransformMembership){
            if(EntityLow(SelectedMember)!=EntityLow(entity) || EntityHigh(SelectedMember)!=EntityHigh(entity))return true;
            ContentEditIntent intent;intent.Entity=entity;intent.Controller=Snapshot.Controller;intent.ControllerOwner=Snapshot.Owner;intent.Type=MakeTypeId("tye.transform.trs");
            intent.ExpectedSourceRevision=owner.SourceRevision;intent.Action=HasMemberTransform?AssociationAction::RemoveComponent:AssociationAction::AddDefaultComponent;AssociationIntent=intent;return true;
        }
        ContentInstanceIntent intent;intent.Controller=Snapshot.Controller;intent.ControllerOwner=Snapshot.Owner;
        intent.Instance=owner.Instance;intent.ExpectedSourceRevision=owner.SourceRevision;intent.ExpectedHistoryRevision=Snapshot.HistoryRevision;intent.Entity=entity;
        if(rename){
            if(!event.TextSize || event.TextSize>63){Status="实体名称需要 1 到 63 字节";return true;}
            intent.Action=ContentInstanceAction::RenameWorldMember;std::memcpy(intent.MemberName,event.Text,event.TextSize);
        }else if(event.WidgetId==MakeRoot){
            intent.Action=ContentInstanceAction::ReparentWorldMember;
        }else if(event.WidgetId==DuplicateMember){intent.Action=ContentInstanceAction::DuplicateWorldMember;
        }else if(event.WidgetId==DeleteMember){intent.Action=ContentInstanceAction::DeleteWorldMember;DeleteConfirmation=intent;return true;
        }else if(event.WidgetId==ConfirmDelete){if(DeleteConfirmation && EntityLow(DeleteConfirmation->Entity)==event.TargetLow &&
                EntityHigh(DeleteConfirmation->Entity)==event.TargetHigh && DeleteConfirmation->ExpectedSourceRevision==owner.SourceRevision &&
                DeleteConfirmation->ExpectedHistoryRevision==Snapshot.HistoryRevision)Intent=*DeleteConfirmation;
            DeleteConfirmation.reset();return true;
        }else return true;
        Intent=intent;DeleteConfirmation.reset();return true;
    }
    void BuildMember(editor::EditorWindowFrame& frame){
        if(!Available || !SelectedMember.Slot || !MemberOwner.Controller || MemberOwner.Linked)return;
        editor::EditorPanel ui(frame,{EntityLow(SelectedMember),EntityHigh(SelectedMember)});
        ui.TextField(MemberName,"实体名称",SelectedName,{.Enabled=Ready(),.Visual=editor::WidgetVisual::EntityName});
    }
    void BuildMemberContext(editor::EditorWindowFrame& frame){
        const auto target=editor::EditorTarget{EntityLow(OutlineSelection),EntityHigh(OutlineSelection)};
        const auto* row=FindRow(target.Low,target.High);
        if(DeleteConfirmation && (!row || EntityLow(DeleteConfirmation->Entity)!=target.Low ||
            EntityHigh(DeleteConfirmation->Entity)!=target.High || row->Owner.SourceRevision!=DeleteConfirmation->ExpectedSourceRevision ||
            Snapshot.HistoryRevision!=DeleteConfirmation->ExpectedHistoryRevision))DeleteConfirmation.reset();
        if(!Available || !row || !row->Owner.Controller)return;
        editor::EditorPanel ui(frame,target);
        if(row->Owner.Linked){
            ui.ContextAction(DissolveMember,"解散当前实例关联",target,Ready());
            return;
        }
        if(DeleteConfirmation){
            ui.Label(0x35309,"删除「"+std::string(Clip(OutlineName,96))+"」及其所有子实体？");
            for(const auto id:{ConfirmDelete,CancelDelete}){
                editor::EditorWidget action{id,editor::Button,id==ConfirmDelete?"确认删除子树":"取消删除",id==CancelDelete || Ready()};
                action.TargetLow=target.Low;action.TargetHigh=target.High;frame.Add(action);
            }
        }
        ui.ContextAction(CreateChild,"创建子实体",target,Ready());
        ui.ContextAction(DuplicateMember,"复制实体及子树",target,Ready());
        if(row->Depth)ui.ContextAction(MakeRoot,"移到 World 根级",target,Ready());
        if(target.Low==EntityLow(SelectedMember) && target.High==EntityHigh(SelectedMember))
            ui.ContextAction(TransformMembership,
                HasMemberTransform ? "移除 Local Transform" : "添加 Local Transform",target,Ready());
        ui.ContextAction(DeleteMember,"删除实体及子树",target,Ready() && !DeleteConfirmation);
    }
    void Apply(const SceneContentControlApi* control,void* world){
        const auto* api=control?control->Instances:nullptr;if(!Available || !api || !api->Request || !api->Acknowledge)return;
        abi::ModuleError error{};
        if(Acknowledgment){
            if(api->Acknowledge(world,&*Acknowledgment,&error) || std::string_view(error.Code)=="content.instance_receipt_stale")Acknowledgment.reset();
            else return;
        }
        if(AssociationIntent){Status=control->Edit && control->Edit(world,&*AssociationIntent)?"关联处理已排队":"内容关联或编辑状态已变化";AssociationIntent.reset();return;}
        if(!Intent)return;
        ContentInstanceReceipt receipt;
        if(api->Request(world,&*Intent,&receipt,&error)){Waiting=receipt;Status="内容实例操作已排队";}
        else Status=error.Message;
        if(const auto* path=std::getenv("TYE_TEST_CONTENT_INSTANCE_TRACE"))if(auto* trace=std::fopen(path,"a")){
            std::fprintf(trace,"submit request=%llu code=%s message=%s\n",static_cast<unsigned long long>(receipt.Request),error.Code,error.Message);std::fclose(trace);}
        Intent.reset();
    }
    void Build(editor::EditorWindowFrame& frame){
        if(!Available)return;editor::EditorPanel ui(frame);
        ui.ContextAction(CreateEntity,"创建 World 实体",{},Ready());
        ui.Button(Toggle,Expanded?"收起内容实例":"内容实例");
        if(!Expanded){
            if(!Status.empty())ui.Label(0x35006,Clip(Status,editor::MaxTextBytes));
            return;
        }
        const bool prefab=SourcePath.ends_with(".prefab");
        ui.TextField(Path,prefab?"Prefab 资产路径":"Scene 资产路径",SourcePath);ui.Button(Load,prefab?"装载 Prefab":"装载 Scene",Snapshot.CanAuthor && !Waiting && !Intent);
        if constexpr(SceneExportAction().has_value()){
            ui.TextField(SceneExportPath,"新 Scene 路径",ExportPath);
            ui.Button(SaveWorldScene,"将 World 另存为 Scene",Ready() && !Snapshot.WorldDirty && !Snapshot.AuthorPending &&
                !Acknowledgment && !ExportPath.empty());
        }
        if(Snapshot.SourceError.Code[0])ui.Label(0x3500d,Clip(Snapshot.SourceError.Message,editor::MaxTextBytes));
        ui.Button(Undo,"撤销内容修改",Snapshot.CanAuthor && !Waiting && !Intent && Snapshot.UndoCount);
        ui.Button(Redo,"重做内容修改",Snapshot.CanAuthor && !Waiting && !Intent && Snapshot.RedoCount);
        if(Snapshot.UndoCount || Snapshot.RedoCount)ui.Button(ClearHistory,"清除内容撤销记录",Snapshot.CanAuthor && !Waiting && !Intent);
        if(Snapshot.WorldDirty)ui.Label(0x35009,"World 有未保存的实例修改");
        if(!Snapshot.CanAuthor)ui.Label(0x35005,"内容结构修改需要编辑态，或等待原操作完成");
        const auto end=std::min(Snapshot.Count,(Page+1)*PageSize);
        for(std::uint32_t i=Page*PageSize;i<end && frame.RemainingWidgets()>4;++i){const auto& row=Rows[i];
            ui.Label(0x35200+i,Label(i)+" · "+std::to_string(row.Members)+" 个实体 · "+std::to_string(row.Overrides)+" 个覆盖");
            if(!row.WorldOwned){const auto title="卸载 "+Label(i);editor::EditorWidget button{Unload+i,editor::Button,title,Snapshot.CanAuthor && !Waiting && !Intent};
                button.TargetLow=row.Instance;button.TargetHigh=Snapshot.Controller;frame.Add(button);}
        }
        if(Snapshot.Count>PageSize){ui.Button(Previous,"上一页内容实例",Page!=0);ui.Button(Next,"下一页内容实例",end<Snapshot.Count);}
        if(!Waiting && !Acknowledgment && (Snapshot.Last.State==ContentInstanceOperationState::Completed || Snapshot.Last.State==ContentInstanceOperationState::Rejected)){
            ui.Label(0x35008,Snapshot.Last.State==ContentInstanceOperationState::Completed?"上次内容实例操作已完成":Clip(Snapshot.Last.Error.Message,editor::MaxTextBytes));
            editor::EditorWidget confirm{Confirm,editor::Button,"确认上次内容操作"};confirm.TargetLow=Snapshot.Last.Request;confirm.TargetHigh=Snapshot.Controller;frame.Add(confirm);
        }
        if(!Status.empty())ui.Label(0x35006,Clip(Status,editor::MaxTextBytes));
    }
};
} // namespace tye::scene_content
