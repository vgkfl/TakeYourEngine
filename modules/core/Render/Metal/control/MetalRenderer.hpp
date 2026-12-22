#ifndef TYE_RENDER_METAL_RENDERER_HPP
#define TYE_RENDER_METAL_RENDERER_HPP

#include <memory>
#include <span>

#include <Render/include/Interface/tye/render/RenderControlApi.hpp>
#include <Render/include/Interface/tye/render/RenderDispatchApi.hpp>
#include "../../control/VisibilityBounds.hpp"

namespace tye { class CapabilityContext; }

namespace tye::render::metal {

struct DrawBoundsView final {
    std::span<const VisibilityBounds> Main;
    std::span<const VisibilityBounds> Auxiliary;
};

// Static owns the device and immutable cache. Each Renderer keeps its own
// bounded frame slots, surface revisions and completion tickets.
class SharedDevice final {
public:
    SharedDevice();
    ~SharedDevice();
    SharedDevice(const SharedDevice&) = delete;
    SharedDevice& operator=(const SharedDevice&) = delete;
private:
    friend class Renderer;
    struct Impl;
    std::shared_ptr<Impl> _impl;
};

class Renderer final {
public:
    struct InputRevisions final {
        std::uint64_t Snapshot, View;
        std::uint64_t UiTextures = 0;
        // Set by the managed scene to track explicit visibility restrictions.
        std::uint64_t ShadowVisibility = 0;
        // Built-in mirrors do not consume the effect clock.
        std::uint64_t TimeOnlyChanges = 0;
    };
    Renderer();
    explicit Renderer(std::shared_ptr<SharedDevice>);
    ~Renderer();
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    Status Submit(const Frame&, Ticket&, std::uint64_t viewIdentity = 0,
                  bool independentHistory = false, InputRevisions revisions = {0,0,0,0,0},
                  float effectSeconds = -1, DrawBoundsView bounds = {}) noexcept;
    Status PublishGpuGraph(const GpuGraphView&, std::uint64_t viewIdentity = 0,
                          const tye::CapabilityContext* capabilities = nullptr,
                           std::uint32_t probeLayers = 0) noexcept;
    Status ReadGpuGraph(GpuGraphInfo&, std::uint64_t viewIdentity = 0) noexcept;
    Status PublishProbeGraph(std::uint64_t source,std::uint64_t target,
                             const MaterialProbeReadback&,FullscreenShader) noexcept;
    Status RemoveViewGraph(std::uint64_t viewIdentity) noexcept;
    Status RequestViewGpuPass(std::uint64_t viewIdentity, const GpuPassRequest&) noexcept;
    Status Poll(Ticket, Completion&) noexcept;
    Status Release(Ticket) noexcept;
    // Wait preserves the ticket and its pins; only Release or Drain returns them.
    Status Wait(Ticket) noexcept;
    Status ReadPixels(Ticket, const ImageReadback&) noexcept;
    // Shutdown/admission owner must exclude new submissions while draining.
    Status Drain() noexcept;
    Status ComposeOverlay(const Surface&, const OverlayView&) noexcept;
    Status UploadImage(const ImageView&, ImageHandle&,
        tye::module::ClientRetirementToken* = nullptr) noexcept;
    Status ReleaseImage(ImageHandle, bool deferUntilComplete = false) noexcept;
    Status UploadMesh(const ResidentMeshView&, MeshHandle&,
        tye::module::ClientRetirementToken* = nullptr) noexcept;
    Status ReleaseMesh(MeshHandle, bool deferUntilComplete = false) noexcept;
    // Acquire grants this renderer a reference to an immutable resource key.
    // Release uses the same ledger as diagnostic uploads and GPU retirement.
    Status AcquireImage(const ImageView&, std::uint64_t resourceNamespace,
                        ImageHandle&, bool& uploaded) noexcept;
    Status AcquireMesh(const ResidentMeshView&, std::uint64_t resourceNamespace,
                       MeshHandle&, bool& uploaded) noexcept;
    Status ReadResourceStats(ResourceStats&) noexcept;
    bool CanRetire() noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> _impl;
    Status UploadImageImpl(const ImageView&, ImageHandle&,
        tye::module::ClientRetirementToken*, std::uint64_t, bool, bool&) noexcept;
    Status UploadMeshImpl(const ResidentMeshView&, MeshHandle&,
        tye::module::ClientRetirementToken*, std::uint64_t, bool, bool&) noexcept;
};

} // namespace tye::render::metal

#endif
