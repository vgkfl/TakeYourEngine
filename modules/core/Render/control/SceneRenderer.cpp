#include "SceneRenderer.hpp"
#include <Render/include/Support/tye/render/ForwardGraph.hpp>
#include <Render/include/Support/tye/render/MaterialBinding.hpp>
#include "LightingValidation.hpp"

#include <Render/include/Support/tye/render/CameraMath.hpp>
#include <ModuleSdk/include/Support/tye/common/CheckedIdentity.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace tye::render {
namespace {
std::atomic<std::uint64_t> NextSource{1};
std::uint64_t AllocateSource() noexcept {
    auto value = NextSource.load(std::memory_order_relaxed);
    while (value && !NextSource.compare_exchange_weak(value,
            value == UINT64_MAX ? 0 : value + 1, std::memory_order_relaxed)) {}
    return value;
}
bool Finite(const float* values, std::size_t count) noexcept {
    return std::all_of(values, values + count, [](float v) { return std::isfinite(v); });
}
void Multiply(const float* a, const float* b, float* result) noexcept {
    for (std::uint32_t column = 0; column < 4; ++column)
        for (std::uint32_t row = 0; row < 4; ++row) {
            float value = 0;
            for (std::uint32_t inner = 0; inner < 4; ++inner)
                value += a[inner * 4 + row] * b[column * 4 + inner];
            result[column * 4 + row] = value;
        }
}
bool ValidPreviewBasis(const SourcePreviewRequest& request) noexcept {
    double length=0;
    for(float v:request.Orientation){if(!std::isfinite(v))return false;length+=double(v)*v;}
    return std::abs(length-1.0)<1e-4;
}
}

struct SceneRenderer::PickGeometry final {
    struct Bounds final {
        std::array<double, 3> Low{}, High{};
        bool Valid = false;
        void Add(const std::array<float, 4>& point) noexcept {
            if (!Valid) { Low = High = {point[0],point[1],point[2]}; Valid = true; return; }
            for (int axis = 0; axis < 3; ++axis) {
                Low[axis] = std::min(Low[axis], double(point[axis]));
                High[axis] = std::max(High[axis], double(point[axis]));
            }
        }
    } Rest;
    std::vector<std::array<float, 4>> Positions;
    std::vector<std::uint32_t> Indices;
    std::vector<SkinInfluence> Influences;
    std::vector<Bounds> Joints;
};

struct SceneRenderer::Source final {
    SourceHandle Handle{};
    std::uint64_t Identity = 0, Version = 0, ResourceNamespace = 0;
    metal::Renderer* Backend = nullptr;
    MeshHandle Mesh{};
    std::uint32_t Vertices = 0, JointCount = 0;
    std::uint64_t MeshIdentity = 0, MeshVersion = 0;
    std::vector<DrawRange> Ranges;
    std::vector<std::array<ImageInspection, TextureSlotCount>> Images;
    std::vector<MaterialBinding> Materials;
    std::vector<MaterialAssetDescription> MaterialAssets;
    MaterialInspection InspectMaterial(std::uint32_t index) const noexcept {
        MaterialInspection result{}; result.Index = index; result.Binding = Materials[index];
        std::copy(Images[index].begin(), Images[index].end(), result.Images);
        if (!MaterialAssets.empty()) result.Asset = MaterialAssets[index];
        return result;
    }
    // CPU geometry is shared by immutable mesh revision, like the GPU cache.
    std::shared_ptr<PickGeometry> Picking;
    module::ClientRetirementToken* Owner = nullptr;
    bool Superseded = false;
    ~Source() {
        // The backend's frame pins retain GPU objects independently of this
        // CPU source reference; return ownership even while a frame is in flight.
        if (Backend) {
            for (const auto& material : Materials)
                for(std::uint32_t slot=0;slot<TextureSlotCount;++slot)
                    if(const auto image=MaterialImage(material,slot);image.Value)
                        Backend->ReleaseImage(image,true);
            if (Mesh.Value) Backend->ReleaseMesh(Mesh, true);
        }
        module::ReleaseClientRetirementToken(Owner);
    }
};

SceneRenderer::SceneRenderer(const abi::ObjectHostContext& context)
    : SceneRenderer(context, std::make_shared<metal::SharedDevice>()) {}
SceneRenderer::SceneRenderer(const abi::ObjectHostContext& context,
                             std::shared_ptr<metal::SharedDevice> device)
    : _backend(std::move(device)) {
    _scope.CodeGeneration = context.CodeGeneration;
    _scope.ModuleIndex = context.Owner.Index;
    _scope.ModuleGeneration = context.Owner.Generation;
    _scope.WorldIndex = context.World.Index;
    _scope.WorldGeneration = context.World.Generation;
    _sources.reserve(MaxResidentMeshes);
    _views[0].Camera.Identity = DefaultViewIdentity;
    _views[0].Revision = 1;
}

SceneRenderer::~SceneRenderer() {
    _backend.Drain();
    if (_previewSphere.Value) _backend.ReleaseMesh(_previewSphere);
}

bool SceneRenderer::SameScope(SourceHandle value) const noexcept {
    return value.Value && value.CodeGeneration == _scope.CodeGeneration &&
        value.ModuleIndex == _scope.ModuleIndex &&
        value.ModuleGeneration == _scope.ModuleGeneration &&
        value.WorldIndex == _scope.WorldIndex &&
        value.WorldGeneration == _scope.WorldGeneration;
}

void SceneRenderer::Sweep() noexcept {
    std::erase_if(_sources, [](const auto& source) {
        return source.use_count() == 1 && (source->Superseded ||
            module::IsClientRetirementTokenRetired(source->Owner));
    });
}

Status SceneRenderer::Register(const SourceView& view,
    module::ClientRetirementToken* owner, SourceHandle& handle) noexcept {
    handle = {};
    std::shared_ptr<Source> source;
    std::lock_guard lock(_mutex);
    const auto status=PrepareSourceLocked(view,owner,source);if(status!=Status::Ok)return status;
    AdoptSourceLocked(source);handle=source->Handle;return Status::Ok;
}

Status SceneRenderer::PrepareSourceLocked(const SourceView& view,
    module::ClientRetirementToken* owner,std::shared_ptr<Source>& output,bool author)noexcept {
    if (view.StructSize != sizeof(view) || !view.ResourceNamespace || !view.Identity || !view.Version ||
        !owner || module::IsClientRetirementTokenRetired(owner) ||
        (view.MaterialCount && !view.Materials) || view.MaterialCount > MaxMaterials ||
        (view.MaterialAssetCount && (!view.MaterialAssets || view.MaterialAssetCount != view.MaterialCount)) ||
        (view.ImageCount && (!view.Images || view.ImageCount != view.MaterialCount*TextureSlotCount)))
        return Status::Invalid;
    if (view.Mesh.StructSize != sizeof(ResidentMeshView) || !view.Mesh.Identity ||
        !view.Mesh.Version || !view.Mesh.Vertices || !view.Mesh.VertexCount ||
        !view.Mesh.Indices || !view.Mesh.IndexCount || view.Mesh.IndexCount % 3 ||
        view.Mesh.DrawRangeCount > MaxDrawRanges || view.Mesh.JointCount > MaxBonesPerInstance ||
        ((view.Mesh.Influences != nullptr) != (view.Mesh.JointCount != 0)) ||
        std::uint64_t{view.Mesh.VertexCount} * sizeof(Vertex) +
            std::uint64_t{view.Mesh.IndexCount} * sizeof(std::uint32_t) > MaxGeometryBytes)
        return Status::Invalid;
    for (std::uint32_t i = 0; i < view.MaterialCount; ++i) {
        if(!ValidBinding(view.Materials[i]))return Status::Invalid;
        for(std::uint32_t slot=0;slot<TextureSlotCount;++slot)
            if(MaterialImage(view.Materials[i],slot).Value)return Status::Invalid;
    }
    for (std::uint32_t i = 0; i < view.MaterialAssetCount; ++i) {
        const auto& asset = view.MaterialAssets[i];
        if (!ValidReference(asset.Asset) || !ValidReference(asset.Shader) ||
            !std::memchr(asset.Name, 0, sizeof(asset.Name))) return Status::Invalid;
        for (const auto& texture : asset.Textures)
            if (!ValidReference(texture)) return Status::Invalid;
    }
    if ((view.Mesh.DrawRangeCount && !view.Mesh.DrawRanges) ||
        (!view.Mesh.DrawRangeCount && view.MaterialCount)) return Status::Invalid;
    for (std::uint32_t i = 0; i < view.Mesh.DrawRangeCount; ++i)
        if (view.Mesh.DrawRanges[i].MaterialIndex >= view.MaterialCount) return Status::Invalid;
    if ((_quiescing && !author) || _mode == Mode::Diagnostic) return Status::Busy;
    if (_failed) return Status::DeviceFailed;
    if (Reap(false) != Status::Ok) return Status::DeviceFailed;
    std::shared_ptr<Source> existing;
    for (const auto& source : _sources) {
        if (!source->Superseded && source->Owner == owner && source->Identity == view.Identity &&
            source->Version == view.Version && source->ResourceNamespace == view.ResourceNamespace) {
            existing = source;
            break;
        }
    }
    const auto pending=std::count_if(_preparedSources.begin(),_preparedSources.end(),[](const auto& value){return value.Value && value.New && !value.Adopted;});
    if (!existing && _sources.size()+pending >= MaxResidentMeshes) return Status::Busy;
    if (!existing && view.MaterialAssetCount) {
        auto bytes = std::uint64_t{view.MaterialAssetCount} * sizeof(MaterialAssetDescription);
        for (const auto& source : _sources)
            bytes += source->MaterialAssets.size() * sizeof(MaterialAssetDescription);
        for(const auto& value:_preparedSources)if(value.Value && value.New && !value.Adopted)bytes+=value.Value->MaterialAssets.size()*sizeof(MaterialAssetDescription);
        if (bytes > MaxMaterialAssetMetadataBytes) return Status::Busy;
    }
    try {
        auto source = std::make_shared<Source>();
        source->Backend = &_backend;
        if (view.MaterialCount)
            source->Materials.assign(view.Materials, view.Materials + view.MaterialCount);
        if (view.MaterialAssetCount)
            source->MaterialAssets.assign(view.MaterialAssets, view.MaterialAssets + view.MaterialAssetCount);
        source->Images.resize(view.MaterialCount);
        if (view.Mesh.DrawRangeCount)
            source->Ranges.assign(view.Mesh.DrawRanges, view.Mesh.DrawRanges + view.Mesh.DrawRangeCount);
        for (std::uint32_t i = 0; i < view.ImageCount; ++i) {
            const auto& image = view.Images[i];
            if (!image.Identity && !image.Version && !image.Pixels) continue;
            if(image.Format!=SlotFormat(i%TextureSlotCount))return Status::Invalid;
            bool uploaded = false;
            const auto status = _backend.AcquireImage(image, view.ResourceNamespace,
                MaterialImage(source->Materials[i/TextureSlotCount],i%TextureSlotCount), uploaded);
            if (status != Status::Ok) return status;
            source->Images[i/TextureSlotCount][i%TextureSlotCount] = {
                image.Identity, image.Version, image.Width, image.Height, image.Format, 1};
            if (uploaded) ++_imageUploads;
        }
        bool uploadedMesh = false;
        const auto status = _backend.AcquireMesh(view.Mesh, view.ResourceNamespace,
                                                source->Mesh, uploadedMesh);
        if (status != Status::Ok) return status;
        if (existing) {
            // Idempotence must validate immutable content as well as identity.
            if (existing->Mesh.Value != source->Mesh.Value ||
                existing->Materials.size() != source->Materials.size() ||
                existing->MaterialAssets.size() != source->MaterialAssets.size()) return Status::Invalid;
            for (std::size_t i = 0; i < source->MaterialAssets.size(); ++i) {
                const auto& a = existing->MaterialAssets[i]; const auto& b = source->MaterialAssets[i];
                if (std::strcmp(a.Asset.Source,b.Asset.Source) || std::strcmp(a.Name,b.Name) ||
                    std::strcmp(a.Shader.Source,b.Shader.Source)) return Status::Invalid;
                for (unsigned slot=0; slot<TextureSlotCount; ++slot)
                    if (std::strcmp(a.Textures[slot].Source,b.Textures[slot].Source)) return Status::Invalid;
            }
            for (std::size_t i = 0; i < source->Materials.size(); ++i) {
                const auto& a = existing->Materials[i];
                const auto& b = source->Materials[i];
                if (!SameBinding(a,b)) return Status::Invalid;
            }
            output=std::move(existing);
            return Status::Ok;
        }
        const auto previousMesh = std::find_if(_sources.begin(), _sources.end(),
            [&](const auto& item) { return item->Mesh.Value == source->Mesh.Value; });
        if (previousMesh != _sources.end()) source->Picking = (*previousMesh)->Picking;
        else {
            source->Picking = std::make_shared<PickGeometry>();
            auto& geometry = *source->Picking;
            geometry.Positions.reserve(view.Mesh.VertexCount);
            geometry.Joints.resize(view.Mesh.JointCount);
            for (std::uint32_t i = 0; i < view.Mesh.VertexCount; ++i) {
                const auto& v = view.Mesh.Vertices[i];
                const std::array<float, 4> point{v.PositionX,v.PositionY,v.PositionZ,1};
                geometry.Positions.push_back(point);
                bool weighted = false;
                if (view.Mesh.Influences) for (int joint = 0; joint < 4; ++joint) {
                    const auto& skin = view.Mesh.Influences[i];
                    if (skin.Weight[joint] > 0 && skin.Joint[joint] < geometry.Joints.size()) {
                        geometry.Joints[skin.Joint[joint]].Add(point);
                        weighted = true;
                    }
                }
                if (!weighted) geometry.Rest.Add(point);
            }
            geometry.Indices.assign(view.Mesh.Indices, view.Mesh.Indices + view.Mesh.IndexCount);
            if (view.Mesh.Influences) geometry.Influences.assign(view.Mesh.Influences,
                view.Mesh.Influences + view.Mesh.VertexCount);
        }
        const auto id = AllocateSource();
        if (!id) { Sweep(); return Status::Busy; }
        source->Handle = _scope;
        source->Handle.Value = id;
        source->Identity = view.Identity;
        source->Version = view.Version;
        source->ResourceNamespace = view.ResourceNamespace;
        source->Vertices = view.Mesh.VertexCount;
        source->JointCount = view.Mesh.JointCount;
        source->MeshIdentity = view.Mesh.Identity;
        source->MeshVersion = view.Mesh.Version;
        source->Owner = owner;
        module::RetainClientRetirementToken(owner);
        output=std::move(source);
        return Status::Ok;
    } catch (...) {
        Sweep();
        return Status::DeviceFailed;
    }
}

