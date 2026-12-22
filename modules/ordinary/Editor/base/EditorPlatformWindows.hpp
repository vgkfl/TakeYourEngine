#ifndef TYE_EDITOR_PLATFORM_WINDOWS_HPP
#define TYE_EDITOR_PLATFORM_WINDOWS_HPP

#include <WindowSDL3/include/Interface/tye/window/WindowUiHostApi.hpp>

#include <imgui.h>
#include <SDL3/SDL.h>

#include <cstdint>

namespace tye::editor {

inline constexpr char WorldDocumentDockClass[] = "TYE/WorldDocuments";

class EditorPlatformWindows final {
public:
    void Install(SDL_Window* mainWindow, SDL_GPUDevice* device,
                 std::uint64_t lease,
                 std::uint32_t (*close)(std::uint64_t,
                                        std::uint64_t) noexcept);
    void BeginFrame(const window::WindowUiHostApi& api,
                    void* instance) noexcept;
    void EndFrame() noexcept;
    void Uninstall() noexcept;
    void RefreshMonitors() noexcept;
    void HandleWindowEvent(const window::WindowUiEvent& event) noexcept;
    bool OwnsWindow(std::uint64_t id) const noexcept;
    ImVec2 MainOrigin() const noexcept;

private:
    static EditorPlatformWindows* Current() noexcept;
    static SDL_Window* Window(ImGuiViewport* viewport) noexcept;
    static void CreateWindow(ImGuiViewport* viewport);
    static void DestroyWindow(ImGuiViewport* viewport);
    static void ShowWindow(ImGuiViewport* viewport);
    static void UpdateWindow(ImGuiViewport* viewport);
    static void SetWindowPos(ImGuiViewport* viewport, ImVec2 pos);
    static ImVec2 GetWindowPos(ImGuiViewport* viewport);
    static void SetWindowSize(ImGuiViewport* viewport, ImVec2 size);
    static ImVec2 GetWindowSize(ImGuiViewport* viewport);
    static ImVec2 GetFramebufferScale(ImGuiViewport* viewport);
    static void SetWindowTitle(ImGuiViewport* viewport, const char* title);
    static void SetWindowAlpha(ImGuiViewport* viewport, float alpha);
    static void SetWindowFocus(ImGuiViewport* viewport);
    static bool GetWindowFocus(ImGuiViewport* viewport);
    static bool GetWindowMinimized(ImGuiViewport* viewport);
    static void CreateRenderer(ImGuiViewport* viewport);
    static void DestroyRenderer(ImGuiViewport* viewport);
    static void RenderWindow(ImGuiViewport* viewport, void*);

    const window::WindowUiHostApi* _frameApi = nullptr;
    void* _frameInstance = nullptr;
    SDL_Window* _mainWindow = nullptr;
    bool _silent = false;
    SDL_GPUDevice* _device = nullptr;
    std::uint64_t _lease = 0;
    std::uint32_t (*_close)(std::uint64_t,
                            std::uint64_t) noexcept = nullptr;
};

}  // namespace tye::editor

#endif
