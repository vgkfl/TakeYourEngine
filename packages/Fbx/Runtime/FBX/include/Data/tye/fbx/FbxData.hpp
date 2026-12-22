#ifndef TYE_RESOURCE_MODULES_FBX_DATA_FBX_DATA_HPP
#define TYE_RESOURCE_MODULES_FBX_DATA_FBX_DATA_HPP

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace tye::fbx_data {

struct Vec2 final {
    float X = 0.0f;
    float Y = 0.0f;
};

struct Vec3 final {
    float X = 0.0f;
    float Y = 0.0f;
    float Z = 0.0f;
};

struct Quat final {
    float X = 0.0f;
    float Y = 0.0f;
    float Z = 0.0f;
    float W = 1.0f;
};

// Column-major, for direct use with the graphics matrix convention.
struct Mat4 final {
    std::array<float, 16> Elements{};
};

struct Vertex final {
    Vec3 Position;
    Vec3 Normal;
    Vec2 TexCoord;
    std::array<std::uint32_t, 4> BoneIndices{};
    std::array<float, 4> BoneWeights{};
};

struct SubMesh final {
    std::string Name;
    std::uint32_t FirstIndex = 0;
    std::uint32_t IndexCount = 0;
    std::uint32_t MaterialIndex = 0;
};

struct Mesh final {
    static constexpr const char* TyeStableTypeName = "tye.fbx.mesh";

    std::string Label;
    std::vector<Vertex> Vertices;
    std::vector<std::uint32_t> Indices;
    std::vector<SubMesh> SubMeshes;
};

struct MaterialSlot final {
    std::string Name;
    std::array<float, 4> BaseColorFactor{1.0f, 1.0f, 1.0f, 1.0f};
    // Source reference only. Image resources resolve and decode this separately.
    std::string BaseColorImage;
    std::uint32_t DoubleSided = 0;
    std::uint32_t BlendMode = 0;  // 0: opaque, 1: alpha blend.
};

struct Material final {
    static constexpr const char* TyeStableTypeName = "tye.fbx.material";

    std::string Label;
    // Index is identical to Mesh::SubMesh::MaterialIndex.
    std::vector<MaterialSlot> Slots;
};

struct Bone final {
    std::string Name;
    std::int32_t ParentIndex = -1;
    Vec3 Translation;
    Quat Rotation;
    Vec3 Scale{1.0f, 1.0f, 1.0f};
};

struct Skeleton final {
    static constexpr const char* TyeStableTypeName = "tye.fbx.skeleton";

    std::string Label;
    std::vector<Bone> Bones;
    std::int32_t RootMotionBoneIndex = -1;
    std::string RootMotionBoneName;
    float SourceUnitMeters = 1.0f;
    float ImportScale = 1.0f;
    std::string AxisRight = "X";
    std::string AxisUp = "Y";
    std::string AxisFront = "Z";
};

struct Skin final {
    static constexpr const char* TyeStableTypeName = "tye.fbx.skin";

    std::string Label;
    // Vertex::BoneIndices index these arrays. BoneNames resolve to Skeleton::Bones.
    std::vector<std::string> BoneNames;
    std::vector<Mat4> InverseBindMatrices;
};

struct Sample final {
    float TimeSeconds = 0.0f;
    Vec3 Translation;
    Quat Rotation;
    Vec3 Scale{1.0f, 1.0f, 1.0f};
};

struct Track final {
    std::uint32_t BoneIndex = 0;
    std::vector<Sample> Samples;
};

struct Clip final {
    static constexpr const char* TyeStableTypeName = "tye.fbx.clip";

    std::string Label;
    float DurationSeconds = 0.0f;
    float SampleRate = 0.0f;
    std::uint32_t BoneCount = 0;
    std::int32_t RootMotionBoneIndex = -1;
    std::string RootMotionBoneName;
    float SourceUnitMeters = 1.0f;
    float ImportScale = 1.0f;
    std::string AxisRight = "X";
    std::string AxisUp = "Y";
    std::string AxisFront = "Z";
    Vec3 CycleDelta;
    std::vector<Track> Tracks;
};

}  // namespace tye::fbx_data

#endif  // TYE_RESOURCE_MODULES_FBX_DATA_FBX_DATA_HPP
