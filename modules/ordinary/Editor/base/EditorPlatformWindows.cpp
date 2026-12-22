#include "EditorPlatformWindows.hpp"
#include "EditorTitlebar.hpp"

#include <imgui_impl_sdlgpu3.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <string>
#include <string_view>

namespace tye::editor {
namespace {

bool IsWorldWorkspace(const ImGuiViewport* viewport) noexcept {
    const auto* owner = static_cast<const ImGuiViewportP*>(viewport)->Window;
    return owner && owner->WindowClass.ClassId == ImHashStr(WorldDocumentDockClass);
}

}  // namespace

EditorPlatformWindows* EditorPlatformWindows::Current() noexcept {
    return static_cast<EditorPlatformWindows*>(ImGui::GetIO().UserData);
}

SDL_Window* EditorPlatformWindows::Window(ImGuiViewport* viewport) noexcept {
    return viewport && viewport->PlatformHandle
        ? SDL_GetWindowFromID(static_cast<SDL_WindowID>(
              reinterpret_cast<std::uintptr_t>(viewport->PlatformHandle)))
        : nullptr;
}

void EditorPlatformWindows::Install(
    SDL_Window* mainWindow, SDL_GPUDevice* device, std::uint64_t lease,
    std::uint32_t (*close)(std::uint64_t, std::uint64_t) noexcept) {
    _mainWindow = mainWindow;
    _silent = (SDL_GetWindowFlags(mainWindow) & SDL_WINDOW_HIDDEN) != 0;
    _device = device;
    _lease = lease;
    _close = close;
    auto& io = ImGui::GetIO();
    io.UserData = this;
    io.ConfigFlags |= ImGuiConfigFlags_ViewportsEnable;
    io.BackendFlags |= ImGuiBackendFlags_PlatformHasViewports | ImGuiBackendFlags_HasMouseHoveredViewport;
    io.BackendPlatformName = "tye_window_sdl3_ui_lease";
    auto& platform = ImGui::GetPlatformIO();
    platform.Platform_CreateWindow = CreateWindow;
    platform.Platform_DestroyWindow = DestroyWindow;
    platform.Platform_ShowWindow = ShowWindow;
    platform.Platform_UpdateWindow = UpdateWindow;
    platform.Platform_SetWindowPos = SetWindowPos;
    platform.Platform_GetWindowPos = GetWindowPos;
    platform.Platform_SetWindowSize = SetWindowSize;
    platform.Platform_GetWindowSize = GetWindowSize;
    platform.Platform_GetWindowFramebufferScale = GetFramebufferScale;
    platform.Platform_SetWindowTitle = SetWindowTitle;
    platform.Platform_SetWindowAlpha = SetWindowAlpha;
    platform.Platform_SetWindowFocus = SetWindowFocus;
    platform.Platform_GetWindowFocus = GetWindowFocus;
    platform.Platform_GetWindowMinimized = GetWindowMinimized;
    platform.Renderer_CreateWindow = CreateRenderer;
    platform.Renderer_DestroyWindow = DestroyRenderer;
    platform.Renderer_RenderWindow = RenderWindow;
    auto* main = ImGui::GetMainViewport();
    main->PlatformHandle = reinterpret_cast<void*>(
        static_cast<std::uintptr_t>(SDL_GetWindowID(mainWindow)));
#if defined(__APPLE__)
    main->PlatformHandleRaw = SDL_GetPointerProperty(
        SDL_GetWindowProperties(mainWindow),
        SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, nullptr);
#endif
    RefreshMonitors();
}

void EditorPlatformWindows::BeginFrame(
    const window::WindowUiHostApi& api, void* instance) noexcept {
    _frameApi = &api;
    _frameInstance = instance;
    TraceEditorNativeFocusForTest(_mainWindow);
}

void EditorPlatformWindows::EndFrame() noexcept {
    _frameApi = nullptr;
    _frameInstance = nullptr;
}

void EditorPlatformWindows::Uninstall() noexcept {
    ImGui::DestroyPlatformWindows();
    auto& io = ImGui::GetIO();
    auto& platform = ImGui::GetPlatformIO();
    platform.ClearPlatformHandlers();
    platform.ClearRendererHandlers();
    io.BackendFlags &= ~(ImGuiBackendFlags_PlatformHasViewports | ImGuiBackendFlags_HasMouseHoveredViewport);
    io.ConfigFlags &= ~ImGuiConfigFlags_ViewportsEnable;
    io.BackendPlatformName = nullptr;
    io.UserData = nullptr;
    _frameApi = nullptr;
    _frameInstance = nullptr;
    _mainWindow = nullptr;
    _silent = false;
    _device = nullptr;
    _lease = 0;
    _close = nullptr;
}

void EditorPlatformWindows::RefreshMonitors() noexcept {
    auto& monitors = ImGui::GetPlatformIO().Monitors;
    monitors.resize(0);
    int count = 0;
    SDL_DisplayID* displays = SDL_GetDisplays(&count);
    for (int index = 0; displays && index < count; ++index) {
        SDL_Rect bounds{};
        if (!SDL_GetDisplayBounds(displays[index], &bounds) ||
            bounds.w <= 0 || bounds.h <= 0) continue;
        ImGuiPlatformMonitor monitor{};
        monitor.MainPos = monitor.WorkPos =
            {static_cast<float>(bounds.x), static_cast<float>(bounds.y)};
        monitor.MainSize = monitor.WorkSize =
            {static_cast<float>(bounds.w), static_cast<float>(bounds.h)};
        if (SDL_GetDisplayUsableBounds(displays[index], &bounds) &&
            bounds.w > 0 && bounds.h > 0) {
            monitor.WorkPos = {static_cast<float>(bounds.x),
                               static_cast<float>(bounds.y)};
            monitor.WorkSize = {static_cast<float>(bounds.w),
                                static_cast<float>(bounds.h)};
        }
        monitor.DpiScale = SDL_GetDisplayContentScale(displays[index]);
        if (monitor.DpiScale > 0.f) monitors.push_back(monitor);
    }
    SDL_free(displays);
    if (monitors.empty() && _mainWindow) {
        int x = 0, y = 0, width = 1, height = 1;
        SDL_GetWindowPosition(_mainWindow, &x, &y);
        SDL_GetWindowSize(_mainWindow, &width, &height);
        ImGuiPlatformMonitor fallback{};
        fallback.MainPos = fallback.WorkPos =
            {static_cast<float>(x), static_cast<float>(y)};
        fallback.MainSize = fallback.WorkSize =
            {static_cast<float>(std::max(width, 1)),
             static_cast<float>(std::max(height, 1))};
        fallback.DpiScale = 1.f;
        monitors.push_back(fallback);
    }
}

bool EditorPlatformWindows::OwnsWindow(std::uint64_t id) const noexcept {
    if (!id) return false;
    for (auto* viewport : ImGui::GetPlatformIO().Viewports)
        if (reinterpret_cast<std::uintptr_t>(viewport->PlatformHandle) == id)
            return true;
    return false;
}

ImVec2 EditorPlatformWindows::MainOrigin() const noexcept {
    return ImGui::GetMainViewport()->Pos;
}

void EditorPlatformWindows::HandleWindowEvent(
    const window::WindowUiEvent& event) noexcept {
    if (event.Kind == window::UiEventKind::DisplayChanged) {
        RefreshMonitors();
        return;
    }
    for (auto* viewport : ImGui::GetPlatformIO().Viewports) {
        if (reinterpret_cast<std::uintptr_t>(viewport->PlatformHandle) !=
            event.WindowId) continue;
        if (event.Kind == window::UiEventKind::Close)
            viewport->PlatformRequestClose = true;
        else if (event.Kind == window::UiEventKind::Moved)
            viewport->PlatformRequestMove = true;
        else if (event.Kind == window::UiEventKind::Resized)
            viewport->PlatformRequestResize = true;
        break;
    }
}

void EditorPlatformWindows::CreateWindow(ImGuiViewport* viewport) {
    auto* host = Current();
    if (!host || !host->_frameApi || !host->_frameInstance) return;
    std::uint32_t flags = 0;
    if (viewport->Flags & ImGuiViewportFlags_NoDecoration)
        flags |= window::UiViewportBorderless;
    if (viewport->Flags & ImGuiViewportFlags_NoTaskBarIcon)
        flags |= window::UiViewportUtility;
    if (viewport->Flags & ImGuiViewportFlags_TopMost)
        flags |= window::UiViewportTopMost;
    constexpr std::string_view title = "Editor panel";
    void* borrowed = nullptr;
    std::uint64_t id = 0;
    if (!host->_frameApi->OpenUiViewport(host->_frameInstance, host->_lease,
            title.data(), static_cast<std::uint32_t>(title.size()),
            static_cast<std::uint32_t>(std::max(1.f, viewport->Size.x)),
            static_cast<std::uint32_t>(std::max(1.f, viewport->Size.y)),
            flags, &borrowed, &id)) return;
    if (!borrowed || !id) {
        if (id && !host->_close(host->_lease, id)) std::terminate();
        return;
    }
    viewport->PlatformHandle = reinterpret_cast<void*>(
        static_cast<std::uintptr_t>(id));
    if (IsWorldWorkspace(viewport))
        SDL_SetBooleanProperty(SDL_GetWindowProperties(static_cast<SDL_Window*>(borrowed)),
            window::UiWorldWorkspaceWindowProperty, true);
}

void EditorPlatformWindows::DestroyWindow(ImGuiViewport* viewport) {
    if (viewport == ImGui::GetMainViewport()) {
        viewport->PlatformHandle = nullptr;
        viewport->PlatformUserData = nullptr;
        return;
    }
    auto* host = Current();
    const auto id = reinterpret_cast<std::uintptr_t>(viewport->PlatformHandle);
    if (id && (!host || !host->_close || !host->_close(host->_lease, id)))
        std::terminate();
    viewport->PlatformHandle = nullptr;
    viewport->PlatformUserData = nullptr;
}

void EditorPlatformWindows::ShowWindow(ImGuiViewport* viewport) {
    if (const auto* host = Current(); host && host->_silent) return;
    if (auto* window = Window(viewport)) {
        // Tooltips are native viewports too. Showing one must not take the
        // keyboard away from its owner (and leave no key window on dismissal).
        SDL_SetWindowFocusable(window,
            !(viewport->Flags & ImGuiViewportFlags_NoInputs));
        const auto* previous = SDL_GetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN);
        const bool hadHint = previous != nullptr;
        const std::string savedHint = previous ? previous : "";
        SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN,
            (viewport->Flags & (ImGuiViewportFlags_NoFocusOnAppearing |
                                ImGuiViewportFlags_NoInputs)) ? "0" : "1");
        SDL_ShowWindow(window);
        if (hadHint)
            SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN, savedHint.c_str());
        else
            SDL_ResetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN);
    }
}

