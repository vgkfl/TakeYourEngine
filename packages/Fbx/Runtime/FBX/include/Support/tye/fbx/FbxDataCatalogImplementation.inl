#include <FBX/include/Support/tye/fbx/FbxDataCatalog.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <limits>
#include <memory>
#include <new>
#include <string_view>
#include <type_traits>
#include <unordered_set>
#include <utility>

#include <ResourceManager/include/Support/tye/resource/ResourceCatalogAuthor.hpp>

namespace tye::fbx_data {
namespace {

constexpr std::uint32_t kSchemaVersion = 1;
constexpr std::uint32_t kMaxElements = 16'000'000;
constexpr std::uint32_t kMaxTextBytes = 1'048'576;
constexpr std::size_t kMaxDecodedBytes = 1ull << 30;

bool Invalid(ResourceModuleError* error, std::string_view message) noexcept {
    SetResourceModuleError(error, "fbx.data_invalid", message);
    return false;
}

bool Finite(float value) noexcept { return std::isfinite(value); }
bool Finite(const Vec2& value) noexcept { return Finite(value.X) && Finite(value.Y); }
bool Finite(const Vec3& value) noexcept {
    return Finite(value.X) && Finite(value.Y) && Finite(value.Z);
}
bool Finite(const Quat& value) noexcept {
    return Finite(value.X) && Finite(value.Y) && Finite(value.Z) && Finite(value.W);
}
bool Finite(const Mat4& value) noexcept {
    return std::all_of(value.Elements.begin(), value.Elements.end(),
                       [](float item) { return Finite(item); });
}
bool Finite(const Sample& value) noexcept {
    return Finite(value.TimeSeconds) && Finite(value.Translation) &&
           Finite(value.Rotation) && Finite(value.Scale);
}
bool AxesValid(const std::string& right, const std::string& up,
               const std::string& front) noexcept {
    return !right.empty() && !up.empty() && !front.empty() &&
           right.size() <= 32 && up.size() <= 32 && front.size() <= 32;
}

template <typename T> struct IsVector : std::false_type {};
template <typename T, typename A> struct IsVector<std::vector<T, A>> : std::true_type {};
template <typename T> struct IsArray : std::false_type {};
template <typename T, std::size_t N> struct IsArray<std::array<T, N>> : std::true_type {};

// Portable extents, independent of native padding, pointers and STL layouts.
template <typename T>
constexpr std::size_t MinimumEncodedBytes() {
    using V = std::remove_cv_t<T>;
    if constexpr (std::is_arithmetic_v<V> || std::is_same_v<V, std::string>) return 4;
    else if constexpr (std::is_same_v<V, Vec2>) return 8;
    else if constexpr (std::is_same_v<V, Vec3>) return 12;
    else if constexpr (std::is_same_v<V, Quat>) return 16;
    else if constexpr (std::is_same_v<V, Mat4> || std::is_same_v<V, Vertex>) return 64;
    else if constexpr (std::is_same_v<V, SubMesh>) return 16;
    else if constexpr (std::is_same_v<V, MaterialSlot>) return 32;
    else if constexpr (std::is_same_v<V, Bone>) return 48;
    else if constexpr (std::is_same_v<V, Sample>) return 44;
    else if constexpr (std::is_same_v<V, Track>) return 8;
    else static_assert(sizeof(V) == 0, "Unregistered FBX portable extent");
}

template <bool Reading>
class Archive final {
public:
    explicit Archive(ResourceReader& reader, std::size_t allocationBytes = kMaxDecodedBytes)
        requires Reading : _reader(&reader), _allocationRemaining(allocationBytes) {}
    explicit Archive(ResourceWriter& writer, std::size_t allocationBytes = kMaxDecodedBytes)
        requires (!Reading) : _writer(&writer), _allocationRemaining(allocationBytes) {}

