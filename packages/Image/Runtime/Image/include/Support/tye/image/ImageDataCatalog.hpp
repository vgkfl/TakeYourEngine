#ifndef TYE_RESOURCE_MODULES_IMAGE_DATA_CATALOG_HPP
#define TYE_RESOURCE_MODULES_IMAGE_DATA_CATALOG_HPP

#include <Image/include/Data/tye/image/ImageData.hpp>
#include <ResourceManager/include/Interface/tye/resource/ResourceModuleApi.hpp>

namespace tye::image_data {

bool Validate(const Image& image, ResourceModuleError* error) noexcept;

class ImageResourceData final : public IResourceData {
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
};

}  // namespace tye::image_data

#endif
