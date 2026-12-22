#pragma once
#include <TransformEcs/include/Support/tye/transform_ecs/WorldApi.hpp>
#include <RenderEcs/include/Data/tye/render_ecs/MeshRenderer.hpp>
#include <Ecs/include/Interface/tye/ecs/EcsCatalogApi.hpp>
#include <Ecs/include/Interface/tye/ecs/EcsControlApi.hpp>
#include <Transform/include/Interface/tye/transform/TransformControlApi.hpp>
#include <EditorWindows/include/Support/tye/editor_windows/WorldWindow.hpp>
#include <Editor/include/Support/tye/editor/EditorPanel.hpp>
#include "../DefaultWorld/Components.hpp"
#include "../DefaultWorld/ComponentFields.hpp"
#include <Ui/include/Support/tye/ui/EcsUiScene.hpp>
#include "../DefaultWorld/UiSources.hpp"
#include "AuthoringHistory.hpp"
#include "RendererInspector.hpp"
#include <Editor/include/Support/tye/editor/EditorValue.hpp>
#include <Editor/include/Support/tye/editor/PropertyControls.hpp>
#include <SceneContent/include/Interface/tye/scene_content/SceneContentControlApi.hpp>
#include <SceneContent/include/Support/tye/scene_content/ContentInstancePanel.hpp>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <set>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

namespace workspace {
namespace editor = tye::editor;

// Project-owned presentation, copied metadata and selection. Module pointers
// are used only inside the current Command Run borrow, never cached here.
struct EntityPanelModel final {
    static constexpr auto HierarchyId = editor::defaults::WorldLayout::Hierarchy.Id;
    static constexpr auto InspectorId = editor::defaults::WorldLayout::Inspector.Id;
    static constexpr std::uint64_t Previous = 0x10001, Next = 0x10002;
    static constexpr std::uint64_t Position = 7, Rotation = 8, Scale = 9;
    static constexpr std::uint64_t CreateCanvas=0x18001,CreateText=0x18002,CreateButton=0x18003,CreateContainer=0x18004;
    static constexpr std::uint64_t UiDrag=0x18005;
    static constexpr auto RectType=tye::ui::components::UiDefinition<tye::ui::components::RectTransform>::Type;
    std::optional<tye::ui::ecs_ui::LayoutPreview> Preview;
    void BuildLayoutPreview(editor::EditorWindowFrame& frame,tye::TypeId type) const {
        if(type!=RectType)return;
        editor::EditorPanel panel(frame);
        if(!Preview){panel.Label(UiDrag,"请检查 Canvas 与父级 UI 层次。");return;}
        const auto& b=Preview->Bounds;
        using tye::ui::ecs_ui::Number;
        panel.Property(UiDrag+1,"参考布局",Number(b.X)+", "+Number(b.Y)+"   "+Number(b.Width)+" × "+Number(b.Height));
        panel.Label(UiDrag+2,Preview->Mode?"父布局控制位置 · 拖动红框换序":"拖动红框移动 · 金色标记为锚点");
        const auto encoded=Preview->Encode(editor::MaxTextBytes);
        editor::EditorWidget item{UiDrag,editor::TextField,"布局预览",CanEditValues && !RuntimeDebug,encoded};
        item.TargetLow=Low(Target);item.TargetHigh=High(Target);item.Visual=editor::WidgetVisual::RectPreview;
        frame.Add(item);
    }
    static constexpr std::uint64_t UiMembership=0x19000;
    static constexpr std::uint64_t ApplyAssociated=0x25001,ExemptAssociated=0x25002,CancelAssociated=0x25003,DissolveAssociated=0x25004,SaveAsAssociated=0x25005,SaveAsPath=0x25006,ResetAssociated=0x25007,ApplyCurrentAssociated=0x25008;
    static constexpr std::size_t PageSize = 160, ComponentPageSize = 32;
    struct Row {
        TyeEcsEntityV1 Entity{};
        std::string Name;
        std::uint32_t Depth = 0;
        bool HasChildren = false, Expanded = true;
        std::string Owner{};
        editor::WidgetIcon Icon=editor::WidgetIcon::Cube;
    };
    struct Component {
        tye::ecs::EcsCatalogEntry Entry{};
        bool Present = false;
        bool IsData() const noexcept { return Entry.Kind == TYE_ECS_COMPONENT_DATA_V1; }
        std::vector<data::FieldValue> Values;
        std::string Note;
    };
    bool BuildRenderer(editor::EditorWindowFrame& frame, std::uint64_t type) {
        if (type != tye::render::StaticMeshRendererType && type != tye::render::SkinMeshRendererType)
            return false;
        RendererInspectors[type == tye::render::SkinMeshRendererType ? 1 : 0].Build(frame);
        return true;
    }
    static constexpr auto PrefabSlotType=tye::ui::components::UiDefinition<tye::ui::components::UiPrefabSlot>::Type;
    std::string OutletChoices,SlotStatus,ThemeOwnerName;
    static constexpr auto BindingType=tye::ui::components::UiDefinition<tye::ui::components::UiBinding>::Type;
    std::optional<tye::ui::ecs_ui::BindingPreview> BindingInfo;
    bool BuildBindings(editor::EditorWindowFrame& frame,const Component& item) const {
        if(item.Entry.Contract.TypeId==PrefabSlotType) {
            editor::EditorPanel fields(frame,{Low(Target),High(Target)});
            for(const auto& value:item.Values) {
                const bool mount=value.WidgetId==data::ComponentWidgetId(PrefabSlotType,2);
                const bool select=mount && !OutletChoices.empty();
                fields.TextField(value.WidgetId,mount?"挂载到":"插槽名",value.Text,
                    {.Enabled=CanEditValues && value.Editable,.Visual=select?editor::WidgetVisual::Select:editor::WidgetVisual::Default,
                     .Help=select?std::string_view(OutletChoices):std::string_view{}});
            }
            if(!SlotStatus.empty())fields.Label(UiDrag+20,SlotStatus);
            fields.Label(UiDrag+21,item.Note);
            return true;
        }
        if(item.Entry.Contract.TypeId!=BindingType)return false;
        using Kind=tye::ui::ecs_ui::BindingKind;
        editor::EditorPanel panel(frame,{Low(Target),High(Target)});
        if(!BindingInfo){panel.Label(UiDrag+3,"无法读取 UI 层次");return false;}
        const auto& info=*BindingInfo;
        panel.Property(UiDrag+3,info.Inherited?"继承自父级":"当前数据源",info.Source.empty()?"未指定":info.Source);
        constexpr Kind kinds[]{Kind::Source,Kind::Text,Kind::Flag,Kind::Fraction,Kind::Color,Kind::Flag,Kind::Event};
        constexpr const char* labels[]{"数据源","文本","显示条件","进度","填充颜色","可交互条件","事件"};
        for(std::size_t i=0;i<info.Available.size();++i) {
            const auto id=data::ComponentWidgetId(BindingType,i+1);
            const auto field=std::find_if(item.Values.begin(),item.Values.end(),[&](auto& v){return v.WidgetId==id;});
            if(field==item.Values.end() || (!info.Available[i] && field->Text.empty()))continue;
            std::string list;
            bool match=field->Text.empty(),overflow=false;
            std::set<std::string_view> seen;
            for(const auto& option:UiSourceFields) {
                if(i && (info.Source!=option.Source || option.Kind!=kinds[i]))continue;
                const auto key=i?option.Key:option.Source;
                if(!seen.insert(key).second)continue;
                if(key==field->Text)match=true;
                if(key.empty() || key.size()>63 || key.find('\n')!=key.npos || list.size()+key.size()+1>editor::MaxTextBytes) {
                    overflow=true;continue;
                }
                if(!list.empty())list+='\n';
                list+=key;
            }
            const bool choices=!list.empty() && !overflow;
            panel.TextField(id,labels[i],field->Text,{.Enabled=CanEditValues && field->Editable,
                .Visual=choices?editor::WidgetVisual::Select:editor::WidgetVisual::Default,
                .Help=choices?std::string_view(list):std::string_view{}});
            if(!info.Available[i])panel.Label(UiDrag+10+i,"缺少目标控件，清空此绑定或添加控件。");
            else if(!match && !UiSourceFields.empty())panel.Label(UiDrag+10+i,"当前数据源未声明此项，请核对绑定。");
        }
        panel.Label(UiDrag+4,item.Note);
        return true;
    }
    void BuildUiMembership(editor::EditorWindowFrame& frame) const {
        editor::EditorPanel(frame).Section(0x16005, "UI 组件");
        for (std::size_t i = 0; i < tye::ui::components::UiSchemas.size(); ++i) {
            const auto& schema = tye::ui::components::UiSchemas[i];
            const auto found = std::find_if(Components.begin(), Components.end(),
                [&](const auto& value) { return value.Entry.Contract.TypeId == schema.Contract.TypeId; });
            if (found != Components.end())
                frame.Add({UiMembership+i, editor::Checkbox, schema.Name, true, {}, 0, 0,
                           found->Present, false, true, {}, Low(Target), High(Target)});
        }
    }
    std::vector<tye::ecs::EcsCatalogEntry> Catalog;
    std::vector<Row> Rows;
    std::vector<Component> Components;
    std::array<workspace_renderer::Inspector, 2> RendererInspectors;
    workspace_renderer::MaterialInspector MaterialInspector;
    std::set<std::uint64_t> Collapsed;
    TyeEcsEntityV1 Selected{}, LockedEntity{}, Target{};
    TyeTransformTrsV3 Local{};
    editor::Vec3Value Euler{};
    std::uint32_t EntityCount = 0;
    std::size_t Page = 0, VisibleCount = 0, ComponentPage = 0;
    bool EcsInstalled = false, TransformInstalled = false;
    bool WorldSelected=false;
    editor::WidgetIcon TargetIcon=editor::WidgetIcon::Cube;
    bool HasSelection = false, Locked = false, HasTarget = false, HasLocal = false;
    bool Stacked = false, Manage = false;
    bool RuntimeDebug=false,CanEditValues=true;
    std::uint64_t Focus = 6, MarkerFocus = 0;
    std::unordered_map<std::uint64_t,std::uint64_t> ComponentEntries, MarkerEntries;
    std::string Status;
    std::unordered_map<std::uint64_t,std::string> Names;
    // Actions are copied by the window callback, then applied under live leases.
    std::vector<editor::ButtonEvent> Edits;
    std::optional<tye::scene_content::ContentEditIntent> PendingAssociation;
    std::optional<tye::scene_content::ContentEditIntent> ResetAssociation;
    tye::scene_content::ContentInstancePanel ContentInstances;
    std::uint64_t CreatedFocus=0;
    std::string NewScenePath="Source/Assets/Scenes/New.scene";
    tye::workspace_editor::AuthoringHistory Undo;
    static std::optional<tye::workspace_editor::FieldSchema> UndoSchema(std::uint64_t widget) {
        for (const auto& schema:ComponentFieldSchemas)
            for (const auto& field:schema.Fields)
                if (field.Editable && widget==data::ComponentWidgetId(schema.Contract.TypeId,field.Id))
                    return tye::workspace_editor::FieldSchema{schema.Contract,schema.Fields,schema.Validate};
        return {};
    }

