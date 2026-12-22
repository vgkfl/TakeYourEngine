#include <Render/Metal/control/MetalRenderer.hpp>
#include <Render/Metal/base/PassGraph.hpp>
#include <Render/include/Support/tye/render/ForwardGraph.hpp>
#include <Render/include/Support/tye/render/CameraMath.hpp>
#include <array>
#include <algorithm>
#include <chrono>
#include <vector>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <stdexcept>
#include <string_view>

using namespace tye::render;
namespace {
void Check(bool value,const char* message) { if(!value)throw std::runtime_error(std::string(message)); }
void Ok(Status status,const char* message) { Check(status==Status::Ok,message); }
void Multiply(const float* a,const float* b,float* result) {
    for(unsigned c=0;c<4;++c)for(unsigned r=0;r<4;++r) {
        result[c*4+r]=0;for(unsigned k=0;k<4;++k)result[c*4+r]+=a[k*4+r]*b[c*4+k];
    }
}
std::array<float,16> Camera(float x,float y,float z,float height) {
    CameraPose p{};p.Eye={x,y,z};p.Forward={-x,-y,-z};p.Up={0,0,-1};
    CameraLens l{};l.Kind=ProjectionKind::Orthographic;l.OrthographicHeight=height;l.Near=.1f;l.Far=50;
    std::array<float,16> out{};Check(BuildClipFromWorld(p,l,out),"camera build");return out;
}
void Save(const char* name,const std::vector<std::uint8_t>& pixels,unsigned size) {
    const auto* dir=std::getenv("TYE_RENDER_EVIDENCE_DIR");if(!dir)return;
    const auto path=std::string(dir)+"/"+name+".ppm";
    auto* file=std::fopen(path.c_str(),"wb");Check(file,"image evidence open");
    std::fprintf(file,"P6\n%u %u\n255\n",size,size);
    for(std::size_t i=0;i<pixels.size();i+=4)std::fwrite(pixels.data()+i,1,3,file);
    std::fclose(file);
}
void SaveGraph(const GpuGraphInfo& graph) {
    const auto* dir=std::getenv("TYE_RENDER_EVIDENCE_DIR");if(!dir)return;
    const auto path=std::string(dir)+"/gpu-pass-graph.json";
    auto* file=std::fopen(path.c_str(),"w");Check(file,"graph evidence open");
    std::fprintf(file,"{\"schema\":\"tye.render.gpu-graph.v1\",\"identity\":\"%llu\",\"version\":%llu,\"compileCount\":%llu,\"resources\":[",
        static_cast<unsigned long long>(graph.Identity),static_cast<unsigned long long>(graph.Version),
        static_cast<unsigned long long>(graph.CompileCount));
    for(unsigned i=0;i<graph.ResourceCount;++i) {
        const auto& r=graph.Resources[i];std::fprintf(file,"%s{\"id\":%u,\"format\":%u,\"width\":%u,\"height\":%u}",i?",":"",r.Id,unsigned(r.Format),r.Width,r.Height);
    }
    std::fputs("],\"passes\":[",file);
    for(unsigned i=0;i<graph.PassCount;++i) {
        const auto& p=graph.Passes[i];
        std::fprintf(file,"%s{\"id\":%u,\"operation\":%u,\"color\":%u,\"depth\":%u,\"sampleDepth\":%u,\"source\":%u,\"colorLoad\":%u,\"depthLoad\":%u,\"colorStore\":%u,\"depthStore\":%u,\"dependsOn\":[",i?",":"",p.Id,unsigned(p.Operation),p.Color,p.Depth,p.SampleDepth,p.Source,
            unsigned(p.ColorLoad),unsigned(p.DepthLoad),unsigned(p.ColorStore),unsigned(p.DepthStore));
        for(unsigned j=0;j<p.DependencyCount;++j)std::fprintf(file,"%s%u",j?",":"",p.DependsOn[j]);
        std::fputs("]}",file);
    }
    std::fputs("]}\n",file);std::fclose(file);
}

FullscreenShader Program(std::uint32_t id, std::string_view source) {
    return {id, static_cast<std::uint32_t>(source.size()), source.data()};
}

// A project package can group two passes using only the authoring helper.
bool AddBlur(ForwardGraph& graph, float radius) {
    const auto blur = Program(3, R"msl(
float4 tye_fullscreen(float2 uv, texture2d<float> source, float4 parameters) {
    constexpr sampler filter(coord::normalized, address::clamp_to_edge, filter::nearest);
    const float2 offset = parameters.xy / float2(source.get_width(), source.get_height());
    return (source.sample(filter, uv - offset) + source.sample(filter, uv) +
            source.sample(filter, uv + offset)) / 3;
}
)msl");
    return graph.AddFullscreen(blur, {radius, 0, 0, 0}) &&
        graph.AddFullscreen(blur, {0, radius, 0, 0});
}

void CheckFullscreen(metal::Renderer& renderer, metal::Renderer& other, std::uint64_t nextVersion) {
    ForwardGraph grayscale;
    {
        std::string source = R"msl(
float4 tye_fullscreen(float2 uv, texture2d<float> source, float4 parameters) {
    constexpr sampler point(coord::normalized, address::clamp_to_edge, filter::nearest);
    const float gray = dot(source.sample(point, uv).rgb, float3(.2126, .7152, .0722));
    return float4(gray, gray, gray, 1);
}
)msl";
        Check(grayscale.AddFullscreen(Program(1, source)), "add direct pass");
        Ok(renderer.PublishGpuGraph(grayscale.View()), "publish grayscale");
        Ok(renderer.PublishGpuGraph(grayscale.View()), "republish same shader");
        source += "\n// new source at the same version";
        ForwardGraph changed;
        Check(changed.AddFullscreen(Program(1, source)), "add updated shader source");
        Check(renderer.PublishGpuGraph(changed.View()) == Status::Invalid,
            "same graph identity/version accepted different shader source");
    }

