#pragma once
#include <Editor/include/Support/tye/editor/EditorPanel.hpp>
#include <Render/include/Interface/tye/render/RenderScene.hpp>
#include <Render/include/Support/tye/render/ShaderSchema.hpp>
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <limits>
#include <set>
#include <string>

namespace workspace_renderer {
using namespace tye;

// One project-owned current target. Asset identity comes from the source
// producer/Render owner; the current Source is only a checked preview source.
struct MaterialInspector final {
    static constexpr std::uint64_t WindowId=2;
    render::MaterialAssetInspectionRequest Request{};
    render::MaterialAssetInspection Data{};
    render::Status Status=render::Status::NotFound;
    bool Selected=false;
    std::uint64_t Key=0;
    void UpdateKey(){
        auto hash=1469598103934665603ull;hash^=Request.ResourceNamespace;hash*=1099511628211ull;
        for(unsigned char c:std::string_view(Request.Asset.Source)){hash^=c;hash*=1099511628211ull;}
        Key=hash;
    }
    static std::string_view Display(std::string_view text){
        if(text.size()<=editor::MaxTextBytes)return text;
        std::size_t end=editor::MaxTextBytes;
        while(end && (static_cast<unsigned char>(text[end])&0xc0)==0x80)--end;
        return text.substr(0,end);
    }
    bool SelectProjectFile(const editor::ButtonEvent& event){
        if(event.Kind!=editor::ButtonEvent::Action::SelectProjectFile)return false;
        Selected=false;
        std::string_view path(event.Text,event.TextSize);
        if(path.starts_with("Source/Assets/"))path.remove_prefix(14);
        else if(path.starts_with("Assets/"))path.remove_prefix(7);
        else return false;
        const auto dot=path.rfind('.');if(dot==path.npos)return false;
        std::string extension(path.substr(dot));for(char& c:extension)if(c>='A'&&c<='Z')c+='a'-'A';
        if(extension!=".material" && extension!=".mat")return false;
        const std::string address=std::string(path)+"#Material";
        render::AssetReference asset{};
        if(address.size()>=sizeof(asset.Source))return false;
        std::memcpy(asset.Source,address.data(),address.size());
        return Select(0,asset);
    }
    bool Select(std::uint64_t space,const render::AssetReference& asset){
        if(!render::ValidReference(asset,true))return false;
        Request={};Request.ResourceNamespace=space;Request.Asset=asset;Selected=true;
        UpdateKey();Data={};Status=render::Status::NotFound;
        return true;
    }
    void Capture(const render::RenderControlApi* api,const void* instance){
        if(!Selected)return;
        Data={};Status=api&&api->InspectMaterialAsset?api->InspectMaterialAsset(instance,&Request,&Data):render::Status::NotFound;
        if(Status==render::Status::Ok){Request.ResourceNamespace=Data.ResourceNamespace;UpdateKey();}
    }
    std::uint64_t Id(std::uint64_t id)const{return 0x6000000000000000ull|((Key^(id*0x9e3779b97f4a7c15ull))&0x0fffffffffffffffull);}
    static std::string Float(float value){char text[48];std::snprintf(text,sizeof(text),"%.6g",value);return text;}
    bool OnEvent(const editor::ButtonEvent& event){
        if(!Selected || event.WindowId!=WindowId || event.Kind!=editor::ButtonEvent::Action::Activate || event.WidgetId!=Id(0))return false;
        Selected=false;return true;
    }
    void Build(editor::EditorWindowFrame& frame)const{
        editor::EditorPanel ui(frame);
        ui.Button(Id(0),"返回实体");
        if(!Selected){ui.Label(1,"从 Renderer 材质槽或项目目录选择一个材质");return;}
        if(Status!=render::Status::Ok){
            ui.Label(Id(1),Display(Request.Asset.Source));
            ui.Label(Id(2),Status==render::Status::Busy?"材质查询暂不可用":Status==render::Status::Invalid?"材质身份存在歧义或已失效":"材质尚未加载或已退休");return;
        }
        const auto& material=Data.Material;const auto& binding=material.Binding;
        const auto& h=Data.Source;
        editor::EditorWidget header{Id(1),editor::ResourceReference,*material.Asset.Name?material.Asset.Name:"材质",false,Display(Request.Asset.Source)};
        header.Visual=editor::WidgetVisual::ResourceMain;
        header.AssetPreview={h.Value,h.CodeGeneration,{h.ModuleIndex,h.ModuleGeneration},{h.WorldIndex,h.WorldGeneration},2,material.Index};frame.Add(header);
        const auto value=[&](std::uint64_t id,std::string_view label,std::string text,editor::WidgetVisual visual=editor::WidgetVisual::Default,std::uint32_t depth=0,
                             editor::WidgetRowPresentation row={},std::string_view help={}){
            ui.Property(Id(id),label,text.empty()?"未提供":Display(text),
                {.Enabled=false,.Depth=depth,.Visual=visual,.Row=row,.Help=Display(help)});
        };
        const auto group=[&](std::uint64_t id,std::string_view label){ui.Section(Id(id),label);};
        render::ShaderDeclaration declaration{};
        const bool known=render::TryDescribeShader({binding.Shader,binding.ShaderInterface},declaration);
        value(2,"Shader",*material.Asset.Shader.Source?material.Asset.Shader.Source:known?binding.Shader==render::BuiltinShader::Unlit?"Unlit":"StandardPbr":"声明未提供");
        value(3,"Alpha",binding.Alpha==render::AlphaMode::Clip?"Clip":"Opaque",editor::WidgetVisual::Select);
        value(4,"双面",binding.DoubleSided?"1":"0",editor::WidgetVisual::Boolean);
        if(!known){frame.Add({Id(5),editor::Text,"Shader 声明尚未提供"});}
        else{
            group(10,"表面输入");std::set<TypeId> used;
            const auto parameter=[&](const render::ShaderParameter& p,const render::ShaderTexture* texture=nullptr,bool child=false){
                if(!render::ParameterVisible(p,binding.Alpha))return;
                const auto* bytes=reinterpret_cast<const std::byte*>(&binding.Parameters);std::string text;
                editor::WidgetVisual visual=editor::WidgetVisual::Number;
                if(p.Kind==render::ParameterKind::Channel){
                    if(p.Offset+sizeof(std::uint32_t)>sizeof(binding.Parameters))return;
                    std::uint32_t channel=0;std::memcpy(&channel,bytes+p.Offset,sizeof(channel));
                    text=channel<4?std::array<const char*,4>{"R","G","B","A"}[channel]:"无效";visual=editor::WidgetVisual::Select;
                }else{
                    const unsigned count=p.Kind==render::ParameterKind::Float4?4:p.Kind==render::ParameterKind::Float3?3:p.Kind==render::ParameterKind::Float2?2:1;
                    if(p.Offset+count*sizeof(float)>sizeof(binding.Parameters))return;
                    float numbers[4]{};std::memcpy(numbers,bytes+p.Offset,count*sizeof(float));
                    for(unsigned i=0;i<count;++i){if(i)text+=", ";text+=Float(numbers[i]);}
                    visual=p.Presentation==render::ParameterPresentation::LinearRgba?editor::WidgetVisual::LinearRgbaBar:
                        p.Presentation==render::ParameterPresentation::LinearHdrRgb?editor::WidgetVisual::LinearRgbBar:
                        count==4?editor::WidgetVisual::Float4:count==3?editor::WidgetVisual::Float3:count==2?editor::WidgetVisual::Float2:editor::WidgetVisual::Number;
                }
                editor::WidgetRowPresentation row{editor::LeadingSlot::Spacer};std::string help;
                if(texture){const auto slot=static_cast<std::uint32_t>(texture->Slot);const auto& image=material.Images[slot];
                    row.Slot=image.Bound?editor::LeadingSlot::Bound:editor::LeadingSlot::Unbound;
                    help=image.Bound?std::to_string(image.Width)+" × "+std::to_string(image.Height)+(image.Format==render::ImageFormat::Rgba8Srgb?" · RGBA8 sRGB":" · RGBA8 Linear")+" · 版本 "+std::to_string(image.Version):"未绑定";
                    help+=" · ";help+=*material.Asset.Textures[slot].Source?material.Asset.Textures[slot].Source:"资源地址未提供";
                }
                if(p.HasRange&&p.Kind==render::ParameterKind::Float){row.HasRange=true;row.Minimum=p.Minimum;row.Maximum=p.Maximum;}
                const std::string_view label=texture?texture->Name:p.Id==MakeTypeId("UvScale")?"Tiling":p.Id==MakeTypeId("UvOffset")?"Offset":p.Name;
                value(p.Id,label,text,visual,child?1:0,row,help);
            };
            // This explicit stable-ID map belongs to the known builtin
            // interface. Other declarations are listed independently.
            struct Association{TypeId Texture,Parameter,Child;};
            const std::array rows{
                Association{MakeTypeId("Texture.BaseColor"),MakeTypeId("BaseColor"),0},
                Association{MakeTypeId("Texture.Normal"),MakeTypeId("NormalScale"),0},
                Association{MakeTypeId("Texture.Metallic"),MakeTypeId("Metallic"),MakeTypeId("MetallicChannel")},
                Association{MakeTypeId("Texture.Roughness"),MakeTypeId("Roughness"),MakeTypeId("RoughnessChannel")},
                Association{MakeTypeId("Texture.Occlusion"),MakeTypeId("Occlusion"),MakeTypeId("OcclusionChannel")},
                Association{MakeTypeId("Texture.Emissive"),MakeTypeId("Emissive"),0}};
            for(const auto& texture:declaration.Textures){
                if(static_cast<unsigned>(texture.Slot)>=render::TextureSlotCount)continue;
                const auto association=std::find_if(rows.begin(),rows.end(),[&](const auto& r){return declaration.Interface==render::StandardShaderInterface&&r.Texture==texture.Id;});
                const auto p=association==rows.end()?declaration.Parameters.end():std::find_if(declaration.Parameters.begin(),declaration.Parameters.end(),[&](const auto& item){return item.Id==association->Parameter;});
                if(p!=declaration.Parameters.end()){parameter(*p,&texture);used.insert(p->Id);}
                else{const auto& image=material.Images[static_cast<unsigned>(texture.Slot)];value(texture.Id,texture.Name,image.Bound?"已绑定":"未绑定",editor::WidgetVisual::Default,0,{image.Bound?editor::LeadingSlot::Bound:editor::LeadingSlot::Unbound});}
                if(association!=rows.end()&&association->Child)for(const auto& child:declaration.Parameters)if(child.Id==association->Child){parameter(child,nullptr,true);used.insert(child.Id);}
            }
            for(const auto& p:declaration.Parameters)if(!used.contains(p.Id)&&p.Id!=MakeTypeId("UvScale")&&p.Id!=MakeTypeId("UvOffset"))parameter(p);
            group(11,"UV");for(const auto& p:declaration.Parameters)if(p.Id==MakeTypeId("UvScale")||p.Id==MakeTypeId("UvOffset"))parameter(p);
        }
        frame.Add({Id(20),editor::FooterBar,"共享材质资产 · 只读"});
    }
};
}
