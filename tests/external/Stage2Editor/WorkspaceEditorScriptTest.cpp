#include <Editor/include/Interface/tye/editor/EditorControlApi.hpp>
#include <Editor/include/Support/tye/editor/EditorWindow.hpp>
#include <Editor/include/Support/tye/editor/EditorPanel.hpp>
#include <Editor/base/EditorWorld.hpp>
#include <Editor/include/Support/tye/editor/LiveViewportState.hpp>

#include <array>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace {

namespace editor = tye::editor;

constexpr std::uint64_t ProjectWindow = 1;
constexpr std::uint64_t ProjectName = 1;
constexpr std::uint64_t BuildStatus = 2;
constexpr std::uint64_t BuildButton = 3;

void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

editor::TextInput Text(std::string_view value) {
    return {value.data(), static_cast<std::uint32_t>(value.size())};
}

class WorkspaceEditorScript final {
public:
    WorkspaceEditorScript(const editor::EditorAuthorControlApi& editorApi,
                          void* editorInstance, std::function<void()> startBuild)
        : _editor(editorApi), _instance(editorInstance),
          _startBuild(std::move(startBuild)) {}

    void Update() {
        editor::ButtonEvent event{};
        std::uint32_t result = editor::Missing;
        while ((result = _editor.PopEvent(_instance, &event)) == editor::Ok) {
            if (event.WindowId == ProjectWindow &&
                event.WidgetId == BuildButton && !_buildRequested) {
                _buildRequested = true;
                _startBuild();
            }
        }
        Check(result == editor::Missing, "workspace could not read editor events");

        const std::string status = _buildRequested ? "Build requested" : "Ready";
        const editor::WindowInput window{
            ProjectWindow, Text("Project"), {24, 24, 320, 180}};
        const editor::WidgetInput widgets[]{
            {ProjectWindow, ProjectName, editor::Text, Text("Sample Project")},
            {ProjectWindow, BuildStatus, editor::Text, Text(status)},
            {ProjectWindow, BuildButton, editor::Button, Text("Build")},
        };
        const editor::FrameInput frame{&window, 1, widgets, 3};
        Check(_editor.SubmitFrame(_instance, &frame) == editor::Ok,
              "workspace could not submit the project panel");
    }

private:
    const editor::EditorAuthorControlApi& _editor;
    void* _instance = nullptr;
    std::function<void()> _startBuild;
    bool _buildRequested = false;
};

const editor::EditorAuthorControlApi AuthorApi{
    [](void* instance, const editor::FrameInput* frame) noexcept {
        return static_cast<editor::World*>(instance)->Submit(frame);
    },
    [](void* instance, editor::ButtonEvent* event) noexcept {
        return static_cast<editor::World*>(instance)->PopEvent(event);
    },
};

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
    [](void* instance, editor::FrameStamp stamp, std::uint64_t windowId,
       std::uint64_t widgetId) noexcept {
        return static_cast<editor::World*>(instance)->SubmitTreeToggle(
            stamp, windowId, widgetId);
    },
    [](void* instance, editor::FrameStamp stamp, std::uint64_t windowId,
       std::uint64_t widgetId, editor::Vec3Value value) noexcept {
        return static_cast<editor::World*>(instance)->SubmitVec3(
            stamp, windowId, widgetId, value);
    },
    [](void* instance, editor::FrameStamp stamp, std::uint64_t windowId,
       editor::ButtonEvent::Action action) noexcept {
        return static_cast<editor::World*>(instance)->SubmitWindowAction(
            stamp, windowId, action);
    },
};

void Run() {
    editor::World domain({7, 3}, {{5, 2}, 11});
    std::uint32_t buildCalls = 0;
    WorkspaceEditorScript script(AuthorApi, &domain, [&] { ++buildCalls; });

    script.Update();
    editor::WindowSnapshot window{};
    editor::WidgetSnapshot widgets[3]{};
    editor::SnapshotInfo snapshot{};
    Check(SnapshotApi.ReadSnapshot(&domain, &window, 1, widgets, 3, &snapshot) ==
              editor::Ok &&
              snapshot.WindowCount == 1 && snapshot.WidgetCount == 3 &&
              std::strcmp(window.Title, "Project") == 0 &&
              std::strcmp(widgets[0].Content, "Sample Project") == 0 &&
              std::strcmp(widgets[1].Content, "Ready") == 0 &&
              widgets[2].Kind == editor::Button &&
              std::strcmp(widgets[2].Content, "Build") == 0 &&
              buildCalls == 0,
          "workspace did not author the project panel");

    Check(InputApi.SubmitButton(&domain, snapshot.Stamp, ProjectWindow,
                          ProjectName) == editor::Invalid &&
              InputApi.SubmitButton(&domain, snapshot.Stamp, ProjectWindow,
                               BuildButton) == editor::Ok &&
              InputApi.SubmitButton(&domain, snapshot.Stamp, ProjectWindow,
                               BuildButton) == editor::Ok &&
              buildCalls == 0,
          "only the current button should enqueue build intents");
    script.Update();
    Check(buildCalls == 1 &&
              InputApi.SubmitButton(&domain, snapshot.Stamp, ProjectWindow,
                               BuildButton) == editor::Invalid &&
              SnapshotApi.ReadSnapshot(&domain, &window, 1, widgets, 3, &snapshot) ==
                  editor::Ok &&
              std::strcmp(widgets[1].Content, "Build requested") == 0,
          "the workspace did not consume the click and update its status");
    script.Update();
    Check(buildCalls == 1,
          "a frame update repeated the injected build callback");
}

