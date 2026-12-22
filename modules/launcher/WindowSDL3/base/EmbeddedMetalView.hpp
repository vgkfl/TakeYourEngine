#ifndef TYE_WINDOW_SDL3_EMBEDDED_METAL_VIEW_HPP
#define TYE_WINDOW_SDL3_EMBEDDED_METAL_VIEW_HPP

#include <cstdint>

struct SDL_Window;

namespace tye::window {

struct EmbeddedMetalView final {
    void* NativeView = nullptr;
    void* NativeLayer = nullptr;
};

bool CreateEmbeddedMetalView(SDL_Window*, EmbeddedMetalView&) noexcept;
bool MoveEmbeddedMetalView(EmbeddedMetalView, SDL_Window*, bool underSingleUiLayer = false) noexcept;
bool SetRootMetalViewVisible(void*, bool) noexcept;
bool RootMetalLayerVisible(void*) noexcept;
bool LayoutEmbeddedMetalView(EmbeddedMetalView, std::int32_t x,
                             std::int32_t y, std::uint32_t width,
                             std::uint32_t height, bool visible,
                             std::int32_t& pixelWidth,
                             std::int32_t& pixelHeight,
                             bool refreshOnly = false) noexcept;
void DestroyEmbeddedMetalView(EmbeddedMetalView&) noexcept;

}  // namespace tye::window

#endif
