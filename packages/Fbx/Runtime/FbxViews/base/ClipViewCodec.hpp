#ifndef TYE_FBX_CLIP_VIEW_CODEC_HPP
#define TYE_FBX_CLIP_VIEW_CODEC_HPP

#include <memory>
#include <vector>

#include <FBX/include/Data/tye/fbx/FbxData.hpp>
#include <FBX/include/Support/tye/fbx/FbxDataCatalog.hpp>
#include <FBXClipView/include/Interface/tye/fbx/ClipView.h>
#include <ResourceManager/include/Interface/tye/resource/ResourceModuleApi.hpp>
#include <ResourceManager/include/Interface/tye/resource/ResourceViewCApi.h>

namespace tye::fbx_clip_view {

struct ViewStorage final {
    // Portable metadata and track order; sample vectors are empty. Samples below
    // are the only resident sample array, shared by payload clones and guards.
    fbx_data::Clip Metadata;
    TyeFbxClipInfoV1 Info{};
    std::vector<TyeFbxClipTrackV1> Tracks;
    std::vector<TyeFbxClipSampleV1> Samples;
};

struct Payload final {
    std::shared_ptr<const ViewStorage> View;
};

class ClipViewData final : public IResourceData {
public:
    TypeId Type() const noexcept override;
    ResourceSchemaView Schema() const noexcept override;
    std::size_t Size() const noexcept override;
    std::size_t Alignment() const noexcept override;
    std::uint32_t Serialize(const void*, ResourceWriter&,
                            ResourceModuleError*) const noexcept override;
    std::uint32_t Deserialize(ResourceReader&, ResourceObjectStorage,
                              ResourceModuleError*) const noexcept override;
    std::uint32_t CopyConstruct(const void*, ResourceObjectStorage,
                                ResourceModuleError*) const noexcept override;
    std::uint32_t MoveConstruct(void*, ResourceObjectStorage,
                                ResourceModuleError*) const noexcept override;
    void Destroy(void*) const noexcept override;

private:
    fbx_data::ClipResourceData _encoding;
};

TyeResourceViewContractV1 ClipViewContract() noexcept;

}  // namespace tye::fbx_clip_view

#endif
