#include "MetalRenderer.hpp"

#include "../base/PassGraph.hpp"
#include "../base/SceneShaders.hpp"
#include "../../control/LightingValidation.hpp"
#include "../../control/UiDrawStorage.hpp"
#include <Render/include/Support/tye/render/ForwardGraph.hpp>
#include <Render/include/Support/tye/render/MaterialBinding.hpp>
#include <ModuleManager/include/Support/tye/module/Capability.hpp>

#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#import <QuartzCore/CATextLayer.h>
#import <QuartzCore/CATransaction.h>
#include <CommonCrypto/CommonDigest.h>

#include <pthread.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <atomic>
#include <unordered_map>
#include <unordered_set>
#include <tuple>
#include <new>
#include <numeric>
#include <string>
#include <time.h>
#include <vector>

namespace tye::render::metal {
namespace {

constexpr std::uint32_t MaxEncodedDraws = 16384;

struct TimingStamp final {
    std::chrono::steady_clock::time_point Wall{};
    std::uint64_t ThreadCpuNs = 0;
    bool CpuAvailable = false;
};

TimingStamp SampleTiming() noexcept {
    timespec cpu{};
    const auto available = clock_gettime(CLOCK_THREAD_CPUTIME_ID, &cpu) == 0;
    return {std::chrono::steady_clock::now(), available
        ? static_cast<std::uint64_t>(cpu.tv_sec) * 1000000000ULL +
          static_cast<std::uint64_t>(cpu.tv_nsec) : 0, available};
}

struct TimingBucket final {
    std::uint64_t Count = 0;
    std::uint64_t WallNs = 0;
    std::uint64_t ThreadCpuNs = 0;
    std::uint64_t MaxWallNs = 0;
    bool CpuClockOk = true;

    void Add(TimingStamp begin, TimingStamp end) noexcept {
        const auto wall = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                end.Wall - begin.Wall).count());
        const auto cpu = end.ThreadCpuNs >= begin.ThreadCpuNs
            ? end.ThreadCpuNs - begin.ThreadCpuNs : 0;
        ++Count;
        WallNs += wall;
        ThreadCpuNs += cpu;
        MaxWallNs = std::max(MaxWallNs, wall);
        CpuClockOk = CpuClockOk && begin.CpuAvailable && end.CpuAvailable;
    }

    void AddDeviceDuration(std::uint64_t elapsed) noexcept {
        ++Count;
        WallNs += elapsed;
        MaxWallNs = std::max(MaxWallNs, elapsed);
        CpuClockOk = false;
    }
};

struct TimingTotals final {
    TimingBucket All{};
    TimingBucket Steady{};

    void Add(TimingStamp begin, TimingStamp end, bool steady) noexcept {
        All.Add(begin, end);
        if (steady) Steady.Add(begin, end);
    }

    void AddDeviceDuration(std::uint64_t elapsed, bool steady) noexcept {
        All.AddDeviceDuration(elapsed);
        if (steady) Steady.AddDeviceDuration(elapsed);
    }
};

bool Unit(float value) noexcept { return std::isfinite(value) && value >= 0 && value <= 1; }

using ImageDigest=std::array<unsigned char,CC_SHA256_DIGEST_LENGTH>;
ImageDigest DigestImage(const ImageView& image) noexcept {
    CC_SHA256_CTX context;CC_SHA256_Init(&context);
    // Padding is not texture content. Equivalent rows with a different source
    // stride must still share one immutable image key.
    for(std::uint32_t y=0;y<image.Height;++y)
        CC_SHA256_Update(&context,image.Pixels+std::uint64_t{y}*image.RowBytes,
            static_cast<CC_LONG>(image.Width*4u));
    ImageDigest digest{};CC_SHA256_Final(digest.data(),&context);return digest;
}

struct InstanceGpu final {
    float ClipFromLocal[16];
    float WorldFromLocal[16]{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    std::uint32_t PaletteOffset = 0;
    std::uint32_t MaterialIndex = 0;
    std::uint32_t Padding[2]{};
};
static_assert(sizeof(InstanceGpu) == 144);
static_assert(sizeof(Vertex) == 64);
static_assert(sizeof(SkinInfluence) == 32);

struct BatchKey final {
    std::uint64_t Mesh = 0;
    std::array<std::uint64_t,TextureSlotCount> Images{};
    std::uint32_t Range = 0;
    std::uint32_t Mode = 0;
    BuiltinShader Shader = BuiltinShader::Unlit;
    AlphaMode Alpha = AlphaMode::Opaque;
    std::uint32_t DoubleSided = 1;
    std::uint32_t DrawLayers = 1;
    std::array<std::int8_t,MaxGpuPasses> Slots{};
    bool operator==(const BatchKey&) const noexcept = default;
};

struct ExpandedInstance final {
    BatchKey Key{};
    // Borrowed only until submit finishes packing this frame.
    const MaterialBinding* Material = nullptr;
    const DrawItem* Draw = nullptr;
    std::uint32_t MaterialSlot = 0;
    std::uint32_t PaletteOffset = 0;
    std::uint32_t Group = 0;
    const VisibilityBounds* Bounds = nullptr;
    const VisibilityBounds* LocalRange = nullptr;
    const PassOverrides* InstanceValues = nullptr;
};

struct PreparedBatch final {
    BatchKey Key{};
    std::uint32_t FirstInstance = 0;
    std::uint32_t InstanceCount = 0;
    VisibilityBounds Bounds{};
    bool OutsideMain = false;
};

bool Valid(const Vertex& vertex) noexcept {
    return std::isfinite(vertex.PositionX) && std::isfinite(vertex.PositionY) &&
        std::isfinite(vertex.PositionZ) && Unit(vertex.Red) &&
        Unit(vertex.Green) && Unit(vertex.Blue) && Unit(vertex.Alpha) &&
        std::isfinite(vertex.TexCoordU) && std::isfinite(vertex.TexCoordV) &&
        std::isfinite(vertex.NormalX) && std::isfinite(vertex.NormalY) && std::isfinite(vertex.NormalZ) &&
        std::isfinite(vertex.TangentX) && std::isfinite(vertex.TangentY) && std::isfinite(vertex.TangentZ) &&
        (vertex.TangentSign==1 || vertex.TangentSign==-1);
}

bool ValidMaterial(const MaterialBinding& material) noexcept {
    return ValidBinding(material);
}

struct LightGpu final { float PositionRange[4], DirectionKind[4], ColorIntensity[4], Spot[4]; };
struct LightingGpu final {
    float Top[4]{}, Horizon[4]{}, Ground[4]{}, Camera[4]{};
    float WorldFromClip[16]{};
    std::uint32_t Counts[4]{};
    LightGpu Lights[MaxLights]{};
    float ClipPlane[4]{};
    EnvironmentProbes Probes{};
    float SurfaceControls[4]{};
};
static_assert(sizeof(LightingGpu) == 3280 && sizeof(LightingGpu) <= 4096);
struct SceneViewGpu final {
    float ClipFromWorld[16]{};
    std::uint32_t Mode[4]{};
};
static_assert(sizeof(SceneViewGpu) == 80);

bool BuildReflectedView(const float (&plane)[4], const LightingGpu& scene,
                        SceneViewGpu& view, LightingGpu& reflected) noexcept {
    const auto norm = std::hypot(double{plane[0]},double{plane[1]},double{plane[2]});
    if (!std::isfinite(norm) || norm <= 0) return false;
    const double normal[]{plane[0]/norm,plane[1]/norm,plane[2]/norm};
    const double offset = plane[3]/norm;
    reflected = scene;
    // Multiply the inverse view-projection by the affine world reflection.
    for (unsigned c = 0; c < 4; ++c) {
        const auto* input = scene.WorldFromClip + c*4;
        const double distance = normal[0]*input[0] + normal[1]*input[1] +
            normal[2]*input[2] + offset*input[3];
        for (unsigned r = 0; r < 3; ++r)
            reflected.WorldFromClip[c*4+r] = static_cast<float>(input[r]-2.0*normal[r]*distance);
    }
    for (float component : reflected.WorldFromClip)
        if (!std::isfinite(component)) return false;
    if (!InvertClip(reflected.WorldFromClip,view.ClipFromWorld)) return false;
    const double eyeDistance = normal[0]*scene.Camera[0] + normal[1]*scene.Camera[1] +
        normal[2]*scene.Camera[2] + offset;
    const double side = eyeDistance < 0 ? -1.0 : 1.0;
    for (unsigned i = 0; i < 3; ++i) {
        reflected.Camera[i] = static_cast<float>(scene.Camera[i]-2.0*normal[i]*eyeDistance);
        if (!std::isfinite(reflected.Camera[i])) return false;
        reflected.ClipPlane[i] = static_cast<float>(normal[i]*side);
    }
    reflected.ClipPlane[3] = static_cast<float>(offset*side);
    view.Mode[0] = 1;
    reflected.Counts[1] = 1;
    return true;
}
struct MaterialGpu final {
    float BaseColor[4]{}, Emissive[4]{}, Surface[4]{}, Uv[4]{}, Controls[4]{};
    std::uint32_t Meta[4]{}, Channels[4]{};
};
static_assert(sizeof(MaterialGpu)==112);
MaterialGpu BuildMaterial(const MaterialBinding& m, const MaterialParameters& p) noexcept {
    MaterialGpu g{};
    std::copy_n(p.BaseColorFactor,4,g.BaseColor);std::copy_n(p.EmissiveFactor,3,g.Emissive);
    g.Surface[0]=p.Metallic;g.Surface[1]=p.Roughness;g.Surface[2]=p.Occlusion;g.Surface[3]=p.NormalScale;
    std::copy_n(p.UvScale,2,g.Uv);std::copy_n(p.UvOffset,2,g.Uv+2);g.Controls[0]=p.AlphaCutoff;
    g.Meta[0]=static_cast<std::uint32_t>(m.Shader);g.Meta[1]=static_cast<std::uint32_t>(m.Alpha);
    g.Meta[2]=m.DoubleSided;
    for(unsigned i=0;i<TextureSlotCount;++i)if(MaterialImage(m,i).Value)g.Meta[3]|=1u<<i;
    // All three linear scalar maps use the same UV transform and sampler.
    // Tag equal handles without changing the texture slots exposed to plugins.
    if (m.MetallicImage.Value && m.MetallicImage.Value==m.RoughnessImage.Value) g.Channels[3]|=1;
    if (m.OcclusionImage.Value && m.OcclusionImage.Value==m.MetallicImage.Value) g.Channels[3]|=2;
    else if (m.OcclusionImage.Value && m.OcclusionImage.Value==m.RoughnessImage.Value) g.Channels[3]|=4;
    g.Channels[0]=p.MetallicChannel;g.Channels[1]=p.RoughnessChannel;g.Channels[2]=p.OcclusionChannel;
    return g;
}
BatchKey BuildKey(const MaterialBinding& m) noexcept {
    BatchKey key{};key.Shader=m.Shader;key.Alpha=m.Alpha;key.DoubleSided=m.DoubleSided;
    for(unsigned i=0;i<TextureSlotCount;++i)key.Images[i]=MaterialImage(m,i).Value;
    return key;
}
struct ShadowGpu final { float Clip[16]{}; float Params[4]{}; std::uint32_t Meta[4]{}; };
static_assert(sizeof(ShadowGpu)==96);
float Linear(float value) noexcept {
    return value <= 0.04045f ? value / 12.92f : std::pow((value + 0.055f) / 1.055f, 2.4f);
}
LightingGpu BuildLighting(const Frame& frame) noexcept {
    LightingGpu gpu{};
    std::copy_n(frame.WorldFromClip, 16, gpu.WorldFromClip);
    std::copy_n(frame.CameraPosition, 3, gpu.Camera);
    if (!frame.Lighting) return gpu;
    const auto& source = *frame.Lighting;
    for (unsigned c = 0; c < 3; ++c) {
        gpu.Top[c] = Linear(source.Sky.SkyTop[c]);
        gpu.Horizon[c] = Linear(source.Sky.SkyHorizon[c]);
        gpu.Ground[c] = Linear(source.Sky.SkyGround[c]);
    }
    if (const auto* probes=ReadProbes(source)) gpu.Probes=*probes;
    gpu.Top[3] = source.Sky.Exposure;
    gpu.Horizon[3] = source.Sky.AmbientIntensity;
    gpu.Counts[0] = source.Count;
    for (unsigned i = 0; i < source.Count; ++i) {
        const auto& light = source.Lights[i]; auto& dest = gpu.Lights[i];
        const double length = std::sqrt(double(light.Direction[0])*light.Direction[0] +
            double(light.Direction[1])*light.Direction[1] + double(light.Direction[2])*light.Direction[2]);
        for (unsigned c = 0; c < 3; ++c) {
            dest.PositionRange[c] = light.Position[c];
            dest.DirectionKind[c] = static_cast<float>(light.Direction[c] / length);
            dest.ColorIntensity[c] = Linear(light.Color[c]);
        }
        dest.PositionRange[3] = light.Range;
        dest.DirectionKind[3] = static_cast<float>(light.Kind);
        dest.ColorIntensity[3] = light.Intensity;
        dest.Spot[0] = light.InnerCos; dest.Spot[1] = light.OuterCos; dest.Spot[2] = float(light.Enabled);
    }
    return gpu;
}

static std::uint64_t MipPixels(unsigned width,unsigned height) noexcept {
    std::uint64_t pixels=0;
    for(;;) {
        pixels+=std::uint64_t(width)*height;
        if(width==1 && height==1)return pixels;
        width=std::max(1u,width/2); height=std::max(1u,height/2);
    }
}
bool Valid(const ImageView& image, std::uint64_t& bytes) noexcept {
    if (image.StructSize != sizeof(ImageView) || !image.Identity || !image.Version ||
        !image.Width || !image.Height || image.Width > 16384 || image.Height > 16384 ||
        !image.Pixels || (image.Format!=ImageFormat::Rgba8Srgb && image.Format!=ImageFormat::Rgba8Linear)) return false;
    const auto rowBytes = std::uint64_t{image.Width} * 4;
    bytes = 4* MipPixels(image.Width,image.Height);
    return image.RowBytes >= rowBytes && bytes <= MaxResidentImageBytes;
}

bool Valid(const ResidentMeshView& mesh, std::uint64_t& bytes) noexcept {
    bytes = std::uint64_t{mesh.VertexCount} * sizeof(Vertex) +
        std::uint64_t{mesh.IndexCount} * sizeof(std::uint32_t) +
        std::uint64_t{mesh.DrawRangeCount} * sizeof(DrawRange) +
        std::uint64_t{mesh.Influences ? mesh.VertexCount : 0} * sizeof(SkinInfluence);
    if (mesh.StructSize != sizeof(ResidentMeshView) || !mesh.Identity ||
        !mesh.Version || !mesh.VertexCount || !mesh.Vertices ||
        !mesh.IndexCount || !mesh.Indices || mesh.IndexCount % 3 ||
        mesh.DrawRangeCount > MaxDrawRanges ||
        (mesh.DrawRangeCount && !mesh.DrawRanges) ||
        mesh.JointCount > MaxBonesPerInstance ||
        (mesh.Influences ? !mesh.JointCount : bool(mesh.JointCount)) ||
        bytes > MaxGeometryBytes) return false;
    for (std::uint32_t i = 0; i < mesh.VertexCount; ++i) {
        if (!Valid(mesh.Vertices[i])) return false;
        if (!mesh.Influences) continue;
        const auto& influence = mesh.Influences[i];
        for (std::uint32_t joint = 0; joint < 4; ++joint)
            if (!Unit(influence.Weight[joint]) ||
                (influence.Weight[joint] > 0 &&
                 influence.Joint[joint] >= mesh.JointCount)) return false;
    }
    for (std::uint32_t i = 0; i < mesh.IndexCount; ++i)
        if (mesh.Indices[i] >= mesh.VertexCount) return false;
    std::uint32_t next = 0;
    for (std::uint32_t i = 0; i < mesh.DrawRangeCount; ++i) {
        const auto& range = mesh.DrawRanges[i];
        if (range.FirstIndex != next || !range.IndexCount ||
            range.IndexCount % 3 || range.IndexCount > mesh.IndexCount - next ||
            range.MaterialIndex >= MaxMaterials) return false;
        next += range.IndexCount;
    }
    return !mesh.DrawRangeCount || next == mesh.IndexCount;
}

bool Valid(const Frame& frame) noexcept {
    if(frame.StructSize!=sizeof(frame) || (frame.Ui && !ValidUiDrawData(*frame.Ui)))return false;
    if (frame.Lighting && !ValidLighting(*frame.Lighting)) return false;
    if (frame.Shadow) {
        const auto& s=*frame.Shadow;
        float inverse[16]{};
        if (s.StructSize!=sizeof(s) || s.Enabled>1 || !std::isfinite(s.DepthBias) ||
            s.DepthBias<0 || s.DepthBias>0.05f || !std::isfinite(s.NormalBias) ||
            s.NormalBias<0 || s.NormalBias>1 || !InvertClip(s.ClipFromWorld,inverse) ||
            (s.Enabled && (!frame.Lighting || s.LightIndex>=frame.Lighting->Count ||
             frame.Lighting->Lights[s.LightIndex].Kind!=LightKind::Directional ||
             !frame.Lighting->Lights[s.LightIndex].Enabled))) return false;
    }
    for (float value : frame.WorldFromClip) if (!std::isfinite(value)) return false;
    for (float value : frame.CameraPosition) if (!std::isfinite(value)) return false;
    const auto& surface = frame.Target;
    if (frame.StructSize != sizeof(Frame) || surface.StructSize != sizeof(Surface) ||
        !surface.Identity || !surface.Version || !surface.Width || !surface.Height ||
        surface.Width > 16384 || surface.Height > 16384 ||
        !Unit(frame.ClearRed) || !Unit(frame.ClearGreen) ||
        !Unit(frame.ClearBlue) || !Unit(frame.ClearAlpha)) return false;
    if (surface.Kind == TargetKind::MacOSLayer && !surface.NativeSurface) return false;
    if (surface.Kind == TargetKind::OffscreenRgba8 && surface.NativeSurface) return false;
    if (surface.Kind != TargetKind::MacOSLayer &&
        surface.Kind != TargetKind::OffscreenRgba8) return false;
    if (frame.ShadowDrawCount > MaxDrawItems || bool(frame.ShadowDrawCount)!=bool(frame.ShadowDraws) ||
        frame.ReflectionDrawCount > MaxDrawItems ||
        bool(frame.ReflectionDrawCount)!=bool(frame.ReflectionDraws)) return false;
    if (frame.DrawCount > MaxDrawItems ||
        (frame.DrawCount && !frame.Draws) ||
        (!frame.DrawCount && frame.Draws)) return false;
    std::uint64_t instanceBytes = 0;
    const auto validateDraws = [&](const DrawItem* draws, std::uint32_t count) {
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto& draw = draws[i];
        if (draw.StructSize != sizeof(DrawItem) || !draw.Mesh.Value ||
            draw.MaterialCount > MaxMaterials ||
            (draw.MaterialCount && !draw.Materials) ||
            (!draw.MaterialCount && draw.Materials) ||
            draw.BoneCount > MaxBonesPerInstance ||
            (draw.BoneCount && !draw.BonePalette) ||
            (!draw.BoneCount && draw.BonePalette)) return false;
        if(draw.OverrideCount>draw.MaterialCount || bool(draw.OverrideCount)!=bool(draw.Overrides))return false;
        for(unsigned o=0;o<draw.OverrideCount;++o) {
            auto p=MaterialParameters{};
            if(draw.Overrides[o].MaterialIndex>=draw.MaterialCount || !ApplyOverride(p,draw.Overrides[o]))return false;
            for(unsigned j=0;j<o;++j)if(draw.Overrides[j].MaterialIndex==draw.Overrides[o].MaterialIndex)return false;
        }
        for (float value : draw.ClipFromLocal)
            if (!std::isfinite(value)) return false;
        for (float value : draw.WorldFromLocal)
            if (!std::isfinite(value)) return false;
        for (std::uint32_t material = 0; material < draw.MaterialCount; ++material)
            if (!ValidMaterial(draw.Materials[material])) return false;
        instanceBytes += sizeof(InstanceGpu) +
            std::uint64_t{draw.BoneCount} * 16 * sizeof(float) +
            std::uint64_t{draw.MaterialCount} * sizeof(MaterialBinding);
        if (instanceBytes > MaxFrameInstanceBytes) return false;
        for (std::uint32_t bone = 0; bone < draw.BoneCount * 16; ++bone)
            if (!std::isfinite(draw.BonePalette[bone])) return false;
    }
        return true;
    };
    const auto distinct = [](const DrawItem* a, std::uint32_t ac, const DrawItem* b, std::uint32_t bc) {
        return a && (a != b || ac != bc);
    };
    if (!validateDraws(frame.Draws,frame.DrawCount) ||
        (distinct(frame.ShadowDraws,frame.ShadowDrawCount,frame.Draws,frame.DrawCount) &&
            !validateDraws(frame.ShadowDraws,frame.ShadowDrawCount)) ||
        (distinct(frame.ReflectionDraws,frame.ReflectionDrawCount,frame.Draws,frame.DrawCount) &&
            distinct(frame.ReflectionDraws,frame.ReflectionDrawCount,frame.ShadowDraws,frame.ShadowDrawCount) &&
            !validateDraws(frame.ReflectionDraws,frame.ReflectionDrawCount))) return false;
    if (!frame.Geometry) return true;
    const auto& geometry = *frame.Geometry;
    const std::uint64_t bytes = std::uint64_t{geometry.VertexCount} * sizeof(Vertex) +
        std::uint64_t{geometry.IndexCount} * sizeof(std::uint32_t) +
        std::uint64_t{geometry.DrawRangeCount} * sizeof(DrawRange) +
        std::uint64_t{geometry.MaterialCount} * sizeof(MaterialBinding);
    if (geometry.StructSize != sizeof(MeshView) || !geometry.Identity ||
        !geometry.Version || !geometry.VertexCount || !geometry.Vertices ||
        !geometry.IndexCount || !geometry.Indices || geometry.IndexCount % 3 ||
        geometry.DrawRangeCount > MaxDrawRanges || geometry.MaterialCount > MaxMaterials ||
        (geometry.DrawRangeCount && (!geometry.DrawRanges || !geometry.MaterialCount ||
                                     !geometry.Materials)) ||
        (!geometry.DrawRangeCount && geometry.MaterialCount) ||
        bytes > MaxGeometryBytes) return false;
    for (float entry : geometry.ClipFromLocal)
        if (!std::isfinite(entry)) return false;
    for (std::uint32_t i = 0; i < geometry.VertexCount; ++i) {
        const auto& vertex = geometry.Vertices[i];
        if (!Valid(vertex)) return false;
    }
    for (std::uint32_t i = 0; i < geometry.IndexCount; ++i)
        if (geometry.Indices[i] >= geometry.VertexCount) return false;
    for (std::uint32_t i = 0; i < geometry.MaterialCount; ++i)
        if (!ValidMaterial(geometry.Materials[i])) return false;
    std::uint32_t next = 0;
    for (std::uint32_t i = 0; i < geometry.DrawRangeCount; ++i) {
        const auto& range = geometry.DrawRanges[i];
        if (range.FirstIndex != next || !range.IndexCount || range.IndexCount % 3 ||
            range.IndexCount > geometry.IndexCount - next ||
            range.MaterialIndex >= geometry.MaterialCount) return false;
        next += range.IndexCount;
    }
    if (geometry.DrawRangeCount && next != geometry.IndexCount) return false;
    return true;
}


void ReleaseObject(id object) noexcept { if (object) [object release]; }

} // namespace

