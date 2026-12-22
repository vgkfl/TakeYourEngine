#ifndef TYE_WINDOW_SDL3_WINDOW_SERVICE_HPP
#define TYE_WINDOW_SDL3_WINDOW_SERVICE_HPP

#include "PointerEventJournal.hpp"
#include "EmbeddedMetalView.hpp"

#include <cstdint>
#include <array>
#include <mutex>
#include <vector>

#include <WindowSDL3/include/Interface/tye/window/WindowPointerApi.hpp>
#include <WindowSDL3/include/Interface/tye/window/WindowSDL3Api.hpp>
#include <WindowSDL3/include/Interface/tye/window/WindowUiHostApi.hpp>

struct SDL_Window;

namespace tye::window {

struct WorldKey final {
    std::uint32_t Index = 0;
    std::uint32_t Generation = 0;
    friend bool operator==(WorldKey, WorldKey) = default;
};

enum class PresentationAction : std::uint8_t { Present, Close };

struct PresentationRequest final {
    WorldKey Owner{};
    std::uint64_t ViewIdentity = 0;
    PresentationAction Action = PresentationAction::Present;
    std::array<std::uint8_t, 64> Source{};
    std::uint32_t SourceBytes = 0;
    // A deferred request can be replaced by the next publication for the view.
    std::uint64_t DeferredSurface = 0;
    bool Background = false;
};

struct PresentationRequestBatch final {
    std::array<PresentationRequest, MaxAdditionalWindows + 1> Requests{};
    std::uint32_t Count = 0;
};

class WindowService final {
public:
    explicit WindowService(bool visible = true);
    ~WindowService();
    WindowService(const WindowService&) = delete;
    WindowService& operator=(const WindowService&) = delete;

    bool Pump() noexcept;
    bool BeginQuiesce() noexcept;
    bool Pause(bool) noexcept;
    bool EnsureActive(WorldKey) noexcept;
    bool Activate(WorldKey) noexcept;
    bool SelectUiWorld(std::uint64_t leaseId, WorldKey) noexcept;
    bool RegisterWorld(WorldKey) noexcept;
    bool UnregisterWorld(WorldKey) noexcept;
    std::vector<WorldKey> BoundWorlds() const;
    void Forget(WorldKey) noexcept;
    bool QueuePresentation(WorldKey, std::uint64_t, PresentationAction,
                           const void*, std::uint32_t) noexcept;
    void DeferPresentation(const PresentationRequest&, std::uint64_t surface) noexcept;
    PresentationRequestBatch TakePresentations() noexcept;
    bool Read(WorldKey, InputSnapshot&) const noexcept;
    bool ExitRequested() const noexcept;
    bool ReadExitRequest(std::uint64_t,std::uint64_t&)const noexcept;
    bool ResolveExitRequest(std::uint64_t,std::uint64_t,bool)noexcept;
    PointerReadResult ReadGameUiEvents(WorldKey,std::uint64_t,WindowUiEvent*,std::uint32_t,
                                       PointerBatchInfo*,std::uint32_t*) const noexcept;
    bool SetGameTextInput(WorldKey,bool) noexcept;
    PointerReadResult ReadPointerEvents(WorldKey, std::uint64_t,
                                        PointerEvent*, std::uint32_t,
                                        PointerBatchInfo*) const noexcept;
    bool ReadTarget(WorldKey, PresentationTarget&) const noexcept;
    bool ReadActiveTarget(PresentationTarget&) const noexcept;
    bool OpenView(WorldKey, std::uint64_t, const char*, std::uint32_t,
                  std::uint32_t, std::uint32_t) noexcept;
    bool OpenEmbeddedView(WorldKey, std::uint64_t) noexcept;
    bool SetPanelLayout(WorldKey, std::uint64_t, std::int32_t, std::int32_t,
                        std::uint32_t, std::uint32_t, bool, bool,
                        std::uint64_t windowId = 0) noexcept;
    bool ReadView(WorldKey, std::uint64_t, InputSnapshot&) const noexcept;
    bool ReadViewTarget(WorldKey, std::uint64_t, PresentationTarget&) const noexcept;
    bool CloseView(WorldKey, std::uint64_t) noexcept;
    bool BorrowMainWindow(void*&, std::uint64_t&) const noexcept;
    bool AttachUi(void*&, std::uint64_t&, std::uint64_t&) noexcept;
    bool IsUiAttached() const noexcept;
    bool DetachUi(std::uint64_t) noexcept;
    bool SetTextInputEnabled(std::uint64_t, bool) noexcept;
    bool OpenUiViewport(std::uint64_t, const char*, std::uint32_t,
                        std::uint32_t, std::uint32_t, std::uint32_t,
                        void*&, std::uint64_t&) noexcept;
    bool CloseUiViewport(std::uint64_t, std::uint64_t) noexcept;
    UiEventReadResult ReadUiEvents(std::uint64_t, WindowUiEvent*,
                                   std::uint32_t,
                                   WindowUiEventBatch&) const noexcept;
    bool Shutdown() noexcept;

private:
    struct AdditionalWindow final {
        WorldKey Owner{};
        std::uint64_t ViewIdentity = 0;
        SDL_Window* Window = nullptr;
        void* MetalView = nullptr;
        InputSnapshot Snapshot{};
        std::uint32_t Keys = 0;
        std::uint32_t Buttons = 0;
        std::int32_t LogicalWidth = 0;
        std::int32_t LogicalHeight = 0;
        PointerEventJournal PointerEvents;
    };
    struct EmbeddedView final {
        WorldKey Owner{};
        std::uint64_t ViewIdentity = 0;
        std::uint64_t SurfaceIdentity = 0;
        std::uint64_t WindowId = 0;
        EmbeddedMetalView Native{};
        InputSnapshot Snapshot{};
        PointerEventJournal PointerEvents;
        std::uint32_t Keys = 0;
        std::uint32_t Buttons = 0;
        std::int32_t X = 0;
        std::int32_t Y = 0;
        std::uint32_t Width = 0;
        std::uint32_t Height = 0;
        std::uint64_t LayoutOrder = 0;
        bool LaidOut = false;
        bool Visible = false;
        bool Focused = false;
    };
    void RefreshSize() noexcept;
    void PushPointer(PointerEventKind, std::uint32_t, float, float) noexcept;
    void CloseAdditional(AdditionalWindow&) noexcept;
    void CloseEmbedded(EmbeddedView&) noexcept;
    void ForgetLocked(WorldKey) noexcept;
    bool ActivateLocked(WorldKey) noexcept;
    void RemovePresentations(WorldKey, std::uint64_t) noexcept;
    void PushUiEvent(const WindowUiEvent&) noexcept;
    void PushGameUiEvent(WindowUiEvent) noexcept;
    bool UpdateTextInputLocked() noexcept;

