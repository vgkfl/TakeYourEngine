#ifndef TYE_EDITOR_LIVE_IMGUI_HOST_HPP
#define TYE_EDITOR_LIVE_IMGUI_HOST_HPP

#include "EditorUiService.hpp"
#include "ReflectionProbeWindow.hpp"
#include "ConsolePanelRenderer.hpp"
#include "ProjectIconCache.hpp"
#include "ProjectPanelRenderer.hpp"
#include "FileIconSettingsPanel.hpp"
#include "EditorTitlebar.hpp"
#include "EditorPlatformWindows.hpp"
#include <EditorWindows/include/Support/tye/editor_windows/Defaults.hpp>

#include <WindowSDL3/include/Interface/tye/window/WindowUiHostApi.hpp>
#include <Render/include/Interface/tye/render/RenderDispatchApi.hpp>

#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <string_view>
#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace tye::editor {

struct NumericEditCache final {
    struct Entry final {
        FrameStamp Stamp{};
        std::uint64_t WindowId = 0;
        std::uint64_t WidgetId = 0;
        std::uint64_t TargetLow = 0;
        std::uint64_t TargetHigh = 0;
        float Values[3]{};
        bool Initialized = false;
        bool Dirty = false;
    };

    Entry* For(const FrameStamp& stamp, const WidgetSnapshot& widget) noexcept {
        Entry* found = nullptr;
        for (std::uint32_t i = 0; i < Count; ++i)
            if (Entries[i].WindowId == widget.WindowId &&
                Entries[i].WidgetId == widget.Id) {
                found = &Entries[i];
                break;
            }
        if (!found) {
            if (Count == Entries.size()) return nullptr;
            found = &Entries[Count++];
        }
        if (found->Stamp.World != stamp.World ||
            found->Stamp.Owner != stamp.Owner ||
            found->Stamp.Instance != stamp.Instance ||
            found->TargetLow != widget.TargetLow ||
            found->TargetHigh != widget.TargetHigh || !found->Initialized) {
            *found = Entry{stamp, widget.WindowId, widget.Id,
                widget.TargetLow, widget.TargetHigh,
                {widget.Numeric.X, widget.Numeric.Y, widget.Numeric.Z}, true};
        }
        return found;
    }

    void Reset() noexcept { Count = 0; }

    std::array<Entry, MaxWidgets> Entries{};
    std::uint32_t Count = 0;
};

struct TextEditCache final {
    struct Entry final {
        WorldHandle World{};
        ModuleGenerationOwner Owner{};
        std::uint64_t Instance = 0;
        std::uint64_t WindowId = 0;
        std::uint64_t WidgetId = 0;
        std::uint64_t TargetLow = 0;
        std::uint64_t TargetHigh = 0;
        WidgetKind Kind = TextField;
        EditorValue Typed{};
        std::string Published;
        std::array<char, MaxTextBytes + 1> Buffer{};
        bool Active = false;
    };

    Entry* For(const FrameStamp& stamp, const WidgetSnapshot& widget) {
        for (auto& entry : Entries) {
            if (entry.WindowId != widget.WindowId ||
                entry.WidgetId != widget.Id) continue;
            if (entry.World != stamp.World || entry.Owner != stamp.Owner ||
                entry.Instance != stamp.Instance || entry.Kind != widget.Kind ||
                entry.TargetLow != widget.TargetLow || entry.TargetHigh != widget.TargetHigh ||
                (entry.Published != widget.Value && !entry.Active)) {
                entry.World = stamp.World;
                entry.Owner = stamp.Owner;
                entry.Instance = stamp.Instance;
                entry.TargetLow = widget.TargetLow;
                entry.TargetHigh = widget.TargetHigh;
                entry.Kind = widget.Kind;
                entry.Active = false;
                entry.Published.assign(widget.Value, widget.ValueSize);
                if (IsTypedValue(widget.Kind))
                    ParseEditorValue(widget.Kind, entry.Published, entry.Typed);
                std::copy_n(widget.Value, widget.ValueSize, entry.Buffer.data());
                entry.Buffer[widget.ValueSize] = '\0';
            }
            return &entry;
        }
        if (Entries.size() >= MaxWidgets) return nullptr;
        Entry entry;
        entry.World = stamp.World;
        entry.Owner = stamp.Owner;
        entry.Instance = stamp.Instance;
        entry.WindowId = widget.WindowId;
        entry.WidgetId = widget.Id;
        entry.TargetLow = widget.TargetLow;
        entry.TargetHigh = widget.TargetHigh;
        entry.Kind = widget.Kind;
        entry.Published.assign(widget.Value, widget.ValueSize);
        if (IsTypedValue(widget.Kind))
            ParseEditorValue(widget.Kind, entry.Published, entry.Typed);
        std::copy_n(widget.Value, widget.ValueSize, entry.Buffer.data());
        Entries.push_back(std::move(entry));
        return &Entries.back();
    }

