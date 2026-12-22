#ifndef TYE_FBX_MATERIAL_VIEW_CODEC_HPP
#define TYE_FBX_MATERIAL_VIEW_CODEC_HPP

#include <memory>
#include <vector>

#include <FBX/include/Data/tye/fbx/FbxData.hpp>
#include <FBX/include/Support/tye/fbx/FbxDataCatalog.hpp>
#include <FBXMaterialView/include/Interface/tye/fbx/MaterialView.h>
#include <ResourceManager/include/Interface/tye/resource/ResourceModuleApi.hpp>
#include <ResourceManager/include/Interface/tye/resource/ResourceViewCApi.h>

namespace tye::fbx_material_view {

struct ViewStorage final {
    std::vector<TyeFbxMaterialSlotV1> Slots;
    std::vector<std::uint8_t> Text;
};

struct Payload final {
    fbx_data::Material Material;
    std::shared_ptr<const ViewStorage> View;
};

std::shared_ptr<const ViewStorage> BuildView(const fbx_data::Material& material);

class MaterialViewData final : public IResourceData {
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
    fbx_data::MaterialResourceData _encoding;
};

TyeResourceViewContractV1 MaterialViewContract() noexcept;

}  // namespace tye::fbx_material_view

#endif