// All slot selection and publication runs under SharedDevice::Mutex. Metal
// retains encoded resources. One ordered device queue means the latest read
// fence also covers all earlier reads of that physical slot.
struct BufferExchange {
    struct Slot {
        id<MTLBuffer> Data=nil;
        id<MTLCommandBuffer> Fence=nil;
        bool Writing=false;
        std::uint64_t Serial=0;
        std::weak_ptr<int> Producer;
        ~Slot() { ReleaseObject(Fence);ReleaseObject(Data); }
        void Record(id<MTLCommandBuffer> command,bool writing,std::uint64_t serial,
                    const std::shared_ptr<int>& owner) {
            ReleaseObject(Fence);
            Fence=[command retain];Writing=writing;Serial=serial;Producer=owner;
        }
    };
    std::array<Slot,3> Slots{};
    std::weak_ptr<int> Owner;
    std::uint32_t Elements=0,Stride=0,Count=0,Front=0;
    std::uint64_t Serial=0,Version=0;
    bool Cleared=true;
    bool Allocate(id<MTLDevice> device) {
        if (Count>=Slots.size()) return false;
        auto data=[device newBufferWithLength:std::uint64_t{Elements}*Stride options:MTLResourceStorageModeShared];
        if (!data) return false;
        std::memset(data.contents,0,data.length);
        Slots[Count++].Data=data;
        return true;
    }
    void Poll() {
        for (unsigned i=0;i<Count;++i) {
            auto& s=Slots[i];
            if (!s.Fence) continue;
            const auto status=s.Fence.status;
            if (status!=MTLCommandBufferStatusCompleted && status!=MTLCommandBufferStatusError) continue;
            if (s.Writing && status==MTLCommandBufferStatusCompleted && !s.Producer.expired() &&
                s.Producer.lock()==Owner.lock() && s.Serial>Version) {
                Front=i;Version=s.Serial;Cleared=false;
            }
            ReleaseObject(s.Fence);s.Fence=nil;s.Writing=false;
        }
    }
    int Available(id<MTLDevice> device,BufferPressure mode) {
        Poll();
        for (unsigned i=0;i<Count;++i) if (i!=Front && !Slots[i].Fence) return int(i);
        if (mode==BufferPressure::Expand && Allocate(device)) return int(Count-1);
        if (mode==BufferPressure::Wait) {
            for (unsigned i=0;i<Count;++i) if (Slots[i].Fence) [Slots[i].Fence waitUntilCompleted];
            Poll();
            for (unsigned i=0;i<Count;++i) if (i!=Front && !Slots[i].Fence) return int(i);
        }
        return -1;
    }
};

struct SharedDevice::Impl final {
    std::map<std::pair<std::uint64_t,std::uint64_t>,std::weak_ptr<BufferExchange>> Exchanges;
    struct ResidentImage final {
        ImageHandle Handle{};
        std::uint64_t Identity = 0;
        std::uint64_t Version = 0;
        std::uint64_t Bytes = 0;
        id<MTLTexture> Texture = nil;
        tye::module::ClientRetirementToken* Owner = nullptr;
        std::uint64_t ResourceNamespace = 0, Domain = 0;
        std::uint32_t References = 0, InFlight = 0;
        ImageFormat Format = ImageFormat::Rgba8Srgb;
        ImageDigest Digest{};
    };

    struct ResidentMesh final {
        MeshHandle Handle{};
        std::uint64_t Identity = 0;
        std::uint64_t Version = 0;
        std::uint64_t Bytes = 0;
        id<MTLBuffer> Vertices = nil;
        id<MTLBuffer> Indices = nil;
        id<MTLBuffer> Influences = nil;
        std::vector<DrawRange> Ranges;
        std::vector<VisibilityBounds> RangeBounds;
        std::uint32_t IndexCount = 0;
        std::uint32_t JointCount = 0;
        tye::module::ClientRetirementToken* Owner = nullptr;
        std::uint64_t ResourceNamespace = 0, Domain = 0;
        std::uint32_t References = 0, InFlight = 0;
    };

    std::mutex Mutex;
    id<MTLDevice> Device = nil;
    id<MTLCommandQueue> Queue = nil;
    id<MTLLibrary> Library = nil;
    id<MTLRenderPipelineState> Pipelines[6][2][3][2]{};
    id<MTLRenderPipelineState> ShadowPipelines[2][3]{};
    id<MTLRenderPipelineState> SkyPipelines[6]{};
    id<MTLRenderPipelineState> UiPipelines[2]{};
    id<MTLDepthStencilState> DepthState = nil;
    id<MTLDepthStencilState> ReadOnlyDepthState = nil;
    std::uint64_t NextSequence = 1;
    std::uint64_t NextImageHandle = 1, NextMeshHandle = 1;
    std::uint64_t ResidentImageBytes = 0, ResidentMeshBytes = 0;
    std::uint64_t MeshUploads = 0, ImageUploads = 0;
    std::uint64_t MeshCacheHits = 0, ImageCacheHits = 0;
    std::vector<ResidentImage> Images;
    std::vector<ResidentMesh> Meshes;
    bool Unavailable = false;

    Impl() {
        Device = MTLCreateSystemDefaultDevice();
        if (!Device) {
            std::fprintf(stderr, "Render Metal system device unavailable\n");
            Unavailable = true; return;
        }
        Queue = [Device newCommandQueue];
        if (!Queue) {
            std::fprintf(stderr, "Render Metal command queue unavailable\n");
            Unavailable = true; return;
        }
        NSString* source = [NSString stringWithUTF8String:SceneShaders];
        NSError* error = nil;
        Library = [Device newLibraryWithSource:source options:nil error:&error];
        if (!Library) {
            std::fprintf(stderr, "Render Metal shader library: %s\n",
                [[error description] UTF8String]);
            Unavailable = true;
        }
        MTLDepthStencilDescriptor* depth = [[MTLDepthStencilDescriptor alloc] init];
        depth.depthCompareFunction = MTLCompareFunctionLess;
        depth.depthWriteEnabled = YES;
        DepthState = [Device newDepthStencilStateWithDescriptor:depth];
        depth.depthWriteEnabled = NO;
        ReadOnlyDepthState = [Device newDepthStencilStateWithDescriptor:depth];
        ReleaseObject(depth);
        if (!DepthState || !ReadOnlyDepthState) {
            std::fprintf(stderr, "Render Metal depth state unavailable\n");
            Unavailable = true;
        }
    }

    ~Impl() {
        for (auto& image : Images) {
            ReleaseObject(image.Texture);
            tye::module::ReleaseClientRetirementToken(image.Owner);
        }
        for (auto& mesh : Meshes) {
            ReleaseObject(mesh.Vertices);
            ReleaseObject(mesh.Indices);
            ReleaseObject(mesh.Influences);
            tye::module::ReleaseClientRetirementToken(mesh.Owner);
        }
        ReleaseObject(DepthState);
        ReleaseObject(ReadOnlyDepthState);
        for (auto& pipeline : SkyPipelines) ReleaseObject(pipeline);
        for (auto& pipeline : UiPipelines) ReleaseObject(pipeline);
        for (auto& byFormat : Pipelines)
            for (auto& byTexture : byFormat)
                for (auto& byMode : byTexture)
                    for (auto& pipeline : byMode) ReleaseObject(pipeline);
        for (auto& bySkin:ShadowPipelines) for(auto& p:bySkin) ReleaseObject(p);
        ReleaseObject(Library);
        ReleaseObject(Queue);
        ReleaseObject(Device);
    }

};

SharedDevice::SharedDevice() : _impl(std::make_shared<Impl>()) {}
SharedDevice::~SharedDevice() = default;

namespace {
constexpr std::array ColorFormats{
    MTLPixelFormatRGBA8Unorm, MTLPixelFormatBGRA8Unorm,
    MTLPixelFormatRGBA16Float, MTLPixelFormatR32Float};

std::size_t ColorFormatIndex(MTLPixelFormat format) noexcept {
    return static_cast<std::size_t>(std::find(ColorFormats.begin(), ColorFormats.end(), format) -
        ColorFormats.begin());
}

MTLPixelFormat TextureFormat(GpuFormat format, MTLPixelFormat target) noexcept {
    switch (format) {
        case GpuFormat::Depth32: return MTLPixelFormatDepth32Float;
        case GpuFormat::Rgba16Float: return MTLPixelFormatRGBA16Float;
        case GpuFormat::R32Float: return MTLPixelFormatR32Float;
        case GpuFormat::Color8:
        case GpuFormat::TargetColor: return target;
    }
    return MTLPixelFormatInvalid;
}

std::uint32_t TextureExtent(std::uint32_t fixed, std::uint32_t target,
                            std::uint32_t divisor) noexcept {
    return fixed ? fixed : (target + divisor - 1) / divisor;
}

struct FullscreenFrameGpu final {
    float WorldFromClip[16]{};
    float CameraPosition[4]{};
    float OutputSize[4]{};
    float PreviousClipFromWorld[16]{};
    float ShadowClipFromWorld[16]{};
    float SunDirection[4]{}; // xyz toward light, w valid
    float SunRadiance[4]{}; // linear RGB, w shadow valid
    float Temporal[4]{}; // elapsed seconds, delta seconds, previous camera valid, previous textures valid
};
static_assert(sizeof(FullscreenFrameGpu) == 272);

struct GraphCameraHistory final {
    std::uint64_t Target = 0;
    std::uint32_t Width = 0, Height = 0;
    TargetKind Kind = TargetKind::OffscreenRgba8;
    std::array<float,16> ClipFromWorld{};
    std::chrono::steady_clock::time_point Last{};
    double Elapsed = 0;
};

struct TextureHistory final {
    std::array<std::array<id<MTLTexture>, 2>, MaxGpuResources> Pairs{};
    std::uint64_t Target = 0;
    std::uint32_t Width = 0, Height = 0, Current = 0;
    TargetKind Kind = TargetKind::OffscreenRgba8;
    bool Initialized = false;

    ~TextureHistory() {
        for (const auto& pair : Pairs)
            for (auto texture : pair) ReleaseObject(texture);
    }
};
struct RetainedOutputs final {
    std::array<id<MTLTexture>,MaxGpuResources> Textures{};
    std::array<id<MTLBuffer>,MaxGpuBuffers> Buffers{};
    std::array<std::uint64_t,MaxGpuPasses> Applied{};
    std::array<float,4> ClearColor{};
    Renderer::InputRevisions Inputs{};
    DirectionalShadow Shadow{};
    std::uint64_t Target = 0;
    std::uint32_t Width = 0, Height = 0;
    TargetKind Kind = TargetKind::OffscreenRgba8;
    bool Initialized = false;

    ~RetainedOutputs() {
        for (auto texture : Textures) ReleaseObject(texture);
        for (auto buffer : Buffers) ReleaseObject(buffer);
    }
};
} // namespace

struct MetalGpuPlan final {
    CompiledGpuGraph Graph;
    std::uint32_t ProbeLayers=0;
    std::array<std::shared_ptr<BufferExchange>,MaxGpuBuffers> Exchanges{};
    struct ProgramKey final {
        std::uint32_t Shader, Count, DepthMask;
        GpuOperation Operation;
        GpuMeshBlend Blend;
        std::uint32_t BufferCount, BufferWriteMask, Samples;
        auto operator<=>(const ProgramKey&) const = default;
    };
    using FormatPipelines = std::array<std::array<id<MTLRenderPipelineState>,2>, ColorFormats.size()>;
    struct GraphicsProgram final {
        FormatPipelines Formats{};
        bool Deforms = false;
    };
    std::map<ProgramKey, GraphicsProgram> Programs;
    std::map<std::uint32_t, const GraphicsProgram*> ProgrammablePasses;
    std::map<std::uint32_t, std::array<const GraphicsProgram*,MaxMeshMaterialSlots>> RoutedMeshPasses;
    std::map<ProgramKey, id<MTLComputePipelineState>> ComputePrograms;
    std::map<std::uint32_t, const id<MTLComputePipelineState>*> ComputePasses;
    struct NativeBinding final {
        CapabilityLeaseData Lease;
        const NativeGpuPassApi* Api = nullptr;
    };
    std::map<std::uint32_t, NativeBinding> NativePasses;
    id<MTLSamplerState> OfflineSampler = nil;
    // Mutable attachment state belongs to this renderer's specific view plan.
    // Submit and retirement serialize on the renderer mutex.
    mutable std::shared_ptr<TextureHistory> History;
    mutable std::shared_ptr<RetainedOutputs> Retained;
    mutable std::array<std::uint64_t,MaxGpuPasses> Requested{};
    mutable std::array<std::vector<unsigned char>,MaxGpuPasses> Uploads{};
    std::uint64_t Generation = 0;
    mutable GraphCameraHistory CameraHistory{};
    bool UsesHistory = false;
    bool UsesFrameConstants = false;
    bool UsesVertexDeformation = false;

    // Resolve authored IDs once. Small IDs are common, but sparse and
    // non-contiguous IDs remain valid and keep the same lookup semantics.
    std::array<unsigned, MaxGpuResources+1> TextureSlots{};
    std::array<unsigned, MaxGpuBuffers+1> BufferSlots{};
    std::array<bool, MaxGpuResources> MirrorMips{};
    std::uint64_t ShadowMask=0, ReflectionMask=0;
    std::uint32_t BlendedLayers=0, TargetId=0;
    bool CopiesTarget=false;

    unsigned TextureSlot(std::uint32_t id) const noexcept {
        if (id < TextureSlots.size()) return TextureSlots[id];
        for (unsigned i=0;i<Graph.Resources.size();++i)
            if (Graph.Resources[i].Id==id) return i;
        return MaxGpuResources;
    }
    unsigned BufferSlot(std::uint32_t id) const noexcept {
        if (id < BufferSlots.size()) return BufferSlots[id];
        for (unsigned i=0;i<Graph.Buffers.size();++i)
            if (Graph.Buffers[i].Id==id) return i;
        return MaxGpuBuffers;
    }
    void IndexGraph() noexcept {
        TextureSlots.fill(MaxGpuResources);
        BufferSlots.fill(MaxGpuBuffers);
        for (unsigned i=0;i<Graph.Resources.size();++i) {
            const auto id=Graph.Resources[i].Id;
            if (id<TextureSlots.size()) TextureSlots[id]=i;
            if (Graph.Resources[i].Format==GpuFormat::TargetColor) TargetId=id;
        }
        for (unsigned i=0;i<Graph.Buffers.size();++i) {
            const auto id=Graph.Buffers[i].Id;
            if (id<BufferSlots.size()) BufferSlots[id]=i;
        }
        for (unsigned i=0;i<Graph.Passes.size();++i) {
            const auto& p=Graph.Passes[i];
            if (p.Operation==GpuOperation::Copy && (p.Color==TargetId || p.Source==TargetId))
                CopiesTarget=true;
            if (p.Operation==GpuOperation::DirectionalShadow) ShadowMask|=1ULL<<i;
            if (p.Operation==GpuOperation::PlanarReflection) {
                ReflectionMask|=1ULL<<i;
                const auto slot=TextureSlot(p.Color);
                const auto& r=Graph.Resources[slot];
                MirrorMips[slot]=(r.Storage==GpuStorage::Frame || r.Storage==GpuStorage::Retained) &&
                                 r.Format==GpuFormat::Rgba16Float;
            }
            if (p.Operation==GpuOperation::MeshGraph && p.MeshBlend!=GpuMeshBlend::Opaque)
                BlendedLayers |= p.DrawLayers ? p.DrawLayers : UINT32_MAX;
        }
    }
    unsigned Samples(std::uint32_t id) const noexcept {
        const auto i=TextureSlot(id);
        return i!=MaxGpuResources && Graph.Resources[i].Storage==GpuStorage::FrameMsaa2 ? 2 : 1;
    }
    GpuFormat FormatOf(std::uint32_t id) const noexcept {
        const auto i=TextureSlot(id);
        return i==MaxGpuResources ? GpuFormat::TargetColor : Graph.Resources[i].Format;
    }

    ~MetalGpuPlan() {
        ReleaseObject(OfflineSampler);
        for (const auto& entry : ComputePrograms) ReleaseObject(entry.second);
        for (const auto& entry : Programs)
            for (const auto& modes : entry.second.Formats)
                for (auto pipeline : modes) ReleaseObject(pipeline);
    }

