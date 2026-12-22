#pragma once
#include <cstdint>

namespace tye::ui::components {
// Author data only: no DOM, GPU pointers, runtime handles or input callbacks.
// UI hierarchy is the owning ECS entity tree; local units are logical pixels.
struct Canvas final {
    std::uint32_t Enabled=1;
    float ReferenceWidth=1920,ReferenceHeight=1080;
    // 0: constant logical pixels; 1: uniformly fit the reference resolution.
    std::uint32_t ScaleMode=1;
    std::int32_t SortOrder=0;
    std::uint32_t Modal=0;
};
struct RectTransform final {
    float AnchorMinX=0,AnchorMinY=0,AnchorMaxX=0,AnchorMaxY=0;
    float PivotX=0,PivotY=0;
    float PositionX=0,PositionY=0,Width=160,Height=40;
    std::int32_t Order=0;
    std::uint32_t Visible=1;
};
// Optional on Canvas or RectTransform. Absent/0 preserves free anchoring.
struct UiLayout final {
    std::uint32_t Mode=2; // 1 row, 2 column, 3 uniform grid, 4 overlay
    float Gap=8;
    std::uint32_t Columns=2;
};
struct UiSlot final {
    float MarginX=0,MarginY=0,Grow=0;
    std::uint32_t AlignX=0,AlignY=0; // start, center, end, fill
};
// Empty Source inherits the nearest ancestor. Other empty fields keep
// the authored component values. Keys are local to this World.
struct UiBinding final {
    char Source[64]{},Text[64]{},Visible[64]{},Progress[64]{},Fill[64]{},Interactable[64]{},Event[64]{};
};
// Themes follow the effective UI hierarchy, including mounted prefab roots.
struct UiTheme final {
    char FontFamily[64]{"tye-ui"};
    float FontScale=1;
    float Text[3]{1,1,1},Secondary[3]{.75f,.8f,.9f};
    float Panel[3]{.08f,.1f,.14f};
    float Button[3]{.15f,.3f,.6f},Hover[3]{.2f,.4f,.8f},Pressed[3]{.1f,.2f,.4f};
    float Progress[3]{.15f,.8f,.35f};
};
struct UiThemeOverride final {
    std::uint32_t LocalFont=0,LocalColor=0,Secondary=0,LocalButton=0,LocalProgress=0,UsePanel=0;
};
// Outlet names a receiving container. Mount connects this Rect to an outlet
// in the same World without changing the authored ECS parent.
struct UiPrefabSlot final {
    char Outlet[64]{},Mount[64]{};
};
struct UiStyle final {
    float Background[3]{.08f,.1f,.14f};float BackgroundAlpha=1;
    float Border[3]{.3f,.35f,.45f};float BorderAlpha=1;
    float BorderWidth=0,CornerRadius=0,Padding=0,Opacity=1;
};
struct UiText final {
    char Value[256]{"Text"};
    char FontFamily[64]{"tye-ui"};
    float FontSize=20;
    float Color[3]{1,1,1};float Alpha=1;
    std::uint32_t Alignment=0; // 0 left, 1 center, 2 right
};
struct UiImage final {
    char Source[256]{}; // supplied UiImage asset key; not a native filesystem path
    float Opacity=1;
};
struct UiButton final {
    std::uint32_t Interactable=1;
    char Action[64]{"click"};
    float Normal[3]{.15f,.3f,.6f};
    float Hover[3]{.2f,.4f,.8f};
    float Pressed[3]{.1f,.2f,.4f};
};
struct UiProgressBar final {
    float Minimum=0,Maximum=100,Value=100;
    float Fill[3]{.15f,.8f,.35f};
};
struct UiInputField final {
    char Value[256]{};
    char Placeholder[128]{"Enter text"};
    std::uint32_t MaxLength=255,Password=0,Interactable=1;
    char Action[64]{"change"};
};
struct UiScrollView final { std::uint32_t Horizontal=0,Vertical=1; };
struct UiToggle final {
    std::uint32_t Checked=0,Interactable=1;
    char Action[64]{"toggle"};
};
struct UiSlider final {
    float Minimum=0,Maximum=1,Value=.5f,Step=.01f;
    std::uint32_t Interactable=1;
    char Action[64]{"value_changed"};
};
} // namespace tye::ui::components
