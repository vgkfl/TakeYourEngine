#include <Image/include/Support/tye/image/ImageDataCatalog.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <string_view>
#include <utility>

namespace tye::image_data {
namespace {

constexpr std::uint32_t SchemaVersion = 2;
constexpr std::string_view Contract =
    "tye.image.rgba8.v2|Width:u32|Height:u32|RowBytes:u32|Format:u32|Pixels:rgba8-top-down";

bool StorageValid(ResourceObjectStorage storage) noexcept {
    return storage.Data && storage.Size >= sizeof(Image) &&
           storage.Alignment >= alignof(Image) &&
           reinterpret_cast<std::uintptr_t>(storage.Data) % alignof(Image) == 0;
}

bool WriteU32(ResourceWriter& writer, std::uint32_t value) noexcept {
    const std::array<std::uint8_t, 4> bytes{
        static_cast<std::uint8_t>(value), static_cast<std::uint8_t>(value >> 8),
        static_cast<std::uint8_t>(value >> 16), static_cast<std::uint8_t>(value >> 24)};
    return writer.WriteBytes(bytes.data(), bytes.size());
}

bool ReadU32(ResourceReader& reader, std::uint32_t& value) noexcept {
    std::array<std::uint8_t, 4> bytes{};
    if (!reader.ReadBytes(bytes.data(), bytes.size())) return false;
    value = std::uint32_t{bytes[0]} | (std::uint32_t{bytes[1]} << 8) |
            (std::uint32_t{bytes[2]} << 16) | (std::uint32_t{bytes[3]} << 24);
    return true;
}

}  // namespace

bool Validate(const Image& image, ResourceModuleError* error) noexcept {
    const std::uint64_t row = std::uint64_t{image.Width} * 4;
    const std::uint64_t bytes = row * image.Height;
    if (!image.Width || !image.Height || image.Width > MaxDimension ||
        image.Height > MaxDimension || bytes > MaxPixelBytes ||
        image.RowBytes != row || image.Pixels.size() != bytes ||
        (image.PixelFormat!=Format::Rgba8Srgb && image.PixelFormat!=Format::Rgba8Linear)) {
        SetResourceModuleError(error, "image.data_invalid",
                               "Image dimensions, row stride or RGBA8 pixel extent are invalid.");
        return false;
    }
    return true;
}

TypeId ImageResourceData::Type() const noexcept {
    return MakeTypeId(Image::TyeStableTypeName);
}

ResourceSchemaView ImageResourceData::Schema() const noexcept {
    static const std::array<ResourceFieldSchema, 5> fields{{
        {{"Width", 5}, MakeTypeId("uint32")},
        {{"Height", 6}, MakeTypeId("uint32")},
        {{"RowBytes", 8}, MakeTypeId("uint32")},
        {{"Format", 6}, MakeTypeId("uint32")},
        {{"Pixels", 6}, MakeTypeId("rgba8_top_down")},
    }};
    return {{Image::TyeStableTypeName, sizeof("tye.image.rgba8") - 1},
            SchemaVersion, MakeTypeId(Contract), fields.data(),
            static_cast<std::uint32_t>(fields.size()),
            {2, MakeTypeId(Contract), 0, ResourceSerializationPortability::Portable}};
}

std::size_t ImageResourceData::Size() const noexcept { return sizeof(Image); }
std::size_t ImageResourceData::Alignment() const noexcept { return alignof(Image); }

std::uint32_t ImageResourceData::Serialize(
    const void* object, ResourceWriter& writer, ResourceModuleError* error) const noexcept {
    if (!object || !Validate(*static_cast<const Image*>(object), error)) return 0;
    const auto& image = *static_cast<const Image*>(object);
    if (WriteU32(writer, image.Width) && WriteU32(writer, image.Height) &&
        WriteU32(writer, image.RowBytes) && WriteU32(writer,static_cast<std::uint32_t>(image.PixelFormat)) &&
        writer.WriteBytes(image.Pixels.data(), image.Pixels.size())) return 1;
    SetResourceModuleError(error, "image.serialize_failed", "Image encoding failed.");
    return 0;
}

std::uint32_t ImageResourceData::Deserialize(
    ResourceReader& reader, ResourceObjectStorage storage,
    ResourceModuleError* error) const noexcept {
    if (!StorageValid(storage) || reader.SourceSchemaVersion() != SchemaVersion) {
        SetResourceModuleError(error, "image.deserialize_schema_unsupported",
                               "Image storage or schema is incompatible.");
        return 0;
    }
    std::uint32_t width = 0, height = 0, rowBytes = 0,format = 0;
    if (!ReadU32(reader, width) || !ReadU32(reader, height) ||
        !ReadU32(reader, rowBytes) || !ReadU32(reader,format)) {
        SetResourceModuleError(error, "image.deserialize_failed", "Image header is truncated.");
        return 0;
    }
    const std::uint64_t bytes = std::uint64_t{width} * 4 * height;
    if (!width || !height || width > MaxDimension || height > MaxDimension ||
        rowBytes != std::uint64_t{width} * 4 || bytes > MaxPixelBytes ||
        reader.Remaining() != bytes || (format!=1 && format!=2)) {
        SetResourceModuleError(error, "image.data_invalid", "Image encoded extent is invalid.");
        return 0;
    }
    Image* result = nullptr;
    try {
        result = std::construct_at(static_cast<Image*>(storage.Data));
        result->Width = width;
        result->Height = height;
        result->RowBytes = rowBytes;
        result->PixelFormat=static_cast<Format>(format);
        result->Pixels.resize(static_cast<std::size_t>(bytes));
        if (reader.ReadBytes(result->Pixels.data(), result->Pixels.size())) return 1;
    } catch (...) {}
    if (result) std::destroy_at(result);
    SetResourceModuleError(error, "image.deserialize_failed", "Image pixels could not be decoded.");
    return 0;
}

std::uint32_t ImageResourceData::CopyConstruct(
    const void* object, ResourceObjectStorage storage,
    ResourceModuleError* error) const noexcept {
    if (!object || !StorageValid(storage)) {
        SetResourceModuleError(error, "image.copy_storage_invalid", "Image copy storage is invalid.");
        return 0;
    }
    try {
        std::construct_at(static_cast<Image*>(storage.Data), *static_cast<const Image*>(object));
        return 1;
    } catch (...) {
        SetResourceModuleError(error, "image.copy_failed", "Image copy failed.");
        return 0;
    }
}

std::uint32_t ImageResourceData::MoveConstruct(
    void* object, ResourceObjectStorage storage,
    ResourceModuleError* error) const noexcept {
    if (!object || !StorageValid(storage)) {
        SetResourceModuleError(error, "image.move_storage_invalid", "Image move storage is invalid.");
        return 0;
    }
    try {
        std::construct_at(static_cast<Image*>(storage.Data), std::move(*static_cast<Image*>(object)));
        return 1;
    } catch (...) {
        SetResourceModuleError(error, "image.move_failed", "Image move failed.");
        return 0;
    }
}

void ImageResourceData::Destroy(void* object) const noexcept {
    if (object) std::destroy_at(static_cast<Image*>(object));
}

}  // namespace tye::image_data
