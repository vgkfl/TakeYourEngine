#pragma once
#include <Ui/include/Interface/tye/ui/GameUiControlApi.hpp>
#include <WindowSDL3/include/Interface/tye/window/WindowPointerApi.hpp>
#include <algorithm>
#include <vector>

namespace tye::ui {
// Screen-space preset for RML documents authored in dp. Layout and draw data
// use drawable pixels, and copied Window events arrive in logical coordinates.
struct WindowUiViewport final {
    float InputScaleX = 1;
    float InputScaleY = 1;
    float DpRatio = 1;
};

inline WindowUiViewport FitWindowUiViewport(std::uint32_t drawableWidth, std::uint32_t drawableHeight,
                                            std::int32_t logicalWidth, std::int32_t logicalHeight) noexcept {
    if (!drawableWidth || !drawableHeight || logicalWidth <= 0 || logicalHeight <= 0)
        return {};
    const float scaleX = float(drawableWidth) / logicalWidth;
    const float scaleY = float(drawableHeight) / logicalHeight;
    return {scaleX, scaleY, std::clamp(std::min(scaleX, scaleY), .25f, 8.f)};
}

// For HUDs authored against a minimum design area in dp. Only the density
// changes. Percent anchors still use the whole drawable and input remains
// in drawable pixels, even when the Game panel is smaller than the design.
inline float FitUiDesignDensity(std::uint32_t drawableWidth, std::uint32_t drawableHeight,
                                std::uint32_t designWidth, std::uint32_t designHeight) noexcept {
    if (!drawableWidth || !drawableHeight || !designWidth || !designHeight)
        return 1.f;
    return std::clamp(std::min(float(drawableWidth) / designWidth,
                               float(drawableHeight) / designHeight), .25f, 8.f);
}

// SDL scancodes/modifier bit positions are translated from copied Window data;
// no SDL initialization, raw events or platform callbacks live in Ui.
inline UiKey WindowKey(std::uint32_t scan) noexcept {
    switch(scan) {
    case 4:return UiKey::A;case 6:return UiKey::C;case 25:return UiKey::V;case 27:return UiKey::X;
    case 28:return UiKey::Y;case 29:return UiKey::Z;case 40:return UiKey::Enter;case 41:return UiKey::Escape;
    case 42:return UiKey::Backspace;case 43:return UiKey::Tab;case 44:return UiKey::Space;
    case 74:return UiKey::Home;case 75:return UiKey::PageUp;case 76:return UiKey::Delete;
    case 77:return UiKey::End;case 78:return UiKey::PageDown;case 79:return UiKey::Right;
    case 80:return UiKey::Left;case 81:return UiKey::Down;case 82:return UiKey::Up;default:return UiKey::Unknown;
    }
}
inline bool ConvertWindowInput(const window::WindowUiEvent& event,float sx,float sy,UiInput& result) noexcept {
    result={};const auto mods=event.Modifiers;
    result.Modifiers=((mods&0x0003)?UiShift:0)|((mods&0x00c0)?UiControl:0)|((mods&0x0300)?UiAlt:0)|((mods&0x0c00)?UiMeta:0);
    switch(event.Kind) {
    case window::UiEventKind::MouseMove:result.Kind=UiInputKind::Move;result.X=event.X*sx;result.Y=event.Y*sy;break;
    case window::UiEventKind::MouseDown:case window::UiEventKind::MouseUp:
        if(event.Button<1 || event.Button>3)return false;
        result.Kind=event.Kind==window::UiEventKind::MouseDown?UiInputKind::Down:UiInputKind::Up;
        result.Button=event.Button==1?0:event.Button==3?1:2;break;
    case window::UiEventKind::MouseWheel:result.Kind=UiInputKind::Wheel;result.X=-event.DeltaX;result.Y=-event.DeltaY;break;
    case window::UiEventKind::KeyDown:case window::UiEventKind::KeyUp:
        result.Kind=event.Kind==window::UiEventKind::KeyDown?UiInputKind::KeyDown:UiInputKind::KeyUp;
        result.Key=WindowKey(event.Scancode);if(result.Key==UiKey::Unknown)return false;break;
    case window::UiEventKind::TextInput:
        if(event.TextTruncated || event.TextBytes>event.Text.size())return false;
        result.Kind=UiInputKind::Text;result.Text={event.Text.data(),event.TextBytes};break;
    case window::UiEventKind::FocusLost:result.Kind=UiInputKind::FocusLost;break;
    default:return false;
    }
    return true;
}
} // namespace tye::ui