void SceneRenderer::AdoptSourceLocked(const std::shared_ptr<Source>& source)noexcept{
    if(std::find(_sources.begin(),_sources.end(),source)!=_sources.end())return;
    // The original registry reserves MaxResidentMeshes at construction, and
    // preparation accounts every unpublished claim before admitting another.
    _sources.push_back(source);
    for(const auto& previous:_sources)if(previous!=source && previous->Owner==source->Owner && previous->Identity==source->Identity && previous->ResourceNamespace==source->ResourceNamespace)previous->Superseded=true;
    _mode=Mode::Scene;
}
SceneRenderer::PreparedSource* SceneRenderer::FindSourceCandidate(SourceCandidateToken token)noexcept{
    const auto found=std::find_if(_preparedSources.begin(),_preparedSources.end(),[&](const auto& value){return value.Value && value.Token==token;});
    return found==_preparedSources.end()?nullptr:&*found;
}
const SceneRenderer::PreparedSource* SceneRenderer::FindSourceCandidate(SourceCandidateToken token)const noexcept{
    const auto found=std::find_if(_preparedSources.begin(),_preparedSources.end(),[&](const auto& value){return value.Value && value.Token==token;});
    return found==_preparedSources.end()?nullptr:&*found;
}
bool SceneRenderer::SourceReadyLocked(const PreparedSource& value)const noexcept{
    return _quiescing && value.Gate==_transaction && !_failed && SameScope(value.Token.Source) &&
        !value.Value->Superseded && !module::IsClientRetirementTokenRetired(value.Value->Owner);
}
Status SceneRenderer::PrepareSource(const SourceView& view,module::ClientRetirementToken* owner,abi::QuiesceTransactionHandle gate,SourceCandidateToken& output)noexcept{
    std::lock_guard lock(_mutex);
    if(!_quiescing || !gate.IsValid() || gate!=_transaction)return Status::Busy;
    auto slot=std::find_if(_preparedSources.begin(),_preparedSources.end(),[](const auto& value){return !value.Value;});
    if(slot==_preparedSources.end() || !_nextSourceCandidate)return Status::Busy;
    for(const auto& value:_preparedSources)if(value.Value && value.Value->Owner==owner && value.Value->ResourceNamespace==view.ResourceNamespace && value.Value->Identity==view.Identity)return Status::Busy;
    std::shared_ptr<Source> source;const auto status=PrepareSourceLocked(view,owner,source,true);if(status!=Status::Ok)return status;
    const auto serial=TakeIdentity(_nextSourceCandidate);if(!serial)return Status::Busy;
    slot->New=std::find(_sources.begin(),_sources.end(),source)==_sources.end();slot->Gate=gate;slot->Token={serial,source->Handle};slot->Value=std::move(source);slot->Adopted=false;
    output=slot->Token;return Status::Ok;
}
bool SceneRenderer::SourceReady(SourceCandidateToken token)const noexcept{
    std::lock_guard lock(_mutex);const auto* value=FindSourceCandidate(token);return value && SourceReadyLocked(*value);
}
bool SceneRenderer::AdoptSource(SourceCandidateToken token)noexcept{
    std::lock_guard lock(_mutex);auto* value=FindSourceCandidate(token);if(!value || !SourceReadyLocked(*value))return false;
    if(!value->Adopted){AdoptSourceLocked(value->Value);value->Adopted=true;}return true;
}
bool SceneRenderer::AbortSource(SourceCandidateToken token)noexcept{
    std::shared_ptr<Source> released;
    {std::lock_guard lock(_mutex);auto* value=FindSourceCandidate(token);if(!value || value->Adopted || !_quiescing || value->Gate!=_transaction)return false;released=std::move(value->Value);*value={};}
    return true;
}
bool SceneRenderer::FinishSource(SourceCandidateToken token)noexcept{
    std::shared_ptr<Source> released;
    {std::lock_guard lock(_mutex);auto* value=FindSourceCandidate(token);if(!value || !value->Adopted || !_quiescing || value->Gate!=_transaction)return false;released=std::move(value->Value);*value={};}
    return true;
}

Status SceneRenderer::Publish(std::vector<ExtractedDraw> extracted) noexcept {
    std::lock_guard lock(_mutex);
    if (_quiescing || _mode == Mode::Diagnostic) return Status::Busy;
    if (_failed) return Status::DeviceFailed;
    if (Reap(false) != Status::Ok) return Status::DeviceFailed;
    if (extracted.size() > MaxDrawItems || _snapshotVersion == UINT64_MAX)
        return Status::Invalid;
    try {
        std::vector<PreparedDraw> candidate;
        candidate.reserve(extracted.size());
        std::uint64_t bytes = extracted.size() * sizeof(DrawItem);
        for (auto& draw : extracted) {
            if (!SameScope(draw.Instance.Source) ||
                !Finite(draw.Instance.WorldFromLocal, 16) ||
                draw.Palette.size() > MaxBonesPerInstance * 16u ||
                draw.Palette.size() % 16 ||
                (!draw.Palette.empty() && !Finite(draw.Palette.data(), draw.Palette.size())))
                return Status::Invalid;
            const auto found = std::find_if(_sources.begin(), _sources.end(), [&](const auto& item) {
                return item->Handle.Value == draw.Instance.Source.Value;
            });
            if (found == _sources.end() || (*found)->Superseded ||
                module::IsClientRetirementTokenRetired((*found)->Owner))
                return Status::NotFound;
            if ((draw.Instance.Skinned != 0) != ((*found)->JointCount != 0) ||
                draw.Palette.size() != std::size_t{(*found)->JointCount} * 16)
                return Status::Invalid;
            for(std::size_t i=0;i<draw.Overrides.size();++i) {
                const auto& o=draw.Overrides[i];
                auto parameters=MaterialParameters{};
                if(o.MaterialIndex>=(*found)->Materials.size() || !ApplyOverride(parameters,o))return Status::Invalid;
                for(std::size_t j=0;j<i;++j)if(draw.Overrides[j].MaterialIndex==o.MaterialIndex)return Status::Invalid;
            }
            bytes += draw.Palette.size() * sizeof(float) + draw.Overrides.size()*sizeof(MaterialOverride);
            if (bytes > MaxFrameInstanceBytes) return Status::Busy;
            candidate.push_back({*found, draw.Instance, std::move(draw.Palette), draw.Target, draw.InstanceGroup,std::move(draw.Overrides)});
        }
        for (const auto& view : _views)
            if (!RoutesFit(view.MeshRoutes,candidate)) return Status::Invalid;
        std::stable_sort(candidate.begin(), candidate.end(), [](const auto& a, const auto& b) {
            return a.Instance.Order < b.Instance.Order;
        });
        const bool trackContent = std::any_of(_views.begin(),_views.end(),[](const auto& view) {
            return view.TracksSceneContent;
        });
        if (!_sceneContentRevision || !trackContent || candidate != _snapshot)
            _sceneContentRevision = _snapshotVersion+1;
        _snapshot.swap(candidate);
        _mode = Mode::Scene;
        ++_snapshotVersion;
        if (const auto* path = std::getenv("TYE_TEST_STAGE2_RENDER_SNAPSHOT_TRACE")) {
            if (auto* trace = std::fopen(path, "a")) {
                float clip[16]{};
                const auto* matrix = _snapshot.empty() ? nullptr : clip;
                if (matrix) Multiply(_views[0].Camera.ClipFromWorld,
                    _snapshot.front().Instance.WorldFromLocal, clip);
                std::fprintf(trace, "%llu %zu %.9g %.9g\n",
                    static_cast<unsigned long long>(_snapshotVersion), _snapshot.size(),
                    matrix ? matrix[0] : 0.0f, matrix ? matrix[8] : 0.0f);
                std::fclose(trace);
            }
        }
        candidate.clear();
        Sweep();
        return Status::Ok;
    } catch (...) { return Status::DeviceFailed; }
}

