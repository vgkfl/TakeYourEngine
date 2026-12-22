#include "SkinViewCodec.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <new>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace tye::fbx_skin_view {
namespace {

static_assert(sizeof(TyeFbxSkeletonInfoV1) == 28);
static_assert(sizeof(TyeFbxSkeletonBoneV1) == 52);
static_assert(sizeof(TyeFbxSkinJointV1) == 72);
static_assert(std::is_trivially_copyable_v<TyeFbxSkeletonBoneV1> &&
              std::is_trivially_copyable_v<TyeFbxSkinJointV1>);

constexpr std::uint64_t MaxViewBytes = 4ull * 1024ull * 1024ull;

int Axis(const std::string& value) noexcept {
    if (value == "+X") return 1;
    if (value == "-X") return -1;
    if (value == "+Y") return 2;
    if (value == "-Y") return -2;
    if (value == "+Z") return 3;
    if (value == "-Z") return -3;
    return 0;
}

template<class P>
bool StorageValid(ResourceObjectStorage storage) noexcept {
    return storage.Data && storage.Size >= sizeof(P) &&
           storage.Alignment >= alignof(P) &&
           reinterpret_cast<std::uintptr_t>(storage.Data) % alignof(P) == 0;
}

template<class S>
void AppendName(S& storage, const std::string& name,
                std::uint32_t& offset, std::uint32_t& bytes) {
    if (name.empty() || name.size() > UINT32_MAX ||
        storage.Names.size() > UINT32_MAX - name.size())
        throw std::length_error("FBX bone name exceeds View budget");
    offset = static_cast<std::uint32_t>(storage.Names.size());
    bytes = static_cast<std::uint32_t>(name.size());
    storage.Names.insert(storage.Names.end(), name.begin(), name.end());
}

std::shared_ptr<const SkeletonStorage> MakeView(const fbx_data::Skeleton& value) {
    ResourceModuleError error{};
    if (!fbx_data::Validate(value, &error))
        throw std::invalid_argument("Invalid decoded FBX skeleton");
    auto view = std::make_shared<SkeletonStorage>();
    view->Info = {static_cast<std::uint32_t>(value.Bones.size()),
                  value.RootMotionBoneIndex, value.SourceUnitMeters,
                  value.ImportScale, Axis(value.AxisRight), Axis(value.AxisUp),
                  Axis(value.AxisFront)};
    view->Bones.reserve(value.Bones.size());
    for (const auto& bone : value.Bones) {
        TyeFbxSkeletonBoneV1 fixed{};
        fixed.ParentIndex = bone.ParentIndex;
        AppendName(*view, bone.Name, fixed.NameOffset, fixed.NameBytes);
        fixed.Translation[0] = bone.Translation.X;
        fixed.Translation[1] = bone.Translation.Y;
        fixed.Translation[2] = bone.Translation.Z;
        fixed.Rotation[0] = bone.Rotation.X;
        fixed.Rotation[1] = bone.Rotation.Y;
        fixed.Rotation[2] = bone.Rotation.Z;
        fixed.Rotation[3] = bone.Rotation.W;
        fixed.Scale[0] = bone.Scale.X;
        fixed.Scale[1] = bone.Scale.Y;
        fixed.Scale[2] = bone.Scale.Z;
        view->Bones.push_back(fixed);
    }
    if (view->Bones.size() * sizeof(TyeFbxSkeletonBoneV1) +
        view->Names.size() + sizeof(view->Info) > MaxViewBytes)
        throw std::length_error("FBX Skeleton View budget exceeded");
    return view;
}

std::shared_ptr<const SkinStorage> MakeView(const fbx_data::Skin& value) {
    ResourceModuleError error{};
    if (!fbx_data::Validate(value, &error))
        throw std::invalid_argument("Invalid decoded FBX skin");
    auto view = std::make_shared<SkinStorage>();
    view->Joints.reserve(value.BoneNames.size());
    for (std::size_t i = 0; i < value.BoneNames.size(); ++i) {
        TyeFbxSkinJointV1 fixed{};
        AppendName(*view, value.BoneNames[i], fixed.NameOffset, fixed.NameBytes);
        std::copy(value.InverseBindMatrices[i].Elements.begin(),
                  value.InverseBindMatrices[i].Elements.end(), fixed.InverseBind);
        view->Joints.push_back(fixed);
    }
    if (view->Joints.size() * sizeof(TyeFbxSkinJointV1) +
        view->Names.size() > MaxViewBytes)
        throw std::length_error("FBX Skin View budget exceeded");
    return view;
}

template<class T>
TyeResourceViewArrayV1 Array(std::uint64_t id, std::uint64_t format,
                            const T* data, std::size_t count) noexcept {
    return {{id, format, sizeof(T), alignof(T)}, data,
            count * sizeof(T), count, sizeof(T)};
}

} // namespace

