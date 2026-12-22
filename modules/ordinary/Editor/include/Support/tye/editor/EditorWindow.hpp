#ifndef TYE_EDITOR_WINDOW_HPP
#define TYE_EDITOR_WINDOW_HPP

#include <Editor/include/Interface/tye/editor/EditorControlApi.hpp>
#include <Editor/include/Support/tye/editor/EditorValue.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <concepts>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tye::editor {

struct EditorWindowMetadata final {
    std::uint64_t Id = 0;
    std::string_view Title;
    Rect Bounds{};
    std::string_view MenuPath;
    bool Closable = false;
    WindowDockHint Dock = WindowDockHint::Default;
    WindowContentKind Content = WindowContentKind::Widgets;
    std::uint64_t ViewIdentity = 0;
    WindowPresentation Presentation = WindowPresentation::Dockable;
    bool InitiallyOpen = true;
    float MinWidth = 0;
    float MinHeight = 0;
    WindowLayout Layout = WindowLayout::Flow;
};

enum class EditorViewport : std::uint64_t { Game = 1, World = 2 };

struct EditorWidget final {
    std::uint64_t Id = 0;
    WidgetKind Kind = Text;
    std::string_view Content;
    bool Enabled = true;
    std::string_view Value;
    std::uint64_t Identity = 0;
    std::uint32_t Depth = 0;
    bool Selected = false;
    bool HasChildren = false;
    bool Expanded = true;
    Vec3Value Numeric{};
    std::uint64_t TargetLow = 0;
    std::uint64_t TargetHigh = 0;
    std::uint32_t SceneFlags = 0;
    std::uint32_t DragKind = 0;
    std::uint32_t DropKinds = 0;
    std::uint64_t DragLow = 0;
    std::uint64_t DragHigh = 0;
    WidgetVisual Visual = WidgetVisual::Default;
    WidgetIcon Icon = WidgetIcon::Cube;
    WidgetPreview AssetPreview{};
    WidgetRowPresentation Row{};
    std::string_view Help{};
};

namespace detail {

inline bool ValidEditorText(std::string_view text, bool required) noexcept {
    return text.size() <= MaxTextBytes && (!required || !text.empty()) &&
        text.find('\0') == std::string_view::npos;
}

inline bool ValidEditorRect(Rect rect) noexcept {
    constexpr float limit = 1'000'000.f;
    return std::isfinite(rect.X) && std::abs(rect.X) <= limit &&
        std::isfinite(rect.Y) && std::abs(rect.Y) <= limit &&
        std::isfinite(rect.Width) && rect.Width >= 0 && rect.Width <= limit &&
        std::isfinite(rect.Height) && rect.Height >= 0 && rect.Height <= limit;
}

struct OwnedWidget final {
    std::uint64_t WindowId = 0;
    EditorWidget Widget{};
    std::string Content;
    std::string Value;
    std::string Help;
};

struct BoundAction final {
    std::uint64_t WidgetId = 0;
    std::function<void(const ButtonEvent&)> Invoke;
};

}  // namespace detail

