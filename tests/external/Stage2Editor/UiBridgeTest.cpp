#include <Editor/base/EditorWorld.hpp>
#include <Ui/base/UiWorld.hpp>
#include <WindowSDL3/base/PointerEventJournal.hpp>
#include <stage2_workbench/EditorUiBridge.hpp>

#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

namespace editor = tye::editor;
namespace ui = tye::ui;
namespace window = tye::window;
namespace workbench = tye::workbench;
namespace render = tye::render;

struct OverlayCapture final {
    std::vector<std::string> Labels;
    std::uint32_t Rectangles = 0;
    std::uint64_t ViewIdentity = 0;
};

void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

const editor::EditorSnapshotControlApi SnapshotApi{
    [](void* instance, editor::SnapshotInfo* info) noexcept {
        return static_cast<editor::World*>(instance)->Describe(info);
    },
    [](void* instance, editor::WindowSnapshot* windows,
       std::uint32_t windowCapacity, editor::WidgetSnapshot* widgets,
       std::uint32_t widgetCapacity, editor::SnapshotInfo* info) noexcept {
        return static_cast<editor::World*>(instance)->Read(
            windows, windowCapacity, widgets, widgetCapacity, info);
    },
};

const editor::EditorInputControlApi InputApi{
    [](void* instance, editor::FrameStamp stamp, std::uint64_t windowId,
       std::uint64_t widgetId) noexcept {
        return static_cast<editor::World*>(instance)->SubmitButton(
            stamp, windowId, widgetId);
    },
};

const ui::UiControlApi UiApi{
    [](void* instance, ui::NodeHandle parent, const ui::NodeDesc* desc,
       ui::NodeHandle* output) noexcept {
        return static_cast<ui::World*>(instance)->Create(parent, desc, output);
    },
    [](void* instance, ui::NodeHandle node, const ui::NodeDesc* desc) noexcept {
        return static_cast<ui::World*>(instance)->Update(node, desc);
    },
    [](void* instance, ui::NodeHandle node) noexcept {
        return static_cast<ui::World*>(instance)->Destroy(node);
    },
    [](void* instance, float x, float y, ui::NodeHandle* output) noexcept {
        return static_cast<ui::World*>(instance)->Hit(x, y, output);
    },
    [](void* instance, ui::NodeHandle node) noexcept {
        return static_cast<ui::World*>(instance)->Focus(node);
    },
    [](void* instance, float x, float y, ui::PointerResult* output) noexcept {
        return static_cast<ui::World*>(instance)->PointerDown(x, y, output);
    },
    [](void* instance, ui::SnapshotInfo* info) noexcept {
        return static_cast<ui::World*>(instance)->Describe(info);
    },
    [](void* instance, ui::NodeSnapshot* output, std::uint32_t capacity,
       ui::SnapshotInfo* info) noexcept {
        return static_cast<ui::World*>(instance)->Read(output, capacity, info);
    },
};

const window::WindowPointerApi PointerApi{
    [](void* instance, std::uint64_t after, window::PointerEvent* events,
       std::uint32_t capacity, window::PointerBatchInfo* info) noexcept {
        return static_cast<window::PointerEventJournal*>(instance)->Read(
            after, events, capacity, info, 640, 480);
    },
};

