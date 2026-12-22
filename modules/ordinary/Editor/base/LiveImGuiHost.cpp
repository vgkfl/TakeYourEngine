#include "LiveImGuiHost.hpp"
#include "ImageFit.hpp"
#include "EditorProjectPreview.hpp"
#include "EditorTheme.hpp"
#include "EditorPanelStyle.hpp"
#include "NativeWidgetTestProbe.hpp"

#include <imgui.h>
#include <imgui_internal.h>
#include <imgui_impl_sdlgpu3.h>

#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <optional>
#include <string_view>
#include <unordered_map>

namespace tye::editor {
namespace {

// Parent size, selected rect, anchor range, then optional sibling rectangles.
// Only copied logical coordinates cross the module boundary.
std::string RectPreview(const char* value,float scale,bool enabled) {
    float w,h,x,y,width,height,ax,ay,bx,by;
    int used=0;
    if(std::sscanf(value,"%f %f %f %f %f %f %f %f %f %f%n",
            &w,&h,&x,&y,&width,&height,&ax,&ay,&bx,&by,&used)!=10 ||
            !(w>0 && h>0) || !std::isfinite(w+h+x+y+width+height+ax+ay+bx+by))return {};
    const float available=std::max(1.f,ImGui::GetContentRegionAvail().x);
    const float k=std::min(available/w,180.f*scale/h);
    if(!std::isfinite(k) || k<=0)return {};
    const ImVec2 cursor=ImGui::GetCursorScreenPos();
    const ImVec2 lo{cursor.x+(available-w*k)*.5f,cursor.y};
    const ImVec2 hi{lo.x+w*k,lo.y+h*k};
    auto* draw=ImGui::GetWindowDrawList();
    draw->AddRectFilled(lo,hi,IM_COL32(25,26,29,255));
    draw->PushClipRect(lo,hi,true);
    const char* extra=value+used;
    float sx,sy,sw,sh;
    while(std::sscanf(extra,"%f %f %f %f%n",&sx,&sy,&sw,&sh,&used)==4 && std::isfinite(sx+sy+sw+sh)) {
        draw->AddRect({lo.x+sx*k,lo.y+sy*k},{lo.x+(sx+sw)*k,lo.y+(sy+sh)*k},IM_COL32(110,115,125,160));
        extra+=used;
    }
    const ImVec2 start{lo.x+x*k,lo.y+y*k};
    const ImVec2 extent{std::max(6.f*scale,width*k),std::max(6.f*scale,height*k)};
    ImGui::BeginDisabled(!enabled);
    ImGui::SetCursorScreenPos(start);
    ImGui::InvisibleButton("##rect",extent);
    const bool active=ImGui::IsItemActive(),released=ImGui::IsItemDeactivated();
    if(active || ImGui::IsItemHovered())ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
    ImGui::EndDisabled();
    const ImVec2 shift=active || released?ImGui::GetMouseDragDelta():ImVec2{};
    const ImVec2 from{start.x+shift.x,start.y+shift.y},to{from.x+extent.x,from.y+extent.y};
    draw->AddRectFilled(from,to,IM_COL32(233,79,69,65));
    draw->AddRect(from,to,IM_COL32(247,99,87,255),0,0,1.5f*scale);
    if(ax>=0)for(auto a:{ax,bx})for(auto b:{ay,by})
        draw->AddCircleFilled({lo.x+a*w*k,lo.y+b*h*k},4*scale,IM_COL32(255,210,148,255));
    draw->PopClipRect();
    draw->AddRect(lo,hi,IM_COL32(88,88,95,255));
    ImGui::SetCursorScreenPos(cursor);
    ImGui::Dummy({available,h*k});
    if(enabled && released && ImGui::IsMouseReleased(ImGuiMouseButton_Left) && (shift.x || shift.y))
        return std::to_string(shift.x/k)+" "+std::to_string(shift.y/k);
    return {};
}

float DrawWorldTabLabel(ImDrawList* draw, const ImRect* bounds,
                        const char* name, const char* nameEnd) {
    constexpr auto* subtitle = defaults::WorldLayout::Subtitle;
    const float scale = panel::Scale();
    const float subtitleWidth = ImGui::CalcTextSize(subtitle).x;
    const float nameWidth = ImGui::CalcTextSize(name, nameEnd).x;
    const float preferred = std::max(180.f * scale,
        36.f * scale + std::min(nameWidth, 150.f * scale) + subtitleWidth);
    if (!draw || !bounds || bounds->GetWidth() < 16.f * scale) return preferred;

    const float y = bounds->Min.y;
    const float radius = 6.f * scale;
    const ImVec2 globe{bounds->Min.x + 12.f * scale, y + ImGui::GetFontSize() * .5f};
    const auto gold = ImGui::GetColorU32(ImVec4{232.f / 255.f, 184.f / 255.f, 93.f / 255.f, 1.f});
    draw->PushClipRect(bounds->Min, bounds->Max, true);
    draw->AddCircle(globe, radius, gold, 16, scale);
    draw->AddEllipse(globe, {radius * .5f, radius}, gold, 0.f, 16, scale);
    draw->AddLine({globe.x - radius, globe.y}, {globe.x + radius, globe.y}, gold, scale);

    const ImVec2 namePosition{bounds->Min.x + 25.f * scale, y};
    float nameRight = bounds->Max.x;
    if (nameRight - namePosition.x >= subtitleWidth + 40.f * scale) {
        const float subtitleX = nameRight - subtitleWidth - 4.f * scale;
        draw->AddText({subtitleX, y}, ImGui::GetColorU32(panel::Gray(146)), subtitle);
        nameRight = subtitleX - 12.f * scale;
    }
    if (nameRight > namePosition.x)
        ImGui::RenderTextEllipsis(draw, namePosition, {nameRight, bounds->Max.y},
            nameRight, name, nameEnd, nullptr);
    draw->PopClipRect();
    return preferred;
}

ImGuiKey MapKey(std::uint32_t scancode) noexcept {
    if (scancode >= SDL_SCANCODE_A && scancode <= SDL_SCANCODE_Z)
        return static_cast<ImGuiKey>(ImGuiKey_A + scancode - SDL_SCANCODE_A);
    switch (scancode) {
    case SDL_SCANCODE_TAB: return ImGuiKey_Tab;
    case SDL_SCANCODE_LEFT: return ImGuiKey_LeftArrow;
    case SDL_SCANCODE_RIGHT: return ImGuiKey_RightArrow;
    case SDL_SCANCODE_UP: return ImGuiKey_UpArrow;
    case SDL_SCANCODE_DOWN: return ImGuiKey_DownArrow;
    case SDL_SCANCODE_PAGEUP: return ImGuiKey_PageUp;
    case SDL_SCANCODE_PAGEDOWN: return ImGuiKey_PageDown;
    case SDL_SCANCODE_HOME: return ImGuiKey_Home;
    case SDL_SCANCODE_END: return ImGuiKey_End;
    case SDL_SCANCODE_INSERT: return ImGuiKey_Insert;
    case SDL_SCANCODE_DELETE: return ImGuiKey_Delete;
    case SDL_SCANCODE_BACKSPACE: return ImGuiKey_Backspace;
    case SDL_SCANCODE_SPACE: return ImGuiKey_Space;
    case SDL_SCANCODE_RETURN: return ImGuiKey_Enter;
    case SDL_SCANCODE_ESCAPE: return ImGuiKey_Escape;
    case SDL_SCANCODE_0: return ImGuiKey_0;
    case SDL_SCANCODE_1: return ImGuiKey_1;
    case SDL_SCANCODE_2: return ImGuiKey_2;
    case SDL_SCANCODE_3: return ImGuiKey_3;
    case SDL_SCANCODE_4: return ImGuiKey_4;
    case SDL_SCANCODE_5: return ImGuiKey_5;
    case SDL_SCANCODE_6: return ImGuiKey_6;
    case SDL_SCANCODE_7: return ImGuiKey_7;
    case SDL_SCANCODE_8: return ImGuiKey_8;
    case SDL_SCANCODE_9: return ImGuiKey_9;
    case SDL_SCANCODE_LCTRL: return ImGuiKey_LeftCtrl;
    case SDL_SCANCODE_RCTRL: return ImGuiKey_RightCtrl;
    case SDL_SCANCODE_LSHIFT: return ImGuiKey_LeftShift;
    case SDL_SCANCODE_RSHIFT: return ImGuiKey_RightShift;
    case SDL_SCANCODE_LALT: return ImGuiKey_LeftAlt;
    case SDL_SCANCODE_RALT: return ImGuiKey_RightAlt;
    case SDL_SCANCODE_LGUI: return ImGuiKey_LeftSuper;
    case SDL_SCANCODE_RGUI: return ImGuiKey_RightSuper;
    default: return ImGuiKey_None;
    }
}

int MouseButton(std::uint32_t button) noexcept {
    switch (button) {
    case SDL_BUTTON_LEFT: return 0;
    case SDL_BUTTON_RIGHT: return 1;
    case SDL_BUTTON_MIDDLE: return 2;
    default: return -1;
    }
}

constexpr ImGuiWindowFlags DockHostFlags = ImGuiWindowFlags_NoMove |
    ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse |
    ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoTitleBar |
    ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus |
    ImGuiWindowFlags_NoBackground;

// Infernux v0.4.0 InxGUI.cpp default dock tree, with TYE's approved
// simultaneously visible World/Game views replacing its central tab stack.
void WorkspaceWindowTitle(const WindowSnapshot& window,
                          char (&title)[MaxTextBytes + 48],
                          const char* worldTitle = nullptr) {
    if (worldTitle && window.Content == WindowContentKind::Viewport && window.ViewIdentity == 2) {
        std::snprintf(title, sizeof(title), "%s", worldTitle);
        return;
    }
    if (window.Content == WindowContentKind::Viewport) {
        std::snprintf(title, sizeof(title), "%s###tye_%s_view", window.Title,
            window.ViewIdentity == 1 ? "game" : "world");
        return;
    }
    const char* caption = defaults::WorldLayout::Caption(window);
    std::snprintf(title, sizeof(title), "%s###tye_workspace_%llu",
        caption, static_cast<unsigned long long>(window.Id));
}

void DocumentPanelTitle(const WindowSnapshot& window, WorldHandle world,
                        char (&title)[MaxTextBytes + 48], bool inputFocused = false) {
    if (window.Content == WindowContentKind::Viewport) {
        std::snprintf(title, sizeof(title), "%s%s###pane_%u_%u_%llu",
            window.ViewIdentity == 1 ? defaults::GameWindow::Caption : defaults::SceneWindow::Caption,
            inputFocused ? " · 输入焦点" : "", world.Index, world.Generation,
            static_cast<unsigned long long>(window.Id));
        return;
    }
    const char* caption = defaults::WorldLayout::Caption(window);
    std::snprintf(title, sizeof(title), "%s###pane_%u_%u_%llu", caption,
        world.Index, world.Generation, static_cast<unsigned long long>(window.Id));
}

void DrawProjectFileDetails(const SelectedProjectFile& file, std::uint64_t window,
                            std::uint64_t frame) {
    ImGui::TextUnformatted(file.Name.c_str());
    TraceUiItemForTest(window, 0, ("File details:" + file.Path).c_str());
    ImGui::Separator();
    if (ImGui::BeginTable("##project_file_details", 2,
            ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch, .4f);
        const auto property = [](const char* name, const char* value) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::TextUnformatted(name);
            ImGui::TableSetColumnIndex(1);
            ImGui::TextWrapped("%s", value);
        };
        property("Type", "File");
        property("Project path", file.Path.c_str());
        property("Folder", file.Directory.empty() ? "Project" : file.Directory.c_str());
        ImGui::EndTable();
    }
    if (const auto* path = std::getenv("TYE_TEST_STAGE2_EDITOR_PROJECT_SELECTION_TRACE"))
        if (auto* trace = std::fopen(path, "a")) {
            std::fprintf(trace, "inspector %llu %s\n",
                static_cast<unsigned long long>(frame), file.Path.c_str());
            std::fclose(trace);
        }
}

void TraceViewportFrame(std::uint64_t frame, WorldHandle world,
                        bool worldVisible, bool gameVisible,
                        bool worldLayout, bool gameLayout) {
    if (const auto* path = std::getenv("TYE_TEST_STAGE2_EDITOR_UI_TRACE"))
        if (auto* trace = std::fopen(path, "a")) {
            std::fprintf(trace, "frame %llu %u %u %u %u %u %u\n",
                static_cast<unsigned long long>(frame), world.Index,
                world.Generation, worldVisible, gameVisible,
                worldLayout, gameLayout);
            std::fclose(trace);
        }
}

void AddEditorFonts(ImFontAtlas& atlas, float scale) {
    atlas.AddFontFromFileTTF("/System/Library/Fonts/Helvetica.ttc",
                             12.f * scale);
    ImFontConfig chinese{};
    chinese.MergeMode = true;
    chinese.PixelSnapH = true;
    atlas.AddFontFromFileTTF("/System/Library/Fonts/Hiragino Sans GB.ttc",
                             12.f * scale, &chinese,
                             atlas.GetGlyphRangesChineseFull());
}

void DockPanelInDefaultLayout(const char* title, ImGuiID dock) {
    if (auto* window = ImGui::FindWindowByName(title))
        ImGui::SetWindowCollapsed(window, false, ImGuiCond_Always);
    if (auto* saved = ImGui::FindWindowSettingsByID(ImHashStr(title))) {
        saved->Collapsed = false;
        saved->ViewportId = 0;
    }
    ImGui::DockBuilderDockWindow(title, dock);
}

void BuildDefaultDockLayout(ImGuiID dockspace, ImVec2 size,
                            std::span<const WindowSnapshot> windows,
                            const char* worldTitle, bool showGame) {
    ImGui::DockBuilderRemoveNode(dockspace);
    ImGui::DockBuilderAddNode(dockspace, ImGuiDockNodeFlags_DockSpace);
    ImGui::DockBuilderSetNodeSize(dockspace, size);
    const bool hasView = std::any_of(windows.begin(), windows.end(),
        [](const WindowSnapshot& window) {
            return window.Content == WindowContentKind::Viewport;
        });
    if (!windows.empty() && !hasView) {
        ImGuiID main = dockspace, details = 0, files = 0;
        ImGui::DockBuilderSplitNode(main, ImGuiDir_Right, .27f,
                                    &details, &main);
        ImGui::DockBuilderSplitNode(main, ImGuiDir_Down, .28f,
                                    &files, &main);
        for (const auto& entry : defaults::BottomBar::Entries)
            DockPanelInDefaultLayout(entry.DockTitle, files);
        for (const auto& window : windows) {
            if (window.Presentation == WindowPresentation::Native) continue;
            char title[MaxTextBytes + 48]{};
            WorkspaceWindowTitle(window, title);
            const ImGuiID target = window.Dock == WindowDockHint::Right
                ? details : window.Dock == WindowDockHint::Bottom ||
                    window.Dock == WindowDockHint::Default ? files : main;
            DockPanelInDefaultLayout(title, target);
        }
        ImGui::DockBuilderFinish(dockspace);
        return;
    }
    ImGuiID main = dockspace, inspector = 0, project = 0, side = 0;
    ImGuiID hierarchy = 0, center = 0, game = 0;
    // One large World viewport and a 410px column match the reference workbench.
    ImGui::DockBuilderSplitNode(main, ImGuiDir_Right, std::clamp(410.f * panel::Scale() / size.x, .28f, .45f), &side, &main);
    ImGui::DockBuilderSplitNode(side, ImGuiDir_Up,
        std::clamp(245.f*panel::Scale()/size.y,.2f,.5f), &hierarchy, &inspector);
    ImGui::DockBuilderSplitNode(main, ImGuiDir_Down, .23f, &project, &center);
    if (showGame) {
        ImGuiID scene = 0;
        ImGui::DockBuilderSplitNode(center, ImGuiDir_Down, .42f, &game, &scene);
        center = scene;
    } else {
        game = center;
    }
    if (windows.empty())
        DockPanelInDefaultLayout("Hierarchy###tye_hierarchy", hierarchy);
    if (windows.empty())
        DockPanelInDefaultLayout("Inspector###tye_inspector", inspector);
    for (const auto& entry : defaults::BottomBar::Entries)
        DockPanelInDefaultLayout(entry.DockTitle, project);
    bool hasWorldView = false;
    bool hasGameView = false;
    for (const auto& window : windows) {
        if (window.Presentation == WindowPresentation::Native) continue;
        char title[MaxTextBytes + 48]{};
        WorkspaceWindowTitle(window, title, worldTitle);
        const ImGuiID target = [&] {
            if (window.Content == WindowContentKind::Viewport) {
                if (window.ViewIdentity == 1) hasGameView = true;
                if (window.ViewIdentity == 2) hasWorldView = true;
                return window.ViewIdentity == 1 ? game : center;
            }
            if (window.Layout == WindowLayout::Hierarchy) return hierarchy;
            if (window.Layout == WindowLayout::Inspector) return inspector;
            switch (window.Dock) {
            case WindowDockHint::Left: return hierarchy;
            case WindowDockHint::Right: return inspector;
            case WindowDockHint::Center: return center;
            case WindowDockHint::Bottom:
            case WindowDockHint::Default: return project;
            }
            return project;
        }();
        DockPanelInDefaultLayout(title, target);
    }
    if (!hasWorldView)
        DockPanelInDefaultLayout(worldTitle, center);
    if (!hasGameView)
        DockPanelInDefaultLayout("Game###tye_game_view", game);
    if (auto* node=ImGui::DockBuilderGetNode(center))
        node->LocalFlags |= ImGuiDockNodeFlags_AutoHideTabBar;
    ImGui::DockBuilderFinish(dockspace);
}

ImGuiID SavedDockId(const char* title, const char* id) {
    if (const auto* window = ImGui::FindWindowByName(title))
        if (window->DockId) return window->DockId;
    if (const auto* settings = ImGui::FindWindowSettingsByID(ImHashStr(id)))
        return settings->DockId;
    return 0;
}

ImGuiID DockIdForHint(WindowDockHint hint) {
    switch (hint) {
    case WindowDockHint::Left:
        return SavedDockId("Hierarchy###tye_hierarchy", "tye_hierarchy");
    case WindowDockHint::Right:
        return SavedDockId("Inspector###tye_inspector", "tye_inspector");
    case WindowDockHint::Center:
        return SavedDockId("World###tye_world_view", "tye_world_view");
    case WindowDockHint::Bottom:
    case WindowDockHint::Default:
        return SavedDockId(defaults::ProjectWindow::Spec.DockTitle, "tye_project");
    }
    return 0;
}

bool NeedsWorkspaceDockPlacement(const char* title, ImGuiID dockspace) {
    ImGuiID dock = 0;
    const auto* window = ImGui::FindWindowByName(title);
    const auto* settings = ImGui::FindWindowSettingsByID(ImHashStr(title));
    if (!window && !settings) return true;
    if (window)
        dock = window->DockId;
    if (!dock)
        if (settings) dock = settings->DockId;
    const auto* node = dock ? ImGui::DockBuilderGetNode(dock) : nullptr;
    if (!dock) return false;
    if (!node) return true;
    const auto* root = node;
    while (root->ParentNode) root = root->ParentNode;
    return root->ID != dockspace &&
        (node->Size.x < 160.f || node->Size.y < 120.f);
}

void KeepFloatingPanelInWindow() {
    if (ImGui::IsWindowDocked()) return;
    const auto pos = ImGui::GetWindowPos();
    const auto size = ImGui::GetWindowSize();
    auto* main = ImGui::GetMainViewport();
    const ImVec2 bounded{
        std::clamp(pos.x, main->Pos.x,
            std::max(main->Pos.x, main->Pos.x + main->Size.x -
                std::min(size.x, 80.f))),
        std::clamp(pos.y, main->Pos.y,
            std::max(main->Pos.y, main->Pos.y + main->Size.y -
                std::min(size.y, 40.f)))};
    if (bounded.x != pos.x || bounded.y != pos.y)
        ImGui::SetWindowPos(bounded);
}

enum class PanelEdge : std::uint8_t { Left, Right, Top, Bottom };

std::vector<PanelAutoHideGroup>& AutoHideSettings(ImGuiSettingsHandler* handler) {
    return *static_cast<std::vector<PanelAutoHideGroup>*>(handler->UserData);
}

int HexDigit(char value) {
    if (value >= '0' && value <= '9') return value - '0';
    if (value >= 'a' && value <= 'f') return value - 'a' + 10;
    if (value >= 'A' && value <= 'F') return value - 'A' + 10;
    return -1;
}

std::string EncodeWindowName(std::string_view name) {
    constexpr char digits[] = "0123456789ABCDEF";
    std::string encoded;
    encoded.reserve(name.size() * 2);
    for (const unsigned char byte : name) {
        encoded.push_back(digits[byte >> 4]);
        encoded.push_back(digits[byte & 15]);
    }
    return encoded;
}

std::string DecodeWindowName(std::string_view encoded) {
    if (encoded.empty() || encoded.size() > 1024 || encoded.size() % 2)
        return {};
    std::string name;
    name.reserve(encoded.size() / 2);
    for (std::size_t i = 0; i < encoded.size(); i += 2) {
        const int high = HexDigit(encoded[i]);
        const int low = HexDigit(encoded[i + 1]);
        if (high < 0 || low < 0) return {};
        name.push_back(static_cast<char>((high << 4) | low));
    }
    return name;
}

void ClearAutoHideSettings(ImGuiContext*, ImGuiSettingsHandler* handler) {
    AutoHideSettings(handler).clear();
}

void* OpenAutoHideSettings(ImGuiContext*, ImGuiSettingsHandler* handler,
                           const char* name) {
    if (!name || std::strlen(name) != 8) return nullptr;
    char* end = nullptr;
    const auto id = std::strtoul(name, &end, 16);
    if (!id || id > std::numeric_limits<std::uint32_t>::max() || *end)
        return nullptr;
    auto& groups = AutoHideSettings(handler);
    groups.emplace_back();
    groups.back().Id = static_cast<std::uint32_t>(id);
    return &groups.back();
}

void ReadAutoHideSettings(ImGuiContext*, ImGuiSettingsHandler*, void* entry,
                          const char* line) {
    auto& group = *static_cast<PanelAutoHideGroup*>(entry);
    unsigned edge = 0;
    unsigned root = 0;
    unsigned member = 0;
    unsigned viewport = 0;
    if (std::sscanf(line, "Edge=%u", &edge) == 1 && edge <= 3)
        group.Edge = static_cast<std::uint8_t>(edge);
    else if (std::sscanf(line, "Viewport=%x", &viewport) == 1)
        group.ViewportId = viewport;
    else if (std::sscanf(line, "Metrics=%f,%f,%f,%f,%f,%u",
                 &group.TabX, &group.TabY, &group.Thickness,
                 &group.SplitRatio, &group.RestoreCoverage, &root) == 6)
        group.RestoreAtRoot = root != 0;
    else if (std::sscanf(line, "Member=%x", &member) == 1 && member) {
        group.MemberKeys.push_back(member);
        // Hidden overlays do not save window settings, so discard the old
        // dock reference before ImGui rebuilds its dock nodes from this file.
        if (auto* settings = ImGui::FindWindowSettingsByID(member)) {
            settings->DockId = 0;
            settings->DockOrder = -1;
        }
    } else if (std::strncmp(line, "Sibling=", 8) == 0) {
        auto name = DecodeWindowName(line + 8);
        if (!name.empty()) group.RestoreSiblingWindows.push_back(std::move(name));
    }
}

void ApplyAutoHideSettings(ImGuiContext*, ImGuiSettingsHandler* handler) {
    auto& groups = AutoHideSettings(handler);
    std::erase_if(groups, [](const PanelAutoHideGroup& group) {
        return group.Edge > 3 || group.MemberKeys.empty() ||
            (group.ViewportId && group.ViewportId !=
                ImGui::GetMainViewport()->ID) ||
            !std::isfinite(group.TabX) || !std::isfinite(group.TabY) ||
            !std::isfinite(group.Thickness) ||
            !std::isfinite(group.SplitRatio) ||
            !std::isfinite(group.RestoreCoverage);
    });
    for (auto& group : groups) {
        if (!group.ViewportId)
            group.ViewportId = ImGui::GetMainViewport()->ID;
        group.OverlayDockId = ImHashStr("TYE/AutoHideDock", 0, group.Id);
        group.Expanded = false;
        group.RequestFocus = false;
        group.SplitRatio = std::clamp(group.SplitRatio, .10f, .80f);
        group.RestoreCoverage = std::clamp(group.RestoreCoverage, 0.f, 1.f);
    }
}

void WriteAutoHideSettings(ImGuiContext*, ImGuiSettingsHandler* handler,
                           ImGuiTextBuffer* output) {
    for (const auto& group : AutoHideSettings(handler)) {
        if (!group.Id || group.MemberKeys.empty()) continue;
        output->appendf("[TYEAutoHide][%08X]\nEdge=%u\nViewport=%08X\n"
                        "Metrics=%.9g,%.9g,%.9g,%.9g,%.9g,%u\n",
            group.Id, group.Edge, group.ViewportId,
            group.TabX, group.TabY, group.Thickness,
            group.SplitRatio, group.RestoreCoverage, group.RestoreAtRoot ? 1u : 0u);
        for (const auto key : group.MemberKeys)
            output->appendf("Member=%08X\n", key);
        for (const auto& name : group.RestoreSiblingWindows)
            output->appendf("Sibling=%s\n", EncodeWindowName(name).c_str());
        output->append("\n");
    }
}

bool InvalidSavedPanelDock(const char* title, ImGuiID dockspace) {
    const auto* saved = ImGui::FindWindowSettingsByID(ImHashStr(title));
    if (!saved) return false;
    const auto* node = saved->DockId ? ImGui::DockBuilderGetNode(saved->DockId) : nullptr;
    if (saved->DockId && (!node || !node->IsLeafNode())) return true;
    while (node && node->ParentNode) node = node->ParentNode;
    if (node && node->ID == dockspace) return false;
    // Narrow detached tools can be intentional. Recover collapsed or
    // title-bar-sized windows without resetting usable floating layouts.
    if (saved->Collapsed) return true;
    if (!saved->ViewportId || saved->ViewportId == ImGui::GetMainViewport()->ID)
        return false;
    if (saved->Size.x < 120.f * panel::Scale() || saved->Size.y < 96.f * panel::Scale())
        return true;
    const auto& monitors = ImGui::GetPlatformIO().Monitors;
    if (monitors.empty()) return false;
    const ImVec2 topLeft{float(saved->ViewportPos.x) + saved->Pos.x,
                        float(saved->ViewportPos.y) + saved->Pos.y};
    const ImRect titleBar(topLeft, {topLeft.x + saved->Size.x,
                                   topLeft.y + ImGui::GetFrameHeight()});
    return std::none_of(monitors.begin(), monitors.end(), [&](const auto& monitor) {
        return titleBar.Overlaps(ImRect(monitor.WorkPos,
            {monitor.WorkPos.x + monitor.WorkSize.x, monitor.WorkPos.y + monitor.WorkSize.y}));
    });
}

bool IsBottomBarKey(ImGuiID key) {
    const auto& entries = defaults::BottomBar::Entries;
    return std::any_of(entries.begin(), entries.end(),
        [key](const auto& entry) { return ImHashStr(entry.DockTitle) == key; });
}

bool IsContentDrawer(const PanelAutoHideGroup& group) {
    return group.Edge == static_cast<std::uint8_t>(PanelEdge::Bottom) &&
        group.ViewportId == ImGui::GetMainViewport()->ID &&
        std::any_of(group.MemberKeys.begin(), group.MemberKeys.end(), IsBottomBarKey);
}

void EnsureMainContentDrawer(std::vector<PanelChromeState>& states,
                             std::vector<PanelAutoHideGroup>& groups, float scale) {
    const auto& entries = defaults::BottomBar::Entries;
    const auto complete = [&](const PanelAutoHideGroup& group) {
        return IsContentDrawer(group) && std::all_of(entries.begin(), entries.end(), [&](const auto& entry) {
            return std::find(group.MemberKeys.begin(), group.MemberKeys.end(), ImHashStr(entry.DockTitle))
                != group.MemberKeys.end();
        });
    };
    if (std::any_of(groups.begin(), groups.end(), complete)) return;
    for (auto& group : groups) {
        std::erase_if(group.MemberKeys, IsBottomBarKey);
        if (group.MemberKeys.empty() && ImGui::DockBuilderGetNode(group.OverlayDockId))
            ImGui::DockBuilderRemoveNode(group.OverlayDockId);
    }
    std::erase_if(groups, [](const auto& group) { return group.MemberKeys.empty(); });
    std::erase_if(states, [&](const auto& state) { return IsBottomBarKey(state.Key); });
    PanelAutoHideGroup group{};
    group.Id = ImHashStr("TYE/MainContentDrawer");
    while (std::any_of(groups.begin(), groups.end(), [&](const auto& existing) { return existing.Id == group.Id; }))
        group.Id = ImHashData(&group.Id, sizeof(group.Id));
    group.ViewportId = ImGui::GetMainViewport()->ID;
    group.Edge = static_cast<std::uint8_t>(PanelEdge::Bottom);
    group.OverlayDockId = ImHashStr("TYE/AutoHideDock", 0, group.Id);
    group.Thickness = defaults::BottomBar::Height * scale;
    group.SplitRatio = defaults::BottomBar::RestoreFraction;
    group.RestoreAtRoot = true;
    for (const auto& entry : entries) group.MemberKeys.push_back(ImHashStr(entry.DockTitle));
    groups.push_back(std::move(group));
    ImGui::MarkIniSettingsDirty();
}

void ExpandAutoHideGroup(std::vector<PanelChromeState>& states,
                         std::vector<PanelAutoHideGroup>& groups,
                         ImGuiID selected) {
    const auto owner = std::find_if(groups.begin(), groups.end(),
        [selected](const PanelAutoHideGroup& group) {
            return group.Id == selected;
        });
    if (owner == groups.end()) return;
    const auto viewportId = owner->ViewportId;
    for (auto& group : groups) {
        if (group.ViewportId != viewportId) continue;
        group.Expanded = group.Id == selected;
        group.RequestFocus = group.Expanded;
        group.MouseExitTime = 0;
        for (auto& state : states)
            if (state.GroupId == group.Id) {
                state.Expanded = group.Expanded;
                if (group.Expanded) state.OverlayPendingDock = true;
            }
    }
}

void FocusAutoHideTab(std::vector<PanelAutoHideGroup>& groups,
                      std::span<const PanelChromeState> states) {
    const int frame = ImGui::GetFrameCount();
    const bool tabClicked = ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
        !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
    for (auto& group : groups) {
        if (!group.Expanded) continue;
        if (tabClicked) {
            for (const auto& state : states) {
                if (state.GroupId != group.Id) continue;
                auto* window = ImGui::FindWindowByName(
                    state.WindowName.c_str());
                if (window && window->LastFrameActive == frame &&
                    window->DockNode && window->DockNode->TabBar &&
                    window->DC.DockTabItemRect.Contains(ImGui::GetIO().MousePos)) {
                    group.PendingFocusKey = state.Key;
                    break;
                }
            }
        }
        if (!group.PendingFocusKey) continue;
        const auto found = std::find_if(states.begin(), states.end(),
            [&group](const PanelChromeState& state) {
                return state.GroupId == group.Id &&
                    state.Key == group.PendingFocusKey;
            });
        if (found == states.end()) {
            group.PendingFocusKey = 0;
            continue;
        }
        auto* window = ImGui::FindWindowByName(found->WindowName.c_str());
        if (!window || window->LastFrameActive != frame || !window->DockNode)
            continue;
        auto* tabBar = window->DockNode->TabBar;
        if (tabBar) {
            const auto tab = std::find_if(tabBar->Tabs.begin(),
                tabBar->Tabs.end(), [window](const ImGuiTabItem& item) {
                    return item.Window == window;
                });
            if (tab == tabBar->Tabs.end()) continue;
            ImGui::TabBarQueueFocus(tabBar, &*tab);
        }
        ImGui::SetWindowFocus(found->WindowName.c_str());
        group.PendingFocusKey = 0;
    }
}

PanelChromeState& ChromeFor(std::vector<PanelChromeState>& states,
                           std::span<const PanelAutoHideGroup> groups,
                           const char* title, WindowDockHint hint,
                           std::uint64_t windowId, std::uint64_t frame) {
    const auto key = ImHashStr(title);
    auto found = std::find_if(states.begin(), states.end(),
        [key](const PanelChromeState& state) { return state.Key == key; });
    if (found == states.end()) {
        states.emplace_back();
        found = std::prev(states.end());
        found->Key = key;
        found->Title.assign(title, std::strstr(title, "###")
            ? static_cast<std::size_t>(std::strstr(title, "###") - title)
            : std::strlen(title));
        found->WindowName = title;
    }
    if (!found->AutoHide)
        for (const auto& group : groups)
            if (std::find(group.MemberKeys.begin(), group.MemberKeys.end(), key)
                    != group.MemberKeys.end()) {
                found->AutoHide = true;
                found->Expanded = group.Expanded;
                found->GroupId = group.Id;
                found->OverlayDockId = group.OverlayDockId;
                found->Edge = group.Edge;
                found->OverlayPendingDock = group.Expanded;
                break;
            }
    found->DockHint = hint;
    found->WindowId = windowId;
    found->SeenFrame = frame;
    return *found;
}

void ObservePanel(PanelChromeState& state, ImVec2 hostMin,
                  ImVec2 hostMax) {
    const auto* viewport = ImGui::GetWindowViewport();
    if (viewport && viewport != ImGui::GetMainViewport()) {
        hostMin = viewport->WorkPos;
        hostMax = {viewport->WorkPos.x + viewport->WorkSize.x,
                   viewport->WorkPos.y + viewport->WorkSize.y};
    }
    const auto pos = ImGui::GetWindowPos();
    const auto size = ImGui::GetWindowSize();
    state.Width = size.x;
    state.Height = size.y;
    const ImVec2 center{pos.x + size.x * .5f, pos.y + size.y * .5f};
    if (const auto dock = ImGui::GetWindowDockID()) state.DockId = dock;
    const std::array<float, 4> distances{
        std::abs(center.x - hostMin.x),
        std::abs(hostMax.x - center.x),
        std::abs(center.y - hostMin.y),
        std::abs(hostMax.y - center.y)};
    state.Edge = static_cast<std::uint8_t>(std::distance(distances.begin(),
        std::min_element(distances.begin(), distances.end())));
}

struct AutoHideBounds final {
    ImGuiViewport* Viewport;
    ImVec2 Min;
    ImVec2 Max;
};

AutoHideBounds BoundsForGroup(const PanelAutoHideGroup& group,
                              ImVec2 mainMin, ImVec2 mainMax) {
    auto* viewport = group.ViewportId
        ? ImGui::FindViewportByID(group.ViewportId) : nullptr;
    if (!viewport) viewport = ImGui::GetMainViewport();
    if (viewport == ImGui::GetMainViewport())
        return {viewport, mainMin, mainMax};
    return {viewport, viewport->WorkPos,
        {viewport->WorkPos.x + viewport->WorkSize.x,
         viewport->WorkPos.y + viewport->WorkSize.y}};
}

void CollapseAutoHideForExternalPanelDrag(
    std::span<PanelChromeState> states,
    std::span<PanelAutoHideGroup> groups,
    ImVec2 mainMin, ImVec2 mainMax) {
    auto& context = *ImGui::GetCurrentContext();
    auto* moving = context.MovingWindow;
    if (!moving || !ImGui::IsMouseDown(ImGuiMouseButton_Left) ||
        !ImGui::IsMouseDragging(ImGuiMouseButton_Left)) return;
    const auto source = std::find_if(states.begin(), states.end(),
        [moving](const PanelChromeState& state) {
            return state.WindowName == moving->Name;
        });
    if (source == states.end()) return;
    const auto mouse = ImGui::GetIO().MousePos;
    for (auto& group : groups) {
        if (!group.Expanded || group.Id == source->GroupId) continue;
        const auto bounds = BoundsForGroup(group, mainMin, mainMax);
        if (!ImRect(bounds.Min, bounds.Max).Contains(mouse)) continue;
        source->DockDragThroughAutoHide = true;
        group.Expanded = false;
        group.RequestFocus = false;
        group.MouseExitTime = 0;
        for (auto& state : states)
            if (state.GroupId == group.Id) state.Expanded = false;
    }
}

struct PanelBegin final { bool Began = false; bool Active = false; bool Overlay = false; };

bool IsMainDockNode(ImGuiID id, ImGuiID dockspace) {
    auto* node = ImGui::DockBuilderGetNode(id);
    while (node && node->ParentNode) node = node->ParentNode;
    return node && node->ID == dockspace;
}

ImGuiID WorkspaceDockId(const WindowSnapshot& target,
                               std::span<const WindowSnapshot> windows,
                               ImGuiID dockspace) {
    // A World may publish its panels after the workbench is already open.
    // Hierarchy and Inspector share a side hint but occupy distinct rows.
    const auto hint = target.Layout == WindowLayout::Hierarchy
        ? WindowDockHint::Left : target.Dock;
    const auto legacy = DockIdForHint(hint);
    if (IsMainDockNode(legacy, dockspace)) return legacy;
    if (target.Layout == WindowLayout::Hierarchy || target.Layout == WindowLayout::Inspector)
        for (const auto& window : windows) {
            if (window.Layout != target.Layout ||
                window.Presentation == WindowPresentation::Native) continue;
            char title[MaxTextBytes + 48]{};
            WorkspaceWindowTitle(window,title);
            const auto dock=SavedDockId(title,title);
            if (IsMainDockNode(dock,dockspace)) return dock;
        }
    for (const auto& window : windows) {
        if (window.Content != WindowContentKind::Widgets ||
            window.Presentation == WindowPresentation::Native ||
            window.Dock != hint) continue;
        char title[MaxTextBytes + 48]{};
        WorkspaceWindowTitle(window, title);
        const auto dock = SavedDockId(title, title);
        if (IsMainDockNode(dock, dockspace)) return dock;
    }
    const auto* center = ImGui::DockBuilderGetCentralNode(dockspace);
    return center ? center->ID : 0;
}

ImGuiDockNode* MainDockLeafAt(ImGuiDockNode* node, ImVec2 point) {
    if (!node || !ImRect(node->Pos,
            {node->Pos.x + node->Size.x,
             node->Pos.y + node->Size.y}).Contains(point)) return nullptr;
    for (auto* child : node->ChildNodes)
        if (auto* leaf = MainDockLeafAt(child, point)) return leaf;
    return node->IsLeafNode() ? node : nullptr;
}

bool IsWithinDockNode(ImGuiDockNode* node, ImGuiID ancestor) {
    for (; node; node = node->ParentNode)
        if (node->ID == ancestor) return true;
    return false;
}

void CollectDockWindows(ImGuiDockNode* node,
                        std::vector<std::string>& names) {
    if (!node) return;
    for (auto* window : node->Windows)
        names.emplace_back(window->Name);
    for (auto* child : node->ChildNodes)
        CollectDockWindows(child, names);
}

void CollectHiddenSiblingWindows(const std::vector<PanelAutoHideGroup>& groups,
                                 const std::vector<PanelChromeState>& states,
                                 std::vector<std::string>& names) {
    // Include hidden descendants whose surviving sibling anchors are here.
    bool added = false;
    do {
        added = false;
        for (const auto& hidden : groups) {
            if (hidden.RestoreSiblingWindows.empty() ||
                !std::all_of(hidden.RestoreSiblingWindows.begin(),
                    hidden.RestoreSiblingWindows.end(),
                    [&names](const std::string& name) {
                        return std::find(names.begin(), names.end(), name) !=
                            names.end();
                    })) continue;
            for (const auto& state : states) {
                if (state.GroupId != hidden.Id ||
                    std::find(names.begin(), names.end(), state.WindowName) !=
                        names.end()) continue;
                names.push_back(state.WindowName);
                added = true;
            }
        }
    } while (added);
}

ImGuiDockNode* CommonDockAncestor(ImGuiDockNode* first,
                                  ImGuiDockNode* second) {
    for (auto* candidate = first; candidate;
         candidate = candidate->ParentNode)
        for (auto* node = second; node; node = node->ParentNode)
            if (candidate == node) return candidate;
    return nullptr;
}

ImGuiID RestoreParentForGroup(const PanelAutoHideGroup& group,
                              ImGuiID dockspace) {
    if (group.RestoreAtRoot) return dockspace;
    auto* root = ImGui::DockBuilderGetNode(dockspace);
    ImGuiDockNode* parent = nullptr;
    for (const auto& name : group.RestoreSiblingWindows) {
        auto* window = ImGui::FindWindowByName(name.c_str());
        if (!window || !window->DockNode ||
            !IsMainDockNode(window->DockNode->ID, dockspace))
            continue;
        parent = parent ? CommonDockAncestor(parent, window->DockNode)
                        : window->DockNode;
    }
    if (root && parent) {
        const bool vertical = group.Edge <=
            static_cast<std::uint8_t>(PanelEdge::Right);
        const float rootSpan = vertical ? root->Size.y : root->Size.x;
        const float requiredSpan = rootSpan * group.RestoreCoverage;
        while (parent->ParentNode &&
               (vertical ? parent->Size.y : parent->Size.x) + 2.f <
                   requiredSpan)
            parent = parent->ParentNode;
    }
    return parent ? parent->ID : dockspace;
}

void PreserveDistantDockBranches(ImGuiDockNode* node, ImGuiAxis axis,
                                 bool towardEnd) {
    if (!node || node->IsLeafNode()) return;
    if (node->SplitAxis == axis) {
        auto* distant = node->ChildNodes[towardEnd ? 0 : 1];
        if (distant) distant->WantLockSizeOnce = true;
        PreserveDistantDockBranches(node->ChildNodes[towardEnd ? 1 : 0],
            axis, towardEnd);
        return;
    }
    for (auto* child : node->ChildNodes)
        PreserveDistantDockBranches(child, axis, towardEnd);
}

void ProcessAutoHideGroups(std::vector<PanelChromeState>& states,
                           std::vector<PanelAutoHideGroup>& groups,
                           ImGuiID dockspace) {
    for (auto& group : groups) {
        const bool restoring = std::any_of(states.begin(), states.end(),
            [&group](const PanelChromeState& state) {
                return state.GroupId == group.Id && state.PendingRestore;
            });
        if (!restoring) continue;
        if (group.ViewportId && group.ViewportId !=
                ImGui::GetMainViewport()->ID) {
            for (auto& state : states) {
                if (state.GroupId != group.Id) continue;
                if (auto* window = ImGui::FindWindowByName(
                        state.WindowName.c_str()); window && window->DockNode)
                    ImGui::DockContextProcessUndockWindow(
                        ImGui::GetCurrentContext(), window);
                state.AutoHide = state.Expanded = state.PendingRestore = false;
                state.RestoreDock = false;
                state.RequestFocus = true;
                state.RestoreViewportId = group.ViewportId;
                state.DockId = state.GroupId = state.OverlayDockId = 0;
            }
            ImGui::DockBuilderRemoveNode(group.OverlayDockId);
            group.Id = 0;
            ImGui::MarkIniSettingsDirty();
            continue;
        }
        const ImGuiID parent = RestoreParentForGroup(group, dockspace);
        ImGuiDir direction = ImGuiDir_Left;
        switch (static_cast<PanelEdge>(group.Edge)) {
        case PanelEdge::Left: direction = ImGuiDir_Left; break;
        case PanelEdge::Right: direction = ImGuiDir_Right; break;
        case PanelEdge::Top: direction = ImGuiDir_Up; break;
        case PanelEdge::Bottom: direction = ImGuiDir_Down; break;
        }
        if (auto* localParent = ImGui::DockBuilderGetNode(parent))
            PreserveDistantDockBranches(localParent,
                direction == ImGuiDir_Left || direction == ImGuiDir_Right
                    ? ImGuiAxis_X : ImGuiAxis_Y,
                direction == ImGuiDir_Right || direction == ImGuiDir_Down);
        const ImGuiID dock = ImGui::DockBuilderSplitNode(parent, direction,
            group.SplitRatio, nullptr, nullptr);
        if (!dock) continue;
        for (auto& state : states) {
            if (state.GroupId != group.Id) continue;
            if (auto* window = ImGui::FindWindowByName(
                    state.WindowName.c_str()))
                if (window->DockNode)
                    ImGui::DockContextProcessUndockWindow(
                        ImGui::GetCurrentContext(), window);
        }
        ImGui::DockBuilderRemoveNode(group.OverlayDockId);
        for (auto& state : states) {
            if (state.GroupId != group.Id) continue;
            ImGui::DockBuilderDockWindow(state.WindowName.c_str(), dock);
            state.AutoHide = false;
            state.Expanded = false;
            state.PendingRestore = false;
            state.RestoreDock = true;
            state.GroupId = 0;
            state.OverlayDockId = 0;
            state.DockId = dock;
        }
        if (group.PendingFocusKey)
            if (auto* restored = ImGui::DockBuilderGetNode(dock))
                restored->SelectedTabId = group.PendingFocusKey;
        group.Id = 0;
        ImGui::MarkIniSettingsDirty();
    }
    groups.erase(std::remove_if(groups.begin(), groups.end(),
        [](const PanelAutoHideGroup& group) { return group.Id == 0; }),
        groups.end());

    for (auto& trigger : states) {
        if (!trigger.PendingUndock) continue;
        trigger.PendingUndock = false;
        auto* selected = ImGui::FindWindowByName(trigger.WindowName.c_str());
        if (!selected) continue;
        auto* node = selected->DockNode;
        std::vector<ImGuiWindow*> windows;
        if (node)
            windows.assign(node->Windows.Data,
                           node->Windows.Data + node->Windows.Size);
        else windows.push_back(selected);
        std::vector<PanelChromeState*> members;
        for (auto* window : windows) {
            const auto found = std::find_if(states.begin(), states.end(),
                [window](const PanelChromeState& state) {
                    return state.WindowName == window->Name;
                });
            if (found == states.end() || found->AutoHide ||
                found->WindowName.find("tye_world_view") != std::string::npos ||
                found->WindowName.find("tye_game_view") != std::string::npos) {
                members.clear();
                break;
            }
            members.push_back(&*found);
        }
        if (members.empty()) continue;
        PanelAutoHideGroup group{};
        group.Id = trigger.Key;
        group.Edge = trigger.Edge;
        group.ViewportId = selected->Viewport->ID;
        auto* parent = node && node->ParentNode ? node->ParentNode
                                        : ImGui::DockBuilderGetNode(dockspace);
        if (node && node->ParentNode &&
            selected->Viewport == ImGui::GetMainViewport()) {
            const auto* branch = node->ParentNode;
            const bool towardEnd = branch->ChildNodes[0] != node;
            PreserveDistantDockBranches(
                branch->ChildNodes[towardEnd ? 0 : 1],
                static_cast<ImGuiAxis>(branch->SplitAxis), towardEnd);
        }
        if (parent && node &&
            selected->Viewport == ImGui::GetMainViewport()) {
            auto* sibling = parent->ChildNodes[0] == node
                ? parent->ChildNodes[1] : parent->ChildNodes[0];
            CollectDockWindows(sibling, group.RestoreSiblingWindows);
            CollectHiddenSiblingWindows(groups, states,
                group.RestoreSiblingWindows);
        }
        group.OverlayDockId = ImHashStr("TYE/AutoHideDock", 0, group.Id);
        group.X = node ? node->Pos.x : selected->Pos.x;
        group.Y = node ? node->Pos.y : selected->Pos.y;
        group.Width = node ? node->Size.x : selected->Size.x;
        group.Height = node ? node->Size.y : selected->Size.y;
        group.TabX = group.X;
        group.TabY = group.Y;
        group.Thickness = group.Edge <=
            static_cast<std::uint8_t>(PanelEdge::Right)
            ? group.Width : group.Height;
        if (selected->Viewport == ImGui::GetMainViewport())
        if (const auto* root = ImGui::DockBuilderGetNode(dockspace)) {
            const bool vertical = group.Edge <=
                static_cast<std::uint8_t>(PanelEdge::Right);
            const float rootSpan = vertical ? root->Size.y : root->Size.x;
            const float groupSpan = vertical ? group.Height : group.Width;
            group.RestoreCoverage = groupSpan / std::max(rootSpan, 1.f);
            constexpr float tolerance = 2.f;
            const bool fullHeight = std::abs(group.Y - root->Pos.y) <= tolerance &&
                std::abs(group.Height - root->Size.y) <= tolerance;
            const bool fullWidth = std::abs(group.X - root->Pos.x) <= tolerance &&
                std::abs(group.Width - root->Size.x) <= tolerance;
            switch (static_cast<PanelEdge>(group.Edge)) {
            case PanelEdge::Left:
                group.RestoreAtRoot = fullHeight &&
                    std::abs(group.X - root->Pos.x) <= tolerance;
                break;
            case PanelEdge::Right:
                group.RestoreAtRoot = fullHeight &&
                    std::abs(group.X + group.Width - root->Pos.x -
                             root->Size.x) <= tolerance;
                break;
            case PanelEdge::Top:
                group.RestoreAtRoot = fullWidth &&
                    std::abs(group.Y - root->Pos.y) <= tolerance;
                break;
            case PanelEdge::Bottom:
                group.RestoreAtRoot = fullWidth &&
                    std::abs(group.Y + group.Height - root->Pos.y -
                             root->Size.y) <= tolerance;
                break;
            }
        }
        if (node && node->ParentNode) {
            const bool horizontal = group.Edge <=
                static_cast<std::uint8_t>(PanelEdge::Right);
            const float span = horizontal ? node->ParentNode->Size.x
                                          : node->ParentNode->Size.y;
            const float size = horizontal ? group.Width : group.Height;
            group.SplitRatio = std::clamp(size / std::max(span, 1.f),
                                          .10f, .80f);
        }
        for (auto* member : members) {
            group.MemberKeys.push_back(member->Key);
            member->GroupId = group.Id;
            member->OverlayDockId = group.OverlayDockId;
            member->AutoHide = true;
            member->Expanded = true;
            member->Edge = group.Edge;
        }
        groups.push_back(group);
        ImGui::MarkIniSettingsDirty();
        for (auto* window : windows)
            if (window->DockNode)
                ImGui::DockContextProcessUndockWindow(
                    ImGui::GetCurrentContext(), window);
        ExpandAutoHideGroup(states, groups, group.Id);
    }
}

// The host owns each shared edge. A tab, its toolbar and its contents form
// one surface, so individual panels never draw a second outline.
void DrawDockDivider(ImVec2 low, ImVec2 high) {
    ImGui::GetWindowDrawList()->AddRectFilled(low, high, ImGui::GetColorU32(tone::Gray(tone::DockDivider)));
}

void ReserveDockTopEdge() {
    const auto p = ImGui::GetCursorScreenPos();
    const float bottom = p.y + ImGui::GetStyle().DockingSeparatorSize;
    DrawDockDivider(p, {p.x + ImGui::GetContentRegionAvail().x, bottom});
    ImGui::SetCursorScreenPos({p.x, bottom});
}

void DrawAutoHideOverlays(std::vector<PanelAutoHideGroup>& groups,
                          ImVec2 hostMin, ImVec2 hostMax) {
    for (auto& group : groups) {
        const auto bounds = BoundsForGroup(group, hostMin, hostMax);
        if (bounds.Viewport != ImGui::GetMainViewport()) {
            char hostTitle[80]{};
            std::snprintf(hostTitle, sizeof(hostTitle),
                "##tye_autohide_native_host_%08x", group.Id);
            ImGui::SetNextWindowPos(bounds.Viewport->Pos, ImGuiCond_Always);
            ImGui::SetNextWindowSize(bounds.Viewport->Size, ImGuiCond_Always);
            ImGui::SetNextWindowViewport(bounds.Viewport->ID);
            ImGui::Begin(hostTitle, nullptr,
                ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoDocking |
                ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
                ImGuiWindowFlags_NoSavedSettings |
                ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoInputs |
                ImGuiWindowFlags_NoNav);
            ImGui::End();
        }
        if (!group.Expanded) continue;
        const auto ownerMin = bounds.Min;
        const auto ownerMax = bounds.Max;
        const auto edge = static_cast<PanelEdge>(group.Edge);
        const bool vertical = edge == PanelEdge::Left || edge == PanelEdge::Right;
        const float span = vertical ? ownerMax.x - ownerMin.x
                                    : ownerMax.y - ownerMin.y;
        const float minThickness = std::min(120.f, span);
        group.Thickness = std::clamp(group.Thickness, minThickness,
            std::max(minThickness, span * .90f));
        float width = vertical ? group.Thickness : ownerMax.x - ownerMin.x;
        if (IsContentDrawer(group)) {
            float viewEnd = ownerMin.x;
            for (const char* title : {"World###tye_world_view", "Game###tye_game_view"})
                if (const auto* view = ImGui::FindWindowByName(title); view && view->DockNode)
                    viewEnd = std::max(viewEnd, view->DockNode->Pos.x + view->DockNode->Size.x);
            if (viewEnd > ownerMin.x) width = viewEnd - ownerMin.x;
        }
        const float height = vertical ? ownerMax.y - ownerMin.y : group.Thickness;
        ImVec2 pos = ownerMin;
        switch (edge) {
        case PanelEdge::Left: break;
        case PanelEdge::Right: pos.x = ownerMax.x - width; break;
        case PanelEdge::Top: break;
        case PanelEdge::Bottom: pos.y = ownerMax.y - height; break;
        }
        group.X = pos.x;
        group.Y = pos.y;
        group.Width = width;
        group.Height = height;
        char title[64]{};
        std::snprintf(title, sizeof(title), "##tye_autohide_group_%08x", group.Id);
        ImGui::SetNextWindowPos(pos, ImGuiCond_Always);
        ImGui::SetNextWindowSize({width, height}, ImGuiCond_Always);
        ImGui::SetNextWindowViewport(bounds.Viewport->ID);
        if (group.RequestFocus) ImGui::SetNextWindowFocus();
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
        ImGui::PushStyleColor(ImGuiCol_Border, tone::Gray(tone::DockDivider));
        if (ImGui::Begin(title, nullptr,
                ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoDocking |
                ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
                ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar))
            ImGui::DockSpace(group.OverlayDockId);
        ImGui::End();
        ImGui::PopStyleColor();
        ImGui::PopStyleVar(2);
        group.RequestFocus = false;
    }
}

void DrawAutoHideResizeHandle(std::vector<PanelAutoHideGroup>& groups,
                              ImVec2 hostMin, ImVec2 hostMax) {
    for (auto& group : groups) {
        group.ResizeHovered = false;
        if (!group.Expanded) continue;
        const auto bounds = BoundsForGroup(group, hostMin, hostMax);
        const auto ownerMin = bounds.Min;
        const auto ownerMax = bounds.Max;
        constexpr float grip = 8.f;
        const auto edge = static_cast<PanelEdge>(group.Edge);
        ImVec2 pos{group.X, group.Y};
        ImVec2 size{group.Width, group.Height};
        switch (edge) {
        case PanelEdge::Left:
            pos.x += size.x - grip * .5f;
            size.x = grip;
            break;
        case PanelEdge::Right:
            pos.x -= grip * .5f;
            size.x = grip;
            break;
        case PanelEdge::Top:
            pos.y += size.y - grip * .5f;
            size.y = grip;
            break;
        case PanelEdge::Bottom:
            pos.y -= grip * .5f;
            size.y = grip;
            break;
        }
        char title[64]{};
        std::snprintf(title, sizeof(title), "##tye_autohide_resize_%08x", group.Id);
        ImGui::SetNextWindowPos(pos, ImGuiCond_Always);
        ImGui::SetNextWindowSize(size, ImGuiCond_Always);
        ImGui::SetNextWindowViewport(bounds.Viewport->ID);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
        ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, {1, 1});
        if (ImGui::Begin(title, nullptr,
                ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoDocking |
                ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
                ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground |
                ImGuiWindowFlags_NoNav)) {
            // Only the edge facing the workspace separates two surfaces.
            const float line = ImGui::GetStyle().DockingSeparatorSize;
            const auto origin = ImGui::GetWindowPos();
            const bool vertical = edge == PanelEdge::Left || edge == PanelEdge::Right;
            ImRect divider;
            if (vertical) {
                const float x = origin.x + grip * .5f - (edge == PanelEdge::Right ? line : 0.f);
                divider = ImRect(x, origin.y, x + line, origin.y + size.y);
            } else {
                const float y = origin.y + grip * .5f - (edge == PanelEdge::Bottom ? line : 0.f);
                divider = ImRect(origin.x, y, origin.x + size.x, y + line);
            }
            DrawDockDivider(divider.Min, divider.Max);
            ImGui::InvisibleButton("##grip", size);
            group.ResizeHovered = ImGui::IsItemHovered() || ImGui::IsItemActive();
            if (group.ResizeHovered) {
                ImGui::SetMouseCursor(vertical ? ImGuiMouseCursor_ResizeEW : ImGuiMouseCursor_ResizeNS);
                ImGui::RenderSplitterHighlight(divider, vertical ? ImGuiAxis_X : ImGuiAxis_Y, ImGui::IsItemActive());
            }
            if (ImGui::IsItemActive() &&
                ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.f)) {
                const auto mouse = ImGui::GetIO().MousePos;
                switch (edge) {
                case PanelEdge::Left: group.Thickness = mouse.x - ownerMin.x; break;
                case PanelEdge::Right: group.Thickness = ownerMax.x - mouse.x; break;
                case PanelEdge::Top: group.Thickness = mouse.y - ownerMin.y; break;
                case PanelEdge::Bottom: group.Thickness = ownerMax.y - mouse.y; break;
                }
                ImGui::MarkIniSettingsDirty();
            }
        }
        ImGui::End();
        ImGui::PopStyleVar(2);
        if (auto* window = ImGui::FindWindowByName(title))
            ImGui::BringWindowToDisplayFront(window);
    }
}

void ApplyWorkspaceFocus(const WindowSnapshot& workspace, const char* title,
                         std::uint64_t& appliedSerial) {
    if (!workspace.Focused || workspace.FocusSerial <= appliedSerial) return;
    appliedSerial = workspace.FocusSerial;
    auto* panel = ImGui::FindWindowByName(title);
    const auto& context = *ImGui::GetCurrentContext();
    const auto belongsToPanel = [panel](ImGuiWindow* window) {
        return panel && window && ImGui::IsWindowChildOf(window, panel, true, false);
    };
    // A domain acknowledgement of mouse focus must not refocus the parent of
    // an active property editor (or close a popup owned by that editor).
    if (!belongsToPanel(context.NavWindow) &&
        !(context.ActiveId && belongsToPanel(context.ActiveIdWindow)))
        ImGui::SetNextWindowFocus();
}

// Docked panels share the host's edges. ImGui also clips transparent viewports
// for both borders, even though neither border is drawn.
bool BeginWorkbenchWindow(const char* title, bool* open, ImGuiWindowFlags flags) {
    if (!(flags & ImGuiWindowFlags_NoBackground)) {
        const auto* window = ImGui::FindWindowByName(title);
        // DockIsActive is cleared before Begin for single-tab dock nodes.
        if (!window || !window->DockNode || !ImGui::DockNodeGetRootNode(window->DockNode)->IsDockSpace())
            return ImGui::Begin(title, open, flags);
    }
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.f);
    const bool visible = ImGui::Begin(title, open, flags);
    ImGui::PopStyleVar(2);
    return visible;
}

PanelBegin BeginPanel(PanelChromeState& state, const char* title,
                     ImVec2 hostMin, ImVec2 hostMax, ImGuiID dockspace,
                     ImGuiWindowFlags flags = 0,
                     bool keepInsideMain = false,
                     const ImGuiWindowClass* dockClass = nullptr,
                     bool compactTabBar = true) {
    state.NativeCloseRequested = false;
    if (state.AutoHide && !state.Expanded) return {};
    ImGuiWindowClass panelClass = dockClass ? *dockClass : ImGuiWindowClass{};
    panelClass.ViewportFlagsOverrideSet = ImGuiViewportFlags_NoAutoMerge;
    if (compactTabBar)
        panelClass.DockNodeFlagsOverrideSet |= ImGuiDockNodeFlags_CompactTabBar;
    ImGui::SetNextWindowClass(&panelClass);
    const auto begin = [&](ImGuiWindowFlags panelFlags) {
        if (compactTabBar) {
            ImGui::PushStyleColor(ImGuiCol_TabSelectedOverline, tone::Accent);
            ImGui::PushStyleColor(ImGuiCol_TabDimmedSelectedOverline, tone::Accent);
        }
        const bool active = BeginWorkbenchWindow(title, nullptr, panelFlags);
        if (compactTabBar) ImGui::PopStyleColor(2);
        return active;
    };
    const bool overlay = state.AutoHide;
    if (overlay) {
        if (state.OverlayPendingDock)
            ImGui::SetNextWindowDockID(state.OverlayDockId, ImGuiCond_Always);
        if (state.RequestFocus) ImGui::SetNextWindowFocus();
        const bool active = begin(flags | ImGuiWindowFlags_NoSavedSettings);
        state.RequestFocus = false;
        state.OverlayPendingDock = false;
        return {true, active, true};
    }
    if (state.RestoreDock) {
        ImGuiID dock = state.DockId && ImGui::DockBuilderGetNode(state.DockId)
            ? state.DockId : DockIdForHint(state.DockHint);
        if (!dock && ImGui::DockBuilderGetNode(dockspace)) {
            ImGuiDir direction = ImGuiDir_Left;
            switch (static_cast<PanelEdge>(state.Edge)) {
            case PanelEdge::Left: direction = ImGuiDir_Left; break;
            case PanelEdge::Right: direction = ImGuiDir_Right; break;
            case PanelEdge::Top: direction = ImGuiDir_Up; break;
            case PanelEdge::Bottom: direction = ImGuiDir_Down; break;
            }
            const float hostSpan = state.Edge <=
                static_cast<std::uint8_t>(PanelEdge::Right)
                ? hostMax.x - hostMin.x : hostMax.y - hostMin.y;
            const float panelSpan = state.Edge <=
                static_cast<std::uint8_t>(PanelEdge::Right)
                ? state.Width : state.Height;
            const float ratio = std::clamp(panelSpan /
                std::max(hostSpan, 1.f), .15f, .40f);
            dock = ImGui::DockBuilderSplitNode(dockspace, direction, ratio,
                nullptr, nullptr);
            if (dock) ImGui::DockBuilderDockWindow(title, dock);
        }
        if (dock) ImGui::SetNextWindowDockID(dock, ImGuiCond_Always);
        state.RestoreDock = false;
    }
    if (state.RequestFocus) ImGui::SetNextWindowFocus();
    if (keepInsideMain)
        ImGui::SetNextWindowViewport(ImGui::GetMainViewport()->ID);
    else if (state.RestoreViewportId)
        ImGui::SetNextWindowViewport(state.RestoreViewportId);
    const bool active = begin(flags);
    const auto* current = ImGui::GetCurrentWindow();
    state.NativeCloseRequested = !keepInsideMain &&
        current->Viewport != ImGui::GetMainViewport() &&
        current->Viewport->PlatformRequestClose &&
        (!current->DockNode ||
         !(current->DockNode->MergedFlags & ImGuiDockNodeFlags_DockSpace));
    state.RequestFocus = false;
    state.RestoreViewportId = 0;
    if (keepInsideMain) KeepFloatingPanelInWindow();
    if (active) ObservePanel(state, hostMin, hostMax);
    return {true, active, false};
}

void EndPanel(PanelChromeState&, PanelBegin begun) {
    if (!begun.Began) return;
    ImGui::End();
}

std::optional<PanelEdge> DroppedAtEdge(ImVec2 mouse, ImVec2 hostMin,
                                       ImVec2 hostMax) {
    constexpr float edgeWidth = 48.f;
    if (mouse.x < hostMin.x || mouse.x >= hostMax.x ||
        mouse.y < hostMin.y || mouse.y >= hostMax.y) return std::nullopt;
    const std::array distances{mouse.x - hostMin.x,
        hostMax.x - mouse.x, hostMax.y - mouse.y};
    const auto closest = std::min_element(distances.begin(), distances.end());
    if (*closest > edgeWidth) return std::nullopt;
    return *closest == distances[0] ? PanelEdge::Left :
        *closest == distances[1] ? PanelEdge::Right : PanelEdge::Bottom;
}

void ReconcileAutoHideDrag(std::vector<PanelChromeState>& states,
                           std::vector<PanelAutoHideGroup>& groups,
                           ImGuiID dockspace, ImVec2 hostMin, ImVec2 hostMax,
                           std::uint64_t frame) {
    for (auto& state : states) {
        if (!state.AutoHide || !state.Expanded ||
            state.SeenFrame != frame || state.OverlayPendingDock) continue;
        auto* window = ImGui::FindWindowByName(state.WindowName.c_str());
        if (!window || window->LastFrameActive != ImGui::GetFrameCount() ||
            IsWithinDockNode(window->DockNode, state.OverlayDockId)) continue;
        auto group = std::find_if(groups.begin(), groups.end(),
            [&state](const PanelAutoHideGroup& entry) {
                return entry.Id == state.GroupId;
            });
        if (group == groups.end()) continue;
        std::erase(group->MemberKeys, state.Key);
        if (group->PendingFocusKey == state.Key) group->PendingFocusKey = 0;
        if (group->MemberKeys.empty()) group->Expanded = false;
        state.AutoHide = state.Expanded = false;
        state.GroupId = state.OverlayDockId = 0;
        state.AwaitEdgeDrop = true;
        ImGui::MarkIniSettingsDirty();
    }

    if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) return;
    const bool released = ImGui::IsMouseReleased(ImGuiMouseButton_Left);
    for (auto& state : states) {
        if (!state.AwaitEdgeDrop) continue;
        state.AwaitEdgeDrop = false;
        if (!released) continue;
        auto* window = ImGui::FindWindowByName(state.WindowName.c_str());
        if (!window || window->LastFrameActive != ImGui::GetFrameCount())
            continue;
        const auto mouse = ImGui::GetIO().MousePos;
        // A dragged panel can own a temporary viewport; the cursor chooses its destination.
        const bool inMain = ImRect(hostMin, hostMax).Contains(mouse);
        if (!inMain && window->Viewport == ImGui::GetMainViewport())
            continue;
        const auto ownerViewportId = inMain
            ? ImGui::GetMainViewport()->ID : window->Viewport->ID;
        const auto ownerMin = inMain ? hostMin : window->Viewport->WorkPos;
        const auto ownerMax = inMain ? hostMax : ImVec2{
            ownerMin.x + window->Viewport->WorkSize.x,
            ownerMin.y + window->Viewport->WorkSize.y};
        const auto edge = DroppedAtEdge(mouse, ownerMin, ownerMax);
        if (window->DockNode) {
            auto group = std::find_if(groups.begin(), groups.end(),
                [window](const PanelAutoHideGroup& entry) {
                    return IsWithinDockNode(window->DockNode,
                                            entry.OverlayDockId);
                });
            if (group != groups.end()) {
                group->MemberKeys.push_back(state.Key);
                state.GroupId = group->Id;
                state.OverlayDockId = group->OverlayDockId;
                state.Edge = group->Edge;
                state.AutoHide = true;
                state.Expanded = group->Expanded;
                ImGui::MarkIniSettingsDirty();
                continue;
            }
            if (inMain && IsMainDockNode(window->DockNode->ID, dockspace))
                continue;
        }
        if (!edge) continue;
        if (window->DockNode)
            ImGui::DockContextProcessUndockWindow(
                ImGui::GetCurrentContext(), window);
        auto group = groups.end();
        float nearest = std::numeric_limits<float>::max();
        for (auto candidate = groups.begin(); candidate != groups.end();
             ++candidate) {
            if (!candidate->Id || candidate->Edge !=
                    static_cast<std::uint8_t>(*edge) ||
                candidate->ViewportId != ownerViewportId) continue;
            const float distance = std::abs(
                (*edge == PanelEdge::Left || *edge == PanelEdge::Right
                    ? candidate->TabY - ImGui::GetIO().MousePos.y
                    : candidate->TabX - ImGui::GetIO().MousePos.x));
            if (distance < nearest) {
                nearest = distance;
                group = candidate;
            }
        }
        if (group != groups.end()) {
            group->MemberKeys.push_back(state.Key);
            state.GroupId = group->Id;
            state.OverlayDockId = group->OverlayDockId;
            state.Edge = group->Edge;
            state.AutoHide = true;
            state.Expanded = group->Expanded;
            state.OverlayPendingDock = group->Expanded;
            state.RequestFocus = group->Expanded;
            ImGui::MarkIniSettingsDirty();
            continue;
        }
        if (!inMain) {
            PanelAutoHideGroup local{};
            local.Id = state.Key;
            local.ViewportId = ownerViewportId;
            local.Edge = static_cast<std::uint8_t>(*edge);
            local.MemberKeys.push_back(state.Key);
            local.OverlayDockId = ImHashStr("TYE/AutoHideDock", 0, local.Id);
            local.TabX = window->Pos.x;
            local.TabY = window->Pos.y;
            local.Thickness = *edge == PanelEdge::Left ||
                *edge == PanelEdge::Right ? window->Size.x : window->Size.y;
            local.Expanded = false;
            local.RequestFocus = false;
            state.GroupId = local.Id;
            state.OverlayDockId = local.OverlayDockId;
            state.Edge = local.Edge;
            state.AutoHide = true;
            state.Expanded = false;
            groups.push_back(std::move(local));
            ImGui::MarkIniSettingsDirty();
            continue;
        }
        ImGuiID dock = 0;
        for (const auto& other : states) {
            if (other.Key == state.Key || other.AutoHide ||
                other.Edge != static_cast<std::uint8_t>(*edge) ||
                other.WindowName.find("tye_world_view") != std::string::npos ||
                other.WindowName.find("tye_game_view") != std::string::npos)
                continue;
            const auto* candidate = ImGui::FindWindowByName(
                other.WindowName.c_str());
            if (candidate && candidate->DockNode &&
                IsMainDockNode(candidate->DockNode->ID, dockspace)) {
                dock = candidate->DockNode->ID;
                break;
            }
        }
        if (!dock) {
            const ImGuiDir direction = *edge == PanelEdge::Left
                ? ImGuiDir_Left : *edge == PanelEdge::Right
                    ? ImGuiDir_Right : ImGuiDir_Down;
            dock = ImGui::DockBuilderSplitNode(dockspace, direction,
                .25f, nullptr, nullptr);
        }
        if (dock) {
            state.DockId = dock;
            state.RestoreDock = true;
            state.Edge = static_cast<std::uint8_t>(*edge);
            ImGui::MarkIniSettingsDirty();
        }
    }
    for (auto& group : groups)
        if (group.MemberKeys.empty()) {
            ImGui::DockBuilderRemoveNode(group.OverlayDockId);
            group.Id = 0;
        }
    std::erase_if(groups, [](const PanelAutoHideGroup& group) {
        return !group.Id;
    });
}

void ReconcileNativeDockDrag(std::vector<PanelChromeState>& states,
                             ImGuiID dockspace, ImVec2 hostMin,
                             ImVec2 hostMax, std::uint64_t frame) {
    auto& context = *ImGui::GetCurrentContext();
    const auto mouse = ImGui::GetIO().MousePos;
    auto* main = ImGui::GetMainViewport();
    const auto mainTarget = [&](std::uint32_t draggedKey) -> ImGuiID {
        if (context.MouseViewport && context.MouseViewport != main) return 0;
        ImGuiWindow* target = nullptr;
        float smallestArea = std::numeric_limits<float>::max();
        for (const auto& other : states) {
            if (other.Key == draggedKey || other.AutoHide || other.NativeOnly ||
                other.SeenFrame != frame) continue;
            auto* candidate = ImGui::FindWindowByName(
                other.WindowName.c_str());
            if (!candidate || candidate->LastFrameActive !=
                    ImGui::GetFrameCount() || !candidate->DockNode ||
                candidate->Viewport != main ||
                !IsMainDockNode(candidate->DockNode->ID, dockspace) ||
                !ImRect(candidate->Pos,
                    {candidate->Pos.x + candidate->Size.x,
                     candidate->Pos.y + candidate->Size.y}).Contains(mouse))
                continue;
            const float area = candidate->Size.x * candidate->Size.y;
            if (area < smallestArea) {
                smallestArea = area;
                target = candidate;
            }
        }
        if (target) return target->DockNode->ID;
        if (ImRect(hostMin, hostMax).Contains(mouse))
            if (auto* leaf = MainDockLeafAt(
                    ImGui::DockBuilderGetNode(dockspace), mouse))
                return leaf->ID;
        return 0;
    };
    for (auto& state : states) {
        auto* window = ImGui::FindWindowByName(state.WindowName.c_str());
        if (state.AutoHide || state.NativeOnly || state.SeenFrame != frame || !window ||
            window->LastFrameActive != ImGui::GetFrameCount()) {
            state.NativeDockDragActive = state.NativeDockDragMoved = false;
            state.DockDragThroughAutoHide = false;
            continue;
        }
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
            window->Viewport != main) {
            const auto* bar = window->DockNode && window->DockNode->TabBar
                ? &window->DockNode->TabBar->BarRect : nullptr;
            state.NativeDockDragActive = bar
                ? bar->Contains(mouse) : window->TitleBarRect().Contains(mouse);
            state.NativeDockDragMoved = false;
        }
        if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            state.NativeDockDragMoved |= state.NativeDockDragActive &&
                ImGui::IsMouseDragging(ImGuiMouseButton_Left);
            continue;
        }
        const bool throughAutoHide = state.DockDragThroughAutoHide;
        const bool dragged = (state.NativeDockDragActive &&
            state.NativeDockDragMoved) || throughAutoHide;
        state.NativeDockDragActive = state.NativeDockDragMoved = false;
        state.DockDragThroughAutoHide = false;
        if (!dragged || !ImGui::IsMouseReleased(ImGuiMouseButton_Left))
            continue;
        if (window->DockNode &&
            IsMainDockNode(window->DockNode->ID, dockspace)) continue;
        ImGuiID target = mainTarget(state.Key);
        if (!target) continue;
        if (throughAutoHide)
            if (auto* node = ImGui::DockBuilderGetNode(target)) {
                const std::array distances{mouse.x - node->Pos.x,
                    node->Pos.x + node->Size.x - mouse.x,
                    mouse.y - node->Pos.y,
                    node->Pos.y + node->Size.y - mouse.y};
                const auto closest = std::min_element(
                    distances.begin(), distances.end());
                const float threshold = std::min(80.f,
                    std::min(node->Size.x, node->Size.y) * .20f);
                if (*closest >= 0.f && *closest < threshold) {
                    const ImGuiDir edge = closest == distances.begin()
                        ? ImGuiDir_Left : closest == distances.begin() + 1
                            ? ImGuiDir_Right : closest == distances.begin() + 2
                                ? ImGuiDir_Up : ImGuiDir_Down;
                    if (const auto split = ImGui::DockBuilderSplitNode(
                            target, edge, .25f, nullptr, nullptr))
                        target = split;
                }
            }
        if (window->DockNode)
            ImGui::DockContextProcessUndockWindow(&context, window);
        state.DockId = target;
        state.RestoreDock = true;
        state.RequestFocus = true;
        ImGui::MarkIniSettingsDirty();
    }
}

void TraceAutoHideMenuTarget(const PanelChromeState& state, const char* key, ImVec2 center) {
    const auto* path = std::getenv(key);
    if (!path) return;
    const bool nativeProject = std::getenv("TYE_TEST_STAGE2_EDITOR_NATIVE_AUTO_HIDE_STATE");
    const bool restoreProject = std::getenv("TYE_TEST_STAGE2_EDITOR_AUTO_HIDE_RESTORE");
    const bool project = state.WindowName == defaults::ProjectWindow::Spec.DockTitle;
    const bool inspector = state.WindowName == "细节###tye_workspace_2";
    if (!(project && (state.SeenFrame < 10 || nativeProject || restoreProject)) &&
        !(inspector && state.SeenFrame >= 10 && !nativeProject && !restoreProject)) return;
    if (auto* target = std::fopen(path, "w")) {
        std::fprintf(target, "%.1f %.1f\n", center.x, center.y);
        std::fclose(target);
    }
}

void DrawPanelChrome(PanelChromeState& state, const WindowSnapshot* window,
                     std::span<const PanelChromeState> states,
                     ImGuiID& panelMenuRequest,
                     bool allowAutoHide = true, bool builtinClosable = false) {
    state.MenuClosable = (window && window->Closable) || builtinClosable;
    state.MenuCanAutoHide = allowAutoHide;
    state.MenuLockable = window && window->Lockable;
    state.MenuLockEnabled = window && window->LockEnabled;
    state.MenuLocked = window && window->Locked;
    auto* panel = ImGui::GetCurrentWindow();
    if (panel->DockNode && panel->DockNode->IsHiddenTabBar()) return;
    if (panel->DockNode && panel->DockNode->VisibleWindow != panel)
        return;
    ImRect title = panel->DockNode && panel->DockNode->TabBar
        ? panel->DockNode->TabBar->BarRect : panel->TitleBarRect();
    if (panel->DockNode)
        title.Max.x = std::min(title.Max.x,
            panel->DockNode->Pos.x + panel->DockNode->Size.x);
    if (!state.AutoHide)
        for (const auto& otherState : states) {
            if (otherState.Key == state.Key || otherState.AutoHide) continue;
            const auto* other = ImGui::FindWindowByName(
                otherState.WindowName.c_str());
            if (!other || !other->WasActive ||
                other->Viewport != panel->Viewport ||
                other->DockNode == panel->DockNode) continue;
            const ImVec2 pos = other->DockNode
                ? other->DockNode->Pos : other->Pos;
            const ImVec2 size = other->DockNode
                ? other->DockNode->Size : other->Size;
            if (pos.x <= title.Min.x || pos.x >= title.Max.x ||
                pos.y > title.GetCenter().y ||
                pos.y + size.y <= title.GetCenter().y) continue;
            title.Max.x = pos.x;
        }
    if(window && std::getenv("TYE_TEST_EDITOR_WIDGET_TARGETS")){
        const bool floating=!panel->DockNode ||
            ImGui::DockNodeGetRootNode(panel->DockNode)->IsFloatingNode();
        char geometry[128];std::snprintf(geometry,sizeof(geometry),"%s %.2f %.2f %.2f %.2f %llu",
            floating?"floating":"docked",panel->Pos.x,panel->Pos.y,panel->Size.x,panel->Size.y,
            static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(panel->Viewport->PlatformHandle)));
        ImRect drag=title;
        if(panel->DockNode && panel->DockNode->TabBar)
            if(const auto* tab=ImGui::TabBarFindTabByID(panel->DockNode->TabBar,panel->TabId)){
                const auto* bar=panel->DockNode->TabBar;
                drag.Min.x=std::max(bar->ScrollingRectMinX,
                    title.Min.x+tab->Offset-bar->ScrollingAnim);
                drag.Max.x=std::min(bar->ScrollingRectMaxX,
                    title.Min.x+tab->Offset-bar->ScrollingAnim+tab->Width);
            }
        if(!panel->DockNode)drag.Max.x=std::min(drag.Max.x,drag.Min.x+150.f);
        if (drag.Max.x > drag.Min.x)
            TraceUiRectForTest(window->Id,0x7fff0004,drag.Min,drag.Max,"Panel tab",geometry,true);
        TraceUiRectForTest(window->Id,0x7fff0007,title.Min,title.Max,
            "Panel header","",true);
        if (panel->DockNode && panel->DockNode->HasWindowMenuButton && panel->DockNode->TabBar) {
            const auto* bar = panel->DockNode->TabBar;
            const auto& style = ImGui::GetStyle();
            const float buttonSize = ImGui::GetFontSize();
            const bool menuOnRight = (panel->DockNode->MergedFlags &
                (ImGuiDockNodeFlags_CompactTabBar | ImGuiDockNodeFlags_TallTabBar)) ||
                style.WindowMenuButtonPosition == ImGuiDir_Right;
            const float menuX = menuOnRight
                ? bar->BarRect.Max.x + style.ItemInnerSpacing.x
                : bar->BarRect.Min.x - style.ItemInnerSpacing.x - buttonSize;
            const float menuY = title.Min.y + style.FramePadding.y;
            TraceUiRectForTest(window->Id, 0x7fff0008, {menuX, menuY},
                {menuX + buttonSize, menuY + buttonSize}, "Panel actions", "", true);
        }
        if(floating)TraceUiRectForTest(window->Id,0x7fff0005,
            {panel->Pos.x+panel->Size.x-8.f,panel->Pos.y+panel->Size.y-8.f},
            {panel->Pos.x+panel->Size.x-2.f,panel->Pos.y+panel->Size.y-2.f},"Resize panel",geometry,true);
    }
    if (!window && panel->DockNode && panel->DockNode->HasWindowMenuButton && panel->DockNode->TabBar &&
        std::getenv("TYE_TEST_EDITOR_WIDGET_TARGETS")) {
        const auto& style = ImGui::GetStyle();
        const float x = panel->DockNode->TabBar->BarRect.Max.x + style.ItemInnerSpacing.x;
        const float y = title.Min.y + style.FramePadding.y;
        const float size = ImGui::GetFontSize();
        TraceUiRectForTest(0, state.Key, {x,y}, {x+size,y+size}, "Panel actions", state.Title.c_str(), true);
    }
    if (state.MenuCanAutoHide && panel->DockNode &&
        panel->DockNode->HasWindowMenuButton && panel->DockNode->TabBar) {
        const auto& bar = *panel->DockNode->TabBar;
        const float x = bar.BarRect.Max.x + ImGui::GetStyle().ItemInnerSpacing.x +
            ImGui::GetFontSize() * .5f;
        TraceAutoHideMenuTarget(state, "TYE_TEST_STAGE2_EDITOR_AUTO_HIDE_PIN_TARGET",
            {x, bar.BarRect.GetCenter().y});
    }
    if (window && std::getenv("TYE_TEST_EDITOR_DOCK_TABS") &&
            panel->DockNode && panel->DockNode->TabBar) {
        const auto* bar = panel->DockNode->TabBar;
        char scroll[96];
        std::snprintf(scroll, sizeof(scroll), "%.2f %.2f %u",
            bar->ScrollingTarget, bar->ScrollingAnim, bar->ScrollButtonEnabled ? 1u : 0u);
        TraceUiRectForTest(window->Id, 0x7fff0006,
            {bar->ScrollingRectMinX, title.Min.y},
            {bar->ScrollingRectMaxX, title.Max.y}, "Dock tab scroll", scroll, true);
        for (const auto& tab : bar->Tabs) {
            if (!tab.Window) continue;
            const float left = bar->BarRect.Min.x + tab.Offset - bar->ScrollingAnim;
            if (left >= bar->ScrollingRectMaxX ||
                left + tab.Width <= bar->ScrollingRectMinX) continue;
            TraceUiRectForTest(window->Id, tab.ID,
                {std::max(left, bar->ScrollingRectMinX), title.Min.y},
                {std::min(left + tab.Width, bar->ScrollingRectMaxX), title.Max.y},
                "Dock tab", tab.Window->Name, true);
        }
    }
    if (state.WindowName == defaults::ProjectWindow::Spec.DockTitle &&
        panel->Viewport != ImGui::GetMainViewport())
        if (const auto* path = std::getenv(
                "TYE_TEST_STAGE2_EDITOR_NATIVE_PROJECT_WINDOW_ID"))
            if (auto* target = std::fopen(path, "w")) {
                std::fprintf(target, "%llu\n",
                    static_cast<unsigned long long>(
                        reinterpret_cast<std::uintptr_t>(
                            panel->Viewport->PlatformHandle)));
                std::fclose(target);
            }
    // Explicit native-only panels have no dock node. Use the same arrow
    // and actions, with their native title bar handling window movement.
    if (!panel->DockNode && state.NativeOnly && state.MenuClosable) {
        const float size = ImGui::GetFontSize();
        const ImVec2 position{title.Max.x - size - ImGui::GetStyle().FramePadding.x,
                              title.Min.y + (title.GetHeight() - size) * .5f};
        ImGui::RenderArrowDockMenu(ImGui::GetForegroundDrawList(), position, size,
            ImGui::GetColorU32(ImGuiCol_Text));
        TraceUiRectForTest(state.WindowId, 0x7fff0002, position,
            {position.x + size, position.y + size}, "Panel actions", "", true);
        if (!ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId) &&
            ImGui::IsMouseHoveringRect(position, {position.x + size, position.y + size}, false) &&
            ImGui::IsMouseReleased(ImGuiMouseButton_Left) &&
            !ImGui::IsMouseDragPastThreshold(ImGuiMouseButton_Left))
            panelMenuRequest = panel->ID;
    }
}

bool ScrollNavigationAt(ImVec2 mouse, std::uint64_t windowId, float wheel) {
    auto& context = *ImGui::GetCurrentContext();
    if (wheel == 0.f || context.MovingWindow || context.DragDropActive ||
            ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId)) return false;
    auto* viewport = ImGui::FindViewportByPlatformHandle(
        reinterpret_cast<void*>(static_cast<std::uintptr_t>(windowId)));
    if (!viewport) return false;
    // Hit-test the event's native viewport and position, including a move and
    // wheel arriving together. Do not route through a covered dock host.
    auto* previousViewport = context.MouseViewport;
    context.MouseViewport = static_cast<ImGuiViewportP*>(viewport);
    ImGuiWindow* hovered = nullptr;
    ImGui::FindHoveredWindowEx(mouse, true, &hovered, nullptr);
    context.MouseViewport = previousViewport;
    if (hovered && hovered->ParentWindow && hovered->ScrollMax.x > 0.f &&
            hovered->ChildId == hovered->ParentWindow->GetID("##component-strip")) {
        // Route vertical wheels to the component strip's existing horizontal
        // scroll state before NewFrame can send them to a parent window.
        const float step = std::trunc(std::min(2.f * hovered->FontRefSize,
            hovered->InnerRect.GetWidth() * .67f));
        const float offset = hovered->ScrollTarget.x != FLT_MAX
            ? hovered->ScrollTarget.x : hovered->Scroll.x;
        ImGui::SetScrollX(hovered, std::clamp(offset - wheel * step,
            0.f, hovered->ScrollMax.x));
        return true;
    }
    auto* node = hovered ? (hovered->DockNode ? hovered->DockNode :
                           hovered->DockNodeAsHost) : nullptr;
    while (node && node->IsSplitNode()) {
        node = node->ChildNodes[0]->Rect().Contains(mouse)
            ? node->ChildNodes[0] : node->ChildNodes[1];
    }
    auto* bar = node ? node->TabBar : nullptr;
    if (!bar || node->IsHiddenTabBar() || node->IsNoTabBar() ||
            !bar->ScrollButtonEnabled ||
            !ImRect({bar->ScrollingRectMinX, bar->BarRect.Min.y},
                    {bar->ScrollingRectMaxX, bar->BarRect.Max.y}).Contains(mouse))
        return false;
    // Reuse ImGui's one scroll target and animation, with its native wheel
    // step and bounds. Consuming this event also prevents content scrolling.
    const float step = (bar->ScrollingRectMaxX - bar->ScrollingRectMinX) / 3.f;
    bar->ScrollingTargetDistToVisibility = 0.f;
    bar->ScrollingTarget = std::clamp(bar->ScrollingTarget - wheel * step,
        0.f, std::max(0.f, bar->WidthAllTabs - bar->BarRect.GetWidth()));
    return true;
}

void DrawAutoHideTabs(std::vector<PanelChromeState>& states,
                      std::vector<PanelAutoHideGroup>& groups,
                      ImVec2 hostMin, ImVec2 hostMax, std::uint64_t frame,
                      World* domain, const SnapshotInfo& info,
                      bool& tabsRevealed) {
    struct Tab final {
        PanelAutoHideGroup* Group;
        PanelChromeState* State;
        ImVec2 Pos;
        ImVec2 Size;
        ImRect Exposed;
    };
    std::vector<Tab> tabs;
    bool overExposedTab = false;
    bool overRevealedTab = false;
    std::unordered_map<ImGuiID, std::array<int, 4>> offsets;
    for (auto& group : groups) {
        if (group.Expanded || IsContentDrawer(group)) continue;
        const auto bounds = BoundsForGroup(group, hostMin, hostMax);
        const auto ownerMin = bounds.Min;
        const auto ownerMax = bounds.Max;
        for (auto& state : states) {
            if (state.GroupId != group.Id || state.SeenFrame != frame)
                continue;
            const auto edge = static_cast<PanelEdge>(group.Edge);
            const int offset = offsets[bounds.Viewport->ID][group.Edge]++;
            const bool vertical = edge == PanelEdge::Left ||
                edge == PanelEdge::Right;
            const ImVec2 tabSize = vertical ? ImVec2{26.f, 76.f}
                                            : ImVec2{76.f, 26.f};
            ImVec2 pos = ownerMin;
            switch (edge) {
            case PanelEdge::Left:
                pos.y = std::clamp(ownerMin.y + 72.f + offset * tabSize.y,
                    ownerMin.y, std::max(ownerMin.y, ownerMax.y - tabSize.y));
                break;
            case PanelEdge::Right:
                pos.x = ownerMax.x - tabSize.x;
                pos.y = std::clamp(ownerMin.y + 72.f + offset * tabSize.y,
                    ownerMin.y, std::max(ownerMin.y, ownerMax.y - tabSize.y));
                break;
            case PanelEdge::Top:
                pos.x = std::clamp(ownerMin.x + 88.f + offset * tabSize.x,
                    ownerMin.x, std::max(ownerMin.x, ownerMax.x - tabSize.x));
                break;
            case PanelEdge::Bottom:
                pos.x = std::clamp(ownerMin.x + 16.f + offset * tabSize.x,
                    ownerMin.x, std::max(ownerMin.x, ownerMax.x - tabSize.x));
                pos.y = ownerMax.y - tabSize.y;
                break;
            }
            ImVec2 exposedMin = pos;
            ImVec2 exposedMax{pos.x + tabSize.x, pos.y + tabSize.y};
            constexpr float exposed = 6.f;
            switch (edge) {
            case PanelEdge::Left: exposedMax.x = exposedMin.x + exposed; break;
            case PanelEdge::Right: exposedMin.x = exposedMax.x - exposed; break;
            case PanelEdge::Top: exposedMax.y = exposedMin.y + exposed; break;
            case PanelEdge::Bottom: exposedMin.y = exposedMax.y - exposed; break;
            }
            if (state.WindowName == defaults::ProjectWindow::Spec.DockTitle)
                if (const auto* path = std::getenv(
                        "TYE_TEST_STAGE2_EDITOR_AUTO_HIDE_TAB_TARGET"))
                    if (auto* target = std::fopen(path, "w")) {
                        std::fprintf(target, "%.1f %.1f %.1f %.1f\n",
                            (exposedMin.x + exposedMax.x) * .5f,
                            (exposedMin.y + exposedMax.y) * .5f,
                            pos.x + tabSize.x * .5f,
                            pos.y + tabSize.y * .5f);
                        std::fclose(target);
                    }
            const auto mouse = ImGui::GetIO().MousePos;
            overExposedTab |= mouse.x >= exposedMin.x &&
                mouse.x < exposedMax.x && mouse.y >= exposedMin.y &&
                mouse.y < exposedMax.y;
            overRevealedTab |= mouse.x >= pos.x &&
                mouse.x < pos.x + tabSize.x && mouse.y >= pos.y &&
                mouse.y < pos.y + tabSize.y;
            tabs.push_back({&group, &state, pos, tabSize,
                {exposedMin, exposedMax}});
        }
    }
    const bool firstPressOnExposedStrip = !tabsRevealed && overExposedTab &&
        ImGui::IsMouseClicked(ImGuiMouseButton_Left);
    tabsRevealed = overExposedTab || (tabsRevealed && overRevealedTab);
    const bool pressed = ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
        !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
    PanelChromeState* pressedTab = nullptr;
    if (pressed && firstPressOnExposedStrip)
        for (const auto& tab : tabs) {
            const auto mouse = ImGui::GetIO().MousePos;
            if (tab.Exposed.Contains(mouse)) {
                pressedTab = tab.State;
                break;
            }
        }
    for (const auto& tab : tabs) {
        auto& group = *tab.Group;
        auto& state = *tab.State;
        const auto edge = static_cast<PanelEdge>(group.Edge);
        const ImVec2 pos = tab.Pos;
        const ImVec2 tabSize = tab.Size;
        const bool vertical = edge == PanelEdge::Left ||
            edge == PanelEdge::Right;
        const bool revealed = tabsRevealed;
        ImVec2 visibleMin = pos;
        ImVec2 visibleMax{pos.x + tabSize.x, pos.y + tabSize.y};
        if (!revealed) {
            constexpr float exposed = 6.f;
            switch (edge) {
            case PanelEdge::Left: visibleMax.x = visibleMin.x + exposed; break;
            case PanelEdge::Right: visibleMin.x = visibleMax.x - exposed; break;
            case PanelEdge::Top: visibleMax.y = visibleMin.y + exposed; break;
            case PanelEdge::Bottom: visibleMin.y = visibleMax.y - exposed; break;
            }
        }
        char tabTitle[80]{};
        std::snprintf(tabTitle, sizeof(tabTitle),
            "##tye_edge_tab_%08x_%08x", group.Id, state.Key);
        ImGui::SetNextWindowPos(pos, ImGuiCond_Always);
        ImGui::SetNextWindowSize(tabSize, ImGuiCond_Always);
        ImGui::SetNextWindowViewport(BoundsForGroup(group, hostMin,
            hostMax).Viewport->ID);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
        ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, {1, 1});
        const auto flags = ImGuiWindowFlags_NoDecoration |
            ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoSavedSettings |
            ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoNav |
            (revealed ? 0 : ImGuiWindowFlags_NoInputs);
        if (ImGui::Begin(tabTitle, nullptr, flags)) {
            const bool clicked = revealed &&
                ImGui::InvisibleButton("##button", tabSize);
            const bool hovered = revealed && ImGui::IsItemHovered();
            auto* draw = ImGui::GetForegroundDrawList(
                BoundsForGroup(group, hostMin, hostMax).Viewport);
            const auto& style = ImGui::GetStyle();
            const float rounding = revealed ? style.FrameRounding : 0.f;
            draw->AddRectFilled(visibleMin, visibleMax,
                ImGui::GetColorU32(clicked ? ImGuiCol_ButtonActive
                    : hovered ? ImGuiCol_ButtonHovered : ImGuiCol_Button),
                rounding);
            if (style.FrameBorderSize > 0.f)
                draw->AddRect(visibleMin, visibleMax,
                    ImGui::GetColorU32(ImGuiCol_Border), rounding,
                    0, style.FrameBorderSize);
            if (revealed) {
                const ImVec2 center{pos.x + tabSize.x * .5f,
                                    pos.y + tabSize.y * .5f};
                const std::string label = state.Title.substr(0, 9);
                auto* font = ImGui::GetFont();
                const float fontSize = ImGui::GetFontSize();
                const ImVec2 natural = ImGui::CalcTextSize(label.c_str());
                const float available =
                    (vertical ? tabSize.y : tabSize.x) - 8.f;
                const float textSize = fontSize * std::min(1.f,
                    available / std::max(natural.x, 1.f));
                const ImVec2 extent = font->CalcTextSizeA(textSize,
                    std::numeric_limits<float>::max(), 0.f,
                    label.c_str());
                const ImVec2 textCenter = center;
                const int firstVertex = draw->VtxBuffer.Size;
                draw->AddText(font, textSize,
                    {textCenter.x - extent.x * .5f,
                     textCenter.y - extent.y * .5f},
                    ImGui::GetColorU32(ImGuiCol_Text), label.c_str());
                if (vertical)
                    for (int i = firstVertex; i < draw->VtxBuffer.Size;
                         ++i) {
                        auto& point = draw->VtxBuffer[i].pos;
                        const float dx = point.x - textCenter.x;
                        const float dy = point.y - textCenter.y;
                        point = edge == PanelEdge::Left
                            ? ImVec2{center.x - dy, center.y + dx}
                            : ImVec2{center.x + dy, center.y - dx};
                    }
            }
            if (clicked || pressedTab == &state) {
                ExpandAutoHideGroup(states, groups, group.Id);
                state.RequestFocus = true;
                group.PendingFocusKey = state.Key;
                if (domain && state.WindowId)
                    domain->SubmitWindowAction(info.Stamp, state.WindowId,
                        ButtonEvent::Action::FocusWindow);
            }
            if (hovered) ImGui::SetTooltip("%s", state.Title.c_str());
        }
        ImGui::End();
        ImGui::PopStyleVar(2);
        if (auto* window = ImGui::FindWindowByName(tabTitle)) {
            if (state.WindowName == defaults::ProjectWindow::Spec.DockTitle &&
                window->Viewport != ImGui::GetMainViewport())
                if (const auto* path = std::getenv(
                        "TYE_TEST_STAGE2_EDITOR_NATIVE_PROJECT_WINDOW_ID"))
                    if (auto* target = std::fopen(path, "w")) {
                        std::fprintf(target, "%llu\n",
                            static_cast<unsigned long long>(
                                reinterpret_cast<std::uintptr_t>(
                                    window->Viewport->PlatformHandle)));
                        std::fclose(target);
                    }
            ImGui::BringWindowToDisplayFront(window);
        }
    }
}

bool RightClickedWindowTab(const char* title) {
    auto* panel = ImGui::FindWindowByName(title);
    auto& context = *ImGui::GetCurrentContext();
    if (!panel || panel->LastFrameActive != context.FrameCount ||
        !ImGui::IsMouseReleased(ImGuiMouseButton_Right)) return false;
    if (panel->DockNode && panel->DockNode->TabBar)
        return context.HoveredId == panel->TabId &&
            panel->DC.DockTabItemRect.Contains(context.IO.MousePos);
    return !panel->DockNode && context.HoveredWindow == panel &&
        panel->TitleBarRect().Contains(context.IO.MousePos);
}

struct InspectorInputProbe final {
    ImVec2 Player{-1.f, -1.f};
    ImVec2 Environment{-1.f, -1.f};
    ImVec2 PositionX{-1.f, -1.f};
    ImVec2 PlayerEye{-1.f, -1.f};
    ImVec2 PlayerHand{-1.f, -1.f};
    std::uint32_t PlayerSceneFlags = 0;
    bool PlayerSelected = false;
    bool EnvironmentSelected = false;
    bool PositionActive = false;
    float PositionValue = 0.f;
};

// Keep numeric edits in native types, including the full uint64 range.
std::string TypedValueText(WidgetKind kind, const EditorValue& value) {
    if (kind == UInt32Field) return std::to_string(value.Unsigned32);
    if (kind == UInt64Field) return std::to_string(value.Unsigned64);
    if (kind == BooleanField) return value.Boolean ? "1" : "0";
    char text[128]{};
    if (kind == VectorField)
        std::snprintf(text, sizeof(text), "%.9g, %.9g, %.9g",
            value.Floats[0], value.Floats[1], value.Floats[2]);
    else std::snprintf(text, sizeof(text), "%.9g", value.Floats[0]);
    return text;
}

void PropertyLabel(const WidgetSnapshot& widget, bool inspector) {
    ImGui::TableNextRow(ImGuiTableRowFlags_None, inspector ? 25.f * panel::Scale() : 0.f);
    ImGui::TableSetColumnIndex(0);
    ImGui::AlignTextToFramePadding();
    if (inspector) ImGui::PushStyleColor(ImGuiCol_Text, panel::Gray(183));
    if(widget.Row.Slot!=LeadingSlot::None){
        const float s=panel::Scale();const auto p=ImGui::GetCursorScreenPos();
        ImGui::InvisibleButton("##leading-slot",{22*s,22*s});
        if(widget.Row.Slot!=LeadingSlot::Spacer){
            auto* draw=ImGui::GetWindowDrawList();
            const bool bound=widget.Row.Slot==LeadingSlot::Bound;
            draw->AddRectFilled(p,{p.x+22*s,p.y+22*s},ImGui::GetColorU32(panel::Gray(bound?83:32)),2*s);
            draw->AddRect(p,{p.x+22*s,p.y+22*s},ImGui::GetColorU32(panel::Gray(bound?113:81)),2*s);
            draw->AddText({p.x+7*s,p.y+3*s},ImGui::GetColorU32(panel::Gray(185)),bound?"▪":"—");
            if(ImGui::IsItemHovered() && widget.HelpSize)ImGui::SetTooltip("%s",widget.Help);
        }
        ImGui::SameLine(0,6*s);ImGui::AlignTextToFramePadding();
    }
    const std::string_view label(widget.Content);
    const auto note=inspector?label.find(" · "):label.npos;
    if(note==label.npos)ImGui::TextWrapped("%s",widget.Content);
    else {
        ImGui::TextUnformatted(label.data(),label.data()+note);ImGui::SameLine(0,5.f*panel::Scale());
        ImGui::PushFont(nullptr,9.f*panel::Scale());ImGui::PushStyleColor(ImGuiCol_Text,panel::Gray(124));
        ImGui::TextUnformatted(label.data()+note+4);ImGui::PopStyleColor();ImGui::PopFont();
    }
    if (inspector) ImGui::PopStyleColor();
    if (ImGui::TableGetColumnCount() == 1) {
        ImGui::TableNextRow(ImGuiTableRowFlags_None, 24.f * panel::Scale());
        ImGui::TableSetColumnIndex(0);
    } else ImGui::TableSetColumnIndex(1);
}

void NumericCursor() {
    if (ImGui::IsItemHovered() && !ImGui::TempInputIsActive(ImGui::GetItemID()))
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
}

void DrawWorkspaceWindow(UiService& service, World& domain, const SnapshotInfo& info,
                         const WindowSnapshot& window,
                         std::span<const WidgetSnapshot> widgets,
                         NumericEditCache& numericEdits,
                         TextEditCache& textEdits,
                         ProjectIconCache& icons, SDL_GPUDevice* device,
                         const render::RenderDispatchApi* previewApi, void* previewInstance,
                         InspectorInputProbe* inputProbe, PanelChromeState& chrome) {
        (void)service;
        const bool inspector = window.Layout == WindowLayout::Inspector;
        const bool hierarchy = window.Layout == WindowLayout::Hierarchy;
        // Keep the same logical pixel rhythm in docked, floating and native windows.
        std::optional<panel::Controls> panelControls;
        if (inspector || hierarchy) panelControls.emplace(inspector);
        const float scale = panel::Scale();
        const bool resetContent=chrome.ContentIdentity!=window.ContentIdentity;
        chrome.ContentIdentity=window.ContentIdentity;
        const bool hasEntityHeading = inspector && std::any_of(widgets.begin(), widgets.end(),
            [&window](const WidgetSnapshot& widget) {
                return widget.WindowId == window.Id && widget.Kind == Heading;
            });
        const auto drawTextField=[&](const WidgetSnapshot& widget,float width){
            if (auto* edit = textEdits.For(info.Stamp, widget)) {
                ImGui::BeginDisabled(!widget.Enabled);
                ImGui::SetNextItemWidth(width);
                const bool changed = ImGui::InputText("##value",
                    edit->Buffer.data(), edit->Buffer.size(),
                    inspector ? ImGuiInputTextFlags_EnterReturnsTrue : 0);
                const bool commit = changed || ImGui::IsItemDeactivatedAfterEdit();
                if (inspector) panel::FocusBorder();
                edit->Active = ImGui::IsItemActive();
                if (commit) {
                    const std::size_t size = std::strlen(edit->Buffer.data());
                    const TextInput value{edit->Buffer.data(),
                        static_cast<std::uint32_t>(size)};
                    if (domain.SubmitText(info.Stamp, widget.WindowId,
                            widget.Id, value) == Ok)
                        edit->Published.assign(edit->Buffer.data(), size);
                }
                ImGui::EndDisabled();
            }
        };
        std::uint32_t markerBegin = 0, markerEnd = 0;
        const WidgetSnapshot* entityName=nullptr;
        if (hasEntityHeading) {
            const auto heading = std::find_if(widgets.begin(), widgets.end(), [&window](const auto& widget) {
                return widget.WindowId == window.Id && widget.Kind == Heading;
            });
            const char* kind = heading->ValueSize ? heading->Value : "Entity";
            const auto origin = ImGui::GetCursorScreenPos();
            const float right = origin.x+ImGui::GetContentRegionAvail().x-8.f*scale;
            float x = origin.x+56.f*scale;
            const float firstX = x;
            float tagHeight = 0;
            markerBegin = static_cast<std::uint32_t>(heading-widgets.begin())+1;
            if(markerBegin<info.WidgetCount && widgets[markerBegin].WindowId==window.Id &&
                widgets[markerBegin].Visual==WidgetVisual::EntityName)
                entityName=&widgets[markerBegin++];
            markerEnd = markerBegin;
            if (std::string_view(kind)=="Entity" || std::string_view(kind)=="GameObject")
                while (markerEnd<info.WidgetCount && widgets[markerEnd].WindowId==window.Id &&
                    widgets[markerEnd].Kind==ToolbarButton && widgets[markerEnd].Depth==0) {
                    const float width = ImGui::CalcTextSize(widgets[markerEnd].Content).x+10.f*scale;
                    if (x+width>right && x>origin.x+56.f*scale) {
                        x=origin.x+56.f*scale; tagHeight+=22.f;
                    }
                    x+=width+5.f*scale; ++markerEnd;
                }
            const float tagOffset=heading->HelpSize?22.f:0.f;
            const float width=ImGui::GetContentRegionAvail().x;
            panel::EntityHeading(*heading,entityName!=nullptr,markerEnd>markerBegin?tagHeight+tagOffset:0.f);
            const auto body = ImGui::GetCursorScreenPos();
            if(entityName){
                ImGui::SetCursorScreenPos({firstX,origin.y+7.f*scale});
                // Text input lifetime follows the target, including generation and owner.
                for(const auto key:{info.Stamp.Instance,entityName->Id,entityName->TargetLow,entityName->TargetHigh}){
                    ImGui::PushID(static_cast<int>(key>>32));ImGui::PushID(static_cast<int>(key));
                }
                ImGui::PushFont(nullptr,12.f*scale);
                ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,ImVec2{6.f*scale,5.5f*scale});
                ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize,scale);
                drawTextField(*entityName,std::max(1.f,width-(width>245.f*scale?161.f:65.f)*scale));
                TraceUiItemForTest(window.Id,entityName->Id,entityName->Content,entityName->Value);
                ImGui::PopStyleVar(2);ImGui::PopFont();
                for(int i=0;i<8;++i)ImGui::PopID();
            }
            x=firstX; float y=origin.y+(34.f+tagOffset)*scale;
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,ImVec2{5.f*scale,2.f*scale});
            for (auto index=markerBegin;index<markerEnd;++index) {
                const auto& tag=widgets[index];
                const float width=ImGui::CalcTextSize(tag.Content).x+10.f*scale;
                if (x+width>right && x>origin.x+56.f*scale) { x=origin.x+56.f*scale; y+=22.f*scale; }
                ImGui::SetCursorScreenPos({x,y});
                ImGui::PushID(static_cast<int>(tag.Id>>32));ImGui::PushID(static_cast<int>(tag.Id));
                ImGui::BeginDisabled(!tag.Enabled);
                PushFlatButtonStyle(tag.Selected ? panel::Selection() : ImVec4{44.f/255.f,57.f/255.f,49.f/255.f,1.f});
                ImGui::PushStyleColor(ImGuiCol_Text,ImVec4{169.f/255.f,196.f/255.f,176.f/255.f,1.f});
                if (ImGui::Button(tag.Content)) domain.SubmitButton(info.Stamp,tag.WindowId,tag.Id);
                TraceUiItemForTest(tag.WindowId,tag.Id,tag.Content,tag.Value);
                ImGui::PopStyleColor(4); ImGui::EndDisabled(); ImGui::PopID(); ImGui::PopID();
                x+=width+5.f*scale;
            }
            ImGui::PopStyleVar();ImGui::SetCursorScreenPos(body);
        }
        std::uint32_t navigationBegin=markerEnd,navigationEnd=markerEnd;
        if(hasEntityHeading && navigationBegin) {
            while(navigationEnd<info.WidgetCount && widgets[navigationEnd].WindowId==window.Id &&
                widgets[navigationEnd].Kind==ToolbarButton && widgets[navigationEnd].Depth>0)++navigationEnd;
            if(navigationEnd>navigationBegin) {
                const auto origin=ImGui::GetCursorScreenPos();const float width=ImGui::GetContentRegionAvail().x;
                auto firstChip=navigationBegin;
                while(firstChip<navigationEnd && widgets[firstChip].Depth==1)++firstChip;
                float stripWidth=12.f*scale;
                for(auto chip=firstChip;chip<navigationEnd;++chip)
                    stripWidth+=panel::ComponentButtonWidth(widgets[chip].Content,false)+(chip>firstChip?4.f*scale:0.f);
                const bool hasStrip=firstChip<navigationEnd;
                const float scrollbar=hasStrip && stripWidth>width ? 6.f*scale : 0.f;
                const float navigationHeight=(hasStrip?59.f:31.f)*scale+scrollbar;
                panel::Band(navigationHeight,tone::Surface);ImGui::SetCursorPosX(6.f*scale);
                ImGui::SetCursorPosY(ImGui::GetCursorPosY()+3.f*scale);
                ImGui::PushFont(nullptr,10.f*scale);
                ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,ImVec2{0,5.5f*scale});
                ImGui::AlignTextToFramePadding();ImGui::TextDisabled("组件");ImGui::SameLine(0,5.f*scale);
                ImGui::PopStyleVar();
                std::uint32_t index=navigationBegin;
                const auto button=[&](const WidgetSnapshot& w,bool mode) {
                    ImGui::PushID(static_cast<int>(window.Id));ImGui::PushID(static_cast<int>(w.Id>>32));ImGui::PushID(static_cast<int>(w.Id));
                    ImGui::BeginDisabled(!w.Enabled);
                    if(panel::ComponentButton(w.Content,mode,w.Selected))
                        domain.SubmitButton(info.Stamp,w.WindowId,w.Id);
                    TraceUiItemForTest(w.WindowId,w.Id,w.Content,w.Value);
                    ImGui::EndDisabled();ImGui::PopID();ImGui::PopID();ImGui::PopID();
                };
                for(;index<navigationEnd && widgets[index].Depth==1;++index) {
                    if(index>navigationBegin)ImGui::SameLine(0,2.f*scale);
                    button(widgets[index],true);
                }
                if(ImGui::GetCursorPosX()<width-55.f*scale)ImGui::SameLine(width-55.f*scale);
                if(panel::IconButton("##property-search",panel::Glyph::Search,"搜索当前属性",true,chrome.ShowPropertySearch,21.f)){
                    chrome.ShowPropertySearch=!chrome.ShowPropertySearch;
                    if(!chrome.ShowPropertySearch)chrome.PropertyQuery.fill(0);
                }
                TraceUiItemForTest(window.Id,0,"搜索属性");
                ImGui::SameLine(0,3.f*scale);
                if(panel::IconButton("##property-favorite",panel::Glyph::Star,"仅显示收藏",true,chrome.FavoritesOnly,21.f))
                    chrome.FavoritesOnly=!chrome.FavoritesOnly;
                TraceUiItemForTest(window.Id,0,"仅显示收藏",chrome.FavoritesOnly?"on":"off");
                ImGui::SetCursorScreenPos({origin.x,origin.y+26.f*scale});
                if(index<navigationEnd) {
                    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,ImVec2{6.f*scale,3.f*scale});
                    ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize,6.f*scale);
                    ImGui::PushStyleColor(ImGuiCol_ChildBg,panel::Gray(tone::Surface));
                    ImGui::BeginChild("##component-strip",{0,32.f*scale+scrollbar},
                        ImGuiChildFlags_AlwaysUseWindowPadding,ImGuiWindowFlags_HorizontalScrollbar);
                    for(auto first=index;index<navigationEnd;++index){if(index>first)ImGui::SameLine(0,4.f*scale);button(widgets[index],false);}
                    ImGui::EndChild();ImGui::PopStyleColor();ImGui::PopStyleVar(2);
                }
                ImGui::PopFont();ImGui::SetCursorScreenPos({origin.x,origin.y+navigationHeight});
            }
        }
        const bool hasPropertyTools=inspector && navigationEnd>navigationBegin;
        if(hasPropertyTools && chrome.ShowPropertySearch) {
            const auto p=ImGui::GetCursorScreenPos();
            panel::Band(28.f*scale,39);
            ImGui::SetCursorScreenPos({p.x+6.f*scale,p.y+3.f*scale});
            ImGui::SetNextItemWidth(std::max(25.f*scale,ImGui::GetContentRegionAvail().x-6.f*scale));
            panel::Search("##property-query","按属性或组件名搜索",chrome.PropertyQuery.data(),chrome.PropertyQuery.size(),true);
            TraceUiItemForTest(window.Id,0,"属性搜索框");
            ImGui::SetCursorScreenPos({p.x,p.y+28.f*scale});
        }
        // Query only the owner-published rows. Ancestors stay visible so their
        // real expand/selection actions remain available while searching.
        std::vector<bool> shown(widgets.size(),true);
        const auto contains=[](std::string_view text,std::string_view query){
            return std::search(text.begin(),text.end(),query.begin(),query.end(),
                [](unsigned char a,unsigned char b){return std::tolower(a)==std::tolower(b);})!=text.end();
        };
        const auto favorite=[&](std::uint64_t key){
            return std::find(chrome.FavoriteFields.begin(),chrome.FavoriteFields.end(),key)!=chrome.FavoriteFields.end();
        };
        // Saved in this panel only. Use author widget ids, never live entity pointers.
        const bool filtering=hasPropertyTools && (chrome.FavoritesOnly || chrome.PropertyQuery[0]);
        bool emptyFilter=filtering;
        if(filtering){
            std::vector<std::uint32_t> parents;
            for(std::uint32_t i=navigationEnd;i<info.WidgetCount;++i){
                const auto& w=widgets[i];
                if(w.WindowId!=window.Id)continue;
                if(w.Kind==FooterBar)break;
                if(w.Kind==Section){
                    while(!parents.empty() && widgets[parents.back()].Depth>=w.Depth)parents.pop_back();
                    parents.push_back(i);
                    shown[i]=false;
                    continue;
                }
                while(!parents.empty() && widgets[parents.back()].Depth>w.Depth)parents.pop_back();
                if(parents.empty())continue;
                const bool field=w.Kind==Property || w.Kind==Vec3 || IsTypedValue(w.Kind) ||
                    w.Kind==TextField || w.Kind==Checkbox || w.Kind==ResourceReference;
                const auto matches=[&](const WidgetSnapshot& row){return contains(row.Content,chrome.PropertyQuery.data());};
                shown[i]=field && (!chrome.FavoritesOnly || favorite(w.Id)) &&
                    (matches(w) || std::any_of(parents.begin(),parents.end(),[&](auto parent){return matches(widgets[parent]);}));
                if(shown[i]){
                    for(auto parent:parents)shown[parent]=true;
                    emptyFilter=false;
                }
            }
        }
        const WidgetSnapshot* worldTarget=nullptr;
        unsigned outlineRows=0,outlineSelection=0;
        bool emptyOutlineFilter=false;
        const auto clearOutlineFilter=[&] {
            chrome.OutlineQuery.fill(0);
            chrome.OutlineOnlySelected=false;
        };
        const auto outlineWidth=ImGui::GetContentRegionAvail().x;
        const float gutterWidth = panel::OutlineGutter * scale;
        const bool showType=hierarchy && outlineWidth>=264.f*scale;
        const float typeX=ImGui::GetCursorScreenPos().x+outlineWidth-106.f*scale;
        if(hierarchy) {
            const auto isOutlineAction = [&](const WidgetSnapshot& widget) {
                return widget.WindowId == window.Id && widget.Kind == ContextAction &&
                    !widget.TargetLow && !widget.TargetHigh;
            };
            const bool hasOutlineActions = std::any_of(widgets.begin(), widgets.end(), isOutlineAction);
            const auto p=ImGui::GetCursorScreenPos();panel::Band(28.f*scale,40);
            ImGui::SetCursorPosX(5.f*scale);ImGui::SetCursorPosY(ImGui::GetCursorPosY()+2.f*scale);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,ImVec2{5.f*scale,4.f*scale});
            if(panel::IconButton("##outline-filter",panel::Glyph::List,"仅显示选中项",true,chrome.OutlineOnlySelected,24.f))
                chrome.OutlineOnlySelected=!chrome.OutlineOnlySelected;
            ImGui::SameLine();
            ImGui::SetNextItemWidth(std::max(24.f*scale,ImGui::GetContentRegionAvail().x-(hasOutlineActions?63.f:34.f)*scale));
            panel::Search("##outline-query","搜索实体...",chrome.OutlineQuery.data(),chrome.OutlineQuery.size(),true);
            if (hasOutlineActions) {
                ImGui::SameLine();
                if (panel::IconButton("##outline-create", panel::Glyph::Add, "创建对象", true, false, 24.f))
                    ImGui::OpenPopup("##outline-create-popup");
                TraceUiItemForTest(window.Id, 0, "大纲创建菜单");
                if (ImGui::IsPopupOpen("##outline-create-popup")) {
                    ImGui::SetNextWindowViewport(ImGui::GetWindowViewport()->ID);
                    ImGui::SetNextWindowPos(ImGui::GetItemRectMax(), ImGuiCond_Appearing, {1.f, 0.f});
                }
                if (ImGui::BeginPopup("##outline-create-popup")) {
                    for (const auto& action : widgets) {
                        if (!isOutlineAction(action)) continue;
                        ImGui::PushID(static_cast<int>(action.Id >> 32));
                        ImGui::PushID(static_cast<int>(action.Id));
                        if (ImGui::MenuItem(action.Content, nullptr, false, action.Enabled))
                            domain.SubmitButton(info.Stamp, action.WindowId, action.Id);
                        TraceUiItemForTest(action.WindowId, action.Id, action.Content,
                            action.Enabled ? "enabled" : "disabled");
                        ImGui::PopID();
                        ImGui::PopID();
                    }
                    ImGui::EndPopup();
                }
            }
            ImGui::SameLine();
            if(panel::IconButton("##outline-options",panel::Glyph::Settings,"大纲显示选项",true,false,24.f))
                ImGui::OpenPopup("##outline-options-popup");
            if(ImGui::BeginPopup("##outline-options-popup")) {
                if(ImGui::MenuItem("清除筛选"))clearOutlineFilter();
                ImGui::TextDisabled("仅筛选当前已发布的实体");ImGui::EndPopup();
            }
            ImGui::PopStyleVar();ImGui::SetCursorScreenPos({p.x,p.y+28.f*scale});
            panel::Band(20.f*scale,46,24);
            ImGui::PushFont(nullptr,10.f*scale);
            auto* labels=ImGui::GetWindowDrawList();
            const auto ink=ImGui::GetColorU32(panel::Gray(160));
            labels->AddText({p.x+gutterWidth+5.f*scale,p.y+33.f*scale},ink,"项目标签");
            if(showType){
                labels->AddLine({typeX,p.y+30.f*scale},{typeX,p.y+46.f*scale},IM_COL32(29,29,29,255));
                labels->AddText({typeX+6.f*scale,p.y+33.f*scale},ink,"类型");
            }
            ImGui::PopFont();
            ImGui::Dummy({0,20.f*scale});
            if(chrome.OutlineQuery[0] || chrome.OutlineOnlySelected) {
                emptyOutlineFilter=true;
                std::vector<std::uint32_t> parents;
                for(std::uint32_t i=0;i<info.WidgetCount;++i) {
                    const auto& w=widgets[i];if(w.WindowId!=window.Id||w.Kind!=TreeNode)continue;
                    while(!parents.empty()&&widgets[parents.back()].Depth>=w.Depth)parents.pop_back();
                    if(w.Icon==WidgetIcon::World && !w.HasChildren)continue;
                    shown[i]=(!chrome.OutlineOnlySelected||w.Selected) && contains(w.Content,chrome.OutlineQuery.data());
                    if(shown[i]){
                        emptyOutlineFilter=false;
                        for(auto parent:parents)shown[parent]=true;
                    }
                    parents.push_back(i);
                }
            }
        }
        bool panelBody = inspector || hierarchy;
        if (panelBody) {
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2{0, 0});
            ImGui::PushStyleColor(ImGuiCol_ChildBg, panel::Gray(tone::Surface));
            if(resetContent)ImGui::SetNextWindowScroll({0,0});
            ImGui::BeginChild("##panel_properties", {0, hierarchy?-19.f*scale:0.f});
            if(resetContent)ImGui::GetStateStorage()->Clear();
            ImGui::PopStyleColor();
            ImGui::PopStyleVar();
            if (hierarchy) {
                const auto* body = ImGui::GetCurrentWindow();
                // A fixed, darker gutter separates scene controls from the tree.
                ImGui::GetWindowDrawList()->AddRectFilled(body->InnerRect.Min,
                    {body->InnerRect.Min.x + gutterWidth, body->InnerRect.Max.y},
                    ImGui::GetColorU32(panel::Gray(tone::Gutter)));
            }
        }
        if (inspector) {
            ImGui::PushFont(nullptr,11.f*scale);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,ImVec2{6.f*scale,4.f*scale});
            ImGui::PushStyleColor(ImGuiCol_TableBorderLight,panel::Gray(47));
        }
        std::uint64_t sectionId = 0;
        std::uint32_t baseDepth = std::numeric_limits<std::uint32_t>::max();
        for (std::uint32_t i = 0; i < info.WidgetCount; ++i)
            if (widgets[i].WindowId == window.Id &&
                widgets[i].Kind == TreeNode)
                baseDepth = std::min(baseDepth, widgets[i].Depth);
        bool tableOpen = false;
        const auto endPropertyTable = [&] {
            if (!tableOpen) return;
            ImGui::EndTable();
            tableOpen = false;
            if (inspector) {ImGui::SetCursorPosX(0);ImGui::Dummy({0,0});}
        };
        bool optionsOpen = false;
        bool sectionOpen = true;
        std::vector<std::pair<std::uint32_t, bool>> propertySections;
        std::uint32_t propertyDepth = 0;
        bool propertyResources = false;
        bool toolbarOpen = false;
        std::uint32_t toolbarDepth = 0;
        const bool hasFooter = std::any_of(widgets.begin(), widgets.end(),
            [&window](const WidgetSnapshot& widget) {
                return widget.WindowId == window.Id &&
                    widget.Kind == FooterBar;
            });
        bool bodyEnded = false;
        bool footerOpen = false;
        bool footerStyled = false;
        std::uint32_t footerActions = 0;
        if (hasFooter) {
            if(inspector) {ImGui::PushStyleColor(ImGuiCol_ChildBg,panel::Gray(tone::Surface));ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,ImVec2{0,0});}
            if(resetContent)ImGui::SetNextWindowScroll({0,0});
            ImGui::BeginChild("##workspace_body",
                {0, inspector ? -27.f*scale : -std::max(54.f, ImGui::GetFrameHeightWithSpacing() + 24.f)},
                ImGuiChildFlags_AlwaysUseWindowPadding);
            if(resetContent)ImGui::GetStateStorage()->Clear();
            if(window.ContentIdentity){
                char scroll[48];std::snprintf(scroll,sizeof(scroll),"%.2f",ImGui::GetScrollY());
                const auto* child=ImGui::GetCurrentWindow();
                TraceUiRectForTest(window.Id,0x7fff0003,child->InnerRect.Min,child->InnerRect.Max,"Content scroll",scroll);
            }
            if(inspector){ImGui::PopStyleVar();ImGui::PopStyleColor();}
        }
        if(emptyFilter || emptyOutlineFilter){
            ImGui::Indent(12.f*scale+(emptyOutlineFilter?gutterWidth:0.f));
            ImGui::Dummy({0,6.f*scale});
            const char* message=emptyOutlineFilter
                ? (chrome.OutlineOnlySelected
                    ? (chrome.OutlineQuery[0]?"选中项中没有匹配的实体":"当前没有选中的实体")
                    : "当前列表没有匹配的实体")
                : (chrome.FavoritesOnly?"没有匹配的收藏属性":"没有匹配的属性");
            ImGui::TextWrapped("%s",message);
            if(ImGui::Button("清除筛选##panel-reset")){
                if(emptyOutlineFilter)clearOutlineFilter();
                else {
                    chrome.PropertyQuery.fill(0);
                    chrome.FavoritesOnly=false;
                }
            }
            ImGui::Unindent(12.f*scale+(emptyOutlineFilter?gutterWidth:0.f));
        }
        const bool splitDetails = window.Layout == WindowLayout::ListDetail &&
            ImGui::GetContentRegionAvail().x >= 760.f;
        bool layoutOpen = false;
        if (splitDetails) {
            layoutOpen = ImGui::BeginTable("##window_list_detail", 2,
                ImGuiTableFlags_SizingStretchProp |
                ImGuiTableFlags_BordersInnerV);
            if (layoutOpen) {
                ImGui::TableSetupColumn("List",
                    ImGuiTableColumnFlags_WidthStretch, .68f);
                ImGui::TableSetupColumn("Details",
                    ImGuiTableColumnFlags_WidthStretch, .32f);
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
            }
        }
        // Tree rows share a scroll area with ordinary controls. Keep their
        // layout and counts even when skipping the offscreen custom artwork.
        const auto& context = *ImGui::GetCurrentContext();
        const bool clipOutline = hierarchy && !context.NavAnyRequest &&
            context.ActiveIdWindow != ImGui::GetCurrentWindow() &&
            context.OpenPopupStack.empty() && !context.LogEnabled && !inputProbe &&
            !std::getenv("TYE_TEST_EDITOR_WIDGET_TARGETS");
        float outlineHeight = 0.f;
        if (clipOutline) {
            ImGui::PushFont(nullptr, 10.f * scale);
            // Match TreeNodeEx's rounded font height plus both padding edges.
            outlineHeight = ImGui::GetTextLineHeight() + (panel::OutlineRowHeight - 10.f) * scale;
            ImGui::PopFont();
        }
        for (std::uint32_t i = 0; i < info.WidgetCount; ++i) {
            const auto& widget = widgets[i];
            if (widget.WindowId != window.Id || !shown[i]) continue;
            if(hierarchy && widget.Kind==TreeNode && widget.Icon==WidgetIcon::World && !widget.HasChildren){
                worldTarget=&widget;
                continue;
            }
            if ((i>=markerBegin&&i<markerEnd)||(i>=navigationBegin&&i<navigationEnd)) continue;
            if (widget.Kind == ContextAction) continue;
            if ((hasEntityHeading && widget.Kind == Heading) || &widget==entityName) continue;
            if (widget.Kind == DetailsPane || widget.Kind == FooterBar) {
                endPropertyTable();
                if (optionsOpen) { ImGui::EndTable(); optionsOpen = false; }
                sectionOpen = true;
                if (widget.Kind == FooterBar && layoutOpen) {
                    ImGui::EndTable();
                    layoutOpen = false;
                }
                if (widget.Kind == DetailsPane) {
                    if (layoutOpen) ImGui::TableSetColumnIndex(1);
                    else ImGui::Separator();
                    ImGui::TextUnformatted(widget.Content);
                } else {
                    if (hasFooter) {
                        ImGui::Dummy({0,0});
                        ImGui::EndChild();
                        bodyEnded = true;
                    }
                    if(inspector) {
                        panel::Band(std::max(27.f*scale,ImGui::GetContentRegionAvail().y),32,17);
                        const auto p=ImGui::GetCursorScreenPos();
                        ImGui::GetWindowDrawList()->AddLine(p,{p.x+ImGui::GetContentRegionAvail().x,p.y},ImGui::GetColorU32(panel::Gray(17)));
                        ImGui::SetCursorPosY(ImGui::GetCursorPosY()+3.f*scale);
                        ImGui::SetCursorPosX(8.f*scale);
                        ImGui::PushFont(nullptr,10.f*scale);
                        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,ImVec2{8.f*scale,4.f*scale});
                        footerStyled=true;
                    } else ImGui::Separator();
                    footerOpen = ImGui::BeginTable("##workspace_footer", 2,
                        ImGuiTableFlags_SizingStretchProp);
                    if (footerOpen) {
                        ImGui::TableSetupColumn("Status",
                            ImGuiTableColumnFlags_WidthStretch, .68f);
                        ImGui::TableSetupColumn("Actions",
                            ImGuiTableColumnFlags_WidthStretch, .32f);
                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0);
                    }
                    ImGui::PushStyleColor(ImGuiCol_Text,
                        ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
                    if(inspector){
                        const auto at=ImGui::GetCursorScreenPos();
                        panel::Cube(ImGui::GetWindowDrawList(),{at.x,at.y+5*scale},9*scale,ImGui::GetColorU32(panel::Gray(155)));
                        ImGui::SetCursorPosX(ImGui::GetCursorPosX()+15*scale);
                        ImGui::AlignTextToFramePadding();
                    }
                    ImGui::TextWrapped("%s", widget.Content);
                    ImGui::PopStyleColor();
                    if (footerOpen) ImGui::TableSetColumnIndex(1);
                }
                continue;
            }
            if (inspector) {
                if (widget.Kind == Section) {
                    while (!propertySections.empty() && propertySections.back().first >= widget.Depth)
                        propertySections.pop_back();
                } else if (widget.Kind == Heading) propertySections.clear();
                else while (!propertySections.empty() && propertySections.back().first > widget.Depth)
                    propertySections.pop_back();
                if (std::any_of(propertySections.begin(), propertySections.end(),
                        [](const auto& section) { return !section.second; })) continue;
                sectionOpen = true;
            } else if (!sectionOpen && widget.Kind != Section && widget.Kind != Heading) continue;
            const bool resourceRow = inspector && widget.Kind == ResourceReference &&
                widget.Visual != WidgetVisual::ResourceMain;
            const bool propertyRow = widget.Visual!=WidgetVisual::RectPreview && (widget.Kind == Property || widget.Kind == Vec3 ||
                IsTypedValue(widget.Kind) || (inspector && (widget.Kind == TextField || widget.Kind == Checkbox ||
                    resourceRow)));
            if (optionsOpen && widget.Kind != Option) {
                ImGui::EndTable();
                optionsOpen = false;
            }
            if (widget.Kind == Option && !optionsOpen) {
                const int columns = ImGui::GetContentRegionAvail().x >= 610.f
                    ? 2 : 1;
                optionsOpen = ImGui::BeginTable("##options", columns,
                    ImGuiTableFlags_SizingStretchSame |
                    ImGuiTableFlags_NoSavedSettings);
            }
            if (tableOpen && (!propertyRow || (inspector &&
                    (propertyDepth != widget.Depth || propertyResources != resourceRow)))) {
                endPropertyTable();
            }
            if (propertyRow && sectionOpen && !tableOpen) {
                char propertyTable[64];
                std::snprintf(propertyTable, sizeof(propertyTable), "##properties_%llu_%u",
                    static_cast<unsigned long long>(sectionId), resourceRow?1u:0u);
                const float available = ImGui::GetContentRegionAvail().x;
                propertyDepth = widget.Depth;
                propertyResources = resourceRow;
                const float inset = (12.f + 9.f * widget.Depth) * scale;
                const float extent = inspector ? std::max(1.f, available - inset - 5.f * scale) : 0.f;
                if (inspector) ImGui::SetCursorPosX(inset);
                const bool decorated=widget.Row.Slot!=LeadingSlot::None;
                const int columns = inspector ? (available < 260.f*scale ? 1 : decorated?2:3) : 2;
                tableOpen = ImGui::BeginTable(propertyTable, columns,
                    ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_NoSavedSettings |
                    (inspector ? ImGuiTableFlags_NoPadOuterX | ImGuiTableFlags_BordersInnerH : ImGuiTableFlags_RowBg), {extent, 0});
                if (tableOpen) {
                    ImGui::TableSetupColumn(columns == 1 ? "Property" : "Name",
                        columns == 1 ? ImGuiTableColumnFlags_WidthStretch :
                        inspector ? ImGuiTableColumnFlags_WidthFixed : ImGuiTableColumnFlags_WidthStretch,
                        columns == 1 ? 1.f : resourceRow ? (available<365.f*scale?86.f:110.f)*scale : inspector && decorated ? std::min(extent*.52f,134.f*scale) : inspector ? std::min(extent * .45f,
                            std::max((available<365.f*scale?84.f:93.f)*scale,
                                extent*(available<365.f*scale?.34f:.39f))) : .4f);
                    if (columns >= 2) ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch, .64f);
                    // The trailing column is independent of the field edit target.
                    if (columns == 3) ImGui::TableSetupColumn("##actions", ImGuiTableColumnFlags_WidthFixed,
                        (available<365.f*scale?17.f:20.f)*scale);
                }
            }
            if (inspector && widget.Kind==ToolbarButton && (!toolbarOpen || toolbarDepth!=widget.Depth)) {
                ImGui::SetCursorPosX(8.f*scale);
                const float y=ImGui::GetCursorPosY();
                panel::Band((widget.Depth==1?29.f:32.f)*scale,42);
                ImGui::SetCursorPosY(y+3.f*scale);
                if(widget.Depth==1){ImGui::TextDisabled("组件");ImGui::SameLine();}
            }
            if (widget.Kind == ToolbarButton && toolbarOpen && toolbarDepth == widget.Depth) {
                const float nextWidth = ImGui::CalcTextSize(widget.Content).x + ImGui::GetStyle().FramePadding.x*2;
                const auto* current = ImGui::GetCurrentWindow();
                if (current->DC.CursorPosPrevLine.x + ImGui::GetStyle().ItemSpacing.x + nextWidth <= current->WorkRect.Max.x)
                    ImGui::SameLine();
            }
            toolbarOpen = widget.Kind == ToolbarButton;
            toolbarDepth = widget.Depth;
            if (widget.Kind == Option && optionsOpen)
                ImGui::TableNextColumn();
            if (hierarchy && widget.Kind == TreeNode) {
                if (widget.DragKind == DragEntity) {
                    ++outlineRows;
                    if (widget.Selected) ++outlineSelection;
                }
                if (clipOutline && !ImGui::IsRectVisible({ImGui::GetContentRegionAvail().x, outlineHeight})) {
                    ImGui::Dummy({0.f, outlineHeight});
                    continue;
                }
            }
            ImGui::PushID(static_cast<int>(widget.WindowId >> 32));
            ImGui::PushID(static_cast<int>(widget.WindowId));
            ImGui::PushID(static_cast<int>(info.Stamp.World.Index));
            ImGui::PushID(static_cast<int>(info.Stamp.World.Generation));
            const auto stableId = widget.Kind == TreeNode
                ? widget.Identity : widget.Id;
            ImGui::PushID(static_cast<int>(stableId >> 32));
            ImGui::PushID(static_cast<int>(stableId));
            // Active ImGui input state must not transfer to another entity or owner.
            const bool valueEditor = IsTextEditable(widget.Kind) || widget.Kind == Vec3;
            const std::uint64_t editInstance = valueEditor ? info.Stamp.Instance : 0;
            const std::uint64_t editLow = valueEditor ? widget.TargetLow : 0;
            const std::uint64_t editHigh = valueEditor ? widget.TargetHigh : 0;
            ImGui::PushID(static_cast<int>(editInstance >> 32));
            ImGui::PushID(static_cast<int>(editInstance));
            ImGui::PushID(static_cast<int>(editLow >> 32));
            ImGui::PushID(static_cast<int>(editLow));
            ImGui::PushID(static_cast<int>(editHigh >> 32));
            ImGui::PushID(static_cast<int>(editHigh));
            if (widget.Visual==WidgetVisual::RectPreview) {
                const auto delta=RectPreview(widget.Value,scale,widget.Enabled);
                if(!delta.empty())domain.SubmitText(info.Stamp,widget.WindowId,widget.Id,
                    {delta.data(),static_cast<std::uint32_t>(delta.size())});
            } else if (widget.Kind == Button || widget.Kind == ToolbarButton) {
                if (footerOpen && footerActions++) ImGui::SameLine();
                ImGui::BeginDisabled(!widget.Enabled);
                const bool nav=inspector&&widget.Kind==ToolbarButton;
                if (!nav && widget.Kind==ToolbarButton && widget.Selected) PushFlatButtonStyle(panel::Selection());
                const bool addComponent=inspector && footerOpen && std::string_view(widget.Content)=="添加组件";
                if(inspector && footerOpen && footerActions==1 && (i+1==info.WidgetCount || widgets[i+1].WindowId!=window.Id)){
                    const auto width=ImGui::CalcTextSize(widget.Content).x+(addComponent?33.f:16.f)*scale;
                    ImGui::SetCursorPosX(ImGui::GetCursorPosX()+std::max(0.f,ImGui::GetContentRegionAvail().x-width-7.f*scale));
                }
                const bool clicked=nav?panel::ComponentButton(widget.Content,widget.Depth==1,widget.Selected):
                    ImGui::Button(addComponent?"+   添加组件":widget.Content);
                if(!nav&&widget.Kind==ToolbarButton&&widget.Selected)ImGui::PopStyleColor(3);
                if (clicked)
                    domain.SubmitButton(info.Stamp, widget.WindowId, widget.Id);
                ImGui::EndDisabled();
            } else if (widget.Kind == Heading) {
                sectionOpen = true;
                ImGui::TextUnformatted(widget.Content);
                if (widget.ValueSize)
                    ImGui::TextDisabled("%s", widget.Value);
                ImGui::Separator();
            } else if (widget.Kind == Choice) {
                const bool inlineToggle = window.Layout ==
                    WindowLayout::ListDetail && i + 1 < info.WidgetCount &&
                    widgets[i + 1].WindowId == window.Id &&
                    widgets[i + 1].Kind == Checkbox;
                const float available = ImGui::GetContentRegionAvail().x;
                const float width = std::max(1.f, available -
                    (inlineToggle ? 98.f + ImGui::GetStyle().ItemSpacing.x : 0.f));
                const float line = ImGui::GetTextLineHeight();
                const float height = line * (widget.ValueSize ? 2.f : 1.f) + 18.f;
                const ImVec2 origin = ImGui::GetCursorScreenPos();
                ImGui::BeginDisabled(!widget.Enabled);
                ImGui::InvisibleButton("##choice", {width, height});
                if (ImGui::IsItemClicked())
                    domain.SubmitButton(info.Stamp, widget.WindowId, widget.Id);
                const bool hovered = ImGui::IsItemHovered();
                ImGui::EndDisabled();
                auto* draw = ImGui::GetWindowDrawList();
                const ImVec2 end{origin.x + width, origin.y + height};
                draw->AddRectFilled(origin, end,
                    ImGui::GetColorU32(widget.Selected ? ImGuiCol_HeaderActive :
                        hovered ? ImGuiCol_HeaderHovered : ImGuiCol_FrameBg));
                draw->AddRect(origin, end,
                    ImGui::GetColorU32(widget.Selected ? ImGuiCol_CheckMark :
                        ImGuiCol_Border), 0.f, 0,
                    widget.Selected ? 2.f : 1.f);
                const ImVec2 titleMin{origin.x + 10.f, origin.y + 8.f};
                const ImVec2 titleMax{end.x - 10.f, origin.y + 8.f + line};
                ImGui::RenderTextEllipsis(draw, titleMin, titleMax,
                    titleMax.x, widget.Content, nullptr, nullptr);
                if (widget.ValueSize) {
                    const ImVec2 detailMin{titleMin.x, titleMax.y + 2.f};
                    const ImVec2 detailMax{titleMax.x, detailMin.y + line};
                    ImGui::PushStyleColor(ImGuiCol_Text,
                        ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
                    ImGui::RenderTextEllipsis(draw, detailMin, detailMax,
                        detailMax.x, widget.Value, nullptr, nullptr);
                    ImGui::PopStyleColor();
                }
            } else if (widget.Kind == Checkbox) {
                if (window.Layout == WindowLayout::ListDetail && i > 0 &&
                    widgets[i - 1].WindowId == window.Id &&
                    widgets[i - 1].Kind == Choice)
                    ImGui::SameLine();
                bool selected = widget.Selected;
                if (inspector && tableOpen) {
                    PropertyLabel(widget, true);
                    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 5.f * scale);
                    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2{1.f * scale, 1.f * scale});
                }
                ImGui::BeginDisabled(!widget.Enabled);
                if (ImGui::Checkbox(inspector ? "##marker" : widget.Content, &selected))
                    domain.SubmitButton(info.Stamp, widget.WindowId, widget.Id);
                ImGui::EndDisabled();
                if (inspector && tableOpen) ImGui::PopStyleVar();
            } else if (IsTypedValue(widget.Kind)) {
                if (tableOpen) {
                    PropertyLabel(widget, inspector);
                    if (auto* edit = textEdits.For(info.Stamp, widget)) {
                        ImGui::BeginDisabled(!widget.Enabled);
                        ImGui::SetNextItemWidth(-1);
                        bool changed = false;
                        bool active = false;
                        if (widget.Kind == BooleanField) {
                            if (inspector) {
                                ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 5.f * scale);
                                ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2{1.f * scale, 1.f * scale});
                            }
                            changed = ImGui::Checkbox("##value", &edit->Typed.Boolean);
                            if (inspector) ImGui::PopStyleVar();
                        } else if (widget.Kind == UInt32Field || widget.Kind == UInt64Field) {
                            changed = ImGui::DragScalar("##value",
                                widget.Kind == UInt32Field ? ImGuiDataType_U32 : ImGuiDataType_U64,
                                widget.Kind == UInt32Field ? static_cast<void*>(&edit->Typed.Unsigned32) :
                                    static_cast<void*>(&edit->Typed.Unsigned64), 1.f);
                            active = ImGui::IsItemActive();
                            if (inspector) panel::FocusBorder();
                            NumericCursor();
                        } else {
                            const int count = widget.Kind == VectorField ? 3 : 1;
                            const float gap = ImGui::GetStyle().ItemSpacing.x;
                            const float width = std::max(1.f,
                                (ImGui::GetContentRegionAvail().x - gap * (count - 1)) / count);
                            for (int axis = 0; axis < count; ++axis) {
                                if (axis) ImGui::SameLine();
                                ImGui::PushID(axis);
                                ImGui::SetNextItemWidth(width);
                                if(inspector){ImGui::PushFont(nullptr,10.f*scale);ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,ImVec2{3.f*scale,5.f*scale});}
                                if (inspector && count == 3) {
                                    panel::AxisLabel(axis, width);
                                    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.f);
                                    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 0.f);
                                }
                                changed |= ImGui::DragFloat("##value", &edit->Typed.Floats[axis],
                                    .05f, 0.f, 0.f, "%.6g");
                                if (inspector && count == 3) {
                                    ImGui::PopStyleVar(2);
                                    panel::AxisBorder(width);
                                }
                                active |= ImGui::IsItemActive();
                                if(inspector){ImGui::PopStyleVar();ImGui::PopFont();}
                                if (inspector && count == 1) panel::FocusBorder();
                                NumericCursor();
                                ImGui::PopID();
                            }
                        }
                        edit->Active = active;
                        if (changed) {
                            const auto text = TypedValueText(widget.Kind, edit->Typed);
                            const TextInput value{text.data(), static_cast<std::uint32_t>(text.size())};
                            if (domain.SubmitText(info.Stamp, widget.WindowId, widget.Id, value) == Ok)
                                edit->Published = text;
                        }
                        // Refresh from owner after release, including rejected constraints.
                        if (!active) edit->Published.clear();
                        ImGui::EndDisabled();
                    }
                }
            } else if (widget.Kind == TextField) {
                if (inspector && tableOpen) PropertyLabel(widget, true);
                else ImGui::TextUnformatted(widget.Content);
                if(widget.Visual==WidgetVisual::MultiSelect || widget.Visual==WidgetVisual::AssetChoice) {
                    const bool mask=widget.Visual==WidgetVisual::MultiSelect;
                    ImGui::BeginDisabled(!widget.Enabled);
                    const auto* popup=mask?"##mask":"##pick";
                    const auto* viewport=ImGui::GetWindowViewport();
                    ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign,{0.f,.5f});
                    if(ImGui::Button((std::string(widget.Value)+"###field").c_str(),{-1,0}))
                        ImGui::OpenPopup(popup);
                    ImGui::PopStyleVar();
                    const auto lo=ImGui::GetItemRectMin(),hi=ImGui::GetItemRectMax();
                    const auto& style=ImGui::GetStyle();
                    const float size=ImGui::GetFontSize();
                    ImGui::RenderArrow(ImGui::GetWindowDrawList(),
                        {hi.x-size-style.FramePadding.x,lo.y+style.FramePadding.y},
                        ImGui::GetColorU32(ImGuiCol_Text),ImGuiDir_Down);
                    if(ImGui::IsPopupOpen(popup)){
                        // Keep clicks on the same native viewport near the lower edge.
                        const float pad=style.WindowPadding.x;
                        const auto bottom=viewport->WorkPos.y+viewport->WorkSize.y-pad;
                        const float width=std::min(std::max(hi.x-lo.x,size*14),viewport->WorkSize.x-2*pad);
                        const float x=std::max(viewport->WorkPos.x+pad,
                            std::min(lo.x,viewport->WorkPos.x+viewport->WorkSize.x-pad-width));
                        const float above=lo.y-viewport->WorkPos.y-pad,below=bottom-hi.y;
                        const bool up=below<ImGui::GetFrameHeightWithSpacing()*8 && above>below;
                        ImGui::SetNextWindowPos({x,up?lo.y:hi.y},ImGuiCond_Always,{0,up?1.f:0.f});
                        ImGui::SetNextWindowSizeConstraints({width,0},{width,std::max(size*3,up?above:below)});
                    }
                    if (ImGui::BeginPopup(popup)) {
                        const auto submit=[&](const std::string& text) {
                            domain.SubmitText(info.Stamp,widget.WindowId,widget.Id,
                                {text.data(),static_cast<std::uint32_t>(text.size())});
                        };
                        std::string_view list(widget.Help,widget.HelpSize);
                        if (mask) {
                            const auto action=[&](const char* title,const char* op,bool checked) {
                                if (ImGui::Selectable(title,checked,ImGuiSelectableFlags_NoAutoClosePopups))
                                    submit(op);
                                TraceUiItemForTest(widget.WindowId,widget.Id,title,"option");
                            };
                            action("全部勾选","+",list.starts_with('+') && list.find("\n-")==list.npos);
                            action("全部排除","-",list.starts_with('-') && list.find("\n+")==list.npos);
                            ImGui::Separator();
                        } else {
                            ImGui::TextUnformatted("选择材质");
                            ImGui::Separator();
                        }
                        int n=0;
                        while(!list.empty()) {
                            const auto end=list.find('\n');
                            auto line=list.substr(0,end);
                            bool checked=mask && line.starts_with('+');
                            if(mask && !line.empty())line.remove_prefix(1);
                            if(!line.empty()) {
                                ImGui::PushID(n);
                                const auto label=(mask?std::to_string(n)+": ":"")+std::string(line);
                                if(mask) {
                                    if(ImGui::Checkbox(label.c_str(),&checked))
                                        submit((checked?"+":"-")+std::string(line));
                                } else if(ImGui::Selectable(label.c_str(),line==widget.Value))submit(label);
                                TraceUiItemForTest(widget.WindowId,widget.Id,label.c_str(),"option");
                                ImGui::PopID();++n;
                            }
                            if(end==list.npos)break;
                            list.remove_prefix(end+1);
                        }
                        ImGui::EndPopup();
                    }
                    ImGui::EndDisabled();
                } else if(widget.Visual==WidgetVisual::Select || widget.Visual==WidgetVisual::SelectRequired) {
                    // Options and selected value are copied with the frame.
                    ImGui::BeginDisabled(!widget.Enabled);
                    ImGui::SetNextItemWidth(-1);
                    if(ImGui::BeginCombo("##choice",widget.ValueSize?widget.Value:"默认")) {
                        const auto option=[&](const char* label,std::string_view value) {
                            if(ImGui::Selectable(label,value==widget.Value))
                                domain.SubmitText(info.Stamp,widget.WindowId,widget.Id,
                                    {value.data(),static_cast<std::uint32_t>(value.size())});
                            TraceUiItemForTest(widget.WindowId,widget.Id,label,"option");
                        };
                        if(widget.Visual==WidgetVisual::Select)option("恢复默认","");
                        std::string_view list(widget.Help,widget.HelpSize);
                        while(!list.empty()) {
                            const auto end=list.find('\n');
                            const std::string item(list.substr(0,end));
                            if(!item.empty())option(item.c_str(),item);
                            if(end==list.npos)break;
                            list.remove_prefix(end+1);
                        }
                        ImGui::EndCombo();
                    }
                    ImGui::EndDisabled();
                } else drawTextField(widget,-1);
            } else if (widget.Kind == ResourceReference) {
                const bool main = widget.Visual == WidgetVisual::ResourceMain;
                const bool field = inspector && !main && tableOpen;
                if (field) PropertyLabel(widget, inspector);
                else if (inspector) ImGui::SetCursorPosX((12.f+9.f*widget.Depth)*scale);
                const float width = ImGui::GetContentRegionAvail().x;
                const ImVec2 start=ImGui::GetCursorScreenPos();
                const bool narrow=inspector && ImGui::GetWindowWidth()<365.f*scale;
                const float height=(main?58.f:field?43.f:38.f)*scale;
                ImGui::InvisibleButton("##resource",{width,height});
                const bool previewVisible=ImGui::IsItemVisible();
                const bool hovered=ImGui::IsItemHovered();
                const bool actionGutter=field && ImGui::GetMousePos().x>=start.x+width-22.f*scale;
                if(widget.Enabled && !actionGutter && ImGui::IsItemClicked()) {
                    const auto submitted=domain.SubmitButton(info.Stamp,widget.WindowId,widget.Id);
                    if(submitted==Ok && widget.AssetPreview.Kind==2) {
                        auto path=std::string_view(widget.Help,widget.HelpSize);
                        path=path.substr(0,path.find('#'));
                        if(path.starts_with("Source/Assets/"))path.remove_prefix(14);
                        else if(path.starts_with("Assets/"))path.remove_prefix(7);
                        ProjectAuthorSelection selection{};
                        if(path.ends_with(".material") && !path.starts_with('/') && path.find("..")==path.npos &&
                           path.find_first_of("\\:\n\r")==path.npos && service.ReadProjectAuthorSelection(selection))
                            service.SelectAuthorFile(selection,"Source/Assets/"+std::string(path));
                    }
                }
                if(hovered && widget.Enabled && !actionGutter)ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                auto* draw=ImGui::GetWindowDrawList();
                if(field){
                    draw->AddRectFilled(start,{start.x+width,start.y+height},ImGui::GetColorU32(panel::Gray(27)),3.f*scale);
                    draw->AddRect(start,{start.x+width,start.y+height},ImGui::GetColorU32(panel::Gray(hovered&&widget.Enabled?103:73)),3.f*scale);
                }
                ProjectIconCache::PreviewImage preview{};
                if(previewVisible && widget.AssetPreview.Kind) {
                    const auto& p=widget.AssetPreview;
                    const render::SourcePreviewRequest request{{p.Source,p.CodeGeneration,p.Module.Index,p.Module.Generation,p.World.Index,p.World.Generation},
                        static_cast<render::SourcePreviewKind>(p.Kind),p.MaterialIndex,p.Orientation};
                    preview=icons.RenderedPreview(device,previewApi,previewInstance,request);
                } else if(previewVisible) preview=icons.Preview(device,std::string_view(widget.Value,widget.ValueSize));
                const float size=(main?48.f:field?(narrow?29.f:34.f):30.f)*scale;
                const ImVec2 image{start.x+(field?4.f*scale:0),start.y+(height-size)*.5f};
                draw->AddRectFilled(image,{image.x+size,image.y+size},ImGui::GetColorU32(panel::Gray(27)),3.f*scale);
                if(preview.Texture){
                    const auto fit=FitImage(size,size,preview.Width,preview.Height);
                    draw->AddImage(ImTextureRef(static_cast<ImTextureID>(reinterpret_cast<std::uintptr_t>(preview.Texture))),
                        {image.x+fit.X,image.y+fit.Y},{image.x+fit.X+fit.Width,image.y+fit.Y+fit.Height});
                } else panel::Cube(draw,{image.x+(size-18.f*scale)*.5f,image.y+(size-18.f*scale)*.5f},18.f*scale,ImGui::GetColorU32(panel::Gray(120)));
                draw->AddRect(image,{image.x+size,image.y+size},ImGui::GetColorU32(panel::Gray(72)),3.f*scale);
                std::string title=widget.Content,sub=widget.Value;
                if(field){
                    title=widget.AssetPreview.Kind?widget.Value:std::filesystem::path(widget.Value).filename().string();
                    if(title.empty())title="未绑定";
                    // Preview kind is owner-provided. File classification is
                    // only a display fallback for ordinary file references.
                    const auto kind=ProjectIconFor({widget.Value,title,DirectoryPanelEntryKind::File});
                    sub=widget.AssetPreview.Kind==1?"Mesh":widget.AssetPreview.Kind==2?"Material":
                        kind==ProjectIconKind::Texture?"Texture":kind==ProjectIconKind::Model?"Mesh":
                        kind==ProjectIconKind::Material?"Material":"Resource";
                }
                const float x=image.x+size+(main?8.f:6.f)*scale;
                ImGui::PushFont(nullptr,(main?12.f:11.f)*scale);
                panel::Ellipsis(draw,{x,start.y+6.f*scale},{start.x+width-(main?46.f:field?23.f:4.f)*scale,start.y+23.f*scale},title.c_str(),panel::Gray(210));
                ImGui::PopFont();
                ImGui::PushFont(nullptr,9.f*scale);
                panel::Ellipsis(draw,{x,start.y+22.f*scale},{start.x+width-(field?23.f:4.f)*scale,start.y+34.f*scale},sub.c_str(),panel::Gray(133));
                if(main && widget.AssetPreview.Kind){
                    const bool valid=preview.SourceChecked && preview.SourceStatus==render::Status::Ok;
                    const bool missing=preview.SourceChecked && (preview.SourceStatus==render::Status::NotFound || preview.SourceStatus==render::Status::Invalid);
                    const char* status=valid?"资源有效":missing?"资源已失效":preview.SourceChecked&&preview.SourceStatus==render::Status::DeviceFailed?"预览不可用":"等待资源校验";
                    const auto color=valid?ImVec4{.57f,.72f,.59f,1}:missing?ImVec4{.90f,.48f,.48f,1}:ImVec4{.68f,.61f,.45f,1};
                    draw->AddCircleFilled({x+3.f*scale,start.y+43.f*scale},2.5f*scale,ImGui::GetColorU32(color));
                    draw->AddText({x+10.f*scale,start.y+38.f*scale},ImGui::GetColorU32(color),status);
                }
                ImGui::PopFont();
                // Real authoring/locate transactions are not yet exposed. Keep
                // their reference-shaped affordances visibly unavailable.
                const float actionX=main?start.x+width-44.f*scale:x;
                const float actionY=main?start.y+18.f*scale:start.y+(narrow?30.f:36.f)*scale;
                if(field){
                    const ImVec2 picker{start.x+width-12.f*scale,start.y+11.f*scale};
                    const auto disabled=ImGui::GetColorU32(panel::Gray(100));
                    draw->AddCircle(picker,4.f*scale,disabled,16,scale);
                    draw->AddCircleFilled(picker,1.1f*scale,disabled);
                    panel::Icon(draw,panel::Glyph::Search,{picker.x-5.f*scale,start.y+26.f*scale},10.f*scale,disabled);
                }else{
                    panel::Icon(draw,panel::Glyph::Folder,{actionX,actionY},12.f*scale,ImGui::GetColorU32(panel::Gray(104)));
                    panel::Icon(draw,panel::Glyph::More,{actionX+22.f*scale,actionY},12.f*scale,ImGui::GetColorU32(panel::Gray(104)));
                }
                if(hovered){
                    ImGui::BeginTooltip();ImGui::TextUnformatted(title.c_str());ImGui::TextDisabled("%s",widget.Value);
                    ImGui::TextDisabled("%s",actionGutter?"资源选择与定位暂不可用":widget.HelpSize?widget.Help:widget.Enabled?"单击查看详情":"只读资源引用");
                    if(widget.AssetPreview.Kind && !preview.Texture)ImGui::TextDisabled("缩略图等待 Render 就绪");
                    ImGui::EndTooltip();
                }
                if(!field) ImGui::SetCursorPosX(0);
            } else if (widget.Kind == Preview) {
                const float width = std::max(1.f, ImGui::GetContentRegionAvail().x);
                constexpr float height = 106.f;
                const ImVec2 origin = ImGui::GetCursorScreenPos();
                ImGui::BeginDisabled(!widget.Enabled);
                ImGui::InvisibleButton("##preview", ImVec2(width, height));
                const bool previewVisible = ImGui::IsItemVisible();
                if (ImGui::IsItemClicked())
                    domain.SubmitButton(info.Stamp, widget.WindowId, widget.Id);
                const bool hovered = ImGui::IsItemHovered();
                ImGui::EndDisabled();
                auto* draw = ImGui::GetWindowDrawList();
                const ImVec2 end{origin.x + width, origin.y + height};
                draw->AddRectFilled(origin, end,
                    ImGui::GetColorU32(widget.Selected ? ImGuiCol_Header :
                        hovered ? ImGuiCol_HeaderHovered : ImGuiCol_FrameBg));
                draw->AddRect(origin, end,
                    ImGui::GetColorU32(widget.Selected ? ImGuiCol_CheckMark :
                        ImGuiCol_Border), 4.f, 0,
                    widget.Selected ? 2.f : 1.f);
                const float imageWidth = std::min(152.f, width * .38f);
                const ImVec2 imageMin{origin.x + 8.f, origin.y + 8.f};
                const ImVec2 imageEnd{imageMin.x + imageWidth, origin.y + 98.f};
                draw->AddRectFilled(imageMin, imageEnd,
                    ImGui::GetColorU32(ImGuiCol_FrameBg));
                if (const auto image = previewVisible ? icons.Preview(device,
                        std::string_view(widget.Value, widget.ValueSize)) : ProjectIconCache::PreviewImage{}; image.Texture) {
                    const auto fit = FitImage(imageWidth, imageEnd.y - imageMin.y,
                                               image.Width, image.Height);
                    const ImVec2 fittedMin{imageMin.x + fit.X, imageMin.y + fit.Y};
                    draw->AddImage(ImTextureRef(static_cast<ImTextureID>(
                        reinterpret_cast<std::uintptr_t>(image.Texture))),
                        fittedMin, {fittedMin.x + fit.Width, fittedMin.y + fit.Height});
                } else {
                    const char* label = "No preview";
                    const auto size = ImGui::CalcTextSize(label);
                    draw->AddText(ImVec2(imageMin.x +
                        (imageWidth - size.x) * .5f, origin.y + 45.f),
                        ImGui::GetColorU32(ImGuiCol_TextDisabled), label);
                }
                draw->AddRect(imageMin, imageEnd,
                    ImGui::GetColorU32(ImGuiCol_Border));
                const ImVec2 titleMin{imageEnd.x + 12.f, origin.y + 20.f};
                const ImVec2 titleMax{end.x - 10.f,
                                      origin.y + 20.f + ImGui::GetTextLineHeight()};
                ImGui::RenderTextEllipsis(draw, titleMin, titleMax,
                    titleMax.x, widget.Content, nullptr, nullptr);
            } else if (widget.Kind == Image) {
                const float width = std::max(1.f, ImGui::GetContentRegionAvail().x);
                const float height = std::min(width / 1.64f, 240.f);
                const ImVec2 origin = ImGui::GetCursorScreenPos();
                ImGui::Dummy({width, height});
                const bool previewVisible = ImGui::IsItemVisible();
                const ImVec2 end{origin.x + width, origin.y + height};
                auto* draw = ImGui::GetWindowDrawList();
                draw->AddRectFilled(origin, end,
                    ImGui::GetColorU32(ImGuiCol_FrameBg), 4.f);
                if (const auto image = previewVisible ? icons.Preview(device,
                        std::string_view(widget.Value, widget.ValueSize)) : ProjectIconCache::PreviewImage{}; image.Texture) {
                    const auto fit = FitImage(width, height, image.Width, image.Height);
                    const ImVec2 fittedMin{origin.x + fit.X, origin.y + fit.Y};
                    draw->AddImage(ImTextureRef(static_cast<ImTextureID>(
                        reinterpret_cast<std::uintptr_t>(image.Texture))),
                        fittedMin, {fittedMin.x + fit.Width, fittedMin.y + fit.Height});
                } else {
                    const ImVec2 size = ImGui::CalcTextSize(widget.Content);
                    draw->AddText({origin.x + std::max(0.f, (width - size.x) * .5f),
                        origin.y + (height - size.y) * .5f},
                        ImGui::GetColorU32(ImGuiCol_TextDisabled), widget.Content);
                }
                draw->AddRect(origin, end,
                    ImGui::GetColorU32(ImGuiCol_Border), 4.f);
            } else if (widget.Kind == Option) {
                const float width = std::max(1.f, ImGui::GetContentRegionAvail().x);
                constexpr float height = 56.f;
                const ImVec2 origin = ImGui::GetCursorScreenPos();
                ImGui::BeginDisabled(!widget.Enabled);
                ImGui::InvisibleButton("##option", {width, height});
                if (ImGui::IsItemClicked())
                    domain.SubmitButton(info.Stamp, widget.WindowId, widget.Id);
                const bool hovered = ImGui::IsItemHovered();
                ImGui::EndDisabled();
                auto* draw = ImGui::GetWindowDrawList();
                const ImVec2 end{origin.x + width, origin.y + height};
                draw->AddRectFilled(origin, end,
                    ImGui::GetColorU32(widget.Selected ? ImGuiCol_Header :
                        hovered ? ImGuiCol_HeaderHovered : ImGuiCol_FrameBg), 4.f);
                draw->AddRect(origin, end,
                    ImGui::GetColorU32(widget.Selected ? ImGuiCol_CheckMark :
                        ImGuiCol_Border), 4.f);
                const ImVec2 checkMin{origin.x + 11.f, origin.y + 20.f};
                const ImVec2 checkMax{checkMin.x + 15.f, checkMin.y + 15.f};
                draw->AddRect(checkMin, checkMax,
                    ImGui::GetColorU32(widget.Selected ? ImGuiCol_CheckMark :
                        ImGuiCol_Border), 2.f);
                if (widget.Selected)
                    draw->AddCircleFilled({checkMin.x + 7.5f, checkMin.y + 7.5f},
                        4.f, ImGui::GetColorU32(ImGuiCol_CheckMark));
                const float line = ImGui::GetTextLineHeight();
                const ImVec2 titleMin{checkMax.x + 10.f, origin.y + 9.f};
                const ImVec2 titleMax{end.x - 8.f, titleMin.y + line};
                ImGui::RenderTextEllipsis(draw, titleMin, titleMax,
                    titleMax.x, widget.Content, nullptr, nullptr);
                if (widget.ValueSize) {
                    const ImVec2 detailMin{titleMin.x, titleMax.y + 2.f};
                    const ImVec2 detailMax{titleMax.x, detailMin.y + line};
                    ImGui::PushStyleColor(ImGuiCol_Text,
                        ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
                    ImGui::RenderTextEllipsis(draw, detailMin, detailMax,
                        detailMax.x, widget.Value, nullptr, nullptr);
                    ImGui::PopStyleColor();
                }
            } else if (widget.Kind == TreeNode) {
                const auto depth = baseDepth == std::numeric_limits<std::uint32_t>::max()
                    ? 0u : std::min(widget.Depth - baseDepth, 12u);
                const float levelStep = hierarchy ? panel::IndentWidth * scale :
                    ImGui::GetStyle().IndentSpacing;
                const float indent = depth * levelStep;
                const auto rowOrigin = ImGui::GetCursorScreenPos();
                const float rowHeight = hierarchy ? panel::OutlineRowHeight * scale : ImGui::GetTextLineHeight()+9.f*scale;
                const float rowPaddingY = (rowHeight-ImGui::GetTextLineHeight())*.5f;
                const bool sceneRow=hierarchy && widget.Icon==WidgetIcon::Scene;
                const bool prefabRow=hierarchy && widget.Icon==WidgetIcon::Prefab;
                const bool worldRow=hierarchy && !sceneRow && depth==0 && widget.DragKind!=DragEntity;
                const auto selectedInk=panel::Gray(238);
                const auto prefabInk=ImVec4{.55f,.8f,1.f,1.f};
                if(hierarchy) {
                    const float rowWidth=ImGui::GetContentRegionAvail().x;
                    auto* draw=ImGui::GetWindowDrawList();
                    const auto bg=widget.Selected?ImGui::GetColorU32(panel::Selection()):
                        prefabRow?IM_COL32(45,77,102,255):(worldRow || sceneRow)?IM_COL32(54,59,67,255):
                        ImGui::GetColorU32(panel::Gray(outlineRows%2?34:37));
                    draw->AddRectFilled(rowOrigin,{rowOrigin.x+rowWidth,rowOrigin.y+rowHeight},bg);
                    draw->AddRectFilled(rowOrigin,{rowOrigin.x+gutterWidth,rowOrigin.y+rowHeight},
                        widget.Selected?IM_COL32(48,35,38,255):prefabRow?IM_COL32(31,41,48,255):ImGui::GetColorU32(panel::Gray(outlineRows%2?27:30)));
                }
                const bool sceneControls = hierarchy && (widget.SceneFlags & SceneControls);
                const bool relationshipWarning = hierarchy && (widget.SceneFlags & HierarchyWithoutTransform);
                const ImVec4 warningText{1.f, 181.f/255.f, 46.f/255.f, 1.f};
                if (sceneControls) {
                    const float size = panel::OutlineControlWidth * scale;
                    const float height = rowHeight;
                    auto* draw = ImGui::GetWindowDrawList();
                    const ImVec2 rowEnd{rowOrigin.x + ImGui::GetContentRegionAvail().x,
                                         rowOrigin.y + height};
                    const bool rowHovered = ImGui::IsWindowHovered() &&
                        ImGui::IsMouseHoveringRect(rowOrigin, rowEnd);
                    ImGui::SetCursorScreenPos({rowOrigin.x + panel::OutlineSelectionBar * scale, rowOrigin.y});
                    for (int control = 0; control < 2; ++control) {
                        if (control) ImGui::SameLine(0, 0);
                        const auto origin = ImGui::GetCursorScreenPos();
                        const bool off = (widget.SceneFlags & (control ? SceneUnpickable : SceneHidden)) != 0;
                        ImGui::BeginDisabled(!widget.Enabled);
                        if (ImGui::InvisibleButton(control ? "##scene_pick" : "##scene_visibility", {size, height}))
                            domain.SubmitTreeSceneAction(info.Stamp, widget.WindowId, widget.Id,
                                control ? ButtonEvent::Action::ToggleScenePicking : ButtonEvent::Action::ToggleSceneVisibility);
                        const bool hovered = ImGui::IsItemHovered();
                        if (inputProbe && std::strcmp(widget.Content, "Player") == 0) {
                            (control ? inputProbe->PlayerHand : inputProbe->PlayerEye) =
                                {origin.x + size*.5f, origin.y + height*.5f};
                            inputProbe->PlayerSceneFlags = widget.SceneFlags;
                        }
                        const bool focused = ImGui::IsItemFocused();
                        if (hovered || focused)
                            draw->AddRectFilled(origin, {origin.x + size, origin.y + height},
                                ImGui::GetColorU32(panel::Gray(36)));
                        if (focused)
                            draw->AddRect(origin, {origin.x + size, origin.y + height},
                                ImGui::GetColorU32(ImGuiCol_CheckMark));
                        const auto color = ImGui::GetColorU32(off ? ImVec4{1.f,.275f,.333f,1.f} :
                            panel::Gray(hovered || focused ? 235 : 133));
                        const ImVec2 center{origin.x + size * .5f, origin.y + height * .5f};
                        // Default states stay quiet; reveal on row hover or keyboard focus.
                        if (off || rowHovered || hovered || focused) {
                            if (control) {
                                const ImVec2 points[]{{center.x-5*scale,center.y-1*scale},
                                    {center.x-3*scale,center.y+4*scale},{center.x+3*scale,center.y+4*scale},
                                    {center.x+5*scale,center.y-3*scale},{center.x+3*scale,center.y-3*scale},
                                    {center.x+2*scale,center.y-6*scale},{center.x,center.y-6*scale},
                                    {center.x,center.y},{center.x-3*scale,center.y-2*scale}};
                                draw->AddPolyline(points, 9, color, ImDrawFlags_Closed, scale);
                            } else {
                                draw->PathLineTo({center.x-6*scale,center.y});
                                draw->PathBezierCubicCurveTo({center.x-2*scale,center.y-5*scale},
                                    {center.x+2*scale,center.y-5*scale},{center.x+6*scale,center.y});
                                draw->PathBezierCubicCurveTo({center.x+2*scale,center.y+5*scale},
                                    {center.x-2*scale,center.y+5*scale},{center.x-6*scale,center.y});
                                draw->PathStroke(color, ImDrawFlags_Closed, scale);
                                draw->AddCircleFilled(center, 2*scale, color);
                            }
                            if (off) draw->AddLine({center.x-6*scale,center.y+6*scale},
                                {center.x+6*scale,center.y-6*scale}, color, 1.5f*scale);
                        }
                        if (hovered) ImGui::SetTooltip("%s", control ?
                            (off ? "Allow World view picking" : "Disable World view picking") :
                            (off ? "Show in World view (Game unaffected)" : "Hide in World view (Game unaffected)"));
                        ImGui::EndDisabled();
                    }
                    ImGui::SameLine(0, 2.f*scale);
                }
                if (!hierarchy) ImGui::Indent(indent);
                if (hierarchy) ImGui::SetCursorScreenPos({rowOrigin.x+gutterWidth+2.f*scale+indent, rowOrigin.y});
                ImGui::SetNextItemOpen(widget.Expanded, ImGuiCond_Always);
                auto flags = ImGuiTreeNodeFlags_OpenOnArrow |
                    ImGuiTreeNodeFlags_SpanAvailWidth |
                    ImGuiTreeNodeFlags_FramePadding |
                    ImGuiTreeNodeFlags_NoTreePushOnOpen;
                if (!widget.HasChildren) flags |= ImGuiTreeNodeFlags_Leaf;
                if (widget.Selected) flags |= ImGuiTreeNodeFlags_Selected;
                const auto origin = ImGui::GetCursorScreenPos();
                ImGui::BeginDisabled(!widget.Enabled);
                if (hierarchy) {
                    // Match the native arrow hit region to the drawn 10px slot.
                    // Text and icons are drawn at the regular font size below.
                    ImGui::PushFont(nullptr,10.f*scale);
                    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2{0,(rowHeight-10.f*scale)*.5f});
                    // TreeNodeBehavior keeps keyboard focus and arrow/body actions distinct.
                    // Preserve ImGui keyboard/arrow hit testing, then draw the
                    // copied tree row with a consistent arrow slot and icon.
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4{0,0,0,0});
                    ImGui::PushStyleColor(ImGuiCol_Header,ImVec4{0,0,0,0});
                    ImGui::PushStyleColor(ImGuiCol_HeaderActive,ImVec4{1,1,1,.08f});
                    ImGui::PushStyleColor(ImGuiCol_HeaderHovered,ImVec4{1,1,1,.055f});
                    ImGui::TreeNodeEx("##entity", flags);
                    ImGui::PopStyleColor(4);
                    ImGui::PopStyleVar();
                    ImGui::PopFont();
                    const auto high = ImGui::GetItemRectMax();
                    auto* draw = ImGui::GetWindowDrawList();
                    if (widget.Selected)
                        draw->AddRectFilled({ImGui::GetWindowPos().x, origin.y},
                            {ImGui::GetWindowPos().x+panel::OutlineSelectionBar*scale, high.y}, ImGui::GetColorU32(tone::Accent));
                    const float arrowY = origin.y + rowHeight*.5f;
                    if (widget.HasChildren) {
                        const auto foldLabel=std::string("Fold:")+widget.Content;
                        TraceUiRectForTest(widget.WindowId,widget.Id,
                            {origin.x,origin.y},{origin.x+10.f*scale,high.y},foldLabel.c_str());
                        const auto arrow = ImGui::GetColorU32(panel::Gray(174));
                        if (widget.Expanded) draw->AddTriangleFilled({origin.x,arrowY-3.f*scale},
                            {origin.x+10.f*scale,arrowY-3.f*scale},{origin.x+5.f*scale,arrowY+4.f*scale},arrow);
                        else draw->AddTriangleFilled({origin.x+2.f*scale,arrowY-5.f*scale},
                            {origin.x+2.f*scale,arrowY+5.f*scale},{origin.x+9.f*scale,arrowY},arrow);
                    }
                    const ImVec2 icon{origin.x+12.f*scale, origin.y+(rowHeight-13.f*scale)*.5f};
                    const auto iconColor=ImGui::GetColorU32(prefabRow?prefabInk:widget.Selected?selectedInk:panel::Gray(179));
                    panel::ObjectIcon(draw,(worldRow || sceneRow)?WidgetIcon::World:widget.Icon,icon,13.f*scale,iconColor);
                    if (relationshipWarning) draw->AddRect({icon.x-2.f*scale,icon.y-2.f*scale},
                        {icon.x+15.f*scale,icon.y+15.f*scale},ImGui::GetColorU32(warningText),2.f*scale,0,scale);
                    const float labelX = origin.x + 28.f*scale;
                    const float labelEnd=showType?typeX-5.f*scale:high.x-5.f*scale;
                    if(showType) {
                        draw->AddLine({typeX,origin.y+4*scale},{typeX,high.y-4*scale},IM_COL32(23,23,23,155));
                        ImGui::PushFont(nullptr,10.5f*scale);
                        const float typeY = origin.y + (rowHeight - ImGui::GetTextLineHeight()) * .5f;
                        panel::Ellipsis(draw,{typeX+6.f*scale,typeY},{high.x-3.f*scale,high.y},
                            sceneRow?"Scene":prefabRow?"Prefab":worldRow?"世界场景":"Entity",
                            widget.Selected?panel::Gray(213):prefabRow?prefabInk:panel::Gray(157));
                        ImGui::PopFont();
                    }
                    std::string rootTitle;
                    if(worldRow && widget.Icon==WidgetIcon::World && widget.ValueSize)
                        rootTitle=std::string(widget.Content)+"（"+widget.Value+"）";
                    panel::Ellipsis(draw,{labelX,origin.y+rowPaddingY},{labelEnd,high.y},
                        rootTitle.empty()?widget.Content:rootTitle.c_str(),widget.Selected?selectedInk:prefabRow?prefabInk:panel::Gray(211));
                    if (ImGui::IsItemHovered()) {
                        ImGui::BeginTooltip();
                        ImGui::TextUnformatted(widget.Content);
                        const bool entityRow=widget.DragKind==DragEntity;
                        if (widget.ValueSize) ImGui::TextDisabled("%s", widget.Value);
                        if(entityRow)ImGui::TextDisabled("World %u / %u · Entity %u / %u",
                            info.Stamp.World.Index, info.Stamp.World.Generation,
                            static_cast<unsigned>(widget.Identity >> 32),
                            static_cast<unsigned>(widget.Identity));
                        if (relationshipWarning) ImGui::TextColored(warningText, "No local Transform.");
                        ImGui::EndTooltip();
                    }
                } else ImGui::TreeNodeEx(widget.Content, flags);
                if (inputProbe && std::strcmp(widget.Content, "Player") == 0) {
                    const auto low = ImGui::GetItemRectMin();
                    const auto high = ImGui::GetItemRectMax();
                    inputProbe->Player = {(low.x + high.x) * .5f,
                                          (low.y + high.y) * .5f};
                    inputProbe->PlayerSelected = widget.Selected;
                }
                if (inputProbe &&
                    std::strcmp(widget.Content, "Environment 1") == 0) {
                    const auto low = ImGui::GetItemRectMin();
                    const auto high = ImGui::GetItemRectMax();
                    inputProbe->Environment = {(low.x + high.x) * .5f,
                        (low.y + high.y) * .5f};
                    inputProbe->EnvironmentSelected = widget.Selected;
                }
                if (ImGui::IsItemToggledOpen())
                    domain.SubmitTreeToggle(info.Stamp, widget.WindowId, widget.Id);
                else if (widget.DragKind ? [&] {
                    const auto& io = ImGui::GetIO();
                    const ImRect item(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
                    // Dragging an entity into an Inspector must keep the
                    // inspected entity selected. A click selects on release.
                    return ImGui::IsMouseReleased(ImGuiMouseButton_Left) &&
                        ImGui::IsItemHovered() && item.Contains(io.MouseClickedPos[0]) &&
                        io.MouseDragMaxDistanceSqr[0] < io.MouseDragThreshold * io.MouseDragThreshold &&
                        (!widget.HasChildren || io.MouseClickedPos[0].x >= origin.x +
                            (hierarchy ? 10.f : 18.f) * scale);
                }() : ImGui::IsItemClicked()) {
                    service.ClearProjectSelection();
                    const auto submitted = domain.SubmitButton(info.Stamp, widget.WindowId, widget.Id);
                    if (const auto* path = std::getenv("TYE_TEST_STAGE2_SCENE_CONTROLS_TRACE"))
                        if (auto* trace = std::fopen(path, "a")) {
                            std::fprintf(trace, "tree_click %llu %llu %u %s\n",
                                static_cast<unsigned long long>(info.Stamp.Revision),
                                static_cast<unsigned long long>(widget.Id), submitted, widget.Content);
                            std::fclose(trace);
                        }
                }
                ImGui::EndDisabled();
                if (hierarchy && widget.DragKind == DragEntity) {
                    if (widget.Enabled && ImGui::IsItemHovered() && ImGui::IsMouseReleased(ImGuiMouseButton_Right)) {
                        // Right-click selects the entity first. The project
                        // publishes the target-specific menu on the next frame.
                        service.ClearProjectSelection();
                        domain.SubmitButton(info.Stamp, widget.WindowId, widget.Id);
                        ImGui::OpenPopup("##entity-context");
                    }
                    if (ImGui::IsPopupOpen("##entity-context")) {
                        auto* viewport = ImGui::GetWindowViewport();
                        auto anchor = ImGui::GetIO().MouseClickedPos[ImGuiMouseButton_Right];
                        anchor.x = std::min(anchor.x, viewport->Pos.x + std::max(0.f, viewport->Size.x-218.f*scale));
                        anchor.y = std::min(anchor.y, viewport->Pos.y + std::max(0.f, viewport->Size.y-164.f*scale));
                        ImGui::SetNextWindowViewport(viewport->ID);
                        ImGui::SetNextWindowPos(anchor, ImGuiCond_Appearing);
                    }
                    if (ImGui::BeginPopup("##entity-context")) {
                        for (const auto& action : widgets) {
                            if (action.WindowId != window.Id ||
                                action.Kind != ContextAction ||
                                (!action.TargetLow && !action.TargetHigh) ||
                                action.TargetLow != widget.DragLow ||
                                action.TargetHigh != widget.DragHigh)
                                continue;
                            if (ImGui::MenuItem(action.Content, nullptr, false, action.Enabled))
                                domain.SubmitButton(info.Stamp, action.WindowId, action.Id);
                            TraceUiItemForTest(action.WindowId, action.Id,
                                action.Content, action.Enabled ? "enabled" : "disabled");
                        }
                        ImGui::EndPopup();
                    }
                }
                if (!hierarchy) ImGui::Unindent(indent);
            } else if (widget.Kind == Section) {
                sectionId = widget.Id;
                ImGui::SetNextItemOpen(widget.Expanded, ImGuiCond_Once);
                if (inspector) {
                    ImGui::SetCursorPosX(widget.Depth ? (12.f + 9.f * (widget.Depth - 1)) * scale : 0.f);
                    sectionOpen = panel::Section(widget.Content, widget.Depth != 0, widget.Icon, widget.Value);
                    propertySections.emplace_back(widget.Depth, sectionOpen);
                    ImGui::SetCursorPosX(0);
                } else sectionOpen = ImGui::CollapsingHeader(widget.Content, ImGuiTreeNodeFlags_None);
            } else if (widget.Kind == Property) {
                if (sectionOpen && tableOpen) {
                    PropertyLabel(widget, inspector);
                    panel::ReadonlyValue(widget);
                    if(widget.Visual==WidgetVisual::LinearRgbBar || widget.Visual==WidgetVisual::LinearRgbaBar){
                        const std::string probe="Color disclosure:"+std::string(widget.Content);
                        TraceUiItemForTest(widget.WindowId,widget.Id^(1ull<<63),probe.c_str(),
                            ImGui::GetStateStorage()->GetBool(ImGui::GetID("##color-expanded"),false)?"expanded":"collapsed");
                    }
                }
            } else if (widget.Kind == Vec3) {
                if (sectionOpen && tableOpen) {
                    PropertyLabel(widget, inspector);
                    if (auto* edit = numericEdits.For(info.Stamp, widget)) {
                        ImGui::BeginDisabled(!widget.Enabled);
                        const float spacing = ImGui::GetStyle().ItemSpacing.x;
                        const float width = std::max(1.f,
                            (ImGui::GetContentRegionAvail().x - spacing * 2.f) / 3.f);
                        bool commit = false;
                        bool active = false;
                        bool dragged = false;
                        for (int axis = 0; axis < 3; ++axis) {
                            if (axis) ImGui::SameLine();
                            ImGui::PushID(axis);
                            ImGui::SetNextItemWidth(width);
                            if (inspector) {
                                ImGui::PushFont(nullptr,10.f*scale);
                                ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,ImVec2{3.f*scale,5.f*scale});
                                panel::AxisLabel(axis, width);
                                ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.f);
                                ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 0.f);
                            }
                            if (ImGui::DragFloat("##value", &edit->Values[axis],
                                    .05f, 0.f, 0.f, "%.6g")) {
                                edit->Dirty = true;
                                dragged |= ImGui::IsMouseDragging(
                                    ImGuiMouseButton_Left);
                            }
                            NumericCursor();
                            if (inspector) {
                                ImGui::PopStyleVar(3);ImGui::PopFont();
                                panel::AxisBorder(width);
                            }
                            if (inputProbe && axis == 0 &&
                                (std::strcmp(widget.Content, "Position") == 0 || std::strcmp(widget.Content,"位置 · Local")==0)) {
                                const auto low = ImGui::GetItemRectMin();
                                const auto high = ImGui::GetItemRectMax();
                                inputProbe->PositionX = {
                                    (low.x + high.x) * .5f,
                                    (low.y + high.y) * .5f};
                                inputProbe->PositionActive = ImGui::IsItemActive();
                                inputProbe->PositionValue = widget.Numeric.X;
                            }
                            commit |= edit->Dirty &&
                                (ImGui::IsItemDeactivatedAfterEdit() ||
                                 (ImGui::IsItemFocused() &&
                                  ImGui::IsKeyPressed(ImGuiKey_Enter)));
                            active |= ImGui::IsItemActive();
                            ImGui::PopID();
                        }
                        if (commit || dragged) {
                            const Vec3Value value{edit->Values[0],
                                edit->Values[1], edit->Values[2]};
                            if (domain.SubmitVec3(info.Stamp, widget.WindowId,
                                    widget.Id, value) == Ok && commit)
                                edit->Initialized = false;
                        } else if (!active) {
                            edit->Initialized = false;
                        }
                        ImGui::EndDisabled();
                    }
                }
            } else if (sectionOpen) {
                if (hierarchy && widget.Kind == Text && (widget.DropKinds & DragEntity)) {
                    const auto origin = ImGui::GetCursorScreenPos();
                    const auto width = std::max(1.f, ImGui::GetContentRegionAvail().x);
                    ImGui::InvisibleButton("##outline-root", {width, ImGui::GetTextLineHeight()+14.f*scale});
                    ImGui::GetWindowDrawList()->AddText({origin.x+12.f*scale, origin.y+7.f*scale},
                        ImGui::GetColorU32(ImGuiCol_TextDisabled), widget.Content);
                } else if (hierarchy) {
                    ImGui::SetCursorPosX(12.f*scale);
                    ImGui::SetCursorPosY(ImGui::GetCursorPosY()+7.f*scale);
                    ImGui::TextDisabled("%s", widget.Content);
                    ImGui::SetCursorPosY(ImGui::GetCursorPosY()+7.f*scale);
                    ImGui::SetCursorPosX(0);
                    // Empty hierarchies can end with this text row. Submit the
                    // padding extent instead of leaving SetCursorPos pending.
                    ImGui::Dummy({0, 0});
                } else if (inspector) {
                    ImGui::SetCursorPosX((12.f + 9.f * widget.Depth) * scale);
                    ImGui::PushTextWrapPos(ImGui::GetWindowContentRegionMax().x - 9.f * scale);
                    if(widget.Visual==WidgetVisual::Note){
                        ImGui::PushFont(nullptr,9.f*scale);ImGui::PushStyleColor(ImGuiCol_Text,panel::Gray(140));
                        ImGui::SetCursorPosY(ImGui::GetCursorPosY()+4.f*scale);
                    }
                    ImGui::TextWrapped("%s", widget.Content);
                    if(widget.Visual==WidgetVisual::Note){ImGui::PopStyleColor();ImGui::PopFont();ImGui::SetCursorPosY(ImGui::GetCursorPosY()+6.f*scale);}
                    ImGui::PopTextWrapPos();
                    ImGui::SetCursorPosX(0);
                } else ImGui::TextWrapped("%s", widget.Content);
            }
            // A collapsed section still has a visible, clickable header.
            if (sectionOpen || widget.Kind == Section)
                TraceUiItemForTest(widget.WindowId, widget.Id, widget.Content, widget.Value);
            if(sectionOpen && widget.Enabled && widget.DragKind && ImGui::BeginDragDropSource()) {
                DragPayload payload{};payload.Kind=widget.DragKind;payload.Source=info.Stamp;
                payload.Low=widget.DragLow;payload.High=widget.DragHigh;
                ImGui::SetDragDropPayload("TYE_EDITOR_DATA",&payload,sizeof(payload));
                ImGui::TextUnformatted(widget.Content);ImGui::EndDragDropSource();
            }
            if(sectionOpen && widget.Enabled && widget.DropKinds && ImGui::BeginDragDropTarget()) {
                const auto* pending=ImGui::GetDragDropPayload();
                if(pending && pending->IsDataType("TYE_EDITOR_DATA") && pending->DataSize==sizeof(DragPayload)) {
                    const auto* payload=static_cast<const DragPayload*>(pending->Data);
                    if((widget.DropKinds & payload->Kind) && ImGui::AcceptDragDropPayload("TYE_EDITOR_DATA"))
                        domain.SubmitDrop(info.Stamp,widget.WindowId,widget.Id,payload);
                }
                ImGui::EndDragDropTarget();
            }
            if(hasPropertyTools && sectionOpen && propertyRow && tableOpen &&
                ImGui::TableGetColumnCount()==3 && ImGui::TableSetColumnIndex(2)){
                const bool marked=favorite(widget.Id);
                const auto p=ImGui::GetCursorScreenPos();
                ImGui::SetCursorPosY(ImGui::GetCursorPosY()+2.f*scale);
                if(ImGui::InvisibleButton("##star-property",{17.f*scale,17.f*scale},ImGuiButtonFlags_EnableNav)){
                    if(marked)std::erase(chrome.FavoriteFields,widget.Id);
                    else chrome.FavoriteFields.push_back(widget.Id);
                }
                const bool hovered=ImGui::IsItemHovered();
                if(marked || hovered || ImGui::IsItemFocused() || ImGui::TableGetHoveredRow()==ImGui::TableGetRowIndex())
                    panel::Icon(ImGui::GetWindowDrawList(),panel::Glyph::Star,{p.x+3*scale,p.y+5*scale},12*scale,
                        marked?IM_COL32(240,190,96,255):ImGui::GetColorU32(panel::Gray(hovered?230:147)));
                if(hovered)ImGui::SetTooltip("%s",marked?"取消收藏":"收藏此属性");
                TraceUiItemForTest(window.Id,widget.Id,("收藏:"+std::string(widget.Content)).c_str(),marked?"on":"off");
            }
            for (int editKey = 0; editKey < 8; ++editKey) ImGui::PopID();
            ImGui::PopID();
            ImGui::PopID();
            ImGui::PopID();
            ImGui::PopID();
        }
        endPropertyTable();
        if (optionsOpen) ImGui::EndTable();
        if (layoutOpen) ImGui::EndTable();
        if (footerOpen) ImGui::EndTable();
        if (footerStyled) {ImGui::PopStyleVar();ImGui::PopFont();}
        if (hasFooter && !bodyEnded) {ImGui::Dummy({0,0});ImGui::EndChild();}
        if (inspector) { ImGui::PopStyleColor(); ImGui::PopStyleVar(); ImGui::PopFont(); }
        if (panelBody) ImGui::EndChild();
        if(hierarchy){
            const auto p=ImGui::GetCursorScreenPos();
            panel::Band(19.f*scale,43);
            const auto caption=std::to_string(outlineRows)+" 项 · 已选 "+std::to_string(outlineSelection)+" 项";
            ImGui::PushFont(nullptr,10.f*scale);
            ImGui::GetWindowDrawList()->AddText({p.x+7.f*scale,p.y+4.f*scale},ImGui::GetColorU32(panel::Gray(166)),caption.c_str());
            if(worldTarget){
                // World-owned objects have no synthetic scene parent. Keep a
                // persistent target for the World inspector and root drops.
                const float width=ImGui::GetContentRegionAvail().x;
                const float linkWidth=std::clamp(ImGui::CalcTextSize(worldTarget->Content).x+18.f*scale,
                    0.f,std::max(0.f,width-ImGui::CalcTextSize(caption.c_str()).x-14.f*scale));
                if(linkWidth>0){
                    const ImVec2 start{p.x+width-linkWidth,p.y};
                    ImGui::SetCursorScreenPos(start);
                    if(ImGui::InvisibleButton("##outline-world",{linkWidth,19.f*scale})){
                        service.ClearProjectSelection();
                        domain.SubmitButton(info.Stamp,window.Id,worldTarget->Id);
                    }
                    if(worldTarget->Selected || ImGui::IsItemHovered())
                        ImGui::GetWindowDrawList()->AddRectFilled(start,ImGui::GetItemRectMax(),
                            ImGui::GetColorU32(worldTarget->Selected?panel::Selection():panel::Gray(58)));
                    panel::Ellipsis(ImGui::GetWindowDrawList(),{start.x+7*scale,start.y+4*scale},ImGui::GetItemRectMax(),
                        worldTarget->Content,panel::Gray(205));
                    TraceUiItemForTest(window.Id,worldTarget->Id,worldTarget->Content,worldTarget->Value);
                    if(ImGui::IsItemHovered())ImGui::SetTooltip("查看 World · 拖到此处移到根级");
                    if((worldTarget->DropKinds & DragEntity) && ImGui::BeginDragDropTarget()){
                        const auto* data=ImGui::GetDragDropPayload();
                        if(data && data->IsDataType("TYE_EDITOR_DATA") && data->DataSize==sizeof(DragPayload) &&
                           static_cast<const DragPayload*>(data->Data)->Kind==DragEntity &&
                           ImGui::AcceptDragDropPayload("TYE_EDITOR_DATA"))
                            domain.SubmitDrop(info.Stamp,window.Id,worldTarget->Id,static_cast<const DragPayload*>(data->Data));
                        ImGui::EndDragDropTarget();
                    }
                }else ImGui::Dummy({0,19.f*scale});
            }else ImGui::Dummy({0,19.f*scale});
            ImGui::PopFont();
        }
}

struct WindowUiProbe final {
    ImVec2 WindowMenu{-1.f, -1.f};
    ImVec2 HierarchyGroup{-1.f, -1.f};
    ImVec2 HierarchyItem{-1.f, -1.f};
};

void DrawWindowTypeMenu(World& domain, const SnapshotInfo& info,
                        std::span<const WindowSnapshot> windows,
                        std::string_view path, WindowUiProbe* probe) {
    for (const auto& window : windows) {
        if (std::string_view(window.MenuPath, window.MenuPathSize) != path)
            continue;
        ImGui::PushID(static_cast<int>(window.Id >> 32));
        ImGui::PushID(static_cast<int>(window.Id));
        const bool selected = ImGui::MenuItem(window.Title, nullptr, window.Open);
        TraceUiItemForTest(0, window.Id, window.Title);
        if (window.Id == 1 && probe) {
            const auto low = ImGui::GetItemRectMin();
            const auto high = ImGui::GetItemRectMax();
            probe->HierarchyItem = {(low.x + high.x) * .5f,
                                    (low.y + high.y) * .5f};
        }
        if (selected) {
            const auto action = window.Open
                ? ButtonEvent::Action::FocusWindow
                : ButtonEvent::Action::ReopenWindow;
            if (domain.SubmitWindowAction(info.Stamp, window.Id, action) == Ok)
                if (const auto* path = std::getenv(
                        "TYE_TEST_STAGE2_EDITOR_WINDOW_ACTION_TRACE"))
                    if (auto* trace = std::fopen(path, "a")) {
                        std::fprintf(trace, "%llu %llu %u\n",
                            static_cast<unsigned long long>(info.Stamp.Revision),
                            static_cast<unsigned long long>(window.Id),
                            static_cast<unsigned>(action));
                        std::fclose(trace);
                    }
        }
        ImGui::PopID();
        ImGui::PopID();
    }
    struct MenuGroup final {
        std::string_view Label;
        std::string_view Path;
    };
    std::array<MenuGroup, MaxWindows> groups{};
    std::size_t groupCount = 0;
    for (const auto& window : windows) {
        const std::string_view menu(window.MenuPath, window.MenuPathSize);
        if (menu.size() <= path.size() ||
            menu.substr(0, path.size()) != path || menu[path.size()] != '/')
            continue;
        const auto rest = menu.substr(path.size() + 1);
        const auto child = rest.substr(0, rest.find('/'));
        if (std::none_of(groups.begin(), groups.begin() + groupCount,
                [&](const MenuGroup& group) { return group.Label == child; }))
            groups[groupCount++] = {child,
                menu.substr(0, path.size() + 1 + child.size())};
    }
    for (std::size_t i = 0; i < groupCount; ++i) {
        const auto& group = groups[i];
        char label[MaxTextBytes + 1]{};
        std::memcpy(label, group.Label.data(), group.Label.size());
        const bool open = ImGui::BeginMenu(label);
        TraceUiItemForTest(0, 0, label);
        if (probe && group.Path == "Window/Hierarchy") {
            const auto low = ImGui::GetItemRectMin();
            const auto high = ImGui::GetItemRectMax();
            probe->HierarchyGroup = {(low.x + high.x) * .5f,
                                     (low.y + high.y) * .5f};
        }
        if (open) {
            DrawWindowTypeMenu(domain, info, windows, group.Path, probe);
            ImGui::EndMenu();
        }
    }
}

void DrawSimulationControls(UiService& service, WorldHandle world,
                            SimulationMode mode, float uiScale,
                            std::uint64_t frame, float trailingWidth, ImVec2 buttonSize) {
    const auto p=ImGui::GetCursorScreenPos();auto* draw=ImGui::GetWindowDrawList();
    const float gap = 5.f * uiScale;
    const float stride = buttonSize.x + gap;
    draw->AddRectFilled(p, {p.x + 2.f * stride + buttonSize.x, p.y + buttonSize.y},
        ImGui::GetColorU32(panel::Gray(55)), 3.f * uiScale);
    for (int index = 1; index < 3; ++index) {
        const float x = p.x + index * stride - 3.f * uiScale;
        draw->AddRectFilled({x, p.y}, {x + uiScale, p.y + buttonSize.y}, ImGui::GetColorU32(panel::Gray(37)));
    }
    const auto centerOfLastItem = [] {
        const auto min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
        return ImVec2{(min.x+max.x)*.5f,(min.y+max.y)*.5f};
    };
    const bool pending = service.PlaybackPending(world);
    const bool stopped = mode == SimulationMode::Stopped;
    const bool running = mode == SimulationMode::Running;
    const auto authorState = service.ReadAuthorState();
    const bool waitingForAuthor = stopped && authorState.Pending;
    const bool unsaved = stopped && authorState.Unsaved;
    const bool editingText = ImGui::GetIO().WantTextInput;
    const bool canPlay = !pending && !waitingForAuthor && !unsaved && (running || !editingText);
    const char* playHint = pending ? "正在切换播放状态" :
        waitingForAuthor ? "请等待当前编辑操作完成" :
        unsaved ? "先保存或放弃未保存内容，再播放" :
        running ? "暂停" :
        editingText ? "先完成文字输入" :
        mode == SimulationMode::Paused ? "继续播放" : "播放";
    if (panel::IconButton("##play-pause", running ? panel::Glyph::Pause : panel::Glyph::Play,
            playHint, canPlay, running, buttonSize))
        service.SetAction(world, running ? SimulationAction::Pause : SimulationAction::Play);
    const auto playTarget = centerOfLastItem();
    TraceUiItemForTest(0, 0, "Playback primary", playHint);
    ImGui::SameLine(0, gap);
    if (panel::IconButton("##stop",panel::Glyph::Stop,"停止",mode!=SimulationMode::Stopped || pending,false,buttonSize))
        service.SetAction(world,SimulationAction::Stop);
    const auto stopTarget=centerOfLastItem();
    ImGui::SameLine(0, gap);
    if (panel::IconButton("##step",panel::Glyph::Step,"单步",mode==SimulationMode::Paused && !pending,false,buttonSize))
        service.SetAction(world,SimulationAction::Step);
    const auto stepTarget=centerOfLastItem();

    const char* status = pending ? "正在切换播放状态" :
        mode == SimulationMode::Running ? "正在播放" :
        mode == SimulationMode::Paused ? "已暂停" :
        waitingForAuthor ? "等待编辑操作完成" :
        unsaved ? "请先保存或放弃修改" : "已停止";
    ImGui::SameLine(0, 8.f * uiScale);
    const float statusWidth = ImGui::CalcTextSize(status).x;
    if (ImGui::GetContentRegionAvail().x >= statusWidth + trailingWidth) {
        const auto origin = ImGui::GetCursorScreenPos();
        ImGui::Dummy({statusWidth, buttonSize.y});
        draw->AddText({origin.x, origin.y + (buttonSize.y - ImGui::GetFontSize()) * .5f},
            ImGui::GetColorU32(panel::Gray(210)), status);
        TraceUiItemForTest(0, 0, "Playback status", status);
    } else {
        // Complete the row without reserving space needed by the layout controls.
        ImGui::Dummy({0.f, 0.f});
    }

    if (const auto* path=std::getenv("TYE_TEST_STAGE2_EDITOR_SIMULATION_CLICK_TARGET"))
        if(auto* target=std::fopen(path,"w")) {
            std::fprintf(target,"%llu %u %.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f\n",
                static_cast<unsigned long long>(frame),static_cast<unsigned>(mode),
                // Both legacy test slots now point to the same primary control.
                playTarget.x,playTarget.y,playTarget.x,playTarget.y,
                stopTarget.x,stopTarget.y,stepTarget.x,stepTarget.y);
            std::fclose(target);
        }
}

bool ViewPanel(bool show, LiveViewportState& views, LiveView view, float uiScale) {
    if (!show) {
        views.SetViewport(view, {0, 0, 1, 1}, false);
        return false;
    }
    const auto origin = ImGui::GetCursorScreenPos();
    const auto size = ImGui::GetContentRegionAvail();
    const auto* owner = ImGui::GetWindowViewport();
    const float x = std::clamp(origin.x, owner->Pos.x,
                                owner->Pos.x + owner->Size.x);
    const float y = std::clamp(origin.y, owner->Pos.y,
                                owner->Pos.y + owner->Size.y);
    const float right = std::clamp(origin.x + size.x, owner->Pos.x,
                                    owner->Pos.x + owner->Size.x);
    const float bottom = std::clamp(origin.y + size.y, owner->Pos.y,
                                     owner->Pos.y + owner->Size.y);
    const bool visible = right - x >= 1 && bottom - y >= 1;
    const auto windowId = reinterpret_cast<std::uintptr_t>(
        owner->PlatformHandle);
    ViewportBounds bounds=visible ? ViewportBounds{x,y,right-x,bottom-y} : ViewportBounds{0,0,1,1};
    // Test captures need a layout before readback. Keep the requested aspect
    // inside the native window even when the dock is shorter than the test.
    unsigned pixelsX=0,pixelsY=0;
    if (visible && view==LiveView::Game && LiveImGuiHost::GameCaptureSize(pixelsX,pixelsY)) {
        auto* window=SDL_GetWindowFromID(static_cast<SDL_WindowID>(windowId));
        const float density=window ? SDL_GetWindowPixelDensity(window) : 0;
        if (density>0) {
            const auto scale=std::min({1.f/density,owner->Size.x/pixelsX,owner->Size.y/pixelsY});
            bounds.Width=std::max(1.f,std::round(pixelsX*scale));
            bounds.Height=std::max(1.f,std::round(pixelsY*scale));
            bounds.X=std::min(x,owner->Pos.x+owner->Size.x-bounds.Width);
            bounds.Y=std::min(y,owner->Pos.y+owner->Size.y-bounds.Height);
        }
    }
    views.SetViewport(view,bounds,visible,windowId);
    if(visible && view==LiveView::World) {
        ImGui::SetNextWindowPos({x+8.f*uiScale,y+8.f*uiScale});
        ImGui::SetNextWindowViewport(owner->ID);ImGui::SetNextWindowBgAlpha(0.f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,ImVec2{0,0});
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,ImVec2{7.f*uiScale,6.f*uiScale});
        ImGui::PushStyleColor(ImGuiCol_Button,ImVec4{37.f/255.f,40.f/255.f,43.f/255.f,.9f});
        ImGui::Begin("##tye-world-camera-mode",nullptr,ImGuiWindowFlags_NoDecoration |
            ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoDocking |
            ImGuiWindowFlags_NoSavedSettings);
        ImGui::BeginDisabled();ImGui::Button("透视");ImGui::SameLine(0,4.f*uiScale);ImGui::Button("光照");ImGui::EndDisabled();
        if(ImGui::IsWindowHovered())ImGui::SetTooltip("当前视口模式；模式切换尚未接入。");
        ImGui::End();ImGui::PopStyleColor();ImGui::PopStyleVar(2);
    }
    return visible;
}

bool PublishPanel(const LiveViewportState& views, LiveView view,
                  const window::WindowUiHostApi& api, void* instance) noexcept {
    auto panel = views.Panel(view);
    if (!panel || !api.SetPanelLayout || !panel->WindowId) return false;
    const auto& bounds = panel->Bounds;
    auto* owner = SDL_GetWindowFromID(
        static_cast<SDL_WindowID>(panel->WindowId));
    if (!owner) return false;
    const auto& platform = ImGui::GetPlatformIO();
    const auto found = std::find_if(platform.Viewports.begin(),
        platform.Viewports.end(), [panel](const ImGuiViewport* viewport) {
            return reinterpret_cast<std::uintptr_t>(viewport->PlatformHandle) ==
                panel->WindowId;
        });
    if (found == platform.Viewports.end()) return false;
    const auto origin = (*found)->Pos;
    const auto x = panel->Visible
        ? static_cast<std::int32_t>(std::ceil(bounds.X - origin.x)) : 0;
    const auto y = panel->Visible
        ? static_cast<std::int32_t>(std::ceil(bounds.Y - origin.y)) : 0;
    const auto width = panel->Visible
        ? static_cast<std::uint32_t>(
            std::floor(bounds.X + bounds.Width - origin.x) - x) : 1;
    const auto height = panel->Visible
        ? static_cast<std::uint32_t>(
            std::floor(bounds.Y + bounds.Height - origin.y) - y) : 1;
    if (!width || !height) return false;
    return api.SetPanelLayout(instance, panel->World,
        panel->ViewIdentity, panel->WindowId, x, y, width, height,
        panel->Visible, panel->Focused) != 0;
}

bool ProjectGizmoPoint(const float (&matrix)[16], Vec3Value point,
                       ViewportBounds bounds, ImVec2& output) noexcept {
    const float x = matrix[0] * point.X + matrix[4] * point.Y +
        matrix[8] * point.Z + matrix[12];
    const float y = matrix[1] * point.X + matrix[5] * point.Y +
        matrix[9] * point.Z + matrix[13];
    const float w = matrix[3] * point.X + matrix[7] * point.Y +
        matrix[11] * point.Z + matrix[15];
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(w) ||
        w <= .001f) return false;
    output = {bounds.X + (x / w + 1.f) * bounds.Width * .5f,
              bounds.Y + (1.f - y / w) * bounds.Height * .5f};
    return std::isfinite(output.x) && std::isfinite(output.y);
}

float SegmentDistance(ImVec2 point, ImVec2 start, ImVec2 end,
                      ImVec2* closest = nullptr) noexcept {
    const float dx = end.x - start.x, dy = end.y - start.y;
    const float lengthSquared = dx * dx + dy * dy;
    const float t = lengthSquared > 1.f ? std::clamp(
        ((point.x - start.x) * dx + (point.y - start.y) * dy) /
            lengthSquared, 0.f, 1.f) : 0.f;
    if (closest) *closest = {start.x + t * dx, start.y + t * dy};
    return std::hypot(point.x - start.x - t * dx,
                      point.y - start.y - t * dy);
}

float UiScale(SDL_Window* window) noexcept {
    const float display = SDL_GetWindowDisplayScale(window);
    const float density = SDL_GetWindowPixelDensity(window);
    if (!std::isfinite(display) || !std::isfinite(density) ||
        display <= 0 || density <= 0) return 1.f;
    return std::clamp(display / density, .75f, 2.f);
}

const char* BuildStatusLabel(BuildPanelPhase phase) noexcept {
    switch (phase) {
    case BuildPanelPhase::Idle: return "Ready";
    case BuildPanelPhase::Prepared: return "Preparing";
    case BuildPanelPhase::Running: return "Building";
    case BuildPanelPhase::CancelRequested: return "Cancelling";
    case BuildPanelPhase::Succeeded: return "Build succeeded";
    case BuildPanelPhase::Failed: return "Build failed";
    case BuildPanelPhase::Cancelled: return "Build cancelled";
    }
    return "Build unavailable";
}

}  // namespace

LiveImGuiHost::~LiveImGuiHost() { Shutdown(); }

bool LiveImGuiHost::AttachUi(const window::WindowUiHostApi& api,
                             void* windowInstance) noexcept {
    if (_ready) return true;
    if (!api.AttachUi || !api.DetachUi || !api.SetTextInputEnabled ||
        !api.OpenUiViewport || !api.CloseUiViewport || !api.ReadExitRequest || !api.ResolveExitRequest ||
        !windowInstance || !pthread_main_np())
        return false;
    void* window = nullptr;
    std::uint64_t windowId = 0;
    std::uint64_t leaseId = 0;
    if (!api.AttachUi(windowInstance, &window, &windowId, &leaseId) ||
        !window || !windowId || !leaseId) return false;
    if (!Initialize(window, windowId)) {
        api.DetachUi(leaseId);
        return false;
    }
    _detachUi = api.DetachUi;
    _uiLease = leaseId;
    ImGui::SetCurrentContext(static_cast<ImGuiContext*>(_context));
    _platformWindows.Install(static_cast<SDL_Window*>(window),
        static_cast<SDL_GPUDevice*>(_device), leaseId, api.CloseUiViewport);
    return true;
}

void LiveImGuiHost::DrawPaneMenuActions(std::uint32_t windowId, bool docked) {
    const auto state = std::find_if(_panelChrome.begin(), _panelChrome.end(),
        [windowId](const auto& pane) { return pane.Key == windowId; });
    if (state == _panelChrome.end()) return;
    if (ImGui::MenuItem("关闭分区", nullptr, false, state->MenuClosable))
        _dockCloseRequest = windowId;
    TraceUiItemForTest(0, 0, "Close panel");
    if (state->WindowName == ReflectionProbeWindow::Title && !docked) {
        if (ImGui::MenuItem("停靠回当前 World")) {
            _reflectionProbes.Redock = true;
            _reflectionProbes.OnFocus();
        }
        TraceUiItemForTest(state->WindowId, 0, "Dock probe to World");
        return;
    }
    const bool floating = state->MenuCanAutoHide ? state->AutoHide : !docked;
    if (ImGui::MenuItem("启用悬浮窗口", nullptr, floating, state->MenuCanAutoHide || docked)) {
        if (state->MenuCanAutoHide) {
            if (state->AutoHide) state->PendingRestore = true;
            else state->PendingUndock = true;
        } else {
            _dockFloatRequest = windowId;
        }
    }
    TraceUiItemForTest(state->WindowId, 0, "Enable floating window", floating ? "1" : "0");
    if (state->MenuCanAutoHide)
        TraceAutoHideMenuTarget(*state, "TYE_TEST_STAGE2_EDITOR_AUTO_HIDE_ACTION_TARGET",
            {(ImGui::GetItemRectMin().x + ImGui::GetItemRectMax().x) * .5f,
             (ImGui::GetItemRectMin().y + ImGui::GetItemRectMax().y) * .5f});
    if (state->MenuLockable) {
        if (ImGui::MenuItem("锁定当前目标", nullptr, state->MenuLocked, state->MenuLockEnabled))
            _dockLockRequest = windowId;
        TraceUiItemForTest(state->WindowId, 0,
            state->MenuLocked ? "Unlock target" : "Lock current target",
            state->MenuLocked ? "1" : "0");
    }
}

bool LiveImGuiHost::Initialize(void* borrowedWindow,
                               std::uint64_t windowId) noexcept {
    if (_ready) return _windowId == windowId;
    if (!borrowedWindow || !windowId || !pthread_main_np()) return false;
    auto* window = static_cast<SDL_Window*>(borrowedWindow);
    if (SDL_GetWindowID(window) != windowId) return false;
    auto* device = SDL_CreateGPUDevice(SDL_GPU_SHADERFORMAT_MSL, false, "metal");
    if (!device) return false;
    if (!SDL_ClaimWindowForGPUDevice(device, window)) {
        SDL_DestroyGPUDevice(device);
        return false;
    }
    IMGUI_CHECKVERSION();
    auto* context = ImGui::CreateContext();
    if (!context) {
        SDL_ReleaseWindowFromGPUDevice(device, window);
        SDL_DestroyGPUDevice(device);
        return false;
    }
    ImGui::SetCurrentContext(context);
    context->DockNodeWindowMenuUserData = this;
    context->DockNodeWindowMenuHandler = [](ImGuiContext* ctx,
            ImGuiDockNode* node, ImGuiTabBar* bar) {
        if (!(node->MergedFlags & ImGuiDockNodeFlags_CompactTabBar)) {
            if (node->Windows.Size <= 1) return;
            ImGui::DockNodeWindowMenuHandler_Default(ctx, node, bar);
            return;
        }
        const auto* tab = ImGui::TabBarFindTabByID(bar, bar->SelectedTabId);
        const auto* pane = tab && tab->Window ? tab->Window : node->VisibleWindow;
        if (pane)
            static_cast<LiveImGuiHost*>(ctx->DockNodeWindowMenuUserData)->DrawPaneMenuActions(
                pane->ID, ImGui::DockNodeGetRootNode(node)->IsDockSpace());
    };
    context->TabLabelDecorationHandler = DrawWorldTabLabel;
    auto& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable |
        ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigDockingWithShift = false;
    io.ConfigDockingAlwaysTabBar = true;
    io.ConfigDockingUndockDelay = .35f;
    io.ConfigViewportsNoAutoMerge = true;
    io.ConfigWindowsMoveFromTitleBarOnly = true;
    io.ConfigDragClickToInputText = true;
    ImGuiSettingsHandler autoHideSettings{};
    autoHideSettings.TypeName = "TYEAutoHide";
    autoHideSettings.TypeHash = ImHashStr(autoHideSettings.TypeName);
    autoHideSettings.ClearAllFn = ClearAutoHideSettings;
    autoHideSettings.ReadInitFn = ClearAutoHideSettings;
    autoHideSettings.ReadOpenFn = OpenAutoHideSettings;
    autoHideSettings.ReadLineFn = ReadAutoHideSettings;
    autoHideSettings.ApplyAllFn = ApplyAutoHideSettings;
    autoHideSettings.WriteAllFn = WriteAutoHideSettings;
    autoHideSettings.UserData = &_autoHideGroups;
    ImGui::AddSettingsHandler(&autoHideSettings);
    if (const auto* projectPath = std::getenv("TYE_EDITOR_LAYOUT_PATH"))
        _layoutPath = SDL_strdup(projectPath);
    else if (const auto* testPath =
                 std::getenv("TYE_TEST_STAGE2_EDITOR_LAYOUT_PATH"))
        _layoutPath = SDL_strdup(testPath);
    else if (auto* preferences = SDL_GetPrefPath("TakeYourEngine", "Editor")) {
        if (SDL_asprintf(&_layoutPath, "%slayout-v2.ini", preferences) < 0)
            _layoutPath = nullptr;
        SDL_free(preferences);
    }
    io.IniFilename = _layoutPath;
    _fileIconSettings.Configure(_layoutPath);
    _uiScale = UiScale(window);
    AddEditorFonts(*io.Fonts, _uiScale);
    ApplyEditorTheme(_uiScale);
    ImGui_ImplSDLGPU3_InitInfo info{};
    info.Device = device;
    info.ColorTargetFormat = SDL_GetGPUSwapchainTextureFormat(device, window);
    if (info.ColorTargetFormat == SDL_GPU_TEXTUREFORMAT_INVALID ||
        !ImGui_ImplSDLGPU3_Init(&info)) {
        ImGui::DestroyContext(context);
        SDL_free(_layoutPath);
        _layoutPath = nullptr;
        SDL_ReleaseWindowFromGPUDevice(device, window);
        SDL_DestroyGPUDevice(device);
        return false;
    }
    _device = device;
    _context = context;
    _windowId = windowId;
    _previous = std::chrono::steady_clock::now();
    _ready = true;
    if (!_projectIcons.Initialize(device, window))
        std::fputs("Editor images unavailable; using text fallback.\n",
                   stderr);
    SetEditorTitlebarIntegrated(window, _titlebar);
    return true;
}

void LiveImGuiHost::FeedEvents(
    std::span<const window::WindowUiEvent> events,
    std::uint64_t windowId) noexcept {
    auto& io = ImGui::GetIO();
    for (const auto& event : events) {
        if (event.Kind == window::UiEventKind::DisplayChanged) {
            _platformWindows.HandleWindowEvent(event);
            continue;
        }
        if (event.WindowId != windowId &&
            !_platformWindows.OwnsWindow(event.WindowId) &&
            event.Kind != window::UiEventKind::Quit) continue;
        if (event.Kind == window::UiEventKind::Close ||
            event.Kind == window::UiEventKind::Moved ||
            event.Kind == window::UiEventKind::Resized) {
            _platformWindows.HandleWindowEvent(event);
            continue;
        }
        float originX = 0.f, originY = 0.f;
        if (event.WindowId) {
            if (auto* source = SDL_GetWindowFromID(
                    static_cast<SDL_WindowID>(event.WindowId))) {
                int x = 0, y = 0;
                SDL_GetWindowPosition(source, &x, &y);
                originX = static_cast<float>(x);
                originY = static_cast<float>(y);
            }
        }
        switch (event.Kind) {
        case window::UiEventKind::MouseEnter:
            _mouseNativeWindow=event.WindowId;
            break;
        case window::UiEventKind::MouseLeave:
            if(_mouseNativeWindow==event.WindowId)_mouseNativeWindow=0;
            break;
        case window::UiEventKind::FocusGained:
            io.AddFocusEvent(true);
            break;
        case window::UiEventKind::FocusLost:
            io.AddFocusEvent(false);
            _views.FocusPointer(-1, -1);
            break;
        case window::UiEventKind::MouseMove:
            _mouseNativeWindow=event.WindowId;
            io.AddMousePosEvent(originX + event.X, originY + event.Y);
            break;
        case window::UiEventKind::MouseDown:
        case window::UiEventKind::MouseUp: {
            // SDL may report a stale release position; motion/down owns the cursor.
            if (event.Kind == window::UiEventKind::MouseDown)
                _mouseNativeWindow=event.WindowId;
            if (event.Kind == window::UiEventKind::MouseDown)
                io.AddMousePosEvent(originX + event.X, originY + event.Y);
            const auto button = MouseButton(event.Button);
            if (button >= 0)
                io.AddMouseButtonEvent(button,
                    event.Kind == window::UiEventKind::MouseDown);
            if (event.Kind == window::UiEventKind::MouseDown)
                _views.FocusPointer(originX + event.X, originY + event.Y);
            break;
        }
        case window::UiEventKind::MouseWheel:
            _mouseNativeWindow=event.WindowId;
            io.AddMousePosEvent(originX + event.X, originY + event.Y);
            if (event.DeltaX != 0.f ||
                !ScrollNavigationAt({originX + event.X, originY + event.Y},
                                  event.WindowId, event.DeltaY))
                io.AddMouseWheelEvent(event.DeltaX, event.DeltaY);
            break;
        case window::UiEventKind::KeyDown:
        case window::UiEventKind::KeyUp: {
            const auto key = MapKey(event.Scancode);
            if (key != ImGuiKey_None)
                io.AddKeyEvent(key,
                    event.Kind == window::UiEventKind::KeyDown);
            io.AddKeyEvent(ImGuiMod_Ctrl,
                           (event.Modifiers & SDL_KMOD_CTRL) != 0);
            io.AddKeyEvent(ImGuiMod_Shift,
                           (event.Modifiers & SDL_KMOD_SHIFT) != 0);
            io.AddKeyEvent(ImGuiMod_Alt,
                           (event.Modifiers & SDL_KMOD_ALT) != 0);
            io.AddKeyEvent(ImGuiMod_Super,
                           (event.Modifiers & SDL_KMOD_GUI) != 0);
            break;
        }
        case window::UiEventKind::TextInput: {
            if (event.TextTruncated || event.TextBytes > event.Text.size())
                break;
            std::array<char, window::MaxUiTextBytes + 1> text{};
            std::memcpy(text.data(), event.Text.data(), event.TextBytes);
            io.AddInputCharactersUTF8(text.data());
            break;
        }
        default: break;
        }
    }
}

void LiveImGuiHost::DrawTransformGizmo(
    const SnapshotInfo& info, const std::shared_ptr<World>& domain) noexcept {
    const auto panel = _views.Panel(LiveView::World);
    const auto& gizmo = info.Gizmo;
    auto* worldWindow = ImGui::FindWindowByName(_worldViewportTitle.c_str());
    if (!domain || !panel || !panel->Visible || !gizmo.Enabled ||
        gizmo.ViewIdentity != panel->ViewIdentity || !worldWindow ||
        !worldWindow->Viewport) {
        _gizmoDrag = {};
        return;
    }
    const auto bounds = panel->Bounds;
    const auto& io = ImGui::GetIO();
    if (!io.WantTextInput && !ImGui::IsMouseDown(ImGuiMouseButton_Right))
        if (const auto focus = _views.KeyboardTarget();
            focus && focus->View == LiveView::World) {
            if (ImGui::IsKeyPressed(ImGuiKey_W)) _gizmoMode = 1;
            if (ImGui::IsKeyPressed(ImGuiKey_E)) _gizmoMode = 2;
            if (ImGui::IsKeyPressed(ImGuiKey_R)) _gizmoMode = 3;
        }
    ImGui::SetNextWindowPos({bounds.X+bounds.Width-104.f*_uiScale,bounds.Y+8.f*_uiScale});
    ImGui::SetNextWindowViewport(worldWindow->Viewport->ID);
    ImGui::SetNextWindowBgAlpha(.88f);
    ImGui::Begin("##tye_world_gizmo_tools", nullptr,
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoDocking |
        ImGuiWindowFlags_NoSavedSettings);
    constexpr panel::Glyph glyphs[]{panel::Glyph::Move,panel::Glyph::Rotate,panel::Glyph::Scale};
    constexpr const char* hints[]{"Move (W)", "Rotate (E)", "Scale (R)"};
    ImGui::PushStyleColor(ImGuiCol_Header,ImVec4{48.f/255.f,78.f/255.f,96.f/255.f,1.f});
    std::array<ImVec2, 3> buttonCenters{};
    for (std::uint32_t mode = 1; mode <= 3; ++mode) {
        if (mode > 1) ImGui::SameLine(0.f, 3.f);
        const bool selected = _gizmoMode == mode;
        if(panel::IconButton(hints[mode-1],glyphs[mode-1],hints[mode-1],true,false,24.f))_gizmoMode=mode;
        if(selected) {
            const auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();
            auto* d=ImGui::GetWindowDrawList();d->AddRectFilled(a,b,IM_COL32(48,78,96,255),3.f*_uiScale);
            panel::Icon(d,glyphs[mode-1],{a.x+4.f*_uiScale,a.y+4.f*_uiScale},16.f*_uiScale,IM_COL32(121,196,238,255));
        }
        const auto buttonMin = ImGui::GetItemRectMin();
        const auto buttonMax = ImGui::GetItemRectMax();
        buttonCenters[mode - 1] = {
            (buttonMin.x + buttonMax.x) * .5f,
            (buttonMin.y + buttonMax.y) * .5f};

    }
    ImGui::PopStyleColor();ImGui::End();

    ImVec2 center{};
    if (!ProjectGizmoPoint(gizmo.ClipFromWorld, gizmo.WorldPosition,
                           bounds, center)) {
        _gizmoDrag = {};
        return;
    }
    const auto inside = [&](ImVec2 point) {
        return point.x >= bounds.X && point.y >= bounds.Y &&
            point.x < bounds.X + bounds.Width &&
            point.y < bounds.Y + bounds.Height;
    };
    if (!inside(center)) return;
    const float* axes = _gizmoMode == 1 ? gizmo.PositionAxisWorld :
        _gizmoMode == 2 ? gizmo.RotationAxisWorld : gizmo.ScaleAxisWorld;
    constexpr ImU32 colors[]{IM_COL32(239, 91, 89, 255),
        IM_COL32(119, 209, 116, 255), IM_COL32(100, 164, 245, 255)};
    ImVec2 unit[3]{}, tip[3]{}, direction[3]{};
    float pixelsPerUnit[3]{};
    for (int axis = 0; axis < 3; ++axis) {
        const auto point = Vec3Value{
            gizmo.WorldPosition.X + axes[axis * 3],
            gizmo.WorldPosition.Y + axes[axis * 3 + 1],
            gizmo.WorldPosition.Z + axes[axis * 3 + 2]};
        if (!ProjectGizmoPoint(gizmo.ClipFromWorld, point, bounds,
                               unit[axis])) unit[axis] = center;
        float dx = unit[axis].x - center.x;
        float dy = unit[axis].y - center.y;
        pixelsPerUnit[axis] = std::hypot(dx, dy);
        if (pixelsPerUnit[axis] < 5.f) {
            dx = axis == 2 ? 1.f : 0.f;
            dy = axis == 1 ? -1.f : 0.f;
            pixelsPerUnit[axis] = 45.f;
        }
        const float length = std::hypot(dx, dy);
        direction[axis] = {dx / length, dy / length};
        tip[axis] = {center.x + direction[axis].x * 66.f * _uiScale,
                     center.y + direction[axis].y * 66.f * _uiScale};
    }

    auto* draw = worldWindow->DrawList;
    draw->PushClipRect({bounds.X, bounds.Y},
                       {bounds.X + bounds.Width, bounds.Y + bounds.Height}, true);
    int hoveredAxis = -1;
    ImVec2 hoveredPoint{}, hoveredDirection{};
    float bestDistance = 10.f * _uiScale;
    const bool pointerInside = inside(io.MousePos) &&
        ImGui::GetCurrentContext()->HoveredWindow == worldWindow;
    if (_gizmoMode == 2) {
        const float projectedUnit = std::max({pixelsPerUnit[0],
            pixelsPerUnit[1], pixelsPerUnit[2], 8.f});
        const float radius = std::clamp(56.f * _uiScale / projectedUnit,
                                        .05f, 100.f);
        for (int axis = 0; axis < 3; ++axis) {
            const float ax = axes[axis * 3];
            const float ay = axes[axis * 3 + 1];
            const float az = axes[axis * 3 + 2];
            const float nx = std::abs(ay) > .85f ? 1.f : 0.f;
            const float ny = std::abs(ay) > .85f ? 0.f : 1.f;
            float ux = ay * 0.f - az * ny;
            float uy = az * nx - ax * 0.f;
            float uz = ax * ny - ay * nx;
            const float uLength = std::hypot(ux, uy, uz);
            if (uLength < .001f) continue;
            ux /= uLength; uy /= uLength; uz /= uLength;
            const float vx = ay * uz - az * uy;
            const float vy = az * ux - ax * uz;
            const float vz = ax * uy - ay * ux;
            ImVec2 previous{};
            bool hasPrevious = false;
            for (int step = 0; step <= 48; ++step) {
                const float angle = static_cast<float>(step) *
                    6.2831853f / 48.f;
                const float cosine = std::cos(angle) * radius;
                const float sine = std::sin(angle) * radius;
                const Vec3Value world{
                    gizmo.WorldPosition.X + ux * cosine + vx * sine,
                    gizmo.WorldPosition.Y + uy * cosine + vy * sine,
                    gizmo.WorldPosition.Z + uz * cosine + vz * sine};
                ImVec2 point{};
                if (!ProjectGizmoPoint(gizmo.ClipFromWorld, world,
                                       bounds, point)) {
                    hasPrevious = false;
                    continue;
                }
                if (hasPrevious) {
                    draw->AddLine(previous, point, colors[axis],
                                  2.4f * _uiScale);
                    if (pointerInside && !_gizmoDrag.Active) {
                        ImVec2 closest{};
                        const float distance = SegmentDistance(
                            io.MousePos, previous, point, &closest);
                        if (distance < bestDistance) {
                            bestDistance = distance;
                            hoveredAxis = axis;
                            hoveredPoint = closest;
                            const float tangentLength = std::hypot(
                                point.x - previous.x, point.y - previous.y);
                            if (tangentLength > .001f)
                                hoveredDirection = {
                                    (point.x - previous.x) / tangentLength,
                                    (point.y - previous.y) / tangentLength};
                        }
                    }
                }
                previous = point;
                hasPrevious = true;
            }
        }
    } else {
        for (int axis = 0; axis < 3; ++axis) {
            const float distance = pointerInside && !_gizmoDrag.Active
                ? SegmentDistance(io.MousePos, center, tip[axis])
                : std::numeric_limits<float>::infinity();
            if (distance < bestDistance &&
                std::hypot(io.MousePos.x - center.x,
                           io.MousePos.y - center.y) > 12.f * _uiScale) {
                bestDistance = distance;
                hoveredAxis = axis;
                hoveredPoint = tip[axis];
            }
            draw->AddLine(center, tip[axis], colors[axis],
                          3.f * _uiScale);
            if (_gizmoMode == 1) {
                const ImVec2 back{tip[axis].x - direction[axis].x * 10.f * _uiScale,
                                  tip[axis].y - direction[axis].y * 10.f * _uiScale};
                const ImVec2 side{-direction[axis].y * 6.f * _uiScale,
                                   direction[axis].x * 6.f * _uiScale};
                draw->AddTriangleFilled(tip[axis],
                    {back.x + side.x, back.y + side.y},
                    {back.x - side.x, back.y - side.y}, colors[axis]);
            } else {
                draw->AddRectFilled(
                    {tip[axis].x - 5.f * _uiScale,
                     tip[axis].y - 5.f * _uiScale},
                    {tip[axis].x + 5.f * _uiScale,
                     tip[axis].y + 5.f * _uiScale}, colors[axis]);
            }
        }
    }
    if (hoveredAxis >= 0)
        draw->AddCircle(hoveredPoint, 10.f * _uiScale,
                        IM_COL32_WHITE, 20, 2.f * _uiScale);
    draw->AddCircleFilled(center, 4.f * _uiScale,
                          IM_COL32(232, 232, 232, 255));
    draw->PopClipRect();
    if (const auto* path = std::getenv("TYE_TEST_STAGE2_GIZMO_TARGET")) {
        char temporary[4096];
        const int size = std::snprintf(temporary, sizeof(temporary),
                                       "%s.tmp", path);
        if (size > 0 && static_cast<std::size_t>(size) < sizeof(temporary))
            if (auto* output = std::fopen(temporary, "w")) {
                const auto& endpoint = tip[0];
                const int written = std::fprintf(output,
                    "%llu %llu %llu %.1f %.1f %.1f %.1f %.6f"
                    " %.1f %.1f %.1f %.1f %.1f %.1f %u\n",
                    static_cast<unsigned long long>(_frameCount),
                    static_cast<unsigned long long>(gizmo.TargetLow),
                    static_cast<unsigned long long>(gizmo.TargetHigh),
                    center.x, center.y, endpoint.x, endpoint.y,
                    gizmo.Position.X,
                    buttonCenters[0].x, buttonCenters[0].y,
                    buttonCenters[1].x, buttonCenters[1].y,
                    buttonCenters[2].x, buttonCenters[2].y,
                    _gizmoMode);
                if (std::fclose(output) == 0 && written > 0)
                    std::rename(temporary, path);
            }
    }

    if (!_gizmoDrag.Active && hoveredAxis >= 0 &&
        ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        _gizmoDrag = {};
        _gizmoDrag.Active = true;
        _gizmoDrag.Mode = _gizmoMode;
        _gizmoDrag.Axis = static_cast<std::uint32_t>(hoveredAxis);
        _gizmoDrag.TargetLow = gizmo.TargetLow;
        _gizmoDrag.TargetHigh = gizmo.TargetHigh;
        _gizmoDrag.World = info.Stamp.World;
        _gizmoDrag.Instance = info.Stamp.Instance;
        const auto source = _gizmoMode == 1 ? gizmo.Position :
            _gizmoMode == 2 ? gizmo.RotationDegrees : gizmo.Scale;
        _gizmoDrag.Start[0] = source.X;
        _gizmoDrag.Start[1] = source.Y;
        _gizmoDrag.Start[2] = source.Z;
        _gizmoDrag.LastSubmitted = _gizmoDrag.Start[hoveredAxis];
        _gizmoDrag.MouseX = io.MousePos.x;
        _gizmoDrag.MouseY = io.MousePos.y;
        _gizmoDrag.DirectionX = _gizmoMode == 2
            ? hoveredDirection.x : direction[hoveredAxis].x;
        _gizmoDrag.DirectionY = _gizmoMode == 2
            ? hoveredDirection.y : direction[hoveredAxis].y;
        _gizmoDrag.PixelsPerUnit = pixelsPerUnit[hoveredAxis];
    }
    if (!_gizmoDrag.Active) return;
    if (_gizmoDrag.TargetLow != gizmo.TargetLow ||
        _gizmoDrag.TargetHigh != gizmo.TargetHigh ||
        _gizmoDrag.World != info.Stamp.World ||
        _gizmoDrag.Instance != info.Stamp.Instance) {
        _gizmoDrag = {};
        return;
    }
    const bool released = ImGui::IsMouseReleased(ImGuiMouseButton_Left);
    if (ImGui::IsMouseDown(ImGuiMouseButton_Left) || released) {
        const auto axis = _gizmoDrag.Axis;
        const float dx = io.MousePos.x - _gizmoDrag.MouseX;
        const float dy = io.MousePos.y - _gizmoDrag.MouseY;
        float delta = _gizmoDrag.Mode == 2
            ? (dx * _gizmoDrag.DirectionX +
               dy * _gizmoDrag.DirectionY) * .9f :
            (dx * _gizmoDrag.DirectionX + dy * _gizmoDrag.DirectionY) /
                _gizmoDrag.PixelsPerUnit;
        if (_gizmoDrag.Mode == 3)
            delta *= std::max(.1f, std::abs(_gizmoDrag.Start[axis]));
        const float snap = _gizmoDrag.Mode == 2 ? 15.f :
            _gizmoDrag.Mode == 3 ? .1f : 1.f;
        if (io.KeyCtrl) delta = std::round(delta / snap) * snap;
        Vec3Value value{_gizmoDrag.Start[0], _gizmoDrag.Start[1],
                        _gizmoDrag.Start[2]};
        float* selected = axis == 0 ? &value.X : axis == 1 ? &value.Y : &value.Z;
        *selected += delta;
        if (_gizmoDrag.Mode == 3)
            *selected = std::clamp(*selected, .0001f, 10000.f);
        if (std::isfinite(*selected) &&
            std::abs(*selected - _gizmoDrag.LastSubmitted) > .0001f &&
            domain->SubmitGizmoVec3(info.Stamp, gizmo.TargetLow,
                gizmo.TargetHigh, _gizmoDrag.Mode, axis, value) == Ok)
            _gizmoDrag.LastSubmitted = *selected;
    }
    if (released || !ImGui::IsMouseDown(ImGuiMouseButton_Left))
        _gizmoDrag = {};
}

bool LiveImGuiHost::Draw(UiService& service,
                         const window::WindowUiHostApi& windowApi,
                         void* windowInstance, const render::RenderDispatchApi* previewApi,
                         void* previewInstance) noexcept {
    ImGuiID panelMenuRequest = 0;
    WorldHandle active{};
    SimulationMode mode{};
    auto domain = service.Active(active, mode);
    if (domain && (!_views.Bind(active, 2, 1))) return false;
    if (!domain) _views.Reset();
    SnapshotInfo workspaceInfo{};
    std::array<WindowSnapshot, MaxWindows> workspaceWindows{};
    std::array<WidgetSnapshot, MaxWidgets> workspaceWidgets{};
    const bool hasWorkspace = domain &&
        domain->Read(workspaceWindows.data(), workspaceWindows.size(),
                     workspaceWidgets.data(), workspaceWidgets.size(),
                     &workspaceInfo) == Ok;
    service.DiscoverOpenWorldDocuments();
    const auto documents = service.WorldDocuments();
    const auto activeDocument = service.WorldDocumentOwner(active);
    const auto document = std::find_if(documents.begin(), documents.end(),
        [activeDocument](const auto& value) { return value.World == activeDocument; });
    const bool nativeDocument = document != documents.end() && document->Open;
    const bool worldWorkspace = hasWorkspace &&
        (document != documents.end() ? document->Open :
            std::any_of(workspaceWindows.begin(), workspaceWindows.begin()+workspaceInfo.WindowCount,
                [](const WindowSnapshot& window) {
                    return window.Content == WindowContentKind::Viewport && window.ViewIdentity == 2;
                }));
    const auto openDocumentViews = [](World* owner, const SnapshotInfo& info,
                                     std::span<const WindowSnapshot> panes, bool showGame) {
        if (!owner) return;
        for (const auto& pane : panes) {
            if (pane.Content != WindowContentKind::Viewport || !pane.Closable) continue;
            if (pane.ViewIdentity != 1 && pane.ViewIdentity != 2) continue;
            const bool show = pane.ViewIdentity == 2 || showGame;
            if (show != pane.Open)
                owner->SubmitWindowAction(info.Stamp, pane.Id, show
                    ? ButtonEvent::Action::ReopenWindow : ButtonEvent::Action::CloseWindow);
        }
    };
    const auto activateBottomBar = [&](EditorBottomBarWindow& pane, bool toggle = false) {
        const auto* title = pane.Description().DockTitle;
        auto& state = ChromeFor(_panelChrome, _autoHideGroups, title, pane.Dock, 0, _frameCount);
        auto* panel = ImGui::FindWindowByName(title);
        const auto group = std::find_if(_autoHideGroups.begin(), _autoHideGroups.end(),
            [&](const auto& item) { return item.Id == state.GroupId; });
        const bool overlay = state.AutoHide && group != _autoHideGroups.end();
        const bool selected = (!panel || !panel->DockNode || panel->DockNode->VisibleWindow == panel);
        const bool visible = selected && (overlay
            ? group->Expanded && (!group->PendingFocusKey || group->PendingFocusKey == state.Key)
            : panel && panel->WasActive && !panel->Hidden);
        using Action = EditorBottomBarWindow::Action;
        switch (pane.Activate(overlay, visible, toggle)) {
        case Action::Collapse:
            group->Expanded = false;
            group->PendingFocusKey = 0;
            for (auto& member : _panelChrome)
                if (member.GroupId == group->Id) member.Expanded = false;
            break;
        case Action::Hide:
            // A shared tab strip collapses together. Independent floating
            // windows keep their own visibility.
            if (panel && panel->DockNode)
                for (auto* other : _bottomBar.Windows()) {
                    auto* sibling = ImGui::FindWindowByName(other->Description().DockTitle);
                    if (sibling && sibling->DockNode == panel->DockNode) other->SetOpen(false);
                }
            break;
        case Action::Focus:
            state.RequestFocus = true;
            if (overlay) {
                ExpandAutoHideGroup(_panelChrome, _autoHideGroups, group->Id);
                group->PendingFocusKey = state.Key;
            } else if (panel) {
                ImGui::SetWindowCollapsed(panel, false, ImGuiCond_Always);
                ImGui::SetWindowFocus(title);
            }
            break;
        }
    };
    const auto worldLayouts = [&] {
        const auto useLayout = [&](bool showGame) {
            const auto host = std::find_if(_worldWorkspaceWindows.begin(), _worldWorkspaceWindows.end(),
                [&](const auto& value) { return value.Document == activeDocument; });
            if (host != _worldWorkspaceWindows.end()) {
                openDocumentViews(domain.get(), workspaceInfo,
                    {workspaceWindows.data(), workspaceInfo.WindowCount}, showGame);
                host->ResetLayout = true;
            } else {
                _worldLayoutShowsGame = showGame;
                _resetLayout = true;
            }
        };
        if (ImGui::MenuItem("场景编辑")) useLayout(false);
        TraceUiItemForTest(0, 0, "World layout: Scene");
        if (ImGui::MenuItem("场景与游戏")) useLayout(true);
        TraceUiItemForTest(0, 0, "World layout: Scene and Game");
    };
    _worldViewportTitle = document == documents.end() || document->Path.empty()
        ? "World###tye_world_view"
        : document->Name + "###tye_world_document_" +
            std::to_string(active.Index) + "_" + std::to_string(active.Generation);
    const auto& worldViewportTitle = _worldViewportTitle;
    if (hasWorkspace && std::any_of(workspaceWindows.begin(),
            workspaceWindows.begin() + workspaceInfo.WindowCount, [](const auto& window) {
                return window.Content == WindowContentKind::Viewport;
            })) {
        if (!windowApi.SelectWorld || !windowApi.SelectWorld(windowInstance, _uiLease, active))
            return false;
    }
    if (hasWorkspace) {
        if (const auto* path = std::getenv(
                "TYE_TEST_STAGE2_EDITOR_NATIVE_WINDOW_TRACE"))
            if (auto* trace = std::fopen(path, "a")) {
                for (std::uint32_t i = 0; i < workspaceInfo.WindowCount; ++i) {
                    const auto& native = workspaceWindows[i];
                    if (native.Presentation != WindowPresentation::Native)
                        continue;
                    char title[MaxTextBytes + 48]{};
                    WorkspaceWindowTitle(native, title);
                    const auto* panel = ImGui::FindWindowByName(title);
                    const auto* viewport = panel ? panel->Viewport : nullptr;
                    const auto id = viewport ? static_cast<SDL_WindowID>(
                        reinterpret_cast<std::uintptr_t>(
                            viewport->PlatformHandle)) : 0;
                    auto* owner = id ? SDL_GetWindowFromID(id) : nullptr;
                    int nativeWidth = 0;
                    int nativeHeight = 0;
                    if (owner) SDL_GetWindowSize(owner, &nativeWidth,
                                                  &nativeHeight);
                    std::fprintf(trace, "%llu %llu %u %u %u %u %d %d\n",
                        static_cast<unsigned long long>(_frameCount),
                        static_cast<unsigned long long>(native.Id),
                        native.Open ? 1u : 0u,
                        owner ? id : 0u,
                        panel ? panel->DockId : 0u,
                        owner && id != _windowId ? 1u : 0u,
                        nativeWidth, nativeHeight);
                }
                std::fclose(trace);
            }
        if (std::getenv("TYE_TEST_STAGE2_EDITOR_NATIVE_WINDOW_ACTIONS") &&
            (_frameCount == 8 || _frameCount == 24 || _frameCount == 40)) {
            const auto action = _frameCount == 24
                ? ButtonEvent::Action::CloseWindow
                : ButtonEvent::Action::ReopenWindow;
            for (std::uint32_t i = 0; i < workspaceInfo.WindowCount; ++i)
                if (workspaceWindows[i].Presentation ==
                        WindowPresentation::Native)
                    domain->SubmitWindowAction(workspaceInfo.Stamp,
                        workspaceWindows[i].Id, action);
        }
        if (std::getenv("TYE_TEST_EDITOR_FILE_ICON_SETTINGS") && _frameCount == 8)
            for (std::uint32_t i = 0; i < workspaceInfo.WindowCount; ++i)
                if (workspaceWindows[i].Layout == WindowLayout::Settings)
                    domain->SubmitWindowAction(workspaceInfo.Stamp,
                        workspaceWindows[i].Id, ButtonEvent::Action::ReopenWindow);
    }
    const auto console = service.ReadConsolePanel();
    if (active != _lastConsoleWorld) {
        _lastConsoleWorld = active;
        _consoleModeSeen = false;
        _consoleErrorBaselineSeen = false;
    }
    if (domain && _consoleModeSeen &&
        _lastConsoleMode == SimulationMode::Stopped &&
        mode == SimulationMode::Running &&
        _consoleRenderer.ClearOnPlay())
        service.ClearConsolePanel();
    _lastConsoleMode = mode;
    _consoleModeSeen = domain != nullptr;
    std::uint64_t latestErrorRevision = 0;
    if (domain && service.ReadRecentErrorRevision(active,
            latestErrorRevision)) {
        if (!_consoleErrorBaselineSeen) {
            _lastConsoleErrorRevision = latestErrorRevision;
            _consoleErrorBaselineSeen = true;
        } else if (latestErrorRevision > _lastConsoleErrorRevision) {
            if (_consoleRenderer.ErrorPause() &&
                mode == SimulationMode::Running)
                service.SetAction(active, SimulationAction::Pause);
            _lastConsoleErrorRevision = latestErrorRevision;
        }
    }
    const bool documentChanged = active != _focusWorld ||
        workspaceInfo.Stamp.Instance != _focusInstance;
    if (documentChanged) {
        _focusWorld = active;
        _focusInstance = workspaceInfo.Stamp.Instance;
        _appliedFocusSerial = 0;
        _observedWorkspaceFocus = 0;
        _numericEdits.Reset();
        _textEdits.Entries.clear();
        _gizmoDrag = {};
        _contextWindowId = 0;
    }

    const auto display = ImGui::GetIO().DisplaySize;
    const auto mainPos = _platformWindows.MainOrigin();
    const float width = std::max(display.x, 1.f);
    const float height = std::max(display.y, 1.f);
    const float statusHeight = 28.f * _uiScale;
    const auto buildPanel = service.ReadProjectBuildPanel();
    WindowUiProbe windowProbe{};
    ImGui::PushStyleColor(ImGuiCol_WindowBg, panel::Gray(tone::Chrome));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,ImVec2{5.f*_uiScale,11.f*_uiScale});
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,ImVec2{4.f*_uiScale,0});
    if (ImGui::BeginMainMenuBar()) {
        // The integrated AppKit titlebar keeps its native traffic lights.
        ImGui::SetCursorPosX((_titlebar.Window?84.f:8.f)*_uiScale);
        if (const auto* logo = _projectIcons.Logo()) {
            const float x=(_titlebar.Window?84.f:8.f)*_uiScale;
            ImGui::GetWindowDrawList()->AddImage(ImTextureRef(static_cast<ImTextureID>(
                reinterpret_cast<std::uintptr_t>(logo))),
                {mainPos.x+x,mainPos.y+7.f*_uiScale},
                {mainPos.x+x+25.f*_uiScale,mainPos.y+27.f*_uiScale},
                {.045f,.05f},{.95f,.88f});
            ImGui::SetCursorPosX(x+30.f*_uiScale);
        }
        if(ImGui::BeginMenu("文件")) {
            if (ImGui::MenuItem("打开内容浏览器")) activateBottomBar(_bottomBar.Project);
            ImGui::MenuItem("保存 World",nullptr,false,false);
            if(ImGui::MenuItem("编辑器设置",nullptr,false,hasWorkspace))
                for(std::uint32_t i=0;i<workspaceInfo.WindowCount;++i)
                    if(workspaceWindows[i].Layout==WindowLayout::Settings)
                        domain->SubmitWindowAction(workspaceInfo.Stamp,workspaceWindows[i].Id,ButtonEvent::Action::ReopenWindow);
            ImGui::EndMenu();
        }
        if(ImGui::BeginMenu("编辑")) {
            if(ImGui::MenuItem("撤销","⌘ Z",false,hasWorkspace))domain->SubmitHistoryAction(workspaceInfo.Stamp,ButtonEvent::Action::Undo);
            if(ImGui::MenuItem("重做","⇧ ⌘ Z",false,hasWorkspace))domain->SubmitHistoryAction(workspaceInfo.Stamp,ButtonEvent::Action::Redo);
            ImGui::EndMenu();
        }
        const auto registeredWorlds=service.RegisteredWorlds();
        if (registeredWorlds.size()>1 && ImGui::BeginMenu("World")) {
            for (const auto world:registeredWorlds) {
                char name[64];
                std::snprintf(name,sizeof(name),"World %u / %u",world.Index,world.Generation);
                const bool selected=world==active;
                if (ImGui::MenuItem(name,nullptr,selected) && !selected)
                    if (!service.SelectWorldDocument(world)) service.Select(world);
            }
            ImGui::EndMenu();
        }
        if (hasWorkspace) {
            std::array<std::string_view, MaxWindows> groups{};
            std::size_t groupCount = 0;
            for (std::uint32_t i = 0; i < workspaceInfo.WindowCount; ++i) {
                const auto& window = workspaceWindows[i];
                const std::string_view path(window.MenuPath,
                                            window.MenuPathSize);
                if (path.empty()) continue;
                const auto group = path.substr(0, path.find('/'));
                if (group != "Window" &&
                    std::find(groups.begin(), groups.begin() + groupCount,
                              group) == groups.begin() + groupCount)
                    groups[groupCount++] = group;
            }
            for (std::size_t i = 0; i < groupCount; ++i) {
                const auto group = groups[i];
                char label[MaxTextBytes + 1]{};
                std::memcpy(label, group.data(), group.size());
                if (ImGui::BeginMenu(label)) {
                    DrawWindowTypeMenu(*domain, workspaceInfo,
                    std::span(workspaceWindows.data(),
                              workspaceInfo.WindowCount), group, &windowProbe);
                    ImGui::EndMenu();
                }
            }
        }
        const bool windowMenuOpen = ImGui::BeginMenu("窗口");
        TraceUiItemForTest(0, 0, "Window");
        if (std::getenv("TYE_TEST_STAGE2_EDITOR_WINDOW_UI_STATE")) {
            const auto low = ImGui::GetItemRectMin();
            const auto high = ImGui::GetItemRectMax();
            windowProbe.WindowMenu = {(low.x + high.x) * .5f,
                                      (low.y + high.y) * .5f};
        }
        if (windowMenuOpen) {
            const auto builtin = [&](const char* label, bool& visible,
                                     const char* title, WindowDockHint hint) {
                if (ImGui::MenuItem(label, nullptr, visible)) {
                    visible = true;
                    auto& chrome = ChromeFor(_panelChrome, _autoHideGroups, title,
                        hint, 0, _frameCount);
                    chrome.RequestFocus = true;
                    if (chrome.AutoHide)
                        ExpandAutoHideGroup(_panelChrome, _autoHideGroups, chrome.GroupId);
                    if (auto* window = ImGui::FindWindowByName(title))
                        ImGui::SetWindowCollapsed(window, false, ImGuiCond_Always);
                }
                TraceUiItemForTest(0, 0, label);
            };
            if (!hasWorkspace || workspaceInfo.WindowCount == 0)
                builtin("Hierarchy", _showHierarchy,
                        "Hierarchy###tye_hierarchy", WindowDockHint::Left);
            if (!hasWorkspace || workspaceInfo.WindowCount == 0)
                builtin("Inspector", _showInspector,
                        "Inspector###tye_inspector", WindowDockHint::Right);
            if (!domain) {
                builtin("World", _showWorld, "World###tye_world_view", WindowDockHint::Center);
                builtin("Game", _showGame, "Game###tye_game_view", WindowDockHint::Center);
            }
            for (auto* pane : _bottomBar.Windows()) {
                const auto* title = pane->Description().Title;
                if (ImGui::MenuItem(title, nullptr, pane->IsOpen())) activateBottomBar(*pane);
                TraceUiItemForTest(0, 0, title);
            }
            if (nativeDocument) _reflectionProbes.DrawMenu(activeDocument);
            if (hasWorkspace && workspaceInfo.WindowCount) {
                ImGui::Separator();
                DrawWindowTypeMenu(*domain, workspaceInfo,
                    std::span(workspaceWindows.data(),
                              workspaceInfo.WindowCount), "Window", &windowProbe);
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("布局")) {
            if (ImGui::MenuItem("恢复默认布局")) _restoreWorkbench = true;
            TraceUiItemForTest(0, 0, "Reset workbench layout");
            const bool hiddenPanels = std::any_of(_panelChrome.begin(), _panelChrome.end(),
                [&](const auto& state) { return state.AutoHide && state.SeenFrame + 1 >= _frameCount; });
            const bool hiddenMenu = ImGui::BeginMenu("找回自动隐藏的面板", hiddenPanels);
            TraceUiItemForTest(0, 0, "Restore auto-hidden panels");
            if (hiddenMenu) {
                for (auto& state : _panelChrome) {
                    if (!state.AutoHide || state.SeenFrame + 1 < _frameCount) continue;
                    ImGui::PushID(state.WindowName.c_str());
                    if (ImGui::MenuItem(state.Title.c_str())) {
                        state.RequestFocus = true;
                        for (auto& group : _autoHideGroups) {
                            if (group.Id != state.GroupId) continue;
                            group.PendingFocusKey = state.Key;
                            if (IsContentDrawer(group)) {
                                ExpandAutoHideGroup(_panelChrome, _autoHideGroups, group.Id);
                            } else {
                                state.PendingRestore = true;
                                if (group.ViewportId != ImGui::GetMainViewport()->ID) {
                                    group.ViewportId = ImGui::GetMainViewport()->ID;
                                    group.RestoreAtRoot = true;
                                }
                            }
                            break;
                        }
                    }
                    TraceUiItemForTest(0, state.Key, state.Title.c_str());
                    ImGui::PopID();
                }
                ImGui::EndMenu();
            }
            if (worldWorkspace) {
                ImGui::Separator();
                worldLayouts();
            }
            ImGui::EndMenu();
        }
        TraceUiItemForTest(0, 0, "Layout");
        ImGui::BeginDisabled(!buildPanel || !buildPanel->CanStart);
        PushGhostButtonStyle();
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.f);
        if (ImGui::Button("构建")) service.RequestProjectBuild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(3);
        ImGui::EndDisabled();
        if (const auto* path = std::getenv(
                "TYE_TEST_STAGE2_EDITOR_BUILD_CLICK_TARGET")) {
            const auto low = ImGui::GetItemRectMin();
            const auto high = ImGui::GetItemRectMax();
            if (auto* target = std::fopen(path, "w")) {
                std::fprintf(target, "%.1f %.1f %.1f %.1f\n",
                    (low.x + high.x) * .5f,
                    (low.y + high.y) * .5f,
                    mainPos.x, mainPos.y);
                std::fclose(target);
            }
        }
        if (buildPanel && buildPanel->CanCancel) {
            ImGui::SameLine();
            if (ImGui::Button("Cancel Build"))
                service.RequestProjectBuildCancel();
        }
        if(ImGui::BeginMenu("帮助")) {
            ImGui::TextUnformatted("Take Your Engine");ImGui::Separator();
            ImGui::TextUnformatted("W / E / R   移动 / 旋转 / 缩放");
            ImGui::TextUnformatted("⌘ Z / ⇧ ⌘ Z   撤销 / 重做");ImGui::EndMenu();
        }
        SetEditorTitlebarDragRegion(_titlebar,34.f*_uiScale,
            ImGui::GetItemRectMax().x-mainPos.x+8.f*_uiScale,
            !ImGui::IsPopupOpen(nullptr,ImGuiPopupFlags_AnyPopupId));
        const char* projectLabel="Take Your Engine";
        const float labelWidth=ImGui::CalcTextSize(projectLabel).x;
        if(ImGui::GetCursorPosX()<width-labelWidth-15.f*_uiScale)
            ImGui::GetWindowDrawList()->AddText(
                {mainPos.x+width-labelWidth-12.f*_uiScale,mainPos.y+11.f*_uiScale},
                ImGui::GetColorU32(ImGuiCol_TextDisabled),projectLabel);
        ImGui::EndMainMenuBar();
    }
    ImGui::PopStyleColor();
    const float menuBarHeight = ImGui::GetFrameHeight();
    ImGui::PopStyleVar(3);
    const float documentHeight = nativeDocument ? 0.f : 31.f*_uiScale;
    const WindowSnapshot* worldView=nullptr;
    const char* worldName="World";
    if(hasWorkspace) {
        for(std::uint32_t i=0;i<workspaceInfo.WindowCount;++i)
            if(workspaceWindows[i].Content==WindowContentKind::Viewport && workspaceWindows[i].ViewIdentity==2)
                worldView=&workspaceWindows[i];
        for(std::uint32_t i=0;i<workspaceInfo.WidgetCount;++i)
            if(workspaceWidgets[i].Kind==TreeNode && workspaceWidgets[i].Depth==0 && workspaceWidgets[i].Icon==WidgetIcon::World) {
                worldName=workspaceWidgets[i].Content;break;
            }
    }
    if (!nativeDocument) {
    ImGui::SetNextWindowPos({mainPos.x,mainPos.y+menuBarHeight});
    ImGui::SetNextWindowSize({width,documentHeight});
    ImGui::SetNextWindowViewport(ImGui::GetMainViewport()->ID);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0.f, _uiScale});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize,0.f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,ImVec2{8.f*_uiScale,7.f*_uiScale});
    ImGui::PushStyleVar(ImGuiStyleVar_TabBarOverlineSize,2.f*_uiScale);
    ImGui::PushStyleColor(ImGuiCol_WindowBg,panel::Gray(tone::Gutter));
    ImGui::PushStyleColor(ImGuiCol_TabSelectedOverline,tone::Accent);
    ImGui::PushStyleColor(ImGuiCol_TabDimmedSelectedOverline,tone::Accent);
    if(ImGui::Begin("##tye-world-document",nullptr,ImGuiWindowFlags_NoDecoration |
            ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove)) {
        if (std::any_of(documents.begin(), documents.end(), [](const auto& value) { return value.Open; })) {
            if (ImGui::BeginTabBar("##world-documents",
                    ImGuiTabBarFlags_FittingPolicyScroll | ImGuiTabBarFlags_DrawSelectedOverline)) {
                for (const auto& item : documents) {
                    if (!item.Open || !item.Path.empty()) continue;
                    ImGui::PushID(static_cast<int>(item.World.Index));
                    ImGui::PushID(static_cast<int>(item.World.Generation));
                    bool open = true;
                    const auto flags = item.World == active && documentChanged
                        ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
                    const auto tabLabel = item.Name + "###world_document";
                    const bool selected = ImGui::BeginTabItem(tabLabel.c_str(), &open,
                        flags | ImGuiTabItemFlags_DecoratedLabel);
                    TraceUiItemForTest(0, item.World.Index, ("World document:" + item.Path).c_str());
                    if (selected) {
                        // A file open selects its document before this tab bar
                        // has consumed SetSelected. Do not replay the old tab.
                        if (item.World != active && !documentChanged)
                            service.SelectWorldDocument(item.World);
                        ImGui::EndTabItem();
                    }
                    if (!open) service.CloseWorldDocument(item.World);
                    ImGui::PopID();
                    ImGui::PopID();
                }
                ImGui::EndTabBar();
            }
        } else if(domain && document == documents.end()) {
            const auto low = ImGui::GetCursorScreenPos();
            const float tabWidth = DrawWorldTabLabel(nullptr, nullptr, worldName, nullptr) + 30.f * _uiScale;
            ImGui::InvisibleButton("##world-document",{tabWidth,30.f*_uiScale});
            if(ImGui::IsItemClicked() && worldView) domain->SubmitWindowAction(workspaceInfo.Stamp,
                worldView->Id,worldView->Open?ButtonEvent::Action::FocusWindow:ButtonEvent::Action::ReopenWindow);
            auto* draw=ImGui::GetWindowDrawList();const ImVec2 high{low.x+tabWidth,low.y+30.f*_uiScale};
            draw->AddRectFilled(low,high,ImGui::GetColorU32(panel::Gray(48)),5.f*_uiScale,ImDrawFlags_RoundCornersTop);
            draw->AddLine({low.x+5.f*_uiScale,low.y+1.f*_uiScale},{high.x-5.f*_uiScale,low.y+1.f*_uiScale},
                IM_COL32(230,77,90,255),2.f*_uiScale);
            const ImRect labelBounds({low.x + 6.f * _uiScale,
                low.y + (30.f * _uiScale - ImGui::GetFontSize()) * .5f},
                {high.x - 27.f * _uiScale, high.y});
            DrawWorldTabLabel(draw, &labelBounds, worldName, nullptr);
            ImGui::SetCursorScreenPos({high.x-24.f*_uiScale,low.y+5.f*_uiScale});
            if(panel::IconButton("##close-world-document",panel::Glyph::Close,"关闭 World 视口",worldView && worldView->Open,false,20.f))
                domain->SubmitWindowAction(workspaceInfo.Stamp,worldView->Id,ButtonEvent::Action::CloseWindow);
        }
    }
    ImGui::End();ImGui::PopStyleColor(3);ImGui::PopStyleVar(4);
    }
    const float toolbarHeight = worldWorkspace && !nativeDocument ? 43.f * _uiScale : 0.f;
    if (toolbarHeight > 0) {
        ImGui::SetNextWindowPos({mainPos.x,mainPos.y+menuBarHeight+documentHeight});
        ImGui::SetNextWindowSize({width,toolbarHeight});
        ImGui::SetNextWindowViewport(ImGui::GetMainViewport()->ID);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,{12.f*_uiScale,6.f*_uiScale});
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize,0.f);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,{7.f*_uiScale,7.5f*_uiScale});
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,{5.f*_uiScale,0});
        ImGui::PushStyleColor(ImGuiCol_WindowBg,panel::Gray(tone::Raised));
        if (ImGui::Begin("##tye-world-toolbar", nullptr, ImGuiWindowFlags_NoDecoration |
                ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove)) {
            const auto separator = [&] {
                ImGui::SameLine();
                const auto p = ImGui::GetCursorScreenPos();
                ImGui::Dummy({1.f*_uiScale,30.f*_uiScale});
                ImGui::GetWindowDrawList()->AddLine({p.x,p.y+4.f*_uiScale},{p.x,p.y+30.f*_uiScale},
                    ImGui::GetColorU32(panel::Gray(tone::FieldBorder)));
                ImGui::SameLine();
            };
            panel::IconButton("##save",panel::Glyph::Save,"World 保存接口尚未接入",false,false,30.f);
            ImGui::SameLine();
            if (panel::IconButton("##content-locate",panel::Glyph::Folder,"打开内容抽屉",true,false,30.f)) {
                activateBottomBar(_bottomBar.Project);
            }
            separator();
            ImGui::SetNextItemWidth(126.f*_uiScale);
            constexpr const char* modes[]{"选择模式 · 移动","选择模式 · 旋转","选择模式 · 缩放"};
            if (ImGui::BeginCombo("##world-mode",modes[_gizmoMode-1])) {
                for (std::uint32_t index=0; index<3; ++index)
                    if (ImGui::Selectable(modes[index],_gizmoMode==index+1)) _gizmoMode=index+1;
                ImGui::EndCombo();
            }
            ImGui::SameLine();
            panel::IconButton("##add-object",panel::Glyph::Add,"物体创建接口尚未接入",false,false,30.f);
            separator();
            const float right = ImGui::GetWindowWidth()-80.f*_uiScale;
            DrawSimulationControls(service, active, mode, _uiScale, _frameCount, 68.f * _uiScale,
                                   {30.f * _uiScale, 30.f * _uiScale});
            ImGui::SameLine(std::max(ImGui::GetCursorPosX(),right));
            if (panel::IconButton("##layout",panel::Glyph::Monitor,"World 布局",true,false,30.f))
                ImGui::OpenPopup("##layout-options");
            if (ImGui::BeginPopup("##layout-options")) {
                worldLayouts();
                ImGui::EndPopup();
            }
            ImGui::SameLine();
            if (panel::IconButton("##settings",panel::Glyph::Settings,"设置",true,false,30.f)) {
                for (std::uint32_t i=0; i<workspaceInfo.WindowCount; ++i)
                    if (workspaceWindows[i].Layout==WindowLayout::Settings)
                        domain->SubmitWindowAction(workspaceInfo.Stamp,workspaceWindows[i].Id,
                            ButtonEvent::Action::ReopenWindow);
            }
            TraceUiRectForTest(0,0,{mainPos.x,mainPos.y+menuBarHeight+documentHeight},
                {mainPos.x+width,mainPos.y+menuBarHeight+documentHeight+toolbarHeight},"World toolbar","",true);
        }
        ImGui::End();
        ImGui::PopStyleColor();
        ImGui::PopStyleVar(4);
    }
    const float menuHeight=menuBarHeight+documentHeight+toolbarHeight;
    const bool hasWorldDocuments = std::any_of(documents.begin(), documents.end(),
        [](const WorldDocument& file) { return file.Open; });
    ImGui::SetNextWindowPos({mainPos.x, mainPos.y + menuHeight});
    ImGui::SetNextWindowSize({width,
        std::max(1.f, height - menuHeight - statusHeight)});
    ImGui::SetNextWindowViewport(ImGui::GetMainViewport()->ID);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2{0, 0});
    ImGui::Begin("##editor-dock-host", nullptr, DockHostFlags |
        (hasWorldDocuments ? ImGuiWindowFlags_NoInputs : 0));
    ImGui::PopStyleVar(3);
    const ImGuiID dockspace = ImGui::GetID("TYE/MainDockSpace/v4");
    const bool restoreWorkbench = std::exchange(_restoreWorkbench, false);
    if (restoreWorkbench) {
        _resetLayout = true;
        _worldLayoutShowsGame = false;
    }
    if (!_layoutValidated) {
        _layoutValidated = true;
        const auto invalid = [&](const char* title) {
            const auto key = ImHashStr(title);
            const bool hidden = std::any_of(_autoHideGroups.begin(),
                _autoHideGroups.end(), [key](const PanelAutoHideGroup& group) {
                    return std::find(group.MemberKeys.begin(),
                        group.MemberKeys.end(), key) != group.MemberKeys.end();
                });
            return !hidden && InvalidSavedPanelDock(title, dockspace);
        };
        for (const char* title : {"World###tye_world_view", "Game###tye_game_view",
                                 "Hierarchy###tye_hierarchy", "Inspector###tye_inspector",
                                 defaults::ProjectWindow::Spec.DockTitle, defaults::ConsoleWindow::Spec.DockTitle})
            _resetLayout |= invalid(title);
        for (std::uint32_t i = 0; i < workspaceInfo.WindowCount; ++i) {
            const auto& window = workspaceWindows[i];
            if (window.Presentation == WindowPresentation::Native) continue;
            char title[MaxTextBytes + 48]{};
            WorkspaceWindowTitle(window, title, worldViewportTitle.c_str());
            _resetLayout |= invalid(title);
        }
    }
    if (_resetLayout) {
        for (const auto& group : _autoHideGroups)
            if (ImGui::DockBuilderGetNode(group.OverlayDockId))
                ImGui::DockBuilderRemoveNode(group.OverlayDockId);
        ImGui::DockBuilderRemoveNode(dockspace);
        _panelChrome.clear();
        _autoHideGroups.clear();
        _showHierarchy = true;
        _showInspector = true;
        for (auto* pane : _bottomBar.Windows()) pane->SetOpen(true);
        _showWorld = _showGame = false;
        _reflectionProbes.OnClose();
        if (hasWorkspace)
            for (std::uint32_t i = 0; i < workspaceInfo.WindowCount; ++i) {
                const auto& window = workspaceWindows[i];
                if (window.Presentation != WindowPresentation::Native &&
                    (window.Content != WindowContentKind::Viewport || window.ViewIdentity == 2 || _worldLayoutShowsGame) &&
                    window.Closable && !window.Open)
                    domain->SubmitWindowAction(workspaceInfo.Stamp,
                        window.Id, ButtonEvent::Action::ReopenWindow);
            }
        _resetLayout = false;
    }
    const bool needsDefaultLayout = ImGui::DockBuilderGetNode(dockspace) == nullptr;
    if (needsDefaultLayout) {
        _autoHideGroups.clear(); _panelChrome.clear();
        // World documents cover this dockspace. Their content browser stays
        // reachable from the two named drawers in the main status bar.
        _collapseDefaultContent = !workspaceInfo.WindowCount || worldWorkspace;
        _focusDefaultWorld = true;
        BuildDefaultDockLayout(dockspace,
            {width, std::max(1.f, height - menuHeight - statusHeight)},
            hasWorkspace
                ? std::span<const WindowSnapshot>(workspaceWindows.data(),
                    workspaceInfo.WindowCount)
                : std::span<const WindowSnapshot>{}, worldViewportTitle.c_str(),
            _worldLayoutShowsGame);
    }
    if (_focusDefaultWorld && hasWorkspace && !nativeDocument) {
        const auto game = std::find_if(workspaceWindows.begin(),workspaceWindows.begin()+workspaceInfo.WindowCount,
            [](const auto& window) { return window.Content==WindowContentKind::Viewport && window.ViewIdentity==1; });
        const auto world = std::find_if(workspaceWindows.begin(),workspaceWindows.begin()+workspaceInfo.WindowCount,
            [](const auto& window) { return window.Content==WindowContentKind::Viewport && window.ViewIdentity==2; });
        if (world!=workspaceWindows.begin()+workspaceInfo.WindowCount) {
            if (!_worldLayoutShowsGame && game!=workspaceWindows.begin()+workspaceInfo.WindowCount && game->Closable && game->Open)
                domain->SubmitWindowAction(workspaceInfo.Stamp,game->Id,ButtonEvent::Action::CloseWindow);
            domain->SubmitWindowAction(workspaceInfo.Stamp,world->Id,ButtonEvent::Action::FocusWindow);
            _focusDefaultWorld=false;
        }
    }
    const ImVec2 panelHostMin{mainPos.x, mainPos.y + menuHeight};
    const ImVec2 panelHostMax{mainPos.x + width,
                               mainPos.y + height - statusHeight};
    if (hasWorldDocuments && (!_documentDrawersReady || needsDefaultLayout)) {
        EnsureMainContentDrawer(_panelChrome, _autoHideGroups, _uiScale);
        _collapseDefaultContent = false;
    }
    _documentDrawersReady = hasWorldDocuments;
    ProcessAutoHideGroups(_panelChrome, _autoHideGroups, dockspace);
    ImGui::PushStyleColor(ImGuiCol_Border, tone::Gray(tone::DockDivider));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
    // The document dock covers the project dock in the main window. Keep the
    // covered layout alive without letting its background obscure the World.
    if (!hasWorldDocuments) ReserveDockTopEdge();
    ImGui::DockSpace(dockspace, {0,0}, hasWorldDocuments ? ImGuiDockNodeFlags_KeepAliveOnly : 0);
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    ImGui::End();
    ImGuiWindowClass worldDocumentClass{};
    worldDocumentClass.ClassId = ImHashStr(WorldDocumentDockClass);
    worldDocumentClass.DockingAllowUnclassed = false;
    worldDocumentClass.DockNodeFlagsOverrideSet |=
        ImGuiDockNodeFlags_TallTabBar | ImGuiDockNodeFlags_NoCloseButton;
    worldDocumentClass.TabItemFlagsOverrideSet |= ImGuiTabItemFlags_DecoratedLabel;
    const ImVec2 documentTop{mainPos.x, mainPos.y+menuBarHeight};
    const auto documentPadding = ImVec2{ImGui::GetStyle().FramePadding.x,
        std::max(ImGui::GetStyle().FramePadding.y, std::ceil(ImGui::GetFontSize() * .75f))};
    const ImRect documentDropStrip(documentTop,
        {mainPos.x + width, documentTop.y + ImGui::GetFontSize() + 2.f * documentPadding.y + 8.f * _uiScale});
    ImGuiID documentDockspace = 0;
    if (hasWorldDocuments) {
        ImGui::SetNextWindowPos(documentTop);
        ImGui::SetNextWindowSize({width, std::max(1.f,height-menuBarHeight-statusHeight)});
        ImGui::SetNextWindowViewport(ImGui::GetMainViewport()->ID);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0,0});
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
        ImGui::Begin("##world-document-host", nullptr, DockHostFlags | ImGuiWindowFlags_NoSavedSettings);
        documentDockspace = ImGui::GetID("##top-document-dock");
        // The dock host also paints behind populated tab contents. Leave the
        // embedded Metal scene visible through that background.
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4{0,0,0,0});
        ImGui::PushStyleColor(ImGuiCol_TitleBg, panel::Gray(tone::Gutter));
        ImGui::PushStyleColor(ImGuiCol_TitleBgActive, panel::Gray(tone::Gutter));
        ImGui::DockSpace(documentDockspace, {0,0}, ImGuiDockNodeFlags_NoDockingSplit |
            ImGuiDockNodeFlags_PassthruCentralNode, &worldDocumentClass);
        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor(3);
        const bool dragging = std::any_of(_worldWorkspaceWindows.begin(), _worldWorkspaceWindows.end(),
            [](const WorldWorkspaceWindow& host) {
                return host.DraggingDocumentTab || host.DraggingNativeTitle;
            });
        if (dragging) {
            ImVec2 mouse = ImGui::GetIO().MousePos;
            if (std::any_of(_worldWorkspaceWindows.begin(), _worldWorkspaceWindows.end(),
                    [](const WorldWorkspaceWindow& host) { return host.DraggingNativeTitle; }))
                SDL_GetGlobalMouseState(&mouse.x, &mouse.y);
            const bool over = documentDropStrip.Contains(mouse);
            auto* draw = ImGui::GetForegroundDrawList(ImGui::GetMainViewport());
            draw->AddRectFilled(documentDropStrip.Min, documentDropStrip.Max,
                ImGui::GetColorU32(over ? panel::Selection() : panel::Gray(tone::Raised)));
            if (over) draw->AddRect(documentDropStrip.Min, documentDropStrip.Max, ImGui::GetColorU32(tone::Accent));
            draw->AddText({documentTop.x+10.f*_uiScale,documentTop.y+6.f*_uiScale},
                ImGui::GetColorU32(ImGuiCol_Text), "拖到这里以停靠 World 文档");
        }
        TraceUiRectForTest(0, 0, documentDropStrip.Min, documentDropStrip.Max, "World document dock strip", "", true);
        ImGui::End();
    }
    CollapseAutoHideForExternalPanelDrag(_panelChrome, _autoHideGroups,
        panelHostMin, panelHostMax);

    ImGui::SetNextWindowPos(
        {mainPos.x, mainPos.y + height - statusHeight}, ImGuiCond_Always);
    ImGui::SetNextWindowSize({width, statusHeight}, ImGuiCond_Always);
    ImGui::SetNextWindowViewport(ImGui::GetMainViewport()->ID);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, panel::Gray(32));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                        ImVec2{6.f * _uiScale, 4.f * _uiScale});
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,
                        ImVec2{8.f * _uiScale, 0.f});
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2{0.f, 0.f});
    if (ImGui::Begin("##tye-status-bar", nullptr,
            ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
            ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings)) {
        const auto top = ImGui::GetWindowPos();
        DrawDockDivider(top, {top.x + ImGui::GetWindowWidth(), top.y + ImGui::GetStyle().DockingSeparatorSize});
        const char* status = !domain ? "No active World" :
            mode == SimulationMode::Running ? "Simulation running" :
            mode == SimulationMode::Paused ? "Simulation paused" :
            "Simulation stopped";
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2{8.f*_uiScale, 3.f*_uiScale});
        for (auto* pane : _bottomBar.Windows()) {
            if (pane != &_bottomBar.Project) ImGui::SameLine();
            if (ImGui::Button(pane->Description().Button)) activateBottomBar(*pane, true);
            TraceUiItemForTest(0, 0, pane == &_bottomBar.Project ? "Content drawer" : "Output Log drawer");
            if (pane != &_bottomBar.Project) continue;
            if (const auto* path = std::getenv("TYE_TEST_STAGE2_EDITOR_AUTO_HIDE_TAB_TARGET"))
                if (auto* target = std::fopen(path,"w")) {
                    const auto low=ImGui::GetItemRectMin(), high=ImGui::GetItemRectMax();
                    std::fprintf(target,"%.1f %.1f %.1f %.1f\n",(low.x+high.x)*.5f,(low.y+high.y)*.5f,
                        (low.x+high.x)*.5f,(low.y+high.y)*.5f); std::fclose(target);
                }
        }
        ImGui::PopStyleVar();
        ImGui::SameLine(0, 12.f*_uiScale);
        const auto origin = ImGui::GetCursorScreenPos();
        const float available = ImGui::GetContentRegionAvail().x;
        const float consoleWidth = std::max(80.f,
            available - std::max(120.f * _uiScale, available * .28f));
        ImGui::InvisibleButton("##status_console",
            {consoleWidth, ImGui::GetContentRegionAvail().y});
        if (ImGui::IsItemClicked()) {
            if (console) _consoleRenderer.SelectLatest(*console);
            activateBottomBar(_bottomBar.Console);
        }
        const auto* latest = console && !console->Events.empty()
            ? &console->Events.back() : nullptr;
        const char* summary = latest ? latest->Message.c_str() : "Console";
        char counts[96]{};
        std::snprintf(counts, sizeof(counts), "Log %u   Warn %u   Error %u",
            console ? console->InfoCount : 0,
            console ? console->WarningCount : 0,
            console ? console->ErrorCount : 0);
        auto* draw = ImGui::GetWindowDrawList();
        const float lineY = origin.y +
            (statusHeight - ImGui::GetTextLineHeight()) * .5f - 2.f * _uiScale;
        const float countWidth = ImGui::CalcTextSize(counts).x;
        const float countX = origin.x + std::max(0.f,
            consoleWidth - countWidth - 6.f * _uiScale);
        const auto color = ImGui::GetColorU32(latest &&
            (latest->Level == Severity::RecoverableError ||
             latest->Level == Severity::CoreFatal)
                ? ImVec4{.95f, .42f, .38f, 1.f} :
            latest && latest->Level == Severity::Warning
                ? ImVec4{.95f, .70f, .27f, 1.f} :
                  ImVec4{.72f, .76f, .79f, 1.f});
        draw->PushClipRect(origin,
            {std::max(origin.x, countX - 8.f * _uiScale),
             origin.y + statusHeight}, true);
        draw->AddText({origin.x + 4.f * _uiScale, lineY}, color, summary);
        draw->PopClipRect();
        draw->AddText({countX, lineY},
            ImGui::GetColorU32(ImGuiCol_Text), counts);
        draw->AddLine({origin.x + consoleWidth, origin.y},
            {origin.x + consoleWidth, origin.y + statusHeight},
            ImGui::GetColorU32(ImGuiCol_Border));
        draw->AddText({origin.x + consoleWidth + 10.f * _uiScale, lineY},
            ImGui::GetColorU32(ImGuiCol_Text), status);
    }
    ImGui::End();
    ImGui::PopStyleVar(4);
    ImGui::PopStyleColor();

    // Footer expansion must establish its dockspace before the same-frame panels.
    DrawAutoHideOverlays(_autoHideGroups, panelHostMin, panelHostMax);

    if ((!hasWorkspace || workspaceInfo.WindowCount == 0) && _showHierarchy) {
        constexpr auto* title = "Hierarchy###tye_hierarchy";
        auto& chrome = ChromeFor(_panelChrome, _autoHideGroups, title,
            WindowDockHint::Left,
            0, _frameCount);
        const auto panel = BeginPanel(chrome, title, panelHostMin, panelHostMax,
                                      dockspace);
        if (panel.Active) {
            DrawPanelChrome(chrome, nullptr, _panelChrome, panelMenuRequest, true, true);
            if (domain) ImGui::Text("World %u", active.Index);
            else ImGui::TextDisabled("No active World");
        }
        EndPanel(chrome, panel);
    }
    const auto drawViewport = [&](std::uint64_t identity, LiveView view) {
        const auto end = workspaceWindows.begin() + workspaceInfo.WindowCount;
        const auto found = hasWorkspace
            ? std::find_if(workspaceWindows.begin(), end,
                [identity](const WindowSnapshot& window) {
                    return window.Content == WindowContentKind::Viewport &&
                           window.ViewIdentity == identity;
                }) : end;
        // The Editor already reserves these two generic viewport shells in its
        // dock layout. Their visibility does not require an activated World;
        // project-owned declarations take over the same ImGui identities later.
        const bool emptyView = !domain;
        const bool emptyViewOpen = view == LiveView::World ? _showWorld : _showGame;
        if ((found == end && (!emptyView || !emptyViewOpen)) ||
            (found != end && !found->Open))
            return ViewPanel(false, _views, view, _uiScale);
        const auto* declared = found == end ? nullptr : &*found;
        char title[MaxTextBytes + 48]{};
        if (view == LiveView::World && document != documents.end())
            std::snprintf(title, sizeof(title), "%s", worldViewportTitle.c_str());
        else if (declared) WorkspaceWindowTitle(*declared, title);
        else std::snprintf(title, sizeof(title), "%s###tye_%s_view",
            view == LiveView::World ? "World" : "Game",
            view == LiveView::World ? "world" : "game");
        auto& chrome = ChromeFor(_panelChrome, _autoHideGroups, title,
            declared ? declared->Dock : WindowDockHint::Center,
            declared ? declared->Id : 0, _frameCount);
        if (declared && declared->Focused && declared->FocusSerial > _appliedFocusSerial &&
            chrome.AutoHide) chrome.Expanded = true;
        if (chrome.AutoHide && !chrome.Expanded)
            return ViewPanel(false, _views, view, _uiScale);
        if (declared && !chrome.AutoHide && declared->Bounds.Width > 0 &&
            declared->Bounds.Height > 0) {
            ImGui::SetNextWindowPos({mainPos.x + declared->Bounds.X,
                                      mainPos.y + declared->Bounds.Y},
                                    ImGuiCond_FirstUseEver);
            ImGui::SetNextWindowSize({declared->Bounds.Width,
                                      declared->Bounds.Height},
                                     ImGuiCond_FirstUseEver);
        } else if (declared && !chrome.AutoHide) {
            if (const auto dock = DockIdForHint(declared->Dock))
                ImGui::SetNextWindowDockID(dock, ImGuiCond_FirstUseEver);
        }
        if (declared) ApplyWorkspaceFocus(*declared, title, _appliedFocusSerial);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2{0, 0});
        const auto panel = BeginPanel(chrome, title, panelHostMin,
            panelHostMax, dockspace, ImGuiWindowFlags_NoBackground |
                (document != documents.end() && view == LiveView::Game
                    ? ImGuiWindowFlags_NoFocusOnAppearing : 0),
            false, nullptr);
        bool visible = false;
        if (panel.Active) {
            DrawPanelChrome(chrome, declared, _panelChrome, panelMenuRequest, false, emptyView);
            if (emptyView) {
                // No view target, simulation controls or input route is
                // published until a real WorldLocal supplies the content.
                ImGui::Indent(12.f * _uiScale);
                ImGui::Dummy({0, 12.f * _uiScale});
                ImGui::TextDisabled("No active World");
                ImGui::TextDisabled("Open a .world file from Project.");
                ImGui::Unindent(12.f * _uiScale);
                visible = true;
            } else {
                visible = ViewPanel(true, _views, view, _uiScale);
            }
        } else {
            ViewPanel(false, _views, view, _uiScale);
        }
        EndPanel(chrome, panel);
        ImGui::PopStyleVar();
        return visible;
    };
    bool worldVisible = !nativeDocument && drawViewport(2, LiveView::World);
    bool gameVisible = !nativeDocument && drawViewport(1, LiveView::Game);
    if (const auto* path = std::getenv("TYE_TEST_STAGE2_GAME_FOCUS_TARGET")) {
        const auto worldPanel = _views.Panel(LiveView::World);
        const auto gamePanel = _views.Panel(LiveView::Game);
        if (worldPanel && gamePanel && worldPanel->Visible &&
            gamePanel->Visible) {
            char temporary[4096];
            const int size = std::snprintf(temporary, sizeof(temporary),
                                            "%s.tmp", path);
            if (size > 0 && static_cast<std::size_t>(size) < sizeof(temporary))
                if (auto* output = std::fopen(temporary, "w")) {
                    const auto center = [](ViewportBounds bounds) {
                        return ImVec2{bounds.X + bounds.Width * .5f,
                                      bounds.Y + bounds.Height * .5f};
                    };
                    const auto game = center(gamePanel->Bounds);
                    const auto world = center(worldPanel->Bounds);
                    const int written = std::fprintf(output,
                        "%llu %.1f %.1f %.1f %.1f %u %u\n",
                        static_cast<unsigned long long>(_frameCount),
                        game.x, game.y, world.x, world.y,
                        gamePanel->Focused, worldPanel->Focused);
                    if (std::fclose(output) == 0 && written > 0)
                        std::rename(temporary, path);
                }
        }
    }
    const auto drawBottomBarPane = [&](EditorBottomBarWindow& pane, const char* trace, auto&& draw) {
        if (!pane.IsOpen()) return;
        const auto& spec = pane.Description();
        auto& chrome = ChromeFor(_panelChrome, _autoHideGroups, spec.DockTitle, pane.Dock, 0, _frameCount);
        const auto panel = BeginPanel(chrome, spec.DockTitle, panelHostMin, panelHostMax, dockspace);
        if (panel.Active) {
            DrawPanelChrome(chrome, nullptr, _panelChrome, panelMenuRequest, true, true);
            TraceUiRectForTest(0, spec.Id, ImGui::GetWindowPos(),
                {ImGui::GetWindowPos().x + ImGui::GetWindowSize().x,
                 ImGui::GetWindowPos().y + ImGui::GetWindowSize().y}, trace,
                ImGui::GetWindowViewport() == ImGui::GetMainViewport() &&
                    ImGui::GetCurrentWindow()->DockNode ? "embedded" : "floating");
            draw();
        }
        EndPanel(chrome, panel);
    };
    drawBottomBarPane(_bottomBar.Project, "Content drawer body", [&] {
            if(buildPanel) {
                if (const auto* path = std::getenv(
                        "TYE_TEST_STAGE2_EDITOR_BUILD_UI_TRACE")) {
                    if (auto* trace = std::fopen(path, "a")) {
                        std::fprintf(trace, "build %llu %u %u %u %s\n",
                            static_cast<unsigned long long>(_frameCount),
                            static_cast<unsigned>(buildPanel->Phase),
                            buildPanel->CanStart, buildPanel->CanCancel,
                            buildPanel->ErrorCode.empty() ? "-" :
                                buildPanel->ErrorCode.c_str());
                        std::fclose(trace);
                    }
                }
            }
            if (buildPanel && buildPanel->Phase!=BuildPanelPhase::Idle) {
                const bool failed = buildPanel->Phase == BuildPanelPhase::Failed;
                const bool succeeded = buildPanel->Phase == BuildPanelPhase::Succeeded;
                const bool busy = buildPanel->Phase == BuildPanelPhase::Running ||
                    buildPanel->Phase == BuildPanelPhase::CancelRequested;
                const ImVec4 statusColor = failed ? ImVec4{1.f, 70.f/255.f, 85.f/255.f, 1.f} :
                    succeeded ? ImVec4{50.f/255.f, 213.f/255.f, 131.f/255.f, 1.f} :
                    busy ? ImVec4{1.f, 181.f/255.f, 46.f/255.f, 1.f} :
                    ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
                const char* status = buildPanel->Phase == BuildPanelPhase::Idle &&
                    !buildPanel->CanStart ? "Build unavailable" : BuildStatusLabel(buildPanel->Phase);
                const auto buildOrigin = ImGui::GetCursorScreenPos();
                const float buildCursorY = ImGui::GetCursorPosY();
                ImGui::Dummy({8.f * _uiScale, 28.f * _uiScale});
                ImGui::GetWindowDrawList()->AddCircleFilled(
                    {buildOrigin.x + 4.f * _uiScale, buildOrigin.y + 14.f * _uiScale},
                    3.5f * _uiScale, ImGui::GetColorU32(statusColor));
                ImGui::SameLine(0, 8.f * _uiScale);
                ImGui::SetCursorPosY(buildCursorY + 7.f * _uiScale);
                ImGui::TextColored(statusColor, "%s", status);
                if (ImGui::IsItemHovered() && succeeded)
                    ImGui::SetTooltip("Build succeeded. Module acceptance is reported separately by the runtime.");
                const auto& diagnostic = buildPanel->ErrorMessage.empty() ?
                    buildPanel->DiagnosticMessage : buildPanel->ErrorMessage;
                if (!diagnostic.empty() && ImGui::GetContentRegionAvail().x > 180.f * _uiScale) {
                    ImGui::SameLine();
                    const auto low = ImGui::GetCursorScreenPos();
                    const float extent = std::max(1.f, ImGui::GetContentRegionAvail().x);
                    ImGui::Dummy({extent, ImGui::GetTextLineHeight()});
                    const auto high = ImGui::GetItemRectMax();
                    ImGui::PushStyleColor(ImGuiCol_Text, statusColor);
                    ImGui::RenderTextEllipsis(ImGui::GetWindowDrawList(), low, high,
                        high.x, diagnostic.c_str(), nullptr, nullptr);
                    ImGui::PopStyleColor();
                    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", diagnostic.c_str());
                } else if (!diagnostic.empty() && ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s", diagnostic.c_str());
                ImGui::SetCursorPosY(buildCursorY + 35.f * _uiScale);
                ImGui::Separator();
            }
            const auto directoryPanel = service.ReadDirectoryPanel();
            if (directoryPanel) {
                const auto& project = *directoryPanel;
                if (const auto* path =
                        std::getenv("TYE_TEST_STAGE2_EDITOR_DIRECTORY_TRACE")) {
                    if (auto* trace = std::fopen(path, "a")) {
                        std::fprintf(trace, "snapshot %llu %s %zu %u\n",
                            static_cast<unsigned long long>(_frameCount),
                            project.Directory.empty() ? "." :
                                project.Directory.c_str(),
                            project.Entries.size(), project.Error.empty() ? 0u : 1u);
                        for (const auto& entry : project.Entries)
                            std::fprintf(trace, "entry %llu %u %s\n",
                                static_cast<unsigned long long>(_frameCount),
                                static_cast<unsigned>(entry.Kind),
                                entry.Path.c_str());
                        std::fclose(trace);
                    }
                }
                const auto targets = _projectRenderer.Draw(directoryPanel, service,
                    _projectIcons, _fileIconSettings.Preferences(),
                    static_cast<SDL_GPUDevice*>(_device), _uiScale);
                if (const auto* path = std::getenv(
                        "TYE_TEST_STAGE2_EDITOR_PROJECT_STATE_PATH")) {
                    char temporary[4096];
                    const int size = std::snprintf(temporary, sizeof(temporary),
                                                   "%s.tmp", path);
                    if (size > 0 && static_cast<std::size_t>(size) <
                            sizeof(temporary)) {
                        if (auto* state = std::fopen(temporary, "w")) {
                            const unsigned directory = project.Directory.empty()
                                ? 0u : project.Directory == "Assets" ? 1u
                                : project.Directory == "Assets/PNG" ? 2u : 3u;
                            const auto selected = service.ReadSelectedProjectFile();
                            const auto point = [](bool valid, float value) {
                                return valid ? value : -1.f;
                            };
                            const int written = std::fprintf(state,
                                "%llu %u %.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f %u %u\n",
                                static_cast<unsigned long long>(_frameCount),
                                directory,
                                point(targets.HasAssets, targets.Assets.x),
                                point(targets.HasAssets, targets.Assets.y),
                                point(targets.HasSymlink, targets.Symlink.x),
                                point(targets.HasSymlink, targets.Symlink.y),
                                point(targets.HasChild, targets.Child.x),
                                point(targets.HasChild, targets.Child.y),
                                point(targets.HasAncestor, targets.Ancestor.x),
                                point(targets.HasAncestor, targets.Ancestor.y),
                                point(targets.HasFile, targets.File.x),
                                point(targets.HasFile, targets.File.y),
                                targets.SelectedDirectory,
                                selected && selected->Path == "Assets/Fixture.fbx"
                                    ? 1u : 0u);
                            if (std::fclose(state) == 0 && written > 0)
                                std::rename(temporary, path);
                        }
                    }
                }
                if (targets.HasAssets && targets.HasSymlink) {
                    if (const auto* path = std::getenv(
                            "TYE_TEST_STAGE2_EDITOR_DIRECTORY_CLICK_TARGET")) {
                        if (auto* target = std::fopen(path, "w")) {
                            std::fprintf(target, "%.1f %.1f %.1f %.1f\n",
                                targets.Assets.x, targets.Assets.y,
                                targets.Symlink.x, targets.Symlink.y);
                            std::fclose(target);
                        }
                    }
                }
                if (targets.HasChild || targets.HasAncestor) {
                    if (const auto* path = std::getenv(
                            "TYE_TEST_STAGE2_EDITOR_DIRECTORY_CLICK_TARGET")) {
                        if (auto* target = std::fopen(path, "w")) {
                            const auto point = targets.HasChild
                                ? targets.Child : targets.Ancestor;
                            std::fprintf(target, "%.1f %.1f\n", point.x,
                                         point.y);
                            std::fclose(target);
                        }
                    }
                }
                if (targets.HasFile) {
                    if (const auto* path = std::getenv(
                            "TYE_TEST_STAGE2_EDITOR_FILE_CLICK_TARGET")) {
                        if (auto* target = std::fopen(path, "w")) {
                            std::fprintf(target, "%.1f %.1f\n",
                                         targets.File.x, targets.File.y);
                            std::fclose(target);
                        }
                    }
                }
            } else ImGui::TextDisabled("No project directory");
    });
    drawBottomBarPane(_bottomBar.Console, "Output Log drawer body", [&] {
        _consoleRenderer.Draw(service, console, _uiScale);
    });
    if (const auto* path = std::getenv(
            "TYE_TEST_STAGE2_EDITOR_PROJECT_SELECTION_TRACE")) {
        if (auto* trace = std::fopen(path, "a")) {
            const auto selected = service.ReadSelectedProjectFile();
            std::fprintf(trace, "selection %llu %s\n",
                static_cast<unsigned long long>(_frameCount),
                selected ? selected->Path.c_str() : "-");
            std::fclose(trace);
        }
    }

    auto selectedFile = service.ReadSelectedProjectFile();
    auto projectAuthor=service.ReadProjectAuthor();
    const auto drawProjectAuthor=[&](PanelChromeState& chrome)->bool {
        if(!projectAuthor)return false;
        SnapshotInfo info;
        if(projectAuthor->Describe(&info)!=Ok || !info.WindowCount)return false;
        std::vector<WindowSnapshot> windows(info.WindowCount);
        std::vector<WidgetSnapshot> widgets(info.WidgetCount);
        if(projectAuthor->Read(windows.data(),windows.size(),widgets.data(),widgets.size(),&info)!=Ok)return false;
        const auto window=std::find_if(windows.begin(),windows.end(),[](const auto& w){return w.Content==WindowContentKind::Widgets && w.Open && w.Layout==WindowLayout::Inspector;});
        if(window==windows.end())return false;
        DrawWorkspaceWindow(service,*projectAuthor,info,*window,widgets,_numericEdits,_textEdits,_projectIcons,
            static_cast<SDL_GPUDevice*>(_device),nullptr,nullptr,nullptr,chrome);
        return true;
    };
    const auto inspectorEnd = workspaceWindows.begin() + workspaceInfo.WindowCount;
    const auto primaryInspector = std::find_if(workspaceWindows.begin(), inspectorEnd,
        [](const auto& window) {
            return window.Layout == WindowLayout::Inspector &&
                window.Dock == WindowDockHint::Right;
        });
    const bool hasPrimaryInspector = !nativeDocument && hasWorkspace && primaryInspector != inspectorEnd;
    const bool projectFileInspector = selectedFile && hasPrimaryInspector && !projectAuthor &&
        ProjectIconFor({selectedFile->Path, selectedFile->Name,
            DirectoryPanelEntryKind::File}) == ProjectIconKind::Material;
    const bool hasRetainedInspector = std::any_of(_layoutPanelBindings.begin(), _layoutPanelBindings.end(),
        [](const LayoutPanelBinding& binding) {
            return !binding.Workspace.IsValid() && binding.Open &&
                   binding.Declaration.Layout == WindowLayout::Inspector;
        });
    if (!hasPrimaryInspector && !hasRetainedInspector && _showInspector &&
        (selectedFile || !hasWorkspace || workspaceInfo.WindowCount == 0)) {
        constexpr auto* title = "Inspector###tye_inspector";
        auto& chrome = ChromeFor(_panelChrome, _autoHideGroups, title,
            WindowDockHint::Right, 0, _frameCount);
        const auto panel = BeginPanel(chrome, title, panelHostMin, panelHostMax, dockspace);
        if (panel.Active) {
            DrawPanelChrome(chrome, nullptr, _panelChrome, panelMenuRequest, true, true);
            if(!drawProjectAuthor(chrome)){
                if(selectedFile)DrawProjectFileDetails(*selectedFile,0,_frameCount);
                else ImGui::TextDisabled("No selection");
            }
        }
        EndPanel(chrome, panel);
    }

    InspectorInputProbe inspectorInputProbe{};
    auto* inspectorProbe = std::getenv(
        "TYE_TEST_STAGE2_INSPECTOR_INPUT_STATE") || std::getenv(
        "TYE_TEST_STAGE2_SCENE_CONTROLS_STATE") ? &inspectorInputProbe : nullptr;
    // Keep a layout slot when another data space does not publish its panel.
    // The slot owns only copied metadata and an optional document identity.
    if (hasWorkspace && !nativeDocument) {
        for (std::uint32_t i = 0; i < workspaceInfo.WindowCount; ++i) {
            const auto& pane = workspaceWindows[i];
            if (pane.Binding == PanelBinding{}) continue;
            const auto known = std::find_if(_layoutPanelBindings.begin(), _layoutPanelBindings.end(),
                [&](const LayoutPanelBinding& binding) {
                    return !binding.Workspace.IsValid() && binding.Declaration.Id == pane.Id;
                });
            if (known == _layoutPanelBindings.end() && _layoutPanelBindings.size() < MaxWindows)
                _layoutPanelBindings.push_back({pane, {}, pane.Open});
        }
    }
    struct DataSpaceFrame final {
        WorldHandle Handle;
        std::shared_ptr<World> Domain;
        SnapshotInfo Info{};
        std::vector<WindowSnapshot> Windows;
        std::vector<WidgetSnapshot> Widgets;
    };
    std::vector<std::unique_ptr<DataSpaceFrame>> otherFrames;
    const auto readSpace = [&](WorldHandle handle) -> const DataSpaceFrame* {
        for (const auto& frame : otherFrames)
            if (frame->Handle == handle) return frame.get();
        auto owner = service.ReadOpenWorldDocument(handle);
        SnapshotInfo info;
        if (!owner || owner->Describe(&info) != Ok) return nullptr;
        auto frame = std::make_unique<DataSpaceFrame>();
        frame->Handle = handle;
        frame->Domain = std::move(owner);
        frame->Windows.resize(info.WindowCount);
        frame->Widgets.resize(info.WidgetCount);
        if (frame->Domain->Read(frame->Windows.data(), frame->Windows.size(),
                frame->Widgets.data(), frame->Widgets.size(), &frame->Info) != Ok)
            return nullptr;
        otherFrames.push_back(std::move(frame));
        return otherFrames.back().get();
    };
    const auto matchingPane = [](std::span<const WindowSnapshot> panes,
                                 const WindowSnapshot& declaration) -> const WindowSnapshot* {
        if (declaration.Binding.Space != EditorDataSpace::World) return nullptr;
        for (const auto& pane : panes)
            if (pane.Id == declaration.Id && pane.Layout == declaration.Layout &&
                pane.Binding == declaration.Binding && pane.Content == WindowContentKind::Widgets &&
                std::string_view(pane.MenuPath, pane.MenuPathSize) ==
                    std::string_view(declaration.MenuPath, declaration.MenuPathSize))
                return &pane;
        return nullptr;
    };
    const std::span activePanes(workspaceWindows.data(), workspaceInfo.WindowCount);
    ImGuiID requestedTabContext = 0;
    struct DocumentPaneTarget {
        ImGuiID Window;
        World* Owner;
        FrameStamp Stamp;
        std::uint64_t Pane;
    };
    std::vector<DocumentPaneTarget> documentPaneTargets;
    const auto registerDocumentTab = [&](const char* title, const WindowSnapshot& pane,
                                         World* owner, FrameStamp stamp) {
        if (!pane.Closable) return;
        const ImGuiID window = ImGui::GetCurrentWindow()->ID;
        documentPaneTargets.push_back({window, owner, stamp, pane.Id});
        if (RightClickedWindowTab(title)) requestedTabContext = window;
    };
    const auto bindingPlaceholder = [&](LayoutPanelBinding& binding, const char* reason) {
        if (ImGui::IsMouseReleased(ImGuiMouseButton_Right) &&
            ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows))
            requestedTabContext = ImGui::GetCurrentWindow()->ID;
        if (!reason) return;
        ImGui::Indent(9.f * _uiScale);
        ImGui::Dummy({0, 6.f * _uiScale});
        ImGui::TextUnformatted("无法绑定");
        TraceUiItemForTest(binding.Declaration.Id, 0, "Panel binding unavailable", reason);
        ImGui::TextWrapped("%s", reason);
        if (ImGui::Button("绑定到其他大窗口"))
            requestedTabContext = ImGui::GetCurrentWindow()->ID;
        ImGui::Unindent(9.f * _uiScale);
    };
    const auto drawBindingChoices = [&](LayoutPanelBinding& binding, const ImGuiWindow* window) {
        if (ImGui::MenuItem("跟随当前大窗口", nullptr, !binding.Target.IsValid()))
            binding.Target = {};
        TraceUiItemForTest(binding.Declaration.Id, 0, "Follow active data space");
        const auto workspace = binding.Workspace.IsValid() ? binding.Workspace : activeDocument;
        const auto currentBinding = binding.Target.IsValid() ? binding.Target : workspace;
        const auto host = std::find_if(_worldWorkspaceWindows.begin(), _worldWorkspaceWindows.end(),
            [&](const auto& value) { return value.Document == workspace; });
        const auto panelDockspace = binding.Workspace.IsValid() && host != _worldWorkspaceWindows.end()
            ? host->Dockspace : dockspace;
        const bool dockedInWorld = window && window->DockNode &&
            IsMainDockNode(window->DockNode->ID, panelDockspace);
        bool anyCompatible = false;
        for (const auto& item : documents) {
            if (!item.Open) continue;
            const auto* frame = item.World == active ? nullptr : readSpace(item.World);
            const auto* source = item.World == active && worldWorkspace
                ? matchingPane(activePanes, binding.Declaration)
                : frame ? matchingPane(frame->Windows, binding.Declaration) : nullptr;
            if (!source) continue;
            anyCompatible = true;
            ImGui::PushID(static_cast<int>(item.World.Index));
            ImGui::PushID(static_cast<int>(item.World.Generation));
            const bool isDocked = dockedInWorld && item.World == workspace;
            const bool isBound = item.World == currentBinding;
            const char* badges = isDocked && isBound ? "当前停靠 · 当前绑定" :
                isDocked ? "当前停靠" : isBound ? "当前绑定" : nullptr;
            if (ImGui::MenuItem(item.Name.c_str(), badges, isBound)) {
                auto* sourceOwner = frame ? frame->Domain.get() : domain.get();
                const auto stamp = frame ? frame->Info.Stamp : workspaceInfo.Stamp;
                if (source->Open || (sourceOwner && sourceOwner->SubmitWindowAction(
                        stamp, source->Id, ButtonEvent::Action::ReopenWindow) == Ok))
                    binding.Target = item.World;
            }
            TraceUiItemForTest(binding.Declaration.Id, item.World.Index,
                ("Bind data space: " + item.Name).c_str(), badges ? badges : "");
            ImGui::PopID();
            ImGui::PopID();
        }
        if (!anyCompatible) ImGui::TextDisabled("没有可绑定的大窗口");
    };
    const auto drawBoundPane = [&](LayoutPanelBinding& binding, PanelChromeState& chrome) {
        const auto target = binding.Target.IsValid() ? binding.Target :
            binding.Workspace.IsValid() && binding.Workspace != activeDocument ? binding.Workspace : active;
        const auto* frame = target == active ? nullptr : readSpace(target);
        const auto* pane = target == active && worldWorkspace
            ? matchingPane(activePanes, binding.Declaration)
            : frame ? matchingPane(frame->Windows, binding.Declaration) : nullptr;
        const char* reason = nullptr;
        if (binding.Declaration.Binding.Space == EditorDataSpace::Blueprint)
            reason = "此面板需要蓝图的节点选择数据。";
        else if (binding.Target.IsValid() && std::none_of(documents.begin(), documents.end(),
                [&](const WorldDocument& doc) { return doc.Open && doc.World == binding.Target; }))
            reason = "原绑定的大窗口已关闭。";
        else if (binding.Target.IsValid() && target != active && !frame)
            reason = "目标 World 的面板数据尚未就绪。";
        else if (!pane)
            reason = binding.Target.IsValid()
                ? "绑定的大窗口没有发布此面板需要的 World 实体选择数据。"
                : "当前大窗口没有发布此面板需要的 World 实体选择数据。";
        bindingPlaceholder(binding, reason);
        if (reason || !pane) return;
        if (binding.Target.IsValid()) {
            const auto targetDoc = std::find_if(documents.begin(), documents.end(),
                [&](const WorldDocument& doc) { return doc.World == target; });
            if (targetDoc != documents.end()) {
                ImGui::TextDisabled("数据来源  %s", targetDoc->Name.c_str());
                TraceUiItemForTest(binding.Declaration.Id, target.Index, "Panel data space", targetDoc->Name.c_str());
                ImGui::Separator();
            }
        }
        if (frame) {
            if (!pane->Open) {
                ImGui::TextDisabled("目标 World 的面板已关闭");
                if (ImGui::Button("在目标 World 启用面板"))
                    frame->Domain->SubmitWindowAction(frame->Info.Stamp, pane->Id,
                        ButtonEvent::Action::ReopenWindow);
                return;
            }
            DrawWorkspaceWindow(service, *frame->Domain, frame->Info, *pane, frame->Widgets,
                _numericEdits, _textEdits, _projectIcons, static_cast<SDL_GPUDevice*>(_device),
                nullptr, nullptr, nullptr, chrome);
        } else if (selectedFile && hasPrimaryInspector && pane->Id == primaryInspector->Id && !projectFileInspector) {
            if (!drawProjectAuthor(chrome)) DrawProjectFileDetails(*selectedFile, pane->Id, _frameCount);
        } else {
            DrawWorkspaceWindow(service, *domain, workspaceInfo, *pane, workspaceWidgets,
                _numericEdits, _textEdits, _projectIcons, static_cast<SDL_GPUDevice*>(_device),
                previewApi, previewInstance, inspectorProbe, chrome);
        }
    };
    if (hasWorkspace && !nativeDocument) {
        for (std::uint32_t i = 0; i < workspaceInfo.WindowCount; ++i) {
            const auto& workspace = workspaceWindows[i];
            if (!workspace.Open ||
                workspace.Content == WindowContentKind::Viewport) continue;
            char title[MaxTextBytes + 48]{};
            WorkspaceWindowTitle(workspace, title, worldViewportTitle.c_str());
            auto& chrome = ChromeFor(_panelChrome, _autoHideGroups, title,
                workspace.Dock,
                workspace.Id, _frameCount);
            if (workspace.Focused && workspace.FocusSerial >
                    _appliedFocusSerial && chrome.AutoHide)
                ExpandAutoHideGroup(_panelChrome, _autoHideGroups,
                    chrome.GroupId);
            const bool native = workspace.Presentation ==
                WindowPresentation::Native;
            chrome.NativeOnly = native;
            if (native && !chrome.NativePlacementInitialized) {
                auto* saved = ImGui::FindWindowSettingsByID(ImHashStr(title));
                const bool docked = saved && saved->DockId;
                if (auto* existing = ImGui::FindWindowByName(title))
                    if (existing->DockId)
                        ImGui::DockContextProcessUndockWindow(
                            ImGui::GetCurrentContext(), existing, true);
                if (saved && docked) {
                    saved->DockId = 0;
                    saved->ViewportId = 0;
                    ImGui::MarkIniSettingsDirty();
                }
                if (!saved || docked) {
                    ImGui::SetNextWindowPos(
                        {mainPos.x + 90.f + workspace.Bounds.X,
                         mainPos.y + 60.f + workspace.Bounds.Y},
                        ImGuiCond_Always);
                    ImGui::SetNextWindowSize(
                        {workspace.Bounds.Width, workspace.Bounds.Height},
                        ImGuiCond_Always);
                }
                chrome.NativePlacementInitialized = true;
            }
            if (native) {
                ImGui::SetNextWindowSizeConstraints(
                    {workspace.MinWidth, workspace.MinHeight},
                    {FLT_MAX, FLT_MAX});
            } else if (!chrome.AutoHide && workspace.Bounds.Width > 0 &&
                    workspace.Bounds.Height > 0) {
                ImGui::SetNextWindowPos(
                    {mainPos.x + workspace.Bounds.X,
                     mainPos.y + workspace.Bounds.Y},
                                        ImGuiCond_FirstUseEver);
                ImGui::SetNextWindowSize({workspace.Bounds.Width,
                                          workspace.Bounds.Height},
                                         ImGuiCond_FirstUseEver);
            } else if (!chrome.AutoHide) {
                const auto dock = WorkspaceDockId(workspace,
                    std::span<const WindowSnapshot>(workspaceWindows.data(),
                        workspaceInfo.WindowCount), dockspace);
                if (NeedsWorkspaceDockPlacement(title, dockspace))
                    if (dock) ImGui::DockBuilderDockWindow(title, dock);
                if (dock)
                    ImGui::SetNextWindowDockID(dock, ImGuiCond_FirstUseEver);
            }
            ApplyWorkspaceFocus(workspace, title, _appliedFocusSerial);
            const bool flushContent = workspace.Layout == WindowLayout::Inspector ||
                workspace.Layout == WindowLayout::Hierarchy;
            if (flushContent) ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2{0, 0});
            const auto panel = BeginPanel(chrome, title, panelHostMin,
                panelHostMax, dockspace,
                (native ? ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoCollapse : 0) |
                (flushContent ? ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse : 0));
            if (flushContent) ImGui::PopStyleVar();
            if (native && panel.Began) {
                const auto* viewport = ImGui::GetWindowViewport();
                if (viewport != ImGui::GetMainViewport()) {
                    const auto id = static_cast<SDL_WindowID>(
                        reinterpret_cast<std::uintptr_t>(
                            viewport->PlatformHandle));
                    if (auto* owner = SDL_GetWindowFromID(id))
                        SDL_SetWindowMinimumSize(owner,
                            static_cast<int>(workspace.MinWidth),
                            static_cast<int>(workspace.MinHeight));
                }
            }
            if (panel.Active) {
                const auto binding = std::find_if(_layoutPanelBindings.begin(), _layoutPanelBindings.end(),
                    [&](const LayoutPanelBinding& value) {
                        return !value.Workspace.IsValid() && value.Declaration.Id == workspace.Id;
                    });
                const bool boundElsewhere = binding != _layoutPanelBindings.end() &&
                    binding->Target.IsValid() && binding->Target != active;
                auto presentation = workspace;
                if (boundElsewhere) presentation.Lockable = false;
                DrawPanelChrome(chrome, &presentation, _panelChrome, panelMenuRequest, !native);
                const bool settings = workspace.Layout == WindowLayout::Settings;
                const bool iconPage = settings && _fileIconSettings.Navigation(_uiScale);
                if (settings) ImGui::BeginChild("##settings_content", {0, 0});
                auto* settingsOwner = SDL_GetWindowFromID(static_cast<SDL_WindowID>(
                    reinterpret_cast<std::uintptr_t>(ImGui::GetWindowViewport()->PlatformHandle)));
                if (iconPage)
                    _fileIconSettings.Draw(_projectIcons, static_cast<SDL_GPUDevice*>(_device),
                        settingsOwner ? settingsOwner : SDL_GetWindowFromID(static_cast<SDL_WindowID>(_windowId)));
                else if (binding != _layoutPanelBindings.end() && workspace.Binding != PanelBinding{})
                    drawBoundPane(*binding, chrome);
                else if (selectedFile && hasPrimaryInspector &&
                    workspace.Id == primaryInspector->Id && !projectFileInspector){
                    if(!drawProjectAuthor(chrome))DrawProjectFileDetails(*selectedFile, workspace.Id, _frameCount);
                }
                else DrawWorkspaceWindow(service, *domain, workspaceInfo,
                                    workspace, workspaceWidgets,
                                    _numericEdits, _textEdits, _projectIcons,
                                    static_cast<SDL_GPUDevice*>(_device), previewApi, previewInstance,
                                    inspectorProbe, chrome);
                if (settings) ImGui::EndChild();
            }
            EndPanel(chrome, panel);
        }
    }
    for (auto& binding : _layoutPanelBindings) {
        const auto& declaration = binding.Declaration;
        if (binding.Workspace.IsValid() || !binding.Open || std::any_of(activePanes.begin(), activePanes.end(),
                [&](const WindowSnapshot& pane) { return pane.Id == declaration.Id; })) continue;
        char title[MaxTextBytes + 48]{};
        WorkspaceWindowTitle(declaration, title);
        auto& chrome = ChromeFor(_panelChrome, _autoHideGroups, title, declaration.Dock,
                                 declaration.Id, _frameCount);
        if (const auto dock = WorkspaceDockId(declaration, activePanes, dockspace))
            ImGui::SetNextWindowDockID(dock, ImGuiCond_FirstUseEver);
        const auto panel = BeginPanel(chrome, title, panelHostMin, panelHostMax, dockspace);
        if (panel.Active) {
            DrawPanelChrome(chrome, nullptr, _panelChrome, panelMenuRequest, true, true);
            drawBoundPane(binding, chrome);
        }
        EndPanel(chrome, panel);
    }
    // Each World document contains its own viewport dock and tool-pane dock.
    std::erase_if(_worldWorkspaceWindows, [&](const WorldWorkspaceWindow& host) {
        return std::none_of(documents.begin(), documents.end(), [&](const WorldDocument& file) {
            return file.World == host.Document && file.Open;
        });
    });
    for (const auto& file : documents) {
        if (!file.Open) continue;
        auto host = std::find_if(_worldWorkspaceWindows.begin(), _worldWorkspaceWindows.end(),
            [&](const auto& value) { return value.Document == file.World; });
        if (host == _worldWorkspaceWindows.end()) {
            _worldWorkspaceWindows.push_back({file.World});
            host = std::prev(_worldWorkspaceWindows.end());
        }
        if (restoreWorkbench) {
            host->ResetLayout = true;
            host->PreferredSideWidth = 0.f;
            host->Placement.RequestDock(_frameCount);
        }
        const bool isActive = file.World == activeDocument && nativeDocument;
        const auto* frame = isActive ? nullptr : readSpace(file.World);
        const SnapshotInfo& info = frame ? frame->Info : workspaceInfo;
        const std::span<const WindowSnapshot> panes = isActive ? activePanes :
            frame ? std::span<const WindowSnapshot>(frame->Windows) : std::span<const WindowSnapshot>{};
        const std::span<const WidgetSnapshot> widgets = isActive
            ? std::span<const WidgetSnapshot>(workspaceWidgets.data(), workspaceInfo.WidgetCount)
            : frame ? std::span<const WidgetSnapshot>(frame->Widgets) : std::span<const WidgetSnapshot>{};
        World* owner = isActive ? domain.get() : frame ? frame->Domain.get() : nullptr;
        if (restoreWorkbench) openDocumentViews(owner, info, panes, true);
        const std::string displayName = file.Path.empty() && documents.size() == 1 ? "World" : file.Name;
        const std::string title = displayName + defaults::WorldLayout::DocumentKey +
            std::to_string(file.World.Index) + "_" + std::to_string(file.World.Generation);
        const auto* existing = ImGui::FindWindowByName(title.c_str());
        const auto* moving = ImGui::GetCurrentContext()->MovingWindow;
        if (existing && moving && ImGui::IsMouseDragging(ImGuiMouseButton_Left) &&
            (moving == existing || (host->NativeWindow && moving == existing->RootWindowDockTree)))
            host->DraggingDocumentTab = true;
        if (host->DraggingNativeTitle) {
            ImVec2 mouse{};
            if (!(SDL_GetGlobalMouseState(&mouse.x, &mouse.y) & SDL_BUTTON_LMASK)) {
                if (documentDropStrip.Contains(mouse)) {
                    host->Placement.RequestDock(_frameCount + 1);
                    service.Select(file.World);
                }
                host->DraggingNativeTitle = false;
            }
        }
        if (host->DraggingDocumentTab && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            if (ImGui::IsMouseReleased(ImGuiMouseButton_Left) &&
                documentDropStrip.Contains(ImGui::GetIO().MousePos)) {
                host->Placement.RequestDock(_frameCount + 1);
                service.Select(file.World);
            }
            host->DraggingDocumentTab = false;
        }
        const auto* mainDock = ImGui::DockBuilderGetCentralNode(documentDockspace);
        using Placement = EditorLargeWindow::Placement::Action;
        const auto placement = host->Placement.Resolve(mainDock != nullptr, _frameCount);
        if (placement == Placement::Wait) continue;
        if (placement == Placement::Float) {
            ImGui::SetNextWindowDockID(0, ImGuiCond_Always);
            ImGui::SetNextWindowPos({mainPos.x+52.f*_uiScale, mainPos.y+64.f*_uiScale});
            ImGui::SetNextWindowSize({1080.f*_uiScale, 680.f*_uiScale});
            ImGui::SetNextWindowFocus();
        } else if (placement == Placement::Redock) {
            // ImGui may have queued its own drop on release. It commits in
            // NewFrame before we apply the top-strip fallback.
            if (!existing || !IsMainDockNode(existing->DockId, documentDockspace))
                ImGui::SetNextWindowDockID(mainDock->ID, ImGuiCond_Always);
            ImGui::SetNextWindowFocus();
        } else if (placement == Placement::InitialDock) {
            ImGui::SetNextWindowDockID(mainDock->ID, ImGuiCond_Always);
            ImGui::SetNextWindowCollapsed(false, ImGuiCond_Always);
            if (isActive) ImGui::SetNextWindowFocus();
        }
        ImGuiWindowClass windowClass = worldDocumentClass;
        windowClass.DockingAlwaysTabBar = true;
        windowClass.ViewportFlagsOverrideSet = ImGuiViewportFlags_NoAutoMerge;
        windowClass.ViewportFlagsOverrideClear = ImGuiViewportFlags_NoDecoration |
            ImGuiViewportFlags_NoTaskBarIcon;
        ImGui::SetNextWindowClass(&windowClass);
        ImGui::SetNextWindowSizeConstraints({680.f*_uiScale, 360.f*_uiScale}, {FLT_MAX, FLT_MAX});
        if (host->FocusSerial != file.FocusSerial) {
            ImGui::SetNextWindowFocus();
            if (auto* native = SDL_GetWindowFromID(static_cast<SDL_WindowID>(host->NativeWindow));
                native && !(SDL_GetWindowFlags(native) & SDL_WINDOW_HIDDEN))
                SDL_RaiseWindow(native);
            host->FocusSerial = file.FocusSerial;
            service.RequestWorldBuild(file.World, BuildPanelActionKind::WorldFocus);
        }
        bool open = true;
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0,0});
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, documentPadding);
        ImGui::PushStyleColor(ImGuiCol_TabSelectedOverline, tone::Accent);
        ImGui::PushStyleColor(ImGuiCol_TabDimmedSelectedOverline, tone::Accent);
        const bool visible = BeginWorkbenchWindow(title.c_str(), &open,
            ImGuiWindowFlags_NoBackground |
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
            (!isActive ? ImGuiWindowFlags_NoFocusOnAppearing : 0));
        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar(2);
        auto* documentWindow = ImGui::GetCurrentWindow();
        const auto* viewport = ImGui::GetWindowViewport();
        host->NativeWindow = viewport != ImGui::GetMainViewport()
            ? reinterpret_cast<std::uintptr_t>(viewport->PlatformHandle) : 0;
        const bool docked = documentWindow->DockNode != nullptr;
        const bool dockedToMain = docked && IsMainDockNode(documentWindow->DockId, documentDockspace);
        if (visible && docked && !isActive && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            const auto& context = *ImGui::GetCurrentContext();
            const bool clickedTab = context.HoveredId == documentWindow->TabId &&
                documentWindow->DC.DockTabItemRect.Contains(context.IO.MousePos);
            const bool clickedBody = context.HoveredWindow &&
                ImGui::IsWindowChildOf(context.HoveredWindow, documentWindow, true, false);
            if ((clickedTab || clickedBody) && service.Select(file.World))
                service.RequestWorldBuild(file.World, BuildPanelActionKind::WorldFocus);
        }
        TraceUiRectForTest(0, file.World.Index, ImGui::GetWindowPos(),
            {ImGui::GetWindowPos().x+ImGui::GetWindowSize().x,
             ImGui::GetWindowPos().y+ImGui::GetWindowSize().y},
            ("World document:" + file.Path).c_str(), std::to_string(host->NativeWindow).c_str(), true);
        if (docked && documentWindow->DockNode->TabBar)
            TraceUiRectForTest(0, file.World.Index, documentWindow->DC.DockTabItemRect.Min,
                documentWindow->DC.DockTabItemRect.Max, ("World tab:" + file.Path).c_str(),
                std::to_string(documentWindow->DockId).c_str(), true);
        if (!open) {
            ImGui::End();
            service.CloseWorldDocument(file.World);
            continue;
        }
        ImGuiWindowClass paneClass{};
        paneClass.DockingAllowUnclassed = false;
        ImGuiWindowClass viewClass{};
        viewClass.DockingAllowUnclassed = false;
        const auto drawSceneToolbar = [&] {
            const ImVec2 buttonSize{30.f * _uiScale, ImGui::GetFrameHeight()};
            const ImVec2 padding{8.f * _uiScale, std::round(3.f * _uiScale)};
            const float height = std::min(buttonSize.y + 2.f * padding.y, ImGui::GetContentRegionAvail().y);
            if (height <= 0.f) return;
            ImGui::PushStyleColor(ImGuiCol_ChildBg, panel::Gray(tone::Raised));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, padding);
            if (ImGui::BeginChild("##tools", {0, height}, ImGuiChildFlags_AlwaysUseWindowPadding,
                    ImGuiWindowFlags_NoScrollbar)) {
                if (panel::IconButton("##project", panel::Glyph::Folder, "打开项目内容", true, false, buttonSize)) {
                    activateBottomBar(_bottomBar.Project);
                    if (auto* projectWindow = SDL_GetWindowFromID(static_cast<SDL_WindowID>(_windowId));
                        projectWindow && !(SDL_GetWindowFlags(projectWindow) & SDL_WINDOW_HIDDEN))
                        SDL_RaiseWindow(projectWindow);
                }
                ImGui::SameLine();
                constexpr const char* channels[]{"最终画面","基础色","世界法线","粗糙度","金属度","阴影可见度","直接光","环境漫反射","环境镜面反射","自发光"};
                const auto selectedChannel=service.SceneChannel(file.World);
                if (selectedChannel<std::size(channels)) {
                    ImGui::SetNextItemWidth(116.f*_uiScale);
                    if (ImGui::BeginCombo("##scene-channel",channels[selectedChannel])) {
                        for (unsigned i=0;i<std::size(channels);++i) {
                            if (ImGui::Selectable(channels[i],i==selectedChannel)) service.SelectChannel(file.World,i);
                            TraceUiItemForTest(i,file.World.Index,channels[i]);
                        }
                        ImGui::EndCombo();
                    }
                    TraceUiItemForTest(0,file.World.Index,"Scene channels");
                    if (ImGui::IsItemHovered()) ImGui::SetTooltip("仅查看 Scene 前向几何通道，跳过独立材质和后期效果");
                    ImGui::SameLine();
                }
                ImGui::SetNextItemWidth(126.f*_uiScale);
                constexpr const char* modes[]{"选择模式 · 移动", "选择模式 · 旋转", "选择模式 · 缩放"};
                if (ImGui::BeginCombo("##world-mode", modes[_gizmoMode-1])) {
                    for (std::uint32_t i = 0; i < 3; ++i)
                        if (ImGui::Selectable(modes[i], _gizmoMode == i+1)) _gizmoMode = i+1;
                    ImGui::EndCombo();
                }
                if (isActive) {
                    ImGui::SameLine();
                    DrawSimulationControls(service, active, mode, _uiScale, _frameCount, 35.f * _uiScale, buttonSize);
                }
                ImGui::SameLine();
                if (panel::IconButton("##layout", panel::Glyph::Monitor, "World 布局", true, false, buttonSize))
                    ImGui::OpenPopup("##layout");
                TraceUiItemForTest(0, file.World.Index, "World workspace layout");
                if (ImGui::BeginPopup("##layout")) {
                    if (ImGui::MenuItem("恢复默认布局")) _restoreWorkbench = true;
                    ImGui::Separator();
                    if (dockedToMain) {
                        if (ImGui::MenuItem("浮动窗口")) host->Placement.RequestFloat();
                        TraceUiItemForTest(0, file.World.Index, "Float World window");
                        ImGui::Separator();
                    } else if (mainDock) {
                        if (ImGui::MenuItem("停靠回主窗口")) {
                            service.Select(file.World);
                            host->Placement.RequestDock(_frameCount + 1);
                        }
                        TraceUiItemForTest(0, file.World.Index, "Dock World to main window");
                        ImGui::Separator();
                    }
                    if (ImGui::MenuItem("场景编辑")) {
                        openDocumentViews(owner, info, panes, false);
                        host->ResetLayout = true;
                    }
                    TraceUiItemForTest(0, file.World.Index, "World document layout: Scene");
                    if (ImGui::MenuItem("场景与游戏")) {
                        openDocumentViews(owner, info, panes, true);
                        host->ResetLayout = true;
                    }
                    TraceUiItemForTest(0, file.World.Index, "World document layout: Scene and Game");
                    ImGui::EndPopup();
                }
                ImGui::SameLine();
                if (ImGui::Button("窗口")) ImGui::OpenPopup("##panels");
                TraceUiItemForTest(0, file.World.Index, "World document window menu");
                if (ImGui::BeginPopup("##panels")) {
                    if (isActive) _reflectionProbes.DrawMenu(file.World);
                    for (const auto& pane : panes) {
                        if (!pane.Closable) continue;
                        const char* label = pane.Title;
                        if (pane.Content == WindowContentKind::Viewport) {
                            if (pane.ViewIdentity == 2) label = defaults::SceneWindow::Caption;
                            else if (pane.ViewIdentity == 1) label = defaults::GameWindow::Caption;
                            else continue;
                        } else if (pane.Content != WindowContentKind::Widgets) continue;
                        if (ImGui::MenuItem(label, nullptr, pane.Open) && owner)
                            owner->SubmitWindowAction(info.Stamp, pane.Id,
                                pane.Open ? ButtonEvent::Action::FocusWindow : ButtonEvent::Action::ReopenWindow);
                        TraceUiItemForTest(pane.Id, file.World.Index, label);
                    }
                    ImGui::EndPopup();
                }
            }
            ImGui::EndChild();
            // Skip the item spacing added by EndChild before the Metal viewport.
            ImGui::SetCursorScreenPos({ImGui::GetItemRectMin().x, ImGui::GetItemRectMax().y});
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();
        };
        if (visible) {
            ReserveDockTopEdge();
            const auto area = ImGui::GetContentRegionAvail();
            const float paneDivider = ImGui::GetStyle().DockingSeparatorSize;
            const auto body = ImGui::GetCursorScreenPos();
            const float available = std::max(2.f, area.x - paneDivider);
            const float defaultSide = std::clamp(std::floor(std::min(defaults::WorldLayout::SideWidth * _uiScale,
                defaults::WorldLayout::MaxSideFraction * area.x)), 1.f, available - 1.f);
            const float minSide = std::min(defaultSide, std::round(200.f * _uiScale));
            const float minScene = std::min(available - defaultSide, std::round(360.f * _uiScale));
            float sideWidth = host->PreferredSideWidth > 0.f
                ? std::clamp(std::round(host->PreferredSideWidth * _uiScale), minSide, available - minScene)
                : defaultSide;
            float sceneWidth = available - sideWidth;
            // The view and tool docks are independent. Give their shared edge
            // the same extended hit area as a splitter inside a dock tree.
            const ImRect divider({body.x + sceneWidth, body.y},
                                 {body.x + sceneWidth + paneDivider, body.y + area.y});
            ImGui::PushStyleColor(ImGuiCol_Separator, tone::Gray(tone::DockDivider));
            if (ImGui::SplitterBehavior(divider, ImGui::GetID("##world-side-splitter"), ImGuiAxis_X,
                    &sceneWidth, &sideWidth, minScene, minSide, ImGui::GetCurrentContext()->WindowsBorderHoverPadding)
                && ImGui::IsItemEdited())
                host->PreferredSideWidth = sideWidth / _uiScale;
            ImGui::PopStyleColor();
            TraceUiRectForTest(0, file.World.Index, divider.Min, divider.Max, "World side splitter", "", true);
            ImGui::PushStyleColor(ImGuiCol_Border, tone::Gray(tone::DockDivider));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
            host->ViewDockspace = ImGui::GetID("##document-views");
            viewClass.ClassId = host->ViewDockspace;
            const bool hasDocumentViews = std::any_of(panes.begin(), panes.end(), [](const auto& pane) {
                return pane.Content == WindowContentKind::Viewport &&
                    (pane.ViewIdentity == 1 || pane.ViewIdentity == 2);
            });
            const bool existingViewDock = ImGui::DockBuilderGetNode(host->ViewDockspace) != nullptr;
            if (hasDocumentViews && (host->ResetLayout || !existingViewDock)) {
                ImGui::DockBuilderRemoveNode(host->ViewDockspace);
                ImGui::DockBuilderAddNode(host->ViewDockspace, ImGuiDockNodeFlags_DockSpace);
                ImGui::DockBuilderSetNodeSize(host->ViewDockspace, {sceneWidth, std::max(1.f, area.y)});
                ImGuiID sceneDock = host->ViewDockspace;
                ImGuiID gameDock = 0;
                ImGui::DockBuilderSplitNode(sceneDock, ImGuiDir_Down, defaults::WorldLayout::GameFraction, &gameDock, &sceneDock);
                for (const auto& pane : panes) {
                    if (pane.Content != WindowContentKind::Viewport ||
                        (pane.ViewIdentity != 1 && pane.ViewIdentity != 2)) continue;
                    char panelTitle[MaxTextBytes + 48]{};
                    DocumentPanelTitle(pane, file.World, panelTitle);
                    DockPanelInDefaultLayout(panelTitle, pane.ViewIdentity == 1 ? gameDock : sceneDock);
                }
                ImGui::DockBuilderFinish(host->ViewDockspace);
            }
            if (hasDocumentViews || existingViewDock) {
                ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4{0, 0, 0, 0});
                ImGui::DockSpace(host->ViewDockspace, {sceneWidth, std::max(1.f, area.y)},
                    ImGuiDockNodeFlags_PassthruCentralNode, &viewClass);
                ImGui::PopStyleColor();
            }

            ImGui::SetCursorScreenPos({body.x+sceneWidth+paneDivider, body.y});
            host->Dockspace = ImGui::GetID("##document-dock");
            paneClass.ClassId = host->Dockspace;
            if (host->ResetLayout || !ImGui::DockBuilderGetNode(host->Dockspace)) {
                ImGui::DockBuilderRemoveNode(host->Dockspace);
                ImGui::DockBuilderAddNode(host->Dockspace, ImGuiDockNodeFlags_DockSpace);
                ImGui::DockBuilderSetNodeSize(host->Dockspace, {sideWidth, std::max(1.f,area.y)});
                ImGuiID hierarchyDock = 0;
                ImGuiID inspectorDock = 0;
                ImGui::DockBuilderSplitNode(host->Dockspace, ImGuiDir_Up, defaults::WorldLayout::HierarchyFraction, &hierarchyDock, &inspectorDock);
                for (const auto& pane : panes) {
                    if (pane.Content != WindowContentKind::Widgets) continue;
                    char panelTitle[MaxTextBytes + 48]{};
                    DocumentPanelTitle(pane, file.World, panelTitle);
                    DockPanelInDefaultLayout(panelTitle,
                        pane.Layout == WindowLayout::Hierarchy ? hierarchyDock : inspectorDock);
                }
                ImGui::DockBuilderFinish(host->Dockspace);
                host->ResetLayout = false;
            }
            ImGui::DockSpace(host->Dockspace, {sideWidth, std::max(1.f,area.y)}, 0, &paneClass);
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();
        } else if (host->Dockspace) {
            viewClass.ClassId = host->ViewDockspace;
            if (ImGui::DockBuilderGetNode(host->ViewDockspace))
                ImGui::DockSpace(host->ViewDockspace, {0,0}, ImGuiDockNodeFlags_KeepAliveOnly, &viewClass);
            paneClass.ClassId = host->Dockspace;
            ImGui::DockSpace(host->Dockspace, {0,0}, ImGuiDockNodeFlags_KeepAliveOnly, &paneClass);
        }
        ImGui::End();
        // Keep the native tool alive while ImGui changes the selected document
        // tab. There can be a frame before the new document gets its dockspace.
        const bool drawPanes = visible && owner && host->Dockspace;
        if (!drawPanes && !(isActive && _reflectionProbes.Floating)) continue;
        if (drawPanes) for (const auto& pane : panes) {
            if (pane.Open && pane.Content == WindowContentKind::Viewport &&
                (pane.ViewIdentity == 1 || pane.ViewIdentity == 2)) {
                const auto view = pane.ViewIdentity == 1 ? LiveView::Game : LiveView::World;
                const auto focus = _views.KeyboardTarget();
                char panelTitle[MaxTextBytes + 48]{};
                DocumentPanelTitle(pane, file.World, panelTitle,
                    isActive && focus && focus->View == view);
                ApplyWorkspaceFocus(pane, panelTitle, _appliedFocusSerial);
                auto& chrome = ChromeFor(_panelChrome, {}, panelTitle, pane.Dock, pane.Id, _frameCount);
                const ImVec2 workEnd{viewport->WorkPos.x + viewport->WorkSize.x,
                    viewport->WorkPos.y + viewport->WorkSize.y};
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
                const auto panel = BeginPanel(chrome, panelTitle, viewport->WorkPos, workEnd, host->ViewDockspace,
                    ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar |
                    ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoFocusOnAppearing,
                    false, &viewClass);
                ImGui::PopStyleVar();
                if (panel.Began) registerDocumentTab(panelTitle, pane, owner, info.Stamp);
                if (panel.Active) {
                    DrawPanelChrome(chrome, &pane, _panelChrome, panelMenuRequest, false);
                    if (view == LiveView::World) drawSceneToolbar();
                    if (isActive) {
                        if (view == LiveView::World) {
                            _worldViewportTitle = panelTitle;
                            worldVisible = ViewPanel(true, _views, view, _uiScale);
                        } else {
                            gameVisible = ViewPanel(true, _views, view, _uiScale);
                        }
                    }
                }
                EndPanel(chrome, panel);
                continue;
            }
            if (!pane.Open || pane.Content != WindowContentKind::Widgets) continue;
            char panelTitle[MaxTextBytes + 48]{};
            DocumentPanelTitle(pane, file.World, panelTitle);
            auto& chrome = ChromeFor(_panelChrome, {}, panelTitle, pane.Dock, pane.Id, _frameCount);
            if (!chrome.PlacedInDocument) {
                const auto currentDock = SavedDockId(panelTitle, panelTitle);
                const auto* saved = ImGui::DockBuilderGetNode(currentDock);
                if (!saved || !saved->IsLeafNode() || !IsMainDockNode(currentDock, host->Dockspace)) {
                    const auto* root = ImGui::DockBuilderGetNode(host->Dockspace);
                    const auto* target = root;
                    const int branch = pane.Layout == WindowLayout::Hierarchy ? 0 : 1;
                    while (target && !target->IsLeafNode())
                        target = target->ChildNodes[branch];
                    if (!target) continue;
                    ImGui::SetNextWindowDockID(target->ID, ImGuiCond_Always);
                }
                ImGui::SetNextWindowCollapsed(false, ImGuiCond_Always);
                chrome.PlacedInDocument = true;
            }
            const ImVec2 workEnd{viewport->WorkPos.x+viewport->WorkSize.x, viewport->WorkPos.y+viewport->WorkSize.y};
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0,0});
            const auto panel = BeginPanel(chrome, panelTitle, viewport->WorkPos, workEnd, host->Dockspace,
                0, false, &paneClass);
            ImGui::PopStyleVar();
            if (panel.Began) registerDocumentTab(panelTitle, pane, owner, info.Stamp);
            if (panel.Began && std::getenv("TYE_TEST_EDITOR_WIDGET_TARGETS")) {
                const auto* placed = ImGui::GetCurrentWindow();
                TraceUiRectForTest(pane.Id, file.World.Index, placed->Pos,
                    {placed->Pos.x + placed->Size.x, placed->Pos.y + placed->Size.y},
                    ("World panel:" + file.Path).c_str(),
                    IsMainDockNode(placed->DockId, host->Dockspace) ? "docked" : "outside", true);
            }
            if (panel.Active) {
                DrawPanelChrome(chrome, &pane, _panelChrome, panelMenuRequest, false);
                if (isActive && selectedFile && pane.Layout==WindowLayout::Inspector && drawProjectAuthor(chrome)) {
                    // The selected asset owns this inspector until hierarchy selection changes.
                } else if (isActive && selectedFile && pane.Layout == WindowLayout::Inspector &&
                           selectedFile->Path.ends_with(".world")) {
                    DrawProjectFileDetails(*selectedFile, pane.Id, _frameCount);
                } else if (pane.Binding != PanelBinding{}) {
                    auto binding = std::find_if(_layoutPanelBindings.begin(), _layoutPanelBindings.end(),
                        [&](const LayoutPanelBinding& candidate) {
                            return candidate.Workspace == file.World && candidate.Declaration.Id == pane.Id;
                        });
                    if (binding == _layoutPanelBindings.end()) {
                        _layoutPanelBindings.push_back({pane, {}, pane.Open, file.World});
                        binding = std::prev(_layoutPanelBindings.end());
                    }
                    drawBoundPane(*binding, chrome);
                } else {
                    DrawWorkspaceWindow(service, *owner, info, pane, widgets, _numericEdits, _textEdits, _projectIcons,
                        static_cast<SDL_GPUDevice*>(_device), isActive ? previewApi : nullptr,
                        isActive ? previewInstance : nullptr, isActive ? inspectorProbe : nullptr, chrome);
                }
            }
            EndPanel(chrome, panel);
        }
        if (isActive && _reflectionProbes.Open) {
            auto& probes = _reflectionProbes;
            const auto& spec = ReflectionProbeWindow::TyeEditorWindow;
            const char* name = ReflectionProbeWindow::Title;
            auto& chrome = ChromeFor(_panelChrome, {}, name, spec.Dock, spec.Id, _frameCount);
            // Use the last placement, since the old dock node may already be gone.
            const bool switching = probes.Dockspace != host->Dockspace;
            if (drawPanes && (probes.Redock || (switching && !probes.Floating))) {
                if (switching && probes.Visible) probes.OnFocus();
                auto* target = ImGui::DockBuilderGetNode(host->Dockspace);
                for (const auto& pane : panes) {
                    if (pane.Layout != WindowLayout::Inspector || !pane.Open) continue;
                    char inspector[MaxTextBytes + 48]{};
                    DocumentPanelTitle(pane, file.World, inspector);
                    const auto dock = SavedDockId(inspector, inspector);
                    if (IsMainDockNode(dock, host->Dockspace)) target = ImGui::DockBuilderGetNode(dock);
                    break;
                }
                while (target && !target->IsLeafNode()) target = target->ChildNodes[1];
                if (target) ImGui::SetNextWindowDockID(target->ID, ImGuiCond_Always);
                probes.Redock = false;
            }
            if (drawPanes) probes.Dockspace = host->Dockspace;
            paneClass.ClassId = probes.Dockspace;
            if (std::exchange(probes.RequestFocus, false)) {
                chrome.RequestFocus = true;
                ImGui::SetNextWindowCollapsed(false);
            }
            const ImVec2 workEnd{viewport->WorkPos.x + viewport->WorkSize.x,
                                 viewport->WorkPos.y + viewport->WorkSize.y};
            const auto panel = BeginPanel(chrome, name, viewport->WorkPos, workEnd, probes.Dockspace,
                                          0, false, &paneClass);
            probes.Visible = panel.Active;
            if (panel.Began) {
                auto* node = ImGui::GetCurrentWindow()->DockNode;
                probes.Floating = !node || ImGui::DockNodeGetRootNode(node)->IsFloatingNode();
            }
            if (panel.Began && RightClickedWindowTab(name)) requestedTabContext = chrome.Key;
            if (panel.Active) {
                WindowSnapshot tool{};
                tool.Id = spec.Id;
                tool.Closable = spec.Closable;
                DrawPanelChrome(chrome, &tool, _panelChrome, panelMenuRequest, false);
                probes.Draw(service, file.World, previewApi, previewInstance);
            }
            EndPanel(chrome, panel);
        }
    }
    if (nativeDocument && !worldVisible) ViewPanel(false, _views, LiveView::World, _uiScale);
    if (nativeDocument && !gameVisible) ViewPanel(false, _views, LiveView::Game, _uiScale);
    if (_collapseDefaultContent) {
        auto state = std::find_if(_panelChrome.begin(), _panelChrome.end(), [](const auto& item) {
            return item.WindowName == defaults::ProjectWindow::Spec.DockTitle;
        });
        if (state != _panelChrome.end()) {
            if (!state->AutoHide) state->PendingUndock = true;
            else {
                for (auto& group : _autoHideGroups) if (group.Id == state->GroupId) {
                    group.Expanded = false; group.PendingFocusKey = 0;
                    group.Thickness = defaults::BottomBar::Height * _uiScale;
                }
                for (auto& member : _panelChrome)
                    if (member.GroupId == state->GroupId) member.Expanded = false;
                _collapseDefaultContent = false;
            }
        }
    }
    for (auto& group : _autoHideGroups) {
        if (!group.Expanded) continue;
        char title[64]{};
        std::snprintf(title, sizeof(title), "##tye_autohide_group_%08x", group.Id);
        if (auto* window = ImGui::FindWindowByName(title))
            ImGui::BringWindowToDisplayFront(window->RootWindowDockTree);
    }
    // Auto-hide groups may move above their own context menus. Restore popup
    // stacking in opening order so hit testing follows the visible menu.
    for (auto& popup:ImGui::GetCurrentContext()->OpenPopupStack)
        if (popup.Window && popup.Window->Active)
            ImGui::BringWindowToDisplayFront(popup.Window);
    ReconcileAutoHideDrag(_panelChrome, _autoHideGroups, dockspace,
        panelHostMin, panelHostMax, _frameCount);
    ReconcileNativeDockDrag(_panelChrome, dockspace, panelHostMin,
        panelHostMax, _frameCount);
    FocusAutoHideTab(_autoHideGroups, _panelChrome);
    DrawAutoHideResizeHandle(_autoHideGroups, panelHostMin, panelHostMax);
    for (auto& group : _autoHideGroups) {
        if (!group.Expanded) continue;
        const ImVec2 end{group.X + group.Width, group.Y + group.Height};
        if (IsContentDrawer(group)) {
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
                ImGui::GetIO().MousePos.y<panelHostMax.y && !group.ResizeHovered &&
                !ImGui::IsMouseHoveringRect({group.X,group.Y},end,false) &&
                !ImGui::IsPopupOpen(nullptr,ImGuiPopupFlags_AnyPopupId)) {
                group.Expanded=false;
                for (auto& state:_panelChrome) if (state.GroupId==group.Id) state.Expanded=false;
            }
            continue;
        }
        const bool hovered = ImGui::IsMouseHoveringRect(
            {group.X, group.Y}, end, false) || group.ResizeHovered ||
            ImGui::IsAnyItemActive() ||
            ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
        if (hovered) group.MouseExitTime = 0;
        else if (group.MouseExitTime == 0)
            group.MouseExitTime = ImGui::GetTime();
        else if (ImGui::GetTime() - group.MouseExitTime > .18) {
            group.Expanded = false;
            group.MouseExitTime = 0;
            for (auto& state : _panelChrome)
                if (state.GroupId == group.Id) state.Expanded = false;
        }
    }
    CollapseAutoHideForExternalPanelDrag(_panelChrome, _autoHideGroups,
        panelHostMin, panelHostMax);
    DrawAutoHideTabs(_panelChrome, _autoHideGroups, panelHostMin,
        panelHostMax, _frameCount, domain.get(), workspaceInfo,
        _autoHideTabsRevealed);
    for (const auto& group : _autoHideGroups) {
        if (!group.ViewportId || group.ViewportId ==
                ImGui::GetMainViewport()->ID) continue;
        char title[80]{};
        std::snprintf(title, sizeof(title),
            "##tye_autohide_native_host_%08x", group.Id);
        auto* host = ImGui::FindWindowByName(title);
        auto* viewport = static_cast<ImGuiViewportP*>(
            ImGui::FindViewportByID(group.ViewportId));
        if (host && viewport &&
            host->LastFrameActive == ImGui::GetFrameCount()) {
            viewport->Window = host;
            host->ViewportOwned = true;
        }
    }
    if (const auto* path = std::getenv(
            "TYE_TEST_STAGE2_EDITOR_NATIVE_AUTO_HIDE_STATE")) {
        const auto state = std::find_if(_panelChrome.begin(),
            _panelChrome.end(), [](const PanelChromeState& entry) {
                return entry.WindowName == defaults::ProjectWindow::Spec.DockTitle;
            });
        const auto group = state == _panelChrome.end()
            ? _autoHideGroups.end()
            : std::find_if(_autoHideGroups.begin(), _autoHideGroups.end(),
                [state](const PanelAutoHideGroup& entry) {
                    return entry.Id == state->GroupId;
                });
        bool tabInside = false;
        bool nativeOwner = false;
        if (group != _autoHideGroups.end()) {
            auto* viewport = ImGui::FindViewportByID(group->ViewportId);
            nativeOwner = viewport && viewport != ImGui::GetMainViewport();
            char title[80]{};
            std::snprintf(title, sizeof(title),
                "##tye_edge_tab_%08x_%08x", group->Id, state->Key);
            if (auto* tab = ImGui::FindWindowByName(title);
                tab && tab->LastFrameActive == ImGui::GetFrameCount() &&
                nativeOwner && tab->Viewport == viewport)
                tabInside = tab->Pos.x >= viewport->WorkPos.x &&
                    tab->Pos.y >= viewport->WorkPos.y &&
                    tab->Pos.x + tab->Size.x <=
                        viewport->WorkPos.x + viewport->WorkSize.x + 1.f &&
                    tab->Pos.y + tab->Size.y <=
                        viewport->WorkPos.y + viewport->WorkSize.y + 1.f;
        }
        if (auto* trace = std::fopen(path, "a")) {
            std::fprintf(trace, "%llu %u %u %u %u %u\n",
                static_cast<unsigned long long>(_frameCount),
                group != _autoHideGroups.end(), nativeOwner, tabInside,
                state != _panelChrome.end() && state->AutoHide,
                group != _autoHideGroups.end() && group->Expanded);
            std::fclose(trace);
        }
    }
    if (const auto* path = std::getenv(
            "TYE_TEST_STAGE2_EDITOR_AUTO_HIDE_STATE")) {
        const auto findState = [this](const char* name)
            -> const PanelChromeState* {
            const auto found = std::find_if(_panelChrome.begin(),
                _panelChrome.end(), [name](const PanelChromeState& state) {
                    return state.WindowName == name;
                });
            return found == _panelChrome.end() ? nullptr : &*found;
        };
        const auto* project = findState(defaults::ProjectWindow::Spec.DockTitle);
        const auto* inspector = findState("细节###tye_workspace_2");
        const auto* projectWindow = ImGui::FindWindowByName(
            defaults::ProjectWindow::Spec.DockTitle);
        const unsigned expanded = static_cast<unsigned>(std::count_if(
            _autoHideGroups.begin(), _autoHideGroups.end(),
            [](const PanelAutoHideGroup& group) {
                return group.Expanded;
            }));
        if (auto* trace = std::fopen(path, "a")) {
            std::fprintf(trace, "%llu %zu %u %u %u %u %u %u %u %u %u %u\n",
                static_cast<unsigned long long>(_frameCount),
                _autoHideGroups.size(), expanded,
                _autoHideTabsRevealed ? 1u : 0u,
                project && project->AutoHide ? 1u : 0u,
                project ? project->GroupId : 0u,
                project ? static_cast<unsigned>(project->Edge) : 0u,
                inspector && inspector->AutoHide ? 1u : 0u,
                inspector ? inspector->GroupId : 0u,
                inspector ? static_cast<unsigned>(inspector->Edge) : 0u,
                project && project->Expanded ? 1u : 0u,
                projectWindow &&
                    ImGui::GetCurrentContext()->MovingWindow == projectWindow
                    ? 1u : 0u);
            std::fclose(trace);
        }
    }
    if (const auto* path = std::getenv(
            "TYE_TEST_STAGE2_EDITOR_AUTO_HIDE_DRAG_TARGET"))
        if (auto* panel = ImGui::FindWindowByName(
                defaults::ProjectWindow::Spec.DockTitle))
            if (panel->DockNode && panel->DockNode->TabBar)
                if (auto* tab = ImGui::TabBarFindTabByID(
                        panel->DockNode->TabBar, panel->TabId))
                    if (auto* target = std::fopen(path, "w")) {
                        const auto* bar = panel->DockNode->TabBar;
                        std::fprintf(target, "%.1f %.1f\n",
                            bar->BarRect.Min.x + tab->Offset +
                                tab->Width * .5f,
                            (bar->BarRect.Min.y + bar->BarRect.Max.y) * .5f);
                        std::fclose(target);
                    }
    if (const auto* path = std::getenv(
            "TYE_TEST_STAGE2_EDITOR_AUTO_HIDE_EDGE_TARGET"))
        if (auto* target = std::fopen(path, "w")) {
            std::fprintf(target, "%.1f %.1f\n",
                panelHostMax.x - 24.f,
                (panelHostMin.y + panelHostMax.y) * .5f);
            std::fclose(target);
        }
    if (const auto* path = std::getenv(
            "TYE_TEST_STAGE2_EDITOR_AUTO_HIDE_OVERLAY_TARGET"))
        for (const auto& group : _autoHideGroups)
            if (group.Expanded && std::find(group.MemberKeys.begin(),
                    group.MemberKeys.end(), ImHashStr("tye_project")) !=
                    group.MemberKeys.end())
                if (auto* target = std::fopen(path, "w")) {
                    std::fprintf(target, "%.1f %.1f\n",
                        group.X + std::min(40.f, group.Width * .5f),
                        group.Y + group.Height * .5f);
                    std::fclose(target);
                }

    if (const auto* path = std::getenv(
            "TYE_TEST_STAGE2_INSPECTOR_INPUT_STATE")) {
        char temporary[4096];
        const int size = std::snprintf(temporary, sizeof(temporary), "%s.tmp", path);
        if (size > 0 && static_cast<std::size_t>(size) < sizeof(temporary))
            if (auto* state = std::fopen(temporary, "w")) {
                const int written = std::fprintf(state,
                    "%llu %.1f %.1f %u %.1f %.1f %u %.1f %.1f %u %.6f\n",
                    static_cast<unsigned long long>(_frameCount),
                    inspectorInputProbe.Player.x, inspectorInputProbe.Player.y,
                    inspectorInputProbe.PlayerSelected ? 1u : 0u,
                    inspectorInputProbe.Environment.x,
                    inspectorInputProbe.Environment.y,
                    inspectorInputProbe.EnvironmentSelected ? 1u : 0u,
                    inspectorInputProbe.PositionX.x,
                    inspectorInputProbe.PositionX.y,
                    inspectorInputProbe.PositionActive ? 1u : 0u,
                    inspectorInputProbe.PositionValue);
                if (std::fclose(state) == 0 && written > 0)
                    std::rename(temporary, path);
            }
    }

    ImVec2 closeTabMenu{-1.f, -1.f};
    std::uint32_t clickedWindowId = requestedTabContext;
    const auto clickedTab = [&](const char* title) {
        if (RightClickedWindowTab(title))
            clickedWindowId = ImGui::FindWindowByName(title)->ID;
    };
    if ((!hasWorkspace || workspaceInfo.WindowCount == 0) && _showHierarchy)
        clickedTab("Hierarchy###tye_hierarchy");
    if (!domain) {
        if (_showWorld) clickedTab("World###tye_world_view");
        if (_showGame) clickedTab("Game###tye_game_view");
    }
    for (auto* pane : _bottomBar.Windows())
        if (pane->IsOpen()) clickedTab(pane->Description().DockTitle);
    if (!hasPrimaryInspector && _showInspector)
        clickedTab("Inspector###tye_inspector");
    if (hasWorkspace)
        for (std::uint32_t i = 0; i < workspaceInfo.WindowCount; ++i) {
            const auto& workspace = workspaceWindows[i];
            if (!workspace.Open || !workspace.Closable) continue;
            char title[MaxTextBytes + 48]{};
            WorkspaceWindowTitle(workspace, title, worldViewportTitle.c_str());
            clickedTab(title);
        }
    for (const auto& binding : _layoutPanelBindings) {
        if (!binding.Open) continue;
        char title[MaxTextBytes + 48]{};
        if (binding.Workspace.IsValid())
            DocumentPanelTitle(binding.Declaration, binding.Workspace, title);
        else WorkspaceWindowTitle(binding.Declaration, title);
        clickedTab(title);
    }
    if (clickedWindowId) {
        _contextWindowId = clickedWindowId;
        ImGui::OpenPopup("##tye_tab_context");
    }
    if (panelMenuRequest) {
        _contextWindowId = panelMenuRequest;
        ImGui::OpenPopup("##tye_panel_actions");
    }
    bool closedTab = false;
    bool requestCloseTab = false;
    if (ImGui::BeginPopup("##tye_panel_actions")) {
        DrawPaneMenuActions(_contextWindowId, false);
        ImGui::EndPopup();
    }
    if (ImGui::BeginPopup("##tye_tab_context")) {
        const auto low = ImGui::GetCursorScreenPos();
        requestCloseTab = ImGui::MenuItem("关闭分区");
        TraceUiItemForTest(0, 0, "Close panel");
        const auto high = ImGui::GetItemRectMax();
        closeTabMenu = {(low.x + high.x) * .5f,
                        (low.y + high.y) * .5f};
        for (auto& binding : _layoutPanelBindings) {
            char title[MaxTextBytes + 48]{};
            if (binding.Workspace.IsValid())
                DocumentPanelTitle(binding.Declaration, binding.Workspace, title);
            else WorkspaceWindowTitle(binding.Declaration, title);
            const auto* panel = ImGui::FindWindowByName(title);
            if (!panel || panel->ID != _contextWindowId) continue;
            const bool open = ImGui::BeginMenu("绑定到其他大窗口");
            TraceUiItemForTest(binding.Declaration.Id, 0, "Open data space bindings");
            if (open) {
                drawBindingChoices(binding, panel);
                ImGui::EndMenu();
            }
            break;
        }
        ImGui::EndPopup();
    }
    const auto targetDocumentPane = [&](ImGuiID id) {
        return std::find_if(documentPaneTargets.begin(), documentPaneTargets.end(),
            [id](const auto& target) { return target.Window == id; });
    };
    if (_dockFloatRequest) {
        if (auto* window = ImGui::FindWindowByID(_dockFloatRequest))
            if (auto* node = window->DockNode; node && ImGui::DockNodeGetRootNode(node)->IsDockSpace()) {
                if (node->Windows.Size > 1)
                    ImGui::DockContextQueueUndockWindow(ImGui::GetCurrentContext(), window);
                else
                    ImGui::DockContextQueueUndockNode(ImGui::GetCurrentContext(), node);
            }
        _dockFloatRequest = 0;
    }
    if (_dockLockRequest) {
        const auto documentPane = targetDocumentPane(_dockLockRequest);
        if (documentPane != documentPaneTargets.end())
            documentPane->Owner->SubmitWindowAction(documentPane->Stamp,
                documentPane->Pane, ButtonEvent::Action::ToggleWindowLock);
        else if (domain && hasWorkspace)
            for (const auto& pane : activePanes) {
                if (!pane.Open || !pane.Lockable) continue;
                char title[MaxTextBytes + 48]{};
                WorkspaceWindowTitle(pane, title, worldViewportTitle.c_str());
                if (ImHashStr(title) != _dockLockRequest) continue;
                domain->SubmitWindowAction(workspaceInfo.Stamp, pane.Id, ButtonEvent::Action::ToggleWindowLock);
                break;
            }
        _dockLockRequest = 0;
    }
    if (_dockCloseRequest) {
        _contextWindowId = _dockCloseRequest;
        _dockCloseRequest = 0;
        requestCloseTab = true;
    }
    if (!requestCloseTab)
        for (auto& chrome : _panelChrome) {
            if (!chrome.NativeCloseRequested) continue;
            chrome.NativeCloseRequested = false;
            if (auto* panel = ImGui::FindWindowByName(
                    chrome.WindowName.c_str())) {
                _contextWindowId = panel->ID;
                requestCloseTab = true;
                break;
            }
        }
    if (requestCloseTab) {
        const auto documentPane = targetDocumentPane(_contextWindowId);
        if (documentPane != documentPaneTargets.end())
            closedTab = documentPane->Owner->SubmitWindowAction(documentPane->Stamp,
                documentPane->Pane, ButtonEvent::Action::CloseWindow) == Ok;
        const auto isTarget = [&](const char* title) {
            const auto* panel = ImGui::FindWindowByName(title);
            return panel && panel->ID == _contextWindowId;
        };
        const auto closeBuiltin = [&](const char* title, bool& visible) {
            if (visible && isTarget(title)) {
                visible = false;
                closedTab = true;
            }
        };
        if (_reflectionProbes.Open && isTarget(ReflectionProbeWindow::Title)) {
            _reflectionProbes.OnClose();
            closedTab = true;
        }
        closeBuiltin("Hierarchy###tye_hierarchy", _showHierarchy);
        for (auto* pane : _bottomBar.Windows())
            if (pane->IsOpen() && isTarget(pane->Description().DockTitle)) {
                pane->SetOpen(false);
                closedTab = true;
            }
        closeBuiltin("Inspector###tye_inspector", _showInspector);
        if (!domain) {
            closeBuiltin("World###tye_world_view", _showWorld);
            closeBuiltin("Game###tye_game_view", _showGame);
        }
        for (auto& binding : _layoutPanelBindings) {
            char title[MaxTextBytes + 48]{};
            if (binding.Workspace.IsValid())
                DocumentPanelTitle(binding.Declaration, binding.Workspace, title);
            else WorkspaceWindowTitle(binding.Declaration, title);
            if (isTarget(title) && !binding.Workspace.IsValid() &&
                std::none_of(activePanes.begin(), activePanes.end(),
                    [&](const WindowSnapshot& pane) { return pane.Id == binding.Declaration.Id; })) {
                binding.Open = false;
                closedTab = true;
                break;
            }
        }
        if (hasWorkspace && documentPane == documentPaneTargets.end())
            for (std::uint32_t i = 0; i < workspaceInfo.WindowCount; ++i) {
                const auto& workspace = workspaceWindows[i];
                if (!workspace.Open || !workspace.Closable) continue;
                char title[MaxTextBytes + 48]{};
                WorkspaceWindowTitle(workspace, title, worldViewportTitle.c_str());
                if (!isTarget(title)) continue;
                if (domain->SubmitWindowAction(workspaceInfo.Stamp,
                        workspace.Id, ButtonEvent::Action::CloseWindow) != Ok)
                    break;
                closedTab = true;
                if (const auto* path = std::getenv(
                        "TYE_TEST_STAGE2_EDITOR_WINDOW_ACTION_TRACE"))
                    if (auto* trace = std::fopen(path, "a")) {
                        std::fprintf(trace, "%llu %llu %u\n",
                            static_cast<unsigned long long>(
                                workspaceInfo.Stamp.Revision),
                            static_cast<unsigned long long>(workspace.Id),
                            static_cast<unsigned>(
                                ButtonEvent::Action::CloseWindow));
                        std::fclose(trace);
                    }
                break;
            }
        _contextWindowId = 0;
    }

    if (const auto* path = std::getenv("TYE_TEST_STAGE2_SCENE_CONTROLS_STATE")) {
        char temporary[4096];
        const auto size = std::snprintf(temporary, sizeof(temporary), "%s.tmp", path);
        if (size > 0 && static_cast<std::size_t>(size) < sizeof(temporary))
            if (auto* output = std::fopen(temporary, "w")) {
                const auto& probe = inspectorInputProbe;
                ImVec2 pick{-1,-1};
                if (const auto world = _views.Panel(LiveView::World); world && world->Visible)
                    pick = {world->Bounds.X + world->Bounds.Width*.5f,
                            world->Bounds.Y + world->Bounds.Height*.88f};
                const int written = std::fprintf(output,
                    "%llu %.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f %u %u %u\n",
                    static_cast<unsigned long long>(_frameCount),
                    probe.PlayerEye.x, probe.PlayerEye.y, probe.PlayerHand.x, probe.PlayerHand.y,
                    probe.Player.x, probe.Player.y, probe.Environment.x, probe.Environment.y,
                    pick.x, pick.y, probe.PlayerSceneFlags, probe.PlayerSelected, probe.EnvironmentSelected);
                if (std::fclose(output) == 0 && written > 0) std::rename(temporary, path);
            }
    }

    DrawTransformGizmo(workspaceInfo, domain);
    if (hasWorkspace) {
        // Finish gestures after their final value has entered the same FIFO.
        if (ImGui::IsMouseReleased(ImGuiMouseButton_Left) ||
            ImGui::IsKeyReleased(ImGuiKey_Enter) ||
            ImGui::IsKeyReleased(ImGuiKey_KeypadEnter))
            domain->SubmitHistoryAction(workspaceInfo.Stamp, ButtonEvent::Action::EndEdit);
        const auto& io = ImGui::GetIO();
        // Text boxes retain ImGui's own local undo. Ctrl and Cmd both work on Mac.
        if (!io.WantTextInput && !ImGui::IsAnyItemActive() &&
            (io.KeyCtrl || io.KeySuper) && !io.KeyAlt) {
            if (ImGui::IsKeyPressed(ImGuiKey_Z, false))
                domain->SubmitHistoryAction(workspaceInfo.Stamp,
                    io.KeyShift ? ButtonEvent::Action::Redo : ButtonEvent::Action::Undo);
            else if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Y, false))
                domain->SubmitHistoryAction(workspaceInfo.Stamp, ButtonEvent::Action::Redo);
        }
    }
    // Gizmo handles/tools consume clicks first; only the viewport body issues picks.
    if (domain && !_gizmoDrag.Active && ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
        !ImGui::IsMouseDown(ImGuiMouseButton_Right) &&
        !ImGui::IsAnyItemHovered()) {
        const auto panel = _views.Panel(LiveView::World);
        auto* body = ImGui::FindWindowByName(worldViewportTitle.c_str());
        const auto* hovered = ImGui::GetCurrentContext()->HoveredWindow;
        if (panel && panel->Visible && body && hovered == body) {
            const auto bounds = panel->Bounds;
            const auto mouse = ImGui::GetIO().MousePos;
            if (bounds.Width > 0 && bounds.Height > 0 && mouse.x >= bounds.X &&
                mouse.y >= bounds.Y && mouse.x < bounds.X+bounds.Width && mouse.y < bounds.Y+bounds.Height)
                for (std::uint32_t i = 0; i < workspaceInfo.WindowCount; ++i)
                    if (workspaceWindows[i].Content == WindowContentKind::Viewport &&
                        workspaceWindows[i].ViewIdentity == panel->ViewIdentity) {
                        domain->SubmitViewportPick(workspaceInfo.Stamp, workspaceWindows[i].Id,
                            {2*(mouse.x-bounds.X)/bounds.Width-1, 1-2*(mouse.y-bounds.Y)/bounds.Height, 0});
                        break;
                    }
        }
    }
    if (hasWorkspace) {
        // Observe the final focused child after every panel handled this frame's
        // input. Sampling before its contents can publish the panel we just left
        // and replay that stale focus between a button's press and release.
        std::uint64_t focusedWorkspaceId = 0;
        auto* focused = ImGui::GetCurrentContext()->NavWindow;
        for (std::uint32_t i = 0; focused && i < workspaceInfo.WindowCount; ++i) {
            const auto& workspace = workspaceWindows[i];
            if (!workspace.Open) continue;
            char title[MaxTextBytes + 48]{};
            WorkspaceWindowTitle(workspace, title, worldViewportTitle.c_str());
            auto* panel = ImGui::FindWindowByName(title);
            if (panel && ImGui::IsWindowChildOf(focused, panel, true, false)) {
                focusedWorkspaceId = workspace.Id;
                break;
            }
        }
        // A click can focus a panel and start a release-triggered widget in
        // its child window. Publish that focus when the gesture has finished.
        const bool holdingWidget = ImGui::IsMouseDown(ImGuiMouseButton_Left) &&
            ImGui::IsAnyItemActive();
        const bool inputFocus = !holdingWidget &&
            (ImGui::IsMouseClicked(ImGuiMouseButton_Left) ||
             ImGui::IsMouseReleased(ImGuiMouseButton_Left) ||
             ImGui::IsKeyPressed(ImGuiKey_Tab));
        if (inputFocus && !closedTab && focusedWorkspaceId &&
            focusedWorkspaceId != _observedWorkspaceFocus) {
            if (domain->SubmitWindowAction(workspaceInfo.Stamp,
                    focusedWorkspaceId,
                    ButtonEvent::Action::FocusWindow) == Ok)
                if (const auto* path = std::getenv(
                        "TYE_TEST_STAGE2_EDITOR_WINDOW_ACTION_TRACE"))
                    if (auto* trace = std::fopen(path, "a")) {
                        std::fprintf(trace, "%llu %llu %u\n",
                            static_cast<unsigned long long>(
                                workspaceInfo.Stamp.Revision),
                            static_cast<unsigned long long>(focusedWorkspaceId),
                            static_cast<unsigned>(
                                ButtonEvent::Action::FocusWindow));
                        std::fclose(trace);
                    }
        }
        if (!holdingWidget) _observedWorkspaceFocus = focusedWorkspaceId;
    } else {
        _observedWorkspaceFocus = 0;
    }

    if (!domain) {
        TraceViewportFrame(_frameCount, active, worldVisible, gameVisible, false, false);
        return true;
    }
    // OpenEmbeddedView is WorldLocal-owned and may arrive one Epoch after the
    // first UI frame. A rejected layout is retried on the next frame.
    const auto* worldWindow =
        ImGui::FindWindowByName(worldViewportTitle.c_str());
    const auto* gameWindow =
        ImGui::FindWindowByName("Game###tye_game_view");
    const bool worldInFront = worldWindow && gameWindow &&
        worldWindow->RootWindow != gameWindow->RootWindow &&
        worldWindow->RootWindow->FocusOrder >
            gameWindow->RootWindow->FocusOrder;
    _views.SetFront(worldInFront ? LiveView::World : LiveView::Game);
    bool worldLayout = false, gameLayout = false;
    if (worldInFront) {
        gameLayout = PublishPanel(_views, LiveView::Game,
                                  windowApi, windowInstance);
        worldLayout = PublishPanel(_views, LiveView::World,
                                   windowApi, windowInstance);
    } else {
        worldLayout = PublishPanel(_views, LiveView::World,
                                   windowApi, windowInstance);
        gameLayout = PublishPanel(_views, LiveView::Game,
                                  windowApi, windowInstance);
    }
    if (const auto* path = std::getenv("TYE_TEST_STAGE2_EDITOR_DOCK_TRACE")) {
        if (const auto* panel =
                ImGui::FindWindowByName("World###tye_world_view")) {
            if (auto* trace = std::fopen(path, "a")) {
                std::fprintf(trace, "%llu %u %.0f %.0f %.0f %.0f %u %u\n",
                    static_cast<unsigned long long>(_frameCount),
                    panel->DockId, panel->Pos.x, panel->Pos.y,
                    panel->Size.x, panel->Size.y, worldVisible,
                    panel->DockNode &&
                        IsMainDockNode(panel->DockNode->ID, dockspace));
                std::fclose(trace);
            }
        }
    }
    if (const auto* path = std::getenv(
            "TYE_TEST_STAGE2_EDITOR_EXTERNAL_DOCK_TRACE"))
        if (const auto* panel = ImGui::FindWindowByName(
                "大纲###tye_workspace_1"))
            if (auto* trace = std::fopen(path, "a")) {
                std::fprintf(trace, "%llu %u %u\n",
                    static_cast<unsigned long long>(_frameCount),
                    panel->DockId, panel->DockNode &&
                        IsMainDockNode(panel->DockNode->ID, dockspace));
                std::fclose(trace);
            }
    if (const auto* path = std::getenv("TYE_TEST_STAGE2_EDITOR_DOCK_CLICK_TARGET")) {
        const auto* drag = std::getenv("TYE_TEST_STAGE2_EDITOR_DOCK_DRAG");
        const char* title = drag &&
            (std::strcmp(drag, "project_native") == 0 ||
             std::strcmp(drag, "project_native_close") == 0 ||
             std::strcmp(drag, "project_native_redock") == 0 ||
             std::strcmp(drag, "project_native_auto_hide") == 0)
            ? defaults::ProjectWindow::Spec.DockTitle : drag &&
              std::strcmp(drag, "game_native") == 0
                ? "Game###tye_game_view" : drag &&
                  std::strcmp(drag, "hierarchy_external") == 0
                    ? "大纲###tye_workspace_1"
                    : "World###tye_world_view";
        if (auto* panel = ImGui::FindWindowByName(title)) {
            if (drag &&
                std::strcmp(drag, "project_native_redock") == 0 &&
                panel->Viewport != ImGui::GetMainViewport()) {
                const auto bar = panel->TitleBarRect();
                if (auto* target = std::fopen(path, "w")) {
                    std::fprintf(target, "%.1f %.1f\n",
                        bar.Min.x + 130.f,
                        (bar.Min.y + bar.Max.y) * .5f);
                    std::fclose(target);
                }
            } else if (panel->DockNode && panel->DockNode->TabBar) {
                auto* bar = panel->DockNode->TabBar;
                if (auto* tab = ImGui::TabBarFindTabByID(bar, panel->TabId)) {
                    if (auto* target = std::fopen(path, "w")) {
                        std::fprintf(target, "%.1f %.1f\n",
                            bar->BarRect.Min.x + tab->Offset + tab->Width * .5f,
                            (bar->BarRect.Min.y + bar->BarRect.Max.y) * .5f);
                        std::fclose(target);
                    }
                }
            }
        }
    }
    if (const auto* path = std::getenv(
            "TYE_TEST_STAGE2_EDITOR_NATIVE_PANEL_STATE")) {
        if (auto* trace = std::fopen(path, "a")) {
            const auto* project = ImGui::FindWindowByName(
                defaults::ProjectWindow::Spec.DockTitle);
            std::fprintf(trace, "%llu %u %u\n",
                static_cast<unsigned long long>(_frameCount),
                _bottomBar.Project.IsOpen() ? 1u : 0u,
                project && project->LastFrameActive == ImGui::GetFrameCount() &&
                    project->Viewport != ImGui::GetMainViewport() ? 1u : 0u);
            std::fclose(trace);
        }
    }
    if (const auto* path = std::getenv(
            "TYE_TEST_STAGE2_EDITOR_NATIVE_GAME_STATE")) {
        if (auto* trace = std::fopen(path, "a")) {
            const auto* game = ImGui::FindWindowByName(
                "Game###tye_game_view");
            const auto panel = _views.Panel(LiveView::Game);
            std::fprintf(trace, "%llu %u %llu %u %u %u\n",
                static_cast<unsigned long long>(_frameCount),
                game && game->LastFrameActive == ImGui::GetFrameCount() &&
                    game->Viewport != ImGui::GetMainViewport() ? 1u : 0u,
                static_cast<unsigned long long>(panel ? panel->WindowId : 0),
                panel && panel->Visible ? 1u : 0u,
                gameLayout ? 1u : 0u,
                panel && panel->Focused ? 1u : 0u);
            std::fclose(trace);
        }
    }
    if (const auto* path = std::getenv(
            "TYE_TEST_STAGE2_EDITOR_NATIVE_GAME_TARGET")) {
        const auto panel = _views.Panel(LiveView::Game);
        if (panel && panel->Visible)
            if (auto* target = std::fopen(path, "w")) {
                std::fprintf(target, "%llu %.1f %.1f\n",
                    static_cast<unsigned long long>(_frameCount),
                    panel->Bounds.X + panel->Bounds.Width * .5f,
                    panel->Bounds.Y + panel->Bounds.Height * .5f);
                std::fclose(target);
            }
    }
    TraceViewportFrame(_frameCount, active, worldVisible, gameVisible, worldLayout, gameLayout);
    if (const auto* path = std::getenv(
            "TYE_TEST_STAGE2_EDITOR_WINDOW_UI_STATE")) {
        const auto hierarchy = std::find_if(workspaceWindows.begin(),
            workspaceWindows.begin() + workspaceInfo.WindowCount,
            [](const WindowSnapshot& window) { return window.Id == 1; });
        const bool found = hasWorkspace &&
            hierarchy != workspaceWindows.begin() + workspaceInfo.WindowCount;
        std::uint64_t focusSerial = 0;
        if (hasWorkspace)
            for (std::uint32_t i = 0; i < workspaceInfo.WindowCount; ++i)
                focusSerial = std::max(focusSerial,
                                       workspaceWindows[i].FocusSerial);
        const auto tabTarget = [](const char* name) -> ImVec2 {
            auto* panel = ImGui::FindWindowByName(name);
            if (!panel || !panel->DockNode || !panel->DockNode->TabBar)
                return {-1.f, -1.f};
            auto* bar = panel->DockNode->TabBar;
            auto* tab = ImGui::TabBarFindTabByID(bar, panel->TabId);
            if (!tab) return {-1.f, -1.f};
            return {bar->BarRect.Min.x + tab->Offset + tab->Width * .35f,
                    (bar->BarRect.Min.y + bar->BarRect.Max.y) * .5f};
        };
        const auto hierarchyTab = tabTarget("大纲###tye_workspace_1");
        const auto inspectorTab = tabTarget("细节###tye_workspace_2");
        if (const auto* targetTrace=std::getenv("TYE_TEST_STAGE2_EDITOR_WINDOW_TARGET_TRACE"))
            if (auto* trace=std::fopen(targetTrace,"a")) {
                const auto& io=ImGui::GetIO();
                std::fprintf(trace,"%llu %.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f %s\n",
                    static_cast<unsigned long long>(_frameCount),
                    io.MousePos.x,io.MousePos.y,windowProbe.WindowMenu.x,windowProbe.WindowMenu.y,
                    windowProbe.HierarchyGroup.x,windowProbe.HierarchyGroup.y,
                    windowProbe.HierarchyItem.x,windowProbe.HierarchyItem.y,
                    ImGui::GetCurrentContext()->HoveredWindow?ImGui::GetCurrentContext()->HoveredWindow->Name:"none");
                for (const auto* popup:ImGui::GetCurrentContext()->Windows)
                    if (popup->Active && (popup->Flags&ImGuiWindowFlags_ChildMenu))
                        std::fprintf(trace,"popup %s %.1f %.1f %.1f %.1f %.1f %.1f %u active=%u hidden=%u rect=%.1f,%.1f,%.1f,%.1f mouseViewport=%u popupViewport=%u\n",
                            popup->Name,popup->Pos.x,popup->Pos.y,popup->Size.x,popup->Size.y,
                            popup->Viewport->Pos.x,popup->Viewport->Pos.y,popup->Flags,static_cast<unsigned>(popup->WasActive),static_cast<unsigned>(popup->Hidden),
                            popup->OuterRectClipped.Min.x,popup->OuterRectClipped.Min.y,popup->OuterRectClipped.Max.x,popup->OuterRectClipped.Max.y,
                            ImGui::GetCurrentContext()->MouseViewport?ImGui::GetCurrentContext()->MouseViewport->ID:0,popup->Viewport->ID);
                for (const auto* viewport:ImGui::GetPlatformIO().Viewports)
                    std::fprintf(trace,"viewport %u %.1f %.1f %.1f %.1f %s\n",viewport->ID,
                        viewport->Pos.x,viewport->Pos.y,viewport->Size.x,viewport->Size.y,
                        static_cast<const ImGuiViewportP*>(viewport)->Window?static_cast<const ImGuiViewportP*>(viewport)->Window->Name:"main");
                std::fclose(trace);
            }
        if (auto* state = std::fopen(path, "w")) {
            std::fprintf(state,
                "%llu %u %u %llu %u %u %.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f\n",
                static_cast<unsigned long long>(_frameCount),
                found && hierarchy->Open, found && hierarchy->Focused,
                static_cast<unsigned long long>(focusSerial),
                worldVisible, gameVisible,
                windowProbe.WindowMenu.x, windowProbe.WindowMenu.y,
                windowProbe.HierarchyGroup.x, windowProbe.HierarchyGroup.y,
                windowProbe.HierarchyItem.x, windowProbe.HierarchyItem.y,
                -1.f, -1.f, hierarchyTab.x, hierarchyTab.y,
                inspectorTab.x, inspectorTab.y,
                closeTabMenu.x, closeTabMenu.y);
            std::fclose(state);
        }
        if (const auto* tracePath = std::getenv(
                "TYE_TEST_STAGE2_EDITOR_WINDOW_UI_TRACE"))
            if (auto* trace = std::fopen(tracePath, "a")) {
                std::fprintf(trace, "%llu %u %u %llu %u %u\n",
                    static_cast<unsigned long long>(_frameCount),
                    found && hierarchy->Open, found && hierarchy->Focused,
                    static_cast<unsigned long long>(focusSerial),
                    worldVisible, gameVisible);
                std::fclose(trace);
            }
    }
    return true;
}

bool LiveImGuiHost::DrawExitPrompt(UiService& service,const window::WindowUiHostApi& api,void* instance)noexcept{
    if(!api.ReadExitRequest || !api.ResolveExitRequest)return false;
    std::uint64_t request=0;if(!api.ReadExitRequest(instance,_uiLease,&request))return false;
    auto state=service.ReadAuthorState();
    // Give an active text/drag edit its normal focus-loss commit before a
    // seemingly clean frame can confirm exit. The popup owns focus next frame.
    if(request && !_exitPromptRequest && ImGui::IsAnyItemActive())state.Pending=1;
    if(request && !state.Unsaved && !state.Pending){
        if(!api.ResolveExitRequest(instance,_uiLease,request,1))return false;
        request=0;
    }
    constexpr const char* title="未保存的内容###tye_unsaved_exit";
    if(request && request!=_exitPromptRequest){
        _exitPromptRequest=request;ImGui::OpenPopup(title);
    }
    ImGui::SetNextWindowViewport(ImGui::GetMainViewport()->ID);
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(),ImGuiCond_Appearing,{.5f,.5f});
    if(ImGui::BeginPopupModal(title,nullptr,ImGuiWindowFlags_AlwaysAutoResize)){
        if(!request || request!=_exitPromptRequest){_exitPromptRequest=0;ImGui::CloseCurrentPopup();}
        else {
            ImGui::TextUnformatted(state.Pending?"内容操作正在完成，请等待后再退出。":"有未保存的修改。返回编辑可继续保存。也可以明确放弃这些修改并退出。");
            if(ImGui::Button("返回编辑")){
                if(!api.ResolveExitRequest(instance,_uiLease,request,0)){ImGui::EndPopup();return false;}
                _exitPromptRequest=0;ImGui::CloseCurrentPopup();
            }
            TraceUiItemForTest(0,0x38001,"返回编辑");
            ImGui::SameLine();ImGui::BeginDisabled(state.Pending!=0);
            if(ImGui::Button("放弃修改并退出")){
                if(!api.ResolveExitRequest(instance,_uiLease,request,1)){ImGui::EndDisabled();ImGui::EndPopup();return false;}
                _exitPromptRequest=0;ImGui::CloseCurrentPopup();
            }
            TraceUiItemForTest(0,0x38002,"放弃修改并退出",state.Pending?"pending":"ready");ImGui::EndDisabled();
        }
        ImGui::EndPopup();
    }
    if(!request)_exitPromptRequest=0;
    return true;
}

bool LiveImGuiHost::Render(void* borrowedWindow) noexcept {
    auto* window = static_cast<SDL_Window*>(borrowedWindow);
    auto* device = static_cast<SDL_GPUDevice*>(_device);
    ImGui::Render();
    auto* command = SDL_AcquireGPUCommandBuffer(device);
    if (!command) return false;
    SDL_GPUTexture* swapchain = nullptr;
    Uint32 pixelWidth = 0, pixelHeight = 0;
    if (!SDL_WaitAndAcquireGPUSwapchainTexture(command, window, &swapchain,
                                               &pixelWidth, &pixelHeight)) {
        SDL_CancelGPUCommandBuffer(command);
        return false;
    }
    if (swapchain) {
        auto* draw = ImGui::GetDrawData();
        ImGui_ImplSDLGPU3_PrepareDrawData(draw, command);
        SDL_GPUColorTargetInfo target{};
        target.texture = swapchain;
        target.load_op = SDL_GPU_LOADOP_CLEAR;
        target.store_op = SDL_GPU_STOREOP_STORE;
        target.clear_color = SDL_FColor{0, 0, 0, 0};
        auto* pass = SDL_BeginGPURenderPass(command, &target, 1, nullptr);
        if (!pass) {
            SDL_CancelGPUCommandBuffer(command);
            return false;
        }
        ImGui_ImplSDLGPU3_RenderDrawData(draw, command, pass);
        SDL_EndGPURenderPass(pass);
    }
    if (!SDL_SubmitGPUCommandBuffer(command)) return false;
    ImGui::UpdatePlatformWindows();
    ImGui::RenderPlatformWindowsDefault();
    _projectIcons.FinishIconFrame(device);
    return true;
}

bool LiveImGuiHost::Frame(void* borrowedWindow, std::uint64_t windowId,
                          std::span<const window::WindowUiEvent> events,
                          UiService& service,
                          const window::WindowUiHostApi& windowApi,
                          void* windowInstance, const render::RenderDispatchApi* previewApi,
                          void* previewInstance) noexcept {
    if (!pthread_main_np() || !_ready ||
        SDL_GetWindowID(static_cast<SDL_Window*>(borrowedWindow)) != _windowId)
        return false;
    ImGui::SetCurrentContext(static_cast<ImGuiContext*>(_context));
    int width = 0, height = 0, pixelWidth = 0, pixelHeight = 0;
    if (!SDL_GetWindowSize(static_cast<SDL_Window*>(borrowedWindow),
                           &width, &height) || width <= 0 || height <= 0 ||
        !SDL_GetWindowSizeInPixels(static_cast<SDL_Window*>(borrowedWindow),
                                    &pixelWidth, &pixelHeight)) return false;
    auto& io = ImGui::GetIO();
    const float nextScale = UiScale(static_cast<SDL_Window*>(borrowedWindow));
    if (std::abs(nextScale - _uiScale) >= .01f) {
        _uiScale = nextScale;
        ApplyEditorTheme(_uiScale);
        io.Fonts->Clear();
        AddEditorFonts(*io.Fonts, _uiScale);
    }
    io.DisplaySize = {static_cast<float>(width), static_cast<float>(height)};
    io.DisplayFramebufferScale = {
        static_cast<float>(pixelWidth) / width,
        static_cast<float>(pixelHeight) / height};
    const auto now = std::chrono::steady_clock::now();
    io.DeltaTime = std::max(1.f / 1000.f,
        std::chrono::duration<float>(now - _previous).count());
    _previous = now;
    _platformWindows.BeginFrame(windowApi, windowInstance);
    // Repair saved hidden headers, including detached native dock hosts.
    // The central embedded viewport intentionally has no redundant tab strip.
    for (const auto& entry : ImGui::GetCurrentContext()->DockContext.Nodes.Data) {
        auto* node = static_cast<ImGuiDockNode*>(entry.val_p);
        if (!node) continue;
        const bool centralViewport = node->IsCentralNode() &&
            ImGui::DockNodeGetRootNode(node)->IsDockSpace() &&
            std::all_of(node->Windows.begin(), node->Windows.end(),
                [](const ImGuiWindow* panel) {
                    return panel->ID == ImHashStr("World###tye_world_view") ||
                           panel->ID == ImHashStr("Game###tye_game_view");
                });
        if (!centralViewport) {
            constexpr ImGuiDockNodeFlags hidden =
                static_cast<ImGuiDockNodeFlags>(ImGuiDockNodeFlags_HiddenTabBar) |
                static_cast<ImGuiDockNodeFlags>(ImGuiDockNodeFlags_AutoHideTabBar);
            if (node->LocalFlags & hidden) {
                node->SetLocalFlags(node->LocalFlags & ~hidden);
                ImGui::MarkIniSettingsDirty();
            }
            node->WantHiddenTabBarToggle = false;
        }
        if (node->Windows.Size == 1 && !(node->MergedFlags & ImGuiDockNodeFlags_CompactTabBar))
            node->SetLocalFlags(node->LocalFlags | ImGuiDockNodeFlags_NoWindowMenuButton);
        else
            node->SetLocalFlags(node->LocalFlags & ~ImGuiDockNodeFlags_NoWindowMenuButton);
    }
    FeedEvents(events, windowId);
    // Native identity resolves overlapping/retiring ImGui viewports. Its
    // rectangle heuristic can otherwise select an uncreated viewport over a
    // live menu. Visible windows also reconcile native mouse capture here;
    // hidden test windows use the same copied event identities.
    if(!(SDL_GetWindowFlags(static_cast<SDL_Window*>(borrowedWindow))&SDL_WINDOW_HIDDEN)){
        auto* mouse=SDL_GetMouseFocus();_mouseNativeWindow=mouse?SDL_GetWindowID(mouse):0;
    }
    const auto* mouseViewport=_mouseNativeWindow?ImGui::FindViewportByPlatformHandle(reinterpret_cast<void*>(static_cast<std::uintptr_t>(_mouseNativeWindow))):nullptr;
    io.AddMouseViewportEvent(mouseViewport?mouseViewport->ID:0);
    ImGui_ImplSDLGPU3_NewFrame();
    // Floating dock menus submit their items during NewFrame.
    if (const auto* path = std::getenv("TYE_TEST_EDITOR_WIDGET_TARGETS")) {
        char temporary[4096];
        const int length = std::snprintf(temporary, sizeof(temporary), "%s.tmp", path);
        if (length > 0 && static_cast<std::size_t>(length) < sizeof(temporary))
            if (auto* output = std::fopen(temporary, "w")) std::fclose(output);
    }
    ImGui::NewFrame();
    ++_frameCount;
    for (const auto& event : events) {
        if (event.Kind == window::UiEventKind::Moved) {
            const auto host = std::find_if(_worldWorkspaceWindows.begin(), _worldWorkspaceWindows.end(),
                [&](const auto& entry) { return entry.NativeWindow == event.WindowId; });
            if (host != _worldWorkspaceWindows.end() && !host->DraggingDocumentTab) {
                auto* native = SDL_GetWindowFromID(static_cast<SDL_WindowID>(event.WindowId));
                int titleHeight = 0, nativeWidth = 0, x = 0, y = 0;
                ImVec2 mouse{};
                if (native && SDL_GetWindowBordersSize(native, &titleHeight, nullptr, nullptr, nullptr) &&
                    titleHeight > 0 && SDL_GetWindowSize(native, &nativeWidth, nullptr) &&
                    SDL_GetWindowPosition(native, &x, &y) &&
                    (SDL_GetGlobalMouseState(&mouse.x, &mouse.y) & SDL_BUTTON_LMASK) &&
                    mouse.x >= x && mouse.x < x+nativeWidth &&
                    mouse.y >= y-titleHeight && mouse.y <= y+2.f)
                    host->DraggingNativeTitle = true;
            }
            continue;
        }
        if (event.Kind != window::UiEventKind::FocusGained) continue;
        const auto host = std::find_if(_worldWorkspaceWindows.begin(), _worldWorkspaceWindows.end(),
            [&](const WorldWorkspaceWindow& entry) { return entry.NativeWindow == event.WindowId; });
        if (event.WindowId == _windowId || host != _worldWorkspaceWindows.end()) {
            WorldHandle selected{};
            SimulationMode mode{};
            service.Active(selected, mode);
            const auto document = host == _worldWorkspaceWindows.end()
                ? service.WorldDocumentOwner(selected) : host->Document;
            service.RequestWorldBuild(document, BuildPanelActionKind::WorldFocus);
        }
        if (host != _worldWorkspaceWindows.end()) {
            WorldHandle selected{};
            SimulationMode mode{};
            service.Active(selected, mode);
            const auto selectedDocument = service.WorldDocumentOwner(selected);
            if (selectedDocument == host->Document) continue;
            const auto documents = service.WorldDocuments();
            const auto pendingFocus = std::find_if(documents.begin(), documents.end(),
                [&](const WorldDocument& document) {
                    if (!document.Open || document.World != selectedDocument || !document.FocusSerial)
                        return false;
                    const auto existing = std::find_if(_worldWorkspaceWindows.begin(), _worldWorkspaceWindows.end(),
                        [&](const WorldWorkspaceWindow& entry) { return entry.Document == selectedDocument; });
                    return existing == _worldWorkspaceWindows.end() ||
                        existing->FocusSerial != document.FocusSerial;
                });
            if (pendingFocus == documents.end() && service.ReadOpenWorldDocument(host->Document))
                service.Select(host->Document);
        }
    }
    if (!Draw(service, windowApi, windowInstance, previewApi, previewInstance) || !DrawExitPrompt(service,windowApi,windowInstance) || !Render(borrowedWindow)) {
        _platformWindows.EndFrame();
        return false;
    }
    if (const auto* path = std::getenv("TYE_TEST_EDITOR_WIDGET_TARGETS")) {
        char temporary[4096];
        const int length = std::snprintf(temporary, sizeof(temporary), "%s.tmp", path);
        if (length > 0 && static_cast<std::size_t>(length) < sizeof(temporary))
            std::rename(temporary, path);
    }
    if (const auto* path = std::getenv("TYE_TEST_STAGE2_EDITOR_POINTER_TRACE"))
        if (auto* trace = std::fopen(path, "a")) {
            int x = 0, y = 0;
            SDL_GetWindowPosition(static_cast<SDL_Window*>(borrowedWindow), &x, &y);
            const auto* hovered = ImGui::GetCurrentContext()->HoveredWindow;
            const auto& context = *ImGui::GetCurrentContext();
            std::fprintf(trace, "%llu mouse=%.1f,%.1f down=%u native=%d,%d main=%.1f,%.1f hovered=%s ticks=%llu dt=%.3f queued=%d trail=%d clicked=%u released=%u active=%u\n",
                static_cast<unsigned long long>(_frameCount), io.MousePos.x, io.MousePos.y,
                io.MouseDown[0] ? 1u : 0u, x, y, ImGui::GetMainViewport()->Pos.x,
                ImGui::GetMainViewport()->Pos.y, hovered ? hovered->Name : "none",
                static_cast<unsigned long long>(SDL_GetTicks()), io.DeltaTime * 1000.f,
                context.InputEventsQueue.Size, context.InputEventsTrail.Size,
                io.MouseClicked[0] ? 1u : 0u, io.MouseReleased[0] ? 1u : 0u, context.ActiveId);
            std::fclose(trace);
        }
    _platformWindows.EndFrame();
    return windowApi.SetTextInputEnabled(windowInstance, _uiLease,
        io.WantTextInput ? 1u : 0u) != 0;
}

void LiveImGuiHost::ResetInput() noexcept {
    if (!_ready) return;
    ImGui::SetCurrentContext(static_cast<ImGuiContext*>(_context));
    auto& io = ImGui::GetIO();
    io.ClearInputKeys();
    io.ClearInputMouse();
    _mouseNativeWindow=0;io.AddMouseViewportEvent(0);
    _views.FocusPointer(-1, -1);
}

void LiveImGuiHost::Shutdown() noexcept {
    if (!_ready) return;
    if (!pthread_main_np()) std::terminate();
    auto* device = static_cast<SDL_GPUDevice*>(_device);
    ImGui::SetCurrentContext(static_cast<ImGuiContext*>(_context));
    if (!_projectPreviewSaved && !_worldPreviewAttempted) SaveUiPreview();
    _platformWindows.Uninstall();
    _projectIcons.Reset(device);
    if (_layoutPath) ImGui::SaveIniSettingsToDisk(_layoutPath);
    ImGui_ImplSDLGPU3_Shutdown();
    ImGui::DestroyContext(static_cast<ImGuiContext*>(_context));
    SDL_free(_layoutPath);
    RestoreEditorTitlebar(_titlebar);
    if (auto* window = SDL_GetWindowFromID(static_cast<SDL_WindowID>(_windowId)))
        SDL_ReleaseWindowFromGPUDevice(device, window);
    SDL_DestroyGPUDevice(device);
    if (_detachUi && _uiLease)
        if (!_detachUi(_uiLease)) std::terminate();
    _context = nullptr;
    _device = nullptr;
    _layoutPath = nullptr;
    _layoutValidated = false;
    _documentDrawersReady = false;
    _restoreWorkbench = false;
    _windowId = 0;
    _mouseNativeWindow = 0;
    _uiLease = 0;
    _exitPromptRequest=0;
    _detachUi = nullptr;
    _ready = false;
    _projectPreviewSaved = false;
    _worldPreviewAttempted = false;
    _views.Reset();
}

}  // namespace tye::editor