    bool PrepareProgrammablePipelines(id<MTLDevice> device) {
        @autoreleasepool {
            std::map<ProgramKey, std::array<bool, ColorFormats.size()>> requiredFormats;
            for (const auto& pass : Graph.Passes) {
                const auto add = [&](std::uint32_t shader) -> const GraphicsProgram* {
                    ProgramKey key{shader,pass.TextureInputCount,0,pass.Operation,pass.MeshBlend,
                               pass.BufferCount,pass.BufferWriteMask,Samples(pass.Color)};
                for (std::uint32_t i = 0; i < key.Count; ++i) {
                    if (FormatOf(pass.TextureInputs[i]) == GpuFormat::Depth32)
                        key.DepthMask |= 1u << i;
                }
                auto& needed = requiredFormats[key];
                if (pass.Operation == GpuOperation::Compute) {
                    ComputePasses.emplace(pass.Id, &ComputePrograms[key]);
                    return nullptr;
                }
                const auto color = FormatOf(pass.Color);
                if (color == GpuFormat::TargetColor || color == GpuFormat::Color8)
                    needed[0] = needed[1] = true;
                else
                    needed[ColorFormatIndex(TextureFormat(color, MTLPixelFormatRGBA8Unorm))] = true;
                auto& program = Programs[key];
                program.Deforms = Graph.Shaders.at(shader).Format == GpuProgramFormat::MetalMeshDeformationV1;
                UsesVertexDeformation |= program.Deforms;
                return &program;
                };
                if (pass.MeshTag) {
                    auto& slots = RoutedMeshPasses[pass.Id];
                    for (std::uint32_t i = 0; i < pass.MeshMaterialCount; ++i)
                        if (pass.MeshMaterials[i].Shader)
                            slots[i] = add(pass.MeshMaterials[i].Shader);
                } else if (pass.Shader) {
                    if (const auto* pipeline = add(pass.Shader)) ProgrammablePasses.emplace(pass.Id,pipeline);
                }
            }
            for (const auto& [key, needed] : requiredFormats) {
                const bool mesh = key.Operation == GpuOperation::MeshGraph;
                const bool compute = key.Operation == GpuOperation::Compute;
                const auto& program = Graph.Shaders.at(key.Shader);
                const bool offline = program.Format == GpuProgramFormat::MetalFullscreenLibrary;
                const bool deforms = program.Format == GpuProgramFormat::MetalMeshDeformationV1;
                std::string source = mesh ? SceneShaders : "#include <metal_stdlib>\nusing namespace metal;\n";
                source += R"msl(
struct TyeFullscreenFrame {
    float4x4 WorldFromClip;
    float4 CameraPosition;
    float4 OutputSize;
    float4x4 PreviousClipFromWorld;
    float4x4 ShadowClipFromWorld;
    float4 SunDirection;
    float4 SunRadiance;
    float4 Temporal;
};
)msl";
                if (deforms) {
                    source += "struct TyeMeshVertex { float3 World, Normal; float2 UV; };\n";
                }
                if (mesh) {
                    source += R"msl(
struct TyeMeshSurface {
    float3 World, Normal;
    float2 UV;
    float4 BaseColor;
    float3 Emissive;
    float4 MaterialValues;
    float2 ScreenUV;
    float3 EnvironmentDiffuse, EnvironmentSpecular;
    float LocalProbeWeight;
};
)msl";
                } else if (!compute) {
                    source += offline ? R"msl(
struct TyeOfflineVertex {
    float4 position [[position]];
    float2 uv [[user(locn0)]];
};
vertex TyeOfflineVertex tye_graph_fullscreen_vertex(uint vertexId [[vertex_id]]) {
    const float2 uv = float2((vertexId << 1) & 2, vertexId & 2);
    return {float4(2 * uv.x - 1, 1 - 2 * uv.y, 0, 1), uv};
}
)msl" : R"msl(
struct TyeFullscreenVertex {
    float4 position [[position]];
    float2 uv;
};
vertex TyeFullscreenVertex tye_graph_fullscreen_vertex(uint vertexId [[vertex_id]]) {
    const float2 uv = float2((vertexId << 1) & 2, vertexId & 2);
    return {float4(2 * uv.x - 1, 1 - 2 * uv.y, 0, 1), uv};
}
)msl";
                }
                if (!offline) source += program.Bytes;
                if (deforms) {
                    std::string bindings;
                    std::string args;
                    for (std::uint32_t slot = 0; slot < key.Count; ++slot) {
                        const auto name = "input" + std::to_string(slot);
                        const auto* type = (key.DepthMask & (1u << slot)) ? "depth2d" : "texture2d";
                        bindings += ", " + std::string(type) + "<float> " + name +
                            " [[texture(" + std::to_string(slot+8u) + ")]]";
                        args += ", " + name;
                    }
                    for (std::uint32_t slot = 0; slot < key.BufferCount; ++slot) {
                        const auto name = "data" + std::to_string(slot);
                        bindings += ", device const uint* " + name +
                            " [[buffer(" + std::to_string(slot+8u) + ")]]";
                        args += ", " + name;
                    }
                    for (const bool skinned : {false,true}) {
                        source += skinned ? "\nvertex O tye_deformed_skinned(" : "\nvertex O tye_deformed_rigid(";
                        source += R"msl(
    uint i [[vertex_id]], uint instance [[instance_id]],
    const device V* v [[buffer(0)]], const device Inst* inst [[buffer(1)]],
    constant SceneView& view [[buffer(5)]], constant TyeFullscreenFrame& frame [[buffer(6)]],
    const device float4* passValues [[buffer(7)]], constant uint& indexed [[buffer(4)]]
)msl";
                        if (skinned) source += R"msl(, const device float4x4* bones [[buffer(2)]],
    const device S* skin [[buffer(3)]])msl";
                        source += bindings + ") {\n";
                        source += skinned ? "    O out = SkinnedVertex(i,instance,v,inst,bones,skin,view);\n" :
                                            "    O out = RigidVertex(i,instance,v,inst,view);\n";
                        source +=
                            "    TyeMeshVertex point{out.world,out.normal,out.uv};\n"
                            "    tye_mesh_deform(point,frame,passValues[indexed ? out.materialIndex : 0]" + args + ");\n"
                            "    out.position += view.clip * float4(point.World-out.world,0);\n"
                            "    out.world = point.World;\n"
                            "    out.normal = point.Normal;\n"
                            "    return out;\n}\n";
                    }
                }
                if (key.Operation != GpuOperation::Fullscreen) {
                    if (compute) {
                        source += R"msl(
kernel void tye_graph_compute(uint index [[thread_position_in_grid]],
    constant float4& parameters [[buffer(0)]], constant TyeFullscreenFrame& frame [[buffer(1)]]
)msl";
                    } else if (mesh) {
                        source += R"msl(
fragment float4 tye_graph_mesh_fragment(SURFACE_INPUTS,
    const device float4* passValues [[buffer(0)]], constant TyeFullscreenFrame& frame [[buffer(4)]],
    constant uint2& mode [[buffer(5)]]
)msl";
                    } else {
                        source += R"msl(
fragment float4 tye_graph_fullscreen_fragment(TyeFullscreenVertex input [[stage_in]],
    constant float4& parameters [[buffer(0)]], constant TyeFullscreenFrame& frame [[buffer(1)]]
)msl";
                    }
                    std::string inputs;
                    for (std::uint32_t slot = 0; slot < key.Count; ++slot) {
                        const auto slotName = std::to_string(slot);
                        const auto kind = (key.DepthMask & (1u << slot)) ? "depth2d" : "texture2d";
                        source += ", " + std::string(kind) + "<float> input" + slotName +
                            " [[texture(" + std::to_string(slot + (mesh ? 8u : 0u)) + ")]]";
                        inputs += ", input" + slotName;
                    }
                    for (std::uint32_t slot = 0; slot < key.BufferCount; ++slot) {
                        const auto name = std::to_string(slot);
                        source += (key.BufferWriteMask & (1u << slot)) ? ", device uint* data" :
                                                                        ", device const uint* data";
                        source += name + " [[buffer(" + std::to_string(slot+8u) + ")]]";
                        inputs += ", data" + name;
                    }
                    if (compute) {
                        source += ") { tye_compute_graph(index, frame, parameters" + inputs + "); }\n";
                    } else if (mesh) {
                        source += R"msl() {
    Material mat = materials[in.materialIndex];
    float4 parameters=passValues[mode.y ? in.materialIndex : 0];
    if (!mode.x) {
        mat.baseColor = float4(1);
        mat.emissive = float4(0);
        mat.surface = float4(0,0.6,1,1);
        mat.uv = float4(1,1,0,0);
        mat.meta = uint4(0,0,1,0);
    }
    constexpr sampler sampling(filter::linear,mip_filter::linear,max_anisotropy(8),address::repeat);
    const float2 uv = MaterialUv(in,mat);
#ifdef TYE_USE_MODEL_MAPS
    // The graph interprets the raw maps itself. Keep untextured material factors.
    mat.meta.w = 0;
#endif
    TyeMeshSurface surface;
    surface.World = in.world;
    surface.UV = uv;
    surface.BaseColor = float4(Decode(in.color.rgb),in.color.a) * mat.baseColor;
    if (mat.meta.w & 1) surface.BaseColor *= base.sample(sampling,uv);
    if (mat.meta.y == 1 && surface.BaseColor.a < mat.controls.x) discard_fragment();
    surface.MaterialValues = MaterialSurface(mat,uv,metals,roughs,aos);
    surface.Normal = SurfaceNormal(in,env.camera.xyz-in.world);
    if (mat.meta.z && !front && dot(in.normal,in.normal) > 1e-12) surface.Normal = -surface.Normal;
    if (mat.meta.w & 2) surface.Normal = MappedNormal(in,surface.Normal,normals.sample(sampling,uv).xyz,mat.surface.w);
    surface.Emissive = mat.emissive.xyz;
    if (mat.meta.w & 32) surface.Emissive *= emissives.sample(sampling,uv).rgb;
    auto indirect=SampleEnvironment(in.world,surface.Normal,SafeNormal(env.camera.xyz-in.world,surface.Normal),
                                    saturate(surface.MaterialValues.y),env,volumes);
    surface.EnvironmentDiffuse=indirect.diffuse;
    surface.EnvironmentSpecular=indirect.specular;
    surface.LocalProbeWeight=indirect.coverage;
    surface.ScreenUV = in.position.xy * frame.OutputSize.zw;
    return tye_mesh_graph(surface,frame,parameters)msl";
                        source += inputs + R"msl(
#ifdef TYE_USE_MODEL_MAPS
        ,base,normals,metals,roughs,aos,emissives
#endif
    ); }
)msl";
                    } else {
                        source += ") { return tye_fullscreen_graph(input.uv, frame, parameters" +
                            inputs + "); }\n";
                    }
                } else if (!offline) {
                    source += R"msl(
fragment float4 tye_graph_fullscreen_fragment(TyeFullscreenVertex input [[stage_in]],
    texture2d<float> source [[texture(0)]], constant float4& parameters [[buffer(0)]]) {
    return tye_fullscreen(input.uv, source, parameters);
}
)msl";
                }
                auto* text = [[NSString alloc] initWithBytes:source.data() length:source.size()
                    encoding:NSUTF8StringEncoding];
                if (!text) return false;
                NSError* error = nil;
                auto library = [device newLibraryWithSource:text options:nil error:&error];
                [text release];
                if (!library) {
                    std::fprintf(stderr, "Render graph shader %u: %s\n", key.Shader,
                        error ? error.localizedDescription.UTF8String : "Metal compile failed");
                    return false;
                }
                if (compute) {
                    auto function = [library newFunctionWithName:@"tye_graph_compute"];
                    auto& pipeline = ComputePrograms.at(key);
                    if (function) pipeline = [device newComputePipelineStateWithFunction:function error:&error];
                    ReleaseObject(function);
                    ReleaseObject(library);
                    if (!pipeline) {
                        std::fprintf(stderr, "Render graph compute %u: %s\n", key.Shader,
                            error ? error.localizedDescription.UTF8String : "Metal pipeline creation failed");
                        return false;
                    }
                    continue;
                }
                auto& pipelines = Programs.at(key).Formats;
                id<MTLLibrary> fragmentLibrary = library;
                if (offline) {
                    auto data = dispatch_data_create(program.Bytes.data(),program.Bytes.size(),nullptr,
                                                     DISPATCH_DATA_DESTRUCTOR_DEFAULT);
                    if (data) {
                        fragmentLibrary = [device newLibraryWithData:data error:&error];
                        dispatch_release(data);
                    } else {
                        fragmentLibrary = nil;
                    }
                    if (fragmentLibrary && !OfflineSampler) {
                        auto sampler = [[MTLSamplerDescriptor alloc] init];
                        sampler.minFilter = sampler.magFilter = MTLSamplerMinMagFilterNearest;
                        sampler.sAddressMode = sampler.tAddressMode = MTLSamplerAddressModeClampToEdge;
                        OfflineSampler = [device newSamplerStateWithDescriptor:sampler];
                        [sampler release];
                    }
                }
                const std::array<id<MTLFunction>,2> vertices{
                    [library newFunctionWithName:deforms ? @"tye_deformed_rigid" :
                        mesh ? @"vertex_instanced" : @"tye_graph_fullscreen_vertex"],
                    mesh ? [library newFunctionWithName:deforms ? @"tye_deformed_skinned" :
                        @"vertex_skinned_instanced"] : nil};
                auto fragment = [fragmentLibrary newFunctionWithName:offline ? @"tye_hlsl_fragment" :
                    mesh ? @"tye_graph_mesh_fragment" : @"tye_graph_fullscreen_fragment"];
                auto* descriptor = [[MTLRenderPipelineDescriptor alloc] init];
                descriptor.fragmentFunction = fragment;
                descriptor.rasterSampleCount=key.Samples;
                if (mesh) descriptor.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float;
                auto* attachment = descriptor.colorAttachments[0];
                if (key.Blend != GpuMeshBlend::Opaque) {
                    const auto dest = key.Blend == GpuMeshBlend::Additive
                        ? MTLBlendFactorOne : MTLBlendFactorOneMinusSourceAlpha;
                    attachment.blendingEnabled = YES;
                    attachment.sourceRGBBlendFactor = MTLBlendFactorOne;
                    attachment.sourceAlphaBlendFactor = MTLBlendFactorOne;
                    attachment.destinationRGBBlendFactor = dest;
                    attachment.destinationAlphaBlendFactor = dest;
                }
                bool success = vertices[0] && fragment && (!mesh || vertices[1]) && (!offline || OfflineSampler);
                for (std::size_t i = 0; success && i < needed.size(); ++i) {
                    if (!needed[i]) continue;
                    attachment.pixelFormat = ColorFormats[i];
                    for (unsigned mode = 0; success && mode < (mesh ? 2u : 1u); ++mode) {
                        descriptor.vertexFunction = vertices[mode];
                        if (offline) {
                            MTLRenderPipelineReflection* reflection = nil;
                            pipelines[i][mode] = [device newRenderPipelineStateWithDescriptor:descriptor
                                options:MTLPipelineOptionBindingInfo | MTLPipelineOptionBufferTypeInfo
                                reflection:&reflection error:&error];
                            success = pipelines[i][mode] && ValidateOfflineBindings(reflection);
                        } else {
                            pipelines[i][mode] = [device newRenderPipelineStateWithDescriptor:descriptor error:&error];
                            success = pipelines[i][mode] != nil;
                        }
                    }
                }
                [descriptor release];
                for (auto vertex : vertices) ReleaseObject(vertex);
                ReleaseObject(fragment);
                if (offline) ReleaseObject(fragmentLibrary);
                ReleaseObject(library);
                if (!success) {
                    std::fprintf(stderr, "Render graph pipeline %u: %s\n", key.Shader,
                        error ? error.localizedDescription.UTF8String : "Metal pipeline creation failed");
                    return false;
                }
            }
            return true;
        }
    }

    static bool ValidateOfflineBindings(MTLRenderPipelineReflection* reflection) noexcept {
        if (@available(macOS 13.0, *)) {
            unsigned slots = 0;
            for (id<MTLBinding> binding in reflection.fragmentBindings) {
                if (!binding.used) continue;
                if (binding.index != 0 || binding.access != MTLBindingAccessReadOnly) return false;
                switch (binding.type) {
                    case MTLBindingTypeBuffer: {
                        auto buffer = static_cast<id<MTLBufferBinding>>(binding);
                        if (buffer.bufferDataSize != 16 || (slots & 1u)) return false;
                        slots |= 1u;
                        break;
                    }
                    case MTLBindingTypeTexture: {
                        auto texture = static_cast<id<MTLTextureBinding>>(binding);
                        if (texture.textureType != MTLTextureType2D ||
                            texture.textureDataType != MTLDataTypeFloat || texture.depthTexture ||
                            texture.arrayLength != 1 || (slots & 2u)) return false;
                        slots |= 2u;
                        break;
                    }
                    case MTLBindingTypeSampler:
                        if (slots & 4u) return false;
                        slots |= 4u;
                        break;
                    default: return false;
                }
            }
            return slots == 7;
        }
        return false;
    }
};

struct Renderer::Impl final {
    // Optional stage-boundary timestamps. Keep encoder fusion intact and
    // report the first and last logical pass in each physical encoder.
    struct PassSamples {
        id<MTLCounterSampleBuffer> Buffer = nil;
        struct Range { unsigned First, Last; bool Raster; };
        std::array<Range,MaxGpuPasses> Ranges{};
        unsigned Count=0;
        std::uint64_t View=0;
        bool Attempted=false;

        void Begin(id<MTLDevice> device,std::uint64_t view) {
            View=view;
            Count=0;
            if (Attempted) return;
            Attempted=true;
            if (![device supportsCounterSampling:MTLCounterSamplingPointAtStageBoundary]) return;
            for (id<MTLCounterSet> set in device.counterSets) {
                if (![set.name isEqualToString:MTLCommonCounterSetTimestamp]) continue;
                auto descriptor=[[MTLCounterSampleBufferDescriptor alloc] init];
                descriptor.counterSet=set;
                descriptor.sampleCount=4*MaxGpuPasses;
                descriptor.storageMode=MTLStorageModeShared;
                Buffer=[device newCounterSampleBufferWithDescriptor:descriptor error:nil];
                [descriptor release];
                break;
            }
        }
        void Render(MTLRenderPassDescriptor* descriptor,unsigned pass) {
            auto a=descriptor.sampleBufferAttachments[0];
            a.sampleBuffer=Buffer;
            a.startOfVertexSampleIndex=Count*4;
            a.endOfVertexSampleIndex=Count*4+1;
            a.startOfFragmentSampleIndex=Count*4+2;
            a.endOfFragmentSampleIndex=Count*4+3;
            Ranges[Count++]={pass,pass,true};
        }
        template<class Descriptor> void Attach(Descriptor* descriptor,unsigned pass) {
            auto a=descriptor.sampleBufferAttachments[0];
            a.sampleBuffer=Buffer;
            a.startOfEncoderSampleIndex=Count*4;
            a.endOfEncoderSampleIndex=Count*4+1;
            Ranges[Count++]={pass,pass,false};
        }
        void Flush(const char* path,std::uint64_t sequence,std::uint64_t graph) {
            if (!Count) return;
            @autoreleasepool {
                NSData* data=[Buffer resolveCounterRange:NSMakeRange(0,4*Count)];
                if (data.length!=sizeof(MTLCounterResultTimestamp)*4*Count) return;
                auto times=static_cast<const MTLCounterResultTimestamp*>(data.bytes);
                auto* out=std::fopen(path,"a");
                if (!out) return;
                for (unsigned i=0;i<Count;++i) {
                    const auto& r=Ranges[i];
                    auto duration=[&](unsigned n) {
                        auto start=times[n].timestamp,end=times[n+1].timestamp;
                        return start && end>=start && end!=MTLCounterErrorValue ? end-start : 0ULL;
                    };
                    std::fprintf(out,"%llu,%llu,%llu,%u,%u,%llu,%llu\n",
                        (unsigned long long)sequence,(unsigned long long)View,(unsigned long long)graph,
                        r.First,r.Last,duration(i*4),r.Raster?duration(i*4+2):0ULL);
                }
                std::fclose(out);
            }
        }
    };
    struct FrameSlot final {
        PassSamples Samples{};
        id<MTLCommandBuffer> Command = nil;
        id<MTLTexture> Texture = nil;
        id<CAMetalDrawable> Drawable = nil;
        CAMetalLayer* Layer = nil;
        id<MTLBuffer> Vertices = nil;
        id<MTLBuffer> Indices = nil;
        id<MTLBuffer> InstanceBuffer = nil;
        id<MTLBuffer> PaletteBuffer = nil;
        id<MTLBuffer> MaterialBuffer = nil, PassValueBuffer = nil;
        id<MTLBuffer> UiVertices = nil, UiIndices = nil;
        std::array<id<MTLTexture>,MaxUiTextures> UiTextures{};
        std::array<ImageDigest,MaxUiTextures> UiDigests{};
        std::uint64_t UiTextureRevision=0;
        TargetKind ActiveKind = TargetKind::OffscreenRgba8;
        std::uint64_t ActiveSequence = 0;
        std::array<ImageHandle, MaxResidentImages> ActiveImages{};
        std::uint32_t ActiveImageCount = 0;
        std::array<MeshHandle, MaxResidentMeshes> ActiveMeshes{};
        std::uint32_t ActiveMeshCount = 0;
        std::uint32_t ActiveDrawCalls = 0;
        std::uint32_t ActiveInstances = 0;
        std::shared_ptr<const MetalGpuPlan> Plan;
        std::shared_ptr<const TextureHistory> History;
        std::shared_ptr<const RetainedOutputs> Retained;
        std::uint64_t EncodedPasses = 0;
        std::uint32_t ShadowDrawCalls = 0;
        std::array<id<MTLTexture>,MaxGpuResources> GraphTextures{}, Multisample{};
        std::array<id<MTLBuffer>,MaxGpuBuffers> GraphBuffers{};
    };

    std::mutex Mutex;
    std::shared_ptr<SharedDevice::Impl> Shared;
    const std::uint64_t Domain;
    inline static std::atomic<std::uint64_t> NextDomain{1};
    std::unordered_map<std::uint64_t, std::uint32_t> ImageReferences, MeshReferences;
    std::array<FrameSlot, 2> Frames{};
    std::uint64_t LastSurfaceVersion = 0;
    CAMetalLayer* OverlayParent = nil;
    CALayer* OverlayLayer = nil;
    std::shared_ptr<const MetalGpuPlan> Plan;
    std::uint64_t CompileCount = 0;
    std::uint64_t NextViewGraph = 1;
    struct ViewPlan final {
        std::shared_ptr<int> Writer;
        std::shared_ptr<const MetalGpuPlan> Plan;
        std::uint64_t CompileCount = 0;
    };
    std::map<std::uint64_t, ViewPlan> ViewPlans;
    std::string TimingTracePath, PassTracePath;
    TimingTotals SubmitTiming{};
    TimingTotals DrawableTiming{};
    TimingTotals GpuTiming{};

    explicit Impl(std::shared_ptr<SharedDevice::Impl> shared)
        : Shared(std::move(shared)),
          Domain(NextDomain.fetch_add(1, std::memory_order_relaxed)) {
        if (const auto* path = std::getenv("TYE_TEST_STAGE2_GPU_PASS_TIMING"))
            PassTracePath = path;
        if (const auto* path = std::getenv("TYE_TEST_STAGE2_RENDER_TIMING_TRACE"))
            TimingTracePath = path;
        ForwardGraph defaultGraph;
        auto plan=std::make_shared<MetalGpuPlan>();
        if (CompileGpuGraph(defaultGraph.View(),plan->Graph)) { plan->IndexGraph(); Plan=std::move(plan); ++CompileCount; }
    }

    ~Impl() {
        // Host quiesce must reject while GPU work is in flight. A direct caller
        // violating that contract waits here rather than freeing live objects.
        for (auto& frame : Frames)
            if (frame.Command) [frame.Command waitUntilCompleted];
        std::lock_guard resourceLock(Shared->Mutex);
        for (auto& frame : Frames) ClearFrame(frame);
        if (OverlayLayer && pthread_main_np()) [OverlayLayer removeFromSuperlayer];
        ReleaseObject(OverlayLayer);
        ReleaseObject(OverlayParent);
        if (!TimingTracePath.empty() && SubmitTiming.All.Count) {
            if (auto* trace = std::fopen(TimingTracePath.c_str(), "a")) {
                std::fprintf(trace, "scope,phase,count,wall_ns,thread_cpu_ns,max_wall_ns,cpu_clock_ok\n");
                const auto write = [&](const char* phase, const TimingTotals& totals) {
                    const auto row = [&](const char* scope, const TimingBucket& bucket) {
                        std::fprintf(trace, "%s,%s,%llu,%llu,%llu,%llu,%u\n",
                            scope, phase,
                            static_cast<unsigned long long>(bucket.Count),
                            static_cast<unsigned long long>(bucket.WallNs),
                            static_cast<unsigned long long>(bucket.ThreadCpuNs),
                            static_cast<unsigned long long>(bucket.MaxWallNs),
                            bucket.CpuClockOk ? 1u : 0u);
                    };
                    row("all", totals.All);
                    row("steady_after_100_frames", totals.Steady);
                };
                write("submit_total", SubmitTiming);
                write("next_drawable", DrawableTiming);
                write("gpu_execution", GpuTiming);
                std::fclose(trace);
            }
        }
        for (auto& frame : Frames) {
            ReleaseObject(frame.Samples.Buffer);
            for (auto& texture:frame.GraphTextures) ReleaseObject(texture);
            for (auto& texture:frame.Multisample) ReleaseObject(texture);
            for (auto& buffer:frame.GraphBuffers) ReleaseObject(buffer);
            ReleaseObject(frame.InstanceBuffer);
            ReleaseObject(frame.PaletteBuffer);
            ReleaseObject(frame.MaterialBuffer);
            ReleaseObject(frame.PassValueBuffer);
            ReleaseObject(frame.UiVertices);ReleaseObject(frame.UiIndices);
            for(auto& texture:frame.UiTextures)ReleaseObject(texture);
        }
        for (auto& image : Shared->Images)
            if (const auto it = ImageReferences.find(image.Handle.Value); it != ImageReferences.end())
                image.References -= it->second;
        for (auto& mesh : Shared->Meshes)
            if (const auto it = MeshReferences.find(mesh.Handle.Value); it != MeshReferences.end())
                mesh.References -= it->second;
        SweepRetired();
    }

    void ClearFrame(FrameSlot& frame) noexcept {
        if (frame.Samples.Count && frame.Command.status==MTLCommandBufferStatusCompleted && frame.Plan)
            frame.Samples.Flush(PassTracePath.c_str(),frame.ActiveSequence,frame.Plan->Graph.Identity);
        if (!TimingTracePath.empty() && frame.Command &&
            frame.Command.status == MTLCommandBufferStatusCompleted) {
            const auto start = frame.Command.GPUStartTime;
            const auto end = frame.Command.GPUEndTime;
            if (std::isfinite(start) && std::isfinite(end) && start > 0 && end >= start)
                GpuTiming.AddDeviceDuration(
                    static_cast<std::uint64_t>((end - start) * 1000000000.0),
                    frame.ActiveSequence > 100);
        }
        ReleaseObject(frame.Vertices); frame.Vertices = nil;
        ReleaseObject(frame.Indices); frame.Indices = nil;
        ReleaseObject(frame.Drawable); frame.Drawable = nil;
        ReleaseObject(frame.Texture); frame.Texture = nil;
        ReleaseObject(frame.Command); frame.Command = nil;
        frame.Plan.reset();
        frame.History.reset();
        frame.Retained.reset();
        ReleaseObject(frame.Layer); frame.Layer = nil;
        for (auto& image : Shared->Images)
            for (std::uint32_t i = 0; i < frame.ActiveImageCount; ++i)
                if (image.Handle.Value == frame.ActiveImages[i].Value) --image.InFlight;
        for (auto& mesh : Shared->Meshes)
            for (std::uint32_t i = 0; i < frame.ActiveMeshCount; ++i)
                if (mesh.Handle.Value == frame.ActiveMeshes[i].Value) --mesh.InFlight;
        frame.ActiveSequence = 0;
        frame.ActiveImageCount = 0;
        frame.ActiveMeshCount = 0;
        frame.ActiveDrawCalls = 0;
        frame.ActiveInstances = 0;
    }

    void* MapFrameBuffer(id<MTLBuffer>& buffer, std::size_t bytes) noexcept {
        if (buffer && buffer.length >= bytes) return buffer.contents;
        auto replacement = [Shared->Device newBufferWithLength:bytes
            options:MTLResourceStorageModeShared];
        auto* contents = replacement.contents;
        if (!contents) {
            ReleaseObject(replacement);
            return nullptr;
        }
        ReleaseObject(buffer);
        buffer = replacement;
        return contents;
    }

    bool WriteFrameBuffer(id<MTLBuffer>& buffer, const void* data,
                          std::size_t bytes) noexcept {
        if (!bytes) return true;
        auto* contents = MapFrameBuffer(buffer,bytes);
        if (!contents) return false;
        std::memcpy(contents,data,bytes);
        return true;
    }

    FrameSlot* FindFrame(Ticket ticket) noexcept {
        if (!ticket.Sequence) return nullptr;
        for (auto& frame : Frames)
            if (frame.ActiveSequence == ticket.Sequence) return &frame;
        return nullptr;
    }

    bool ImageInFlight(ImageHandle handle) const noexcept {
        for (const auto& frame : Frames)
            for (std::uint32_t i = 0; i < frame.ActiveImageCount; ++i)
                if (frame.ActiveImages[i].Value == handle.Value) return true;
        return false;
    }

    bool MeshInFlight(MeshHandle handle) const noexcept {
        for (const auto& frame : Frames)
            for (std::uint32_t i = 0; i < frame.ActiveMeshCount; ++i)
                if (frame.ActiveMeshes[i].Value == handle.Value) return true;
        return false;
    }

    void SweepRetired() noexcept {
        for (auto it = Shared->Images.begin(); it != Shared->Images.end();) {
            if ((it->References && !tye::module::IsClientRetirementTokenRetired(it->Owner)) ||
                it->InFlight) {
                ++it;
                continue;
            }
            Shared->ResidentImageBytes -= it->Bytes;
            ReleaseObject(it->Texture);
            tye::module::ReleaseClientRetirementToken(it->Owner);
            it = Shared->Images.erase(it);
        }
        for (auto it = Shared->Meshes.begin(); it != Shared->Meshes.end();) {
            if ((it->References && !tye::module::IsClientRetirementTokenRetired(it->Owner)) ||
                it->InFlight) {
                ++it;
                continue;
            }
            Shared->ResidentMeshBytes -= it->Bytes;
            ReleaseObject(it->Vertices);
            ReleaseObject(it->Indices);
            ReleaseObject(it->Influences);
            tye::module::ReleaseClientRetirementToken(it->Owner);
            it = Shared->Meshes.erase(it);
        }
    }