void Run() {
    editor::World editorWorld({7, 3}, {{5, 2}, 11});
    ui::World uiWorld({7, 3}, {{6, 1}, 9});
    window::PointerEventJournal journal;
    journal.ResetRoute();
    workbench::EditorUiBridge bridge(SnapshotApi, &editorWorld, InputApi,
                                      &editorWorld, UiApi, &uiWorld,
                                      PointerApi, &journal);

    const editor::WindowInput panel{1, {"Project", 7}, {20, 20, 320, 180}};
    const editor::WidgetInput widgets[]{
        {1, 1, editor::Text, {"Project A", 9}},
        {1, 2, editor::Button, {"Build", 5}},
    };
    const editor::FrameInput frame{&panel, 1, widgets, 2};
    Check(editorWorld.Submit(&frame) == editor::Ok, "could not publish panel");
    ui::World foreignUi({8, 1}, {{6, 1}, 9});
    workbench::EditorUiBridge foreign(SnapshotApi, &editorWorld, InputApi,
                                       &editorWorld, UiApi, &foreignUi,
                                       PointerApi, &journal);
    ui::SnapshotInfo foreignInfo{};
    Check(foreign.Step().Status == workbench::EditorUiStepStatus::UiFailed &&
              foreignUi.Describe(&foreignInfo) == ui::Ok &&
              foreignInfo.Count == 0,
          "cross-World Editor/Ui binding retained foreign geometry");
    Check(bridge.Step().Status == workbench::EditorUiStepStatus::Ok,
          "could not build Ui geometry");
    OverlayCapture overlayCapture;
    render::RenderControlApi renderApi{};
    renderApi.PublishOverlay = [](void* context, std::uint64_t viewIdentity,
        const render::OverlayView* overlay) noexcept {
        if (!overlay || overlay->StructSize != sizeof(*overlay))
            return render::Status::Invalid;
        auto& capture = *static_cast<OverlayCapture*>(context);
        capture.ViewIdentity = viewIdentity;
        capture.Labels.clear();
        capture.Rectangles = 0;
        for (std::uint32_t i = 0; i < overlay->Count; ++i) {
            const auto& item = overlay->Items[i];
            if (item.Kind == render::OverlayKind::Rectangle)
                ++capture.Rectangles;
            else if (item.Text)
                capture.Labels.emplace_back(item.Text, item.TextBytes);
        }
        return render::Status::Ok;
    };
    Check(bridge.PublishOverlay(renderApi, &overlayCapture, 2) &&
              overlayCapture.ViewIdentity == 2 &&
              overlayCapture.Rectangles == 3 &&
              overlayCapture.Labels == std::vector<std::string>{
                  "Project", "Project A", "Build"},
          "workspace did not send Editor and Ui data to Render");
    ui::NodeSnapshot nodes[4]{};
    ui::SnapshotInfo geometry{};
    Check(uiWorld.Read(nodes, 4, &geometry) == ui::Ok &&
              geometry.Count == 4 && nodes[3].Focusable &&
              nodes[3].Absolute.X == 28 && nodes[3].Absolute.Y == 80,
          "Editor panel did not map to Ui nodes");
    const auto stableButton = nodes[3].Handle;

    journal.Push(window::PointerEventKind::Down, 1, 40, 90);
    const auto clicked = bridge.Step();
    editor::ButtonEvent event{};
    Check(clicked.Status == workbench::EditorUiStepStatus::Ok &&
              clicked.ButtonsDispatched == 1 &&
              editorWorld.PopEvent(&event) == editor::Ok &&
              event.WindowId == 1 && event.WidgetId == 2,
          "primary SDL click did not return to workspace Editor event queue");

    // Text changes can revise the Editor frame without rebuilding Ui geometry.
    const editor::WidgetInput changed[]{
        {1, 1, editor::Text, {"Building", 8}},
        {1, 2, editor::Button, {"Build", 5}},
    };
    const editor::FrameInput revised{&panel, 1, changed, 2};
    Check(editorWorld.Submit(&revised) == editor::Ok &&
              bridge.Step().Status == workbench::EditorUiStepStatus::Ok &&
              bridge.PublishOverlay(renderApi, &overlayCapture, 2) &&
              overlayCapture.Labels[1] == "Building" &&
              uiWorld.Read(nodes, 4, &geometry) == ui::Ok &&
              nodes[3].Handle == stableButton,
          "content-only Editor revision recreated the Ui layout");
    journal.Push(window::PointerEventKind::Down, 1, 40, 90);
    Check(bridge.Step().ButtonsDispatched == 1 &&
              editorWorld.PopEvent(&event) == editor::Ok &&
              event.Stamp.Revision == 2,
          "click used a stale Editor frame stamp");

    journal.Push(window::PointerEventKind::Down, 1, 40, 60);
    journal.Push(window::PointerEventKind::Down, 2, 40, 90);
    journal.Push(window::PointerEventKind::Down, 1, 600, 400);
    Check(bridge.Step().ButtonsDispatched == 0 &&
              editorWorld.PopEvent(&event) == editor::Missing,
          "text, secondary button, or outside click dispatched a button");

    const editor::WindowInput moved{1, {"Project", 7}, {300, 30, 320, 180}};
    const editor::FrameInput movedFrame{&moved, 1, changed, 2};
    Check(editorWorld.Submit(&movedFrame) == editor::Ok &&
              bridge.Step().Status == workbench::EditorUiStepStatus::Ok &&
              uiWorld.Read(nodes, 4, &geometry) == ui::Ok &&
              nodes[3].Handle != stableButton &&
              nodes[3].Absolute.X == 308 && nodes[3].Absolute.Y == 90,
          "window movement did not rebuild Ui geometry");
    journal.Push(window::PointerEventKind::Down, 1, 40, 90);
    journal.Push(window::PointerEventKind::Down, 1, 320, 100);
    Check(bridge.Step().ButtonsDispatched == 1 &&
              editorWorld.PopEvent(&event) == editor::Ok &&
              event.Stamp.Revision == 3 &&
              editorWorld.PopEvent(&event) == editor::Missing,
          "moved window accepted old hit coordinates or lost its new hit");

    const editor::WidgetInput disabled[]{
        {1, 1, editor::Text, {"Building", 8}},
        {1, 2, editor::Button, {"Build", 5}, false},
    };
    const editor::FrameInput disabledFrame{&moved, 1, disabled, 2};
    Check(editorWorld.Submit(&disabledFrame) == editor::Ok &&
              bridge.Step().Status == workbench::EditorUiStepStatus::Ok,
          "disabled frame did not update Ui geometry");
    journal.Push(window::PointerEventKind::Down, 1, 320, 100);
    Check(bridge.Step().ButtonsDispatched == 0 &&
              editorWorld.PopEvent(&event) == editor::Missing,
          "disabled build button dispatched an event");
    Check(editorWorld.Submit(&movedFrame) == editor::Ok &&
              bridge.Step().Status == workbench::EditorUiStepStatus::Ok,
          "re-enabled frame did not update Ui geometry");

    for (std::uint32_t i = 0; i <= window::MaxPointerEvents; ++i)
        journal.Push(window::PointerEventKind::Move, 0, 0, 0);
    Check(bridge.Step().Status == workbench::EditorUiStepStatus::InputOverrun &&
              editorWorld.PopEvent(&event) == editor::Missing,
          "evicted input was silently replayed or treated as success");
    journal.Push(window::PointerEventKind::Down, 1, 320, 100);
    Check(bridge.Step().ButtonsDispatched == 1 &&
              editorWorld.PopEvent(&event) == editor::Ok,
          "bridge did not resume from the explicit overrun boundary");
}

