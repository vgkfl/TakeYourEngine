#include "ConsolePanelRenderer.hpp"
#include "EditorPanelStyle.hpp"
#include "NativeWidgetTestProbe.hpp"

#include <imgui.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <string>
#include <string_view>
#include <unordered_map>

namespace tye::editor {
namespace {

bool ErrorLevel(Severity level) noexcept {
    return level == Severity::RecoverableError ||
           level == Severity::CoreFatal;
}

ImVec4 LevelColor(Severity level) noexcept {
    if (level == Severity::Warning) return {1.f, 181.f / 255.f, 46.f / 255.f, 1.f};
    if (ErrorLevel(level)) return {1.f, 70.f / 255.f, 85.f / 255.f, 1.f};
    return {.72f, .76f, .79f, 1.f};
}

bool ContainsCaseInsensitive(std::string_view text,
                             std::string_view search) noexcept {
    if (search.empty()) return true;
    return std::search(text.begin(), text.end(), search.begin(), search.end(),
        [](char left, char right) {
            return std::tolower(static_cast<unsigned char>(left)) ==
                   std::tolower(static_cast<unsigned char>(right));
        }) != text.end();
}

}  // namespace

void ConsolePanelRenderer::Reset() noexcept {
    _selectedRevision = 0;
    _cachedRevision = 0;
    _visible.clear();
}

void ConsolePanelRenderer::SelectLatest(
    const ConsolePanelSnapshot& snapshot) noexcept {
    if (!snapshot.Events.empty())
        _selectedRevision = snapshot.Events.back().Revision;
}

void ConsolePanelRenderer::Rebuild(const ConsolePanelSnapshot& snapshot) {
    _visible.clear();
    std::unordered_map<std::string, std::size_t> collapsed;
    const std::string_view search(_search.data());
    for (std::size_t i = 0; i < snapshot.Events.size(); ++i) {
        const auto& event = snapshot.Events[i];
        if ((event.Level == Severity::Info && !_showInfo) ||
            (event.Level == Severity::Warning && !_showWarning) ||
            (ErrorLevel(event.Level) && !_showError) ||
            (!ContainsCaseInsensitive(event.Code, search) &&
             !ContainsCaseInsensitive(event.Message, search))) continue;
        if (_collapse) {
            std::string key;
            key.reserve(event.Code.size() + event.Message.size() + 3);
            key.push_back(static_cast<char>(event.Level));
            key.append(event.Code);
            key.push_back('\0');
            key.append(event.Message);
            const auto [found, inserted] =
                collapsed.emplace(std::move(key), _visible.size());
            if (!inserted) {
                ++_visible[found->second].Count;
                continue;
            }
        }
        _visible.push_back({i, 1});
    }
    _cachedRevision = snapshot.Revision;
}

void ConsolePanelRenderer::Draw(
    UiService& service,
    const std::shared_ptr<const ConsolePanelSnapshot>& snapshot,
    float scale) {
    panel::Controls controls;
    ImGui::SetNextItemWidth(-1);
    if (ImGui::InputTextWithHint("##console_command", "Command (build)",
            _command.data(), _command.size(), ImGuiInputTextFlags_EnterReturnsTrue)) {
        if (std::string_view(_command.data()) == "build") {
            WorldHandle selected{};
            SimulationMode mode{};
            service.Active(selected, mode);
            _commandStatus = service.RequestWorldBuild(service.WorldDocumentOwner(selected),
                BuildPanelActionKind::WorldBuild)
                ? nullptr : "Select an open World and try again.";
        } else if (_command[0]) {
            _commandStatus = "Available command: build";
        }
        _command.fill(0);
    }
    TraceUiItemForTest(0, 0, "Console:Command");
    if (_commandStatus) ImGui::TextUnformatted(_commandStatus);
    const float availableWidth = std::max(1.f, ImGui::GetContentRegionAvail().x);
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float clearWidth = 54.f * scale, optionsWidth = 65.f * scale;
    const float segmentWidth = 78.f * scale;
    const bool oneLine = availableWidth >= 560.f * scale;
    const bool filterRow = availableWidth >= 360.f * scale;
    const float buttonWidth = filterRow ? segmentWidth :
        std::max(1.f, (availableWidth - spacing * 2.f) / 3.f);
    const bool cleared = ImGui::Button("Clear", {clearWidth, 31.f * scale});
    TraceUiItemForTest(0, 0, "Console:Clear");
    if (cleared) {
        service.ClearConsolePanel();
        Reset();
    }
    if (filterRow) ImGui::SameLine();
    else {
        ImGui::SameLine();
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.f,
            ImGui::GetContentRegionAvail().x - optionsWidth));
    }
    const auto options = [&] {
        if (ImGui::Button("Options", {optionsWidth, 31.f * scale}))
            ImGui::OpenPopup("##console_options");
        if (ImGui::BeginPopup("##console_options")) {
            if (ImGui::MenuItem("Collapse", nullptr, &_collapse)) _cachedRevision = 0;
            ImGui::MenuItem("Clear on Play", nullptr, &_clearOnPlay);
            ImGui::MenuItem("Error Pause", nullptr, &_errorPause);
            ImGui::MenuItem("Follow", nullptr, &_follow);
            ImGui::EndPopup();
        }
    };
    if (!filterRow) {
        options();
        ImGui::SetCursorPosY(ImGui::GetCursorPosY()+5.f*scale);
    }
    const auto segment = [&](const char* label, std::uint32_t count,
                             bool& selected, ImVec4 color) {
        char text[48]{};
        std::snprintf(text, sizeof(text), "%s %u###console_filter_%s", label, count, label);
        ImGui::PushStyleColor(ImGuiCol_Text, selected ? color : panel::Gray(130));
        ImGui::PushStyleColor(ImGuiCol_Button, selected ? panel::Gray(48) : ImVec4{0,0,0,0});
        ImGui::PushStyleColor(ImGuiCol_Border, selected ? panel::Gray(76) : ImVec4{0,0,0,0});
        if (ImGui::Button(text, {buttonWidth, 31.f*scale})) {
            selected = !selected;
            _cachedRevision = 0;
        }
        if (std::string_view(label) == "Log")
            TraceUiItemForTest(0, 0, "Console:Log", text);
        ImGui::PopStyleColor(3);
    };
    segment("Log", snapshot ? snapshot->InfoCount : 0, _showInfo, LevelColor(Severity::Info));
    ImGui::SameLine();
    segment("Warn", snapshot ? snapshot->WarningCount : 0, _showWarning, LevelColor(Severity::Warning));
    ImGui::SameLine();
    segment("Error", snapshot ? snapshot->ErrorCount : 0, _showError, LevelColor(Severity::RecoverableError));
    if (oneLine) {
        ImGui::SameLine();
        ImGui::SetNextItemWidth(std::max(1.f, availableWidth-clearWidth-segmentWidth*3.f-optionsWidth-spacing*5.f));
    } else {
        if (filterRow) { ImGui::SameLine(); options(); }
        ImGui::SetCursorPosY(ImGui::GetCursorPosY()+5.f*scale);
        ImGui::SetNextItemWidth(-1);
    }
    if (panel::Search("##console_search", "Search messages", _search.data(), _search.size()))
        _cachedRevision = 0;
    if (oneLine) { ImGui::SameLine(); options(); }
    ImGui::SetCursorPosY(ImGui::GetCursorPosY()+7.f*scale);
    ImGui::Separator();
    // The empty frame can end here, so register the gap as an ImGui item.
    ImGui::Dummy({0.f, 5.f * scale});

    if (!snapshot || cleared) return;
    if (snapshot->HasGap || snapshot->DisplayOverwrittenCount ||
        !snapshot->ReaderComplete) {
        ImGui::TextColored(LevelColor(Severity::Warning),
            "Diagnostics incomplete: source dropped %llu, display replaced %llu%s",
            static_cast<unsigned long long>(snapshot->DroppedCount),
            static_cast<unsigned long long>(snapshot->DisplayOverwrittenCount),
            snapshot->ReaderComplete ? "" : ", reader retry pending");
    }
    const bool newRevision = _cachedRevision != snapshot->Revision;
    if (newRevision) Rebuild(*snapshot);

    const auto selected = std::find_if(snapshot->Events.begin(),
        snapshot->Events.end(), [&](const ConsolePanelEvent& event) {
            return event.Revision == _selectedRevision;
        });
    const bool hasDetail = selected != snapshot->Events.end();
    const float available = ImGui::GetContentRegionAvail().y;
    const float detail = hasDetail
        ? std::clamp(_detailHeight * scale, 40.f * scale,
            std::max(40.f * scale, available - 60.f * scale)) : 0.f;
    const float listHeight = hasDetail
        ? std::max(40.f * scale, available - detail - 4.f * scale) : 0.f;
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {0, 0});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
    ImGui::PushStyleColor(ImGuiCol_ChildBg, panel::Gray(25));
    if (ImGui::BeginChild("##console_rows", {0, listHeight})) {
        if (ImGui::IsWindowHovered() &&
            (ImGui::GetIO().MouseWheel != 0.f ||
             ImGui::IsMouseDown(ImGuiMouseButton_Left))) _follow = false;
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(_visible.size()), 38.f * scale);
        while (clipper.Step()) {
            for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
                const auto& visible = _visible[static_cast<std::size_t>(row)];
                const auto& event = snapshot->Events[visible.EventIndex];
                char count[24]{};
                if (visible.Count > 1)
                    std::snprintf(count, sizeof(count), " (%u)", visible.Count);
                ImGui::PushID(static_cast<int>(event.Revision >> 32));
                ImGui::PushID(static_cast<int>(event.Revision));
                if (ImGui::Selectable("##console_row",
                        event.Revision == _selectedRevision, 0,
                        {0.f, 38.f * scale})) {
                    _selectedRevision = event.Revision;
                    _follow = false;
                }
                const auto top = ImGui::GetItemRectMin();
                const auto bottom = ImGui::GetItemRectMax();
                const float y = top.y + (bottom.y-top.y-ImGui::GetTextLineHeight())*.5f;
                auto* draw = ImGui::GetWindowDrawList();
                draw->PushClipRect(top, bottom, true);
                const bool selectedRow = event.Revision == _selectedRevision;
                if (selectedRow) draw->AddRectFilled(top, {top.x+2.f*scale,bottom.y}, ImGui::GetColorU32(ImGuiCol_CheckMark));
                draw->AddCircleFilled({top.x+12.f*scale,(top.y+bottom.y)*.5f},3.f*scale,
                    ImGui::GetColorU32(LevelColor(event.Level)));
                const float codeWidth = ImGui::CalcTextSize(event.Code.c_str()).x;
                const float codeEnd = std::min(bottom.x-12.f*scale,top.x+24.f*scale+codeWidth);
                panel::Ellipsis(draw, {top.x+24.f*scale,y}, {codeEnd,bottom.y}, event.Code.c_str(), LevelColor(event.Level));
                const float countWidth = visible.Count > 1 ? ImGui::CalcTextSize(count).x + 6.f*scale : 0.f;
                const float messageX = std::min(bottom.x,codeEnd+(event.Code.empty() ? 0.f : 10.f*scale));
                panel::Ellipsis(draw, {messageX,y}, {std::max(messageX,bottom.x-countWidth-8.f*scale),bottom.y},
                    event.Message.c_str(), panel::Gray(180));
                if (countWidth) draw->AddText({bottom.x-countWidth,y},ImGui::GetColorU32(panel::Gray(146)),count);
                draw->AddLine({top.x,bottom.y-1}, {bottom.x,bottom.y-1}, ImGui::GetColorU32(panel::Gray(45)));
                draw->PopClipRect();
                ImGui::PopID();
                ImGui::PopID();
            }
        }
        if (_follow && newRevision && !_visible.empty())
            ImGui::SetScrollHereY(1.f);
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);

    if (!hasDetail) return;
    ImGui::InvisibleButton("##console_splitter", {ImGui::GetContentRegionAvail().x,
        4.f * scale});
    if (ImGui::IsItemActive()) {
        _detailHeight = std::max(40.f,
            _detailHeight - ImGui::GetIO().MouseDelta.y / scale);
    }
    if (ImGui::IsItemActive() || ImGui::IsItemHovered()) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
        const float line = ImGui::GetStyle().DockingSeparatorSize;
        const float y = std::floor(ImGui::GetItemRectMin().y + (ImGui::GetItemRectSize().y - line) * .5f);
        ImGui::RenderSplitterHighlight({ImGui::GetItemRectMin().x, y, ImGui::GetItemRectMax().x, y + line},
                                       ImGuiAxis_Y, ImGui::IsItemActive());
    }
    std::string detailText = selected->Code;
    if (!detailText.empty()) detailText += "\n";
    detailText += selected->Message;
    ImGui::InputTextMultiline("##console_detail", detailText.data(),
        detailText.size() + 1, {-1.f, -1.f}, ImGuiInputTextFlags_ReadOnly);
}

}  // namespace tye::editor
