#ifndef TYE_EDITOR_IMAGE_FIT_HPP
#define TYE_EDITOR_IMAGE_FIT_HPP

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace tye::editor {

struct ImageFit final { float X = 0, Y = 0, Width = 0, Height = 0; };

inline ImageFit FitImage(float boxWidth, float boxHeight,
                         std::uint32_t imageWidth, std::uint32_t imageHeight) noexcept {
    if (!std::isfinite(boxWidth) || !std::isfinite(boxHeight) ||
        boxWidth <= 0 || boxHeight <= 0 || !imageWidth || !imageHeight) return {};
    const float scale = std::min(boxWidth / imageWidth, boxHeight / imageHeight);
    const float width = imageWidth * scale, height = imageHeight * scale;
    return {(boxWidth - width) * .5f, (boxHeight - height) * .5f, width, height};
}

} // namespace tye::editor
#endif
