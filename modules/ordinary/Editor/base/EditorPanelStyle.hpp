#pragma once

// Logical pixels from design/workbench/ue-reference/styles.css (font = 12px).
// These are presentation helpers; copied values and owner edit intents stay unchanged.
#include <imgui.h>
#include <imgui_internal.h>
#include <Editor/include/Interface/tye/editor/EditorControlApi.hpp>
#include "EditorTheme.hpp"

#include <algorithm>
#include <cstdio>
#include <cmath>
#include <string_view>

namespace tye::editor::panel {

using tone::Gray;
inline ImVec4 Selection() { return tone::Selection; }
inline float Scale() { return ImGui::GetStyle().IndentSpacing / 18.f; }
inline constexpr float OutlineRowHeight = 18.f;
inline constexpr float OutlineSelectionBar = 2.f;
inline constexpr float OutlineControlWidth = 15.f;
inline constexpr float OutlineGutter = OutlineSelectionBar + 2.f * OutlineControlWidth;
inline constexpr float IndentWidth = 10.f; // One fold-arrow slot per tree level.

enum class Glyph { Save, Folder, Cursor, Add, Play, Pause, Stop, Step, More,
    Monitor, Settings, Move, Rotate, Scale, Search, Star, List, Grid, Terminal, Close };

// Same 16px stroke vocabulary as the reference SVGs, rendered as native vectors.
inline void Icon(ImDrawList* draw, Glyph glyph, ImVec2 p, float size, ImU32 color) {
    const float s=size/16.f;
    const auto at=[&](float x,float y){return ImVec2{p.x+x*s,p.y+y*s};};
    const auto line=[&](float x,float y,float a,float b){draw->AddLine(at(x,y),at(a,b),color,1.3f*s);};
    const auto rect=[&](float x,float y,float a,float b){draw->AddRect(at(x,y),at(a,b),color,0,0,1.3f*s);};
    switch(glyph) {
    case Glyph::Save: rect(2,2,14,14);rect(5,2,11,6);rect(5,9,11,14);break;
    case Glyph::Folder: line(1,4,6,4);line(6,4,8,6);line(8,6,15,6);line(15,6,14,14);line(14,14,1,14);line(1,14,1,4);break;
    case Glyph::Cursor: line(3,2,13,8);line(13,8,8,9);line(8,9,6,14);line(6,14,3,2);break;
    case Glyph::Add: line(8,2,8,14);line(2,8,14,8);break;
    case Glyph::Play: draw->AddTriangleFilled(at(5,2),at(13,8),at(5,14),color);break;
    case Glyph::Pause: line(5,3,5,13);line(11,3,11,13);break;
    case Glyph::Stop: draw->AddRectFilled(at(3,3),at(13,13),color);break;
    case Glyph::Step: line(13,3,13,13);draw->AddTriangleFilled(at(3,3),at(11,8),at(3,13),color);break;
    case Glyph::More: for(int y:{3,8,13})draw->AddCircleFilled(at(8,y),s,color);break;
    case Glyph::Monitor: rect(1,2,15,12);line(8,12,8,15);line(5,15,11,15);break;
    case Glyph::Settings: draw->AddCircle(at(8,8),5*s,color,12,1.3f*s);draw->AddCircle(at(8,8),2*s,color,12,1.3f*s);for(int axis=0;axis<4;++axis){float a=axis*1.5707963f;draw->AddLine(at(8+5*std::cos(a),8+5*std::sin(a)),at(8+7*std::cos(a),8+7*std::sin(a)),color,2*s);}break;
    case Glyph::Move: line(8,1,8,15);line(1,8,15,8);line(8,1,6,3);line(8,1,10,3);line(8,15,6,13);line(8,15,10,13);line(1,8,3,6);line(1,8,3,10);line(15,8,13,6);line(15,8,13,10);break;
    case Glyph::Rotate: draw->PathArcTo(at(8,8),6*s,3.5f,8.7f,20);draw->PathStroke(color,0,1.3f*s);line(2,2,2,6);line(2,6,6,6);break;
    case Glyph::Scale: line(2,10,2,14);line(2,14,6,14);line(14,6,14,2);line(14,2,10,2);line(2,14,14,2);break;
    case Glyph::Search: draw->AddCircle(at(7,7),5*s,color,16,1.3f*s);line(11,11,15,15);break;
    case Glyph::Star: {ImVec2 v[10];for(int i=0;i<10;++i){float a=-1.5707963f+i*.6283185f;float r=i%2?3.f:7.f;v[i]=at(8+r*std::cos(a),8+r*std::sin(a));}draw->AddPolyline(v,10,color,ImDrawFlags_Closed,1.3f*s);break;}
    case Glyph::List: for(int y:{3,8,13}){line(5,y,14,y);line(1,y,2,y);}break;
    case Glyph::Grid: rect(2,2,7,7);rect(9,2,14,7);rect(2,9,7,14);rect(9,9,14,14);break;
    case Glyph::Terminal: line(3,4,7,8);line(7,8,3,12);line(9,12,13,12);break;
    case Glyph::Close: line(4,4,12,12);line(4,12,12,4);break;
    }
}

inline bool IconButton(const char* id, Glyph glyph, const char* tip,
                       bool enabled, bool selected, ImVec2 size) {
    const float s=Scale();
    ImGui::BeginDisabled(!enabled);
    const bool clicked=ImGui::InvisibleButton(id, size, ImGuiButtonFlags_EnableNav);
    const bool hovered=ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
    const bool pressed=ImGui::IsItemActive();
    auto* draw=ImGui::GetWindowDrawList();const auto low=ImGui::GetItemRectMin(),high=ImGui::GetItemRectMax();
    if(selected||hovered||pressed)draw->AddRectFilled(low,high,
        ImGui::GetColorU32(selected||pressed?Selection():Gray(tone::Hover)),3*s);
    Icon(draw,glyph,{low.x+(size.x-16.f*s)*.5f,low.y+(size.y-16.f*s)*.5f},16*s,
        ImGui::GetColorU32(enabled?Gray(210):Gray(100)));
    if (enabled && ImGui::IsItemFocused())
        ImGui::RenderNavCursor(ImRect(low, high), ImGui::GetItemID());
    if(hovered || (enabled && ImGui::IsItemFocused() && ImGui::GetIO().NavVisible))
        ImGui::SetTooltip("%s",tip);
    ImGui::EndDisabled();return clicked;
}

inline bool IconButton(const char* id, Glyph glyph, const char* tip,
                       bool enabled=true, bool selected=false, float logicalSize=28.f) {
    const float side = logicalSize * Scale();
    return IconButton(id, glyph, tip, enabled, selected, {side, side});
}

struct Controls final {
    explicit Controls(bool compact = false) {
        const float s = Scale();
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2{5.f*s, (compact ? 4.f : 5.f)*s});
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2{5.f*s, 0.f});
        ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2{0.f, 1.f*s});
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 3.f*s);
        ImGui::PushStyleVar(ImGuiStyleVar_DisabledAlpha, .65f);
        ImGui::PushStyleColor(ImGuiCol_Border, Gray(tone::FieldBorder));
        ImGui::PushStyleColor(ImGuiCol_FrameBg, Gray(tone::Field));
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, Gray(32));
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive, Gray(38));
        ImGui::PushStyleColor(ImGuiCol_Header, Selection());
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered, Gray(41));
        ImGui::PushStyleColor(ImGuiCol_HeaderActive, Selection());
        ImGui::PushStyleColor(ImGuiCol_Button, Gray(tone::Raised));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, Gray(tone::Hover));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, Selection());
        ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase);
    }
    ~Controls() { ImGui::PopFont(); ImGui::PopStyleColor(10); ImGui::PopStyleVar(5); }
    Controls(const Controls&) = delete;
    Controls& operator=(const Controls&) = delete;
};

