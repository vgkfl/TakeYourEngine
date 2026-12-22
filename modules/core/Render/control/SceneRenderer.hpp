#ifndef TYE_RENDER_SCENE_RENDERER_HPP
#define TYE_RENDER_SCENE_RENDERER_HPP

#include "../Metal/control/MetalRenderer.hpp"
#include "UiDrawStorage.hpp"
#include <Render/include/Interface/tye/render/RenderScene.hpp>
#include <Render/include/Interface/tye/render/RenderSourceAuthorApi.hpp>
#include <ModuleManager/include/Interface/tye/module/RuntimeModuleApi.hpp>

#include <array>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace tye::render {

struct ExtractedDraw final {
    RenderInstance Instance{};
    std::vector<float> Palette;
    InstanceTarget Target{};
    std::uint32_t InstanceGroup = 0;
    std::vector<MaterialOverride> Overrides;
};

// The Control owns this state. ECS borrows end before Publish; the backend
// sees only owned snapshots and never knows about entities or components.
class SceneRenderer final {
public:
    explicit SceneRenderer(const abi::ObjectHostContext&);
    SceneRenderer(const abi::ObjectHostContext&, std::shared_ptr<metal::SharedDevice>);
    ~SceneRenderer();
    template <typename Callback>
    Status Diagnostic(Callback&& callback) noexcept {
        std::lock_guard lock(_mutex);
        if (_quiescing || _mode == Mode::Scene) return Status::Busy;
        const auto status = callback(_backend);
        if (status == Status::Ok) _mode = Mode::Diagnostic;
        return status;
    }
    Status Register(const SourceView&, module::ClientRetirementToken*, SourceHandle&) noexcept;
    using SourceCandidateToken=SourceAuthorToken;
    // Lexical author preparation under this original Control's exact gate.
    // Candidate GPU/CPU work is private until adoption; no pointer escapes.
    Status PrepareSource(const SourceView&,module::ClientRetirementToken*,abi::QuiesceTransactionHandle,SourceCandidateToken&)noexcept;
    bool SourceReady(SourceCandidateToken)const noexcept;
    bool AdoptSource(SourceCandidateToken)noexcept;
    bool AbortSource(SourceCandidateToken)noexcept;
    bool FinishSource(SourceCandidateToken)noexcept;
    Status Publish(std::vector<ExtractedDraw>) noexcept;
    Status PublishSnapshot(const PreparedSnapshot&) noexcept;
    Status ReadResourceStats(ResourceStats&) noexcept;
    Status InspectSource(const SourceInspectionRequest&, SourceInspection&) const noexcept;
    Status InspectMaterialAsset(const MaterialAssetInspectionRequest&, MaterialAssetInspection&) const noexcept;
    Status PublishView(const View&) noexcept;
    Status PublishLighting(const LightingView&) noexcept;
    Status PublishGpuGraph(const GpuGraphView&) noexcept;
    Status ReadGpuGraph(GpuGraphInfo&) noexcept;
    Status PublishViewGpuGraph(std::uint64_t, const GpuGraphView&,
                               const tye::CapabilityContext* capabilities = nullptr) noexcept;
    Status ReadViewGpuGraph(std::uint64_t, GpuGraphInfo&) noexcept;
    Status RequestViewGpuPass(std::uint64_t, const GpuPassRequest&) noexcept;
    Status RemoveView(std::uint64_t) noexcept;
    Status PublishShadow(std::uint64_t, const DirectionalShadow&) noexcept;
    Status PublishViewRestrictions(std::uint64_t, const ViewRestrictions&) noexcept;
    Status PickPrepared(std::uint64_t, float, float, InstanceTarget&) noexcept;
    Status PublishOverlay(std::uint64_t viewIdentity, const OverlayView&) noexcept;
    Status PublishUi(std::uint64_t viewIdentity,const UiDrawData&) noexcept;
    Status Present(const Surface&, std::uint64_t viewIdentity,
                   Presentation&, std::uint64_t expectedSnapshot = 0,
                   bool deferIfFull = false) noexcept;
    Status ObserveCompletion(Ticket, Completion&) noexcept;
    Status Capture(std::uint64_t viewIdentity, const ImageReadback&) noexcept;
    Status CaptureSourcePreview(const SourcePreviewRequest&, const ImageReadback&) noexcept;
    Status ValidateSourcePreview(const SourcePreviewRequest&) const noexcept;
    [[nodiscard]] bool MatchesScope(ModuleGenerationOwner owner,
                                    WorldHandle world) const noexcept {
        return owner.IsValid() && world.IsValid() &&
            _scope.ModuleIndex == owner.Module.Index &&
            _scope.ModuleGeneration == owner.Module.Generation &&
            _scope.CodeGeneration == owner.CodeGeneration &&
            _scope.WorldIndex == world.Index &&
            _scope.WorldGeneration == world.Generation;
    }
    [[nodiscard]] std::uint64_t SnapshotVersion() const noexcept;
    Status Drain() noexcept;
    bool PrepareQuiesce(abi::QuiesceTransactionHandle) noexcept;
    bool CommitQuiesce(abi::QuiesceTransactionHandle) noexcept;
    bool AbortQuiesce(abi::QuiesceTransactionHandle) noexcept;

private:
    Status PresentLocked(const Surface&, std::uint64_t, Presentation&,
                         std::uint64_t, bool capture = false,
                         bool deferIfFull = false, const CameraPose* probe = nullptr,
                         std::uint64_t probeGraph = 0) noexcept;
    Status CaptureProbeLocked(std::uint64_t,const ProbeReadback&) noexcept;
    enum class Mode { None, Diagnostic, Scene };
    Mode _mode = Mode::None;
    struct Source;
    struct PreparedSource final {
        SourceCandidateToken Token;
        std::shared_ptr<Source> Value;
        abi::QuiesceTransactionHandle Gate;
        bool New=false,Adopted=false;
    };
    Status PrepareSourceLocked(const SourceView&,module::ClientRetirementToken*,std::shared_ptr<Source>&,bool author=false)noexcept;
    void AdoptSourceLocked(const std::shared_ptr<Source>&)noexcept;
    PreparedSource* FindSourceCandidate(SourceCandidateToken)noexcept;
    const PreparedSource* FindSourceCandidate(SourceCandidateToken)const noexcept;
    bool SourceReadyLocked(const PreparedSource&)const noexcept;
    struct PickGeometry;
    struct PreparedDraw final {
        std::shared_ptr<Source> Asset;
        RenderInstance Instance;
        std::vector<float> Palette;
        InstanceTarget Target{};
        std::uint32_t InstanceGroup = 0;
        std::vector<MaterialOverride> Overrides;
        friend bool operator==(const PreparedDraw&, const PreparedDraw&) = default;
    };
    struct OverlayRecord final {
        OverlayItem Item{};
        std::string Text;
    };
    struct MeshRouteLimit final {
        TypeId Tag = 0;
        std::uint32_t Slots = 0, Layers = 0;
        PipelineId Pipeline{};
    };
    struct ViewRecord final {
        View Camera{};
        float EffectSeconds = -1;
        bool HasGraph = false;
        bool UsesShadow = false;
        bool UsesReflection = false;
        bool UsesFullscreenFrame = false;
        bool TracksSceneContent = false;
        std::uint32_t DeformationLayers = 0;
        std::vector<MeshRouteLimit> MeshRoutes;
        DirectionalShadow Shadow{.Enabled=0};
        std::vector<InstanceRestriction> Restrictions;
        std::uint64_t ShadowVisibility = 1;
        std::uint64_t TimeOnlyChanges = 0;
        std::uint64_t Revision = 0;
        std::uint64_t LastSnapshot = 0;
        bool PassFrameRequested = false;
        std::uint64_t LastRevision = 0;
        std::vector<OverlayRecord> Overlay;
        std::shared_ptr<const UiDrawStorage> Ui;
        UiDrawRevision UiRevision{};
        std::uint64_t OverlayRevision = 0;
        std::uint64_t LastOverlay = 0;
        std::uint64_t LastTarget = 0;
        TargetKind LastTargetKind = TargetKind::OffscreenRgba8;
        std::uint32_t LastWidth = 0;
        std::uint32_t LastHeight = 0;
    };
    Status Reap(bool wait) noexcept;
    static bool RoutesFit(const std::vector<MeshRouteLimit>&,const std::vector<PreparedDraw>&) noexcept;
    void Sweep() noexcept;
    bool SameScope(SourceHandle) const noexcept;
    mutable std::mutex _mutex;
    metal::Renderer _backend;
    SourceHandle _scope{};
    std::vector<std::shared_ptr<Source>> _sources;
    std::array<PreparedSource,32> _preparedSources{};
    std::uint64_t _nextSourceCandidate=1;
    std::vector<PreparedDraw> _snapshot;
    std::array<ViewRecord, MaxViews> _views{};
    std::array<Ticket, 2> _pending{};
    std::uint32_t _pendingCount = 0;
    std::uint64_t _snapshotVersion = 0;
    std::uint64_t _sceneContentRevision = 0;
    std::uint64_t _uiTextureRevision = 0;
    std::uint64_t _surfaceVersion = 0;
    std::uint64_t _presented = 0;
    std::vector<Light> _lights;
    Environment _environment{};
    EnvironmentProbes _probes{};
    ProbeVolumes _volumes{};
    std::uint32_t _nonReceiverLayers=0;
    std::uint64_t _lightingRevision = 0;
    bool _usesShadow = false;
    bool _usesReflection = false;
    bool _usesFullscreenFrame = false;
    std::uint32_t _imageUploads = 0;
    MeshHandle _previewSphere{};
    bool _failed = false;
    bool _quiescing = false;
    abi::QuiesceTransactionHandle _transaction{};
};
} // namespace tye::render
#endif
