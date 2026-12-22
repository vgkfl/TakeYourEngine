#ifndef TYE_EDITOR_THEME_HPP
#define TYE_EDITOR_THEME_HPP

#include <imgui.h>

namespace tye::editor {

// Requires a current ImGui context. Applies the TYE workbench palette and
// dimensions, then scales dimensions (but not fonts) for the display DPI.
void ApplyEditorTheme(float dpiScale) noexcept;
void PushFlatButtonStyle(const ImVec4& base) noexcept;
void PushGhostButtonStyle() noexcept;

namespace tone {
inline constexpr int DockDivider = 16;
inline constexpr int Gutter = 21;
inline constexpr int Chrome = 25;
inline constexpr int Field = 23;
inline constexpr int Surface = 36;
inline constexpr int Raised = 48;
inline constexpr int Hover = 57;
inline constexpr int Divider = 56;
inline constexpr int FieldBorder = 65;
inline constexpr ImVec4 Selection{81.f/255.f, 50.f/255.f, 57.f/255.f, 1.f};
inline constexpr ImVec4 Accent{230.f/255.f, 77.f/255.f, 90.f/255.f, 1.f};
inline constexpr ImVec4 Gray(int value) noexcept {
    const float channel = value / 255.f;
    return {channel, channel, channel, 1.f};
}
}  // namespace tone

}  // namespace tye::editor

#endif