template<class Object, class Storage>
std::uint32_t ViewData<Object, Storage>::Serialize(
        const void* object, ResourceWriter& writer,
        ResourceModuleError* error) const noexcept {
    if (!object) return 0;
    return _encoding.Serialize(&static_cast<const Payload<Object, Storage>*>(object)->Decoded,
                               writer, error);
}

template<class Object, class Storage>
std::uint32_t ViewData<Object, Storage>::Deserialize(
        ResourceReader& reader, ResourceObjectStorage storage,
        ResourceModuleError* error) const noexcept {
    using P = Payload<Object, Storage>;
    if (!StorageValid<P>(storage)) {
        SetResourceModuleError(error, "fbx.skin_view_storage_invalid",
                               "Skeleton or Skin View storage is invalid.");
        return 0;
    }
    alignas(Object) std::byte raw[sizeof(Object)];
    if (!_encoding.Deserialize(reader, {raw, sizeof(raw), alignof(Object)}, error))
        return 0;
    auto* decoded = reinterpret_cast<Object*>(raw);
    try {
        auto view = MakeView(*decoded);
        std::construct_at(static_cast<P*>(storage.Data),
                          P{std::move(*decoded), std::move(view)});
        std::destroy_at(decoded);
        return 1;
    } catch (...) {
        std::destroy_at(decoded);
        SetResourceModuleError(error, "fbx.skin_view_build_failed",
                               "Skeleton or Skin View construction failed.");
        return 0;
    }
}

template<class Object, class Storage>
std::uint32_t ViewData<Object, Storage>::CopyConstruct(
        const void* object, ResourceObjectStorage storage,
        ResourceModuleError* error) const noexcept {
    using P = Payload<Object, Storage>;
    if (!object || !StorageValid<P>(storage)) return 0;
    try {
        std::construct_at(static_cast<P*>(storage.Data), *static_cast<const P*>(object));
        return 1;
    } catch (...) {
        SetResourceModuleError(error, "fbx.skin_view_copy_failed",
                               "Skeleton or Skin View copy failed.");
        return 0;
    }
}

template<class Object, class Storage>
std::uint32_t ViewData<Object, Storage>::MoveConstruct(
        void* object, ResourceObjectStorage storage,
        ResourceModuleError* error) const noexcept {
    using P = Payload<Object, Storage>;
    if (!object || !StorageValid<P>(storage)) return 0;
    try {
        std::construct_at(static_cast<P*>(storage.Data), std::move(*static_cast<P*>(object)));
        return 1;
    } catch (...) {
        SetResourceModuleError(error, "fbx.skin_view_move_failed",
                               "Skeleton or Skin View move failed.");
        return 0;
    }
}

template<class Object, class Storage>
void ViewData<Object, Storage>::Destroy(void* object) const noexcept {
    if (object) std::destroy_at(static_cast<Payload<Object, Storage>*>(object));
}

template class ViewData<fbx_data::Skeleton, SkeletonStorage>;
template class ViewData<fbx_data::Skin, SkinStorage>;