bool SceneRenderer::RoutesFit(const std::vector<MeshRouteLimit>& limits,
                              const std::vector<PreparedDraw>& snapshot) noexcept {
    for (const auto& limit : limits) {
        for (const auto& draw : snapshot) {
            if (limit.Layers && !(draw.Instance.DrawLayers & limit.Layers)) continue;
            for (const auto& range : draw.Asset->Ranges) {
                const auto& m = draw.Asset->Materials[range.MaterialIndex];
                const PassOverrides* instance=nullptr;
                for (const auto& o:draw.Overrides)
                    if (o.MaterialIndex==range.MaterialIndex) instance=&o.PassValues;
                if (ResolveMaterialRoute(limit.Tag,limit.Pipeline,limit.Slots,m.PassTags,
                                         &m.PassValues,instance,-1)==-2) return false;
            }
        }
    }
    return true;
}

Status SceneRenderer::PublishSnapshot(const PreparedSnapshot& input) noexcept {
    if (input.StructSize != sizeof(input) || input.Count > MaxDrawItems ||
        (input.Count && !input.Instances)) return Status::Invalid;
    try {
        std::vector<ExtractedDraw> candidate;
        candidate.reserve(input.Count);
        std::uint64_t bytes = std::uint64_t{input.Count} * sizeof(DrawItem);
        for (std::uint32_t i = 0; i < input.Count; ++i) {
            const auto& value = input.Instances[i];
            if (value.BoneCount > MaxBonesPerInstance ||
                value.OverrideCount>MaxMaterials || bool(value.OverrideCount)!=bool(value.Overrides) ||
                ((value.BoneCount != 0) != (value.BonePalette != nullptr)) ||
                value.Instance.Enabled > 1 || value.Instance.Skinned > 1 ||
                ((value.Target.Low == 0) != (value.Target.High == 0)) ||
                (value.Target.Low && value.Target.High !=
                    ((std::uint64_t{_scope.WorldIndex} << 32) | _scope.WorldGeneration)))
                return Status::Invalid;
            bytes += std::uint64_t{value.BoneCount} * 16 * sizeof(float) + std::uint64_t{value.OverrideCount}*sizeof(MaterialOverride);
            if (bytes > MaxFrameInstanceBytes) return Status::Busy;
            if (!value.Instance.Enabled) continue;
            ExtractedDraw draw{value.Instance, {}, value.Target, value.InstanceGroup,{}};
            if(value.OverrideCount)draw.Overrides.assign(value.Overrides,value.Overrides+value.OverrideCount);
            if (value.BoneCount)
                draw.Palette.assign(value.BonePalette, value.BonePalette + value.BoneCount * 16);
            candidate.push_back(std::move(draw));
        }
        return Publish(std::move(candidate));
    } catch (...) { return Status::DeviceFailed; }
}

Status SceneRenderer::ReadResourceStats(ResourceStats& output) noexcept {
    std::lock_guard lock(_mutex);
    if (_quiescing) return Status::Busy;
    return _backend.ReadResourceStats(output);
}

Status SceneRenderer::InspectSource(const SourceInspectionRequest& input,
                                   SourceInspection& output) const noexcept {
    if (input.StructSize != sizeof(input) || output.StructSize != sizeof(output) ||
        !SameScope(input.Source) || ((input.Target.Low == 0) != (input.Target.High == 0)) ||
        (input.Target.High && input.Target.High !=
            ((std::uint64_t{_scope.WorldIndex} << 32) | _scope.WorldGeneration)))
        return Status::Invalid;
    std::lock_guard lock(_mutex);
    if (_quiescing) return Status::Busy;
    if (_failed) return Status::DeviceFailed;
    const auto found = std::find_if(_sources.begin(), _sources.end(), [&](const auto& source) {
        return source->Handle == input.Source;
    });
    if (found == _sources.end() || (*found)->Superseded ||
        module::IsClientRetirementTokenRetired((*found)->Owner)) return Status::NotFound;
    const auto& source = **found;
    const auto ranges = source.Ranges.empty() ? 1u : static_cast<std::uint32_t>(source.Ranges.size());
    if (input.RangeOffset > ranges || input.MaterialOffset > source.Materials.size())
        return Status::Invalid;
    SourceInspection value{};
    value.Source = source.Handle;
    value.ResourceNamespace = source.ResourceNamespace;
    value.Identity = source.Identity; value.Version = source.Version;
    value.MeshIdentity = source.MeshIdentity; value.MeshVersion = source.MeshVersion;
    value.VertexCount = source.Vertices;
    value.IndexCount = static_cast<std::uint32_t>(source.Picking->Indices.size());
    value.JointCount = source.JointCount;
    value.RangeTotal = ranges; value.RangeOffset = input.RangeOffset;
    value.RangeCount = std::min(InspectionRangePage, ranges - input.RangeOffset);
    for (std::uint32_t i = 0; i < value.RangeCount; ++i)
        value.Ranges[i] = source.Ranges.empty() ? DrawRange{0, value.IndexCount, 0} : source.Ranges[input.RangeOffset + i];
    value.MaterialTotal = static_cast<std::uint32_t>(source.Materials.size());
    value.MaterialOffset = input.MaterialOffset;
    value.MaterialCount = std::min(InspectionMaterialPage, value.MaterialTotal - input.MaterialOffset);
    for (std::uint32_t i = 0; i < value.MaterialCount; ++i) {
        value.Materials[i] = source.InspectMaterial(input.MaterialOffset + i);
    }
    value.Target = input.Target; value.AcceptedSnapshot = _snapshotVersion;
    if (input.Target.Low) for (const auto& draw : _snapshot)
        if (draw.Target == input.Target && draw.Instance.Source == input.Source) {
            value.TargetPresent = 1;
            value.BoneCount = static_cast<std::uint32_t>(draw.Palette.size() / 16);
            value.OverrideCount = static_cast<std::uint32_t>(draw.Overrides.size());
            break;
        }
    output = value;
    return Status::Ok;
}

Status SceneRenderer::InspectMaterialAsset(const MaterialAssetInspectionRequest& input,
                                          MaterialAssetInspection& output) const noexcept {
    if (input.StructSize != sizeof(input) || output.StructSize != sizeof(output) ||
        !ValidReference(input.Asset,true)) return Status::Invalid;
    std::lock_guard lock(_mutex);
    if (_quiescing) return Status::Busy;
    if (_failed) return Status::DeviceFailed;
    MaterialAssetInspection result{}; bool found = false;
    for (const auto& source : _sources) {
        if (source->Superseded || module::IsClientRetirementTokenRetired(source->Owner) ||
            (input.ResourceNamespace && source->ResourceNamespace != input.ResourceNamespace)) continue;
        for (std::uint32_t i=0; i<source->MaterialAssets.size(); ++i) {
            const auto& asset=source->MaterialAssets[i];
            if (std::strcmp(asset.Asset.Source,input.Asset.Source)) continue;
            const auto material=source->InspectMaterial(i);
            if (found) {
                // No first-match or newest-source guess for inconsistent owners.
                const auto& previous=result.Material;
                if (result.ResourceNamespace!=source->ResourceNamespace ||
                    !SameBinding(previous.Binding,material.Binding) ||
                    std::strcmp(previous.Asset.Name,asset.Name) ||
                    std::strcmp(previous.Asset.Shader.Source,asset.Shader.Source)) return Status::Invalid;
                for (unsigned slot=0; slot<TextureSlotCount; ++slot) {
                    const auto& a=previous.Images[slot]; const auto& b=material.Images[slot];
                    if (a.Identity!=b.Identity || a.Version!=b.Version || a.Width!=b.Width ||
                        a.Height!=b.Height || a.Format!=b.Format || a.Bound!=b.Bound ||
                        std::strcmp(previous.Asset.Textures[slot].Source,asset.Textures[slot].Source))
                        return Status::Invalid;
                }
            } else {
                result.ResourceNamespace=source->ResourceNamespace; result.Material=material;
                result.Source=source->Handle; result.SourceVersion=source->Version; found=true;
            }
        }
    }
    if (!found) return Status::NotFound;
    output=result; return Status::Ok;
}

Status SceneRenderer::PublishLighting(const LightingView& input) noexcept {
    if (!ValidLighting(input)) return Status::Invalid;
    std::lock_guard lock(_mutex);
    if (_quiescing || _mode == Mode::Diagnostic) return Status::Busy;
    if (_failed) return Status::DeviceFailed;
    if (_lightingRevision == UINT64_MAX) return Status::Busy;
    try {
        std::vector<Light> candidate;
        if (input.Count) candidate.assign(input.Lights, input.Lights + input.Count);
        // Idempotence keeps stationary worlds from presenting on every epoch.
        const auto same = [](const auto& a, const auto& b) {
            return std::equal(std::begin(a), std::end(a), std::begin(b));
        };
        const auto* maps=ReadProbes(input);
        const auto probes=maps?*maps:EnvironmentProbes{};
        const auto excluded=maps?reinterpret_cast<const ProbedLighting&>(input).NonReceiverLayers:0;
        const auto* regions=ReadVolumes(input);
        const auto volumes=regions?*regions:ProbeVolumes{};
        bool unchanged = volumes==_volumes && _nonReceiverLayers==excluded && probes==_probes && _environment.SkyEnabled == input.Sky.SkyEnabled &&
            same(_environment.SkyTop, input.Sky.SkyTop) &&
            same(_environment.SkyHorizon, input.Sky.SkyHorizon) &&
            same(_environment.SkyGround, input.Sky.SkyGround) &&
            _environment.Exposure == input.Sky.Exposure &&
            _environment.AmbientIntensity == input.Sky.AmbientIntensity &&
            candidate.size() == _lights.size();
        for (std::size_t i = 0; unchanged && i < candidate.size(); ++i) {
            const auto& a = candidate[i]; const auto& b = _lights[i];
            unchanged = a.Kind == b.Kind && a.Enabled == b.Enabled &&
                same(a.Color,b.Color) && a.Intensity == b.Intensity &&
                same(a.Position,b.Position) && same(a.Direction,b.Direction) &&
                a.Range == b.Range && a.InnerCos == b.InnerCos && a.OuterCos == b.OuterCos;
        }
        if (unchanged && _lightingRevision) return Status::Ok;
        for (const auto& view : _views)
            if (view.Camera.Identity && view.Revision == UINT64_MAX) return Status::Busy;
        _lights.swap(candidate); _environment = input.Sky; _probes=probes; _volumes=volumes; _nonReceiverLayers=excluded; ++_lightingRevision;
        for (auto& view : _views) if (view.Camera.Identity) {
            // A copied shadow projection refers to the previous light list.
            // Keep every accepted lighting state drawable, including removal,
            // disabling or changing the referenced directional light's kind.
            if (view.Shadow.Enabled && (view.Shadow.LightIndex>=_lights.size() ||
                !_lights[view.Shadow.LightIndex].Enabled ||
                _lights[view.Shadow.LightIndex].Kind!=LightKind::Directional))
                view.Shadow.Enabled=0;
            ++view.Revision;
        }
        _mode = Mode::Scene;
        return Status::Ok;
    } catch (...) { return Status::DeviceFailed; }
}

