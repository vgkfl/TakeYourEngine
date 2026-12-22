#pragma once

#include "EditorPanelStyle.hpp"
#include "EditorUiService.hpp"
#include "NativeWidgetTestProbe.hpp"
#include "ProbeBake.hpp"

#include <Editor/include/Support/tye/editor/EditorWindow.hpp>
#include <algorithm>
#include <cstdio>

namespace tye::editor {

// One host tool follows the active document. All authored values, including
// uncommitted edits and pending requests, live in that World's UiService entry.
class ReflectionProbeWindow final : public EditorSmallWindow {
public:
    static constexpr auto Title = "反射探针###tye_reflection_probes";
    static constexpr EditorWindowMetadata TyeEditorWindow{
        .Id = 0x7fff0012, .Title = "反射探针", .MenuPath = "Window/渲染",
        .Closable = true, .Dock = WindowDockHint::Right, .InitiallyOpen = false};

    bool Open = TyeEditorWindow.InitiallyOpen;
    bool Visible = false;
    bool Floating = false;
    bool RequestFocus = false;
    bool Redock = false;
    ImGuiID Dockspace = 0;

    void OnOpen() override { Open = true; }
    void OnFocus() override { RequestFocus = true; }
    void OnClose() override {
        Open = Visible = Floating = RequestFocus = Redock = false;
        Dockspace = 0;
    }

    void DrawMenu(WorldHandle world) {
        const bool expanded = ImGui::BeginMenu("渲染");
        TraceUiItemForTest(0, world.Index, "Rendering tools");
        if (!expanded) return;
        if (ImGui::MenuItem(TyeEditorWindow.Title.data(), nullptr, Open)) {
            if (!Open) OnOpen();
            OnFocus();
        }
        TraceUiItemForTest(0, world.Index, "Reflection probe");
        ImGui::EndMenu();
    }