class EditorWindowFrame final {
public:
    std::uint32_t RemainingWidgets() const noexcept {
        return _widgets.size() < _limit ? _limit - static_cast<std::uint32_t>(_widgets.size()) : 0;
    }
    bool Add(EditorWidget widget) {
        if (_result != Ok) return false;
        if (_content != WindowContentKind::Widgets) {
            _result = Invalid;
            return false;
        }
        if (_widgets.size() >= _limit) {
            _result = Full;
            return false;
        }
        if (!widget.Id ||
            (widget.Kind != Text && widget.Kind != Button &&
             widget.Kind != TreeNode && widget.Kind != Section &&
             widget.Kind != Property && widget.Kind != Vec3 &&
             widget.Kind != TextField && widget.Kind != Checkbox &&
             widget.Kind != Preview && widget.Kind != Heading &&
             widget.Kind != ToolbarButton && widget.Kind != Choice &&
             widget.Kind != Image && widget.Kind != Option &&
             widget.Kind != DetailsPane && widget.Kind != FooterBar && widget.Kind != ResourceReference &&
             widget.Kind != ContextAction &&
             !IsTypedValue(widget.Kind)) ||
            !detail::ValidEditorText(widget.Content, widget.Kind != Text) ||
            static_cast<unsigned>(widget.Visual)>static_cast<unsigned>(WidgetVisual::AssetChoice) ||
            static_cast<unsigned>(widget.Icon)>static_cast<unsigned>(WidgetIcon::Prefab) ||
            (widget.AssetPreview.Kind && (widget.Kind!=ResourceReference || widget.AssetPreview.Kind>2 || !widget.AssetPreview.Source || !widget.AssetPreview.CodeGeneration || !widget.AssetPreview.Module.IsValid() || !widget.AssetPreview.World.IsValid() || !ValidPreviewOrientation(widget.AssetPreview))) ||
            !detail::ValidEditorText(widget.Value, widget.Kind == Property) ||
            !ValidWidgetVisual(widget.Kind,widget.Visual,widget.Value) ||
            !ValidRowPresentation(widget.Kind,widget.Visual,widget.Row) ||
            !detail::ValidEditorText(widget.Help, false) ||
            (widget.Kind != Section && widget.Kind != Property && widget.Kind != TextField &&
             widget.Kind != Preview && widget.Kind != Heading && widget.Kind != ResourceReference &&
             widget.Kind != Choice && widget.Kind != Image &&
             widget.Kind != Option && widget.Kind != TreeNode && widget.Kind != ContextAction && !IsTypedValue(widget.Kind) &&
             !widget.Value.empty()) ||
            (IsTypedValue(widget.Kind) && [&] {
                EditorValue parsed;
                return !ParseEditorValue(widget.Kind, widget.Value, parsed);
            }()) ||
            (widget.Kind == Vec3 &&
                (!std::isfinite(widget.Numeric.X) ||
                 !std::isfinite(widget.Numeric.Y) ||
                 !std::isfinite(widget.Numeric.Z))) ||
            (widget.Kind != Vec3 &&
             (widget.Numeric.X != 0 || widget.Numeric.Y != 0 || widget.Numeric.Z != 0)) ||
            (widget.Kind != Vec3 && !IsTextEditable(widget.Kind) && widget.Kind != Button &&
             widget.Kind != Checkbox && widget.Kind != ContextAction &&
             (widget.TargetLow || widget.TargetHigh) && !widget.DropKinds) ||
            (widget.Kind == TextField &&
                (widget.Numeric.X != 0 || widget.Numeric.Y != 0 ||
                 widget.Numeric.Z != 0)) ||
            (widget.Kind == TreeNode && !widget.Identity) ||
            (widget.SceneFlags && (widget.Kind != TreeNode ||
                !(widget.SceneFlags & SceneControls) || (widget.SceneFlags & ~15u))) ||
            (widget.Kind != TreeNode && widget.Kind != Checkbox &&
             widget.Kind != Preview && widget.Kind != Choice &&
             widget.Kind != Option &&
             widget.Kind != ToolbarButton && widget.Kind != ContextAction &&
             (widget.Identity || widget.Selected ||
              widget.HasChildren || (!widget.Expanded && widget.Kind != Section))) ||
            ((widget.Kind == Checkbox || widget.Kind == Preview ||
              widget.Kind == Choice || widget.Kind == ToolbarButton ||
              widget.Kind == Option) &&
             (widget.Identity ||
                widget.HasChildren || !widget.Expanded)) ||
            (widget.Kind != TreeNode && widget.Depth > 8)) {
            _result = Invalid;
            return false;
        }
        auto& index = IdSlot(widget.Id);
        if (index) {
            _result = Invalid;
            return false;
        }
        detail::OwnedWidget owned;
        owned.WindowId = _windowId;
        owned.Widget = widget;
        owned.Content.assign(widget.Content);
        owned.Value.assign(widget.Value);
        owned.Help.assign(widget.Help);
        owned.Widget.Content = {};
        owned.Widget.Value = {};
        owned.Widget.Help = {};
        _widgets.push_back(std::move(owned));
        index = static_cast<std::uint16_t>(_widgets.size());
        return true;
    }

private:
    friend class EditorWindowRegistry;
    friend class EditorFrameBuilder;
    friend class EditorUi;

