#ifndef TYE_FBX_SKIN_VIEW_CODEC_HPP
#define TYE_FBX_SKIN_VIEW_CODEC_HPP

#include <memory>
#include <vector>

#include <FBX/include/Support/tye/fbx/FbxDataCatalog.hpp>
#include <FBXSkinView/include/Interface/tye/fbx/SkinView.h>
#include <ResourceManager/include/Interface/tye/resource/ResourceViewCApi.h>

namespace tye::fbx_skin_view {

struct SkeletonStorage final {
    TyeFbxSkeletonInfoV1 Info{};
    std::vector<TyeFbxSkeletonBoneV1> Bones;
    std::vector<char> Names;
};

struct SkinStorage final {
    std::vector<TyeFbxSkinJointV1> Joints;
    std::vector<char> Names;
};

template<class Object, class Storage>
struct Payload final {
    Object Decoded;
    std::shared_ptr<const Storage> View;
};

using SkeletonPayload = Payload<fbx_data::Skeleton, SkeletonStorage>;
using SkinPayload = Payload<fbx_data::Skin, SkinStorage>;

template<class Object, class Storage>
class ViewData final : public IResourceData {
public:
    TypeId Type() const noexcept override { return _encoding.Type(); }
    ResourceSchemaView Schema() const noexcept override { return _encoding.Schema(); }
    std::size_t Size() const noexcept override { return sizeof(Payload<Object, Storage>); }
    std::size_t Alignment() const noexcept override { return alignof(Payload<Object, Storage>); }
    std::uint32_t Serialize(const void*, ResourceWriter&, ResourceModuleError*) const noexcept override;
    std::uint32_t Deserialize(ResourceReader&, ResourceObjectStorage,
                              ResourceModuleError*) const noexcept override;
    std::uint32_t CopyConstruct(const void*, ResourceObjectStorage,
                                ResourceModuleError*) const noexcept override;
    std::uint32_t MoveConstruct(void*, ResourceObjectStorage,
                                ResourceModuleError*) const noexcept override;
    void Destroy(void*) const noexcept override;
private:
    fbx_data::ResourceData<Object> _encoding;
};

using SkeletonViewData = ViewData<fbx_data::Skeleton, SkeletonStorage>;
using SkinViewData = ViewData<fbx_data::Skin, SkinStorage>;

TyeResourceViewContractV1 SkeletonViewContract() noexcept;
TyeResourceViewContractV1 SkinViewContract() noexcept;

} // namespace tye::fbx_skin_view

#endif
