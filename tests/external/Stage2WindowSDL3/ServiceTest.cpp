#define SDL_MAIN_HANDLED
#include <SDL3/SDL.h>

#include <WindowSDL3/include/Interface/tye/window/WindowSDL3Api.hpp>
#include "../../../modules/launcher/WindowSDL3/base/WindowService.hpp"

#include <atomic>
#include <array>
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <exception>
#include <limits>
#include <thread>
#include <vector>

#define CHECK(expression) do { \
    if (!(expression)) { \
        std::fprintf(stderr, "check failed: %s at line %d\n", #expression, __LINE__); \
        std::abort(); \
    } \
} while (false)

int main() {
    using namespace tye::window;
    CHECK(unsetenv("TYE_STAGE2_EMBEDDED_EDITOR") == 0);
    static_assert(MouseRightButton == SDL_BUTTON_MASK(SDL_BUTTON_RIGHT));
    std::atomic<bool> rejectedOffMain{false};
    std::thread wrongConstructor([&] {
        try {
            WindowService invalid(false);
        } catch (const std::exception&) {
            rejectedOffMain = true;
        }
    });
    wrongConstructor.join();
    CHECK(rejectedOffMain);

    // A normal visible request must still obey process-wide silent startup.
    CHECK(setenv("TYE_SILENT_STARTUP", "1", 1) == 0);
    {
        WindowService quiet(true);
        void* native = nullptr;
        std::uint64_t id = 0, lease = 0;
        CHECK(quiet.AttachUi(native, id, lease));
        auto* window = static_cast<SDL_Window*>(native);
        CHECK(window && (SDL_GetWindowFlags(window) & SDL_WINDOW_HIDDEN));
        CHECK(quiet.RegisterWorld({87, 1}) && quiet.Activate({87, 1}));
        CHECK(quiet.OpenView({87, 1}, 7, "Silent view", 11, 320, 240));
        InputSnapshot view{};
        CHECK(quiet.ReadView({87, 1}, 7, view));
        PresentationTarget target{};
        CHECK(quiet.ReadViewTarget({87, 1}, 7, target));
        auto* child = SDL_GetWindowFromID(static_cast<SDL_WindowID>(target.WindowId));
        CHECK(child && (SDL_GetWindowFlags(child) & SDL_WINDOW_HIDDEN));
        CHECK(quiet.Pump() && SDL_GetKeyboardFocus() != window && SDL_GetKeyboardFocus() != child);
        CHECK(quiet.DetachUi(lease) && quiet.Shutdown());
    }

    {
        WindowService documents(false);
        const WorldKey first{81, 3}, second{82, 7};
        void* native = nullptr;
        std::uint64_t id = 0, lease = 0;
        CHECK(documents.AttachUi(native, id, lease));
        CHECK(documents.RegisterWorld(first) && documents.RegisterWorld(second));
        CHECK(!documents.SelectUiWorld(lease + 1, first) &&
            !documents.SelectUiWorld(lease, {99, 1}));
        CHECK(documents.SelectUiWorld(lease, first));
        CHECK(documents.OpenEmbeddedView(first, 1) && documents.OpenEmbeddedView(first, 2));
        CHECK(documents.SetPanelLayout(first, 2, 0, 0, 100, 100, true, true));
        PresentationTarget before{}, after{};
        CHECK(documents.ReadViewTarget(first, 2, before));
        CHECK(documents.SelectUiWorld(lease, second) &&
            !documents.ReadViewTarget(first, 2, after));
        CHECK(documents.OpenEmbeddedView(second, 1) && documents.OpenEmbeddedView(second, 2));
        CHECK(documents.SetPanelLayout(second, 2, 0, 0, 100, 100, true, true) &&
            documents.ReadViewTarget(second, 2, after) && before.WindowId == after.WindowId);
        CHECK(documents.SelectUiWorld(lease, first) &&
            documents.OpenEmbeddedView(first, 1) && documents.OpenEmbeddedView(first, 2));
        CHECK(documents.SetPanelLayout(first,2,0,0,100,100,true,true) && documents.ReadViewTarget(first,2,before));
        // A retirement commit may follow the last Static event pump. The
        // remaining World can request its pair before the next pump sweeps
        // the old native targets; no retired owner may block its identities.
        CHECK(documents.UnregisterWorld(first) && documents.EnsureActive(second));
        InputSnapshot remainingInput{};CHECK(documents.Read(second,remainingInput));
        CHECK(documents.OpenEmbeddedView(second,1) && documents.OpenEmbeddedView(second,2) &&
            documents.SetPanelLayout(second,2,0,0,100,100,true,true) && documents.ReadViewTarget(second,2,after) &&
            after.SurfaceIdentity!=before.SurfaceIdentity);
        CHECK(documents.DetachUi(lease) && documents.Shutdown());
    }
    WindowService service(false);
    const WorldKey first{1, 1};
    const WorldKey second{2, 1};
    CHECK(service.RegisterWorld(first));
    InputSnapshot initial{};
    CHECK(service.Read(first, initial));
    CHECK(service.Activate(first));
    CHECK(service.RegisterWorld(first));
    CHECK(service.RegisterWorld(second));
    CHECK(!service.Activate({99, 1}));
    CHECK(!service.EnsureActive({99, 1}));
    CHECK((service.BoundWorlds() == std::vector<WorldKey>{first, second}));
    std::array<std::uint8_t, 2> source{};
    const auto queue = [&](WorldKey owner, std::uint64_t identity,
                           PresentationAction action = PresentationAction::Present) {
        source = {static_cast<std::uint8_t>(identity),
                  static_cast<std::uint8_t>(action == PresentationAction::Close)};
        return service.QueuePresentation(owner, identity, action,
                                         source.data(), source.size());
    };
    CHECK(service.Pump());
    CHECK(!queue(second, GameViewIdentity));
    CHECK(queue(first, GameViewIdentity));
    CHECK(!queue(first, GameViewIdentity));
    CHECK(service.Pump());
    const auto beforePumpRequest = service.TakePresentations();
    CHECK(beforePumpRequest.Count == 1 &&
          beforePumpRequest.Requests[0].Owner == first &&
          beforePumpRequest.Requests[0].ViewIdentity == GameViewIdentity &&
          beforePumpRequest.Requests[0].Source[0] == GameViewIdentity);
    CHECK(service.TakePresentations().Count == 0);

    PresentationTarget target{};
    CHECK(service.ReadTarget(first, target));
    CHECK(target.Platform == SurfacePlatform::MacOS);
    CHECK(target.NativeSurface != nullptr);
    CHECK(target.WindowId != 0);
    CHECK(target.DrawableWidth > 0 && target.DrawableHeight > 0);
    const auto initialWidth = target.DrawableWidth;
    SDL_Window* osWindow = SDL_GetWindowFromID(
        static_cast<SDL_WindowID>(target.WindowId));
    CHECK(osWindow != nullptr);
    CHECK(SDL_GetWindowFlags(osWindow) & SDL_WINDOW_HIGH_PIXEL_DENSITY);
    int mainLogicalWidth = 0, mainLogicalHeight = 0;
    int mainPixelWidth = 0, mainPixelHeight = 0;
    CHECK(SDL_GetWindowSize(osWindow, &mainLogicalWidth, &mainLogicalHeight));
    CHECK(SDL_GetWindowSizeInPixels(osWindow, &mainPixelWidth, &mainPixelHeight));
    CHECK(target.DrawableWidth == mainPixelWidth &&
          target.DrawableHeight == mainPixelHeight);
    const float mainPixelDensity = SDL_GetWindowPixelDensity(osWindow);
    if (mainPixelDensity > 1.01f)
        CHECK(mainPixelWidth > mainLogicalWidth &&
              mainPixelHeight > mainLogicalHeight);
    CHECK(SDL_SetWindowSize(osWindow, 840, 540));
    CHECK(service.Pump());
    CHECK(service.ReadTarget(first, target));
    CHECK(target.DrawableWidth > 0 && target.DrawableWidth != initialWidth);
    CHECK(!service.ReadTarget(second, target));
    CHECK(service.EnsureActive(second));
    InputSnapshot input{};
    CHECK(service.Read(first, input));
    CHECK(!service.Read(second, input));

    std::atomic<bool> wrongThreadRejected{false};
    CHECK(queue(first, GameViewIdentity));
    std::thread wrongThread([&] {
        PresentationTarget borrowed{};
        wrongThreadRejected = !service.Pump() &&
                              !service.ReadTarget(first, borrowed) &&
                              !queue(first, GameViewIdentity) &&
                              service.TakePresentations().Count == 0 &&
                              !service.Shutdown();
    });
    wrongThread.join();
    CHECK(wrongThreadRejected);
    source.fill(0xff);
    const auto mainRequest = service.TakePresentations();
    CHECK(mainRequest.Count == 1 &&
          mainRequest.Requests[0].Owner == first &&
          mainRequest.Requests[0].ViewIdentity == GameViewIdentity &&
          mainRequest.Requests[0].Action == PresentationAction::Present &&
          mainRequest.Requests[0].SourceBytes == 2 &&
          mainRequest.Requests[0].Source[0] == GameViewIdentity &&
          mainRequest.Requests[0].Source[1] == 0);
    CHECK(service.TakePresentations().Count == 0);
    std::array<std::uint8_t, 64> maximumSource{};
    maximumSource.fill(0x3c);
    maximumSource.back() = 0xd7;
    CHECK(service.QueuePresentation(first, GameViewIdentity,
                                    PresentationAction::Present,
                                    maximumSource.data(), maximumSource.size()));
    maximumSource.fill(0);
    const auto maximumRequest = service.TakePresentations();
    CHECK(maximumRequest.Count == 1 &&
          maximumRequest.Requests[0].SourceBytes == 64 &&
          maximumRequest.Requests[0].Source.front() == 0x3c &&
          maximumRequest.Requests[0].Source.back() == 0xd7);

    SDL_Event foreignKey{};
    foreignKey.type = SDL_EVENT_KEY_DOWN;
    foreignKey.key.windowID = static_cast<SDL_WindowID>(target.WindowId + 1000);
    foreignKey.key.scancode = SDL_SCANCODE_S;
    CHECK(SDL_PushEvent(&foreignKey));
    SDL_Event key{};
    key.type = SDL_EVENT_KEY_DOWN;
    key.key.windowID = static_cast<SDL_WindowID>(target.WindowId);
    key.key.scancode = SDL_SCANCODE_W;
    CHECK(SDL_PushEvent(&key));
    SDL_Event mouse{};
    mouse.type = SDL_EVENT_MOUSE_MOTION;
    mouse.motion.windowID = static_cast<SDL_WindowID>(target.WindowId);
    mouse.motion.xrel = 7.0f;
    mouse.motion.yrel = -4.0f;
    CHECK(SDL_PushEvent(&mouse));
    CHECK(service.Pump());

    CHECK(service.Read(first, input));
    CHECK(input.Keys & KeyForward);
    CHECK(!(input.Keys & KeyBackward));
    CHECK(input.MouseDeltaX == 7 && input.MouseDeltaY == -4);
    CHECK(input.MouseTotalX == 7 && input.MouseTotalY == -4);
    CHECK(input.Sequence >= 2);
    CHECK(!service.Read(second, input));

    CHECK(!service.OpenView(second, 2, "World", 5, 640, 480));
    CHECK(!service.OpenView(first, GameViewIdentity, "World", 5, 640, 480));
    CHECK(service.OpenView(first, 2, "World", 5, 640, 480));
    CHECK(service.OpenView(first, 2, "World", 5, 640, 480));
    PresentationTarget worldTarget{};
    CHECK(service.ReadViewTarget(first, 2, worldTarget) &&
          worldTarget.NativeSurface && worldTarget.WindowId != target.WindowId);
    auto* worldWindow = SDL_GetWindowFromID(
        static_cast<SDL_WindowID>(worldTarget.WindowId));
    CHECK(worldWindow &&
          (SDL_GetWindowFlags(worldWindow) & SDL_WINDOW_HIGH_PIXEL_DENSITY));
    auto* uiDevice = SDL_CreateGPUDevice(SDL_GPU_SHADERFORMAT_MSL, false, "metal");
    CHECK(worldWindow && uiDevice &&
          SDL_ClaimWindowForGPUDevice(uiDevice, worldWindow));
    SDL_ReleaseWindowFromGPUDevice(uiDevice, worldWindow);
    SDL_DestroyGPUDevice(uiDevice);
    CHECK(service.ReadViewTarget(first, 2, worldTarget) &&
          worldTarget.NativeSurface);
    CHECK(!service.ReadViewTarget(second, 2, worldTarget));
    // Reproduce the Host's legal order: World queues before the Static event
    // pump, then Game queues. Only TakePresentations consumes either request.
    CHECK(queue(first, 2));
    CHECK(service.Pump());
    CHECK(!queue(first, 2));
    CHECK(queue(first, GameViewIdentity));
    const auto interleaved = service.TakePresentations();
    CHECK(interleaved.Count == 2 &&
          interleaved.Requests[0].ViewIdentity == 2 &&
          interleaved.Requests[0].Source[0] == 2 &&
          interleaved.Requests[1].ViewIdentity == GameViewIdentity &&
          interleaved.Requests[1].Source[0] == GameViewIdentity);
    CHECK(service.TakePresentations().Count == 0);
    for (std::uint64_t identity = 3;
         identity <= MaxAdditionalWindows + 1; ++identity)
        CHECK(service.OpenView(first, identity, "Extra", 5, 320, 240));
    CHECK(!service.OpenView(first, MaxAdditionalWindows + 2,
                            "Overflow", 8, 320, 240));
    CHECK(!queue(second, 2));
    CHECK(!queue(first, MaxAdditionalWindows + 2));
    CHECK(!queue(first, GameViewIdentity, PresentationAction::Close));
    CHECK(!queue(first, 2, static_cast<PresentationAction>(255)));
    CHECK(!service.QueuePresentation(first, 2, PresentationAction::Present,
                                     nullptr, source.size()));
    CHECK(!service.QueuePresentation(first, 2, PresentationAction::Present,
                                     source.data(), 0));
    std::array<std::uint8_t, 65> oversized{};
    CHECK(!service.QueuePresentation(first, 2, PresentationAction::Present,
                                     oversized.data(), oversized.size()));
    CHECK(queue(first, GameViewIdentity));
    for (std::uint64_t identity = 2;
         identity <= MaxAdditionalWindows + 1; ++identity)
        CHECK(queue(first, identity));
    CHECK(!queue(first, 2));
    source.fill(0xff);
    const auto full = service.TakePresentations();
    CHECK(full.Count == MaxAdditionalWindows + 1);
    for (std::uint32_t i = 0; i < full.Count; ++i)
        CHECK(full.Requests[i].Owner == first &&
              full.Requests[i].ViewIdentity == i + 1 &&
              full.Requests[i].Action == PresentationAction::Present &&
              full.Requests[i].SourceBytes == 2 &&
              full.Requests[i].Source[0] == i + 1 &&
              full.Requests[i].Source[1] == 0);
    CHECK(service.UnregisterWorld(first));
    CHECK((service.BoundWorlds() == std::vector<WorldKey>{first, second}));
    CHECK(service.ReadViewTarget(first, 2, worldTarget));
    SDL_Event worldKey{};
    worldKey.type = SDL_EVENT_KEY_DOWN;
    worldKey.key.windowID = static_cast<SDL_WindowID>(worldTarget.WindowId);
    worldKey.key.scancode = SDL_SCANCODE_S;
    CHECK(SDL_PushEvent(&worldKey));
    CHECK(service.Pump());
    InputSnapshot worldInput{};
    CHECK(service.ReadView(first, 2, worldInput) &&
          (worldInput.Keys & KeyBackward) &&
          !(worldInput.Keys & KeyForward));
    CHECK(service.Read(first, input) && (input.Keys & KeyForward) &&
          !(input.Keys & KeyBackward) &&
          input.MouseDeltaX == 0 && input.MouseDeltaY == 0 &&
          input.MouseTotalX == 7 && input.MouseTotalY == -4);
    SDL_Event worldRightDown{};
    worldRightDown.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    worldRightDown.button.windowID =
        static_cast<SDL_WindowID>(worldTarget.WindowId);
    worldRightDown.button.button = SDL_BUTTON_RIGHT;
    SDL_Event worldRightMotion{};
    worldRightMotion.type = SDL_EVENT_MOUSE_MOTION;
    worldRightMotion.motion.windowID =
        static_cast<SDL_WindowID>(worldTarget.WindowId);
    worldRightMotion.motion.xrel = 4;
    worldRightMotion.motion.yrel = 2;
    SDL_Event worldRightUp = worldRightDown;
    worldRightUp.type = SDL_EVENT_MOUSE_BUTTON_UP;
    CHECK(SDL_PushEvent(&worldRightDown) &&
          SDL_PushEvent(&worldRightMotion) &&
          SDL_PushEvent(&worldRightUp) && service.Pump());
    CHECK(service.ReadView(first, 2, worldInput) &&
          worldInput.MouseButtons == 0 &&
          worldInput.MouseTotalX == 4 && worldInput.MouseTotalY == 2 &&
          worldInput.MouseRightDragTotalX == 4 &&
          worldInput.MouseRightDragTotalY == 2);
    CHECK(service.Read(first, input) &&
          input.MouseTotalX == 7 && input.MouseTotalY == -4 &&
          input.MouseRightDragTotalX == 0 &&
          input.MouseRightDragTotalY == 0);
    SDL_Event worldClose{};
    worldClose.type = SDL_EVENT_WINDOW_CLOSE_REQUESTED;
    worldClose.window.windowID = static_cast<SDL_WindowID>(worldTarget.WindowId);
    CHECK(SDL_PushEvent(&worldClose));
    CHECK(service.Pump());
    CHECK(service.ReadView(first, 2, worldInput) && worldInput.QuitRequested == 1);
    CHECK(service.Read(first, input) && input.QuitRequested == 0);
    CHECK(!service.ExitRequested());
    CHECK(queue(first, GameViewIdentity));
    CHECK(queue(first, 2, PresentationAction::Close));
    CHECK(queue(first, 3));
    source.fill(0xff);
    const auto closing = service.TakePresentations();
    CHECK(closing.Count == 3 &&
          closing.Requests[0].ViewIdentity == GameViewIdentity &&
          closing.Requests[1].ViewIdentity == 2 &&
          closing.Requests[1].Action == PresentationAction::Close &&
          closing.Requests[1].SourceBytes == 2 &&
          closing.Requests[1].Source[0] == 2 &&
          closing.Requests[1].Source[1] == 1 &&
          closing.Requests[2].ViewIdentity == 3);
    CHECK(queue(first, GameViewIdentity));
    CHECK(queue(first, 2));
    CHECK(queue(first, 3));
    CHECK(service.CloseView(first, 2) &&
          !service.ReadViewTarget(first, 2, worldTarget) &&
          !service.ReadView(first, 2, worldInput));
    const auto afterClose = service.TakePresentations();
    CHECK(afterClose.Count == 2 &&
          afterClose.Requests[0].ViewIdentity == GameViewIdentity &&
          afterClose.Requests[1].ViewIdentity == 3);

    std::array<PointerEvent, MaxPointerEvents> pointerEvents{};
    PointerBatchInfo pointerInfo{};
    CHECK(service.ReadPointerEvents(first, 0, pointerEvents.data(),
                                    pointerEvents.size(), &pointerInfo) ==
          PointerReadResult::Ok);
    CHECK(pointerInfo.EventCount == 1 &&
          pointerEvents[0].Kind == PointerEventKind::Move &&
          pointerEvents[0].X == 0 && pointerEvents[0].Y == 0 &&
          pointerInfo.ViewportWidth > 0 && pointerInfo.ViewportHeight > 0);
    const auto moveSequence = pointerEvents[0].Sequence;
    SDL_Event click{};
    click.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    click.button.windowID = static_cast<SDL_WindowID>(target.WindowId);
    click.button.button = SDL_BUTTON_LEFT;
    click.button.x = 32;
    click.button.y = 48;
    CHECK(SDL_PushEvent(&click));
    CHECK(service.Pump());
    CHECK(service.ReadPointerEvents(first, moveSequence, pointerEvents.data(),
                                    pointerEvents.size(), &pointerInfo) ==
          PointerReadResult::Ok);
    CHECK(pointerInfo.EventCount == 1 &&
          pointerEvents[0].Kind == PointerEventKind::Down &&
          pointerEvents[0].Button == SDL_BUTTON_LEFT &&
          pointerEvents[0].X == 32 && pointerEvents[0].Y == 48);
    PointerEvent copy{};
    PointerBatchInfo copyInfo{};
    CHECK(service.ReadPointerEvents(first, moveSequence, &copy, 1, &copyInfo) ==
          PointerReadResult::Ok);
    CHECK(copy.Sequence == pointerEvents[0].Sequence &&
          copyInfo.EventCount == 1);
    copy.Sequence = 999;
    CHECK(service.ReadPointerEvents(first, 0, &copy, 1, &copyInfo) ==
          PointerReadResult::Full);
    CHECK(copy.Sequence == 999 && copyInfo.EventCount == 2);

    CHECK(service.Activate(second));
    CHECK(service.Read(second, input) && input.Keys == 0 &&
          input.MouseButtons == 0 && input.MouseDeltaX == 0 &&
          input.MouseDeltaY == 0 && input.MouseTotalX == 0 &&
          input.MouseTotalY == 0 && input.MouseRightDragTotalX == 0 &&
          input.MouseRightDragTotalY == 0);
    SDL_Event rightDown{};
    rightDown.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    rightDown.button.windowID = static_cast<SDL_WindowID>(target.WindowId);
    rightDown.button.button = SDL_BUTTON_RIGHT;
    rightDown.button.x = 12;
    rightDown.button.y = 20;
    SDL_Event rightMotion{};
    rightMotion.type = SDL_EVENT_MOUSE_MOTION;
    rightMotion.motion.windowID = static_cast<SDL_WindowID>(target.WindowId);
    rightMotion.motion.x = 15;
    rightMotion.motion.y = 25;
    rightMotion.motion.xrel = 3;
    rightMotion.motion.yrel = 5;
    SDL_Event rightUp = rightDown;
    rightUp.type = SDL_EVENT_MOUSE_BUTTON_UP;
    CHECK(SDL_PushEvent(&rightDown) && SDL_PushEvent(&rightMotion) &&
          SDL_PushEvent(&rightUp) && service.Pump());
    CHECK(service.Read(second, input) && input.MouseButtons == 0 &&
          input.MouseTotalX == 3 && input.MouseTotalY == 5 &&
          input.MouseRightDragTotalX == 3 &&
          input.MouseRightDragTotalY == 5);
    const auto switchedSequence = input.Sequence;
    CHECK(service.Activate(first));
    CHECK(service.Read(first, input) && input.Sequence == switchedSequence &&
          input.Keys == 0 && input.MouseButtons == 0 &&
          input.MouseDeltaX == 0 && input.MouseDeltaY == 0 &&
          input.MouseTotalX == 7 && input.MouseTotalY == -4 &&
          input.MouseRightDragTotalX == 0 &&
          input.MouseRightDragTotalY == 0);
    CHECK(service.Activate(second));
    CHECK(service.Read(second, input) && input.Sequence == switchedSequence &&
          input.Keys == 0 && input.MouseButtons == 0 &&
          input.MouseDeltaX == 0 && input.MouseDeltaY == 0 &&
          input.MouseTotalX == 3 && input.MouseTotalY == 5 &&
          input.MouseRightDragTotalX == 3 &&
          input.MouseRightDragTotalY == 5);
    CHECK(!queue(first, GameViewIdentity));
    CHECK(!queue(first, 3));
    CHECK(queue(second, GameViewIdentity));
    const auto secondWorldRequest = service.TakePresentations();
    CHECK(secondWorldRequest.Count == 1 &&
          secondWorldRequest.Requests[0].Owner == second &&
          secondWorldRequest.Requests[0].ViewIdentity == GameViewIdentity);
    CHECK(service.Activate(first));
    CHECK(queue(first, 3));
    CHECK(service.Activate(second));
    CHECK(service.TakePresentations().Count == 0);
    CHECK(queue(second, GameViewIdentity));
    const auto resumedSecondWorld = service.TakePresentations();
    CHECK(resumedSecondWorld.Count == 1 &&
          resumedSecondWorld.Requests[0].Owner == second);
    CHECK(service.Activate(first));

    CHECK(service.Read(first, input));
    const auto beforePause = input.Sequence;
    CHECK(queue(first, GameViewIdentity));
    CHECK(service.Pause(true));
    CHECK(service.Pump());
    CHECK(service.TakePresentations().Count == 0);
    CHECK(!service.Read(first, input));
    CHECK(!service.ReadTarget(first, target));
    CHECK(!service.Activate(second));
    CHECK(service.Pause(false));
    CHECK(service.Read(first, input));
    CHECK(input.Sequence == beforePause);

    CHECK(queue(first, 3));
    CHECK(service.UnregisterWorld(first));
    CHECK((service.BoundWorlds() == std::vector<WorldKey>{second}));
    CHECK(service.TakePresentations().Count == 0);
    CHECK(!queue(first, 3));
    CHECK(service.Activate(second));
    CHECK(service.ReadPointerEvents(first, 0, pointerEvents.data(),
                                    pointerEvents.size(), &pointerInfo) ==
          PointerReadResult::Inactive);
    CHECK(service.ReadPointerEvents(second, 0, pointerEvents.data(),
                                    pointerEvents.size(), &pointerInfo) ==
          PointerReadResult::Ok && pointerInfo.EventCount == 0);
    CHECK(!service.Read(first, input));
    CHECK(service.Read(second, input));
    CHECK(queue(second, GameViewIdentity));
    CHECK(service.TakePresentations().Count == 1);
    click.button.x = 55;
    click.button.y = 66;
    CHECK(SDL_PushEvent(&click));
    CHECK(service.Pump());
    CHECK(service.ReadPointerEvents(second, 0, pointerEvents.data(),
                                    pointerEvents.size(), &pointerInfo) ==
          PointerReadResult::Ok && pointerInfo.EventCount == 1 &&
          pointerEvents[0].X == 55 && pointerEvents[0].Y == 66);
    service.Forget(first);
    CHECK(service.Read(second, input));
    service.Forget(second);
    CHECK(!service.Read(second, input));
    CHECK(service.BoundWorlds().empty());

    CHECK(!service.Activate(first));
    CHECK(!queue(first, GameViewIdentity));
    CHECK(service.RegisterWorld(first));
    CHECK(service.ReadPointerEvents(first, moveSequence, pointerEvents.data(),
                                    pointerEvents.size(), &pointerInfo) ==
          PointerReadResult::Overrun);
    for (std::uint32_t i = 0; i <= MaxPointerEvents; ++i) {
        SDL_Event move{};
        move.type = SDL_EVENT_MOUSE_MOTION;
        move.motion.windowID = static_cast<SDL_WindowID>(target.WindowId);
        move.motion.x = static_cast<float>(i);
        move.motion.y = 8;
        CHECK(SDL_PushEvent(&move));
    }
    CHECK(service.Pump());
    CHECK(service.ReadPointerEvents(first, 0, pointerEvents.data(),
                                    pointerEvents.size(), &pointerInfo) ==
          PointerReadResult::Overrun);
    CHECK(pointerInfo.EventCount == MaxPointerEvents);
    const auto resumeSequence = pointerInfo.LatestSequence;
    CHECK(service.ReadPointerEvents(first, resumeSequence, pointerEvents.data(),
                                    pointerEvents.size(), &pointerInfo) ==
          PointerReadResult::Ok && pointerInfo.EventCount == 0);
    SDL_Event quit{};
    quit.type = SDL_EVENT_QUIT;
    CHECK(SDL_PushEvent(&quit));
    CHECK(service.Pump());
    CHECK(service.Read(first, input));
    CHECK(input.QuitRequested == 1);
    CHECK(service.ExitRequested());
    CHECK(service.UnregisterWorld(first));
    CHECK(!queue(first, GameViewIdentity));
    CHECK(service.RegisterWorld(first));
    CHECK(queue(first, GameViewIdentity));
    CHECK(service.Shutdown());
    CHECK(service.TakePresentations().Count == 0);
    CHECK(service.BoundWorlds().empty());
    CHECK(!service.Pump());
    CHECK(!service.Read(first, input));
    CHECK(!service.Activate(first));

    WindowService mainClose(false);
    CHECK(mainClose.RegisterWorld(first));
    CHECK(!mainClose.ExitRequested());
    PresentationTarget mainCloseTarget{};
    CHECK(mainClose.ReadTarget(first, mainCloseTarget));
    SDL_Event closeMain{};
    closeMain.type = SDL_EVENT_WINDOW_CLOSE_REQUESTED;
    closeMain.window.windowID =
        static_cast<SDL_WindowID>(mainCloseTarget.WindowId);
    CHECK(SDL_PushEvent(&closeMain) && mainClose.Pump());
    CHECK(mainClose.ExitRequested());
    CHECK(mainClose.Pump() && mainClose.ExitRequested());
    CHECK(mainClose.Shutdown());

    WindowService embedded(false);
    CHECK(embedded.RegisterWorld(first));
    CHECK(embedded.Activate(first));
    CHECK(embedded.Pump());
    PresentationTarget narrowTarget{};
    CHECK(embedded.ReadTarget(first, narrowTarget));
    CHECK(RootMetalLayerVisible(narrowTarget.NativeSurface));
    auto* narrowWindow = SDL_GetWindowFromID(
        static_cast<SDL_WindowID>(narrowTarget.WindowId));
    CHECK(narrowWindow != nullptr);
    int priorMinimumWidth = 0, priorMinimumHeight = 0;
    CHECK(SDL_GetWindowMinimumSize(narrowWindow, &priorMinimumWidth,
                                    &priorMinimumHeight));
    CHECK(SDL_SetWindowSize(narrowWindow, 640, 480));
    int logicalWidth = 0, logicalHeight = 0;
    CHECK(SDL_GetWindowSize(narrowWindow, &logicalWidth, &logicalHeight) &&
          logicalWidth < 800 && logicalHeight < 600);
    void* borrowedWindow = nullptr;
    std::uint64_t borrowedId = 0, uiLease = 0;
    CHECK(!embedded.BorrowMainWindow(borrowedWindow, borrowedId));
    CHECK(embedded.AttachUi(borrowedWindow, borrowedId, uiLease));
    CHECK(borrowedWindow && borrowedId && uiLease);
    CHECK(embedded.IsUiAttached());
    CHECK(!RootMetalLayerVisible(narrowTarget.NativeSurface));
    PresentationTarget noRootFallback{};
    CHECK(!embedded.ReadViewTarget(first, GameViewIdentity, noRootFallback));
    int uiMinimumWidth = 0, uiMinimumHeight = 0;
    CHECK(SDL_GetWindowMinimumSize(narrowWindow, &uiMinimumWidth,
                                    &uiMinimumHeight) &&
          uiMinimumWidth >= 800 && uiMinimumHeight >= 600);
    CHECK(SDL_GetWindowSize(narrowWindow, &logicalWidth, &logicalHeight) &&
          logicalWidth >= 800 && logicalHeight >= 600);
    CHECK(SDL_SetWindowSize(narrowWindow, 640, 480));
    CHECK(SDL_GetWindowSize(narrowWindow, &logicalWidth, &logicalHeight) &&
          logicalWidth >= 800 && logicalHeight >= 600);
    void* duplicateWindow = nullptr;
    std::uint64_t duplicateId = 0, duplicateLease = 0;
    CHECK(!embedded.AttachUi(duplicateWindow, duplicateId, duplicateLease));
    CHECK(embedded.BorrowMainWindow(borrowedWindow, borrowedId));
    CHECK(!SDL_TextInputActive(narrowWindow));
    CHECK(!embedded.SetTextInputEnabled(0, true));
    CHECK(!embedded.SetTextInputEnabled(uiLease + 1, true));
    CHECK(embedded.SetTextInputEnabled(uiLease, true));
    CHECK(SDL_TextInputActive(narrowWindow));
    CHECK(embedded.SetTextInputEnabled(uiLease, true));
    CHECK(embedded.SetTextInputEnabled(uiLease, false));
    CHECK(!SDL_TextInputActive(narrowWindow));
    CHECK(borrowedWindow && borrowedId && !embedded.Pause(true) &&
          !embedded.Shutdown());
    CHECK(embedded.BeginQuiesce());
    CHECK(embedded.BeginQuiesce());
    CHECK(!embedded.BorrowMainWindow(borrowedWindow, borrowedId));
    CHECK(!embedded.AttachUi(duplicateWindow, duplicateId, duplicateLease));
    CHECK(!embedded.SetTextInputEnabled(uiLease, true));
    CHECK(!embedded.RegisterWorld(second));
    CHECK(!embedded.OpenEmbeddedView(first, GameViewIdentity));
    CHECK(!embedded.Shutdown());
    CHECK(embedded.Pause(false)); // Abort restores business with the lease intact.
    CHECK(embedded.BorrowMainWindow(borrowedWindow, borrowedId));
    CHECK(embedded.SetTextInputEnabled(uiLease, true));
    CHECK(SDL_TextInputActive(narrowWindow));
    std::atomic<bool> leaseWrongThreadRejected{false};
    std::thread leaseWrongThread([&] {
        void* wrongWindow = nullptr;
        std::uint64_t wrongId = 0, wrongLease = 0;
        leaseWrongThreadRejected =
            !embedded.BorrowMainWindow(wrongWindow, wrongId) &&
            !embedded.AttachUi(wrongWindow, wrongId, wrongLease) &&
            !embedded.SetTextInputEnabled(uiLease, false) &&
            !embedded.DetachUi(uiLease);
    });
    leaseWrongThread.join();
    CHECK(leaseWrongThreadRejected);
    auto* embeddedWindow = static_cast<SDL_Window*>(borrowedWindow);
    auto* embeddedUiDevice = SDL_CreateGPUDevice(SDL_GPU_SHADERFORMAT_MSL,
                                                 false, "metal");
    CHECK(embeddedUiDevice &&
          SDL_ClaimWindowForGPUDevice(embeddedUiDevice, embeddedWindow));
    CHECK(embedded.OpenEmbeddedView(first, GameViewIdentity));
    CHECK(embedded.OpenEmbeddedView(first, 2));
    CHECK(embedded.OpenEmbeddedView(first, GameViewIdentity));
    CHECK(!embedded.OpenEmbeddedView(second, 2));
    CHECK(!embedded.OpenView(first, 2, "World", 5, 320, 240));
    PresentationTarget hiddenGame{}, hiddenWorld{};
    CHECK(embedded.ReadViewTarget(first, GameViewIdentity, hiddenGame) &&
          embedded.ReadViewTarget(first, 2, hiddenWorld));
    CHECK(hiddenGame.SurfaceIdentity != narrowTarget.SurfaceIdentity);
    CHECK(!hiddenGame.Visible && !hiddenWorld.Visible &&
          !hiddenGame.NativeSurface && !hiddenWorld.NativeSurface &&
          hiddenGame.WindowId == borrowedId && hiddenWorld.WindowId == borrowedId &&
          hiddenGame.SurfaceIdentity != hiddenWorld.SurfaceIdentity);
    CHECK(!embedded.SetPanelLayout(second, 2, 10, 20, 300, 200, true, true));
    CHECK(!embedded.SetPanelLayout(first, 2, -1, 20, 300, 200, true, true));
    CHECK(!embedded.SetPanelLayout(first, 2, 10, 20, 0, 200, true, true));
    CHECK(embedded.SetPanelLayout(first, 2, 700, 500, 100, 100, true, false));
    CHECK(embedded.SetPanelLayout(first, GameViewIdentity,
                                  40, 55, 400, 250, false, false));
    CHECK(embedded.SetPanelLayout(first, 2, 40, 55, 400, 250, true, true));
    CHECK(embedded.ReadViewTarget(first, 2, worldTarget) &&
          worldTarget.Visible && worldTarget.NativeSurface &&
          worldTarget.WindowId == borrowedId &&
          worldTarget.SurfaceIdentity == hiddenWorld.SurfaceIdentity &&
          worldTarget.DrawableWidth > 0 && worldTarget.DrawableHeight > 0);
    CHECK(SDL_GetWindowFromID(static_cast<SDL_WindowID>(worldTarget.WindowId)) ==
          embeddedWindow);
    CHECK(embedded.ReadViewTarget(first, GameViewIdentity, hiddenGame) &&
          !hiddenGame.Visible && !hiddenGame.NativeSurface);
    SDL_Event verticalKey{};
    verticalKey.type = SDL_EVENT_KEY_DOWN;
    verticalKey.key.windowID = static_cast<SDL_WindowID>(borrowedId);
    verticalKey.key.scancode = SDL_SCANCODE_Q;
    CHECK(SDL_PushEvent(&verticalKey));
    verticalKey.key.scancode = SDL_SCANCODE_E;
    CHECK(SDL_PushEvent(&verticalKey) && embedded.Pump());
    InputSnapshot verticalInput{};
    CHECK(embedded.ReadView(first, 2, verticalInput) &&
          (verticalInput.Keys & (KeyDescend | KeyAscend)) ==
              (KeyDescend | KeyAscend));
    CHECK(embedded.ReadView(first, GameViewIdentity, verticalInput) &&
          !(verticalInput.Keys & (KeyDescend | KeyAscend)));
    CHECK(embedded.SetPanelLayout(first, GameViewIdentity,
                                  450, 55, 300, 250, true, true));
    CHECK(embedded.ReadView(first, 2, verticalInput) &&
          !(verticalInput.Keys & (KeyDescend | KeyAscend)));
    verticalKey.key.scancode = SDL_SCANCODE_Q;
    CHECK(SDL_PushEvent(&verticalKey));
    verticalKey.key.scancode = SDL_SCANCODE_E;
    CHECK(SDL_PushEvent(&verticalKey) && embedded.Pump());
    CHECK(embedded.ReadView(first, GameViewIdentity, verticalInput) &&
          (verticalInput.Keys & (KeyDescend | KeyAscend)) ==
              (KeyDescend | KeyAscend));
    CHECK(embedded.ReadView(first, 2, verticalInput) &&
          !(verticalInput.Keys & (KeyDescend | KeyAscend)));
    CHECK(embedded.SetPanelLayout(first, 2, 40, 55, 400, 250, true, false));
    SDL_Event embeddedWorldRightDown{};
    embeddedWorldRightDown.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    embeddedWorldRightDown.button.windowID = static_cast<SDL_WindowID>(borrowedId);
    embeddedWorldRightDown.button.button = SDL_BUTTON_RIGHT;
    embeddedWorldRightDown.button.x = 70;
    embeddedWorldRightDown.button.y = 85;
    SDL_Event worldKeyDown{};
    worldKeyDown.type = SDL_EVENT_KEY_DOWN;
    worldKeyDown.key.windowID = static_cast<SDL_WindowID>(borrowedId);
    worldKeyDown.key.scancode = SDL_SCANCODE_W;
    SDL_Event embeddedWorldRightUp = embeddedWorldRightDown;
    embeddedWorldRightUp.type = SDL_EVENT_MOUSE_BUTTON_UP;
    CHECK(SDL_PushEvent(&embeddedWorldRightDown) && SDL_PushEvent(&worldKeyDown));
    worldKeyDown.key.scancode = SDL_SCANCODE_Q;
    CHECK(SDL_PushEvent(&worldKeyDown) &&
          SDL_PushEvent(&embeddedWorldRightUp) && embedded.Pump());
    CHECK(embedded.ReadView(first, 2, verticalInput) &&
          (verticalInput.Keys & (KeyForward | KeyDescend)) ==
              (KeyForward | KeyDescend) &&
          !(verticalInput.Keys & KeyAscend) &&
          verticalInput.MouseButtons == 0);
    CHECK(embedded.ReadView(first, GameViewIdentity, verticalInput) &&
          !(verticalInput.Keys & (KeyForward | KeyDescend | KeyAscend)));
    CHECK(embedded.SetPanelLayout(first, GameViewIdentity,
                                  450, 55, 300, 250, false, false));
    CHECK(embedded.SetPanelLayout(first, 2, 40, 55, 400, 250, true, true));
    SDL_Event embeddedMouse{};
    embeddedMouse.type = SDL_EVENT_MOUSE_MOTION;
    embeddedMouse.motion.windowID = static_cast<SDL_WindowID>(borrowedId);
    embeddedMouse.motion.x = 70;
    embeddedMouse.motion.y = 85;
    embeddedMouse.motion.xrel = 3;
    embeddedMouse.motion.yrel = -2;
    CHECK(SDL_PushEvent(&embeddedMouse));
    SDL_Event embeddedKey{};
    embeddedKey.type = SDL_EVENT_KEY_DOWN;
    embeddedKey.key.windowID = static_cast<SDL_WindowID>(borrowedId);
    embeddedKey.key.scancode = SDL_SCANCODE_W;
    CHECK(SDL_PushEvent(&embeddedKey));
    CHECK(embedded.Pump());
    InputSnapshot embeddedInput{};
    CHECK(embedded.ReadView(first, 2, embeddedInput) &&
          embeddedInput.MouseDeltaX == 3 && embeddedInput.MouseDeltaY == -2 &&
          (embeddedInput.Keys & KeyForward));
    CHECK(embedded.ReadView(first, GameViewIdentity, embeddedInput) &&
          !(embeddedInput.Keys & KeyForward));
    SDL_Event embeddedDown{};
    embeddedDown.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    embeddedDown.button.windowID = static_cast<SDL_WindowID>(borrowedId);
    embeddedDown.button.button = SDL_BUTTON_LEFT;
    embeddedDown.button.x = 70;
    embeddedDown.button.y = 85;
    CHECK(SDL_PushEvent(&embeddedDown));
    embeddedMouse.motion.x = 700;
    embeddedMouse.motion.y = 500;
    embeddedMouse.motion.xrel = 11;
    CHECK(SDL_PushEvent(&embeddedMouse));
    embeddedDown.type = SDL_EVENT_MOUSE_BUTTON_UP;
    embeddedDown.button.x = 700;
    embeddedDown.button.y = 500;
    CHECK(SDL_PushEvent(&embeddedDown));
    CHECK(embedded.Pump());
    CHECK(embedded.ReadView(first, 2, embeddedInput) &&
          embeddedInput.MouseDeltaX == 11 &&
          embeddedInput.MouseButtons == 0);
    SDL_Event embeddedRightDown{};
    embeddedRightDown.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    embeddedRightDown.button.windowID = static_cast<SDL_WindowID>(borrowedId);
    embeddedRightDown.button.button = SDL_BUTTON_RIGHT;
    embeddedRightDown.button.x = 70;
    embeddedRightDown.button.y = 85;
    SDL_Event embeddedRightMotion{};
    embeddedRightMotion.type = SDL_EVENT_MOUSE_MOTION;
    embeddedRightMotion.motion.windowID = static_cast<SDL_WindowID>(borrowedId);
    embeddedRightMotion.motion.x = 75;
    embeddedRightMotion.motion.y = 90;
    embeddedRightMotion.motion.xrel = 6;
    embeddedRightMotion.motion.yrel = -3;
    SDL_Event embeddedRightUp = embeddedRightDown;
    embeddedRightUp.type = SDL_EVENT_MOUSE_BUTTON_UP;
    CHECK(SDL_PushEvent(&embeddedRightDown) &&
          SDL_PushEvent(&embeddedRightMotion) &&
          SDL_PushEvent(&embeddedRightUp) && embedded.Pump());
    CHECK(embedded.ReadView(first, 2, embeddedInput) &&
          embeddedInput.MouseButtons == 0 &&
          embeddedInput.MouseRightDragTotalX == 6 &&
          embeddedInput.MouseRightDragTotalY == -3);
    CHECK(embedded.ReadView(first, GameViewIdentity, embeddedInput) &&
          embeddedInput.MouseRightDragTotalX == 0 &&
          embeddedInput.MouseRightDragTotalY == 0);
    CHECK(embedded.SetPanelLayout(first, GameViewIdentity,
                                  40, 55, 400, 250, true, false));
    SDL_Event overlapMove{};
    overlapMove.type = SDL_EVENT_MOUSE_MOTION;
    overlapMove.motion.windowID = static_cast<SDL_WindowID>(borrowedId);
    overlapMove.motion.x = 70;
    overlapMove.motion.y = 85;
    overlapMove.motion.xrel = 4;
    CHECK(SDL_PushEvent(&overlapMove) && embedded.Pump());
    InputSnapshot overlapInput{};
    CHECK(embedded.ReadView(first, GameViewIdentity, overlapInput) &&
          overlapInput.MouseDeltaX == 0);
    CHECK(embedded.ReadView(first, 2, overlapInput) &&
          overlapInput.MouseDeltaX == 0);
    CHECK(embedded.SetPanelLayout(first, GameViewIdentity,
                                  40, 55, 400, 250, true, false));
    CHECK(embedded.SetPanelLayout(first, 2, 40, 55, 400, 250, true, false));
    overlapMove.motion.xrel = 6;
    CHECK(SDL_PushEvent(&overlapMove) && embedded.Pump());
    CHECK(embedded.ReadView(first, 2, overlapInput) &&
          overlapInput.MouseDeltaX == 6);
    CHECK(embedded.ReadView(first, GameViewIdentity, overlapInput) &&
          overlapInput.MouseDeltaX == 0);
    CHECK(embedded.SetPanelLayout(first, GameViewIdentity,
                                  450, 55, 300, 250, true, false));
    SDL_Event embeddedFocusLost{};
    embeddedFocusLost.type = SDL_EVENT_WINDOW_FOCUS_LOST;
    embeddedFocusLost.window.windowID = static_cast<SDL_WindowID>(borrowedId);
    CHECK(SDL_PushEvent(&embeddedFocusLost));
    CHECK(embedded.Pump());
    CHECK(embedded.ReadView(first, 2, embeddedInput) &&
          !(embeddedInput.Keys & KeyForward));
    std::array<WindowUiEvent, MaxUiEvents> uiEvents{};
    WindowUiEventBatch uiBatch{};
    CHECK(embedded.ReadUiEvents(0, uiEvents.data(), uiEvents.size(), uiBatch) ==
          UiEventReadResult::Ok);
    bool sawMouse = false, sawKey = false;
    for (std::uint32_t i = 0; i < uiBatch.EventCount; ++i) {
        sawMouse |= uiEvents[i].Kind == UiEventKind::MouseMove &&
            uiEvents[i].WindowId == borrowedId && uiEvents[i].X == 70;
        sawKey |= uiEvents[i].Kind == UiEventKind::KeyDown &&
            uiEvents[i].Scancode == SDL_SCANCODE_W;
    }
    CHECK(sawMouse && sawKey);
    char mutableText[] = "hello";
    SDL_Event typedText{};
    typedText.type = SDL_EVENT_TEXT_INPUT;
    typedText.text.windowID = static_cast<SDL_WindowID>(borrowedId);
    typedText.text.text = mutableText;
    CHECK(SDL_PushEvent(&typedText));
    CHECK(embedded.Pump());
    const auto beforeText = uiBatch.LatestSequence;
    CHECK(embedded.ReadUiEvents(beforeText, uiEvents.data(), uiEvents.size(),
                                uiBatch) == UiEventReadResult::Ok);
    mutableText[0] = 'x';
    bool sawCopiedText = false;
    for (std::uint32_t i = 0; i < uiBatch.EventCount; ++i)
        sawCopiedText |= uiEvents[i].Kind == UiEventKind::TextInput &&
            uiEvents[i].TextBytes == 5 &&
            std::memcmp(uiEvents[i].Text.data(), "hello", 5) == 0;
    CHECK(sawCopiedText);
    const auto beforeOverrun = uiBatch.LatestSequence;
    for (std::uint32_t i = 0; i < MaxUiEvents + 2; ++i) {
        embeddedKey.type = i % 2 ? SDL_EVENT_KEY_UP : SDL_EVENT_KEY_DOWN;
        CHECK(SDL_PushEvent(&embeddedKey));
    }
    CHECK(embedded.Pump());
    CHECK(embedded.ReadUiEvents(beforeOverrun, uiEvents.data(),
        uiEvents.size(), uiBatch) == UiEventReadResult::Overrun);
    CHECK(embedded.SetPanelLayout(first, 2, 40, 55, 400, 250, false, false));
    CHECK(embedded.ReadViewTarget(first, 2, hiddenWorld) &&
          !hiddenWorld.Visible && !hiddenWorld.NativeSurface);
    CHECK(embedded.SetPanelLayout(first, GameViewIdentity,
                                  40, 55, 400, 250, true, true));
    CHECK(embedded.ReadViewTarget(first, GameViewIdentity, hiddenGame) &&
          hiddenGame.Visible && hiddenGame.NativeSurface &&
          hiddenGame.SurfaceIdentity != worldTarget.SurfaceIdentity);
    const auto gameSurfaceIdentity = hiddenGame.SurfaceIdentity;
    CHECK(!embedded.SetPanelLayout(first, GameViewIdentity,
                                   460, 320, 240, 160, false, true));
    CHECK(embedded.SetPanelLayout(first, GameViewIdentity,
                                  460, 320, 240, 160, true, true));
    CHECK(embedded.ReadViewTarget(first, GameViewIdentity, hiddenGame) &&
          hiddenGame.Visible && hiddenGame.NativeSurface &&
          hiddenGame.SurfaceIdentity == gameSurfaceIdentity &&
          hiddenGame.DrawableWidth > 0 && hiddenGame.DrawableHeight > 0);
    SDL_Event movedPointer{};
    movedPointer.type = SDL_EVENT_MOUSE_MOTION;
    movedPointer.motion.windowID = static_cast<SDL_WindowID>(borrowedId);
    movedPointer.motion.x = 70;
    movedPointer.motion.y = 85;
    movedPointer.motion.xrel = 9;
    CHECK(SDL_PushEvent(&movedPointer) && embedded.Pump());
    CHECK(embedded.ReadView(first, GameViewIdentity, embeddedInput) &&
          embeddedInput.MouseDeltaX == 0);
    movedPointer.motion.x = 480;
    movedPointer.motion.y = 340;
    movedPointer.motion.xrel = 11;
    CHECK(SDL_PushEvent(&movedPointer) && embedded.Pump());
    CHECK(embedded.ReadView(first, GameViewIdentity, embeddedInput) &&
          embeddedInput.MouseDeltaX == 11);
    CHECK(embedded.SetPanelLayout(first, GameViewIdentity,
                                  460, 320, 240, 160, false, false));
    CHECK(embedded.SetPanelLayout(first, 2,
                                  460, 320, 240, 160, true, true));
    CHECK(embedded.ReadViewTarget(first, GameViewIdentity, hiddenGame) &&
          !hiddenGame.Visible && !hiddenGame.NativeSurface &&
          hiddenGame.SurfaceIdentity == gameSurfaceIdentity);
    CHECK(embedded.ReadViewTarget(first, 2, worldTarget) &&
          worldTarget.Visible && worldTarget.NativeSurface &&
          worldTarget.SurfaceIdentity == hiddenWorld.SurfaceIdentity);
    SDL_Event retargetedKey{};
    retargetedKey.type = SDL_EVENT_KEY_DOWN;
    retargetedKey.key.windowID = static_cast<SDL_WindowID>(borrowedId);
    retargetedKey.key.scancode = SDL_SCANCODE_D;
    CHECK(SDL_PushEvent(&retargetedKey) && embedded.Pump());
    CHECK(embedded.ReadView(first, 2, embeddedInput) &&
          (embeddedInput.Keys & KeyRight));
    CHECK(embedded.ReadView(first, GameViewIdentity, embeddedInput) &&
          !(embeddedInput.Keys & KeyRight));
    CHECK(embedded.CloseView(first, 2));
    CHECK(embedded.CloseView(first, GameViewIdentity));
    SDL_ReleaseWindowFromGPUDevice(embeddedUiDevice, embeddedWindow);
    SDL_DestroyGPUDevice(embeddedUiDevice);
    CHECK(embedded.BeginQuiesce());
    CHECK(!embedded.Shutdown()); // Window Commit may run before Editor Commit.
    CHECK(!embedded.DetachUi(uiLease + 1));
    CHECK(SDL_TextInputActive(narrowWindow));
    CHECK(embedded.DetachUi(uiLease));
    CHECK(!embedded.IsUiAttached());
    CHECK(RootMetalLayerVisible(narrowTarget.NativeSurface));
    CHECK(!SDL_TextInputActive(narrowWindow));
    CHECK(!embedded.SetTextInputEnabled(uiLease, true));
    CHECK(SDL_GetWindowMinimumSize(narrowWindow, &uiMinimumWidth,
                                    &uiMinimumHeight) &&
          uiMinimumWidth == priorMinimumWidth &&
          uiMinimumHeight == priorMinimumHeight);
    CHECK(!embedded.BorrowMainWindow(borrowedWindow, borrowedId));
    CHECK(embedded.Shutdown());

    WindowService editorFirst(false);
    CHECK(editorFirst.RegisterWorld(first));
    void* editorWindow = nullptr;
    std::uint64_t editorWindowId = 0, editorLease = 0;
    CHECK(editorFirst.AttachUi(editorWindow, editorWindowId, editorLease));
    CHECK(!SDL_TextInputActive(static_cast<SDL_Window*>(editorWindow)));
    CHECK(!editorFirst.SetTextInputEnabled(uiLease, true));
    CHECK(editorFirst.SetTextInputEnabled(editorLease, true));
    CHECK(SDL_TextInputActive(static_cast<SDL_Window*>(editorWindow)));
    CHECK(editorFirst.BeginQuiesce());
    CHECK(editorFirst.DetachUi(editorLease)); // Editor Commit before Window Commit.
    CHECK(!SDL_TextInputActive(static_cast<SDL_Window*>(editorWindow)));
    CHECK(editorFirst.Shutdown());

    WindowService gameFocus(false);
    CHECK(gameFocus.RegisterWorld(first));
    CHECK(gameFocus.Activate(first));
    PresentationTarget gameFocusRoot{};
    CHECK(gameFocus.ReadTarget(first, gameFocusRoot));
    SDL_Event rootKey{};
    rootKey.type = SDL_EVENT_KEY_DOWN;
    rootKey.key.windowID = static_cast<SDL_WindowID>(gameFocusRoot.WindowId);
    rootKey.key.scancode = SDL_SCANCODE_W;
    SDL_Event rootMotion{};
    rootMotion.type = SDL_EVENT_MOUSE_MOTION;
    rootMotion.motion.windowID = static_cast<SDL_WindowID>(gameFocusRoot.WindowId);
    rootMotion.motion.xrel = 5;
    rootMotion.motion.yrel = -2;
    CHECK(SDL_PushEvent(&rootKey) && SDL_PushEvent(&rootMotion) &&
          gameFocus.Pump());
    InputSnapshot gameFocusInput{};
    CHECK(gameFocus.Read(first, gameFocusInput) &&
          (gameFocusInput.Keys & KeyForward) &&
          gameFocusInput.MouseTotalX == 5 &&
          gameFocusInput.MouseTotalY == -2);
    const auto rootSequence = gameFocusInput.Sequence;
    void* gameFocusWindow = nullptr;
    std::uint64_t gameFocusWindowId = 0, gameFocusLease = 0;
    CHECK(gameFocus.AttachUi(gameFocusWindow, gameFocusWindowId,
                             gameFocusLease));
    // The editor owns held input now, while the game cursor stays continuous
    // even before the replacement Game target opens.
    CHECK(gameFocus.Read(first, gameFocusInput) &&
          gameFocusInput.Sequence == rootSequence &&
          gameFocusInput.Keys == 0 && gameFocusInput.MouseButtons == 0 &&
          gameFocusInput.MouseDeltaX == 0 && gameFocusInput.MouseDeltaY == 0 &&
          gameFocusInput.MouseTotalX == 5 && gameFocusInput.MouseTotalY == -2 &&
          gameFocusInput.MouseRightDragTotalX == 0 &&
          gameFocusInput.MouseRightDragTotalY == 0);
    rootKey.type = SDL_EVENT_KEY_UP;
    CHECK(SDL_PushEvent(&rootKey) && gameFocus.Pump());
    CHECK(gameFocus.OpenEmbeddedView(first, GameViewIdentity));
    CHECK(gameFocus.OpenEmbeddedView(first, 2));
    CHECK(gameFocus.SetPanelLayout(first, GameViewIdentity,
                                   450, 80, 250, 250, true, false));
    CHECK(gameFocus.SetPanelLayout(first, 2,
                                   40, 80, 250, 250, true, true));
    const std::uint8_t firstPreview = 1, nextPreview = 2, scenePreview = 3;
    CHECK(gameFocus.QueuePresentation(first, GameViewIdentity, PresentationAction::Present, &firstPreview, 1));
    CHECK(gameFocus.QueuePresentation(first, 2, PresentationAction::Present, &scenePreview, 1));
    const auto sceneFirst = gameFocus.TakePresentations();
    CHECK(sceneFirst.Count == 2 && sceneFirst.Requests[0].ViewIdentity == 2 &&
          !sceneFirst.Requests[0].Background && sceneFirst.Requests[1].Background);
    PresentationTarget gamePresentation{};
    CHECK(gameFocus.ReadViewTarget(first, GameViewIdentity, gamePresentation));
    gameFocus.DeferPresentation(sceneFirst.Requests[1], gamePresentation.SurfaceIdentity);
    CHECK(gameFocus.QueuePresentation(first, GameViewIdentity, PresentationAction::Present, &nextPreview, 1));
    CHECK(gameFocus.QueuePresentation(first, 2, PresentationAction::Present, &scenePreview, 1));
    CHECK(gameFocus.SetPanelLayout(first, GameViewIdentity, 450, 80, 250, 250, true, true));
    const auto gameFirst = gameFocus.TakePresentations();
    CHECK(gameFirst.Count == 2 && gameFirst.Requests[0].ViewIdentity == GameViewIdentity &&
          !gameFirst.Requests[0].Background && gameFirst.Requests[0].Source[0] == nextPreview &&
          !gameFirst.Requests[0].DeferredSurface && gameFirst.Requests[1].Background);

    gameFocus.DeferPresentation(sceneFirst.Requests[1], gamePresentation.SurfaceIdentity);
    const auto retry = gameFocus.TakePresentations();
    CHECK(retry.Count == 1 && retry.Requests[0].DeferredSurface == gamePresentation.SurfaceIdentity &&
          !retry.Requests[0].Background);
    gameFocus.DeferPresentation(retry.Requests[0], gamePresentation.SurfaceIdentity);
    CHECK(gameFocus.QueuePresentation(first, GameViewIdentity, PresentationAction::Close, &nextPreview, 1));
    const auto closingPreview = gameFocus.TakePresentations();
    CHECK(closingPreview.Count == 1 &&
          closingPreview.Requests[0].Action == PresentationAction::Close);
    CHECK(gameFocus.SetPanelLayout(first, 2, 40, 80, 250, 250, true, true));
    CHECK(gameFocus.Read(first, gameFocusInput));
    const double unfocusedTotalX = gameFocusInput.MouseTotalX;
    const double unfocusedTotalY = gameFocusInput.MouseTotalY;
    SDL_Event gameHover{};
    gameHover.type = SDL_EVENT_MOUSE_MOTION;
    gameHover.motion.windowID = static_cast<SDL_WindowID>(gameFocusWindowId);
    gameHover.motion.x = 500;
    gameHover.motion.y = 120;
    gameHover.motion.xrel = 9;
    gameHover.motion.yrel = -6;
    SDL_Event gameWheel{};
    gameWheel.type = SDL_EVENT_MOUSE_WHEEL;
    gameWheel.wheel.windowID = static_cast<SDL_WindowID>(gameFocusWindowId);
    gameWheel.wheel.mouse_x = 500;
    gameWheel.wheel.mouse_y = 120;
    gameWheel.wheel.y = 1;
    SDL_Event gameKey{};
    gameKey.type = SDL_EVENT_KEY_DOWN;
    gameKey.key.windowID = static_cast<SDL_WindowID>(gameFocusWindowId);
    gameKey.key.scancode = SDL_SCANCODE_D;
    CHECK(SDL_PushEvent(&gameHover) && SDL_PushEvent(&gameWheel) &&
          SDL_PushEvent(&gameKey) && gameFocus.Pump());
    CHECK(gameFocus.Read(first, gameFocusInput) &&
          gameFocusInput.Keys == 0 && gameFocusInput.MouseButtons == 0 &&
          gameFocusInput.MouseDeltaX == 0 &&
          gameFocusInput.MouseDeltaY == 0 &&
          gameFocusInput.MouseTotalX == unfocusedTotalX &&
          gameFocusInput.MouseTotalY == unfocusedTotalY);
    InputSnapshot focusedWorldInput{};
    CHECK(gameFocus.ReadView(first, 2, focusedWorldInput) &&
          (focusedWorldInput.Keys & KeyRight));

    SDL_Event gameClick{};
    gameClick.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    gameClick.button.windowID = static_cast<SDL_WindowID>(gameFocusWindowId);
    gameClick.button.button = SDL_BUTTON_LEFT;
    gameClick.button.x = 500;
    gameClick.button.y = 120;
    gameKey.key.scancode = SDL_SCANCODE_W;
    gameHover.motion.xrel = 7;
    gameHover.motion.yrel = 3;
    CHECK(SDL_PushEvent(&gameClick) && SDL_PushEvent(&gameKey) &&
          SDL_PushEvent(&gameHover) && gameFocus.Pump());
    CHECK(gameFocus.Read(first, gameFocusInput) &&
          gameFocusInput.Keys == 0 && gameFocusInput.MouseButtons == 0 &&
          gameFocusInput.MouseTotalX == unfocusedTotalX);
    CHECK(gameFocus.ReadView(first, 2, focusedWorldInput) &&
          focusedWorldInput.Keys == 0 &&
          focusedWorldInput.MouseButtons == 0);
    gameClick.type = SDL_EVENT_MOUSE_BUTTON_UP;
    CHECK(SDL_PushEvent(&gameClick) && gameFocus.Pump());
    CHECK(gameFocus.SetPanelLayout(first, GameViewIdentity,
                                   450, 80, 250, 250, true, true));
    gameClick.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    gameClick.button.button = SDL_BUTTON_RIGHT;
    gameHover.motion.xrel = 7;
    gameHover.motion.yrel = 3;
    CHECK(SDL_PushEvent(&gameClick) && SDL_PushEvent(&gameKey) &&
          SDL_PushEvent(&gameHover) && gameFocus.Pump());
    CHECK(gameFocus.Read(first, gameFocusInput) &&
          (gameFocusInput.Keys & KeyForward) &&
          (gameFocusInput.MouseButtons & MouseRightButton) &&
          gameFocusInput.MouseDeltaX == 7 &&
          gameFocusInput.MouseRightDragTotalX == 7);
    const double focusedTotalX = gameFocusInput.MouseTotalX;
    const double focusedRightDragX = gameFocusInput.MouseRightDragTotalX;
    CHECK(gameFocus.SetPanelLayout(first, GameViewIdentity,
                                   450, 80, 250, 250, true, false));
    CHECK(gameFocus.Read(first, gameFocusInput) &&
          gameFocusInput.Keys == 0 && gameFocusInput.MouseButtons == 0);
    gameHover.motion.x = 760;
    gameHover.motion.y = 500;
    gameHover.motion.xrel = 13;
    CHECK(SDL_PushEvent(&gameHover) && gameFocus.Pump());
    CHECK(gameFocus.Read(first, gameFocusInput) &&
          gameFocusInput.MouseTotalX == focusedTotalX &&
          gameFocusInput.MouseRightDragTotalX == focusedRightDragX);

    // Clicking an unfocused Game is UI-only until Editor publishes focus.
    gameClick.button.button = SDL_BUTTON_LEFT;
    gameClick.button.x = 500;
    gameClick.button.y = 120;
    CHECK(SDL_PushEvent(&gameClick) && gameFocus.Pump());
    CHECK(gameFocus.Read(first, gameFocusInput) &&
          gameFocusInput.MouseButtons == 0);
    gameClick.type = SDL_EVENT_MOUSE_BUTTON_UP;
    CHECK(SDL_PushEvent(&gameClick) && gameFocus.Pump());
    CHECK(gameFocus.SetPanelLayout(first, GameViewIdentity,
                                   450, 80, 250, 250, true, true));
    gameKey.key.scancode = SDL_SCANCODE_W;
    CHECK(SDL_PushEvent(&gameKey) && gameFocus.Pump());
    CHECK(gameFocus.Read(first, gameFocusInput) &&
          (gameFocusInput.Keys & KeyForward));
    gameClick.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    gameClick.button.x = 760;
    gameClick.button.y = 500;
    gameKey.key.scancode = SDL_SCANCODE_S;
    CHECK(SDL_PushEvent(&gameClick) && SDL_PushEvent(&gameKey) &&
          gameFocus.Pump());
    CHECK(gameFocus.SetPanelLayout(first, GameViewIdentity,
                                   450, 80, 250, 250, true, false));
    CHECK(gameFocus.Read(first, gameFocusInput) &&
          gameFocusInput.Keys == 0 && gameFocusInput.MouseButtons == 0);
    CHECK(gameFocus.CloseView(first, GameViewIdentity));
    CHECK(gameFocus.CloseView(first, 2));
    gameKey.type = SDL_EVENT_KEY_DOWN;
    gameKey.key.scancode = SDL_SCANCODE_W;
    gameHover.motion.x = 760;
    gameHover.motion.y = 500;
    CHECK(SDL_PushEvent(&gameKey) && SDL_PushEvent(&gameHover) &&
          gameFocus.Pump());
    PointerBatchInfo detachedPointerInfo{};
    CHECK(gameFocus.ReadPointerEvents(first, 0, nullptr, 0,
          &detachedPointerInfo) == PointerReadResult::Ok &&
          detachedPointerInfo.EventCount == 0);
    CHECK(gameFocus.DetachUi(gameFocusLease));
    CHECK(gameFocus.Read(first, gameFocusInput) &&
          gameFocusInput.Keys == 0 && gameFocusInput.MouseButtons == 0);
    CHECK(gameFocus.ReadPointerEvents(first, 0, nullptr, 0,
          &detachedPointerInfo) == PointerReadResult::Ok &&
          detachedPointerInfo.EventCount == 0);
    CHECK(gameFocus.Shutdown());

    WindowService attachmentTransition(false);
    CHECK(attachmentTransition.RegisterWorld(first));
    CHECK(attachmentTransition.Activate(first));
    PresentationTarget standaloneTarget{};
    CHECK(attachmentTransition.ReadTarget(first, standaloneTarget));
    CHECK(standaloneTarget.NativeSurface &&
          RootMetalLayerVisible(standaloneTarget.NativeSurface));
    CHECK(attachmentTransition.OpenEmbeddedView(first, 2));
    InputSnapshot earlyWorldInput{};
    PresentationTarget earlyWorldTarget{};
    CHECK(attachmentTransition.ReadView(first, 2, earlyWorldInput));
    CHECK(attachmentTransition.ReadViewTarget(first, 2, earlyWorldTarget) &&
          !earlyWorldTarget.Visible && !earlyWorldTarget.NativeSurface);
    const std::uint8_t transitionSource = 1;
    CHECK(attachmentTransition.QueuePresentation(first, GameViewIdentity,
          PresentationAction::Present, &transitionSource, 1));
    void* transitionWindow = nullptr;
    std::uint64_t transitionId = 0, transitionLease = 0;
    CHECK(attachmentTransition.AttachUi(transitionWindow, transitionId,
                                        transitionLease));
    PresentationTarget transitionTarget{};
    CHECK(!attachmentTransition.ReadTarget(first, transitionTarget));
    CHECK(!RootMetalLayerVisible(standaloneTarget.NativeSurface));
    CHECK(attachmentTransition.TakePresentations().Count == 0);
    CHECK(attachmentTransition.OpenEmbeddedView(first, GameViewIdentity));
    CHECK(attachmentTransition.SetPanelLayout(first, GameViewIdentity,
                                              40, 50, 320, 200, true, true));
    CHECK(attachmentTransition.ReadTarget(first, transitionTarget) &&
          transitionTarget.NativeSurface && transitionTarget.Visible &&
          transitionTarget.SurfaceIdentity != standaloneTarget.SurfaceIdentity);
    CHECK(attachmentTransition.QueuePresentation(first, GameViewIdentity,
          PresentationAction::Present, &transitionSource, 1));
    CHECK(attachmentTransition.DetachUi(transitionLease));
    CHECK(attachmentTransition.TakePresentations().Count == 0);
    CHECK(attachmentTransition.ReadTarget(first, transitionTarget) &&
          transitionTarget.NativeSurface == standaloneTarget.NativeSurface &&
          RootMetalLayerVisible(standaloneTarget.NativeSurface));
    CHECK(attachmentTransition.ReadView(first, 2, earlyWorldInput));
    CHECK(attachmentTransition.ReadViewTarget(first, 2, earlyWorldTarget) &&
          !earlyWorldTarget.Visible && !earlyWorldTarget.NativeSurface);
    CHECK(attachmentTransition.AttachUi(transitionWindow, transitionId,
                                        transitionLease));
    CHECK(attachmentTransition.ReadTarget(first, transitionTarget) &&
          !transitionTarget.Visible && !transitionTarget.NativeSurface);
    CHECK(attachmentTransition.SetPanelLayout(first, GameViewIdentity,
                                              40, 50, 320, 200, true, true));
    CHECK(attachmentTransition.ReadTarget(first, transitionTarget) &&
          transitionTarget.Visible && transitionTarget.NativeSurface);
    CHECK(attachmentTransition.DetachUi(transitionLease));
    CHECK(attachmentTransition.Shutdown());

    WindowService invalidMotion(false);
    CHECK(invalidMotion.RegisterWorld(first));
    PresentationTarget invalidTarget{};
    CHECK(invalidMotion.ReadTarget(first, invalidTarget));
    SDL_Event invalidMouse{};
    invalidMouse.type = SDL_EVENT_MOUSE_MOTION;
    invalidMouse.motion.windowID =
        static_cast<SDL_WindowID>(invalidTarget.WindowId);
    invalidMouse.motion.xrel = std::numeric_limits<float>::quiet_NaN();
    CHECK(SDL_PushEvent(&invalidMouse));
    CHECK(!invalidMotion.Pump());
    CHECK(invalidMotion.Shutdown());

    std::printf("window_service=ok main_thread=ok world_routing=ok "
                "logical=%dx%d pixels=%dx%d density=%.2f sequence=%llu\n",
                mainLogicalWidth, mainLogicalHeight,
                mainPixelWidth, mainPixelHeight,
                mainPixelDensity,
                static_cast<unsigned long long>(input.Sequence));
}