    EditorWindowFrame(std::uint64_t windowId, WindowContentKind content,
                      std::vector<detail::OwnedWidget>& widgets, std::uint32_t limit=MaxWidgets) noexcept
        : _windowId(windowId), _content(content), _widgets(widgets), _limit(limit) {}

    // One frame per pane. Store one-based indices so vector growth cannot
    // invalidate entries. The widget budget keeps the table at most half full.
    std::array<std::uint16_t, MaxWidgets * 2> _ids{};
    static_assert(MaxWidgets <= UINT16_MAX);
    std::uint16_t& IdSlot(std::uint64_t id) noexcept {
        const auto mixed = id * 0x9e3779b97f4a7c15ULL;
        auto slot = (mixed >> 32) % _ids.size();
        while (const auto index = _ids[slot]) {
            if (_widgets[index - 1].Widget.Id == id) break;
            slot = (slot + 1) % _ids.size();
        }
        return _ids[slot];
    }

    std::uint64_t _windowId;
    WindowContentKind _content;
    std::vector<detail::OwnedWidget>& _widgets;
    std::uint32_t _limit;
    std::uint32_t _result = Ok;
};

// One-window copied-frame builder for Static author transports. It reuses the
// exact widget validation/storage used by EditorWindowRegistry.
class EditorFrameBuilder final {
    std::vector<detail::OwnedWidget> _owned;
    EditorWindowFrame _frame;
    std::vector<WidgetInput> _input;
public:
    explicit EditorFrameBuilder(std::uint64_t window):_frame(window,WindowContentKind::Widgets,_owned){}
    EditorFrameBuilder(const EditorFrameBuilder&)=delete;
    EditorWindowFrame& Frame()noexcept{return _frame;}
    std::span<const WidgetInput> Input(){
        _input.clear();_input.reserve(_owned.size());
        for(const auto& owned:_owned){const auto& source=owned.Widget;
            _input.push_back({owned.WindowId,source.Id,source.Kind,{owned.Content.data(),static_cast<std::uint32_t>(owned.Content.size())},source.Enabled,
                {owned.Value.data(),static_cast<std::uint32_t>(owned.Value.size())},source.Identity,source.Depth,source.Selected,source.HasChildren,source.Expanded,
                source.Numeric,source.TargetLow,source.TargetHigh,source.SceneFlags,source.DragKind,source.DropKinds,source.DragLow,source.DragHigh,
                source.Visual,source.Icon,source.AssetPreview,source.Row,{owned.Help.data(),static_cast<std::uint32_t>(owned.Help.size())}});
        }
        return _input;
    }
    std::uint32_t Status()const noexcept{return _frame._result;}
};

// This author-side convenience layer never crosses the Editor control ABI.
// Actions are retained only for the frame that was successfully published.
// Capture durable project state or values, never references to OnGUI locals.
class EditorUi final {
public:
    EditorUi(EditorWindowFrame& frame,
             std::vector<detail::BoundAction>& actions) noexcept
        : _frame(frame), _actions(actions) {}

    static std::uint64_t Id(std::string_view key) noexcept {
        std::uint64_t hash = 14695981039346656037ull;
        for (unsigned char byte : key) {
            hash ^= byte;
            hash *= 1099511628211ull;
        }
        return hash;
    }

    bool Add(std::string_view key, EditorWidget widget) {
        if (key.empty()) {
            _frame._result = Invalid;
            return false;
        }
        widget.Id = Id(key);
        return _frame.Add(widget);
    }

    template <class Action>
    bool Click(std::string_view key, EditorWidget widget, Action&& action) {
        if (widget.Kind != editor::Button && widget.Kind != ToolbarButton &&
            widget.Kind != Preview && widget.Kind != editor::Choice &&
            widget.Kind != Option && widget.Kind != Checkbox) {
            _frame._result = Invalid;
            return false;
        }
        if (!Add(key, widget)) return false;
        _actions.push_back({Id(key),
            [callback = std::forward<Action>(action)](const ButtonEvent& event) {
                if (event.Kind == ButtonEvent::Action::Activate) callback();
            }});
        return true;
    }

