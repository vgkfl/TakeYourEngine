#pragma once
#include <Render/include/Interface/tye/render/GpuGraph.hpp>
#include <Render/include/Support/tye/render/CameraMath.hpp>
#include <Render/include/Data/tye/render/Lighting.hpp>
#include <algorithm>
#include <array>
#include <string_view>
namespace tye::render {
inline bool BuildDirectionalShadow(const Light& light,std::uint32_t index,
                                   std::array<float,3> center,float extent,
                                   DirectionalShadow& output) noexcept {
    if(light.Kind!=LightKind::Directional || !light.Enabled || !std::isfinite(extent) || extent<=0)return false;
    const auto length=std::hypot(light.Direction[0],light.Direction[1],light.Direction[2]);
    if(!std::isfinite(length) || length<=1e-6f)return false;
    CameraPose sun{};
    for(unsigned i=0;i<3;++i) {
        sun.Forward[i]=light.Direction[i]/length;
        sun.Eye[i]=center[i]-sun.Forward[i]*extent;
    }
    if(std::abs(sun.Forward[1])>.98f)sun.Up={0,0,1};
    CameraLens lens{};lens.Kind=ProjectionKind::Orthographic;
    lens.OrthographicHeight=extent;lens.Near=.1f;lens.Far=extent*3;
    std::array<float,16> clip{};
    if(!BuildClipFromWorld(sun,lens,clip))return false;
    DirectionalShadow candidate{};candidate.LightIndex=index;
    std::copy(clip.begin(),clip.end(),candidate.ClipFromWorld);output=candidate;return true;
}
// Optional project-side recipe. Render itself accepts neutral graph data.
struct ForwardGraph final {
    std::array<GpuResource,MaxGpuResources> Resources{{{1,GpuFormat::TargetColor},{2,GpuFormat::Depth32},
                                       {3,GpuFormat::Depth32,1024,1024}}};
    std::array<GpuPass,MaxGpuPasses> Passes{};
    explicit ForwardGraph(bool shadows = false) : _shadows(shadows) {
        Passes[0]={.Id=1,.Operation=GpuOperation::Clear,.Color=1,.Depth=2,
            .ColorLoad=AttachmentLoad::Clear,.DepthLoad=AttachmentLoad::Clear};
        Passes[1]={.Id=2,.Operation=GpuOperation::Sky,.Color=1,.Depth=2,
            .DependsOn={1},.DependencyCount=1};
        Passes[2]={.Id=3,.Operation=GpuOperation::DirectionalShadow,.Depth=3,
            .DepthLoad=AttachmentLoad::Clear};
        Passes[3]={.Id=4,.Operation=GpuOperation::Forward,.Color=1,.Depth=2,
            .SampleDepth=shadows?3u:0u,.DependsOn={2,3},.DependencyCount=shadows?2u:1u};
        Passes[4]={.Id=5,.Operation=GpuOperation::Output,.Color=1,
            .DependsOn={4},.DependencyCount=1};
        if (!shadows) { Passes[2]=Passes[3]; Passes[3]=Passes[4]; }
        else { const auto shadow=Passes[2]; Passes[2]=Passes[1]; Passes[1]=Passes[0]; Passes[0]=shadow; }
    }
    // Append before Output. Shader source remains borrowed until publication.
    // Package code can call this for each stage in a configured effect.
    bool AddFullscreen(FullscreenShader shader, const std::array<float,4>& parameters = {}) noexcept {
        const auto resourceCount = (_shadows ? 3u : 2u) + _fullscreenCount;
        const auto outputIndex = (_shadows ? 4u : 3u) + _fullscreenCount;
        if (resourceCount == Resources.size() || outputIndex + 1 == Passes.size() ||
            !shader.Id || !shader.Source || !shader.SourceBytes || shader.SourceBytes > MaxFullscreenShaderBytes)
            return false;
        auto existing = std::find_if(_shaders.begin(), _shaders.begin()+_shaderCount,
            [&](const auto& known) { return known.Id == shader.Id; });
        if (existing == _shaders.begin()+_shaderCount) {
            _shaders[_shaderCount++] = shader;
        } else if (std::string_view(existing->Source, existing->SourceBytes) !=
                   std::string_view(shader.Source, shader.SourceBytes)) {
            return false;
        }

        const auto input = 4 + _fullscreenCount;
        Resources[resourceCount] = {input, GpuFormat::Color8};
        if (_fullscreenCount == 0) {
            for (unsigned i = 0; i < outputIndex; ++i)
                if (Passes[i].Color == 1) Passes[i].Color = input;
        } else {
            Passes[outputIndex - 1].Color = input;
        }
        const auto id = 6 + _fullscreenCount;
        Passes[outputIndex + 1] = Passes[outputIndex];
        Passes[outputIndex + 1].DependsOn[0] = id;
        auto& pass = Passes[outputIndex];
        pass = {.Id=id, .Operation=GpuOperation::Fullscreen, .Color=1, .Source=input,
            .ColorLoad=AttachmentLoad::Clear, .DependsOn={Passes[outputIndex - 1].Id},
            .DependencyCount=1, .Shader=shader.Id};
        std::copy(parameters.begin(), parameters.end(), pass.Parameters);
        ++_fullscreenCount;
        return true;
    }

    GpuGraphView View() const { return View(_shadows); }
    GpuGraphView View(bool shadows, std::uint64_t version = 1) const {
        if (shadows != _shadows) return {};
        return {sizeof(GpuGraphView),0x545945465744ull+(shadows?1:0)+(_fullscreenCount?2:0),version,
                Resources.data(),(shadows?3u:2u)+_fullscreenCount,Passes.data(),
                (shadows?5u:4u)+_fullscreenCount,_shaders.data(),_shaderCount};
    }
private:
    bool _shadows;
    std::uint32_t _fullscreenCount = 0;
    std::uint32_t _shaderCount = 0;
    std::array<FullscreenShader,MaxGpuPasses> _shaders{};
};
} // namespace tye::render