    static bool Same(TyeEcsEntityV1 a, TyeEcsEntityV1 b) noexcept {
        return a.WorldIndex == b.WorldIndex && a.WorldGeneration == b.WorldGeneration &&
            a.Slot == b.Slot && a.Generation == b.Generation;
    }
    static std::uint64_t Low(TyeEcsEntityV1 e) noexcept {
        return (std::uint64_t(e.Slot) << 32) | e.Generation;
    }
    static std::uint64_t High(TyeEcsEntityV1 e) noexcept {
        return (std::uint64_t(e.WorldIndex) << 32) | e.WorldGeneration;
    }
    static std::string Name(TyeEcsEntityV1 e) { return "Entity #" + std::to_string(e.Slot); }
    std::string DisplayName(TyeEcsEntityV1 e) const {
        const auto found=Names.find(Low(e)); return found==Names.end() ? Name(e) : found->second;
    }
    static constexpr std::uint64_t MarkerWidget(std::size_t i) noexcept { return 0x20000 + i; }
    static bool NormalizeCatalogEntry(tye::ecs::EcsCatalogEntry& entry) noexcept {
        if (!entry.Contract.TypeId || !entry.Contract.LayoutHash || !entry.Contract.Version ||
            entry.Kind > TYE_ECS_COMPONENT_LAYER_V1 ||
            !std::memchr(entry.DisplayName, 0, sizeof(entry.DisplayName)) ||
            !std::memchr(entry.StableName, 0, sizeof(entry.StableName))) return false;
        if (entry.Kind != TYE_ECS_COMPONENT_DATA_V1)
            return entry.DisplayName[0] && entry.StableName[0];
        // The current ECS contract permits unnamed data components; layout
        // metadata is still available, but field schemas cannot be inferred.
        if (!entry.DisplayName[0]) {
            if (entry.StableName[0])
                std::snprintf(entry.DisplayName, sizeof(entry.DisplayName), "%s", entry.StableName);
            else std::snprintf(entry.DisplayName, sizeof(entry.DisplayName), "Component %llu",
                static_cast<unsigned long long>(entry.Contract.TypeId));
        }
        return true;
    }
    static bool ToEuler(TyeTransformQuatV3 q, editor::Vec3Value& out) noexcept {
        // XYZ degrees, composed in Z*Y*X order.
        const double length = std::sqrt(double(q.X)*q.X + double(q.Y)*q.Y +
            double(q.Z)*q.Z + double(q.W)*q.W);
        if (!std::isfinite(length) || length <= 0) return false;
        const double x=q.X/length, y=q.Y/length, z=q.Z/length, w=q.W/length;
        constexpr double degrees = 180.0 / 3.14159265358979323846;
        const double sine = std::clamp(2*(w*y-z*x), -1.0, 1.0);
        const bool pole = 1-std::abs(sine) < 1e-7;
        out = {float((pole ? 2*std::atan2(x,w) : std::atan2(2*(w*x+y*z),1-2*(x*x+y*y)))*degrees),
            float((pole ? std::copysign(3.14159265358979323846/2,sine) : std::asin(sine))*degrees),
            float((pole ? 0 : std::atan2(2*(w*z+x*y),1-2*(y*y+z*z)))*degrees)};
        return std::isfinite(out.X) && std::isfinite(out.Y) && std::isfinite(out.Z);
    }
    static bool FromEuler(editor::Vec3Value v, TyeTransformQuatV3& out) noexcept {
        if (!std::isfinite(v.X) || !std::isfinite(v.Y) || !std::isfinite(v.Z) ||
            std::abs(v.X)>1e6f || std::abs(v.Y)>1e6f || std::abs(v.Z)>1e6f) return false;
        constexpr double halfRadians = 3.14159265358979323846/360.0;
        const double x=std::remainder(double(v.X),360.0)*halfRadians;
        const double y=std::remainder(double(v.Y),360.0)*halfRadians;
        const double z=std::remainder(double(v.Z),360.0)*halfRadians;
        const double cx=std::cos(x), sx=std::sin(x), cy=std::cos(y), sy=std::sin(y),
            cz=std::cos(z), sz=std::sin(z);
        out={float(sx*cy*cz-cx*sy*sz),float(cx*sy*cz+sx*cy*sz),
            float(cx*cy*sz-sx*sy*cz),float(cx*cy*cz+sx*sy*sz)};
        return true;
    }
    void OnHierarchy(const editor::ButtonEvent& event) {
        if (event.WindowId != HierarchyId) return;
        if(ContentInstances.OnEvent(event))return;
        if (event.Kind == editor::ButtonEvent::Action::Activate) MaterialInspector.Selected = false;
        if (event.Kind == editor::ButtonEvent::Action::Activate) {
            if (event.WidgetId == Previous) { if (Page) --Page; return; }
            if (event.WidgetId == Next) { ++Page; return; }
            if(event.WidgetId>=CreateCanvas && event.WidgetId<=CreateContainer){Edits.push_back(event);return;}
        }
        const auto row = std::find_if(Rows.begin(), Rows.end(), [&](const Row& value) {
            return Low(value.Entity) == event.WidgetId &&
                value.Entity.WorldIndex == event.Stamp.World.Index &&
                value.Entity.WorldGeneration == event.Stamp.World.Generation;
        });
        if (row == Rows.end()) return;
        if (event.Kind == editor::ButtonEvent::Action::Activate) {
            WorldSelected=false; Selected=row->Entity; HasSelection=true; ComponentPage=0;
            if (!Locked) { Target=Selected; HasTarget=true; }
            if(PendingAssociation && (!HasTarget || !Same(PendingAssociation->Entity,Target)))PendingAssociation.reset();
        } else if (event.Kind == editor::ButtonEvent::Action::ToggleExpanded) {
            if (!Collapsed.erase(event.WidgetId)) Collapsed.insert(event.WidgetId);
        }
    }
    void OnInspector(const editor::ButtonEvent& event) {
        if (event.WindowId != InspectorId) return;
        if(ContentInstances.OnMemberEvent(event))return;
        if(event.Kind==editor::ButtonEvent::Action::Activate && (event.WidgetId==ResetAssociated || event.WidgetId==ApplyCurrentAssociated)){
            if(const auto* path=std::getenv("TYE_TEST_COMPONENT_FIELD_EDITS"))if(auto* trace=std::fopen(path,"a")){std::fprintf(trace,"association-input widget=%llu reset=%u selected=%u\n",static_cast<unsigned long long>(event.WidgetId),unsigned(bool(ResetAssociation)),unsigned(HasTarget));std::fclose(trace);}
            Edits.push_back(event);return;}
        if(event.Kind==editor::ButtonEvent::Action::EditText && event.WidgetId==SaveAsPath){NewScenePath.assign(event.Text,event.TextSize);return;}
        if (MaterialInspector.OnEvent(event)) return;
        if (event.Kind == editor::ButtonEvent::Action::Activate) {
            if(event.WidgetId>=ApplyAssociated && event.WidgetId<=SaveAsAssociated){Edits.push_back(event);return;}
            if (event.WidgetId == 0x17001) { Manage = !Manage; return; }
            if (event.WidgetId == 0x16001 || event.WidgetId == 0x16002) {
                Stacked=event.WidgetId==0x16002;MarkerFocus=0;return;
            }
            if (const auto entry=ComponentEntries.find(event.WidgetId);entry!=ComponentEntries.end()) {
                Focus=entry->second;MarkerFocus=0;return;
            }
            if (const auto entry=MarkerEntries.find(event.WidgetId);entry!=MarkerEntries.end()) {
                MarkerFocus=entry->second;return;
            }
        }
        for (auto& panel : RendererInspectors) if (panel.OnEvent(event,&MaterialInspector)) return;
        if (const auto* path=std::getenv("TYE_TEST_COMPONENT_FIELD_EDITS"))
            if (auto* trace=std::fopen(path,"a")) {
                std::fprintf(trace,"event kind=%u widget=%llu target=%llu:%llu stamp=%u:%u\n",
                    unsigned(event.Kind),static_cast<unsigned long long>(event.WidgetId),
                    static_cast<unsigned long long>(event.TargetLow),static_cast<unsigned long long>(event.TargetHigh),
                    event.Stamp.World.Index,event.Stamp.World.Generation);std::fclose(trace);
            }
        if (event.Kind == editor::ButtonEvent::Action::Activate) {
            if (event.WidgetId == 0x21000) { if (ComponentPage) --ComponentPage; return; }
            if (event.WidgetId == 0x21001) { ++ComponentPage; return; }
        }
        if ((event.Kind == editor::ButtonEvent::Action::EditText &&
                (event.WidgetId==UiDrag || (event.WidgetId & 0x8000000000000000ull))) ||
            (event.Kind == editor::ButtonEvent::Action::EditVec3 &&
            (event.WidgetId == Position || event.WidgetId == Rotation || event.WidgetId == Scale)) ||
            (event.Kind == editor::ButtonEvent::Action::Activate &&
                ((event.WidgetId >= MarkerWidget(0) && event.WidgetId < MarkerWidget(Catalog.size())) ||
                 (event.WidgetId>=UiMembership && event.WidgetId<UiMembership+tye::ui::components::UiSchemas.size()))))
            Edits.push_back(event);
    }
    bool RouteAssociated(const tye::scene_content::SceneContentControlApi* content,void* cw,tye::scene_content::ContentEditIntent intent){
        if(RuntimeDebug)return false;
        if(!content || !content->Inspect || !content->Edit)return false;
        tye::scene_content::EntityAssociation association;
        if(!content->Inspect(cw,intent.Entity,intent.Type,&association))return false;
        if(const auto* path=std::getenv("TYE_TEST_COMPONENT_FIELD_EDITS"))if(auto* trace=std::fopen(path,"a")){
            std::fprintf(trace,"association entity=%u type=%llu source=%llu linked=%u exempt=%u text=%.*s\n",intent.Entity.Slot,
                static_cast<unsigned long long>(intent.Type),static_cast<unsigned long long>(association.SourceRevision),association.Linked,association.Exempt,intent.ValueBytes,intent.Value);
            std::fclose(trace);
        }
        intent.ExpectedSourceRevision=association.SourceRevision;
        intent.Controller=association.Controller;
        intent.ControllerOwner=association.ControllerOwner;
        if(!association.Linked || association.Exempt){intent.Action=tye::scene_content::AssociationAction::EditLocal;Status=content->Edit(cw,&intent)?"修改已排队并将保存到 World":"内容修改被拒绝";}
        else {PendingAssociation=intent;Status="这是关联内容；选择应用到全部实例，或豁免该组件后独立修改";}
        return true;
    }
    bool RouteMembership(const tye::scene_content::SceneContentControlApi* content,void* cw,tye::TypeId type,bool present){
        if(!content || !content->Inspect || !content->Edit)return false;
        tye::scene_content::EntityAssociation owner;
        if(!content->Inspect(cw,Target,type,&owner))return false;
        if(owner.Linked){Status="组件增删需编辑关联源资产，或先解散内容关联。";return true;}
        tye::scene_content::ContentEditIntent intent;intent.Entity=Target;intent.Type=type;intent.Controller=owner.Controller;intent.ControllerOwner=owner.ControllerOwner;
        intent.ExpectedSourceRevision=owner.SourceRevision;
        intent.Action=present?tye::scene_content::AssociationAction::RemoveComponent:tye::scene_content::AssociationAction::AddDefaultComponent;
        Status=content->Edit(cw,&intent)?"组件增删已提交内容作者事务。":"内容结构操作已失效，或有未完成的保存。";return true;
    }
    void Apply(const tye::ecs::EcsControlApi& ecs, void* ew,
               const tye::transform::TransformControlApi* transform, void* tw,
               const tye::scene_content::SceneContentControlApi* content=nullptr,void* cw=nullptr) {
        ContentInstances.Apply(content,cw);
        if(ContentInstances.CreatedEntity){const auto entity=*ContentInstances.CreatedEntity;ContentInstances.CreatedEntity.reset();
            if(ecs.Read.Alive(ew,entity)){WorldSelected=false;Selected=entity;HasSelection=true;if(CreatedFocus)Focus=CreatedFocus;CreatedFocus=0;}}
        Undo.BeginApply();
        for (const auto& event : Edits) {
            if(!CanEditValues){Status="暂停运行后调试属性；播放中的作者内容保持锁定";continue;}
            if(event.Kind==editor::ButtonEvent::Action::Activate && (event.WidgetId==ResetAssociated || event.WidgetId==ApplyCurrentAssociated)){
                if(const auto* path=std::getenv("TYE_TEST_COMPONENT_FIELD_EDITS"))if(auto* trace=std::fopen(path,"a")){std::fprintf(trace,"association-apply widget=%llu reset=%u selected=%u editable=%u content=%u\n",static_cast<unsigned long long>(event.WidgetId),unsigned(bool(ResetAssociation)),unsigned(HasTarget),unsigned(CanEditValues),unsigned(bool(content)));std::fclose(trace);}
                if(ResetAssociation && HasTarget && Same(ResetAssociation->Entity,Target) && content && content->Edit){
                    auto intent=*ResetAssociation;const bool apply=event.WidgetId==ApplyCurrentAssociated;
                    if(apply)intent.Action=tye::scene_content::AssociationAction::ApplyCurrentComponent;
                    const auto accepted=content->Edit(cw,&intent);Status=accepted?(apply?"组件应用已排队":"组件重置已排队"):"组件来源或覆盖已变化";
                    if(const auto* path=std::getenv("TYE_TEST_COMPONENT_FIELD_EDITS"))if(auto* trace=std::fopen(path,"a")){std::fprintf(trace,"association-submit accepted=%u type=%llu source=%llu controller=%llu\n",accepted,static_cast<unsigned long long>(intent.Type),static_cast<unsigned long long>(intent.ExpectedSourceRevision),static_cast<unsigned long long>(intent.Controller));std::fclose(trace);}}
                ResetAssociation.reset();continue;
            }
            if(event.Kind==editor::ButtonEvent::Action::Activate && event.WidgetId>=ApplyAssociated && event.WidgetId<=SaveAsAssociated){
                if(PendingAssociation && (!HasTarget || !Same(PendingAssociation->Entity,Target)))PendingAssociation.reset();
                if(event.WidgetId==CancelAssociated){PendingAssociation.reset();Status="已取消关联修改";continue;}
                if(PendingAssociation && content && content->Edit && ecs.Read.Alive(ew,PendingAssociation->Entity)){
                    auto intent=*PendingAssociation;
                    intent.Action=event.WidgetId==ApplyAssociated?tye::scene_content::AssociationAction::ApplyToSource:event.WidgetId==ExemptAssociated?tye::scene_content::AssociationAction::ExemptAndEdit:
                        event.WidgetId==DissolveAssociated?tye::scene_content::AssociationAction::Dissolve:tye::scene_content::AssociationAction::SaveAs;
                    if(intent.Action==tye::scene_content::AssociationAction::SaveAs){if(NewScenePath.empty() || NewScenePath.size()>=sizeof(intent.NewAssetPath)){Status="请输入新 Scene 的项目相对路径";continue;}std::memcpy(intent.NewAssetPath,NewScenePath.data(),NewScenePath.size());}
                    Status=content->Edit(cw,&intent)?"关联修改已排队":"关联修改已失效，请重新编辑";PendingAssociation.reset();
                }
                continue;
            }
            if(event.Kind==editor::ButtonEvent::Action::Activate && event.WindowId==HierarchyId &&
               event.WidgetId>=CreateCanvas && event.WidgetId<=CreateContainer) {
                using namespace tye::ui::components;
                TyeEcsEntityV1 parent{};
                if(event.WidgetId!=CreateCanvas) {
                    if(!HasSelection || !ecs.Read.Alive(ew,Selected)) {Status="先选择 Canvas 或 UI 父实体。";continue;}
                    std::uint32_t canvas=0,rect=0;
                    ecs.Query.Contains(ew,UiDefinition<Canvas>::Type,Selected,&canvas);
                    ecs.Query.Contains(ew,UiDefinition<RectTransform>::Type,Selected,&rect);
                    if(!canvas && !rect){Status="UI 父实体需要 Canvas 或 Rect Transform。";continue;}
                    parent=Selected;
                }
                std::array<tye::TypeId,3> types{};std::uint32_t count=0;
                if(event.WidgetId==CreateCanvas)types[count++]=UiDefinition<Canvas>::Type;
                else if(event.WidgetId==CreateContainer){types[count++]=UiDefinition<RectTransform>::Type;types[count++]=UiDefinition<UiLayout>::Type;}
                else {types[count++]=UiDefinition<RectTransform>::Type;types[count++]=UiDefinition<UiText>::Type;
                    if(event.WidgetId==CreateButton)types[count++]=UiDefinition<UiButton>::Type;}
                const auto name=event.WidgetId==CreateCanvas?"Canvas":event.WidgetId==CreateContainer?"Layout":event.WidgetId==CreateButton?"Button":"Text";
                if(ContentInstances.QueueCreate(name,parent,std::span(types).first(count))){
                    CreatedFocus=event.WidgetId==CreateCanvas?UiDefinition<Canvas>::Type:UiDefinition<RectTransform>::Type;
                    ContentInstances.Apply(content,cw);Status="UI 实体创建已提交内容作者事务。";
                }else Status=ContentInstances.Status;
                continue;
            }
            if (Undo.Process(event,ecs,ew,transform,tw,&UndoSchema)) {
                if (event.Kind!=editor::ButtonEvent::Action::EndEdit) Status=Undo.Status;
                continue;
            }
            if (!HasTarget || event.TargetLow != Low(Target) || event.TargetHigh != High(Target) ||
                event.Stamp.World.Index != Target.WorldIndex ||
                event.Stamp.World.Generation != Target.WorldGeneration || !ecs.Read.Alive(ew,Target)) continue;
            if(event.Kind==editor::ButtonEvent::Action::EditText && event.WidgetId==UiDrag) {
                float dx=0,dy=0;
                if(!Preview || RuntimeDebug || event.TextSize>editor::MaxTextBytes ||
                   std::sscanf(event.Text,"%f %f",&dx,&dy)!=2 || !std::isfinite(dx) || !std::isfinite(dy))continue;
                tye::scene_content::ContentEditIntent intent;intent.Entity=Target;intent.Type=RectType;
                if(Preview->Mode) {
                    const auto order=Preview->DropOrder(dx,dy);
                    if(!order)continue;
                    const auto text=std::to_string(*order);
                    intent.Field=11;intent.ValueBytes=text.size();
                    std::memcpy(intent.Value,text.data(),text.size());
                } else {
                    intent.NumericCount=2;intent.NumericFields[0]=7;intent.NumericFields[1]=8;
                    intent.NumericValues[0]=Preview->Rect.PositionX+dx;
                    intent.NumericValues[1]=Preview->Rect.PositionY+dy;
                    if(std::abs(intent.NumericValues[0])>65536 || std::abs(intent.NumericValues[1])>65536)continue;
                }
                if(!RouteAssociated(content,cw,intent))Status="此实体没有可编辑的内容来源。";
                continue;
            }
            auto before=Undo.Capture(event,ecs,ew,transform,tw,&UndoSchema);
            if(event.Kind==editor::ButtonEvent::Action::Activate && event.WidgetId>=UiMembership &&
               event.WidgetId<UiMembership+tye::ui::components::UiSchemas.size()) {
                const auto& schema=tye::ui::components::UiSchemas[event.WidgetId-UiMembership];
                std::uint32_t present=0;
                if(ecs.Query.Contains(ew,schema.Contract.TypeId,Target,&present)!=TYE_ECS_OK_V1)continue;
                if(RouteMembership(content,cw,schema.Contract.TypeId,present!=0))continue;
                const auto status=present?ecs.Write.QueueRemoveComponent(ew,schema.Contract.TypeId,Target):schema.SetDefault(ecs.Write,ew,Target);
                Status=status==TYE_ECS_OK_V1?"UI 组件修改已排队。":"UI 组件修改被拒绝。";continue;
            }
            if (event.Kind == editor::ButtonEvent::Action::EditText) {
                if (event.TextSize > editor::MaxTextBytes) continue;
                const ComponentFieldSchema* selectedSchema = nullptr;
                const data::Field* selectedField = nullptr;
                for (const auto& schema : ComponentFieldSchemas)
                    for (const auto& field : schema.Fields)
                        if (field.Editable && event.WidgetId == data::ComponentWidgetId(schema.Contract.TypeId, field.Id)) {
                            if (selectedField) throw std::runtime_error("Ambiguous component field identity.");
                            selectedSchema = &schema; selectedField = &field;
                        }
                if (!selectedField) continue;
                if(selectedSchema->Contract.TypeId==RectType && Preview && Preview->Mode && selectedField->Id<=8)continue;
                tye::scene_content::ContentEditIntent intent;intent.Entity=Target;intent.Type=selectedSchema->Contract.TypeId;intent.Field=selectedField->Id;
                std::string proposed(event.Text,event.TextSize);
                if(selectedField->Kind==data::FieldKind::Boolean32 || selectedField->Kind==data::FieldKind::Boolean)
                    proposed=(proposed=="1" || proposed=="true" || proposed=="Yes")?"true":"false";
                if(selectedField->Kind==data::FieldKind::Unsigned64)proposed='"'+proposed+'"';
                if(selectedField->Kind==data::FieldKind::Float3)proposed='['+proposed+']';
                if(proposed.size()>256)continue;
                intent.ValueBytes=proposed.size();std::memcpy(intent.Value,proposed.data(),proposed.size());
                if(RouteAssociated(content,cw,intent))continue;
                const auto result = data::EditField(ecs.Read, ecs.Write, ew, Target,
                    selectedSchema->Contract, selectedSchema->Fields, selectedField->Id,
                    {event.Text, event.TextSize}, selectedSchema->Validate);
                if (const auto* path=std::getenv("TYE_TEST_COMPONENT_FIELD_EDITS"))
                    if (auto* trace=std::fopen(path,"a")) {
                        std::fprintf(trace,"edit type=%llu field=%u result=%u text=%.*s\n",
                            static_cast<unsigned long long>(selectedSchema->Contract.TypeId),selectedField->Id,
                            unsigned(result),int(event.TextSize),event.Text);std::fclose(trace);
                    }
                if (result == data::EditStatus::Failed)
                    throw std::runtime_error("Cannot edit component with a mismatched schema.");
                Status = result == data::EditStatus::Applied ? "参数已修改。" : "参数无效，保留原值。";
                Undo.Finish(std::move(before),ecs,ew,transform,tw,&UndoSchema);
                continue;
            }
            if (event.Kind == editor::ButtonEvent::Action::Activate) {
                const auto index=std::size_t(event.WidgetId-MarkerWidget(0));
                if (index>=Catalog.size() || Catalog[index].Kind==TYE_ECS_COMPONENT_DATA_V1) continue;
                std::uint32_t present=0;
                if (!ecs.Query.Contains || ecs.Query.Contains(ew,Catalog[index].Contract.TypeId,Target,&present)!=TYE_ECS_OK_V1)
                    throw std::runtime_error("Cannot inspect marker membership.");
                present=Undo.MarkerPresent(Target,Catalog[index].Contract.TypeId,present);
                if(RouteMembership(content,cw,Catalog[index].Contract.TypeId,present!=0))continue;
                const auto result = present ? ecs.Write.QueueRemoveComponent(ew,Catalog[index].Contract.TypeId,Target)
                    : ecs.Query.QueueAddMarker(ew,Catalog[index].Contract.TypeId,Target);
                Status=result==TYE_ECS_OK_V1 ? "Marker change queued." : "Marker change rejected.";
                if (result==TYE_ECS_OK_V1) Undo.Marker(Target,Catalog[index].Contract,present,!present);
                continue;
            }
            if (!transform || !tw || !transform->World.GetLocal || !transform->World.SetLocal) continue;
            const auto v=event.Numeric;
            if (!std::isfinite(v.X) || !std::isfinite(v.Y) || !std::isfinite(v.Z)) continue;
            TyeTransformTrsV3 local{};
            const auto read=tye::transform_ecs::WorldApi(transform->World).GetLocal(tw,&ecs.Read,ew,Target,&local);
            if (read==TYE_TRANSFORM_MISSING_V3 || read==TYE_TRANSFORM_STALE_V3) continue;
            if (read!=TYE_TRANSFORM_OK_V3) throw std::runtime_error("Cannot read Transform edit target.");
            if (event.WidgetId==Position) {
                if (std::abs(v.X)>1e6f || std::abs(v.Y)>1e6f || std::abs(v.Z)>1e6f) continue;
                local.Position={v.X,v.Y,v.Z};
            } else if (event.WidgetId==Rotation) {
                if (!FromEuler(v,local.Rotation)) continue;
            } else {
                if (v.X<0.0001f || v.Y<0.0001f || v.Z<0.0001f ||
                    v.X>10000 || v.Y>10000 || v.Z>10000) continue;
                local.Scale={v.X,v.Y,v.Z};
            }
            tye::scene_content::ContentEditIntent intent;intent.Entity=Target;intent.Type=tye::MakeTypeId("tye.transform.trs");
            if(event.WidgetId==Position || event.WidgetId==Scale){intent.NumericCount=3;
                const auto* names=event.WidgetId==Position?"Position":"Scale";
                const auto values=event.WidgetId==Position?local.Position:local.Scale;
                unsigned index=0;for(const auto* axis:{"X","Y","Z"})intent.NumericFields[index++]=tye::MakeTypeId(std::string("tye.transform.trs.")+names+"."+axis);
                intent.NumericValues[0]=values.X;intent.NumericValues[1]=values.Y;intent.NumericValues[2]=values.Z;
            }else {intent.NumericCount=4;unsigned index=0;for(const auto* axis:{"X","Y","Z","W"})intent.NumericFields[index++]=tye::MakeTypeId(std::string("tye.transform.trs.Rotation.")+axis);
                intent.NumericValues[0]=local.Rotation.X;intent.NumericValues[1]=local.Rotation.Y;intent.NumericValues[2]=local.Rotation.Z;intent.NumericValues[3]=local.Rotation.W;}
            if(RouteAssociated(content,cw,intent))continue;
            const auto write=tye::transform_ecs::WorldApi(transform->World).SetLocal(tw,&ecs.Read,ew,Target,&local);
            if (write!=TYE_TRANSFORM_OK_V3 && write!=TYE_TRANSFORM_STALE_V3)
                throw std::runtime_error("Cannot apply Transform edit.");
            Undo.Finish(std::move(before),ecs,ew,transform,tw,&UndoSchema);
        }
        Edits.clear();
    }
    void Capture(const tye::ecs::EcsControlApi* ecs, const void* ew,
                 const tye::transform::TransformControlApi* transform, const void* tw) {
        EcsInstalled=ecs && ew; TransformInstalled=transform && tw;
        Rows.clear(); Components.clear(); HasLocal=false; EntityCount=0; VisibleCount=0;
        if (!EcsInstalled) { HasSelection=false; HasTarget=false; Undo.History.Clear();return; }
        std::uint32_t count=0;
        const auto probe=ecs->ReadEntities(ew,nullptr,0,&count);
        if ((probe!=TYE_ECS_OK_V1 && probe!=TYE_ECS_CAPACITY_V1) || count>1'000'000)
            throw std::runtime_error("Cannot enumerate bounded ECS hierarchy.");
        std::vector<TyeEcsEntityV1> entities(count);
        if (ecs->ReadEntities(ew,entities.data(),count,&count)!=TYE_ECS_OK_V1)
            throw std::runtime_error("Cannot read committed ECS entities.");
        entities.resize(count); EntityCount=count;
        Names.clear();
        TyeEcsComponentContractV1 nameContract{};
        if (ecs->Read.ComponentContract(ew,NameType,&nameContract)==TYE_ECS_OK_V1 &&
            nameContract.LayoutHash==tye::MakeTypeId("tye.project.default.name.v1") &&
            nameContract.Version==1 && nameContract.ElementBytes==sizeof(ObjectName)) {
            if (ecs->Read.VisitPage(ew,NameType,1,
                [](void* p,const TyeEcsEntityV1* e,const void* data,std::uint32_t n,std::uint32_t stride)->std::uint32_t {
                    auto& model=*static_cast<EntityPanelModel*>(p);
                    for(unsigned i=0;i<n;++i) {
                        const auto& name=*reinterpret_cast<const ObjectName*>(static_cast<const char*>(data)+i*stride);
                        const auto* end=static_cast<const char*>(std::memchr(name.Value,0,sizeof(name.Value)));
                        if(end)model.Names.emplace(Low(e[i]),std::string(name.Value,end));
                    }return 1;
                },this)!=TYE_ECS_OK_V1)throw std::runtime_error("Cannot read entity names.");
        }
        std::sort(entities.begin(),entities.end(),[](auto a,auto b){return a.Slot<b.Slot;});
        std::unordered_map<std::uint32_t,std::size_t> slots;
        for (std::size_t i=0;i<entities.size();++i) slots.emplace(entities[i].Slot,i);
        std::vector<std::vector<std::size_t>> children(entities.size());
        std::vector<std::size_t> roots;
        std::set<std::uint64_t> live;
        for (std::size_t i=0;i<entities.size();++i) {
            live.insert(Low(entities[i]));
            TyeEcsEntityV1 parent{};
            if (!ecs->Read.Alive(ew,entities[i]) || ecs->Read.Parent(ew,entities[i],&parent)!=TYE_ECS_OK_V1)
                throw std::runtime_error("Cannot read live ECS parent.");
            const auto found=slots.find(parent.Slot);
            if (parent.Slot && found!=slots.end() && Same(parent,entities[found->second]))
                children[found->second].push_back(i);
            else roots.push_back(i);
        }
        std::erase_if(Collapsed,[&](auto id){return !live.contains(id);});
        if (HasSelection && !ecs->Read.Alive(ew,Selected)) HasSelection=false;
        Target=Locked ? LockedEntity : Selected;
        HasTarget=Locked ? ecs->Read.Alive(ew,Target)!=0 : HasSelection;
        if(PendingAssociation && (!HasTarget || !Same(PendingAssociation->Entity,Target)))PendingAssociation.reset();
        struct Entry {std::size_t Index;std::uint32_t Depth;};
        std::vector<Entry> stack, ordered;
        for (auto i=roots.rbegin();i!=roots.rend();++i) stack.push_back({*i,0});
        while (!stack.empty()) {
            auto row=stack.back(); stack.pop_back(); ordered.push_back(row);
            if (ordered.size()>entities.size()) throw std::runtime_error("ECS tree contains a cycle.");
            if (Collapsed.contains(Low(entities[row.Index]))) continue;
            for (auto i=children[row.Index].rbegin();i!=children[row.Index].rend();++i)
                stack.push_back({*i,row.Depth+1});
        }
        VisibleCount=ordered.size(); Page=std::min(Page,VisibleCount ? (VisibleCount-1)/PageSize : 0);
        // Use the component catalog, never the display name, to classify an entity.
        const auto iconFor=[&](TyeEcsEntityV1 entity){
            const auto has=[&](std::uint64_t type){
                std::uint32_t present=0;
                return ecs->Query.Contains && ecs->Query.Contains(ew,type,entity,&present)==TYE_ECS_OK_V1 && present;
            };
            if(has(tye::MakeTypeId("tye.render.component.camera")))return editor::WidgetIcon::Camera;
            if(has(LightType))return editor::WidgetIcon::Light;
            if(has(EnvironmentType))return editor::WidgetIcon::Sky;
            return editor::WidgetIcon::Cube;
        };
        if(HasTarget)TargetIcon=iconFor(Target);
        // Qualify repeated Prefab instances in the outline only. Editing a
        // name still operates on the unchanged ObjectName component.
        std::unordered_map<std::uint64_t,std::string> mounts;
        TyeEcsComponentContractV1 slotContract{};
        using Slot=tye::ui::components::UiPrefabSlot;
        if(ecs->Read.ComponentContract(ew,PrefabSlotType,&slotContract)==TYE_ECS_OK_V1 &&
           data::SameContract(slotContract,tye::ui::components::UiDefinition<Slot>::Contract))
            ecs->Read.VisitPage(ew,PrefabSlotType,1,
                [](void* p,const TyeEcsEntityV1* ids,const void* data,std::uint32_t n,std::uint32_t stride)->std::uint32_t {
                    if(!ids || !data || stride!=sizeof(Slot))return 0;
                    auto& labels=*static_cast<decltype(mounts)*>(p);
                    for(unsigned i=0;i<n;++i) {
                        Slot slot;
                        std::memcpy(&slot,static_cast<const char*>(data)+i*stride,stride);
                        if(slot.Mount[0] && tye::ui::components::Valid(slot))labels.emplace(Low(ids[i]),slot.Mount);
                    }
                    return 1;
                },&mounts);
        for (std::size_t i=Page*PageSize;i<std::min(VisibleCount,(Page+1)*PageSize);++i) {
            auto row=ordered[i]; auto e=entities[row.Index];
            auto label=DisplayName(e);
            if(auto it=mounts.find(Low(e));it!=mounts.end())label+=" · "+it->second;
            Rows.push_back({e,std::move(label),row.Depth,!children[row.Index].empty(),!Collapsed.contains(Low(e)),{},HasTarget && Same(e,Target)?TargetIcon:iconFor(e)});
        }
        Preview.reset();BindingInfo.reset();
        OutletChoices.clear();SlotStatus.clear();ThemeOwnerName.clear();
        if (!HasTarget) return;
        for (const auto& entry:Catalog) {
            std::uint32_t present=0;
            if (!ecs->Query.Contains || ecs->Query.Contains(ew,entry.Contract.TypeId,Target,&present)!=TYE_ECS_OK_V1)
                throw std::runtime_error("Cannot inspect component membership.");
            Component component{entry,present!=0};
            if (present && entry.Kind == TYE_ECS_COMPONENT_DATA_V1) {
                if (const auto* schema = FindComponentFields(entry.Contract.TypeId)) {
                    if (!data::SameContract(entry.Contract, schema->Contract) ||
                        data::CaptureFields(ecs->Read, ew, Target, schema->Contract,
                            schema->Fields, component.Values) != data::CaptureStatus::Captured)
                        throw std::runtime_error("Cannot inspect component with a mismatched schema.");
                    component.Note = schema->Note;
                } else component.Note = "此组件尚未提供字段描述，暂不能编辑。";
            }
            Components.push_back(std::move(component));
        }
        if(std::any_of(Components.begin(),Components.end(),[](const auto& item){
            return item.Present && tye::ui::components::FindUiSchema(item.Entry.Contract.TypeId);
        })) {
            namespace bridge=tye::ui::ecs_ui;
            using namespace tye::ui::components;
            try {
                bridge::Scene scene;
                bridge::detail::Read<true>(scene,*ecs,ew,1,1,1);
                std::map<std::string,unsigned> outlets;
                for(const auto& node:scene.Nodes)if(node.Prefab && node.Prefab->Outlet[0])++outlets[node.Prefab->Outlet];
                for(const auto& [name,count]:outlets)if(count==1) {
                    if(OutletChoices.size()+name.size()+1>editor::MaxTextBytes || name.find('\n')!=name.npos) {
                        OutletChoices.clear();break;
                    }
                    if(!OutletChoices.empty())OutletChoices+='\n';
                    OutletChoices+=name;
                }
                const auto key=bridge::Key(Target);
                if(scene.SlotIssues.contains(key))SlotStatus=scene.SlotIssues.at(key);
                if(scene.Index.contains(key)) {
                    const auto& node=scene.Nodes.at(scene.Index.at(key));
                    if(node.Prefab && node.Prefab->Mount[0] && SlotStatus.empty())SlotStatus="已连接到 "+DisplayName(node.Parent);
                    if(node.Prefab && node.Prefab->Outlet[0] && outlets[node.Prefab->Outlet]>1)SlotStatus="此插槽名称重复";
                    if(const auto* owner=bridge::detail::ThemeOwner(scene,node))ThemeOwnerName=DisplayName(owner->EntityId);
                    if(node.Binding)BindingInfo=bridge::BindingPreview::FromScene(scene,Target);
                    if(node.Rect && !node.Canvas)Preview=bridge::LayoutPreview::FromScene(scene,Target);
                }
                for(auto& item:Components)if(item.Present) {
                    auto type=item.Entry.Contract.TypeId;
                    if(type==RectType && Preview && Preview->Mode)
                        for(auto& field:item.Values)for(unsigned id=1;id<=8;++id)
                            if(field.WidgetId==data::ComponentWidgetId(RectType,id))field.Editable=false;
                    if(!ThemeOwnerName.empty() && (type==UiDefinition<UiText>::Type || type==UiDefinition<UiButton>::Type ||
                       type==UiDefinition<UiProgressBar>::Type || type==UiDefinition<UiThemeOverride>::Type))
                        item.Note="主题来自 "+ThemeOwnerName+"。本地样式请在 UI Theme Override 中启用。 "+item.Note;
                }
            } catch(const std::exception&){SlotStatus="请检查 UI 层次。";}
        }
        ComponentPage=std::min(ComponentPage,Components.empty()?0:(Components.size()-1)/ComponentPageSize);
        if (TransformInstalled) {
            const auto result=tye::transform_ecs::WorldApi(transform->World).GetLocal(tw,&ecs->Read,ew,Target,&Local);
            if (result==TYE_TRANSFORM_OK_V3) {
                HasLocal=ToEuler(Local.Rotation,Euler);
                if (!HasLocal) throw std::runtime_error("Transform contains invalid rotation.");
            } else if (result!=TYE_TRANSFORM_MISSING_V3 && result!=TYE_TRANSFORM_STALE_V3)
                throw std::runtime_error("Cannot inspect local Transform.");
        }
    }
};

inline void CaptureContentOwners(EntityPanelModel& model,const tye::scene_content::SceneContentControlApi* api,const void* world){
    model.ContentInstances.Capture(api,world);model.ResetAssociation.reset();
    model.ContentInstances.CaptureMember(api,world,model.HasTarget?model.Target:TyeEcsEntityV1{},model.HasTarget?model.DisplayName(model.Target):std::string{},model.HasLocal);
    for(auto& row:model.Rows)row.Owner.clear();
    if(!api || !api->Instances || !api->Instances->ReadOwnership || model.Rows.size()>256)return;
    std::array<TyeEcsEntityV1,256> entities{};std::array<tye::scene_content::EntityAssociation,256> owners{};
    for(std::size_t i=0;i<model.Rows.size();++i)entities[i]=model.Rows[i].Entity;
    if(!api->Instances->ReadOwnership(world,entities.data(),owners.data(),static_cast<std::uint32_t>(model.Rows.size())))throw std::runtime_error("Cannot read copied content membership.");
    for(std::size_t i=0;i<model.Rows.size();++i){
        auto& row=model.Rows[i];
        row.Owner=model.ContentInstances.OwnershipLabel(owners[i]);
        model.ContentInstances.AddOutlineRow(row.Entity,owners[i],row.Depth,
            model.HasSelection && EntityPanelModel::Same(model.Selected,row.Entity),row.Name);
    }
    if(model.HasTarget && api->Inspect){
        const auto type=model.Focus==6?tye::MakeTypeId("tye.transform.trs"):model.Focus;tye::scene_content::EntityAssociation association;
        if(api->Inspect(world,model.Target,type,&association) && association.Linked && association.Overridden){
            tye::scene_content::ContentEditIntent intent;intent.Entity=model.Target;intent.Type=type;intent.Action=tye::scene_content::AssociationAction::ResetLocal;
            intent.ExpectedSourceRevision=association.SourceRevision;intent.Controller=association.Controller;intent.ControllerOwner=association.ControllerOwner;model.ResetAssociation=intent;
        }
    }
}

inline void CaptureRenderers(EntityPanelModel& model, const tye::ecs::EcsControlApi* ecs, const void* world,
                             const tye::render::RenderControlApi* renderer, const void* renderInstance) {
    model.MaterialInspector.Capture(renderer,renderInstance);
    for (auto& panel : model.RendererInspectors) panel.ComponentValid = false;
    if (!ecs || !model.HasTarget) return;
    for (const auto& item : model.Components) {
        const bool skin = item.Entry.Contract.TypeId == tye::render::SkinMeshRendererType;
        if (!item.Present || (!skin && item.Entry.Contract.TypeId != tye::render::StaticMeshRendererType)) continue;
        auto& panel = model.RendererInspectors[skin ? 1 : 0];
        panel.Capture(ecs->Read, world, model.Target, skin, model.HasLocal, renderer, renderInstance);
        if (panel.Status == tye::render::Status::Ok &&
            panel.Data.ResourceNamespace == tye::MakeTypeId("tye.project.default.assets") &&
            panel.Data.MeshIdentity == tye::MakeTypeId("tye.project.default.cube")) {
            panel.Project.Available = true;
            panel.Project.Name = "Cube";
            panel.Project.Address = "DefaultWorld：项目程序生成网格（无资产文件）";
        }
    }
}

using HierarchyWindow = editor::defaults::HierarchyWindow<EntityPanelModel>;
using InspectorWindow = editor::defaults::InspectorWindow<EntityPanelModel>;
} // namespace workspace