    template <class Action>
    bool Edit(std::string_view key, EditorWidget widget, Action&& action) {
        if (!IsTextEditable(widget.Kind)) {
            _frame._result = Invalid;
            return false;
        }
        if (!Add(key, widget)) return false;
        _actions.push_back({Id(key),
            [callback = std::forward<Action>(action)](const ButtonEvent& event) {
                if (event.Kind == ButtonEvent::Action::EditText)
                    callback(std::string_view(event.Text, event.TextSize));
            }});
        return true;
    }

    // Keyed controls bind local actions to the successfully published frame.
    // A click is delivered on the next input drain, never during composition.
    bool Label(std::string_view key, std::string_view text) {
        return Add(key, {.Kind=Text, .Content=text});
    }
    bool Heading(std::string_view key, std::string_view title, std::string_view subtitle = {}) {
        return Add(key, {.Kind=editor::Heading, .Content=title, .Value=subtitle});
    }
    bool Section(std::string_view key, std::string_view title) {
        return Add(key, {.Kind=editor::Section, .Content=title});
    }
    bool Property(std::string_view key, std::string_view label, std::string_view value) {
        return Add(key, {.Kind=editor::Property, .Content=label, .Value=value});
    }
    bool Details(std::string_view key, std::string_view title) {
        return Add(key, {.Kind=DetailsPane, .Content=title});
    }
    bool Footer(std::string_view key, std::string_view text) {
        return Add(key, {.Kind=FooterBar, .Content=text});
    }
    template <class Action>
    bool Button(std::string_view key, std::string_view label, Action&& action, bool enabled = true) {
        return Click(key, {.Kind=editor::Button, .Content=label, .Enabled=enabled},
                     std::forward<Action>(action));
    }
    template <class Action>
    bool TextField(std::string_view key, std::string_view label, std::string_view value,
                   Action&& action, bool enabled = true) {
        return Edit(key, {.Kind=editor::TextField, .Content=label, .Enabled=enabled, .Value=value},
                    std::forward<Action>(action));
    }
    template <class Action>
    bool Toggle(std::string_view key, std::string_view label, bool selected,
                Action&& action, bool enabled = true) {
        return Click(key, {.Kind=Checkbox, .Content=label, .Enabled=enabled, .Selected=selected},
                     std::forward<Action>(action));
    }
    template <class Action>
    bool Tab(std::string_view key, std::string_view label, bool selected, Action&& action) {
        return Click(key, {.Kind=ToolbarButton, .Content=label, .Selected=selected},
                     std::forward<Action>(action));
    }
    template <class Action>
    bool Choice(std::string_view key, std::string_view label, std::string_view detail,
                bool selected, Action&& action) {
        return Click(key, {.Kind=editor::Choice, .Content=label, .Value=detail, .Selected=selected},
                     std::forward<Action>(action));
    }

private:
    EditorWindowFrame& _frame;
    std::vector<detail::BoundAction>& _actions;
};

// User-authored tool windows stay in their workspace DSO. Only copied
// EditorControlApi values cross the module boundary; this vtable stays local.
class EditorSmallWindow {
public:
    virtual ~EditorSmallWindow() = default;
    // Opt in only for presentation builders. This does not roll back business
    // writes in Build/OnGUI; those callbacks must only construct a projection.
    virtual bool SupportsBudgetMessage() const noexcept { return false; }
    virtual void OnOpen() {}
    virtual void OnClose() {}
    virtual void OnFocus() {}
    virtual bool SupportsLock() const noexcept { return false; }
    virtual std::uint64_t RevealSerial() const noexcept { return 0; }
    virtual std::uint64_t ContentIdentity() const noexcept { return 0; }
    virtual PanelBinding DescribeBinding() const noexcept { return {}; }
    virtual bool CanToggleLock() const noexcept { return SupportsLock(); }
    virtual bool IsLocked() const noexcept { return false; }
    virtual void OnLockChanged(bool) {}
    virtual void OnEvent(const ButtonEvent&) {}
    virtual void Build(EditorWindowFrame&) {}
    virtual void OnGUI(EditorUi&) {}
};

// Existing project tools use this spelling. There is only one small-window
// lifecycle and one copied-frame protocol for both APIs.
using EditorWindow = EditorSmallWindow;