void CheckPanelComponents() {
    editor::World world({41, 1}, {{5, 2}, 11});
    editor::EditorWindowRegistry registry;
    std::vector<editor::ButtonEvent> events;
    editor::Vec3Value position{1,2,3};
    std::string speed = "1.5";
    bool duplicate = false;
    Check(registry.RegisterPanel({41, "Components"}, {
        .Build = [&](editor::EditorWindowFrame& frame) {
            editor::EditorPanel ui(frame, {71, 83});
            std::string title = "Transient title";
            ui.Heading(1, title, "Entity");
            title.assign("overwritten");
            ui.Section(2, "Transform", "Local", editor::WidgetIcon::Move);
            const editor::EditorTreeItem nodes[]{
                {.Id=3, .Label="Node", .Depth=1, .Selected=true, .HasChildren=true,
                 .Target={71,83}, .SceneFlags=editor::SceneControls,
                 .DragKind=editor::DragEntity, .DropKinds=editor::DragScript, .Drag={71,83}}};
            ui.Tree(nodes);
            ui.Vector3Field(4, "Position", position);
            const editor::EditorProperty properties[]{
                {5, "Speed", editor::PropertyValueType::Float, speed},
                {6, "Invalid", editor::PropertyValueType::Float, "not a number"},
                {7, "Unknown", editor::PropertyValueType::Unknown, {}}};
            ui.Properties(properties);
            ui.Property(8, "Tint", "1, 0, 0", {.Enabled=false,
                .Visual=editor::WidgetVisual::LinearRgbBar, .Help="Linear color"});
            ui.Tab(9, "Components", true, 1);
            ui.Button(10, "Unavailable", false);
            ui.Toggle(11, "Enabled", true);
            ui.Footer(12, "Ready");
            if (duplicate) ui.Label(1, "Invalid replacement");
        },
        .OnEvent = [&](const editor::ButtonEvent& event) {
            events.push_back(event);
            if (event.WidgetId == 4) position = event.Numeric;
            if (event.WidgetId == 5) speed.assign(event.Text, event.TextSize);
        }
    }) == editor::Ok &&
        registry.RegisterViewport({42,"World",{},"Window/World",true},
            editor::EditorViewport::World) == editor::Ok &&
        registry.RegisterViewport({43,"Game",{},"Window/Game",true},
            editor::EditorViewport::Game) == editor::Ok &&
        registry.RegisterViewport({44,"Duplicate"}, editor::EditorViewport::World) == editor::Invalid &&
        registry.RegisterViewport({44,"Unsupported"}, static_cast<editor::EditorViewport>(99)) == editor::Invalid &&
        registry.Update(AuthorApi, &world) == editor::Ok,
        "component-based windows could not register and publish");
    std::array<editor::WindowSnapshot, 3> windows{};
    std::array<editor::WidgetSnapshot, 12> widgets{};
    editor::SnapshotInfo info{};
    const auto read = [&] {
        Check(world.Read(windows.data(), windows.size(), widgets.data(), widgets.size(), &info) == editor::Ok,
            "component-based frame could not be read");
    };
    read();
    Check(info.WidgetCount == 12 && std::string_view(widgets[0].Content) == "Transient title" &&
        widgets[2].Identity == 3 && widgets[2].Selected && widgets[2].DragHigh == 83 &&
        widgets[2].DropKinds == editor::DragScript && widgets[3].TargetLow == 71 &&
        widgets[4].Kind == editor::FloatField && widgets[4].TargetHigh == 83 &&
        widgets[5].Kind == editor::Property && !widgets[5].Enabled && !widgets[5].TargetLow &&
        widgets[6].Kind == editor::Property && widgets[6].Value[0] &&
        widgets[7].Visual == editor::WidgetVisual::LinearRgbBar &&
        std::string_view(widgets[7].Help) == "Linear color" &&
        windows[1].ViewIdentity == 2 && windows[2].ViewIdentity == 1,
        "components lost copied text, field policy, target, tree or viewport identity");
    const auto stamp = info.Stamp;
    Check(world.SubmitVec3(stamp, 41, 4, {4,5,6}) == editor::Ok &&
        world.SubmitText(stamp, 41, 5, Text("2.5")) == editor::Ok &&
        world.SubmitText(stamp, 41, 6, Text("2.5")) == editor::Invalid &&
        world.SubmitButton(stamp, 41, 10) == editor::Invalid &&
        world.SubmitTreeToggle(stamp, 41, 3) == editor::Ok &&
        registry.Update(AuthorApi, &world) == editor::Ok && events.size() == 3 &&
        events[0].TargetLow == 71 && events[0].TargetHigh == 83 &&
        events[1].TargetHigh == 83 && events[2].WidgetId == 3 &&
        world.SubmitVec3(stamp, 41, 4, {}) == editor::Invalid,
        "components bypassed owner edit routing, read-only policy or stale-frame rejection");
    read();
    const auto published = info.Stamp;
    duplicate = true;
    Check(registry.Update(AuthorApi, &world) == editor::Invalid,
        "invalid component frame replaced a valid publication");
    read();
    Check(info.Stamp == published && info.WidgetCount == 12,
        "failed component frame changed the published state");
    duplicate = false;
    Check(world.SubmitWindowAction(info.Stamp, 42, editor::ButtonEvent::Action::CloseWindow) == editor::Ok &&
        registry.Update(AuthorApi, &world) == editor::Ok, "registered viewport did not close");
    read();
    Check(!windows[1].Open &&
        world.SubmitWindowAction(info.Stamp, 42, editor::ButtonEvent::Action::ReopenWindow) == editor::Ok &&
        registry.Update(AuthorApi, &world) == editor::Ok, "registered viewport did not reopen");
    read();
    Check(windows[1].Open && windows[1].ViewIdentity == 2,
        "registered viewport lost its presentation after reopening");
}

void CheckProjectFormWidgets() {
    editor::World domain({9, 3}, {{7, 2}, 4});
    const editor::WindowInput window{17, Text("Projects")};
    editor::WidgetInput widgets[]{
        {17, 1, editor::TextField, Text("Project name"), true,
            Text("Draft")},
        {17, 2, editor::Checkbox, Text("ECS"), true,
            {}, 0, 0, true},
        {17, 3, editor::Preview, Text("Example"), true,
            Text("/tmp/preview.png"), 0, 0, true},
    };
    widgets[0].TargetLow = 0x0000000300000004ull;
    widgets[0].TargetHigh = 0x0000000100000002ull;
    const editor::FrameInput frame{&window, 1, widgets, 3};
    Check(domain.Submit(&frame) == editor::Ok,
        "project form widgets were rejected");
    editor::SnapshotInfo snapshot{};
    editor::WindowSnapshot outputWindow{};
    editor::WidgetSnapshot outputWidgets[3]{};
    Check(domain.Read(&outputWindow, 1, outputWidgets, 3, &snapshot) ==
              editor::Ok && outputWidgets[1].Selected &&
              outputWidgets[2].Selected &&
              std::strcmp(outputWidgets[2].Value, "/tmp/preview.png") == 0,
        "project form widget state was lost");
    Check(domain.SubmitText(snapshot.Stamp, 17, 2, Text("wrong")) ==
              editor::Invalid &&
          domain.SubmitText(snapshot.Stamp, 17, 1, Text("New Project")) ==
              editor::Ok &&
          domain.SubmitButton(snapshot.Stamp, 17, 2) == editor::Ok &&
          domain.SubmitButton(snapshot.Stamp, 17, 3) == editor::Ok,
        "project form event admission was incorrect");
    editor::ButtonEvent event{};
    Check(domain.PopEvent(&event) == editor::Ok &&
              event.Kind == editor::ButtonEvent::Action::EditText &&
              event.TextSize == 11 &&
              std::strcmp(event.Text, "New Project") == 0 &&
              event.TargetLow == 0x0000000300000004ull &&
              event.TargetHigh == 0x0000000100000002ull,
        "project name edit was not copied into its event");
    Check(domain.PopEvent(&event) == editor::Ok && event.WidgetId == 2 &&
              domain.PopEvent(&event) == editor::Ok && event.WidgetId == 3 &&
              domain.PopEvent(&event) == editor::Missing,
        "project checkbox or preview selection was not delivered");
}

struct LifecycleCalls final {
    int Opens = 0;
    int Closes = 0;
    int Focuses = 0;
    editor::FrameStamp LastBefore{};
    editor::FrameStamp LastAfter{};
};

class RegisteredHierarchy final : public editor::EditorWindow {
public:
    static constexpr editor::EditorWindowMetadata TyeEditorWindow{
        7, "Hierarchy", {0, 0, 250, 400}, "Window/Hierarchy", true,
        editor::WindowDockHint::Left};

    RegisteredHierarchy(int& activations, LifecycleCalls& lifecycle)
        : _activations(activations), _lifecycle(lifecycle) {}

    void OnOpen() override { ++_lifecycle.Opens; }
    void OnClose() override { ++_lifecycle.Closes; }
    void OnFocus() override { ++_lifecycle.Focuses; }

    void OnEvent(const editor::ButtonEvent& event) override {
        if (event.WidgetId == 1 &&
            event.Kind == editor::ButtonEvent::Action::Activate)
            ++_activations;
        if (event.WidgetId == 0) {
            _lifecycle.LastBefore = event.Stamp;
            _lifecycle.LastAfter = event.ResultStamp;
        }
    }

    void Build(editor::EditorWindowFrame& frame) override {
        const std::string label = "Activated " + std::to_string(_activations);
        frame.Add({.Id = 1, .Kind = editor::Button, .Content = label});
    }

private:
    int& _activations;
    LifecycleCalls& _lifecycle;
};

class RegisteredInspector final : public editor::EditorWindow {
public:
    static constexpr editor::EditorWindowMetadata TyeEditorWindow{
        8, "Inspector", {250, 0, 350, 400}, {}, false,
        editor::WindowDockHint::Right};

