#define SDL_MAIN_HANDLED
#include <SDL3/SDL.h>

#include "../../../modules/launcher/WindowSDL3/base/EmbeddedMetalView.hpp"

#import <AppKit/AppKit.h>
#import <QuartzCore/CAMetalLayer.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>

#define CHECK(expression) do { \
    if (!(expression)) { \
        std::fprintf(stderr, "check failed: %s at line %d\n", #expression, __LINE__); \
        std::abort(); \
    } \
} while (false)

int main() {
    using namespace tye::window;
    CHECK(SDL_Init(SDL_INIT_VIDEO));
    auto* window = SDL_CreateWindow("Embedded layer order", 800, 600,
                                    SDL_WINDOW_METAL | SDL_WINDOW_HIDDEN);
    CHECK(window);
    auto* cocoa = static_cast<NSWindow*>(SDL_GetPointerProperty(
        SDL_GetWindowProperties(window), SDL_PROP_WINDOW_COCOA_WINDOW_POINTER,
        nullptr));
    CHECK(cocoa && cocoa.contentView);
    auto* base = static_cast<NSView*>(SDL_Metal_CreateView(window));
    CHECK(base);

    EmbeddedMetalView game{};
    EmbeddedMetalView world{};
    CHECK(CreateEmbeddedMetalView(window, game));
    auto* device = SDL_CreateGPUDevice(SDL_GPU_SHADERFORMAT_MSL, false, "metal");
    CHECK(device && SDL_ClaimWindowForGPUDevice(device, window));
    CHECK(CreateEmbeddedMetalView(window, world));
    auto* parent = cocoa.contentView;
    NSView* ui = nil;
    for (NSView* sibling in [parent.subviews reverseObjectEnumerator]) {
        if (sibling != base && sibling != game.NativeView &&
            sibling != world.NativeView) {
            ui = sibling;
            break;
        }
    }
    CHECK(ui);
    CHECK([ui.layer isKindOfClass:[CAMetalLayer class]]);
    CHECK(!ui.layer.isOpaque);
    CHECK(!ui.isOpaque);

    std::int32_t pixelWidth = 0;
    std::int32_t pixelHeight = 0;
    auto checkOrder = [&](bool gameOnTop) {
        auto* siblings = parent.subviews;
        const auto uiIndex = [siblings indexOfObjectIdenticalTo:ui];
        const auto gameIndex = [siblings indexOfObjectIdenticalTo:
            static_cast<NSView*>(game.NativeView)];
        const auto worldIndex = [siblings indexOfObjectIdenticalTo:
            static_cast<NSView*>(world.NativeView)];
        const auto baseIndex = [siblings indexOfObjectIdenticalTo:base];
        CHECK(baseIndex != NSNotFound && uiIndex != NSNotFound &&
              baseIndex < gameIndex && baseIndex < worldIndex &&
              gameIndex < uiIndex && worldIndex < uiIndex);
        CHECK((gameIndex > worldIndex) == gameOnTop);
        CHECK(uiIndex - (gameOnTop ? gameIndex : worldIndex) == 1);
        CHECK(!ui.layer.isOpaque);
    };
    for (int pass = 0; pass < 3; ++pass) {
        CHECK(LayoutEmbeddedMetalView(world, 100, 100, 300, 300, true,
                                      pixelWidth, pixelHeight));
        CHECK(LayoutEmbeddedMetalView(game, 200, 150, 300, 300, true,
                                      pixelWidth, pixelHeight));
        checkOrder(true);
        CHECK(NSEqualRects(static_cast<NSView*>(world.NativeView).frame,
            NSMakeRect(100, parent.isFlipped ? 100 : 200, 300, 300)));
        CHECK(NSEqualRects(static_cast<NSView*>(game.NativeView).frame,
            NSMakeRect(200, parent.isFlipped ? 150 : 150, 300, 300)));
        CHECK(NSIntersectsRect(static_cast<NSView*>(world.NativeView).frame,
                               static_cast<NSView*>(game.NativeView).frame));
        const auto expectedPixels = static_cast<std::int32_t>(
            std::round(300 * cocoa.backingScaleFactor));
        CHECK(pixelWidth == expectedPixels && pixelHeight == expectedPixels);
        CHECK(CGSizeEqualToSize(
            static_cast<CAMetalLayer*>(game.NativeLayer).drawableSize,
            CGSizeMake(expectedPixels, expectedPixels)));
        CHECK(LayoutEmbeddedMetalView(game, 200, 150, 300, 300, true,
                                      pixelWidth, pixelHeight));
        CHECK(LayoutEmbeddedMetalView(world, 100, 100, 300, 300, true,
                                      pixelWidth, pixelHeight));
        checkOrder(false);
    }
    // The native panel follows each resize. The event pump may repeat the
    // old layout between publications, but must not end a resize early.
    const auto start = SDL_GetTicksNS();
    CHECK(LayoutEmbeddedMetalView(world, 100, 100, 310, 300, true, pixelWidth, pixelHeight));
    const auto firstWidth = pixelWidth;
    CHECK(LayoutEmbeddedMetalView(world, 100, 100, 312, 300, true, pixelWidth, pixelHeight));
    CHECK(static_cast<NSView*>(world.NativeView).frame.size.width == 312);
    CHECK(LayoutEmbeddedMetalView(world, 100, 100, 312, 300, true, pixelWidth, pixelHeight, true));
    if (SDL_GetTicksNS() - start < 50'000'000) CHECK(pixelWidth == firstWidth);
    CHECK(static_cast<CAMetalLayer*>(world.NativeLayer).drawableSize.width == pixelWidth);
    CHECK(LayoutEmbeddedMetalView(world, 100, 100, 312, 300, true, pixelWidth, pixelHeight));
    CHECK(pixelWidth == std::round(312 * cocoa.backingScaleFactor));
    CHECK(static_cast<CAMetalLayer*>(world.NativeLayer).drawableSize.width == pixelWidth);
    CHECK(LayoutEmbeddedMetalView(world, 100, 100, 300, 300, false,
                                  pixelWidth, pixelHeight));
    CHECK(static_cast<NSView*>(world.NativeView).isHidden);
    CHECK(LayoutEmbeddedMetalView(world, 100, 100, 300, 300, true,
                                  pixelWidth, pixelHeight));
    CHECK(!static_cast<NSView*>(world.NativeView).isHidden);
    checkOrder(false);

    DestroyEmbeddedMetalView(game);
    DestroyEmbeddedMetalView(world);
    CHECK(!game.NativeView && !world.NativeView && ui.superview == parent);
    SDL_ReleaseWindowFromGPUDevice(device, window);
    SDL_DestroyGPUDevice(device);
    SDL_Metal_DestroyView(base);
    SDL_DestroyWindow(window);
    SDL_Quit();
    std::puts("embedded_layer_order=ok");
}
