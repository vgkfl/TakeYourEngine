#ifndef TYE_EDITOR_TITLEBAR_HPP
#define TYE_EDITOR_TITLEBAR_HPP

#include <cstdint>

struct SDL_Window;

namespace tye::editor {

struct EditorTitlebarState final {
    void* Window = nullptr;
    void* BackgroundColor = nullptr;
    void* Appearance = nullptr;
    void* ColorSpace = nullptr;
    SDL_Window* SdlWindow = nullptr;
    bool FullSizeContentView = false;
    std::int32_t TitleVisibility = 0;
    bool Transparent = false;
    bool HasSeparatorStyle = false;
    std::int32_t SeparatorStyle = 0;
    float Height = 0;
    float DragStart = 0;
    bool DragEnabled = false;
};

bool SetEditorTitlebarIntegrated(SDL_Window*, EditorTitlebarState&) noexcept;
void SetEditorTitlebarDragRegion(EditorTitlebarState&, float height,
                                float start, bool enabled) noexcept;
void RestoreEditorTitlebar(EditorTitlebarState&) noexcept;
void TraceEditorNativeFocusForTest(SDL_Window*) noexcept;

}  // namespace tye::editor

#endif
