#define SDL_MAIN_HANDLED
#include <SDL3/SDL.h>

#include <Render/Metal/control/MetalRenderer.hpp>
#include <Render/include/Support/tye/render/ForwardGraph.hpp>
#include <WindowSDL3/base/WindowService.hpp>

#include <pthread.h>

#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

namespace {

void Check(bool condition, const char* message) {
    if (!condition) { std::fprintf(stderr, "%s\n", message); std::abort(); }
}

tye::render::Frame MakeFrame(const tye::window::PresentationTarget& target,
                             const tye::render::MeshView& geometry,
                             std::uint64_t identity, std::uint64_t version) {
    tye::render::Frame frame;
    frame.Target.Kind = tye::render::TargetKind::MacOSLayer;
    frame.Target.NativeSurface = target.NativeSurface;
    frame.Target.Identity = identity;
    frame.Target.Version = version;
    frame.Target.Width = static_cast<std::uint32_t>(target.DrawableWidth);
    frame.Target.Height = static_cast<std::uint32_t>(target.DrawableHeight);
    frame.ClearBlue = 0.6f;
    frame.Geometry = &geometry;
    return frame;
}

void WaitAndRetire(tye::render::metal::Renderer& renderer,
                   tye::render::Ticket ticket) {
    using namespace tye::render;
    Completion result;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < deadline) {
        Check(renderer.Poll(ticket, result) == Status::Ok, "window frame poll");
        if (result.State != CompletionState::Pending) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (result.State == CompletionState::Pending) {
        std::fprintf(stderr, "Window Metal command timed out\n");
        std::_Exit(3);
    }
    Check(result.State == CompletionState::Complete && !result.PixelsValid,
          "window frame completion");
    Check(renderer.Release(ticket) == Status::Ok, "window frame release");
}

void SubmitAndRetire(tye::render::metal::Renderer& renderer,
                     const tye::render::Frame& frame) {
    tye::render::Ticket ticket;
    const auto status = renderer.Submit(frame, ticket);
    if (status != tye::render::Status::Ok)
        std::fprintf(stderr, "Window frame Submit status=%u\n",
                     static_cast<unsigned>(status));
    Check(status == tye::render::Status::Ok, "window frame submit");
    WaitAndRetire(renderer, ticket);
}

int Run(bool minimizeMode, bool restoreMode) {
    Check(pthread_main_np(), "window rendering requires process main thread");
    tye::window::WindowService window;
    tye::render::metal::Renderer renderer;
    const tye::window::WorldKey world{1, 1};
    tye::render::ForwardGraph graph;
    constexpr char resolve[]=R"msl(
float4 tye_fullscreen(float2 uv, texture2d<float> source, float4) {
    constexpr sampler point(coord::normalized, address::clamp_to_edge, filter::nearest);
    return source.sample(point,uv);
}
)msl";
    Check(graph.AddFullscreen({1,sizeof(resolve)-1,resolve}) &&
          renderer.PublishGpuGraph(graph.View())==tye::render::Status::Ok,
          "publish offscreen rendering followed by window resolve");
    Check(window.RegisterWorld(world) && window.EnsureActive(world), "activate World window");
    Check(window.Pump(), "initial window pump");
    tye::window::PresentationTarget target;
    Check(window.ReadTarget(world, target) && target.Sequence != 0 &&
          target.DrawableWidth > 0 && target.DrawableHeight > 0,
          "initial presentation target");