Status SceneRenderer::PublishGpuGraph(const GpuGraphView& input) noexcept {
    std::lock_guard lock(_mutex);
    if(_quiescing)return Status::Busy;
    if(_failed)return Status::DeviceFailed;
    for(const auto& view:_views)if(view.Camera.Identity && view.Revision==UINT64_MAX)return Status::Busy;
    GpuGraphInfo before{};_backend.ReadGpuGraph(before);
    const auto status=_backend.PublishGpuGraph(input);
    if(status!=Status::Ok)return status;
    GpuGraphInfo after{};_backend.ReadGpuGraph(after);
    _usesShadow=false;
    _usesReflection = false;
    _usesFullscreenFrame = false;
    for(unsigned i=0;i<input.PassCount;++i) {
        _usesShadow|=input.Passes[i].Operation==GpuOperation::DirectionalShadow;
        _usesReflection |= input.Passes[i].Operation == GpuOperation::PlanarReflection;
        _usesFullscreenFrame |= input.Passes[i].Operation == GpuOperation::FullscreenGraph ||
            input.Passes[i].Operation == GpuOperation::MeshGraph;
    }
    if(before.CompileCount!=after.CompileCount)
        for(auto& view:_views)if(view.Camera.Identity && !view.HasGraph)++view.Revision;
    return Status::Ok;
}
Status SceneRenderer::ReadGpuGraph(GpuGraphInfo& output) noexcept {
    std::lock_guard lock(_mutex);
    if(_quiescing)return Status::Busy;
    return _backend.ReadGpuGraph(output);
}
Status SceneRenderer::PublishViewGpuGraph(std::uint64_t identity, const GpuGraphView& input,
                                          const tye::CapabilityContext* capabilities) noexcept {
    if (!identity || !ValidGraphSize(input.StructSize) || !input.Passes || !input.PassCount ||
        input.PassCount > MaxGpuPasses) return Status::Invalid;
    std::lock_guard lock(_mutex);
    if (_quiescing || _mode == Mode::Diagnostic) return Status::Busy;
    if (_failed) return Status::DeviceFailed;
    auto view = std::find_if(_views.begin(), _views.end(), [&](const auto& value) {
        return value.Camera.Identity == identity;
    });
    if (view == _views.end()) return Status::NotFound;
    if (view->Revision == UINT64_MAX) return Status::Busy;
    std::vector<MeshRouteLimit> limits;
    try {
        for (std::uint32_t i = 0; i < input.PassCount; ++i) {
            const auto& pass = input.Passes[i];
            if (pass.MeshTag) limits.push_back({pass.MeshTag,pass.MeshMaterialCount,pass.DrawLayers,pass.PipelineAsset});
        }
    } catch (...) { return Status::DeviceFailed; }
    if (!RoutesFit(limits,_snapshot)) return Status::Invalid;
    GpuGraphInfo before{};
    _backend.ReadGpuGraph(before, identity);
    const auto status = _backend.PublishGpuGraph(input,identity,capabilities);
    if (status != Status::Ok) return status;
    GpuGraphInfo after{};
    _backend.ReadGpuGraph(after, identity);
    view->DeformationLayers = 0;
    const auto deforms = [&](std::uint32_t shader) {
        if (!shader || !input.ShaderCount) return false;
        return std::any_of(input.Shaders,input.Shaders+input.ShaderCount,[&](const auto& program) {
            return program.Id == shader && program.Format == GpuProgramFormat::MetalMeshDeformationV1;
        });
    };
    for (std::uint32_t i = 0; i < input.PassCount; ++i) {
        const auto& pass = input.Passes[i];
        if (pass.Operation != GpuOperation::MeshGraph) continue;
        const bool movesVertices = deforms(pass.Shader) ||
            std::any_of(pass.MeshMaterials,pass.MeshMaterials+pass.MeshMaterialCount,
                [&](const auto& material) { return deforms(material.Shader); });
        if (movesVertices) view->DeformationLayers |= pass.DrawLayers ? pass.DrawLayers : UINT32_MAX;
    }
    view->UsesShadow = std::any_of(input.Passes, input.Passes + input.PassCount, [](const auto& pass) {
        return pass.Operation == GpuOperation::DirectionalShadow;
    });
    view->UsesReflection = std::any_of(input.Passes, input.Passes + input.PassCount, [](const auto& pass) {
        return pass.Operation == GpuOperation::PlanarReflection;
    });
    view->UsesFullscreenFrame = std::any_of(input.Passes, input.Passes + input.PassCount, [](const auto& pass) {
        return pass.Operation == GpuOperation::FullscreenGraph || pass.Operation == GpuOperation::MeshGraph ||
            pass.Operation == GpuOperation::Compute || pass.Operation == GpuOperation::NativeRender ||
            pass.Operation == GpuOperation::NativeCompute;
    });
    view->TracksSceneContent = std::any_of(input.Passes,input.Passes+input.PassCount,[](const auto& pass) {
        return pass.Trigger == GpuPassTrigger::OnChange &&
            (pass.Operation == GpuOperation::Forward || pass.Operation == GpuOperation::MeshGraph ||
             pass.Operation == GpuOperation::PlanarReflection || pass.Operation == GpuOperation::DirectionalShadow);
    });
    if (!view->HasGraph || before.CompileCount != after.CompileCount) ++view->Revision;
    view->MeshRoutes.swap(limits);
    if (before.Generation != after.Generation) view->PassFrameRequested = false;
    view->HasGraph = true;
    return Status::Ok;
}
Status SceneRenderer::ReadViewGpuGraph(std::uint64_t identity, GpuGraphInfo& output) noexcept {
    if (!identity) return Status::Invalid;
    std::lock_guard lock(_mutex);
    if (_quiescing) return Status::Busy;
    return _backend.ReadGpuGraph(output, identity);
}
Status SceneRenderer::RequestViewGpuPass(std::uint64_t identity, const GpuPassRequest& request) noexcept {
    if (!identity) return Status::Invalid;
    std::lock_guard lock(_mutex);
    if (_quiescing || _mode == Mode::Diagnostic) return Status::Busy;
    if (_failed) return Status::DeviceFailed;
    const auto view = std::find_if(_views.begin(),_views.end(),[&](const auto& value) {
        return value.Camera.Identity == identity && value.HasGraph;
    });
    if (view == _views.end()) return Status::NotFound;
    const auto status = _backend.RequestViewGpuPass(identity,request);
    if (status == Status::Ok) view->PassFrameRequested = true;
    return status;
}
Status SceneRenderer::RemoveView(std::uint64_t identity) noexcept {
    if (!identity) return Status::Invalid;
    std::lock_guard lock(_mutex);
    if (_quiescing || _mode == Mode::Diagnostic) return Status::Busy;
    auto view = std::find_if(_views.begin(), _views.end(), [&](const auto& value) {
        return value.Camera.Identity == identity;
    });
    if (view == _views.end()) return Status::NotFound;
    if (view->HasGraph) {
        const auto status = _backend.RemoveViewGraph(identity);
        if (status != Status::Ok) return status;
    }
    *view = ViewRecord{};
    return Status::Ok;
}
Status SceneRenderer::PublishShadow(std::uint64_t identity,const DirectionalShadow& input) noexcept {
    float inverse[16]{};
    if(!identity || input.StructSize!=sizeof(input) || input.Enabled>1 ||
       !Finite(input.ClipFromWorld,16) || !InvertClip(input.ClipFromWorld,inverse) ||
       !std::isfinite(input.DepthBias) || input.DepthBias<0 || input.DepthBias>0.05f ||
       !std::isfinite(input.NormalBias) || input.NormalBias<0 || input.NormalBias>1)return Status::Invalid;
    std::lock_guard lock(_mutex);
    if(_quiescing || _mode==Mode::Diagnostic)return Status::Busy;
    if(_failed)return Status::DeviceFailed;
    if(input.Enabled && (input.LightIndex>=_lights.size() || !_lights[input.LightIndex].Enabled ||
                         _lights[input.LightIndex].Kind!=LightKind::Directional))return Status::Invalid;
    for(auto& view:_views)if(view.Camera.Identity==identity) {
        if(view.Shadow==input)return Status::Ok;
        if(view.Revision==UINT64_MAX)return Status::Busy;
        view.Shadow=input;++view.Revision;_mode=Mode::Scene;return Status::Ok;
    }
    return Status::NotFound;
}

Status SceneRenderer::PublishView(const View& input) noexcept {
    static_assert(offsetof(ViewWithEffectTime, Camera) == 0);
    if (!input.Identity || (input.StructSize != sizeof(View) &&
        input.StructSize != sizeof(ViewWithEffectTime))) return Status::Invalid;
    float effectSeconds = -1;
    if (input.StructSize == sizeof(ViewWithEffectTime)) {
        const auto& timed = *reinterpret_cast<const ViewWithEffectTime*>(&input);
        effectSeconds = timed.Seconds;
        if (!std::isfinite(effectSeconds) || effectSeconds < 0) return Status::Invalid;
    }
    auto camera = input;
    camera.StructSize = sizeof(View);
    if (camera.Projection == ViewProjection::Camera) {
        std::array<float, 16> matrix{};
        if (!BuildClipFromWorld(camera.Pose, camera.Lens, matrix)) return Status::Invalid;
        std::copy(matrix.begin(), matrix.end(), camera.ClipFromWorld);
    } else if (camera.Projection != ViewProjection::Matrix ||
               !Finite(camera.ClipFromWorld, 16) ||
               !Finite(camera.Pose.Eye.data(), 3)) return Status::Invalid;
    std::lock_guard lock(_mutex);
    if (_quiescing || _mode == Mode::Diagnostic) return Status::Busy;
    if (_failed) return Status::DeviceFailed;
    auto* available = static_cast<ViewRecord*>(nullptr);
    for (auto& view : _views) {
        if (view.Camera.Identity == camera.Identity) {
            available = &view;
            break;
        }
        if (!available && !view.Camera.Identity) available = &view;
    }
    if (!available) return Status::Busy;
    const bool sameCamera = available->Camera.Identity &&
        available->Camera.Projection == camera.Projection &&
        ((camera.Projection == ViewProjection::Matrix && available->Camera.Pose.Eye == camera.Pose.Eye) ||
         (available->Camera.Pose == camera.Pose && available->Camera.Lens == camera.Lens)) && std::equal(
            std::begin(available->Camera.ClipFromWorld),
            std::end(available->Camera.ClipFromWorld),
            std::begin(camera.ClipFromWorld));
    if (sameCamera && available->EffectSeconds == effectSeconds) {
        _mode = Mode::Scene;
        return Status::Ok;
    }
    if (available->Revision == UINT64_MAX) return Status::Invalid;
    if (sameCamera) ++available->TimeOnlyChanges;
    available->Camera = camera;
    available->EffectSeconds = effectSeconds;
    ++available->Revision;
    _mode = Mode::Scene;
    return Status::Ok;
}