    template <typename T>
    bool operator()(T& value) {
        using V = std::remove_cv_t<T>;
        if constexpr (std::is_same_v<V, float>) {
            if constexpr (Reading) {
                std::uint32_t bits = 0;
                if (!Scalar(bits)) return false;
                value = std::bit_cast<float>(bits);
                return true;
            } else {
                auto bits = std::bit_cast<std::uint32_t>(value);
                return Scalar(bits);
            }
        } else if constexpr (std::is_integral_v<V>) {
            static_assert(sizeof(V) == 4, "FBX portable schema only uses 32-bit integers");
            if constexpr (Reading) {
                std::uint32_t bits = 0;
                if (!Scalar(bits)) return false;
                if constexpr (std::is_signed_v<V>) value = std::bit_cast<std::int32_t>(bits);
                else value = bits;
                return true;
            } else {
                auto bits = static_cast<std::uint32_t>(value);
                return Scalar(bits);
            }
        } else if constexpr (std::is_same_v<V, std::string>) {
            std::uint32_t count = 0;
            if constexpr (!Reading) {
                if (value.size() > kMaxTextBytes) return false;
                count = static_cast<std::uint32_t>(value.size());
            }
            if (!Scalar(count) || count > kMaxTextBytes) return false;
            if (!AdmitAllocation(count, 1)) return false;
            if constexpr (Reading) {
                if (count > _reader->Remaining()) return false;
                value.resize(count);
                return count == 0 || _reader->ReadBytes(value.data(), count);
            } else {
                return count == 0 || _writer->WriteBytes(value.data(), count);
            }
        } else if constexpr (IsVector<V>::value) {
            std::uint32_t count = 0;
            if constexpr (!Reading) {
                if (value.size() > kMaxElements) return false;
                count = static_cast<std::uint32_t>(value.size());
            }
            if (!Scalar(count) || count > kMaxElements) return false;
            if constexpr (Reading) {
                if (count > _reader->Remaining() /
                                MinimumEncodedBytes<typename V::value_type>()) return false;
            }
            if (!AdmitAllocation(count, sizeof(typename V::value_type))) return false;
            if constexpr (Reading) {
                value.resize(count);
            }
            for (auto& item : value) if (!(*this)(item)) return false;
            return true;
        } else if constexpr (IsArray<V>::value) {
            for (auto& item : value) if (!(*this)(item)) return false;
            return true;
        } else {
            return Fields(value);
        }
    }

private:
    bool AdmitAllocation(std::size_t count, std::size_t elementBytes) noexcept {
        if (count > _allocationRemaining / elementBytes) return false;
        _allocationRemaining -= count * elementBytes;
        return true;
    }

    bool Scalar(std::uint32_t& bits) noexcept {
        std::array<unsigned char, 4> bytes{};
        if constexpr (Reading) {
            if (!_reader->ReadBytes(bytes.data(), bytes.size())) return false;
            bits = static_cast<std::uint32_t>(bytes[0]) |
                   (static_cast<std::uint32_t>(bytes[1]) << 8) |
                   (static_cast<std::uint32_t>(bytes[2]) << 16) |
                   (static_cast<std::uint32_t>(bytes[3]) << 24);
            return true;
        } else {
            bytes = {static_cast<unsigned char>(bits),
                     static_cast<unsigned char>(bits >> 8),
                     static_cast<unsigned char>(bits >> 16),
                     static_cast<unsigned char>(bits >> 24)};
            return _writer->WriteBytes(bytes.data(), bytes.size());
        }
    }

