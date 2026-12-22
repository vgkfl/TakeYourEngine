#ifndef TYE_EDITOR_PROJECT_PREVIEW_HPP
#define TYE_EDITOR_PROJECT_PREVIEW_HPP

#include <cstdint>

namespace tye::editor {

bool ProjectPreviewEnabled(const char* layoutPath) noexcept;
// Pixels are caller-owned, top-left RGBA8. Only a complete encoded image
// atomically replaces the project's fixed .tye/last-preview.png file.
bool SaveProjectPreview(const char* layoutPath, const std::uint8_t* pixels,
                        std::uint32_t width, std::uint32_t height,
                        std::uint32_t rowBytes) noexcept;

}  // namespace tye::editor

#endif