    void Build(editor::EditorWindowFrame& frame) override {
        for (std::uint64_t i = 1; i <= 120; ++i) {
            const std::string label = "Property " + std::to_string(i);
            const std::string value = "Value " + std::to_string(i);
            frame.Add({.Id = i, .Kind = editor::Property,
                       .Content = label, .Value = value});
        }
    }
};

class DeclarativeWindow final {
public:
    static constexpr editor::EditorWindowMetadata TyeEditorWindow{
        23, "Declarative", {}, "Window/Declarative", true,
        editor::WindowDockHint::Left};

    void OnGUI(editor::EditorUi& ui) {
        if (ShowButton)
            ui.Button("action.run", "Run", [this] {
                ++Runs;
                ShowButton = false;
            });
        ui.TextField("field.name", "Name", Name,
            [this](std::string_view value) { Name = value; });
    }

    int& Runs;
    std::string& Name;
    bool& ShowButton;

    DeclarativeWindow(int& runs, std::string& name, bool& showButton)
        : Runs(runs), Name(name), ShowButton(showButton) {}
};

void CheckDeclarativeWindow() {
    editor::World world({23, 1}, {{5, 2}, 11});
    editor::EditorWindowRegistry registry;
    int runs = 0;
    std::string name = "Before";
    bool showButton = true;
    DeclarativeWindow document(runs, name, showButton);
    Check(registry.RegisterPanel(DeclarativeWindow::TyeEditorWindow, {
              .OnGUI=[&](editor::EditorUi& ui) { document.OnGUI(ui); }}) == editor::Ok &&
              registry.Update(AuthorApi, &world) == editor::Ok,
          "declarative window did not publish");
    std::array<editor::WindowSnapshot, 1> windows{};
    std::array<editor::WidgetSnapshot, 2> widgets{};
    editor::SnapshotInfo info{};
    const auto runId = editor::EditorUi::Id("action.run");
    const auto nameId = editor::EditorUi::Id("field.name");
    Check(world.Read(windows.data(), windows.size(), widgets.data(),
                     widgets.size(), &info) == editor::Ok &&
              info.WidgetCount == 2 && widgets[0].Id == runId &&
              widgets[1].Id == nameId,
          "declarative control identities changed across publication");
    const auto oldStamp = info.Stamp;
    constexpr std::string_view changed = "After";
    Check(world.SubmitText(oldStamp, 23, nameId, Text(changed)) == editor::Ok &&
              registry.Update(AuthorApi, &world) == editor::Ok &&
              name == changed &&
              world.SubmitButton(oldStamp, 23, runId) == editor::Invalid,
          "declarative text edit or stale frame validation failed");
    auto rejectedAuthor = AuthorApi;
    rejectedAuthor.SubmitFrame = [](void*, const editor::FrameInput*) noexcept {
        return static_cast<std::uint32_t>(editor::Invalid);
    };
    showButton = false;
    Check(registry.Publish(rejectedAuthor, &world, [] { return editor::Ok; }) ==
              editor::Invalid,
          "rejected declarative frame was accepted");
    showButton = true;
    Check(world.Read(windows.data(), windows.size(), widgets.data(),
                     widgets.size(), &info) == editor::Ok &&
              world.SubmitButton(info.Stamp, 23, runId) == editor::Ok,
          "published declarative action was not accepted");
    Check(registry.Update(AuthorApi, &world) == editor::Ok && runs == 1,
          "published declarative action was not delivered");
    Check(world.Read(windows.data(), windows.size(), widgets.data(),
                     widgets.size(), &info) == editor::Ok &&
              info.WidgetCount == 1 && widgets[0].Id == nameId,
          "retired declarative action remained in the next frame");
    Check(world.SubmitButton(info.Stamp, 23, runId) == editor::Missing,
          "retired declarative action still accepted input");
}

// A specialized presenter is ordinary project code, not a user tool window.
struct SpecializedPanel final {
    static constexpr editor::EditorWindowMetadata TyeEditorWindow{
        29, "Specialized", {100, 80, 420, 560}, "Window/Specialized", true,
        editor::WindowDockHint::Center, editor::WindowContentKind::Widgets, 0,
        editor::WindowPresentation::Dockable, false, 280, 220,
        editor::WindowLayout::Inspector};
    std::uint64_t Target = 101, Reveal = 0;
    unsigned Rows = 1;
    int ActionDelta = 1, Actions = 0, Opens = 0, Events = 0;
    bool Available = false, Locked = false;
    void Build(editor::EditorWindowFrame& frame) {
        for (unsigned i = 0; i < Rows; ++i)
            frame.Add({i + 1, editor::Text, std::to_string(Target)});
    }
    void OnGUI(editor::EditorUi& ui) {
        ui.Click("document.action", {.Kind = editor::Button, .Content = "Run"},
                 [this, delta = ActionDelta] { Actions += delta; });
    }
    void OnEvent(const editor::ButtonEvent&) { ++Events; }
};

static_assert(!std::derived_from<SpecializedPanel, editor::EditorWindow>);

void CheckSpecializedPanel() {
    editor::World world({29, 1}, {{5, 2}, 11});
    SpecializedPanel document;
    editor::EditorWindowRegistry registry;
    registry.SetRevealOwner({{5, 2}, 11});
    Check(registry.RegisterPanel(SpecializedPanel::TyeEditorWindow, {}) == editor::Invalid,
          "panel without a builder was accepted");
    Check(registry.RegisterPanel(SpecializedPanel::TyeEditorWindow, {
              .Build = [&](editor::EditorWindowFrame& frame) { document.Build(frame); },
              .OnGUI = [&](editor::EditorUi& ui) { document.OnGUI(ui); },
              .OnEvent = [&](const editor::ButtonEvent& event) { document.OnEvent(event); },
              .OnOpen = [&] { ++document.Opens; },
              .SupportsLock = []() noexcept { return true; },
              .CanToggleLock = [&]() noexcept { return document.Available || document.Locked; },
              .IsLocked = [&]() noexcept { return document.Locked; },
              .OnLockChanged = [&](bool value) { document.Locked = value; },
              .RevealSerial = [&]() noexcept { return document.Reveal; },
              .ContentIdentity = [&]() noexcept { return document.Target; },
              .BudgetMessage = true}) == editor::Ok &&
              registry.Update(AuthorApi, &world) == editor::Ok,
          "specialized panel could not use the regular registry without a base class");
    std::array<editor::WindowSnapshot, 1> windows{};
    std::array<editor::WidgetSnapshot, 2> widgets{};
    editor::SnapshotInfo info{};
    const auto read = [&] {
        Check(world.Read(windows.data(), windows.size(), widgets.data(),
                         widgets.size(), &info) == editor::Ok,
              "cannot read specialized panel publication");
    };
    read();
    Check(!windows[0].Open && windows[0].ContentIdentity == 101 &&
              windows[0].Layout == editor::WindowLayout::Inspector &&
              windows[0].Bounds.Width == 420 && windows[0].MinHeight == 220,
          "direct panel changed its metadata or initial visibility");
    document.Reveal = 1;
    Check(registry.Update(AuthorApi, &world) == editor::Ok,
          "direct panel reveal could not publish");
    read();
    Check(windows[0].Open && windows[0].RevealSerial == 1,
          "direct panel did not read the model's current reveal identity");

    auto rejectedAuthor = AuthorApi;
    rejectedAuthor.SubmitFrame = [](void*, const editor::FrameInput*) noexcept {
        return static_cast<std::uint32_t>(editor::Invalid);
    };
    const auto stamp = info.Stamp;
    document.ActionDelta = 10;
    Check(registry.Publish(rejectedAuthor, &world, [] { return editor::Ok; }) ==
              editor::Invalid,
          "failed direct panel publication was accepted");
    read();
    Check(info.Stamp == stamp &&
              world.SubmitButton(info.Stamp, 29, editor::EditorUi::Id("document.action")) == editor::Ok &&
              registry.Update(AuthorApi, &world) == editor::Ok &&
              document.Actions == 1 && document.Events == 1,
          "failed direct panel publication replaced live actions or lost event forwarding");

    read();
    Check(world.SubmitWindowAction(info.Stamp, 29, editor::ButtonEvent::Action::CloseWindow) == editor::Ok &&
              registry.Update(AuthorApi, &world) == editor::Ok,
          "direct panel close failed");
    read();
    Check(!windows[0].Open, "unchanged reveal serial reopened a closed direct panel");
    Check(world.SubmitWindowAction(info.Stamp, 29, editor::ButtonEvent::Action::ReopenWindow) == editor::Ok &&
              registry.Update(AuthorApi, &world) == editor::Ok && document.Opens == 1,
          "direct panel lifecycle callback was not dispatched");
    document.Target = 202;
    document.Reveal = 2;
    Check(registry.Update(AuthorApi, &world) == editor::Ok,
          "direct panel target change failed");
    read();
    Check(windows[0].Open && info.WindowCount == 1 && windows[0].Id == 29 &&
              windows[0].ContentIdentity == 202 && std::strcmp(widgets[0].Content, "202") == 0,
          "direct panel copied stale target state or created another window");
    Check(windows[0].Lockable && !windows[0].LockEnabled &&
              world.SubmitWindowAction(info.Stamp, 29, editor::ButtonEvent::Action::ToggleWindowLock) == editor::Invalid,
          "direct panel accepted a lock without an available target");
    document.Available = true;
    Check(registry.Update(AuthorApi, &world) == editor::Ok, "direct panel lock availability did not publish");
    read();
    Check(world.SubmitWindowAction(info.Stamp, 29, editor::ButtonEvent::Action::ToggleWindowLock) == editor::Ok &&
              registry.Update(AuthorApi, &world) == editor::Ok && document.Locked,
          "direct panel lock intent did not reach its owner");
    document.Available = false;
    Check(registry.Update(AuthorApi, &world) == editor::Ok, "locked panel lost its owner state");
    read();
    Check(windows[0].Locked && windows[0].LockEnabled &&
              world.SubmitWindowAction(info.Stamp, 29, editor::ButtonEvent::Action::ToggleWindowLock) == editor::Ok &&
              registry.Update(AuthorApi, &world) == editor::Ok && !document.Locked,
          "direct panel could not unlock after its target became unavailable");
    document.Rows = editor::MaxWidgets + 1;
    Check(registry.Update(AuthorApi, &world) == editor::Ok,
          "direct panel budget fallback bypassed the regular registry policy");
    read();
    Check(info.WidgetCount == 1 && widgets[0].Id == editor::EditorUi::Id("tye.editor.widget_budget") &&
              world.SubmitButton(info.Stamp, 29, editor::EditorUi::Id("document.action")) == editor::Missing,
          "direct panel overflow retained incomplete controls or actions");
}

