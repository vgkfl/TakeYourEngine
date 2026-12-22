#ifndef TYE_RENDER_CONTROL_API_HPP
#define TYE_RENDER_CONTROL_API_HPP

#include <cstdint>

#include <Render/include/Interface/tye/render/CameraTypes.hpp>
#include <Render/include/Data/tye/render/Lighting.hpp>
#include <Render/include/Data/tye/render/Material.hpp>
#include <Render/include/Interface/tye/render/GpuGraph.hpp>
#include <Render/include/Interface/tye/render/UiDrawData.hpp>
#include <ModuleSdk/include/Support/tye/common/Handle.hpp>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>
#include <ModuleSdk/include/Support/tye/module/ClientRetirementToken.hpp>

namespace tye::render {

inline constexpr TypeId ControlType = MakeTypeId("tye.render.control");

enum class TargetKind : std::uint32_t {
    OffscreenRgba8 = 1,
    MacOSLayer = 2,
};

// NativeSurface is borrowed only for Submit. A backend must retain any GPU
// objects it needs before returning; no platform object crosses this API.
// Version must increase for every accepted frame on the same Render Control,
// including when Identity changes after a window or surface replacement.
struct Surface final {
    std::uint32_t StructSize = sizeof(Surface);
    TargetKind Kind = TargetKind::OffscreenRgba8;
    void* NativeSurface = nullptr;
    std::uint64_t Identity = 0;
    std::uint64_t Version = 0;
    std::uint32_t Width = 0;
    std::uint32_t Height = 0;
};

struct Vertex final {
    float PositionX = 0;
    float PositionY = 0;
    float PositionZ = 0;
    float Red = 0;
    float Green = 0;
    float Blue = 0;
    float Alpha = 1;
    float TexCoordU = 0;
    float TexCoordV = 0;
    float NormalX = 0;
    float NormalY = 0;
    float NormalZ = 0; // Zero selects the geometric face normal.
    float TangentX = 0;
    float TangentY = 0;
    float TangentZ = 0;
    float TangentSign = 1; // +Y tangent space; zero tangent uses UV derivatives.
};

inline constexpr std::uint32_t MaxGeometryBytes = 32u * 1024u * 1024u;
inline constexpr std::uint64_t MaxResidentImageBytes = 128ull * 1024ull * 1024ull;
inline constexpr std::uint32_t MaxResidentImages = 256;
inline constexpr std::uint32_t MaxDrawRanges = 4096;
inline constexpr std::uint32_t MaxMaterials = 1024;
inline constexpr std::uint32_t MaxResidentMeshes = 256;
inline constexpr std::uint64_t MaxResidentMeshBytes = 256ull * 1024ull * 1024ull;
inline constexpr std::uint32_t MaxDrawItems = 4096;
inline constexpr std::uint32_t MaxBonesPerInstance = 256;
inline constexpr std::uint64_t MaxFrameInstanceBytes = 16ull * 1024ull * 1024ull;
inline constexpr std::uint32_t MaxOverlayItems = 1024;
inline constexpr std::uint32_t MaxOverlayTextBytes = 256;
inline constexpr std::uint32_t MaxViews = 8;
inline constexpr std::uint64_t DefaultViewIdentity = 1;

enum class OverlayKind : std::uint32_t {
    Rectangle = 1,
    Text = 2,
};

struct OverlayItem final {
    std::uint32_t StructSize = sizeof(OverlayItem);
    OverlayKind Kind = OverlayKind::Rectangle;
    float X = 0;
    float Y = 0;
    float Width = 0;
    float Height = 0;
    float Red = 0;
    float Green = 0;
    float Blue = 0;
    float Alpha = 1;
    const char* Text = nullptr;
    std::uint32_t TextBytes = 0;
};

struct OverlayView final {
    std::uint32_t StructSize = sizeof(OverlayView);
    const OverlayItem* Items = nullptr;
    std::uint32_t Count = 0;
};

struct ImageHandle final {
    std::uint64_t Value = 0;
};

struct MeshHandle final {
    std::uint64_t Value = 0;
};

enum class ImageFormat : std::uint32_t { Rgba8Srgb = 1, Rgba8Linear = 2 };
// Rows are top-down, unpremultiplied RGBA8. Pixels are borrowed only for UploadImage;
// successful upload owns the GPU copy until ReleaseImage or Control retirement.
struct ImageView final {
    std::uint32_t StructSize = sizeof(ImageView);
    std::uint64_t Identity = 0;
    std::uint64_t Version = 0;
    std::uint32_t Width = 0;
    std::uint32_t Height = 0;
    std::uint32_t RowBytes = 0;
    const std::uint8_t* Pixels = nullptr;
    ImageFormat Format = ImageFormat::Rgba8Srgb;
};

struct DrawRange final {
    std::uint32_t FirstIndex = 0;
    std::uint32_t IndexCount = 0;
    std::uint32_t MaterialIndex = 0;
};

struct MaterialBinding final {
    ImageHandle BaseColorImage{}; // Zero preserves vertex-color rendering.
    ImageHandle NormalImage{}, MetallicImage{}, RoughnessImage{}, OcclusionImage{}, EmissiveImage{};
    MaterialParameters Parameters{};
    BuiltinShader Shader = BuiltinShader::Unlit;
    std::uint64_t ShaderInterface = StandardShaderInterface;
    AlphaMode Alpha = AlphaMode::Opaque;
    std::uint32_t DoubleSided = 1;
    ShaderPassTags PassTags{};
    PassOverrides PassValues{};
};

inline ImageHandle& MaterialImage(MaterialBinding& m, std::uint32_t slot) noexcept {
    switch (static_cast<TextureSlot>(slot)) {
    case TextureSlot::BaseColor:return m.BaseColorImage;
    case TextureSlot::Normal:return m.NormalImage;
    case TextureSlot::Metallic:return m.MetallicImage;
    case TextureSlot::Roughness:return m.RoughnessImage;
    case TextureSlot::Occlusion:return m.OcclusionImage;
    default:return m.EmissiveImage;
    }
}
inline ImageHandle MaterialImage(const MaterialBinding& m, std::uint32_t slot) noexcept {
    switch (static_cast<TextureSlot>(slot)) {
    case TextureSlot::BaseColor:return m.BaseColorImage;
    case TextureSlot::Normal:return m.NormalImage;
    case TextureSlot::Metallic:return m.MetallicImage;
    case TextureSlot::Roughness:return m.RoughnessImage;
    case TextureSlot::Occlusion:return m.OcclusionImage;
    default:return m.EmissiveImage;
    }
}

struct SkinInfluence final {
    std::uint32_t Joint[4]{};
    float Weight[4]{};
};

// Source arrays are borrowed for UploadMesh. A successful upload retains GPU
// copies until ReleaseMesh or Control retirement. Identity/Version name an
// immutable geometry revision, independently of frame/pose versions.
struct ResidentMeshView final {
    std::uint32_t StructSize = sizeof(ResidentMeshView);
    std::uint64_t Identity = 0;
    std::uint64_t Version = 0;
    const Vertex* Vertices = nullptr;
    std::uint32_t VertexCount = 0;
    const std::uint32_t* Indices = nullptr;
    std::uint32_t IndexCount = 0;
    const DrawRange* DrawRanges = nullptr;
    std::uint32_t DrawRangeCount = 0;
    const SkinInfluence* Influences = nullptr; // Null for a static mesh.
    std::uint32_t JointCount = 0;
};

// A DrawItem draws all mesh ranges. Materials are indexed by each range's
// MaterialIndex. ClipFromLocal is column-major; BonePalette holds BoneCount
// consecutive column-major matrices in mesh joint order. All arrays are
// borrowed only for Submit. Ordered draws only batch adjacent compatible ranges;
// a nonzero InstanceGroup additionally permits grouping within its segment.
struct DrawItem final {
    std::uint32_t StructSize = sizeof(DrawItem);
    MeshHandle Mesh{};
    const MaterialBinding* Materials = nullptr;
    std::uint32_t MaterialCount = 0;
    float ClipFromLocal[16]{
        1, 0, 0, 0,
        0, 1, 0, 0,
        0, 0, 1, 0,
        0, 0, 0, 1,
    };
    float WorldFromLocal[16]{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    const float* BonePalette = nullptr;
    std::uint32_t BoneCount = 0;
    // Explicitly opt into reordering only within this contiguous opaque group.
    // Zero preserves ordering. Separate groups and submissions never merge.
    std::uint32_t InstanceGroup = 0;
    const MaterialOverride* Overrides = nullptr;
    std::uint32_t OverrideCount = 0;
    std::uint32_t DrawLayers = 1;
};

// Geometry and its arrays are borrowed only for Submit. Identity and Version
// identify the source revision; a backend may use them for future caching.
struct MeshView final {
    std::uint32_t StructSize = sizeof(MeshView);
    std::uint64_t Identity = 0;
    std::uint64_t Version = 0;
    const Vertex* Vertices = nullptr;
    std::uint32_t VertexCount = 0;
    const std::uint32_t* Indices = nullptr;
    std::uint32_t IndexCount = 0;
    // Column-major transform from local positions to clip coordinates.
    float ClipFromLocal[16]{
        1, 0, 0, 0,
        0, 1, 0, 0,
        0, 0, 1, 0,
        0, 0, 0, 1,
    };
    // Optional complete, contiguous partition of Indices. With no ranges,
    // the full mesh is one untextured draw as in Render v2.
    const DrawRange* DrawRanges = nullptr;
    std::uint32_t DrawRangeCount = 0;
    const MaterialBinding* Materials = nullptr;
    std::uint32_t MaterialCount = 0;
};

struct LightingView final {
    std::uint32_t StructSize = sizeof(LightingView);
    Environment Sky{};
    const Light* Lights = nullptr; // Copied during PublishLighting/Submit.
    std::uint32_t Count = 0;
};

// Optional prefix extension. Linear RGBE8, octahedral +Z, four 8x8 maps
// at perceptual roughness 0, 1/3, 2/3, 1. Zero strength disables a map.
struct EnvironmentProbes final {
    std::uint32_t Maps[2][256]{};
    float LocalMin[3]{}, SkyStrength=0;
    float LocalMax[3]{}, LocalStrength=0;
    friend bool operator==(const EnvironmentProbes&,const EnvironmentProbes&)=default;
};
struct ProbedLighting final {
    LightingView Base{sizeof(ProbedLighting)};
    EnvironmentProbes Probes{};
    std::uint32_t NonReceiverLayers=0; // Per-instance layer mask, independent of caster selection.
};
// Three independently positioned volumes. Published by value, strongest
// interior coverage wins over sky, overlapping weights are normalized.
inline constexpr unsigned MaxProbeVolumes=3;
struct ProbeVolume {
    std::uint32_t Map[256]{};
    float Lower[3]{}, Strength=0;
    float Upper[3]{}, Fade=0;
    float Position[3]{}, Parallax=0;
    float Tint[3]{1,1,1}, Reserved=0;
    friend bool operator==(const ProbeVolume&,const ProbeVolume&)=default;
};
struct ProbeVolumes {
    ProbeVolume Items[MaxProbeVolumes]{};
    friend bool operator==(const ProbeVolumes&,const ProbeVolumes&)=default;
};
struct VolumeLighting {
    ProbedLighting Lighting{{sizeof(VolumeLighting)}};
    ProbeVolumes Volumes{};
};
inline const ProbeVolumes* ReadVolumes(const LightingView& input) noexcept {
    return input.StructSize==sizeof(VolumeLighting) ?
        &reinterpret_cast<const VolumeLighting&>(input).Volumes : nullptr;
}
inline const EnvironmentProbes* ReadProbes(const LightingView& input) noexcept {
    return (input.StructSize==sizeof(ProbedLighting) || ReadVolumes(input)) ?
        &reinterpret_cast<const ProbedLighting&>(input).Probes : nullptr;
}

struct Frame final {
    std::uint32_t StructSize = sizeof(Frame);
    Surface Target{};
    float ClearRed = 0;
    float ClearGreen = 0;
    float ClearBlue = 0;
    float ClearAlpha = 1;
    const MeshView* Geometry = nullptr; // Null submits a clear-only frame.
    const DrawItem* Draws = nullptr;
    std::uint32_t DrawCount = 0;
    const LightingView* Lighting = nullptr;
    float WorldFromClip[16]{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    float CameraPosition[3]{0,0,5};
    const DirectionalShadow* Shadow = nullptr;
    // Optional uncullled caster set; null selects Draws. Camera visibility must
    // never remove an off-camera object capable of casting a visible shadow.
    const DrawItem* ShadowDraws = nullptr;
    std::uint32_t ShadowDrawCount = 0;
    const UiDrawData* Ui = nullptr; // copied/uploaded during Submit, after scene passes
    // A complete reflection draw set when main camera culling removed meshes.
    // Null uses Draws. Draws keep their original world transforms.
    const DrawItem* ReflectionDraws = nullptr;
    std::uint32_t ReflectionDrawCount = 0;
};

struct Ticket final {
    std::uint64_t Sequence = 0;
};

// Issued only by the Render Static service for one live World Render Control.
// This is an identity, not a pointer or a lease on the World Control.
struct WorldRenderId final {
    std::uint64_t ServiceInstance = 0;
    std::uint64_t Registration = 0;
    ModuleGenerationOwner Owner{};
    WorldHandle World{};
    [[nodiscard]] bool IsValid() const noexcept {
        return ServiceInstance != 0 && Registration != 0 &&
               Owner.IsValid() && World.IsValid();
    }
    friend bool operator==(const WorldRenderId&, const WorldRenderId&) = default;
};

struct RenderDispatchToken final {
    WorldRenderId Id{};
    std::uint64_t Snapshot = 0;
    [[nodiscard]] bool IsValid() const noexcept { return Id.IsValid() && Snapshot != 0; }
    friend bool operator==(const RenderDispatchToken&,
                           const RenderDispatchToken&) = default;
};

enum class Status : std::uint32_t {
    Ok = 1,
    Invalid = 2,
    Busy = 3,
    WrongThread = 4,
    DeviceFailed = 5,
    NotFound = 6,
    Deferred = 7,
};

enum class CompletionState : std::uint32_t {
    Pending = 1,
    Complete = 2,
    Failed = 3,
};

struct Completion final {
    std::uint32_t StructSize = sizeof(Completion);
    CompletionState State = CompletionState::Pending;
    std::uint8_t CornerRgba[4]{};
    std::uint8_t CenterRgba[4]{};
    std::uint32_t PixelsValid = 0;
    std::uint32_t EncodedDrawCalls = 0;
    std::uint32_t EncodedInstances = 0;
    // Metal device timestamps, available only after physical completion.
    std::uint64_t GpuDurationNs = 0;
    std::uint64_t GraphIdentity = 0, GraphVersion = 0;
    std::uint32_t EncodedPassCount = 0, EncodedPasses[MaxGpuPasses]{};
    std::uint32_t ShadowDrawCalls = 0;
};

struct SourceView;
struct RenderSourceAuthorApi;
struct SourceHandle;
struct PreparedSnapshot;
struct SourceInspectionRequest;
struct SourceInspection;
struct MaterialAssetInspectionRequest;
struct MaterialAssetInspection;

struct ResourceStats final {
    std::uint32_t StructSize = sizeof(ResourceStats);
    std::uint32_t ResidentMeshes = 0, ResidentImages = 0;
    std::uint64_t MeshBytes = 0, ImageBytes = 0;
    std::uint64_t MeshUploads = 0, ImageUploads = 0;
    std::uint64_t MeshCacheHits = 0, ImageCacheHits = 0;
};

struct Presentation final {
    std::uint32_t StructSize = sizeof(Presentation);
    Ticket Accepted{};
    std::uint64_t Snapshot = 0;
    std::uint32_t EncodedDrawCalls = 0;
    std::uint32_t EncodedInstances = 0;
    std::uint32_t InFlight = 0;
};

// A view belongs to one Render Control. Publishing it replaces only that view's
// camera; instance transforms remain shared between all views of the World.
enum class ViewProjection : std::uint32_t { Matrix, Camera };
struct View final {
    std::uint32_t StructSize = sizeof(View);
    std::uint64_t Identity = 0;
    float ClipFromWorld[16]{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    // Matrix mode uses ClipFromWorld directly and Pose.Eye for lighting.
    // Camera mode uses Pose/Lens as
    // the authoritative source; Render derives the visible matrix at publish
    // and reprojects offscreen captures for their own output aspect ratio.
    ViewProjection Projection = ViewProjection::Matrix;
    CameraPose Pose{};
    CameraLens Lens{};
};

// Optional PublishView input. Pass &Camera with StructSize set to the size
// of this record. Ordinary View callers keep the renderer's default clock.
struct ViewWithEffectTime final {
    View Camera{};
    float Seconds = 0;
};

// Opaque instance identity supplied by extraction, including World/entity generations.
struct InstanceTarget final {
    std::uint64_t Low = 0;
    std::uint64_t High = 0;
    friend bool operator==(const InstanceTarget&, const InstanceTarget&) = default;
};
struct InstanceRestriction final {
    InstanceTarget Target{};
    bool Hidden = false;
    bool Unpickable = false;
    friend bool operator==(const InstanceRestriction&, const InstanceRestriction&) = default;
};
struct ViewRestrictions final {
    std::uint32_t StructSize = sizeof(ViewRestrictions);
    const InstanceRestriction* Items = nullptr;
    std::uint32_t Count = 0;
};

struct RenderControlApi final {
    static constexpr TypeId TyeControlType = ControlType;
    static constexpr std::uint32_t TyeInterfaceVersion = 31;
    static constexpr std::uint64_t TyeContractHash = MakeTypeId("tye.render.control.v31;PassOverrides;ShaderMaterial;LinearImages;Tangents;InstanceOverrides;GpuGraphFullscreenV2;HdrHistory;DirectionalShadow;WorldRenderId;CopiedSourceInspection;AuthoredMaterialAssetQuery;CopiedUiDrawData;GatedSourceAuthorCandidatesV1;OrderedViewGraph;PlanarReflection;MeshGraph;DrawLayers;Compute;GraphBuffers;OfflineMetalFullscreenLibrary;RetainedOutputs;ViewPassTriggers;NativeGpuPass;ShaderPassTags;MeshMaterialRouting");