    id<MTLRenderPipelineState> Pipeline(MTLPixelFormat format,
                                        bool opaque,
                                        std::uint32_t mode = 0, bool shadow = false, unsigned samples=1) noexcept {
        auto& cached = Shared->Pipelines[ColorFormatIndex(format)+3*(samples-1)]
                                [opaque ? 1 : 0][mode][shadow?1:0];
        if (cached) return cached;
        id<MTLFunction> vertex = [Shared->Library newFunctionWithName:
            mode == 2 ? @"vertex_skinned_instanced" :
            mode == 1 ? @"vertex_instanced" : @"vertex_main"];
        id<MTLFunction> fragment = [Shared->Library newFunctionWithName:
            shadow ? (opaque ? @"fragment_opaque_shadow" : @"fragment_main_shadow") :
                     (opaque ? @"fragment_opaque" : @"fragment_main")];
        if (!vertex || !fragment) {
            ReleaseObject(vertex); ReleaseObject(fragment); return nil;
        }
        MTLRenderPipelineDescriptor* descriptor = [[MTLRenderPipelineDescriptor alloc] init];
        descriptor.vertexFunction = vertex;
        descriptor.fragmentFunction = fragment;
        descriptor.colorAttachments[0].pixelFormat = format;
        descriptor.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float;
        descriptor.rasterSampleCount=samples;
        NSError* error = nil;
        cached = [Shared->Device newRenderPipelineStateWithDescriptor:descriptor error:&error];
        if (!cached)
            std::fprintf(stderr, "Render Metal pipeline: %s\n",
                [[error description] UTF8String]);
        ReleaseObject(descriptor);
        ReleaseObject(vertex);
        ReleaseObject(fragment);
        return cached;
    }

    id<MTLRenderPipelineState> UiPipeline(MTLPixelFormat format) noexcept {
        auto& cached=Shared->UiPipelines[format==MTLPixelFormatRGBA8Unorm?0:1];
        if(cached)return cached;
        id<MTLFunction> vertex=[Shared->Library newFunctionWithName:@"vertex_ui"];
        id<MTLFunction> fragment=[Shared->Library newFunctionWithName:@"fragment_ui"];
        auto* descriptor=[[MTLRenderPipelineDescriptor alloc] init];
        descriptor.vertexFunction=vertex;descriptor.fragmentFunction=fragment;
        auto* color=descriptor.colorAttachments[0];color.pixelFormat=format;
        color.blendingEnabled=YES;
        color.sourceRGBBlendFactor=MTLBlendFactorOne;color.destinationRGBBlendFactor=MTLBlendFactorOneMinusSourceAlpha;
        color.sourceAlphaBlendFactor=MTLBlendFactorOne;color.destinationAlphaBlendFactor=MTLBlendFactorOneMinusSourceAlpha;
        NSError* error=nil;
        cached=[Shared->Device newRenderPipelineStateWithDescriptor:descriptor error:&error];
        if(!cached)std::fprintf(stderr,"Render UI pipeline: %s\n",[[error description] UTF8String]);
        ReleaseObject(descriptor);ReleaseObject(vertex);ReleaseObject(fragment);return cached;
    }

    bool EncodeUi(FrameSlot& slot,const UiDrawData* data,id<MTLCommandBuffer> command,
                  id<MTLTexture> target,MTLPixelFormat format,std::uint64_t textureRevision) noexcept {
        const auto count=data?data->TextureCount:0;
        for(std::uint32_t i=count;i<MaxUiTextures;++i) {
            ReleaseObject(slot.UiTextures[i]);slot.UiTextures[i]=nil;slot.UiDigests[i]={};
        }
        if(!data || !data->BatchCount) {
            slot.UiTextureRevision=0;
            return true;
        }
        if(!WriteFrameBuffer(slot.UiVertices,data->Vertices,std::size_t(data->VertexCount)*sizeof(UiVertex)) ||
           !WriteFrameBuffer(slot.UiIndices,data->Indices,std::size_t(data->IndexCount)*sizeof(std::uint32_t)))return false;
        if(!textureRevision || slot.UiTextureRevision!=textureRevision) {
            slot.UiTextureRevision=0;
            for(std::uint32_t i=0;i<count;++i) {
                const auto& source=data->Textures[i];const auto* pixels=data->Pixels+source.PixelOffset;
                ImageDigest digest{};CC_SHA256(pixels,source.Width*source.Height*4,digest.data());
                auto& texture=slot.UiTextures[i];
                if(texture && texture.width==source.Width && texture.height==source.Height && slot.UiDigests[i]==digest)continue;
                auto* descriptor=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                    width:source.Width height:source.Height mipmapped:NO];
                descriptor.storageMode=MTLStorageModeShared;descriptor.usage=MTLTextureUsageShaderRead;
                auto replacement=[Shared->Device newTextureWithDescriptor:descriptor];if(!replacement)return false;
                [replacement replaceRegion:MTLRegionMake2D(0,0,source.Width,source.Height) mipmapLevel:0
                    withBytes:pixels bytesPerRow:source.Width*4];
                ReleaseObject(texture);texture=replacement;slot.UiDigests[i]=digest;
            }
            slot.UiTextureRevision=textureRevision;
        }
        const auto pipeline=UiPipeline(format);if(!pipeline)return false;
        auto* pass=[MTLRenderPassDescriptor renderPassDescriptor];
        pass.colorAttachments[0].texture=target;pass.colorAttachments[0].loadAction=MTLLoadActionLoad;
        pass.colorAttachments[0].storeAction=MTLStoreActionStore;
        id<MTLRenderCommandEncoder> encoder=[command renderCommandEncoderWithDescriptor:pass];if(!encoder)return false;
        encoder.label=@"TYE game UI";[encoder setRenderPipelineState:pipeline];[encoder setDepthStencilState:nil];
        [encoder setCullMode:MTLCullModeNone];[encoder setVertexBuffer:slot.UiVertices offset:0 atIndex:0];
        const float dimensions[]{static_cast<float>(data->Width),static_cast<float>(data->Height)};
        [encoder setVertexBytes:dimensions length:sizeof(dimensions) atIndex:1];
        // The packet already contains rasterized glyphs. A capture or a resize
        // can temporarily have a different aspect from the published layout.
        // Keep a single scale and a whole-pixel origin for both geometry and clips.
        const double scale=std::min(double(target.width)/data->Width,double(target.height)/data->Height);
        const double width=data->Width*scale,height=data->Height*scale;
        const double x=std::round((target.width-width)*.5),y=std::round((target.height-height)*.5);
        if(target.width!=data->Width || target.height!=data->Height)
            [encoder setViewport:MTLViewport{x,y,width,height,0,1}];
        const auto edge=[scale](double origin,double position,NSUInteger extent) {
            return static_cast<NSUInteger>(std::clamp(std::round(origin+position*scale),0.,double(extent)));
        };
        for(std::uint32_t i=0;i<data->BatchCount;++i) {
            const auto& b=data->Batches[i];if(!b.IndexCount || !b.ClipWidth || !b.ClipHeight)continue;
            const auto left=edge(x,b.ClipX,target.width),top=edge(y,b.ClipY,target.height);
            const auto right=edge(x,b.ClipX+b.ClipWidth,target.width);
            const auto bottom=edge(y,b.ClipY+b.ClipHeight,target.height);
            if(right<=left || bottom<=top)continue;
            [encoder setScissorRect:MTLScissorRect{left,top,right-left,bottom-top}];
            const std::uint32_t textured=b.Texture!=UiNoTexture;
            [encoder setFragmentBytes:&textured length:sizeof(textured) atIndex:0];
            [encoder setFragmentTexture:textured?slot.UiTextures[b.Texture]:nil atIndex:0];
            [encoder drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexCount:b.IndexCount indexType:MTLIndexTypeUInt32
                indexBuffer:slot.UiIndices indexBufferOffset:std::size_t(b.FirstIndex)*sizeof(std::uint32_t)];
        }
        [encoder endEncoding];return true;
    }

    id<MTLTexture> FindImage(ImageHandle handle) const noexcept {
        for (const auto& image : Shared->Images)
            if (image.Handle.Value == handle.Value && ImageReferences.contains(handle.Value) &&
                !tye::module::IsClientRetirementTokenRetired(image.Owner))
                return image.Texture;
        return nil;
    }

    // Opaque casters need only the depth attachment. Alpha-tested casters
    // still use either the vertex alpha or the sampled base-color alpha.
    enum class Caster { Opaque, Clip, TexturedClip };
    id<MTLRenderPipelineState> ShadowPipeline(bool skinned,Caster caster) noexcept {
        auto& cached=Shared->ShadowPipelines[skinned?1:0][static_cast<unsigned>(caster)];
        if(cached)return cached;
        id<MTLFunction> vertex=[Shared->Library newFunctionWithName:
            skinned?@"vertex_shadow_skinned":@"vertex_shadow_instanced"];
        id<MTLFunction> fragment=nil;
        if (caster!=Caster::Opaque) {
            fragment=[Shared->Library newFunctionWithName:
                caster==Caster::TexturedClip ? @"fragment_shadow_alpha" : @"fragment_shadow_plain"];
            if (!fragment) { ReleaseObject(vertex); return nil; }
        }
        auto* descriptor=[[MTLRenderPipelineDescriptor alloc] init];
        descriptor.vertexFunction=vertex;descriptor.fragmentFunction=fragment;
        descriptor.depthAttachmentPixelFormat=MTLPixelFormatDepth32Float;
        NSError* error=nil;
        cached=[Shared->Device newRenderPipelineStateWithDescriptor:descriptor error:&error];
        if(!cached)std::fprintf(stderr,"Render shadow pipeline: %s\n",[[error description] UTF8String]);
        ReleaseObject(descriptor);ReleaseObject(vertex);ReleaseObject(fragment);return cached;
    }

    id<MTLRenderPipelineState> SkyPipeline(MTLPixelFormat format, unsigned samples=1) noexcept {
        auto& cached = Shared->SkyPipelines[ColorFormatIndex(format)+3*(samples-1)];
        if (cached) return cached;
        id<MTLFunction> vertex = [Shared->Library newFunctionWithName:@"vertex_sky"];
        id<MTLFunction> fragment = [Shared->Library newFunctionWithName:@"fragment_sky"];
        MTLRenderPipelineDescriptor* descriptor = [[MTLRenderPipelineDescriptor alloc] init];
        descriptor.vertexFunction = vertex;
        descriptor.fragmentFunction = fragment;
        descriptor.colorAttachments[0].pixelFormat = format;
        descriptor.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float;
        descriptor.rasterSampleCount=samples;
        NSError* error = nil;
        cached = [Shared->Device newRenderPipelineStateWithDescriptor:descriptor error:&error];
        if (!cached) std::fprintf(stderr, "Render Metal sky pipeline: %s\n", [[error description] UTF8String]);
        ReleaseObject(descriptor); ReleaseObject(vertex); ReleaseObject(fragment);
        return cached;
    }

    const SharedDevice::Impl::ResidentMesh* FindMesh(MeshHandle handle) const noexcept {
        for (const auto& mesh : Shared->Meshes)
            if (mesh.Handle.Value == handle.Value && MeshReferences.contains(handle.Value) &&
                !tye::module::IsClientRetirementTokenRetired(mesh.Owner))
                return &mesh;
        return nullptr;
    }
};

Renderer::Renderer() : Renderer(std::make_shared<SharedDevice>()) {}
Renderer::Renderer(std::shared_ptr<SharedDevice> device)
    : _impl(std::make_unique<Impl>(device ? device->_impl : std::make_shared<SharedDevice::Impl>())) {}
Renderer::~Renderer() = default;

Status Renderer::ComposeOverlay(const Surface& surface,
                                const OverlayView& view) noexcept {
    if (view.StructSize != sizeof(view) || view.Count > MaxOverlayItems ||
        (view.Count && !view.Items)) return Status::Invalid;
    if (surface.Kind != TargetKind::MacOSLayer) return Status::Ok;
    if (!pthread_main_np() || !surface.NativeSurface) return Status::WrongThread;
    @autoreleasepool {
        auto& state = *_impl;
        std::scoped_lock lock(state.Mutex, state.Shared->Mutex);
        auto* parent = static_cast<CAMetalLayer*>(surface.NativeSurface);
        [CATransaction begin];
        [CATransaction setDisableActions:YES];
        if (state.OverlayLayer) {
            [state.OverlayLayer removeFromSuperlayer];
            ReleaseObject(state.OverlayLayer);
            ReleaseObject(state.OverlayParent);
            state.OverlayLayer = nil;
            state.OverlayParent = nil;
        }
        if (view.Count) {
            auto* container = [[CALayer alloc] init];
            container.frame = parent.bounds;
            container.geometryFlipped = YES;
            container.name = @"tye.render.overlay";
            container.contentsScale = parent.contentsScale;
            for (std::uint32_t i = 0; i < view.Count; ++i) {
                const auto& item = view.Items[i];
                if (item.Kind == OverlayKind::Rectangle) {
                    auto* rectangle = [CALayer layer];
                    rectangle.frame = CGRectMake(item.X, item.Y,
                        item.Width, item.Height);
                    const auto color = CGColorCreateGenericRGB(
                        item.Red, item.Green, item.Blue, item.Alpha);
                    rectangle.backgroundColor = color;
                    [container addSublayer:rectangle];
                    CGColorRelease(color);
                } else if (item.Kind == OverlayKind::Text && item.TextBytes) {
                    auto* label = [CATextLayer layer];
                    label.frame = CGRectMake(item.X, item.Y,
                        item.Width, item.Height);
                    label.contentsScale = parent.contentsScale;
                    label.fontSize = 14;
                    label.truncationMode = kCATruncationEnd;
                    auto* text = [[NSString alloc] initWithBytes:item.Text
                        length:item.TextBytes encoding:NSUTF8StringEncoding];
                    label.string = text ? text : @"";
                    [text release];
                    const auto color = CGColorCreateGenericRGB(
                        item.Red, item.Green, item.Blue, item.Alpha);
                    label.foregroundColor = color;
                    [container addSublayer:label];
                    CGColorRelease(color);
                }
            }
            [parent addSublayer:container];
            state.OverlayParent = [parent retain];
            state.OverlayLayer = container;
        }
        [CATransaction commit];
    }
    return Status::Ok;
}

Status Renderer::PublishGpuGraph(const GpuGraphView& input, std::uint64_t viewIdentity,
                                 const tye::CapabilityContext* capabilities,
                                 std::uint32_t probeLayers) noexcept {
    try {
        auto candidate=std::make_shared<MetalGpuPlan>();
        candidate->ProbeLayers=probeLayers;
        auto& graph = candidate->Graph;
        if(!CompileGpuGraph(input,graph,viewIdentity!=0))return Status::Invalid;
        candidate->IndexGraph();
        candidate->UsesHistory = std::any_of(graph.Resources.begin(), graph.Resources.end(),
            [](const auto& resource) { return resource.Storage == GpuStorage::History; });
        candidate->UsesFrameConstants = std::any_of(graph.Passes.begin(), graph.Passes.end(),
            [](const auto& pass) { return pass.Operation == GpuOperation::FullscreenGraph ||
                pass.Operation == GpuOperation::MeshGraph || pass.Operation == GpuOperation::Compute ||
                pass.Operation == GpuOperation::NativeRender || pass.Operation == GpuOperation::NativeCompute; });
        auto& state=*_impl;
        const auto current = [&]() -> std::shared_ptr<const MetalGpuPlan> {
            if (!viewIdentity) return state.Plan;
            const auto found = state.ViewPlans.find(viewIdentity);
            return found == state.ViewPlans.end() ? nullptr : found->second.Plan;
        };
        std::shared_ptr<const MetalGpuPlan> previous;
        std::unique_lock lock(state.Mutex);
        previous = current();
        if (viewIdentity && !previous && state.ViewPlans.size() >= MaxViews)
            return Status::Busy;
        if(previous && previous->Graph.Identity==graph.Identity && previous->Graph.Version==graph.Version)
            return previous->Graph.Same(graph)?Status::Ok:Status::Invalid;
        if(previous && previous->Graph.Identity==graph.Identity && graph.Version<previous->Graph.Version)
            return Status::Invalid;
        lock.unlock();
        for (const auto& pass : graph.Passes) {
            if (!pass.NativeCapability) continue;
            if (!capabilities) return Status::Invalid;
            const CapabilityRequirement requirement{pass.NativeCapability,NativeGpuPassApi::Version,
                                                     sizeof(NativeGpuPassApi),NativeGpuPassApi::Contract};
            auto lease = capabilities->AcquireDataForOwner(requirement,pass.NativeOwner);
            if (!lease) return Status::NotFound;
            const auto& leaseData = lease.Value();
            if (!leaseData.Interface || !leaseData.Lifetime || leaseData.Version != NativeGpuPassApi::Version ||
                leaseData.InterfaceSize != sizeof(NativeGpuPassApi) ||
                leaseData.ContractHash != NativeGpuPassApi::Contract) return Status::Invalid;
            const auto* provider = static_cast<const NativeGpuPassApi*>(leaseData.Interface);
            if (!provider->Supports || !provider->Encode ||
                provider->Supports(pass.NativeEntry,pass.Operation) != 1) return Status::Invalid;
            candidate->NativePasses.emplace(pass.Id,MetalGpuPlan::NativeBinding{std::move(lease).Value(),provider});
        }
        lock.lock();
        if (current() != previous ||
            (viewIdentity && !previous && state.ViewPlans.size() >= MaxViews)) return Status::Busy;
        if(state.Shared->Unavailable)return Status::DeviceFailed;
        if (!candidate->PrepareProgrammablePipelines(state.Shared->Device)) return Status::Invalid;
        std::lock_guard deviceLock(state.Shared->Mutex);
        // Validate backend pipeline support before replacing the accepted plan.
        // Frame-sized attachments are allocated from the free frame slot later.
        for(const auto& p:graph.Passes) {
            if (candidate->Samples(p.Color)==2 && ![state.Shared->Device supportsTextureSampleCount:2]) return Status::DeviceFailed;
            const bool hdr = candidate->FormatOf(p.Color) == GpuFormat::Rgba16Float;
            const bool needsModelMaterial = p.MeshTag &&
                std::any_of(p.MeshMaterials,p.MeshMaterials+p.MeshMaterialCount,[](const auto& material) {
                    return material.Shader == 0;
                });
            if (p.Operation == GpuOperation::Forward || p.Operation == GpuOperation::PlanarReflection || needsModelMaterial) {
                for (const auto format : ColorFormats) {
                    if (hdr ? format != MTLPixelFormatRGBA16Float :
                        (format != MTLPixelFormatRGBA8Unorm && format != MTLPixelFormatBGRA8Unorm)) continue;
                    for(unsigned mode=1;mode<=2;++mode)for(bool opaque:{false,true})
                        if(!state.Pipeline(format,opaque,mode,p.SampleDepth!=0,candidate->Samples(p.Color)))return Status::DeviceFailed;
                    if (p.Operation == GpuOperation::PlanarReflection && !state.SkyPipeline(format,candidate->Samples(p.Color)))
                        return Status::DeviceFailed;
                }
            } else if(p.Operation==GpuOperation::Sky) {
                for (const auto format : ColorFormats) {
                    if (hdr ? format != MTLPixelFormatRGBA16Float :
                        (format != MTLPixelFormatRGBA8Unorm && format != MTLPixelFormatBGRA8Unorm)) continue;
                    if(!state.SkyPipeline(format,candidate->Samples(p.Color)))return Status::DeviceFailed;
                }
            } else if(p.Operation==GpuOperation::DirectionalShadow) {
                for(bool skinned:{false,true})
                    for(auto caster:{Impl::Caster::Opaque,Impl::Caster::Clip,Impl::Caster::TexturedClip})
                        if(!state.ShadowPipeline(skinned,caster))return Status::DeviceFailed;
            }
        }
        if (viewIdentity) {
            if (!state.NextViewGraph) return Status::Busy;
            auto writer=std::make_shared<int>(0);
            auto& exchanges=state.Shared->Exchanges;
            std::erase_if(exchanges,[](const auto& entry){return entry.second.expired();});
            auto original=state.ViewPlans.find(viewIdentity);
            for (std::size_t i=0;i<graph.Sharing.size();++i) {
                auto spec=graph.Sharing[i];
                if (!spec.Key) continue;
                auto& weak=exchanges[{spec.Domain==BufferDomain::Shared?0:state.Domain,spec.Key}];
                auto exchange=weak.lock();
                const auto& b=graph.Buffers[i];
                if (!exchange) {
                    exchange=std::make_shared<BufferExchange>();
                    exchange->Elements=b.ElementCount;exchange->Stride=b.Stride;
                    if (!exchange->Allocate(state.Shared->Device) || !exchange->Allocate(state.Shared->Device))
                        return Status::DeviceFailed;
                    weak=exchange;
                }
                if (b.ElementCount!=exchange->Elements || b.Stride!=exchange->Stride) return Status::Invalid;
                if (spec.Role==BufferRole::Write && !exchange->Owner.expired() &&
                    (original==state.ViewPlans.end() || original->second.Writer!=exchange->Owner.lock()))
                    return Status::Busy;
                candidate->Exchanges[i]=std::move(exchange);
            }
            auto& view = state.ViewPlans[viewIdentity];
            for (std::size_t i=0;i<graph.Sharing.size();++i) if (graph.Sharing[i].Role==BufferRole::Write) {
                auto& exchange=candidate->Exchanges[i];
                exchange->Poll();
                exchange->Owner=writer;
            }
            view.Writer=std::move(writer);
            candidate->Generation = state.NextViewGraph++;
            view.Plan = std::move(candidate);
            ++view.CompileCount;
        } else {
            state.Plan = std::move(candidate);
            ++state.CompileCount;
        }
        return Status::Ok;
    } catch(...) {return Status::DeviceFailed;}
}
// Freeze the source plan while deriving a private, stateless HDR capture.
// Read no presentation, history, external buffer or native provider state.
Status Renderer::PublishProbeGraph(std::uint64_t source,std::uint64_t target,
                                   const MaterialProbeReadback& request,FullscreenShader encode) noexcept {
    if(!request.MeshLayers)return Status::Invalid;
    try {
        std::shared_ptr<const MetalGpuPlan> plan;
        std::unordered_map<unsigned,std::vector<unsigned char>> uploads;
        {
            std::lock_guard lock(_impl->Mutex);
            auto it=_impl->ViewPlans.find(source);
            if (it==_impl->ViewPlans.end()) return Status::NotFound;
            plan=it->second.Plan;
            for (std::size_t i=0;i<plan->Graph.Passes.size();++i)
                if (plan->Graph.Passes[i].Operation==GpuOperation::Upload)
                    uploads.emplace(plan->Graph.Passes[i].Id,plan->Uploads[i]);
        }
        const auto& graph=plan->Graph;
        auto last=std::find_if(graph.Passes.rbegin(),graph.Passes.rend(),[&](const auto& p){
            return p.Operation==GpuOperation::MeshGraph && (!p.DrawLayers || (p.DrawLayers&request.MeshLayers));
        });
        if(last==graph.Passes.rend())return Status::NotFound;
        std::vector<GpuPass> steps(graph.Passes.begin(),last.base());
        if(steps.size()+2>MaxGpuPasses)return Status::Invalid;
        std::unordered_set<unsigned> resources,shaders,ids;
        std::vector<GpuBufferResource> buffers;
        for(auto& p:steps) {
            if(p.Operation==GpuOperation::Upload) {
                for(const auto& b:graph.Buffers) if(b.Id==p.Buffers[0]) {
                    buffers.push_back(b);
                    resources.insert(b.Id);
                }
            }
            for(unsigned i=0;i<p.BufferCount;++i)
                if(!resources.contains(p.Buffers[i]))return Status::Invalid;
            if(p.PreviousTextureInputsMask || p.Operation==GpuOperation::NativeRender ||
               p.Operation==GpuOperation::NativeCompute || p.Operation==GpuOperation::Compute ||
               p.Operation==GpuOperation::Output)return Status::Invalid;
            if(p.Operation==GpuOperation::Forward || p.Operation==GpuOperation::PlanarReflection)
                p.DrawLayers=request.Probe.DrawLayers;
            if(p.Operation==GpuOperation::Forward)p.Parameters[0]=0;
            if(p.Operation==GpuOperation::DirectionalShadow)p.DrawLayers=request.Probe.CasterLayers;
            if(p.Operation!=GpuOperation::Upload)p.Trigger=GpuPassTrigger::EveryFrame;
            ids.insert(p.Id);
            resources.insert({p.Color,p.Depth,p.SampleDepth,p.Source});
            for(unsigned j=0;j<p.TextureInputCount;++j)resources.insert(p.TextureInputs[j]);
            if(p.Shader)shaders.insert(p.Shader);
            for(unsigned j=0;j<p.MeshMaterialCount;++j)
                if(auto id=p.MeshMaterials[j].Shader)shaders.insert(id);
        }
        std::vector<GpuResource> textures;
        bool hdr=false;
        for(auto tex:graph.Resources)if(resources.contains(tex.Id)){
            if(tex.Format==GpuFormat::TargetColor || tex.Storage==GpuStorage::History)return Status::Invalid;
            if(tex.Id==last->Color)hdr=tex.Format==GpuFormat::Rgba16Float;
            tex.Storage=GpuStorage::Frame;
            textures.push_back(tex);
        }
        if(!hdr)return Status::Invalid;
        std::vector<FullscreenShader> programs;
        for(auto id:shaders) {
            const auto& s=graph.Shaders.at(id);
            programs.push_back({id,static_cast<unsigned>(s.Bytes.size()),s.Bytes.data(),s.Format});
        }
        while(shaders.contains(encode.Id))++encode.Id;
        programs.push_back(encode);
        unsigned color=1,filter=1;
        while(resources.contains(color))++color;
        while(ids.contains(filter)||ids.contains(filter+1))++filter;
        textures.push_back({color,GpuFormat::TargetColor});
        steps.push_back({.Id=filter,.Operation=GpuOperation::Fullscreen,.Color=color,.Source=last->Color,
            .ColorLoad=AttachmentLoad::Clear,.DependsOn={last->Id},.DependencyCount=1,.Shader=encode.Id});
        steps.push_back({.Id=filter+1,.Operation=GpuOperation::Output,.Color=color,
                         .DependsOn={filter},.DependencyCount=1});
        const auto status=PublishGpuGraph({sizeof(GpuGraphView),MakeTypeId("tye.material.probe"),1,
            textures.data(),static_cast<unsigned>(textures.size()),steps.data(),static_cast<unsigned>(steps.size()),
            programs.data(),static_cast<unsigned>(programs.size()),buffers.data(),
            static_cast<unsigned>(buffers.size())},target,nullptr,request.MeshLayers);
        if(status!=Status::Ok || buffers.empty())return status;
        std::lock_guard lock(_impl->Mutex);
        const auto found=_impl->ViewPlans.find(target);
        if(found==_impl->ViewPlans.end())return Status::NotFound;
        const auto& capture=*found->second.Plan;
        for(std::size_t i=0;i<capture.Graph.Passes.size();++i)
            if(capture.Graph.Passes[i].Operation==GpuOperation::Upload) {
                capture.Uploads[i]=std::move(uploads.at(capture.Graph.Passes[i].Id));
                ++capture.Requested[i];
            }
        return Status::Ok;
    } catch(...) {return Status::Busy;}
}

