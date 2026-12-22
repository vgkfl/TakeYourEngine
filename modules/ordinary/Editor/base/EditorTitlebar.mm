#include "EditorTitlebar.hpp"

#include <SDL3/SDL.h>

#import <AppKit/AppKit.h>

#include <exception>
#include <cstdlib>

namespace tye::editor {

namespace {
SDL_HitTestResult SDLCALL TitlebarHitTest(SDL_Window*, const SDL_Point* point,
                                         void* data) {
    const auto& state = *static_cast<EditorTitlebarState*>(data);
    return state.DragEnabled && point->y >= 0 && point->y < state.Height &&
                   point->x >= state.DragStart
        ? SDL_HITTEST_DRAGGABLE : SDL_HITTEST_NORMAL;
}
}

bool SetEditorTitlebarIntegrated(SDL_Window* window,
                            EditorTitlebarState& state) noexcept {
    if (!window || state.Window || ![NSThread isMainThread]) return false;
    @autoreleasepool {
        auto* cocoa = static_cast<NSWindow*>(SDL_GetPointerProperty(
            SDL_GetWindowProperties(window), SDL_PROP_WINDOW_COCOA_WINDOW_POINTER,
            nullptr));
        if (!cocoa) return false;
        state.Window = [cocoa retain];
        state.BackgroundColor = [cocoa.backgroundColor retain];
        state.Appearance = [cocoa.appearance retain];
        state.ColorSpace = [cocoa.colorSpace retain];
        state.SdlWindow = window;
        state.FullSizeContentView = (cocoa.styleMask & NSWindowStyleMaskFullSizeContentView) != 0;
        state.TitleVisibility = static_cast<std::int32_t>(cocoa.titleVisibility);
        state.Transparent = cocoa.titlebarAppearsTransparent;
        const auto size = cocoa.contentView.bounds.size;
        if (@available(macOS 11.0, *)) {
            state.HasSeparatorStyle = true;
            state.SeparatorStyle = static_cast<std::int32_t>(
                cocoa.titlebarSeparatorStyle);
            cocoa.titlebarSeparatorStyle = NSTitlebarSeparatorStyleNone;
        }
        cocoa.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
        cocoa.colorSpace = [NSColorSpace sRGBColorSpace];
        cocoa.backgroundColor = [NSColor colorWithSRGBRed:26.0 / 255.0 green:26.0 / 255.0 blue:26.0 / 255.0 alpha:1.0];
        cocoa.titlebarAppearsTransparent = YES;
        cocoa.titleVisibility = NSWindowTitleHidden;
        // Draw the editor row inside the real titlebar while AppKit retains
        // the standard window controls. Preserve the SDL content dimensions.
        cocoa.styleMask |= NSWindowStyleMaskFullSizeContentView;
        [cocoa setContentSize:size];
        SDL_SetWindowHitTest(window, TitlebarHitTest, &state);
        return true;
    }
}

void SetEditorTitlebarDragRegion(EditorTitlebarState& state, float height,
                                float start, bool enabled) noexcept {
    state.Height = height;
    state.DragStart = start;
    state.DragEnabled = enabled;
}

void TraceEditorNativeFocusForTest(SDL_Window* window) noexcept {
    const auto* path = std::getenv("TYE_TEST_EDITOR_NATIVE_FOCUS_STATE");
    if (!path || !window) return;
    @autoreleasepool {
        auto* cocoa = static_cast<NSWindow*>(SDL_GetPointerProperty(
            SDL_GetWindowProperties(window), SDL_PROP_WINDOW_COCOA_WINDOW_POINTER,
            nullptr));
        if (!cocoa) return;
        NSMutableArray* windows = [NSMutableArray array];
        int count = 0;
        auto** native = SDL_GetWindows(&count);
        for (int i = 0; native && i < count; ++i) {
            auto* item = static_cast<NSWindow*>(SDL_GetPointerProperty(
                SDL_GetWindowProperties(native[i]), SDL_PROP_WINDOW_COCOA_WINDOW_POINTER,
                nullptr));
            if (!item) continue;
            [windows addObject:@{@"id": @(SDL_GetWindowID(native[i])),
                @"key": @(item.isKeyWindow), @"visible": @(item.isVisible),
                @"title": item.title ?: @"",
                @"level": @(item.level),
                @"focusable": @(!(SDL_GetWindowFlags(native[i]) & SDL_WINDOW_NOT_FOCUSABLE))}];
        }
        SDL_free(native);
        auto* keyboard = SDL_GetKeyboardFocus();
        NSDictionary* state = @{@"ticks": @(SDL_GetTicks()),
            @"mainId": @(SDL_GetWindowID(window)),
            @"keyboardId": @(keyboard ? SDL_GetWindowID(keyboard) : 0),
            @"appActive": @(NSApp.isActive), @"mainKey": @(cocoa.isKeyWindow),
            @"windows": windows};
        NSData* data = [NSJSONSerialization dataWithJSONObject:state options:0 error:nil];
        NSString* destination = [NSString stringWithUTF8String:path];
        [data writeToFile:destination atomically:YES];
    }
}

void RestoreEditorTitlebar(EditorTitlebarState& state) noexcept {
    if (!state.Window) return;
    if (![NSThread isMainThread]) std::terminate();
    @autoreleasepool {
        auto* cocoa = static_cast<NSWindow*>(state.Window);
        SDL_SetWindowHitTest(state.SdlWindow, nullptr, nullptr);
        const auto size = cocoa.contentView.bounds.size;
        if (!state.FullSizeContentView)
            cocoa.styleMask &= ~NSWindowStyleMaskFullSizeContentView;
        cocoa.titleVisibility = static_cast<NSWindowTitleVisibility>(state.TitleVisibility);
        [cocoa setContentSize:size];
        if (@available(macOS 11.0, *)) {
            if (state.HasSeparatorStyle)
                cocoa.titlebarSeparatorStyle =
                    static_cast<NSTitlebarSeparatorStyle>(state.SeparatorStyle);
        }
        cocoa.titlebarAppearsTransparent = state.Transparent;
        cocoa.backgroundColor = static_cast<NSColor*>(state.BackgroundColor);
        cocoa.appearance = static_cast<NSAppearance*>(state.Appearance);
        cocoa.colorSpace = static_cast<NSColorSpace*>(state.ColorSpace);
        [static_cast<NSColor*>(state.BackgroundColor) release];
        [static_cast<NSAppearance*>(state.Appearance) release];
        [static_cast<NSColorSpace*>(state.ColorSpace) release];
        [cocoa release];
        state = {};
    }
}

}  // namespace tye::editor