    // Low-level/offscreen path: at most two unretired tickets per Control.
    // Submit copies CPU data; the diagnostic caller explicitly polls/releases.
    // A Control selects diagnostic or managed-scene mode on first successful
    // use. Mixing these ownership modes returns Busy; no parallel GPU ledger.
    Status (*Submit)(void*, const Frame*, Ticket*) noexcept = nullptr;
    Status (*Poll)(void*, Ticket, Completion*) noexcept = nullptr;
    // Release succeeds only after completion. The GPU is never cancelled by it.
    Status (*Release)(void*, Ticket) noexcept = nullptr;
    // Upload copies the image once. Handles are local to this Control and
    // cannot be released while a submitted, unretired frame references them.
    Status (*UploadImage)(void*, const ImageView*, ImageHandle*) noexcept = nullptr;
    Status (*ReleaseImage)(void*, ImageHandle) noexcept = nullptr;
    Status (*UploadMesh)(void*, const ResidentMeshView*, MeshHandle*) noexcept = nullptr;
    Status (*ReleaseMesh)(void*, MeshHandle) noexcept = nullptr;
    Status (*UploadImageTagged)(
        void*, const ImageView*, tye::module::ClientRetirementToken*,
        ImageHandle*) noexcept = nullptr;
    Status (*UploadMeshTagged)(
        void*, const ResidentMeshView*, tye::module::ClientRetirementToken*,
        MeshHandle*) noexcept = nullptr;
    // Idempotent for an immutable revision from the same live owner. Render
    // owns GPU caching and retirement; the project owns only source content.
    Status (*RegisterSource)(void*, const SourceView*,
        tye::module::ClientRetirementToken*, SourceHandle*) noexcept = nullptr;
    Status (*PublishView)(void*, const View*) noexcept = nullptr;
    // ProcessMain for window surfaces. Uses the latest project-published snapshot,
    // never retains ECS borrows. Two bounded in-flight slots, automatic reap;
    // full capacity waits for the oldest GPU ticket, without polling sleeps.
    // Ok means admitted, NOT GPU-complete. Do not Poll/Release Accepted.
    Status (*PresentPrepared)(void*, const Surface*, std::uint64_t viewIdentity,
                              Presentation*) noexcept = nullptr;
    // Stop-side fence for the window owner before destroying its surface.
    // Does not cancel GPU work; Render drains and retires its own tickets.
    Status (*DrainPresentation)(void*) noexcept = nullptr;
    // Copies a bounded overlay for one view. Empty input clears that view.
    // Coordinates are top-left logical points of its presentation target.
    Status (*PublishOverlay)(void*, std::uint64_t viewIdentity,
                             const OverlayView*) noexcept = nullptr;
    // The caller submits this Render-owned identity to the Static presenter.
    // It becomes stale when this World Control or its Static service retires.
    Status (*ReadDispatchToken)(void*, RenderDispatchToken*) noexcept = nullptr;
    // Complete, copied restrictions for one view; empty input restores all instances.
    Status (*PublishViewRestrictions)(void*, std::uint64_t,
                                     const ViewRestrictions*) noexcept = nullptr;
    // Exact triangle hit in the prepared pose. NDC coordinates: [-1,1], Y up.
    // NotFound leaves output untouched. Hidden/unpickable instances are skipped.
    Status (*PickPrepared)(void*, std::uint64_t, float, float,
                          InstanceTarget*) noexcept = nullptr;
    // Complete copied World lighting snapshot. Failure preserves the previous
    // publication. Accepted changes invalidate every view of the World.
    Status (*PublishLighting)(void*, const LightingView*) noexcept = nullptr;
    // Stable registration is available before the first snapshot. A World
    // requests it from Static; it never changes with View or frame version.
    Status (*ReadRenderId)(void*, WorldRenderId*) noexcept = nullptr;
    // Complete copied neutral data. Rejection preserves the current snapshot.
    Status (*PublishSnapshot)(void*, const PreparedSnapshot*) noexcept = nullptr;
    // Device-wide cache counters; not draw counts or per-World ownership.
    Status (*ReadResourceStats)(void*, ResourceStats*) noexcept = nullptr;
    Status (*PublishGpuGraph)(void*, const GpuGraphView*) noexcept = nullptr;
    Status (*ReadGpuGraph)(void*, GpuGraphInfo*) noexcept = nullptr;
    Status (*PublishShadow)(void*, std::uint64_t viewIdentity,
                           const DirectionalShadow*) noexcept = nullptr;
    // Read-only, paged owner validation. No borrowed arrays or GPU objects escape.
    // All failures preserve output; success describes this immutable Source and
    // optionally its target in the latest accepted World snapshot, not GPU completion.
    Status (*InspectSource)(const void*, const SourceInspectionRequest*,
                           SourceInspection*) noexcept = nullptr;
    // Resolves only explicitly registered, live owner-held material addresses.
    // NotFound means unavailable/unloaded, Invalid includes ambiguous identity.
    // Copies the current asset snapshot, never per-entity overrides; no loading,
    // filesystem access or borrowed storage. All failures preserve output.
    Status (*InspectMaterialAsset)(const void*, const MaterialAssetInspectionRequest*,
                                  MaterialAssetInspection*) noexcept = nullptr;
    // Deep-copy the full UI frame for one managed view; empty input clears it.
    Status (*PublishUi)(void*, std::uint64_t viewIdentity,const UiDrawData*) noexcept = nullptr;
    const RenderSourceAuthorApi* SourceAuthoring=nullptr;
    // A view-scoped graph preserves the published Pass array order.
    Status (*PublishViewGpuGraph)(void*, std::uint64_t, const GpuGraphView*) noexcept = nullptr;
    Status (*ReadViewGpuGraph)(void*, std::uint64_t, GpuGraphInfo*) noexcept = nullptr;
    Status (*RemoveView)(void*, std::uint64_t) noexcept = nullptr;
    // Invalidates OnChange or schedules Manual for the next submitted frame.
    // Revisions are monotonic per pass in the exact adopted plan. Pending
    // requests coalesce. Offscreen captures do not consume live requests.
    Status (*RequestViewGpuPass)(void*, std::uint64_t, const GpuPassRequest*) noexcept = nullptr;
};

} // namespace tye::render

#endif
