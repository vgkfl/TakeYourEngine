#include "ProjectPanelRenderer.hpp"
#include "EditorPanelStyle.hpp"
#include "EditorTheme.hpp"
#include "NativeWidgetTestProbe.hpp"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <iterator>
#include <string_view>

// Presentation structure adapted from Infernux v0.4.0 ProjectPanel.cpp/.h,
// Copyright (c) 2024-2026 Lizhe Chen, MIT license:
// https://github.com/ChenlizheMe/Infernux/tree/dce69593f7c4fd98f112d1c1c35b05b70f9da2d0
// This view uses TYE's authorized directory snapshot and request contract;
// Infernux's filesystem, asset database, Python, and editor commands are not copied.
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
// The above copyright notice and this permission notice shall be included in all
// copies or substantial portions of the Software.
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.

namespace tye::editor {
namespace {

constexpr float FolderTreeWidth = 210.0f;
constexpr float CellWidth = 90.0f;
constexpr float CellHeight = 122.0f;

struct PathSegment final {
    std::string Path;
    std::string Label;
};

std::vector<PathSegment> PathSegments(std::string_view path) {
    std::vector<PathSegment> segments;
    for (std::size_t start = 0; start < path.size();) {
        const auto slash = path.find('/', start);
        const auto end = slash == std::string_view::npos ? path.size() : slash;
        if (end > start)
            segments.push_back({std::string(path.substr(0, end)),
                                std::string(path.substr(start, end - start))});
        start = end + 1;
    }
    return segments;
}

std::string_view ParentPath(std::string_view path) noexcept {
    const auto slash = path.find_last_of('/');
    return slash == std::string_view::npos ? std::string_view{} :
        path.substr(0, slash);
}

bool ContainsFolded(std::string_view text, std::string_view search) noexcept {
    if (search.empty()) return true;
    const auto same = [](unsigned char left, unsigned char right) {
        return std::tolower(left) == std::tolower(right);
    };
    return std::search(text.begin(), text.end(), search.begin(), search.end(),
        [&](char left, char right) {
            return same(static_cast<unsigned char>(left),
                        static_cast<unsigned char>(right));
        }) != text.end();
}

bool EqualsFolded(std::string_view text, std::string_view other) noexcept {
    return text.size() == other.size() && ContainsFolded(text, other);
}

bool IsVisibleName(std::string_view name) noexcept {
    if (name.empty() || name.front() == '.' || name.starts_with("__"))
        return false;
    constexpr std::string_view hidden[] = {".meta", ".pyc", ".pyo", ".tmp"};
    return std::none_of(std::begin(hidden), std::end(hidden),
        [&](std::string_view suffix) {
            return name.size() >= suffix.size() &&
                EqualsFolded(name.substr(name.size() - suffix.size()), suffix);
        });
}

const char* TypeTag(const DirectoryPanelEntry& entry) noexcept {
    if (entry.Kind == DirectoryPanelEntryKind::Directory) return "[DIR]";
    if (entry.Kind == DirectoryPanelEntryKind::Symlink) return "[LINK]";
    switch (ProjectIconFor(entry)) {
    case ProjectIconKind::World: return "[WORLD]";
    case ProjectIconKind::Texture: return "[IMG]";
    case ProjectIconKind::Model: return "[3D]";
    case ProjectIconKind::Text: return "[TXT]";
    case ProjectIconKind::Readme: return "[MD]";
    case ProjectIconKind::Audio: return "[AUD]";
    case ProjectIconKind::Font: return "[FNT]";
    case ProjectIconKind::Script: return "[PY]";
    case ProjectIconKind::Material: return "[MAT]";
    case ProjectIconKind::CppSource: return "[C++]";
    case ProjectIconKind::CppHeader: return "[H++]";
    case ProjectIconKind::CSource: return "[C]";
    case ProjectIconKind::CHeader: return "[H]";
    default: break;
    }
    const auto dot = entry.Name.find_last_of('.');
    if (dot == std::string::npos) return "[FILE]";
    const std::string_view ext(entry.Name.data() + dot, entry.Name.size() - dot);
    if (EqualsFolded(ext, ".json") || EqualsFolded(ext, ".yaml") ||
        EqualsFolded(ext, ".xml")) return "[CFG]";
    return "[FILE]";
}

void DrawCenteredText(ImDrawList* draw, std::string_view text,
                      const ImVec2& topLeft, float width, float y,
                      ImU32 color) {
    const ImVec2 size = ImGui::CalcTextSize(text.data(), text.data() + text.size());
    draw->AddText(ImVec2(topLeft.x + std::max(0.0f, (width - size.x) * 0.5f), y),
                  color, text.data(), text.data() + text.size());
}

}  // namespace

void ProjectPanelRenderer::RememberBranch(const DirectoryPanelSnapshot& listing,
                                           bool keepContents) {
    const auto visibleChild = [&](const auto& entry) {
        return entry.Kind == DirectoryPanelEntryKind::Directory && IsVisibleName(entry.Name) &&
            entry.Path != listing.Directory && ParentPath(entry.Path) == listing.Directory;
    };
    if (!listing.Directory.empty()) {
        const auto parent = std::find_if(_folderBranches.begin(), _folderBranches.end(),
            [&](const auto& branch) { return branch.Directory == ParentPath(listing.Directory); });
        if (parent != _folderBranches.end()) {
            const auto child = std::find_if(parent->Children.begin(), parent->Children.end(),
                [&](const auto& entry) { return entry.Path == listing.Directory; });
            if (child != parent->Children.end()) {
                if (!listing.Error.empty()) child->Disclosure = FolderDisclosure::Unavailable;
                else child->Disclosure = std::any_of(listing.Entries.begin(), listing.Entries.end(), visibleChild)
                    ? FolderDisclosure::Branch : FolderDisclosure::Leaf;
            }
        }
    }
    if (!keepContents) return;

    const auto previous = std::find_if(_folderBranches.begin(), _folderBranches.end(),
        [&](const auto& branch) { return branch.Directory == listing.Directory; });
    if (previous != _folderBranches.end()) _folderBranches.erase(previous);
    FolderBranch branch{listing.Directory, {}, listing.Error};
    if (listing.Error.empty()) {
        for (const auto& entry : listing.Entries)
            if (visibleChild(entry)) branch.Children.push_back({entry.Path, entry.Name});
    }
    _folderBranches.push_front(std::move(branch));

    constexpr std::size_t maxCachedDirectories = 48, maxCachedFolders = 16384;
    std::size_t folderCount = 0;
    for (const auto& cached : _folderBranches) folderCount += cached.Children.size();
    while (_folderBranches.size() > maxCachedDirectories || folderCount > maxCachedFolders) {
        const auto oldest = std::find_if(_folderBranches.rbegin(), _folderBranches.rend(),
            [&](const auto& cached) { return !cached.Directory.empty() &&
                cached.Directory != _currentDirectory && cached.Directory != listing.Directory; });
        if (oldest == _folderBranches.rend()) break;
        folderCount -= oldest->Children.size();
        _expandedFolders.erase(oldest->Directory);
        _folderBranches.erase(std::prev(oldest.base()));
    }
}

void ProjectPanelRenderer::DrawFolderTree(UiService& service, std::string_view directory,
                                           float dpi, ProjectPanelHitTargets& targets) {
    const auto activePath = PathSegments(directory);
    const float rowHeight = 23.f*dpi;
    bool queuedRead = false;
    const auto readBranch = [&](std::string_view path) {
        if (!queuedRead) queuedRead = service.RequestDirectoryTree(path);
    };
    const auto drawFolder = [&](const auto& drawSelf, std::string_view path, const char* name,
                                std::size_t depth, FolderDisclosure disclosure) -> void {
        const auto branch = std::find_if(_folderBranches.begin(), _folderBranches.end(),
            [&](const auto& cached) { return cached.Directory == path; });
        const bool known = branch != _folderBranches.end();
        const auto* activeChild = depth < activePath.size() &&
            (depth == 0 || path == activePath[depth-1].Path) ? &activePath[depth] : nullptr;
        const bool canExpand = activeChild || (known ? !branch->Children.empty() :
            disclosure == FolderDisclosure::Branch);
        const bool expanded = _expandedFolders.contains(path);
        const bool selected = path == directory;
        const auto p = ImGui::GetCursorScreenPos();
        const float width = ImGui::GetContentRegionAvail().x;
        // Confirm visible folders through the same provider before drawing a
        // triangle. Grid files and hidden directories do not create tree rows.
        if (!known && (expanded || (disclosure == FolderDisclosure::Unknown &&
                ImGui::IsRectVisible({width,rowHeight})))) readBranch(path);
        const float indent = std::min(static_cast<float>(depth)*panel::IndentWidth*dpi,
                                      std::max(0.f, width-64.f*dpi));
        const float foldX = p.x + indent + 3.f*dpi;
        auto* draw = ImGui::GetWindowDrawList();
        if (selected) {
            draw->AddRectFilled(p, {p.x+width,p.y+rowHeight}, ImGui::GetColorU32(panel::Selection()));
            draw->AddRectFilled(p, {p.x+2.f*dpi,p.y+rowHeight}, ImGui::GetColorU32(tone::Accent));
        }
        const auto toggle = [&] {
            if (expanded) _expandedFolders.erase(std::string(path));
            else {
                _expandedFolders.emplace(path);
                if (!known) readBranch(path);
            }
        };
        const char* first = path.empty() ? "" : path.data();
        ImGui::PushID(first, first+path.size());
        if (canExpand) {
            ImGui::SetCursorScreenPos({foldX,p.y});
            if (ImGui::InvisibleButton("##folder-fold", {15.f*dpi,rowHeight})) toggle();
            TraceUiItemForTest(0,0,("Folder fold:"+std::string(path)).c_str());
            const ImU32 tint = ImGui::GetColorU32(panel::Gray(ImGui::IsItemHovered() ? 224 : 155));
            const float cx = foldX+7.f*dpi, cy = p.y+rowHeight*.5f;
            if (expanded) draw->AddTriangleFilled({cx-4.f*dpi,cy-2.f*dpi},
                {cx+4.f*dpi,cy-2.f*dpi},{cx,cy+3.f*dpi},tint);
            else draw->AddTriangleFilled({cx-2.f*dpi,cy-4.f*dpi},
                {cx-2.f*dpi,cy+4.f*dpi},{cx+3.f*dpi,cy},tint);
        }
        const float labelX = foldX+16.f*dpi;
        ImGui::SetCursorScreenPos({labelX,p.y});
        const float labelWidth = std::max(1.f,p.x+width-labelX);
        if (ImGui::Selectable("##folder-name",false,ImGuiSelectableFlags_None,{labelWidth,rowHeight}) && !selected)
            service.RequestDirectoryPanel(path);
        TraceUiItemForTest(0,0,("Directory:"+std::string(path)).c_str());
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%.*s",static_cast<int>(path.empty()?7:path.size()),
                                                      path.empty()?"Project":path.data());
        if (ImGui::IsItemFocused() && canExpand &&
            ((ImGui::IsKeyPressed(ImGuiKey_RightArrow) && !expanded) ||
             (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) && expanded))) toggle();
        panel::Icon(draw,panel::Glyph::Folder,{labelX+2.f*dpi,p.y+(rowHeight-13.f*dpi)*.5f},
                    13.f*dpi,ImGui::GetColorU32(panel::Gray(selected?224:162)));
        const float textX = labelX + 20.f*dpi;
        if (textX < p.x+width-4.f*dpi)
            panel::Ellipsis(draw,{textX,p.y+(rowHeight-ImGui::GetFontSize())*.5f},
                {p.x+width-4.f*dpi,p.y+rowHeight},name,panel::Gray(selected?238:199));
        if (depth && depth+1 == activePath.size() && path == ParentPath(directory)) {
            const auto low = ImGui::GetItemRectMin(), high = ImGui::GetItemRectMax();
            targets.Ancestor = {(low.x+high.x)*.5f,(low.y+high.y)*.5f};
            targets.HasAncestor = true;
        }
        ImGui::PopID();
        if (!_expandedFolders.contains(path)) return;
        bool showedActiveChild = false;
        if (known) {
            for (const auto& child : branch->Children) {
                drawSelf(drawSelf,child.Path,child.Name.c_str(),depth+1,child.Disclosure);
                if (activeChild && child.Path == activeChild->Path) showedActiveChild = true;
            }
        }
        if (activeChild && !showedActiveChild)
            drawSelf(drawSelf,activeChild->Path,activeChild->Label.c_str(),depth+1,FolderDisclosure::Unknown);
        if (!known || !branch->Error.empty()) {
            ImGui::SetCursorPosX(labelX-p.x+10.f*dpi);
            ImGui::TextDisabled("%s",known?"无法读取目录":"正在读取…");
            if (known && ImGui::IsItemHovered()) ImGui::SetTooltip("%s",branch->Error.c_str());
        }
    };
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,{0,0});
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,{0,0});
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered,panel::Gray(46));
    drawFolder(drawFolder,{},"Project",0,FolderDisclosure::Unknown);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
}