Status SceneRenderer::PublishViewRestrictions(std::uint64_t identity,
    const ViewRestrictions& input) noexcept {
    if (!identity || input.StructSize != sizeof(input) || input.Count > MaxDrawItems ||
        (input.Count && !input.Items)) return Status::Invalid;
    std::lock_guard lock(_mutex);
    if (_quiescing || _mode == Mode::Diagnostic) return Status::Busy;
    if (_failed) return Status::DeviceFailed;
    auto* available = static_cast<ViewRecord*>(nullptr);
    for (auto& view : _views) {
        if (view.Camera.Identity == identity) { available = &view; break; }
        if (!available && !view.Camera.Identity) available = &view;
    }
    if (!available) return Status::Busy;
    try {
        std::vector<InstanceRestriction> candidate;
        candidate.reserve(input.Count);
        for (std::uint32_t i = 0; i < input.Count; ++i) {
            const auto& entry = input.Items[i];
            if (!entry.Target.Low ||
                entry.Target.High != ((std::uint64_t{_scope.WorldIndex} << 32) |
                                      _scope.WorldGeneration) ||
                (!entry.Hidden && !entry.Unpickable) ||
                std::any_of(candidate.begin(), candidate.end(), [&](const auto& prior) {
                    return prior.Target == entry.Target;
                })) return Status::Invalid;
            candidate.push_back(entry);
        }
        if (candidate == available->Restrictions && available->Camera.Identity == identity)
            return Status::Ok;
        if (available->Revision == UINT64_MAX) return Status::Invalid;
        available->Camera.Identity = identity;
        available->Restrictions.swap(candidate);
        ++available->Revision;
        available->ShadowVisibility = available->Revision;
        _mode = Mode::Scene;
        return Status::Ok;
    } catch (...) { return Status::DeviceFailed; }
}

Status SceneRenderer::PickPrepared(std::uint64_t identity, float x, float y,
    InstanceTarget& output) noexcept {
    if (!identity || !std::isfinite(x) || !std::isfinite(y) ||
        std::abs(x) > 1 || std::abs(y) > 1) return Status::Invalid;
    std::lock_guard lock(_mutex);
    if (_quiescing || _mode == Mode::Diagnostic) return Status::Busy;
    if (_failed) return Status::DeviceFailed;
    const auto view = std::find_if(_views.begin(), _views.end(), [&](const auto& entry) {
        return entry.Camera.Identity == identity;
    });
    if (view == _views.end() || !_snapshotVersion) return Status::NotFound;
    double closest = 1.0;
    InstanceTarget hit{};
    for (const auto& draw : _snapshot) {
        if (!draw.Target.Low || !draw.Target.High) continue;
        const auto restricted = std::find_if(view->Restrictions.begin(), view->Restrictions.end(),
            [&](const auto& entry) { return entry.Target == draw.Target; });
        if (restricted != view->Restrictions.end() &&
            (restricted->Hidden || restricted->Unpickable)) continue;
        float clip[16]{};
        Multiply(view->Camera.ClipFromWorld, draw.Instance.WorldFromLocal, clip);
        // Invert with pivoting; singular instances cannot be picked.
        double inverse[4][8]{};
        for (int r = 0; r < 4; ++r) for (int c = 0; c < 4; ++c) {
            inverse[r][c] = clip[c * 4 + r];
            inverse[r][c + 4] = r == c ? 1 : 0;
        }
        bool valid = true;
        for (int c = 0; c < 4; ++c) {
            int pivot = c;
            for (int r = c + 1; r < 4; ++r)
                if (std::abs(inverse[r][c]) > std::abs(inverse[pivot][c])) pivot = r;
            if (std::abs(inverse[pivot][c]) < 1e-12) { valid = false; break; }
            for (int j = 0; j < 8; ++j) std::swap(inverse[c][j], inverse[pivot][j]);
            const double divisor = inverse[c][c];
            for (double& value : inverse[c]) value /= divisor;
            for (int r = 0; r < 4; ++r) if (r != c) {
                const double factor = inverse[r][c];
                for (int j = 0; j < 8; ++j) inverse[r][j] -= factor * inverse[c][j];
            }
        }
        if (!valid) continue;
        using Point = std::array<double, 3>;
        Point near{}, far{};
        for (int end = 0; end < 2; ++end) {
            double point[4]{};
            for (int r = 0; r < 4; ++r)
                point[r] = inverse[r][4] * x + inverse[r][5] * y +
                           inverse[r][6] * end + inverse[r][7];
            if (std::abs(point[3]) < 1e-12) { valid = false; break; }
            auto& target = end ? far : near;
            for (int axis = 0; axis < 3; ++axis) target[axis] = point[axis] / point[3];
        }
        if (!valid) continue;
        const auto subtract = [](Point a, Point b) { return Point{a[0]-b[0], a[1]-b[1], a[2]-b[2]}; };
        const auto cross = [](Point a, Point b) { return Point{a[1]*b[2]-a[2]*b[1], a[2]*b[0]-a[0]*b[2], a[0]*b[1]-a[1]*b[0]}; };
        const auto dot = [](Point a, Point b) { return a[0]*b[0]+a[1]*b[1]+a[2]*b[2]; };
        const auto position = [&](std::uint32_t i) {
            const auto& source = draw.Asset->Picking->Positions[i];
            if (draw.Asset->Picking->Influences.empty()) return Point{source[0],source[1],source[2]};
            const auto& skin = draw.Asset->Picking->Influences[i];
            std::array<double, 4> result{};
            double sum = 0;
            for (int joint = 0; joint < 4; ++joint) if (skin.Weight[joint] > 0) {
                const auto* matrix = draw.Palette.data() + skin.Joint[joint] * 16;
                sum += skin.Weight[joint];
                for (int r = 0; r < 4; ++r) for (int c = 0; c < 4; ++c)
                    result[r] += skin.Weight[joint] * matrix[c * 4 + r] * source[c];
            }
            if (sum <= 0) return Point{source[0],source[1],source[2]};
            if (std::abs(result[3]) < 1e-12) return Point{NAN,NAN,NAN};
            return Point{result[0]/result[3],result[1]/result[3],result[2]/result[3]};
        };
        const auto direction = subtract(far, near);
        auto bounds = draw.Asset->Picking->Rest;
        bool bounded = true;
        for (std::size_t joint = 0; joint < draw.Asset->Picking->Joints.size(); ++joint) {
            const auto& box = draw.Asset->Picking->Joints[joint];
            if (!box.Valid) continue;
            const auto* matrix = draw.Palette.data() + joint * 16;
            if (matrix[3] != 0 || matrix[7] != 0 || matrix[11] != 0 || matrix[15] != 1) {
                bounded = false; break;
            }
            for (unsigned corner = 0; corner < 8; ++corner) {
                std::array<float, 4> point{0,0,0,1};
                for (int axis = 0; axis < 3; ++axis) {
                    double value = matrix[12+axis];
                    for (int c = 0; c < 3; ++c)
                        value += matrix[c*4+axis] * ((corner & (1u<<c)) ? box.High[c] : box.Low[c]);
                    point[axis] = static_cast<float>(value);
                }
                bounds.Add(point);
            }
        }
        if (bounded && bounds.Valid) {
            double enter = 0, exit = 1;
            for (int axis = 0; axis < 3; ++axis) {
                if (std::abs(direction[axis]) < 1e-12) {
                    if (near[axis] < bounds.Low[axis]-1e-5 || near[axis] > bounds.High[axis]+1e-5)
                        exit = -1;
                } else {
                    double a = (bounds.Low[axis]-1e-5-near[axis]) / direction[axis];
                    double b = (bounds.High[axis]+1e-5-near[axis]) / direction[axis];
                    if (a > b) std::swap(a,b);
                    enter = std::max(enter,a); exit = std::min(exit,b);
                }
            }
            if (enter > exit) continue;
        }
        const auto& indices = draw.Asset->Picking->Indices;
        for (std::size_t i = 0; i < indices.size(); i += 3) {
            const auto a = position(indices[i]);
            const auto edge1 = subtract(position(indices[i+1]), a);
            const auto edge2 = subtract(position(indices[i+2]), a);
            const auto h = cross(direction, edge2);
            const double determinant = dot(edge1, h);
            if (std::abs(determinant) < 1e-12) continue;
            const auto s = subtract(near, a);
            const double u = dot(s, h) / determinant;
            if (u < 0 || u > 1) continue;
            const auto q = cross(s, edge1);
            const double v = dot(direction, q) / determinant;
            if (v < 0 || u + v > 1) continue;
            const double t = dot(edge2, q) / determinant;
            if (t < 0 || t > 1) continue;
            // Compare clip depth, since local segment t differs under perspective.
            Point local{near[0]+direction[0]*t,near[1]+direction[1]*t,near[2]+direction[2]*t};
            const double z = clip[2]*local[0]+clip[6]*local[1]+clip[10]*local[2]+clip[14];
            const double w = clip[3]*local[0]+clip[7]*local[1]+clip[11]*local[2]+clip[15];
            if (w > 0 && z / w <= closest) { closest = z / w; hit = draw.Target; }
        }
    }
    if (!hit.Low) return Status::NotFound;
    output = hit;
    return Status::Ok;
}