void CheckPanelWithOnlyBuilder() {
    editor::World world({30, 1}, {{5, 2}, 11});
    unsigned count = 1;
    editor::EditorWindowRegistry registry;
    // No model type, tool base, target identity, reveal or lifecycle required.
    Check(registry.RegisterPanel({30, "Direct"}, {
              .Build = [&](editor::EditorWindowFrame& frame) {
                  for (unsigned i = 0; i < count; ++i)
                      frame.Add({i + 1, editor::Text, "Generated field"});
              }}) == editor::Ok && registry.Update(AuthorApi, &world) == editor::Ok,
          "plain panel builder required an unrelated content/tool protocol");
    std::array<editor::WindowSnapshot, 1> windows{};
    std::array<editor::WidgetSnapshot, 1> widgets{};
    editor::SnapshotInfo info{};
    Check(world.Read(windows.data(), 1, widgets.data(), 1, &info) == editor::Ok &&
              info.WidgetCount == 1 && windows[0].ContentIdentity == 0 &&
              windows[0].RevealSerial == 0 && !windows[0].Lockable,
          "plain panel invented optional target or lock state");
    const auto stamp = info.Stamp;
    count = editor::MaxWidgets + 1;
    Check(registry.Update(AuthorApi, &world) == editor::Full &&
              world.Describe(&info) == editor::Ok && info.Stamp == stamp,
          "plain panel implicitly enabled budget fallback or replaced a valid frame");
}

class LockableInspector final : public editor::EditorWindow {
public:
    static constexpr editor::EditorWindowMetadata TyeEditorWindow{
        21, "Lockable Inspector", {}, "Window/Lockable Inspector", true,
        editor::WindowDockHint::Right};

    bool SupportsLock() const noexcept override { return true; }
    bool CanToggleLock() const noexcept override { return TargetAvailable || Locked; }
    bool IsLocked() const noexcept override { return Locked; }
    void OnLockChanged(bool locked) override {
        Locked = locked;
        ++Toggles;
    }
    void Build(editor::EditorWindowFrame&) override {}

    bool TargetAvailable = false;
    bool Locked = false;
    std::uint32_t Toggles = 0;
};

class AvailableInspector final : public editor::EditorWindow {
public:
    static constexpr editor::EditorWindowMetadata TyeEditorWindow{
        22, "Available Inspector", {}, "Window/Available Inspector", true,
        editor::WindowDockHint::Right};
    explicit AvailableInspector(bool& available) : Available(available) {}
    bool SupportsLock() const noexcept override { return true; }
    bool CanToggleLock() const noexcept override { return Available || Locked; }
    bool IsLocked() const noexcept override { return Locked; }
    void OnLockChanged(bool locked) override { Locked = locked; ++Toggles; }
    void Build(editor::EditorWindowFrame&) override {}
    bool& Available;
    bool Locked = false;
    int Toggles = 0;
};

class RegisteredWorldViewport final : public editor::EditorWindow {
public:
    static constexpr editor::EditorWindowMetadata TyeEditorWindow{
        13, "World", {}, "Window/World", true,
        editor::WindowDockHint::Center,
        editor::WindowContentKind::Viewport, 2};
    void Build(editor::EditorWindowFrame&) override {}
};

class DuplicateWorldViewport final : public editor::EditorWindow {
public:
    static constexpr editor::EditorWindowMetadata TyeEditorWindow{
        14, "Other World", {}, "Window/Other", true,
        editor::WindowDockHint::Center,
        editor::WindowContentKind::Viewport, 2};
    void Build(editor::EditorWindowFrame&) override {}
};

class UnsupportedViewport final : public editor::EditorWindow {
public:
    static constexpr editor::EditorWindowMetadata TyeEditorWindow{
        15, "Other", {}, "Window/Other", true,
        editor::WindowDockHint::Center,
        editor::WindowContentKind::Viewport, 3};
    void Build(editor::EditorWindowFrame&) override {}
};

class ViewportWithWidget final : public editor::EditorWindow {
public:
    static constexpr editor::EditorWindowMetadata TyeEditorWindow{
        16, "Game", {}, "Window/Game", true,
        editor::WindowDockHint::Center,
        editor::WindowContentKind::Viewport, 1};
    void Build(editor::EditorWindowFrame& frame) override {
        frame.Add({.Id = 1, .Kind = editor::Text, .Content = "Not a viewport"});
    }
};

class DuplicateHierarchy final : public editor::EditorWindow {
public:
    static constexpr editor::EditorWindowMetadata TyeEditorWindow{
        7, "Duplicate", {}, {}, false};
    void Build(editor::EditorWindowFrame&) override {}
};

class ZeroWindow final : public editor::EditorWindow {
public:
    static constexpr editor::EditorWindowMetadata TyeEditorWindow{
        0, "Zero", {}, {}, false};
    void Build(editor::EditorWindowFrame&) override {}
};

class InvalidTitleWindow final : public editor::EditorWindow {
public:
    static constexpr editor::EditorWindowMetadata TyeEditorWindow{
        9, std::string_view{"A\0B", 3}, {}, {}, false};
    void Build(editor::EditorWindowFrame&) override {}
};