TyeResourceViewContractV1 SkeletonViewContract() noexcept {
    TyeResourceViewContractV1 contract{};
    contract.StructSize = sizeof(contract);
    contract.ArrayCount = 3;
    contract.Key = {TYE_FBX_SKELETON_VIEW_ID, TYE_FBX_SKELETON_VIEW_LAYOUT_HASH,
                    TYE_FBX_SKIN_VIEW_VERSION, 0};
    contract.Arrays[0] = {TYE_FBX_SKELETON_INFO_ARRAY_ID, TYE_FBX_SKELETON_INFO_FORMAT,
                          sizeof(TyeFbxSkeletonInfoV1), alignof(TyeFbxSkeletonInfoV1)};
    contract.Arrays[1] = {TYE_FBX_SKELETON_BONE_ARRAY_ID, TYE_FBX_SKELETON_BONE_FORMAT,
                          sizeof(TyeFbxSkeletonBoneV1), alignof(TyeFbxSkeletonBoneV1)};
    contract.Arrays[2] = {TYE_FBX_SKELETON_NAME_ARRAY_ID, TYE_FBX_SKELETON_NAME_FORMAT, 1, 1};
    contract.Export = [](void*, const void* object, TyeResourceViewExportV1* output,
                         TyeResourceError*) noexcept -> std::uint32_t {
        if (!object || !output || output->StructSize < sizeof(*output)) return 0;
        using Guard = std::shared_ptr<const SkeletonStorage>;
        auto* guard = new (std::nothrow) Guard(
            static_cast<const SkeletonPayload*>(object)->View);
        if (!guard || !*guard) { delete guard; return 0; }
        const auto& view = **guard;
        *output = {};
        output->StructSize = sizeof(*output);
        output->ArrayCount = 3;
        output->Guard = guard;
        output->Arrays[0] = Array(TYE_FBX_SKELETON_INFO_ARRAY_ID,
                                  TYE_FBX_SKELETON_INFO_FORMAT, &view.Info, 1);
        output->Arrays[1] = Array(TYE_FBX_SKELETON_BONE_ARRAY_ID,
                                  TYE_FBX_SKELETON_BONE_FORMAT,
                                  view.Bones.data(), view.Bones.size());
        output->Arrays[2] = Array(TYE_FBX_SKELETON_NAME_ARRAY_ID,
                                  TYE_FBX_SKELETON_NAME_FORMAT,
                                  view.Names.data(), view.Names.size());
        return 1;
    };
    contract.ReleaseGuard = [](void*, void* guard) noexcept {
        delete static_cast<std::shared_ptr<const SkeletonStorage>*>(guard);
    };
    return contract;
}

TyeResourceViewContractV1 SkinViewContract() noexcept {
    TyeResourceViewContractV1 contract{};
    contract.StructSize = sizeof(contract);
    contract.ArrayCount = 2;
    contract.Key = {TYE_FBX_SKIN_VIEW_ID, TYE_FBX_SKIN_VIEW_LAYOUT_HASH,
                    TYE_FBX_SKIN_VIEW_VERSION, 0};
    contract.Arrays[0] = {TYE_FBX_SKIN_JOINT_ARRAY_ID, TYE_FBX_SKIN_JOINT_FORMAT,
                          sizeof(TyeFbxSkinJointV1), alignof(TyeFbxSkinJointV1)};
    contract.Arrays[1] = {TYE_FBX_SKIN_NAME_ARRAY_ID, TYE_FBX_SKIN_NAME_FORMAT, 1, 1};
    contract.Export = [](void*, const void* object, TyeResourceViewExportV1* output,
                         TyeResourceError*) noexcept -> std::uint32_t {
        if (!object || !output || output->StructSize < sizeof(*output)) return 0;
        using Guard = std::shared_ptr<const SkinStorage>;
        auto* guard = new (std::nothrow) Guard(
            static_cast<const SkinPayload*>(object)->View);
        if (!guard || !*guard) { delete guard; return 0; }
        const auto& view = **guard;
        *output = {};
        output->StructSize = sizeof(*output);
        output->ArrayCount = 2;
        output->Guard = guard;
        output->Arrays[0] = Array(TYE_FBX_SKIN_JOINT_ARRAY_ID,
                                  TYE_FBX_SKIN_JOINT_FORMAT,
                                  view.Joints.data(), view.Joints.size());
        output->Arrays[1] = Array(TYE_FBX_SKIN_NAME_ARRAY_ID,
                                  TYE_FBX_SKIN_NAME_FORMAT,
                                  view.Names.data(), view.Names.size());
        return 1;
    };
    contract.ReleaseGuard = [](void*, void* guard) noexcept {
        delete static_cast<std::shared_ptr<const SkinStorage>*>(guard);
    };
    return contract;
}

} // namespace tye::fbx_skin_view
