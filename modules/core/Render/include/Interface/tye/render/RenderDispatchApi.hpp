#ifndef TYE_RENDER_DISPATCH_API_HPP
#define TYE_RENDER_DISPATCH_API_HPP

#include <array>
#include <Render/include/Interface/tye/render/RenderControlApi.hpp>
#include <Render/include/Data/tye/render/SourceHandle.hpp>

namespace tye::render {

inline constexpr TypeId DispatchControlType =
    MakeTypeId("tye.render.dispatch.control");

// Optional Surface prefix for a preview that can keep its previous image.
// Pass &Target to PresentPrepared. Deferred means no GPU work was admitted.
// A dispatch implementation that only accepts Surface rejects this size.
struct DeferredPresentationSurface final {
    Surface Target{sizeof(DeferredPresentationSurface)};
    std::uint64_t Reserved = 0;
};
static_assert(sizeof(DeferredPresentationSurface) > sizeof(Surface));

// Caller-owned, top-left RGBA8 rows. Borrowed only for a synchronous capture;
// no GPU object or retained pointer crosses the module boundary.
struct ImageReadback final {
    std::uint32_t StructSize = sizeof(ImageReadback);
    std::uint32_t Width = 0;
    std::uint32_t Height = 0;
    std::uint32_t RowBytes = 0;
    std::uint8_t* Pixels = nullptr;
    std::uint64_t Capacity = 0;
};

// Optional CapturePreparedWorld request. Six vertically stacked square RGBE8
// images, +X,-X,+Y,-Y,+Z,-Z. Only the declared forward layers are baked.
struct ProbeReadback final {
    ImageReadback Image{sizeof(ProbeReadback)};
    std::array<float,3> Position{};
    std::uint32_t DrawLayers=0, CasterLayers=0;
};

// Capture through the last matching static MeshGraph writer of HDR color.
// No native steps, compute, history or external buffers are allowed.
struct MaterialProbeReadback {
    ProbeReadback Probe{{sizeof(MaterialProbeReadback)}};
    std::uint32_t MeshLayers=0;
};

enum class SourcePreviewKind : std::uint32_t { Mesh = 1, Material = 2 };
// The exact immutable source, including its module/World generations. Preview
// pixels never use the World's camera, visibility, pose or entity overrides.
struct SourcePreviewRequest final {
    SourceHandle Source{};
    SourcePreviewKind Kind = SourcePreviewKind::Mesh;
    std::uint32_t MaterialIndex = 0;
    // Author-provided source-to-preview basis, unit quaternion (x,y,z,w).
    // Identity is appropriate for Y-up assets; no source-type heuristics.
    std::array<float,4> Orientation{0,0,0,1};
    friend bool operator==(const SourcePreviewRequest&, const SourcePreviewRequest&) = default;
};

struct RenderDispatchApi final {
    static constexpr TypeId TyeControlType = DispatchControlType;
    static constexpr std::uint32_t TyeInterfaceVersion = 5;
    static constexpr std::uint64_t TyeContractHash = MakeTypeId("tye.render.dispatch.v5;WorldRenderId;SourcePreview.ExactRevision.Mesh.MaterialSphere.BasisQuaternion");

    // Surface.NativeSurface is borrowed only for this call. Render retains
    // its own GPU objects and tickets after successful admission. Callers
    // may opt into nonblocking slot admission with DeferredPresentationSurface.
    Status (*PresentPrepared)(void*, RenderDispatchToken,
                              const Surface*, std::uint64_t viewIdentity,
                              Presentation*) noexcept = nullptr;
    Status (*DrainPresentation)(void*, RenderDispatchToken) noexcept = nullptr;
    // Synchronous offscreen render of the registered World's latest prepared
    // snapshot and view. At most 4096x4096; waits for this GPU submission and
    // retires it before returning. Does not change the visible view's cache.
    // Camera-mode views preserve pose/vertical FOV (or orthographic height)
    // and rebuild projection at Width/Height, independent of editor panels.
    // Matrix-mode views retain their explicitly supplied projection.
    // Invalid/missing/quiescing targets leave caller pixels unchanged.
    Status (*CapturePreparedWorld)(void*, WorldHandle, std::uint64_t viewIdentity,
                                   const ImageReadback*) noexcept = nullptr;
    // Synchronous bounded capture (up to 256x256). Render owns admission,
    // GPU pins, completion and retirement; output is copied only on success.
    Status (*CaptureSourcePreview)(void*, const SourcePreviewRequest*,
                                   const ImageReadback*) noexcept = nullptr;
    // Cheap cache validation; stale/superseded/retired sources cannot be shown
    // as current even when the Editor already owns a derived pixel texture.
    Status (*ValidateSourcePreview)(void*, const SourcePreviewRequest*) noexcept = nullptr;
};

} // namespace tye::render

#endif
