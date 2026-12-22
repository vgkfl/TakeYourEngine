#include "FileIconSettingsPanel.hpp"
#include "EditorPanelStyle.hpp"
#include "NativeWidgetTestProbe.hpp"
#include <imgui.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <cstdlib>

namespace tye::editor {
void FileIconSettingsPanel::Configure(const char* layoutPath) {
    if (!layoutPath) return;
    _error = !_preferences.Load(std::filesystem::path(layoutPath).parent_path() /
        "file-icons.json", _message);
    _draft = _preferences.Rules();
}

bool FileIconSettingsPanel::Navigation(float scale) {
    if (std::getenv("TYE_TEST_EDITOR_FILE_ICON_SETTINGS")) _showIcons = true;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, panel::Gray(24));
    if (ImGui::BeginChild("##settings_categories", {126.f*scale, 0})) {
        if (ImGui::Selectable("项目设置", !_showIcons)) _showIcons = false;
        if (ImGui::Selectable("文件图标", _showIcons)) _showIcons = true;
        TraceUiItemForTest(0, 0, "File icons category");
    }
    ImGui::EndChild(); ImGui::PopStyleColor(); ImGui::SameLine();
    return _showIcons;
}

void FileIconSettingsPanel::Draw(ProjectIconCache& icons, SDL_GPUDevice* device,
                                 SDL_Window* window) {
    panel::Controls controls(true);
    const float scale = panel::Scale();
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2{5.f*scale, 3.f*scale});
    bool pending = false;
    {
        std::lock_guard lock(_dialog->Mutex);
        if (_dialog->Completed) {
            _dialog->Completed = false;
            if (!_dialog->Error.empty()) { _message = _dialog->Error; _error = true; }
            else if (!_dialog->Path.empty() && _dialog->Row < _draft.size())
                _error = !_preferences.ImportImage(_dialog->Path,
                    _draft[_dialog->Row].Image, _message);
        }
        pending = _dialog->Pending;
    }
    ImGui::TextUnformatted("文件图标");
    ImGui::TextDisabled("按后缀匹配，保存后立即更新文件面板。");
    ImGui::SetNextItemWidth(std::max(90.f, ImGui::GetContentRegionAvail().x - 82.f));
    panel::Search("##icon_filter", "搜索后缀", _search, sizeof(_search));
    ImGui::SameLine();
    ImGui::BeginDisabled(pending || _draft.size() >= 64);
    if (ImGui::Button("添加规则")) _draft.push_back({{}, ProjectIconKind::File, {}});
    ImGui::EndDisabled();
    const float tableHeight = std::max(100.f*scale, ImGui::GetContentRegionAvail().y - 80.f*scale);
    ImGui::BeginDisabled(pending);
    if (ImGui::BeginTable("##file_icon_rules", 3,
            ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY |
            ImGuiTableFlags_SizingStretchProp, {0, tableHeight})) {
        ImGui::TableSetupColumn("后缀", ImGuiTableColumnFlags_WidthStretch, 4.f);
        ImGui::TableSetupColumn("图标", ImGuiTableColumnFlags_WidthStretch, 3.f);
        ImGui::TableSetupColumn("图片", ImGuiTableColumnFlags_WidthFixed, 102.f*scale);
        ImGui::TableSetupScrollFreeze(0, 1); ImGui::TableHeadersRow();
        for (std::size_t i = 0; i < _draft.size(); ++i) {
            auto& rule = _draft[i];
            if (_search[0] && rule.Suffixes.find(_search) == std::string::npos) continue;
            ImGui::PushID(static_cast<int>(i));
            ImGui::TableNextRow(); ImGui::TableSetColumnIndex(0);
            const bool special = rule.Suffixes == "@folder" || rule.Suffixes == "@file";
            if (special) ImGui::TextUnformatted(rule.Suffixes == "@folder" ? "文件夹" : "其他文件 / 默认");
            else {
                std::array<char, 257> text{};
                std::copy_n(rule.Suffixes.data(), std::min(rule.Suffixes.size(), text.size()-1), text.data());
                ImGui::SetNextItemWidth(-1);
                if (ImGui::InputText("##suffixes", text.data(), text.size())) rule.Suffixes = text.data();
                TraceUiItemForTest(0, i+1, "Icon suffixes");
            }
            ImGui::TableSetColumnIndex(1);
            auto* texture = icons.Textures()[static_cast<std::size_t>(rule.Icon)];
            if (!rule.Image.empty()) {
                if (auto* custom = icons.IconImage(device, _preferences.ImagePath(rule).string())) texture = custom;
            }
            if (texture) ImGui::Image(ImTextureRef(static_cast<ImTextureID>(
                reinterpret_cast<std::uintptr_t>(texture))), {22.f*scale, 22.f*scale});
            ImGui::SameLine(0, 4.f*scale); ImGui::SetNextItemWidth(-1);
            if (ImGui::BeginCombo("##builtin", std::string(FileIconLabel(rule.Icon)).c_str())) {
                for (std::size_t n = 0; n < ProjectIconCount; ++n) {
                    const auto kind = static_cast<ProjectIconKind>(n);
                    if (ImGui::Selectable(std::string(FileIconLabel(kind)).c_str(), kind == rule.Icon)) {
                        rule.Icon = kind; rule.Image.clear();
                    }
                }
                ImGui::EndCombo();
            }
            ImGui::TableSetColumnIndex(2);
            if (ImGui::Button(rule.Image.empty() ? "选择…" : "替换…")) {
                { std::lock_guard lock(_dialog->Mutex); _dialog->Pending = true; _dialog->Row = i; }
                auto* holder = new std::shared_ptr<Dialog>(_dialog);
                static const SDL_DialogFileFilter filter{"Image", "png;jpg;jpeg;bmp;webp;tga"};
                SDL_ShowOpenFileDialog([](void* user, const char* const* files, int) {
                    std::unique_ptr<std::shared_ptr<Dialog>> owned(static_cast<std::shared_ptr<Dialog>*>(user));
                    std::lock_guard lock((*owned)->Mutex);
                    (*owned)->Path = files && files[0] ? files[0] : "";
                    (*owned)->Error = files ? "" : SDL_GetError();
                    (*owned)->Pending = false; (*owned)->Completed = true;
                }, holder, window, &filter, 1, nullptr, false);
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", rule.Image.empty() ?
                "选择本地图片，复制为项目内的透明 128×128 PNG。" : rule.Image.c_str());
            ImGui::SameLine(0, 3.f*scale);
            ImGui::BeginDisabled(rule.Image.empty());
            if (ImGui::Button("R")) rule.Image.clear();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("使用内置图标");
            ImGui::EndDisabled(); ImGui::SameLine(0, 3.f*scale);
            ImGui::BeginDisabled(special);
            const bool remove = ImGui::Button("x");
            ImGui::EndDisabled(); ImGui::PopID();
            if (remove) { _draft.erase(_draft.begin()+i); break; }
        }
        ImGui::EndTable();
    }
    ImGui::Dummy({0, 6.f*scale});
    auto canonical = _draft; std::string validation;
    const bool valid = NormalizeFileIconRules(canonical, validation);
    const bool dirty = _forceSave || canonical != _preferences.Rules();
    ImGui::TextDisabled("图片保存在项目内；无法读取时使用内置图标。");
    ImGui::BeginDisabled(!valid || !dirty);
    if (ImGui::Button("保存并应用")) {
        _error = !_preferences.Save(_draft, _message);
        if (!_error) { _draft = _preferences.Rules(); _forceSave = false; _message = "已保存并应用"; }
    }
    TraceUiItemForTest(0, 0, "Save file icons");
    ImGui::EndDisabled(); ImGui::SameLine();
    if (ImGui::Button("放弃修改")) { _draft = _preferences.Rules(); _forceSave = false; _message.clear(); _error = false; }
    ImGui::SameLine();
    if (ImGui::Button("恢复默认")) { _draft = DefaultFileIconRules(); _forceSave = true; _message = "默认图标已载入，保存后应用。"; _error = false; }
    ImGui::SameLine();
    if (ImGui::Button("重新读取")) {
        _error = !_preferences.Load(_preferences.Path(), _message);
        if (!_error) { _draft = _preferences.Rules(); _forceSave = false; }
    }
    ImGui::EndDisabled();
    if (!valid || !_message.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, (!valid || _error) ? ImVec4{.94f, .72f, .36f, 1.f} : ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        ImGui::TextWrapped("%s", valid ? _message.c_str() : validation.c_str());
        ImGui::PopStyleColor();
    }
    ImGui::PopStyleVar();
}
} // namespace tye::editor