    std::vector<Entry> Entries;
};

struct PanelChromeState final {
    std::uint32_t Key = 0;
    std::string Title;
    std::string WindowName;
    std::uint64_t WindowId = 0;
    WindowDockHint DockHint = WindowDockHint::Default;
    std::uint32_t DockId = 0;
    std::uint32_t GroupId = 0;
    std::uint32_t OverlayDockId = 0;
    std::uint32_t RestoreViewportId = 0;
    std::uint8_t Edge = 0;
    float Width = 320.f;
    float Height = 300.f;
    std::uint64_t SeenFrame = 0;
    std::uint64_t ContentIdentity = 0;
    bool AutoHide = false;
    bool Expanded = false;
    bool RestoreDock = false;
    bool PendingUndock = false;
    bool PendingRestore = false;
    bool RequestFocus = false;
    bool OverlayPendingDock = false;
    bool AwaitEdgeDrop = false;
    bool NativeDockDragActive = false;
    bool NativeDockDragMoved = false;
    bool DockDragThroughAutoHide = false;
    bool NativeCloseRequested = false;
    bool NativePlacementInitialized = false;
    bool PlacedInDocument = false;
    bool NativeOnly = false;
    bool MenuClosable = false;
    bool MenuCanAutoHide = false;
    bool MenuLockable = false;
    bool MenuLockEnabled = false;
    bool MenuLocked = false;
    std::array<char,128> OutlineQuery{};
    bool OutlineOnlySelected = false;
    bool ShowPropertySearch = false;
    bool FavoritesOnly = false;
    std::array<char,128> PropertyQuery{};
    std::vector<std::uint64_t> FavoriteFields;
};

struct PanelAutoHideGroup final {
    std::uint32_t Id = 0;
    std::uint32_t ViewportId = 0;
    std::uint32_t PendingFocusKey = 0;
    std::vector<std::uint32_t> MemberKeys;
    std::vector<std::string> RestoreSiblingWindows;
    std::uint32_t OverlayDockId = 0;
    std::uint8_t Edge = 0;
    float SplitRatio = .25f;
    float X = 0.f;
    float Y = 0.f;
    float Width = 0.f;
    float Height = 0.f;
    float TabX = 0.f;
    float TabY = 0.f;
    float Thickness = 0.f;
    float RestoreCoverage = 0.f;
    double MouseExitTime = 0;
    bool RestoreAtRoot = false;
    bool Expanded = true;
    bool RequestFocus = true;
    bool ResizeHovered = false;
};

// The Editor owns only SDL_GPU/ImGui chrome. Window owns SDL and the one event
// pump; Render owns the two CAMetalLayer presentations.
class LiveImGuiHost final {
public:
    LiveImGuiHost() = default;
    LiveImGuiHost(const LiveImGuiHost&) = delete;
    LiveImGuiHost& operator=(const LiveImGuiHost&) = delete;
    ~LiveImGuiHost();

    bool AttachUi(const window::WindowUiHostApi&, void* windowInstance) noexcept;
    bool Frame(void* borrowedWindow, std::uint64_t windowId,
               std::span<const window::WindowUiEvent> events,
               UiService& service, const window::WindowUiHostApi& windowApi,
               void* windowInstance, const render::RenderDispatchApi* previewApi = nullptr,
               void* previewInstance = nullptr) noexcept;
    static bool GameCaptureSize(unsigned& width, unsigned& height) noexcept {
        const auto* view = std::getenv("TYE_TEST_EDITOR_CAPTURE_VIEW");
        if (!view || std::string_view(view)!="Game") return false;
        const auto* size = std::getenv("TYE_TEST_EDITOR_GAME_PIXELS");
        if (!size) size="1024x576";
        unsigned w=0, h=0;
        char extra=0;
        if (std::sscanf(size,"%4ux%4u%c",&w,&h,&extra)!=2 ||
            !w || !h || w>4096 || h>4096) return false;
        width=w; height=h;
        return true;
    }
    void ResetInput() noexcept;
    void Shutdown() noexcept;
    void SaveWorldPreview(const render::RenderDispatchApi&, void*,
                          WorldHandle) noexcept;

private:
    bool Initialize(void* borrowedWindow, std::uint64_t windowId) noexcept;
    void DrawPaneMenuActions(std::uint32_t windowId, bool docked);
    void FeedEvents(std::span<const window::WindowUiEvent> events,
                    std::uint64_t windowId) noexcept;
    bool Draw(UiService& service, const window::WindowUiHostApi& windowApi,
              void* windowInstance, const render::RenderDispatchApi*, void*) noexcept;
    bool DrawExitPrompt(UiService&,const window::WindowUiHostApi&,void*)noexcept;
    std::uint64_t _exitPromptRequest=0;
    void DrawTransformGizmo(const SnapshotInfo& info,
                            const std::shared_ptr<World>& domain) noexcept;
    bool Render(void* borrowedWindow) noexcept;
    void SaveUiPreview() noexcept;