// The editor host owns one instance per bottom-bar entry, independent of
// document lifetimes. Docking, tab focus and overlay geometry stay in the host.
class EditorBottomBarWindow : public EditorSmallWindow {
public:
    struct Definition {
        std::uint64_t Id;
        const char* Title;
        const char* DockTitle;
        const char* Button;
    };
    enum class Action { Focus, Collapse, Hide };
    static constexpr WindowDockHint Dock = WindowDockHint::Bottom;

    const Definition& Description() const noexcept { return _definition; }
    bool IsOpen() const noexcept { return _open; }
    void SetOpen(bool open) {
        if (_open == open) return;
        _open = open;
        if (open) OnOpen();
        else OnClose();
    }
    // Collapsing an auto-hidden group preserves its membership. An explicit
    // reveal (e.g. from the File menu) must never toggle a visible pane off.
    Action Activate(bool autoHidden, bool visible, bool toggle = true) {
        if (toggle && _open && visible) {
            if (autoHidden) return Action::Collapse;
            SetOpen(false);
            return Action::Hide;
        }
        SetOpen(true);
        OnFocus();
        return Action::Focus;
    }
protected:
    explicit EditorBottomBarWindow(Definition definition) : _definition(definition) {}
private:
    Definition _definition;
    bool _open = true;
};

class DeclarativeEditorWindow : public EditorWindow {
public:
    void Build(EditorWindowFrame&) final {}
    void OnGUI(EditorUi&) override = 0;
};

// Specialized panels can publish directly without inheriting EditorWindow or
// implementing a tool/content interface. Captures must outlive registration.
// Identity/lock queries must not throw. Callbacks stay in the author DSO.
struct EditorPanelCallbacks final {
    std::function<void(EditorWindowFrame&)> Build;
    std::function<void(EditorUi&)> OnGUI;
    std::function<void(const ButtonEvent&)> OnEvent;
    std::function<void()> OnOpen;
    std::function<void()> OnClose;
    std::function<void()> OnFocus;
    std::function<bool()> SupportsLock;
    std::function<bool()> CanToggleLock;
    std::function<bool()> IsLocked;
    std::function<void(bool)> OnLockChanged;
    std::function<std::uint64_t()> RevealSerial;
    std::function<std::uint64_t()> ContentIdentity;
    // Opt in only when Build/OnGUI have no business writes to roll back.
    bool BudgetMessage = false;
    std::function<PanelBinding()> DescribeBinding;
};

class EditorWindowRegistry final {
    friend class EditorLargeWindow;
    ModuleGenerationOwner _revealOwner{};
public:
    void SetRevealOwner(ModuleGenerationOwner owner) noexcept { _revealOwner=owner; }
    template <std::derived_from<EditorWindow> Window, class... Args>
        requires (!std::derived_from<Window, EditorBottomBarWindow>)
    std::uint32_t Register(Args&&... args) {
        constexpr EditorWindowMetadata metadata = Window::TyeEditorWindow;
        return RegisterWindow<Window>(metadata, std::forward<Args>(args)...);
    }

    std::uint32_t RegisterPanel(EditorWindowMetadata metadata, EditorPanelCallbacks callbacks) {
        if (!callbacks.Build && !callbacks.OnGUI) return Invalid;
        return RegisterWindow<PanelAdapter>(metadata, std::move(callbacks));
    }