inline void Cube(ImDrawList* draw, ImVec2 p, float size, ImU32 color) {
    const ImVec2 top{p.x+size*.5f, p.y}, left{p.x, p.y+size*.25f},
        right{p.x+size, p.y+size*.25f}, middle{p.x+size*.5f, p.y+size*.5f},
        bottom{p.x+size*.5f, p.y+size}, bl{p.x, p.y+size*.75f},
        br{p.x+size, p.y+size*.75f};
    draw->AddLine(top, left, color); draw->AddLine(top, right, color);
    draw->AddLine(left, middle, color); draw->AddLine(right, middle, color);
    draw->AddLine(left, bl, color); draw->AddLine(right, br, color);
    draw->AddLine(bl, bottom, color); draw->AddLine(br, bottom, color);
    draw->AddLine(middle, bottom, color);
}

inline void Ellipsis(ImDrawList* draw, ImVec2 low, ImVec2 high, const char* text,
                     ImVec4 color) {
    ImGui::PushStyleColor(ImGuiCol_Text, color);
    ImGui::RenderTextEllipsis(draw, low, high, high.x, text, nullptr, nullptr);
    ImGui::PopStyleColor();
}

// Both Inspector entry paths use these same metrics. Component chips carry
// names only; the two display modes use the reference's grid/list glyphs.
inline float ComponentButtonWidth(const char* label, bool mode) {
    const float s = Scale();
    const char* text = mode && std::string_view(label) == "组件" ? "缩略" : label;
    ImGui::PushFont(nullptr, (mode ? 9.f : 10.f)*s);
    const float width = ImGui::CalcTextSize(text).x + (mode ? 24.f : 16.f)*s;
    ImGui::PopFont();
    return mode ? width : std::min(190.f*s, width);
}