class InvalidMenuWindow final : public editor::EditorWindow {
public:
    static constexpr editor::EditorWindowMetadata TyeEditorWindow{
        10, "Invalid Menu", {}, {}, true};
    void Build(editor::EditorWindowFrame&) override {}
};

class InvalidDockWindow final : public editor::EditorWindow {
public:
    static constexpr editor::EditorWindowMetadata TyeEditorWindow{
        11, "Invalid Dock", {}, {}, false,
        static_cast<editor::WindowDockHint>(99)};
    void Build(editor::EditorWindowFrame&) override {}
};

class VariableWidgetWindow final : public editor::EditorWindow {
public:
    static constexpr editor::EditorWindowMetadata TyeEditorWindow{
        12, "Variable", {}, {}, false};
    VariableWidgetWindow(std::uint32_t& count, bool& duplicate, bool& zero)
        : _count(count), _duplicate(duplicate), _zero(zero) {}
    void Build(editor::EditorWindowFrame& frame) override {
        for (std::uint32_t i = 0; i < _count; ++i)
            frame.Add({.Id = _zero ? 0ull : _duplicate && i == 1 ? 1ull :
                           static_cast<std::uint64_t>(i + 1),
                       .Kind = editor::Text, .Content = "row"});
    }
private:
    std::uint32_t& _count;
    bool& _duplicate;
    bool& _zero;
};

template <std::uint64_t Id>
class NumberedWindow final : public editor::EditorWindow {
public:
    static constexpr editor::EditorWindowMetadata TyeEditorWindow{
        Id, "Numbered", {}, {}, false};
    void Build(editor::EditorWindowFrame&) override {}
};

class NativeSettingsWindow final : public editor::EditorWindow {
public:
    static constexpr editor::EditorWindowMetadata TyeEditorWindow{
        0x50534e47, "Settings", {0, 0, 820, 650}, "Window/Settings", true,
        editor::WindowDockHint::Default, editor::WindowContentKind::Widgets,
        0, editor::WindowPresentation::Native, false, 600, 480};
    void Build(editor::EditorWindowFrame&) override {}
};

void CheckNativeWindowDeclaration() {
    editor::World world({7, 3}, {{5, 2}, 11});
    editor::EditorWindowRegistry registry;
    Check(registry.Register<NativeSettingsWindow>() == editor::Ok &&
          registry.Update(AuthorApi, &world) == editor::Ok,
          "native window declaration was rejected");
    std::array<editor::WindowSnapshot, 1> windows{};
    editor::SnapshotInfo info{};
    Check(world.Read(windows.data(), windows.size(), nullptr, 0, &info) ==
              editor::Ok && !windows[0].Open &&
          windows[0].Presentation == editor::WindowPresentation::Native &&
          windows[0].Bounds.Width == 820 && windows[0].Bounds.Height == 650 &&
          windows[0].MinWidth == 600 && windows[0].MinHeight == 480,
          "native window lost its initial visibility or size contract");
    Check(world.SubmitWindowAction(info.Stamp, windows[0].Id,
              editor::ButtonEvent::Action::ReopenWindow) == editor::Ok &&
          registry.Update(AuthorApi, &world) == editor::Ok &&
          world.Read(windows.data(), windows.size(), nullptr, 0, &info) ==
              editor::Ok && windows[0].Open &&
          world.SubmitWindowAction(info.Stamp, windows[0].Id,
              editor::ButtonEvent::Action::CloseWindow) == editor::Ok &&
          registry.Update(AuthorApi, &world) == editor::Ok &&
          world.Read(windows.data(), windows.size(), nullptr, 0, &info) ==
              editor::Ok && !windows[0].Open,
          "native window reopen/close did not retain Editor-owned visibility");
}

