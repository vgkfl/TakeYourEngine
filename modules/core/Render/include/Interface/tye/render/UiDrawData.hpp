#pragma once
#include <cstdint>

namespace tye::render {
inline constexpr std::uint32_t MaxUiVertices = 131072;
inline constexpr std::uint32_t MaxUiIndices = 393216;
inline constexpr std::uint32_t MaxUiBatches = 4096;
inline constexpr std::uint32_t MaxUiTextures = 64;
inline constexpr std::uint32_t MaxUiPixelBytes = 32 * 1024 * 1024;
inline constexpr std::uint32_t UiNoTexture = UINT32_MAX;

// Physical context pixels, top-left origin. Both vertex and texture colors are
// premultiplied RGBA8; blend ONE, ONE_MINUS_SRC_ALPHA without depth testing.
struct UiVertex final {
    float X = 0, Y = 0, U = 0, V = 0;
    std::uint8_t R = 0, G = 0, B = 0, A = 0;
};
struct UiBatch final {
    std::uint32_t FirstIndex = 0, IndexCount = 0, Texture = UiNoTexture;
    std::int32_t ClipX = 0, ClipY = 0;
    std::uint32_t ClipWidth = 0, ClipHeight = 0;
};
struct UiTexture final {
    std::uint32_t Width = 0, Height = 0, PixelOffset = 0;
    friend bool operator==(const UiTexture&, const UiTexture&) = default;
};
struct UiDrawData final {
    std::uint32_t StructSize = sizeof(UiDrawData);
    std::uint32_t Width = 0, Height = 0;
    const UiVertex* Vertices = nullptr;
    std::uint32_t VertexCount = 0;
    const std::uint32_t* Indices = nullptr;
    std::uint32_t IndexCount = 0;
    const UiBatch* Batches = nullptr;
    std::uint32_t BatchCount = 0;
    const UiTexture* Textures = nullptr;
    std::uint32_t TextureCount = 0;
    const std::uint8_t* Pixels = nullptr;
    std::uint32_t PixelBytes = 0;
};
struct UiDrawRevision final {
    std::uint64_t Producer = 0, Generation = 0, Document = 0, Frame = 0;
    [[nodiscard]] bool IsValid() const noexcept {
        return Producer && Generation && Document && Frame;
    }
    friend bool operator==(const UiDrawRevision&, const UiDrawRevision&) = default;
};
// Optional sized prefix accepted by PublishUi. With ReuseOnly, Render returns
// Ok on an exact live-view hit or NotFound so the caller can publish the data.
// An older consumer can reject the extended size and accept the legacy packet.
struct RevisionedUiDrawData final {
    UiDrawData Draw{sizeof(RevisionedUiDrawData)};
    UiDrawRevision Revision{};
    std::uint32_t ReuseOnly = 0;
};
} // namespace tye::render