ProjectPanelHitTargets ProjectPanelRenderer::Draw(
    const std::shared_ptr<const DirectoryPanelSnapshot>& listing, UiService& service,
    ProjectIconCache& icons, const FileIconPreferences& preferences,
    SDL_GPUDevice* device, float dpi) {
    ProjectPanelHitTargets targets;
    const auto& snapshot = *listing;
    panel::Controls controls;
    if (snapshot.Directory == "Shared" || snapshot.Directory.starts_with("Shared/"))
        ImGui::TextDisabled("Hub shared library - read only");
    if (const auto opened = service.ReadProjectFileOpenStatus()) {
        if (opened->Pending) ImGui::TextDisabled("Opening World...");
        else if (!opened->Error.empty()) ImGui::TextWrapped("%s", opened->Error.c_str());
    }
    const auto segments = PathSegments(snapshot.Directory);
    if (!snapshot.Heading.empty() && _projectHeading != snapshot.Heading) {
        _projectHeading = snapshot.Heading;
        _folderBranches.clear();
        _expandedFolders = {std::string{}};
        _currentDirectory.clear();
        _lastListing.reset();
        _lastBranch = service.ReadDirectoryTree();
    }
    if (_currentDirectory != snapshot.Directory) {
        _currentDirectory = snapshot.Directory;
        _selectedDirectoryEntry.clear();
        _search[0] = '\0';
        _expandedFolders.emplace();
        for (const auto& segment : segments) _expandedFolders.emplace(segment.Path);
    }
    if (const auto branch = service.ReadDirectoryTree(); branch && branch != _lastBranch) {
        _lastBranch = branch;
        if (branch->Heading.empty() || branch->Heading == _projectHeading)
            RememberBranch(*branch, _expandedFolders.contains(branch->Directory));
    }
    if (listing != _lastListing) {
        _lastListing = listing;
        RememberBranch(snapshot, true);
    }
    auto selectedFile = service.ReadSelectedProjectFile();

    dpi = std::max(0.75f, dpi);
    const float available=ImGui::GetContentRegionAvail().x;
    const float searchWidth=std::min(190.f*dpi,std::max(90.f*dpi,available*.25f));
    const float pathWidth=std::max(60.f*dpi,available-searchWidth-110.f*dpi);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,ImVec2{5.f*dpi,4.f*dpi});
    const auto toolbar=ImGui::GetCursorScreenPos();panel::Band(33.f*dpi,35);
    float breadcrumbWidth = ImGui::CalcTextSize("Project").x + 10.f*dpi;
    for (const auto& segment : segments)
        breadcrumbWidth += ImGui::CalcTextSize(segment.Label.c_str()).x + 24.f*dpi;
    if (breadcrumbWidth <= pathWidth) {
        const auto crumb = [&](const char* label, std::string_view path) {
            const char* begin = path.empty()?"":path.data();
            ImGui::PushID(begin, begin+path.size());
            PushGhostButtonStyle();
            const bool current = path == snapshot.Directory;
            if (ImGui::Button(label) && !current) service.RequestDirectoryPanel(path);
            TraceUiItemForTest(0,0,("Breadcrumb:"+std::string(path)).c_str());
            ImGui::PopStyleColor(3);
            ImGui::PopID();
        };
        crumb("Project",{});
        for (const auto& segment : segments) {
            ImGui::SameLine(0,1.f*dpi);
            ImGui::AlignTextToFramePadding();
            ImGui::TextDisabled("›");
            ImGui::SameLine(0,1.f*dpi);
            crumb(segment.Label.c_str(),segment.Path);
        }
    } else {
        ImGui::SetNextItemWidth(pathWidth);
        if (ImGui::BeginCombo("##project_path", segments.empty()?"Project":segments.back().Label.c_str())) {
            if (ImGui::Selectable("Project", snapshot.Directory.empty())) service.RequestDirectoryPanel({});
            for (const auto& segment : segments) {
                ImGui::PushID(segment.Path.c_str());
                if (ImGui::Selectable(segment.Label.c_str(),snapshot.Directory==segment.Path))
                    service.RequestDirectoryPanel(segment.Path);
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
    }
    ImGui::SameLine(pathWidth+5.f*dpi);
    if(panel::IconButton("##project-refresh",panel::Glyph::Rotate,"刷新当前目录",true,false,24.f))
        service.RequestDirectoryPanel(snapshot.Directory);
    ImGui::SameLine();ImGui::SetNextItemWidth(searchWidth);
    panel::Search("##project_search","搜索当前目录",_search,sizeof(_search),true);
    TraceUiItemForTest(0, 0, "Project search", _search);
    ImGui::SameLine();
    if(panel::IconButton("##project-grid",panel::Glyph::Grid,"缩略图",true,!_listView,24.f))_listView=false;
    TraceUiItemForTest(0, 0, "ProjectView:Thumbnails");
    ImGui::SameLine();
    if(panel::IconButton("##project-list",panel::Glyph::List,"列表",true,_listView,24.f))_listView=true;
    TraceUiItemForTest(0, 0, "ProjectView:List");
    ImGui::PopStyleVar();ImGui::SetCursorScreenPos({toolbar.x,toolbar.y+33.f*dpi});
    const float treeWidth = std::min(FolderTreeWidth * dpi,
        std::max(88.0f * dpi, ImGui::GetContentRegionAvail().x * 0.42f));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, panel::Gray(28));
    if (ImGui::BeginChild("FolderTree", {treeWidth, 0}))
        DrawFolderTree(service, snapshot.Directory, dpi, targets);
    ImGui::EndChild();
    ImGui::PopStyleColor();
    ImGui::SameLine();

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                        ImVec2(8.0f * dpi, 8.0f * dpi));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, panel::Gray(35));
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * (_listView ? .94f : .83f));
    if (ImGui::BeginChild("FileGrid", ImVec2(0, 0),
                          ImGuiChildFlags_Borders)) {
        auto& passes=service.Passes;
        const bool shared=snapshot.Directory=="Shared" || snapshot.Directory.starts_with("Shared/");
        if (!shared && snapshot.Error.empty()) {
            std::string status;
            {
                std::lock_guard lock(passes.Mutex);
                status=passes.Status;
            }
            if (!status.empty()) {
                ImGui::TextWrapped("%s",status.c_str());
                TraceUiItemForTest(0,0,"PassStatus",status.c_str());
            }
            bool create=false;
            if (ImGui::IsWindowHovered() && ImGui::IsMouseReleased(ImGuiMouseButton_Right)) {
                ImGui::OpenPopup("ProjectActions");
                ImGui::SetNextWindowPos(ImGui::GetMousePos(),ImGuiCond_Appearing);
            }
            if (ImGui::BeginPopup("ProjectActions")) {
                ImGui::TextDisabled("新建 Pass");
                ImGui::Separator();
                {
                    std::lock_guard lock(passes.Mutex);
                    if (passes.Types.empty()) ImGui::TextDisabled("请先构建包含 Pass 类型的项目");
                    for (const auto& type:passes.Types) {
                        if (ImGui::MenuItem(type.c_str(),nullptr,false,!passes.Pending)) {
                            _passType=type;
                            _passFolder=snapshot.Directory;
                            if (_passFolder!="Source/Assets/Rendering" && !_passFolder.starts_with("Source/Assets/Rendering/"))
                                _passFolder="Source/Assets/Rendering";
                            std::snprintf(_passName,sizeof(_passName),"%s",type.substr(type.rfind('.')+1).c_str());
                            create=true;
                        }
                        TraceUiItemForTest(0,0,("CreatePass:"+type).c_str(),
                            std::to_string(reinterpret_cast<std::uintptr_t>(ImGui::GetWindowViewport()->PlatformHandle)).c_str());
                    }
                    if (passes.Types.empty()) TraceUiItemForTest(0,0,"NoPassTypes");
                }
                ImGui::EndPopup();
            }
            if (create) ImGui::OpenPopup("新建 Pass 实例");
            if (ImGui::BeginPopupModal("新建 Pass 实例",nullptr,ImGuiWindowFlags_AlwaysAutoResize)) {
                ImGui::TextUnformatted(_passType.c_str());
                if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
                bool enter=ImGui::InputText("名称",_passName,sizeof(_passName),ImGuiInputTextFlags_EnterReturnsTrue);
                const std::string path=_passFolder+"/"+_passName+".pass.json";
                ImGui::TextDisabled("%s",path.c_str());
                bool valid=*_passName && std::string_view(_passName).find_first_not_of(
                    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-")==std::string_view::npos &&
                    path.size()<sizeof(PassRequest::Path);
                if (!valid) ImGui::TextDisabled("请用字母、数字、短横线或下划线命名");
                ImGui::BeginDisabled(!valid);
                if ((ImGui::Button("创建") || enter) && valid) {
                    PassRequest request{};
                    _passType.copy(request.Type,sizeof(request.Type)-1);
                    path.copy(request.Path,sizeof(request.Path)-1);
                    std::lock_guard lock(passes.Mutex);
                    if (!passes.Pending) {
                        passes.Pending=request;
                        passes.Status="正在创建 Pass…";
                        ImGui::CloseCurrentPopup();
                    }
                }
                TraceUiItemForTest(0,0,"ConfirmCreatePass",
                    std::to_string(reinterpret_cast<std::uintptr_t>(ImGui::GetWindowViewport()->PlatformHandle)).c_str());
                ImGui::EndDisabled();
                ImGui::SameLine();
                if (ImGui::Button("取消") || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
                ImGui::EndPopup();
            }
        }
        if (!snapshot.Directory.empty()) {
            if (ImGui::Selectable("[..]"))
                service.RequestDirectoryPanel(ParentPath(snapshot.Directory));
        }
        if (!snapshot.Error.empty())
            ImGui::TextWrapped("%s", snapshot.Error.c_str());

        _visible.clear();
        for (const auto& entry : snapshot.Entries)
            if (IsVisibleName(entry.Name) &&
                ContainsFolded(entry.Name, _search)) _visible.push_back(&entry);
        if (snapshot.Error.empty() && _visible.empty()) {
            if (_search[0]) {
                ImGui::TextWrapped("当前目录没有匹配项");
                if (ImGui::Button("清除筛选##project-clear-search")) _search[0] = '\0';
                TraceUiItemForTest(0, 0, "Clear project search");
            } else {
                ImGui::TextWrapped("此目录没有可显示的内容");
            }
        }

        const float gridWidth = ImGui::GetContentRegionAvail().x;

        const int columns = _listView ? 1 :
            std::max(1, static_cast<int>(gridWidth / (CellWidth * dpi)));
        const float textHeight = ImGui::GetTextLineHeight();
        const float listItemHeight = std::ceil(textHeight + 5.f * dpi);
        const float rowHeight = _listView
            ? listItemHeight + 2.f * ImGui::GetStyle().CellPadding.y
            : (CellHeight + 7.f) * dpi;
        const int rows = static_cast<int>((_visible.size() + columns - 1) / columns);
        if (rows > 0 && ImGui::BeginTable("ProjectFiles", columns,
                ImGuiTableFlags_NoSavedSettings | ImGuiTableFlags_SizingStretchSame)) {
            ImGuiListClipper clipper;
            clipper.Begin(rows, rowHeight);
            while (clipper.Step()) {
                for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
                    ImGui::TableNextRow(ImGuiTableRowFlags_None, rowHeight);
                    for (int column = 0; column < columns; ++column) {
                        const auto index = static_cast<std::size_t>(row) * columns + column;
                        if (index >= _visible.size()) break;
                        ImGui::TableSetColumnIndex(column);
                        const auto& entry = *_visible[index];
                        ImGui::PushID(entry.Path.c_str());
                        const ImVec2 cell = ImGui::GetCursorScreenPos();
                        const float cellWidth = ImGui::GetContentRegionAvail().x;
                        const ImVec2 buttonSize(cellWidth, _listView ? listItemHeight : rowHeight - 2.f);
                        const bool activated = ImGui::Selectable("##project_item", false,
                            ImGuiSelectableFlags_AllowDoubleClick, buttonSize);
                        TraceUiItemForTest(0, 0, ("ProjectFile:" + entry.Path).c_str());
                        if (entry.Kind == DirectoryPanelEntryKind::Directory &&
                            ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
                            if (_selectedDirectoryEntry == entry.Path &&
                                ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                                service.RequestDirectoryPanel(entry.Path);
                            } else {
                                _selectedDirectoryEntry = entry.Path;
                                service.ClearProjectSelection();
                                selectedFile.reset();
                            }
                        } else if (entry.Kind == DirectoryPanelEntryKind::File &&
                                   activated &&
                                   ImGui::IsMouseReleased(ImGuiMouseButton_Left) &&
                                   !ImGui::IsMouseDragPastThreshold(ImGuiMouseButton_Left) &&
                                   service.SelectProjectFile(entry.Path)) {
                            // A drag must retain the entity Inspector/drop target.
                            _selectedDirectoryEntry.clear();
                            selectedFile = service.ReadSelectedProjectFile();
                        }
                        if (entry.Kind == DirectoryPanelEntryKind::File &&
                            ProjectIconFor(entry) == ProjectIconKind::World &&
                            activated &&
                            ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) &&
                            !ImGui::IsMouseDragPastThreshold(ImGuiMouseButton_Left))
                            service.RequestOpenProjectFile(entry.Path);
                        if(entry.Kind==DirectoryPanelEntryKind::File && entry.Path.size()<=MaxTextBytes && ImGui::BeginDragDropSource()) {
                            DragPayload payload{};payload.Kind=DragProjectFile;payload.TextSize=entry.Path.size();
                            std::memcpy(payload.Text,entry.Path.data(),entry.Path.size());
                            ImGui::SetDragDropPayload("TYE_EDITOR_DATA",&payload,sizeof(payload));
                            ImGui::TextUnformatted(entry.Name.c_str());ImGui::EndDragDropSource();
                        }
                        const bool hovered = ImGui::IsItemHovered();
                        const bool selected = _selectedDirectoryEntry == entry.Path ||
                            (selectedFile && selectedFile->Path == entry.Path);
                        const ImVec2 high = ImGui::GetItemRectMax();
                        if (entry.Path == "Assets") {
                            targets.Assets = ImVec2((cell.x + high.x) * 0.5f,
                                                    (cell.y + high.y) * 0.5f);
                            targets.HasAssets = true;
                        } else if (entry.Path == "escape") {
                            targets.Symlink = ImVec2((cell.x + high.x) * 0.5f,
                                                     (cell.y + high.y) * 0.5f);
                            targets.HasSymlink = true;
                        } else if (entry.Path == "Assets/PNG") {
                            targets.Child = ImVec2((cell.x + high.x) * 0.5f,
                                                   (cell.y + high.y) * 0.5f);
                            targets.HasChild = true;
                        } else if (entry.Path == "Assets/Fixture.fbx") {
                            targets.File = ImVec2((cell.x + high.x) * 0.5f,
                                                  (cell.y + high.y) * 0.5f);
                            targets.HasFile = true;
                        }
                        auto* draw = ImGui::GetWindowDrawList();
                        const ImU32 fill = ImGui::GetColorU32(selected ? panel::Selection() : panel::Gray(43));
                        const ImVec2 cardHigh{high.x-7.f*dpi,high.y-7.f*dpi};
                        if(!_listView) {
                            draw->AddRectFilled(cell,cardHigh,ImGui::GetColorU32(selected?panel::Selection():panel::Gray(28)),3.f*dpi);
                            draw->AddRectFilled(cell,{cardHigh.x,cell.y+74.f*dpi},ImGui::GetColorU32(panel::Gray(26)),3.f*dpi,ImDrawFlags_RoundCornersTop);
                            draw->AddRect(cell,cardHigh,ImGui::GetColorU32(selected?ImGui::GetStyleColorVec4(ImGuiCol_CheckMark):panel::Gray(52)),3.f*dpi);
                        } else if(hovered||selected) draw->AddRectFilled(cell,high,fill,3.f*dpi);
                        if (selected)
                            draw->AddRect(cell, high,
                                ImGui::GetColorU32(ImVec4{104.f/255.f,65.f/255.f,65.f/255.f,1}), 3.0f * dpi,
                                0, 1.0f * dpi);
                        const float iconExtent = _listView ? textHeight :
                            std::min(55.f*dpi,cellWidth-19.f*dpi);
                        const ImVec2 icon(_listView ? cell.x + 4.f * dpi :
                            cell.x + (cellWidth-7.f*dpi-iconExtent)*.5f,
                            cell.y + (_listView ? (listItemHeight - iconExtent) * .5f : 9.f * dpi));
                        const auto iconIndex = static_cast<std::size_t>(
                            ProjectIconFor(entry));
                        auto* texture = icons.Textures()[iconIndex];
                        if (const auto* rule = MatchFileIconRule(preferences.Rules(), entry)) {
                            texture = icons.Textures()[static_cast<std::size_t>(rule->Icon)];
                            if (!rule->Image.empty())
                                if (auto* custom = icons.IconImage(device, preferences.ImagePath(*rule).string()))
                                    texture = custom;
                        }
                        if (!texture && iconIndex == static_cast<std::size_t>(
                                ProjectIconKind::Texture))
                            texture = icons.Textures()[static_cast<std::size_t>(
                                ProjectIconKind::File)];
                        if (texture && iconExtent > 0.f) {
                            draw->AddImage(ImTextureRef(static_cast<ImTextureID>(
                                reinterpret_cast<std::uintptr_t>(texture))), icon,
                                ImVec2(icon.x + iconExtent,
                                       icon.y + iconExtent));
                        } else if (!_listView && iconExtent > 0.f) {
                            draw->PushClipRect(icon,
                                ImVec2(icon.x + iconExtent,
                                       icon.y + 64.0f * dpi), true);
                            DrawCenteredText(draw, TypeTag(entry), icon,
                                iconExtent, icon.y + 25.0f * dpi,
                                ImGui::GetColorU32(ImGuiCol_TextDisabled));
                            draw->PopClipRect();
                        }
                        const float labelY = cell.y +
                            (_listView ? (listItemHeight - textHeight) * .5f : 80.f * dpi);
                        const ImVec2 labelMin(cell.x + (_listView ? iconExtent + 9.f * dpi : 6.f * dpi), labelY);
                        const ImVec2 labelMax(high.x - (_listView ? 54.f : 2.f) * dpi,
                                              labelY + textHeight);
                        ImGui::RenderTextEllipsis(draw, labelMin, labelMax,
                            labelMax.x, entry.Name.c_str(), nullptr, nullptr);
                        if (_listView)
                            draw->AddText({high.x - 48.f * dpi, labelY},
                                ImGui::GetColorU32(ImGuiCol_TextDisabled), TypeTag(entry));
                        if(!_listView) {
                            draw->AddText({cell.x+6.f*dpi,cell.y+98.f*dpi},ImGui::GetColorU32(panel::Gray(149)),TypeTag(entry));
                            const auto kind=ProjectIconFor(entry);
                            const ImU32 tint=kind==ProjectIconKind::Material?IM_COL32(163,126,206,255):
                                kind==ProjectIconKind::Model?IM_COL32(103,183,238,255):
                                kind==ProjectIconKind::Texture?IM_COL32(123,188,131,255):IM_COL32(155,155,155,255);
                            draw->AddRectFilled({cell.x+1.f,cardHigh.y-3.f*dpi},{cardHigh.x-1.f,cardHigh.y},tint);
                        }
                        if (hovered) ImGui::SetTooltip("%s", entry.Path.c_str());
                        ImGui::PopID();
                    }
                }
            }
            ImGui::EndTable();
        }
    }
    ImGui::EndChild();
    ImGui::PopFont();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar();
    targets.SelectedDirectory = _selectedDirectoryEntry == "Assets" ? 1u :
        _selectedDirectoryEntry == "Assets/PNG" ? 2u : 0u;
    return targets;
}

}  // namespace tye::editor
