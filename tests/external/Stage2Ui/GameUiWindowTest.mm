#define SDL_MAIN_HANDLED
#include <SDL3/SDL.h>
#include <Ui/base/GameUiWorld.hpp>
#include <Ui/include/Support/tye/ui/WindowInput.hpp>
#include <Render/Metal/control/MetalRenderer.hpp>
#include <WindowSDL3/base/WindowService.hpp>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace tye;
using namespace tye::ui;
void Check(bool value,const char* message) { if(!value)throw std::runtime_error(message); }
UiBytes B(std::string_view s) {return {s.data(),static_cast<std::uint32_t>(s.size())};}
void Run() {
    window::WindowService window;
    render::metal::Renderer renderer;
    GameWorld ui({1,1},{{2,1},1});
    const window::WorldKey world{1,1};
    Check(window.RegisterWorld(world) && window.EnsureActive(world) && window.Pump(),"activate native window");
    void* native=nullptr;std::uint64_t id=0,lease=0;
    Check(window.AttachUi(native,id,lease),"attach existing WindowSDL3 event owner");
    struct Cleanup {
        window::WindowService& Window;render::metal::Renderer& Renderer;
        window::WorldKey World;std::uint64_t Lease;
        ~Cleanup(){Renderer.Drain();Window.CloseView(World,window::GameViewIdentity);Window.DetachUi(Lease);}
    } cleanup{window,renderer,world,lease};
    auto* sdl=static_cast<SDL_Window*>(native);int width=0,height=0;
    Check(SDL_GetWindowSize(sdl,&width,&height),"window logical size");
    Check(window.OpenEmbeddedView(world,window::GameViewIdentity) &&
          window.SetPanelLayout(world,window::GameViewIdentity,0,0,width,height,true,true),"Game viewport layout");
    Check(window.Pump(),"Game viewport event pump");
    window::PresentationTarget target;
    Check(window.ReadTarget(world,target),"Game presentation target");
    const auto doubled=FitWindowUiViewport(1782,518,891,259);
    Check(doubled.DpRatio==2 && doubled.InputScaleX==2 && doubled.InputScaleY==2,
          "Retina viewport must double both dp dimensions and pointer coordinates");
    const auto rounded=FitWindowUiViewport(1783,518,891,259);
    Check(rounded.DpRatio==2 && rounded.InputScaleX>2 && rounded.InputScaleY==2,
          "drawable rounding must not introduce axis-dependent UI density");
    auto viewport=FitWindowUiViewport(target.DrawableWidth,target.DrawableHeight,width,height);
    std::ifstream file(TYE_UI_FONT,std::ios::binary);
    std::string font((std::istreambuf_iterator<char>(file)),{});UiFont face{B("game"),B(font)};
    const std::string markup="<rml><head><style>body{width:100%;height:100%;font-family:game;font-size:20dp;}"
        "button{position:absolute;left:20dp;top:20dp;width:180dp;height:50dp;background-color:#2859c0;color:#fff;}"
        "</style></head><body><button id='resume'>TYE RmlUi</button></body></rml>";
    DocumentDesc desc;desc.Rml=B(markup);desc.SourcePath=B("ui/window.rml");desc.Fonts=&face;desc.FontCount=1;
    desc.Width=target.DrawableWidth;desc.Height=target.DrawableHeight;desc.DpRatio=viewport.DpRatio;
    DocumentHandle handle;Check(ui.Load(desc,handle)==GameUiResult::Ok,"native document load");
    std::array<window::WindowUiEvent,window::MaxUiEvents> journal;
    window::PointerBatchInfo before;std::uint32_t focused=0;
    Check(window.ReadGameUiEvents(world,0,journal.data(),journal.size(),&before,&focused)==window::PointerReadResult::Ok && focused,"initial Game event cursor");
    SDL_Event event{};event.type=SDL_EVENT_MOUSE_MOTION;event.motion.windowID=id;event.motion.x=40;event.motion.y=40;
    Check(SDL_PushEvent(&event),"inject native motion");
    event={};event.type=SDL_EVENT_MOUSE_BUTTON_DOWN;event.button.windowID=id;event.button.button=SDL_BUTTON_LEFT;
    event.button.x=40;event.button.y=40;Check(SDL_PushEvent(&event),"inject native down");
    event.type=SDL_EVENT_MOUSE_BUTTON_UP;Check(SDL_PushEvent(&event),"inject native up");
    Check(window.Pump(),"single WindowSDL3 pump");
    window::PointerBatchInfo batch;
    Check(window.ReadGameUiEvents(world,before.LatestSequence,journal.data(),journal.size(),&batch,&focused)==window::PointerReadResult::Ok,"copy routed Game UI events");
    std::vector<UiInput> inputs;
    for(std::uint32_t i=0;i<batch.EventCount;++i) {
        const auto& e=journal[i];if(e.WindowId!=id)continue;
        UiInput in;
        if(!ConvertWindowInput(e,viewport.InputScaleX,viewport.InputScaleY,in))continue;
        inputs.push_back(in);
    }
    UiUpdate update;update.Width=desc.Width;update.Height=desc.Height;update.DpRatio=desc.DpRatio;
    update.Inputs=inputs.data();update.InputCount=static_cast<std::uint32_t>(inputs.size());update.ElapsedSeconds=.016;
    Check(ui.Update(handle,update)==GameUiResult::Ok,"route native events to RmlUi");
    std::array<UiAction,128> actions;std::uint32_t count=0;std::uint64_t latest=0;
    Check(ui.Actions(handle,0,actions.data(),actions.size(),count,latest)==GameUiResult::Ok && count==1 &&
          std::string(actions[0].Element,actions[0].ElementBytes)=="resume","native click did not reach button");
    Check(window.SetGameTextInput(world,true) && SDL_TextInputActive(sdl),"Game text input did not start");
    Check(window.SetTextInputEnabled(lease,false) && SDL_TextInputActive(sdl),"Editor text input disabled the focused Game request");
    const auto textCursor=batch.LatestSequence;
    event={};event.type=SDL_EVENT_TEXT_INPUT;event.text.windowID=id;event.text.text="玩家";
    Check(SDL_PushEvent(&event) && window.Pump(),"native committed UTF-8 event");
    Check(window.ReadGameUiEvents(world,textCursor,journal.data(),journal.size(),&batch,&focused)==window::PointerReadResult::Ok,"Game text journal");
    bool textFound=false;for(std::uint32_t i=0;i<batch.EventCount;++i)
        if(journal[i].Kind==window::UiEventKind::TextInput && std::string(journal[i].Text.data(),journal[i].TextBytes)=="玩家")textFound=true;
    Check(textFound,"UTF-8 was not routed to Game");
    Check(window.ReadGameUiEvents({9,9},0,journal.data(),journal.size(),&batch,&focused)==window::PointerReadResult::Inactive,"cross-World input leak");
    Check(window.SetPanelLayout(world,window::GameViewIdentity,0,0,width,height,true,false) && window.Pump() && !SDL_TextInputActive(sdl),"unfocused Game retained native text input");
    const auto unfocusedCursor=batch.LatestSequence;
    Check(SDL_PushEvent(&event) && window.Pump(),"unfocused text fixture");
    Check(window.ReadGameUiEvents(world,unfocusedCursor,journal.data(),journal.size(),&batch,&focused)==window::PointerReadResult::Ok && !focused,"Game focus status");
    for(std::uint32_t i=0;i<batch.EventCount;++i)Check(journal[i].Kind!=window::UiEventKind::TextInput,"Editor text leaked into Game");
    Check(window.SetPanelLayout(world,window::GameViewIdentity,0,0,width,height,true,true),"restore Game focus");
    Check(window.SetGameTextInput(world,false),"disable Game text request");
    const auto draw=[&](std::uint64_t version) {
        UiFrameInfo info;Check(ui.Describe(handle,info)==GameUiResult::Ok,"native frame info");
        std::vector<render::UiVertex> vertices(info.Vertices);std::vector<std::uint32_t> indices(info.Indices);
        std::vector<render::UiBatch> batches(info.Batches);std::vector<render::UiTexture> textures(info.Textures);
        std::vector<std::uint8_t> pixels(info.PixelBytes);
        UiFrameBuffer out{vertices.data(),info.Vertices,indices.data(),info.Indices,batches.data(),info.Batches,
            textures.data(),info.Textures,pixels.data(),info.PixelBytes};
        Check(ui.Read(handle,info.Revision,out,info)==GameUiResult::Ok,"copy native UI frame");
        render::UiDrawData data{sizeof(data),info.Width,info.Height,vertices.data(),info.Vertices,indices.data(),info.Indices,
            batches.data(),info.Batches,textures.data(),info.Textures,pixels.data(),info.PixelBytes};
        Check(window.ReadTarget(world,target),"native target after layout");
        render::Frame frame;frame.Target.Kind=render::TargetKind::MacOSLayer;frame.Target.NativeSurface=target.NativeSurface;
        frame.Target.Identity=1;frame.Target.Version=version;frame.Target.Width=target.DrawableWidth;frame.Target.Height=target.DrawableHeight;
        frame.ClearRed=.04f;frame.ClearGreen=.06f;frame.ClearBlue=.1f;frame.Ui=&data;
        render::Ticket ticket;Check(renderer.Submit(frame,ticket)==render::Status::Ok,"native UI presentation");
        Check(renderer.Wait(ticket)==render::Status::Ok && renderer.Release(ticket)==render::Status::Ok,"native GPU retirement");
    };
    draw(1);
    Check(SDL_SetWindowSize(sdl,900,600) && window.Pump() && SDL_GetWindowSize(sdl,&width,&height),"resize native window");
    Check(window.SetPanelLayout(world,window::GameViewIdentity,0,0,width,height,true,true) && window.ReadTarget(world,target),"resize Game surface");
    viewport=FitWindowUiViewport(target.DrawableWidth,target.DrawableHeight,width,height);
    update.Width=target.DrawableWidth;update.Height=target.DrawableHeight;update.DpRatio=viewport.DpRatio;
    update.InputCount=0;update.Inputs=nullptr;
    Check(ui.Update(handle,update)==GameUiResult::Ok,"resize UI layout");draw(2);
    // At half design density, the button ends at logical x=100 rather
    // than x=200. Verify input in the very first update after the resize.
    update.DpRatio=FitUiDesignDensity(update.Width,update.Height,width*2,height*2);
    std::array<UiInput,6> clicks{};
    for(int i=0;i<2;++i) {
        clicks[i*3]={UiInputKind::Move,(i?90.f:150.f)*viewport.InputScaleX,20.f*viewport.InputScaleY};
        clicks[i*3+1].Kind=UiInputKind::Down;
        clicks[i*3+2].Kind=UiInputKind::Up;
    }
    update.Inputs=clicks.data();update.InputCount=clicks.size();
    const auto previous=latest;
    Check(ui.Update(handle,update)==GameUiResult::Ok &&
          ui.Actions(handle,previous,actions.data(),actions.size(),count,latest)==GameUiResult::Ok &&
          count==2 && std::string(actions[0].Element,actions[0].ElementBytes)!="resume" &&
          std::string(actions[1].Element,actions[1].ElementBytes)=="resume",
          "rescaled button must reject the old edge and accept the new edge");
    draw(3);
    Check(ui.Close(handle)==GameUiResult::Ok && ui.Load(desc,handle)==GameUiResult::Ok,"native close/reopen document");draw(4);
    if (std::getenv("TYE_TEST_GAME_UI_RESIZE_STRESS")) {
        const auto originalHeight=target.DrawableHeight;
        int previousHeight=originalHeight;
        unsigned changes=0;
        update.Inputs=nullptr;
        update.InputCount=0;
        // A second publication with unchanged bounds signals the end of a
        // drag. Pump alone is a passive refresh and can retain a scaled layer.
        for (int i=0;i<502;++i) {
            @autoreleasepool {
                const int offset=i>=500 ? 0 : 2+5*(50-std::abs(i%100-50));
                Check(window.SetPanelLayout(world,window::GameViewIdentity,0,offset,width,height-offset,true,true)
                      && window.Pump() && window.ReadTarget(world,target),"drag Game divider");
                if (previousHeight!=target.DrawableHeight) ++changes;
                previousHeight=target.DrawableHeight;
                update.Width=target.DrawableWidth;
                update.Height=target.DrawableHeight;
                update.DpRatio=FitWindowUiViewport(update.Width,update.Height,width,height-offset).DpRatio;
                Check(ui.Update(handle,update)==GameUiResult::Ok,"update Game UI during divider drag");
                draw(5+i);
            }
        }
        Check(changes>0 && previousHeight==originalHeight,"Game surface did not resize and recover");
        std::printf("game_panel_updates=500 drawable_changes_including_restore=%u\n",changes);
    }
    Check(renderer.Drain()==render::Status::Ok && renderer.CanRetire(),"native UI GPU drain");
    Check(window.CloseView(world,window::GameViewIdentity) && window.DetachUi(lease) && window.Shutdown(),"native viewport/lease/window teardown");
}
} // namespace
int main() {
    try {Run();std::puts("WindowSDL3 -> RmlUi click -> Metal Game viewport, resize, reopen and teardown passed");return 0;}
    catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}
}