    // Viewport content is supplied by the existing presentation owner. Authors
    // only declare the window; they need no empty EditorWindow subclass.
    std::uint32_t RegisterViewport(EditorWindowMetadata metadata, EditorViewport view) {
        metadata.Content = WindowContentKind::Viewport;
        metadata.ViewIdentity = static_cast<std::uint64_t>(view);
        return RegisterWindow<EditorWindow>(metadata);
    }

private:
    // Internal type erasure shares the existing publication/event machinery;
    // callers of RegisterPanel neither name nor derive from this adapter.
    class PanelAdapter final : public EditorWindow {
    public:
        explicit PanelAdapter(EditorPanelCallbacks callbacks) : _callbacks(std::move(callbacks)) {}
        bool SupportsBudgetMessage() const noexcept override { return _callbacks.BudgetMessage; }
        void Build(EditorWindowFrame& frame) override { if (_callbacks.Build) _callbacks.Build(frame); }
        void OnGUI(EditorUi& ui) override { if (_callbacks.OnGUI) _callbacks.OnGUI(ui); }
        void OnEvent(const ButtonEvent& event) override { if (_callbacks.OnEvent) _callbacks.OnEvent(event); }
        void OnOpen() override { if (_callbacks.OnOpen) _callbacks.OnOpen(); }
        void OnClose() override { if (_callbacks.OnClose) _callbacks.OnClose(); }
        void OnFocus() override { if (_callbacks.OnFocus) _callbacks.OnFocus(); }
        bool SupportsLock() const noexcept override {
            return _callbacks.SupportsLock && _callbacks.SupportsLock();
        }
        bool CanToggleLock() const noexcept override {
            return _callbacks.CanToggleLock ? _callbacks.CanToggleLock() : SupportsLock();
        }
        bool IsLocked() const noexcept override {
            return _callbacks.IsLocked && _callbacks.IsLocked();
        }
        void OnLockChanged(bool value) override {
            if (_callbacks.OnLockChanged) _callbacks.OnLockChanged(value);
        }
        std::uint64_t RevealSerial() const noexcept override {
            return _callbacks.RevealSerial ? _callbacks.RevealSerial() : 0;
        }
        std::uint64_t ContentIdentity() const noexcept override {
            return _callbacks.ContentIdentity ? _callbacks.ContentIdentity() : 0;
        }
        PanelBinding DescribeBinding() const noexcept override {
            return _callbacks.DescribeBinding ? _callbacks.DescribeBinding() : PanelBinding{};
        }
    private:
        EditorPanelCallbacks _callbacks;
    };

    bool Conflicts(std::uint64_t id, std::uint64_t view) const noexcept {
        return std::any_of(_entries.begin(), _entries.end(), [&](const auto& entry) {
            return entry.Id == id || (view && entry.ViewIdentity == view);
        });
    }

    template <std::derived_from<EditorWindow> Window, class... Args>
    std::uint32_t RegisterWindow(EditorWindowMetadata metadata, Args&&... args) {
        if (_sealed || !metadata.Id ||
            !detail::ValidEditorText(metadata.Title, true) ||
            !detail::ValidEditorText(metadata.MenuPath, false) ||
            (metadata.Closable && metadata.MenuPath.empty()) ||
            metadata.Dock > WindowDockHint::Center ||
            (metadata.Content == WindowContentKind::Widgets
                ? metadata.ViewIdentity != 0
                : metadata.Content != WindowContentKind::Viewport ||
                  (metadata.ViewIdentity != 1 && metadata.ViewIdentity != 2)) ||
            !detail::ValidEditorRect(metadata.Bounds) ||
            metadata.Presentation > WindowPresentation::Native ||
            metadata.Layout > WindowLayout::Settings ||
            !std::isfinite(metadata.MinWidth) || metadata.MinWidth < 0 ||
            !std::isfinite(metadata.MinHeight) || metadata.MinHeight < 0 ||
            (metadata.Presentation == WindowPresentation::Native &&
                (metadata.Content != WindowContentKind::Widgets ||
                 metadata.Bounds.Width < metadata.MinWidth ||
                 metadata.Bounds.Height < metadata.MinHeight)) ||
            Conflicts(metadata.Id, metadata.ViewIdentity)) return Invalid;
        if (_entries.size() >= MaxWindows) return Full;
        _entries.push_back({metadata.Id, std::string(metadata.Title),
                            metadata.Bounds, std::string(metadata.MenuPath),
                            metadata.Closable, metadata.Dock,
                            metadata.Content, metadata.ViewIdentity,
                            metadata.Presentation, metadata.InitiallyOpen,
                            metadata.MinWidth, metadata.MinHeight,
                            metadata.Layout,
                            std::make_unique<Window>(std::forward<Args>(args)...)});
        return Ok;
    }

public:
    std::uint32_t Update(const EditorAuthorControlApi& api, void* instance) {
        return Update(api, instance, [] { return Ok; });
    }