inline bool ComponentButton(const char* label, bool mode, bool selected) {
    const float s = Scale();
    const char* text = mode && std::string_view(label) == "组件" ? "缩略" : label;
    const float width = ComponentButtonWidth(label, mode), height = (mode ? 21.f : 24.f)*s;
    ImGui::PushFont(nullptr, (mode ? 9.f : 10.f)*s);
    ImGui::PushStyleColor(ImGuiCol_Button, selected ? Selection() : Gray(mode ? 47 : 32));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, selected ? Selection() : Gray(tone::Hover));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, Selection());
    ImGui::PushStyleColor(ImGuiCol_Border, selected && !mode ?
        ImGui::GetStyleColorVec4(ImGuiCol_CheckMark) : Gray(mode ? 74 : 65));
    // These are navigation choices, like tabs. Select on press; ordinary
    // action buttons retain release/cancel behavior.
    const bool clicked = ImGui::ButtonEx("##component-choice", {width, height},
        ImGuiButtonFlags_PressedOnClick);
    const auto low = ImGui::GetItemRectMin(), high = ImGui::GetItemRectMax();
    auto* draw = ImGui::GetWindowDrawList();
    const auto textColor = selected ? Gray(238) : Gray(210);
    if (mode) Icon(draw, std::string_view(label) == "组件" ? Glyph::Grid : Glyph::List,
        {low.x+5.f*s, low.y+(height-11.f*s)*.5f}, 11.f*s, ImGui::GetColorU32(textColor));
    Ellipsis(draw, {low.x+(mode ? 19.f : 8.f)*s, low.y+(height-ImGui::GetFontSize())*.5f},
        {high.x-(mode ? 5.f : 8.f)*s, high.y}, text, textColor);
    if (ImGui::IsItemHovered() && ImGui::CalcTextSize(text).x > width-16.f*s)
        ImGui::SetTooltip("%s", text);
    ImGui::PopStyleColor(4);
    ImGui::PopFont();
    return clicked;
}

inline void Band(float height, int gray = 32, int borderGray = -1) {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x;
    auto* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(p, {p.x+width, p.y+height}, ImGui::GetColorU32(Gray(gray)));
    if (borderGray >= 0)
        draw->AddRectFilled({p.x, p.y+height-1}, {p.x+width, p.y+height}, ImGui::GetColorU32(Gray(borderGray)));
}

inline void FocusBorder() {
    if (ImGui::IsItemActive()) ImGui::GetWindowDrawList()->AddRect(
        ImGui::GetItemRectMin(), ImGui::GetItemRectMax(),
        ImGui::GetColorU32(ImGuiCol_CheckMark), 3.f * Scale());
}

inline bool Search(const char* id, const char* hint, char* buffer, std::size_t capacity,
                   bool compact = false) {
    const float s = Scale();
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2{24.f*s, (compact ? 4.f : 5.f)*s});
    const bool changed = ImGui::InputTextWithHint(id, hint, buffer, capacity);
    ImGui::PopStyleVar();
    FocusBorder();
    const ImVec2 p = ImGui::GetItemRectMin();
    const float y = (p.y+ImGui::GetItemRectMax().y)*.5f;
    auto* draw = ImGui::GetWindowDrawList();
    const ImU32 color = ImGui::GetColorU32(Gray(146));
    draw->AddCircle({p.x+10.f*s, y-1.f*s}, 4.f*s, color, 12, s);
    draw->AddLine({p.x+13.f*s, y+2.f*s}, {p.x+17.f*s, y+6.f*s}, color, s);
    return changed;
}

