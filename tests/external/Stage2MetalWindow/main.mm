#define SDL_MAIN_HANDLED
#include <SDL3/SDL.h>
#include <SDL3/SDL_metal.h>

#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <pthread.h>
#include <thread>

namespace {

using Clock = std::chrono::steady_clock;
constexpr auto Timeout = std::chrono::seconds(6);
constexpr auto GpuTimeout = std::chrono::seconds(2);

struct Surface {
    SDL_Window* Window = nullptr;
    SDL_MetalView View = nullptr;
    id<MTLDevice> Device = nil;
    id<MTLCommandQueue> Queue = nil;
    id<MTLTexture> Probe = nil;
    bool SdlReady = false;

    ~Surface() {
        if (!pthread_main_np()) std::abort();
        if (Probe) [Probe release];
        if (View) SDL_Metal_DestroyView(View);
        if (Queue) [Queue release];
        if (Device) [Device release];
        if (Window) SDL_DestroyWindow(Window);
        if (SdlReady) SDL_Quit();
    }
};

bool Draw(Surface& surface, int width, int height, bool& pixelChecked) {
    CAMetalLayer* layer = (CAMetalLayer*)SDL_Metal_GetLayer(surface.View);
    layer.drawableSize = CGSizeMake(width, height);
    id<CAMetalDrawable> drawable = [layer nextDrawable];
    if (!drawable || drawable.texture.width == 0 || drawable.texture.height == 0) {
        std::fprintf(stderr, "No nonempty Metal drawable: %dx%d\n", width, height);
        return false;
    }

    id<MTLCommandBuffer> command = [surface.Queue commandBuffer];
    if (!command) return false;
    MTLRenderPassDescriptor* visible = [MTLRenderPassDescriptor renderPassDescriptor];
    visible.colorAttachments[0].texture = drawable.texture;
    visible.colorAttachments[0].loadAction = MTLLoadActionClear;
    visible.colorAttachments[0].storeAction = MTLStoreActionStore;
    visible.colorAttachments[0].clearColor = MTLClearColorMake(0.25, 0.70, 0.85, 1.0);
    id<MTLRenderCommandEncoder> encoder = [command renderCommandEncoderWithDescriptor:visible];
    if (!encoder) return false;
    [encoder endEncoding];

    MTLRenderPassDescriptor* offscreen = [MTLRenderPassDescriptor renderPassDescriptor];
    offscreen.colorAttachments[0].texture = surface.Probe;
    offscreen.colorAttachments[0].loadAction = MTLLoadActionClear;
    offscreen.colorAttachments[0].storeAction = MTLStoreActionStore;
    offscreen.colorAttachments[0].clearColor = MTLClearColorMake(0.25, 0.70, 0.85, 1.0);
    encoder = [command renderCommandEncoderWithDescriptor:offscreen];
    if (!encoder) return false;
    [encoder endEncoding];
    [command presentDrawable:drawable];

    dispatch_semaphore_t completed = dispatch_semaphore_create(0);
    [command addCompletedHandler:^(id<MTLCommandBuffer>) {
        dispatch_semaphore_signal(completed);
    }];
    [command commit];
    if (dispatch_semaphore_wait(completed, dispatch_time(DISPATCH_TIME_NOW,
            static_cast<int64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(GpuTimeout).count()))) != 0) {
        std::fprintf(stderr, "Metal command did not finish within two seconds\n");
        std::_Exit(3); // Keep GPU-owned objects alive if completion has not arrived.
    }
    dispatch_release(completed);
    if (command.status != MTLCommandBufferStatusCompleted) {
        std::fprintf(stderr, "Metal command failed: %s\n", [[command.error description] UTF8String]);
        return false;
    }

    unsigned char pixel[4]{};
    [surface.Probe getBytes:pixel bytesPerRow:4 fromRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0];
    pixelChecked = pixel[0] >= 55 && pixel[0] <= 75 &&
        pixel[1] >= 170 && pixel[1] <= 190 && pixel[2] >= 205 && pixel[2] <= 225 &&
        pixel[3] == 255;
    if (!pixelChecked) {
        std::fprintf(stderr, "Offscreen Metal pixel mismatch: %u,%u,%u,%u\n",
            pixel[0], pixel[1], pixel[2], pixel[3]);
    }
    return pixelChecked;
}

