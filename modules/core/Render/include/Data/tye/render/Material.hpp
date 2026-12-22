#pragma once

#include <Render/include/Data/tye/render/Shader.hpp>

namespace tye::render {

// BaseColorFactor and EmissiveFactor are linear. Texture colors are sRGB;
// normal and scalar maps are unconverted linear data. Scalar channels: R=0..A=3.
// Normals use +Y tangent space and the authored UV coordinates. UV Y is flipped
// only at sampling to match the existing top-down image convention.
struct MaterialParameters final {
    float BaseColorFactor[4]{1,1,1,1};
    float EmissiveFactor[3]{};
    float Metallic = 0;
    float Roughness = .6f;
    float Occlusion = 1;
    float NormalScale = 1;
    float UvScale[2]{1,1};
    float UvOffset[2]{};
    float AlphaCutoff = .02f;
    std::uint32_t MetallicChannel = 0;
    std::uint32_t RoughnessChannel = 0;
    std::uint32_t OcclusionChannel = 0;
    friend bool operator==(const MaterialParameters&, const MaterialParameters&) = default;
};

// An empty pipeline ID is the per-tag fallback. Field IDs include their type.
// Keep this storage bounded and pointer-free for resource views and frame snapshots.
struct PipelineId final {
    std::uint64_t High=0, Low=0;
    friend bool operator==(const PipelineId&,const PipelineId&)=default;
};
struct PassOverride final {
    PipelineId Pipeline{};
    ShaderPassTag Target{};
    TypeId Fields[4]{};
    float Values[4]{};
    // Only in a material override, use the tag's spare word as the author row ID.
    // Zero retains v3 parameter-only semantics. A grouped row with no pipeline
    // is disabled, not a wildcard. One copy per selected stable pipeline ID.
    constexpr unsigned Group() const noexcept { return Target.Reserved; }
    constexpr void SetGroup(unsigned group) noexcept { Target.Reserved=group; }
    friend bool operator==(const PassOverride&,const PassOverride&)=default;
};
inline constexpr unsigned MaxPassOverrides=16;
// No visible row remains for an inherited stage. Keep the exclusion until reset.
inline constexpr unsigned RemovedPassGroup=MaxPassOverrides+1;
struct PassOverrides final {
    std::uint32_t Count=0;
    PassOverride Rows[MaxPassOverrides]{};
    friend bool operator==(const PassOverrides&,const PassOverrides&)=default;
};
struct MaterialData final {
    static constexpr const char* TyeStableTypeName = "tye.render.material";
    AssetIdentityReference Shader{};
    std::uint64_t ShaderInterface = StandardShaderInterface;
    MaterialParameters Parameters{};
    AssetIdentityReference Textures[TextureSlotCount]{};
    AlphaMode Alpha = AlphaMode::Opaque;
    std::uint32_t DoubleSided = 0;
    PassOverrides PassValues{};
};

enum class OverrideField : std::uint32_t {
    BaseColor = 1, Emissive = 2, Metallic = 4, Roughness = 8, Occlusion = 16,
    NormalScale = 32, Uv = 64, AlphaCutoff = 128,
};
inline constexpr std::uint32_t AllOverrideFields = 255;
// Indexed by a source material slot. Render copies this borrowed input into
// the prepared snapshot. Overrides never change Shader, textures or render state.
struct MaterialOverride final {
    std::uint32_t MaterialIndex = 0;
    std::uint32_t Fields = 0;
    MaterialParameters Parameters{};
    PassOverrides PassValues{};
    friend bool operator==(const MaterialOverride&, const MaterialOverride&) = default;
};

} // namespace tye::render