    void* _device = nullptr;
    void* _context = nullptr;
    EditorPlatformWindows _platformWindows;
    char* _layoutPath = nullptr;
    std::uint64_t _windowId = 0;
    std::uint64_t _mouseNativeWindow = 0;
    std::uint64_t _uiLease = 0;
    std::uint32_t (*_detachUi)(std::uint64_t) noexcept = nullptr;
    std::uint64_t _frameCount = 0;
    float _uiScale = 1.f;
    std::chrono::steady_clock::time_point _previous{};
    LiveViewportState _views;
    std::string _worldViewportTitle = "World###tye_world_view";
    ProjectPanelRenderer _projectRenderer;
    ProjectIconCache _projectIcons;
    FileIconSettingsPanel _fileIconSettings;
    EditorTitlebarState _titlebar;
    ConsolePanelRenderer _consoleRenderer;
    NumericEditCache _numericEdits;
    TextEditCache _textEdits;
    std::vector<PanelChromeState> _panelChrome;
    std::vector<PanelAutoHideGroup> _autoHideGroups;
    WorldHandle _focusWorld{};
    std::uint64_t _focusInstance = 0;
    std::uint64_t _appliedFocusSerial = 0;
    std::uint64_t _observedWorkspaceFocus = 0;
    std::uint64_t _lastConsoleErrorRevision = 0;
    std::uint32_t _contextWindowId = 0;
    std::uint32_t _dockCloseRequest = 0;
    std::uint32_t _dockLockRequest = 0;
    std::uint32_t _dockFloatRequest = 0;
    WorldHandle _lastConsoleWorld{};
    SimulationMode _lastConsoleMode = SimulationMode::Running;
    bool _consoleModeSeen = false;
    bool _layoutValidated = false;
    bool _documentDrawersReady = false;
    bool _consoleErrorBaselineSeen = false;
    bool _ready = false;
    bool _projectPreviewSaved = false;
    // A failed scene capture must preserve the previous image, rather than
    // replacing it with a UI-only fallback during shutdown.
    bool _worldPreviewAttempted = false;
    bool _showHierarchy = true;
    bool _showInspector = true;
    bool _showWorld = false;
    bool _showGame = false;
    defaults::BottomBar _bottomBar;
    ReflectionProbeWindow _reflectionProbes;
    bool _autoHideTabsRevealed = false;
    bool _resetLayout = false;
    bool _restoreWorkbench = false;
    bool _worldLayoutShowsGame = false;
    bool _collapseDefaultContent = false;
    bool _focusDefaultWorld = false;
    struct LayoutPanelBinding final {
        WindowSnapshot Declaration;
        WorldHandle Target{}; // Invalid follows the active data space.
        bool Open = true;
        WorldHandle Workspace{};
    };
    std::vector<LayoutPanelBinding> _layoutPanelBindings;
    struct WorldWorkspaceWindow final {
        WorldHandle Document{};
        std::uint64_t NativeWindow = 0;
        std::uint64_t FocusSerial = 0;
        ImGuiID Dockspace = 0;
        ImGuiID ViewDockspace = 0;
        float PreferredSideWidth = 0.f; // Logical pixels, zero follows the default layout.
        EditorLargeWindow::Placement Placement;
        bool ResetLayout = false;
        bool DraggingDocumentTab = false;
        bool DraggingNativeTitle = false;
    };
    std::vector<WorldWorkspaceWindow> _worldWorkspaceWindows;
    std::uint32_t _gizmoMode = 1;
    struct GizmoDrag final {
        bool Active = false;
        std::uint32_t Mode = 0;
        std::uint32_t Axis = 0;
        std::uint64_t TargetLow = 0;
        std::uint64_t TargetHigh = 0;
        WorldHandle World{};
        std::uint64_t Instance = 0;
        float Start[3]{};
        float LastSubmitted = 0;
        float MouseX = 0;
        float MouseY = 0;
        float DirectionX = 0;
        float DirectionY = 0;
        float PixelsPerUnit = 1;
    } _gizmoDrag;
};

}  // namespace tye::editor

#endif
