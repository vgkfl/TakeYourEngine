#include "EmbeddedMetalView.hpp"

#include <SDL3/SDL.h>

#import <AppKit/AppKit.h>
#import <QuartzCore/CAMetalLayer.h>
#import <QuartzCore/CATransaction.h>

#include <cmath>
#include <exception>
#include <limits>

@interface TyeEmbeddedMetalView : NSView {
@public
    bool _underSingleUiLayer;
    std::uint64_t _lastDrawableResizeNs;
}
@end

@implementation TyeEmbeddedMetalView
- (CALayer*)makeBackingLayer { return [CAMetalLayer layer]; }
- (NSView*)hitTest:(NSPoint)point {
    (void)point;
    return nil;
}
@end

namespace {

NSView* TopmostUiView(NSView* parent, bool underSingleUiLayer) {
    // Window owns the lower SDL_Metal view; SDL_GPU installs the upper UI view.
    NSView* topMetal = nil;
    for (NSView* sibling in [parent.subviews reverseObjectEnumerator]) {
        if ([sibling isKindOfClass:[TyeEmbeddedMetalView class]] ||
            ![sibling.layer isKindOfClass:[CAMetalLayer class]]) continue;
        if (topMetal) return topMetal;
        topMetal = sibling;
    }
    return underSingleUiLayer ? topMetal : nil;
}

void PlaceBelowUi(TyeEmbeddedMetalView* view) {
    auto* parent = view.superview;
    auto* ui = TopmostUiView(parent, view->_underSingleUiLayer);
    if (!ui) return;
    auto* siblings = parent.subviews;
    const auto panelIndex = [siblings indexOfObjectIdenticalTo:view];
    const auto uiIndex = [siblings indexOfObjectIdenticalTo:ui];
    if (panelIndex + 1 != uiIndex)
        [parent addSubview:view positioned:NSWindowBelow relativeTo:ui];
    ui.layer.opaque = NO;
}

}  // namespace

