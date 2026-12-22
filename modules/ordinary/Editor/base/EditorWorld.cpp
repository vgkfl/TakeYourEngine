#include "EditorWorld.hpp"
#include <Editor/include/Support/tye/editor/EditorValue.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <iterator>
#include <limits>
#include <memory>
#include <stdexcept>
#include <vector>

namespace tye::editor {
namespace {

std::atomic<std::uint64_t> NextInstance{1};

struct SharedEntry final {
    WorldHandle WorldId{};
    ModuleGenerationOwner Owner{};
    std::weak_ptr<World> State;
};

std::mutex SharedWorldsMutex;
std::vector<SharedEntry> SharedWorlds;

bool ValidText(TextInput text, bool required) noexcept {
    if (text.Size > MaxTextBytes || (required && !text.Size) ||
        (text.Size && !text.Bytes)) return false;
    for (std::uint32_t i = 0; i < text.Size; ++i)
        if (text.Bytes[i] == '\0') return false;
    return true;
}

void CopyText(char (&destination)[MaxTextBytes + 1],
              TextInput source) noexcept {
    if (source.Size) std::memcpy(destination, source.Bytes, source.Size);
    destination[source.Size] = '\0';
}

bool ValidRect(Rect rect) noexcept {
    constexpr float Limit = 1'000'000.f;
    return std::isfinite(rect.X) && std::abs(rect.X) <= Limit &&
           std::isfinite(rect.Y) && std::abs(rect.Y) <= Limit &&
           std::isfinite(rect.Width) && rect.Width >= 0 &&
           rect.Width <= Limit && std::isfinite(rect.Height) &&
           rect.Height >= 0 && rect.Height <= Limit;
}

bool ValidVec3(Vec3Value value) noexcept {
    return std::isfinite(value.X) && std::isfinite(value.Y) &&
           std::isfinite(value.Z);
}

bool SameRect(Rect left, Rect right) noexcept {
    return left.X == right.X && left.Y == right.Y &&
           left.Width == right.Width && left.Height == right.Height;
}

bool SameVec3(Vec3Value left, Vec3Value right) noexcept {
    return left.X == right.X && left.Y == right.Y && left.Z == right.Z;
}

bool SameWindow(const WindowSnapshot& left,
                const WindowSnapshot& right) noexcept {
    return left.Id == right.Id && left.TitleSize == right.TitleSize &&
           std::memcmp(left.Title, right.Title, left.TitleSize) == 0 &&
           SameRect(left.Bounds, right.Bounds) &&
           left.MenuPathSize == right.MenuPathSize &&
           std::memcmp(left.MenuPath, right.MenuPath, left.MenuPathSize) == 0 &&
           left.Closable == right.Closable && left.Open == right.Open &&
           left.Focused == right.Focused &&
           left.FocusSerial == right.FocusSerial && left.Dock == right.Dock &&
           left.Content == right.Content &&
           left.ViewIdentity == right.ViewIdentity &&
           left.Lockable == right.Lockable &&
           left.LockEnabled == right.LockEnabled && left.Locked == right.Locked &&
           left.Presentation == right.Presentation &&
           left.MinWidth == right.MinWidth && left.MinHeight == right.MinHeight &&
           left.Layout == right.Layout && left.RevealSerial == right.RevealSerial &&
           left.RevealOwner == right.RevealOwner && left.ContentIdentity == right.ContentIdentity &&
           left.Binding == right.Binding;
}

bool SameWidget(const WidgetSnapshot& left,
                const WidgetSnapshot& right) noexcept {
    return left.WindowId == right.WindowId && left.Id == right.Id &&
           left.Kind == right.Kind && left.ContentSize == right.ContentSize &&
           std::memcmp(left.Content, right.Content, left.ContentSize) == 0 &&
           left.Enabled == right.Enabled && left.ValueSize == right.ValueSize &&
           std::memcmp(left.Value, right.Value, left.ValueSize) == 0 &&
           left.Identity == right.Identity && left.Depth == right.Depth &&
           left.Selected == right.Selected &&
           left.HasChildren == right.HasChildren &&
           left.Expanded == right.Expanded &&
           SameVec3(left.Numeric, right.Numeric) &&
           left.TargetLow == right.TargetLow &&
           left.TargetHigh == right.TargetHigh && left.SceneFlags == right.SceneFlags &&
           left.DragKind==right.DragKind && left.DropKinds==right.DropKinds &&
           left.DragLow==right.DragLow && left.DragHigh==right.DragHigh &&
           left.Visual==right.Visual && left.Icon==right.Icon && left.AssetPreview==right.AssetPreview &&
           left.Row==right.Row && left.HelpSize==right.HelpSize &&
           std::memcmp(left.Help,right.Help,left.HelpSize)==0;
}

bool ValidAxisBasis(const float (&basis)[9]) noexcept {
    for (std::uint32_t axis = 0; axis < 3; ++axis) {
        const auto* vector = basis + axis * 3;
        if (!std::isfinite(vector[0]) || !std::isfinite(vector[1]) ||
            !std::isfinite(vector[2])) return false;
        const double squared = double(vector[0]) * vector[0] +
            double(vector[1]) * vector[1] +
            double(vector[2]) * vector[2];
        if (squared <= 1e-12) return false;
    }
    return true;
}

bool ValidGizmo(const GizmoInput& gizmo) noexcept {
    if (!gizmo.Enabled) return true;
    if (gizmo.ViewIdentity != 2 || !gizmo.TargetLow || !gizmo.TargetHigh ||
        !ValidVec3(gizmo.WorldPosition) || !ValidVec3(gizmo.Position) ||
        !ValidVec3(gizmo.RotationDegrees) || !ValidVec3(gizmo.Scale) ||
        !ValidAxisBasis(gizmo.PositionAxisWorld) ||
        !ValidAxisBasis(gizmo.RotationAxisWorld) ||
        !ValidAxisBasis(gizmo.ScaleAxisWorld)) return false;
    return std::all_of(std::begin(gizmo.ClipFromWorld),
                       std::end(gizmo.ClipFromWorld), [](float value) {
                           return std::isfinite(value);
                       });
}

}  // namespace

World::World(WorldHandle world, ModuleGenerationOwner owner,AuthorScope scope):_scope(scope) {
    if ((scope==AuthorScope::World ? !world.IsValid() : world.IsValid()) || !owner.IsValid())
        throw std::invalid_argument("Editor requires a valid World and module generation");
    auto next = NextInstance.load(std::memory_order_relaxed);
    for (;;) {
        if (next == std::numeric_limits<std::uint64_t>::max())
            throw std::overflow_error("Editor instance identity exhausted");
        if (NextInstance.compare_exchange_weak(next, next + 1,
                                               std::memory_order_relaxed)) {
            _instance = next;
            break;
        }
    }
    _info.Stamp.World = world;
    _info.Stamp.Owner = owner;
    _info.Stamp.Instance = _instance;
    _submission = std::make_unique<SubmissionScratch>();
}

std::shared_ptr<World> SharedWorld(WorldHandle world,
                                   ModuleGenerationOwner owner) {
    if (!world.IsValid() || !owner.IsValid())
        throw std::invalid_argument("Editor requires a valid World and module generation");
    std::lock_guard lock(SharedWorldsMutex);
    std::erase_if(SharedWorlds, [](const auto& entry) {
        return entry.State.expired();
    });
    for (const auto& entry : SharedWorlds) {
        if (entry.WorldId == world && entry.Owner == owner)
            if (auto state = entry.State.lock()) return state;
    }
    auto state = std::make_shared<World>(world, owner);
    SharedWorlds.push_back({world, owner, state});
    return state;
}

std::uint32_t World::Submit(const FrameInput* input) noexcept {
    if (!input || input->WindowCount > MaxWindows ||
        input->WidgetCount > MaxWidgets) return input ? Full : Invalid;
    if ((input->WindowCount && !input->Windows) ||
        (input->WidgetCount && !input->Widgets) ||
        !ValidGizmo(input->Gizmo)) return Invalid;
    if(_scope==AuthorScope::Project && (input->Gizmo.Enabled || input->Gizmo.TargetLow || input->Gizmo.TargetHigh))return Invalid;

    std::lock_guard submitLock(_submitMutex);
    auto& windows = _submission->Windows;
    auto& widgets = _submission->Widgets;
    for (std::uint32_t i = 0; i < input->WindowCount; ++i) {
        const auto& source = input->Windows[i];
        if(_scope==AuthorScope::Project && source.Content!=WindowContentKind::Widgets)return Invalid;
        if (!source.Id || !ValidText(source.Title, true) ||
            !ValidText(source.MenuPath, false) ||
            (source.Closable && !source.MenuPath.Size) ||
            source.Dock > WindowDockHint::Center ||
            (source.Content == WindowContentKind::Widgets
                ? source.ViewIdentity != 0
                : source.Content != WindowContentKind::Viewport ||
                  (source.ViewIdentity != 1 && source.ViewIdentity != 2)) ||
            source.Presentation > WindowPresentation::Native ||
            source.Layout > WindowLayout::Settings ||
            !ValidPanelBinding(source.Binding) ||
            (source.Content == WindowContentKind::Viewport && source.Binding != PanelBinding{}) ||
            !std::isfinite(source.MinWidth) || source.MinWidth < 0 ||
            !std::isfinite(source.MinHeight) || source.MinHeight < 0 ||
            (source.Presentation == WindowPresentation::Native &&
                (source.Content != WindowContentKind::Widgets ||
                 source.Bounds.Width < source.MinWidth ||
                 source.Bounds.Height < source.MinHeight)) ||
            (!source.Lockable && (source.LockEnabled || source.Locked)) ||
            !ValidRect(source.Bounds)) return Invalid;
        for (std::uint32_t previous = 0; previous < i; ++previous)
            if (windows[previous].Id == source.Id ||
                (source.Content == WindowContentKind::Viewport &&
                 windows[previous].Content == WindowContentKind::Viewport &&
                 windows[previous].ViewIdentity == source.ViewIdentity))
                return Invalid;
        auto& target = windows[i];
        target = WindowSnapshot{};
        target.Id = source.Id;
        target.Bounds = source.Bounds;
        target.TitleSize = source.Title.Size;
        CopyText(target.Title, source.Title);
        target.MenuPathSize = source.MenuPath.Size;
        CopyText(target.MenuPath, source.MenuPath);
        target.Closable = source.Closable;
        target.Dock = source.Dock;
        target.Content = source.Content;
        target.ViewIdentity = source.ViewIdentity;
        target.Lockable = source.Lockable;
        target.LockEnabled = source.LockEnabled;
        target.Locked = source.Locked;
        target.Presentation = source.Presentation;
        target.MinWidth = source.MinWidth;
        target.MinHeight = source.MinHeight;
        target.Layout = source.Layout;
        target.RevealSerial = source.RevealSerial;
        target.RevealOwner = source.RevealOwner;target.ContentIdentity=source.ContentIdentity;
        target.Binding = source.Binding;
        if(source.RevealOwner.Module.IsValid()!=(source.RevealOwner.CodeGeneration!=0))return Invalid;
        target.Open = source.InitiallyOpen;
    }
    for (std::uint32_t i = 0; i < input->WidgetCount; ++i) {
        const auto& source = input->Widgets[i];
        if (!source.WindowId || !source.Id ||
            (source.Kind != Text && source.Kind != Button &&
             source.Kind != TreeNode && source.Kind != Section &&
             source.Kind != Property && source.Kind != Vec3 &&
             source.Kind != TextField && source.Kind != Checkbox &&
             source.Kind != Preview && source.Kind != Heading &&
             source.Kind != ToolbarButton && source.Kind != Choice &&
             source.Kind != Image && source.Kind != Option &&
             source.Kind != DetailsPane && source.Kind != FooterBar && source.Kind != ResourceReference &&
             source.Kind != ContextAction &&
             !IsTypedValue(source.Kind)) ||
            !ValidText(source.Content, source.Kind != Text) ||
            static_cast<unsigned>(source.Visual)>static_cast<unsigned>(WidgetVisual::AssetChoice) ||
            static_cast<unsigned>(source.Icon)>static_cast<unsigned>(WidgetIcon::Prefab) ||
            (source.AssetPreview.Kind && (source.Kind!=ResourceReference || source.AssetPreview.Kind>2 || !source.AssetPreview.Source || !source.AssetPreview.CodeGeneration || !source.AssetPreview.Module.IsValid() || !source.AssetPreview.World.IsValid() || !ValidPreviewOrientation(source.AssetPreview))) ||
            !ValidText(source.Value, source.Kind == Property) ||
            !ValidWidgetVisual(source.Kind,source.Visual,std::string_view(source.Value.Bytes?source.Value.Bytes:"",source.Value.Size)) ||
            !ValidRowPresentation(source.Kind,source.Visual,source.Row) || !ValidText(source.Help,false) ||
            (source.Kind != Section && source.Kind != Property && source.Kind != TextField &&
             source.Kind != Preview && source.Kind != Heading && source.Kind != ResourceReference &&
             source.Kind != Choice && source.Kind != Image &&
             source.Kind != Option && source.Kind != TreeNode && source.Kind != ContextAction && !IsTypedValue(source.Kind) &&
             source.Value.Size) ||
            (IsTypedValue(source.Kind) && [&] {
                EditorValue parsed;
                return !ParseEditorValue(source.Kind, std::string_view(source.Value.Bytes ? source.Value.Bytes : "", source.Value.Size), parsed);
            }()) ||
            (source.Kind == Vec3 && !ValidVec3(source.Numeric)) ||
            (source.Kind != Vec3 &&
             (source.Numeric.X != 0 || source.Numeric.Y != 0 || source.Numeric.Z != 0)) ||
            (source.Kind != Vec3 && !IsTextEditable(source.Kind) && source.Kind != Button &&
             source.Kind != Checkbox && source.Kind != ContextAction &&
             (source.TargetLow || source.TargetHigh) && !source.DropKinds) ||
            (source.Kind == TextField &&
             (source.Numeric.X != 0 || source.Numeric.Y != 0 ||
              source.Numeric.Z != 0)) ||
            (source.Kind == TreeNode && !source.Identity) ||
            (source.SceneFlags && (source.Kind != TreeNode ||
                !(source.SceneFlags & SceneControls) || (source.SceneFlags & ~15u))) ||
            (source.Kind != TreeNode && source.Kind != Checkbox &&
             source.Kind != Preview && source.Kind != Choice &&
             source.Kind != Option &&
             source.Kind != ToolbarButton && source.Kind != ContextAction &&
             (source.Identity || source.Selected ||
              source.HasChildren || (!source.Expanded && source.Kind != Section))) ||
            ((source.Kind == Checkbox || source.Kind == Preview ||
              source.Kind == Choice || source.Kind == ToolbarButton ||
              source.Kind == Option) &&
             (source.Identity ||
             source.HasChildren || !source.Expanded)) ||
            (source.Kind != TreeNode && source.Depth > 8))
            return Invalid;
        const auto window = std::find_if(
            windows.begin(), windows.begin() + input->WindowCount,
            [&source](const WindowSnapshot& entry) {
                return entry.Id == source.WindowId;
            });
        if (window == windows.begin() + input->WindowCount) return Missing;
        if (window->Content != WindowContentKind::Widgets) return Invalid;
        _submission->WidgetKeys[i] = {source.WindowId,source.Id};
        auto& target = widgets[i];
        target = WidgetSnapshot{};
        target.WindowId = source.WindowId;
        target.Id = source.Id;
        target.Kind = source.Kind;
        target.ContentSize = source.Content.Size;
        target.Enabled = source.Enabled;
        CopyText(target.Content, source.Content);
        target.ValueSize = source.Value.Size;
        CopyText(target.Value, source.Value);
        target.Identity = source.Identity;
        target.Depth = source.Depth;
        target.Selected = source.Selected;
        target.HasChildren = source.HasChildren;
        target.Expanded = source.Expanded;
        target.Numeric = source.Numeric;
        target.TargetLow = source.TargetLow;
        target.TargetHigh = source.TargetHigh;
        target.SceneFlags = source.SceneFlags;
        if(source.DragKind!=0 && source.DragKind!=DragScript && source.DragKind!=DragEntity && source.DragKind!=DragProjectFile)return Invalid;
        if(source.DropKinds & ~7u)return Invalid;
        target.DragKind=source.DragKind;target.DropKinds=source.DropKinds;
        target.DragLow=source.DragLow;target.DragHigh=source.DragHigh;
        target.Visual=source.Visual;target.Icon=source.Icon;target.AssetPreview=source.AssetPreview;
        target.Row=source.Row;target.HelpSize=source.Help.Size;CopyText(target.Help,source.Help);
    }

    auto keyEnd = _submission->WidgetKeys.begin() + input->WidgetCount;
    std::sort(_submission->WidgetKeys.begin(),keyEnd);
    if (std::adjacent_find(_submission->WidgetKeys.begin(),keyEnd) != keyEnd) return Invalid;

    std::lock_guard lock(_mutex);
    if (_retired) return Invalid;
    if (_info.Stamp.Revision == std::numeric_limits<std::uint64_t>::max())
        return Exhausted;
    std::uint32_t revealed=input->WindowCount;
    auto focusSerial=_focusSerial;
    for (std::uint32_t i = 0; i < input->WindowCount; ++i) {
        auto& next = windows[i];
        const auto previous = std::find_if(
            _windows.begin(), _windows.begin() + _info.WindowCount,
            [&next](const WindowSnapshot& window) {
                return window.Id == next.Id;
            });
        if (previous != _windows.begin() + _info.WindowCount &&
            previous->Closable && next.Closable) {
            next.Open = previous->Open;
        }
        next.Focused = next.Open &&
            previous != _windows.begin() + _info.WindowCount &&
            previous->Focused;
        if (previous != _windows.begin() + _info.WindowCount)
            next.FocusSerial = previous->FocusSerial;
        const bool sameAuthor=previous!=_windows.begin()+_info.WindowCount && next.RevealOwner==previous->RevealOwner;
        const auto previousReveal=sameAuthor?previous->RevealSerial:0;
        if(next.RevealSerial>previousReveal){
            if(focusSerial==std::numeric_limits<std::uint64_t>::max())return Exhausted;
            next.Open=true;next.FocusSerial=++focusSerial;revealed=i;
        } else next.RevealSerial=previousReveal;
    }
    if(revealed<input->WindowCount)
        for(std::uint32_t i=0;i<input->WindowCount;++i)windows[i].Focused=i==revealed;
    if (!input->Gizmo.Enabled && !_info.Gizmo.Enabled &&
        input->WindowCount == _info.WindowCount &&
        input->WidgetCount == _info.WidgetCount &&
        std::equal(windows.begin(), windows.begin() + input->WindowCount,
                   _windows.begin(), SameWindow) &&
        std::equal(widgets.begin(), widgets.begin() + input->WidgetCount,
                   _widgets.begin(), SameWidget))
        return Ok;
    _focusSerial=focusSerial;
    std::copy_n(windows.begin(), input->WindowCount, _windows.begin());
    std::copy_n(widgets.begin(), input->WidgetCount, _widgets.begin());
    _info.WindowCount = input->WindowCount;
    _info.WidgetCount = input->WidgetCount;
    _info.Gizmo = input->Gizmo.Enabled ? input->Gizmo : GizmoInput{};
    ++_info.Stamp.Revision;
    return Ok;
}

std::uint32_t World::Describe(SnapshotInfo* info) const noexcept {
    if (!info) return Invalid;
    std::lock_guard lock(_mutex);
    *info = _info;
    return Ok;
}
bool World::AcceptsInput()const noexcept{std::lock_guard lock(_mutex);return !_retired && _info.Stamp.Revision!=0;}
bool World::ReadOpenWorldDocumentName(std::array<char, MaxTextBytes + 1>& name) const noexcept {
    std::lock_guard lock(_mutex);
    if (_retired) return false;
    const auto end = _windows.begin() + _info.WindowCount;
    const auto viewport = std::find_if(_windows.begin(), end, [](const WindowSnapshot& window) {
        return window.Content == WindowContentKind::Viewport && window.ViewIdentity == 2 && window.Open;
    });
    if (viewport == end) return false;
    const auto widgetEnd = _widgets.begin() + _info.WidgetCount;
    const auto label = std::find_if(_widgets.begin(), widgetEnd, [](const WidgetSnapshot& widget) {
        return widget.Kind == TreeNode && widget.Depth == 0 && widget.ContentSize != 0;
    });
    name.fill(0);
    if (label != widgetEnd)
        std::copy_n(label->Content, label->ContentSize, name.data());
    else if (viewport->TitleSize)
        std::copy_n(viewport->Title, viewport->TitleSize, name.data());
    else
        std::copy_n("World", 5, name.data());
    return true;
}
std::uint32_t World::SetAuthorState(const AuthorState* state)noexcept{
    if(!state || state->StructSize<sizeof(*state) || state->Reserved || state->Unsaved>1 || state->Pending>1)return Invalid;
    std::lock_guard lock(_mutex);if(_retired)return Invalid;_authorState=*state;_authorState.StructSize=sizeof(AuthorState);_authorDispatchPending=false;return Ok;
}
AuthorState World::ReadAuthorState()const noexcept{
    std::lock_guard lock(_mutex);if(_retired)return {};
    auto state=_authorState;state.Pending|=_eventCount!=0 || _authorDispatchPending;return state;
}

std::uint32_t World::Read(WindowSnapshot* windows,
                          std::uint32_t windowCapacity,
                          WidgetSnapshot* widgets,
                          std::uint32_t widgetCapacity,
                          SnapshotInfo* info) const noexcept {
    if (!info || (windowCapacity && !windows) ||
        (widgetCapacity && !widgets)) return Invalid;
    std::lock_guard lock(_mutex);
    if (windowCapacity < _info.WindowCount ||
        widgetCapacity < _info.WidgetCount) return Full;
    if (_info.WindowCount)
        std::copy_n(_windows.begin(), _info.WindowCount, windows);
    if (_info.WidgetCount)
        std::copy_n(_widgets.begin(), _info.WidgetCount, widgets);
    *info = _info;
    return Ok;
}

std::uint32_t World::SubmitButton(FrameStamp stamp,
                                   std::uint64_t windowId,
                                   std::uint64_t widgetId) noexcept {
    return SubmitInteraction(stamp, windowId, widgetId,
                             ButtonEvent::Action::Activate);
}

std::uint32_t World::SubmitTreeToggle(FrameStamp stamp,
                                      std::uint64_t windowId,
                                      std::uint64_t widgetId) noexcept {
    return SubmitInteraction(stamp, windowId, widgetId,
                             ButtonEvent::Action::ToggleExpanded);
}

std::uint32_t World::SubmitTreeSceneAction(FrameStamp stamp,
    std::uint64_t windowId, std::uint64_t widgetId, ButtonEvent::Action action) noexcept {
    if (action != ButtonEvent::Action::ToggleSceneVisibility &&
        action != ButtonEvent::Action::ToggleScenePicking) return Invalid;
    return SubmitInteraction(stamp, windowId, widgetId, action);
}

std::uint32_t World::SubmitViewportPick(FrameStamp stamp,
    std::uint64_t windowId, Vec3Value ndc) noexcept {
    if (!ValidVec3(ndc) || std::abs(ndc.X) > 1 || std::abs(ndc.Y) > 1 || ndc.Z != 0)
        return Invalid;
    std::lock_guard lock(_mutex);
    if (_retired || stamp != _info.Stamp) return Invalid;
    const auto found = std::find_if(_windows.begin(), _windows.begin() + _info.WindowCount,
        [windowId](const auto& window) { return window.Id == windowId; });
    if (found == _windows.begin() + _info.WindowCount) return Missing;
    if (!found->Open || found->Content != WindowContentKind::Viewport ||
        !found->ViewIdentity) return Invalid;
    if (_eventCount == MaxEvents) return Full;
    EnqueueEvent() = ButtonEvent{stamp, windowId, 0,
        ButtonEvent::Action::PickViewport, stamp, ndc, found->ViewIdentity};
    return Ok;
}

std::uint32_t World::SubmitVec3(FrameStamp stamp,
                                std::uint64_t windowId,
                                std::uint64_t widgetId,
                                Vec3Value value) noexcept {
    if (!stamp.Instance || !stamp.Revision || !windowId || !widgetId ||
        !ValidVec3(value)) return Invalid;
    std::lock_guard lock(_mutex);
    if (_retired || stamp != _info.Stamp) return Invalid;
    const auto window = std::find_if(
        _windows.begin(), _windows.begin() + _info.WindowCount,
        [windowId](const WindowSnapshot& entry) {
            return entry.Id == windowId;
        });
    if (window == _windows.begin() + _info.WindowCount) return Missing;
    if (!window->Open) return Invalid;
    const auto widget = std::find_if(
        _widgets.begin(), _widgets.begin() + _info.WidgetCount,
        [windowId, widgetId](const WidgetSnapshot& entry) {
            return entry.WindowId == windowId && entry.Id == widgetId;
        });
    if (widget == _widgets.begin() + _info.WidgetCount) return Missing;
    if (!widget->Enabled || widget->Kind != Vec3) return Invalid;
    if (_eventCount == MaxEvents) return Full;
    auto& event = EnqueueEvent();
    event = ButtonEvent{stamp, windowId, widgetId,
        ButtonEvent::Action::EditVec3, stamp, value,
        widget->TargetLow, widget->TargetHigh};
    return Ok;
}

std::uint32_t World::SubmitProjectFileSelection(TextInput path) noexcept {
    if (!ValidText(path, false)) return Invalid;
    std::lock_guard lock(_mutex);
    if (_retired || !_info.Stamp.Revision) return Invalid;
    if (_eventCount == MaxEvents) return Full;
    auto& event=EnqueueEvent();
    event=ButtonEvent{_info.Stamp,0,0,ButtonEvent::Action::SelectProjectFile,_info.Stamp};
    event.TextSize=path.Size;CopyText(event.Text,path);
    return Ok;
}

std::uint32_t World::SubmitHistoryAction(FrameStamp stamp, ButtonEvent::Action action) noexcept {
    if (action != ButtonEvent::Action::Undo && action != ButtonEvent::Action::Redo &&
        action != ButtonEvent::Action::EndEdit) return Invalid;
    std::lock_guard lock(_mutex);
    if (_retired || !stamp.Instance || !stamp.Revision || stamp != _info.Stamp) return Invalid;
    if (_eventCount == MaxEvents) return Full;
    EnqueueEvent() = ButtonEvent{stamp, 0, 0, action, stamp};
    return Ok;
}

std::uint32_t World::SubmitText(FrameStamp stamp,
                                std::uint64_t windowId,
                                std::uint64_t widgetId,
                                TextInput value) noexcept {
    if (!stamp.Instance || !stamp.Revision || !windowId || !widgetId ||
        !ValidText(value, false)) return Invalid;
    std::lock_guard lock(_mutex);
    if (_retired || stamp != _info.Stamp) return Invalid;
    const auto window = std::find_if(_windows.begin(),
        _windows.begin() + _info.WindowCount,
        [windowId](const auto& entry) { return entry.Id == windowId; });
    if (window == _windows.begin() + _info.WindowCount || !window->Open)
        return Invalid;
    const auto widget = std::find_if(_widgets.begin(),
        _widgets.begin() + _info.WidgetCount,
        [windowId, widgetId](const auto& entry) {
            return entry.WindowId == windowId && entry.Id == widgetId;
        });
    if (widget == _widgets.begin() + _info.WidgetCount ||
        !widget->Enabled || !IsTextEditable(widget->Kind)) return Invalid;
    if (IsTypedValue(widget->Kind)) {
        EditorValue parsed;
        if (!ParseEditorValue(widget->Kind,
                std::string_view(value.Bytes ? value.Bytes : "", value.Size), parsed))
            return Invalid;
    }
    if (_eventCount == MaxEvents) return Full;
    auto& event = EnqueueEvent();
    event = ButtonEvent{stamp, windowId, widgetId,
        ButtonEvent::Action::EditText, stamp, {},
        widget->TargetLow, widget->TargetHigh};
    event.TextSize = value.Size;
    if (value.Size) std::memcpy(event.Text, value.Bytes, value.Size);
    event.Text[value.Size] = '\0';
    return Ok;
}

std::uint32_t World::SubmitDrop(FrameStamp stamp,std::uint64_t windowId,std::uint64_t widgetId,const DragPayload* payload) noexcept {
    if(!payload || (payload->Kind!=DragScript && payload->Kind!=DragEntity && payload->Kind!=DragProjectFile) ||
       payload->TextSize>MaxTextBytes || std::memchr(payload->Text,0,payload->TextSize))return Invalid;
    std::lock_guard lock(_mutex);
    if(_retired || stamp!=_info.Stamp)return Invalid;
    if(payload->Kind!=DragProjectFile &&
        (payload->Source.World!=stamp.World || payload->Source.Owner!=stamp.Owner || payload->Source.Instance!=stamp.Instance ||
         !payload->Source.Revision || payload->Source.Revision>stamp.Revision))return Invalid;
    const auto window=std::find_if(_windows.begin(),_windows.begin()+_info.WindowCount,[&](const auto& w){return w.Id==windowId;});
    const auto widget=std::find_if(_widgets.begin(),_widgets.begin()+_info.WidgetCount,[&](const auto& w){return w.WindowId==windowId && w.Id==widgetId;});
    if(window==_windows.begin()+_info.WindowCount || !window->Open || widget==_widgets.begin()+_info.WidgetCount || !widget->Enabled || !(widget->DropKinds & payload->Kind))return Invalid;
    if(_eventCount==MaxEvents)return Full;
    auto& event=EnqueueEvent();event={stamp,windowId,widgetId,ButtonEvent::Action::Drop,stamp,{},widget->TargetLow,widget->TargetHigh};
    event.Payload=*payload;event.Payload.Text[event.Payload.TextSize]=0;return Ok;
}

std::uint32_t World::SubmitGizmoVec3(FrameStamp stamp,
                                    std::uint64_t targetLow,
                                    std::uint64_t targetHigh,
                                    std::uint32_t operation,
                                    std::uint32_t axis,
                                    Vec3Value value) noexcept {
    if (!stamp.Instance || !stamp.Revision || !targetLow || !targetHigh ||
        operation < 1 || operation > 3 || axis > 2 || !ValidVec3(value))
        return Invalid;
    std::lock_guard lock(_mutex);
    const auto& gizmo = _info.Gizmo;
    if (_retired || stamp != _info.Stamp || !gizmo.Enabled ||
        gizmo.ViewIdentity != 2 || gizmo.TargetLow != targetLow ||
        gizmo.TargetHigh != targetHigh) return Invalid;
    if (_eventCount == MaxEvents) return Full;
    EnqueueEvent() = ButtonEvent{
        stamp, 0, 0, ButtonEvent::Action::EditGizmoVec3, stamp,
        value, targetLow, targetHigh, operation, axis};
    return Ok;
}

std::uint32_t World::SubmitInteraction(FrameStamp stamp,
                                        std::uint64_t windowId,
                                        std::uint64_t widgetId,
                                        ButtonEvent::Action action) noexcept {
    if (!stamp.Instance || !stamp.Revision || !windowId || !widgetId)
        return Invalid;
    std::lock_guard lock(_mutex);
    if (_retired) return Invalid;
    if (stamp != _info.Stamp) return Invalid;
    const auto window = std::find_if(
        _windows.begin(), _windows.begin() + _info.WindowCount,
        [windowId](const WindowSnapshot& entry) {
            return entry.Id == windowId;
        });
    if (window == _windows.begin() + _info.WindowCount) return Missing;
    if (!window->Open) return Invalid;
    const auto found = std::find_if(
        _widgets.begin(), _widgets.begin() + _info.WidgetCount,
        [windowId, widgetId](const WidgetSnapshot& widget) {
            return widget.WindowId == windowId && widget.Id == widgetId;
        });
    if (found == _widgets.begin() + _info.WidgetCount) return Missing;
    if ((!found->Enabled) ||
        (action == ButtonEvent::Action::Activate &&
         found->Kind != Button && found->Kind != TreeNode &&
         found->Kind != Checkbox && found->Kind != Preview &&
         found->Kind != ToolbarButton && found->Kind != Choice &&
         found->Kind != Option && found->Kind != ResourceReference &&
         found->Kind != ContextAction) ||
        (action == ButtonEvent::Action::ToggleExpanded &&
         (found->Kind != TreeNode || !found->HasChildren)) ||
        ((action == ButtonEvent::Action::ToggleSceneVisibility ||
          action == ButtonEvent::Action::ToggleScenePicking) &&
         (found->Kind != TreeNode || !(found->SceneFlags & SceneControls))))
        return Invalid;
    if (_eventCount == MaxEvents) return Full;
    EnqueueEvent() = ButtonEvent{stamp, windowId, widgetId, action,
                                         stamp, {}, found->TargetLow, found->TargetHigh};
    return Ok;
}

std::uint32_t World::SubmitWindowAction(FrameStamp stamp,
                                         std::uint64_t windowId,
                                         ButtonEvent::Action action) noexcept {
    if (!stamp.Instance || !stamp.Revision || !windowId ||
        (action != ButtonEvent::Action::CloseWindow &&
         action != ButtonEvent::Action::ReopenWindow &&
         action != ButtonEvent::Action::FocusWindow &&
         action != ButtonEvent::Action::ToggleWindowLock)) return Invalid;
    std::lock_guard lock(_mutex);
    if (_retired || stamp.World != _info.Stamp.World ||
        stamp.Owner != _info.Stamp.Owner ||
        stamp.Instance != _info.Stamp.Instance ||
        stamp.Revision > _info.Stamp.Revision) return Invalid;
    const auto found = std::find_if(
        _windows.begin(), _windows.begin() + _info.WindowCount,
        [windowId](const WindowSnapshot& window) {
            return window.Id == windowId;
        });
    if (found == _windows.begin() + _info.WindowCount) return Missing;
    if ((action == ButtonEvent::Action::CloseWindow &&
         (!found->Open || !found->Closable)) ||
        (action == ButtonEvent::Action::ReopenWindow &&
         (found->Open || !found->Closable)) ||
        (action == ButtonEvent::Action::FocusWindow && !found->Open) ||
        (action == ButtonEvent::Action::ToggleWindowLock &&
         (!found->Open || !found->Lockable || !found->LockEnabled)))
        return Invalid;
    if (_eventCount == MaxEvents) return Full;
    if (_info.Stamp.Revision == std::numeric_limits<std::uint64_t>::max())
        return Exhausted;
    if ((action == ButtonEvent::Action::ReopenWindow ||
         action == ButtonEvent::Action::FocusWindow) &&
        _focusSerial == std::numeric_limits<std::uint64_t>::max())
        return Exhausted;
    auto& event = EnqueueEvent();
    event = ButtonEvent{stamp, windowId, 0, action};
    if (action == ButtonEvent::Action::CloseWindow) {
        found->Open = false;
        found->Focused = false;
    } else if (action != ButtonEvent::Action::ToggleWindowLock) {
        if (action == ButtonEvent::Action::ReopenWindow) found->Open = true;
        for (std::uint32_t i = 0; i < _info.WindowCount; ++i)
            _windows[i].Focused = false;
        found->Focused = true;
        found->FocusSerial = ++_focusSerial;
    }
    ++_info.Stamp.Revision;
    event.ResultStamp = _info.Stamp;
    return Ok;
}

ButtonEvent& World::EnqueueEvent() noexcept {
    const auto index = (_eventHead + _eventCount) % MaxEvents;
    ++_eventCount;
    return _events[index];
}

std::uint32_t World::PopEvent(ButtonEvent* output) noexcept {
    if (!output) return Invalid;
    std::lock_guard lock(_mutex);
    if (!_eventCount) return Missing;
    *output = _events[_eventHead];
    _authorDispatchPending=true;
    _eventHead = (_eventHead + 1) % MaxEvents;
    --_eventCount;
    return Ok;
}

void World::Reset() noexcept {
    std::lock_guard lock(_mutex);
    if (_retired) return;
    _retired = true;
    _info.WindowCount = 0;
    _info.WidgetCount = 0;
    _info.Gizmo = {};
    _eventCount = 0;
    _eventHead = 0;
    if (_info.Stamp.Revision != std::numeric_limits<std::uint64_t>::max())
        ++_info.Stamp.Revision;
}

}  // namespace tye::editor
