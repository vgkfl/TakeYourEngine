#include <Ui/base/GameUiWorld.hpp>
#include <algorithm>
#include <array>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace tye::ui;
void Check(bool value,const char* message) { if(!value)throw std::runtime_error(message); }
UiBytes B(const std::string& s) { return {s.data(),static_cast<std::uint32_t>(s.size())}; }
// Keep views to literals; no temporary std::string storage crosses a call.
UiBytes B(std::string_view s) { return {s.data(),static_cast<std::uint32_t>(s.size())}; }
UiBytes B(const char* s) { return B(std::string_view(s)); }
void Resize(GameWorld& world,DocumentHandle handle) {
    // More distinct sizes than the texture budget. Each individual frame
    // fits, and a cache retry must not replay the accompanying click.
    UiUpdate change;change.Width=960;change.ElapsedSeconds=.016;
    std::array<UiInput,3> click{};
    click[0].X=20;click[0].Y=20;click[1].Kind=UiInputKind::Down;click[2].Kind=UiInputKind::Up;
    change.Inputs=click.data();change.InputCount=click.size();
    std::uint64_t cursor=0;
    for(unsigned i=0;i<96;++i) {
        change.Height=240+i*6;
        change.DpRatio=float(change.Height)/240;
        Check(world.Update(handle,change)==GameUiResult::Ok,"resizing exhausted UI atlas cache");
        UiFrameInfo info;
        Check(world.Describe(handle,info)==GameUiResult::Ok && info.Height==change.Height &&
              info.Textures && info.PixelBytes,"resizing lost the current glyphs");
        std::array<UiAction,2> actions{};std::uint32_t count=0;std::uint64_t latest=0;
        Check(world.Actions(handle,cursor,actions.data(),actions.size(),count,latest)==GameUiResult::Ok &&
              count==1 && std::string_view(actions[0].Element,actions[0].ElementBytes)=="resize",
              "resize lost or replayed input");
        cursor=latest;
    }
}
void Run() {
    GameWorld world({7,3},{{5,2},11});
    std::ifstream input(TYE_UI_FONT,std::ios::binary);
    std::string font((std::istreambuf_iterator<char>(input)),{});
    Check(!font.empty(),"font fixture missing");
    UiFont face{B("game"),B(font)};
    const std::string css="body { width:100%;height:100%;margin:0;font-family:game;font-size:16px;pointer-events:none; } "
        "button { position:absolute;left:10px;top:10px;width:100px;height:36px;background-color:#e02030;pointer-events:auto; } "
        "button:hover { background-color:#20e030; } "
        "#label {position:absolute;left:10px;top:60px;} "
        "input {position:absolute;left:10px;top:90px;width:140px;height:26px;pointer-events:auto;}";
    UiFile file{B("ui/game.rcss"),B(css)};
    const std::string markup="<rml><head><link type='text/rcss' href='game.rcss'/></head>"
        "<body><button id='resume'>Resume</button><div id='label'>Health: 100</div><input id='name' type='text'/></body></rml>";
    DocumentDesc desc;desc.Rml=B(markup);desc.SourcePath=B("ui/main.rml");
    desc.Files=&file;desc.FileCount=1;desc.Fonts=&face;desc.FontCount=1;desc.Width=320;desc.Height=180;
    DocumentHandle handle;
    const auto loaded=world.Load(desc,handle);
    if(loaded!=GameUiResult::Ok)std::fprintf(stderr,"load result %u\n",static_cast<unsigned>(loaded));
    Check(loaded==GameUiResult::Ok,"document/font/stylesheet load failed");
    UiFrameInfo info;Check(world.Describe(handle,info)==GameUiResult::Ok,"describe failed");
    Check(info.Vertices && info.Indices && info.Batches && info.Textures && info.PixelBytes,"real RmlUi did not produce geometry and glyph textures");
    const auto first=info;
    UiFrameBuffer shortBuffer;UiFrameInfo unchanged;unchanged.Revision=999;
    Check(world.Read(handle,info.Revision,shortBuffer,unchanged)==GameUiResult::Full && unchanged.Revision==999,"short read changed output");
    std::vector<tye::render::UiVertex> vertices(info.Vertices);
    std::vector<std::uint32_t> indices(info.Indices);
    std::vector<tye::render::UiBatch> batches(info.Batches);
    std::vector<tye::render::UiTexture> textures(info.Textures);
    std::vector<std::uint8_t> pixels(info.PixelBytes);
    UiFrameBuffer buffer{vertices.data(),info.Vertices,indices.data(),info.Indices,batches.data(),info.Batches,
        textures.data(),info.Textures,pixels.data(),info.PixelBytes};
    Check(world.Read(handle,info.Revision,buffer,info)==GameUiResult::Ok,"copied frame read failed");
    for(auto index:indices)Check(index<vertices.size(),"invalid glyph geometry index");
    UiUpdate update;update.Width=320;update.Height=180;update.ElapsedSeconds=.016;
    for(int i=0;i<10;++i)
        Check(world.Update(handle,update)==GameUiResult::Ok,"idle update rejected");
    Check(world.Describe(handle,info)==GameUiResult::Ok && info.Revision==first.Revision,
        "idle UI rebuilt the packet");
    Check(world.SetAttribute(handle,B("resume"),B("disabled"),{})==GameUiResult::Ok &&
        world.Update(handle,update)==GameUiResult::Ok &&
        world.Describe(handle,info)==GameUiResult::Ok && info.Revision==first.Revision,
        "removing an absent attribute invalidated idle UI");
    std::array<UiInput,3> click{};click[0].Kind=UiInputKind::Move;click[0].X=30;click[0].Y=25;
    click[1].Kind=UiInputKind::Down;click[2].Kind=UiInputKind::Up;
    update.Inputs=click.data();update.InputCount=1;
    Check(world.Update(handle,update)==GameUiResult::Ok &&
        world.Describe(handle,info)==GameUiResult::Ok && info.Revision>first.Revision,
        "hover failed to publish");
    vertices.resize(info.Vertices);indices.resize(info.Indices);batches.resize(info.Batches);
    textures.resize(info.Textures);pixels.resize(info.PixelBytes);
    buffer={vertices.data(),info.Vertices,indices.data(),info.Indices,batches.data(),info.Batches,
        textures.data(),info.Textures,pixels.data(),info.PixelBytes};
    Check(world.Read(handle,info.Revision,buffer,info)==GameUiResult::Ok &&
        std::any_of(vertices.begin(),vertices.end(),[](const auto& v) { return v.R==32 && v.G==224 && v.B==48; }),
        "hover reused stale button pixels");
    update.Inputs=click.data()+1;update.InputCount=2;
    Check(world.Update(handle,update)==GameUiResult::Ok,"pointer update failed");
    std::array<UiAction,128> actions;std::uint32_t count=0;std::uint64_t latest=0;
    Check(world.Actions(handle,0,actions.data(),actions.size(),count,latest)==GameUiResult::Ok && count==1,"button click not delivered");
    Check(std::string(actions[0].Element,actions[0].ElementBytes)=="resume" && actions[0].Document==handle,"event identity lost");
    std::array<UiInput,5> typing{};
    typing[0].Kind=UiInputKind::Move;typing[0].X=30;typing[0].Y=102;
    typing[1].Kind=UiInputKind::Down;typing[2].Kind=UiInputKind::Up;
    typing[3].Kind=UiInputKind::Text;typing[3].Text=B("玩家");typing[4].Kind=UiInputKind::FocusLost;
    update.Inputs=typing.data();update.InputCount=typing.size();const auto beforeText=latest;
    Check(world.Update(handle,update)==GameUiResult::Ok,"committed UTF-8 input failed");
    Check(world.Actions(handle,beforeText,actions.data(),actions.size(),count,latest)==GameUiResult::Ok,"text actions failed");
    bool foundText=false;for(std::uint32_t i=0;i<count;++i)
        if(std::string(actions[i].Element,actions[i].ElementBytes)=="name" &&
           std::string(actions[i].Value,actions[i].ValueBytes)=="玩家")foundText=true;
    Check(foundText,"Chinese text did not survive the copied action boundary");
    Check(world.SetText(handle,B("label"),B("<literal & text>"))==GameUiResult::Ok,"literal text update failed");
    Check(world.SetProperty(handle,B("resume"),B("width"),B("140px"))==GameUiResult::Ok,"style update failed");
    update.Inputs=nullptr;update.InputCount=0;
    Check(world.Update(handle,update)==GameUiResult::Ok,"text/style render failed");
    Check(world.Read(handle,first.Revision,buffer,unchanged)==GameUiResult::Missing && unchanged.Revision==999,"stale read wrote output");
    auto bad=desc;bad.SourcePath=B("../escape.rml");DocumentHandle rejected=handle;
    Check(world.Load(bad,rejected)==GameUiResult::Invalid && rejected==handle,"invalid replacement changed handle");
    Check(world.Describe(handle,info)==GameUiResult::Ok,"failed replacement discarded old document");
    // An unsupported renderer feature must be explicit, and leave the old frame.
    const std::string unsupported="<rml><head><style>body{width:100%;height:100%;background-color:#fff;filter:blur(2px);}</style></head><body/></rml>";
    bad.Rml=B(unsupported);bad.SourcePath=desc.SourcePath;
    Check(world.Load(bad,rejected)==GameUiResult::Unsupported,"unsupported filter silently degraded");
    Check(world.Describe(handle,info)==GameUiResult::Ok,"unsupported replacement lost old document");
    GameWorld other({8,3},{{5,2},11});
    Check(other.Close(handle)==GameUiResult::Missing,"cross-World document accepted");
    DocumentHandle otherHandle;Check(other.Load(desc,otherHandle)==GameUiResult::Ok,"second World failed");
    Check(world.Close(handle)==GameUiResult::Ok && world.Close(handle)==GameUiResult::Missing,"close/stale handle failed");
    Check(other.Update(otherHandle,update)==GameUiResult::Ok,"closing first World broke second World fonts");
    DocumentHandle reopened;Check(world.Load(desc,reopened)==GameUiResult::Ok && reopened!=handle,"reopen resurrected handle");
    Check(world.Update(handle,update)==GameUiResult::Missing,"old document remained callable");
    Check(world.Close(reopened)==GameUiResult::Ok,"reopened document close failed");
    DocumentDesc stress;stress.SourcePath=B("ui/resize.rml");stress.Width=960;stress.Height=240;
    stress.Rml=B("<rml><head><style>body{width:100%;height:100%;margin:0;font-family:game;font-size:40dp;}"
                 "button{position:absolute;left:0;top:0;width:940px;height:220px;overflow:hidden;}"
                 "</style></head><body><button id='resize'>HUD</button></body></rml>");
    DocumentHandle resize;
    Check(world.Load(stress,resize)==GameUiResult::Ok,"resize document load failed");
    // A short, large title must not allocate a full printable ASCII atlas.
    UiFrameInfo title;
    Check(world.Describe(resize,title)==GameUiResult::Ok && title.PixelBytes>0 &&
          title.PixelBytes<128*1024,"short title generated an oversized atlas");
    UiFrameInfo before;
    Check(other.Describe(otherHandle,before)==GameUiResult::Ok,"second frame unavailable");
    // A different document can have a different atlas even with the same font.
    vertices.resize(before.Vertices);indices.resize(before.Indices);batches.resize(before.Batches);
    textures.resize(before.Textures);pixels.resize(before.PixelBytes);
    buffer={vertices.data(),before.Vertices,indices.data(),before.Indices,batches.data(),before.Batches,
            textures.data(),before.Textures,pixels.data(),before.PixelBytes};
    Check(other.Read(otherHandle,before.Revision,buffer,info)==GameUiResult::Ok && info.Textures,
          "second frame pixels unavailable");
    const auto savedPixels=pixels;
    std::fill(pixels.begin(),pixels.end(),0);
    Resize(world,resize);
    Check(other.Read(otherHandle,before.Revision,buffer,info)==GameUiResult::Ok && pixels==savedPixels,
          "cache trim invalidated another World's published pixels");
    Check(other.SetText(otherHandle,B("label"),B("Changed"))==GameUiResult::Ok &&
          other.Update(otherHandle,update)==GameUiResult::Ok &&
          other.Describe(otherHandle,info)==GameUiResult::Ok && info.Textures,
          "other World failed to render after cache trim");
    Check(other.Close(otherHandle)==GameUiResult::Ok && world.Load(stress,resize)==GameUiResult::Ok,
          "single-context resize setup failed");
    Resize(world,resize);
    // A single frame that really needs 65 textures cannot be fixed by
    // eviction. Keep the old publication and recover when the group hides.
    std::array<std::string,tye::render::MaxUiTextures> names;
    std::array<UiImage,tye::render::MaxUiTextures> icons;
    const std::uint8_t rgba[]={255,255,255,255};
    std::string crowded="<rml><head><style>body{width:100%;height:100%;font-family:game;}"
        "#icons{display:none;}img{width:4px;height:4px;}</style></head><body>HUD<div id='icons'>";
    for(std::size_t i=0;i<icons.size();++i) {
        const auto name=std::to_string(i)+".png";
        names[i]="ui/"+name;
        icons[i]={B(names[i]),1,1,rgba};
        crowded+="<img src='"+name+"'/>";
    }
    crowded+="</div></body></rml>";
    stress.Rml=B(crowded);stress.Images=icons.data();stress.ImageCount=icons.size();
    Check(world.Load(stress,resize)==GameUiResult::Ok && world.Describe(resize,before)==GameUiResult::Ok &&
          before.Textures,"overflow fixture load failed");
    UiUpdate size;size.Width=stress.Width;size.Height=stress.Height;
    Check(world.SetProperty(resize,B("icons"),B("display"),B("block"))==GameUiResult::Ok &&
          world.Update(resize,size)==GameUiResult::Full &&
          world.Describe(resize,info)==GameUiResult::Ok && info.Revision==before.Revision,
          "over-budget frame replaced the last good publication");
    Check(world.SetProperty(resize,B("icons"),B("display"),B("none"))==GameUiResult::Ok &&
          world.Update(resize,size)==GameUiResult::Ok &&
          world.Describe(resize,info)==GameUiResult::Ok && info.Revision>before.Revision && info.Textures,
          "UI did not recover from genuine texture overflow");
}
} // namespace
int main() {
    try { Run();std::puts("RmlUi documents, input, copied frames, replacement and World lifetime passed");return 0; }
    catch(const std::exception& e) { std::fprintf(stderr,"%s\n",e.what());return 1; }
}