    const std::array<tye::render::Vertex, 3> vertices{{
        {-0.7f, -0.7f, 0.5f, 1, 0, 0, 1},
        { 0.7f, -0.7f, 0.5f, 0, 1, 0, 1},
        { 0.0f,  0.7f, 0.5f, 0, 0, 1, 1},
    }};
    const std::array<std::uint32_t, 3> indices{{0, 1, 2}};
    tye::render::MeshView geometry;
    geometry.Identity = 1;
    geometry.Version = 1;
    geometry.Vertices = vertices.data();
    geometry.VertexCount = vertices.size();
    geometry.Indices = indices.data();
    geometry.IndexCount = indices.size();
    std::uint64_t renderVersion = 0;
    std::array<tye::render::Ticket, 2> initialTickets;
    for (auto& ticket : initialTickets)
        Check(renderer.Submit(MakeFrame(target, geometry, 1, ++renderVersion), ticket) ==
                  tye::render::Status::Ok,
              "window admits both bounded frame slots");
    tye::render::Ticket fullTicket;
    Check(renderer.Submit(MakeFrame(target, geometry, 1, renderVersion + 1), fullTicket) ==
              tye::render::Status::Busy && !fullTicket.Sequence,
          "third window frame is rejected without acquiring a drawable");
    Check(renderer.Drain() == tye::render::Status::Ok && renderer.CanRetire(),
          "window frame drain releases both slots before resize");
    for (const auto ticket : initialTickets) {
        tye::render::Completion completion;
        Check(renderer.Poll(ticket, completion) == tye::render::Status::NotFound,
              "drained window ticket no longer resolves");
    }
    SDL_Window* nativeWindow = SDL_GetWindowFromID(static_cast<SDL_WindowID>(target.WindowId));
    Check(nativeWindow && SDL_SetWindowSize(nativeWindow, 840, 540),
          "request resize");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    tye::window::PresentationTarget resized;
    do {
        SDL_Delay(15);
        Check(window.Pump(), "resize window pump");
        Check(window.ReadTarget(world, resized), "resize presentation target");
        if (resized.DrawableWidth != target.DrawableWidth &&
            resized.DrawableHeight != target.DrawableHeight) break;
    } while (std::chrono::steady_clock::now() < deadline);
    Check(resized.Sequence > target.Sequence &&
          resized.DrawableWidth != target.DrawableWidth &&
          resized.DrawableHeight != target.DrawableHeight, "resize surface version");
    SubmitAndRetire(renderer, MakeFrame(resized, geometry, 1, ++renderVersion));
    if (minimizeMode) {
        Check(SDL_MinimizeWindow(nativeWindow), "minimize window");
        const auto minimizeDeadline = std::chrono::steady_clock::now() +
                                      std::chrono::seconds(2);
        do {
            SDL_Delay(15);
            Check(window.Pump(), "minimize window pump");
            if (SDL_GetWindowFlags(nativeWindow) & SDL_WINDOW_MINIMIZED) break;
        } while (std::chrono::steady_clock::now() < minimizeDeadline);
        Check(renderer.CanRetire(), "minimized window has no retained GPU frame");
        if (!(SDL_GetWindowFlags(nativeWindow) & SDL_WINDOW_MINIMIZED)) {
            Check(window.Shutdown(), "unacknowledged minimize window shutdown");
            std::fprintf(stderr,
                "SKIP: macOS window manager did not minimize background test window\n");
            return 77;
        }
        tye::window::PresentationTarget minimized;
        Check(window.ReadTarget(world, minimized), "minimized presentation target");
        const auto minimizedStarted = std::chrono::steady_clock::now();
        tye::render::Ticket minimizedTicket;
        const auto minimizedStatus = renderer.Submit(
            MakeFrame(minimized, geometry, 1, ++renderVersion), minimizedTicket);
        Check(std::chrono::steady_clock::now() - minimizedStarted <
                  std::chrono::seconds(3), "minimized drawable wait must be bounded");
        if (minimizedStatus == tye::render::Status::Ok) {
            WaitAndRetire(renderer, minimizedTicket);
        } else {
            Check(minimizedStatus == tye::render::Status::Invalid ||
                  minimizedStatus == tye::render::Status::DeviceFailed,
                  "minimized submit may only reject for absent drawable/device");
        }
        if (!restoreMode) {
            Check(renderer.CanRetire() && window.Shutdown(),
                  "minimized GPU/window retirement");
            std::puts("window=1 minimized=1 bounded_submit=1 retired=1");
            return 0;
        }
        Check(SDL_RestoreWindow(nativeWindow), "restore window");
        tye::window::PresentationTarget restored;
        const auto restoredDeadline = std::chrono::steady_clock::now() +
                                      std::chrono::seconds(3);
        do {
            SDL_Delay(15);
            Check(window.Pump(), "restore window pump");
            Check(window.ReadTarget(world, restored), "restored presentation target");
            if (!(SDL_GetWindowFlags(nativeWindow) & SDL_WINDOW_MINIMIZED) &&
                restored.DrawableWidth > 0 && restored.DrawableHeight > 0) break;
        } while (std::chrono::steady_clock::now() < restoredDeadline);
        if (SDL_GetWindowFlags(nativeWindow) & SDL_WINDOW_MINIMIZED) {
            Check(renderer.CanRetire() && window.Shutdown(),
                  "minimize skip must retire GPU/window");
            std::fprintf(stderr,
                "SKIP: macOS window manager kept background test window minimized\n");
            return 77;
        }
        Check(restored.Sequence > resized.Sequence,
              "restored surface sequence");
        SubmitAndRetire(renderer, MakeFrame(restored, geometry, 1, ++renderVersion));
    }
    Check(renderer.CanRetire(), "GPU drained before window retirement");
    Check(window.Shutdown(), "window shutdown");
    tye::window::WindowService replacement;
    Check(replacement.RegisterWorld(world) && replacement.EnsureActive(world) && replacement.Pump(),
          "replacement window active");
    tye::window::PresentationTarget newTarget;
    Check(replacement.ReadTarget(world, newTarget), "replacement target");
    tye::render::Ticket rejected;
    Check(renderer.Submit(MakeFrame(newTarget, geometry, 2, 1), rejected) ==
              tye::render::Status::Invalid,
          "new surface identity cannot reset Control-global version");
    SubmitAndRetire(renderer, MakeFrame(newTarget, geometry, 2, ++renderVersion));
    Check(renderer.CanRetire() && replacement.Shutdown(),
          "replacement GPU/window retired");
    std::printf("window=1 resized=%dx%d minimized=%u replacement=1 retired=1\n",
                resized.DrawableWidth, resized.DrawableHeight, minimizeMode ? 1u : 0u);
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    const bool minimizeMode = argc == 2 &&
        (std::strcmp(argv[1], "minimize") == 0 ||
         std::strcmp(argv[1], "restore") == 0);
    const bool restoreMode = argc == 2 && std::strcmp(argv[1], "restore") == 0;
    @autoreleasepool { return Run(minimizeMode, restoreMode); }
}
