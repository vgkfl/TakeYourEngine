#ifndef TYE_RESOURCE_MODULES_IMAGE_DATA_HPP
#define TYE_RESOURCE_MODULES_IMAGE_DATA_HPP

#include <cstdint>
#include <vector>

namespace tye::image_data {

enum class Format : std::uint32_t { Rgba8Srgb=1, Rgba8Linear=2 };
// Rows are top-down, tightly packed, unpremultiplied RGBA8.
struct Image final {
    static constexpr const char* TyeStableTypeName = "tye.image.rgba8";

    std::uint32_t Width = 0;
    std::uint32_t Height = 0;
    std::uint32_t RowBytes = 0;
    Format PixelFormat = Format::Rgba8Srgb;
    std::vector<std::uint8_t> Pixels;
};

inline constexpr std::uint64_t MaxPixelBytes = 128ull * 1024ull * 1024ull;
inline constexpr std::uint32_t MaxDimension = 16384;

}  // namespace tye::image_data

#endif
