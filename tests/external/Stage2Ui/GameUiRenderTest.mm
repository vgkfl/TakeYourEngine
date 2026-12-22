#include <Ui/base/GameUiWorld.hpp>
#include <Render/control/SceneRenderer.hpp>
#include <Render/Metal/control/MetalRenderer.hpp>
#include <array>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace tye;
using namespace tye::ui;
using namespace tye::render;
void Check(bool b,const char* message) { if(!b)throw std::runtime_error(message); }
UiBytes B(std::string_view s) { return {s.data(),static_cast<std::uint32_t>(s.size())}; }
struct Copy {
    UiFrameInfo Info;
    std::vector<UiVertex> Vertices;
    std::vector<std::uint32_t> Indices;
    std::vector<UiBatch> Batches;
    std::vector<UiTexture> Textures;
    std::vector<std::uint8_t> Pixels;
    Copy(GameWorld& world,DocumentHandle h) {
        Check(world.Describe(h,Info)==GameUiResult::Ok,"describe frame");
        Vertices.resize(Info.Vertices);Indices.resize(Info.Indices);Batches.resize(Info.Batches);
        Textures.resize(Info.Textures);Pixels.resize(Info.PixelBytes);
        UiFrameBuffer buffer{Vertices.data(),Info.Vertices,Indices.data(),Info.Indices,Batches.data(),Info.Batches,
            Textures.data(),Info.Textures,Pixels.data(),Info.PixelBytes};
        Check(world.Read(h,Info.Revision,buffer,Info)==GameUiResult::Ok,"copy frame");
    }
    UiDrawData View() const {
        return {sizeof(UiDrawData),Info.Width,Info.Height,Vertices.data(),Info.Vertices,Indices.data(),Info.Indices,
            Batches.data(),Info.Batches,Textures.data(),Info.Textures,Pixels.data(),Info.PixelBytes};
    }
};
void Run() {
    GameWorld ui({7,3},{{5,2},11});
    std::ifstream input(TYE_UI_FONT,std::ios::binary);
    std::string font((std::istreambuf_iterator<char>(input)),{});
    UiFont face{B("game"),B(font)};
    const std::array<std::uint8_t,4> image{{0,255,0,128}};
    UiImage icon{B("ui/icon.png"),1,1,image.data()};
    const std::string rml=R"(<rml><head><style>
        body {width:100%;height:100%;margin:0;font-family:game;font-size:18px;pointer-events:none;}
        #bar {position:absolute;left:10px;top:10px;width:60px;height:20px;background-color:#f00;}
        #clip {position:absolute;left:10px;top:40px;width:20px;height:20px;overflow:hidden;}
        #oversized {display:block;width:80px;height:80px;background-color:#00f;}
        #text {position:absolute;left:90px;top:10px;color:#fff;}
        img {position:absolute;left:90px;top:50px;width:20px;height:20px;}
        </style></head><body><div id='bar'/><div id='clip'><div id='oversized'/></div>
        <div id='text'>HP</div><img src='icon.png'/></body></rml>)";
    DocumentDesc desc;desc.Rml=B(rml);desc.SourcePath=B("ui/main.rml");desc.Fonts=&face;desc.FontCount=1;
    desc.Images=&icon;desc.ImageCount=1;desc.Width=160;desc.Height=100;
    DocumentHandle h;Check(ui.Load(desc,h)==GameUiResult::Ok,"real RmlUi document load");
    Copy frame(ui,h);auto data=frame.View();
    metal::Renderer renderer;Frame gpu;gpu.Target.Identity=1;gpu.Target.Version=1;gpu.Target.Width=160;gpu.Target.Height=100;
    gpu.ClearRed=.2f;gpu.ClearGreen=.2f;gpu.ClearBlue=.2f;gpu.Ui=&data;
    std::vector<std::uint8_t> pixels(160*100*4);
    const auto render=[&] {
        Ticket ticket;Check(renderer.Submit(gpu,ticket)==Status::Ok,"submit UI GPU frame");
        Check(renderer.Wait(ticket)==Status::Ok,"UI GPU completion");
        ImageReadback output{sizeof(ImageReadback),160,100,640,pixels.data(),pixels.size()};
        Check(renderer.ReadPixels(ticket,output)==Status::Ok,"UI readback");
        Check(renderer.Release(ticket)==Status::Ok,"UI ticket release");
    };
    render();
    const auto pixel=[&](unsigned x,unsigned y,unsigned channel){return pixels[(y*160+x)*4+channel];};
    Check(pixel(20,20,0)>245 && pixel(20,20,1)<5,"red HUD rectangle not rendered");
    Check(pixel(15,45,2)>245 && pixel(15,45,0)<5,"scissor interior missing");
    Check(pixel(40,45,0)>45 && pixel(40,45,0)<60 && pixel(40,45,2)<60,"scissor leaked");
    Check(pixel(100,60,0)>20 && pixel(100,60,0)<32 && pixel(100,60,1)>145 && pixel(100,60,1)<160,"premultiplied image blend incorrect");
    bool glyph=false;for(unsigned y=10;y<40;++y)for(unsigned x=90;x<140;++x)
        if(pixel(x,y,0)>150 && pixel(x,y,1)>150 && pixel(x,y,2)>150)glyph=true;
    Check(glyph,"font glyph atlas not rendered");
    // Both frame slots pin their own UI buffers/textures until GPU completion.
    Ticket a,b;gpu.Target.Version=2;Check(renderer.Submit(gpu,a)==Status::Ok,"first in-flight UI");
    gpu.Target.Version=3;Check(renderer.Submit(gpu,b)==Status::Ok,"second in-flight UI");
    Check(ui.Close(h)==GameUiResult::Ok,"UI close during GPU flight");
    Check(renderer.Drain()==Status::Ok && renderer.CanRetire(),"UI GPU drain");
    auto invalid=data;invalid.VertexCount=MaxUiVertices+1;gpu.Ui=&invalid;gpu.Target.Version=4;
    Ticket rejected;Check(renderer.Submit(gpu,rejected)==Status::Invalid && !rejected.Sequence,"oversized packet accepted");
    gpu.Ui=&data;render(); // rejection preserves the renderer and surface version
    // Managed scene path deep-copies UI and includes it in capture/presentation.
    abi::ObjectHostContext context{};context.World={7,3};context.Owner={9,2};context.CodeGeneration=3;
    SceneRenderer scene(context);View view;view.Identity=4;
    Check(scene.PublishView(view)==Status::Ok,"managed view");
    PreparedSnapshot empty;
    Check(scene.PublishSnapshot(empty)==Status::Ok,"empty scene snapshot");
    RevisionedUiDrawData revisioned;
    revisioned.Revision={h.Instance,h.Owner.CodeGeneration,h.Serial,frame.Info.Revision};
    revisioned.ReuseOnly=1;
    Check(scene.PublishUi(4,revisioned.Draw)==Status::NotFound,"unpublished revision reused");
    revisioned.Draw=data;revisioned.Draw.StructSize=sizeof(revisioned);revisioned.ReuseOnly=0;
    Check(scene.PublishUi(4,revisioned.Draw)==Status::Ok,"managed UI publication");
    RevisionedUiDrawData reuse;
    reuse.Revision=revisioned.Revision;reuse.ReuseOnly=1;
    Check(scene.PublishUi(4,reuse.Draw)==Status::Ok,"accepted revision did not reuse");
    for(auto& vertex:frame.Vertices)vertex.R=0;
    ImageReadback captured{sizeof(ImageReadback),160,100,640,pixels.data(),pixels.size()};
    Check(scene.Capture(4,captured)==Status::Ok,"managed scene UI capture");
    Check(pixel(20,20,0)>245,"managed publication borrowed caller vertices");
    // A square scissor remains square when the readback aspect differs.
    // Check every edge and the exact number of pixels, including padding.
    const auto checkClip=[&](unsigned w,unsigned h,unsigned x,unsigned y,unsigned side) {
        std::vector<std::uint8_t> buffer(w*h*4);
        ImageReadback image{sizeof(ImageReadback),w,h,w*4,buffer.data(),buffer.size()};
        Check(scene.Capture(4,image)==Status::Ok,"resized UI capture");
        for(unsigned row=0;row<h;++row)for(unsigned col=0;col<w;++col) {
            const auto* rgb=buffer.data()+4*(row*w+col);
            const bool blue=rgb[0]<5 && rgb[1]<5 && rgb[2]>245;
            Check(blue==(col>=x && col<x+side && row>=y && row<y+side),
                  "resized UI scissor or aspect incorrect");
        }
    };
    checkClip(320,100,90,40,20);
    checkClip(80,100,5,45,10);
    checkClip(320,200,20,80,40);
    Check(scene.PublishUi(4,invalid)==Status::Invalid,"invalid managed replacement accepted");
    Check(scene.Capture(4,captured)==Status::Ok && pixel(20,20,0)>245,"failed publication lost old UI");
    UiDrawData clear;Check(scene.PublishUi(4,clear)==Status::Ok,"clear managed UI");
    Check(scene.PublishUi(4,reuse.Draw)==Status::NotFound,"cleared revision reused");
    Check(scene.Capture(4,captured)==Status::Ok && pixel(20,20,0)<100,"closed UI still visible");
    Check(scene.RemoveView(4)==Status::Ok && scene.PublishView(view)==Status::Ok &&
        scene.PublishUi(4,reuse.Draw)==Status::NotFound,"reopened view reused retired publication");
    Check(scene.Drain()==Status::Ok,"managed UI drain");
}
} // namespace
int main() {
    try { Run();std::puts("RmlUi -> copied packet -> Metal pixels, clipping, glyphs, alpha, scene publication and GPU lifetime passed");return 0; }
    catch(const std::exception& e) { std::fprintf(stderr,"%s\n",e.what());return 1; }
}