inline void ObjectIcon(ImDrawList* draw, WidgetIcon kind, ImVec2 p, float size, ImU32 color) {
    const float s=size/16.f, stroke=std::max(1.f,s*1.25f);
    const auto at=[&](float x,float y){return ImVec2{p.x+x*s,p.y+y*s};};
    const auto line=[&](float x,float y,float a,float b){draw->AddLine(at(x,y),at(a,b),color,stroke);};
    switch(kind){
    case WidgetIcon::Camera:
        draw->AddRect(at(1,4),at(10,12),color,1.5f*s,0,stroke);
        line(10,7,15,4);line(15,4,15,12);line(15,12,10,9);break;
    case WidgetIcon::Light:
        draw->AddCircle(at(8,8),3.5f*s,color,16,stroke);
        for(int i=0;i<8;++i){
            const float a=i*.78539816f,x=std::cos(a),y=std::sin(a);
            line(8+5.5f*x,8+5.5f*y,8+7.5f*x,8+7.5f*y);
        }
        break;
    case WidgetIcon::Sky:
        draw->AddCircle(at(8,8),7*s,color,20,stroke);
        draw->AddEllipse(at(8,8),{3.5f*s,7*s},color,0,20,stroke);
        line(1,8,15,8);break;
    case WidgetIcon::World:
        line(1,13,5,3);line(5,3,11,13);line(8,9,11,6);line(11,6,15,13);line(1,13,15,13);break;
    default:Cube(draw,at(2,2),12*s,color);break;
    }
}

inline void EntityHeading(const WidgetSnapshot& heading, bool editableName, float tagHeight) {
    const auto kind=heading.ValueSize?heading.Value:"Entity";
    const float s=Scale();const auto p=ImGui::GetCursorScreenPos();
    const float width=ImGui::GetContentRegionAvail().x,height=(60.f+tagHeight)*s;
    Band(height,36,22);ImGui::Dummy({width,height});auto* draw=ImGui::GetWindowDrawList();
    const ImVec2 icon{p.x+9*s,p.y+7*s};
    draw->AddRectFilled(icon,{icon.x+39*s,icon.y+39*s},IM_COL32(54,44,46,255),3*s);
    draw->AddRect(icon,{icon.x+39*s,icon.y+39*s},IM_COL32(94,77,79,255),3*s);
    ObjectIcon(draw,std::string_view(kind)=="World"?WidgetIcon::World:heading.Icon,
        {icon.x+8.5f*s,icon.y+8.5f*s},22*s,IM_COL32(197,133,140,255));
    const float x=p.x+56*s,right=p.x+width-9*s;
    const bool showBadge=width>245*s;
    const float end=showBadge?right-96*s:right;
    if(!editableName){
        draw->AddRectFilled({x,p.y+7*s},{end,p.y+30*s},ImGui::GetColorU32(Gray(28)),3*s);
        draw->AddRect({x,p.y+7*s},{end,p.y+30*s},ImGui::GetColorU32(Gray(61)),3*s);
        ImGui::PushFont(nullptr,12*s);
        Ellipsis(draw,{x+6*s,p.y+12*s},{end-3*s,p.y+30*s},heading.Content,Gray(224));
        ImGui::PopFont();
    }
    if(showBadge){
        draw->AddRectFilled({right-90*s,p.y+7*s},{right,p.y+30*s},ImGui::GetColorU32(Gray(27)),3*s);
        draw->AddRect({right-90*s,p.y+7*s},{right,p.y+30*s},ImGui::GetColorU32(Gray(61)),3*s);
        ImGui::PushFont(nullptr,11*s);
        Ellipsis(draw,{right-82*s,p.y+13*s},{right-4*s,p.y+30*s},kind,Gray(207));
        ImGui::PopFont();
    }
    if(heading.HelpSize) {
        ImGui::PushFont(nullptr,10*s);
        const float chipEnd=std::min(right,x+ImGui::CalcTextSize(heading.Help).x+14*s);
        draw->AddRectFilled({x,p.y+34*s},{chipEnd,p.y+52*s},IM_COL32(45,57,50,255),3*s);
        draw->AddRect({x,p.y+34*s},{chipEnd,p.y+52*s},IM_COL32(67,85,72,255),3*s);
        Ellipsis(draw,{x+7*s,p.y+38*s},{chipEnd-3*s,p.y+52*s},heading.Help,{.69f,.8f,.72f,1});
        ImGui::PopFont();
    }
}