void CheckEditorWindowRegistry() {
    editor::World world({7, 3}, {{5, 2}, 11});
    editor::EditorWindowRegistry registry;
    int activations = 0;
    LifecycleCalls lifecycle;
    Check(registry.Register<RegisteredInspector>() == editor::Ok &&
          registry.Register<RegisteredHierarchy>(activations, lifecycle) ==
              editor::Ok &&
          registry.Register<DuplicateHierarchy>() == editor::Invalid &&
          registry.Register<ZeroWindow>() == editor::Invalid &&
          registry.Register<InvalidTitleWindow>() == editor::Invalid &&
          registry.Register<InvalidMenuWindow>() == editor::Invalid &&
          registry.Register<InvalidDockWindow>() == editor::Invalid,
          "EditorWindow registration accepted invalid or duplicate metadata");
    Check(registry.Update(AuthorApi, &world) == editor::Ok &&
          registry.Register<NumberedWindow<10>>() == editor::Invalid,
          "EditorWindow registration was not sealed after first frame");

    std::array<editor::WindowSnapshot, 2> windows{};
    std::array<editor::WidgetSnapshot, 121> widgets{};
    editor::SnapshotInfo info{};
    Check(world.Read(windows.data(), windows.size(), widgets.data(),
                     widgets.size(), &info) == editor::Ok &&
          info.WindowCount == 2 && info.WidgetCount == widgets.size() &&
          windows[0].Id == 8 && windows[1].Id == 7 &&
          windows[0].Dock == editor::WindowDockHint::Right &&
          windows[1].Dock == editor::WindowDockHint::Left &&
          std::strcmp(windows[0].Title, "Inspector") == 0 &&
          std::strcmp(windows[1].MenuPath, "Window/Hierarchy") == 0 &&
          windows[1].Closable && windows[1].Open &&
          lifecycle.Opens == 0 &&
          std::strcmp(widgets[0].Content, "Property 1") == 0 &&
          std::strcmp(widgets[0].Value, "Value 1") == 0 &&
          std::strcmp(widgets[119].Content, "Property 120") == 0 &&
          std::strcmp(widgets[120].Content, "Activated 0") == 0,
          "EditorWindow order or temporary string ownership changed");
    Check(world.SubmitButton(info.Stamp, 7, 1) == editor::Ok &&
          registry.Update(AuthorApi, &world) == editor::Ok &&
          world.Read(windows.data(), windows.size(), widgets.data(),
                     widgets.size(), &info) == editor::Ok &&
          activations == 1 &&
          std::strcmp(widgets[120].Content, "Activated 1") == 0,
          "stamped EditorWindow event was not delivered before frame build");
    bool preparedAfterEvent = false;
    Check(world.SubmitButton(info.Stamp, 7, 1) == editor::Ok &&
          registry.Update(AuthorApi, &world, [&] {
              preparedAfterEvent = activations == 2;
              return editor::Ok;
          }) == editor::Ok && preparedAfterEvent &&
          world.Read(windows.data(), windows.size(), widgets.data(),
                     widgets.size(), &info) == editor::Ok &&
          std::strcmp(widgets[120].Content, "Activated 2") == 0,
          "EditorWindow preparation ran before stamped event dispatch");
    const auto beforeRejectedPrepare = info.Stamp;
    Check(registry.Update(AuthorApi, &world, [] { return editor::Invalid; }) ==
              editor::Invalid &&
          world.Describe(&info) == editor::Ok &&
          info.Stamp == beforeRejectedPrepare,
          "rejected EditorWindow preparation published a partial frame");

    const auto beforeClose = info.Stamp;
    Check(InputApi.SubmitWindowAction(&world, beforeClose, 7,
              editor::ButtonEvent::Action::CloseWindow) == editor::Ok &&
          world.Read(windows.data(), windows.size(), widgets.data(),
                     widgets.size(), &info) == editor::Ok &&
          !windows[1].Open && !windows[1].Focused &&
          info.Stamp.Revision == beforeClose.Revision + 1 &&
          InputApi.SubmitButton(&world, beforeClose, 7, 1) == editor::Invalid &&
          registry.Update(AuthorApi, &world) == editor::Ok &&
          world.Read(windows.data(), windows.size(), widgets.data(),
                     widgets.size(), &info) == editor::Ok &&
          !windows[1].Open && lifecycle.Closes == 1 &&
          lifecycle.Opens == 0 &&
          lifecycle.LastBefore == beforeClose &&
          lifecycle.LastAfter.Revision == beforeClose.Revision + 1,
          "closing a declared window lost its Editor-owned state or event stamp");
    const auto beforeReopen = info.Stamp;
    Check(InputApi.SubmitWindowAction(&world, beforeReopen, 7,
              editor::ButtonEvent::Action::ReopenWindow) == editor::Ok &&
          registry.Update(AuthorApi, &world) == editor::Ok &&
          world.Read(windows.data(), windows.size(), widgets.data(),
                     widgets.size(), &info) == editor::Ok &&
          windows[1].Open && windows[1].Focused &&
          lifecycle.Opens == 1 && lifecycle.Focuses == 0 &&
          lifecycle.LastBefore == beforeReopen &&
          lifecycle.LastAfter.Revision == beforeReopen.Revision + 1,
          "menu reopen did not restore a declared window or notify its class");
    const auto beforeFocus = info.Stamp;
    Check(InputApi.SubmitWindowAction(&world, beforeFocus, 7,
              editor::ButtonEvent::Action::FocusWindow) == editor::Ok &&
          registry.Update(AuthorApi, &world) == editor::Ok &&
          lifecycle.Focuses == 1 &&
          lifecycle.LastBefore == beforeFocus &&
          lifecycle.LastAfter.Revision == beforeFocus.Revision + 1,
          "focus event did not reach its declared EditorWindow");

    editor::SnapshotInfo beforeSplit{};
    editor::ButtonEvent splitEvent{};
    Check(world.Describe(&beforeSplit) == editor::Ok &&
          InputApi.SubmitWindowAction(&world, beforeSplit.Stamp, 7,
              editor::ButtonEvent::Action::FocusWindow) == editor::Ok &&
          AuthorApi.PopEvent(&world, &splitEvent) == editor::Ok,
          "split window input could not be drained before propagation");
    registry.Dispatch(std::span(&splitEvent, 1));
    const bool preparedAfterSplit = lifecycle.Focuses == 2 &&
        lifecycle.LastBefore == beforeSplit.Stamp;
    Check(registry.Publish(AuthorApi, &world, [&] {
              return preparedAfterSplit ? editor::Ok : editor::Invalid;
          }) == editor::Ok &&
          world.Describe(&info) == editor::Ok &&
          info.Stamp.Revision == splitEvent.ResultStamp.Revision,
          "split dispatch/publish lost event ordering or frame publication");

    editor::GizmoInput gizmo{};
    Check(registry.Publish(AuthorApi, &world, [&] {
              gizmo.Enabled = true;
              gizmo.ViewIdentity = 2;
              gizmo.TargetLow = 17;
              gizmo.TargetHigh = 23;
              gizmo.WorldPosition = {1.f, 2.f, 3.f};
              gizmo.Position = {4.f, 5.f, 6.f};
              gizmo.RotationDegrees = {7.f, 8.f, 9.f};
              gizmo.Scale = {1.f, 1.f, 1.f};
              for (std::uint32_t axis = 0; axis < 3; ++axis) {
                  gizmo.PositionAxisWorld[axis * 3 + axis] = 1.f;
                  gizmo.RotationAxisWorld[axis * 3 + axis] = 1.f;
                  gizmo.ScaleAxisWorld[axis * 3 + axis] = 1.f;
              }
              for (std::uint32_t axis = 0; axis < 4; ++axis)
                  gizmo.ClipFromWorld[axis * 4 + axis] = 1.f;
              return editor::Ok;
          }, gizmo) == editor::Ok &&
          world.Describe(&info) == editor::Ok &&
          info.Gizmo.Enabled && info.Gizmo.TargetLow == 17 &&
          info.Gizmo.TargetHigh == 23 && info.Gizmo.Position.X == 4.f,
          "EditorWindow published a pre-prepare Gizmo value");

    editor::World capacityWorld({8, 1}, {{5, 2}, 11});
    editor::EditorWindowRegistry capacity;
    const auto addWindow = [&]<std::size_t... Index>(
                               std::index_sequence<Index...>) {
        return ((capacity.Register<NumberedWindow<Index + 1>>() == editor::Ok) && ...);
    };
    Check(addWindow(std::make_index_sequence<editor::MaxWindows>{}) &&
          capacity.Register<NumberedWindow<editor::MaxWindows + 1>>() ==
              editor::Full &&
          capacity.Update(AuthorApi, &capacityWorld) == editor::Ok,
          "EditorWindow registration exceeded window capacity");

    editor::World widgetWorld({9, 1}, {{5, 2}, 11});
    editor::EditorWindowRegistry widgetRegistry;
    std::uint32_t count = 1;
    bool duplicate = false;
    bool zero = false;
    Check(widgetRegistry.Register<VariableWidgetWindow>(count, duplicate, zero) ==
              editor::Ok &&
          widgetRegistry.Update(AuthorApi, &widgetWorld) == editor::Ok,
          "baseline EditorWindow widget frame was rejected");
    editor::SnapshotInfo before{};
    Check(widgetWorld.Describe(&before) == editor::Ok,
          "baseline EditorWindow snapshot was missing");
    count = editor::MaxWidgets;
    Check(widgetRegistry.Update(AuthorApi, &widgetWorld) == editor::Ok &&
          widgetWorld.Describe(&before) == editor::Ok &&
          before.WidgetCount == editor::MaxWidgets,
          "EditorWindow rejected its exact widget capacity");
    count = editor::MaxWidgets + 1;
    editor::SnapshotInfo after{};
    Check(widgetRegistry.Update(AuthorApi, &widgetWorld) == editor::Full &&
          widgetWorld.Describe(&after) == editor::Ok &&
          before.Stamp == after.Stamp,
          "over-capacity EditorWindow changed the published frame");
    count = 2;
    duplicate = true;
    Check(widgetRegistry.Update(AuthorApi, &widgetWorld) == editor::Invalid &&
          widgetWorld.Describe(&after) == editor::Ok &&
          before.Stamp == after.Stamp,
          "duplicate EditorWindow widget ID changed the published frame");
    duplicate = false;
    zero = true;
    Check(widgetRegistry.Update(AuthorApi, &widgetWorld) == editor::Invalid &&
          widgetWorld.Describe(&after) == editor::Ok &&
          before.Stamp == after.Stamp,
          "zero EditorWindow widget ID changed the published frame");
}