void EditorPlatformWindows::UpdateWindow(ImGuiViewport* viewport) {
    auto* window = Window(viewport);
    const bool recreate = !window;
    if (recreate) {
        CreateWindow(viewport);
        window = Window(viewport);
        if (!window) return;
        SetWindowPos(viewport, viewport->Pos);
        SetWindowSize(viewport, viewport->Size);
    }
    if (!viewport->RendererUserData) CreateRenderer(viewport);

    // ImGui keeps a moving viewport unfocused on appearance so the original
    // window can still receive the drop. Set the native stacking independently
    // of focus, before ShowWindow on the first frame and until the drag ends.
    const auto* moving = ImGui::GetCurrentContext()->MovingWindow;
    const bool dragging = moving && moving->RootWindowDockTree->Viewport == viewport;
    const bool topMost = dragging || (viewport->Flags & ImGuiViewportFlags_TopMost);
    const auto flags = SDL_GetWindowFlags(window);
    if (topMost != ((flags & SDL_WINDOW_ALWAYS_ON_TOP) != 0))
        SDL_SetWindowAlwaysOnTop(window, topMost);

    // Restore focusability after a newly dragged viewport's temporary NoInputs
    // state without making an already focused window resign during a move.
    if (!(viewport->Flags & ImGuiViewportFlags_NoInputs) &&
        (flags & SDL_WINDOW_NOT_FOCUSABLE))
        SDL_SetWindowFocusable(window, true);
    if (recreate) ShowWindow(viewport);
}