int Run() {
    if (!pthread_main_np()) {
        std::fprintf(stderr, "SDL3/Metal smoke must run on the process main thread\n");
        return 1;
    }
    Surface surface;
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        std::fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }
    surface.SdlReady = true;
    surface.Window = SDL_CreateWindow("TYE SDL3 + Metal smoke", 640, 480,
        SDL_WINDOW_METAL | SDL_WINDOW_RESIZABLE);
    if (!surface.Window) {
        std::fprintf(stderr, "SDL_CreateWindow failed: %s\n", SDL_GetError());
        return 1;
    }
    surface.View = SDL_Metal_CreateView(surface.Window);
    if (!surface.View) {
        std::fprintf(stderr, "SDL_Metal_CreateView failed: %s\n", SDL_GetError());
        return 1;
    }
    surface.Device = MTLCreateSystemDefaultDevice();
    if (!surface.Device) {
        std::fprintf(stderr, "No Metal device\n");
        return 1;
    }
    surface.Queue = [surface.Device newCommandQueue];
    if (!surface.Queue) return 1;
    CAMetalLayer* layer = (CAMetalLayer*)SDL_Metal_GetLayer(surface.View);
    if (!layer) return 1;
    layer.device = surface.Device;
    layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
    layer.framebufferOnly = YES;

    MTLTextureDescriptor* descriptor = [MTLTextureDescriptor
        texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:1 height:1 mipmapped:NO];
    descriptor.storageMode = MTLStorageModeShared;
    descriptor.usage = MTLTextureUsageRenderTarget;
    surface.Probe = [surface.Device newTextureWithDescriptor:descriptor];
    if (!surface.Probe) return 1;

    const auto started = Clock::now();
    const SDL_WindowID windowId = SDL_GetWindowID(surface.Window);
    int initialWidth = 0, initialHeight = 0;
    if (!SDL_GetWindowSizeInPixels(surface.Window, &initialWidth, &initialHeight) ||
        initialWidth <= 0 || initialHeight <= 0) return 1;
    unsigned frames = 0, resizedFrames = 0, resizeEvents = 0;
    bool resizeRequested = false, closed = false;
    const char* exitReason = "timeout";

    while (Clock::now() - started < Timeout) {
        if (!pthread_main_np()) std::abort();
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            if (event.type == SDL_EVENT_QUIT ||
                (event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED && event.window.windowID == windowId)) {
                closed = true;
                exitReason = "window-close";
            }
            if (event.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED && event.window.windowID == windowId) {
                ++resizeEvents;
            }
        }
        if (closed) break;

        if (!resizeRequested && frames >= 12) {
            if (!SDL_SetWindowSize(surface.Window, 840, 540)) {
                std::fprintf(stderr, "SDL_SetWindowSize failed: %s\n", SDL_GetError());
                return 1;
            }
            resizeRequested = true;
        }
        int width = 0, height = 0;
        if (!SDL_GetWindowSizeInPixels(surface.Window, &width, &height)) return 1;
        if (width > 0 && height > 0) {
            bool pixelChecked = false;
            if (!Draw(surface, width, height, pixelChecked) || !pixelChecked) return 1;
            ++frames;
            if (resizeRequested && width != initialWidth && height != initialHeight) ++resizedFrames;
        }
        if (frames >= 30 && resizedFrames >= 10 && resizeEvents > 0 &&
            Clock::now() - started >= std::chrono::milliseconds(1200)) {
            exitReason = "smoke-complete";
            break;
        }
        SDL_Delay(16);
    }

    std::printf("main=1 frames=%u completed=%u offscreen_pixels=%u resize_events=%u "
                "resized_frames=%u initial=%dx%d reason=%s\n",
        frames, frames, frames, resizeEvents, resizedFrames,
        initialWidth, initialHeight, exitReason);
    return std::strcmp(exitReason, "smoke-complete") == 0 ? 0 : 1;
}
} // namespace

int main() {
    @autoreleasepool {
        return Run();
    }
}