    void Draw(UiService& service, WorldHandle world, const render::RenderDispatchApi* api,
              void* instance) {
        auto state = service.Probe(world);
        if (!state.Ready) {
            ImGui::TextDisabled("当前 World 未启用反射探针");
            TraceUiItemForTest(0, world.Index, "Probes unavailable");
            return;
        }
        ImGui::PushID(static_cast<int>(world.Index));
        ImGui::PushID(static_cast<int>(world.Generation));
        panel::Controls controls(true);
        const float scale = panel::Scale();
        ImGui::PushStyleVarY(ImGuiStyleVar_ItemSpacing, 4.f * scale);
        ImGui::BeginDisabled(state.Pending);
        bool changed = state.Multiple && DrawSelection(state, world);
        ImGui::PushID(static_cast<int>(state.Selected));
        changed |= DrawFields(state);
        ImGui::PopID();
        if (changed) state.Message[0] = 0;
        const bool valid = Valid(state.Request.Value);
        DrawActions(state, world, api, instance, valid, changed);
        ImGui::EndDisabled();

        if (changed) {
            state.Pending = state.Request.Action != ProbeAction::None;
            service.EditProbe(world, state);
        }
        const char* message = !valid ? "请检查采集位置、范围和色调通道（0 到 4）" :
            state.Pending ? "处理中…" :
            state.Message[0] ? state.Message.data() :
            state.NeedsBake ? "采集位置或图层已变更，需重新烘焙标 * 的探针" :
            state.Edited ? "参数已修改，可直接预览" :
            state.Dirty ? "已预览，尚未保存" : "预览应用于当前 World，保存会写入整组探针";
        ImGui::PushStyleColor(ImGuiCol_Text, valid ? panel::Gray(158) : tone::Accent);
        ImGui::TextWrapped("%s", message);
        ImGui::PopStyleColor();
        TraceUiItemForTest(0, world.Index, message);
        ImGui::PopStyleVar();
        ImGui::PopID();
        ImGui::PopID();
    }

private:
    static bool DrawSelection(UiService::ProbeState& state, WorldHandle world) {
        auto& set = state.Request.Value;
        bool changed = false;
        const float spacing = ImGui::GetStyle().ItemSpacing.x;
        const float actions = ImGui::CalcTextSize("复制").x * 2.f +
            ImGui::GetStyle().FramePadding.x * 4.f + spacing;
        const float width = ImGui::GetContentRegionAvail().x;
        const bool wrap = width < actions + set.Count * 62.f * panel::Scale();
        const float tabWidth = std::floor((width - (wrap ? 0.f : actions + spacing) + spacing) / set.Count) - spacing;
        for (unsigned i = 0; i < set.Count; ++i) {
            if (i) ImGui::SameLine();
            char title[32];
            std::snprintf(title, sizeof(title), "探针 %u%s", i + 1, state.NeedsBake & (1u << i) ? " *" : "");
            const bool selected = state.Selected == i;
            if (selected) PushFlatButtonStyle(panel::Selection());
            if (ImGui::Button(title, {tabWidth, 0.f}) && !selected) {
                state.Selected = i;
                changed = true;
            }
            if (selected) ImGui::PopStyleColor(3);
            TraceUiItemForTest(0, world.Index, title, selected ? "selected" : "");
        }
        if (!wrap) ImGui::SameLine();
        ImGui::BeginDisabled(set.Count >= 3);
        if (ImGui::Button("复制")) {
            set.Regions[set.Count] = set.Regions[state.Selected];
            if (state.NeedsBake & (1u << state.Selected)) state.NeedsBake |= 1u << set.Count;
            state.Selected = set.Count++;
            state.Edited = changed = true;
        }
        TraceUiItemForTest(0, world.Index, "Duplicate probe");
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(set.Count <= 1);
        if (ImGui::Button("移除")) {
            const auto index = state.Selected;
            for (unsigned i = index + 1; i < set.Count; ++i) set.Regions[i - 1] = set.Regions[i];
            const unsigned keep = (1u << index) - 1;
            state.NeedsBake = (state.NeedsBake & keep) | ((state.NeedsBake >> 1) & ~keep);
            --set.Count;
            state.Selected = std::min(index, set.Count - 1);
            state.Edited = changed = true;
        }
        TraceUiItemForTest(0, world.Index, "Remove probe");
        ImGui::EndDisabled();
        return changed;
    }

    static bool DrawFields(UiService::ProbeState& state) {
        auto& region = state.Request.Value.Regions[state.Selected];
        auto& p = region.Data;
        const auto field = [](const char* name) {
            ImGui::AlignTextToFramePadding();
            ImGui::TextDisabled("%s", name);
            ImGui::SameLine(78.f * panel::Scale());
            ImGui::SetNextItemWidth(-1.f);
        };
        field("采集位置");
        bool moved = ImGui::DragFloat3("##position", p.Position, .05f, 0.f, 0.f, "%.2f");
        field("范围下限");
        bool edited = ImGui::DragFloat3("##lower", p.Lower, .05f, 0.f, 0.f, "%.2f");
        field("范围上限");
        edited |= ImGui::DragFloat3("##upper", p.Upper, .05f, 0.f, 0.f, "%.2f");
        field("反射强度");
        edited |= ImGui::SliderFloat("##strength", &p.Strength, 0, 8, "%.2f");
        TraceUiItemForTest(0, state.Selected, "Probe strength");
        if (state.Multiple) {
            field("反射色调");
            edited |= ImGui::ColorEdit3("##tint", region.Tint, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR);
            field("边缘渐变");
            edited |= ImGui::DragFloat("##fade", &region.Fade, .02f, 0, 100, "%.2f");
            field("盒投影");
            edited |= ImGui::SliderFloat("##parallax", &region.Parallax, 0, 1, "%.2f");
            if (ImGui::TreeNodeEx("采集图层", ImGuiTreeNodeFlags_SpanAvailWidth)) {
                ImGui::TextDisabled("十六进制掩码。自定义材质为 0 时仅采集前向。");
                const auto mask = [&](const char* name, unsigned& value) {
                    field(name);
                    ImGui::PushID(name);
                    const bool modified = ImGui::InputScalar("##mask", ImGuiDataType_U32,
                        &value, nullptr, nullptr, "%08X", ImGuiInputTextFlags_CharsHexadecimal);
                    ImGui::PopID();
                    return modified;
                };
                moved |= mask("前向", p.ForwardLayers);
                moved |= mask("投影", p.CasterLayers);
                moved |= mask("自定义材质", region.MeshLayers);
                ImGui::TreePop();
            }
        }
        if (moved) state.NeedsBake |= 1u << state.Selected;
        if (moved || edited) state.Edited = true;
        return moved || edited;
    }