Status SceneRenderer::PublishOverlay(std::uint64_t viewIdentity,
                                     const OverlayView& view) noexcept {
    if (view.StructSize != sizeof(view) || view.Count > MaxOverlayItems ||
        (view.Count && !view.Items)) return Status::Invalid;
    try {
        std::vector<OverlayRecord> candidate;
        candidate.reserve(view.Count);
        for (std::uint32_t i = 0; i < view.Count; ++i) {
            const auto& item = view.Items[i];
            const float geometry[]{item.X, item.Y, item.Width, item.Height};
            const float color[]{item.Red, item.Green, item.Blue, item.Alpha};
            if (item.StructSize != sizeof(item) ||
                (item.Kind != OverlayKind::Rectangle && item.Kind != OverlayKind::Text) ||
                !Finite(geometry, 4) || !Finite(color, 4) ||
                item.Width < 0 || item.Height < 0 ||
                std::any_of(color, color + 4,
                    [](float value) { return value < 0 || value > 1; }) ||
                item.TextBytes > MaxOverlayTextBytes ||
                (item.TextBytes && !item.Text) ||
                (item.Kind == OverlayKind::Rectangle && item.TextBytes))
                return Status::Invalid;
            OverlayRecord record;
            record.Item = item;
            if (item.TextBytes) {
                record.Text.assign(item.Text, item.TextBytes);
                if (record.Text.find('\0') != std::string::npos)
                    return Status::Invalid;
            }
            record.Item.Text = nullptr;
            candidate.push_back(std::move(record));
        }
        std::lock_guard lock(_mutex);
        if (_quiescing || _mode == Mode::Diagnostic) return Status::Busy;
        if (_failed) return Status::DeviceFailed;
        auto target = std::find_if(_views.begin(), _views.end(), [&](const auto& item) {
            return item.Camera.Identity == viewIdentity;
        });
        if (target == _views.end()) return Status::NotFound;
        if (target->OverlayRevision == UINT64_MAX) return Status::Invalid;
        target->Overlay.swap(candidate);
        ++target->OverlayRevision;
        _mode = Mode::Scene;
        return Status::Ok;
    } catch (...) { return Status::DeviceFailed; }
}

Status SceneRenderer::PublishUi(std::uint64_t identity,const UiDrawData& data) noexcept {
    UiDrawRevision revision{};
    bool reuseOnly=false;
    auto draw=data;
    if(data.StructSize==sizeof(RevisionedUiDrawData)) {
        const auto& versioned=*reinterpret_cast<const RevisionedUiDrawData*>(&data);
        revision=versioned.Revision;
        if(!revision.IsValid() || versioned.ReuseOnly>1)return Status::Invalid;
        reuseOnly=versioned.ReuseOnly;
        draw.StructSize=sizeof(UiDrawData);
    }
    if(!reuseOnly && !ValidUiDrawData(draw))return Status::Invalid;
    try {
        std::lock_guard lock(_mutex);
        if(_quiescing || _mode==Mode::Diagnostic)return Status::Busy;
        if(_failed)return Status::DeviceFailed;
        const auto target=std::find_if(_views.begin(),_views.end(),[&](const auto& v){return v.Camera.Identity==identity;});
        if(target==_views.end())return Status::NotFound;
        if(reuseOnly)
            return revision==target->UiRevision && target->Ui ? Status::Ok : Status::NotFound;
        if(target->OverlayRevision==UINT64_MAX)return Status::Invalid;
        if(draw.TextureCount && _uiTextureRevision==UINT64_MAX)return Status::Invalid;
        auto candidate=std::make_shared<UiDrawStorage>(draw,target->Ui.get(),_uiTextureRevision+1);
        if(candidate->Images && candidate->Images->Revision>_uiTextureRevision)
            _uiTextureRevision=candidate->Images->Revision;
        target->UiRevision=revision;
        target->Ui=std::move(candidate);++target->OverlayRevision;_mode=Mode::Scene;
        return Status::Ok;
    } catch(...) { return Status::DeviceFailed; }
}

Status SceneRenderer::Reap(bool wait) noexcept {
    auto status = Status::Ok;
    if (wait && _pendingCount && _backend.Wait(_pending[0]) != Status::Ok)
        _failed = true;
    while (_pendingCount) {
        Completion completion{};
        if (_backend.Poll(_pending[0], completion) != Status::Ok) {
            _failed = true;
            return Status::DeviceFailed;
        }
        if (completion.State == CompletionState::Pending) break;
        if (completion.State == CompletionState::Failed) {
            _failed = true;
            status = Status::DeviceFailed;
        }
        if (_backend.Release(_pending[0]) != Status::Ok) {
            _failed = true;
            return Status::DeviceFailed;
        }
        _pending[0] = _pending[1];
        _pending[1] = {};
        --_pendingCount;
    }
    Sweep();
    return _failed ? Status::DeviceFailed : status;
}

std::uint64_t SceneRenderer::SnapshotVersion() const noexcept {
    std::lock_guard lock(_mutex);
    return _snapshotVersion;
}

Status SceneRenderer::ObserveCompletion(Ticket ticket,
                                        Completion& output) noexcept {
    if (!ticket.Sequence || output.StructSize != sizeof(output))
        return Status::Invalid;
    std::lock_guard lock(_mutex);
    if (_mode != Mode::Scene) return Status::Busy;
    const auto waited = _backend.Wait(ticket);
    return waited == Status::Ok ? _backend.Poll(ticket, output) : waited;
}

Status SceneRenderer::Present(const Surface& target,
                              std::uint64_t viewIdentity,
                              Presentation& output,
                              std::uint64_t expectedSnapshot,
                              bool deferIfFull) noexcept {
    std::lock_guard lock(_mutex);
    return PresentLocked(target, viewIdentity, output, expectedSnapshot, false, deferIfFull);
}

Status SceneRenderer::ValidateSourcePreview(const SourcePreviewRequest& request) const noexcept {
    if (!SameScope(request.Source) || !ValidPreviewBasis(request) ||
        (request.Kind!=SourcePreviewKind::Mesh && request.Kind!=SourcePreviewKind::Material)) return Status::Invalid;
    std::lock_guard lock(_mutex);
    if (_quiescing) return Status::Busy;
    if (_failed) return Status::DeviceFailed;
    for (const auto& source:_sources) if (source->Handle==request.Source && !source->Superseded &&
        !module::IsClientRetirementTokenRetired(source->Owner))
        return request.Kind==SourcePreviewKind::Material && request.MaterialIndex>=source->Materials.size() ? Status::Invalid : Status::Ok;
    return Status::NotFound;
}

Status SceneRenderer::CaptureSourcePreview(const SourcePreviewRequest& request,
                                         const ImageReadback& image) noexcept {
    if (image.StructSize!=sizeof(image) || !image.Pixels || !image.Width || !image.Height ||
        image.Width>256 || image.Height>256 || image.RowBytes<image.Width*4u ||
        image.Capacity<std::uint64_t{image.RowBytes}*image.Height || !SameScope(request.Source) || !ValidPreviewBasis(request) ||
        (request.Kind!=SourcePreviewKind::Mesh && request.Kind!=SourcePreviewKind::Material)) return Status::Invalid;
    std::lock_guard lock(_mutex);
    if (_quiescing || _mode==Mode::Diagnostic) return Status::Busy;
    if (_failed) return Status::DeviceFailed;
    const auto found=std::find_if(_sources.begin(),_sources.end(),[&](const auto& s){return s->Handle==request.Source;});
    if (found==_sources.end() || (*found)->Superseded || module::IsClientRetirementTokenRetired((*found)->Owner)) return Status::NotFound;
    const auto source=*found;
    const bool material=request.Kind==SourcePreviewKind::Material;
    if (material && request.MaterialIndex>=source->Materials.size()) return Status::Invalid;
    if (Reap(_pendingCount==2)!=Status::Ok) return Status::DeviceFailed;
    try {
        if (material && !_previewSphere.Value) {
            constexpr unsigned rings=24,segments=40;
            std::vector<Vertex> vertices;std::vector<std::uint32_t> indices;
            for(unsigned y=0;y<=rings;++y)for(unsigned x=0;x<=segments;++x){
                const float theta=y*3.14159265359f/rings,phi=x*6.28318530718f/segments;
                Vertex v{};v.PositionX=std::sin(theta)*std::cos(phi);v.PositionY=std::cos(theta);v.PositionZ=std::sin(theta)*std::sin(phi);
                v.NormalX=v.PositionX;v.NormalY=v.PositionY;v.NormalZ=v.PositionZ;
                v.TangentX=-std::sin(phi);v.TangentZ=std::cos(phi);
                v.Red=v.Green=v.Blue=1;v.TexCoordU=float(x)/segments;v.TexCoordV=float(y)/rings;
                vertices.push_back(v);
            }
            for(unsigned y=0;y<rings;++y)for(unsigned x=0;x<segments;++x){
                const auto a=y*(segments+1)+x,b=a+segments+1;
                indices.insert(indices.end(),{a,a+1,b,a+1,b+1,b});
            }
            ResidentMeshView mesh{};mesh.Identity=MakeTypeId("tye.render.preview.sphere");mesh.Version=1;
            mesh.Vertices=vertices.data();mesh.VertexCount=vertices.size();mesh.Indices=indices.data();mesh.IndexCount=indices.size();
            const DrawRange range{0,static_cast<std::uint32_t>(indices.size()),0};mesh.DrawRanges=&range;mesh.DrawRangeCount=1;
            const auto uploaded=_backend.UploadMesh(mesh,_previewSphere);
            if(uploaded!=Status::Ok)return uploaded;
        }
        DrawItem draw{};draw.Mesh=material?_previewSphere:source->Mesh;
        draw.Materials=material?&source->Materials[request.MaterialIndex]:source->Materials.empty()?nullptr:source->Materials.data();
        draw.MaterialCount=material?1:static_cast<unsigned>(source->Materials.size());
        std::vector<float> palette;
        if(!material && source->JointCount){
            palette.resize(source->JointCount*16);
            for(unsigned i=0;i<source->JointCount;++i)for(unsigned d=0;d<4;++d)palette[i*16+d*5]=1;
            draw.BonePalette=palette.data();draw.BoneCount=source->JointCount;
        }
        CameraPose camera{};camera.Eye={1.5f,.7f,3.2f};camera.Forward={-1.5f,-.7f,-3.2f};
        CameraLens lens{};lens.Aspect=float(image.Width)/image.Height;lens.VerticalFovRadians=.65f;lens.Near=.05f;lens.Far=20;
        if(!material){
            // Frame only vertices referenced by real draw ranges; unused import
            // vertices must not shrink the visible model. Identity skin matrices
            // preserve the immutable bind geometry, independent of live poses.
            const auto visitDrawVertices=[&](const auto& visit){
                if(source->Ranges.empty())for(const auto index:source->Picking->Indices)visit(source->Picking->Positions[index]);
                else for(const auto& range:source->Ranges)for(unsigned i=0;i<range.IndexCount;++i)
                    visit(source->Picking->Positions[source->Picking->Indices[range.FirstIndex+i]]);
            };
            PickGeometry::Bounds bounds;
            visitDrawVertices([&](const auto& point){bounds.Add(point);});
            if(!bounds.Valid)return Status::Invalid;
            double radius=0;std::array<double,3> center{};
            for(unsigned a=0;a<3;++a){center[a]=(bounds.Low[a]+bounds.High[a])*.5;radius+=std::pow((bounds.High[a]-bounds.Low[a])*.5,2);}
            radius=std::max(std::sqrt(radius),1e-6);
            const auto& q=request.Orientation;const float x=q[0],y=q[1],z=q[2],w=q[3];
            const float rotation[9]{1-2*(y*y+z*z),2*(x*y+z*w),2*(x*z-y*w),
                2*(x*y-z*w),1-2*(x*x+z*z),2*(y*z+x*w),
                2*(x*z+y*w),2*(y*z-x*w),1-2*(x*x+y*y)};
            for(unsigned row=0;row<3;++row){
                draw.WorldFromLocal[12+row]=0;
                for(unsigned col=0;col<3;++col){
                    draw.WorldFromLocal[col*4+row]=float(rotation[col*3+row]/radius);
                    draw.WorldFromLocal[12+row]-=float(rotation[col*3+row]*center[col]/radius);
                }
            }
            // Fit the actual projected geometry at 88% of the thumbnail. A
            // bounding sphere alone wastes space on thin or tall assets.
            const double eyeLength=std::sqrt(1.5*1.5+.7*.7+3.2*3.2);
            const std::array<double,3> eye{1.5/eyeLength,.7/eyeLength,3.2/eyeLength};
            const double rightLength=std::hypot(eye[0],eye[2]);
            const std::array<double,3> right{eye[2]/rightLength,0,-eye[0]/rightLength};
            const std::array<double,3> up{eye[1]*right[2],eye[2]*right[0]-eye[0]*right[2],-eye[1]*right[0]};
            double distance=1;
            const double tangent=std::tan(lens.VerticalFovRadians*.5)*.88;
            visitDrawVertices([&](const auto& p){
                double px=0,py=0,pz=0;
                for(unsigned row=0;row<3;++row){
                    double v=draw.WorldFromLocal[12+row];
                    for(unsigned col=0;col<3;++col)v+=draw.WorldFromLocal[col*4+row]*p[col];
                    px+=v*right[row];py+=v*up[row];pz+=v*eye[row];
                }
                distance=std::max({distance,std::abs(px)/(tangent*lens.Aspect)+pz,std::abs(py)/tangent+pz,pz+.1});
            });
            for(unsigned a=0;a<3;++a){camera.Eye[a]=float(eye[a]*distance);camera.Forward[a]=-camera.Eye[a];}
            lens.Far=float(distance+4);
        }
        std::array<float,16> clip{};if(!BuildClipFromWorld(camera,lens,clip))return Status::Invalid;
        Multiply(clip.data(),draw.WorldFromLocal,draw.ClipFromLocal);
        Light key{};key.Direction[0]=-.4f;key.Direction[1]=-.7f;key.Direction[2]=-.8f;key.Intensity=2.2f;
        LightingView lighting{};lighting.Sky.AmbientIntensity=.45f;lighting.Lights=&key;lighting.Count=1;
        if (_surfaceVersion==std::numeric_limits<std::uint64_t>::max()) return Status::Invalid;
        Frame frame{};frame.Target.Identity=MakeTypeId("tye.render.source.preview");frame.Target.Version=++_surfaceVersion;
        frame.Target.Width=image.Width;frame.Target.Height=image.Height;
        frame.ClearRed=frame.ClearGreen=frame.ClearBlue=27.f/255.f;
        frame.Draws=&draw;frame.DrawCount=1;frame.Lighting=&lighting;
        DirectionalShadow previewShadow{};previewShadow.Enabled=0;
        if(_usesShadow)frame.Shadow=&previewShadow;
        std::copy(camera.Eye.begin(),camera.Eye.end(),frame.CameraPosition);
        // Separate readback storage preserves caller output on failed admission
        // or completion. The same backend retains all GPU pins until Release.
        std::vector<std::uint8_t> pixels(std::size_t(image.Width)*image.Height*4);
        ImageReadback staging{sizeof(staging),image.Width,image.Height,image.Width*4,pixels.data(),pixels.size()};
        Ticket ticket{};auto status=_backend.Submit(frame,ticket);if(status!=Status::Ok)return status;
        status=_backend.Wait(ticket);
        if(status==Status::Ok)status=_backend.ReadPixels(ticket,staging);
        const auto released=_backend.Release(ticket);
        if(status!=Status::Ok || released!=Status::Ok)return status!=Status::Ok?status:released;
        for(unsigned y=0;y<image.Height;++y)std::copy_n(pixels.data()+y*staging.RowBytes,staging.RowBytes,image.Pixels+y*image.RowBytes);
        return Status::Ok;
    } catch(...){return Status::DeviceFailed;}
}

