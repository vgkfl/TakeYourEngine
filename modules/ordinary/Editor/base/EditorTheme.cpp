// Adapted from Infernux v0.4.0 (commit
// dce69593f7c4fd98f112d1c1c35b05b70f9da2d0):
// cpp/infernux/function/editor/EditorThemeTable.inl,
// cpp/infernux/function/editor/EditorThemeRegistry.cpp, and
// cpp/infernux/function/renderer/gui/InxGUI.cpp.
//
// MIT License
// Copyright (c) 2024-2026 Lizhe Chen
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in all
// copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.

#include "EditorTheme.hpp"

#include <imgui.h>

#include <algorithm>
#include <cmath>

namespace tye::editor {
namespace {

struct ThemeRoles {
    ImVec4 Accent = tone::Accent;
    ImVec4 Background = tone::Gray(tone::Chrome);
    ImVec4 Surface = tone::Gray(tone::Surface);
    ImVec4 Raised = tone::Gray(tone::Raised);
    ImVec4 Hover = tone::Gray(tone::Hover);
    ImVec4 Text{210.f / 255.f, 210.f / 255.f, 210.f / 255.f, 1.0f};
    ImVec4 Dim{137.f / 255.f, 137.f / 255.f, 137.f / 255.f, 1.0f};
    ImVec4 Border = tone::Gray(tone::Divider);
};

ImVec4 Mix(const ImVec4& from, const ImVec4& to, float amount) noexcept {
    return {from.x + (to.x - from.x) * amount,
            from.y + (to.y - from.y) * amount,
            from.z + (to.z - from.z) * amount,
            from.w + (to.w - from.w) * amount};
}

ImVec4 Alpha(const ImVec4& color, float alpha) noexcept {
    return {color.x, color.y, color.z, alpha};
}

void ApplyColors(ImGuiStyle& style) noexcept {
    const ThemeRoles role{};
    auto* color = style.Colors;
    const ImVec4 transparent{0, 0, 0, 0};

    color[ImGuiCol_Text] = role.Text;
    color[ImGuiCol_TextDisabled] = role.Dim;
    color[ImGuiCol_TextSelectedBg] = Alpha(role.Accent, 0.35f);

    color[ImGuiCol_WindowBg] = role.Surface;
    color[ImGuiCol_ChildBg] = role.Surface;
    color[ImGuiCol_PopupBg] = Alpha(role.Raised, 0.98f);
    color[ImGuiCol_FrameBg] = tone::Gray(tone::Field);
    color[ImGuiCol_FrameBgHovered] = tone::Gray(32);
    color[ImGuiCol_FrameBgActive] = tone::Gray(38);
    color[ImGuiCol_TitleBg] = role.Background;
    // Panel chrome stays dark when focus moves, as in the web reference.
    color[ImGuiCol_TitleBgActive] = color[ImGuiCol_TitleBg];
    color[ImGuiCol_TitleBgCollapsed] = color[ImGuiCol_TitleBg];
    color[ImGuiCol_MenuBarBg] = role.Background;

    color[ImGuiCol_ScrollbarBg] = transparent;
    color[ImGuiCol_ScrollbarGrab] = Mix(role.Surface, role.Text, 0.14f);
    color[ImGuiCol_ScrollbarGrabHovered] = Mix(role.Surface, role.Text, 0.26f);
    color[ImGuiCol_ScrollbarGrabActive] = Alpha(role.Accent, 0.70f);
    color[ImGuiCol_CheckMark] = role.Accent;
    color[ImGuiCol_SliderGrab] = Alpha(role.Accent, 0.88f);
    color[ImGuiCol_SliderGrabActive] = role.Accent;
    color[ImGuiCol_NavHighlight] = role.Accent;

    color[ImGuiCol_Button] = role.Raised;
    color[ImGuiCol_ButtonHovered] = role.Hover;
    color[ImGuiCol_ButtonActive] = tone::Selection;
    color[ImGuiCol_Header] = tone::Selection;
    color[ImGuiCol_HeaderHovered] = tone::Gray(46);
    color[ImGuiCol_HeaderActive] = color[ImGuiCol_Header];

    color[ImGuiCol_Border] = role.Border;
    color[ImGuiCol_BorderShadow] = transparent;
    color[ImGuiCol_Separator] = role.Border;
    color[ImGuiCol_SeparatorHovered] = Alpha(role.Accent, 0.60f);
    color[ImGuiCol_SeparatorActive] = Alpha(role.Accent, 0.80f);
    color[ImGuiCol_ResizeGrip] = transparent;
    color[ImGuiCol_ResizeGripHovered] = Alpha(role.Accent, 0.30f);
    color[ImGuiCol_ResizeGripActive] = Alpha(role.Accent, 0.50f);

    color[ImGuiCol_Tab] = color[ImGuiCol_TitleBg];
    color[ImGuiCol_TabHovered] = role.Hover;
    color[ImGuiCol_TabSelected] = role.Raised;
    color[ImGuiCol_TabSelectedOverline] = tone::Gray(98);
    color[ImGuiCol_TabDimmed] = color[ImGuiCol_Tab];
    color[ImGuiCol_TabDimmedSelected] = color[ImGuiCol_TabSelected];
    color[ImGuiCol_TabDimmedSelectedOverline] = color[ImGuiCol_TabSelectedOverline];
    color[ImGuiCol_DockingPreview] = Alpha(role.Accent, .72f);
    color[ImGuiCol_DockingEmptyBg] = tone::Gray(tone::Gutter);

    color[ImGuiCol_PlotLines] = Mix(role.Surface, role.Text, 0.45f);
    color[ImGuiCol_PlotHistogram] = role.Text;
    color[ImGuiCol_DragDropTarget] = role.Accent;
    color[ImGuiCol_DragDropTargetBg] = transparent;
    color[ImGuiCol_ModalWindowDimBg] = {0, 0, 0, 0.56f};
    color[ImGuiCol_TableHeaderBg] = role.Surface;
    color[ImGuiCol_TableBorderStrong] = role.Border;
    color[ImGuiCol_TableBorderLight] = Mix(role.Background, role.Border, 0.5f);
    color[ImGuiCol_TableRowBg] = transparent;
    color[ImGuiCol_TableRowBgAlt] = {1, 1, 1, 0.02f};
}

void ApplyDimensions(ImGuiStyle& style) noexcept {
    style.WindowPadding = {8.0f, 6.0f};
    style.FramePadding = {6.0f, 5.0f};
    style.CellPadding = {3.0f, 1.0f};
    style.ItemSpacing = {5.0f, 3.0f};
    style.ItemInnerSpacing = {4.0f, 2.0f};
    style.IndentSpacing = 18.0f;
    style.ScrollbarSize = 8.0f;
    style.GrabMinSize = 6.0f;
    style.WindowBorderSize = 1.0f;
    style.ChildBorderSize = 1.0f;
    style.PopupBorderSize = 1.0f;
    style.FrameBorderSize = 1.0f;
    style.TabBorderSize = 0.0f;
    // Active tabs meet the surface below them. The overline marks focus.
    style.TabBarBorderSize = 0.0f;
    style.TabMinWidthBase = 133.0f;
    style.TabBarOverlineSize = 1.0f;
    // Dock splitters extend their hit area with WindowBorderHoverPadding.
    style.DockingSeparatorSize = 1.0f;
    style.WindowRounding = 0.0f;
    style.ChildRounding = 0.0f;
    style.FrameRounding = 3.0f;
    style.PopupRounding = 4.0f;
    style.ScrollbarRounding = 4.0f;
    style.GrabRounding = 0.0f;
    style.TabRounding = 4.0f;
    style.AntiAliasedLines = true;
    style.AntiAliasedFill = true;
}

}  // namespace

void ApplyEditorTheme(float dpiScale) noexcept {
    if (!ImGui::GetCurrentContext()) return;
    ImGui::StyleColorsDark();
    auto& style = ImGui::GetStyle();
    ApplyColors(style);
    ApplyDimensions(style);
    if (std::isfinite(dpiScale) && dpiScale > 0 &&
        std::abs(dpiScale - 1.0f) >= 0.01f)
        style.ScaleAllSizes(dpiScale);
    // ScaleAllSizes truncates dimensions, including at 75% UI scale.
    style.DockingSeparatorSize = std::max(1.f, style.DockingSeparatorSize);
}

void PushFlatButtonStyle(const ImVec4& base) noexcept {
    ImGui::PushStyleColor(ImGuiCol_Button, base);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
        ImVec4{std::min(base.x + .06f, 1.f),
               std::min(base.y + .06f, 1.f),
               std::min(base.z + .06f, 1.f), base.w});
    ImGui::PushStyleColor(ImGuiCol_ButtonActive,
        ImVec4{std::min(base.x + .12f, 1.f),
               std::min(base.y + .12f, 1.f),
               std::min(base.z + .12f, 1.f), base.w});
}

void PushGhostButtonStyle() noexcept {
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4{0, 0, 0, 0});
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                          ImVec4{1, 1, 1, .06f});
    ImGui::PushStyleColor(ImGuiCol_ButtonActive,
                          ImVec4{1, 1, 1, .10f});
}

}  // namespace tye::editor
