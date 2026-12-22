#include <Editor/base/EditorWorld.hpp>
#include <Editor/include/Support/tye/editor/EditorValue.hpp>
#include <Editor/include/Support/tye/editor/PropertyControls.hpp>

#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <vector>
#include <atomic>
#include <thread>
#if defined(__APPLE__)
#include <pthread.h>
#endif

namespace {

using namespace tye::editor;

template <typename Api>
concept CanSubmitFrame = requires(Api api) { api.SubmitFrame; };
template <typename Api>
concept CanPopEvent = requires(Api api) { api.PopEvent; };
template <typename Api>
concept CanReadSnapshot = requires(Api api) { api.ReadSnapshot; };
template <typename Api>
concept CanSubmitButton = requires(Api api) { api.SubmitButton; };
template <typename Api>
concept CanSubmitWindowAction = requires(Api api) { api.SubmitWindowAction; };
template <typename Api>
concept CanSubmitGizmoVec3 = requires(Api api) { api.SubmitGizmoVec3; };

static_assert(CanSubmitFrame<EditorAuthorControlApi> &&
              CanPopEvent<EditorAuthorControlApi> &&
              !CanReadSnapshot<EditorAuthorControlApi> &&
              !CanSubmitButton<EditorAuthorControlApi>);
static_assert(CanReadSnapshot<EditorSnapshotControlApi> &&
              !CanSubmitFrame<EditorSnapshotControlApi> &&
              !CanPopEvent<EditorSnapshotControlApi> &&
              !CanSubmitButton<EditorSnapshotControlApi>);
static_assert(CanSubmitButton<EditorInputControlApi> &&
              CanSubmitWindowAction<EditorInputControlApi> &&
              CanSubmitGizmoVec3<EditorInputControlApi> &&
              !CanSubmitFrame<EditorInputControlApi> &&
              !CanPopEvent<EditorInputControlApi> &&
              !CanReadSnapshot<EditorInputControlApi>);

constexpr tye::WorldHandle WorldId{7, 3};
constexpr tye::ModuleGenerationOwner OwnerId{{5, 2}, 11};

void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

TextInput TextOf(const char* text) {
    return {text, static_cast<std::uint32_t>(std::strlen(text))};
}

struct Snapshot final {
    SnapshotInfo Info{};
    std::vector<WindowSnapshot> Windows;
    std::vector<WidgetSnapshot> Widgets;
};

Snapshot Read(World& world) {
    Snapshot result{};
    Check(world.Describe(&result.Info) == Ok, "describe failed");
    result.Windows.resize(result.Info.WindowCount);
    result.Widgets.resize(result.Info.WidgetCount);
    Check(world.Read(result.Windows.data(), result.Info.WindowCount,
                     result.Widgets.data(), result.Info.WidgetCount,
                     &result.Info) == Ok,
          "read failed");
    return result;
}

void TestFrameCopiesAndEvents() {
    World world(WorldId, OwnerId);
    char title[] = "Inspector";
    char label[] = "Apply";
    WindowInput windows[]{
        {11, TextOf(title), {10, 20, 320, 240}},
        {12, TextOf("Console"), {0, 0, 500, 200}},
    };
    WidgetInput widgets[]{
        {11, 1, Text, TextOf("Position")},
        {11, 2, Button, TextOf(label)},
        {12, 2, Button, TextOf("Clear")},
    };
    const FrameInput frame{windows, 2, widgets, 3};
    const PanelBinding entitySelection{EditorDataSpace::World, PanelBindingTrigger::EntitySelection};
    windows[0].Binding = entitySelection;
    Check(world.Submit(&frame) == Ok, "frame submit failed");
    title[0] = 'X';
    label[0] = 'X';
    windows[0].Bounds.X = 999;
    windows[0].Binding = {};
    widgets[1].Id = 999;
    const auto snapshot = Read(world);
    Check(snapshot.Info.Stamp.Instance != 0 &&
          snapshot.Info.Stamp.Revision == 1 &&
          snapshot.Windows.size() == 2 && snapshot.Widgets.size() == 3 &&
          std::strcmp(snapshot.Windows[0].Title, "Inspector") == 0 &&
          snapshot.Windows[0].Bounds.X == 10 &&
          snapshot.Windows[0].Binding == entitySelection &&
          std::strcmp(snapshot.Widgets[1].Content, "Apply") == 0 &&
          snapshot.Widgets[1].Id == 2,
          "snapshot borrowed caller memory or changed order");
    windows[0].Binding = {EditorDataSpace::Blueprint, PanelBindingTrigger::EntitySelection};
    Check(world.Submit(&frame) == Invalid && Read(world).Windows[0].Binding == entitySelection,
          "incompatible space and trigger changed the published binding");

    const auto stamp = snapshot.Info.Stamp;
    Check(world.SubmitButton(stamp, 11, 1) == Invalid &&
          world.SubmitButton(stamp, 11, 999) == Missing &&
          world.SubmitButton(stamp, 12, 2) == Ok &&
          world.SubmitButton(stamp, 11, 2) == Ok,
          "button validation failed");
    const FrameInput empty{};
    Check(world.Submit(&empty) == Ok &&
          world.SubmitButton(stamp, 11, 2) == Invalid,
          "old snapshot admitted an event");
    ButtonEvent event{};
    Check(world.PopEvent(&event) == Ok && event.Stamp == stamp &&
          event.WindowId == 12 && event.WidgetId == 2 &&
          world.PopEvent(&event) == Ok && event.WindowId == 11 &&
          event.WidgetId == 2 && world.PopEvent(&event) == Missing,
          "accepted events did not survive publish in FIFO order");
    const auto closed = Read(world);
    Check(closed.Info.Stamp.Revision == stamp.Revision + 1 &&
          closed.Windows.empty() && closed.Widgets.empty(),
          "empty frame did not close all windows");
}

void TestEventQueueWrapAndRefusal() {
    auto world=std::make_unique<World>(WorldId,OwnerId);
    WindowInput window{11,TextOf("Queue"),{0,0,200,200}};
    WidgetInput widget{11,1,TextField,TextOf("Value")};
    const FrameInput frame{&window,1,&widget,1};
    Check(world->Submit(&frame)==Ok,"publish event queue fixture");
    const auto stamp=Read(*world).Info.Stamp;
    const auto push=[&](unsigned value) {
        const auto text=std::to_string(value);
        Check(world->SubmitText(stamp,11,1,{text.data(),static_cast<std::uint32_t>(text.size())})==Ok,
            "enqueue accepted text after wrap");
    };
    const auto pop=[&](unsigned value) {
        ButtonEvent event{};
        Check(world->PopEvent(&event)==Ok && event.Stamp==stamp && event.Kind==ButtonEvent::Action::EditText &&
            std::string_view(event.Text,event.TextSize)==std::to_string(value),"wrapped queue lost FIFO identity or payload");
    };
    for(unsigned i=0;i<MaxEvents;++i)push(i);
    Check(world->SubmitWindowAction(stamp,11,ButtonEvent::Action::FocusWindow)==Full &&
        Read(*world).Info.Stamp==stamp,"full queue changed window state or revision");
    for(unsigned i=0;i<MaxEvents/2;++i)pop(i);
    for(unsigned i=MaxEvents;i<MaxEvents+MaxEvents/2;++i)push(i);
    Check(world->SubmitText(stamp,11,1,TextOf("overflow"))==Full,"wrapped full queue accepted overflow");
    for(unsigned i=MaxEvents/2;i<MaxEvents+MaxEvents/2;++i)pop(i);
    ButtonEvent untouched{};untouched.WidgetId=999;
    Check(world->PopEvent(&untouched)==Missing && untouched.WidgetId==999,"empty queue modified caller output");
    for(unsigned round=0;round<3;++round) {
        for(unsigned i=0;i<MaxEvents;++i)push(i);
        for(unsigned i=0;i<MaxEvents;++i)pop(i);
    }
    push(7);world->Reset();
    Check(world->PopEvent(&untouched)==Missing,"reset retained an accepted event");
}

void TestBoundedSubmissionScratch() {
    auto world=std::make_unique<World>(WorldId,OwnerId);
    WindowInput window{11,TextOf("Full frame"),{0,0,200,200}};
    std::vector<WidgetInput> widgets(MaxWidgets);
    for(unsigned i=0;i<MaxWidgets;++i)widgets[i]={11,i+1,Button,TextOf("Action")};
    FrameInput frame{&window,1,widgets.data(),MaxWidgets};
#if defined(__APPLE__)
    struct Request {World* State;FrameInput* Frame;std::uint32_t Result=Invalid;} request{world.get(),&frame};
    pthread_attr_t attributes;Check(pthread_attr_init(&attributes)==0,"create bounded-stack thread attributes");
    Check(pthread_attr_setstacksize(&attributes,128*1024)==0,"set bounded submission stack");
    pthread_t worker;
    const auto started=pthread_create(&worker,&attributes,[](void* raw)->void* {
        auto& r=*static_cast<Request*>(raw);r.Result=r.State->Submit(r.Frame);return nullptr;
    },&request);
    pthread_attr_destroy(&attributes);
    Check(started==0 && pthread_join(worker,nullptr)==0 && request.Result==Ok,
        "full frame submission exhausted a bounded worker stack");
#else
    Check(world->Submit(&frame)==Ok,"publish full frame with bounded scratch");
#endif
    const auto accepted=Read(*world);
    for(unsigned i=0;i<MaxWidgets;++i)Check(accepted.Widgets[i].Id==i+1,"widget validation reordered the published frame");
    widgets.back().Id=widgets.front().Id;
    Check(world->Submit(&frame)==Invalid && Read(*world).Info.Stamp==accepted.Info.Stamp,
        "late duplicate widget damaged the accepted full frame");
    widgets.back().Id=MaxWidgets;
    Check(world->Submit(&frame)==Ok && Read(*world).Info.Stamp==accepted.Info.Stamp,
        "reused scratch did not recover idempotently after rejection");
}

void TestConcurrentSubmissionCopies() {
    auto world=std::make_unique<World>(WorldId,OwnerId);
    WindowInput windows[]{
        {11,TextOf("First"),{0,0,200,200}},
        {11,TextOf("Second"),{0,0,200,200}}};
    std::array<std::vector<WidgetInput>,2> widgets;
    std::array<FrameInput,2> frames;
    for(unsigned writer=0;writer<2;++writer) {
        widgets[writer].resize(128);
        for(unsigned i=0;i<128;++i)widgets[writer][i]={11,i+1,Button,windows[writer].Title};
        frames[writer]={&windows[writer],1,widgets[writer].data(),128};
    }
    Check(world->Submit(&frames[0])==Ok,"publish concurrent submission fixture");
    std::atomic<unsigned> finished{0},failures{0};
    std::atomic<bool> start{false};
    std::array<std::thread,2> writers;
    for(unsigned writer=0;writer<2;++writer)writers[writer]=std::thread([&,writer] {
        while(!start.load(std::memory_order_acquire))std::this_thread::yield();
        for(unsigned i=0;i<100;++i)if(world->Submit(&frames[writer])!=Ok)++failures;
        ++finished;
    });
    start.store(true,std::memory_order_release);
    while(finished.load()!=2) {
        const auto snapshot=Read(*world);
        for(const auto& widget:snapshot.Widgets)
            if(std::strcmp(widget.Content,snapshot.Windows[0].Title))++failures;
    }
    for(auto& writer:writers)writer.join();
    Check(failures.load()==0,"concurrent frame submissions mixed candidate owners or copied data");
}

void TestUnchangedFrameKeepsInputStamp() {
    World world(WorldId, OwnerId);
    WindowInput window{11, TextOf("Projects"), {0, 0, 320, 240}};
    WidgetInput button{11, 1, Button, TextOf("Open project")};
    FrameInput frame{&window, 1, &button, 1};
    Check(world.Submit(&frame) == Ok, "initial project frame failed");
    const auto stamp = Read(world).Info.Stamp;
    for (int i = 0; i < 1000; ++i)
        Check(world.Submit(&frame) == Ok,
              "repeated project frame failed");
    Check(Read(world).Info.Stamp == stamp &&
          world.SubmitButton(stamp, 11, 1) == Ok,
          "unchanged project frame invalidated visible button");

    ButtonEvent event{};
    Check(world.PopEvent(&event) == Ok && event.Stamp == stamp &&
          world.PopEvent(&event) == Missing,
          "stable frame did not deliver one project event");
    button.Content = TextOf("Launch project");
    Check(world.Submit(&frame) == Ok &&
          Read(world).Info.Stamp.Revision == stamp.Revision + 1 &&
          world.SubmitButton(stamp, 11, 1) == Invalid,
          "changed project frame accepted an old click");
}

void TestTransactionalValidation() {
    World world(WorldId, OwnerId);
    WindowInput window{5, TextOf("Assets"), {0, 0, 100, 100}};
    WidgetInput button{5, 7, Button, TextOf("Open")};
    FrameInput frame{&window, 1, &button, 1};
    Check(world.Submit(&frame) == Ok, "validation fixture failed");
    const auto original = Read(world);

    WindowInput duplicateWindows[]{window, window};
    frame = {duplicateWindows, 2, &button, 1};
    Check(world.Submit(&frame) == Invalid, "duplicate window accepted");
    WidgetInput duplicateWidgets[]{button, button};
    frame = {&window, 1, duplicateWidgets, 2};
    Check(world.Submit(&frame) == Invalid, "duplicate widget accepted");
    duplicateWidgets[1].WindowId = 88;
    Check(world.Submit(&frame) == Missing, "unknown window accepted");
    window.Bounds.X = std::numeric_limits<float>::quiet_NaN();
    frame = {&window, 1, &button, 1};
    Check(world.Submit(&frame) == Invalid, "nonfinite bounds accepted");
    window.Bounds.X = 0;
    window.Title = {nullptr, 1};
    Check(world.Submit(&frame) == Invalid, "null title accepted");
    window.Title = TextOf("Assets");
    button.Kind = Text;
    button.Content = {"a\0b", 3};
    Check(world.Submit(&frame) == Invalid, "embedded NUL accepted");
    button.Kind = Button;
    button.Content = TextOf("Open");
    Check(world.Submit(nullptr) == Invalid &&
          world.SubmitButton(original.Info.Stamp, 0, 7) == Invalid,
          "null frame or zero ID accepted");
    const auto current = Read(world);
    Check(current.Info.Stamp == original.Info.Stamp &&
          current.Windows.size() == 1 && current.Widgets.size() == 1 &&
          std::strcmp(current.Windows[0].Title, "Assets") == 0,
          "failed submit changed previous frame");

    WindowSnapshot output{};
    output.Id = 99;
    WidgetSnapshot widgetOutput{};
    widgetOutput.Id = 88;
    SnapshotInfo info{};
    info.Stamp.Revision = 77;
    Check(world.Read(&output, 1, &widgetOutput, 0, &info) == Full &&
          output.Id == 99 && widgetOutput.Id == 88 &&
          info.Stamp.Revision == 77,
          "short read changed outputs");
    ButtonEvent event{};
    event.WidgetId = 88;
    Check(world.PopEvent(&event) == Missing && event.WidgetId == 88,
          "empty event pop changed output");
}

void TestDisabledButton() {
    World world(WorldId, OwnerId);
    const WindowInput window{1, TextOf("Build"), {0, 0, 200, 100}};
    const WidgetInput disabled{1, 2, Button, TextOf("Build"), false};
    const FrameInput frame{&window, 1, &disabled, 1};
    Check(world.Submit(&frame) == Ok, "disabled frame rejected");
    const auto snapshot = Read(world);
    ButtonEvent event{};
    Check(!snapshot.Widgets[0].Enabled &&
              world.SubmitButton(snapshot.Info.Stamp, 1, 2) == Invalid &&
              world.PopEvent(&event) == Missing,
          "disabled button accepted an input event");
    const WidgetInput enabled{1, 2, Button, TextOf("Build"), true};
    const FrameInput resumed{&window, 1, &enabled, 1};
    Check(world.Submit(&resumed) == Ok &&
              Read(world).Widgets[0].Enabled &&
              world.SubmitButton(Read(world).Info.Stamp, 1, 2) == Ok &&
              world.PopEvent(&event) == Ok,
          "re-enabled button remained unavailable");
}

void TestHierarchySceneControls() {
    World world(WorldId, OwnerId);
    WindowInput windows[]{{1, TextOf("Hierarchy"), {}},
        {3, TextOf("World"), {}, {}, false, WindowDockHint::Center,
         WindowContentKind::Viewport, 2}};
    WidgetInput widget{1, 7, TreeNode, TextOf("Entity"), true, {}, 0x700000003ull};
    widget.SceneFlags = SceneControls | SceneHidden | SceneUnpickable | HierarchyWithoutTransform;
    widget.Value = TextOf("Parent entity");
    FrameInput frame{windows, 2, &widget, 1};
    Check(world.Submit(&frame) == Ok, "scene controls frame accepted");
    const auto snapshot = Read(world);
    Check(snapshot.Widgets[0].SceneFlags == widget.SceneFlags &&
          std::strcmp(snapshot.Widgets[0].Value, "Parent entity") == 0,
          "relationship warning and parent name survive snapshot copying");
    Check(world.SubmitTreeSceneAction(snapshot.Info.Stamp, 1, 7,
              ButtonEvent::Action::ToggleSceneVisibility) == Ok &&
          world.SubmitTreeSceneAction(snapshot.Info.Stamp, 1, 7,
              ButtonEvent::Action::ToggleScenePicking) == Ok &&
          world.SubmitButton(snapshot.Info.Stamp, 1, 7) == Ok,
          "hidden and unpickable entities still allow hierarchy selection");
    ButtonEvent event;
    Check(world.PopEvent(&event) == Ok && event.Kind == ButtonEvent::Action::ToggleSceneVisibility &&
          event.Stamp == snapshot.Info.Stamp && event.WidgetId == 7,
          "visibility intent keeps full published stamp");
    Check(world.PopEvent(&event) == Ok && event.Kind == ButtonEvent::Action::ToggleScenePicking &&
          world.PopEvent(&event) == Ok && event.Kind == ButtonEvent::Action::Activate,
          "scene controls and selection are independent intents");
    Check(world.SubmitViewportPick(snapshot.Info.Stamp, 3, {0,.25f,0}) == Ok &&
          world.PopEvent(&event) == Ok && event.Kind == ButtonEvent::Action::PickViewport &&
          event.TargetLow == 2 && event.Numeric.Y == .25f,
          "viewport pick copies view and coordinates");
    auto stale = snapshot.Info.Stamp; ++stale.World.Generation;
    Check(world.SubmitTreeSceneAction(stale, 1, 7, ButtonEvent::Action::ToggleScenePicking) == Invalid &&
          world.SubmitViewportPick(stale, 3, {}) == Invalid &&
          world.SubmitViewportPick(snapshot.Info.Stamp, 1, {}) == Invalid &&
          world.SubmitViewportPick(snapshot.Info.Stamp, 3, {2,0,0}) == Invalid,
          "stale or non-viewport input rejected");
    widget.SceneFlags = SceneControls | 16u;
    Check(world.Submit(&frame) == Invalid, "unknown hierarchy flags rejected");
    widget.SceneFlags = SceneHidden;
    Check(world.Submit(&frame) == Invalid, "scene restriction needs explicit control opt-in");
    widget.SceneFlags = 0;
    Check(world.Submit(&frame) == Ok && world.SubmitTreeSceneAction(Read(world).Info.Stamp,
              1, 7, ButtonEvent::Action::ToggleSceneVisibility) == Invalid,
          "ordinary tree node cannot issue scene actions");
}

void TestStructuredEntityPanels() {
    World world(WorldId, OwnerId);
    const WindowInput windows[]{
        {1, TextOf("Hierarchy"), {}},
        {2, TextOf("Inspector"), {}},
    };
    char value[] = "1.000, 2.000, 3.000";
    WidgetInput widgets[]{
        {1, 1, TreeNode, TextOf("Entity #7"), true, {},
         0x700000003ull, 0, true, true},
        {1, 2, TreeNode, TextOf("Entity #8"), false, {},
         0x800000001ull, 700, false, false},
        {2, 1, Section, TextOf("Transform")},
        {2, 2, Property, TextOf("Position"), true, TextOf(value)},
    };
    widgets[0].Expanded = false;
    const FrameInput frame{windows, 2, widgets, 4};
    Check(world.Submit(&frame) == Ok, "structured panel frame rejected");
    value[0] = '9';
    const auto snapshot = Read(world);
    Check(snapshot.Widgets[0].Kind == TreeNode &&
              snapshot.Widgets[0].Identity == 0x700000003ull &&
              snapshot.Widgets[0].Selected && snapshot.Widgets[0].HasChildren &&
              !snapshot.Widgets[0].Expanded &&
              snapshot.Widgets[1].Depth == 700 &&
              std::strcmp(snapshot.Widgets[3].Value, "1.000, 2.000, 3.000") == 0,
          "structured panel fields borrowed input or changed meaning");
    Check(world.SubmitButton(snapshot.Info.Stamp, 1, 1) == Ok &&
              world.SubmitTreeToggle(snapshot.Info.Stamp, 1, 1) == Ok &&
              world.SubmitTreeToggle(snapshot.Info.Stamp, 1, 2) == Invalid &&
              world.SubmitButton(snapshot.Info.Stamp, 1, 2) == Invalid &&
              world.SubmitButton(snapshot.Info.Stamp, 2, 1) == Invalid &&
              world.SubmitButton(snapshot.Info.Stamp, 2, 2) == Invalid,
          "non-interactive or disabled panel item admitted an event");
    ButtonEvent event{};
    Check(world.PopEvent(&event) == Ok && event.WidgetId == 1 &&
              event.Kind == ButtonEvent::Action::Activate &&
              world.PopEvent(&event) == Ok && event.WidgetId == 1 &&
              event.Kind == ButtonEvent::Action::ToggleExpanded &&
              world.PopEvent(&event) == Missing,
          "tree selection event was lost or duplicated");
    widgets[0].Identity = 0;
    Check(world.Submit(&frame) == Invalid &&
              Read(world).Info.Stamp == snapshot.Info.Stamp,
          "invalid tree identity replaced the current frame");
    widgets[0].Identity = 0x700000003ull;
    widgets[3].Value = {nullptr, 1};
    Check(world.Submit(&frame) == Invalid &&
              Read(world).Info.Stamp == snapshot.Info.Stamp,
          "invalid property value replaced the current frame");
}

void TestPresentationWidgetsKeepWindowState() {
    World world(WorldId, OwnerId);
    const WindowInput window{21, TextOf("Projects"), {},
        TextOf("Window/Projects"), true, WindowDockHint::Center};
    const WidgetInput widgets[]{
        {21, 1, Heading, TextOf("Select template"), true,
            TextOf("New project")},
        {21, 2, ToolbarButton, TextOf("Back")},
        {21, 3, Choice, TextOf("Custom configuration"), true,
            TextOf("Blank project"), 0, 0, true},
        {21, 4, Image, TextOf("Project preview"), true,
            TextOf("preview.png")},
        {21, 5, Option, TextOf("Render module"), true,
            TextOf("Needs window"), 0, 0, true},
    };
    const FrameInput frame{&window, 1, widgets, 5};
    Check(world.Submit(&frame) == Ok,
          "presentation widgets rejected");
    const auto first = Read(world);
    Check(first.Windows[0].Dock == WindowDockHint::Center &&
              first.Windows[0].Closable &&
              first.Widgets[0].Kind == Heading &&
              std::strcmp(first.Widgets[0].Value, "New project") == 0 &&
              first.Widgets[2].Selected &&
              first.Widgets[3].Kind == Image &&
              std::strcmp(first.Widgets[3].Value, "preview.png") == 0 &&
              first.Widgets[4].Kind == Option &&
              first.Widgets[4].Selected,
          "presentation frame changed window or widget state");
    Check(world.SubmitButton(first.Info.Stamp, 21, 1) == Invalid &&
              world.SubmitButton(first.Info.Stamp, 21, 2) == Ok &&
              world.SubmitButton(first.Info.Stamp, 21, 3) == Ok &&
              world.SubmitButton(first.Info.Stamp, 21, 4) == Invalid &&
              world.SubmitButton(first.Info.Stamp, 21, 5) == Ok,
          "presentation widget event admission is incorrect");
    ButtonEvent event{};
    Check(world.PopEvent(&event) == Ok && event.WidgetId == 2 &&
              world.PopEvent(&event) == Ok && event.WidgetId == 3 &&
              world.PopEvent(&event) == Ok && event.WidgetId == 5 &&
              world.PopEvent(&event) == Missing,
          "presentation widget events were not ordered");
    Check(world.Submit(&frame) == Ok &&
              Read(world).Info.Stamp == first.Info.Stamp,
          "unchanged presentation invalidated input stamp");
    auto invalid = widgets[0];
    invalid.Selected = true;
    const FrameInput invalidFrame{&window, 1, &invalid, 1};
    Check(world.Submit(&invalidFrame) == Invalid &&
              Read(world).Info.Stamp == first.Info.Stamp,
          "non-interactive heading accepted selected state");
    Check(world.SubmitWindowAction(first.Info.Stamp, 21,
              ButtonEvent::Action::CloseWindow) == Ok &&
              world.Submit(&frame) == Ok && !Read(world).Windows[0].Open,
          "content update reopened a closed workspace window");
}

void TestCapacityAndIdentity() {
    World world(WorldId, OwnerId);
    World second(WorldId, OwnerId);
    World nextGeneration(WorldId, {{5, 2}, 12});
    WindowInput window{1, TextOf("Many"), {0, 0, 1, 1}};
    std::array<WidgetInput, MaxWidgets> widgets{};
    for (std::uint32_t i = 0; i < MaxWidgets; ++i)
        widgets[i] = {1, i + 1, Button, TextOf("Go")};
    FrameInput frame{&window, 1, widgets.data(), MaxWidgets};
    Check(world.Submit(&frame) == Ok, "maximum widget frame rejected");
    const auto snapshot = Read(world);
    Check(snapshot.Widgets.size() == MaxWidgets &&
          second.SubmitButton(snapshot.Info.Stamp, 1, 1) == Invalid &&
          nextGeneration.SubmitButton(snapshot.Info.Stamp, 1, 1) == Invalid &&
          snapshot.Info.Stamp.World == WorldId &&
          snapshot.Info.Stamp.Owner == OwnerId,
          "foreign instance stamp admitted");
    frame.WidgetCount = MaxWidgets + 1;
    Check(world.Submit(&frame) == Full &&
          Read(world).Info.Stamp == snapshot.Info.Stamp,
          "over-capacity input changed frame");

    for (std::uint32_t i = 0; i < MaxEvents; ++i)
        Check(world.SubmitButton(snapshot.Info.Stamp, 1, i + 1) == Ok,
              "event queue under-admitted");
    Check(world.SubmitButton(snapshot.Info.Stamp, 1, 1) == Full,
          "event queue cap exceeded");
    ButtonEvent event{};
    for (std::uint32_t i = 0; i < MaxEvents; ++i)
        Check(world.PopEvent(&event) == Ok && event.WidgetId == i + 1,
              "event order changed at capacity");

    const auto oldStamp = snapshot.Info.Stamp;
    world.Reset();
    Check(world.SubmitButton(oldStamp, 1, 1) == Invalid &&
          world.PopEvent(&event) == Missing &&
          Read(world).Info.Stamp.Revision > oldStamp.Revision,
          "quiesce retained frame or events");
}

void TestWindowLifecycle() {
    World world(WorldId, OwnerId);
    char menu[] = "Window/Hierarchy";
    const WindowInput windows[]{
        {11, TextOf("Hierarchy"), {}, TextOf(menu), true,
            WindowDockHint::Left},
        {12, TextOf("Inspector"), {}, TextOf("Window/Inspector"), true,
            WindowDockHint::Right},
        {13, TextOf("Fixed"), {}},
    };
    const WidgetInput button{11, 1, Button, TextOf("Select")};
    const FrameInput frame{windows, 3, &button, 1};
    Check(world.Submit(&frame) == Ok, "window declarations rejected");
    menu[0] = 'X';
    const auto first = Read(world);
    Check(std::strcmp(first.Windows[0].MenuPath, "Window/Hierarchy") == 0 &&
              first.Windows[0].Closable && first.Windows[0].Open &&
              !first.Windows[0].Focused &&
              first.Windows[0].Dock == WindowDockHint::Left &&
              first.Windows[1].Dock == WindowDockHint::Right &&
              first.Windows[0].FocusSerial == 0 && first.Windows[2].Open &&
              !first.Windows[2].Closable,
          "window declaration was borrowed or visibility started closed");

    const auto stamp = first.Info.Stamp;
    Check(world.SubmitWindowAction(stamp, 11,
              ButtonEvent::Action::CloseWindow) == Ok,
          "close action rejected");
    const auto closed = Read(world);
    auto future = closed.Info.Stamp;
    ++future.Revision;
    auto otherInstance = stamp;
    ++otherInstance.Instance;
    Check(!closed.Windows[0].Open && !closed.Windows[0].Focused &&
              closed.Info.Stamp.Revision == stamp.Revision + 1 &&
              world.SubmitButton(closed.Info.Stamp, 11, 1) == Invalid &&
              world.SubmitWindowAction(future, 12,
                  ButtonEvent::Action::FocusWindow) == Invalid &&
              world.SubmitWindowAction(otherInstance, 12,
                  ButtonEvent::Action::FocusWindow) == Invalid &&
              world.SubmitWindowAction(closed.Info.Stamp, 13,
                  ButtonEvent::Action::CloseWindow) == Invalid &&
              world.SubmitWindowAction(closed.Info.Stamp, 99,
                  ButtonEvent::Action::FocusWindow) == Missing,
          "closed window or stale action remained interactive");
    ButtonEvent event{};
    Check(world.PopEvent(&event) == Ok && event.Stamp == stamp &&
              event.ResultStamp == closed.Info.Stamp &&
              event.WindowId == 11 && event.WidgetId == 0 &&
              event.Kind == ButtonEvent::Action::CloseWindow &&
              world.PopEvent(&event) == Missing,
          "close event was not stamped and queued once");

    Check(world.Submit(&frame) == Ok, "redeclaring a closed window failed");
    const auto redeclared = Read(world);
    Check(!redeclared.Windows[0].Open &&
              redeclared.Windows[0].MenuPathSize == 16,
          "frame replacement unexpectedly reopened window");
    Check(world.SubmitWindowAction(stamp, 11,
              ButtonEvent::Action::ReopenWindow) == Ok,
          "same-instance menu action was rejected after frame publication");
    const auto reopened = Read(world);
    Check(reopened.Windows[0].Open && reopened.Windows[0].Focused &&
              reopened.Windows[0].FocusSerial == 1 &&
              reopened.Info.Stamp.Revision == redeclared.Info.Stamp.Revision + 1 &&
              world.SubmitWindowAction(reopened.Info.Stamp, 11,
                  ButtonEvent::Action::ReopenWindow) == Invalid &&
              world.SubmitWindowAction(reopened.Info.Stamp, 11,
                  ButtonEvent::Action::Activate) == Invalid,
          "reopen did not establish unique visible focus");
    Check(world.SubmitWindowAction(reopened.Info.Stamp, 12,
              ButtonEvent::Action::FocusWindow) == Ok,
          "focus action rejected");
    const auto focused = Read(world);
    Check(!focused.Windows[0].Focused && focused.Windows[1].Focused &&
              focused.Windows[0].FocusSerial == 1 &&
              focused.Windows[1].FocusSerial == 2 &&
              world.SubmitButton(focused.Info.Stamp, 11, 1) == Ok,
          "focus did not transfer or reopen did not restore input");
    Check(world.PopEvent(&event) == Ok &&
              event.Kind == ButtonEvent::Action::ReopenWindow &&
              event.Stamp == stamp &&
              event.ResultStamp == reopened.Info.Stamp &&
              world.PopEvent(&event) == Ok &&
              event.Kind == ButtonEvent::Action::FocusWindow &&
              event.Stamp == reopened.Info.Stamp &&
              event.ResultStamp == focused.Info.Stamp &&
              world.PopEvent(&event) == Ok &&
              event.Kind == ButtonEvent::Action::Activate &&
              event.Stamp == focused.Info.Stamp &&
              event.ResultStamp == focused.Info.Stamp,
          "window and widget actions lost FIFO frame identity");

    Check(world.Submit(&frame) == Ok, "focus frame refresh failed");
    const auto refreshed = Read(world);
    Check(refreshed.Windows[1].Focused &&
              refreshed.Windows[1].FocusSerial == 2,
          "frame publication replayed focus action");
    Check(world.SubmitWindowAction(refreshed.Info.Stamp, 12,
              ButtonEvent::Action::FocusWindow) == Ok,
          "repeated focus request rejected");
    const auto refocused = Read(world);
    Check(refocused.Windows[1].Focused &&
              refocused.Windows[1].FocusSerial == 3,
          "explicit same-window focus did not advance action serial");
    Check(world.PopEvent(&event) == Ok &&
              event.ResultStamp == refocused.Info.Stamp &&
              event.Kind == ButtonEvent::Action::FocusWindow,
          "repeated focus event lost current stamp");

    WindowInput invalid{20, TextOf("Trap"), {}, {}, true};
    const FrameInput invalidFrame{&invalid, 1, nullptr, 0};
    Check(world.Submit(&invalidFrame) == Invalid &&
              Read(world).Info.Stamp == refocused.Info.Stamp,
          "unreopenable closable window replaced current frame");
    invalid = {20, TextOf("Trap"), {}, TextOf("Window/Trap"), true,
               static_cast<WindowDockHint>(99)};
    Check(world.Submit(&invalidFrame) == Invalid &&
              Read(world).Info.Stamp == refocused.Info.Stamp,
          "invalid dock hint replaced current frame");
}

void TestViewportWindowDeclarations() {
    World world(WorldId, OwnerId);
    WindowInput windows[]{
        {11, TextOf("World"), {}, TextOf("Window/World"), true,
            WindowDockHint::Center, WindowContentKind::Viewport, 2},
        {12, TextOf("Game"), {}, TextOf("Window/Game"), true,
            WindowDockHint::Center, WindowContentKind::Viewport, 1},
    };
    FrameInput frame{windows, 2};
    Check(world.Submit(&frame) == Ok, "two distinct viewports were rejected");
    const auto published = Read(world);
    Check(published.Windows.size() == 2 && published.Widgets.empty() &&
          published.Windows[0].Content == WindowContentKind::Viewport &&
          published.Windows[0].ViewIdentity == 2 &&
          published.Windows[1].ViewIdentity == 1,
          "viewport kind or identity was not copied into the snapshot");

    const auto unchanged = [&] {
        return Read(world).Info.Stamp == published.Info.Stamp;
    };
    windows[1].ViewIdentity = 2;
    Check(world.Submit(&frame) == Invalid && unchanged(),
          "duplicate viewport identity replaced the published frame");
    windows[1].ViewIdentity = 0;
    Check(world.Submit(&frame) == Invalid && unchanged(),
          "zero viewport identity replaced the published frame");
    windows[1].ViewIdentity = 3;
    Check(world.Submit(&frame) == Invalid && unchanged(),
          "unsupported viewport identity replaced the published frame");
    windows[1].ViewIdentity = 1;
    windows[1].Content = static_cast<WindowContentKind>(99);
    Check(world.Submit(&frame) == Invalid && unchanged(),
          "unknown window content kind replaced the published frame");
    windows[1].Content = WindowContentKind::Widgets;
    Check(world.Submit(&frame) == Invalid && unchanged(),
          "widgets window retained a viewport identity");
    windows[1].ViewIdentity = 0;
    WidgetInput widget{11, 1, Text, TextOf("Invalid")};
    frame.Widgets = &widget;
    frame.WidgetCount = 1;
    Check(world.Submit(&frame) == Invalid && unchanged(),
          "viewport window accepted a widget");

    frame.Widgets = nullptr;
    frame.WidgetCount = 0;
    windows[1].Content = WindowContentKind::Viewport;
    windows[1].ViewIdentity = 1;
    Check(world.SubmitWindowAction(published.Info.Stamp, 11,
              ButtonEvent::Action::CloseWindow) == Ok &&
          world.Submit(&frame) == Ok && !Read(world).Windows[0].Open,
          "viewport frame refresh lost close state");
}

void TestVec3Edit() {
    World world(WorldId, OwnerId);
    const WindowInput window{7, TextOf("Inspector")};
    WidgetInput widgets[]{
        {.WindowId = 7, .Id = 1, .Kind = Vec3,
         .Content = TextOf("Position"), .Numeric = {1.f, 2.f, 3.f},
         .TargetLow = 0x0000000300000004ull,
         .TargetHigh = 0x0000000100000002ull},
        {.WindowId = 7, .Id = 2, .Kind = Vec3,
         .Content = TextOf("Scale"), .Enabled = false,
         .Numeric = {1.f, 1.f, 1.f}},
    };
    const FrameInput frame{&window, 1, widgets, 2};
    Check(world.Submit(&frame) == Ok, "Vec3 frame rejected");
    widgets[0].Numeric = {99.f, 99.f, 99.f};
    widgets[0].TargetLow = 99;
    const auto first = Read(world);
    Check(first.Widgets[0].Numeric.X == 1.f &&
          first.Widgets[0].TargetLow == 0x0000000300000004ull &&
          first.Widgets[0].TargetHigh == 0x0000000100000002ull,
          "Vec3 snapshot retained borrowed input");
    const auto stamp = first.Info.Stamp;
    const Vec3Value value{4.f, 5.f, 6.f};
    Check(world.SubmitVec3(stamp, 7, 1, value) == Ok &&
          world.SubmitVec3(stamp, 7, 2, value) == Invalid &&
          world.SubmitVec3(stamp, 7, 99, value) == Missing &&
          world.SubmitVec3(stamp, 7, 1,
              {std::numeric_limits<float>::quiet_NaN(), 0, 0}) == Invalid,
          "Vec3 admission accepted invalid target or value");
    ButtonEvent event{};
    Check(world.PopEvent(&event) == Ok &&
          event.Kind == ButtonEvent::Action::EditVec3 &&
          event.Stamp == stamp && event.ResultStamp == stamp &&
          event.Numeric.X == 4.f && event.Numeric.Y == 5.f &&
          event.Numeric.Z == 6.f &&
          event.TargetLow == 0x0000000300000004ull &&
          event.TargetHigh == 0x0000000100000002ull &&
          world.PopEvent(&event) == Missing,
          "Vec3 edit lost copied numeric value or full target identity");
    widgets[0].Numeric = {1.f, 2.f, 3.f};
    Check(world.Submit(&frame) == Ok &&
          world.SubmitVec3(stamp, 7, 1, value) == Invalid,
          "stale Vec3 edit escaped current-frame admission");
    auto invalid = widgets[0];
    invalid.Numeric.X = std::numeric_limits<float>::infinity();
    const FrameInput badFrame{&window, 1, &invalid, 1};
    const auto current = Read(world).Info.Stamp;
    Check(world.Submit(&badFrame) == Invalid &&
          Read(world).Info.Stamp == current,
          "non-finite Vec3 declaration replaced current frame");
    world.Reset();
    Check(world.SubmitVec3(current, 7, 1, value) == Invalid,
          "retired Vec3 target accepted an edit");
}

void TestGizmoEdit() {
    World world(WorldId, OwnerId);
    GizmoInput gizmo{};
    gizmo.Enabled = true;
    gizmo.ViewIdentity = 2;
    gizmo.TargetLow = 0x0000000300000004ull;
    gizmo.TargetHigh = 0x0000000100000002ull;
    gizmo.WorldPosition = {1.f, 2.f, 3.f};
    gizmo.Position = {4.f, 5.f, 6.f};
    gizmo.RotationDegrees = {7.f, 8.f, 9.f};
    gizmo.Scale = {1.f, 2.f, 3.f};
    for (std::uint32_t axis = 0; axis < 3; ++axis) {
        gizmo.PositionAxisWorld[axis * 3 + axis] = 1.f;
        gizmo.RotationAxisWorld[axis * 3 + axis] = 1.f;
        gizmo.ScaleAxisWorld[axis * 3 + axis] = 1.f;
    }
    for (std::uint32_t axis = 0; axis < 4; ++axis)
        gizmo.ClipFromWorld[axis * 4 + axis] = 1.f;
    FrameInput frame{nullptr, 0, nullptr, 0, gizmo};
    Check(world.Submit(&frame) == Ok, "Gizmo-only frame rejected");
    frame.Gizmo.Position.X = 100.f;
    frame.Gizmo.PositionAxisWorld[0] = 100.f;
    const auto first = Read(world);
    Check(first.Info.Gizmo.Enabled &&
          first.Info.Gizmo.ViewIdentity == 2 &&
          first.Info.Gizmo.Position.X == 4.f &&
          first.Info.Gizmo.PositionAxisWorld[0] == 1.f &&
          first.Info.Gizmo.TargetLow == gizmo.TargetLow &&
          first.Info.Gizmo.TargetHigh == gizmo.TargetHigh,
          "Gizmo snapshot retained caller state");

    const auto stamp = first.Info.Stamp;
    const Vec3Value value{10.f, 20.f, 30.f};
    Check(world.SubmitGizmoVec3(stamp, gizmo.TargetLow, gizmo.TargetHigh,
              1, 0, value) == Ok &&
          world.SubmitGizmoVec3(stamp, gizmo.TargetLow, gizmo.TargetHigh,
              2, 1, value) == Ok &&
          world.SubmitGizmoVec3(stamp, gizmo.TargetLow, gizmo.TargetHigh,
              3, 2, value) == Ok &&
          world.SubmitGizmoVec3(stamp, 1, gizmo.TargetHigh, 1, 0, value) == Invalid &&
          world.SubmitGizmoVec3(stamp, gizmo.TargetLow, 1, 1, 0, value) == Invalid &&
          world.SubmitGizmoVec3(stamp, gizmo.TargetLow, gizmo.TargetHigh,
              0, 0, value) == Invalid &&
          world.SubmitGizmoVec3(stamp, gizmo.TargetLow, gizmo.TargetHigh,
              4, 0, value) == Invalid &&
          world.SubmitGizmoVec3(stamp, gizmo.TargetLow, gizmo.TargetHigh,
              1, 3, value) == Invalid &&
          world.SubmitGizmoVec3(stamp, gizmo.TargetLow, gizmo.TargetHigh,
              1, 0, {NAN, 0, 0}) == Invalid,
          "Gizmo input admission accepted an invalid edit");
    ButtonEvent event{};
    for (std::uint32_t operation = 1; operation <= 3; ++operation) {
        Check(world.PopEvent(&event) == Ok &&
              event.Kind == ButtonEvent::Action::EditGizmoVec3 &&
              event.Stamp == stamp && event.ResultStamp == stamp &&
              event.WindowId == 0 && event.WidgetId == 0 &&
              event.TargetLow == gizmo.TargetLow &&
              event.TargetHigh == gizmo.TargetHigh &&
              event.Numeric.X == value.X && event.Numeric.Y == value.Y &&
              event.Numeric.Z == value.Z &&
              event.GizmoOperation == operation &&
              event.GizmoAxis == operation - 1,
              "Gizmo event lost its frame, target, operation or value");
    }
    Check(world.PopEvent(&event) == Missing,
          "Rejected Gizmo input produced an event");

    for (std::uint32_t count = 0; count < MaxEvents; ++count)
        Check(world.SubmitGizmoVec3(stamp, gizmo.TargetLow, gizmo.TargetHigh,
                  1, 0, value) == Ok,
              "Gizmo event queue filled early");
    Check(world.SubmitGizmoVec3(stamp, gizmo.TargetLow, gizmo.TargetHigh,
              1, 0, value) == Full,
          "Gizmo event queue exceeded its bound");
    for (std::uint32_t count = 0; count < MaxEvents; ++count)
        Check(world.PopEvent(&event) == Ok,
              "Gizmo queue did not drain");

    FrameInput invalid{nullptr, 0, nullptr, 0, gizmo};
    invalid.Gizmo.PositionAxisWorld[0] = 0.f;
    Check(world.Submit(&invalid) == Invalid &&
          Read(world).Info.Stamp == stamp,
          "Degenerate Gizmo basis replaced current frame");
    invalid.Gizmo = gizmo;
    invalid.Gizmo.RotationAxisWorld[4] = INFINITY;
    Check(world.Submit(&invalid) == Invalid &&
          Read(world).Info.Stamp == stamp,
          "Non-finite rotation basis replaced current frame");
    invalid.Gizmo = gizmo;
    invalid.Gizmo.ScaleAxisWorld[8] = 0.f;
    Check(world.Submit(&invalid) == Invalid &&
          Read(world).Info.Stamp == stamp,
          "Degenerate scale basis replaced current frame");
    invalid.Gizmo = gizmo;
    invalid.Gizmo.ClipFromWorld[0] = NAN;
    Check(world.Submit(&invalid) == Invalid &&
          Read(world).Info.Stamp == stamp,
          "Non-finite camera matrix replaced current frame");
    invalid.Gizmo = gizmo;
    invalid.Gizmo.ViewIdentity = 1;
    Check(world.Submit(&invalid) == Invalid &&
          Read(world).Info.Stamp == stamp,
          "Game-view Gizmo replaced current frame");
    invalid.Gizmo = gizmo;
    invalid.Gizmo.TargetHigh = 0;
    Check(world.Submit(&invalid) == Invalid &&
          Read(world).Info.Stamp == stamp,
          "Targetless Gizmo replaced current frame");

    frame.Gizmo = gizmo;
    Check(world.Submit(&frame) == Ok &&
          world.SubmitGizmoVec3(stamp, gizmo.TargetLow, gizmo.TargetHigh,
              1, 0, value) == Invalid,
          "Gizmo accepted a stale frame stamp");
    frame.Gizmo = {};
    Check(world.Submit(&frame) == Ok &&
          !Read(world).Info.Gizmo.Enabled &&
          world.SubmitGizmoVec3(Read(world).Info.Stamp,
              gizmo.TargetLow, gizmo.TargetHigh, 1, 0, value) == Invalid,
          "Disabled Gizmo retained an edit target");
    frame.Gizmo = gizmo;
    Check(world.Submit(&frame) == Ok,
          "Gizmo re-publication rejected");
    const auto retiredStamp = Read(world).Info.Stamp;
    world.Reset();
    Check(!Read(world).Info.Gizmo.Enabled &&
          world.SubmitGizmoVec3(retiredStamp, gizmo.TargetLow,
              gizmo.TargetHigh, 1, 0, value) == Invalid,
          "Retired Gizmo accepted an edit");
}

void TestSharedControlsAndQuiesce() {
    auto author = SharedWorld(WorldId, OwnerId);
    auto snapshot = SharedWorld(WorldId, OwnerId);
    auto input = SharedWorld(WorldId, OwnerId);
    auto nextWorld = SharedWorld({7, 4}, OwnerId);
    auto nextGeneration = SharedWorld(WorldId, {{5, 2}, 12});
    Check(author == snapshot && author == input &&
          author != nextWorld && author != nextGeneration,
          "controls did not share one generation-scoped World");

    WindowInput window{40, TextOf("Script"), {0, 0, 100, 100}};
    WidgetInput button{40, 9, Button, TextOf("Run")};
    FrameInput frame{&window, 1, &button, 1};
    Check(author->Submit(&frame) == Ok,
          "author failed to publish shared frame");
    auto seen = Read(*snapshot);
    Check(seen.Widgets.size() == 1 && seen.Widgets[0].Id == 9 &&
          input->SubmitButton(seen.Info.Stamp, 40, 9) == Ok,
          "snapshot or input did not observe shared frame");
    ButtonEvent event{};
    Check(author->PopEvent(&event) == Ok && event.WidgetId == 9,
          "author did not receive shared input event");

    std::weak_ptr<World> previous = author;
    snapshot.reset();
    snapshot = SharedWorld(WorldId, OwnerId);
    Check(snapshot == author &&
          Read(*snapshot).Info.Stamp == seen.Info.Stamp &&
          input->SubmitButton(seen.Info.Stamp, 40, 9) == Ok &&
          author->PopEvent(&event) == Ok,
          "releasing one control reset a live shared frame");

    snapshot->Reset();
    const auto retired = Read(*author).Info.Stamp;
    author->Reset();
    input->Reset();
    Check(retired.Revision == seen.Info.Stamp.Revision + 1 &&
          Read(*snapshot).Info.Stamp == retired &&
          author->Submit(&frame) == Invalid &&
          input->SubmitButton(seen.Info.Stamp, 40, 9) == Invalid,
          "quiesce did not retire shared state once");

    author.reset();
    snapshot.reset();
    input.reset();
    Check(previous.expired(), "shared state outlived all controls");
    auto fresh = SharedWorld(WorldId, OwnerId);
    Check(Read(*fresh).Info.Stamp.Instance != retired.Instance,
          "recreated control reused retired instance identity");
}

void TestTypedProperties() {
    World world(WorldId, OwnerId);
    WindowInput window{11, TextOf("Inspector"), {0, 0, 320, 600}};
    window.Layout = WindowLayout::Inspector;
    WidgetInput widgets[]{
        {11, 1, PropertyWidgetForValue(PropertyValueType::Float,"0.125"), TextOf("Weight"), true, TextOf("0.125")},
        {11, 2, PropertyWidgetForValue(PropertyValueType::UInt32,"4294967295"), TextOf("Count"), true, TextOf("4294967295")},
        {11, 3, PropertyWidgetForValue(PropertyValueType::UInt64,"18446744073709551615"), TextOf("Reference ID"), true, TextOf("18446744073709551615")},
        {11, 4, PropertyWidgetForValue(PropertyValueType::Boolean,"Yes"), TextOf("Enabled"), true, TextOf("Yes")},
        {11, 5, PropertyWidgetForValue(PropertyValueType::Float3,"1, -2, 3"), TextOf("Offset"), true, TextOf("1, -2, 3")},
        {11, 6, Section, TextOf("Authoring")},
        {11, 7, Checkbox, TextOf("Marker")},
        {11, 8, PropertyWidgetForValue(PropertyValueType::Text,""), TextOf("Notes"), true, TextOf("")},
    };
    widgets[5].Expanded = false;
    for (auto& widget : widgets) {
        if (widget.Kind == Section) continue;
        widget.TargetLow = 0x123400000005ull;
        widget.TargetHigh = 0x567800000009ull;
    }
    const FrameInput frame{&window, 1, widgets, 8};
    Check(world.Submit(&frame) == Ok, "typed Inspector frame rejected");
    const auto baseline = Read(world);
    Check(baseline.Windows[0].Layout == WindowLayout::Inspector &&
          !baseline.Widgets[5].Expanded, "Inspector layout/section state not copied");
    EditorValue parsed;
    Check(ParseEditorValue(UInt64Field, baseline.Widgets[2].Value, parsed) &&
          parsed.Unsigned64 == std::numeric_limits<std::uint64_t>::max(),
          "uint64 property lost precision");
    ButtonEvent emptyText;
    Check(baseline.Widgets[7].Kind==TextField && baseline.Widgets[7].ValueSize==0 &&
          world.SubmitText(baseline.Info.Stamp,11,8,TextOf(""))==Ok &&
          world.PopEvent(&emptyText)==Ok && emptyText.Kind==ButtonEvent::Action::EditText &&
          emptyText.TextSize==0 && emptyText.TargetLow==widgets[7].TargetLow &&
          emptyText.TargetHigh==widgets[7].TargetHigh,
          "a legal empty text value became a readonly fallback or lost its edit target");
    Check(PropertyWidgetForValue(PropertyValueType::Int32,"-2147483648")==TextField &&
          PropertyWidgetForValue(PropertyValueType::Int32,"2147483648")==Property &&
          PropertyValueIssue(PropertyValueType::Int32,"2147483648")!=
              PropertyValueIssue(PropertyValueType::Unknown,"2147483648"),
          "signed input or unknown/invalid distinction was lost");
    const auto vectorControl=PropertyControlFor(PropertyValueType::Float3);
    const auto colorControl=PropertyControlFor(PropertyValueType::Float3,PropertyPresentation::LinearRgb);
    Check(vectorControl.Kind==VectorField && colorControl.Kind==Property && !colorControl.Writable &&
          colorControl.ReadOnlyVisual==WidgetVisual::LinearRgb &&
          ValidWidgetVisual(Property,colorControl.ReadOnlyVisual,"2, 0.5, 0") &&
          PropertyControlFor(PropertyValueType::Float,PropertyPresentation::LinearRgb).ReadOnlyVisual==WidgetVisual::Default &&
          PropertyControlFor(PropertyValueType::UInt64).ReadOnlyVisual==WidgetVisual::Default,
          "a presentation hint reinterpreted a vector/scalar or rounded an integer");
    const char* accepted[]{"-1.25", "42", "18446744073709551614", "No", "4, 5, -6"};
    for (unsigned i = 0; i < 5; ++i)
        Check(world.SubmitText(baseline.Info.Stamp, 11, i + 1, TextOf(accepted[i])) == Ok,
              "typed edit rejected");
    ButtonEvent event;
    for (unsigned i = 0; i < 5; ++i)
        Check(world.PopEvent(&event) == Ok && event.WidgetId == i + 1 &&
              event.Kind == ButtonEvent::Action::EditText &&
              event.TargetLow == widgets[i].TargetLow &&
              event.TargetHigh == widgets[i].TargetHigh &&
              std::strcmp(event.Text, accepted[i]) == 0,
              "typed edit lost full target or copied value");
    const char* rejected[]{"nan", "4294967296", "18446744073709551616", "maybe", "1, 2"};
    for (unsigned i = 0; i < 5; ++i) {
        Check(world.SubmitText(baseline.Info.Stamp, 11, i + 1, TextOf(rejected[i])) == Invalid,
              "malformed typed edit admitted");
        auto old = widgets[i].Value;
        widgets[i].Value = TextOf(rejected[i]);
        Check(world.Submit(&frame) == Invalid && Read(world).Info.Stamp == baseline.Info.Stamp,
              "malformed typed publication changed current frame");
        widgets[i].Value = old;
    }
    Check(world.PopEvent(&event) == Missing &&
          world.SubmitButton(baseline.Info.Stamp, 11, 7) == Ok &&
          world.PopEvent(&event) == Ok && event.TargetHigh == widgets[6].TargetHigh,
          "marker checkbox did not retain target identity");
    widgets[0].Enabled = false;
    Check(world.Submit(&frame) == Ok &&
          world.SubmitText(baseline.Info.Stamp, 11, 1, TextOf("2")) == Invalid &&
          world.SubmitText(Read(world).Info.Stamp, 11, 1, TextOf("2")) == Invalid,
          "stale or readonly typed field accepted an edit");
    const auto beforeLayout = Read(world).Info.Stamp;
    window.Layout = WindowLayout::Settings;
    Check(world.Submit(&frame) == Ok && Read(world).Windows[0].Layout == WindowLayout::Settings,
          "categorized Settings layout was rejected or lost");
    const auto settingsStamp = Read(world).Info.Stamp;
    window.Layout = static_cast<WindowLayout>(5);
    Check(world.Submit(&frame) == Invalid && Read(world).Info.Stamp == settingsStamp,
          "unknown Settings layout changed the published snapshot");
    window.Layout = WindowLayout::Flow;
    Check(world.Submit(&frame) == Ok && Read(world).Info.Stamp != beforeLayout,
          "changing layout did not invalidate the old snapshot");
}

void TestNestedResourceProperties() {
    World world(WorldId, OwnerId);
    WindowInput window{11, TextOf("Inspector"), {0, 0, 320, 600}};
    window.Layout = WindowLayout::Inspector;
    char resource[] = "Mesh";
    WidgetInput widgets[]{
        {11, 1, Section, TextOf("Renderer")},
        {11, 2, ResourceReference, TextOf(resource), false},
        {11, 3, Section, TextOf("Material")},
        {11, 4, Property, TextOf("Shader"), true, TextOf("StandardPbr")},
    };
    widgets[2].Depth = widgets[3].Depth = 2;
    widgets[2].Expanded = false;
    const FrameInput input{&window, 1, widgets, 4};
    Check(world.Submit(&input) == Ok, "nested read-only resource properties accepted");
    resource[0] = 'X';
    const auto snapshot = Read(world);
    Check(std::strcmp(snapshot.Widgets[1].Content, "Mesh") == 0 && snapshot.Widgets[2].Depth == 2 &&
        !snapshot.Widgets[2].Expanded && snapshot.Widgets[3].Depth == 2, "nested resource fields copied with depth and collapse default");
    Check(world.SubmitButton(snapshot.Info.Stamp, 11, 2) == Invalid,
        "read-only resource row cannot become an author mutation");
    widgets[3].Depth = 9;
    Check(world.Submit(&input) == Invalid && Read(world).Info.Stamp == snapshot.Info.Stamp,
        "oversized presentation depth preserves published frame");
}

void TestCopiedPresentation() {
    World world(WorldId,OwnerId);
    WindowInput window{11,TextOf("Inspector"),{0,0,400,600}};
    WidgetInput widgets[3]{{11,1,Section,TextOf("Renderer"),true,TextOf("资源")},
        {11,2,ResourceReference,TextOf("Mesh"),false,TextOf("Model.fbx#Mesh")},
        {11,3,Property,TextOf("颜色"),false,TextOf("1, 0.5, 0.2, 1")}};
    widgets[1].Visual=WidgetVisual::ResourceMain;
    widgets[1].AssetPreview={17,11,{5,2},WorldId,1,0,{-.7071067812f,0,0,.7071067812f}};
    widgets[2].Visual=WidgetVisual::LinearRgba;
    const FrameInput input{&window,1,widgets,3};
    Check(world.Submit(&input)==Ok,"copied asset preview and color control accepted");
    const auto snapshot=Read(world);
    Check(snapshot.Widgets[1].Visual==WidgetVisual::ResourceMain && snapshot.Widgets[1].AssetPreview==widgets[1].AssetPreview &&
        snapshot.Widgets[2].Visual==WidgetVisual::LinearRgba,"presentation metadata survives owned snapshot copy");
    widgets[2].Value=TextOf("nan, 0, 0, 1");
    Check(world.Submit(&input)==Invalid && Read(world).Info.Stamp==snapshot.Info.Stamp,"nonfinite color leaves accepted frame unchanged");
    widgets[2].Value=TextOf("1, 0, 0, 1");widgets[2].Visual=WidgetVisual::ResourceField;
    Check(world.Submit(&input)==Invalid,"resource visual rejected on a scalar property");
    widgets[2].Visual=WidgetVisual::LinearRgba;widgets[1].AssetPreview.Kind=3;
    Check(world.Submit(&input)==Invalid,"unknown source preview kind rejected");
    widgets[1].AssetPreview.Kind=1;widgets[1].AssetPreview.Orientation={0,0,0,0};
    Check(world.Submit(&input)==Invalid,"invalid preview basis rejected");
    widgets[1].AssetPreview.Orientation={0,0,0,1};widgets[1].AssetPreview.World={};
    Check(world.Submit(&input)==Invalid,"source preview requires a complete World identity");
    Check(world.SubmitButton(snapshot.Info.Stamp,11,3)==Invalid,"readonly control cannot publish an author event");
}

void TestAuthorRevealLifecycle() {
    World world(WorldId,OwnerId);
    WindowInput window{11,TextOf("Material"),{},TextOf("Window/Material"),true};
    window.InitiallyOpen=false;
    FrameInput frame{&window,1,nullptr,0};
    Check(world.Submit(&frame)==Ok && !Read(world).Windows[0].Open,"material starts closed");
    window.RevealSerial=1;
    Check(world.Submit(&frame)==Ok,"first reveal accepted");
    auto opened=Read(world);
    Check(opened.Windows.size()==1 && opened.Windows[0].Open && opened.Windows[0].Focused && opened.Windows[0].FocusSerial==1,
        "reveal opens one stable panel");
    Check(world.SubmitWindowAction(opened.Info.Stamp,11,ButtonEvent::Action::CloseWindow)==Ok,"material can be closed");
    Check(world.Submit(&frame)==Ok && !Read(world).Windows[0].Open,"same reveal must respect user close");
    window.RevealSerial=2;
    Check(world.Submit(&frame)==Ok && Read(world).Windows.size()==1 && Read(world).Windows[0].Open && Read(world).Windows[0].FocusSerial==2,
        "new target reuses and reveals the existing panel");
    Check(world.SubmitWindowAction(Read(world).Info.Stamp,11,ButtonEvent::Action::FocusWindow)==Ok,"explicit focus accepted");
    window.RevealSerial=3;
    Check(world.Submit(&frame)==Ok && Read(world).Windows[0].FocusSerial==4,"author and input share one focus serial");
    const auto stable=Read(world).Info.Stamp;
    Check(world.Submit(&frame)==Ok && Read(world).Info.Stamp==stable,"repeated target does not replay focus");
    Check(world.SubmitWindowAction(stable,11,ButtonEvent::Action::CloseWindow)==Ok,"close before author replacement");
    window.RevealOwner={{9,1},2};window.RevealSerial=0;
    Check(world.Submit(&frame)==Ok && !Read(world).Windows[0].Open,"new author does not force a closed panel open");
    window.RevealSerial=1;
    Check(world.Submit(&frame)==Ok && Read(world).Windows[0].Open && Read(world).Windows[0].FocusSerial==5,
        "one request from replacement author must reopen the panel");
    window.ContentIdentity=77;
    Check(world.Submit(&frame)==Ok && Read(world).Windows[0].ContentIdentity==77,"content identity crosses snapshot boundary");
}

void TestCompactDeclaredRows() {
    World world(WorldId,OwnerId);
    WindowInput window{11,TextOf("Material"),{0,0,400,600}};
    char help[]="Bound image; address unavailable";
    WidgetInput widgets[]{
        {11,1,ResourceReference,TextOf("0"),true,TextOf("Body")},
        {11,2,Property,TextOf("Roughness"),false,TextOf("0.6")},
        {11,3,Property,TextOf("Emissive"),false,TextOf("2.4, 0.1, 0.05")},
    };
    widgets[0].Visual=WidgetVisual::ResourceCompact;
    widgets[1].Visual=WidgetVisual::Number;widgets[1].Row={LeadingSlot::Bound,true,0,1};widgets[1].Help=TextOf(help);
    widgets[2].Visual=WidgetVisual::LinearRgbBar;
    FrameInput input{&window,1,widgets,3};
    Check(world.Submit(&input)==Ok,"declared slot/range/HDR rows accepted");
    auto accepted=Read(world);help[0]='X';
    Check(accepted.Widgets[1].Row==widgets[1].Row && std::strcmp(accepted.Widgets[1].Help,"Bound image; address unavailable")==0,
        "row hints and help copied into snapshot");
    Check(world.SubmitButton(accepted.Info.Stamp,11,1)==Ok,"enabled resource reference supports navigation");
    ButtonEvent event;Check(world.PopEvent(&event)==Ok && event.Kind==ButtonEvent::Action::Activate && event.WidgetId==1,
        "resource navigation carries accepted frame target");
    Check(world.SubmitText(accepted.Info.Stamp,11,1,TextOf("Other"))==Invalid &&
        world.SubmitButton(accepted.Info.Stamp,11,3)==Invalid,"navigation and color display cannot grant author writes");
    widgets[1].Row.Maximum=widgets[1].Row.Minimum;
    Check(world.Submit(&input)==Invalid && Read(world).Info.Stamp==accepted.Info.Stamp,"invalid range preserves published frame");
    widgets[1].Row.Maximum=1;widgets[1].Row.Slot=static_cast<LeadingSlot>(99);
    Check(world.Submit(&input)==Invalid,"unknown leading slot rejected");
    widgets[1].Row.Slot=LeadingSlot::Bound;widgets[1].Help={nullptr,1};
    Check(world.Submit(&input)==Invalid,"nonempty help requires valid copied storage");
    widgets[1].Help={};widgets[0].Enabled=false;
    Check(world.Submit(&input)==Ok && world.SubmitButton(Read(world).Info.Stamp,11,1)==Invalid,"disabled resource navigation stays unavailable");
}

}  // namespace

int main() {
    TestFrameCopiesAndEvents();
    TestEventQueueWrapAndRefusal();
    TestBoundedSubmissionScratch();
    TestConcurrentSubmissionCopies();
    TestUnchangedFrameKeepsInputStamp();
    TestTransactionalValidation();
    TestDisabledButton();
    TestHierarchySceneControls();
    TestStructuredEntityPanels();
    TestPresentationWidgetsKeepWindowState();
    TestCapacityAndIdentity();
    TestWindowLifecycle();
    TestViewportWindowDeclarations();
    TestVec3Edit();
    TestGizmoEdit();
    TestSharedControlsAndQuiesce();
    TestTypedProperties();
    TestNestedResourceProperties();
    TestCopiedPresentation();
    TestCompactDeclaredRows();
    TestAuthorRevealLifecycle();
}