    static bool Valid(const ProbeSet& set) {
        for (unsigned j = 0; j < set.Count; ++j) {
            const auto& item = set.Regions[j].Data;
            for (auto c : set.Regions[j].Tint)
                if (!(c >= 0 && c <= 4)) return false;
            for (int i = 0; i < 3; ++i)
                if (!(item.Lower[i] < item.Upper[i] && item.Position[i] >= item.Lower[i] &&
                      item.Position[i] <= item.Upper[i])) return false;
        }
        return true;
    }

    static void DrawActions(UiService::ProbeState& state, WorldHandle world,
                            const render::RenderDispatchApi* api, void* instance, bool valid, bool& changed) {
        auto& set = state.Request.Value;
        const float gap = ImGui::GetStyle().ItemSpacing.x;
        const float width = ImGui::GetContentRegionAvail().x;
        const bool narrow = width < 208.f * panel::Scale();
        const float half = narrow ? -1.f : std::floor((width - gap) * .5f);
        ImGui::BeginDisabled(!valid);
        const bool bake = ImGui::Button("烘焙并预览", {set.Count > 1 ? half : -1.f, 0.f});
        TraceUiItemForTest(0, world.Index, "Bake probe");
        bool bakeAll = false;
        if (set.Count > 1) {
            if (!narrow) ImGui::SameLine();
            bakeAll = ImGui::Button("全部烘焙", {-1.f, 0.f});
            TraceUiItemForTest(0, world.Index, "Bake all probes");
        }
        if (bake || bakeAll) {
            auto candidate = set;
            bool ok = true;
            for (unsigned i = 0; i < set.Count && ok; ++i)
                if (bakeAll || i == state.Selected || (state.NeedsBake & (1u << i)))
                    ok = probe::Bake(api, instance, world, candidate.Regions[i]);
            if (ok) {
                set = candidate;
                state.Request.Action = ProbeAction::Preview;
            } else {
                std::snprintf(state.Message.data(), state.Message.size(), "采集失败，请检查材质通道及图层。已保留原画面");
            }
            changed = true;
        }
        const float third = narrow ? -1.f : std::floor((width - 2.f * gap) / 3.f);
        ImGui::BeginDisabled(!state.Edited || state.NeedsBake);
        if (ImGui::Button("预览参数", {third, 0.f})) {
            state.Request.Action = ProbeAction::Preview;
            changed = true;
        }
        TraceUiItemForTest(0, world.Index, "Preview probe settings");
        ImGui::EndDisabled();
        ImGui::EndDisabled();
        if (!narrow) ImGui::SameLine();
        ImGui::BeginDisabled(!state.Dirty || state.Edited || changed);
        if (ImGui::Button("保存探针", {third, 0.f})) {
            state.Request.Action = ProbeAction::Save;
            changed = true;
        }
        TraceUiItemForTest(0, world.Index, "Save probe");
        ImGui::EndDisabled();
        if (!narrow) ImGui::SameLine();
        if (ImGui::Button("恢复已保存", {-1.f, 0.f})) {
            state.Request.Action = ProbeAction::Restore;
            changed = true;
        }
        TraceUiItemForTest(0, world.Index, "Restore probe");
    }
};

} // namespace tye::editor