    // Prepare can refresh workspace data after input changes window state.
    // It runs locally; no callback or EditorWindow pointer crosses the DSO.
    template <class Prepare>
    std::uint32_t Update(const EditorAuthorControlApi& api, void* instance,
                         Prepare&& prepare) {
        if (!instance || !api.PopEvent || !api.SubmitFrame) return Invalid;
        _sealed = true;
        ButtonEvent event{};
        for (std::uint32_t count = 0; count <= MaxEvents; ++count) {
            const auto result = api.PopEvent(instance, &event);
            if (result == Missing) break;
            if (result != Ok) return result;
            if (count == MaxEvents) return Full;
            Dispatch(std::span(&event, 1));
        }
        return Publish(api, instance, std::forward<Prepare>(prepare));
    }

    // A project may dispatch input before its data propagation command and
    // publish the resulting panel frame afterward.
    void Dispatch(std::span<const ButtonEvent> events) {
        _sealed = true;
        for (const auto& event : events) {
            const auto found = std::find_if(_entries.begin(), _entries.end(),
                [&](const auto& entry) { return entry.Id == event.WindowId; });
            if (found != _entries.end()) {
                switch (event.Kind) {
                case ButtonEvent::Action::ReopenWindow:
                    found->Window->OnOpen();
                    break;
                case ButtonEvent::Action::CloseWindow:
                    found->Window->OnClose();
                    break;
                case ButtonEvent::Action::FocusWindow:
                    found->Window->OnFocus();
                    break;
                case ButtonEvent::Action::ToggleWindowLock:
                    found->Window->OnLockChanged(!found->Window->IsLocked());
                    break;
                default:
                    break;
                }
                if (event.WidgetId) {
                    const auto action = std::find_if(found->Actions.begin(),
                        found->Actions.end(), [&](const auto& candidate) {
                            return candidate.WidgetId == event.WidgetId;
                        });
                    if (action != found->Actions.end()) action->Invoke(event);
                }
                found->Window->OnEvent(event);
            }
        }
    }

    template <class Prepare>
    std::uint32_t Publish(const EditorAuthorControlApi& api, void* instance,
                          Prepare&& prepare, const GizmoInput& gizmo = {}) {
        if (!instance || !api.SubmitFrame) return Invalid;
        _sealed = true;
        const auto prepared = std::forward<Prepare>(prepare)();
        if (prepared != Ok) return prepared;

        std::vector<detail::OwnedWidget> ownedWidgets;
        std::vector<std::vector<detail::BoundAction>> nextActions(_entries.size());
        std::vector<WindowInput> windows;
        windows.reserve(_entries.size());
        for (std::size_t index = 0; index < _entries.size(); ++index) {
            auto& entry = _entries[index];
            const auto later=std::count_if(_entries.begin()+index+1,_entries.end(),[](const auto& next) {
                return next.Content==WindowContentKind::Widgets;
            });
            const auto begin=ownedWidgets.size();
            EditorWindowFrame frame(entry.Id, entry.Content, ownedWidgets,MaxWidgets-static_cast<std::uint32_t>(later));
            entry.Window->Build(frame);
            EditorUi ui(frame, nextActions[index]);
            entry.Window->OnGUI(ui);
            if (frame._result==Full && entry.Window->SupportsBudgetMessage()) {
                // Replace this incomplete window atomically, leaving earlier
                // projections and later windows' reserved message slots intact.
                ownedWidgets.resize(begin);nextActions[index].clear();
                frame._ids.fill(0);
                frame._result=Ok;
                frame.Add({EditorUi::Id("tye.editor.widget_budget"),Text,
                    "详情超过当前控件预算；请切换单组件模式或缩小显示范围"});
            }
            if (frame._result != Ok) return frame._result;
            windows.push_back({entry.Id,
                {entry.Title.data(), static_cast<std::uint32_t>(entry.Title.size())},
                entry.Bounds,
                {entry.MenuPath.data(),
                 static_cast<std::uint32_t>(entry.MenuPath.size())},
                entry.Closable, entry.Dock, entry.Content,
                entry.ViewIdentity, entry.Window->SupportsLock(),
                entry.Window->CanToggleLock(), entry.Window->IsLocked(),
                entry.Presentation, entry.InitiallyOpen,
                entry.MinWidth, entry.MinHeight, entry.Layout, entry.Window->RevealSerial(),
                _revealOwner, entry.Window->ContentIdentity(), entry.Window->DescribeBinding()});
        }
        std::vector<WidgetInput> widgets;
        widgets.reserve(ownedWidgets.size());
        for (const auto& owned : ownedWidgets) {
            const auto& source = owned.Widget;
            widgets.push_back({owned.WindowId, source.Id, source.Kind,
                {owned.Content.data(),
                 static_cast<std::uint32_t>(owned.Content.size())},
                source.Enabled,
                {owned.Value.data(),
                 static_cast<std::uint32_t>(owned.Value.size())},
                source.Identity, source.Depth, source.Selected,
                source.HasChildren, source.Expanded, source.Numeric,
                source.TargetLow, source.TargetHigh, source.SceneFlags,
                source.DragKind, source.DropKinds, source.DragLow, source.DragHigh,
                source.Visual, source.Icon, source.AssetPreview, source.Row,
                {owned.Help.data(), static_cast<std::uint32_t>(owned.Help.size())}});
        }
        const FrameInput input{windows.data(),
            static_cast<std::uint32_t>(windows.size()), widgets.data(),
            static_cast<std::uint32_t>(widgets.size()), gizmo};
        const auto result = api.SubmitFrame(instance, &input);
        if (result == Ok)
            for (std::size_t index = 0; index < _entries.size(); ++index)
                _entries[index].Actions = std::move(nextActions[index]);
        return result;
    }

private:
    struct Entry final {
        std::uint64_t Id;
        std::string Title;
        Rect Bounds;
        std::string MenuPath;
        bool Closable;
        WindowDockHint Dock;
        WindowContentKind Content;
        std::uint64_t ViewIdentity;
        WindowPresentation Presentation;
        bool InitiallyOpen;
        float MinWidth;
        float MinHeight;
        WindowLayout Layout;
        std::unique_ptr<EditorWindow> Window;
        std::vector<detail::BoundAction> Actions;
    };