Status SceneRenderer::CaptureProbeLocked(std::uint64_t identity,const ProbeReadback& request) noexcept {
    const auto& image=request.Image;
    const auto size=image.Width;
    if (!size || size>256 || image.Height!=size*6 || image.RowBytes<size*4 || !image.Pixels ||
        image.Capacity<std::uint64_t(image.RowBytes)*image.Height ||
        !Finite(request.Position.data(),3)) return Status::Invalid;
    if (_quiescing || _mode==Mode::Diagnostic) return Status::Busy;
    if (_failed) return Status::DeviceFailed;
    // Reserve an unused plan for the whole capture. Do not mutate the Scene graph or its history.
    std::uint64_t key=UINT64_MAX;
    GpuGraphInfo info{};
    while (key && _backend.ReadGpuGraph(info,key)==Status::Ok) --key;
    if (!key) return Status::Busy;
    ForwardGraph graph(true);
    graph.Passes[0].DrawLayers=request.CasterLayers;
    graph.Passes[3].DrawLayers=request.DrawLayers;
    static constexpr char encode[]=R"shader(
float4 tye_fullscreen(float2 uv, texture2d<float> src, float4 unused) {
    constexpr sampler nearest(coord::normalized,address::clamp_to_edge,filter::nearest);
    float3 c=clamp(src.sample(nearest,uv).rgb,0.,4096.);
    float exponent=ceil(log2(max(1.e-12,max(c.r,max(c.g,c.b)))));
    return float4(c*exp2(-exponent),(exponent+128.)/255.);
})shader";
    if (!graph.AddFullscreen({1,sizeof(encode)-1,encode})) return Status::Invalid;
    graph.Resources[3].Format=GpuFormat::Rgba16Float;
    auto status=image.StructSize==sizeof(MaterialProbeReadback)
        ? _backend.PublishProbeGraph(identity,key,reinterpret_cast<const MaterialProbeReadback&>(request),
                                     {1,sizeof(encode)-1,encode})
        : _backend.PublishGpuGraph(graph.View(),key);
    if (status!=Status::Ok) return status;
    struct Retire {
        decltype(_backend)& Backend;
        std::uint64_t Key;
        ~Retire(){ Backend.RemoveViewGraph(Key); }
    } retire{_backend,key};
    try {
        const unsigned pitch=size*4;
        std::vector<std::uint8_t> pixels(pitch*size*6);
        for (unsigned face=0;face<6;++face) {
            CameraPose pose{};
            pose.Eye=request.Position;
            pose.Forward={};
            pose.Forward[face/2]=face%2 ? -1.f : 1.f;
            if (face/2==1) pose.Up={0,0,face==2?-1.f:1.f};
            Surface target{};
            target.Identity=MakeTypeId("tye.render.probe.capture");
            target.Width=target.Height=size;
            Presentation result{};
            status=PresentLocked(target,identity,result,0,true,false,&pose,key);
            if (status!=Status::Ok) return status;
            status=_backend.Wait(result.Accepted);
            ImageReadback output{sizeof(ImageReadback),size,size,pitch,
                                 pixels.data()+face*pitch*size,pitch*size};
            if (status==Status::Ok) status=_backend.ReadPixels(result.Accepted,output);
            const auto reaped=Reap(false);
            if (status!=Status::Ok || reaped!=Status::Ok) return Status::DeviceFailed;
        }
        for (unsigned y=0;y<image.Height;++y)
            std::copy_n(pixels.data()+y*pitch,pitch,image.Pixels+std::size_t(y)*image.RowBytes);
        return Status::Ok;
    } catch (...) { return Status::Busy; }
}

Status SceneRenderer::Capture(std::uint64_t viewIdentity,
                              const ImageReadback& image) noexcept {
    if (image.StructSize==sizeof(ProbeReadback) || image.StructSize==sizeof(MaterialProbeReadback)) {
        std::lock_guard lock(_mutex);
        return CaptureProbeLocked(viewIdentity,reinterpret_cast<const ProbeReadback&>(image));
    }
    if (image.StructSize != sizeof(image) || !image.Pixels ||
        !image.Width || !image.Height || image.Width > 4096 || image.Height > 4096 ||
        image.RowBytes < image.Width * 4u ||
        image.Capacity < std::uint64_t{image.RowBytes} * image.Height)
        return Status::Invalid;
    std::lock_guard lock(_mutex);
    Surface target{};
    target.Identity = MakeTypeId("tye.render.offscreen.readback");
    target.Width = image.Width;
    target.Height = image.Height;
    Presentation result{};
    auto status = PresentLocked(target, viewIdentity, result, 0, true);
    if (status != Status::Ok) return status;
    status = _backend.Wait(result.Accepted);
    if (status == Status::Ok) status = _backend.ReadPixels(result.Accepted, image);
    const auto reaped = Reap(false);
    return reaped == Status::Ok ? status : reaped;
}

