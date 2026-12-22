#ifndef TYE_FBX_MESH_VIEW_CODEC_HPP
#define TYE_FBX_MESH_VIEW_CODEC_HPP

#include <memory>
#include <vector>

#include <FBX/include/Data/tye/fbx/FbxData.hpp>
#include <FBX/include/Support/tye/fbx/FbxDataCatalog.hpp>
#include <FBXMeshView/include/Interface/tye/fbx/MeshView.h>
#include <ResourceManager/include/Interface/tye/resource/ResourceModuleApi.hpp>
#include <ResourceManager/include/Interface/tye/resource/ResourceViewCApi.h>

namespace tye::fbx_mesh_view {

struct ViewStorage final {
    std::vector<TyeFbxMeshVertexV1> Vertices;
    std::vector<std::uint32_t> Indices;
    std::vector<TyeFbxMeshPartV1> Parts;
};

struct Payload final {
    fbx_data::Mesh Mesh;
    std::shared_ptr<const ViewStorage> View;
};

class MeshViewData final : public IResourceData {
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
    fbx_data::MeshResourceData _encoding;
};

TyeResourceViewContractV1 MeshViewContract() noexcept;

}  // namespace tye::fbx_mesh_view

#endif
