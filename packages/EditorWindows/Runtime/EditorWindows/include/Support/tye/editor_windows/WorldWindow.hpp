#pragma once

#include <EditorWindows/include/Support/tye/editor_windows/Defaults.hpp>
#include <Editor/include/Support/tye/editor/EditorPanel.hpp>

namespace tye::editor::defaults {

// The project owns the selection model and all writes. These templates only
// project copied rows/fields and forward events to that model.
template<class EntityPanelModel>
class HierarchyWindow : public EditorSmallWindow {
public:
    static constexpr auto TyeEditorWindow = WorldLayout::Hierarchy;
    explicit HierarchyWindow(EntityPanelModel& model):Model(model){}
    bool SupportsBudgetMessage() const noexcept override {return true;}
    static constexpr std::uint64_t WorldRoot=0x10000;
    void OnEvent(const editor::ButtonEvent& event) override {
        if(event.WidgetId==WorldRoot){
            if(event.Kind==editor::ButtonEvent::Action::Activate){
                Model.WorldSelected=true;Model.HasSelection=false;Model.MaterialInspector.Selected=false;
                if(!Model.Locked)Model.HasTarget=false;
                return;
            }
        }
        Model.OnHierarchy(event);
    }
    void Build(editor::EditorWindowFrame& frame) override {
        editor::EditorPanel ui(frame);
        auto& content=Model.ContentInstances;
        if(Model.EcsInstalled){
            ui.TreeItem({.Id=WorldRoot,.Label="World",.Detail=Model.RuntimeDebug?"运行中":"编辑器",
                .Selected=Model.WorldSelected,
                .DropKinds=content.Ready()?std::uint32_t(editor::DragEntity):0u,.Icon=editor::WidgetIcon::World});
            content.BuildMemberContext(frame);
        }else ui.Label(0x10000,"ECS is not installed in this World.");
        if(Model.EcsInstalled) {
            const bool canAuthor=content.Ready();
            ui.ContextAction(EntityPanelModel::CreateCanvas,"创建 UI Canvas",{},canAuthor);
            ui.ContextAction(EntityPanelModel::CreateText,"创建 UI Text",{},canAuthor && Model.HasSelection);
            if constexpr(requires{EntityPanelModel::CreateContainer;})
                ui.ContextAction(EntityPanelModel::CreateContainer,"创建 UI 容器",{},canAuthor && Model.HasSelection);
            ui.ContextAction(EntityPanelModel::CreateButton,"创建 UI Button",{},canAuthor && Model.HasSelection);
        }
        content.BuildOutline(ui,Model.Rows,[&](const auto& row,const auto* member,std::uint32_t offset){
            const auto low=EntityPanelModel::Low(row.Entity),high=EntityPanelModel::High(row.Entity);
            const bool drop=member && content.CanParent(member->Owner);
            ui.TreeItem({.Id=low, .Label=row.Name, .Detail=row.Owner, .Depth=row.Depth+offset,
                .Selected=Model.HasSelection && EntityPanelModel::Same(Model.Selected,row.Entity),
                .HasChildren=row.HasChildren, .Expanded=row.Expanded,
                .Target=drop?editor::EditorTarget{low,high}:editor::EditorTarget{},
                .DragKind=editor::DragEntity, .DropKinds=drop?std::uint32_t(editor::DragEntity):0u,
                .Drag={low,high}, .Icon=member && member->Owner.IsPrefab?editor::WidgetIcon::Prefab:row.Icon});
        });
        if (Model.VisibleCount>EntityPanelModel::PageSize) {
            ui.Button(EntityPanelModel::Previous,"Previous",Model.Page!=0);
            ui.Button(EntityPanelModel::Next,"Next",
                (Model.Page+1)*EntityPanelModel::PageSize<Model.VisibleCount);
        }
        Model.ContentInstances.Build(frame);
    }
private:
    EntityPanelModel& Model;
};

template<class EntityPanelModel>
class InspectorWindow : public EditorSmallWindow {
public:
    static constexpr auto TyeEditorWindow = WorldLayout::Inspector;
    explicit InspectorWindow(EntityPanelModel& model):Model(model){}
    editor::PanelBinding DescribeBinding() const noexcept override {
        return {editor::EditorDataSpace::World, editor::PanelBindingTrigger::EntitySelection};
    }
    bool SupportsBudgetMessage() const noexcept override {return true;}
    bool SupportsLock() const noexcept override {return true;}
    std::uint64_t ContentIdentity() const noexcept override {return Model.MaterialInspector.Selected ? Model.MaterialInspector.Key : 0;}
    bool CanToggleLock() const noexcept override {return Model.Locked || Model.HasSelection;}
    bool IsLocked() const noexcept override {return Model.Locked;}
    void OnLockChanged(bool value) override {
        Model.Locked=value && Model.HasSelection;
        if (Model.Locked) Model.LockedEntity=Model.Selected;
        Model.Target=Model.Locked ? Model.LockedEntity : Model.Selected;
        Model.HasTarget=Model.Locked || Model.HasSelection;
    }
    void OnEvent(const editor::ButtonEvent& event) override {Model.OnInspector(event);}
    void Build(editor::EditorWindowFrame& frame) override {
        editor::EditorPanel ui(frame);
        if (Model.MaterialInspector.Selected) { Model.MaterialInspector.Build(frame); return; }
        if(Model.WorldSelected && !Model.Locked){
            const auto& content=Model.ContentInstances;
            ui.Heading(1,"World","世界场景",editor::WidgetIcon::World,Model.RuntimeDebug?"运行中":"编辑器");
            ui.Section(0x16010,"场景概览");
            ui.Property(0x16011,"实体数量",std::to_string(Model.EntityCount));
            if(content.Available){
                ui.Property(0x16012,"内容实例",std::to_string(content.Snapshot.Count));
                ui.Property(0x16013,"修改状态",content.Snapshot.WorldDirty?"有未保存的修改":"已保存");
            }
            return;
        }
        if (!Model.HasTarget) {
            ui.Label(1,Model.Locked ? "锁定的实体已不可用" : "在大纲中选择实体以查看属性");
            return;
        }
        ui.Heading(1,Model.DisplayName(Model.Target),"Entity",Model.TargetIcon,
            Model.ContentInstances.OwnershipLabel(Model.ContentInstances.MemberOwner));
        Model.ContentInstances.BuildMember(frame);
        if(Model.ResetAssociation){ui.Button(EntityPanelModel::ResetAssociated,"重置当前组件为源值");ui.Button(EntityPanelModel::ApplyCurrentAssociated,"应用当前组件到所有实例");}
        if(Model.PendingAssociation){
            ui.Section(0x25000,"关联内容修改");
            ui.Button(EntityPanelModel::ApplyAssociated,"应用到所有实例");
            ui.Button(EntityPanelModel::ExemptAssociated,"豁免组件，仅修改当前实例");
            ui.Button(EntityPanelModel::DissolveAssociated,"解散关联并修改");
            ui.TextField(EntityPanelModel::SaveAsPath,"新 Scene 路径",Model.NewScenePath);
            ui.Button(EntityPanelModel::SaveAsAssociated,"另存新 Scene，仅替换当前实例");
            ui.Button(EntityPanelModel::CancelAssociated,"取消修改");
        }
        Model.ComponentEntries.clear();Model.MarkerEntries.clear();
        for (const auto& item:Model.Components) if (item.Present && !item.IsData()) {
            const auto id=editor::EditorUi::Id("Inspector/tag/"+std::to_string(item.Entry.Contract.TypeId));
            Model.MarkerEntries.emplace(id,item.Entry.Contract.TypeId);
            ui.Tab(id,item.Entry.DisplayName,Model.MarkerFocus==item.Entry.Contract.TypeId);
        }
        if (Model.MarkerFocus && std::none_of(Model.MarkerEntries.begin(),Model.MarkerEntries.end(),
                [&](const auto& entry){return entry.second==Model.MarkerFocus;})) Model.MarkerFocus=0;
        ui.Tab(0x16001,"组件",!Model.Stacked,1);
        ui.Tab(0x16002,"竖排",Model.Stacked,1);
        std::vector<std::pair<std::uint64_t,std::string>> entries;
        if (Model.HasLocal) entries.emplace_back(6,"Transform");
        for (const auto& item:Model.Components)
            if (item.Present && item.IsData())
                entries.emplace_back(item.Entry.Contract.TypeId,item.Entry.DisplayName);
        if (!entries.empty() && std::none_of(entries.begin(),entries.end(),[&](const auto& entry){return entry.first==Model.Focus;}))
            Model.Focus=entries.front().first;
        for (const auto& [type,name]:entries) {
            const auto id=editor::EditorUi::Id("Inspector/component/"+std::to_string(type));
            Model.ComponentEntries.emplace(id,type);
            if (!Model.Stacked) ui.Tab(id,name,Model.Focus==type,2);
        }
        if (Model.MarkerFocus) {
            const auto item=std::find_if(Model.Components.begin(),Model.Components.end(),
                [&](const auto& item){return item.Entry.Contract.TypeId==Model.MarkerFocus;});
            ui.Section(0x16003,item->Entry.DisplayName);return;
        }
        if (Model.HasLocal && (Model.Stacked || Model.Focus==6)) {
            ui.Section(6,"Transform","本地",editor::WidgetIcon::Move);
            const auto low=EntityPanelModel::Low(Model.Target), high=EntityPanelModel::High(Model.Target);
            editor::EditorPanel fields(frame,{low,high});
            fields.Vector3Field(7,"位置 · Local",{Model.Local.Position.X,Model.Local.Position.Y,Model.Local.Position.Z},Model.CanEditValues);
            fields.Vector3Field(8,"旋转 · °",Model.Euler,Model.CanEditValues);
            fields.Vector3Field(9,"缩放",{Model.Local.Scale.X,Model.Local.Scale.Y,Model.Local.Scale.Z},Model.CanEditValues);
        }
        const auto first=Model.Stacked ? Model.ComponentPage*EntityPanelModel::ComponentPageSize : 0;
        const auto last=Model.Stacked ? std::min(Model.Components.size(),(Model.ComponentPage+1)*EntityPanelModel::ComponentPageSize) : Model.Components.size();
        for (std::size_t i=first;i<last;++i) {
            const auto& item=Model.Components[i];
            if (item.IsData() && item.Present &&
                    (Model.Stacked || Model.Focus==item.Entry.Contract.TypeId)) {
                if (Model.BuildRenderer(frame, item.Entry.Contract.TypeId)) continue;
                ui.Section(0x30000+i*2,item.Entry.DisplayName);
                if constexpr(requires{Model.BuildBindings(frame,item);}) {
                    if(Model.BuildBindings(frame,item))continue;
                }
                if constexpr(requires{Model.BuildLayoutPreview(frame,item.Entry.Contract.TypeId);})
                    Model.BuildLayoutPreview(frame,item.Entry.Contract.TypeId);
                if (!item.Note.empty()) ui.Label(0x40000+i,item.Note);
                editor::EditorPanel fields(frame,{EntityPanelModel::Low(Model.Target),EntityPanelModel::High(Model.Target)});
                for (const auto& value : item.Values) {
                    using FieldKind = decltype(value.Kind);
                    using Type = editor::PropertyValueType;
                    Type type = Type::Unknown;
                    switch (value.Kind) {
                    case FieldKind::Unsigned32: type=Type::UInt32; break;
                    case FieldKind::Unsigned64: type=Type::UInt64; break;
                    case FieldKind::Boolean32: type=Type::Boolean; break;
                    case FieldKind::Boolean: type=Type::Boolean; break;
                    case FieldKind::Int32: type=Type::Int32; break;
                    case FieldKind::Float32: type=Type::Float; break;
                    case FieldKind::Float3: type=Type::Float3; break;
                    case FieldKind::Utf8: type=Type::Text; break;
                    }
                    fields.ValueField(value.WidgetId,value.Name,type,value.Text,{.Enabled=value.Editable && Model.CanEditValues});
                    if (const auto issue=editor::PropertyValueIssue(type,value.Text); !issue.empty())
                        ui.Label(value.WidgetId ^ 0x8000000000000000ull,issue);
                }
                ui.Section(0x50000+i,"运行诊断",{},editor::WidgetIcon::Cube,1,false);
                ui.Property(0x30001+i*2,"Layout / version",
                    std::to_string(item.Entry.Contract.ElementBytes)+" bytes / "+
                    std::to_string(item.Entry.Contract.Version),{.Enabled=false,.Depth=1});
            }
        }
        if(Model.Manage) {
            Model.BuildUiMembership(frame);
            frame.Add({0x16004,editor::Section,"标记组件管理",true,{},0,0,false,false,false});
            for (std::size_t i=0;i<Model.Components.size();++i) {
                const auto& item=Model.Components[i];
                if (!item.IsData())
                    frame.Add({EntityPanelModel::MarkerWidget(i),editor::Checkbox,item.Entry.DisplayName,true,{},
                        0,0,item.Present,false,true,{},EntityPanelModel::Low(Model.Target),EntityPanelModel::High(Model.Target)});
            }
        }
        if (Model.Stacked && Model.Components.size()>EntityPanelModel::ComponentPageSize) {
            frame.Add({0x21000,editor::Button,"Previous components",Model.ComponentPage!=0});
            frame.Add({0x21001,editor::Button,"Next components",
                (Model.ComponentPage+1)*EntityPanelModel::ComponentPageSize<Model.Components.size()});
        }
        if (!Model.Status.empty()) frame.Add({0x22000,editor::Text,Model.Status});
        ui.Footer(0x17000,std::to_string(entries.size())+" 个组件");
        ui.Button(0x17001,Model.Manage?"完成管理":"添加组件");
    }
private:
    EntityPanelModel& Model;
};

template<class Model, class Hierarchy = HierarchyWindow<Model>, class Inspector = InspectorWindow<Model>,
         class Scene = SceneWindow, class Game = GameWindow>
class WorldWindow : public EditorLargeWindow {
public:
    explicit WorldWindow(Model& model) : _model(model) {}
protected:
    std::uint32_t Compose(EditorWindowRegistry& panes) const override {
        if (auto result = panes.Register<Hierarchy>(_model); result != Ok) return result;
        if (auto result = panes.Register<Inspector>(_model); result != Ok) return result;
        if (auto result = panes.Register<Scene>(); result != Ok) return result;
        return panes.Register<Game>();
    }
private:
    Model& _model;
};

} // namespace tye::editor::defaults