inline bool Section(const char* label, bool nested = false,
                    WidgetIcon icon = WidgetIcon::Cube, const char* badge = "") {
    const float s = Scale();
    ImGui::PushFont(nullptr, (nested ? 10.f : 11.f)*s);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2{0.f, (nested ? 6.f : 7.f)*s});
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 0.f);
    const int surface = nested ? 43 : tone::Raised;
    ImGui::PushStyleColor(ImGuiCol_Header, Gray(surface));
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, Gray(tone::Hover));
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, Gray(tone::Hover));
    // Framed headers already span the remaining width. SpanFullWidth would
    // extend nested groups back into the section gutter and erase the indent.
    const bool open = ImGui::CollapsingHeader("##component");
    ImGui::PopStyleColor(3); ImGui::PopStyleVar(2);
    const ImVec2 low = ImGui::GetItemRectMin(), high = ImGui::GetItemRectMax();
    auto* draw = ImGui::GetWindowDrawList();
    const auto background = Gray(ImGui::IsItemHovered() ? tone::Hover : surface);
    draw->AddRectFilled(low, high, ImGui::GetColorU32(background));
    const float arrowX = low.x + (nested ? 0.f : 8.f)*s, arrowY = (low.y + high.y)*.5f;
    const auto arrowColor = ImGui::GetColorU32(Gray(199));
    if (open) draw->AddTriangleFilled({arrowX,arrowY-4.f*s},{arrowX+12.f*s,arrowY-4.f*s},{arrowX+6.f*s,arrowY+4.f*s},arrowColor);
    else draw->AddTriangleFilled({arrowX+2.f*s,arrowY-6.f*s},{arrowX+2.f*s,arrowY+6.f*s},{arrowX+10.f*s,arrowY},arrowColor);
    const ImVec2 iconPos{low.x+26.f*s, low.y+(high.y-low.y-13.f*s)*.5f};
    if (!nested) {
        if (icon == WidgetIcon::Move) Icon(draw,Glyph::Move,iconPos,13.f*s,ImGui::GetColorU32(Gray(176)));
        else if (icon == WidgetIcon::Link) {draw->AddCircle({iconPos.x+4*s,iconPos.y+5*s},4*s,ImGui::GetColorU32(Gray(176)));draw->AddCircle({iconPos.x+9*s,iconPos.y+9*s},4*s,ImGui::GetColorU32(Gray(176)));}
        else Cube(draw,iconPos,13.f*s,ImGui::GetColorU32(Gray(176)));
    }
    const float badgeWidth = badge && *badge ? ImGui::CalcTextSize(badge).x+10.f*s : 0.f;
    float labelX=low.x+(nested?16.f:45.f)*s;
    if(nested && icon==WidgetIcon::Material){draw->AddCircleFilled({labelX+4*s,arrowY},3*s,ImGui::GetColorU32(ImVec4{.71f,.53f,.40f,1}));labelX+=12*s;}
    Ellipsis(draw, {labelX, low.y+(high.y-low.y-ImGui::GetFontSize())*.5f}, {high.x-8.f*s-badgeWidth, high.y}, label, Gray(210));
    if(badgeWidth) {
        const ImVec2 p{high.x-badgeWidth-6*s,arrowY-7*s},q{high.x-6*s,arrowY+7*s};
        draw->AddRectFilled(p,q,ImGui::GetColorU32(Gray(47)),2*s);
        draw->AddText({p.x+5*s,p.y+(14*s-ImGui::GetFontSize())*.5f},ImGui::GetColorU32(Gray(146)),badge);
    }
    ImGui::RenderNavCursor(ImRect(low, high), ImGui::GetItemID());
    ImGui::PopFont();
    return open;
}

