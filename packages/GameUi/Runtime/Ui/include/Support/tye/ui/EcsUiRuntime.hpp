#pragma once
#include <Ui/include/Support/tye/ui/EcsUiScene.hpp>
#include <Ui/include/Interface/tye/ui/GameUiControlApi.hpp>
#include <Render/include/Interface/tye/render/RenderControlApi.hpp>
#include <Ecs/include/Support/tye/ecs/EcsBatchCommand.hpp>
#include <memory>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <variant>

namespace tye::ui::ecs_ui {
inline UiBytes Bytes(std::string_view s) {return {s.data(),static_cast<std::uint32_t>(s.size())};}
inline void Require(GameUiResult value) {if(value!=GameUiResult::Ok)throw std::runtime_error("Game UI operation rejected: "+std::to_string(unsigned(value)));}
struct EntityAction final {
    Entity Target{};
    UiActionKind Kind{};
    std::string Action,Value,Source;
};
// Data belongs to one Runtime. monostate explicitly requests the authored
// default (e.g. normal text outside a pause menu), not an unresolved key.
using UiColor=std::array<float,3>;
using BoundValue=std::variant<std::monostate,std::string,bool,float,UiColor>;
using DataSource=std::map<std::string,BoundValue,std::less<>>;
using DataSources=std::map<std::string,DataSource,std::less<>>;
struct BindingIssue {
    Entity Target;
    std::string Source,Key,Reason;
};
inline void ApplyBindings(Scene& scene,const DataSources& sources,std::vector<BindingIssue>& issues) {
    issues.clear();
    for(auto& n:scene.Nodes) {
        if(!n.Binding)continue;
        const auto& b=*n.Binding;
        const auto name=SourceOf(scene,n);
        const auto source=sources.find(name);
        const auto issue=[&](const char* key,const char* reason){
            issues.push_back({n.EntityId,std::string(name),key,reason});
        };
        const auto assign=[&]<class T>(const char* key,bool target,auto apply) {
            if(!*key)return;
            if(!target)return issue(key,"missing target component");
            if(name.empty() || source==sources.end())return issue(key,"missing source");
            const auto it=source->second.find(key);
            if(it==source->second.end())return issue(key,"missing field");
            if(std::holds_alternative<std::monostate>(it->second))return;
            const auto* value=std::get_if<T>(&it->second);
            if(!value)return issue(key,"incompatible type");
            if(!apply(*value))issue(key,"invalid value");
        };
        assign.template operator()<std::string>(b.Text,n.Text && !n.Input && !n.Toggle && !n.Slider,[&](const std::string& text) {
            if(text.size()>=sizeof(n.Text->Value) || !ecs::data::ValidUtf8(text))return false;
            std::memcpy(n.Text->Value,text.c_str(),text.size()+1);
            return true;
        });
        assign.template operator()<bool>(b.Visible,n.Canvas || n.Rect,[&](bool show) {
            auto& flag=n.Canvas?n.Canvas->Enabled:n.Rect->Visible;
            flag=flag && show;
            return true;
        });
        assign.template operator()<float>(b.Progress,n.Progress.has_value(),[&](float fraction) {
            if(!std::isfinite(fraction))return false;
            auto& bar=*n.Progress;
            bar.Value=std::lerp(bar.Minimum,bar.Maximum,std::clamp(fraction,0.f,1.f));
            return true;
        });
        assign.template operator()<UiColor>(b.Fill,n.Progress.has_value(),[&](const UiColor& rgb) {
            if(!std::all_of(rgb.begin(),rgb.end(),c::Unit))return false;
            std::copy(rgb.begin(),rgb.end(),n.Progress->Fill);
            return true;
        });
        const bool interactive=n.Button || n.Input || n.Toggle || n.Slider;
        assign.template operator()<bool>(b.Interactable,interactive,[&](bool enabled) {
            if(n.Button)n.Button->Interactable&=enabled;
            if(n.Input)n.Input->Interactable&=enabled;
            if(n.Toggle)n.Toggle->Interactable&=enabled;
            if(n.Slider)n.Slider->Interactable&=enabled;
            return true;
        });
        if(b.Event[0]) {
            if(!interactive)issue(b.Event,"missing event target");
            else if(name.empty() || source==sources.end())issue(b.Event,"missing source");
            // Preserve the original action when there is no override. A bad
            // explicit route must never fall through to an unrelated command.
            const char* action=name.empty() || source==sources.end()?"":b.Event;
            if(n.Button)std::strcpy(n.Button->Action,action);
            if(n.Input)std::strcpy(n.Input->Action,action);
            if(n.Toggle)std::strcpy(n.Toggle->Action,action);
            if(n.Slider)std::strcpy(n.Slider->Action,action);
        }
    }
}

// Project-owned synchronous adapter, used only under live ECS/UI/Render leases.
// It retains copied snapshots/identities, never API tables or borrowed objects.
class Runtime final {
    ControlBinding<ecs::EcsControlApi> _ecs;
    std::array<ecs::EcsBatchBinding,std::tuple_size_v<c::AllUiComponentTypes>> _components;
public:
    Result<void> Bind(CommandBindContext& context) {
        auto control=context.Write(context.Get<WorldContext>().Get<ecs::EcsControlApi>());
        if(!control)return Result<void>::Failure(control.GetError());
        Result<void> result=Result<void>::Success();
        [&]<std::size_t... I>(std::index_sequence<I...>){
            ([&]{if(!result)return;using T=std::tuple_element_t<I,c::AllUiComponentTypes>;using D=c::UiDefinition<T>;
                const auto access=ecs::ComponentAccess<T>(D::Type,D::Contract.LayoutHash,D::Contract.Version,CommandAccessMode::Write);
                result=_components[I].Bind(context,{&access,1});}(),...);
        }(std::make_index_sequence<std::tuple_size_v<c::AllUiComponentTypes>>{});
        if(!result)return result;
        _ecs=std::move(control).Value();return Result<void>::Success();
    }
    DocumentHandle Document{};
    std::uint64_t Cursor=0;
    std::uint64_t AssetRevision=0;
    Scene Last;
    struct Metrics {
        std::size_t Nodes=0,Writes=0;
        bool Arranged=false,Reloaded=false,Reused=false;
        double CaptureUs=0,TotalUs=0;
    } Stats;
    using Projection=std::function<void(const ecs::EcsControlApi&,const void*,Scene&)>;
    UiFrameInfo Frame{};
    DataSources Sources;
    std::vector<BindingIssue> BindingIssues;
    std::vector<EntityAction> Actions;
    std::string Diagnostic;

