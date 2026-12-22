#ifndef TYE_IMAGE_VIEW_CODEC_HPP
#define TYE_IMAGE_VIEW_CODEC_HPP

#include <memory>
#include <vector>

#include <Image/include/Data/tye/image/ImageData.hpp>
#include <Image/include/Support/tye/image/ImageDataCatalog.hpp>
#include <ImageView/include/Interface/tye/image/ImageView.h>
#include <ResourceManager/include/Interface/tye/resource/ResourceModuleApi.hpp>
#include <ResourceManager/include/Interface/tye/resource/ResourceViewCApi.h>

namespace tye::image_view {

struct ViewStorage final {
    TyeImageInfoV1 Info{};
    image_data::Image Image;
};

struct Payload final {
    std::shared_ptr<const ViewStorage> View;
};

class ImageViewData final : public IResourceData {
public:
    TypeId Type() const noexcept override;
    ResourceSchemaView Schema() const noexcept override;
    std::size_t Size() const noexcept override;
    std::size_t Alignment() const noexcept override;
    std::uint32_t Serialize(const void*, ResourceWriter&, ResourceModuleError*) const noexcept override;
    std::uint32_t Deserialize(ResourceReader&, ResourceObjectStorage,
                              ResourceModuleError*) const noexcept override;
    std::uint32_t CopyConstruct(const void*, ResourceObjectStorage,
                                ResourceModuleError*) const noexcept override;
    std::uint32_t MoveConstruct(void*, ResourceObjectStorage,
                                ResourceModuleError*) const noexcept override;
    void Destroy(void*) const noexcept override;

private:
    image_data::ImageResourceData _encoding;
};

TyeResourceViewContractV1 ImageViewContract() noexcept;

}  // namespace tye::image_view

#endif