// Copied read-only values use the same control geometry as editable fields.
// This function never publishes input or mutates the owner's material data.
inline void ReadonlyValue(const WidgetSnapshot& widget) {
    const float s=Scale();
    if(widget.Visual==WidgetVisual::LinearRgbBar || widget.Visual==WidgetVisual::LinearRgbaBar){
        float channels[4]{0,0,0,1};std::sscanf(widget.Value,"%f , %f , %f , %f",channels,channels+1,channels+2,channels+3);
        const float peak=std::max({1.f,channels[0],channels[1],channels[2]});
        const auto srgb=[peak](float v){v=std::clamp(v/peak,0.f,1.f);return v<=.0031308f?12.92f*v:1.055f*std::pow(v,1.f/2.4f)-.055f;};
        const auto p=ImGui::GetCursorScreenPos();const float width=std::max(1.f,ImGui::GetContentRegionAvail().x);
        const auto key=ImGui::GetID("##color-expanded");auto* storage=ImGui::GetStateStorage();bool expanded=storage->GetBool(key,false);
        if(ImGui::InvisibleButton("##color-bar",{width,22*s})){expanded=!expanded;storage->SetBool(key,expanded);}
        auto* draw=ImGui::GetWindowDrawList();
        draw->AddRectFilled({p.x,p.y+2*s},{p.x+width,p.y+21*s},ImGui::GetColorU32(ImVec4{srgb(channels[0]),srgb(channels[1]),srgb(channels[2]),1}),2*s);
        draw->AddRect({p.x,p.y+2*s},{p.x+width,p.y+21*s},ImGui::GetColorU32(Gray(100)),2*s);
        ImGui::PushFont(nullptr,9*s);const char* caption=peak>1?"HDR":widget.Visual==WidgetVisual::LinearRgbaBar?"RGBA":"RGB";
        const auto size=ImGui::CalcTextSize(caption);const ImVec2 at{p.x+(width-size.x)*.5f,p.y+5*s};
        draw->AddText({at.x+s,at.y+s},IM_COL32(0,0,0,220),caption);draw->AddText(at,IM_COL32(240,240,240,255),caption);ImGui::PopFont();
        if(ImGui::IsItemHovered())ImGui::SetTooltip("线性值：%s\n单击展开通道 · 只读",widget.Value);
        if(expanded){auto values=widget;values.Visual=widget.Visual==WidgetVisual::LinearRgbBar?WidgetVisual::LinearRgb:WidgetVisual::LinearRgba;ReadonlyValue(values);}
        return;
    }
    if(widget.Visual==WidgetVisual::Default || widget.Visual==WidgetVisual::Note) {
        ImGui::AlignTextToFramePadding();ImGui::PushStyleColor(ImGuiCol_Text,Gray(172));
        ImGui::TextWrapped("%s",widget.Value);ImGui::PopStyleColor();return;
    }
    const auto origin=ImGui::GetCursorScreenPos();
    const float width=std::max(1.f,ImGui::GetContentRegionAvail().x),height=23*s;
    ImGui::Dummy({width,height});auto* draw=ImGui::GetWindowDrawList();
    const auto box=[&](float x,float w,const char* value,const char* axis=""){
        const ImVec2 p{x,origin.y+2*s},q{x+w,origin.y+22*s};
        draw->AddRectFilled(p,q,ImGui::GetColorU32(Gray(23)),3*s);
        draw->AddRect(p,q,ImGui::GetColorU32(Gray(56)),3*s);
        float textX=p.x+5*s;
        if(*axis){ImGui::PushFont(nullptr,9*s);draw->AddText({textX,p.y+5*s},ImGui::GetColorU32(Gray(150)),axis);ImGui::PopFont();textX+=12*s;}
        Ellipsis(draw,{textX,p.y+4*s},{q.x-3*s,q.y},value,Gray(190));
    };
    ImGui::PushFont(nullptr,10*s);
    if(widget.Row.HasRange){
        float value=0;std::sscanf(widget.Value,"%f",&value);
        const float numberWidth=std::min(52*s,width*.45f),trackWidth=std::max(1.f,width-numberWidth-9*s);
        const float t=std::clamp((value-widget.Row.Minimum)/(widget.Row.Maximum-widget.Row.Minimum),0.f,1.f);
        const ImVec2 a{origin.x,origin.y+12*s},b{origin.x+trackWidth,origin.y+12*s};
        draw->AddLine(a,b,ImGui::GetColorU32(Gray(70)),3*s);
        draw->AddLine(a,{a.x+trackWidth*t,a.y},ImGui::GetColorU32(ImVec4{.60f,.31f,.36f,1}),3*s);
        draw->AddCircleFilled({a.x+trackWidth*t,a.y},3*s,ImGui::GetColorU32(Gray(160)));
        box(origin.x+width-numberWidth,numberWidth,widget.Value);
    } else if(widget.Visual==WidgetVisual::Boolean){
        const ImVec2 p{origin.x,origin.y+5*s},q{origin.x+13*s,origin.y+18*s};
        draw->AddRectFilled(p,q,ImGui::GetColorU32(Gray(23)),2*s);draw->AddRect(p,q,ImGui::GetColorU32(Gray(70)),2*s);
        if(std::string_view(widget.Value)=="1"){draw->AddLine({p.x+3*s,p.y+6*s},{p.x+6*s,p.y+9*s},ImGui::GetColorU32(Gray(185)));draw->AddLine({p.x+6*s,p.y+9*s},{p.x+11*s,p.y+3*s},ImGui::GetColorU32(Gray(185)));}
        draw->AddText({origin.x+19*s,origin.y+6*s},ImGui::GetColorU32(Gray(190)),"启用");
    } else if(widget.Visual==WidgetVisual::Select){
        box(origin.x,width,widget.Value);
        draw->AddTriangleFilled({origin.x+width-12*s,origin.y+10*s},{origin.x+width-6*s,origin.y+10*s},{origin.x+width-9*s,origin.y+14*s},ImGui::GetColorU32(Gray(125)));
    } else {
        const bool color=widget.Visual==WidgetVisual::LinearRgb || widget.Visual==WidgetVisual::LinearRgba;
        unsigned count=widget.Visual==WidgetVisual::Float2?2:widget.Visual==WidgetVisual::Float3 || widget.Visual==WidgetVisual::LinearRgb?3:widget.Visual==WidgetVisual::Float4 || widget.Visual==WidgetVisual::LinearRgba?4:1;
        float values[4]{};std::sscanf(widget.Value,"%f , %f , %f , %f",values,values+1,values+2,values+3);
        float x=origin.x;
        if(color){
            const auto srgb=[](float v){v=std::clamp(v,0.f,1.f);return v<=.0031308f?12.92f*v:1.055f*std::pow(v,1.f/2.4f)-.055f;};
            draw->AddRectFilled({x,origin.y+1*s},{x+24*s,origin.y+22*s},ImGui::GetColorU32(ImVec4{srgb(values[0]),srgb(values[1]),srgb(values[2]),1}),2*s);
            draw->AddRect({x,origin.y+1*s},{x+24*s,origin.y+22*s},ImGui::GetColorU32(Gray(102)),2*s);x+=28*s;
        }
        const float w=std::max(1.f,(origin.x+width-x-3*s*(count-1))/count);
        const char* axes=color?"RGBA":"XYZW";
        for(unsigned i=0;i<count;++i){char value[32],axis[2]{axes[i],0};std::snprintf(value,sizeof(value),"%.6g",values[i]);box(x,w,value,count>1?axis:"");x+=w+3*s;}
    }
    ImGui::PopFont();
    if(ImGui::IsItemHovered())ImGui::SetTooltip("共享材质 · 只读");
}