    std::vector<Entry> _entries;
    bool _sealed = false;
};

// A large window composes the panes of one document. Only completed groups
// enter its registry. No author object or callback is sent to the native host.
class EditorLargeWindow {
public:
    // One instance per open document in the host. A native drag may finish
    // a frame later, so a newer intent supersedes an older pending placement.
    class Placement {
    public:
        enum class Action { Wait, Keep, InitialDock, Float, Redock };
        void RequestFloat() noexcept { _pending = Action::Float; }
        void RequestDock(std::uint64_t frame) noexcept {
            _pending = Action::Redock;
            _dockFrame = frame;
        }
        Action Resolve(bool hasDock, std::uint64_t frame) noexcept {
            if (_pending == Action::Float ||
                (_pending == Action::Redock && hasDock && frame >= _dockFrame)) {
                _placed = true;
                return std::exchange(_pending, Action::Keep);
            }
            if (_placed) return Action::Keep;
            if (!hasDock) return Action::Wait;
            _placed = true;
            return Action::InitialDock;
        }
    private:
        Action _pending = Action::Keep;
        bool _placed = false;
        std::uint64_t _dockFrame = 0;
    };

    virtual ~EditorLargeWindow() = default;
    [[nodiscard]] std::uint32_t RegisterInto(EditorWindowRegistry& document) const {
        if (document._sealed) return Invalid;
        EditorWindowRegistry group;
        const auto result = Compose(group);
        if (result != Ok) return result;
        if (group._sealed || group._entries.empty()) return Invalid;
        if (group._entries.size() > MaxWindows - document._entries.size()) return Full;
        for (const auto& pane : group._entries)
            if (document.Conflicts(pane.Id, pane.ViewIdentity)) return Invalid;
        document._entries.reserve(document._entries.size() + group._entries.size());
        for (auto& pane : group._entries)
            document._entries.push_back(std::move(pane));
        return Ok;
    }
protected:
    virtual std::uint32_t Compose(EditorWindowRegistry& panes) const = 0;
};

}  // namespace tye::editor

#endif