    template <typename T>
    bool Fields(T& value) {
        using V = std::remove_cv_t<T>;
        if constexpr (std::is_same_v<V, Vec2>) {
            return (*this)(value.X) && (*this)(value.Y);
        } else if constexpr (std::is_same_v<V, Vec3>) {
            return (*this)(value.X) && (*this)(value.Y) && (*this)(value.Z);
        } else if constexpr (std::is_same_v<V, Quat>) {
            return (*this)(value.X) && (*this)(value.Y) &&
                   (*this)(value.Z) && (*this)(value.W);
        } else if constexpr (std::is_same_v<V, Mat4>) {
            return (*this)(value.Elements);
        } else if constexpr (std::is_same_v<V, Vertex>) {
            return (*this)(value.Position) && (*this)(value.Normal) &&
                   (*this)(value.TexCoord) && (*this)(value.BoneIndices) &&
                   (*this)(value.BoneWeights);
        } else if constexpr (std::is_same_v<V, SubMesh>) {
            return (*this)(value.Name) && (*this)(value.FirstIndex) &&
                   (*this)(value.IndexCount) && (*this)(value.MaterialIndex);
        } else if constexpr (std::is_same_v<V, Mesh>) {
            return (*this)(value.Label) && (*this)(value.Vertices) &&
                   (*this)(value.Indices) && (*this)(value.SubMeshes);
        } else if constexpr (std::is_same_v<V, MaterialSlot>) {
            return (*this)(value.Name) && (*this)(value.BaseColorFactor) &&
                   (*this)(value.BaseColorImage) && (*this)(value.DoubleSided) &&
                   (*this)(value.BlendMode);
        } else if constexpr (std::is_same_v<V, Material>) {
            return (*this)(value.Label) && (*this)(value.Slots);
        } else if constexpr (std::is_same_v<V, Bone>) {
            return (*this)(value.Name) && (*this)(value.ParentIndex) &&
                   (*this)(value.Translation) && (*this)(value.Rotation) &&
                   (*this)(value.Scale);
        } else if constexpr (std::is_same_v<V, Skeleton>) {
            return (*this)(value.Label) && (*this)(value.Bones) &&
                   (*this)(value.RootMotionBoneIndex) && (*this)(value.RootMotionBoneName) &&
                   (*this)(value.SourceUnitMeters) && (*this)(value.ImportScale) &&
                   (*this)(value.AxisRight) && (*this)(value.AxisUp) && (*this)(value.AxisFront);
        } else if constexpr (std::is_same_v<V, Skin>) {
            return (*this)(value.Label) && (*this)(value.BoneNames) &&
                   (*this)(value.InverseBindMatrices);
        } else if constexpr (std::is_same_v<V, Sample>) {
            return (*this)(value.TimeSeconds) && (*this)(value.Translation) &&
                   (*this)(value.Rotation) && (*this)(value.Scale);
        } else if constexpr (std::is_same_v<V, Track>) {
            return (*this)(value.BoneIndex) && (*this)(value.Samples);
        } else if constexpr (std::is_same_v<V, Clip>) {
            return (*this)(value.Label) && (*this)(value.DurationSeconds) &&
                   (*this)(value.SampleRate) && (*this)(value.BoneCount) &&
                   (*this)(value.RootMotionBoneIndex) && (*this)(value.RootMotionBoneName) &&
                   (*this)(value.SourceUnitMeters) && (*this)(value.ImportScale) &&
                   (*this)(value.AxisRight) && (*this)(value.AxisUp) && (*this)(value.AxisFront) &&
                   (*this)(value.CycleDelta) && (*this)(value.Tracks);
        } else {
            static_assert(sizeof(V) == 0, "Unregistered FBX schema field");
        }
    }