inline void AxisLabel(int axis, float width) {
    const float s = Scale();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float height = ImGui::GetFrameHeight();
    const float chip = std::min(13.f*s, width*.3f);
    ImGui::Dummy({chip, height});
    auto* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(p, {p.x+chip, p.y+height}, ImGui::GetColorU32(Gray(25)));
    const ImVec4 colors[]{{238.f/255.f,115.f/255.f,128.f/255.f,1.f},
        {139.f/255.f,197.f/255.f,128.f/255.f,1.f}, {124.f/255.f,182.f/255.f,241.f/255.f,1.f}};
    const char* letters[]{"X", "Y", "Z"};
    ImGui::PushFont(nullptr,9.f*s);
    draw->AddText({p.x+4.f*s,p.y+(height-ImGui::GetFontSize())*.5f},
        ImGui::GetColorU32(colors[axis]), letters[axis]);
    ImGui::PopFont();
    ImGui::SameLine(0.f, 0.f);
    ImGui::SetNextItemWidth(std::max(1.f, width-chip));
}

inline void AxisBorder(float width) {
    const float s = Scale();
    const auto low = ImGui::GetItemRectMin(), high = ImGui::GetItemRectMax();
    ImGui::GetWindowDrawList()->AddRect({high.x-width, low.y}, high,
        ImGui::GetColorU32(ImGui::IsItemActive() ? ImGuiCol_CheckMark : ImGuiCol_Border), 3.f*s);
}

} // namespace tye::editor::panel