template<std::uint64_t Id> class BudgetWindow final : public editor::EditorWindow {
public:
    static constexpr auto TyeEditorWindow=[] {
        editor::EditorWindowMetadata m{Id,"Budget"};m.InitiallyOpen=Id!=2;return m;
    }();
    BudgetWindow(unsigned& count,bool& duplicate,int& runs,unsigned& remaining)
        :Count(count),Duplicate(duplicate),Runs(runs),Remaining(remaining) {}
    bool SupportsBudgetMessage() const noexcept override {return true;}
    bool SupportsLock() const noexcept override {return true;}
    bool IsLocked() const noexcept override {return true;}
    void Build(editor::EditorWindowFrame& frame) override {
        for(unsigned i=0;i<Count;++i) frame.Add({Duplicate?1:i+1,editor::Text,"row"});
        Remaining=frame.RemainingWidgets();
    }
    void OnGUI(editor::EditorUi& ui) override {
        ui.Click("budget.action",{.Kind=editor::Button,.Content="Action"},[this]{++Runs;});
    }
    unsigned& Count;bool& Duplicate;int& Runs;unsigned& Remaining;
};
class BudgetViewport final : public editor::EditorWindow {
public:
    static constexpr editor::EditorWindowMetadata TyeEditorWindow{
        100,"Budget viewport",{}, {},false,editor::WindowDockHint::Center,
        editor::WindowContentKind::Viewport,1};
    void Build(editor::EditorWindowFrame&) override {}
};
void CheckBudgetMessages() {
    editor::World world({25,1},{{5,2},11});editor::EditorWindowRegistry registry;
    unsigned count=0,tail=1,remaining=0;bool duplicate=false;int runs=0;
    Check(registry.Register<BudgetWindow<1>>(count,duplicate,runs,remaining)==editor::Ok &&
        registry.Register<BudgetWindow<2>>(tail,duplicate,runs,remaining)==editor::Ok &&
        registry.Register<BudgetViewport>()==editor::Ok,"cannot register budget windows");
    Check(registry.Publish(AuthorApi,&world,[]{return editor::Ok;})==editor::Ok,"baseline budget frame failed");
    editor::SnapshotInfo before{},after{};world.Describe(&before);
    editor::ButtonEvent activate;activate.WindowId=1;activate.WidgetId=editor::EditorUi::Id("budget.action");
    activate.Kind=editor::ButtonEvent::Action::Activate;
    const auto reject=editor::EditorAuthorControlApi{
        [](void*,const editor::FrameInput*)noexcept{return std::uint32_t(editor::Invalid);},nullptr};
    count=editor::MaxWidgets;
    Check(registry.Publish(reject,&world,[]{return editor::Ok;})==editor::Invalid,"submit rejection was masked by a budget message");
    world.Describe(&after);Check(before.Stamp==after.Stamp,"failed Submit changed the snapshot");
    registry.Dispatch(std::span(&activate,1));Check(runs==1,"failed Submit lost the previous frame actions");
    Check(registry.Publish(AuthorApi,&world,[]{return editor::Ok;})==editor::Ok,"budget message frame failed");
    std::array<editor::WindowSnapshot,editor::MaxWindows> windows{};
    std::array<editor::WidgetSnapshot,editor::MaxWidgets> widgets{};
    Check(world.Read(windows.data(),windows.size(),widgets.data(),widgets.size(),&after)==editor::Ok &&
        after.WidgetCount==3 && windows[0].Locked && !windows[1].Open && windows[2].Content==editor::WindowContentKind::Viewport,
        "budget handling lost closed windows, locks, viewport or following content");
    Check(widgets[0].WindowId==1 && widgets[0].Kind==editor::Text &&
        std::string_view(widgets[0].Content).find("控件预算")!=std::string_view::npos,
        "overflow silently truncated a window");
    Check(world.SubmitButton(after.Stamp,1,activate.WidgetId)!=editor::Ok,"budget message retained an invisible action widget");
    registry.Dispatch(std::span(&activate,1));Check(runs==1,"successful budget message retained a ghost callback");
    before=after;count=2;duplicate=true;
    Check(registry.Publish(AuthorApi,&world,[]{return editor::Ok;})==editor::Invalid,"budget message masked duplicate identity");
    world.Describe(&after);Check(before.Stamp==after.Stamp,"invalid identity replaced a valid budget snapshot");
    duplicate=false;
    for(unsigned position=0;position<3;++position) {
        editor::World placement({26,1},{{5,2},11});editor::EditorWindowRegistry ordered;
        std::array<unsigned,3> counts{1,1,1};counts[position]=editor::MaxWidgets;
        ordered.Register<BudgetWindow<10>>(counts[0],duplicate,runs,remaining);
        ordered.Register<BudgetWindow<11>>(counts[1],duplicate,runs,remaining);
        ordered.Register<BudgetWindow<12>>(counts[2],duplicate,runs,remaining);
        Check(ordered.Publish(AuthorApi,&placement,[]{return editor::Ok;})==editor::Ok,"first/middle/last overflow failed");
        placement.Describe(&after);Check(after.WidgetCount==5,"overflow erased another window's widgets");
    }
    editor::World maximum({27,1},{{5,2},11});editor::EditorWindowRegistry many;
    count=editor::MaxWidgets+1;
    const auto add=[&]<std::size_t... I>(std::index_sequence<I...>){
        return ((many.Register<BudgetWindow<I+1>>(count,duplicate,runs,remaining)==editor::Ok)&&...);
    };
    Check(add(std::make_index_sequence<editor::MaxWindows>{}) &&
        many.Publish(AuthorApi,&maximum,[]{return editor::Ok;})==editor::Ok,
        "consecutive overflow at MaxWindows failed");
    maximum.Describe(&after);Check(after.WidgetCount==editor::MaxWindows && remaining==0,
        "budget messages exceeded capacity or zero remaining was inconsistent");
}

void CheckOptionalWindowLock() {
    editor::World world({14, 1}, {{5, 2}, 11});
    editor::EditorWindowRegistry registry;
    Check(registry.Register<LockableInspector>() == editor::Ok &&
          registry.Register<NumberedWindow<8>>() == editor::Ok &&
          registry.Update(AuthorApi, &world) == editor::Ok,
          "optional lock windows could not publish");
    std::array<editor::WindowSnapshot, 2> windows{};
    editor::SnapshotInfo info{};
    const auto read = [&] {
        return world.Read(windows.data(), windows.size(), nullptr, 0,
                          &info) == editor::Ok;
    };
    Check(read() && windows[0].Lockable && !windows[0].LockEnabled &&
          !windows[0].Locked && !windows[1].Lockable &&
          world.SubmitWindowAction(info.Stamp, 21,
              editor::ButtonEvent::Action::ToggleWindowLock) == editor::Invalid &&
          world.SubmitWindowAction(info.Stamp, 8,
              editor::ButtonEvent::Action::ToggleWindowLock) == editor::Invalid,
          "disabled or unbound lock accepted a toggle");

    // The workspace remains the authority for whether a target can be locked.
    editor::World enabledWorld({15, 1}, {{5, 2}, 11});
    editor::EditorWindowRegistry enabledRegistry;
    bool available = true;
    Check(enabledRegistry.Register<AvailableInspector>(available) == editor::Ok &&
          enabledRegistry.Update(AuthorApi, &enabledWorld) == editor::Ok &&
          enabledWorld.Read(windows.data(), windows.size(), nullptr, 0,
                            &info) == editor::Ok && windows[0].LockEnabled,
          "available target did not enable optional lock");
    const auto before = info.Stamp;
    Check(enabledWorld.SubmitWindowAction(before, 22,
              editor::ButtonEvent::Action::ToggleWindowLock) == editor::Ok &&
          enabledWorld.Read(windows.data(), windows.size(), nullptr, 0,
                            &info) == editor::Ok && !windows[0].Locked &&
          info.Stamp.Revision == before.Revision + 1 &&
          enabledRegistry.Update(AuthorApi, &enabledWorld) == editor::Ok &&
          enabledWorld.Read(windows.data(), windows.size(), nullptr, 0,
                            &info) == editor::Ok && windows[0].Locked,
          "lock intent did not reach author-owned state");
    available = false;
    Check(enabledRegistry.Update(AuthorApi, &enabledWorld) == editor::Ok &&
          enabledWorld.Read(windows.data(), windows.size(), nullptr, 0,
                            &info) == editor::Ok && windows[0].LockEnabled &&
          enabledWorld.SubmitWindowAction(info.Stamp, 22,
              editor::ButtonEvent::Action::ToggleWindowLock) == editor::Ok &&
          enabledRegistry.Update(AuthorApi, &enabledWorld) == editor::Ok &&
          enabledWorld.Read(windows.data(), windows.size(), nullptr, 0,
                            &info) == editor::Ok && !windows[0].Locked &&
          !windows[0].LockEnabled &&
          enabledWorld.SubmitWindowAction(info.Stamp, 22,
              editor::ButtonEvent::Action::ToggleWindowLock) == editor::Invalid,
          "locked target could not unlock after selection disappeared");
}

