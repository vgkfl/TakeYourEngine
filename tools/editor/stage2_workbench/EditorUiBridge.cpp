#include "EditorUiBridge.hpp"
#include "ProjectEditorScript.hpp"

#include <algorithm>
#include <array>
#include <string_view>
#include <vector>

namespace tye::workbench {
namespace {

constexpr float HeaderHeight = 30.f;
constexpr float RowHeight = 30.f;
constexpr float Margin = 8.f;

ui::Rect ProjectWidgetBounds(std::uint64_t id) noexcept {
    using Project = ProjectEditorScript;
    switch (id) {
    case 1: return {16, 40, 248, 28};
    case 2: return {16, 70, 248, 22};
    case Project::BuildButtonId: return {16, 110, 118, 26};
    case Project::CancelButtonId: return {146, 110, 118, 26};
    case 5: return {16, 144, 248, 30};
    case 8: return {16, 220, 248, 22};
    case Project::ParentButtonId: return {16, 248, 72, 24};
    case Project::RefreshButtonId: return {96, 248, 78, 24};
    case 12: return {16, 526, 248, 22};
    case Project::PreviousPageButtonId: return {16, 552, 118, 24};
    case Project::NextPageButtonId: return {146, 552, 118, 24};
    case 9: return {16, 582, 248, 40};
    default:
        if (id >= Project::FirstDirectoryButtonId &&
            id < Project::FirstDirectoryButtonId + 8)
            return {16, 282 + 29.f * static_cast<float>(
                id - Project::FirstDirectoryButtonId), 248, 27};
        return {};
    }
}

bool SameRect(editor::Rect a, editor::Rect b) noexcept {
    return a.X == b.X && a.Y == b.Y && a.Width == b.Width &&
           a.Height == b.Height;
}

}  // namespace

EditorUiBridge::EditorUiBridge(
    const editor::EditorSnapshotControlApi& snapshot, void* snapshotInstance,
    const editor::EditorInputControlApi& input, void* inputInstance,
    const ui::UiControlApi& uiApi, void* uiInstance,
    const window::WindowPointerApi& pointer, void* pointerInstance,
    bool workbenchChrome) noexcept
    : _snapshot(snapshot), _snapshotInstance(snapshotInstance),
      _input(input), _inputInstance(inputInstance), _ui(uiApi),
      _uiInstance(uiInstance), _pointer(pointer),
      _pointerInstance(pointerInstance),
      _workbenchChrome(workbenchChrome) {}

bool EditorUiBridge::SameLayout(const editor::SnapshotInfo& info,
                                std::int32_t width,
                                std::int32_t height) const noexcept {
    if (_root == ui::NodeHandle{} || width != _width || height != _height ||
        info.WindowCount != _layoutInfo.WindowCount ||
        info.WidgetCount != _layoutInfo.WidgetCount) return false;
    for (std::uint32_t i = 0; i < info.WindowCount; ++i)
        if (_windows[i].Id != _layoutWindows[i].Id ||
            !SameRect(_windows[i].Bounds, _layoutWindows[i].Bounds))
            return false;
    for (std::uint32_t i = 0; i < info.WidgetCount; ++i)
        if (_widgets[i].WindowId != _nodes[i].WindowId ||
            _widgets[i].Id != _nodes[i].WidgetId ||
            _widgets[i].Kind != _nodes[i].Kind ||
            _widgets[i].Enabled != _nodes[i].Enabled) return false;
    return true;
}

bool EditorUiBridge::Rebuild(const editor::SnapshotInfo& info,
                             std::int32_t width,
                             std::int32_t height) noexcept {
    if (info.WindowCount + info.WidgetCount + 1 > ui::MaxNodes)
        return false;
    if (_root != ui::NodeHandle{} &&
        _ui.DestroyNode(_uiInstance, _root) != ui::Ok) return false;
    _root = {};
    _layoutInfo = {};
    const ui::NodeDesc viewport{{0, 0, static_cast<float>(width),
                                  static_cast<float>(height)}};
    if (_ui.CreateNode(_uiInstance, {}, &viewport, &_root) != ui::Ok)
        return false;
    if (_root.World != info.Stamp.World) {
        static_cast<void>(_ui.DestroyNode(_uiInstance, _root));
        _root = {};
        return false;
    }

    std::array<ui::NodeHandle, editor::MaxWindows> windowNodes{};
    std::array<std::uint32_t, editor::MaxWindows> rows{};
    for (std::uint32_t i = 0; i < info.WindowCount; ++i) {
        const auto& bounds = _windows[i].Bounds;
        const ui::NodeDesc desc{{bounds.X, bounds.Y, bounds.Width,
                                 bounds.Height}};
        if (_ui.CreateNode(_uiInstance, _root, &desc, &windowNodes[i]) != ui::Ok)
            return false;
    }
    _windowNodes = windowNodes;
    for (std::uint32_t i = 0; i < info.WidgetCount; ++i) {
        const auto& widget = _widgets[i];
        const auto window = std::find_if(
            _windows.begin(), _windows.begin() + info.WindowCount,
            [&widget](const auto& candidate) {
                return candidate.Id == widget.WindowId;
            });
        if (window == _windows.begin() + info.WindowCount) return false;
        const auto index = static_cast<std::uint32_t>(window - _windows.begin());
        const auto row = rows[index]++;
        const auto custom = _workbenchChrome && width >= 900 && height >= 600 &&
            widget.WindowId == ProjectEditorScript::WindowId;
        const ui::NodeDesc desc{
            custom ? ProjectWidgetBounds(widget.Id) : ui::Rect{
                Margin, HeaderHeight + RowHeight * row,
                std::max(0.f, window->Bounds.Width - 2 * Margin), RowHeight},
            true, widget.Enabled, widget.Kind == editor::Button};
        ui::NodeHandle node{};
        if (_ui.CreateNode(_uiInstance, windowNodes[index], &desc, &node) !=
            ui::Ok) return false;
        _nodes[i] = {widget.WindowId, widget.Id, widget.Kind,
                     widget.Enabled, node};
    }
    std::copy_n(_windows.begin(), info.WindowCount, _layoutWindows.begin());
    _layoutInfo = info;
    _width = width;
    _height = height;
    return true;
}

EditorUiStepResult EditorUiBridge::Step() noexcept {
    if (!_snapshotInstance || !_inputInstance || !_uiInstance ||
        !_pointerInstance || !_snapshot.ReadSnapshot ||
        !_input.SubmitButton || !_ui.CreateNode || !_ui.DestroyNode ||
        !_ui.PointerDown || !_pointer.ReadEvents)
        return {EditorUiStepStatus::InvalidBinding};

    std::array<window::PointerEvent, window::MaxPointerEvents> events{};
    window::PointerBatchInfo batch{};
    const auto read = _pointer.ReadEvents(
        _pointerInstance, _cursor, events.data(), events.size(), &batch);
    if (read == window::PointerReadResult::Inactive)
        return {EditorUiStepStatus::Inactive};
    if (read == window::PointerReadResult::Overrun) {
        _cursor = batch.LatestSequence;
        return {EditorUiStepStatus::InputOverrun};
    }
    if (read != window::PointerReadResult::Ok || batch.ViewportWidth < 0 ||
        batch.ViewportHeight < 0)
        return {EditorUiStepStatus::InvalidBinding};

    editor::SnapshotInfo frame{};
    if (_snapshot.ReadSnapshot(_snapshotInstance, _windows.data(),
                               _windows.size(), _widgets.data(),
                               _widgets.size(), &frame) != editor::Ok)
        return {EditorUiStepStatus::EditorFailed};
    if (!SameLayout(frame, batch.ViewportWidth, batch.ViewportHeight) &&
        !Rebuild(frame, batch.ViewportWidth, batch.ViewportHeight))
        return {EditorUiStepStatus::UiFailed};
    _layoutInfo.Stamp = frame.Stamp;

    EditorUiStepResult result{};
    for (std::uint32_t i = 0; i < batch.EventCount; ++i) {
        const auto& event = events[i];
        _cursor = event.Sequence;
        if (event.Kind != window::PointerEventKind::Down ||
            event.Button != 1) continue;
        ui::PointerResult hit{};
        if (_ui.PointerDown(_uiInstance, event.X, event.Y, &hit) != ui::Ok)
            return {EditorUiStepStatus::UiFailed, result.ButtonsDispatched};
        const auto widget = std::find_if(
            _nodes.begin(), _nodes.begin() + frame.WidgetCount,
            [&hit](const WidgetNode& node) {
                return node.Kind == editor::Button && node.Node == hit.Hit;
            });
        if (widget == _nodes.begin() + frame.WidgetCount) continue;
        if (_input.SubmitButton(_inputInstance, frame.Stamp,
                                widget->WindowId, widget->WidgetId) !=
            editor::Ok)
            return {EditorUiStepStatus::EditorFailed, result.ButtonsDispatched};
        ++result.ButtonsDispatched;
    }
    return result;
}

bool EditorUiBridge::PublishOverlay(const render::RenderControlApi& renderApi,
                                    void* renderInstance,
                                    std::uint64_t viewIdentity) noexcept {
    if (!renderInstance || !renderApi.PublishOverlay || !_ui.ReadSnapshot ||
        !_uiInstance) return false;
    try {
        std::array<ui::NodeSnapshot, ui::MaxNodes> nodes{};
        ui::SnapshotInfo uiInfo{};
        if (_ui.ReadSnapshot(_uiInstance, nodes.data(), nodes.size(), &uiInfo) != ui::Ok)
            return false;
        if (uiInfo.Count > nodes.size()) return false;
        const auto findNode = [&](ui::NodeHandle handle) -> const ui::NodeSnapshot* {
            const auto found = std::find_if(nodes.begin(), nodes.begin() + uiInfo.Count,
                [&](const auto& node) { return node.Handle == handle; });
            return found == nodes.begin() + uiInfo.Count ? nullptr : &*found;
        };
        std::vector<render::OverlayItem> items;
        items.reserve(_layoutInfo.WindowCount * 3 + _layoutInfo.WidgetCount * 2);
        const auto add = [&](render::OverlayKind kind, const ui::Rect& bounds,
                             float red, float green, float blue, float alpha,
                             const char* text = nullptr,
                             std::uint32_t textBytes = 0) {
            if (items.size() == render::MaxOverlayItems) return false;
            render::OverlayItem item{};
            item.Kind = kind;
            item.X = bounds.X;
            item.Y = bounds.Y;
            item.Width = bounds.Width;
            item.Height = bounds.Height;
            item.Red = red;
            item.Green = green;
            item.Blue = blue;
            item.Alpha = alpha;
            item.Text = text;
            item.TextBytes = textBytes;
            items.push_back(item);
            return true;
        };
        const auto rectangle = [&](ui::Rect bounds, float red, float green,
                                   float blue, float alpha = 1.f) {
            return add(render::OverlayKind::Rectangle, bounds,
                       red, green, blue, alpha);
        };
        const auto label = [&](ui::Rect bounds, std::string_view value,
                               float red, float green, float blue) {
            return add(render::OverlayKind::Text, bounds, red, green,
                       blue, 1.f, value.data(),
                       static_cast<std::uint32_t>(value.size()));
        };
        const bool chrome = _workbenchChrome && _width >= 900 && _height >= 600;
        if (chrome) {
            const float width = static_cast<float>(_width);
            const float height = static_cast<float>(_height);
            const float left = 280.f;
            const float right = width - 270.f;
            const float bottom = height - 178.f;
            if (!rectangle({0, 0, width, height}, .098f, .098f, .098f) ||
                !rectangle({0, 0, width, 48}, .16f, .16f, .16f) ||
                !rectangle({0, 47, width, 1}, .08f, .08f, .08f) ||
                !rectangle({16, 17, 12, 12}, .922f, .341f, .341f) ||
                !label({38, 14, 230, 22}, "TAKE YOUR ENGINE",
                       .88f, .88f, .88f) ||
                !label({width - 132, 14, 116, 22}, "EDITOR PREVIEW",
                       .55f, .55f, .55f) ||
                !rectangle({left, 48, right - left, bottom - 48},
                           .108f, .108f, .108f) ||
                !rectangle({left, 48, right - left, 31},
                           .20f, .20f, .20f) ||
                !rectangle({left, 77, 74, 2}, .922f, .341f, .341f) ||
                !label({left + 16, 55, 140, 22}, "WORLD",
                       .84f, .84f, .84f) ||
                !label({right - 144, 55, 130, 22}, "NO ACTIVE WORLD",
                       .55f, .55f, .55f) ||
                !label({left + 24, 120, right - left - 48, 24},
                       "No active World", .48f, .48f, .48f) ||
                !rectangle({right, 48, width - right, bottom - 48},
                           .15f, .15f, .15f) ||
                !rectangle({right, 48, width - right, 31},
                           .20f, .20f, .20f) ||
                !label({right + 16, 55, 160, 22}, "INSPECTOR",
                       .84f, .84f, .84f) ||
                !label({right + 16, 101, width - right - 32, 24},
                       "No selection", .55f, .55f, .55f) ||
                !rectangle({left, bottom, width - left, 153},
                           .13f, .13f, .13f) ||
                !rectangle({left, bottom, width - left, 31},
                           .20f, .20f, .20f) ||
                !label({left + 16, bottom + 7, 170, 22}, "CONSOLE",
                       .84f, .84f, .84f) ||
                !label({left + 16, bottom + 51, width - left - 32, 24},
                       "No messages", .55f, .55f, .55f) ||
                !rectangle({left - 1, 48, 1, height - 73}, .08f, .08f, .08f) ||
                !rectangle({right - 1, 48, 1, bottom - 48}, .08f, .08f, .08f) ||
                !rectangle({left, bottom - 1, width - left, 1},
                           .08f, .08f, .08f) ||
                !rectangle({0, height - 25, width, 25}, .13f, .13f, .13f) ||
                !rectangle({0, height - 25, width, 1}, .08f, .08f, .08f) ||
                !label({16, height - 22, 200, 20}, "PREVIEW MODE",
                       .63f, .63f, .63f) ||
                !label({width - 236, height - 22, 220, 20},
                       "Build service not connected",
                       .69f, .61f, .44f)) return false;
        }
        for (std::uint32_t i = 0; i < _layoutInfo.WindowCount; ++i) {
            const auto* node = findNode(_windowNodes[i]);
            if (!node || !node->Visible) continue;
            const auto& window = _windows[i];
            if (chrome && window.Id == ProjectEditorScript::WindowId) {
                const float x = node->Absolute.X;
                const float y = node->Absolute.Y;
                if (!rectangle(node->Clip, .15f, .15f, .15f) ||
                    !rectangle({x, y, node->Absolute.Width, 31},
                               .20f, .20f, .20f) ||
                    !label({x + 16, y + 7, node->Absolute.Width - 32, 22},
                           {window.Title, window.TitleSize},
                           .84f, .84f, .84f) ||
                    !rectangle({x + 16, y + 181, 248, 1},
                               .25f, .25f, .25f) ||
                    !label({x + 16, y + 189, 120, 22}, "FILES",
                           .63f, .63f, .63f)) return false;
            } else if (!rectangle(node->Clip, .22f, .22f, .22f) ||
                       !rectangle({node->Absolute.X, node->Absolute.Y,
                                   node->Absolute.Width, HeaderHeight},
                                  .235f, .235f, .235f) ||
                       !label({node->Absolute.X + Margin,
                               node->Absolute.Y + 6.f,
                               node->Absolute.Width - 2 * Margin, 22.f},
                              {window.Title, window.TitleSize},
                              .84f, .84f, .84f)) return false;
        }
        for (std::uint32_t i = 0; i < _layoutInfo.WidgetCount; ++i) {
            const auto* node = findNode(_nodes[i].Node);
            if (!node || !node->Visible || node->Clip.Width <= 0 ||
                node->Clip.Height <= 0) continue;
            const auto& widget = _widgets[i];
            const bool project = chrome &&
                widget.WindowId == ProjectEditorScript::WindowId;
            const bool file = project && widget.Id >=
                ProjectEditorScript::FirstDirectoryButtonId && widget.Id <
                ProjectEditorScript::FirstDirectoryButtonId + 8;
            const bool build = project &&
                widget.Id == ProjectEditorScript::BuildButtonId;
            if (file) {
                const auto alternate = (widget.Id -
                    ProjectEditorScript::FirstDirectoryButtonId) % 2 != 0;
                if (alternate && !rectangle(node->Clip,
                    .165f, .165f, .165f)) return false;
                if (!rectangle({node->Clip.X + 4, node->Clip.Y + 10, 7, 7},
                    widget.Kind == editor::Button ? .82f : .50f,
                    widget.Kind == editor::Button ? .43f : .52f,
                    widget.Kind == editor::Button ? .37f : .58f)) return false;
            } else if (widget.Kind == editor::Button) {
                if (!rectangle(node->Clip,
                    !widget.Enabled ? .20f : build ? .73f : .25f,
                    !widget.Enabled ? .20f : build ? .28f : .25f,
                    !widget.Enabled ? .20f : build ? .28f : .25f)) return false;
            }
            const float inset = file ? 19.f : project ? 6.f : 6.f;
            const float textRed = !widget.Enabled ? .43f :
                project && widget.Id == 5 ? .69f :
                project && (widget.Id == 2 || widget.Id == 8 ||
                            widget.Id == 12) ? .62f : .84f;
            const float textGreen = !widget.Enabled ? .43f :
                project && widget.Id == 5 ? .61f : textRed;
            const float textBlue = !widget.Enabled ? .43f :
                project && widget.Id == 5 ? .44f : textRed;
            if (!add(render::OverlayKind::Text,
                     {node->Clip.X + inset, node->Clip.Y + 5.f,
                      std::max(0.f, node->Clip.Width - inset - 6.f),
                      std::max(0.f, node->Clip.Height - 5.f)},
                     textRed, textGreen, textBlue, 1.f,
                     widget.Content, widget.ContentSize)) return false;
        }
        const render::OverlayView overlay{sizeof(render::OverlayView),
            items.empty() ? nullptr : items.data(),
            static_cast<std::uint32_t>(items.size())};
        return renderApi.PublishOverlay(renderInstance, viewIdentity,
                                        &overlay) == render::Status::Ok;
    } catch (...) { return false; }
}

}  // namespace tye::workbench