Status Renderer::ReadGpuGraph(GpuGraphInfo& output, std::uint64_t viewIdentity) noexcept {
    auto* scoped=output.StructSize==sizeof(ScopedGraphInfo)?reinterpret_cast<ScopedGraphInfo*>(&output):nullptr;
    if(!scoped && output.StructSize!=sizeof(output))return Status::Invalid;
    std::scoped_lock lock(_impl->Mutex,_impl->Shared->Mutex);
    const auto found = _impl->ViewPlans.find(viewIdentity);
    if (viewIdentity && found == _impl->ViewPlans.end()) return Status::NotFound;
    const auto plan = viewIdentity ? found->second.Plan : _impl->Plan;
    if(!plan)return Status::NotFound;
    const auto& graph = plan->Graph;
    output={};output.Identity=graph.Identity;output.Version=graph.Version;
    if (scoped) {
        output.StructSize=sizeof(ScopedGraphInfo);
        for (std::size_t i=0;i<graph.Buffers.size();++i) {
            auto& info=scoped->Buffers[i];info={};
            if (auto& exchange=plan->Exchanges[i]) {
                exchange->Poll();
                info={exchange->Version,exchange->Owner.expired()?0u:1u,exchange->Count};
            }
        }
    }
    output.Generation = plan->Generation;
    output.CompileCount=viewIdentity?found->second.CompileCount:_impl->CompileCount;
    output.PassCount=static_cast<unsigned>(graph.Passes.size());
    output.ResourceCount=static_cast<unsigned>(graph.Resources.size());
    std::copy(graph.Resources.begin(),graph.Resources.end(),output.Resources);
    output.BufferCount = static_cast<std::uint32_t>(graph.Buffers.size());
    std::copy(graph.Buffers.begin(),graph.Buffers.end(),output.Buffers);
    for(unsigned i=0;i<output.PassCount;++i) {
        output.Order[i]=graph.Passes[i].Id;output.Passes[i]=graph.Passes[i];
    }
    return Status::Ok;
}

Status Renderer::RemoveViewGraph(std::uint64_t viewIdentity) noexcept {
    if (!viewIdentity) return Status::Invalid;
    std::lock_guard lock(_impl->Mutex);
    if (auto found=_impl->ViewPlans.find(viewIdentity);found!=_impl->ViewPlans.end()) {
        std::lock_guard deviceLock(_impl->Shared->Mutex);
        for (auto& exchange:found->second.Plan->Exchanges) if (exchange) exchange->Poll();
        _impl->ViewPlans.erase(found);
        return Status::Ok;
    }
    return Status::NotFound;
}

Status Renderer::RequestViewGpuPass(std::uint64_t viewIdentity, const GpuPassRequest& request) noexcept {
    if ((request.StructSize != sizeof(request) && request.StructSize != sizeof(GpuPassUpload)) || !viewIdentity || !request.Pass ||
        !request.Generation || !request.Revision) return Status::Invalid;
    std::lock_guard lock(_impl->Mutex);
    const auto view = _impl->ViewPlans.find(viewIdentity);
    if (view == _impl->ViewPlans.end() || view->second.Plan->Generation != request.Generation)
        return Status::NotFound;
    const auto& plan = *view->second.Plan;
    const auto pass = std::find_if(plan.Graph.Passes.begin(),plan.Graph.Passes.end(),
        [&](const GpuPass& value) { return value.Id == request.Pass; });
    if (pass == plan.Graph.Passes.end()) return Status::NotFound;
    if (pass->Trigger == GpuPassTrigger::EveryFrame) return Status::Invalid;
    const auto index = static_cast<std::size_t>(pass-plan.Graph.Passes.begin());
    auto& revision = plan.Requested[index];
    if (request.Revision < revision) return Status::Invalid;
    if (pass->Operation == GpuOperation::Upload) {
        if (request.StructSize != sizeof(GpuPassUpload)) return Status::Invalid;
        const auto& update = reinterpret_cast<const GpuPassUpload&>(request);
        const auto& buffers = plan.Graph.Buffers;
        const auto spec = std::find_if(buffers.begin(),buffers.end(),
            [&](const auto& b){ return b.Id == pass->Buffers[0]; });
        if (spec == buffers.end() || update.Size > std::uint64_t(spec->Stride)*spec->ElementCount ||
            update.Size%4 || (update.Size && !update.Bytes)) return Status::Invalid;
        auto& bytes = plan.Uploads[index];
        if (request.Revision == revision)
            return bytes.size() == update.Size && (!update.Size || !std::memcmp(bytes.data(),update.Bytes,update.Size))
                ? Status::Ok : Status::Invalid;
        try {
            bytes.resize(update.Size);
            if (update.Size) std::memcpy(bytes.data(),update.Bytes,update.Size);
        } catch (...) { return Status::Busy; }
    } else if (request.StructSize != sizeof(request)) return Status::Invalid;
    revision = request.Revision;
    return Status::Ok;
}