void CheckViewportWindowRegistry() {
    editor::World world({12, 1}, {{5, 2}, 11});
    editor::EditorWindowRegistry registry;
    Check(registry.Register<RegisteredWorldViewport>() == editor::Ok &&
          registry.Register<DuplicateWorldViewport>() == editor::Invalid &&
          registry.Register<UnsupportedViewport>() == editor::Invalid &&
          registry.Update(AuthorApi, &world) == editor::Ok,
          "viewport metadata accepted duplicate or unsupported identities");
    std::array<editor::WindowSnapshot, 1> windows{};
    editor::SnapshotInfo info{};
    Check(world.Read(windows.data(), windows.size(), nullptr, 0, &info) ==
              editor::Ok &&
          info.WindowCount == 1 && info.WidgetCount == 0 &&
          windows[0].Content == editor::WindowContentKind::Viewport &&
          windows[0].ViewIdentity == 2,
          "registered viewport identity was not published");

    editor::World invalidWorld({13, 1}, {{5, 2}, 11});
    editor::EditorWindowRegistry invalidRegistry;
    Check(invalidRegistry.Register<ViewportWithWidget>() == editor::Ok &&
          invalidRegistry.Update(AuthorApi, &invalidWorld) == editor::Invalid &&
          invalidWorld.Describe(&info) == editor::Ok &&
          info.Stamp.Revision == 0,
          "viewport window accepted a widget or changed the current frame");
}

void CheckLiveViewportRoutes() {
    using namespace tye::editor;
    LiveViewportState views;
    constexpr tye::WorldHandle firstWorld{7, 3};
    constexpr tye::WorldHandle nextWorld{7, 4};
    Check(!views.Bind({}, 2, 1) &&
              !views.Bind(firstWorld, 1, 1) &&
              !views.RoutePointer(10, 10) && !views.KeyboardTarget(),
          "unbound or duplicate-identity view accepted input");
    Check(views.Bind(firstWorld, 2, 1) &&
              views.SetViewport(LiveView::World, {10, 20, 400, 300}, true) &&
              views.SetViewport(LiveView::Game, {410, 20, 400, 300}, true),
          "two live viewports could not bind the same World");
    const auto world = views.FocusPointer(20, 35);
    Check(world && world->World == firstWorld &&
              world->View == LiveView::World && world->ViewIdentity == 2 &&
              world->LocalX == 10 && world->LocalY == 15 &&
              views.KeyboardTarget()->View == LiveView::World,
          "World pointer and keyboard were not isolated to its view");
    const auto worldPanel = views.Panel(LiveView::World);
    Check(worldPanel && worldPanel->Visible && worldPanel->Focused &&
              worldPanel->ViewIdentity == 2 &&
              worldPanel->Bounds.Width == 400,
          "World panel layout did not preserve its independent target");
    const auto game = views.FocusPointer(420, 35);
    Check(game && game->World == firstWorld &&
              game->View == LiveView::Game && game->ViewIdentity == 1 &&
              game->LocalX == 10 && game->LocalY == 15 &&
              views.KeyboardTarget()->View == LiveView::Game,
          "Game pointer and keyboard were not isolated to its view");
    Check(!views.FocusPointer(900, 35) && !views.KeyboardTarget() &&
              !views.RoutePointer(std::numeric_limits<float>::infinity(), 35),
          "editor chrome or non-finite pointer reached a live view");
    Check(!views.SetViewport(LiveView::Game,
                  {410, 20, std::numeric_limits<float>::infinity(), 300}, true) &&
              views.Target(LiveView::Game).has_value(),
          "invalid panel geometry changed a live target");
    Check(views.SetViewport(LiveView::Game, {10, 20, 400, 300}, true),
          "overlapping live viewports rejected valid geometry");
    views.SetFront(LiveView::Game);
    const auto frontGame = views.FocusPointer(20, 35);
    views.SetFront(LiveView::World);
    const auto frontWorld = views.FocusPointer(20, 35);
    Check(frontGame && frontGame->View == LiveView::Game &&
              frontWorld && frontWorld->View == LiveView::World &&
              views.SetViewport(LiveView::Game, {410, 20, 400, 300}, true),
          "overlapping pointer route ignored the front viewport");
    Check(views.SetViewport(LiveView::Game, {410, 20, 400, 300}, false) &&
              !views.Target(LiveView::Game) &&
              !views.FocusPointer(420, 35),
          "hidden Game viewport continued to receive input");
    const auto pause = views.RequestSimulation(SimulationAction::Pause);
    const auto hiddenGame = views.Panel(LiveView::Game);
    Check(pause && pause->World == firstWorld &&
              pause->Action == SimulationAction::Pause &&
              hiddenGame && !hiddenGame->Visible &&
              views.Target(LiveView::World),
          "simulation intent incorrectly retired the live World view");
    Check(views.SetViewport(LiveView::World, {45, 60, 260, 180}, true),
          "moved World panel rejected a valid dock location");
    const auto movedWorld = views.Panel(LiveView::World);
    const auto movedRoute = views.RoutePointer(55, 75);
    Check(movedWorld && movedWorld->Bounds.X == 45 &&
              movedWorld->Bounds.Width == 260 &&
              !views.RoutePointer(20, 35) && movedRoute &&
              movedRoute->View == LiveView::World &&
              movedRoute->LocalX == 10 && movedRoute->LocalY == 15,
          "moved World panel kept routing its previous dock location");
    Check(views.SetViewport(LiveView::Game, {45, 60, 260, 180}, true) &&
              views.SetViewport(LiveView::World, {45, 60, 260, 180}, false),
          "overlapping dock tabs rejected their layout");
    const auto visibleGame = views.FocusPointer(55, 75);
    const auto gameKeyboard = views.KeyboardTarget();
    const auto inactiveWorld = views.Panel(LiveView::World);
    Check(visibleGame && visibleGame->View == LiveView::Game &&
              gameKeyboard && gameKeyboard->View == LiveView::Game &&
              inactiveWorld && !inactiveWorld->Focused,
          "hidden World tab intercepted the visible Game tab");
    Check(views.SetViewport(LiveView::Game, {45, 60, 260, 180}, false) &&
              !views.KeyboardTarget() && !views.RoutePointer(55, 75) &&
              !views.Panel(LiveView::Game)->Focused &&
              views.SetViewport(LiveView::World, {45, 60, 260, 180}, true),
          "closing and reopening a dock tab retained stale focus or identity");
    const auto reopenedWorld = views.FocusPointer(55, 75);
    const auto reopenedPanel = views.Panel(LiveView::World);
    Check(reopenedWorld && reopenedWorld->View == LiveView::World &&
              reopenedPanel && reopenedPanel->ViewIdentity == 2,
          "reopened World tab lost its viewport identity");
    Check(views.Bind(nextWorld, 2, 1) && views.World() == nextWorld &&
              !views.Target(LiveView::World) &&
              !views.Target(LiveView::Game) && !views.KeyboardTarget(),
          "World replacement retained prior generation layout or focus");
    views.Reset();
    Check(!views.RoutePointer(20, 35) &&
              !views.RequestSimulation(SimulationAction::Stop),
          "retired World continued to receive pointer input");
}

}  // namespace

int main() {
    Run();
    CheckPanelComponents();
    CheckProjectFormWidgets();
    CheckEditorWindowRegistry();
    CheckBudgetMessages();
    CheckNativeWindowDeclaration();
    CheckDeclarativeWindow();
    CheckSpecializedPanel();
    CheckPanelWithOnlyBuilder();
    CheckOptionalWindowLock();
    CheckViewportWindowRegistry();
    CheckLiveViewportRoutes();
}
