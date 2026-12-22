#include <Ui/base/GameUiWorld.hpp>
#include <Ui/include/Support/tye/ui/EcsUiRuntime.hpp>
#include <Ecs/control/EcsWorld.hpp>
#include "../../../templates/EmptyProject/Source/Assets/Editor/EntityPanels.hpp"
#include <cstdio>

namespace {
using namespace tye;
namespace c=ui::components;
namespace bridge=ui::ecs_ui;
void Check(bool b,const char* message) {if(!b)throw std::runtime_error(message);}
template<class T>void Set(ecs::World& world,TyeEcsEntityV1 entity,const T& value={}) {
    Check(world.QueueSetComponent(c::UiDefinition<T>::Type,entity,&value,sizeof(value))==TYE_ECS_OK_V1,"queue UI component");
}
std::vector<ecs::ComponentType> Catalog() {
    std::vector<ecs::ComponentType> result;
    std::apply([&]<class... Ts>(Ts...){
        const auto add=[&]<class T>() {
            using D=c::UiDefinition<T>;
            auto type=ecs::MakeComponentType<T,D>(D::Type,D::Layout,1,ecs::ComponentSnapshotMode::StableFields);
            type.StableName=D::StableName;type.DisplayName=D::Name;result.push_back(type);
        };(add.template operator()<Ts>(),...);
    },c::AllUiComponentTypes{});return result;
}
ui::GameUiControlApi UiApi() {
    ui::GameUiControlApi api;
    api.Load=[](void* w,const ui::DocumentDesc* d,ui::DocumentHandle* h)noexcept{return static_cast<ui::GameWorld*>(w)->Load(*d,*h);};
    api.Close=[](void* w,ui::DocumentHandle h)noexcept{return static_cast<ui::GameWorld*>(w)->Close(h);};
    api.Update=[](void* w,ui::DocumentHandle h,const ui::UiUpdate* u)noexcept{return static_cast<ui::GameWorld*>(w)->Update(h,*u);};
    api.SetText=[](void* w,ui::DocumentHandle h,ui::UiBytes id,ui::UiBytes t)noexcept{return static_cast<ui::GameWorld*>(w)->SetText(h,id,t);};
    api.SetProperty=[](void* w,ui::DocumentHandle h,ui::UiBytes id,ui::UiBytes n,ui::UiBytes v)noexcept{return static_cast<ui::GameWorld*>(w)->SetProperty(h,id,n,v);};
    api.SetAttribute=[](void* w,ui::DocumentHandle h,ui::UiBytes id,ui::UiBytes n,ui::UiBytes v)noexcept{return static_cast<ui::GameWorld*>(w)->SetAttribute(h,id,n,v);};
    api.DescribeFrame=[](void* w,ui::DocumentHandle h,ui::UiFrameInfo* i)noexcept{return static_cast<ui::GameWorld*>(w)->Describe(h,*i);};
    api.ReadFrame=[](void* w,ui::DocumentHandle h,std::uint64_t rev,const ui::UiFrameBuffer* b,ui::UiFrameInfo* i)noexcept{return static_cast<ui::GameWorld*>(w)->Read(h,rev,*b,*i);};
    api.ReadActions=[](void* w,ui::DocumentHandle h,std::uint64_t after,ui::UiAction* out,std::uint32_t cap,std::uint32_t* n,std::uint64_t* latest)noexcept{
        return static_cast<ui::GameWorld*>(w)->Actions(h,after,out,cap,*n,*latest);};return api;
}
void Run() {
    auto catalog=Catalog();ecs::World world(7,3,catalog);
    ecs::EcsControlApi api;api.Read=ecs::ReadApi();api.Write=ecs::WriteApi();api.Query=ecs::QueryApi();
    api.ReadEntities=&ecs::ReadEntities;
    workspace::EntityPanelModel model;
    for(const auto& type:catalog){ecs::EcsCatalogEntry row;Check(ecs::DescribeComponent(type,row),"catalog metadata");model.Catalog.push_back(row);}
    // This domain fixture starts with authored entities. The native content
    // suite covers the Host transaction that creates these presets.
    TyeEcsEntityV1 canvas{},button{};
    Check(world.QueueCreate({},&canvas)==0,"Canvas entity");
    c::Canvas canvasValue;canvasValue.ReferenceWidth=320;canvasValue.ReferenceHeight=180;
    Set(world,canvas,canvasValue);Check(world.Commit()==0,"Canvas resolution");
    Check(world.QueueCreate(canvas,&button)==0,"button entity");
    c::UiText buttonText;std::strcpy(buttonText.Value,"Button");
    Set(world,button,buttonText);Set(world,button,c::UiButton{});
    model.Selected=button;model.HasSelection=true;
    c::RectTransform rect;rect.PositionX=10;rect.PositionY=10;rect.Width=100;rect.Height=32;Set(world,button,rect);
    Check(world.Commit()==0,"button rect");model.Capture(&api,&world,nullptr,nullptr);
    editor::ButtonEvent edit;edit.WindowId=2;edit.Kind=editor::ButtonEvent::Action::EditText;edit.Stamp.World={7,3};
    edit.TargetLow=workspace::EntityPanelModel::Low(button);edit.TargetHigh=workspace::EntityPanelModel::High(button);
    const auto editField=[&](std::uint64_t type,std::uint32_t field,std::string_view value) {
        edit.WidgetId=ecs::data::ComponentWidgetId(type,field);edit.TextSize=value.size();
        std::memcpy(edit.Text,value.data(),value.size());model.OnInspector(edit);model.Apply(api,&world,nullptr,nullptr);
    };
    editField(c::UiDefinition<c::UiText>::Type,1,"Play < & > 玩家");
    const auto history=[&](editor::ButtonEvent::Action action) {
        auto event=edit;event.Kind=action;model.Edits.push_back(event);model.Apply(api,&world,nullptr,nullptr);
    };
    history(editor::ButtonEvent::Action::EndEdit);history(editor::ButtonEvent::Action::Undo);
    auto historyScene=bridge::Capture(api,&world,320,180);
    auto historyText=std::find_if(historyScene.Nodes.begin(),historyScene.Nodes.end(),[&](const auto& n){return bridge::Key(n.EntityId)==bridge::Key(button);});
    Check(std::string(historyText->Text->Value)=="Button","UI text undo did not restore author data");
    history(editor::ButtonEvent::Action::Redo);
    editField(c::UiDefinition<c::RectTransform>::Type,9,"120");
    auto scene=bridge::Capture(api,&world,320,180);
    auto found=std::find_if(scene.Nodes.begin(),scene.Nodes.end(),[&](const auto& n){return bridge::Key(n.EntityId)==bridge::Key(button);});
    Check(found!=scene.Nodes.end() && std::string(found->Text->Value)=="Play < & > 玩家" && found->Rect->Width==120,"Inspector did not edit real UI components");
    editField(c::UiDefinition<c::RectTransform>::Type,9,"-12");
    editField(c::UiDefinition<c::UiText>::Type,1,"");
    scene=bridge::Capture(api,&world,320,180);
    found=std::find_if(scene.Nodes.begin(),scene.Nodes.end(),[&](const auto& n){return bridge::Key(n.EntityId)==bridge::Key(button);});
    Check(found->Rect->Width==120 && found->Text->Value[0]==0,"invalid layout/empty text semantics");
    editField(c::UiDefinition<c::UiText>::Type,1,"Play");
    std::array<TyeEcsEntityV1,8> widgets{};
    for(auto& e:widgets){Check(world.QueueCreate(canvas,&e)==0,"widget entity");}
    for(std::size_t i=0;i<widgets.size();++i){c::RectTransform r;r.PositionX=10+(i%4)*75;r.PositionY=60+(i/4)*55;r.Width=65;r.Height=35;Set(world,widgets[i],r);}
    Set(world,widgets[0],c::UiInputField{});Set(world,widgets[1],c::UiToggle{});Set(world,widgets[2],c::UiSlider{});
    c::UiImage imageComponent;std::strcpy(imageComponent.Source,"ui/icon");
    Set(world,widgets[3],c::UiProgressBar{});Set(world,widgets[4],c::UiScrollView{});Set(world,widgets[5],imageComponent);
    Set(world,widgets[6],c::UiText{});Set(world,widgets[7],c::UiStyle{});
    Check(world.Commit()==0,"all widget components");
    // A separate layout tree tests fit, slots, hidden children and ordering.
    {
        ecs::World layoutWorld(8,1,catalog);
        TyeEcsEntityV1 root{},a{},b{},hidden{};
        Check(layoutWorld.QueueCreate({},&root)==0 && layoutWorld.Commit()==0,"layout canvas");
        for(auto* item:{&a,&b,&hidden})Check(layoutWorld.QueueCreate(root,item)==0,"layout item");
        Set(layoutWorld,root,canvasValue);
        c::UiLayout layout{1,10,2};Set(layoutWorld,root,layout);
        c::RectTransform r;r.Width=80;r.Height=20;Set(layoutWorld,a,r);
        r.Order=10;Set(layoutWorld,b,r);
        r.Visible=0;r.Order=5;Set(layoutWorld,hidden,r);
        Set(layoutWorld,b,c::UiSlot{5,4,1,3,3});
        Check(layoutWorld.Commit()==0,"layout fixture");
        auto probe=[&](unsigned mode) {
            layout.Mode=mode;Set(layoutWorld,root,layout);
            Check(layoutWorld.Commit()==0,"layout mode");
            return bridge::LayoutPreview::Read(api,&layoutWorld,b);
        };
        auto row=probe(1);
        Check(row.Bounds==bridge::Box{95,4,220,172} && row.DropOrder(-160,0)==-1,"row grow, hidden child, reorder");
        Check(probe(2).Bounds==bridge::Box{5,34,310,142},"column grow");
        Check(probe(3).Bounds==bridge::Box{170,4,145,172},"grid spacing");
        Check(probe(4).Bounds==bridge::Box{5,4,310,172},"overlay fill");
        r.Visible=1;r.AnchorMinX=r.AnchorMaxX=1;r.PivotX=1;r.PositionX=-5;
        Set(layoutWorld,b,r);Check(probe(0).Bounds==bridge::Box{235,0,80,20},"free anchors");
        const auto copy=layoutWorld.Capture();
        ecs::World restoredLayout(8,1,catalog);
        Check(restoredLayout.Restore(copy.data(),copy.size())==0 &&
              bridge::LayoutPreview::Read(api,&restoredLayout,b).Bounds.X==235,"layout scene restore");
    }
    // A prefab stays an independent ECS tree while participating in layout,
    // bindings and themes through its host's named slot.
    {
        ecs::World w(9,1,catalog);
        TyeEcsEntityV1 root{},host{},mount{},label{};
        Check(w.QueueCreate({},&root)==0 && w.QueueCreate({},&mount)==0 && w.Commit()==0,"prefab roots");
        Check(w.QueueCreate(root,&host)==0 && w.QueueCreate(mount,&label)==0,"prefab members");
        c::UiPrefabSlot outlet,plug;
        std::strcpy(outlet.Outlet,"meter");std::strcpy(plug.Mount,"meter");
        c::UiTheme theme;theme.FontScale=1.5f;theme.Text[0]=.15f;theme.Progress[2]=.9f;
        c::UiBinding source;std::strcpy(source.Source,"player");
        Set(w,root,canvasValue);Set(w,root,theme);Set(w,root,source);
        Set(w,host,c::RectTransform{});Set(w,host,outlet);
        Set(w,mount,c::RectTransform{});Set(w,mount,plug);Set(w,mount,c::UiProgressBar{});
        Set(w,label,c::RectTransform{});Set(w,label,c::UiText{});
        const auto capture=[&]{Check(w.Commit()==0,"commit UI prefab");return bridge::Capture(api,&w,320,180);};
        auto s=capture();
        const auto get=[&](auto entity)->const auto&{return s.Nodes.at(s.Index.at(bridge::Key(entity)));};
        TyeEcsEntityV1 parent{};
        Check(api.Read.Parent(&w,mount,&parent)==0 && parent.Slot==0 && bridge::Key(get(mount).Parent)==bridge::Key(host),
              "visual attachment modified ECS ownership");
        Check(bridge::SourceOf(s,get(label))=="player" && get(label).Text->FontSize==30 &&
              get(label).Text->Color[0]==.15f && get(mount).Progress->Fill[2]==.9f,"mounted theme inheritance");
        c::UiThemeOverride local;local.LocalFont=1;Set(w,label,local);
        theme.Text[0]=.8f;Set(w,host,theme);s=capture();
        Check(get(label).Text->FontSize==20 && get(label).Text->Color[0]==.8f,"subtree theme/local override");
        Set(w,root,outlet);s=capture();
        Check(s.Nodes.size()==2 && s.SlotIssues.contains(bridge::Key(mount)),"ambiguous mount affected other entities");
        Set(w,root,c::UiPrefabSlot{});std::strcpy(plug.Mount,"missing");Set(w,mount,plug);s=capture();
        Check(s.Nodes.size()==2 && s.SlotIssues.size()==1,"unavailable slot should isolate subtree");
        std::strcpy(plug.Outlet,"loop");std::strcpy(plug.Mount,"loop");Set(w,mount,plug);s=capture();
        Check(s.Nodes.size()==2 && s.SlotIssues.size()==1,"cyclic mount should isolate subtree");
        std::strcpy(plug.Mount,"meter");Set(w,mount,plug);s=capture();
        Check(s.Nodes.size()==4 && s.SlotIssues.empty(),"remount should recover without reloading ECS");
    }
    const auto snapshot=world.Capture();ecs::World restored(7,3,catalog);
    Check(restored.Restore(snapshot.data(),snapshot.size())==0,"portable UI scene state restore");
    Check(bridge::Capture(api,&restored,320,180).Nodes.size()==10,"UI hierarchy lost after restore");
    // Stable text codecs reject malformed/truncated input without changing output.
    c::UiText text;std::strcpy(text.Value,"保存 玩家");std::vector<std::uint8_t> encoded;
    Check(c::UiDefinition<c::UiText>::Encode(text,encoded),"UTF-8 portable encode");
    c::UiText decoded;Check(c::UiDefinition<c::UiText>::Decode(encoded,decoded) && std::string(decoded.Value)==text.Value,"UTF-8 portable decode");
    encoded.pop_back();const auto before=decoded;
    Check(!c::UiDefinition<c::UiText>::Decode(encoded,decoded) && std::memcmp(&before,&decoded,sizeof(before))==0,"truncated UI archive changed state");
    ui::GameWorld game({7,3},{{5,2},1});const auto ui=UiApi();bridge::Runtime runtime;
    struct Packet { unsigned batches=0;bool fill=false; } packet;
    render::RenderControlApi render;
    render.PublishUi=[](void* out,std::uint64_t,const render::UiDrawData* data)noexcept{
        if(data->StructSize!=sizeof(render::UiDrawData))return render::Status::Invalid;
        auto& copied=*static_cast<Packet*>(out);
        copied.batches=data->BatchCount;
        copied.fill=false;
        for(unsigned i=0;i<data->VertexCount;++i) {
            const auto& v=data->Vertices[i];
            if(v.A==255 && v.R==38 && v.G==204 && v.B==89)copied.fill=true;
        }
        return render::Status::Ok;};
    ui::UiUpdate update;update.Width=320;update.Height=180;update.ElapsedSeconds=.016;
    const std::array<std::uint8_t,4> imagePixels{255,0,255,255};
    ui::UiImage image{bridge::Bytes("ui/icon"),1,1,imagePixels.data()};
    ui::DocumentDesc assets;assets.Images=&image;assets.ImageCount=1;
    const auto step=[&]{runtime.Step(api,&world,ui,&game,update,render,&packet,1,assets,1);};
    step();
    Check(packet.fill,"opaque progress fill absent from draw data");
    Check(packet.batches>0 && runtime.Frame.Textures>0,"ECS -> real RmlUi -> copied Render packet");
    Check(runtime.Stats.Reloaded && runtime.Stats.Arranged,"initial layout missing");
    step();
    Check(!runtime.Stats.Reloaded && !runtime.Stats.Arranged && runtime.Stats.Writes==0,"idle frame updated DOM");
    std::array<ui::UiInput,3> click{};click[0].Kind=ui::UiInputKind::Move;click[0].X=30;click[0].Y=25;
    click[1].Kind=ui::UiInputKind::Down;click[2].Kind=ui::UiInputKind::Up;
    update.Inputs=click.data();update.InputCount=click.size();
    step();
    Check(runtime.Actions.size()==1 && bridge::Key(runtime.Actions[0].Target)==bridge::Key(button) && runtime.Actions[0].Action=="click","button did not preserve ECS action identity");
    click[0].X=100;click[0].Y=75; // toggle
    step();
    Check(!runtime.Actions.empty(),"toggle action missing");
    scene=bridge::Capture(api,&world,320,180);found=std::find_if(scene.Nodes.begin(),scene.Nodes.end(),[&](const auto& n){return bridge::Key(n.EntityId)==bridge::Key(widgets[1]);});
    Check(found->Toggle->Checked==1,"toggle change did not write back to ECS");
    click[0].X=190;click[0].Y=75;step();
    scene=bridge::Capture(api,&world,320,180);found=std::find_if(scene.Nodes.begin(),scene.Nodes.end(),[&](const auto& n){return bridge::Key(n.EntityId)==bridge::Key(widgets[2]);});
    const auto sliderBefore=found->Slider->Value;
    ui::UiInput right;right.Kind=ui::UiInputKind::KeyDown;right.Key=ui::UiKey::Right;update.Inputs=&right;update.InputCount=1;step();
    scene=bridge::Capture(api,&world,320,180);found=std::find_if(scene.Nodes.begin(),scene.Nodes.end(),[&](const auto& n){return bridge::Key(n.EntityId)==bridge::Key(widgets[2]);});
    Check(found->Slider->Value>sliderBefore && !runtime.Actions.empty(),"slider keyboard interaction did not write back to ECS");
    update.Inputs=click.data();update.InputCount=click.size();click[0].X=25;click[0].Y=75;step();
    ui::UiInput typing;typing.Kind=ui::UiInputKind::Text;typing.Text=bridge::Bytes("abc");update.Inputs=&typing;update.InputCount=1;
    const auto focused=runtime.Document;
    step();
    update.Inputs=nullptr;update.InputCount=0;update.Width=640;update.Height=360;step();
    Check(runtime.Stats.Arranged && !runtime.Stats.Reloaded && runtime.Stats.Writes>0,"resize lost retained layout");
    c::UiStyle style;style.BackgroundAlpha=.5f;
    Set(world,widgets[7],style);
    c::UiProgressBar progress;progress.Value=25;progress.Fill[1]=.25f;
    Set(world,widgets[3],progress);
    Check(world.Commit()==0,"changed HUD");
    step();
    Check(!runtime.Stats.Arranged && !runtime.Stats.Reloaded && runtime.Stats.Writes>0,"style or progress reloaded UI");
    update.Inputs=&typing;update.InputCount=1;
    typing.Text=bridge::Bytes("def");step();
    Check(runtime.Document==focused,"form value edit unnecessarily rebuilt DOM/lost focus");
    scene=bridge::Capture(api,&world,320,180);found=std::find_if(scene.Nodes.begin(),scene.Nodes.end(),[&](const auto& n){return bridge::Key(n.EntityId)==bridge::Key(widgets[0]);});
    Check(std::string(found->Input->Value)=="abcdef","input value did not round-trip through ECS");
    // A source on the canvas should survive edits, overrides and unbinding
    // without changing either the author value or the retained document.
    c::UiBinding rootSource,command,heat;
    std::strcpy(rootSource.Source,"player");
    std::strcpy(command.Text,"caption");std::strcpy(command.Event,"launch");
    std::strcpy(command.Visible,"shown");std::strcpy(command.Interactable,"enabled");
    std::strcpy(heat.Progress,"charge");std::strcpy(heat.Fill,"tint");
    Set(world,canvas,rootSource);Set(world,button,command);Set(world,widgets[3],heat);
    Check(world.Commit()==0,"binding fixture");
    auto& player=runtime.Sources["player"];
    player["caption"]=std::string("Go");player["enabled"]=true;player["shown"]=true;
    player["charge"]=.5f;player["tint"]=bridge::UiColor{.1f,.2f,.3f};
    update.Inputs=nullptr;update.InputCount=0;step();
    const auto bound=[&](auto e)->const auto&{return runtime.Last.Nodes.at(runtime.Last.Index.at(bridge::Key(e)));};
    Check(runtime.BindingIssues.empty() && std::string(bound(button).Text->Value)=="Go" &&
          bound(widgets[3]).Progress->Value==50 && bound(widgets[3]).Progress->Fill[0]==.1f,"inherited HUD values");
    auto authored=bridge::Capture(api,&world,640,360);
    Check(std::string(authored.Nodes.at(authored.Index.at(bridge::Key(button))).Text->Value)=="Play","binding overwrote author text");
    step();Check(runtime.Stats.Writes==0 && !runtime.Stats.Arranged,"stable source updated DOM");
    click[0].X=60;click[0].Y=50;update.Inputs=click.data();update.InputCount=click.size();step();
    Check(runtime.Actions.size()==1 && runtime.Actions[0].Action=="launch" && runtime.Actions[0].Source=="player" &&
          bridge::Key(runtime.Actions[0].Target)==bridge::Key(button),"scoped button route");
    player["enabled"]=false;step();Check(runtime.Actions.empty(),"disabled command was emitted");
    player["shown"]=false;step();Check(!bound(button).Active && runtime.Actions.empty(),"hidden command was emitted");
    player["enabled"]=player["shown"]=true;
    std::strcpy(command.Source,"guest");Set(world,button,command);Check(world.Commit()==0,"override source");
    step();Check(!runtime.BindingIssues.empty() && runtime.Actions.empty() &&
        std::string(bound(button).Text->Value)=="Play","missing source must restore defaults without routing");
    runtime.Sources["guest"]=player;
    runtime.Sources["guest"]["caption"]=std::string("Ready");step();
    Check(std::string(bound(button).Text->Value)=="Ready" && runtime.Actions.size()==1 &&
          runtime.Actions[0].Source=="guest","child source override");
    update.InputCount=0;update.Inputs=nullptr;
    runtime.Sources["guest"]["caption"]=false;
    player["charge"]=std::numeric_limits<float>::quiet_NaN();step();
    Check(runtime.BindingIssues.size()==2 && bound(widgets[3]).Progress->Value==25 &&
          std::string(bound(button).Text->Value)=="Play","invalid data fallback");
    Check(runtime.Document==focused,"binding edits replaced the live document");
    // Reparenting to a non-UI root rejects the candidate, retaining old document.
    Check(world.QueueReparent(button,{})==0 && world.Commit()==0,"orphan UI fixture");
    bool rejected=false;try {step();}catch(...){rejected=true;}
    Check(rejected && runtime.Document==focused,"invalid hierarchy replaced the live UI");
    Check(ui.Close(&game,runtime.Document)==ui::GameUiResult::Ok,"UI close");
}
} // namespace
int main(){try{Run();std::puts("UI ECS catalog/Inspector/validation/portable restore/RmlUi/widgets/writeback passed");return 0;}
catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}}