    struct WorldRegistration final {
        WorldKey Key{};
        std::uint32_t References = 0;
        double MouseTotalX = 0;
        double MouseTotalY = 0;
        double MouseRightDragTotalX = 0;
        double MouseRightDragTotalY = 0;
    };

    mutable std::mutex _mutex;
    SDL_Window* _window = nullptr;
    std::array<SDL_Window*, MaxUiViewports> _uiViewports{};
    SDL_Window* _uiTextInputWindow = nullptr;
    void* _metalView = nullptr;
    std::uint32_t _keys = 0;
    std::uint32_t _buttons = 0;
    InputSnapshot _snapshot{};
    PointerEventJournal _pointerEvents;
    std::int32_t _logicalWidth = 0;
    std::int32_t _logicalHeight = 0;
    WorldKey _active{};
    WorldKey _capturedOwner{};
    std::uint64_t _capturedViewIdentity = 0;
    std::array<AdditionalWindow, MaxAdditionalWindows> _additional{};
    std::array<EmbeddedView, MaxAdditionalWindows + MaxUiViewports + 1> _embedded{};
    std::uint64_t _nextEmbeddedIdentity = 1;
    std::uint64_t _nextLayoutOrder = 0;
    PresentationRequestBatch _presentations{};
    std::array<WindowUiEvent, MaxUiEvents> _uiEvents{};
    std::uint64_t _uiEventSequence = 0;
    std::uint64_t _uiLeaseId = 0;
    std::uint64_t _exitRequest=0,_nextExitRequest=1;
    void RequestExitLocked()noexcept;
    void ConfirmExitLocked()noexcept;
    bool _uiTextInputEnabled = false;
    bool _editorTextInputWanted=false,_gameTextInputWanted=false;
    WorldKey _gameTextOwner{};
    std::array<WindowUiEvent,MaxUiEvents> _gameUiEvents{};
    std::uint64_t _gameUiSequence=0,_gameUiRouteStart=0;
    std::uint32_t _gameUiCount=0;
    std::int32_t _minimumBeforeUiWidth = 0;
    std::int32_t _minimumBeforeUiHeight = 0;
    std::int32_t _uiMinimumWidth = 0;
    std::int32_t _uiMinimumHeight = 0;
    std::uint32_t _uiEventHead = 0;
    std::uint32_t _uiEventCount = 0;
    std::vector<WorldRegistration> _worlds;
    bool _sdlReady = false;
    bool _visible = true;
    bool _startupRaisePending = true;
    bool _paused = false;
    bool _stopped = false;
};

}  // namespace tye::window

#endif