Status Renderer::Submit(const Frame& frame, Ticket& ticket, std::uint64_t viewIdentity,
                        bool independentHistory, InputRevisions revisions,
                        float effectSeconds, DrawBoundsView bounds) noexcept {
    @autoreleasepool {
    const bool timing = !_impl->TimingTracePath.empty();
    const auto submitStart = timing ? SampleTiming() : TimingStamp{};
    ticket = {};
    if (!Valid(frame)) return Status::Invalid;
    if ((!bounds.Main.empty() && bounds.Main.size() != frame.DrawCount) ||
        (!bounds.Auxiliary.empty() &&
         ((frame.ShadowDraws && bounds.Auxiliary.size() != frame.ShadowDrawCount) ||
          (frame.ReflectionDraws && bounds.Auxiliary.size() != frame.ReflectionDrawCount))))
        return Status::Invalid;
    if (frame.Target.Kind == TargetKind::MacOSLayer && !pthread_main_np())
        return Status::WrongThread;
    auto& state = *_impl;
    std::scoped_lock lock(state.Mutex, state.Shared->Mutex);
    const bool hasSky = frame.Lighting && frame.Lighting->Sky.SkyEnabled;
    auto lighting = BuildLighting(frame);
    static_assert(sizeof(ProbeVolumes)==3*1088 && sizeof(ProbeVolumes)<=4096);
    static constexpr ProbeVolumes emptyVolumes{};
    const auto* volumes=frame.Lighting?ReadVolumes(*frame.Lighting):nullptr;
    if (!volumes) volumes=&emptyVolumes;
    const auto viewPlan = state.ViewPlans.find(viewIdentity);
    const auto plan=viewPlan == state.ViewPlans.end() ? state.Plan : viewPlan->second.Plan;
    if (!plan) return Status::Invalid;
    const auto& graph = plan->Graph;
    const bool hasShadow=plan->ShadowMask!=0;
    if (hasShadow && !frame.Shadow) return Status::Invalid;
    std::uint64_t graphBytes=0,sampleBytes=0;
    for (unsigned i=0;i<graph.Resources.size();++i) {
        const auto& r=graph.Resources[i];
        const auto width = TextureExtent(r.Width, frame.Target.Width, r.ScaleDivisor);
        const auto height = TextureExtent(r.Height, frame.Target.Height, r.ScaleDivisor);
        const auto copies = r.Storage == GpuStorage::History ? 2u : 1u;
        if (r.Storage==GpuStorage::FrameMsaa2)
            sampleBytes+=std::uint64_t{width}*height*2*(r.Format==GpuFormat::Rgba16Float?8:4);
        graphBytes += (plan->MirrorMips[i]?MipPixels(width,height):std::uint64_t{width}*height) * copies * (r.Format == GpuFormat::Rgba16Float ? 8 : 4);
    }
    for (const auto& buffer : graph.Buffers)
        graphBytes += std::uint64_t{buffer.ElementCount} * buffer.Stride;
    // Account for the extra color/depth sample planes separately. Keep the
    // original ceiling for graphs without multisample attachments.
    if(graphBytes>MaxGpuGraphBytes || sampleBytes>MaxGpuGraphBytes)return Status::Invalid;
    if (state.Shared->Unavailable) return Status::DeviceFailed;
    auto available = std::find_if(state.Frames.begin(), state.Frames.end(),
        [](const Impl::FrameSlot& slot) { return !slot.Command; });
    if (available == state.Frames.end() || !state.Shared->NextSequence) return Status::Busy;
    auto& slot = *available;
    if (!state.PassTracePath.empty()) slot.Samples.Begin(state.Shared->Device,viewIdentity);
    const auto& surface = frame.Target;
    if (surface.Version <= state.LastSurfaceVersion) return Status::Invalid;
    std::shared_ptr<RetainedOutputs> retained;
    if (graph.UsesRetainedOutputs) {
        if (!independentHistory) retained = plan->Retained;
        if (!retained || retained->Target != surface.Identity || retained->Kind != surface.Kind ||
            retained->Width != surface.Width || retained->Height != surface.Height) {
            try {
                retained = std::make_shared<RetainedOutputs>();
            } catch (...) { return Status::DeviceFailed; }
            retained->Target = surface.Identity;
            retained->Kind = surface.Kind;
            retained->Width = surface.Width;
            retained->Height = surface.Height;
        }
    }
    const std::array clearColor{frame.ClearRed,frame.ClearGreen,frame.ClearBlue,frame.ClearAlpha};
    const auto scheduled = [&] {
        std::uint64_t mask = 0;
        for (std::size_t i = 0; i < graph.Passes.size(); ++i) {
            const auto& pass = graph.Passes[i];
            bool run = pass.Trigger == GpuPassTrigger::EveryFrame || !retained->Initialized ||
                       retained->Applied[i] != plan->Requested[i];
            if (!run && pass.Trigger == GpuPassTrigger::OnInputs)
                run = (graph.InputProducers[i] & mask) != 0;
            if (!run && pass.Trigger == GpuPassTrigger::OnChange) {
                const bool scene = pass.Operation == GpuOperation::Forward ||
                    pass.Operation == GpuOperation::MeshGraph ||
                    pass.Operation == GpuOperation::DirectionalShadow ||
                    pass.Operation == GpuOperation::PlanarReflection;
                const bool view = scene || pass.Operation == GpuOperation::Sky ||
                    pass.Operation == GpuOperation::FullscreenGraph || pass.Operation == GpuOperation::Compute ||
                    pass.Operation == GpuOperation::NativeRender || pass.Operation == GpuOperation::NativeCompute;
                bool viewChanged = revisions.View != retained->Inputs.View;
                if (pass.Operation == GpuOperation::PlanarReflection)
                    viewChanged = revisions.View-revisions.TimeOnlyChanges !=
                                  retained->Inputs.View-retained->Inputs.TimeOnlyChanges;
                if (pass.Operation == GpuOperation::DirectionalShadow && revisions.ShadowVisibility) {
                    viewChanged = revisions.ShadowVisibility != retained->Inputs.ShadowVisibility ||
                        retained->Shadow != *frame.Shadow;
                }
                run = (graph.InputProducers[i] & mask) || pass.PreviousTextureInputsMask ||
                    (scene && (!revisions.Snapshot || revisions.Snapshot != retained->Inputs.Snapshot)) ||
                    (view && viewChanged) ||
                    (pass.Color && pass.Operation != GpuOperation::Copy &&
                     pass.ColorLoad == AttachmentLoad::Clear && clearColor != retained->ClearColor);
            }
            if (run) mask |= std::uint64_t{1} << i;
        }
        return mask;
    }();
    std::array<int,MaxGpuBuffers> borrowed;
    borrowed.fill(-1);
    std::array<id<MTLBuffer>,MaxGpuBuffers> graphBuffers{};
    for (std::size_t i = 0; i < slot.GraphBuffers.size(); ++i) {
        auto& cached = slot.GraphBuffers[i];
        if (auto& exchange=plan->Exchanges[i]) {
            const auto& spec=graph.Sharing[i];
            exchange->Poll();
            int active=-1;
            if (spec.Role==BufferRole::Write) {
                if (!independentHistory) active=exchange->Available(state.Shared->Device,spec.Pressure);
                // Skip only publication under pressure. Consumers in this graph
                // still see a fresh result in their private frame buffer.
            } else {
                if (spec.Role==BufferRole::ClearOnExit && !independentHistory &&
                    exchange->Owner.expired() && !exchange->Cleared) {
                    const auto clear=exchange->Available(state.Shared->Device,spec.Pressure);
                    if (clear>=0) {
                        auto data=exchange->Slots[clear].Data;
                        std::memset(data.contents,0,data.length);
                        exchange->Front=clear;
                        exchange->Version=++exchange->Serial;
                        exchange->Cleared=true;
                    }
                }
                active=int(exchange->Front);
            }
            if (active>=0) {
                graphBuffers[i]=exchange->Slots[active].Data;
                borrowed[i]=active;
                continue;
            }
        }
        const bool persistent = i < graph.Buffers.size() && graph.Buffers[i].Storage == GpuStorage::Retained;
        const auto bytes = i < graph.Buffers.size() && !persistent
            ? std::uint64_t{graph.Buffers[i].ElementCount} * graph.Buffers[i].Stride : 0;
        if (!(bytes && cached && cached.length == bytes)) {
            ReleaseObject(cached);
            cached = bytes ? [state.Shared->Device newBufferWithLength:bytes
                options:MTLResourceStorageModePrivate] : nil;
            if (bytes && !cached) return Status::DeviceFailed;
        }
        if (persistent) {
            auto& buffer = retained->Buffers[i];
            const auto& descriptor = graph.Buffers[i];
            if (!buffer) buffer = [state.Shared->Device
                newBufferWithLength:std::uint64_t{descriptor.ElementCount} * descriptor.Stride
                options:MTLResourceStorageModePrivate];
            if (!buffer) return Status::DeviceFailed;
            graphBuffers[i] = buffer;
        } else {
            graphBuffers[i] = cached;
        }
    }
    std::array<ImageHandle, MaxResidentImages> usedImages{};
    std::uint32_t usedImageCount = 0;
    std::array<MeshHandle, MaxResidentMeshes> usedMeshes{};
    std::uint32_t usedMeshCount = 0;
    std::vector<PreparedBatch> batches;
    std::vector<PreparedBatch> shadowBatches;
    std::vector<PreparedBatch> reflectionBatches;
    const bool drawShadow = (scheduled & plan->ShadowMask) && frame.Shadow->Enabled;
    const bool drawReflection = (scheduled & plan->ReflectionMask)!=0;
    const bool shareAuxiliary = drawShadow && drawReflection && frame.ShadowDraws &&
        frame.ReflectionDraws == frame.ShadowDraws && frame.ReflectionDrawCount == frame.ShadowDrawCount;
    const MaterialBinding defaultMaterial{};
    std::vector<ExpandedInstance> expanded;
    std::vector<std::uint32_t> order;
    std::vector<float> palettes;
    // View-local, indexed with the material index assigned after sorting.
    std::vector<std::array<float,4>> passValues;
    std::map<std::uint32_t,std::size_t> passOffsets;
    std::uint64_t expandedBytes = 0;
    std::uint32_t expandedDraws = 0;
    // The shared-device lock pins resource addresses throughout this submit.
    std::array<id<MTLTexture>,MaxResidentImages> imageTable{};
    std::array<std::uint64_t,MaxResidentImages> imageKeys{};
    const auto imageFor=[&](ImageHandle handle) {
        const auto index=handle.Value%imageKeys.size();
        if (imageKeys[index]!=handle.Value) {
            imageKeys[index]=handle.Value;
            imageTable[index]=state.FindImage(handle);
        }
        return imageTable[index];
    };
    const auto pinImages=[&](const MaterialBinding& material)->bool {
        for(unsigned i=0;i<TextureSlotCount;++i) {
            const auto handle=MaterialImage(material,i);
            if (!handle.Value) continue;
            const auto texture=imageFor(handle);
            const auto expected=SlotFormat(i)==ImageFormat::Rgba8Srgb?MTLPixelFormatRGBA8Unorm_sRGB:MTLPixelFormatRGBA8Unorm;
            if (!texture || texture.pixelFormat!=expected) return false;
            bool seen = false;
            for (std::uint32_t j = 0; j < usedImageCount; ++j)
                if (usedImages[j].Value == handle.Value) { seen = true; break; }
            if (!seen) {
                if(usedImageCount==usedImages.size())return false;
                usedImages[usedImageCount++] = handle;
            }
        }
        return true;
    };
    try {
        expanded.reserve(frame.DrawCount + (drawShadow ? frame.ShadowDrawCount : 0) +
                         (drawReflection && !shareAuxiliary ? frame.ReflectionDrawCount : 0) +
                         (frame.Geometry ? std::max(1u,frame.Geometry->DrawRangeCount) : 0));
        if (frame.Geometry) {
            const auto& geometry = *frame.Geometry;
            const auto rangeCount = geometry.DrawRangeCount
                ? geometry.DrawRangeCount : 1u;
            expandedDraws += rangeCount;
            for (std::uint32_t r = 0; r < rangeCount; ++r) {
                const auto& material = geometry.DrawRangeCount
                    ? geometry.Materials[geometry.DrawRanges[r].MaterialIndex] : defaultMaterial;
                if (!pinImages(material)) return Status::Invalid;
                auto& item = expanded.emplace_back();
                item.Key = BuildKey(material);
                item.Key.Range = r;
                item.Key.Mode = 1;
                item.Material = &material;
                expandedBytes+=sizeof(InstanceGpu)+sizeof(MaterialGpu);
            }
        }
        const auto append=[&](const DrawItem* draws,std::uint32_t count,
                              std::span<const VisibilityBounds> visibility)->Status {
        for (std::uint32_t i = 0; i < count; ++i) {
            const auto& draw = draws[i];
            const auto* mesh = state.FindMesh(draw.Mesh);
            if (!mesh || draw.BoneCount != mesh->JointCount ||
                (mesh->Ranges.empty() ? draw.MaterialCount != 0 :
                 draw.MaterialCount == 0)) return Status::Invalid;
            bool seenMesh = false;
            for (std::uint32_t j = 0; j < usedMeshCount; ++j)
                if (usedMeshes[j].Value == draw.Mesh.Value) { seenMesh = true; break; }
            if (!seenMesh) usedMeshes[usedMeshCount++] = draw.Mesh;
            const auto paletteOffset = static_cast<std::uint32_t>(palettes.size() / 16);
            if (draw.BoneCount)
                palettes.insert(palettes.end(), draw.BonePalette,
                                draw.BonePalette + draw.BoneCount * 16);
            expandedBytes += std::uint64_t{draw.BoneCount} * 16 * sizeof(float);
            if (expandedBytes > MaxFrameInstanceBytes) return Status::Invalid;
            const auto rangeCount = mesh->Ranges.empty()
                ? 1u : static_cast<std::uint32_t>(mesh->Ranges.size());
            if (rangeCount > MaxEncodedDraws - expandedDraws)
                return Status::Invalid;
            expandedDraws += rangeCount;
            for (std::uint32_t r = 0; r < rangeCount; ++r) {
                const auto materialIndex = mesh->Ranges.empty() ? 0u : mesh->Ranges[r].MaterialIndex;
                if (!mesh->Ranges.empty() && materialIndex >= draw.MaterialCount) return Status::Invalid;
                const auto& material = mesh->Ranges.empty() ? defaultMaterial : draw.Materials[materialIndex];
                if (!pinImages(material)) return Status::Invalid;
                BatchKey key=BuildKey(material);
                key.Mesh = draw.Mesh.Value;
                key.Range = r;
                key.Mode = mesh->JointCount ? 2u : 1u;
                key.DrawLayers = draw.DrawLayers;
                expandedBytes += sizeof(InstanceGpu)+sizeof(MaterialGpu);
                if (expandedBytes > MaxFrameInstanceBytes) return Status::Invalid;
                const auto group = (draw.DrawLayers & plan->BlendedLayers) ? 0 : draw.InstanceGroup;
                auto& item = expanded.emplace_back();
                item.Key = key;
                item.Material = &material;
                item.Draw = &draw;
                item.MaterialSlot = materialIndex;
                item.Group = group;
                if (!visibility.empty()) item.Bounds = &visibility[i];
                if (!mesh->RangeBounds.empty() && !plan->UsesVertexDeformation)
                    item.LocalRange = &mesh->RangeBounds[r];
                item.PaletteOffset = paletteOffset;
            }
        }
        return Status::Ok;
        };
        const auto colorStatus=append(frame.Draws,frame.DrawCount,bounds.Main);
        if(colorStatus!=Status::Ok)return colorStatus;
        const auto colorCount=expanded.size();
        const auto colorExpandedDraws=expandedDraws;
        if(drawShadow && frame.ShadowDraws) {
            const auto status=append(frame.ShadowDraws,frame.ShadowDrawCount,bounds.Auxiliary);
            if(status!=Status::Ok)return status;
        }
        const auto shadowEnd = expanded.size();
        if (drawReflection && frame.ReflectionDraws && !shareAuxiliary) {
            const auto status = append(frame.ReflectionDraws,frame.ReflectionDrawCount,bounds.Auxiliary);
            if (status != Status::Ok) return status;
        }
        // A nonzero group is an explicit order-independent segment. Sorting
        // stays inside it; Group=0 and transitions are hard ordering barriers.
        // Batch by effective program slots for this graph, never by parameter values.
        for (auto& item:expanded) {
            if (const auto* draw=item.Draw)
                for (unsigned o=0;o<draw->OverrideCount;++o) {
                    const auto& v=draw->Overrides[o];
                    if (v.MaterialIndex==item.MaterialSlot && v.PassValues.Count) item.InstanceValues=&v.PassValues;
                }
        }
        for (const auto& pass:graph.Passes) {
            if (!pass.MeshTag) continue;
            const auto index=&pass-graph.Passes.data();
            for(auto& item:expanded) {
                if (pass.DrawLayers && !(pass.DrawLayers & item.Key.DrawLayers)) continue;
                const int slotIndex=ResolveMeshMaterialSlot(pass,item.Material->PassTags,
                                                           &item.Material->PassValues,item.InstanceValues);
                if (slotIndex==-2) return Status::Invalid;
                item.Key.Slots[index]=static_cast<std::int8_t>(slotIndex);
            }
        }
        const auto key = [](const BatchKey& k) {
            return std::tie(k.Mesh,k.Images,k.Range,k.Mode,k.Shader,k.Alpha,k.DoubleSided,k.DrawLayers,k.Slots);
        };
        order.resize(expanded.size());
        std::iota(order.begin(), order.end(), 0u);
        // The selected slot has retired. Pack directly into its shared buffers
        // in GPU order, keeping instance and per-pass parameter indices aligned.
        auto* instances = expanded.empty() ? nullptr : static_cast<InstanceGpu*>(
            state.MapFrameBuffer(slot.InstanceBuffer,expanded.size()*sizeof(InstanceGpu)));
        auto* materials = expanded.empty() ? nullptr : static_cast<MaterialGpu*>(
            state.MapFrameBuffer(slot.MaterialBuffer,expanded.size()*sizeof(MaterialGpu)));
        if (!expanded.empty() && (!instances || !materials)) return Status::DeviceFailed;
        for (std::size_t begin = 0; begin < expanded.size();) {
            auto end = begin + 1;
            if (expanded[begin].Group) {
                while (end < expanded.size() && end != colorCount && end != shadowEnd &&
                    expanded[end].Group == expanded[begin].Group) ++end;
                const auto less = [&](auto a, auto b) { return key(expanded[a].Key) < key(expanded[b].Key); };
                if (!std::is_sorted(order.begin()+begin, order.begin()+end, less))
                    std::stable_sort(order.begin()+begin, order.begin()+end, less);
            }
            for (auto i = begin; i < end; ++i) {
                auto& item = expanded[order[i]];
                auto& targetBatches = i < colorCount ? batches :
                    i < shadowEnd ? shadowBatches : reflectionBatches;
                // A shared color/shadow batch needs two independent decisions.
                // Keep its world bounds even if it misses the main camera.
                VisibilityBounds worldRange{};
                auto* worldBounds = item.Bounds;
                bool outsideMain = false;
                if (item.LocalRange) {
                    if (i<colorCount)
                        outsideMain=OutsideLocalClip(*item.LocalRange,item.Draw->ClipFromLocal);
                    if (drawShadow || drawReflection) {
                        worldRange=TransformVisibilityBounds(*item.LocalRange,item.Draw->WorldFromLocal);
                        worldBounds=&worldRange;
                    }
                }
                if (targetBatches.empty() || targetBatches.back().Key != item.Key ||
                    (i == begin && begin && (item.Group || expanded[begin - 1].Group))) {
                    targetBatches.push_back({item.Key,
                        static_cast<std::uint32_t>(i), 0,
                        worldBounds ? *worldBounds : VisibilityBounds{},outsideMain});
                } else {
                    IncludeInBatch(targetBatches.back().Bounds,worldBounds);
                    targetBatches.back().OutsideMain &= outsideMain;
                }
                InstanceGpu instance{};
                auto parameters = item.Material->Parameters;
                if (const auto* draw = item.Draw) {
                    std::copy_n(draw->ClipFromLocal,16,instance.ClipFromLocal);
                    std::copy_n(draw->WorldFromLocal,16,instance.WorldFromLocal);
                    instance.PaletteOffset = item.PaletteOffset;
                    for (unsigned o=0;o<draw->OverrideCount;++o) {
                        const auto& value = draw->Overrides[o];
                        if (value.MaterialIndex != item.MaterialSlot) continue;
                        if (!ApplyOverride(parameters,value)) return Status::Invalid;
                    }
                } else {
                    std::copy_n(frame.Geometry->ClipFromLocal,16,instance.ClipFromLocal);
                }
                instance.MaterialIndex=static_cast<std::uint32_t>(i);
                std::construct_at(materials+i,BuildMaterial(*item.Material,parameters));
                std::construct_at(instances+i,instance);
                ++targetBatches.back().InstanceCount;
            }
            begin = end;
        }
        expandedDraws=colorExpandedDraws;

        const bool overrides=std::any_of(expanded.begin(),expanded.begin()+colorCount,
            [](const auto& item){return item.InstanceValues || item.Material->PassValues.Count;});
        for (const auto& pass : graph.Passes) {
            if (!pass.MeshTag) continue;
            if (!overrides) continue;
            const auto start=passValues.size();
            if (expandedBytes+(start+colorCount)*sizeof(passValues[0])>MaxFrameInstanceBytes)
                return Status::Invalid;
            passOffsets.emplace(pass.Id,start*sizeof(passValues[0]));
            passValues.resize(start+colorCount);
            for (std::size_t i=0;i<colorCount;++i) {
                const auto& item=expanded[order[i]];
                if (pass.DrawLayers && !(pass.DrawLayers&item.Key.DrawLayers)) continue;
                const auto index=item.Key.Slots[&pass-graph.Passes.data()];
                if (index<0) continue;
                auto* out=passValues[start+i].data();
                std::copy_n(pass.MeshMaterials[index].Parameters,4,out);
                for (const auto* values : {&item.Material->PassValues,item.InstanceValues}) {
                    if (!values) continue;
                    ApplyPassValues(out,*values,pass,index,false);
                    ApplyPassValues(out,*values,pass,index,true);
                }
            }
        }
    } catch (...) { return Status::DeviceFailed; }

    FullscreenFrameGpu fullscreenFrame{};
    GraphCameraHistory cameraHistory{};
    bool updateCamera = false;
    if (plan->UsesFrameConstants) {
        std::copy_n(frame.WorldFromClip,16,fullscreenFrame.WorldFromClip);
        std::copy_n(frame.CameraPosition,3,fullscreenFrame.CameraPosition);
        const auto& last = plan->CameraHistory;
        const bool continuous = !independentHistory && viewIdentity && last.Target == surface.Identity &&
            last.Width == surface.Width && last.Height == surface.Height && last.Kind == surface.Kind;
        const auto now = std::chrono::steady_clock::now();
        cameraHistory.Target = surface.Identity;
        cameraHistory.Width = surface.Width;
        cameraHistory.Height = surface.Height;
        cameraHistory.Kind = surface.Kind;
        cameraHistory.Last = now;
        const bool validCamera = InvertClip(frame.WorldFromClip,cameraHistory.ClipFromWorld.data());
        if (plan->UsesVertexDeformation && !validCamera) return Status::Invalid;
        updateCamera = validCamera && !independentHistory && viewIdentity;
        if (independentHistory) fullscreenFrame.Temporal[0] = static_cast<float>(last.Elapsed);
        if (continuous && validCamera) {
            const double delta = std::clamp(std::chrono::duration<double>(now-last.Last).count(),0.0,0.1);
            cameraHistory.Elapsed = last.Elapsed + delta;
            std::copy(last.ClipFromWorld.begin(),last.ClipFromWorld.end(),fullscreenFrame.PreviousClipFromWorld);
            fullscreenFrame.Temporal[0] = static_cast<float>(cameraHistory.Elapsed);
            fullscreenFrame.Temporal[1] = static_cast<float>(delta);
            fullscreenFrame.Temporal[2] = 1.f;
        }
        if (effectSeconds >= 0.f) fullscreenFrame.Temporal[0] = effectSeconds;
        if (frame.Lighting) {
            const Light* sun = nullptr;
            if (hasShadow && frame.Shadow->Enabled) {
                sun = &frame.Lighting->Lights[frame.Shadow->LightIndex];
                std::copy_n(frame.Shadow->ClipFromWorld,16,fullscreenFrame.ShadowClipFromWorld);
                fullscreenFrame.SunRadiance[3] = 1.f;
            } else if (frame.Lighting->Count) {
                const auto* end = frame.Lighting->Lights + frame.Lighting->Count;
                const auto* first = std::find_if(frame.Lighting->Lights,end,[](const Light& light) {
                    return light.Kind == LightKind::Directional && light.Enabled;
                });
                if (first != end) sun = first;
            }
            if (sun) {
                const auto length = std::hypot(sun->Direction[0],sun->Direction[1],sun->Direction[2]);
                for (unsigned i = 0; i < 3; ++i) {
                    fullscreenFrame.SunDirection[i] = -sun->Direction[i] / length;
                    fullscreenFrame.SunRadiance[i] = Linear(sun->Color[i]) * sun->Intensity;
                }
                fullscreenFrame.SunDirection[3] = 1.f;
            }
        }
    }
    id<MTLTexture> texture = nil;
    id<CAMetalDrawable> drawable = nil;
    CAMetalLayer* surfaceLayer = nil;
    TimingStamp drawableStart{};
    TimingStamp drawableEnd{};
    const MTLPixelFormat format = surface.Kind == TargetKind::MacOSLayer
        ? MTLPixelFormatBGRA8Unorm : MTLPixelFormatRGBA8Unorm;
    std::shared_ptr<TextureHistory> history;
    if (plan->UsesHistory) {
        history = independentHistory ? nullptr : plan->History;
        if (!history || history->Target != surface.Identity || history->Kind != surface.Kind ||
            history->Width != surface.Width || history->Height != surface.Height) {
            try {
                history = std::make_shared<TextureHistory>();
            } catch (...) { return Status::DeviceFailed; }
            history->Target = surface.Identity;
            history->Kind = surface.Kind;
            history->Width = surface.Width;
            history->Height = surface.Height;
        }
    }
    const auto historyWrite = history ? 1u - history->Current : 0u;
    fullscreenFrame.Temporal[3] = history && history->Initialized;
    CAMetalLayer* windowLayer = surface.Kind == TargetKind::MacOSLayer
        ? static_cast<CAMetalLayer*>(surface.NativeSurface) : nil;
    if (windowLayer && windowLayer.device &&
        ![windowLayer.device isEqual:state.Shared->Device]) return Status::Invalid;
    id<MTLCommandBuffer> command = [[state.Shared->Queue commandBuffer] retain];
    id<MTLBuffer> vertices = nil;
    id<MTLBuffer> indices = nil;
    if (!command) {
        std::fprintf(stderr, "Render Metal command allocation failed\n");
        return Status::DeviceFailed;
    }
    if ((windowLayer || history || retained) && !command.retainedReferences) {
        ReleaseObject(command);
        return Status::DeviceFailed;
    }

    id<MTLBuffer> instanceBuffer = nil;
    id<MTLBuffer> paletteBuffer = nil;
    MTLRenderPassDescriptor* pass = nil;
    id<MTLRenderCommandEncoder> encoder = nil;
    std::array<id<MTLTexture>,MaxGpuResources> graphTextures{};
    const auto nonReceivers=frame.Lighting && ReadProbes(*frame.Lighting) ?
        reinterpret_cast<const ProbedLighting*>(frame.Lighting)->NonReceiverLayers : 0;
    ShadowGpu shadow{};
    std::uint32_t shadowDrawCalls=0;
    std::uint32_t colorDrawCalls=0,colorInstances=0;
    if(frame.Shadow) {
        std::copy_n(frame.Shadow->ClipFromWorld,16,shadow.Clip);
        shadow.Params[0]=frame.Shadow->DepthBias;shadow.Params[1]=frame.Shadow->NormalBias;
        for(const auto& p:graph.Passes)if(p.Operation==GpuOperation::DirectionalShadow)
            shadow.Params[2]=p.Parameters[0];
        shadow.Meta[0]=frame.Shadow->Enabled;shadow.Meta[1]=frame.Shadow->LightIndex;
    }
    Status failureStatus = Status::DeviceFailed;
    if (!expanded.empty()) instanceBuffer = slot.InstanceBuffer;
    if (!palettes.empty()) {
        if (!state.WriteFrameBuffer(slot.PaletteBuffer, palettes.data(),
                palettes.size() * sizeof(float))) goto failed;
        paletteBuffer = slot.PaletteBuffer;
    }
    if(!passValues.empty() && !state.WriteFrameBuffer(slot.PassValueBuffer,passValues.data(),
        passValues.size()*sizeof(passValues[0])))goto failed;

    for (std::size_t i=0;i<graph.Resources.size();++i) {
        const auto& r=graph.Resources[i];
        auto& samples=slot.Multisample[i];
        if (r.Storage!=GpuStorage::FrameMsaa2) { ReleaseObject(samples); samples=nil; }
        if (r.Format == GpuFormat::TargetColor || r.Storage == GpuStorage::Retained || r.Storage == GpuStorage::History) {
            ReleaseObject(slot.GraphTextures[i]);
            slot.GraphTextures[i] = nil;
        }
        if(r.Format==GpuFormat::TargetColor)continue;
        if (graph.TextureOwners[i]!=i) {
            ReleaseObject(slot.GraphTextures[i]);
            slot.GraphTextures[i]=nil;
            graphTextures[i]=graphTextures[graph.TextureOwners[i]];
            continue;
        }
        const auto width = TextureExtent(r.Width, surface.Width, r.ScaleDivisor);
        const auto height = TextureExtent(r.Height, surface.Height, r.ScaleDivisor);
        const auto pixelFormat = TextureFormat(r.Format, format);
        if (r.Storage == GpuStorage::History) {
            auto& pair = history->Pairs[i];
            if (!history->Initialized) {
                auto* descriptor = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:pixelFormat
                    width:width height:height mipmapped:NO];
                descriptor.storageMode = MTLStorageModePrivate;
                descriptor.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
                for (auto& item : pair) {
                    item = [state.Shared->Device newTextureWithDescriptor:descriptor];
                    if (!item) goto failed;
                }
                auto* clear = [MTLRenderPassDescriptor renderPassDescriptor];
                clear.colorAttachments[0].texture = pair[history->Current];
                clear.colorAttachments[0].loadAction = MTLLoadActionClear;
                clear.colorAttachments[0].storeAction = MTLStoreActionStore;
                clear.colorAttachments[0].clearColor = MTLClearColorMake(0,0,0,0);
                auto initial = [command renderCommandEncoderWithDescriptor:clear];
                if (!initial) goto failed;
                [initial endEncoding];
            }
            graphTextures[i] = pair[historyWrite];
            continue;
        }
        auto& cached=r.Storage == GpuStorage::Retained ? retained->Textures[i] : slot.GraphTextures[i];
        const bool levels=plan->MirrorMips[i] && (width>1 || height>1);
        if(!cached || cached.width!=width || cached.height!=height || cached.pixelFormat!=pixelFormat ||
           (cached.mipmapLevelCount>1)!=levels) {
            auto* descriptor=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:pixelFormat
                width:width height:height mipmapped:levels];
            descriptor.storageMode=MTLStorageModePrivate;
            descriptor.usage=MTLTextureUsageRenderTarget|MTLTextureUsageShaderRead;
            auto replacement=[state.Shared->Device newTextureWithDescriptor:descriptor];
            if(!replacement)goto failed;
            ReleaseObject(cached);cached=replacement;
        }
        if (r.Storage==GpuStorage::FrameMsaa2 &&
            (!samples || samples.width!=width || samples.height!=height || samples.pixelFormat!=pixelFormat)) {
            auto* desc=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:pixelFormat
                width:width height:height mipmapped:NO];
            desc.textureType=MTLTextureType2DMultisample;
            desc.sampleCount=2;
            desc.storageMode=MTLStorageModePrivate;
            desc.usage=MTLTextureUsageRenderTarget;
            auto next=[state.Shared->Device newTextureWithDescriptor:desc];
            if(!next)goto failed;
            ReleaseObject(samples); samples=next;
        }
        graphTextures[i]=cached;
    }
    for (std::size_t i = graph.Resources.size(); i < slot.GraphTextures.size(); ++i) {
        ReleaseObject(slot.Multisample[i]);slot.Multisample[i]=nil;
        ReleaseObject(slot.GraphTextures[i]);
        slot.GraphTextures[i] = nil;
    }
    if (frame.Geometry) {
        const auto& geometry=*frame.Geometry;
        vertices=[state.Shared->Device newBufferWithBytes:geometry.Vertices
            length:sizeof(Vertex)*geometry.VertexCount options:MTLResourceStorageModeShared];
        indices=[state.Shared->Device newBufferWithBytes:geometry.Indices
            length:sizeof(std::uint32_t)*geometry.IndexCount options:MTLResourceStorageModeShared];
        if(!vertices || !indices)goto failed;
    }
    if (windowLayer) {
        surfaceLayer = [windowLayer retain];
        if (windowLayer.device!=state.Shared->Device) windowLayer.device=state.Shared->Device;
        if (windowLayer.pixelFormat!=format) windowLayer.pixelFormat=format;
        const bool framebufferOnly=!plan->CopiesTarget;
        if (windowLayer.framebufferOnly!=framebufferOnly) windowLayer.framebufferOnly=framebufferOnly;
        if (!windowLayer.allowsNextDrawableTimeout) windowLayer.allowsNextDrawableTimeout=YES;
        if (const char* probe = std::getenv("TYE_TEST_METAL_UNSYNCED");
            probe && std::strcmp(probe, "1") == 0)
            windowLayer.displaySyncEnabled = NO;
        const auto size=CGSizeMake(surface.Width,surface.Height);
        if (!CGSizeEqualToSize(windowLayer.drawableSize,size)) windowLayer.drawableSize=size;
    } else {
        MTLTextureDescriptor* descriptor = [MTLTextureDescriptor
            texture2DDescriptorWithPixelFormat:format width:surface.Width
            height:surface.Height mipmapped:NO];
        descriptor.storageMode = MTLStorageModeShared;
        descriptor.usage = MTLTextureUsageRenderTarget;
        texture = [state.Shared->Device newTextureWithDescriptor:descriptor];
    }
    if (!windowLayer && !texture) {
        std::fprintf(stderr, "Render Metal texture allocation failed\n");
        goto failed;
    }
    {
    const auto textureFor=[&](std::uint32_t resourceId, bool previous = false)->id<MTLTexture> {
        const auto i=plan->TextureSlot(resourceId);
        if (i==MaxGpuResources) return nil;
        if (previous) return history->Pairs[i][history->Current];
        return graph.Resources[i].Format==GpuFormat::TargetColor?texture:graphTextures[i];
    };
    const auto bufferFor = [&](std::uint32_t resourceId) -> id<MTLBuffer> {
        const auto i=plan->BufferSlot(resourceId);
        return i==MaxGpuBuffers ? nil : graphBuffers[i];
    };
    std::uint32_t activeColor=0,activeDepth=0;
    bool presentRequested=false;
    const auto closeEncoder=[&] {
        if(encoder){[encoder endEncoding];encoder=nil;}
        activeColor=activeDepth=0;
    };
    const auto invokeNative = [&](const GpuPass& pass,void* nativeEncoder) {
        const auto provider = plan->NativePasses.find(pass.Id);
        if (provider == plan->NativePasses.end()) return false;
        const auto describe = [&](std::uint32_t resource,bool previous,NativeGpuAccess access) {
            auto borrowed = textureFor(resource,previous);
            return NativeGpuTexture{static_cast<void*>(borrowed),resource,static_cast<std::uint32_t>(borrowed.width),
                static_cast<std::uint32_t>(borrowed.height),resource ? plan->FormatOf(resource) : GpuFormat{},access};
        };
        NativeGpuPassContext context{};
        context.Operation = pass.Operation;
        context.Pass = pass.Id;
        context.Entry = pass.NativeEntry;
        context.View = viewIdentity;
        context.Device = static_cast<void*>(state.Shared->Device);
        context.Encoder = nativeEncoder;
        context.Width = surface.Width;
        context.Height = surface.Height;
        context.TextureCount = pass.TextureInputCount;
        context.BufferCount = pass.BufferCount;
        std::copy_n(pass.Parameters,4,context.Parameters);
        std::copy_n(frame.WorldFromClip,16,context.WorldFromClip);
        std::copy_n(frame.CameraPosition,3,context.CameraPosition);
        if (pass.Color)
            context.Color = describe(pass.Color,false,pass.ColorLoad == AttachmentLoad::Load
                ? NativeGpuAccess::ReadWrite : NativeGpuAccess::Write);
        if (pass.Depth)
            context.Depth = describe(pass.Depth,false,pass.DepthLoad == AttachmentLoad::Load
                ? NativeGpuAccess::ReadWrite : NativeGpuAccess::Write);
        if (pass.Color || pass.Depth) {
            const auto& attachment = pass.Color ? context.Color : context.Depth;
            context.Width = attachment.Width;
            context.Height = attachment.Height;
        }
        for (unsigned slot = 0; slot < context.TextureCount; ++slot)
            context.Textures[slot] = describe(pass.TextureInputs[slot],
                (pass.PreviousTextureInputsMask & (1u << slot)) != 0,NativeGpuAccess::Read);
        for (unsigned slot = 0; slot < context.BufferCount; ++slot) {
            const auto id = pass.Buffers[slot];
            const auto descriptor = std::find_if(graph.Buffers.begin(),graph.Buffers.end(),
                [id](const auto& value) { return value.Id == id; });
            context.Buffers[slot] = {static_cast<void*>(bufferFor(id)),id,descriptor->ElementCount,descriptor->Stride,
                (pass.BufferWriteMask & (1u << slot)) ? NativeGpuAccess::Write : NativeGpuAccess::Read};
        }
        return provider->second.Api->Encode(&context) == 1;
    };
    const auto drawBatches=[&](const std::vector<PreparedBatch>& draws,bool depthOnly,
                               id<MTLTexture> shadowMap, MTLPixelFormat colorFormat,
                               const SceneViewGpu& sceneView, const LightingGpu& sceneLighting,
                               const GpuPass& drawPass,
                               const MetalGpuPlan::GraphicsProgram* custom = nullptr,
                               const Frustum* frustum = nullptr,
                               const float* clipPlane = nullptr)->bool {
        const auto offset=passOffsets.find(drawPass.Id);
        const auto sampleCount=plan->Samples(drawPass.Color);
        std::array<float,4> oppositePlane{};
        if (clipPlane)
            for (unsigned i=0;i<4;++i) oppositePlane[i]=-clipPlane[i];
        const PreparedBatch* previous=nullptr;
        id<MTLRenderPipelineState> boundPipeline=nil;
        const SharedDevice::Impl::ResidentMesh* mesh=nullptr;
        bool wasDeformed=false;
        for(std::size_t batchIndex=0;batchIndex<draws.size();++batchIndex) {
            const auto& batch=draws[batchIndex];
            if (drawPass.DrawLayers && !(drawPass.DrawLayers & batch.Key.DrawLayers)) continue;
            if (drawPass.Operation==GpuOperation::MeshGraph && plan->ProbeLayers &&
                !(plan->ProbeLayers & batch.Key.DrawLayers)) continue;
            if (!frustum && batch.OutsideMain) continue;
            if ((frustum && OutsideFrustum(batch.Bounds, *frustum)) ||
                (clipPlane && OutsidePlane(batch.Bounds, clipPlane))) continue;
            const auto* selected = custom;
            const float* parameters = drawPass.Parameters;
            std::uint32_t useModelInputs = 1;
            if (drawPass.MeshTag) {
                const int slotIndex = batch.Key.Slots[&drawPass-graph.Passes.data()];
                if (slotIndex < 0) continue;
                const auto& material = drawPass.MeshMaterials[slotIndex];
                selected = plan->RoutedMeshPasses.at(drawPass.Id)[slotIndex];
                parameters = material.Parameters;
                useModelInputs = material.Shader ? material.UseModelInputs : 1u;
            }
            const bool newMesh=!previous || batch.Key.Mesh!=previous->Key.Mesh;
            if (newMesh) mesh=batch.Key.Mesh?state.FindMesh(MeshHandle{batch.Key.Mesh}):nullptr;
            if(batch.Key.Mesh && !mesh)return false;
            // Bypass per-fragment mirror clipping only when the whole batch
            // is strictly on the visible side. Intersections keep clipping.
            const bool opaque = batch.Key.Alpha==AlphaMode::Opaque &&
                (!sceneLighting.Counts[1] || (clipPlane && OutsidePlane(batch.Bounds,oppositePlane)));
            const auto pipeline = selected ? selected->Formats[ColorFormatIndex(colorFormat)][batch.Key.Mode == 2] :
                depthOnly ? state.ShadowPipeline(batch.Key.Mode==2,
                    batch.Key.Alpha==AlphaMode::Opaque ? Impl::Caster::Opaque :
                    batch.Key.Images[0] ? Impl::Caster::TexturedClip : Impl::Caster::Clip) :
                    state.Pipeline(colorFormat,opaque,
                                   batch.Key.Mode,shadowMap!=nil,sampleCount);
            if(!pipeline)return false;
            if (pipeline!=boundPipeline) {
                [encoder setRenderPipelineState:pipeline];
                boundPipeline=pipeline;
            }
            const std::uint32_t mode[]{useModelInputs,offset!=passOffsets.end()};
            if (selected) {
                if (mode[1]) [encoder setFragmentBuffer:slot.PassValueBuffer offset:offset->second atIndex:0];
                else [encoder setFragmentBytes:parameters length:sizeof(drawPass.Parameters) atIndex:0];
                [encoder setFragmentBytes:mode length:sizeof(mode) atIndex:5];
            }
            if (!previous) {
                [encoder setDepthStencilState:drawPass.MeshBlend == GpuMeshBlend::Opaque
                    ? state.Shared->DepthState : state.Shared->ReadOnlyDepthState];
                [encoder setFrontFacingWinding:sceneView.Mode[0] ? MTLWindingClockwise : MTLWindingCounterClockwise];
                [encoder setVertexBuffer:instanceBuffer offset:0 atIndex:1];
                [encoder setFragmentBuffer:slot.MaterialBuffer offset:0 atIndex:2];
                if (!depthOnly) {
                    [encoder setFragmentBytes:&sceneLighting length:sizeof(sceneLighting) atIndex:1];
                    [encoder setFragmentBytes:volumes length:sizeof(*volumes) atIndex:6];
                    if (shadowMap) [encoder setFragmentTexture:shadowMap atIndex:6];
                }
            }
            if (!previous || previous->Key.DoubleSided!=batch.Key.DoubleSided || drawPass.MeshTag)
                [encoder setCullMode:(!useModelInputs || batch.Key.DoubleSided)?MTLCullModeNone:MTLCullModeBack];
            if (newMesh) {
                [encoder setVertexBuffer:mesh?mesh->Vertices:vertices offset:0 atIndex:0];
                if(batch.Key.Mode==2) {
                    [encoder setVertexBuffer:paletteBuffer offset:0 atIndex:2];
                    [encoder setVertexBuffer:mesh->Influences offset:0 atIndex:3];
                }
            }
            // Deformation and ordinary vertex functions share slots 4 and 5.
            if (!previous || wasDeformed) {
                [encoder setVertexBytes:&shadow length:sizeof(shadow) atIndex:4];
                if (!depthOnly) [encoder setVertexBytes:&sceneView length:sizeof(sceneView) atIndex:5];
            }
            wasDeformed=selected && selected->Deforms;
            if (selected && selected->Deforms) {
                auto deformView = sceneView;
                std::copy_n(cameraHistory.ClipFromWorld.data(),16,deformView.ClipFromWorld);
                [encoder setVertexBytes:&deformView length:sizeof(deformView) atIndex:5];
                [encoder setVertexBytes:&fullscreenFrame length:sizeof(fullscreenFrame) atIndex:6];
                [encoder setVertexBytes:&mode[1] length:sizeof(mode[1]) atIndex:4];
                if (mode[1]) [encoder setVertexBuffer:slot.PassValueBuffer offset:offset->second atIndex:7];
                else [encoder setVertexBytes:parameters length:sizeof(drawPass.Parameters) atIndex:7];
                for (std::uint32_t slotIndex = 0; slotIndex < drawPass.TextureInputCount; ++slotIndex)
                    [encoder setVertexTexture:textureFor(drawPass.TextureInputs[slotIndex],
                        (drawPass.PreviousTextureInputsMask & (1u << slotIndex)) != 0) atIndex:8+slotIndex];
                for (std::uint32_t slotIndex = 0; slotIndex < drawPass.BufferCount; ++slotIndex)
                    [encoder setVertexBuffer:bufferFor(drawPass.Buffers[slotIndex]) offset:0 atIndex:8+slotIndex];
            }
            for(unsigned i=0;i<(depthOnly?1u:TextureSlotCount);++i) {
                if (previous && previous->Key.Images[i]==batch.Key.Images[i]) continue;
                [encoder setFragmentTexture:batch.Key.Images[i]?imageFor(ImageHandle{batch.Key.Images[i]}):nil atIndex:i];
            }
            if (!depthOnly && shadowMap && (!previous ||
                ((previous->Key.DrawLayers ^ batch.Key.DrawLayers) & nonReceivers))) {
                auto receiver=shadow;
                if (batch.Key.DrawLayers & nonReceivers) receiver.Meta[0]=0;
                [encoder setFragmentBytes:&receiver length:sizeof(receiver) atIndex:3];
            }
            previous=&batch;
            auto range=mesh?(mesh->Ranges.empty()?DrawRange{0,mesh->IndexCount,0}:mesh->Ranges[batch.Key.Range]):
                (frame.Geometry->DrawRangeCount?frame.Geometry->DrawRanges[batch.Key.Range]:
                 DrawRange{0,frame.Geometry->IndexCount,0});
            // Only opaque depth ignores material attributes. Consecutive
            // ranges of one draw share the transform and the same layer mask.
            if (depthOnly && frustum && mesh && !mesh->RangeBounds.empty() &&
                batch.InstanceCount==1 && batch.Key.Alpha==AlphaMode::Opaque) {
                const auto& first=expanded[order[batch.FirstInstance]];
                unsigned nextRange=batch.Key.Range+1;
                while (batchIndex+1<draws.size()) {
                    const auto& next=draws[batchIndex+1];
                    if (next.InstanceCount!=1 || next.Key.Range!=nextRange ||
                        next.Key.Alpha!=AlphaMode::Opaque || next.Key.DoubleSided!=batch.Key.DoubleSided) break;
                    const auto& other=expanded[order[next.FirstInstance]];
                    if (other.Draw!=first.Draw || OutsideFrustum(next.Bounds,*frustum)) break;
                    range.IndexCount+=mesh->Ranges[nextRange++].IndexCount;
                    ++batchIndex;
                }
            }
            [encoder drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexCount:range.IndexCount
                indexType:MTLIndexTypeUInt32 indexBuffer:mesh?mesh->Indices:indices
                indexBufferOffset:std::uint64_t{range.FirstIndex}*sizeof(std::uint32_t)
                instanceCount:batch.InstanceCount baseVertex:0 baseInstance:batch.FirstInstance];
            if(depthOnly)++shadowDrawCalls;
            else {++colorDrawCalls;colorInstances+=batch.InstanceCount;}
        }
        return true;
    };
    const auto bindGraphInputs = [&](const GpuPass& programmable, id<MTLTexture> target,
                                    unsigned textureBase, unsigned frameSlot) {
        fullscreenFrame.OutputSize[0] = static_cast<float>(target.width);
        fullscreenFrame.OutputSize[1] = static_cast<float>(target.height);
        fullscreenFrame.OutputSize[2] = 1.f / fullscreenFrame.OutputSize[0];
        fullscreenFrame.OutputSize[3] = 1.f / fullscreenFrame.OutputSize[1];
        [encoder setFragmentBytes:&fullscreenFrame length:sizeof(fullscreenFrame) atIndex:frameSlot];
        [encoder setFragmentBytes:programmable.Parameters length:sizeof(programmable.Parameters) atIndex:0];
        for (std::uint32_t i = 0; i < programmable.TextureInputCount; ++i)
            [encoder setFragmentTexture:textureFor(programmable.TextureInputs[i],
                (programmable.PreviousTextureInputsMask & (1u << i)) != 0) atIndex:textureBase+i];
        for (std::uint32_t i = 0; i < programmable.BufferCount; ++i)
            [encoder setFragmentBuffer:bufferFor(programmable.Buffers[i]) offset:0 atIndex:8+i];
    };
    const auto drawSky = [&](MTLPixelFormat colorFormat, const LightingGpu& sceneLighting) {
        if (!hasSky) return true;
        const auto pipeline = state.SkyPipeline(colorFormat,plan->Samples(activeColor));
        if (!pipeline) return false;
        [encoder setRenderPipelineState:pipeline];
        [encoder setDepthStencilState:nil];
        [encoder setCullMode:MTLCullModeNone];
        [encoder setFragmentBytes:&sceneLighting length:sizeof(sceneLighting) atIndex:1];
        [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        ++colorDrawCalls;
        return true;
    };
    const auto sampleCompute = [&](unsigned id) {
        if (!slot.Samples.Buffer) return [command computeCommandEncoder];
        auto d=[MTLComputePassDescriptor computePassDescriptor];
        slot.Samples.Attach(d,id);
        return [command computeCommandEncoderWithDescriptor:d];
    };
    const auto sampleBlit = [&](unsigned id) {
        if (!slot.Samples.Buffer) return [command blitCommandEncoder];
        auto d=[MTLBlitPassDescriptor blitPassDescriptor];
        slot.Samples.Attach(d,id);
        return [command blitCommandEncoderWithDescriptor:d];
    };
    const SceneViewGpu mainView{};
    for (std::size_t index = 0; index < graph.Passes.size(); ++index) {
        if (!(scheduled & (std::uint64_t{1} << index))) continue;
        const auto& p = graph.Passes[index];
        // Offscreen work can be encoded while the layer recycles a drawable.
        // Acquire once, immediately before the first scheduled window access.
        if (windowLayer && !drawable && (p.Color==plan->TargetId || p.Source==plan->TargetId)) {
            drawableStart=timing ? SampleTiming() : TimingStamp{};
            drawable=[[windowLayer nextDrawable] retain];
            if (timing) drawableEnd=SampleTiming();
            if (!drawable || drawable.texture.width!=surface.Width ||
                drawable.texture.height!=surface.Height) {
                failureStatus=Status::Invalid;
                goto failed;
            }
            texture=[drawable.texture retain];
        }
        if(p.Operation==GpuOperation::Output) {
            closeEncoder();presentRequested=true;continue;
        }
        if (p.Operation == GpuOperation::Upload) {
            closeEncoder();
            const auto& bytes = plan->Uploads[index];
            auto destination = bufferFor(p.Buffers[0]);
            id<MTLBuffer> staging = nil;
            if (!bytes.empty()) {
                staging = [state.Shared->Device newBufferWithBytes:bytes.data() length:bytes.size()
                                                         options:MTLResourceStorageModeShared];
                if (!staging) goto failed;
            }
            id<MTLBlitCommandEncoder> blit = sampleBlit(p.Id);
            if (!blit) { [staging release]; goto failed; }
            if (staging) {
                [blit copyFromBuffer:staging sourceOffset:0 toBuffer:destination destinationOffset:0 size:bytes.size()];
                [staging release];
            }
            if (bytes.size() < destination.length)
                [blit fillBuffer:destination range:NSMakeRange(bytes.size(),destination.length-bytes.size()) value:0];
            [blit endEncoding];
            continue;
        }
        if(p.Operation==GpuOperation::Copy) {
            closeEncoder();
            id<MTLBlitCommandEncoder> blit=sampleBlit(p.Id);
            if(!blit)goto failed;
            auto source=textureFor(p.Source),destination=textureFor(p.Color);
            [blit copyFromTexture:source sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0,0,0)
                sourceSize:MTLSizeMake(source.width,source.height,1)
                toTexture:destination destinationSlice:0 destinationLevel:0 destinationOrigin:MTLOriginMake(0,0,0)];
            [blit endEncoding];continue;
        }
        if (p.Operation == GpuOperation::NativeCompute) {
            closeEncoder();
            const auto compute = sampleCompute(p.Id);
            if (!compute) goto failed;
            const bool accepted = invokeNative(p,static_cast<void*>(compute));
            [compute endEncoding];
            if (!accepted) { failureStatus = Status::Invalid; goto failed; }
            continue;
        }
        if (p.Operation == GpuOperation::Compute) {
            closeEncoder();
            const auto found = plan->ComputePasses.find(p.Id);
            if (found == plan->ComputePasses.end()) goto failed;
            const auto pipeline = *found->second;
            const auto compute = sampleCompute(p.Id);
            if (!compute) goto failed;
            compute.label = [NSString stringWithFormat:@"TYE graph %llu compute %u",
                static_cast<unsigned long long>(graph.Identity),p.Id];
            [compute setComputePipelineState:pipeline];
            fullscreenFrame.OutputSize[0] = static_cast<float>(surface.Width);
            fullscreenFrame.OutputSize[1] = static_cast<float>(surface.Height);
            fullscreenFrame.OutputSize[2] = 1.f / fullscreenFrame.OutputSize[0];
            fullscreenFrame.OutputSize[3] = 1.f / fullscreenFrame.OutputSize[1];
            [compute setBytes:p.Parameters length:sizeof(p.Parameters) atIndex:0];
            [compute setBytes:&fullscreenFrame length:sizeof(fullscreenFrame) atIndex:1];
            for (std::uint32_t i = 0; i < p.TextureInputCount; ++i)
                [compute setTexture:textureFor(p.TextureInputs[i],
                    (p.PreviousTextureInputsMask & (1u << i)) != 0) atIndex:i];
            for (std::uint32_t i = 0; i < p.BufferCount; ++i)
                [compute setBuffer:bufferFor(p.Buffers[i]) offset:0 atIndex:8+i];
            const auto threads = std::min<NSUInteger>(pipeline.threadExecutionWidth,p.WorkItems);
            [compute dispatchThreads:MTLSizeMake(p.WorkItems,1,1)
                  threadsPerThreadgroup:MTLSizeMake(threads,1,1)];
            [compute endEncoding];
            continue;
        }
        // Fuse compatible logical passes into one Metal encoder. Their graph
        // order and resource rules remain authoritative; no fixed side path.
        if(encoder && (p.Operation == GpuOperation::NativeRender ||
            activeColor!=p.Color || activeDepth!=p.Depth ||
            p.ColorLoad!=AttachmentLoad::Load || p.DepthLoad!=AttachmentLoad::Load ||
            p.ColorStore!=AttachmentStore::Store || p.DepthStore!=AttachmentStore::Store))closeEncoder();
        if(!encoder) {
            pass=[MTLRenderPassDescriptor renderPassDescriptor];
            if(p.Color) {
                pass.colorAttachments[0].texture=textureFor(p.Color);
                pass.colorAttachments[0].loadAction=p.ColorLoad==AttachmentLoad::Clear?MTLLoadActionClear:MTLLoadActionLoad;
                pass.colorAttachments[0].storeAction=p.ColorStore==AttachmentStore::Store?MTLStoreActionStore:MTLStoreActionDontCare;
                pass.colorAttachments[0].clearColor=MTLClearColorMake(frame.ClearRed,frame.ClearGreen,frame.ClearBlue,frame.ClearAlpha);
            }
            if(p.Depth) {
                pass.depthAttachment.texture=textureFor(p.Depth);
                pass.depthAttachment.loadAction=p.DepthLoad==AttachmentLoad::Clear?MTLLoadActionClear:MTLLoadActionLoad;
                pass.depthAttachment.storeAction=p.DepthStore==AttachmentStore::Store?MTLStoreActionStore:MTLStoreActionDontCare;
                pass.depthAttachment.clearDepth=1;
            }
            // Keep multisample data across interruptions (glass/depth capture).
            // All consumers see the resolved, single-sample resource.
            if (plan->Samples(p.Color)==2) {
                // A resolved consumer needs only the single-sample image.
                // Preserve sample planes if another encoder loads the attachment.
                std::size_t next=index+1;
                for (;next<graph.Passes.size();++next) {
                    const auto& q=graph.Passes[next];
                    if (q.Color!=p.Color || q.Depth!=p.Depth ||
                        q.ColorLoad!=AttachmentLoad::Load || q.DepthLoad!=AttachmentLoad::Load ||
                        q.ColorStore!=AttachmentStore::Store || q.DepthStore!=AttachmentStore::Store) break;
                }
                const auto store=[&](unsigned id,bool depth) {
                    for (std::size_t j=next;j<graph.Passes.size();++j) {
                        const auto& later=graph.Passes[j];
                        if ((depth?later.Depth:later.Color)!=id) continue;
                        if ((depth?later.DepthLoad:later.ColorLoad)==AttachmentLoad::Load)
                            return MTLStoreActionStoreAndMultisampleResolve;
                        break;
                    }
                    return MTLStoreActionMultisampleResolve;
                };
                for (size_t i=0;i<graph.Resources.size();++i) {
                    if (graph.Resources[i].Id==p.Color) {
                        auto a=pass.colorAttachments[0];
                        a.resolveTexture=a.texture;
                        a.texture=slot.Multisample[i];
                        if(p.ColorStore==AttachmentStore::Store)a.storeAction=store(p.Color,false);
                    } else if (graph.Resources[i].Id==p.Depth) {
                        auto a=pass.depthAttachment;
                        a.resolveTexture=a.texture;
                        a.texture=slot.Multisample[i];
                        a.depthResolveFilter=MTLMultisampleDepthResolveFilterMin;
                        if(p.DepthStore==AttachmentStore::Store)a.storeAction=store(p.Depth,true);
                    }
                }
            }
            if (slot.Samples.Buffer) slot.Samples.Render(pass,p.Id);
            encoder=[command renderCommandEncoderWithDescriptor:pass];
            if(!encoder)goto failed;
            encoder.label=[NSString stringWithFormat:@"TYE graph %llu pass %u",
                static_cast<unsigned long long>(graph.Identity),p.Id];
            activeColor=p.Color;activeDepth=p.Depth;
        }
        if (slot.Samples.Count) slot.Samples.Ranges[slot.Samples.Count-1].Last=p.Id;
        const auto colorTarget = textureFor(p.Color);
        const auto colorFormat = colorTarget ? colorTarget.pixelFormat : MTLPixelFormatInvalid;
        lighting.Counts[2] = p.Operation==GpuOperation::Forward ? static_cast<unsigned>(p.Parameters[0]) : 0;
        if (p.Operation == GpuOperation::Forward)
            std::copy_n(p.Parameters, 4, lighting.SurfaceControls);
        else
            std::fill_n(lighting.SurfaceControls, 4, 0.f);
        lighting.Counts[3] = colorFormat == MTLPixelFormatRGBA16Float;
        switch(p.Operation) {
            case GpuOperation::NativeRender:
                if (!invokeNative(p,static_cast<void*>(encoder))) {
                    failureStatus = Status::Invalid;
                    goto failed;
                }
                closeEncoder();
                break;
            case GpuOperation::Clear:break;
            case GpuOperation::Sky:
                if (!drawSky(colorFormat,lighting)) goto failed;
                break;
            case GpuOperation::Forward:
                if(!drawBatches(batches,false,p.SampleDepth?textureFor(p.SampleDepth):nil,
                    colorFormat,mainView,lighting,p))goto failed;
                break;
            case GpuOperation::MeshGraph: {
                if (p.MeshTag) {
                    bindGraphInputs(p,colorTarget,8,4);
                    if (!drawBatches(batches,false,p.SampleDepth?textureFor(p.SampleDepth):nil,
                                     colorFormat,mainView,lighting,p)) goto failed;
                    break;
                }
                const auto shader = plan->ProgrammablePasses.find(p.Id);
                if (shader == plan->ProgrammablePasses.end()) goto failed;
                bindGraphInputs(p,colorTarget,8,4);
                if (!drawBatches(batches,false,nil,colorFormat,mainView,lighting,p,shader->second)) goto failed;
                break;
            }
            case GpuOperation::PlanarReflection: {
                SceneViewGpu mirror{};
                LightingGpu mirroredLighting{};
                if (!BuildReflectedView(p.ReflectionPlane,lighting,mirror,mirroredLighting)) {
                    failureStatus = Status::Invalid;
                    goto failed;
                }
                const auto& mirrorBatches = shareAuxiliary ? shadowBatches :
                    frame.ReflectionDraws ? reflectionBatches : batches;
                std::array<float, 16> reflectedClip{};
                std::copy_n(mirror.ClipFromWorld, reflectedClip.size(), reflectedClip.begin());
                Frustum reflectedFrustum{};
                BuildFrustum(reflectedClip, reflectedFrustum);
                if (!drawSky(colorFormat,mirroredLighting) ||
                    !drawBatches(mirrorBatches,false,p.SampleDepth?textureFor(p.SampleDepth):nil,
                        colorFormat,mirror,mirroredLighting,p,nullptr,&reflectedFrustum,
                        mirroredLighting.ClipPlane)) goto failed;
                if(colorTarget.mipmapLevelCount>1) {
                    closeEncoder();
                    id<MTLBlitCommandEncoder> levels=[command blitCommandEncoder];
                    if(!levels)goto failed;
                    [levels generateMipmapsForTexture:colorTarget];
                    [levels endEncoding];
                }
                break;
            }
            case GpuOperation::DirectionalShadow: {
                std::array<float, 16> lightClip{};
                std::copy_n(frame.Shadow->ClipFromWorld, lightClip.size(), lightClip.begin());
                Frustum lightFrustum{};
                BuildFrustum(lightClip, lightFrustum);
                if (shadow.Meta[0] && !drawBatches(frame.ShadowDraws ? shadowBatches : batches,true,nil,colorFormat,
                    mainView,lighting,p,nullptr,&lightFrustum)) goto failed;
                break;
            }
            case GpuOperation::Fullscreen:
            case GpuOperation::FullscreenGraph: {
                const auto shader = plan->ProgrammablePasses.find(p.Id);
                if (shader == plan->ProgrammablePasses.end()) goto failed;
                [encoder setRenderPipelineState:shader->second->Formats[ColorFormatIndex(colorFormat)][0]];
                [encoder setDepthStencilState:nil];
                [encoder setCullMode:MTLCullModeNone];
                if (p.Operation == GpuOperation::FullscreenGraph) {
                    bindGraphInputs(p,colorTarget,0,1);
                } else {
                    [encoder setFragmentTexture:textureFor(p.Source) atIndex:0];
                    [encoder setFragmentBytes:p.Parameters length:sizeof(p.Parameters) atIndex:0];
                    if (graph.Shaders.at(p.Shader).Format == GpuProgramFormat::MetalFullscreenLibrary)
                        [encoder setFragmentSamplerState:plan->OfflineSampler atIndex:0];
                }
                [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
                ++colorDrawCalls;
                break;
            }
            default:goto failed;
        }
        if(p.ColorStore==AttachmentStore::Discard || p.DepthStore==AttachmentStore::Discard)closeEncoder();
    }
    closeEncoder();
    if(!state.EncodeUi(slot,frame.Ui,command,texture,format,revisions.UiTextures))goto failed;
    if(drawable && presentRequested)[command presentDrawable:drawable];
    }
    slot.Command = command;
    slot.Texture = texture;
    slot.Drawable = drawable;
    slot.Layer = surfaceLayer;
    slot.Vertices = vertices;
    slot.Indices = indices;
    slot.ActiveKind = surface.Kind;
    slot.ActiveSequence = state.Shared->NextSequence++;
    slot.ActiveImages = usedImages;
    slot.ActiveImageCount = usedImageCount;
    slot.ActiveMeshes = usedMeshes;
    slot.ActiveMeshCount = usedMeshCount;
    for (auto& image : state.Shared->Images)
        for (std::uint32_t i = 0; i < usedImageCount; ++i)
            if (image.Handle.Value == usedImages[i].Value) ++image.InFlight;
    for (auto& mesh : state.Shared->Meshes)
        for (std::uint32_t i = 0; i < usedMeshCount; ++i)
            if (mesh.Handle.Value == usedMeshes[i].Value) ++mesh.InFlight;
    slot.ActiveDrawCalls = colorDrawCalls;
    slot.ActiveInstances = colorInstances;
    slot.Plan=plan;slot.ShadowDrawCalls=shadowDrawCalls;
    slot.History = history;
    slot.Retained = retained;
    slot.EncodedPasses = scheduled;
    state.LastSurfaceVersion = surface.Version;
    ticket.Sequence = slot.ActiveSequence;
    for (std::size_t i=0;i<graph.Sharing.size();++i) if (borrowed[i]>=0) {
        const auto& exchange=plan->Exchanges[i];
        const bool write=graph.Sharing[i].Role==BufferRole::Write;
        exchange->Slots[borrowed[i]].Record(command,write,write?++exchange->Serial:0,viewPlan->second.Writer);
    }
    [command commit];
    if (updateCamera) plan->CameraHistory = cameraHistory;
    if (history) {
        history->Current = historyWrite;
        history->Initialized = true;
        if (!independentHistory) plan->History = history;
    }
    if (retained && !independentHistory) {
        for (std::size_t i = 0; i < graph.Passes.size(); ++i)
            if (scheduled & (std::uint64_t{1} << i)) retained->Applied[i] = plan->Requested[i];
        retained->Inputs = revisions;
        if (frame.Shadow) retained->Shadow = *frame.Shadow;
        retained->ClearColor = clearColor;
        retained->Initialized = true;
        plan->Retained = retained;
    }
    if (drawable) {
        ReleaseObject(slot.Texture); slot.Texture = nil;
        ReleaseObject(slot.Drawable); slot.Drawable = nil;
    }
    if (timing) {
        const bool steady = state.SubmitTiming.All.Count >= 100;
        state.SubmitTiming.Add(submitStart, SampleTiming(), steady);
        if (surface.Kind == TargetKind::MacOSLayer)
            state.DrawableTiming.Add(drawableStart, drawableEnd, steady);
    }
    return Status::Ok;

failed:
    if(encoder)[encoder endEncoding];
    ReleaseObject(vertices);
    ReleaseObject(indices);
    ReleaseObject(command);
    ReleaseObject(texture);
    ReleaseObject(drawable);
    ReleaseObject(surfaceLayer);
    return failureStatus;
    }
}

