#include <Render/Metal/control/MetalRenderer.hpp>
#include <Render/include/Support/tye/render/CameraMath.hpp>
#include <Render/include/Support/tye/render/ForwardGraph.hpp>

#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <vector>
#include <time.h>

using namespace tye::render;
namespace {
std::uint64_t Cpu() {
    timespec ts{};
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) != 0) std::abort();
    return std::uint64_t(ts.tv_sec) * 1000000000ull + ts.tv_nsec;
}
using Clock = std::chrono::steady_clock;
double Us(Clock::time_point begin, Clock::time_point end) {
    return std::chrono::duration<double, std::micro>(end - begin).count();
}
void Check(Status s) { if (s != Status::Ok) { std::fprintf(stderr,"status=%u\n",unsigned(s)); std::exit(1); } }
void Multiply(const float* a, const float* b, float* out) {
    for (unsigned c=0;c<4;++c) for (unsigned r=0;r<4;++r) {
        out[c*4+r]=0;
        for (unsigned k=0;k<4;++k) out[c*4+r]+=a[k*4+r]*b[c*4+k];
    }
}
}
int main(int argc, char** argv) {
    const unsigned count = argc > 1 ? unsigned(std::atoi(argv[1])) : 100;
    if (!count || count > 1000) return 2;
    metal::Renderer renderer;
    const bool shadows=argc>2 && std::atoi(argv[2])==1;
    // Optional textured weathering workload, with PCSS when shadows are on.
    const bool textured=argc>6 && std::atoi(argv[6])==1;
    ForwardGraph graph(shadows);
    if (textured) for (auto& pass : graph.Passes) {
        if (pass.Operation==GpuOperation::DirectionalShadow) pass.Parameters[0]=1;
        if (pass.Operation==GpuOperation::Forward) {
            pass.Parameters[1]=1;
            pass.Parameters[2]=.65f;
        }
    }
    Check(renderer.PublishGpuGraph(graph.View(shadows)));
    std::array<Vertex,8> vertices{};
    for (unsigned i=0;i<8;++i) {
        auto& v=vertices[i]; v.PositionX=(i&1)?0.5f:-0.5f;
        v.PositionY=(i&2)?0.5f:-0.5f; v.PositionZ=(i&4)?0.5f:-0.5f;
        v.Red=v.Green=v.Blue=0.7f;
        if (textured) {
            v.TexCoordU=v.PositionX+v.PositionY;
            v.TexCoordV=v.PositionZ+v.PositionY;
        }
    }
    const std::uint32_t indices[]{0,2,1,1,2,3,4,5,6,5,7,6,
        0,1,4,1,5,4,2,6,3,3,6,7,0,4,2,2,4,6,1,3,5,3,7,5};
    const DrawRange range{0,36,0};
    ResidentMeshView mesh{}; mesh.Identity=1; mesh.Version=1;
    mesh.Vertices=vertices.data(); mesh.VertexCount=8;
    mesh.Indices=indices; mesh.IndexCount=36; mesh.DrawRanges=&range; mesh.DrawRangeCount=1;
    MeshHandle handle{};
    MaterialBinding material{}; material.Shader=tye::render::BuiltinShader::StandardPbr;
    if (textured) {
        const auto upload=[&](unsigned id,std::array<std::uint8_t,16> pixels) {
            ImageView view{};
            view.Identity=id; view.Version=1; view.Width=view.Height=2; view.RowBytes=8;
            view.Format=ImageFormat::Rgba8Linear; view.Pixels=pixels.data();
            ImageHandle texture{};
            Check(renderer.UploadImage(view,texture));
            return texture;
        };
        material.NormalImage=upload(1,{128,128,255,255, 122,138,254,255,
                                       135,120,254,255, 128,128,255,255});
        material.MetallicImage=material.OcclusionImage=material.RoughnessImage=
            upload(2,{255,90,20,255, 192,128,0,255, 160,200,32,255, 255,64,84,255});
        material.Parameters.Metallic=1;
        material.Parameters.MetallicChannel=2;
        material.Parameters.RoughnessChannel=1;
        material.Parameters.OcclusionChannel=0;
    }
    CameraPose pose{}; pose.Eye={15,15,22}; pose.Forward={-15,-15,-22};
    CameraLens lens{}; lens.Aspect=1280.f/720.f; lens.Far=200;
    std::array<float,16> clip{};
    if (!BuildClipFromWorld(pose,lens,clip)) return 3;
    std::vector<DrawItem> draws(count+1);
    // Optional material diversity keeps geometry/cameras unchanged. This
    // measures numeric parameter batching independently of object count.
    const bool mixed=argc>3&&std::atoi(argv[3])==1;
    // Optional input ordering: one group, interleaved layer keys in one
    // group, or the same interleaved keys with strict draw order.
    const int ordering=argc>4 ? std::atoi(argv[4]) : 0;
    // Mode 3 packs the same scene into a single spatially extended mesh.
    // Mode 4 stacks the same cubes along the light for shadow overdraw.
    if (ordering<0 || ordering>4 || (ordering==3 && mixed)) return 2;
    std::vector<MaterialBinding> variants(draws.size(),material);
    for (unsigned i=0;i<draws.size();++i) {
        auto& d=draws[i]; d.Materials=&material; d.MaterialCount=1; d.InstanceGroup=ordering==2 ? 0 : 1;
        if (ordering==1 || ordering==2) d.DrawLayers=1u | (1u << (1+i%16));
        if(mixed){
            variants[i].Parameters.BaseColorFactor[0]=.2f+.8f*float(i%11)/10;
            variants[i].Parameters.BaseColorFactor[1]=.2f+.8f*float((i/11)%11)/10;
            variants[i].Parameters.Roughness=.1f+.8f*float(i%7)/6;
            d.Materials=&variants[i];
        }
        if (i==count) { d.WorldFromLocal[0]=30; d.WorldFromLocal[5]=0.1f;
            d.WorldFromLocal[10]=30; d.WorldFromLocal[13]=-0.6f; }
        else { d.WorldFromLocal[12]=float(i%10)*1.7f-7.7f;
            d.WorldFromLocal[14]=float(i/10)*1.7f-7.7f; }
        if (ordering==4 && i<count) {
            d.WorldFromLocal[14]=float((i/10)%10)*1.7f-7.7f;
            d.WorldFromLocal[13]=float(i/100)*1.2f;
        }
        Multiply(clip.data(),d.WorldFromLocal,d.ClipFromLocal);
    }
    std::vector<Vertex> packed;
    std::vector<std::uint32_t> packedIndices;
    std::vector<DrawRange> ranges;
    if (ordering==3) {
        for (const auto& draw:draws) {
            const auto* m=draw.WorldFromLocal;
            ranges.push_back({std::uint32_t(packedIndices.size()),36,0});
            for (auto index:indices) packedIndices.push_back(std::uint32_t(packed.size())+index);
            for (auto v:vertices) {
                v.PositionX=m[0]*v.PositionX+m[12];
                v.PositionY=m[5]*v.PositionY+m[13];
                v.PositionZ=m[10]*v.PositionZ+m[14];
                packed.push_back(v);
            }
        }
        mesh.Vertices=packed.data(); mesh.VertexCount=unsigned(packed.size());
        mesh.Indices=packedIndices.data(); mesh.IndexCount=unsigned(packedIndices.size());
        mesh.DrawRanges=ranges.data(); mesh.DrawRangeCount=unsigned(ranges.size());
        draws.assign(1,DrawItem{});
        draws[0].Materials=&material; draws[0].MaterialCount=1;
        std::copy(clip.begin(),clip.end(),draws[0].ClipFromLocal);
    }
    Check(renderer.UploadMesh(mesh,handle));
    for (auto& draw:draws) draw.Mesh=handle;
    Light light{}; light.Direction[0]=0.4f; light.Direction[1]=-1; light.Direction[2]=0.3f;
    LightingView lighting{}; lighting.Sky.SkyEnabled=1; lighting.Lights=&light; lighting.Count=1;
    Frame frame{}; frame.Target.Identity=1; frame.Target.Width=1280; frame.Target.Height=720;
    frame.Draws=draws.data(); frame.DrawCount=unsigned(draws.size()); frame.Lighting=&lighting;
    std::copy(pose.Eye.begin(),pose.Eye.end(),frame.CameraPosition);
    DirectionalShadow shadow{};
    CameraPose sun{};sun.Eye={-16,40,-12};sun.Forward={16,-40,12};
    CameraLens shadowLens{};shadowLens.Kind=ProjectionKind::Orthographic;
    shadowLens.OrthographicHeight=42;shadowLens.Near=1;shadowLens.Far=100;
    std::array<float,16> shadowClip{};
    if(!BuildClipFromWorld(sun,shadowLens,shadowClip))return 3;
    std::copy(shadowClip.begin(),shadowClip.end(),shadow.ClipFromWorld);
    if(shadows)frame.Shadow=&shadow;
    // Sky inverse isn't relevant to cost; identity remains finite and deterministic.
    std::puts("sample,submit_wall_us,submit_cpu_us,wait_wall_us,wait_cpu_us,gpu_us,draws,instances");
    // With two slots each iteration submits a frame and retires the older
    // ticket. Time the entire steady-state interval, including retirement.
    const int slots=argc>5 ? std::atoi(argv[5]) : 1;
    if (slots!=1 && slots!=2) return 2;
    Ticket pending{};
    if (slots==2) {
        ++frame.Target.Version;
        Check(renderer.Submit(frame,pending));
    }
    Clock::time_point steady{};
    for (unsigned i=0;i<750;++i) {
        if (i==150) steady=Clock::now();
        ++frame.Target.Version;
        Ticket ticket{}; const auto begin=Clock::now(); const auto cpu=Cpu();
        Check(renderer.Submit(frame,ticket));
        const auto submittedCpu=Cpu(); const auto submitted=Clock::now();
        if (slots==2) std::swap(ticket,pending);
        Check(renderer.Wait(ticket));
        const auto finishedCpu=Cpu(); const auto finished=Clock::now();
        Completion result{}; Check(renderer.Poll(ticket,result));
        if (result.State != CompletionState::Complete) return 4;
        if (i>=150) std::printf("%u,%.3f,%.3f,%.3f,%.3f,%.3f,%u,%u\n",i-150,
            Us(begin,submitted),double(submittedCpu-cpu)/1000,Us(submitted,finished),
            double(finishedCpu-submittedCpu)/1000,double(result.GpuDurationNs)/1000,
            result.EncodedDrawCalls,result.EncodedInstances);
        if (i==749) {
            std::fprintf(stderr,"cycle_us=%.3f\n",Us(steady,finished)/600);
            std::fprintf(stderr,"shadow_draws=%u\n",result.ShadowDrawCalls);
            if (const auto* path=std::getenv("TYE_BENCHMARK_RGBA")) {
                std::vector<std::uint8_t> pixels(1280*720*4);
                ImageReadback out{sizeof(out),1280,720,1280*4,pixels.data(),pixels.size()};
                Check(renderer.ReadPixels(ticket,out));
                auto* file=std::fopen(path,"wb");
                if(!file || std::fwrite(pixels.data(),1,pixels.size(),file)!=pixels.size() || std::fclose(file))return 5;
            }
        }
        Check(renderer.Release(ticket));
    }
    if (slots==2) {
        Check(renderer.Wait(pending));
        Check(renderer.Release(pending));
    }
    if (textured) {
        Check(renderer.ReleaseImage(material.NormalImage));
        Check(renderer.ReleaseImage(material.MetallicImage));
    }
    Check(renderer.ReleaseMesh(handle));
    return 0;
}
