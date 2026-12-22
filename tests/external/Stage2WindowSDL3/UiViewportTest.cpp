#include <InputWindow/include/Support/tye/input_window/WindowInput.hpp>
#define SDL_MAIN_HANDLED
#include <SDL3/SDL.h>

#include <WindowSDL3/include/Interface/tye/window/WindowUiHostApi.hpp>
#include "../../../modules/launcher/WindowSDL3/base/WindowService.hpp"
#include <Input/base/InputWorld.hpp>

#include <array>
#include <cstdio>
#include <cstdlib>
#include <thread>

#define CHECK(expression) do { \
    if (!(expression)) { \
        std::fprintf(stderr, "check failed: %s at line %d: %s\n", \
                     #expression, __LINE__, SDL_GetError()); \
        std::abort(); \
    } \
} while (false)

int main() {
    using namespace tye::window;
    {
        WindowService closing(false);void* native=nullptr;std::uint64_t window=0,lease=0,request=0;
        CHECK(closing.AttachUi(native,window,lease));
        SDL_Event quit{};quit.type=SDL_EVENT_QUIT;CHECK(SDL_PushEvent(&quit) && closing.Pump());
        CHECK(!closing.ExitRequested() && closing.ReadExitRequest(lease,request) && request);
        const auto first=request;
        CHECK(!closing.ResolveExitRequest(lease+1,request,true) && !closing.ResolveExitRequest(lease,request+1,true));
        CHECK(closing.ResolveExitRequest(lease,request,false) && !closing.ExitRequested());
        quit.type=SDL_EVENT_WINDOW_CLOSE_REQUESTED;quit.window.windowID=window;
        CHECK(SDL_PushEvent(&quit) && closing.Pump() && closing.ReadExitRequest(lease,request) && request>first);
        CHECK(!closing.ResolveExitRequest(lease,first,true) && !closing.ExitRequested());
        const auto oldLease=lease;CHECK(closing.DetachUi(lease) && closing.AttachUi(native,window,lease));
        CHECK(lease!=oldLease && closing.ReadExitRequest(lease,request) && !request && !closing.ReadExitRequest(oldLease,request));
        quit.type=SDL_EVENT_QUIT;CHECK(SDL_PushEvent(&quit) && closing.Pump() && closing.ReadExitRequest(lease,request) && request>first);
        CHECK(closing.ResolveExitRequest(lease,request,true) && closing.ExitRequested() && !closing.ResolveExitRequest(lease,request,false));
        CHECK(closing.DetachUi(lease) && closing.Shutdown());
    }
    {
        WindowService routed(false);
        const WorldKey world{91,3};
        CHECK(routed.RegisterWorld(world) && routed.Activate(world) && routed.Pump());
        tye::input::InputWorld input(3);
        InputSnapshot snapshot{};tye::input::ActionFrame action{};
        const auto capture = [&](float look) {
            CHECK(routed.Read(world,snapshot) && tye::input_window::Capture(input,&snapshot) && input.Read(&action));
            CHECK(action.LookX==look);
        };
        capture(0);
        PresentationTarget target{};CHECK(routed.ReadTarget(world,target));
        const auto move = [&](float x,float y,float delta) {
            SDL_Event motion{};motion.type=SDL_EVENT_MOUSE_MOTION;
            motion.motion.windowID=static_cast<SDL_WindowID>(target.WindowId);
            motion.motion.x=x;motion.motion.y=y;motion.motion.xrel=delta;
            CHECK(SDL_PushEvent(&motion) && routed.Pump());
        };
        move(20,20,30);capture(30);
        void* native=nullptr;std::uint64_t window=0,routeLease=0;
        CHECK(routed.AttachUi(native,window,routeLease));
        capture(0);CHECK(snapshot.MouseTotalX==30);
        CHECK(routed.Pump());capture(0);
        CHECK(routed.OpenEmbeddedView(world,GameViewIdentity));
        CHECK(routed.SetPanelLayout(world,GameViewIdentity,0,0,100,100,true,true));
        capture(0);move(20,20,7);capture(7);CHECK(snapshot.MouseTotalX==37);
        // A surface replacement preserves the game cursor, including when it
        // happens between Capture calls without an intervening Pump.
        CHECK(routed.CloseView(world,GameViewIdentity));capture(0);
        CHECK(routed.OpenEmbeddedView(world,GameViewIdentity));
        CHECK(routed.SetPanelLayout(world,GameViewIdentity,0,0,100,100,true,true));capture(0);
        CHECK(routed.DetachUi(routeLease));capture(0);
        move(20,20,5);capture(5);CHECK(snapshot.MouseTotalX==42);
        CHECK(routed.AttachUi(native,window,routeLease));capture(0);
        CHECK(routed.SetPanelLayout(world,GameViewIdentity,0,0,100,100,true,true));
        move(20,20,-3);capture(-3);CHECK(snapshot.MouseTotalX==39);
        CHECK(routed.DetachUi(routeLease) && routed.Shutdown());
    }
    WindowService service(false);
    void* mainWindow = nullptr;
    std::uint64_t mainId = 0, lease = 0;
    CHECK(service.AttachUi(mainWindow, mainId, lease));
    CHECK(mainWindow && mainId && lease);
    std::array<void*, MaxUiViewports> windows{};
    std::array<std::uint64_t, MaxUiViewports> ids{};
    CHECK(!service.OpenUiViewport(lease + 1, "Panel", 5, 320, 240,
                                  0, windows[0], ids[0]));
    CHECK(!service.OpenUiViewport(lease, "Panel", 5, 320, 240,
                                  1u << 9, windows[0], ids[0]));
    for (std::size_t i = 0; i < windows.size(); ++i) {
        CHECK(service.OpenUiViewport(lease, "Panel", 5, 320, 240,
                                     0, windows[i], ids[i]));
        CHECK(windows[i] && ids[i] != mainId &&
              SDL_GetWindowFromID(static_cast<SDL_WindowID>(ids[i])) ==
                  windows[i]);
    }
    void* overflow = nullptr;
    std::uint64_t overflowId = 0;
    CHECK(!service.OpenUiViewport(lease, "Full", 4, 320, 240,
                                  0, overflow, overflowId));
    CHECK(!service.DetachUi(lease));
    std::array<WindowUiEvent, MaxUiEvents> events{};
    WindowUiEventBatch before{};
    CHECK(service.ReadUiEvents(0, events.data(), events.size(), before) ==
          UiEventReadResult::Ok);
    SDL_Event motion{};
    motion.type = SDL_EVENT_MOUSE_MOTION;
    motion.motion.windowID = static_cast<SDL_WindowID>(ids[0]);
    motion.motion.x = 17;
    motion.motion.y = 23;
    SDL_Event close{};
    close.type = SDL_EVENT_WINDOW_CLOSE_REQUESTED;
    close.window.windowID = static_cast<SDL_WindowID>(ids[0]);
    CHECK(SDL_PushEvent(&motion) && SDL_PushEvent(&close) && service.Pump());
    WindowUiEventBatch after{};
    CHECK(service.ReadUiEvents(before.LatestSequence, events.data(),
                                events.size(), after) == UiEventReadResult::Ok);
    bool sawMove = false, sawClose = false;
    for (std::uint32_t i = 0; i < after.EventCount; ++i) {
        if (events[i].WindowId != ids[0]) continue;
        sawMove |= events[i].Kind == UiEventKind::MouseMove &&
            events[i].X == 17 && events[i].Y == 23;
        sawClose |= events[i].Kind == UiEventKind::Close;
    }
    CHECK(sawMove && sawClose && !service.ExitRequested());
    bool rejectedOffMain = false;
    std::thread wrongThread([&] {
        void* rejected = nullptr;
        std::uint64_t rejectedId = 0;
        rejectedOffMain =
            !service.OpenUiViewport(lease, "Wrong", 5, 320, 240,
                                    0, rejected, rejectedId) &&
            !service.CloseUiViewport(lease, ids[0]);
    });
    wrongThread.join();
    CHECK(rejectedOffMain);
    for (auto id : ids) {
        CHECK(!service.CloseUiViewport(lease + 1, id));
        CHECK(service.CloseUiViewport(lease, id));
        CHECK(!service.CloseUiViewport(lease, id));
    }
    CHECK(service.OpenUiViewport(lease, "Again", 5, 320, 240,
                                 0, overflow, overflowId));
    CHECK(service.CloseUiViewport(lease, overflowId));
    CHECK(service.DetachUi(lease));
    CHECK(service.Shutdown());
}
