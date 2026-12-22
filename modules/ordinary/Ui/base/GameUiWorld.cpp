#include "GameUiWorld.hpp"
#include "DefaultUiFont.hpp"
#include <ModuleSdk/include/Support/tye/common/CheckedIdentity.hpp>
#include <RmlUi/Core.h>
#include <RmlUi/Core/Elements/ElementFormControl.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

namespace tye::ui {
namespace {
using Result = GameUiResult;
constexpr std::size_t MaxAssetBytes = 32 * 1024 * 1024;
constexpr std::uint32_t MaxActions = 128;
std::atomic<std::uint64_t> NextInstance{1};

bool Bytes(UiBytes b, std::uint32_t limit, bool empty = false) {
    return b.Size <= limit && (b.Size ? b.Data != nullptr : empty);
}
bool Text(UiBytes b, std::uint32_t limit, bool empty = false) {
    if (!Bytes(b, limit, empty)) return false;
    // Reject NUL, invalid UTF-8, surrogates and overlong encodings before RmlUi.
    for (std::uint32_t i = 0; i < b.Size;) {
        auto c = static_cast<unsigned char>(b.Data[i++]);
        if (c == 0) return false;
        if (c < 128) continue;
        unsigned n = 0, value = 0, minimum = 0;
        if (c >= 0xc2 && c <= 0xdf) { n=1; value=c&31; minimum=0x80; }
        else if (c >= 0xe0 && c <= 0xef) { n=2; value=c&15; minimum=0x800; }
        else if (c >= 0xf0 && c <= 0xf4) { n=3; value=c&7; minimum=0x10000; }
        else return false;
        if (n > b.Size-i) return false;
        while (n--) {
            c=static_cast<unsigned char>(b.Data[i++]);
            if ((c&0xc0)!=0x80) return false;
            value=(value<<6)|(c&63);
        }
        if (value<minimum || value>0x10ffff || (value>=0xd800 && value<=0xdfff)) return false;
    }
    return true;
}
std::string String(UiBytes b) { return b.Size ? std::string(b.Data, b.Size) : std::string(); }
bool Path(const std::string& s) {
    if (s.empty() || s.size()>255 || s.front()=='/' || s.back()=='/' ||
        s.find_first_of("\\:\0",0,3)!=std::string::npos) return false;
    std::size_t begin=0;
    while (begin<s.size()) {
        auto end=s.find('/',begin); if(end==std::string::npos)end=s.size();
        const auto part=s.substr(begin,end-begin);
        if(part.empty() || part=="." || part=="..")return false;
        begin=end+1;
    }
    return true;
}
bool Viewport(std::uint32_t w, std::uint32_t h, float ratio) {
    return w && h && w<=8192 && h<=8192 && std::isfinite(ratio) && ratio>=.25f && ratio<=8;
}
struct Image {
    std::uint32_t Width,Height;
    std::unique_ptr<std::uint8_t[]> Pixels;
    std::size_t ByteCount() const noexcept { return std::size_t(Width)*Height*4; }
    Image(std::uint32_t width,std::uint32_t height,const std::uint8_t* source)
        :Width(width),Height(height),Pixels(std::make_unique_for_overwrite<std::uint8_t[]>(ByteCount())) {
        std::memcpy(Pixels.get(),source,ByteCount());
    }
};
struct Assets {
    std::map<std::string,std::vector<std::uint8_t>> Files;
    std::map<std::string,Image> Images;
};
struct Packet {
    UiFrameInfo Info{};
    std::vector<render::UiVertex> Vertices;
    std::vector<std::uint32_t> Indices;
    std::vector<render::UiBatch> Batches;
    std::vector<render::UiTexture> Textures;
    std::vector<std::shared_ptr<const Image>> Images;
};
struct System final : Rml::SystemInterface {
    double Time=0; bool Error=false;
    double GetElapsedTime() override { return Time; }
    bool LogMessage(Rml::Log::Type type, const Rml::String&) override {
        if(type==Rml::Log::LT_ERROR || type==Rml::Log::LT_ASSERT)Error=true;
        return true;
    }
};
struct Files final : Rml::FileInterface {
    const Assets* Active=nullptr;
    struct Cursor { const std::vector<std::uint8_t>* Bytes; std::size_t Position=0; };
    Rml::FileHandle Open(const Rml::String& path) override {
        if(!Active || !Path(path))return 0;
        const auto found=Active->Files.find(path);
        if(found==Active->Files.end())return 0;
        return reinterpret_cast<Rml::FileHandle>(new Cursor{&found->second});
    }
    void Close(Rml::FileHandle h) override { delete reinterpret_cast<Cursor*>(h); }
    std::size_t Read(void* output, std::size_t size, Rml::FileHandle h) override {
        auto& c=*reinterpret_cast<Cursor*>(h);
        size=std::min(size,c.Bytes->size()-c.Position);
        if(size)std::memcpy(output,c.Bytes->data()+c.Position,size);
        c.Position+=size; return size;
    }
    bool Seek(Rml::FileHandle h, long offset, int origin) override {
        auto& c=*reinterpret_cast<Cursor*>(h);
        const std::int64_t base=origin==SEEK_SET?0:origin==SEEK_CUR?c.Position:origin==SEEK_END?c.Bytes->size():-1;
        if(base<0 || offset < -base || offset>static_cast<std::int64_t>(c.Bytes->size())-base)return false;
        c.Position=static_cast<std::size_t>(base+offset); return true;
    }
    std::size_t Tell(Rml::FileHandle h) override { return reinterpret_cast<Cursor*>(h)->Position; }
};
struct Renderer final : Rml::RenderInterface {
    struct Geometry { std::vector<Rml::Vertex> Vertices; std::vector<int> Indices; };
    struct Texture { std::shared_ptr<const Image> Data; };
    const Assets* Active=nullptr;
    Packet* Output=nullptr;
    // A null texture marks an RmlUi callback permanently failed. Use a
    // non-drawable handle until Render finishes and the cache can be released.
    Texture DeferredTexture{};
    bool TexturePressure=false;
    std::size_t TextureBytes=0, GeometryVertices=0, GeometryIndices=0;
    std::map<Rml::TextureHandle,Texture*> Textures;
    std::map<Rml::CompiledGeometryHandle,Geometry*> Geometries;
    std::map<Rml::TextureHandle,std::uint32_t> FrameTextures;
    Rml::Rectanglei Scissor{};
    bool Clipped=false;
    Rml::Matrix4f Transform=Rml::Matrix4f::Identity();
    Rml::CompiledGeometryHandle CompileGeometry(Rml::Span<const Rml::Vertex> vertices,
                                                Rml::Span<const int> indices) override {
        if(vertices.size()>render::MaxUiVertices-GeometryVertices ||
           indices.size()>render::MaxUiIndices-GeometryIndices)throw Result::Full;
        auto g=std::make_unique<Geometry>();
        g->Vertices.assign(vertices.begin(),vertices.end());g->Indices.assign(indices.begin(),indices.end());
        for(auto i:g->Indices)if(i<0 || static_cast<std::size_t>(i)>=vertices.size())throw Result::Invalid;
        const auto handle=reinterpret_cast<Rml::CompiledGeometryHandle>(g.get());
        Geometries.emplace(handle,g.get());GeometryVertices+=vertices.size();GeometryIndices+=indices.size();
        g.release();return handle;
    }
    void ReleaseGeometry(Rml::CompiledGeometryHandle handle) override {
        const auto it=Geometries.find(handle);if(it==Geometries.end())return;
        GeometryVertices-=it->second->Vertices.size();GeometryIndices-=it->second->Indices.size();
        delete it->second;Geometries.erase(it);
    }
    Rml::TextureHandle GenerateTexture(Rml::Span<const Rml::byte> pixels, Rml::Vector2i size) override {
        if(size.x<=0 || size.y<=0 || size.x>4096 || size.y>4096)throw Result::Full;
        const auto bytes=std::size_t(size.x)*size.y*4;
        if(pixels.size()!=bytes || bytes>render::MaxUiPixelBytes)throw Result::Full;
        if(bytes>render::MaxUiPixelBytes-TextureBytes || Textures.size()>=render::MaxUiTextures) {
            if(!Output)throw Result::Full;
            TexturePressure=true;
            return reinterpret_cast<Rml::TextureHandle>(&DeferredTexture);
        }
        auto image=std::make_shared<Image>(size.x,size.y,pixels.data());
        auto texture=std::make_unique<Texture>(Texture{std::move(image)});
        const auto handle=reinterpret_cast<Rml::TextureHandle>(texture.get());
        Textures.emplace(handle,texture.get());TextureBytes+=bytes;texture.release();return handle;
    }
    Rml::TextureHandle LoadTexture(Rml::Vector2i& size,const Rml::String& source) override {
        if(!Active)return 0;
        const auto found=Active->Images.find(source);if(found==Active->Images.end())return 0;
        const auto& image=found->second;size={static_cast<int>(image.Width),static_cast<int>(image.Height)};
        return GenerateTexture({image.Pixels.get(),image.ByteCount()},size);
    }
    void ReleaseTexture(Rml::TextureHandle handle) override {
        const auto it=Textures.find(handle);if(it==Textures.end())return;
        TextureBytes-=it->second->Data->ByteCount();delete it->second;Textures.erase(it);
    }
    void RenderGeometry(Rml::CompiledGeometryHandle handle, Rml::Vector2f translate, Rml::TextureHandle texture) override {
        if(!Output || TexturePressure)return;
        const auto& g=*Geometries.at(handle);auto& p=*Output;
        if(g.Vertices.size()>render::MaxUiVertices-p.Vertices.size() ||
           g.Indices.size()>render::MaxUiIndices-p.Indices.size() || p.Batches.size()>=render::MaxUiBatches)throw Result::Full;
        render::UiBatch batch{};batch.FirstIndex=static_cast<std::uint32_t>(p.Indices.size());
        batch.IndexCount=static_cast<std::uint32_t>(g.Indices.size());
        const int left=Clipped?std::clamp(Scissor.Left(),0,static_cast<int>(p.Info.Width)):0;
        const int top=Clipped?std::clamp(Scissor.Top(),0,static_cast<int>(p.Info.Height)):0;
        const int right=Clipped?std::clamp(Scissor.Right(),left,static_cast<int>(p.Info.Width)):p.Info.Width;
        const int bottom=Clipped?std::clamp(Scissor.Bottom(),top,static_cast<int>(p.Info.Height)):p.Info.Height;
        batch.ClipX=left;batch.ClipY=top;batch.ClipWidth=right-left;batch.ClipHeight=bottom-top;
        if(!batch.ClipWidth || !batch.ClipHeight || !batch.IndexCount)return;
        if(texture) {
            auto [it,inserted]=FrameTextures.try_emplace(texture,static_cast<std::uint32_t>(p.Textures.size()));
            if(inserted) {
                const auto& image=Textures.at(texture)->Data;
                if(p.Textures.size()>=render::MaxUiTextures ||
                   image->ByteCount()>render::MaxUiPixelBytes-p.Info.PixelBytes)throw Result::Full;
                p.Textures.push_back({image->Width,image->Height,p.Info.PixelBytes});
                p.Images.push_back(image);
                p.Info.PixelBytes+=static_cast<std::uint32_t>(image->ByteCount());
            }
            batch.Texture=it->second;
        }
        const auto base=static_cast<std::uint32_t>(p.Vertices.size());
        for(const auto& vertex:g.Vertices) {
            const auto v=Transform*Rml::Vector4f(vertex.position.x+translate.x,vertex.position.y+translate.y,0,1);
            if(!std::isfinite(v.x) || !std::isfinite(v.y) || std::abs(v.w-1)>0.0001f)throw Result::Unsupported;
            p.Vertices.push_back({v.x,v.y,vertex.tex_coord.x,vertex.tex_coord.y,
                vertex.colour.red,vertex.colour.green,vertex.colour.blue,vertex.colour.alpha});
        }
        for(auto index:g.Indices)p.Indices.push_back(base+index);
        p.Batches.push_back(batch);
    }
    void EnableScissorRegion(bool value) override { Clipped=value; }
    void SetScissorRegion(Rml::Rectanglei region) override { Scissor=region; }
    void SetTransform(const Rml::Matrix4f* value) override { Transform=value?*value:Rml::Matrix4f::Identity(); }
    void EnableClipMask(bool enabled) override { if(enabled)throw Result::Unsupported; }
    Rml::LayerHandle PushLayer() override { throw Result::Unsupported; }
    Rml::CompiledShaderHandle CompileShader(const Rml::String&,const Rml::Dictionary&) override { throw Result::Unsupported; }
};
struct Runtime {
    struct Font { std::vector<std::uint8_t> Bytes;bool Loaded=false; };
    std::mutex Gate;
    System Platform;
    Files FileSystem;
    Renderer Draw;
    std::map<std::string,Font> Fonts;
    std::size_t FontBytes=0;
    std::uint32_t Users=0;
    static Runtime& Get() { static Runtime r;return r; }
};
struct ActiveAssets {
    Runtime& R;
    ActiveAssets(Runtime& r,const Assets& a,double time):R(r) {
        r.Platform.Time=time;r.Platform.Error=false;r.FileSystem.Active=&a;r.Draw.Active=&a;
    }
    ~ActiveAssets() { R.Draw.Output=nullptr;R.Draw.Active=nullptr;R.FileSystem.Active=nullptr; }
};
int Modifiers(std::uint32_t flags) {
    return ((flags&UiShift)?Rml::Input::KM_SHIFT:0)|((flags&UiControl)?Rml::Input::KM_CTRL:0)|
           ((flags&UiAlt)?Rml::Input::KM_ALT:0)|((flags&UiMeta)?Rml::Input::KM_META:0);
}
Rml::Input::KeyIdentifier Key(UiKey key) {
    static constexpr Rml::Input::KeyIdentifier keys[]={Rml::Input::KI_UNKNOWN,Rml::Input::KI_TAB,
        Rml::Input::KI_RETURN,Rml::Input::KI_ESCAPE,Rml::Input::KI_BACK,Rml::Input::KI_DELETE,
        Rml::Input::KI_LEFT,Rml::Input::KI_RIGHT,Rml::Input::KI_UP,Rml::Input::KI_DOWN,
        Rml::Input::KI_HOME,Rml::Input::KI_END,Rml::Input::KI_PRIOR,Rml::Input::KI_NEXT,
        Rml::Input::KI_SPACE,Rml::Input::KI_A,Rml::Input::KI_C,Rml::Input::KI_V,
        Rml::Input::KI_X,Rml::Input::KI_Y,Rml::Input::KI_Z};
    return keys[static_cast<unsigned>(key)];
}
} // namespace

struct GameWorld::Impl {
    struct Document final : Rml::EventListener {
        Assets Resources;
        Rml::Context* Context=nullptr;
        Rml::ElementDocument* Root=nullptr;
        std::string Name;
        DocumentHandle Handle{};
        bool Modal=false;
        bool Authoring=false;
        bool DrawDirty=true;
        double Time=0;
        double NextUpdate=0;
        Packet Published;
        std::array<UiAction,MaxActions> Events{};
        std::uint64_t Latest=0;
        void ProcessEvent(Rml::Event& event) override {
            if(Authoring)return;
            auto* element=event.GetTargetElement();
            while(element && element->GetId().empty())element=element->GetParentNode();
            if(!element || Latest==UINT64_MAX)return;
            UiAction action{};action.Sequence=++Latest;action.Document=Handle;
            action.Kind=event.GetType()=="click"?UiActionKind::Click:
                event.GetType()=="change"?UiActionKind::Change:UiActionKind::Submit;
            const auto id=element->GetId();auto value=event.GetParameter<Rml::String>("value","");
            if(auto* control=dynamic_cast<Rml::ElementFormControl*>(element))value=control->GetValue();
            if(element->GetAttribute<Rml::String>("type","")=="checkbox" && event.GetType()=="change")
                value=event.GetParameter<bool>("checked",false)?"1":"0";
            const auto copy=[&](const std::string& text,char* out,std::size_t capacity,std::uint32_t& size) {
                auto n=std::min(text.size(),capacity);
                while(n<text.size() && n && (static_cast<unsigned char>(text[n])&0xc0)==0x80)--n;
                if(n)std::memcpy(out,text.data(),n);size=static_cast<std::uint32_t>(n);
                if(n<text.size())action.Truncated=1;
            };
            copy(id,action.Element,sizeof(action.Element),action.ElementBytes);
            copy(value,action.Value,sizeof(action.Value),action.ValueBytes);
            Events[(Latest-1)%MaxActions]=action;
        }
        ~Document() { if(Context)Rml::RemoveContext(Name); }
        void Render(Runtime& r) {
            if(Published.Info.Revision==UINT64_MAX)throw Result::Exhausted;
            Packet candidate;candidate.Info.Width=Context->GetDimensions().x;candidate.Info.Height=Context->GetDimensions().y;
            candidate.Info.Revision=Published.Info.Revision+1;
            candidate.Info.LatestEvent=Latest;
            candidate.Info.CapturePointer=Modal || Context->IsMouseInteracting();
            auto* focus=Context->GetFocusElement();
            const bool text=focus && (focus->GetTagName()=="input" || focus->GetTagName()=="textarea");
            candidate.Info.CaptureKeyboard=Modal || (focus && focus!=Root && focus!=Context->GetRootElement());
            candidate.Info.TextInput=text;
            for(unsigned attempt=0;;++attempt) {
                r.Draw.Output=&candidate;r.Draw.FrameTextures.clear();r.Draw.Clipped=false;
                r.Draw.Transform=Rml::Matrix4f::Identity();
                r.Draw.TexturePressure=false;
                try { Context->Render(); }
                catch(...) {
                    r.Draw.Output=nullptr;
                    if(r.Draw.TexturePressure)Rml::ReleaseTextures(&r.Draw);
                    throw;
                }
                r.Draw.Output=nullptr;
                if(!r.Draw.TexturePressure)break;
                // The previous publication owns its pixels. Drop only the
                // incomplete packet and retry drawing, never the input queue.
                Rml::ReleaseTextures(&r.Draw);
                if(attempt || r.Platform.Error)throw Result::Full;
                candidate.Vertices.clear();candidate.Indices.clear();candidate.Batches.clear();
                candidate.Images.clear();candidate.Textures.clear();candidate.Info.PixelBytes=0;
                // ReleaseFontResources updates all contexts using the active
                // clock/assets. With other Worlds, evict texture pixels only.
                if(Rml::GetNumContexts()==1)Rml::ReleaseFontResources();
            }
            if(r.Platform.Error)throw Result::Failed;
            candidate.Info.Vertices=static_cast<std::uint32_t>(candidate.Vertices.size());
            candidate.Info.Indices=static_cast<std::uint32_t>(candidate.Indices.size());
            candidate.Info.Batches=static_cast<std::uint32_t>(candidate.Batches.size());
            candidate.Info.Textures=static_cast<std::uint32_t>(candidate.Textures.size());
            Published=std::move(candidate);
            NextUpdate=Time+Context->GetNextUpdateDelay();
            DrawDirty=false;
        }
    };
    Runtime& R=Runtime::Get();
    DocumentHandle Scope{};
    std::uint64_t NextSerial=1;
    std::unique_ptr<Document> Current;
    Impl(WorldHandle world,ModuleGenerationOwner owner) {
        if(!world.IsValid() || !owner.IsValid())throw std::invalid_argument("Game UI requires a live World owner");
        Scope.World=world;Scope.Owner=owner;Scope.Instance=TakeIdentity(NextInstance);
        if(!Scope.Instance)throw std::overflow_error("Game UI instance exhausted");
        std::lock_guard lock(R.Gate);
        if(R.Users>=64)throw std::runtime_error("RmlUi World capacity reached");
        if(!R.Users) {
            Rml::SetSystemInterface(&R.Platform);Rml::SetFileInterface(&R.FileSystem);Rml::SetRenderInterface(&R.Draw);
            if(!Rml::Initialise())throw std::runtime_error("RmlUi initialization failed");
            if(!Rml::LoadFontFace({DefaultUiFont,sizeof(DefaultUiFont)},"tye-ui",Rml::Style::FontStyle::Normal)) {
                Rml::Shutdown();throw std::runtime_error("Default UI font unavailable");
            }
        }
        ++R.Users;
    }
    ~Impl() {
        std::lock_guard lock(R.Gate);Current.reset();
        if(!--R.Users) { Rml::Shutdown();R.Fonts.clear();R.FontBytes=0; }
    }
    bool Owns(DocumentHandle h) const { return Current && Current->Handle==h; }
};

GameWorld::GameWorld(WorldHandle world,ModuleGenerationOwner owner):_impl(std::make_unique<Impl>(world,owner)) {}
GameWorld::~GameWorld()=default;

GameUiResult GameWorld::Load(const DocumentDesc& desc,DocumentHandle& output) noexcept {
    auto& s=*_impl;std::lock_guard lock(s.R.Gate);
    try {
        if(desc.StructSize!=sizeof(desc) || !Text(desc.Rml,1024*1024) || !Text(desc.SourcePath,255) ||
           !Viewport(desc.Width,desc.Height,desc.DpRatio) || desc.Modal>1 || desc.FileCount>64 ||
           desc.FontCount>16 || desc.ImageCount>render::MaxUiTextures ||
           (desc.FileCount && !desc.Files) || (desc.FontCount && !desc.Fonts) || (desc.ImageCount && !desc.Images))return Result::Invalid;
        const auto path=String(desc.SourcePath);if(!Path(path))return Result::Invalid;
        auto candidate=std::make_unique<Impl::Document>();std::size_t bytes=desc.Rml.Size;
        for(std::uint32_t i=0;i<desc.FileCount;++i) {
            const auto& file=desc.Files[i];
            if(!Text(file.Path,255) || !Text(file.Data,1024*1024,true))return Result::Invalid;
            const auto name=String(file.Path);
            // Fonts enter through UiFont, preventing @font-face from bypassing
            // the immutable family registry and its session capacity.
            if(!Path(name) || !name.ends_with(".rcss") || bytes+file.Data.Size>MaxAssetBytes)return Result::Invalid;
            std::vector<std::uint8_t> data;
            if(file.Data.Size)data.assign(file.Data.Data,file.Data.Data+file.Data.Size);
            if(!candidate->Resources.Files.emplace(name,std::move(data)).second)return Result::Invalid;
            bytes+=file.Data.Size;
        }
        for(std::uint32_t i=0;i<desc.ImageCount;++i) {
            const auto& image=desc.Images[i];
            if(!Text(image.Path,255) || !image.Pixels || !image.Width || !image.Height || image.Width>4096 || image.Height>4096)return Result::Invalid;
            const auto name=String(image.Path);const auto count=std::size_t(image.Width)*image.Height*4;
            if(!Path(name) || count>MaxAssetBytes-bytes)return Result::Full;
            Image copy(image.Width,image.Height,image.Pixels);
            for(std::size_t p=0;p<count;p+=4)for(unsigned c=0;c<3;++c)
                copy.Pixels[p+c]=static_cast<std::uint8_t>((unsigned(copy.Pixels[p+c])*copy.Pixels[p+3]+127)/255);
            if(!candidate->Resources.Images.emplace(name,std::move(copy)).second)return Result::Invalid;
            bytes+=count;
        }
        for(std::uint32_t i=0;i<desc.FontCount;++i) {
            const auto& font=desc.Fonts[i];
            if(!Text(font.Family,64) || !Bytes(font.Data,16*1024*1024))return Result::Invalid;
            const auto name=String(font.Family);
            if(name=="tye-ui")return Result::Invalid; // Reserved embedded default.
            if(name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_-")!=std::string::npos)return Result::Invalid;
            auto found=s.R.Fonts.find(name);
            if(found!=s.R.Fonts.end()) {
                const auto& data=found->second.Bytes;
                if(data.size()!=font.Data.Size || std::memcmp(data.data(),font.Data.Data,font.Data.Size))return Result::Invalid;
                if(found->second.Loaded)continue;
            } else {
                if(s.R.Fonts.size()>=64 || font.Data.Size>MaxAssetBytes-s.R.FontBytes)return Result::Full;
                Runtime::Font prepared;prepared.Bytes.assign(font.Data.Data,font.Data.Data+font.Data.Size);
                found=s.R.Fonts.emplace(name,std::move(prepared)).first;
                s.R.FontBytes+=font.Data.Size;
            }
            auto& data=found->second.Bytes;
            // Preserve bytes and accounting if the third-party loader throws:
            // it may already have retained them. A subsequent call can retry.
            if(!Rml::LoadFontFace({data.data(),data.size()},name,Rml::Style::FontStyle::Normal)) {
                s.R.FontBytes-=data.size();
                s.R.Fonts.erase(name);return Result::Invalid;
            }
            found->second.Loaded=true;
        }
        const auto serial=TakeIdentity(s.NextSerial);if(!serial)return Result::Exhausted;
        candidate->Handle=s.Scope;candidate->Handle.Serial=serial;candidate->Modal=desc.Modal!=0;
        candidate->Name="tye-ui-"+std::to_string(s.Scope.Instance)+"-"+std::to_string(serial);
        ActiveAssets active(s.R,candidate->Resources,0);
        candidate->Context=Rml::CreateContext(candidate->Name,{static_cast<int>(desc.Width),static_cast<int>(desc.Height)});
        if(!candidate->Context)return Result::Failed;
        candidate->Context->SetDensityIndependentPixelRatio(desc.DpRatio);
        candidate->Root=candidate->Context->LoadDocumentFromMemory(String(desc.Rml),path);
        if(!candidate->Root || s.R.Platform.Error)return Result::Invalid;
        candidate->Root->AddEventListener("click",candidate.get());
        candidate->Root->AddEventListener("change",candidate.get());
        candidate->Root->AddEventListener("submit",candidate.get());
        candidate->Root->Show(candidate->Modal?Rml::ModalFlag::Modal:Rml::ModalFlag::None);
        candidate->Context->Update();candidate->Render(s.R);
        s.Current=std::move(candidate);output=s.Current->Handle;return Result::Ok;
    } catch(Result result) { return result; } catch(...) { return Result::Failed; }
}

GameUiResult GameWorld::Close(DocumentHandle handle) noexcept {
    auto& s=*_impl;std::lock_guard lock(s.R.Gate);
    if(!s.Owns(handle))return Result::Missing;
    s.Current.reset();return Result::Ok;
}
void GameWorld::Reset() noexcept { auto& s=*_impl;std::lock_guard lock(s.R.Gate);s.Current.reset(); }

GameUiResult GameWorld::Update(DocumentHandle handle,const UiUpdate& update) noexcept {
    auto& s=*_impl;std::lock_guard lock(s.R.Gate);
    if(!s.Owns(handle))return Result::Missing;
    if(update.StructSize!=sizeof(update) || !Viewport(update.Width,update.Height,update.DpRatio) ||
       !std::isfinite(update.ElapsedSeconds) || update.ElapsedSeconds<0 || update.ElapsedSeconds>60 ||
       update.InputCount>256 || (update.InputCount && !update.Inputs))return Result::Invalid;
    for(std::uint32_t i=0;i<update.InputCount;++i) {
        const auto& input=update.Inputs[i];const auto kind=static_cast<unsigned>(input.Kind);
        if(kind<1 || kind>8 || !std::isfinite(input.X) || !std::isfinite(input.Y) ||
           std::abs(input.X)>1e6f || std::abs(input.Y)>1e6f || input.Button>2 || input.Modifiers>15 ||
           static_cast<unsigned>(input.Key)>static_cast<unsigned>(UiKey::Z) ||
           (input.Kind==UiInputKind::Text && !Text(input.Text,256,true)))return Result::Invalid;
    }
    try {
        auto& d=*s.Current;
        d.Time+=update.ElapsedSeconds;
        const Rml::Vector2i dimensions{static_cast<int>(update.Width),static_cast<int>(update.Height)};
        const bool extentChanged=d.Context->GetDimensions()!=dimensions ||
            d.Context->GetDensityIndependentPixelRatio()!=update.DpRatio;
        if(!d.DrawDirty && !extentChanged && !update.InputCount && d.Time<d.NextUpdate)
            return Result::Ok;

        d.DrawDirty=true;
        ActiveAssets active(s.R,d.Resources,d.Time);
        d.Context->SetDimensions(dimensions);
        d.Context->SetDensityIndependentPixelRatio(update.DpRatio);
        if(update.InputCount)d.Context->Update(); // Apply layout before hit testing.
        for(std::uint32_t i=0;i<update.InputCount;++i) {
            const auto& in=update.Inputs[i];const auto mods=Modifiers(in.Modifiers);
            switch(in.Kind) {
            case UiInputKind::Move:d.Context->ProcessMouseMove(static_cast<int>(in.X),static_cast<int>(in.Y),mods);break;
            case UiInputKind::Down:d.Context->ProcessMouseButtonDown(in.Button,mods);break;
            case UiInputKind::Up:d.Context->ProcessMouseButtonUp(in.Button,mods);break;
            case UiInputKind::Wheel:d.Context->ProcessMouseWheel({in.X,in.Y},mods);break;
            case UiInputKind::KeyDown:d.Context->ProcessKeyDown(Key(in.Key),mods);break;
            case UiInputKind::KeyUp:d.Context->ProcessKeyUp(Key(in.Key),mods);break;
            case UiInputKind::Text:d.Context->ProcessTextInput(String(in.Text));break;
            case UiInputKind::FocusLost:
                for(unsigned b=0;b<3;++b)d.Context->ProcessMouseButtonUp(b,0);
                d.Context->ProcessMouseLeave();
                if(auto* focus=d.Context->GetFocusElement())focus->Blur();
                break;
            }
        }
        d.Context->Update();d.Render(s.R);return Result::Ok;
    } catch(Result result) { return result; } catch(...) { return Result::Failed; }
}
GameUiResult GameWorld::SetText(DocumentHandle h,UiBytes id,UiBytes text) noexcept {
    auto& s=*_impl;std::lock_guard lock(s.R.Gate);if(!s.Owns(h))return Result::Missing;
    if(!Text(id,95) || !Text(text,65536,true))return Result::Invalid;
    try {
        auto* element=s.Current->Root->GetElementById(String(id));if(!element)return Result::Missing;
        ActiveAssets active(s.R,s.Current->Resources,s.Current->Time);
        struct AuthoringGuard {bool& Flag;AuthoringGuard(bool& f):Flag(f){Flag=true;}~AuthoringGuard(){Flag=false;}} guard(s.Current->Authoring);
        s.Current->DrawDirty=true;
        if(auto* control=dynamic_cast<Rml::ElementFormControl*>(element))control->SetValue(String(text));
        else element->SetInnerRML(Rml::StringUtilities::EncodeRml(String(text)));
        return Result::Ok;
    } catch(...) { return Result::Failed; }
}
GameUiResult GameWorld::SetProperty(DocumentHandle h,UiBytes id,UiBytes name,UiBytes value) noexcept {
    auto& s=*_impl;std::lock_guard lock(s.R.Gate);if(!s.Owns(h))return Result::Missing;
    if(!Text(id,95) || !Text(name,64) || !Text(value,4096))return Result::Invalid;
    try {
        auto* element=s.Current->Root->GetElementById(String(id));if(!element)return Result::Missing;
        ActiveAssets active(s.R,s.Current->Resources,s.Current->Time);
        if(!element->SetProperty(String(name),String(value)))return Result::Invalid;
        s.Current->DrawDirty=true;
        return Result::Ok;
    } catch(...) { return Result::Failed; }
}
GameUiResult GameWorld::Describe(DocumentHandle h,UiFrameInfo& info) const noexcept {
    auto& s=*_impl;std::lock_guard lock(s.R.Gate);if(!s.Owns(h))return Result::Missing;
    info=s.Current->Published.Info;return Result::Ok;
}
GameUiResult GameWorld::SetAttribute(DocumentHandle h,UiBytes id,UiBytes name,UiBytes value) noexcept {
    auto& s=*_impl;std::lock_guard lock(s.R.Gate);if(!s.Owns(h))return Result::Missing;
    if(!Text(id,95) || !Text(name,64) || !Text(value,4096,true))return Result::Invalid;
    // This narrow author path cannot install event handlers or change identity.
    const auto attribute=String(name);
    if(attribute!="checked" && attribute!="disabled" && attribute!="placeholder" &&
       attribute!="min" && attribute!="max" && attribute!="step" && attribute!="maxlength")return Result::Unsupported;
    try {
        auto* element=s.Current->Root->GetElementById(String(id));if(!element)return Result::Missing;
        ActiveAssets active(s.R,s.Current->Resources,s.Current->Time);
        struct AuthoringGuard {bool& Flag;AuthoringGuard(bool& f):Flag(f){Flag=true;}~AuthoringGuard(){Flag=false;}} guard(s.Current->Authoring);
        const auto* previous=element->GetAttribute(attribute);
        const auto next=String(value);
        if(value.Size ? previous && previous->Get<Rml::String>()==next : !previous)
            return Result::Ok;
        s.Current->DrawDirty=true;
        if(value.Size)element->SetAttribute(attribute,next);else element->RemoveAttribute(attribute);
        return Result::Ok;
    } catch(...) {return Result::Failed;}
}
GameUiResult GameWorld::Read(DocumentHandle h,std::uint64_t revision,const UiFrameBuffer& b,UiFrameInfo& info) const noexcept {
    auto& s=*_impl;std::lock_guard lock(s.R.Gate);if(!s.Owns(h))return Result::Missing;
    const auto& p=s.Current->Published;if(p.Info.Revision!=revision)return Result::Missing;
    const auto valid=[](const auto& data,const auto* pointer,std::uint32_t capacity) {
        return data.size()<=capacity && (data.empty() || pointer);
    };
    if(!valid(p.Vertices,b.Vertices,b.VertexCapacity) || !valid(p.Indices,b.Indices,b.IndexCapacity) ||
       !valid(p.Batches,b.Batches,b.BatchCapacity) || !valid(p.Textures,b.Textures,b.TextureCapacity) ||
       p.Info.PixelBytes>b.PixelCapacity || (p.Info.PixelBytes && !b.Pixels))return Result::Full;
    if(!p.Vertices.empty())std::copy(p.Vertices.begin(),p.Vertices.end(),b.Vertices);
    if(!p.Indices.empty())std::copy(p.Indices.begin(),p.Indices.end(),b.Indices);
    if(!p.Batches.empty())std::copy(p.Batches.begin(),p.Batches.end(),b.Batches);
    if(!p.Textures.empty())std::copy(p.Textures.begin(),p.Textures.end(),b.Textures);
    for(std::size_t i=0;i<p.Images.size();++i) {
        const auto& image=*p.Images[i];
        std::memcpy(b.Pixels+p.Textures[i].PixelOffset,image.Pixels.get(),image.ByteCount());
    }
    info=p.Info;return Result::Ok;
}
GameUiResult GameWorld::Actions(DocumentHandle h,std::uint64_t after,UiAction* out,std::uint32_t capacity,
                               std::uint32_t& count,std::uint64_t& latest) const noexcept {
    auto& s=*_impl;std::lock_guard lock(s.R.Gate);if(!s.Owns(h))return Result::Missing;
    const auto& d=*s.Current;if(after>d.Latest || (capacity && !out))return Result::Invalid;
    if(d.Latest-after>MaxActions)return Result::Overrun;
    const auto n=static_cast<std::uint32_t>(d.Latest-after);if(n>capacity)return Result::Full;
    for(std::uint32_t i=0;i<n;++i)out[i]=d.Events[(after+i)%MaxActions];
    count=n;latest=d.Latest;return Result::Ok;
}
} // namespace tye::ui