    ResourceReader* _reader = nullptr;
    ResourceWriter* _writer = nullptr;
    std::size_t _allocationRemaining;
};

template <typename T>
bool StorageValid(ResourceObjectStorage storage) noexcept {
    return storage.Data != nullptr && storage.Size >= sizeof(T) &&
           storage.Alignment >= alignof(T) &&
           reinterpret_cast<std::uintptr_t>(storage.Data) % alignof(T) == 0;
}

template <typename T> struct Traits;

#define TYE_FBX_TRAITS(TypeName, Stable, FieldsText) \
    template <> struct Traits<TypeName> { \
        static constexpr std::string_view Name = Stable; \
        static constexpr std::string_view Contract = "tye.fbx.portable.v1|" Stable "|" FieldsText; \
    }
TYE_FBX_TRAITS(Mesh, "tye.fbx.mesh", "Label,Vertices,Indices,SubMeshes");
TYE_FBX_TRAITS(Material, "tye.fbx.material", "Label,Slots(Name,BaseColorFactor,BaseColorImage,DoubleSided,BlendMode)");
TYE_FBX_TRAITS(Skeleton, "tye.fbx.skeleton", "Label,Bones,RootMotionBoneIndex,RootMotionBoneName,SourceUnitMeters,ImportScale,AxisRight,AxisUp,AxisFront");
TYE_FBX_TRAITS(Skin, "tye.fbx.skin", "Label,BoneNames,InverseBindMatrices");
TYE_FBX_TRAITS(Clip, "tye.fbx.clip", "Label,DurationSeconds,SampleRate,BoneCount,RootMotionBoneIndex,RootMotionBoneName,SourceUnitMeters,ImportScale,AxisRight,AxisUp,AxisFront,CycleDelta,Tracks");
#undef TYE_FBX_TRAITS

}  // namespace

bool Validate(const Mesh& value, ResourceModuleError* error) noexcept {
    if (value.Vertices.empty() || value.Vertices.size() > kMaxElements ||
        value.Indices.empty() || value.Indices.size() > kMaxElements ||
        value.Indices.size() % 3 != 0 || value.SubMeshes.size() > kMaxElements)
        return Invalid(error, "Mesh has empty, oversized or non-triangular geometry.");
    for (const auto& vertex : value.Vertices) {
        if (!Finite(vertex.Position) || !Finite(vertex.Normal) || !Finite(vertex.TexCoord))
            return Invalid(error, "Mesh vertex contains a non-finite coordinate.");
        float sum = 0.0f;
        for (float weight : vertex.BoneWeights) {
            if (!Finite(weight) || weight < 0.0f || weight > 1.0f)
                return Invalid(error, "Mesh vertex contains an invalid skin weight.");
            sum += weight;
        }
        if (sum > 1.01f) return Invalid(error, "Mesh vertex skin weights exceed one.");
    }
    for (auto index : value.Indices) {
        if (index >= value.Vertices.size()) return Invalid(error, "Mesh index exceeds the vertex array.");
    }
    for (const auto& submesh : value.SubMeshes) {
        if (submesh.IndexCount == 0 || submesh.IndexCount % 3 != 0 ||
            submesh.FirstIndex > value.Indices.size() ||
            submesh.IndexCount > value.Indices.size() - submesh.FirstIndex)
            return Invalid(error, "Submesh index range is invalid.");
    }
    return true;
}

bool Validate(const Material& value, ResourceModuleError* error) noexcept {
    if (value.Label.size() > kMaxTextBytes || value.Slots.empty() ||
        value.Slots.size() > 4096)
        return Invalid(error, "Material has no slots or exceeds its slot limit.");
    std::size_t totalTextBytes = 0;
    for (const auto& slot : value.Slots) {
        if (slot.Name.size() > kMaxTextBytes ||
            slot.BaseColorImage.size() > kMaxTextBytes ||
            slot.Name.size() > kMaxTextBytes - totalTextBytes ||
            slot.BaseColorImage.size() > kMaxTextBytes - totalTextBytes - slot.Name.size() ||
            slot.DoubleSided > 1 || slot.BlendMode > 1 ||
            !std::all_of(slot.BaseColorFactor.begin(), slot.BaseColorFactor.end(),
                         [](float component) { return Finite(component) && component >= 0.0f; }))
            return Invalid(error, "Material slot contains invalid factor, flags or text.");
        totalTextBytes += slot.Name.size() + slot.BaseColorImage.size();
    }
    return true;
}

bool Validate(const Skeleton& value, ResourceModuleError* error) noexcept try {
    if (value.Bones.empty() || value.Bones.size() > kMaxElements ||
        !Finite(value.SourceUnitMeters) || value.SourceUnitMeters <= 0.0f ||
        !Finite(value.ImportScale) || value.ImportScale <= 0.0f ||
        !AxesValid(value.AxisRight, value.AxisUp, value.AxisFront) ||
        value.RootMotionBoneIndex < -1 ||
        value.RootMotionBoneIndex >= static_cast<std::int64_t>(value.Bones.size()))
        return Invalid(error, "Skeleton topology or coordinate metadata is invalid.");
    std::unordered_set<std::string_view> names;
    for (std::size_t index = 0; index < value.Bones.size(); ++index) {
        const auto& bone = value.Bones[index];
        if (bone.Name.empty() || !names.emplace(bone.Name).second ||
            bone.ParentIndex < -1 || bone.ParentIndex >= static_cast<std::int64_t>(index) ||
            !Finite(bone.Translation) || !Finite(bone.Rotation) || !Finite(bone.Scale))
            return Invalid(error, "Skeleton has an invalid bone, cycle or duplicate name.");
    }
    if (value.RootMotionBoneIndex >= 0 && !value.RootMotionBoneName.empty() &&
        value.Bones[value.RootMotionBoneIndex].Name != value.RootMotionBoneName)
        return Invalid(error, "Skeleton root-motion bone name does not match its index.");
    return true;
} catch (...) {
    return Invalid(error, "Skeleton validation could not allocate its name index.");
}

bool Validate(const Skin& value, ResourceModuleError* error) noexcept try {
    if (value.BoneNames.empty() || value.BoneNames.size() > kMaxElements ||
        value.BoneNames.size() != value.InverseBindMatrices.size())
        return Invalid(error, "Skin joints and inverse bind matrices do not match.");
    std::unordered_set<std::string_view> names;
    for (std::size_t index = 0; index < value.BoneNames.size(); ++index) {
        if (value.BoneNames[index].empty() || !names.emplace(value.BoneNames[index]).second ||
            !Finite(value.InverseBindMatrices[index]))
            return Invalid(error, "Skin contains a duplicate joint or invalid inverse bind matrix.");
    }
    return true;
} catch (...) {
    return Invalid(error, "Skin validation could not allocate its joint index.");
}

bool Validate(const Clip& value, ResourceModuleError* error) noexcept try {
    if (value.BoneCount == 0 || value.BoneCount > kMaxElements ||
        !Finite(value.DurationSeconds) || value.DurationSeconds < 0.0f ||
        !Finite(value.SampleRate) || value.SampleRate <= 0.0f ||
        !Finite(value.SourceUnitMeters) || value.SourceUnitMeters <= 0.0f ||
        !Finite(value.ImportScale) || value.ImportScale <= 0.0f ||
        !Finite(value.CycleDelta) ||
        !AxesValid(value.AxisRight, value.AxisUp, value.AxisFront) ||
        value.RootMotionBoneIndex < -1 || value.RootMotionBoneIndex >= static_cast<std::int64_t>(value.BoneCount) ||
        value.Tracks.empty() || value.Tracks.size() > value.BoneCount)
        return Invalid(error, "Clip timeline, skeleton binding or coordinate metadata is invalid.");
    std::unordered_set<std::uint32_t> bones;
    for (const auto& track : value.Tracks) {
        if (track.BoneIndex >= value.BoneCount || !bones.emplace(track.BoneIndex).second ||
            track.Samples.empty() || track.Samples.size() > kMaxElements)
            return Invalid(error, "Clip has an invalid, duplicate or empty bone track.");
        float previous = -1.0f;
        for (const auto& sample : track.Samples) {
            if (!Finite(sample) || sample.TimeSeconds < 0.0f ||
                sample.TimeSeconds <= previous ||
                sample.TimeSeconds > value.DurationSeconds + 0.001f)
                return Invalid(error, "Clip samples are invalid or out of time order.");
            previous = sample.TimeSeconds;
        }
    }
    return true;
} catch (...) {
    return Invalid(error, "Clip validation could not allocate its track index.");
}

template <typename T>
TypeId ResourceData<T>::Type() const noexcept { return MakeTypeId(Traits<T>::Name); }

template <typename T>
ResourceSchemaView ResourceData<T>::Schema() const noexcept {
    std::span<const ResourceFieldSchema> fields;
    if constexpr (std::is_same_v<T, Mesh>) {
        static const std::array<ResourceFieldSchema, 4> meshFields{{
            {{"Label", 5}, MakeTypeId("string")},
            {{"Vertices", 8}, MakeTypeId("vector<tye.fbx.Vertex>")},
            {{"Indices", 7}, MakeTypeId("vector<uint32>")},
            {{"SubMeshes", 9}, MakeTypeId("vector<tye.fbx.SubMesh>")},
        }};
        fields = meshFields;
    } else if constexpr (std::is_same_v<T, Material>) {
        static const std::array<ResourceFieldSchema, 2> materialFields{{
            {{"Label", 5}, MakeTypeId("string")},
            {{"Slots", 5}, MakeTypeId("vector<tye.fbx.MaterialSlot>")},
        }};
        fields = materialFields;
    } else if constexpr (std::is_same_v<T, Skeleton>) {
        static const std::array<ResourceFieldSchema, 9> skeletonFields{{
            {{"Label", 5}, MakeTypeId("string")},
            {{"Bones", 5}, MakeTypeId("vector<tye.fbx.Bone>")},
            {{"RootMotionBoneIndex", 19}, MakeTypeId("int32")},
            {{"RootMotionBoneName", 18}, MakeTypeId("string")},
            {{"SourceUnitMeters", 16}, MakeTypeId("float32")},
            {{"ImportScale", 11}, MakeTypeId("float32")},
            {{"AxisRight", 9}, MakeTypeId("string")},
            {{"AxisUp", 6}, MakeTypeId("string")},
            {{"AxisFront", 9}, MakeTypeId("string")},
        }};
        fields = skeletonFields;
    } else if constexpr (std::is_same_v<T, Skin>) {
        static const std::array<ResourceFieldSchema, 3> skinFields{{
            {{"Label", 5}, MakeTypeId("string")},
            {{"BoneNames", 9}, MakeTypeId("vector<string>")},
            {{"InverseBindMatrices", 19}, MakeTypeId("vector<tye.fbx.Mat4>")},
        }};
        fields = skinFields;
    } else {
        static const std::array<ResourceFieldSchema, 13> clipFields{{
            {{"Label", 5}, MakeTypeId("string")},
            {{"DurationSeconds", 15}, MakeTypeId("float32")},
            {{"SampleRate", 10}, MakeTypeId("float32")},
            {{"BoneCount", 9}, MakeTypeId("uint32")},
            {{"RootMotionBoneIndex", 19}, MakeTypeId("int32")},
            {{"RootMotionBoneName", 18}, MakeTypeId("string")},
            {{"SourceUnitMeters", 16}, MakeTypeId("float32")},
            {{"ImportScale", 11}, MakeTypeId("float32")},
            {{"AxisRight", 9}, MakeTypeId("string")},
            {{"AxisUp", 6}, MakeTypeId("string")},
            {{"AxisFront", 9}, MakeTypeId("string")},
            {{"CycleDelta", 10}, MakeTypeId("tye.fbx.Vec3")},
            {{"Tracks", 6}, MakeTypeId("vector<tye.fbx.Track>")},
        }};
        fields = clipFields;
    }
    constexpr auto name = Traits<T>::Name;
    return {{name.data(), name.size()}, kSchemaVersion,
            MakeTypeId(Traits<T>::Contract), fields.data(),
            static_cast<std::uint32_t>(fields.size()),
            {1, MakeTypeId(Traits<T>::Contract), 0,
             ResourceSerializationPortability::Portable}};
}

template <typename T>
std::size_t ResourceData<T>::Size() const noexcept { return sizeof(T); }

template <typename T>
std::size_t ResourceData<T>::Alignment() const noexcept { return alignof(T); }

template <typename T>
std::uint32_t ResourceData<T>::Serialize(const void* object, ResourceWriter& writer,
                                         ResourceModuleError* error) const noexcept {
    if (object == nullptr || !Validate(*static_cast<const T*>(object), error)) return 0;
    Archive<false> archive(writer);
    try {
        if (archive(*static_cast<const T*>(object))) return 1;
    } catch (...) {}
    SetResourceModuleError(error, "fbx.serialize_failed", "FBX resource encoding failed.");
    return 0;
}

template <typename T>
std::uint32_t ResourceData<T>::Deserialize(ResourceReader& reader, ResourceObjectStorage storage,
                                           ResourceModuleError* error) const noexcept {
    if (!StorageValid<T>(storage) || reader.SourceSchemaVersion() != kSchemaVersion) {
        SetResourceModuleError(error, "fbx.deserialize_schema_unsupported", "FBX storage or schema is incompatible.");
        return 0;
    }
    T* result = nullptr;
    try {
        result = std::construct_at(static_cast<T*>(storage.Data));
        Archive<true> archive(reader);
        if (archive(*result) && Validate(*result, error)) return 1;
    } catch (...) {
        SetResourceModuleError(error, "fbx.deserialize_failed", "FBX resource decoding failed.");
    }
    if (result != nullptr) std::destroy_at(result);
    if (error != nullptr && error->Code[0] == '\0')
        SetResourceModuleError(error, "fbx.deserialize_failed", "FBX resource payload is malformed.");
    return 0;
}

template <typename T>
std::uint32_t ResourceData<T>::CopyConstruct(const void* object, ResourceObjectStorage storage,
                                             ResourceModuleError* error) const noexcept {
    if (object == nullptr || !StorageValid<T>(storage)) {
        SetResourceModuleError(error, "fbx.copy_storage_invalid", "FBX copy storage is invalid.");
        return 0;
    }
    try {
        std::construct_at(static_cast<T*>(storage.Data), *static_cast<const T*>(object));
        return 1;
    } catch (...) {
        SetResourceModuleError(error, "fbx.copy_failed", "FBX resource copy failed.");
        return 0;
    }
}

template <typename T>
std::uint32_t ResourceData<T>::MoveConstruct(void* object, ResourceObjectStorage storage,
                                             ResourceModuleError* error) const noexcept {
    if (object == nullptr || !StorageValid<T>(storage)) {
        SetResourceModuleError(error, "fbx.move_storage_invalid", "FBX move storage is invalid.");
        return 0;
    }
    try {
        std::construct_at(static_cast<T*>(storage.Data), std::move(*static_cast<T*>(object)));
        return 1;
    } catch (...) {
        SetResourceModuleError(error, "fbx.move_failed", "FBX resource move failed.");
        return 0;
    }
}

template <typename T>
void ResourceData<T>::Destroy(void* object) const noexcept {
    if (object != nullptr) std::destroy_at(static_cast<T*>(object));
}

template class ResourceData<Mesh>;
template class ResourceData<Material>;
template class ResourceData<Skeleton>;
template class ResourceData<Skin>;
template class ResourceData<Clip>;

}  // namespace tye::fbx_data