    void Step(const ecs::EcsControlApi& ecs,void* world,const GameUiControlApi& ui,void* uiWorld,
              const UiUpdate& update,const render::RenderControlApi& renderer,void* renderWorld,
              std::uint64_t view,const DocumentDesc& assets={},std::uint64_t assetRevision=0) {
        StepWithCapture(ecs,world,ui,uiWorld,update,renderer,renderWorld,view,assets,assetRevision,
            [&](Scene& s){detail::Read<true>(s,ecs,world,update.Width,update.Height,update.DpRatio);});
    }
    void Step(CommandRunContext& context,const GameUiControlApi& ui,void* uiWorld,
        const UiUpdate& update,const render::RenderControlApi& renderer,void* renderWorld,
        std::uint64_t view,const DocumentDesc& assets={},std::uint64_t assetRevision=0,const Projection& project={}) {
        if(!_ecs.IsValid())throw std::runtime_error("Bind UI component contracts before running");
        auto borrowed=context.Write(_ecs);if(!borrowed)throw std::runtime_error(std::string(borrowed.GetError().Message()));
        auto& lease=borrowed.Value();const auto& api=lease.Api();void* world=api.GetWorld(lease.Instance());
        StepWithCapture(api,world,ui,uiWorld,update,renderer,renderWorld,view,assets,assetRevision,
            [&](Scene& s){
                detail::Read<false>(s,api,world,update.Width,update.Height,update.DpRatio);
                if(project)project(api,world,s);
            });
    }
private:
    Scene Pending;
    unsigned Width=0,Height=0;
    float Density=0;
    bool Repair=false;
    template<class CaptureScene> void StepWithCapture(const ecs::EcsControlApi& ecs,void* world,
        const GameUiControlApi& ui,void* uiWorld,const UiUpdate& update,const render::RenderControlApi& renderer,
        void* renderWorld,std::uint64_t view,const DocumentDesc& assets,std::uint64_t assetRevision,CaptureScene&& capture) {
        using Clock=std::chrono::steady_clock;
        const auto start=Clock::now();
        Actions.clear();Stats={};
        auto& scene=Pending;
        capture(scene);
        ApplyBindings(scene,Sources,BindingIssues);
        Stats.Nodes=scene.Nodes.size();
        bool reload=Repair || Document.Serial==0 || AssetRevision!=assetRevision || Last.Nodes.size()!=scene.Nodes.size();
        bool arrange=Width!=update.Width || Height!=update.Height || Density!=update.DpRatio;
        for(std::size_t i=0;!reload && i<scene.Nodes.size();++i) {
            const auto& a=scene.Nodes[i];const auto& b=Last.Nodes[i];
            reload=!detail::SameStructure(a,b);
            arrange=arrange || reload || !detail::SameLayout(a,b);
        }
        if(reload)detail::Link(scene);
        else {
            scene.Modal=Last.Modal;
            scene.Roots=Last.Roots;
            for(std::size_t i=0;i<scene.Nodes.size();++i) {
                auto& a=scene.Nodes[i];const auto& b=Last.Nodes[i];
                a.Children=b.Children;a.Active=b.Active;a.Scale=b.Scale;a.ParentPadding=b.ParentPadding;a.Bounds=b.Bounds;a.Content=b.Content;
            }
        }
        if(reload || arrange) {
            detail::Arrange(scene,update.Width,update.Height,update.DpRatio);
            Stats.Arranged=true;
            reload=reload || scene.Modal!=Last.Modal;
        }
        if(reload)detail::Emit(scene);
        Stats.Reloaded=reload;
        Stats.CaptureUs=std::chrono::duration<double,std::micro>(Clock::now()-start).count();
        // If a backend write fails, retry from a complete document next tick.
        Repair=true;
        if(reload) {
            DocumentDesc desc=assets;
            desc.Rml=Bytes(scene.Markup);desc.SourcePath=Bytes("ui/ecs.rml");
            desc.Width=update.Width;desc.Height=update.Height;desc.DpRatio=update.DpRatio;desc.Modal=scene.Modal;
            DocumentHandle candidate;Require(ui.Load(uiWorld,&desc,&candidate));Document=candidate;Cursor=0;AssetRevision=assetRevision;
        }
        for(std::size_t i=0;i<scene.Nodes.size();++i) {
            const auto& node=scene.Nodes[i];
            const Node* old=reload?nullptr:&Last.Nodes[i];
            const auto& id=node.Id;
            const auto text=[&](std::string_view target,std::string_view value){
                ++Stats.Writes;Require(ui.SetText(uiWorld,Document,Bytes(target),Bytes(value)));
            };
            const auto attr=[&](std::string_view name,std::string_view value){
                ++Stats.Writes;Require(ui.SetAttribute(uiWorld,Document,Bytes(id),Bytes(name),Bytes(value)));
            };
            const auto prop=[&](std::string_view target,std::string_view name,std::string_view value){
                ++Stats.Writes;Require(ui.SetProperty(uiWorld,Document,Bytes(target),Bytes(name),Bytes(value)));
            };
            if(old && !detail::SameStyle(node,*old))
                detail::Properties(node,old,[&](auto key,auto value){prop(id,key,value);});
            if(node.Text && !node.Input && !node.Toggle && !node.Slider &&
                (!old || std::strcmp(old->Text->Value,node.Text->Value)))text(id+"_text",node.Text->Value);
            if(node.Progress && (!old || !detail::Same(node.Progress,old->Progress))) {
                const auto& bar=*node.Progress;
                prop(id+"_fill","width",Number(100*(bar.Value-bar.Minimum)/(bar.Maximum-bar.Minimum))+"%");
                if(old && std::memcmp(bar.Fill,old->Progress->Fill,sizeof(bar.Fill)))prop(id+"_fill","background-color",Rgba(bar.Fill));
            }
            if(node.Input && (!old || !detail::Same(node.Input,old->Input))) {
                if(!old || std::strcmp(old->Input->Value,node.Input->Value))text(id,node.Input->Value);
                attr("placeholder",node.Input->Placeholder);attr("maxlength",std::to_string(node.Input->MaxLength));
                attr("disabled",node.Input->Interactable?"":"disabled");
            }
            if(node.Button && (!old || node.Button->Interactable!=old->Button->Interactable))
                attr("disabled",node.Button->Interactable?"":"disabled");
            if(node.Toggle && (!old || !detail::Same(node.Toggle,old->Toggle))) {
                attr("disabled",node.Toggle->Interactable?"":"disabled");
                if(!old || old->Toggle->Checked!=node.Toggle->Checked)attr("checked",node.Toggle->Checked?"checked":"");
            }
            if(node.Slider && (!old || !detail::Same(node.Slider,old->Slider))) {
                attr("min",Number(node.Slider->Minimum));attr("max",Number(node.Slider->Maximum));attr("step",Number(node.Slider->Step));
                attr("disabled",node.Slider->Interactable?"":"disabled");
                if(!old || old->Slider->Value!=node.Slider->Value)text(id,Number(node.Slider->Value));
            }
        }
        Require(ui.Update(uiWorld,Document,&update));
        std::array<UiAction,128> actions{};std::uint32_t count=0;std::uint64_t latest=0;
        Require(ui.ReadActions(uiWorld,Document,Cursor,actions.data(),actions.size(),&count,&latest));
        bool changed=false,revert=false;
        for(std::uint32_t i=0;i<count;++i) {
            const auto& action=actions[i];if(action.Document!=Document)continue;
            const std::string id(action.Element,action.ElementBytes),value(action.Value,action.ValueBytes);
            const auto& elements=reload?scene.Elements:Last.Elements;
            const auto found=elements.find(id);
            if(found==elements.end())continue;
            auto* node=&scene.Nodes[found->second];
            if(!node->Active)continue;
            const auto write=[&]<class T>(std::uint32_t field,std::string_view content) {
                using D=c::UiDefinition<T>;
                if(action.Truncated)return false;
                const auto applied=ecs::data::EditField(ecs.Read,ecs.Write,world,node->EntityId,D::Contract,D::Fields,field,content,&D::Validate)==ecs::data::EditStatus::Applied;
                changed=changed || applied;return applied;
            };
            std::string command;
            if(action.Kind==UiActionKind::Click && node->Button && node->Button->Interactable)command=node->Button->Action;
            if(action.Kind==UiActionKind::Change && node->Input && node->Input->Interactable) {
                if(write.template operator()<c::UiInputField>(1,value))command=node->Input->Action;
                else {Require(ui.SetText(uiWorld,Document,Bytes(id),Bytes(node->Input->Value)));revert=true;}
            }
            if(action.Kind==UiActionKind::Change && node->Toggle && node->Toggle->Interactable && write.template operator()<c::UiToggle>(1,value))command=node->Toggle->Action;
            if(action.Kind==UiActionKind::Change && node->Slider && node->Slider->Interactable && write.template operator()<c::UiSlider>(3,value))command=node->Slider->Action;
            if(!command.empty())Actions.push_back({node->EntityId,action.Kind,std::move(command),value,std::string(SourceOf(scene,*node))});
        }
        Cursor=latest;
        // Adopt the values written by interactions so the next tick does not
        // reset the form control/caret or reconstruct the DOM on every key.
        if(changed){capture(scene);ApplyBindings(scene,Sources,BindingIssues);}
        if(reload) {
            Last=std::move(scene);
            scene=Last;
        } else {
            Last.Nodes.swap(scene.Nodes);
            Last.Modal=scene.Modal;Last.SlotIssues=scene.SlotIssues;
        }
        Width=update.Width;Height=update.Height;Density=update.DpRatio;
        Repair=false;
        if(revert){auto retry=update;retry.Inputs=nullptr;retry.InputCount=0;retry.ElapsedSeconds=0;Require(ui.Update(uiWorld,Document,&retry));}
        Publish(ui,uiWorld,renderer,renderWorld,view);
        Stats.TotalUs=std::chrono::duration<double,std::micro>(Clock::now()-start).count();
        if(const auto* path=std::getenv("TYE_TEST_GAME_UI_STATS"))if(auto* out=std::fopen(path,"a")) {
            std::fprintf(out,"%zu %zu %d %d %d %.2f %.2f %u %u %u\n",Stats.Nodes,Stats.Writes,
                int(Stats.Reloaded),int(Stats.Arranged),int(Stats.Reused),Stats.CaptureUs,Stats.TotalUs,
                Frame.Batches,Frame.Vertices,Frame.PixelBytes);
            std::fclose(out);
        }
        Diagnostic.clear();
    }
public:
    void Publish(const GameUiControlApi& ui,void* uiWorld,const render::RenderControlApi& renderer,void* renderWorld,std::uint64_t view) {
        Require(ui.DescribeFrame(uiWorld,Document,&Frame));
        render::RevisionedUiDrawData versioned;
        versioned.Revision={Document.Instance, Document.Owner.CodeGeneration, Document.Serial, Frame.Revision};
        bool useRevision=versioned.Revision.IsValid();
        if(useRevision) {
            versioned.ReuseOnly=1;
            const auto result=renderer.PublishUi(renderWorld,view,&versioned.Draw);
            if(result==render::Status::Ok){Stats.Reused=true;return;}
            useRevision=result==render::Status::NotFound;
        }
        std::vector<render::UiVertex> vertices(Frame.Vertices);std::vector<std::uint32_t> indices(Frame.Indices);
        std::vector<render::UiBatch> batches(Frame.Batches);std::vector<render::UiTexture> textures(Frame.Textures);
        auto pixels=Frame.PixelBytes
            ? std::make_unique_for_overwrite<std::uint8_t[]>(Frame.PixelBytes) : nullptr;
        UiFrameBuffer buffer{vertices.data(),Frame.Vertices,indices.data(),Frame.Indices,batches.data(),Frame.Batches,
            textures.data(),Frame.Textures,pixels.get(),Frame.PixelBytes};
        Require(ui.ReadFrame(uiWorld,Document,Frame.Revision,&buffer,&Frame));
        const render::UiDrawData data{sizeof(data),Frame.Width,Frame.Height,vertices.data(),Frame.Vertices,indices.data(),Frame.Indices,
            batches.data(),Frame.Batches,textures.data(),Frame.Textures,pixels.get(),Frame.PixelBytes};
        if(useRevision) {
            versioned.Draw=data;
            versioned.Draw.StructSize=sizeof(versioned);
            versioned.ReuseOnly=0;
            if(renderer.PublishUi(renderWorld,view,&versioned.Draw)!=render::Status::Ok)
                throw std::runtime_error("UI Render publication rejected");
            return;
        }
        if(renderer.PublishUi(renderWorld,view,&data)!=render::Status::Ok)throw std::runtime_error("UI Render publication rejected");
    }
};
} // namespace tye::ui::ecs_ui