void EditorPlatformWindows::SetWindowPos(ImGuiViewport* viewport, ImVec2 pos) {
    if (auto* window = Window(viewport))
        SDL_SetWindowPosition(window, static_cast<int>(pos.x),
                             static_cast<int>(pos.y));
}

ImVec2 EditorPlatformWindows::GetWindowPos(ImGuiViewport* viewport) {
    int x = 0, y = 0;
    if (auto* window = Window(viewport)) {
        SDL_GetWindowPosition(window, &x, &y);
        return {static_cast<float>(x), static_cast<float>(y)};
    }
    return viewport->Pos;
}

void EditorPlatformWindows::SetWindowSize(ImGuiViewport* viewport,
                                           ImVec2 size) {
    if (auto* window = Window(viewport))
        SDL_SetWindowSize(window, static_cast<int>(std::max(1.f, size.x)),
                          static_cast<int>(std::max(1.f, size.y)));
}

ImVec2 EditorPlatformWindows::GetWindowSize(ImGuiViewport* viewport) {
    int width = 0, height = 0;
    if (auto* window = Window(viewport)) {
        SDL_GetWindowSize(window, &width, &height);
        return {static_cast<float>(width), static_cast<float>(height)};
    }
    return viewport->Size;
}

ImVec2 EditorPlatformWindows::GetFramebufferScale(ImGuiViewport* viewport) {
    int width = 0, height = 0, pixelsX = 0, pixelsY = 0;
    if (auto* window = Window(viewport)) {
        SDL_GetWindowSize(window, &width, &height);
        SDL_GetWindowSizeInPixels(window, &pixelsX, &pixelsY);
    }
    return {width > 0 ? static_cast<float>(pixelsX) / width : 1.f,
            height > 0 ? static_cast<float>(pixelsY) / height : 1.f};
}