namespace tye::window {

bool SetRootMetalViewVisible(void* metalView, bool visible) noexcept {
    if (!metalView || ![NSThread isMainThread]) return false;
    @autoreleasepool {
        auto* view = static_cast<NSView*>(metalView);
        if (!view.layer || ![view.layer isKindOfClass:[CAMetalLayer class]])
            return false;
        [CATransaction begin];
        [CATransaction setDisableActions:YES];
        view.hidden = !visible;
        view.layer.hidden = !visible;
        [CATransaction commit];
        return true;
    }
}

bool RootMetalLayerVisible(void* nativeLayer) noexcept {
    if (!nativeLayer || ![NSThread isMainThread]) return false;
    return ![static_cast<CALayer*>(nativeLayer) isHidden];
}

bool CreateEmbeddedMetalView(SDL_Window* window,
                             EmbeddedMetalView& output) noexcept {
    output = {};
    if (!window || ![NSThread isMainThread]) return false;
    @autoreleasepool {
        auto* cocoa = static_cast<NSWindow*>(SDL_GetPointerProperty(
            SDL_GetWindowProperties(window), SDL_PROP_WINDOW_COCOA_WINDOW_POINTER,
            nullptr));
        if (!cocoa || !cocoa.contentView) return false;
        auto* view = [[TyeEmbeddedMetalView alloc] initWithFrame:NSZeroRect];
        if (!view) return false;
        view.wantsLayer = YES;
        view.hidden = YES;
        auto* layer = static_cast<CAMetalLayer*>(view.layer);
        if (!layer || ![layer isKindOfClass:[CAMetalLayer class]]) {
            [view release];
            return false;
        }
        [cocoa.contentView addSubview:view positioned:NSWindowAbove relativeTo:nil];
        PlaceBelowUi(view);
        output.NativeView = view;
        output.NativeLayer = layer;
        return true;
    }
}

bool MoveEmbeddedMetalView(EmbeddedMetalView handle,
                           SDL_Window* window, bool underSingleUiLayer) noexcept {
    if (!handle.NativeView || !window || ![NSThread isMainThread]) return false;
    @autoreleasepool {
        auto* cocoa = static_cast<NSWindow*>(SDL_GetPointerProperty(
            SDL_GetWindowProperties(window), SDL_PROP_WINDOW_COCOA_WINDOW_POINTER,
            nullptr));
        if (!cocoa || !cocoa.contentView) return false;
        auto* view = static_cast<TyeEmbeddedMetalView*>(handle.NativeView);
        view->_underSingleUiLayer = underSingleUiLayer;
        if (view.superview == cocoa.contentView) return true;
        view->_lastDrawableResizeNs = 0;
        [view removeFromSuperview];
        [cocoa.contentView addSubview:view positioned:NSWindowAbove relativeTo:nil];
        PlaceBelowUi(view);
        return true;
    }
}

bool LayoutEmbeddedMetalView(EmbeddedMetalView handle, std::int32_t x,
                             std::int32_t y, std::uint32_t width,
                             std::uint32_t height, bool visible,
                             std::int32_t& pixelWidth,
                             std::int32_t& pixelHeight, bool refreshOnly) noexcept {
    pixelWidth = pixelHeight = 0;
    if (!handle.NativeView || !handle.NativeLayer || ![NSThread isMainThread] ||
        width == 0 || height == 0) return false;
    @autoreleasepool {
        auto* view = static_cast<TyeEmbeddedMetalView*>(handle.NativeView);
        auto* parent = view.superview;
        auto* window = view.window;
        if (!parent || !window) return false;
        const auto scale = window.backingScaleFactor;
        if (!std::isfinite(scale) || scale <= 0) return false;
        const auto scaledWidth = std::round(width * scale);
        const auto scaledHeight = std::round(height * scale);
        if (scaledWidth > std::numeric_limits<std::int32_t>::max() ||
            scaledHeight > std::numeric_limits<std::int32_t>::max()) return false;
        const auto top = parent.isFlipped ? y :
            parent.bounds.size.height - y - height;
        PlaceBelowUi(view);
        const auto frame = NSMakeRect(x, top, width, height);
        auto* layer = static_cast<CAMetalLayer*>(handle.NativeLayer);
        auto drawable = CGSizeMake(scaledWidth, scaledHeight);
        const auto previous = layer.drawableSize;
        // Keep hit testing and the native frame live. During a stream of small
        // resizes, let Core Animation scale the previous drawable between
        // updates. The event pump repeats the old layout before the editor
        // publishes each frame, so only an unchanged publication ends a drag.
        if (!visible || view.hidden || layer.contentsScale != scale) {
            view->_lastDrawableResizeNs = 0;
        } else if (!CGSizeEqualToSize(previous, drawable)) {
            // Match the passive viewport refresh interval. Large aspect
            // changes (> 1/16 on either axis) reallocate immediately.
            constexpr std::uint64_t resizeIntervalNs = 100'000'000;
            const auto now = SDL_GetTicksNS();
            if ((refreshOnly || !NSEqualSizes(view.frame.size, frame.size)) &&
                view->_lastDrawableResizeNs && now - view->_lastDrawableResizeNs < resizeIntervalNs &&
                std::abs(previous.width - drawable.width) <= drawable.width / 16 &&
                std::abs(previous.height - drawable.height) <= drawable.height / 16) {
                drawable = previous;
            } else {
                view->_lastDrawableResizeNs = now;
            }
        }
        if (!NSEqualRects(view.frame, frame) || view.hidden == visible ||
            layer.contentsScale != scale ||
            !CGSizeEqualToSize(layer.drawableSize, drawable)) {
            [CATransaction begin];
            [CATransaction setDisableActions:YES];
            view.frame = frame;
            view.hidden = !visible;
            layer.contentsScale = scale;
            layer.drawableSize = drawable;
            [CATransaction commit];
        }
        pixelWidth = static_cast<std::int32_t>(drawable.width);
        pixelHeight = static_cast<std::int32_t>(drawable.height);
        return true;
    }
}

void DestroyEmbeddedMetalView(EmbeddedMetalView& handle) noexcept {
    if (!handle.NativeView) return;
    if (![NSThread isMainThread]) std::terminate();
    @autoreleasepool {
        auto* view = static_cast<TyeEmbeddedMetalView*>(handle.NativeView);
        [view removeFromSuperview];
        [view release];
        handle = {};
    }
}

}  // namespace tye::window
