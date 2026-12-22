#include "ImageViewCodec.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace tye::image_view {
namespace {

static_assert(sizeof(TyeImageInfoV1) == 16 && alignof(TyeImageInfoV1) == 4);
static_assert(std::is_standard_layout_v<TyeImageInfoV1> &&
              std::is_trivially_copyable_v<TyeImageInfoV1>);

bool StorageValid(ResourceObjectStorage storage) noexcept {
    return storage.Data && storage.Size >= sizeof(Payload) &&
           storage.Alignment >= alignof(Payload) &&
           reinterpret_cast<std::uintptr_t>(storage.Data) % alignof(Payload) == 0;
}

std::shared_ptr<const ViewStorage> MakeView(image_data::Image&& image) {
    ResourceModuleError error{};
    if (!image_data::Validate(image, &error))
        throw std::invalid_argument("Invalid decoded Image resource");
    auto view = std::make_shared<ViewStorage>();
    view->Info = {image.Width, image.Height, image.RowBytes,
                  static_cast<std::uint32_t>(image.PixelFormat)};
    view->Image = std::move(image);
    return view;
}

using ViewGuard = std::shared_ptr<const ViewStorage>;

}  // namespace

TypeId ImageViewData::Type() const noexcept { return _encoding.Type(); }
ResourceSchemaView ImageViewData::Schema() const noexcept { return _encoding.Schema(); }
std::size_t ImageViewData::Size() const noexcept { return sizeof(Payload); }
std::size_t ImageViewData::Alignment() const noexcept { return alignof(Payload); }

std::uint32_t ImageViewData::Serialize(const void* object, ResourceWriter& writer,
                                       ResourceModuleError* error) const noexcept {
    if (!object) return 0;
    const auto& payload=*static_cast<const Payload*>(object);
    return payload.View ? _encoding.Serialize(&payload.View->Image, writer, error) : 0;
}

std::uint32_t ImageViewData::Deserialize(ResourceReader& reader,
                                         ResourceObjectStorage storage,
                                         ResourceModuleError* error) const noexcept {
    if (!StorageValid(storage)) {
        SetResourceModuleError(error, "image.view_storage_invalid", "Image View storage is invalid.");
        return 0;
    }
    alignas(image_data::Image) std::byte rawImage[sizeof(image_data::Image)];
    if (!_encoding.Deserialize(reader,
            {rawImage, sizeof(rawImage), alignof(image_data::Image)}, error)) return 0;
    auto* image = reinterpret_cast<image_data::Image*>(rawImage);
    try {
        auto view = MakeView(std::move(*image));
        std::construct_at(static_cast<Payload*>(storage.Data),
                          Payload{std::move(view)});
        std::destroy_at(image);
        return 1;
    } catch (...) {
        std::destroy_at(image);
        SetResourceModuleError(error, "image.view_build_failed",
                               "Image View could not be built from the decoded resource.");
        return 0;
    }
}

std::uint32_t ImageViewData::CopyConstruct(const void* object,
                                           ResourceObjectStorage storage,
                                           ResourceModuleError* error) const noexcept {
    if (!object || !StorageValid(storage)) return 0;
    try {
        std::construct_at(static_cast<Payload*>(storage.Data),
                          *static_cast<const Payload*>(object));
        return 1;
    } catch (...) {
        SetResourceModuleError(error, "image.view_copy_failed", "Image View payload copy failed.");
        return 0;
    }
}

std::uint32_t ImageViewData::MoveConstruct(void* object,
                                           ResourceObjectStorage storage,
                                           ResourceModuleError* error) const noexcept {
    if (!object || !StorageValid(storage)) return 0;
    try {
        std::construct_at(static_cast<Payload*>(storage.Data),
                          std::move(*static_cast<Payload*>(object)));
        return 1;
    } catch (...) {
        SetResourceModuleError(error, "image.view_move_failed", "Image View payload move failed.");
        return 0;
    }
}

void ImageViewData::Destroy(void* object) const noexcept {
    if (object) std::destroy_at(static_cast<Payload*>(object));
}

TyeResourceViewContractV1 ImageViewContract() noexcept {
    TyeResourceViewContractV1 contract{};
    contract.StructSize = sizeof(contract);
    contract.ArrayCount = 2;
    contract.Key = {TYE_IMAGE_VIEW_ID, TYE_IMAGE_VIEW_LAYOUT_HASH,
                    TYE_IMAGE_VIEW_VERSION, 0};
    contract.Arrays[0] = {TYE_IMAGE_INFO_ARRAY_ID, TYE_IMAGE_INFO_FORMAT,
                          sizeof(TyeImageInfoV1), alignof(TyeImageInfoV1)};
    contract.Arrays[1] = {TYE_IMAGE_PIXEL_ARRAY_ID, TYE_IMAGE_PIXEL_FORMAT,
                          sizeof(std::uint8_t), alignof(std::uint8_t)};
    contract.Export = [](void*, const void* object, TyeResourceViewExportV1* output,
                         TyeResourceError*) noexcept -> std::uint32_t {
        if (!object || !output || output->StructSize < sizeof(*output)) return 0;
        const auto& payload = *static_cast<const Payload*>(object);
        if (!payload.View || payload.View->Image.Pixels.empty()) return 0;
        auto* guard = new (std::nothrow) ViewGuard(payload.View);
        if (!guard) return 0;
        const auto& view = **guard;
        *output = {};
        output->StructSize = sizeof(*output);
        output->ArrayCount = 2;
        output->Guard = guard;
        output->Arrays[0] = {{TYE_IMAGE_INFO_ARRAY_ID, TYE_IMAGE_INFO_FORMAT,
                              sizeof(TyeImageInfoV1), alignof(TyeImageInfoV1)},
                             &view.Info, sizeof(TyeImageInfoV1), 1, sizeof(TyeImageInfoV1)};
        output->Arrays[1] = {{TYE_IMAGE_PIXEL_ARRAY_ID, TYE_IMAGE_PIXEL_FORMAT,
                              sizeof(std::uint8_t), alignof(std::uint8_t)},
                             view.Image.Pixels.data(), view.Image.Pixels.size(),
                             view.Image.Pixels.size(), sizeof(std::uint8_t)};
        return 1;
    };
    contract.ReleaseGuard = [](void*, void* guard) noexcept {
        delete static_cast<ViewGuard*>(guard);
    };
    return contract;
}

}  // namespace tye::image_view