void RunWorkbenchChrome() {
    editor::World editorWorld({9, 1}, {{5, 2}, 11});
    ui::World uiWorld({9, 1}, {{6, 1}, 9});
    window::PointerEventJournal journal;
    journal.ResetRoute();
    const window::WindowPointerApi pointerApi{
        [](void* instance, std::uint64_t after,
           window::PointerEvent* events, std::uint32_t capacity,
           window::PointerBatchInfo* info) noexcept {
            return static_cast<window::PointerEventJournal*>(instance)->Read(
                after, events, capacity, info, 1280, 720);
        },
    };
    workbench::EditorUiBridge bridge(SnapshotApi, &editorWorld, InputApi,
                                      &editorWorld, UiApi, &uiWorld,
                                      pointerApi, &journal, true);
    const editor::WindowInput panel{1, {"PROJECT", 7}, {0, 48, 280, 600}};
    const editor::WidgetInput widgets[]{
        {1, 1, editor::Text, {"Demo", 4}},
        {1, 2, editor::Text, {"Ready", 5}},
        {1, 3, editor::Button, {"Build", 5}},
    };
    const editor::FrameInput frame{&panel, 1, widgets, 3};
    Check(editorWorld.Submit(&frame) == editor::Ok &&
              bridge.Step().Status == workbench::EditorUiStepStatus::Ok,
          "workbench chrome could not build its Ui geometry");
    OverlayCapture capture;
    render::RenderControlApi renderApi{};
    renderApi.PublishOverlay = [](void* context, std::uint64_t viewIdentity,
        const render::OverlayView* overlay) noexcept {
        auto& output = *static_cast<OverlayCapture*>(context);
        output.ViewIdentity = viewIdentity;
        for (std::uint32_t i = 0; i < overlay->Count; ++i) {
            const auto& item = overlay->Items[i];
            if (item.Kind == render::OverlayKind::Rectangle)
                ++output.Rectangles;
            else if (item.Text)
                output.Labels.emplace_back(item.Text, item.TextBytes);
        }
        return render::Status::Ok;
    };
    Check(bridge.PublishOverlay(renderApi, &capture, 2) &&
              capture.ViewIdentity == 2 &&
              capture.Rectangles >= 17 &&
              std::find(capture.Labels.begin(), capture.Labels.end(),
                        "WORLD") != capture.Labels.end() &&
              std::find(capture.Labels.begin(), capture.Labels.end(),
                        "INSPECTOR") != capture.Labels.end() &&
              std::find(capture.Labels.begin(), capture.Labels.end(),
                        "CONSOLE") != capture.Labels.end() &&
              std::find(capture.Labels.begin(), capture.Labels.end(),
                        "PREVIEW MODE") != capture.Labels.end(),
          "workbench chrome did not publish its panel structure");
    journal.Push(window::PointerEventKind::Down, 1, 50, 170);
    editor::ButtonEvent event{};
    Check(bridge.Step().ButtonsDispatched == 1 &&
              editorWorld.PopEvent(&event) == editor::Ok &&
              event.WindowId == 1 && event.WidgetId == 3,
          "workbench chrome blocked the project Build action");
}

}  // namespace

int main() { Run(); RunWorkbenchChrome(); }
