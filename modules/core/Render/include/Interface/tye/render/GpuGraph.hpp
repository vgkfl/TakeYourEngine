#pragma once
#include <cstdint>
#include <ModuleSdk/include/Support/tye/common/Handle.hpp>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>
#include <Render/include/Data/tye/render/Material.hpp>

namespace tye::render {
inline constexpr std::uint32_t MaxGpuResources = 40, MaxGpuPasses = 48, MaxGpuTextureInputs = 8;
inline constexpr std::uint32_t MaxGpuBuffers = 16, MaxGpuBufferBindings = 8;
inline constexpr std::uint32_t MaxGpuPrograms = MaxGpuPasses * MaxMeshMaterialSlots;
inline constexpr std::uint64_t MaxGpuGraphBytes = 256ull * 1024 * 1024;
inline constexpr std::uint32_t MaxFullscreenShaderBytes = 16 * 1024;
inline constexpr std::uint32_t MaxFullscreenLibraryBytes = 30 * 1024;
// Color8 follows the target's RGBA/BGRA channel order, including native copies.
enum class GpuFormat : std::uint32_t { TargetColor = 1, Color8, Depth32, Rgba16Float, R32Float };
enum class GpuOperation : std::uint32_t {
    Clear = 1, Sky, Forward, DirectionalShadow, Copy, Output, Fullscreen, FullscreenGraph,
    PlanarReflection, MeshGraph, Compute, NativeRender, NativeCompute, Upload
};
enum class AttachmentLoad : std::uint32_t { Clear = 1, Load };
enum class AttachmentStore : std::uint32_t { Store = 1, Discard };
enum class GpuStorage : std::uint32_t { Frame = 0, History, Retained, FrameMsaa2 };
enum class GpuPassTrigger : std::uint32_t { EveryFrame = 0, OnChange, Manual, OnInputs };
enum class GpuMeshBlend : std::uint32_t { Opaque = 0, PremultipliedAlpha, Additive };
enum class GpuProgramFormat : std::uint32_t {
    MetalSource = 0, MetalFullscreenLibrary, MetalMeshDeformationV1
};
enum class MissingMeshTag : std::uint32_t { Skip = 0, UseSlotZero };
struct GpuMeshMaterialSlot final {
    std::uint32_t Shader = 0; // Zero uses the model's built-in Material binding.
    std::uint32_t UseModelInputs = 0;
    float Parameters[4]{};
    TypeId Fields[4]{};
    friend bool operator==(const GpuMeshMaterialSlot&,const GpuMeshMaterialSlot&) = default;
};
struct GpuResource final {
    std::uint32_t Id = 0;
    GpuFormat Format = GpuFormat::Color8;
    // Both zero: match the current target; otherwise fixed dimensions.
    std::uint32_t Width = 0, Height = 0;
    // Relative extents use ceil(target / divisor) independently on both axes.
    std::uint32_t ScaleDivisor = 1;
    // History has one complete writer and starts at zero on a new view plan
    // or a target resize. It is available only on ordered view graphs.
    GpuStorage Storage = GpuStorage::Frame;
    friend bool operator==(const GpuResource&, const GpuResource&) = default;
};
// Untyped GPU storage. The project defines the item layout.
// Stride is a multiple of four bytes. IDs share the texture ID namespace.
struct GpuBufferResource final {
    std::uint32_t Id = 0, ElementCount = 0, Stride = 0;
    GpuStorage Storage = GpuStorage::Frame;
    friend bool operator==(const GpuBufferResource&, const GpuBufferResource&) = default;
};
struct GpuPass final {
    std::uint32_t Id = 0;
    GpuOperation Operation = GpuOperation::Clear;
    std::uint32_t Color = 0, Depth = 0, SampleDepth = 0;
    // Copy/Fullscreen: Source -> Color. Output: Color must be TargetColor.
    std::uint32_t Source = 0;
    AttachmentLoad ColorLoad = AttachmentLoad::Load, DepthLoad = AttachmentLoad::Load;
    AttachmentStore ColorStore = AttachmentStore::Store, DepthStore = AttachmentStore::Store;
    std::uint32_t DependsOn[8]{};
    std::uint32_t DependencyCount = 0;
    // Forward Parameters: x=channel (0 lit, 1 albedo, 2 world normal, 3 roughness,
    // 4 metallic, 5 visibility, 6 direct, 7 indirect diffuse, 8 indirect specular, 9 emission).
    // y=weather wetness, z=wet roughness multiplier, w=cutout filtering, all [0,1].
    // Zero wetness and filtering keep weather and cutout adjustments disabled.
    // Fullscreen only. Source is a separate Color8 or Rgba16Float resource.
    // ColorLoad must be Clear. Parameters are immutable for the graph version.
    std::uint32_t Shader = 0;
    float Parameters[4]{};
    // FullscreenGraph and MeshGraph. Slots follow this positional array.
    std::uint32_t TextureInputs[MaxGpuTextureInputs]{};
    std::uint32_t TextureInputCount = 0;
    // Set a bit to sample that history input's previous submitted frame.
    std::uint32_t PreviousTextureInputsMask = 0;
    // PlanarReflection only. World-space plane dot(unitNormal, position) + w = 0.
    float ReflectionPlane[4]{};
    // Scene draw operations. Zero selects every layer.
    std::uint32_t DrawLayers = 0;
    // MeshGraph only. Blended passes depth-test but do not write depth.
    GpuMeshBlend MeshBlend = GpuMeshBlend::Opaque;
    // Positional GPU buffer bindings. A set bit identifies a complete output
    // binding on a Compute pass. Other bindings consume an earlier output.
    std::uint32_t Buffers[MaxGpuBufferBindings]{};
    std::uint32_t BufferCount = 0, BufferWriteMask = 0;
    // Compute only: one work item per output element, in a one-dimensional grid.
    std::uint32_t WorkItems = 0;
    // Conditional passes initialize on first use. All of their outputs must
    // be retained, with one complete writer per resource.
    GpuPassTrigger Trigger = GpuPassTrigger::EveryFrame;
    // Native operations name a capability selected in the project command's
    // Bind window. The backend resolves the exact owner at graph publication.
    TypeId NativeCapability = 0;
    ModuleGenerationOwner NativeOwner{};
    std::uint64_t NativeEntry = 0;
    // Routed MeshGraph passes select a slot per original mesh material range.
    TypeId MeshTag = 0;
    PipelineId PipelineAsset{};
    std::uint32_t MeshMaterialCount = 0;
    MissingMeshTag Untagged = MissingMeshTag::Skip;
    GpuMeshMaterialSlot MeshMaterials[MaxMeshMaterialSlots]{};
    friend bool operator==(const GpuPass&, const GpuPass&) = default;
};
inline void ApplyPassValues(float* values, const PassOverrides& overrides, const GpuPass& pass,
                            unsigned slot, bool specific) noexcept {
    if (specific && pass.PipelineAsset==PipelineId{}) return;
    const auto pipeline=specific?pass.PipelineAsset:PipelineId{};
    for(unsigned i=0;i<overrides.Count;++i) {
        const auto& row=overrides.Rows[i];
        if (row.Group() && !specific) continue;
        if (row.Pipeline!=pipeline || row.Target.Tag!=pass.MeshTag || row.Target.Slot!=slot) continue;
        for(unsigned j=0;j<4;++j) if (row.Fields[j])
            for(unsigned k=0;k<4;++k) if (row.Fields[j]==pass.MeshMaterials[slot].Fields[k])
                values[k]=row.Values[j];
        return;
    }
}
// -1 means filtered out, -2 an invalid explicit slot. An explicit author
// group owns the entire stage, including pipelines without a checked row.
inline int ResolveMaterialRoute(TypeId tag,PipelineId pipeline,unsigned slots,
                                const ShaderPassTags& tags,const PassOverrides* material,
                                const PassOverrides* instance,int fallback) noexcept {
    for (auto* values : {instance,material}) {
        if (!values) continue;
        bool bound=false;
        for (unsigned i=0;i<values->Count;++i) {
            const auto& row=values->Rows[i];
            if (!row.Group() || row.Target.Tag!=tag) continue;
            bound=true;
            if (pipeline!=PipelineId{} && row.Pipeline==pipeline)
                return row.Target.Slot<slots?static_cast<int>(row.Target.Slot):-2;
        }
        if (bound) return -1;
    }
    for (std::uint32_t i = 0; i < tags.Count; ++i) {
        const auto& entry = tags.Entries[i];
        if (entry.Tag == tag)
            return entry.Slot < slots ? static_cast<int>(entry.Slot) : -2;
    }
    return fallback;
}
inline int ResolveMeshMaterialSlot(const GpuPass& pass,const ShaderPassTags& tags,
                                   const PassOverrides* material=nullptr,const PassOverrides* instance=nullptr) noexcept {
    return ResolveMaterialRoute(pass.MeshTag,pass.PipelineAsset,pass.MeshMaterialCount,tags,material,instance,
                                pass.Untagged==MissingMeshTag::UseSlotZero?0:-1);
}

enum class NativeGpuBackend : std::uint32_t { Metal = 1 };
enum class NativeGpuAccess : std::uint32_t { Read = 1, Write, ReadWrite };
struct NativeGpuTexture final {
    void* Texture = nullptr;
    std::uint32_t Resource = 0, Width = 0, Height = 0;
    GpuFormat Format{};
    NativeGpuAccess Access{};
};
struct NativeGpuBuffer final {
    void* Buffer = nullptr;
    std::uint32_t Resource = 0, ElementCount = 0, Stride = 0;
    NativeGpuAccess Access{};
};
// All pointers are borrowed for the synchronous Encode call. Providers may
// encode work on Encoder and bind the declared resources. Render owns encoder
// termination, submissions and presentations. Callbacks must not re-enter
// Render, escape the borrows or schedule host callbacks from GPU completions.
struct NativeGpuPassContext final {
    std::uint32_t StructSize = sizeof(NativeGpuPassContext);
    NativeGpuBackend Backend = NativeGpuBackend::Metal;
    GpuOperation Operation{};
    std::uint32_t Pass = 0;
    std::uint64_t View = 0, Entry = 0;
    void* Device = nullptr;
    void* Encoder = nullptr;
    std::uint32_t Width = 0, Height = 0;
    std::uint32_t TextureCount = 0, BufferCount = 0;
    float Parameters[4]{};
    float WorldFromClip[16]{}, CameraPosition[4]{};
    NativeGpuTexture Color{}, Depth{};
    NativeGpuTexture Textures[MaxGpuTextureInputs]{};
    NativeGpuBuffer Buffers[MaxGpuBufferBindings]{};
};
struct NativeGpuPassApi final {
    static constexpr std::uint32_t Version = 1;
    static constexpr std::uint64_t Contract = MakeTypeId("tye.render.native-gpu-pass.v1;supports;encode");
    std::uint32_t (*Supports)(std::uint64_t entry, GpuOperation operation) noexcept = nullptr;
    std::uint32_t (*Encode)(const NativeGpuPassContext*) noexcept = nullptr;
};
// Graph-local program identity and UTF-8 Metal source provided by project code.
// Render supplies the entry points, bindings and fullscreen triangle. Define:
// Fullscreen: float4 tye_fullscreen(float2 uv, texture2d<float> source, float4 parameters)
// FullscreenGraph: float4 tye_fullscreen_graph(float2 uv,
//     constant TyeFullscreenFrame& frame, float4 parameters, ...texture inputs)
// MeshGraph: float4 tye_mesh_graph(TyeMeshSurface surface,
//     constant TyeFullscreenFrame& frame, float4 parameters, ...texture inputs)
// MetalMeshDeformationV1 also defines void tye_mesh_deform(thread TyeMeshVertex& point,
//     constant TyeFullscreenFrame& frame, float4 parameters, ...texture inputs, ...read buffers).
// Render supplies World, Normal and UV after instancing and skinning. The hook may change
// World and Normal. Render projects the displaced vertex into the pass's color and depth.
// The hook applies to its ordered MeshGraph pass, not the separate shadow, reflection
// scene draw or CPU picking paths.
// Compute: void tye_compute_graph(uint index, constant TyeFullscreenFrame& frame,
//     float4 parameters, ...texture inputs, ...buffer bindings)
// FullscreenGraph, MeshGraph and Compute receive positional buffers after all
// texture arguments, as device const uint* (read) or device uint* (write).
// The program must initialize the output elements and stay within each binding.
// Metal MeshGraph may define TYE_USE_MODEL_MAPS to interpret raw material maps.
// After graph textures and buffers, accept six texture2d<float> arguments in order:
// base color, normal, metallic, roughness, occlusion, emissive. Use model inputs.
// In this mode surface factors, geometric normal and environment precede map sampling.
// Surface provides World, Normal, UV, BaseColor, Emissive and MaterialValues
// (metallic, roughness, occlusion, normal scale). BaseColor contains linear
// vertex, material and base texture color. EnvironmentDiffuse and EnvironmentSpecular
// are linear lighting samples, LocalProbeWeight is the total local coverage [0,1].
// Texture inputs match their graph format.
// Input types follow graph formats: depth2d<float> or texture2d<float>.
// Frame provides WorldFromClip (column-major, clip Z in [0,1]), CameraPosition
// and OutputSize (xy dimensions, zw inverse dimensions).
// UV is normalized with a top-left origin. SourceBytes excludes a terminator.
struct FullscreenShader final {
    std::uint32_t Id = 0;
    std::uint32_t SourceBytes = 0;
    const char* Source = nullptr;
    // MetalFullscreenLibrary uses the tye.render.fullscreen.v1 fragment
    // contract, with entry tye_hlsl_fragment and fixed slots 0/0/0.
    GpuProgramFormat Format = GpuProgramFormat::MetalSource;
};
// All descriptions are borrowed for publication; successful publication copies
// and compiles the candidate. Identity+Version denotes immutable topology.
// Failed publication preserves the accepted plan and all in-flight frames.
struct GpuGraphView final {
    std::uint32_t StructSize = sizeof(GpuGraphView);
    std::uint64_t Identity = 0, Version = 0;
    const GpuResource* Resources = nullptr;
    std::uint32_t ResourceCount = 0;
    const GpuPass* Passes = nullptr;
    std::uint32_t PassCount = 0;
    const FullscreenShader* Shaders = nullptr;
    std::uint32_t ShaderCount = 0;
    const GpuBufferResource* Buffers = nullptr;
    std::uint32_t BufferCount = 0;
};
// Opt-in extension. The first member is the original ABI view; keep the
// enclosing object alive for the whole publish call (never slice its prefix).
enum class BufferDomain : std::uint32_t { View, World, Shared };
enum class BufferRole : std::uint32_t { Read, Write, ClearOnExit };
enum class BufferPressure : std::uint32_t { Skip, Wait, Expand };
struct BufferBinding {
    std::uint64_t Key=0;
    BufferDomain Domain{};
    BufferRole Role{};
    BufferPressure Pressure{};
    friend bool operator==(const BufferBinding&,const BufferBinding&)=default;
};
struct ScopedGpuGraph {
    GpuGraphView Graph{};
    BufferBinding Bindings[MaxGpuBuffers]{};
};
inline bool ValidGraphSize(std::uint32_t size) noexcept {
    return size==sizeof(GpuGraphView) || size==sizeof(ScopedGpuGraph);
}
struct GpuGraphInfo final {
    std::uint32_t StructSize = sizeof(GpuGraphInfo);
    std::uint64_t Identity = 0, Version = 0, CompileCount = 0;
    std::uint32_t PassCount = 0, Order[MaxGpuPasses]{};
    std::uint32_t ResourceCount = 0;
    GpuResource Resources[MaxGpuResources]{};
    GpuPass Passes[MaxGpuPasses]{}; // Same compiled order as Order.
    std::uint32_t BufferCount = 0;
    GpuBufferResource Buffers[MaxGpuBuffers]{};
    std::uint64_t Generation = 0; // Adopted view plan instance, including after remove/recreate.
};
struct ScopedGraphInfo {
    GpuGraphInfo Graph{};
    struct Publication {
        std::uint64_t Version=0;
        std::uint32_t WriterActive=0,SlotCount=0;
    } Buffers[MaxGpuBuffers]{};
};
struct GpuPassRequest final {
    std::uint32_t StructSize = sizeof(GpuPassRequest);
    std::uint32_t Pass = 0;
    std::uint64_t Generation = 0, Revision = 0;
};
// Optional request prefix extension for a manual Upload pass. Copies the
// prefix synchronously and clears the remainder of its retained output.
// A revision identifies immutable bytes within one view plan generation.
struct GpuPassUpload final {
    GpuPassRequest Request{sizeof(GpuPassUpload)};
    const void* Bytes = nullptr;
    std::uint32_t Size = 0;
};
// Projection and light selection are prepared by the project, independently of
// the camera matrix. One directional shadow map per view in this implementation.
struct DirectionalShadow final {
    std::uint32_t StructSize = sizeof(DirectionalShadow);
    std::uint32_t Enabled = 1, LightIndex = 0;
    float ClipFromWorld[16]{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    float DepthBias = 0.0007f, NormalBias = 0.015f;
    friend bool operator==(const DirectionalShadow&, const DirectionalShadow&) = default;
};
} // namespace tye::render
