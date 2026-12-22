#pragma once
#include <Ui/include/Support/tye/ui/ComponentSchema.hpp>
#include <Ecs/include/Interface/tye/ecs/EcsControlApi.hpp>
#include <algorithm>
#include <map>
#include <optional>
#include <stdexcept>

namespace tye::ui::ecs_ui {
namespace c=components;
inline constexpr std::uint32_t MaxElements=1024,MaxTreeDepth=32;
using Entity=TyeEcsEntityV1;
inline auto Key(Entity e) {return std::tuple(e.WorldIndex,e.WorldGeneration,e.Slot,e.Generation);}
inline std::string ElementId(Entity e) {return "ui_"+std::to_string(e.Slot)+"_"+std::to_string(e.Generation);}
inline std::string Number(float value) {return ecs::data::FormatFloat(value);}
inline std::string Escape(std::string_view value) {
    std::string out;
    for(char ch:value)switch(ch) {
    case '&':out+="&amp;";break;case '<':out+="&lt;";break;case '>':out+="&gt;";break;
    case '"':out+="&quot;";break;case '\'':out+="&#39;";break;default:out+=ch;
    }
    return out;
}
inline std::string Rgba(const float (&color)[3],float alpha=1) {
    // RmlUi interprets all four non-percent channels as bytes, including alpha.
    const auto channel=[](float v){return std::to_string(std::lround(v*255));};
    return "rgba("+channel(color[0])+","+channel(color[1])+","+channel(color[2])+","+channel(alpha)+")";
}
struct Box final {
    float X=0,Y=0,Width=0,Height=0;
    bool operator==(const Box&) const=default;
};
inline Box Anchored(const c::RectTransform& r,float w,float h,float scale) {
    return {r.AnchorMinX*w+(r.PositionX-r.PivotX*r.Width)*scale,
            r.AnchorMinY*h+(r.PositionY-r.PivotY*r.Height)*scale,
            (r.AnchorMaxX-r.AnchorMinX)*w+r.Width*scale,
            (r.AnchorMaxY-r.AnchorMinY)*h+r.Height*scale};
}
struct Node final {
    std::optional<c::UiTheme> Theme;
    std::optional<c::UiThemeOverride> Overrides;
    std::optional<c::UiPrefabSlot> Prefab;
    bool Detached=false;
    std::optional<c::UiBinding> Binding;
    std::optional<c::UiLayout> Layout;
    std::optional<c::UiSlot> Slot;
    Box Bounds{},Content{};
    float Scale=1,ParentPadding=0;
    std::string Id;
    Entity EntityId{},Parent{};
    std::optional<c::Canvas> Canvas;
    std::optional<c::RectTransform> Rect;
    std::optional<c::UiStyle> Style;
    std::optional<c::UiText> Text;
    std::optional<c::UiImage> Image;
    std::optional<c::UiButton> Button;
    std::optional<c::UiProgressBar> Progress;
    std::optional<c::UiInputField> Input;
    std::optional<c::UiScrollView> Scroll;
    std::optional<c::UiToggle> Toggle;
    std::optional<c::UiSlider> Slider;
    std::vector<std::size_t> Children;
    bool Active=false;
};
struct Scene final {
    std::vector<Node> Nodes;
    std::map<decltype(Key(Entity{})),std::size_t> Index;
    std::map<decltype(Key(Entity{})),std::string> SlotIssues;
    std::map<std::string,std::size_t,std::less<>> Elements;
    std::vector<std::size_t> Roots;
    std::string Markup,Css;
    bool Modal=false;
};

// Resolve against this capture only. Limit the walk even before Link
// has validated a newly edited hierarchy.
inline std::string_view SourceOf(const Scene& scene,const Node& node) {
    const Node* current=&node;
    for(unsigned depth=0;depth<=MaxTreeDepth;++depth) {
        if(current->Binding && current->Binding->Source[0])return current->Binding->Source;
        if(current->Canvas)break;
        const auto parent=scene.Index.find(Key(current->Parent));
        if(parent==scene.Index.end())break;
        current=&scene.Nodes[parent->second];
    }
    return {};
}

// Reads each declared component pool once; only copied values escape visitors.
// Contract mismatch and malformed author data reject the candidate scene.
namespace detail {
inline void Arrange(Scene& scene,float width,float height,float dp) {
    scene.Modal=false;
    std::size_t visited=0;
    const auto layout=[&](auto&& self,std::size_t i,unsigned depth,bool enabled,float scale)->void {
        if(depth>MaxTreeDepth || ++visited>MaxElements)throw std::runtime_error("UI tree exceeds depth/capacity");
        auto& n=scene.Nodes[i];
        n.Active=enabled && (n.Canvas?n.Canvas->Enabled:n.Rect->Visible);
        n.Scale=scale;
        const auto padding=n.Style?(n.Style->Padding+n.Style->BorderWidth)*scale:0.f;
        const float width=std::max(0.f,n.Bounds.Width-2*padding),height=std::max(0.f,n.Bounds.Height-2*padding);
        n.Content={padding,padding,width,height};
        const auto mode=n.Layout?n.Layout->Mode:0;
        const bool row=mode==1,linear=row || mode==2;
        const float gap=mode?n.Layout->Gap*scale:0;
        const unsigned cols=mode==3?n.Layout->Columns:1;
        unsigned count=0;
        float used=0,weights=0;
        if(mode)for(auto child:n.Children) {
            const auto& item=scene.Nodes[child];
            if(!item.Rect->Visible)continue;
            ++count;
            const auto slot=item.Slot.value_or(c::UiSlot{});
            used+=(row?item.Rect->Width+2*slot.MarginX:item.Rect->Height+2*slot.MarginY)*scale;
            weights+=slot.Grow;
        }
        const auto rows=std::max(1u,(count+cols-1)/cols);
        const float extra=std::max(0.f,(row?width:height)-used-gap*std::max(0,int(count)-1));
        const float cellW=std::max(0.f,(width-gap*(cols-1))/cols);
        const float cellH=std::max(0.f,(height-gap*(rows-1))/rows);
        float cursor=0;
        unsigned index=0;
        for(auto child:n.Children) {
            auto& item=scene.Nodes[child];
            // Rml absolute offsets start at the parent padding edge.
            item.ParentPadding=n.Style?n.Style->Padding*scale:0;
            auto& b=item.Bounds;
            const auto& r=*item.Rect;
            if(!mode || !r.Visible)b=Anchored(r,width,height,scale);
            else {
                const auto slot=item.Slot.value_or(c::UiSlot{});
                const float mx=slot.MarginX*scale,my=slot.MarginY*scale;
                b={0,0,width,height};
                if(linear) {
                    const float share=weights>0?extra*(slot.Grow/weights):0;
                    (row?b.X:b.Y)=cursor;
                    auto& span=row?b.Width:b.Height;
                    span=(row?r.Width*scale+2*mx:r.Height*scale+2*my)+share;
                    cursor+=span+gap;
                } else if(mode==3)b={(index%cols)*(cellW+gap),(index/cols)*(cellH+gap),cellW,cellH};
                const auto align=[](float& pos,float& size,float margin,float desired,unsigned alignment) {
                    pos+=margin;
                    size=std::max(0.f,size-2*margin);
                    if(alignment==3)return;
                    desired=std::min(size,desired);
                    pos+=(size-desired)*.5f*alignment;
                    size=desired;
                };
                align(b.X,b.Width,mx,r.Width*scale,row?3:slot.AlignX);
                align(b.Y,b.Height,my,r.Height*scale,mode==2?3:slot.AlignY);
                ++index;
            }
            self(self,child,depth+1,n.Active,scale);
        }
    };
    for(auto root:scene.Roots) {
        auto& n=scene.Nodes[root];
        const auto& canvas=*n.Canvas;
        const float scale=canvas.ScaleMode?std::min(width/canvas.ReferenceWidth,height/canvas.ReferenceHeight):dp;
        if(!std::isfinite(scale) || scale<.03125f || scale>8)throw std::runtime_error("UI Canvas scale must be between 1/32 and 8");
        n.Bounds={0,0,width,height};
        if(canvas.Enabled && canvas.Modal)scene.Modal=true;
        layout(layout,root,0,true,scale);
    }
    if(visited!=scene.Nodes.size())throw std::runtime_error("UI tree has no Canvas root or contains a cycle");
}
template<class T> inline bool Same(const std::optional<T>& a,const std::optional<T>& b) {
    static_assert(std::is_trivially_copyable_v<T>);
    return bool(a)==bool(b) && (!a || !std::memcmp(&*a,&*b,sizeof(T)));
}
inline bool SameStructure(const Node& a,const Node& b) {
    return Key(a.EntityId)==Key(b.EntityId) && Key(a.Parent)==Key(b.Parent) &&
        bool(a.Canvas)==bool(b.Canvas) && bool(a.Rect)==bool(b.Rect) &&
        (a.Canvas?a.Canvas->SortOrder==b.Canvas->SortOrder:a.Rect->Order==b.Rect->Order) &&
        bool(a.Text)==bool(b.Text) && bool(a.Style)==bool(b.Style) && bool(a.Progress)==bool(b.Progress) &&
        bool(a.Toggle)==bool(b.Toggle) && bool(a.Slider)==bool(b.Slider) && bool(a.Scroll)==bool(b.Scroll) &&
        bool(a.Input)==bool(b.Input) && (!a.Input || a.Input->Password==b.Input->Password) &&
        bool(a.Button)==bool(b.Button) && (!a.Button || (!std::memcmp(a.Button->Normal,b.Button->Normal,sizeof(a.Button->Normal)) &&
            !std::memcmp(a.Button->Hover,b.Button->Hover,sizeof(a.Button->Hover)) &&
            !std::memcmp(a.Button->Pressed,b.Button->Pressed,sizeof(a.Button->Pressed)))) &&
        Same(a.Image,b.Image);
}
inline bool SameLayout(const Node& a,const Node& b) {
    return Same(a.Canvas,b.Canvas) && Same(a.Rect,b.Rect) && Same(a.Layout,b.Layout) && Same(a.Slot,b.Slot) &&
        (!a.Style || (a.Style->BorderWidth==b.Style->BorderWidth && a.Style->Padding==b.Style->Padding));
}
inline bool SameStyle(const Node& a,const Node& b) {
    return a.Scale==b.Scale && a.Bounds==b.Bounds && a.Active==b.Active && Same(a.Style,b.Style) &&
        Same(a.Scroll,b.Scroll) && (!a.Text || (a.Text->FontSize==b.Text->FontSize && a.Text->Alignment==b.Text->Alignment &&
        a.Text->Alpha==b.Text->Alpha && !std::strcmp(a.Text->FontFamily,b.Text->FontFamily) &&
        !std::memcmp(a.Text->Color,b.Text->Color,sizeof(a.Text->Color))));
}
inline void Properties(const Node& n,const Node* before,auto&& set) {
    const auto px=[](float v){return Number(v)+"px";};
    const auto& b=n.Bounds;
    if(!before || b.X!=before->Bounds.X || n.ParentPadding!=before->ParentPadding)set("left",px(b.X+n.ParentPadding));
    if(!before || b.Y!=before->Bounds.Y || n.ParentPadding!=before->ParentPadding)set("top",px(b.Y+n.ParentPadding));
    if(!before || b.Width!=before->Bounds.Width)set("width",px(b.Width));
    if(!before || b.Height!=before->Bounds.Height)set("height",px(b.Height));
    if(!before || n.Active!=before->Active)set("display",n.Active?"block":"none");
    const bool scaled=!before || before->Scale!=n.Scale;
    if(n.Style && (scaled || !Same(n.Style,before->Style))) {
        const auto& s=*n.Style;
        if(!n.Button)set("background-color",Rgba(s.Background,s.BackgroundAlpha));
        set("border-color",Rgba(s.Border,s.BorderAlpha));
        set("border-width",px(s.BorderWidth*n.Scale));set("border-radius",px(s.CornerRadius*n.Scale));
        set("padding",px(s.Padding*n.Scale));set("opacity",Number(s.Opacity));
    }
    if(n.Scroll && (!before || !Same(n.Scroll,before->Scroll))) {
        set("overflow-x",n.Scroll->Horizontal?"auto":"hidden");set("overflow-y",n.Scroll->Vertical?"auto":"hidden");
    }
    if(n.Text && (scaled || !Same(n.Text,before->Text))) {
        const auto& t=*n.Text;constexpr const char* align[]{"left","center","right"};
        set("font-family",t.FontFamily);set("font-size",px(t.FontSize*n.Scale));
        set("color",Rgba(t.Color,t.Alpha));set("text-align",align[t.Alignment]);
    }
}

// Mount only in the copied UI tree. Reject ambiguous routes instead of
// choosing a destination according to the order of ECS pages.
inline void ResolveSlots(Scene& scene) {
    scene.SlotIssues.clear();
    std::map<std::string_view,Entity> outlets;
    for(auto& n:scene.Nodes)if(n.Prefab && n.Prefab->Outlet[0] && (n.Rect || n.Canvas)) {
        auto [it,ok]=outlets.emplace(n.Prefab->Outlet,n.EntityId);
        if(!ok)it->second={};
    }
    bool mounted=false;
    for(const auto& n:scene.Nodes)if(n.Prefab && !n.Prefab->Mount[0] && !n.Canvas && n.Rect && !n.Parent.Slot) {
        scene.SlotIssues[Key(n.EntityId)]="请选择挂载插槽";
        mounted=true;
    }
    for(auto& n:scene.Nodes)if(n.Prefab && n.Prefab->Mount[0]) {
        mounted=true;
        auto target=outlets.find(n.Prefab->Mount);
        if(n.Canvas || !n.Rect) {
            scene.SlotIssues[Key(n.EntityId)]="挂载项需要 UI Rect，不能是 Canvas";
            continue;
        }
        if(target==outlets.end() || !target->second.Slot)
            scene.SlotIssues[Key(n.EntityId)]=target==outlets.end()?"未找到目标插槽":"目标插槽重名";
        else n.Parent=target->second;
    }
    if(!mounted)return;
    // A missing host can be temporary during editing or scene unload.
    // Isolate that branch while other canvases continue rendering.
    for(const auto& n:scene.Nodes)if(n.Prefab && n.Prefab->Mount[0] && !n.Canvas) {
        auto* cursor=&n;
        for(unsigned depth=0;!cursor->Canvas;++depth) {
            const auto it=scene.Index.find(Key(cursor->Parent));
            if(it==scene.Index.end() || depth==MaxTreeDepth) {
                scene.SlotIssues.try_emplace(Key(n.EntityId),"插槽未连接到 Canvas，或存在循环");
                break;
            }
            cursor=&scene.Nodes[it->second];
        }
    }
    if(scene.SlotIssues.empty())return;
    for(auto& n:scene.Nodes) {
        const Node* cursor=&n;
        for(unsigned d=0;d<=MaxTreeDepth && !cursor->Canvas;++d) {
            if(scene.SlotIssues.contains(Key(cursor->EntityId))) {n.Detached=true;break;}
            auto it=scene.Index.find(Key(cursor->Parent));
            if(it==scene.Index.end())break;
            cursor=&scene.Nodes[it->second];
        }
    }
    if(std::erase_if(scene.Nodes,[](auto& n){return n.Detached;})) {
        scene.Index.clear();
        for(std::size_t i=0;i<scene.Nodes.size();++i)scene.Index.emplace(Key(scene.Nodes[i].EntityId),i);
    }
}

inline const Node* ThemeOwner(const Scene& scene,const Node& n) {
    auto* cursor=&n;
    for(unsigned d=0;d<=MaxTreeDepth;++d) {
        if(cursor->Theme)return cursor;
        if(cursor->Canvas)break;
        auto it=scene.Index.find(Key(cursor->Parent));
        if(it==scene.Index.end())break;
        cursor=&scene.Nodes[it->second];
    }
    return nullptr;
}
inline void ApplyThemes(Scene& scene) {
    for(auto& n:scene.Nodes) {
        if(!n.Text && !n.Button && !n.Progress && !n.Style)continue;
        const auto* owner=ThemeOwner(scene,n);
        if(!owner)continue;
        const auto& theme=*owner->Theme;
        const auto local=n.Overrides.value_or(c::UiThemeOverride{});
        if(n.Text) {
            if(!local.LocalFont) {
                std::strcpy(n.Text->FontFamily,theme.FontFamily);
                n.Text->FontSize=std::clamp(n.Text->FontSize*theme.FontScale,1.f,512.f);
            }
            if(!local.LocalColor)std::copy_n(local.Secondary?theme.Secondary:theme.Text,3,n.Text->Color);
        }
        if(n.Style && local.UsePanel)std::copy_n(theme.Panel,3,n.Style->Background);
        if(n.Button && !local.LocalButton) {
            std::copy_n(theme.Button,3,n.Button->Normal);
            std::copy_n(theme.Hover,3,n.Button->Hover);
            std::copy_n(theme.Pressed,3,n.Button->Pressed);
        }
        if(n.Progress && !local.LocalProgress)std::copy_n(theme.Progress,3,n.Progress->Fill);
    }
}

template<bool VerifyCatalog> inline void Read(Scene& scene,const ecs::EcsControlApi& api,const void* world,std::uint32_t width,std::uint32_t height,float dp=1) {
    if(!width || !height || width>8192 || height>8192 || !std::isfinite(dp) || dp<.25f || dp>8)
        throw std::runtime_error("Invalid UI viewport");
    if(!world || !api.Read.ComponentContract || !api.Read.VisitPage || !api.Read.Parent)
        throw std::runtime_error("UI ECS read API unavailable");
    auto& index=scene.Index;
    for(auto& n:scene.Nodes) {
        n.Canvas.reset();n.Rect.reset();n.Style.reset();n.Text.reset();n.Image.reset();
        n.Button.reset();n.Progress.reset();n.Input.reset();n.Scroll.reset();n.Toggle.reset();
        n.Slider.reset();n.Layout.reset();n.Slot.reset();n.Binding.reset();
        n.Theme.reset();n.Overrides.reset();n.Prefab.reset();n.Detached=false;
    }
    const auto collect=[&]<class T>(std::optional<T> Node::*member) {
        using D=c::UiDefinition<T>;
        if constexpr(VerifyCatalog) {
            TyeEcsComponentContractV1 actual{};
            if(api.Read.ComponentContract(world,D::Type,&actual)!=TYE_ECS_OK_V1 || !ecs::data::SameContract(actual,D::Contract))
                throw std::runtime_error("UI component catalog/layout mismatch");
        }
        struct Visitor {
            Scene& Output;decltype(index)& Index;std::optional<T> Node::*Member;bool Failed=false;
            static std::uint32_t Visit(void* raw,const Entity* entities,const void* data,std::uint32_t count,std::uint32_t stride) noexcept {
                auto& s=*static_cast<Visitor*>(raw);
                if(!entities || !data || stride!=sizeof(T)){s.Failed=true;return 0;}
                try {
                    for(std::uint32_t i=0;i<count;++i) {
                        T value;std::memcpy(&value,static_cast<const std::byte*>(data)+std::size_t(i)*stride,sizeof(T));
                        if(!c::Valid(value))throw std::runtime_error("Invalid UI component value");
                        auto found=s.Index.find(Key(entities[i]));
                        if(found==s.Index.end()) {
                            if(s.Output.Nodes.size()==2*MaxElements)throw std::runtime_error("UI element capacity reached");
                            found=s.Index.emplace(Key(entities[i]),s.Output.Nodes.size()).first;
                            Node node;node.EntityId=entities[i];node.Id=ElementId(entities[i]);s.Output.Nodes.push_back(std::move(node));
                        }
                        s.Output.Nodes[found->second].*s.Member=value;
                    }
                } catch(...) {s.Failed=true;return 0;}
                return 1;
            }
        } visitor{scene,index,member};
        if(api.Read.VisitPage(world,D::Type,1,&Visitor::Visit,&visitor)!=TYE_ECS_OK_V1 || visitor.Failed)
            throw std::runtime_error("Cannot capture UI component pool");
    };
    collect(&Node::Canvas);collect(&Node::Rect);collect(&Node::Style);collect(&Node::Text);collect(&Node::Image);
    collect(&Node::Button);collect(&Node::Progress);collect(&Node::Input);collect(&Node::Scroll);collect(&Node::Toggle);collect(&Node::Slider);
    collect(&Node::Layout);collect(&Node::Slot);collect(&Node::Binding);
    collect(&Node::Theme);collect(&Node::Overrides);collect(&Node::Prefab);
    if(std::erase_if(scene.Nodes,[](const Node& n){
        return !n.Canvas && !n.Rect && !n.Style && !n.Text && !n.Image && !n.Button && !n.Progress &&
            !n.Input && !n.Scroll && !n.Toggle && !n.Slider && !n.Layout && !n.Slot && !n.Binding && !n.Theme && !n.Overrides && !n.Prefab;
    })) {
        index.clear();
        for(std::size_t i=0;i<scene.Nodes.size();++i)index.emplace(Key(scene.Nodes[i].EntityId),i);
    }
    if(scene.Nodes.size()>MaxElements)throw std::runtime_error("UI element capacity reached");
    for(auto& n:scene.Nodes)
        if(api.Read.Parent(world,n.EntityId,&n.Parent)!=TYE_ECS_OK_V1)throw std::runtime_error("UI entity parent stale");
    ResolveSlots(scene);
    ApplyThemes(scene);
}
inline void Link(Scene& scene) {
    auto& roots=scene.Roots;roots.clear();scene.Elements.clear();
    const auto& index=scene.Index;
    for(auto& n:scene.Nodes)n.Children.clear();
    for(std::size_t i=0;i<scene.Nodes.size();++i) {
        auto& n=scene.Nodes[i];
        scene.Elements.emplace(n.Id,i);
        if(n.Canvas) {
            if(index.contains(Key(n.Parent)))throw std::runtime_error("Nested UI canvases are not supported");
            roots.push_back(i);
        } else {
            if(!n.Rect)throw std::runtime_error("UI element requires a Rect Transform");
            const auto parent=index.find(Key(n.Parent));
            if(parent==index.end())throw std::runtime_error("UI element requires a Canvas/Rect parent");
            scene.Nodes[parent->second].Children.push_back(i);
        }
        const auto widgets=bool(n.Button)+bool(n.Progress)+bool(n.Input)+bool(n.Scroll)+bool(n.Toggle)+bool(n.Slider);
        if(widgets>1 || (n.Canvas && (widgets || n.Text || n.Image)))
            throw std::runtime_error("Incompatible/incomplete UI components on one entity");
        if((n.Input || n.Toggle || n.Slider) && n.Image)throw std::runtime_error("Form control image requires a child entity");
    }
    const auto order=[&](std::size_t a,std::size_t b) {
        const auto& x=scene.Nodes[a];const auto& y=scene.Nodes[b];
        const int ox=x.Canvas?x.Canvas->SortOrder:x.Rect->Order,oy=y.Canvas?y.Canvas->SortOrder:y.Rect->Order;
        return ox!=oy?ox<oy:Key(x.EntityId)<Key(y.EntityId);
    };
    std::sort(roots.begin(),roots.end(),order);for(auto& n:scene.Nodes)std::sort(n.Children.begin(),n.Children.end(),order);
}
inline void Emit(Scene& scene) {
    scene.Css="body{margin:0;width:100%;height:100%;font-family:tye-ui;font-size:20px;color:#fff;pointer-events:none;}"
        ".canvas,.element{position:absolute;box-sizing:border-box;} .visual{pointer-events:none;}"
        "input{background-color:#253044;border-width:1px;border-color:#62718c;}"
        "input:disabled,button:disabled{opacity:0.45;}"
        "input[type=checkbox]{background-color:#263247;border-width:2px;border-color:#64758e;}"
        "input[type=checkbox]:checked{background-color:#328863;border-color:#b5f5da;}"
        "slidertrack{height:100%;width:100%;background-color:#253044;}"
        "sliderprogress{height:100%;background-color:#4894ee;}sliderbar{width:12px;height:100%;background-color:#e5edff;}"
        "sliderarrowdec,sliderarrowinc{width:0;height:0;}"
        "scrollbarvertical{width:12px;}scrollbarhorizontal{height:12px;}"
        "scrollbarvertical sliderbar{width:12px;min-height:16px;}"
        "scrollbarhorizontal sliderbar{height:12px;min-width:16px;}";
    scene.Markup="<rml><head><style></style></head><body>";
    const auto emit=[&](auto&& self,std::size_t i)->void {
        const auto& n=scene.Nodes[i];
        const auto& id=n.Id;
        std::string tag=n.Button?"button":(n.Input || n.Toggle || n.Slider)?"input":"div";
        std::string css="#"+id+"{";
        Properties(n,nullptr,[&](const char* key,const std::string& value){css+=key;css+=":"+value+";";});
        css+="pointer-events:"+std::string(n.Button || n.Input || n.Scroll || n.Toggle || n.Slider?"auto":"none")+";";
        if(n.Button)css+="background-color:"+Rgba(n.Button->Normal)+";";
        css+="}";
        if(n.Button)css+="#"+id+":hover{background-color:"+Rgba(n.Button->Hover)+";}#"+id+":active{background-color:"+Rgba(n.Button->Pressed)+";}";
        scene.Css+=css;
        scene.Markup+="<"+tag+" id='"+id+"' class='"+(n.Canvas?"canvas":"element")+"'";
        if(n.Input)scene.Markup+=" type='"+std::string(n.Input->Password?"password":"text")+"'";
        if(n.Toggle)scene.Markup+=" type='checkbox'";
        if(n.Slider)scene.Markup+=" type='range'";
        scene.Markup+=">";
        if(n.Image && n.Image->Source[0])scene.Markup+="<img class='visual' style='width:100%;height:100%;opacity:"+Number(n.Image->Opacity)+";' src='"+Escape(n.Image->Source)+"'/>";
        if(n.Text && !n.Input && !n.Toggle && !n.Slider)scene.Markup+="<span id='"+id+"_text' class='visual'></span>";
        if(n.Progress)scene.Markup+="<div id='"+id+"_fill' class='visual' style='display:block;height:100%;background-color:"+Rgba(n.Progress->Fill)+";'></div>";
        for(auto child:n.Children)self(self,child);
        scene.Markup+="</"+tag+">";
        if(scene.Markup.size()+scene.Css.size()>768*1024)throw std::runtime_error("UI document size limit reached");
    };
    for(auto root:scene.Roots)emit(emit,root);
    // A shared file path would allow the global RCSS cache to reuse another world's layout.
    scene.Markup.insert(scene.Markup.find("</style>"),scene.Css);
    scene.Markup+="</body></rml>";
}
} // namespace detail
inline Scene Capture(const ecs::EcsControlApi& api,const void* world,std::uint32_t width,std::uint32_t height,float dp=1) {
    Scene scene;
    detail::Read<true>(scene,api,world,width,height,dp);
    detail::Link(scene);detail::Arrange(scene,width,height,dp);detail::Emit(scene);
    return scene;
}
// Inspector uses the same layout pass at the owning canvas design size.
struct BindingPreview {
    std::string Source;
    bool Inherited=false;
    std::array<bool,7> Available{};
    static BindingPreview Read(const ecs::EcsControlApi& api,const void* world,Entity target) {
        Scene scene;
        detail::Read<true>(scene,api,world,1,1,1);
        return FromScene(scene,target);
    }
    static BindingPreview FromScene(const Scene& scene,Entity target) {
        const auto& n=scene.Nodes.at(scene.Index.at(Key(target)));
        const bool interactive=n.Button || n.Input || n.Toggle || n.Slider;
        return {std::string(SourceOf(scene,n)),n.Binding && !n.Binding->Source[0],
            {true,n.Text && !n.Input && !n.Toggle && !n.Slider,bool(n.Canvas || n.Rect),
             bool(n.Progress),bool(n.Progress),interactive,interactive}};
    }
};
enum class BindingKind { Source,Text,Flag,Fraction,Color,Event };
struct BindingOption {
    std::string_view Source,Key;
    BindingKind Kind;
};

struct LayoutPreview {
    c::RectTransform Rect{};
    Box Area{},Bounds{};
    unsigned Mode=0;
    struct Sibling {Box Bounds;int Order;};
    std::vector<Sibling> Peers;
    static LayoutPreview Read(const ecs::EcsControlApi& api,const void* world,Entity target) {
        Scene s;detail::Read<true>(s,api,world,1,1,1);
        return FromScene(s,target);
    }
    static LayoutPreview FromScene(Scene& s,Entity target) {
        detail::Link(s);
        const auto& n=s.Nodes.at(s.Index.at(Key(target)));
        const auto& parent=s.Nodes.at(s.Index.at(Key(n.Parent)));
        // Independent canvas roots have independent reference resolutions.
        for(auto i:s.Roots) {
            auto& root=*s.Nodes[i].Canvas;
            root.ScaleMode=0;
        }
        const Node* root=&parent;
        for(unsigned i=0;!root->Canvas && i<MaxTreeDepth;++i)root=&s.Nodes.at(s.Index.at(Key(root->Parent)));
        if(!root->Canvas || !n.Rect)throw std::runtime_error("Missing canvas");
        detail::Arrange(s,root->Canvas->ReferenceWidth,root->Canvas->ReferenceHeight,1);
        LayoutPreview out{*n.Rect,parent.Content,n.Bounds,parent.Layout?parent.Layout->Mode:0};
        for(auto i:parent.Children) {
            const auto& child=s.Nodes[i];
            if(&child!=&n && child.Rect->Visible)out.Peers.push_back({child.Bounds,child.Rect->Order});
        }
        return out;
    }
    std::string Encode(std::size_t capacity) const {
        auto box=[](Box b){return " "+Number(b.X)+" "+Number(b.Y)+" "+Number(b.Width)+" "+Number(b.Height);};
        auto value=Number(Area.Width)+" "+Number(Area.Height)+box(Bounds)+
            (Mode?" -1 -1 -1 -1":" "+Number(Rect.AnchorMinX)+" "+Number(Rect.AnchorMinY)+" "+Number(Rect.AnchorMaxX)+" "+Number(Rect.AnchorMaxY));
        for(auto& peer:Peers) {
            auto extra=box(peer.Bounds);
            if(value.size()+extra.size()>capacity)break;
            value+=extra;
        }
        return value;
    }
    std::optional<int> DropOrder(float dx,float dy) const {
        if(Peers.empty())return {};
        const float x=Bounds.X+Bounds.Width/2+dx,y=Bounds.Y+Bounds.Height/2+dy;
        auto distance=[&](const Sibling& a) {
            const auto& b=a.Bounds;
            return std::hypot(modeX(x-b.X-b.Width/2),modeY(y-b.Y-b.Height/2));
        };
        auto closest=std::min_element(Peers.begin(),Peers.end(),[&](auto& a,auto& b){return distance(a)<distance(b);});
        if(Mode!=4 && distance(*closest)>=std::hypot(modeX(dx),modeY(dy)))return {};
        const bool after=Mode==1?dx>0:Mode==3 && std::abs(dx)>std::abs(dy)?dx>0:dy>0;
        const auto order=static_cast<std::int64_t>(closest->Order)+(after?1:-1);
        if(order<INT32_MIN || order>INT32_MAX)return {};
        return static_cast<int>(order);
    }
private:
    float modeX(float x)const{return Mode==2?0:x;}
    float modeY(float y)const{return Mode==1?0:y;}
};
} // namespace tye::ui::ecs_ui