Status Renderer::Poll(Ticket ticket, Completion& result) noexcept {
    if (result.StructSize != sizeof(Completion)) return Status::Invalid;
    auto& state = *_impl;
    std::scoped_lock lock(state.Mutex, state.Shared->Mutex);
    const auto* slot = state.FindFrame(ticket);
    if (!slot) return Status::NotFound;
    result = Completion{};
    result.EncodedDrawCalls = slot->ActiveDrawCalls;
    result.EncodedInstances = slot->ActiveInstances;
    result.ShadowDrawCalls=slot->ShadowDrawCalls;
    if(slot->Plan) {
        const auto& graph = slot->Plan->Graph;
        result.GraphIdentity=graph.Identity;result.GraphVersion=graph.Version;
        for (std::size_t i = 0; i < graph.Passes.size(); ++i)
            if (slot->EncodedPasses & (std::uint64_t{1} << i))
                result.EncodedPasses[result.EncodedPassCount++] = graph.Passes[i].Id;
    }
    const auto status = slot->Command.status;
    if (status == MTLCommandBufferStatusError) {
        result.State = CompletionState::Failed;
    } else if (status == MTLCommandBufferStatusCompleted) {
        result.State = CompletionState::Complete;
        if (slot->Command.GPUEndTime >= slot->Command.GPUStartTime)
            result.GpuDurationNs = static_cast<std::uint64_t>(
                (slot->Command.GPUEndTime - slot->Command.GPUStartTime) * 1e9);
        if (slot->ActiveKind == TargetKind::OffscreenRgba8) {
            const auto read = [&](NSUInteger x, NSUInteger y, std::uint8_t* pixel) {
                [slot->Texture getBytes:pixel bytesPerRow:4
                    fromRegion:MTLRegionMake2D(x, y, 1, 1) mipmapLevel:0];
            };
            read(0, 0, result.CornerRgba);
            read(slot->Texture.width / 2, slot->Texture.height / 2,
                 result.CenterRgba);
            result.PixelsValid = 1;
        }
    }
    return Status::Ok;
}

