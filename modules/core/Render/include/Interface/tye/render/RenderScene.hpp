#ifndef TYE_RENDER_SCENE_HPP
#define TYE_RENDER_SCENE_HPP

#include <Render/include/Interface/tye/render/RenderControlApi.hpp>
#include <Render/include/Data/tye/render/SourceHandle.hpp>

namespace tye::render {

// Authored by the producer that knows the source asset. Asset is a persistent
// catalog address within SourceView::ResourceNamespace, never a Source handle
// or material-slot number. Empty metadata does not imply an editable asset.
struct MaterialAssetDescription final {
    AssetReference Asset{};
    char Name[128]{};
    AssetReference Shader{};
    AssetReference Textures[TextureSlotCount]{};
};
inline constexpr std::uint64_t MaxMaterialAssetMetadataBytes = 8ull * 1024ull * 1024ull;

// Source arrays are borrowed only for RegisterSource. Images are indexed by
// MaterialIndex * TextureSlotCount + TextureSlot; ImageCount is zero or
// MaterialCount * TextureSlotCount. Empty slots select the Shader defaults.
// The identity/version names an immutable mesh + material revision. Registering
// a different version for the same owner/identity supersedes its old handle for
// future extraction; already prepared/submitted frames keep their old data.
struct SourceView final {
    std::uint32_t StructSize = sizeof(SourceView);
    // Authoritative resource namespace, shared by Worlds using the same asset
    // catalog. Identity + Version name immutable content within this namespace.
    // Module-local numbers must use a distinct namespace; zero is rejected.
    std::uint64_t ResourceNamespace = 0;
    std::uint64_t Identity = 0;
    std::uint64_t Version = 0;
    ResidentMeshView Mesh{};
    const MaterialBinding* Materials = nullptr;
    std::uint32_t MaterialCount = 0;
    const ImageView* Images = nullptr;
    std::uint32_t ImageCount = 0;
    // Optional complete slot-to-asset map, copied on registration. The count
    // is zero or MaterialCount; slots with no authored identity remain empty.
    const MaterialAssetDescription* MaterialAssets = nullptr;
    std::uint32_t MaterialAssetCount = 0;
};

inline constexpr std::uint32_t InspectionRangePage = 8;
inline constexpr std::uint32_t InspectionMaterialPage = 2;
struct ImageInspection final {
    std::uint64_t Identity = 0, Version = 0;
    std::uint32_t Width = 0, Height = 0;
    ImageFormat Format = ImageFormat::Rgba8Srgb;
    std::uint32_t Bound = 0;
};
struct MaterialInspection final {
    std::uint32_t Index = 0;
    MaterialBinding Binding{};
    ImageInspection Images[TextureSlotCount]{};
    MaterialAssetDescription Asset{};
};
struct MaterialAssetInspectionRequest final {
    std::uint32_t StructSize = sizeof(MaterialAssetInspectionRequest);
    // Zero discovers a unique address in this World Control only. A successful
    // response supplies the namespace to retain for subsequent exact queries.
    std::uint64_t ResourceNamespace = 0;
    AssetReference Asset{};
};
struct MaterialAssetInspection final {
    std::uint32_t StructSize = sizeof(MaterialAssetInspection);
    std::uint64_t ResourceNamespace = 0;
    MaterialInspection Material{};
    // Current immutable source revision for preview/cache validation only;
    // these are not the persistent identity or a material-file content version.
    SourceHandle Source{};
    std::uint64_t SourceVersion = 0;
};
struct SourceInspectionRequest final {
    std::uint32_t StructSize = sizeof(SourceInspectionRequest);
    SourceHandle Source{};
    InstanceTarget Target{};
    std::uint32_t RangeOffset = 0, MaterialOffset = 0;
};
// Copied descriptors of owner-held immutable content. Counts describe source
// geometry, not visible triangles, per-entity draw calls or device memory.
struct SourceInspection final {
    std::uint32_t StructSize = sizeof(SourceInspection);
    SourceHandle Source{};
    std::uint64_t ResourceNamespace = 0, Identity = 0, Version = 0;
    std::uint64_t MeshIdentity = 0, MeshVersion = 0;
    std::uint32_t VertexCount = 0, IndexCount = 0, JointCount = 0;
    std::uint32_t RangeTotal = 0, RangeOffset = 0, RangeCount = 0;
    DrawRange Ranges[InspectionRangePage]{};
    std::uint32_t MaterialTotal = 0, MaterialOffset = 0, MaterialCount = 0;
    MaterialInspection Materials[InspectionMaterialPage]{};
    InstanceTarget Target{};
    std::uint64_t AcceptedSnapshot = 0;
    std::uint32_t TargetPresent = 0, BoneCount = 0, OverrideCount = 0;
};

// Transient Pass output, never an ECS component. Transform and animation
// remain authoritative; Render resolves Source and retains the frame resources.
struct RenderInstance final {
    SourceHandle Source{};
    float WorldFromLocal[16]{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    std::uint32_t Order = 0;
    std::uint32_t Enabled = 0;
    std::uint32_t Skinned = 0;
    std::uint32_t DrawLayers = 1;
    friend bool operator==(const RenderInstance&, const RenderInstance&) = default;
};

// Project Feature/Pass prepares this POD batch. Render copies it before return
// and retains no producer callbacks, component storage or project objects.
struct PreparedInstance final {
    RenderInstance Instance{};
    InstanceTarget Target{};
    const float* BonePalette = nullptr;
    std::uint32_t BoneCount = 0;
    std::uint32_t InstanceGroup = 0;
    const MaterialOverride* Overrides = nullptr;
    std::uint32_t OverrideCount = 0;
};
struct PreparedSnapshot final {
    std::uint32_t StructSize = sizeof(PreparedSnapshot);
    const PreparedInstance* Instances = nullptr;
    std::uint32_t Count = 0;
};

} // namespace tye::render
#endif