    Frame frame{};
    frame.Target.Identity = 11;
    frame.Target.Width = frame.Target.Height = 32;
    frame.Target.Version = nextVersion;
    frame.ClearRed = .9f;
    frame.ClearGreen = .1f;
    frame.ClearBlue = .2f;
    Ticket oldFrame{}, newFrame{}, otherFrame{};
    Ok(renderer.Submit(frame, oldFrame), "submit direct pass");

    ForwardGraph blur;
    Check(blur.AddFullscreen(Program(2, R"msl(
float4 tye_fullscreen(float2 uv, texture2d<float> source, float4 parameters) {
    const uint2 pixel = uint2(uv * float2(source.get_width(), source.get_height()));
    return all(pixel == uint2(12, 20)) ? float4(1) : float4(0, 0, 0, 1);
}
)msl")) && AddBlur(blur, 1), "compose direct pass with blur package");
    // A and C can share storage, but B must remain readable while C is written.
    {
        const GpuResource textures[]{{1,GpuFormat::Color8},{2,GpuFormat::Color8},
                                      {3,GpuFormat::Color8},{4,GpuFormat::TargetColor}};
        const GpuPass steps[]{
            {.Id=1,.Operation=GpuOperation::Clear,.Color=1,.ColorLoad=AttachmentLoad::Clear},
            {.Id=2,.Operation=GpuOperation::Copy,.Color=2,.Source=1},
            {.Id=3,.Operation=GpuOperation::Copy,.Color=3,.Source=2},
            {.Id=4,.Operation=GpuOperation::Copy,.Color=4,.Source=3},
            {.Id=5,.Operation=GpuOperation::Output,.Color=4}};
        tye::render::metal::CompiledGpuGraph compiled;
        Check(tye::render::metal::CompileGpuGraph({sizeof(GpuGraphView),77,1,textures,4,steps,5},compiled,true) &&
              compiled.TextureOwners==std::vector<unsigned>{0,1,0,3},"non-overlapping frame texture allocation");
    }
    const auto blurred = blur.View(false, 2);
    Check(blurred.ShaderCount == 2 && blurred.PassCount == 7, "both blur passes share one shader");
    Ok(renderer.PublishGpuGraph(blurred), "publish blur with old frame still held");
    GpuGraphInfo accepted{};
    Ok(renderer.ReadGpuGraph(accepted), "read fullscreen plan");
    Check(accepted.Version == 2 && accepted.Passes[4].Shader == 3 &&
        accepted.Passes[5].Shader == 3, "inspected fullscreen plan lost its shader IDs");
    ++frame.Target.Version;
    Ok(renderer.Submit(frame, newFrame), "submit grouped passes");
    Ok(other.Submit(frame, otherFrame), "submit unchanged renderer");

    ForwardGraph invalidShader;
    Check(invalidShader.AddFullscreen(Program(1, "float4 bad_shader_syntax !")), "add invalid shader");
    Check(renderer.PublishGpuGraph(invalidShader.View(false, 3)) == Status::Invalid,
        "bad shader replaced accepted pipeline");
    auto invalidPass = blur;
    invalidPass.Passes[4].Source = invalidPass.Passes[4].Color;
    Check(renderer.PublishGpuGraph(invalidPass.View(false, 3)) == Status::Invalid,
        "fullscreen feedback loop accepted");
    invalidPass = blur;
    invalidPass.Passes[4].DependencyCount = 0;
    Check(renderer.PublishGpuGraph(invalidPass.View(false, 3)) == Status::Invalid,
        "fullscreen read without a dependency accepted");
    invalidPass = blur;
    invalidPass.Passes[4].Shader = 42;
    Check(renderer.PublishGpuGraph(invalidPass.View(false, 3)) == Status::Invalid,
        "unknown shader accepted");
    GpuGraphInfo retained{};
    Ok(renderer.ReadGpuGraph(retained), "read retained fullscreen graph");
    Check(retained.Version == 2 && retained.CompileCount == accepted.CompileCount,
        "rejected fullscreen candidate changed plan");

    const auto pixels = [&](metal::Renderer& owner, Ticket ticket, std::uint64_t identity,
                            std::uint64_t version) {
        Ok(owner.Wait(ticket), "wait fullscreen ticket");
        Completion completion{};
        Ok(owner.Poll(ticket, completion), "poll fullscreen ticket");
        Check(completion.State == CompletionState::Complete &&
            completion.GraphIdentity == identity && completion.GraphVersion == version,
            "fullscreen ticket did not retain its own plan");
        std::array<std::uint8_t, 32 * 32 * 4> rgba{};
        ImageReadback readback{};
        readback.Width = readback.Height = 32;
        readback.RowBytes = 32 * 4;
        readback.Pixels = rgba.data();
        readback.Capacity = rgba.size();
        Ok(owner.ReadPixels(ticket, readback), "read fullscreen pixels");
        Ok(owner.Release(ticket), "release fullscreen ticket");
        return rgba;
    };
    const auto gray = pixels(renderer, oldFrame, blurred.Identity, 1);
    Check(gray[0] >= 69 && gray[0] <= 73 && gray[0] == gray[1] && gray[1] == gray[2],
        "color texture was not processed by the project shader");
    const auto filtered = pixels(renderer, newFrame, blurred.Identity, 2);
    const auto red = [&](unsigned x, unsigned y) { return filtered[(y * 32 + x) * 4]; };
    Check(red(12, 20) >= 27 && red(12, 20) <= 30 && red(11, 19) == red(12, 20) &&
        red(10, 20) == 0 && red(12, 18) == 0, "two-pass blur pixels or UV orientation are wrong");
    const auto untouched = pixels(other, otherFrame, ForwardGraph{}.View().Identity, 1);
    Check(untouched[0] > 220 && untouched[1] < 30, "fullscreen shader leaked into another World");
}
}
int main() {
 try {
    auto shared=std::make_shared<metal::SharedDevice>();
    metal::Renderer renderer(shared);
    ForwardGraph unshadowed,shadowed(true);
    Ok(renderer.PublishGpuGraph(unshadowed.View()),"publish default graph");
    // The receiver and caster are neutral meshes; no ECS or project callback.
    std::array<Vertex,4> vertices{};
    const float corners[4][2]{{-1,-1},{1,-1},{1,1},{-1,1}};
    for(unsigned i=0;i<4;++i) {
        auto& v=vertices[i];v.PositionX=corners[i][0];v.PositionZ=corners[i][1];
        v.Red=v.Green=v.Blue=1;v.NormalY=1;
        v.TexCoordU=(corners[i][0]+1)*.5f;v.TexCoordV=(corners[i][1]+1)*.5f;
    }
    const std::uint32_t indices[]{0,2,1,0,3,2};const DrawRange range{0,6,0};
    ResidentMeshView mesh{};mesh.Identity=1;mesh.Version=1;mesh.Vertices=vertices.data();mesh.VertexCount=4;
    mesh.Indices=indices;mesh.IndexCount=6;mesh.DrawRanges=&range;mesh.DrawRangeCount=1;
    MeshHandle plane{};const auto device=renderer.UploadMesh(mesh,plane);
    if(device==Status::DeviceFailed)return 77;
    Ok(device,"receiver upload");
    std::array<SkinInfluence,4> influences{};
    for(auto& s:influences)s.Weight[0]=1;
    mesh.Identity=2;mesh.Influences=influences.data();mesh.JointCount=1;
    MeshHandle skin{};Ok(renderer.UploadMesh(mesh,skin),"skinned caster upload");
    std::array<float,16> bone{1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1};
    MaterialBinding receiver{};receiver.Shader=tye::render::BuiltinShader::StandardPbr;receiver.Parameters.Roughness=1;
    MaterialBinding caster=receiver;caster.Parameters.BaseColorFactor[0]=.8f;
    const auto camera=Camera(0,10,0,12),sun=Camera(-6,12,0,14);
    DrawItem ground{};ground.Mesh=plane;ground.Materials=&receiver;ground.MaterialCount=1;
    ground.WorldFromLocal[0]=ground.WorldFromLocal[10]=5;
    Multiply(camera.data(),ground.WorldFromLocal,ground.ClipFromLocal);
    DrawItem object{};object.Mesh=plane;object.Materials=&caster;object.MaterialCount=1;
    object.WorldFromLocal[13]=2;Multiply(camera.data(),object.WorldFromLocal,object.ClipFromLocal);
    std::array<DrawItem,2> draws{ground,object};
    Light light{};light.Direction[0]=6;light.Direction[1]=-12;light.Direction[2]=0;light.Intensity=1;
    LightingView lighting{};lighting.Count=1;lighting.Lights=&light;lighting.Sky.AmbientIntensity=.08f;
    DirectionalShadow shadow{};shadow.NormalBias=.005f;std::copy(sun.begin(),sun.end(),shadow.ClipFromWorld);
    Frame frame{};frame.Target.Identity=1;frame.Target.Width=frame.Target.Height=256;
    frame.Draws=draws.data();frame.DrawCount=2;frame.Lighting=&lighting;frame.CameraPosition[1]=10;frame.CameraPosition[2]=0;
    auto capture=[&](const char* name,unsigned expectedShadowDraws=0) {
        ++frame.Target.Version;Ticket ticket{};Ok(renderer.Submit(frame,ticket),"capture submit");
        Ok(renderer.Wait(ticket),"capture wait");Completion completion{};Ok(renderer.Poll(ticket,completion),"capture poll");
        Check(completion.State==CompletionState::Complete && completion.GpuDurationNs>0,"physical completion timestamps");
        if (expectedShadowDraws)
            Check(completion.ShadowDrawCalls==expectedShadowDraws,"opaque shadow range grouping");
        std::vector<std::uint8_t> pixels(std::size_t{frame.Target.Width}*frame.Target.Height*4);
        ImageReadback readback{};readback.Width=frame.Target.Width;readback.Height=frame.Target.Height;
        readback.RowBytes=readback.Width*4;readback.Pixels=pixels.data();readback.Capacity=pixels.size();
        Ok(renderer.ReadPixels(ticket,readback),"read pixels");Ok(renderer.Release(ticket),"release capture");
        Save(name,pixels,frame.Target.Width);return pixels;
    };
    // Serial latency probe. Keep pixel readbacks outside the timed region.
    const auto measure=[&](const char* name) {
        if(!std::getenv("TYE_TEST_GRAPH_BENCHMARK"))return;
        using Clock=std::chrono::steady_clock;
        std::array<double,240> submit{},gpu{},total{};
        for(int i=-40;i<int(gpu.size());++i) {
            ++frame.Target.Version;
            Ticket ticket{};
            const auto start=Clock::now();
            Ok(renderer.Submit(frame,ticket),"benchmark submit");
            const auto submitted=Clock::now();
            Ok(renderer.Wait(ticket),"benchmark wait");
            const auto done=Clock::now();
            Completion completion{};
            Ok(renderer.Poll(ticket,completion),"benchmark poll");
            Ok(renderer.Release(ticket),"benchmark release");
            Check(completion.State==CompletionState::Complete && completion.GpuDurationNs>0,
                  "missing GPU benchmark duration");
            if(i<0)continue;
            submit[i]=std::chrono::duration<double,std::milli>(submitted-start).count();
            gpu[i]=completion.GpuDurationNs/1e6;
            total[i]=std::chrono::duration<double,std::milli>(done-start).count();
        }
        const auto report=[&](const char* metric,auto& samples) {
            std::sort(samples.begin(),samples.end());
            std::printf("%s,%s,%zu,%.4f,%.4f,%.4f\n",name,metric,samples.size(),
                        samples[119],samples[227],samples[237]);
        };
        report("submit_ms",submit);
        report("gpu_ms",gpu);
        report("submit_to_wait_ms",total);
    };
    const auto before=capture("without-shadow");
    measure("without-shadow");
    Ok(renderer.PublishGpuGraph(shadowed.View(true)),"publish shadow graph");frame.Shadow=&shadow;
    const auto targetBeforeBudget=frame.Target;
    frame.Target.Width=frame.Target.Height=8192;
    Ticket overBudget{};
    Check(renderer.Submit(frame,overBudget)==Status::Invalid && !overBudget.Sequence,
          "relative graph texture budget did not reject before GPU submission");
    frame.Target=targetBeforeBudget;
    const auto after=capture("directional-shadow");
    measure("directional-shadow");
    unsigned darkened=0;for(std::size_t i=0;i<before.size();i+=4)if(before[i]>after[i]+25)++darkened;
    Check(darkened>300,"directional shadow did not darken receiver pixels");
    const DrawRange halves[]{{0,3,0},{3,3,1}};
    auto split=mesh;
    split.Identity=31;split.Influences=nullptr;split.JointCount=0;
    split.DrawRanges=halves;split.DrawRangeCount=2;
    MeshHandle divided{};
    Ok(renderer.UploadMesh(split,divided),"upload split caster");
    MaterialBinding sides[]{caster,caster};
    draws[1].Mesh=divided; draws[1].Materials=sides; draws[1].MaterialCount=2;
    Check(capture("opaque-halves",2)==after,"adjacent opaque ranges cast the complete shadow");
    sides[1].Alpha=AlphaMode::Clip;
    sides[1].Parameters.BaseColorFactor[3]=0;
    Check(capture("clipped-half",3)!=after,"cutout range keeps its alpha test");
    draws[1]=object;
    Ok(renderer.ReleaseMesh(divided),"release split caster");
    // Static and skinned casters use the same world-space shadow projection.
    draws[1].Mesh=skin;draws[1].BonePalette=bone.data();draws[1].BoneCount=1;
    const auto skinned=capture("skinned-shadow");Check(skinned==after,"identity skin changed shadow silhouette");
    bone[12]=2;
    const auto moved=capture("moved-skin-shadow");Check(moved!=skinned,"animated bone failed to move its shadow");
    bone[12]=0;draws[1]=object;
    // A caster omitted from visible draws still affects the receiver.
    frame.DrawCount=1;frame.ShadowDraws=draws.data();frame.ShadowDrawCount=2;
    const auto offcamera=capture("separate-caster-set");
    shadow.Enabled=0;const auto disabled=capture("disabled-shadow");shadow.Enabled=1;
    darkened=0;for(std::size_t i=0;i<offcamera.size();i+=4)if(disabled[i]>offcamera[i]+25)++darkened;
    Check(darkened>300,"off-camera caster was lost");
    const auto savedShadow=shadow;
    shadow.ClipFromWorld[12]=100;
    Check(capture("outside-shadow-frustum")==disabled,"out-of-coverage receiver sampled clamped edge shadow");
    shadow=savedShadow;shadow.DepthBias=.05f;
    Check(capture("depth-biased-shadow")==disabled,"depth bias was not applied in comparison sampling");
    shadow=savedShadow;
    // Alpha-cutout geometry must not cast a solid rectangle.
    const std::uint8_t transparent[]{255,255,255,0};ImageView image{};
    image.Identity=1;image.Version=1;image.Width=image.Height=1;image.RowBytes=4;image.Pixels=transparent;
    ImageHandle imageHandle{};Ok(renderer.UploadImage(image,imageHandle),"alpha image upload");
    caster.BaseColorImage=imageHandle;
    caster.Alpha=AlphaMode::Clip;
    const auto cutout=capture("alpha-cutout-shadow");Check(cutout==disabled,"transparent caster cast opaque shadow");
    caster.BaseColorImage={};Ok(renderer.ReleaseImage(imageHandle),"alpha image release");
    const std::uint8_t alphaPattern[]{255,255,255,128,255,255,255,255};
    image.Identity=2;image.Width=2;image.RowBytes=8;image.Pixels=alphaPattern;
    Ok(renderer.UploadImage(image,imageHandle),"alpha threshold pattern upload");
    caster.BaseColorImage=imageHandle;caster.Parameters.UvScale[0]=0;
    caster.Parameters.UvOffset[0]=.25f;caster.Parameters.AlphaCutoff=.75f;
    Check(capture("threshold-rejected-shadow")==disabled,"shadow obeys authored UV transform and cutoff");
    caster.Parameters.AlphaCutoff=.25f;
    Check(capture("threshold-accepted-shadow")==offcamera,"shadow accepts alpha above per-instance cutoff");
    caster.Parameters.AlphaCutoff=.75f;caster.Parameters.UvOffset[0]=.75f;
    Check(capture("uv-accepted-shadow")==offcamera,"shadow UV offset selects opaque texel");
    // Observe both passes with the same material. At this cutoff the visible
    // caster and its shadow must disappear together.
    frame.DrawCount=2;caster.Parameters.UvOffset[0]=.25f;
    Check(capture("threshold-main-and-shadow")==disabled,"main and shadow agree on material alpha cutoff");
    caster.BaseColorImage={};caster.Parameters.UvScale[0]=1;caster.Parameters.UvOffset[0]=0;
    caster.Parameters.AlphaCutoff=.5f;Ok(renderer.ReleaseImage(imageHandle),"alpha pattern retirement");
    frame.DrawCount=2;frame.ShadowDraws=nullptr;frame.ShadowDrawCount=0;
    // A receiver with derivative normals must not develop PCF stripes on its
    // own tilted light-space plane. This is not a caster/receiver shadow.
    auto bareVertices=vertices;for(auto& vertex:bareVertices)vertex.NormalY=0;
    mesh.Identity=3;mesh.Vertices=bareVertices.data();mesh.Influences=nullptr;mesh.JointCount=0;
    MeshHandle bare{};Ok(renderer.UploadMesh(mesh,bare),"bare receiver upload");
    draws[0].Mesh=bare;frame.DrawCount=1;
    const auto steepSun=Camera(-12,4,0,14);
    std::copy(steepSun.begin(),steepSun.end(),shadow.ClipFromWorld);shadow.NormalBias=.015f;
    Ok(renderer.PublishGpuGraph(unshadowed.View()),"self-shadow reference graph");frame.Shadow=nullptr;
    const auto bareLit=capture("self-shadow-reference");
    Ok(renderer.PublishGpuGraph(shadowed.View(true)),"self-shadow test graph");frame.Shadow=&shadow;
    const auto bareShadow=capture("self-shadow-receiver");
    unsigned acne=0;for(std::size_t i=0;i<bareLit.size();i+=4)if(bareLit[i]>bareShadow[i]+5)++acne;
    std::printf("receiver_self_shadow_dark_pixels=%u\n",acne);
    Check(acne<256,"PCF self-shadow stripes on an unoccluded receiver");
    shadow=savedShadow;draws[0].Mesh=plane;frame.DrawCount=2;
    Ok(renderer.ReleaseMesh(bare),"bare receiver release");
    // Replacement while two GPU tickets are live preserves each immutable plan.
    ++frame.Target.Version;Ticket first{};Ok(renderer.Submit(frame,first),"first old plan");
    auto newer=shadowed.View(true,2);Ok(renderer.PublishGpuGraph(newer),"replace in flight");
    ++frame.Target.Version;Ticket second{};Ok(renderer.Submit(frame,second),"second new plan");
    GpuGraphInfo accepted{};Ok(renderer.ReadGpuGraph(accepted),"read graph");
    SaveGraph(accepted);
    // A second World uses the same device but owns its graph, slots and targets.
    metal::Renderer other(shared);
    auto otherMesh=mesh;otherMesh.Identity=9;otherMesh.JointCount=0;otherMesh.Influences=nullptr;
    MeshHandle otherPlane{};Ok(other.UploadMesh(otherMesh,otherPlane),"second world upload");
    auto otherGround=ground;otherGround.Mesh=otherPlane;
    auto otherFrame=frame;otherFrame.Target.Identity=2;otherFrame.Target.Version=1;
    otherFrame.Draws=&otherGround;otherFrame.DrawCount=1;otherFrame.Shadow=nullptr;
    Ticket otherTicket{};Ok(other.Submit(otherFrame,otherTicket),"second world submit");
    auto invalid=shadowed;invalid.Passes[3].DependencyCount=0;
    auto bad=invalid.View(true,3);
    Check(renderer.PublishGpuGraph(bad)==Status::Invalid,"unordered hazards accepted");
    GpuGraphInfo retained{};Ok(renderer.ReadGpuGraph(retained),"retained graph");
    Check(retained.Version==2 && retained.CompileCount==accepted.CompileCount,"failed candidate changed graph");
    Ok(renderer.Wait(first),"first wait");Ok(renderer.Wait(second),"second wait");
    Completion a{},b{};Ok(renderer.Poll(first,a),"first poll");Ok(renderer.Poll(second,b),"second poll");
    Check(a.GraphVersion==1 && b.GraphVersion==2 && b.EncodedPassCount==5 && b.ShadowDrawCalls==2,"plan pin or executed passes");
    for(unsigned i=0;i<b.EncodedPassCount;++i)Check(b.EncodedPasses[i]==accepted.Order[i],"compiled order differs from GPU encoding");
    Ok(renderer.Release(first),"first release");Ok(renderer.Release(second),"second release");
    Ok(other.Wait(otherTicket),"second world wait");Completion independent{};
    Ok(other.Poll(otherTicket,independent),"second world completion");
    Check(independent.GraphIdentity!=accepted.Identity && !independent.ShadowDrawCalls && independent.EncodedPassCount==4,
          "world graph or shadow target leaked across controls");
    Ok(other.Release(otherTicket),"second world release");Ok(other.ReleaseMesh(otherPlane),"second world mesh release");
    frame.Target.Width=frame.Target.Height=160;capture("resized-shadow");
    Ok(renderer.ReadGpuGraph(retained),"resized graph info");Check(retained.CompileCount==accepted.CompileCount,"resize rebuilt topology");
    // Clear + copy + output prove the graph drives actual attachments and blits.
    GpuResource resources[]{{1,GpuFormat::TargetColor},{2,GpuFormat::Depth32},{4,GpuFormat::Color8}};
    GpuPass passes[]{
        {.Id=10,.Operation=GpuOperation::Clear,.Color=4,.Depth=2,.ColorLoad=AttachmentLoad::Clear,.DepthLoad=AttachmentLoad::Clear},
        {.Id=11,.Operation=GpuOperation::Copy,.Color=1,.Source=4,.DependsOn={10},.DependencyCount=1},
        {.Id=12,.Operation=GpuOperation::Output,.Color=1,.DependsOn={11},.DependencyCount=1}};
    GpuGraphView copy{sizeof(GpuGraphView),77,1,resources,3,passes,3};
    Ok(renderer.PublishGpuGraph(copy),"copy graph publish");frame.ClearRed=.9f;frame.ClearGreen=.1f;frame.ClearBlue=.2f;
    const auto cleared=capture("graph-copy-output");Check(cleared[0]>220 && cleared[1]<30,"graph failed to replace forward draw path");
    auto discard=copy;passes[0].ColorStore=AttachmentStore::Discard;discard.Version=2;
    Check(renderer.PublishGpuGraph(discard)==Status::Invalid,"read of discarded attachment accepted");
    passes[0].ColorStore=AttachmentStore::Store;passes[0].DependsOn[0]=12;passes[0].DependencyCount=1;
    Check(renderer.PublishGpuGraph(discard)==Status::Invalid,"cycle accepted");
    CheckFullscreen(renderer,other,frame.Target.Version+1);
    Ok(renderer.ReleaseMesh(skin),"skin release");Ok(renderer.ReleaseMesh(plane),"plane release");
    std::printf("gpu_graph=ok directional_shadow=ok skin=ok cutout=ok off_camera=ok pixels=%u\n",darkened);
    return 0;
 } catch(const std::exception& e) {std::fprintf(stderr,"GPU graph failure: %s\n",e.what());return 1;}
}
