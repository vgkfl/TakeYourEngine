#ifndef TYE_WINDOW_SDL3_UI_HOST_API_HPP
#define TYE_WINDOW_SDL3_UI_HOST_API_HPP

#include <array>
#include <cstdint>

#include <ModuleSdk/include/Support/tye/common/Handle.hpp>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>

namespace tye::window {

inline constexpr TypeId UiHostControlType =
    MakeTypeId("tye.window.sdl3.ui_host");
inline constexpr std::uint32_t MaxUiEvents = 128;
inline constexpr std::uint32_t MaxUiTextBytes = 256;
inline constexpr std::uint32_t MaxUiViewports = 16;
inline constexpr char UiWorldWorkspaceWindowProperty[] = "tye.window.ui.world_workspace";

enum UiViewportFlags : std::uint32_t {
    UiViewportBorderless = 1u << 0,
    UiViewportUtility = 1u << 1,
    UiViewportTopMost = 1u << 2,
};

enum class UiEventKind : std::uint32_t {
    Quit = 1,
    Close = 2,
    FocusGained = 3,
    FocusLost = 4,
    Resized = 5,
    KeyDown = 6,
    KeyUp = 7,
    MouseMove = 8,
    MouseDown = 9,
    MouseUp = 10,
    MouseWheel = 11,
    TextInput = 12,
    Moved = 13,
    MouseEnter = 14,
    MouseLeave = 15,
    DisplayChanged = 16,
};

struct WindowUiEvent final {
    std::uint64_t Sequence = 0;
    std::uint64_t WindowId = 0;
    UiEventKind Kind = UiEventKind::Quit;
    std::uint32_t Button = 0;
    std::uint32_t Scancode = 0;
    std::uint32_t Keycode = 0;
    std::uint32_t Modifiers = 0;
    std::uint32_t Repeat = 0;
    float X = 0;
    float Y = 0;
    float DeltaX = 0;
    float DeltaY = 0;
    std::uint32_t TextBytes = 0;
    std::uint32_t TextTruncated = 0;
    std::array<char, MaxUiTextBytes> Text{};
};

struct WindowUiEventBatch final {
    std::uint64_t LatestSequence = 0;
    std::uint32_t EventCount = 0;
};

enum class UiEventReadResult : std::uint32_t {
    Ok = 0,
    Full = 1,
    Overrun = 2,
    Invalid = 3,
    Inactive = 4,
};

struct WindowUiHostApi final {
    static constexpr TypeId TyeControlType = UiHostControlType;
    static constexpr std::uint32_t TyeInterfaceVersion = 7;
    static constexpr std::uint64_t TyeContractHash =
        MakeTypeId("tye.window.sdl3.ui_host.v7.world_selection;ui-lease-exit-request;expected-request-decision");

    // SDL_Window* is borrowed on ProcessMain only for this Command run.
    std::uint32_t (*BorrowMainWindow)(void*, void** window,
                                      std::uint64_t* windowId) noexcept = nullptr;
    // POD copies only: no SDL_Event pointers or SDL ABI escape this interface.
    UiEventReadResult (*ReadEvents)(void*, std::uint64_t after,
                                    WindowUiEvent*, std::uint32_t capacity,
                                    WindowUiEventBatch*) noexcept = nullptr;
    // The Static UI owns layout; the view must already be requested by its
    // WorldLocal Control. windowId names the owning main or UI window;
    // coordinates are logical points local to that window.
    std::uint32_t (*SetPanelLayout)(void*, WorldHandle owner,
                                    std::uint64_t viewIdentity,
                                    std::uint64_t windowId,
                                    std::int32_t x, std::int32_t y,
                                    std::uint32_t width, std::uint32_t height,
                                    std::uint32_t visible,
                                    std::uint32_t focused) noexcept = nullptr;
    // The UI GPU swapchain claim outlives a Command run. This lease pins the
    // Static SDL window until the UI releases its GPU claim and detaches.
    std::uint32_t (*AttachUi)(void*, void** window,
                              std::uint64_t* windowId,
                              std::uint64_t* leaseId) noexcept = nullptr;
    // The caller may retain only this release function and lease ID beyond a
    // Control borrow. The active lease keeps the Window generation resident;
    // all other Control functions and SDL pointers remain borrow-scoped.
    std::uint32_t (*DetachUi)(std::uint64_t leaseId) noexcept = nullptr;
    // Text input is active only for this UI lease. Call on ProcessMain while
    // borrowing the Static Control; DetachUi also disables it automatically.
    std::uint32_t (*SetTextInputEnabled)(void*, std::uint64_t leaseId,
                                         std::uint32_t enabled) noexcept = nullptr;
    // Secondary Editor windows share the main UI lease and are created on
    // ProcessMain. The renderer releases its GPU claim before CloseUiViewport.
    std::uint32_t (*OpenUiViewport)(void*, std::uint64_t leaseId,
                                    const char* title, std::uint32_t titleBytes,
                                    std::uint32_t width, std::uint32_t height,
                                    std::uint32_t flags, void** window,
                                    std::uint64_t* windowId) noexcept = nullptr;
    // Retainable with the lease ID for ImGui platform-window shutdown.
    std::uint32_t (*CloseUiViewport)(std::uint64_t leaseId,
                                     std::uint64_t windowId) noexcept = nullptr;
    // Select the registered World that owns the active document's input and
    // embedded targets. The live UI lease and ProcessMain are required.
    std::uint32_t (*SelectWorld)(void*, std::uint64_t leaseId,
                                 WorldHandle world) noexcept = nullptr;
    // The ProcessMain UI lease decides a close request before Host exit sticks.
    std::uint32_t (*ReadExitRequest)(void*,std::uint64_t leaseId,std::uint64_t* request)noexcept=nullptr;
    std::uint32_t (*ResolveExitRequest)(void*,std::uint64_t leaseId,std::uint64_t request,std::uint32_t confirm)noexcept=nullptr;
};

}  // namespace tye::window

#endif