void EditorPlatformWindows::SetWindowTitle(ImGuiViewport* viewport,
                                            const char* title) {
    if (auto* window = Window(viewport)) SDL_SetWindowTitle(window, title);
}

void EditorPlatformWindows::SetWindowAlpha(ImGuiViewport* viewport,
                                            float alpha) {
    if (auto* window = Window(viewport)) SDL_SetWindowOpacity(window, alpha);
}

void EditorPlatformWindows::SetWindowFocus(ImGuiViewport* viewport) {
    if (const auto* host = Current(); host && host->_silent) return;
    if (auto* window = Window(viewport)) SDL_RaiseWindow(window);
}

bool EditorPlatformWindows::GetWindowFocus(ImGuiViewport* viewport) {
    auto* window = Window(viewport);
    return window && (SDL_GetWindowFlags(window) & SDL_WINDOW_INPUT_FOCUS);
}

bool EditorPlatformWindows::GetWindowMinimized(ImGuiViewport* viewport) {
    auto* window = Window(viewport);
    return window && (SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED);
}

void EditorPlatformWindows::CreateRenderer(ImGuiViewport* viewport) {
    auto* host = Current();
    auto* window = Window(viewport);
    if (!host || !host->_device || !window || viewport->RendererUserData)
        return;
    if (!SDL_ClaimWindowForGPUDevice(host->_device, window)) return;
    if (!SDL_SetGPUSwapchainParameters(host->_device, window,
            SDL_GPU_SWAPCHAINCOMPOSITION_SDR,
            SDL_GPU_PRESENTMODE_VSYNC)) {
        SDL_ReleaseWindowFromGPUDevice(host->_device, window);
        return;
    }
    viewport->RendererUserData = window;
}

void EditorPlatformWindows::DestroyRenderer(ImGuiViewport* viewport) {
    auto* host = Current();
    if (host && host->_device && viewport->RendererUserData) {
        SDL_WaitForGPUIdle(host->_device);
        ImGui_ImplSDLGPU3_ReleaseViewportFrameData(viewport->ID);
        SDL_ReleaseWindowFromGPUDevice(host->_device,
            static_cast<SDL_Window*>(viewport->RendererUserData));
    }
    viewport->RendererUserData = nullptr;
}

void EditorPlatformWindows::RenderWindow(ImGuiViewport* viewport, void*) {
    auto* host = Current();
    if (!host || !host->_device || !viewport->RendererUserData) return;
    auto* command = SDL_AcquireGPUCommandBuffer(host->_device);
    if (!command) return;
    SDL_GPUTexture* swapchain = nullptr;
    if (!SDL_AcquireGPUSwapchainTexture(command,
            static_cast<SDL_Window*>(viewport->RendererUserData),
            &swapchain, nullptr, nullptr)) {
        SDL_CancelGPUCommandBuffer(command);
        return;
    }
    if (swapchain) {
        ImGui_ImplSDLGPU3_PrepareDrawData(viewport->DrawData, command);
        SDL_GPUColorTargetInfo target{};
        target.texture = swapchain;
        target.load_op = SDL_GPU_LOADOP_CLEAR;
        target.store_op = SDL_GPU_STOREOP_STORE;
        target.clear_color = SDL_FColor{0, 0, 0, IsWorldWorkspace(viewport) ? 0.f : 1.f};
        auto* pass = SDL_BeginGPURenderPass(command, &target, 1, nullptr);
        if (!pass) {
            SDL_CancelGPUCommandBuffer(command);
            return;
        }
        ImGui_ImplSDLGPU3_RenderDrawData(viewport->DrawData, command, pass);
        SDL_EndGPURenderPass(pass);
    }
    SDL_SubmitGPUCommandBuffer(command);
}

}  // namespace tye::editor
