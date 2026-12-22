#ifndef TYE_RESOURCE_MODULES_FBX_DATA_CATALOG_HPP
#define TYE_RESOURCE_MODULES_FBX_DATA_CATALOG_HPP

#include <FBX/include/Data/tye/fbx/FbxData.hpp>
#include <ResourceManager/include/Interface/tye/resource/ResourceModuleApi.hpp>

namespace tye::fbx_data {

// Also used before encoding, so malformed importer output cannot enter the cache.
bool Validate(const Mesh& value, ResourceModuleError* error) noexcept;
bool Validate(const Material& value, ResourceModuleError* error) noexcept;
bool Validate(const Skeleton& value, ResourceModuleError* error) noexcept;
bool Validate(const Skin& value, ResourceModuleError* error) noexcept;
bool Validate(const Clip& value, ResourceModuleError* error) noexcept;

template <typename T>
class ResourceData final : public IResourceData {
public:
    [[nodiscard]] TypeId Type() const noexcept override;
    [[nodiscard]] ResourceSchemaView Schema() const noexcept override;
    [[nodiscard]] std::size_t Size() const noexcept override;
    [[nodiscard]] std::size_t Alignment() const noexcept override;
    std::uint32_t Serialize(const void* object, ResourceWriter& writer,
                            ResourceModuleError* error) const noexcept override;
    std::uint32_t Deserialize(ResourceReader& reader, ResourceObjectStorage storage,
                              ResourceModuleError* error) const noexcept override;
    std::uint32_t CopyConstruct(const void* object, ResourceObjectStorage storage,
                                ResourceModuleError* error) const noexcept override;
    std::uint32_t MoveConstruct(void* object, ResourceObjectStorage storage,
                                ResourceModuleError* error) const noexcept override;
    void Destroy(void* object) const noexcept override;
};

using MeshResourceData = ResourceData<Mesh>;
using MaterialResourceData = ResourceData<Material>;
using SkeletonResourceData = ResourceData<Skeleton>;
using SkinResourceData = ResourceData<Skin>;
using ClipResourceData = ResourceData<Clip>;

extern template class ResourceData<Mesh>;
extern template class ResourceData<Material>;
extern template class ResourceData<Skeleton>;
extern template class ResourceData<Skin>;
extern template class ResourceData<Clip>;

}  // namespace tye::fbx_data

#endif  // TYE_RESOURCE_MODULES_FBX_DATA_CATALOG_HPP