Status Renderer::Release(Ticket ticket) noexcept {
    auto& state = *_impl;
    std::scoped_lock lock(state.Mutex, state.Shared->Mutex);
    auto* slot = state.FindFrame(ticket);
    if (!slot) return Status::NotFound;
    const auto status = slot->Command.status;
    if (status != MTLCommandBufferStatusCompleted &&
        status != MTLCommandBufferStatusError) return Status::Busy;
    state.ClearFrame(*slot);
    state.SweepRetired();
    return Status::Ok;
}

Status Renderer::ReadPixels(Ticket ticket, const ImageReadback& output) noexcept {
    auto& state = *_impl;
    std::scoped_lock lock(state.Mutex, state.Shared->Mutex);
    const auto* slot = state.FindFrame(ticket);
    if (!slot) return Status::NotFound;
    if (output.StructSize != sizeof(output) || !output.Pixels ||
        !output.Width || !output.Height || output.Width > 4096 ||
        output.Height > 4096 || output.RowBytes < output.Width * 4u ||
        output.Capacity < std::uint64_t{output.RowBytes} * output.Height ||
        slot->ActiveKind != TargetKind::OffscreenRgba8 || !slot->Texture ||
        slot->Texture.width != output.Width || slot->Texture.height != output.Height)
        return Status::Invalid;
    if (slot->Command.status == MTLCommandBufferStatusError) return Status::DeviceFailed;
    if (slot->Command.status != MTLCommandBufferStatusCompleted) return Status::Busy;
    [slot->Texture getBytes:output.Pixels bytesPerRow:output.RowBytes
        fromRegion:MTLRegionMake2D(0, 0, output.Width, output.Height) mipmapLevel:0];
    return Status::Ok;
}

Status Renderer::Wait(Ticket ticket) noexcept {
    auto& state = *_impl;
    id<MTLCommandBuffer> command = nil;
    {
        std::lock_guard lock(state.Mutex);
        const auto* slot = state.FindFrame(ticket);
        if (!slot) return Status::NotFound;
        command = [slot->Command retain];
    }
    [command waitUntilCompleted];
    const auto result = command.status == MTLCommandBufferStatusCompleted
        ? Status::Ok : Status::DeviceFailed;
    ReleaseObject(command);
    return result;
}

Status Renderer::Drain() noexcept {
    auto& state = *_impl;
    // Exclude submissions to this channel without blocking unrelated Worlds
    // on the shared cache mutex while this channel's GPU work completes.
    std::lock_guard lock(state.Mutex);
    auto result = Status::Ok;
    for (auto& slot : state.Frames) {
        if (!slot.Command) continue;
        [slot.Command waitUntilCompleted];
        if (slot.Command.status != MTLCommandBufferStatusCompleted)
            result = Status::DeviceFailed;
    }
    std::lock_guard resourceLock(state.Shared->Mutex);
    for (auto& slot : state.Frames) state.ClearFrame(slot);
    state.SweepRetired();
    return result;
}

Status Renderer::UploadImage(const ImageView& image, ImageHandle& handle,
                             tye::module::ClientRetirementToken* owner) noexcept {
    bool uploaded = false;
    return UploadImageImpl(image, handle, owner, 0, false, uploaded);
}
Status Renderer::AcquireImage(const ImageView& image, std::uint64_t resourceNamespace,
                             ImageHandle& handle, bool& uploaded) noexcept {
    if (!resourceNamespace) { handle = {}; uploaded = false; return Status::Invalid; }
    return UploadImageImpl(image, handle, nullptr, resourceNamespace, true, uploaded);
}
Status Renderer::UploadImageImpl(const ImageView& image, ImageHandle& handle,
    tye::module::ClientRetirementToken* owner, std::uint64_t resourceNamespace,
    bool acquire, bool& uploaded) noexcept {
    @autoreleasepool {
    uploaded = false;
    handle = {};
    std::uint64_t bytes = 0;
    if (!Valid(image, bytes) ||
        std::uint64_t{image.RowBytes} * image.Height > MaxResidentImageBytes)
        return Status::Invalid;
    // Hash the borrowed CPU input before taking the shared device mutex. A hit
    // validates immutable content without synchronous per-row GPU readbacks.
    const auto digest=DigestImage(image);
    auto& state = *_impl;
    std::scoped_lock lock(state.Mutex, state.Shared->Mutex);
    if (state.Shared->Unavailable) return Status::DeviceFailed;
    state.SweepRetired();
    if (tye::module::IsClientRetirementTokenRetired(owner)) return Status::Invalid;
    const auto domain = acquire ? 0 : state.Domain;
    for (auto& resident : state.Shared->Images) {
        if (resident.Domain != domain || resident.ResourceNamespace != resourceNamespace ||
            resident.Identity != image.Identity) continue;
        if (acquire && resident.Version == image.Version) {
            if (resident.Texture.width != image.Width || resident.Texture.height != image.Height || resident.Format!=image.Format)
                return Status::Invalid;
            if(resident.Digest!=digest)return Status::Invalid;
            try { ++state.ImageReferences[resident.Handle.Value]; }
            catch (...) { return Status::DeviceFailed; }
            ++resident.References; ++state.Shared->ImageCacheHits;
            handle = resident.Handle; return Status::Ok;
        }
        if (!acquire && resident.Version >= image.Version)
            return tye::module::IsClientRetirementTokenRetired(resident.Owner)
                ? Status::Busy : Status::Invalid;
    }
    if (state.Shared->Images.size() >= MaxResidentImages ||
        bytes > MaxResidentImageBytes - state.Shared->ResidentImageBytes)
        return Status::Busy;
    if (!state.Shared->NextImageHandle) return Status::Busy;
    MTLTextureDescriptor* descriptor = [MTLTextureDescriptor
        texture2DDescriptorWithPixelFormat:(image.Format==ImageFormat::Rgba8Srgb?MTLPixelFormatRGBA8Unorm_sRGB:MTLPixelFormatRGBA8Unorm)
        width:image.Width height:image.Height mipmapped:YES];
    descriptor.storageMode = MTLStorageModeShared;
    descriptor.usage = MTLTextureUsageShaderRead;
    id<MTLTexture> texture = [state.Shared->Device newTextureWithDescriptor:descriptor];
    if (!texture) return Status::DeviceFailed;
    [texture replaceRegion:MTLRegionMake2D(0, 0, image.Width, image.Height)
        mipmapLevel:0 withBytes:image.Pixels bytesPerRow:image.RowBytes];
    if(texture.mipmapLevelCount>1) {
        // All consumers use this queue. Submit before publishing the shared handle.
        id<MTLCommandBuffer> generate=[state.Shared->Queue commandBuffer];
        id<MTLBlitCommandEncoder> blit=[generate blitCommandEncoder];
        if(!blit){ReleaseObject(texture);return Status::DeviceFailed;}
        [blit generateMipmapsForTexture:texture];
        [blit endEncoding];
        [generate commit];
    }
    const ImageHandle created{state.Shared->NextImageHandle};
    try {
        state.Shared->Images.push_back({created, image.Identity, image.Version, bytes,
                                texture, owner, resourceNamespace, domain, 1, 0,image.Format,digest});
        try { state.ImageReferences.emplace(created.Value, 1); }
        catch (...) { state.Shared->Images.pop_back(); throw; }
    } catch (...) {
        ReleaseObject(texture);
        return Status::DeviceFailed;
    }
    ++state.Shared->NextImageHandle;
    tye::module::RetainClientRetirementToken(owner);
    state.Shared->ResidentImageBytes += bytes;
    handle = created;
    uploaded = true; ++state.Shared->ImageUploads;
    return Status::Ok;
    }
}

Status Renderer::ReleaseImage(ImageHandle handle, bool deferUntilComplete) noexcept {
    if (!handle.Value) return Status::Invalid;
    auto& state = *_impl;
    std::scoped_lock lock(state.Mutex, state.Shared->Mutex);
    auto found = std::find_if(state.Shared->Images.begin(), state.Shared->Images.end(),
        [handle](const SharedDevice::Impl::ResidentImage& image) {
            return image.Handle.Value == handle.Value;
        });
    const auto reference = state.ImageReferences.find(handle.Value);
    if (found == state.Shared->Images.end() || reference == state.ImageReferences.end())
        return Status::NotFound;
    if (!deferUntilComplete && state.ImageInFlight(handle)) return Status::Busy;
    --found->References;
    if (--reference->second == 0) state.ImageReferences.erase(reference);
    state.SweepRetired();
    return Status::Ok;
}

Status Renderer::UploadMesh(const ResidentMeshView& mesh,
                            MeshHandle& handle,
                            tye::module::ClientRetirementToken* owner) noexcept {
    bool uploaded = false;
    return UploadMeshImpl(mesh, handle, owner, 0, false, uploaded);
}
Status Renderer::AcquireMesh(const ResidentMeshView& mesh, std::uint64_t resourceNamespace,
                            MeshHandle& handle, bool& uploaded) noexcept {
    if (!resourceNamespace) { handle = {}; uploaded = false; return Status::Invalid; }
    return UploadMeshImpl(mesh, handle, nullptr, resourceNamespace, true, uploaded);
}
Status Renderer::UploadMeshImpl(const ResidentMeshView& mesh, MeshHandle& handle,
    tye::module::ClientRetirementToken* owner, std::uint64_t resourceNamespace,
    bool acquire, bool& uploaded) noexcept {
    @autoreleasepool {
    uploaded = false;
    handle = {};
    std::uint64_t bytes = 0;
    if (!Valid(mesh, bytes)) return Status::Invalid;
    auto& state = *_impl;
    std::scoped_lock lock(state.Mutex, state.Shared->Mutex);
    if (state.Shared->Unavailable) return Status::DeviceFailed;
    state.SweepRetired();
    if (tye::module::IsClientRetirementTokenRetired(owner)) return Status::Invalid;
    const auto domain = acquire ? 0 : state.Domain;
    for (auto& resident : state.Shared->Meshes) {
        if (resident.Domain != domain || resident.ResourceNamespace != resourceNamespace ||
            resident.Identity != mesh.Identity) continue;
        if (acquire && resident.Version == mesh.Version) {
            if (resident.JointCount != mesh.JointCount || resident.IndexCount != mesh.IndexCount ||
                resident.Vertices.length != std::uint64_t{mesh.VertexCount} * sizeof(Vertex) ||
                resident.Ranges.size() != mesh.DrawRangeCount) return Status::Invalid;
            // Immutable keys cannot alias a different layout or source content.
            if (std::memcmp(resident.Vertices.contents, mesh.Vertices, resident.Vertices.length) ||
                std::memcmp(resident.Indices.contents, mesh.Indices, resident.Indices.length) ||
                (mesh.Influences && std::memcmp(resident.Influences.contents, mesh.Influences,
                    std::uint64_t{mesh.VertexCount} * sizeof(SkinInfluence)))) return Status::Invalid;
            for (std::uint32_t i = 0; i < mesh.DrawRangeCount; ++i)
                if (resident.Ranges[i].FirstIndex != mesh.DrawRanges[i].FirstIndex ||
                    resident.Ranges[i].IndexCount != mesh.DrawRanges[i].IndexCount ||
                    resident.Ranges[i].MaterialIndex != mesh.DrawRanges[i].MaterialIndex)
                    return Status::Invalid;
            try { ++state.MeshReferences[resident.Handle.Value]; }
            catch (...) { return Status::DeviceFailed; }
            ++resident.References; ++state.Shared->MeshCacheHits;
            handle = resident.Handle; return Status::Ok;
        }
        if (!acquire && resident.Version >= mesh.Version)
            return tye::module::IsClientRetirementTokenRetired(resident.Owner)
                ? Status::Busy : Status::Invalid;
    }
    // Charge the optional CPU bounds cache to the resident mesh budget.
    if (!mesh.JointCount && mesh.DrawRangeCount>1)
        bytes+=std::uint64_t{mesh.DrawRangeCount}*sizeof(VisibilityBounds);
    if (state.Shared->Meshes.size() >= MaxResidentMeshes ||
        bytes > MaxResidentMeshBytes - state.Shared->ResidentMeshBytes ||
        !state.Shared->NextMeshHandle) return Status::Busy;
    id<MTLBuffer> vertices = [state.Shared->Device newBufferWithBytes:mesh.Vertices
        length:std::uint64_t{mesh.VertexCount} * sizeof(Vertex)
        options:MTLResourceStorageModeShared];
    id<MTLBuffer> indices = [state.Shared->Device newBufferWithBytes:mesh.Indices
        length:std::uint64_t{mesh.IndexCount} * sizeof(std::uint32_t)
        options:MTLResourceStorageModeShared];
    id<MTLBuffer> influences = mesh.Influences
        ? [state.Shared->Device newBufferWithBytes:mesh.Influences
            length:std::uint64_t{mesh.VertexCount} * sizeof(SkinInfluence)
            options:MTLResourceStorageModeShared] : nil;
    if (!vertices || !indices || (mesh.Influences && !influences)) {
        ReleaseObject(vertices); ReleaseObject(indices); ReleaseObject(influences);
        return Status::DeviceFailed;
    }
    SharedDevice::Impl::ResidentMesh resident{};
    resident.Handle = MeshHandle{state.Shared->NextMeshHandle};
    resident.Identity = mesh.Identity;
    resident.Version = mesh.Version;
    resident.Bytes = bytes;
    resident.Vertices = vertices;
    resident.Indices = indices;
    resident.Influences = influences;
    resident.IndexCount = mesh.IndexCount;
    resident.JointCount = mesh.JointCount;
    resident.Owner = owner;
    resident.Domain = domain;
    resident.ResourceNamespace = resourceNamespace;
    resident.References = 1;
    try {
        if (mesh.DrawRangeCount)
            resident.Ranges.assign(mesh.DrawRanges,
                                   mesh.DrawRanges + mesh.DrawRangeCount);
        if (!mesh.JointCount && mesh.DrawRangeCount>1) {
            resident.RangeBounds.reserve(mesh.DrawRangeCount);
            for (const auto& range:resident.Ranges) {
                VisibilityBounds bounds{};
                for (unsigned j=0;j<range.IndexCount;++j) {
                    const auto& v=mesh.Vertices[mesh.Indices[range.FirstIndex+j]];
                    const std::array<double,3> point{v.PositionX,v.PositionY,v.PositionZ};
                    if (!j) bounds.Low=bounds.High=point;
                    else for (unsigned axis=0;axis<3;++axis) {
                        bounds.Low[axis]=std::min(bounds.Low[axis],point[axis]);
                        bounds.High[axis]=std::max(bounds.High[axis],point[axis]);
                    }
                }
                bounds.Valid=true;
                resident.RangeBounds.push_back(bounds);
            }
        }
        state.Shared->Meshes.push_back(std::move(resident));
        try { state.MeshReferences.emplace(state.Shared->Meshes.back().Handle.Value, 1); }
        catch (...) { state.Shared->Meshes.pop_back(); throw; }
    } catch (...) {
        ReleaseObject(vertices); ReleaseObject(indices); ReleaseObject(influences);
        return Status::DeviceFailed;
    }
    ++state.Shared->NextMeshHandle;
    tye::module::RetainClientRetirementToken(owner);
    state.Shared->ResidentMeshBytes += bytes;
    handle = state.Shared->Meshes.back().Handle;
    uploaded = true; ++state.Shared->MeshUploads;
    return Status::Ok;
    }
}

Status Renderer::ReleaseMesh(MeshHandle handle, bool deferUntilComplete) noexcept {
    if (!handle.Value) return Status::Invalid;
    auto& state = *_impl;
    std::scoped_lock lock(state.Mutex, state.Shared->Mutex);
    auto found = std::find_if(state.Shared->Meshes.begin(), state.Shared->Meshes.end(),
        [handle](const SharedDevice::Impl::ResidentMesh& mesh) {
            return mesh.Handle.Value == handle.Value;
        });
    const auto reference = state.MeshReferences.find(handle.Value);
    if (found == state.Shared->Meshes.end() || reference == state.MeshReferences.end())
        return Status::NotFound;
    if (!deferUntilComplete && state.MeshInFlight(handle)) return Status::Busy;
    --found->References;
    if (--reference->second == 0) state.MeshReferences.erase(reference);
    state.SweepRetired();
    return Status::Ok;
}

Status Renderer::ReadResourceStats(ResourceStats& output) noexcept {
    if (output.StructSize != sizeof(ResourceStats)) return Status::Invalid;
    auto& state = *_impl;
    std::scoped_lock lock(state.Mutex, state.Shared->Mutex);
    state.SweepRetired();
    output = {sizeof(ResourceStats),
        static_cast<std::uint32_t>(state.Shared->Meshes.size()),
        static_cast<std::uint32_t>(state.Shared->Images.size()),
        state.Shared->ResidentMeshBytes, state.Shared->ResidentImageBytes,
        state.Shared->MeshUploads, state.Shared->ImageUploads,
        state.Shared->MeshCacheHits, state.Shared->ImageCacheHits};
    return Status::Ok;
}

bool Renderer::CanRetire() noexcept {
    auto& state = *_impl;
    std::scoped_lock lock(state.Mutex, state.Shared->Mutex);
    for (const auto& slot : state.Frames) {
        if (!slot.Command) continue;
        const auto status = slot.Command.status;
        if (status != MTLCommandBufferStatusCompleted &&
            status != MTLCommandBufferStatusError) return false;
    }
    return true;
}

} // namespace tye::render::metal
