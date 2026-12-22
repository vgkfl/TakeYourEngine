#include <TransformEcs/include/Support/tye/transform_ecs/WorldApi.hpp>
#include <RenderEcs/include/Data/tye/render_ecs/MeshRenderer.hpp>
#include "../../templates/EmptyProject/Source/Assets/Editor/WorldWindows.hpp"
#include "../../modules/core/Ecs/control/EcsWorld.hpp"
#include "../../modules/ordinary/Transform/base/TransformWorld.hpp"
#include "../../modules/ordinary/Editor/base/EditorWorld.hpp"
#include <array>
#include <stdexcept>

namespace {
void Check(bool value, const char* message) { if (!value) throw std::runtime_error(std::string(message)); }
struct Marker {};
namespace ed = tye::editor;

template<class T>
concept RegisterablePane = requires(ed::EditorWindowRegistry& document) {
    document.Register<T>();
};
static_assert(!RegisterablePane<ed::defaults::ProjectWindow>);
static_assert(!RegisterablePane<ed::defaults::ConsoleWindow>);

void CheckWindowScopes() {
    workspace::EntityPanelModel model;
    ed::EditorWindowRegistry document;
    Check(document.RegisterViewport({.Id=99, .Title="Existing game"}, ed::EditorViewport::Game) == ed::Ok,
          "could not seed conflicting viewport");
    Check(workspace::RegisterWorldWindows(document, model) == ed::Invalid,
          "a second game viewport was accepted");
    Check(document.Register<workspace::HierarchyWindow>(model) == ed::Ok &&
          document.Register<workspace::InspectorWindow>(model) == ed::Ok &&
          document.Register<ed::defaults::SceneWindow>() == ed::Ok,
          "a failed document left a partial set of panes");

    using Placement = ed::EditorLargeWindow::Placement;
    Placement first, second;
    Check(first.Resolve(false, 1) == Placement::Action::Wait &&
          first.Resolve(true, 2) == Placement::Action::InitialDock,
          "document was placed before its dock existed");
    first.RequestDock(4);
    first.RequestFloat();
    Check(first.Resolve(true, 3) == Placement::Action::Float &&
          first.Resolve(true, 4) == Placement::Action::Keep &&
          second.Resolve(true, 4) == Placement::Action::InitialDock,
          "a stale placement won or leaked to another document");

    ed::defaults::BottomBar bar;
    using Action = ed::EditorBottomBarWindow::Action;
    Check(bar.Project.Activate(true, true) == Action::Collapse && bar.Project.IsOpen(),
          "collapsing an overlay removed its tab");
    Check(bar.Project.Activate(false, true) == Action::Hide && !bar.Project.IsOpen() &&
          bar.Console.IsOpen(), "hiding an independent pane closed its sibling");
    Check(bar.Project.Activate(false, false) == Action::Focus &&
          bar.Project.Activate(true, true, false) == Action::Focus && bar.Project.IsOpen(),
          "repeating a reveal closed the drawer");
}
void CheckOutlineEditing(TyeEcsEntityV1 root,TyeEcsEntityV1 child,TyeEcsEntityV1 other) {
    using namespace tye::scene_content;
    ContentInstancePanel panel;
    panel.Available=true;
    panel.Snapshot.Controller=17;
    panel.Snapshot.CanAuthor=1;
    EntityAssociation owner;
    owner.Controller=17;owner.Instance=2;owner.SourceRevision=3;
    panel.AddOutlineRow(root,owner,0,false,"Root");
    panel.AddOutlineRow(child,owner,1,true,"Child");
    panel.AddOutlineRow(other,owner,0,false,"Locked");
    panel.SelectedMember=other;
    panel.MemberOwner=owner;
    ed::ButtonEvent action;
    action.TargetLow=panel.EntityLow(child);action.TargetHigh=panel.EntityHigh(child);
    action.WidgetId=panel.CreateChild;
    Check(panel.OnEvent(action) && panel.Intent && panel.Intent->Parent.Slot==child.Slot,
          "creation followed the locked Inspector instead of the hierarchy");
    panel.Intent.reset();
    action.Kind=ed::ButtonEvent::Action::Drop;
    action.Payload.Kind=ed::DragEntity;
    action.Payload.Low=panel.EntityLow(root);action.Payload.High=panel.EntityHigh(root);
    Check(panel.OnEvent(action) && !panel.Intent,"a parent was moved under its child");
    action.Payload.Low=panel.EntityLow(child);
    action.TargetLow=panel.EntityLow(other);
    panel.Outline.back().Owner.Linked=1;
    Check(panel.OnEvent(action) && !panel.Intent,"moved a child into a linked instance");
    action.TargetLow=action.TargetHigh=0;
    ++action.Payload.Low;
    Check(panel.OnEvent(action) && !panel.Intent,"a stale drag modified a reused slot");
    action.Payload.Low=panel.EntityLow(child);
    Check(panel.OnEvent(action) && panel.Intent && !panel.Intent->Parent.Slot &&
          panel.Intent->Entity.Slot==child.Slot && panel.Intent->Action==ContentInstanceAction::ReparentWorldMember,
          "dropping on World did not move the dragged child to the root");
}
template<unsigned Index> struct TestComponent { unsigned Value; };
struct FrameProbe {
    std::array<bool,4> Windows{};
    bool Position=false;
    std::set<std::uint64_t> InspectorIds, ToolbarIds;
    static std::uint32_t Submit(void* raw, const tye::editor::FrameInput* frame) noexcept {
        auto& self=*static_cast<FrameProbe*>(raw);
        self.Windows={};self.Position=false;
        self.InspectorIds.clear();self.ToolbarIds.clear();
        for(unsigned i=0;i<frame->WidgetCount;++i) if(frame->Widgets[i].WindowId==2) {
            self.InspectorIds.insert(frame->Widgets[i].Id);
            if(frame->Widgets[i].Kind==tye::editor::ToolbarButton)self.ToolbarIds.insert(frame->Widgets[i].Id);
        }
        for (unsigned i=0;i<frame->WindowCount;++i) {
            auto id=frame->Windows[i].Id;
            if(id>=1 && id<=4)self.Windows[id-1]=true;
        }
        for(unsigned i=0;i<frame->WidgetCount;++i)
            if(frame->Widgets[i].WindowId==2 && frame->Widgets[i].Id==7)self.Position=true;
        return tye::editor::Ok;
    }
};
}
int main() {
    CheckWindowScopes();
    namespace ecs=tye::ecs; namespace tr=tye::transform; namespace ed=tye::editor;
    const std::array catalog{
        ecs::MakeMarkerType<Marker>(101,102,1,TYE_ECS_COMPONENT_MARKER_V1,"test.Marker","Marker"),
        ecs::MakeComponentType<tye::render::Light>(workspace::LightType,tye::MakeTypeId("tye.render.light.v1")),
        ecs::MakeComponentType<tye::render::Environment>(workspace::EnvironmentType,tye::MakeTypeId("tye.render.environment.v1")),
        ecs::MakeComponentType<tye::render::SkinMeshRenderer>(tye::render::SkinMeshRendererType,tye::render::SkinMeshRendererLayout),
        ecs::MakeComponentType<tye::render::StaticMeshRenderer>(tye::render::StaticMeshRendererType,tye::render::StaticMeshRendererLayout)};
    ecs::World world(7,1,catalog); tr::World transforms(7,1);
    const ecs::EcsControlApi api{ecs::ReadApi(),ecs::WriteApi(),nullptr,&ecs::ReadEntities,ecs::QueryApi(),ecs::EntityRefApi()};
    const tr::TransformControlApi transform{tr::Api(),nullptr};
    TyeEcsEntityV1 root{},child{},other{};
    Check(world.QueueCreate({},&root)==0 && world.QueueCreate(root,&child)==0 &&
        world.QueueCreate({},&other)==0 && world.Commit()==0,"cannot seed actual ECS tree");
    CheckOutlineEditing(root,child,other);
    const TyeTransformTrsV3 local{{1,2,3},{0,0,0,1},{1,1,1}};
    Check(tye::transform_ecs::WorldApi(tye::transform::Api()).SetLocal(&transforms,&api.Read,&world,child,&local)==0,"cannot seed actual Transform");
    workspace::EntityPanelModel model;
    ecs::EcsCatalogEntry unnamed;
    unnamed.Contract={201,202,1,4};unnamed.ElementAlignment=4;
    Check(workspace::EntityPanelModel::NormalizeCatalogEntry(unnamed) &&
        std::string(unnamed.DisplayName)=="Component 201","valid unnamed data metadata was rejected");
    auto invalid=unnamed;std::memset(invalid.DisplayName,'x',sizeof(invalid.DisplayName));
    Check(!workspace::EntityPanelModel::NormalizeCatalogEntry(invalid),"unterminated catalog metadata was accepted");
    ecs::EcsCatalogEntry marker;Check(ecs::DescribeComponent(catalog[0],marker),"cannot copy catalog metadata");
    model.Catalog.push_back(marker);
    for (std::size_t i=1;i<catalog.size();++i) {
        auto type=catalog[i];type.DisplayName="Data";
        ecs::EcsCatalogEntry entry;Check(ecs::DescribeComponent(type,entry),"cannot copy data catalog metadata");
        model.Catalog.push_back(entry);
    }
    ed::EditorWindowRegistry registry;Check(workspace::RegisterWorldWindows(registry,model)==ed::Ok,"window registration failed");
    FrameProbe probe;ed::EditorAuthorControlApi author{
        &FrameProbe::Submit,[](void*,ed::ButtonEvent*)noexcept{return std::uint32_t(ed::Missing);}};
    model.Capture(nullptr,nullptr,nullptr,nullptr);
    Check(registry.Publish(author,&probe,[]{return ed::Ok;})==ed::Ok &&
        probe.Windows==std::array{true,true,true,true},"optional modules hid project windows");
    model.Capture(&api,&world,&transform,&transforms);
    Check(model.Rows.size()==3 && model.Rows[1].Depth==1 &&
        workspace::EntityPanelModel::Same(model.Rows[1].Entity,child),"hierarchy lost real parent topology");
    ed::ButtonEvent select;select.WindowId=1;select.Kind=ed::ButtonEvent::Action::Activate;
    select.Stamp.World={7,1};select.WidgetId=workspace::EntityPanelModel::Low(child);
    registry.Dispatch(std::span(&select,1));model.Capture(&api,&world,&transform,&transforms);
    Check(model.HasTarget && model.HasLocal && model.Euler.X==0,"selected child Transform was not captured");
    Check(registry.Publish(author,&probe,[]{return ed::Ok;})==ed::Ok && probe.Position,"Inspector did not publish editable Transform fields");
    ed::ButtonEvent lock;lock.WindowId=2;lock.Kind=ed::ButtonEvent::Action::ToggleWindowLock;
    registry.Dispatch(std::span(&lock,1));select.WidgetId=workspace::EntityPanelModel::Low(other);
    registry.Dispatch(std::span(&select,1));model.Capture(&api,&world,&transform,&transforms);
    Check(model.Locked && workspace::EntityPanelModel::Same(model.Target,child),"Inspector lock followed selection");
    ed::ButtonEvent edit;edit.WindowId=2;edit.Kind=ed::ButtonEvent::Action::EditVec3;edit.WidgetId=7;
    edit.Stamp.World={7,1};edit.TargetLow=workspace::EntityPanelModel::Low(child);
    edit.TargetHigh=workspace::EntityPanelModel::High(child);edit.Numeric={4,5,6};
    registry.Dispatch(std::span(&edit,1));model.Apply(api,&world,&transform,&transforms);
    TyeTransformTrsV3 actual{};Check(tye::transform_ecs::WorldApi(tye::transform::Api()).GetLocal(&transforms,&api.Read,&world,child,&actual)==0 &&
        actual.Position.X==4,"Inspector edit did not reach Transform owner");
    edit.TargetLow^=1;edit.Numeric={100,100,100};
    registry.Dispatch(std::span(&edit,1));model.Apply(api,&world,&transform,&transforms);
    Check(tye::transform_ecs::WorldApi(tye::transform::Api()).GetLocal(&transforms,&api.Read,&world,child,&actual)==0 && actual.Position.X==4,"stale target edit was applied");
    edit.TargetLow=workspace::EntityPanelModel::Low(child);edit.WidgetId=workspace::EntityPanelModel::MarkerWidget(0);
    edit.Kind=ed::ButtonEvent::Action::Activate;
    registry.Dispatch(std::span(&edit,1));model.Apply(api,&world,&transform,&transforms);
    Check(world.Commit()==0,"marker commit failed");std::uint32_t present=0;
    Check(world.Contains(101,child,&present)==0 && present,"marker toggle did not reach ECS commit");
    tye::render::Light light{};
    tye::render::Environment sky{};sky.SkyEnabled=1;
    tye::render::SkinMeshRenderer palette{};palette.Source.Value=138;
    tye::render::StaticMeshRenderer instance{};instance.Source.Value=999;
    Check(world.QueueSetComponent(workspace::LightType,child,&light,sizeof(light))==0 &&
        world.QueueSetComponent(workspace::EnvironmentType,child,&sky,sizeof(sky))==0 &&
        world.QueueSetComponent(tye::render::SkinMeshRendererType,child,&palette,sizeof(palette))==0 &&
        world.QueueSetComponent(tye::render::StaticMeshRendererType,child,&instance,sizeof(instance))==0 && world.Commit()==0,
        "cannot seed editable and runtime components");
    model.Capture(&api,&world,&transform,&transforms);
    const auto captured = [&](std::uint64_t type,std::size_t field) -> std::string {
        for (const auto& component:model.Components)
            if(component.Entry.Contract.TypeId==type)return component.Values.at(field).Text;
        throw std::runtime_error("component fields were not captured");
    };
    Check(captured(workspace::LightType,2)=="1" && captured(tye::render::SkinMeshRendererType,0)=="138",
        "actual data fields remain layout-only summaries");
    const auto change = [&](std::uint64_t type,std::uint32_t field,std::string_view text) {
        edit.Kind=ed::ButtonEvent::Action::EditText;
        edit.WidgetId=ecs::data::ComponentWidgetId(type,field);
        edit.TextSize=static_cast<std::uint32_t>(text.size());std::memcpy(edit.Text,text.data(),text.size());
        registry.Dispatch(std::span(&edit,1));model.Apply(api,&world,&transform,&transforms);
        model.Capture(&api,&world,&transform,&transforms);
    };
    change(workspace::LightType,3,"2.5");
    Check(captured(workspace::LightType,2)=="2.5","light edit did not reach live ECS storage");
    change(workspace::LightType,2,"0.25, 0.5, 0.75");
    Check(captured(workspace::LightType,1)=="0.25, 0.5, 0.75","vector edit was not applied");
    for (auto text:{"0.5, 0.6", "0.5, 0.6, nan", "0.5, 0.6, 0.7tail", "0.5, 0.6, 2"}) {
        change(workspace::LightType,2,text);
        Check(captured(workspace::LightType,1)=="0.25, 0.5, 0.75","invalid vector partially changed live storage");
    }
    change(workspace::LightType,1,"3");
    Check(captured(workspace::LightType,0)=="0","invalid light enum reached Render");
    change(workspace::LightType,3,"-1");
    Check(captured(workspace::LightType,2)=="2.5","negative intensity replaced the valid value");
    change(workspace::EnvironmentType,5,"2");
    Check(captured(workspace::EnvironmentType,4)=="2","sky edit did not reach live ECS storage");
    change(workspace::EnvironmentType,5,"9");
    Check(captured(workspace::EnvironmentType,4)=="2","out-of-range sky value reached Render");
    change(tye::render::SkinMeshRendererType,1,"200");
    Check(captured(tye::render::SkinMeshRendererType,0)=="138","skin resource handle was editable");
    change(tye::render::StaticMeshRendererType,1,"1");
    Check(captured(tye::render::StaticMeshRendererType,0)=="999","runtime source identity was editable");
    change(tye::render::StaticMeshRendererType,3,"0");
    Check(captured(tye::render::StaticMeshRendererType,0)=="999","removed derived flag changed the resource handle");
    const auto publishNavigation=[&] {
        workspace::CaptureRenderers(model,&api,&world,nullptr,nullptr);
        Check(registry.Publish(author,&probe,[]{return ed::Ok;})==ed::Ok,
            "component navigation produced an invalid frame");
    };
    const auto intensity=ecs::data::ComponentWidgetId(workspace::LightType,3);
    publishNavigation();
    Check(probe.Position && !probe.InspectorIds.contains(intensity),"default focus mode did not isolate Transform");
    for(const auto& [id,type]:model.ComponentEntries)
        Check(probe.ToolbarIds.contains(id),"default focus mode omitted a real component entry");
    ed::ButtonEvent navigate; navigate.WindowId=2;navigate.Kind=ed::ButtonEvent::Action::Activate;
    navigate.WidgetId=0x16002;registry.Dispatch(std::span(&navigate,1));publishNavigation();
    for(const auto& [id,type]:model.ComponentEntries)
        Check(!probe.ToolbarIds.contains(id),"stack mode still exposed component navigation buttons");
    navigate.WidgetId=0x16001;registry.Dispatch(std::span(&navigate,1));publishNavigation();
    Check(probe.Position && !probe.InspectorIds.contains(intensity),"focus mode did not isolate Transform");
    navigate.WidgetId=ed::EditorUi::Id("Inspector/component/"+std::to_string(workspace::LightType));
    registry.Dispatch(std::span(&navigate,1));publishNavigation();
    Check(!probe.Position && probe.InspectorIds.contains(intensity),"component entry did not select its real fields");
    Check(std::none_of(model.ComponentEntries.begin(),model.ComponentEntries.end(),
        [](const auto& entry){return entry.second==101;}),"marker appeared in component navigation");
    navigate.WidgetId=ed::EditorUi::Id("Inspector/tag/101");
    registry.Dispatch(std::span(&navigate,1));publishNavigation();
    Check(probe.InspectorIds.contains(0x16003) && !probe.Position && !probe.InspectorIds.contains(intensity),
        "marker name display invented data properties");
    navigate.WidgetId=0x16002;registry.Dispatch(std::span(&navigate,1));publishNavigation();
    Check(probe.Position && probe.InspectorIds.contains(intensity),"stack mode did not restore editable components");
    // Exercise the production snapshot -> typed input admission -> event queue
    // -> project window -> actual ECS write chain, not just a hand-made event.
    auto domain=std::make_unique<ed::World>(tye::WorldHandle{7,1},
        tye::ModuleGenerationOwner{{2,1},3});
    const ed::EditorAuthorControlApi liveAuthor{
        [](void* raw,const ed::FrameInput* frame) noexcept {
            return static_cast<ed::World*>(raw)->Submit(frame);
        },
        [](void* raw,ed::ButtonEvent* event) noexcept {
            return static_cast<ed::World*>(raw)->PopEvent(event);
        }};
    const auto publishLive = [&] {
        workspace::CaptureRenderers(model,&api,&world,nullptr,nullptr);
        Check(registry.Publish(liveAuthor,domain.get(),[]{return ed::Ok;})==ed::Ok,
            "real Inspector domain rejected its component widgets");
        ed::SnapshotInfo info{};
        Check(domain->Describe(&info)==ed::Ok,"cannot read Inspector frame identity");
        return info.Stamp;
    };
    const auto consumeLive = [&] {
        ed::ButtonEvent pending{};
        Check(domain->PopEvent(&pending)==ed::Ok && pending.TargetLow==edit.TargetLow &&
            pending.TargetHigh==edit.TargetHigh,"live component edit lost target identity");
        registry.Dispatch(std::span(&pending,1));
        model.Apply(api,&world,&transform,&transforms);
        model.Capture(&api,&world,&transform,&transforms);
        Check(domain->PopEvent(&pending)==ed::Missing,"component edit was delivered more than once");
    };
    const auto intensityId=ecs::data::ComponentWidgetId(workspace::LightType,3);
    // An unreadable known value and an unknown schema both stay visible but
    // must not acquire TextField write permission. Exercise the real adapter
    // and Editor domain, then restore the captured owner snapshot.
    const auto componentBaseline=model.Components;
    for(bool unknown:{false,true}) for(const std::string_view raw:{"Invalid",""}) {
        for(auto& component:model.Components)if(component.Entry.Contract.TypeId==workspace::LightType)
            for(auto& value:component.Values)if(value.WidgetId==intensityId) {
                value.Text=raw;value.Editable=true;
                if(unknown)value.Kind=static_cast<ecs::data::FieldKind>(255);
            }
        const auto stamp=publishLive();
        std::array<ed::WindowSnapshot,ed::MaxWindows> windows{};
        std::array<ed::WidgetSnapshot,ed::MaxWidgets> widgets{};ed::SnapshotInfo info{};
        Check(domain->Read(windows.data(),windows.size(),widgets.data(),widgets.size(),&info)==ed::Ok,
            "cannot read fallback Inspector frame");
        bool visible=false,reason=false;
        for(unsigned i=0;i<info.WidgetCount;++i) {
            const auto& widget=widgets[i];
            if(widget.Id==intensityId)visible=widget.Kind==ed::Property && !widget.Enabled &&
                std::string_view(widget.Value)==(raw.empty()?std::string_view("（空值）"):raw);
            if(widget.Kind==ed::Text && std::string_view(widget.Content)==
                (unknown?"未支持的字段类型":"字段值无效 · 只读显示"))reason=true;
        }
        Check(visible && reason && domain->SubmitText(stamp,2,intensityId,{"4",1})==ed::Invalid,
            "fallback invented a default, hid its cause or allowed editing");
        model.Components=componentBaseline;
    }
    auto liveStamp=publishLive();
    Check(domain->SubmitText(liveStamp,2,intensityId,{"4",1})==ed::Ok,
        "typed scalar input was not admitted by the real Inspector");
    consumeLive();
    Check(captured(workspace::LightType,2)=="4","live event chain failed to edit intensity");
    const auto oldStamp=liveStamp;liveStamp=publishLive();
    Check(liveStamp.Revision!=oldStamp.Revision &&
        domain->SubmitText(oldStamp,2,intensityId,{"5",1})==ed::Invalid,
        "component edit accepted a stale snapshot revision");
    const auto enabledId=ecs::data::ComponentWidgetId(workspace::LightType,7);
    Check(domain->SubmitText(liveStamp,2,enabledId,{"0",1})==ed::Ok,
        "typed Boolean input was not admitted");
    consumeLive();
    Check(captured(workspace::LightType,6)=="No","Boolean edit disappeared after capture");
    liveStamp=publishLive();
    const auto colorId=ecs::data::ComponentWidgetId(workspace::LightType,2);
    constexpr std::string_view invalidColor="0.25, 0.5, 2";
    Check(domain->SubmitText(liveStamp,2,colorId,
        {invalidColor.data(),std::uint32_t(invalidColor.size())})==ed::Ok,
        "typed vector input was not admitted");
    consumeLive();
    Check(captured(workspace::LightType,1)=="0.25, 0.5, 0.75",
        "invalid live vector changed the component");
    liveStamp=publishLive();
    Check(domain->SubmitText(liveStamp,2,
        ecs::data::ComponentWidgetId(tye::render::SkinMeshRendererType,1),{"200",3})==ed::Invalid,
        "skin resource handle was editable through the live Inspector");
    // Author history uses the real domain FIFO, live ECS storage and Transform owner.
    model.Undo.History.Clear();
    const auto historyAction=[&](ed::ButtonEvent::Action action) {
        const auto stamp=publishLive();
        Check(domain->SubmitHistoryAction(stamp,action)==ed::Ok,"history intent admission failed");
        ed::ButtonEvent intent{};Check(domain->PopEvent(&intent)==ed::Ok,"history intent missing");
        model.Edits.push_back(intent);model.Apply(api,&world,&transform,&transforms);
        model.Capture(&api,&world,&transform,&transforms);
    };
    const auto liveChange=[&](std::string_view value) {
        const auto stamp=publishLive();
        Check(domain->SubmitText(stamp,2,intensityId,{value.data(),std::uint32_t(value.size())})==ed::Ok,
            "history scalar admission failed");consumeLive();
    };
    liveChange("5");liveChange("6");
    Check(model.Undo.History.UndoCount()==1,"one drag became multiple undo records");
    historyAction(ed::ButtonEvent::Action::EndEdit);
    historyAction(ed::ButtonEvent::Action::Undo);
    Check(captured(workspace::LightType,2)=="4","undo did not restore the first drag value");
    historyAction(ed::ButtonEvent::Action::Redo);
    Check(captured(workspace::LightType,2)=="6","redo did not restore the last drag value");
    liveChange("7");historyAction(ed::ButtonEvent::Action::EndEdit);
    const auto countBefore=model.Undo.History.UndoCount();liveChange("-1");
    Check(model.Undo.History.UndoCount()==countBefore,"rejected edit entered history");
    model.Target=other;model.HasTarget=true;
    historyAction(ed::ButtonEvent::Action::Undo);
    model.Target=child;model.HasTarget=true;model.Capture(&api,&world,&transform,&transforms);
    Check(captured(workspace::LightType,2)=="6","undo followed selection rather than recorded entity");
    liveChange("8");historyAction(ed::ButtonEvent::Action::EndEdit);
    Check(model.Undo.History.RedoCount()==0,"a new edit did not clear redo");
    // A simulation or external write must not be silently overwritten by undo.
    Check(ecs::data::EditField(api.Read,api.Write,&world,child,workspace::FindComponentFields(workspace::LightType)->Contract,
        workspace::LightFields,3,"9",&workspace::ValidateLight)==ecs::data::EditStatus::Applied,"external write failed");
    historyAction(ed::ButtonEvent::Action::Undo);
    model.Capture(&api,&world,&transform,&transforms);
    Check(captured(workspace::LightType,2)=="9","undo overwrote newer non-editor state");
    // Stamp rollover cannot leak history into a replaced Editor/World instance.
    liveStamp=publishLive();
    Check(domain->SubmitText(liveStamp,2,enabledId,{"1",1})==ed::Ok,"Boolean history input failed");
    consumeLive();historyAction(ed::ButtonEvent::Action::EndEdit);
    historyAction(ed::ButtonEvent::Action::Undo);
    Check(captured(workspace::LightType,6)=="No","Boolean display text was not converted to writable history value");
    historyAction(ed::ButtonEvent::Action::Redo);
    Check(captured(workspace::LightType,6)=="Yes","Boolean redo failed");
    auto wrong=publishLive();++wrong.World.Generation;
    Check(domain->SubmitHistoryAction(wrong,ed::ButtonEvent::Action::Undo)==ed::Invalid,
        "history accepted a stale World");
    model.Undo.Observe(wrong);
    Check(model.Undo.History.UndoCount()==0,"replaced World retained history");
    ed::EditHistory<int,2> bounded;
    for(int i=1;i<=3;++i){bounded.Push(i,[](int&,int){return false;});bounded.EndEdit();}
    int restored=0;
    Check(bounded.UndoCount()==2 && bounded.Undo([&](int n,bool){restored=n;return true;}) && restored==3 &&
        bounded.Undo([&](int n,bool){restored=n;return true;}) && restored==2 &&
        !bounded.Undo([](int,bool){return true;}),"history limit is not enforced");
    // Restore this assertion's prior value without weakening its stale-target check.
    change(workspace::LightType,3,"2.5");
    edit.TargetLow^=1;
    change(workspace::LightType,3,"10");
    Check(captured(workspace::LightType,2)=="2.5","stale field event changed the current target");
    edit.TargetLow^=1;
    select.WidgetId=workspace::EntityPanelModel::Low(root);select.Kind=ed::ButtonEvent::Action::ToggleExpanded;
    registry.Dispatch(std::span(&select,1));model.Capture(&api,&world,&transform,&transforms);
    Check(model.VisibleCount==2,"collapsed hierarchy still displayed descendants");
    model.Undo.History.Clear();
    const auto syntheticHistory=[&](ed::ButtonEvent::Action kind) {
        ed::ButtonEvent intent{};intent.Stamp.World={7,1};intent.Kind=kind;
        model.Edits.push_back(intent);model.Apply(api,&world,&transform,&transforms);
    };
    edit.Kind=ed::ButtonEvent::Action::EditVec3;edit.WidgetId=7;edit.Numeric={41,5,6};
    registry.Dispatch(std::span(&edit,1));model.Apply(api,&world,&transform,&transforms);
    syntheticHistory(ed::ButtonEvent::Action::EndEdit);syntheticHistory(ed::ButtonEvent::Action::Undo);
    Check(tye::transform_ecs::WorldApi(tye::transform::Api()).GetLocal(&transforms,&api.Read,&world,child,&actual)==0 && actual.Position.X==4,
        "Transform undo did not restore its own field");
    syntheticHistory(ed::ButtonEvent::Action::Redo);
    Check(tye::transform_ecs::WorldApi(tye::transform::Api()).GetLocal(&transforms,&api.Read,&world,child,&actual)==0 && actual.Position.X==41,
        "Transform redo failed");
    edit.Kind=ed::ButtonEvent::Action::Activate;edit.WidgetId=workspace::EntityPanelModel::MarkerWidget(0);
    registry.Dispatch(std::span(&edit,1));model.Apply(api,&world,&transform,&transforms);
    Check(world.Commit()==0 && world.Contains(101,child,&present)==0 && !present,"marker remove failed");
    syntheticHistory(ed::ButtonEvent::Action::Undo);
    Check(world.Commit()==0 && world.Contains(101,child,&present)==0 && present,"marker undo failed");
    syntheticHistory(ed::ButtonEvent::Action::Redo);
    Check(world.Commit()==0 && world.Contains(101,child,&present)==0 && !present,"marker redo failed");
    // Undo can share a FIFO drain with a membership change before structural commit.
    ed::ButtonEvent sameDrain{};sameDrain.Stamp.World={7,1};sameDrain.Kind=ed::ButtonEvent::Action::Undo;
    registry.Dispatch(std::span(&edit,1));model.Edits.push_back(sameDrain);
    model.Apply(api,&world,&transform,&transforms);
    Check(world.Commit()==0 && world.Contains(101,child,&present)==0 && !present,
        "same-drain undo lost a pending marker change");
    Check(world.QueueDestroy(child)==0 && world.Commit()==0,"entity deletion failed");
    TyeEcsEntityV1 replacement{};Check(world.QueueCreate({},&replacement)==0 && world.Commit()==0,"slot replacement failed");
    syntheticHistory(ed::ButtonEvent::Action::Undo);
    Check(world.Contains(101,replacement,&present)==0 && !present,
        "undo resurrected membership on a reused entity slot");
    model.Capture(&api,&world,&transform,&transforms);
    Check(model.Locked && !model.HasTarget,"locked entity leaked into a reused slot");
    registry.Dispatch(std::span(&lock,1));select.Kind=ed::ButtonEvent::Action::Activate;
    registry.Dispatch(std::span(&select,1));model.Capture(&api,&world,&transform,&transforms);
    Check(model.HasTarget && !model.HasLocal,"Transform-less parent acquired a fake Transform");
    // A focus entry beyond the stack's page must resolve its actual component,
    // independent of the page previously viewed by the user.
    auto manyCatalog=[]<std::size_t... Index>(std::index_sequence<Index...>) {
        return std::vector{ecs::MakeComponentType<TestComponent<Index>>(5000+Index,6000+Index)...};
    }(std::make_index_sequence<40>{});
    ecs::World manyWorld(17,1,manyCatalog);TyeEcsEntityV1 manyEntity{};
    Check(manyWorld.QueueCreate({},&manyEntity)==0 && manyWorld.Commit()==0,"cannot create large component target");
    unsigned payload=42;
    workspace::EntityPanelModel manyModel;
    for(const auto& type:manyCatalog) {
        ecs::EcsCatalogEntry entry;Check(ecs::DescribeComponent(type,entry) &&
            workspace::EntityPanelModel::NormalizeCatalogEntry(entry),"cannot describe large component catalog");
        manyModel.Catalog.push_back(entry);
        Check(manyWorld.QueueSetComponent(entry.Contract.TypeId,manyEntity,&payload,sizeof(payload))==0,"cannot attach large component catalog");
    }
    Check(manyWorld.Commit()==0,"large component commit failed");
    manyModel.Capture(&api,&manyWorld,nullptr,nullptr);
    select.Stamp.World={17,1};select.WidgetId=workspace::EntityPanelModel::Low(manyEntity);
    manyModel.OnHierarchy(select);manyModel.Capture(&api,&manyWorld,nullptr,nullptr);
    ed::EditorWindowRegistry manyRegistry;
    Check(workspace::RegisterWorldWindows(manyRegistry,manyModel)==ed::Ok,"cannot register large component windows");
    ed::World focusDomain({17,1},{{2,1},3});
    const auto publishFocus=[&] {
        Check(manyRegistry.Publish(liveAuthor,&focusDomain,[]{return ed::Ok;})==ed::Ok,"large component projection failed");
        ed::SnapshotInfo info;focusDomain.Describe(&info);return info.Stamp;
    };
    const auto clickFocus=[&](std::uint64_t widget) {
        Check(focusDomain.SubmitButton(publishFocus(),2,widget)==ed::Ok,"focus action was not admitted by real domain");
        ed::ButtonEvent event;Check(focusDomain.PopEvent(&event)==ed::Ok,"focus action missing");
        manyRegistry.Dispatch(std::span(&event,1));
    };
    clickFocus(0x16001);
    clickFocus(ed::EditorUi::Id("Inspector/component/5039"));publishFocus();
    std::array<ed::WidgetSnapshot,ed::MaxWidgets> focusWidgets{};std::array<ed::WindowSnapshot,ed::MaxWindows> focusWindows{};
    ed::SnapshotInfo focusInfo;Check(focusDomain.Read(focusWindows.data(),focusWindows.size(),focusWidgets.data(),focusWidgets.size(),&focusInfo)==ed::Ok,
        "cannot read large component focus snapshot");
    Check(manyModel.ComponentPage==0 && std::any_of(focusWidgets.begin(),focusWidgets.begin()+focusInfo.WidgetCount,
        [](const auto& widget){return widget.WindowId==2 && widget.Id==0x30000+39*2;}),
        "component focus outside the stack page did not show its selected component");
    // File material details reuse the primary Inspector and query the owner
    // again. A failed query must not expose stale fields from a prior asset.
    auto& material=manyModel.MaterialInspector;
    ed::ButtonEvent file;file.Kind=ed::ButtonEvent::Action::SelectProjectFile;
    const std::string path="Source/Assets/Materials/DefaultCube.material";
    file.TextSize=path.size();std::memcpy(file.Text,path.data(),path.size());
    Check(material.SelectProjectFile(file) && std::string(material.Request.Asset.Source)=="Materials/DefaultCube.material#Material",
        "directory selection did not preserve relative material address");
    tye::render::RenderControlApi renderApi{};
    renderApi.InspectMaterialAsset=[](const void*,const tye::render::MaterialAssetInspectionRequest* request,
            tye::render::MaterialAssetInspection* out)noexcept {
        *out={};out->ResourceNamespace=88;out->Source={1,2,1,7,1,1};
        out->Material.Asset.Asset=request->Asset;
        std::strcpy(out->Material.Asset.Name,"Cube Material");
        out->Material.Binding.Shader=tye::render::BuiltinShader::StandardPbr;
        out->Material.Binding.ShaderInterface=tye::render::StandardShaderInterface;
        out->Material.Binding.Parameters.EmissiveFactor[0]=2.4f;
        out->Material.Binding.Parameters.EmissiveFactor[1]=.1f;
        out->Material.Binding.Parameters.EmissiveFactor[2]=.05f;
        std::memset(out->Material.Asset.Textures[0].Source,'x',400);out->Material.Asset.Textures[0].Source[400]=0;
        return tye::render::Status::Ok;
    };
    material.Capture(&renderApi,nullptr);
    Check(material.Request.ResourceNamespace==88,"unique discovery did not retain the owner namespace");
    publishFocus();
    Check(focusDomain.Read(focusWindows.data(),focusWindows.size(),focusWidgets.data(),focusWidgets.size(),&focusInfo)==ed::Ok,
        "compact material with long image help failed publication");
    bool color=false,range=false;
    for(unsigned i=0;i<focusInfo.WidgetCount;++i){const auto& widget=focusWidgets[i];
        if(widget.WindowId!=workspace_renderer::MaterialInspector::WindowId)continue;
        if(widget.Kind==ed::Property || widget.Kind==ed::ResourceReference)
            Check(!widget.Enabled,"material projection granted author writes");
        if(std::string_view(widget.Content)=="Emissive")color=widget.Visual==ed::WidgetVisual::LinearRgbBar && std::string_view(widget.Value).starts_with("2.4");
        if(std::string_view(widget.Content)=="Roughness")range=widget.Row.HasRange;
    }
    Check(color && range && focusInfo.WindowCount==4,"material rows must reuse the primary Inspector without an extra window");
    material.Capture(nullptr,nullptr);publishFocus();
    Check(focusDomain.Read(focusWindows.data(),focusWindows.size(),focusWidgets.data(),focusWidgets.size(),&focusInfo)==ed::Ok &&
        std::none_of(focusWidgets.begin(),focusWidgets.begin()+focusInfo.WidgetCount,[](const auto& widget){
            return widget.WindowId==workspace_renderer::MaterialInspector::WindowId && std::string_view(widget.Content)=="Shader";}),
        "unavailable material retained stale shader data");
    return 0;
}