Status SceneRenderer::PresentLocked(const Surface& target,
                                    std::uint64_t viewIdentity,
                                    Presentation& output,
                                    std::uint64_t expectedSnapshot,
                                    bool capture,
                                    bool deferIfFull,const CameraPose* probe,
                                    std::uint64_t probeGraph) noexcept {
    if (output.StructSize != sizeof(output)) return Status::Invalid;
    output = {};
    if (_quiescing || _mode == Mode::Diagnostic) return Status::Busy;
    if (_failed) return Status::DeviceFailed;
    if (expectedSnapshot && expectedSnapshot != _snapshotVersion)
        return Status::NotFound;
    if (Reap(false) != Status::Ok) return Status::DeviceFailed;
    auto view = std::find_if(_views.begin(), _views.end(), [&](const auto& item) {
        return item.Camera.Identity == viewIdentity;
    });
    if (target.StructSize != sizeof(target) || !target.Width || !target.Height ||
        _surfaceVersion == UINT64_MAX) return Status::Invalid;
    if (view == _views.end() || !_snapshotVersion) return Status::NotFound;
    const bool usesFullscreenFrame = view->HasGraph ? view->UsesFullscreenFrame : _usesFullscreenFrame;
    if (!capture && !usesFullscreenFrame && !view->PassFrameRequested && _snapshotVersion == view->LastSnapshot &&
        view->Revision == view->LastRevision &&
        view->OverlayRevision == view->LastOverlay &&
        target.Identity == view->LastTarget &&
        target.Kind == view->LastTargetKind &&
        target.Width == view->LastWidth &&
        target.Height == view->LastHeight) return Status::NotFound;
    if (_pendingCount == _pending.size()) {
        if (deferIfFull) return Status::Deferred;
        if (Reap(true) != Status::Ok) return Status::DeviceFailed;
    }
    try {
        std::vector<DrawItem> draws;
        std::vector<DrawItem> auxiliaryDraws;
        std::vector<VisibilityBounds> mainBounds;
        std::vector<VisibilityBounds> auxiliaryBounds;
        draws.reserve(_snapshot.size());
        const bool usesShadow = probe || (view->HasGraph ? view->UsesShadow : _usesShadow);
        const bool usesReflection = view->HasGraph ? view->UsesReflection : _usesReflection;
        const bool useAuxiliary = usesShadow || usesReflection;
        if (useAuxiliary) {
            auxiliaryDraws.reserve(_snapshot.size());
            mainBounds.reserve(_snapshot.size());
            auxiliaryBounds.reserve(_snapshot.size());
        }
        std::array<float, 16> clipFromWorld{};
        std::copy_n(view->Camera.ClipFromWorld, 16, clipFromWorld.begin());
        if (probe) {
            CameraLens lens{};
            lens.VerticalFovRadians=1.57079632679f;
            lens.Near=.15f; lens.Far=300;
            if (!BuildClipFromWorld(*probe,lens,clipFromWorld)) return Status::Invalid;
        } else if (capture && view->Camera.Projection == ViewProjection::Camera) {
            auto lens = view->Camera.Lens;
            lens.Aspect = static_cast<float>(target.Width) / target.Height;
            if (!BuildClipFromWorld(view->Camera.Pose, lens, clipFromWorld))
                return Status::Invalid;
        }
        Frustum frustum{};
        BuildFrustum(clipFromWorld, frustum);
        for (const auto& source : _snapshot) {
            const auto restricted = std::find_if(view->Restrictions.begin(), view->Restrictions.end(),
                [&](const auto& entry) { return entry.Target == source.Target; });
            if (restricted != view->Restrictions.end() && restricted->Hidden) continue;
            DrawItem draw{};
            Multiply(clipFromWorld.data(),
                     source.Instance.WorldFromLocal, draw.ClipFromLocal);
            if (!Finite(draw.ClipFromLocal, 16)) return Status::Invalid;
            draw.Mesh = source.Asset->Mesh;
            draw.InstanceGroup = source.InstanceGroup;
            draw.DrawLayers = source.Instance.DrawLayers;
            std::copy_n(source.Instance.WorldFromLocal, 16, draw.WorldFromLocal);
            draw.Materials = source.Asset->Materials.empty() ? nullptr : source.Asset->Materials.data();
            draw.MaterialCount = static_cast<std::uint32_t>(source.Asset->Materials.size());
            draw.BonePalette = source.Palette.empty() ? nullptr : source.Palette.data();
            draw.BoneCount = static_cast<std::uint32_t>(source.Palette.size() / 16);
            draw.Overrides=source.Overrides.empty()?nullptr:source.Overrides.data();
            draw.OverrideCount=static_cast<std::uint32_t>(source.Overrides.size());
            VisibilityBounds bounds{};
            if (!source.Asset->JointCount && source.Asset->Picking &&
                !(view->DeformationLayers & draw.DrawLayers)) {
                const auto& rest = source.Asset->Picking->Rest;
                bounds = TransformVisibilityBounds({rest.Low, rest.High, rest.Valid}, draw.WorldFromLocal);
            }
            if (useAuxiliary) {
                auxiliaryDraws.push_back(draw);
                auxiliaryBounds.push_back(bounds);
            }
            if (OutsideFrustum(bounds, frustum)) continue;
            draws.push_back(draw);
            if (useAuxiliary) mainBounds.push_back(bounds);
        }
        Frame frame{};
        const auto ui=view->Ui?view->Ui->View():UiDrawData{};
        frame.Ui=!probe && view->Ui?&ui:nullptr;
        frame.Target = target;
        frame.Target.Version = _surfaceVersion + 1;
        frame.ClearRed = 0.055f;
        frame.ClearGreen = 0.075f;
        frame.ClearBlue = 0.095f;
        frame.Draws = draws.empty() ? nullptr : draws.data();
        frame.DrawCount = static_cast<std::uint32_t>(draws.size());
        if (usesShadow) frame.Shadow = &view->Shadow;
        // When nothing was culled, both auxiliary views use the main draw set.
        if (auxiliaryDraws.size() > draws.size()) {
            if (usesShadow) {
                frame.ShadowDraws = auxiliaryDraws.data();
                frame.ShadowDrawCount = static_cast<std::uint32_t>(auxiliaryDraws.size());
            }
            if (usesReflection) {
                frame.ReflectionDraws = auxiliaryDraws.data();
                frame.ReflectionDrawCount = static_cast<std::uint32_t>(auxiliaryDraws.size());
            }
        }
        VolumeLighting sceneLighting{};
        auto& extended=sceneLighting.Lighting;
        auto& lighting=extended.Base;
        if (_lightingRevision) {
            extended.NonReceiverLayers=_nonReceiverLayers;
            extended.Probes=_probes;
            if (probe) extended.Probes.LocalStrength=0;
            else sceneLighting.Volumes=_volumes;
            lighting.Sky = _environment;
            lighting.Lights = _lights.empty() ? nullptr : _lights.data();
            lighting.Count = static_cast<std::uint32_t>(_lights.size());
            frame.Lighting = &lighting;
        }
        if (_lightingRevision || usesFullscreenFrame || usesReflection) {
            if (!InvertClip(clipFromWorld.data(), frame.WorldFromClip)) return Status::Invalid;
            std::copy_n((probe?probe->Eye:view->Camera.Pose.Eye).data(),3,frame.CameraPosition);
        }
        std::vector<OverlayItem> overlayItems;
        overlayItems.reserve(view->Overlay.size());
        for (const auto& record : view->Overlay) {
            auto item = record.Item;
            item.Text = record.Text.empty() ? nullptr : record.Text.data();
            overlayItems.push_back(item);
        }
        const OverlayView overlay{sizeof(OverlayView),
            overlayItems.empty() ? nullptr : overlayItems.data(),
            static_cast<std::uint32_t>(overlayItems.size())};
        const auto composed = capture ? Status::Ok : _backend.ComposeOverlay(target, overlay);
        if (composed != Status::Ok) return composed;
        Ticket ticket{};
        const auto submitted = _backend.Submit(frame,ticket,probe ? probeGraph : (view->HasGraph ? viewIdentity : 0),
            capture, {_sceneContentRevision,view->Revision,
                view->Ui && view->Ui->Images ? view->Ui->Images->Revision : 0,
                view->ShadowVisibility,view->TimeOnlyChanges}, view->EffectSeconds, {mainBounds, auxiliaryBounds});
        if (submitted != Status::Ok) return submitted;
        _pending[_pendingCount++] = ticket;
        _surfaceVersion = frame.Target.Version;
        if (!capture) {
            view->PassFrameRequested = false;
            view->LastSnapshot = _snapshotVersion;
            view->LastRevision = view->Revision;
            view->LastOverlay = view->OverlayRevision;
            view->LastTarget = target.Identity;
            view->LastTargetKind = target.Kind;
            view->LastWidth = target.Width;
            view->LastHeight = target.Height;
            ++_presented;
        }
        Completion encoded{};
        if (_backend.Poll(ticket, encoded) != Status::Ok) {
            _failed = true;
            return Status::DeviceFailed;
        }
        output.Accepted = ticket;
        output.Snapshot = _snapshotVersion;
        output.EncodedDrawCalls = encoded.EncodedDrawCalls;
        output.EncodedInstances = encoded.EncodedInstances;
        output.InFlight = _pendingCount;
        if (capture) return Status::Ok;
        if (const auto* path = std::getenv("TYE_TEST_STAGE2_GRAPH_PASS_TRACE")) {
            if (auto* trace = std::fopen(path,"a")) {
                std::fprintf(trace,"%llu",static_cast<unsigned long long>(viewIdentity));
                for (unsigned i = 0; i < encoded.EncodedPassCount; ++i)
                    std::fprintf(trace," %u",encoded.EncodedPasses[i]);
                std::fputc('\n',trace);
                std::fclose(trace);
            }
        }
        if (const auto* path = std::getenv("TYE_TEST_STAGE2_SCENE_VIEW_TRACE")) {
            if (auto* trace = std::fopen(path, "a")) {
                std::fprintf(trace, "%llu %llu %zu %u\n",
                    static_cast<unsigned long long>(_presented),
                    static_cast<unsigned long long>(viewIdentity), view->Restrictions.size(),
                    encoded.EncodedInstances);
                std::fclose(trace);
            }
        }
        if (const auto* path = std::getenv("TYE_TEST_STAGE2_DRAW_TRACE")) {
            if (auto* trace = std::fopen(path, "a")) {
                std::fprintf(trace, "%llu %u %u\n", static_cast<unsigned long long>(_presented),
                    encoded.EncodedDrawCalls, encoded.EncodedInstances);
                std::fclose(trace);
            }
        }
        if (const auto* path = std::getenv("TYE_TEST_STAGE2_IMAGE_UPLOAD_TRACE")) {
            if (auto* trace = std::fopen(path, "a")) {
                std::fprintf(trace, "%llu %u\n", static_cast<unsigned long long>(_presented), _imageUploads);
                std::fclose(trace);
            }
        }
        _imageUploads = 0;
        return Status::Ok;
    } catch (...) { return Status::DeviceFailed; }
}

Status SceneRenderer::Drain() noexcept {
    std::lock_guard lock(_mutex);
    if (_mode == Mode::Diagnostic) return Status::Busy;
    while (_pendingCount) {
        const auto before = _pendingCount;
        Reap(true);
        if (_pendingCount == before) return Status::DeviceFailed;
    }
    Sweep();
    return _failed ? Status::DeviceFailed : Status::Ok;
}

bool SceneRenderer::PrepareQuiesce(abi::QuiesceTransactionHandle transaction) noexcept {
    std::lock_guard lock(_mutex);
    if (_quiescing) return transaction == _transaction;
    // The Host already retries busy World quiesce before destroying Static
    // launchers. Keep Prepare nonblocking; completion reaping is irreversible
    // housekeeping, while Abort restores admission and the prepared snapshot.
    Reap(false);
    if (!_backend.CanRetire()) return false;
    _quiescing = true;
    _transaction = transaction;
    return true;
}
bool SceneRenderer::CommitQuiesce(abi::QuiesceTransactionHandle transaction) noexcept {
    std::lock_guard lock(_mutex);
    if (!_quiescing || transaction != _transaction || !_backend.CanRetire() ||
        std::any_of(_preparedSources.begin(),_preparedSources.end(),[](const auto& value){return bool(value.Value);})) return false;
    Reap(false);
    _snapshot.clear();
    return true;
}
bool SceneRenderer::AbortQuiesce(abi::QuiesceTransactionHandle transaction) noexcept {
    std::array<std::shared_ptr<Source>,32> released;
    {std::lock_guard lock(_mutex);
    if (!_quiescing || transaction != _transaction) return false;
    for(std::size_t i=0;i<_preparedSources.size();++i){released[i]=std::move(_preparedSources[i].Value);_preparedSources[i]={};}
    _quiescing = false;_transaction = {};}
    return true;
}
} // namespace tye::render
