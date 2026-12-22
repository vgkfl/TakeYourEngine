#include <Render/control/SceneRenderer.hpp>
#include <Render/include/Support/tye/render/ForwardGraph.hpp>
#include <Render/control/RenderDispatchService.hpp>
#include <Render/include/Support/tye/render/CameraMath.hpp>
#include <RenderPipeline/include/Support/tye/render_pipeline/Pipeline.hpp>
#include <ModuleManager/include/Support/tye/module/Capability.hpp>

#ifdef __OBJC__
#import <Metal/Metal.h>
#endif

#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <thread>
#include <vector>

namespace {
using namespace tye::render;

void Check(bool condition, const char* message) {
    if (!condition) { std::fprintf(stderr, "%s\n", message); std::abort(); }
}

struct Owner final {
    tye::module::ClientRetirementToken* Token =
        tye::module::CreateClientRetirementToken();
    Owner() { Check(Token != nullptr, "create source retirement owner"); }
    ~Owner() {
        Retire();
        tye::module::ReleaseClientRetirementToken(Token);
    }
    void Retire() noexcept { tye::module::RetireClientRetirementToken(Token); }
    std::uint64_t References() const noexcept {
        return std::atomic_ref(Token->References).load(std::memory_order_acquire);
    }
};

tye::abi::ObjectHostContext Context() {
    tye::abi::ObjectHostContext context{};
    context.StructSize = sizeof(context);
    context.Owner = {7, 3};
    context.CodeGeneration = 5;
    context.World = {11, 2};
    return context;
}

Surface Target() {
    Surface target{};
    target.Identity = 31;
    target.Version = 1;
    target.Width = target.Height = 32;
    return target;
}

struct Asset final {
    std::array<Vertex, 3> Vertices{{
        {-0.7f, -0.7f, 0.5f, 1, 0, 0, 1},
        { 0.7f, -0.7f, 0.5f, 1, 0, 0, 1},
        { 0.0f,  0.7f, 0.5f, 1, 0, 0, 1},
    }};
    std::array<std::uint32_t, 3> Indices{{0, 1, 2}};
    std::array<DrawRange, 1> Ranges{{{0, 3, 0}}};
    std::array<std::uint8_t, 4> Pixels{{255, 255, 255, 255}};
    MaterialBinding Material{};
    ImageView Image{};
    std::array<ImageView,TextureSlotCount> Images{};

    SourceView View(std::uint64_t version = 1, bool textured = false) {
        SourceView view{};
        view.ResourceNamespace = tye::MakeTypeId("tye.tests.render.assets");
        view.Identity = 41;
        view.Version = version;
        view.Mesh.Identity = 42;
        view.Mesh.Version = version;
        view.Mesh.Vertices = Vertices.data();
        view.Mesh.VertexCount = static_cast<std::uint32_t>(Vertices.size());
        view.Mesh.Indices = Indices.data();
        view.Mesh.IndexCount = static_cast<std::uint32_t>(Indices.size());
        if (textured) {
            view.Mesh.DrawRanges = Ranges.data();
            view.Mesh.DrawRangeCount = static_cast<std::uint32_t>(Ranges.size());
            view.Materials = &Material;
            view.MaterialCount = 1;
            Image.Identity = 43;
            Image.Version = version;
            Image.Width = Image.Height = 1;
            Image.RowBytes = 4;
            Image.Pixels = Pixels.data();
            Images[0]=Image;
            view.Images = Images.data();
            view.ImageCount = TextureSlotCount;
        }
        return view;
    }
};

std::vector<ExtractedDraw> Snapshot(SourceHandle source) {
    ExtractedDraw draw{};
    draw.Instance.Source = source;
    draw.Instance.Enabled = 1;
    return {draw};
}

void EditorViewRestrictionAndPickingTests() {
    Owner owner;
    SceneRenderer renderer(Context());
    Asset asset;
    auto source = asset.View();
    SourceHandle handle{};
    Check(renderer.Register(source, owner.Token, handle) == Status::Ok, "register picking geometry");
    const InstanceTarget front{(7ull << 32) | 3, (11ull << 32) | 2};
    const InstanceTarget back{(8ull << 32) | 1, (11ull << 32) | 2};
    auto draws = Snapshot(handle);
    draws[0].Target = front;
    draws.push_back(draws[0]);
    draws[1].Target = back;
    draws[1].Instance.WorldFromLocal[14] = .2f;
    Check(renderer.Publish(draws) == Status::Ok, "publish pickable instances");
    View world; world.Identity = 2;
    Check(renderer.PublishView(world) == Status::Ok, "register editor view");
    InstanceTarget hit{};
    Check(renderer.PickPrepared(2, 0, 0, hit) == Status::Ok && hit == front,
          "triangle picking chooses nearest visible instance");
    hit = front;
    Check(renderer.PickPrepared(2, .9f, .9f, hit) == Status::NotFound && hit == front,
          "empty viewport keeps output untouched");
    InstanceRestriction item{front, false, true};
    ViewRestrictions restrictions{sizeof(ViewRestrictions), &item, 1};
    Check(renderer.PublishViewRestrictions(2, restrictions) == Status::Ok &&
          renderer.PickPrepared(2, 0, 0, hit) == Status::Ok && hit == back,
          "unpickable foreground permits selection of background instance");
    Presentation output;
    Check(renderer.Present(Target(), 2, output) == Status::Ok && output.EncodedInstances == 2,
          "picking restriction keeps rendering");
    Check(renderer.Drain() == Status::Ok, "drain picking frame");
    item.Hidden = true; item.Unpickable = false;
    Check(renderer.PublishViewRestrictions(2, restrictions) == Status::Ok &&
          renderer.Present(Target(), 2, output) == Status::Ok && output.EncodedInstances == 1,
          "eye hides only the restricted editor instance");
    Check(renderer.Drain() == Status::Ok, "drain hidden frame");
    Check(renderer.Present(Target(), 1, output) == Status::Ok && output.EncodedInstances == 2 &&
          renderer.PickPrepared(1, 0, 0, hit) == Status::Ok && hit == front,
          "Game view remains unaffected");
    Check(renderer.Drain() == Status::Ok, "drain Game frame");
    item.Target.High += 1;
    Check(renderer.PublishViewRestrictions(2, restrictions) == Status::Invalid &&
          renderer.PickPrepared(2, 0, 0, hit) == Status::Ok && hit == back,
          "cross-World generation input rejected without replacing restrictions");
    item.Target = front; item.Target.Low += 1;
    Check(renderer.PublishViewRestrictions(2, restrictions) == Status::Ok &&
          renderer.PickPrepared(2, 0, 0, hit) == Status::Ok && hit == front,
          "old entity generation cannot hide reused slot");
    const ViewRestrictions clear{};
    Check(renderer.PublishViewRestrictions(2, clear) == Status::Ok &&
          renderer.PickPrepared(2, 0, 0, hit) == Status::Ok && hit == front,
          "empty replacement restores visibility and picking");
    std::array<SkinInfluence, 3> influences{};
    for (auto& skin : influences) skin.Weight[0] = 1;
    auto skinned = asset.View(2);
    skinned.Mesh.JointCount = 1; skinned.Mesh.Influences = influences.data();
    SourceHandle skinHandle{};
    Check(renderer.Register(skinned, owner.Token, skinHandle) == Status::Ok, "register skinned picker");
    auto pose = Snapshot(skinHandle);
    pose[0].Target = front;
    pose[0].Instance.Skinned = 1;
    pose[0].Palette = {1,0,0,0, 0,1,0,0, 0,0,1,0, .8f,0,0,1};
    Check(renderer.Publish(pose) == Status::Ok &&
          renderer.PickPrepared(2, 0, 0, hit) == Status::NotFound &&
          renderer.PickPrepared(2, .8f, 0, hit) == Status::Ok && hit == front,
          "picking follows the committed skinned pose");
    asset.Vertices[0].PositionX = 20;
    Check(renderer.PickPrepared(2, .8f, 0, hit) == Status::Ok && hit == front,
          "picking owns source geometry instead of borrowing caller arrays");
    Check(renderer.PickPrepared(2, 2, 0, hit) == Status::Invalid, "reject invalid pick coordinates");
}

void PreparedImageReadbackTests() {
    Owner owner;
    const auto scope = Context();
    const tye::ModuleGenerationOwner generation{scope.Owner, scope.CodeGeneration};
    auto scene = std::make_shared<SceneRenderer>(scope);
    RenderDispatchService dispatch(generation);
    RenderDispatchToken registration{};
    Asset asset;
    SourceHandle source{};
    Check(scene->Register(asset.View(), owner.Token, source) == Status::Ok &&
          scene->Publish(Snapshot(source)) == Status::Ok &&
          dispatch.Register(generation, scope.World, scene, registration) == Status::Ok,
          "readback uses the existing World snapshot and dispatch registration");
    std::array<std::uint8_t, 32 * 32 * 4> pixels{};
    pixels.fill(0xcc);
    ImageReadback image{sizeof(image), 32, 32, 128, pixels.data(), pixels.size()};
    auto invalid = image;
    invalid.Capacity--;
    Check(dispatch.Capture(scope.World, 1, invalid) == Status::Invalid && pixels[0] == 0xcc &&
          dispatch.Capture({scope.World.Index, scope.World.Generation + 1}, 1, image) == Status::NotFound &&
          dispatch.Capture(scope.World, 900, image) == Status::NotFound && pixels[0] == 0xcc,
          "invalid buffers and stale World/view identities do not write caller pixels");
    Presentation visible{};
    Check(scene->Present(Target(), 1, visible) == Status::Ok &&
          dispatch.Capture(scope.World, 1, image) == Status::Ok,
          "prepared snapshot renders into a caller-owned complete image");
    const auto center = (16 * 32 + 16) * 4;
    Check(pixels[center] > 240 && pixels[center + 1] < 10 && pixels[center + 2] < 10 &&
          pixels[center + 3] == 255 && pixels[0] < 30 && pixels[1] < 35,
          "readback contains rendered geometry and clear background in RGBA order");
    Check(scene->Present(Target(), 1, visible) == Status::NotFound && scene->Drain() == Status::Ok,
          "readback retires its ticket and preserves visible presentation deduplication");
    const tye::abi::QuiesceTransactionHandle transaction{8, 1};
    Check(scene->PrepareQuiesce(transaction), "readback leaves no GPU ownership blocking quiesce");
    pixels.fill(0xcc);
    Check(dispatch.Capture(scope.World, 1, image) == Status::Busy && pixels[center] == 0xcc &&
          scene->AbortQuiesce(transaction), "quiesce rejects capture without writing caller memory");
    dispatch.Unregister(registration);
    Check(dispatch.Capture(scope.World, 1, image) == Status::NotFound && pixels[center] == 0xcc,
          "unregistered Worlds cannot be captured");
}

void CameraImageAspectTests() {
    Owner owner;
    SceneRenderer scene(Context());
    Asset asset;
    SourceHandle source{};
    Check(scene.Register(asset.View(), owner.Token, source) == Status::Ok &&
          scene.Publish(Snapshot(source)) == Status::Ok, "prepare camera aspect fixture");
    std::array<std::uint8_t, 64 * 32 * 4> pixels{}, expected{};
    ImageReadback actualImage{sizeof(ImageReadback), 64, 32, 256, pixels.data(), pixels.size()};
    ImageReadback referenceImage{sizeof(ImageReadback), 64, 32, 256, expected.data(), expected.size()};
    for (auto kind : {ProjectionKind::Perspective, ProjectionKind::Orthographic}) {
        View camera{};
        camera.Identity = 2;
        camera.Projection = ViewProjection::Camera;
        camera.Pose.Eye = {0, 0, 2};
        camera.Lens.Kind = kind;
        camera.Lens.Aspect = .25f; // Deliberately narrow editor panel.
        camera.ClipFromWorld[0] = NAN; // Pose/lens, not caller matrix, are authoritative.
        View reference{};
        reference.Identity = 3;
        auto lens = camera.Lens;
        lens.Aspect = 2;
        std::array<float, 16> matrix{};
        Check(BuildClipFromWorld(camera.Pose, lens, matrix), "build independent output-aspect reference");
        std::copy(matrix.begin(), matrix.end(), reference.ClipFromWorld);
        Presentation visible{};
        Check(scene.PublishView(camera) == Status::Ok &&
              scene.PublishView(reference) == Status::Ok &&
              scene.Present(Target(), 2, visible) == Status::Ok &&
              scene.Capture(2, actualImage) == Status::Ok &&
              scene.Capture(3, referenceImage) == Status::Ok && pixels == expected,
              "camera readback reprojects perspective/orthographic data at the output aspect");
        const auto center = (16 * 64 + 32) * 4;
        Check(pixels[center] > 240 && pixels[center+1] < 10 && pixels[0] < 30,
              "aspect comparison includes actual geometry and background");
        Check(scene.Present(Target(), 2, visible) == Status::NotFound,
              "offscreen aspect does not change the visible camera or presentation cache");
        auto invalid = camera;
        invalid.Lens.Near = invalid.Lens.Far;
        Check(scene.PublishView(invalid) == Status::Invalid &&
              scene.Capture(2, actualImage) == Status::Ok && pixels == expected,
              "invalid camera data preserves the accepted capture camera");
        // Change only the dock aspect: the same camera output must stay identical.
        camera.Lens.Aspect = 3;
        Check(scene.PublishView(camera) == Status::Ok &&
              scene.Capture(2, actualImage) == Status::Ok && pixels == expected,
              "resizing the editor panel cannot stretch the project preview");
    }
    Check(scene.Drain() == Status::Ok, "camera captures retire through the shared GPU ledger");
}

void OrderedViewPipelineTests() {
    using tye::render_pipeline::PreparedPipeline;
    const auto load = [](std::string_view name) -> std::optional<std::string> {
        std::ifstream input(std::filesystem::path(TYE_RENDER_PIPELINE_FIXTURES) / name);
        if (!input) return std::nullopt;
        return std::string(std::istreambuf_iterator<char>(input), {});
    };
    auto forwardText = load("Forward.pipeline.json");
    auto transmissionText = load("Transmission.pipeline.json");
    Check(forwardText && transmissionText, "read pipeline fixtures");
    auto forward = PreparedPipeline::Prepare(*forwardText, 31, 1, load);
    auto transmission = PreparedPipeline::Prepare(*transmissionText, 32, 1, load);
    Check(forward && transmission, "prepare both authored pipelines");

    Owner owner;
    SceneRenderer renderer(Context());
    Asset asset;
    SourceHandle source{};
    View other{};
    other.Identity = 2;
    Check(renderer.Register(asset.View(),owner.Token,source) == Status::Ok &&
          renderer.Publish(Snapshot(source)) == Status::Ok &&
          renderer.PublishView(other) == Status::Ok, "prepare two cameras in the same World");
    RenderControlApi api{};
    api.PublishViewGpuGraph = [](void* control, std::uint64_t view, const GpuGraphView* graph) noexcept {
        return static_cast<SceneRenderer*>(control)->PublishViewGpuGraph(view,*graph);
    };
    Check(forward.Value().Publish(api,&renderer,1) == Status::Ok &&
          transmission.Value().Publish(api,&renderer,2) == Status::Ok, "publish distinct camera pipelines");

    std::array<std::uint8_t,32*32*4> standard{}, special{};
    ImageReadback standardImage{sizeof(ImageReadback),32,32,128,standard.data(),standard.size()};
    ImageReadback specialImage{sizeof(ImageReadback),32,32,128,special.data(),special.size()};
    Check(renderer.Capture(1,standardImage) == Status::Ok &&
          renderer.Capture(2,specialImage) == Status::Ok, "draw both camera pipelines");
    const auto overlap = (16*32+18)*4;
    const auto single = (16*32+11)*4;
    Check(standard[overlap] > 240 && standard[overlap+1] < 10 &&
          special[0] == 255 && special[1] >= 127 && special[1] <= 128 &&
          special[overlap] >= 63 && special[overlap] <= 65 &&
          special[overlap+1] >= 70 && special[overlap+1] <= 73 &&
          special[single] >= 127 && special[single] <= 128,
          "forward pixels and two-pass transmission differ as configured");

    auto invalidText = *transmissionText;
    const auto at = invalidText.find("Transmission@Puppet");
    Check(at != std::string::npos, "locate test connection");
    invalidText.replace(at, std::string_view("Transmission@Puppet").size(), "Transmission@Present");
    Check(!PreparedPipeline::Prepare(invalidText,32,2,load), "later producer is rejected");
    auto broken = PreparedPipeline::Prepare(*transmissionText,32,2,[&](std::string_view name) {
        if (name == "Screen.metal") return std::optional<std::string>("invalid program !");
        return load(name);
    });
    GpuGraphInfo info{};
    Check(broken && broken.Value().Publish(api,&renderer,2) == Status::Invalid &&
          renderer.ReadViewGpuGraph(2,info) == Status::Ok && info.Version == 1 && info.Identity == 32,
          "a rejected candidate preserves the accepted view plan");

    Presentation frame{};
    Check(renderer.Present(Target(),2,frame) == Status::Ok &&
          forward.Value().Publish(api,&renderer,2) == Status::Ok &&
          renderer.Capture(2,specialImage) == Status::Ok && special == standard,
          "replacing a live camera pipeline changes its next frame only");
    Presentation replacement{};
    Check(renderer.Present(Target(),2,replacement) == Status::Ok &&
          renderer.RemoveView(2) == Status::Ok && renderer.Capture(2,specialImage) == Status::NotFound,
          "remove the camera while its replacement frame is retained");
    Completion completion{};
    Check(renderer.ObserveCompletion(replacement.Accepted,completion) == Status::Ok &&
          completion.GraphIdentity == 31 && completion.GraphVersion == 1 &&
          renderer.Capture(1,standardImage) == Status::Ok &&
          renderer.Drain() == Status::Ok, "retire the exact view plan after completion");
}

void ViewEffectTimeTests() {
    SceneRenderer renderer(Context());
    const GpuResource resources[]{{1, GpuFormat::TargetColor}};
    const GpuPass passes[]{
        {.Id=1,.Operation=GpuOperation::FullscreenGraph,.Color=1,.ColorLoad=AttachmentLoad::Clear,.Shader=1},
        {.Id=2,.Operation=GpuOperation::Output,.Color=1}
    };
    static constexpr char source[] = R"metal(
float4 tye_fullscreen_graph(float2 uv, constant TyeFullscreenFrame& frame, float4 parameters) {
    return float4(frame.Temporal.x, 0, 0, 1);
})metal";
    const FullscreenShader shader{1, sizeof(source) - 1, source};
    GpuGraphView graph{};
    graph.Identity = 79;
    graph.Version = 1;
    graph.Resources = resources;
    graph.ResourceCount = std::size(resources);
    graph.Passes = passes;
    graph.PassCount = std::size(passes);
    graph.Shaders = &shader;
    graph.ShaderCount = 1;
    ViewWithEffectTime timed{};
    timed.Camera.StructSize = sizeof(timed);
    timed.Camera.Identity = 2;
    timed.Seconds = .25f;
    Check(renderer.Publish({}) == Status::Ok &&
          renderer.PublishView(timed.Camera) == Status::Ok &&
          renderer.PublishViewGpuGraph(2, graph) == Status::Ok, "bind a timed view to its own graph");
    std::array<std::uint8_t, 16 * 16 * 4> pixels{};
    ImageReadback output{sizeof(ImageReadback), 16, 16, 64, pixels.data(), pixels.size()};
    const auto captured = renderer.Capture(2, output);
    if (captured != Status::Ok || pixels[0] < 63 || pixels[0] > 64)
        std::fprintf(stderr, "Timed sample status=%u rgba=%u,%u,%u,%u\n",
            unsigned(captured), pixels[0], pixels[1], pixels[2], pixels[3]);
    Check(captured == Status::Ok && pixels[0] >= 63 && pixels[0] <= 64, "Metal receives the explicit view time");
    timed.Seconds = -1;
    Check(renderer.PublishView(timed.Camera) == Status::Invalid &&
          renderer.Capture(2, output) == Status::Ok && pixels[0] >= 63 && pixels[0] <= 64,
          "invalid time preserves the last published view");
    timed.Seconds = .75f;
    Check(renderer.PublishView(timed.Camera) == Status::Ok &&
          renderer.Capture(2, output) == Status::Ok && pixels[0] >= 190 && pixels[0] <= 192,
          "time alone updates the published view");
    View ordinary{};
    ordinary.Identity = 2;
    Check(renderer.PublishView(ordinary) == Status::Ok &&
          renderer.Capture(2, output) == Status::Ok && pixels[0] == 0,
          "ordinary View restores the renderer clock");
}

void HdrHistoryTests() {
    using tye::render::metal::Renderer;
    Renderer renderer;
    const GpuResource resources[]{
        {1,GpuFormat::TargetColor},
        {2,GpuFormat::R32Float,1,1,1,GpuStorage::History},
        {3,GpuFormat::Rgba16Float,0,0,2},
    };
    GpuPass passes[]{
        {.Id=1,.Operation=GpuOperation::FullscreenGraph,.Color=3,.ColorLoad=AttachmentLoad::Clear,.Shader=1},
        {.Id=2,.Operation=GpuOperation::FullscreenGraph,.Color=2,.ColorLoad=AttachmentLoad::Clear,.Shader=2,
         .TextureInputs={3,2},.TextureInputCount=2,.PreviousTextureInputsMask=2},
        {.Id=3,.Operation=GpuOperation::FullscreenGraph,.Color=1,.ColorLoad=AttachmentLoad::Clear,.Shader=3,
         .TextureInputs={2},.TextureInputCount=1},
        {.Id=4,.Operation=GpuOperation::Output,.Color=1}
    };
    static constexpr char seed[] = R"metal(
float4 tye_fullscreen_graph(float2 uv, constant TyeFullscreenFrame& frame, float4 parameters) {
    float value = frame.OutputSize.x == 17 && frame.OutputSize.y == 16 ? 4.0 : 2.0;
    if (frame.Temporal.z > 0 && abs(frame.PreviousClipFromWorld[3].x) > 0.1) value *= 0.5;
    return float4(value);
})metal";
    static constexpr char adapt[] = R"metal(
float4 tye_fullscreen_graph(float2 uv, constant TyeFullscreenFrame& frame, float4 parameters,
                            texture2d<float> hdr, texture2d<float> previous) {
    return float4(previous.read(uint2(0)).r + hdr.read(uint2(0)).r / 16.0);
})metal";
    static constexpr char display[] = R"metal(
float4 tye_fullscreen_graph(float2 uv, constant TyeFullscreenFrame& frame, float4 parameters,
                            texture2d<float> exposure) {
    return float4(exposure.read(uint2(0)).rrr, 1.0);
})metal";
    const FullscreenShader shaders[]{
        {1,sizeof(seed)-1,seed}, {2,sizeof(adapt)-1,adapt}, {3,sizeof(display)-1,display}
    };
    GpuGraphView graph{};
    graph.Identity = 80; graph.Version = 1;
    graph.Resources = resources; graph.ResourceCount = std::size(resources);
    graph.Passes = passes; graph.PassCount = std::size(passes);
    graph.Shaders = shaders; graph.ShaderCount = std::size(shaders);
    Check(renderer.PublishGpuGraph(graph,1) == Status::Ok &&
          renderer.PublishGpuGraph(graph,2) == Status::Ok &&
          renderer.PublishGpuGraph(graph) == Status::Invalid, "history requires an ordered view plan");
    passes[1].PreviousTextureInputsMask = 1;
    ++graph.Version;
    Check(renderer.PublishGpuGraph(graph,1) == Status::Invalid, "previous input must use history storage");
    passes[1].PreviousTextureInputsMask = 0;
    Check(renderer.PublishGpuGraph(graph,1) == Status::Invalid, "current-frame write feedback is invalid");
    passes[1].PreviousTextureInputsMask = 2;
    std::swap(passes[0],passes[1]);
    Check(renderer.PublishGpuGraph(graph,1) == Status::Invalid, "current inputs require an earlier writer");
    std::swap(passes[0],passes[1]);

    Frame frame{};
    frame.Target = Target();
    frame.Target.Width = 33;
    frame.Target.Height = 31;
    const auto submit = [&](std::uint64_t view, bool independent = false) {
        Ticket ticket{};
        Check(renderer.Submit(frame,ticket,view,independent) == Status::Ok, "submit HDR history frame");
        ++frame.Target.Version;
        return ticket;
    };
    const auto verify = [&](Ticket ticket, int expected, std::uint64_t version = 1) {
        Completion completion{};
        Check(renderer.Wait(ticket) == Status::Ok && renderer.Poll(ticket,completion) == Status::Ok &&
              completion.State == CompletionState::Complete && completion.GraphVersion == version,
              "finish the submitted graph version");
        std::vector<std::uint8_t> pixels(frame.Target.Width * frame.Target.Height * 4);
        ImageReadback output{sizeof(ImageReadback), frame.Target.Width, frame.Target.Height,
            frame.Target.Width * 4, pixels.data(), pixels.size()};
        Check(renderer.ReadPixels(ticket,output) == Status::Ok && std::abs(int(pixels[0]) - expected) <= 1 &&
              renderer.Release(ticket) == Status::Ok, "read the actual GPU history sample and retire frame");
    };
    const auto first = submit(1);
    frame.WorldFromClip[12] = 0.25f;
    const auto second = submit(1);
    verify(first,64);
    verify(second,128);
    verify(submit(2),64);
    verify(submit(1,true),64);
    verify(submit(1),159);
    frame.Target.Width = 32;
    verify(submit(1),32);
    Check(renderer.PublishGpuGraph(graph,1) == Status::Ok, "replace history plan");
    verify(submit(1),32,2);
    Check(renderer.Drain() == Status::Ok, "retire HDR history frames");
}

void OfflineHlslTests(const char* artifact) {
    using tye::render_pipeline::PreparedPipeline;
    constexpr std::string_view config = R"json({
      "schemaVersion":1,
      "resources":{"Window":"Window","Color":"Color"},
      "passes":[
        {"id":"Seed","operation":"FullscreenGraph","color":"Color","materials":["Fill"]},
        {"id":"Grade","operation":"Fullscreen","source":"Color@Seed","color":"Window","materials":["Gray"]},
        {"id":"Present","operation":"Output","color":"Window@Grade"}
      ]
    })json";
    const auto load = [&](std::string_view name) -> std::optional<std::string> {
        if (name == "Window") return R"({"schemaVersion":1,"type":"RenderTexture","format":"target"})";
        if (name == "Color") return R"({"schemaVersion":1,"type":"RenderTexture","format":"color8"})";
        if (name == "Fill") return R"({"schemaVersion":1,"shader":"Fill.metal","parameters":[1,0,0,0]})";
        if (name == "Fill.metal") return R"(
float4 tye_fullscreen_graph(float2 uv, constant TyeFullscreenFrame& frame, float4 parameters) {
    return float4(parameters.x, 0, 0, 1);
}
)";
        if (name == "Gray") return R"({"schemaVersion":1,"shader":"Gray.metalbin.json","parameters":[1,0,0,0]})";
        if (name == "Gray.metalbin.json") {
            std::ifstream input(artifact);
            if (input) return std::string(std::istreambuf_iterator<char>(input),{});
        }
        return std::nullopt;
    };
    auto prepared = PreparedPipeline::Prepare(config,87,1,load);
    Check(bool(prepared),"decode the actual HLSL-generated Metal library");
    metal::Renderer renderer;
    prepared.Value().WithGraph([&](const GpuGraphView& input) {
        Check(renderer.PublishGpuGraph(input,1) == Status::Ok,"load offline fragment and validate actual bindings");
        auto candidate = input;
        candidate.Version = 2;
        std::array programs{input.Shaders[0],input.Shaders[1]};
        auto& program = programs[1];
        Check(program.Format == GpuProgramFormat::MetalFullscreenLibrary,
              "the second pass uses the offline artifact");
        auto badBytes = std::string(program.Source,program.SourceBytes);
        badBytes.resize(20);
        program.Source = badBytes.data();
        program.SourceBytes = static_cast<std::uint32_t>(badBytes.size());
        candidate.Shaders = programs.data();
        Check(renderer.PublishGpuGraph(candidate,1) == Status::Invalid,
              "invalid offline artifacts preserve the accepted program");
    });
    Frame frame{};
    frame.Target = Target();
    Ticket ticket{};
    Check(renderer.Submit(frame,ticket,1) == Status::Ok && renderer.Wait(ticket) == Status::Ok,
          "render a frame using the compiled HLSL fragment");
    Completion result{};
    Check(renderer.Poll(ticket,result) == Status::Ok && result.GraphVersion == 1 &&
          result.PixelsValid && std::abs(int(result.CenterRgba[0])-54)<=1 &&
          result.CenterRgba[0]==result.CenterRgba[1] && result.CenterRgba[0]==result.CenterRgba[2],
          "HLSL grayscale fragment produces the expected real pixels");
    Check(renderer.Release(ticket)==Status::Ok,"retire the artifact frame");
    auto hdr = PreparedPipeline::Prepare(config,88,1,[&](std::string_view name) {
        if (name == "Color") return std::optional<std::string>{
            R"({"schemaVersion":1,"type":"RenderTexture","format":"rgba16float"})"};
        if (name == "Fill") return std::optional<std::string>{
            R"({"schemaVersion":1,"shader":"Fill.metal","parameters":[2,0,0,0]})"};
        return load(name);
    });
    Check(bool(hdr),"prepare the offline program with an HDR source");
    hdr.Value().WithGraph([&](const GpuGraphView& input) {
        Check(renderer.PublishGpuGraph(input,1) == Status::Ok,"publish the offline HDR graph");
    });
    ++frame.Target.Version;
    const auto hdrSubmit = renderer.Submit(frame,ticket,1);
    if (hdrSubmit != Status::Ok)
        std::fprintf(stderr,"HDR offline submit status %u\n",unsigned(hdrSubmit));
    Check(hdrSubmit == Status::Ok && renderer.Wait(ticket) == Status::Ok,
          "execute the offline fragment with an HDR sample");
    Check(renderer.Poll(ticket,result) == Status::Ok && result.PixelsValid &&
          std::abs(int(result.CenterRgba[0])-108)<=1 &&
          result.CenterRgba[0]==result.CenterRgba[1] && result.CenterRgba[0]==result.CenterRgba[2],
          "the offline fragment samples HDR values above one without clamping");
    Check(renderer.Release(ticket)==Status::Ok,"retire HDR artifact frame");
}

constexpr auto NativeCapability = tye::MakeTypeId("tye.tests.render.native");
constexpr auto NativeWrite = tye::MakeTypeId("tye.tests.render.native.write");
constexpr auto NativeDraw = tye::MakeTypeId("tye.tests.render.native.draw");

std::uint32_t SupportsNative(std::uint64_t entry,GpuOperation op) noexcept {
    return (entry == NativeWrite && op == GpuOperation::NativeCompute) ||
           (entry == NativeDraw && op == GpuOperation::NativeRender);
}

std::uint32_t EncodeNative(const NativeGpuPassContext* input) noexcept {
    if (!input || input->StructSize != sizeof(*input) || input->Backend != NativeGpuBackend::Metal ||
        !input->Device || !input->Encoder || input->View != 1 || input->BufferCount != 1 ||
        input->TextureCount != 0 || input->Buffers[0].ElementCount != 1 ||
        input->Buffers[0].Stride != 4 || !input->Buffers[0].Buffer || input->Width != 32 || input->Height != 32)
        return 0;
    auto device = static_cast<id<MTLDevice>>(input->Device);
    auto buffer = static_cast<id<MTLBuffer>>(input->Buffers[0].Buffer);
    auto library = [device newLibraryWithSource:@R"metal(
#include <metal_stdlib>
using namespace metal;
kernel void fill(device uint* output [[buffer(0)]], constant uint& value [[buffer(1)]],
                 threadgroup uint* scratch [[threadgroup(0)]],
                 uint lane [[thread_index_in_threadgroup]]) {
    scratch[lane] = lane;
    threadgroup_barrier(mem_flags::mem_threadgroup);
    if (lane == 0) {
        uint sum = value;
        for (uint i=0; i<8; ++i) sum += scratch[i];
        output[0] = sum;
    }
}
vertex float4 tri(uint vertexId [[vertex_id]]) {
    const float2 p = float2((vertexId << 1) & 2, vertexId & 2);
    return float4(p * 2 - 1, 0, 1);
}
fragment float4 read_color(device const uint* input [[buffer(0)]]) {
    return float4(float(input[0])/255.0, 0.31, 0.17, 1);
}
)metal" options:nil error:nil];
    if (!library) return 0;
    bool ok = false;
    if (input->Entry == NativeWrite && input->Buffers[0].Access == NativeGpuAccess::Write &&
        !input->Color.Texture && !input->Depth.Texture) {
        auto function = [library newFunctionWithName:@"fill"];
        auto pipeline = [device newComputePipelineStateWithFunction:function error:nil];
        if (pipeline) {
            auto encoder = static_cast<id<MTLComputeCommandEncoder>>(input->Encoder);
            const auto value = static_cast<std::uint32_t>(input->Parameters[0]);
            [encoder setComputePipelineState:pipeline];
            [encoder setBuffer:buffer offset:0 atIndex:0];
            [encoder setBytes:&value length:sizeof(value) atIndex:1];
            // Dynamic threadgroup memory is not exposed by the generic Compute pass.
            [encoder setThreadgroupMemoryLength:8*sizeof(std::uint32_t) atIndex:0];
            [encoder dispatchThreadgroups:MTLSizeMake(1,1,1) threadsPerThreadgroup:MTLSizeMake(8,1,1)];
            ok = true;
        }
        [pipeline release];
        [function release];
    } else if (input->Entry == NativeDraw && input->Buffers[0].Access == NativeGpuAccess::Read &&
               input->Color.Access == NativeGpuAccess::Write && input->Color.Texture && !input->Depth.Texture) {
        auto descriptor = [[MTLRenderPipelineDescriptor alloc] init];
        auto vertex = [library newFunctionWithName:@"tri"];
        auto fragment = [library newFunctionWithName:@"read_color"];
        descriptor.vertexFunction = vertex;
        descriptor.fragmentFunction = fragment;
        auto texture = static_cast<id<MTLTexture>>(input->Color.Texture);
        descriptor.colorAttachments[0].pixelFormat = texture.pixelFormat;
        auto pipeline = [device newRenderPipelineStateWithDescriptor:descriptor error:nil];
        if (pipeline) {
            auto encoder = static_cast<id<MTLRenderCommandEncoder>>(input->Encoder);
            [encoder setRenderPipelineState:pipeline];
            [encoder setFragmentBuffer:buffer offset:0 atIndex:0];
            [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
            ok = true;
        }
        [pipeline release];
        [descriptor release];
        [vertex release];
        [fragment release];
    }
    [library release];
    return ok ? 1 : 0;
}

void NativePassTests() {
    using namespace tye;
    using tye::render_pipeline::PreparedPipeline;
    constexpr std::string_view config = R"json({
        "schemaVersion":1,"resources":{"Window":"Window","Signal":"Signal"},
        "passes":[
            {"id":"Seed","operation":"NativeCompute","native":{"platform":"macOS","backend":"Metal","capability":"tye.tests.render.native",
             "entry":"tye.tests.render.native.write"},"buffers":[{"write":"Signal"}],"parameters":[61,0,0,0]},
            {"id":"Draw","operation":"NativeRender","native":{"platform":"macOS","backend":"Metal","capability":"tye.tests.render.native",
             "entry":"tye.tests.render.native.draw"},"buffers":["Signal@Seed"],"color":"Window"},
            {"id":"Present","operation":"Output","color":"Window@Draw"}
        ]
    })json";
    const auto resolve = [](std::string_view name) -> std::optional<std::string> {
        if (name == "Window") return R"({"schemaVersion":1,"type":"RenderTexture","format":"target"})";
        if (name == "Signal") return R"({"schemaVersion":1,"type":"GpuBuffer","elementCount":1,"stride":4})";
        return std::nullopt;
    };
    auto recipe = PreparedPipeline::Prepare(config,94,1,resolve);
    const NativeGpuPassApi api{&SupportsNative,&EncodeNative};
    struct Providers {
        ModuleGenerationOwner Owner{{4,1},7};
        std::shared_ptr<int> Code = std::make_shared<int>(1);
        const NativeGpuPassApi* Api;
        Result<CapabilityLeaseData> RequireCapabilityData(const CapabilityRequirement& request) {
            if (!Code || request.Capability != NativeCapability || request.ContractHash != NativeGpuPassApi::Contract)
                return Result<CapabilityLeaseData>::Failure("test.unavailable","No native encode capability.");
            return Result<CapabilityLeaseData>::Success(CapabilityLeaseData{Code,Api,Owner,
                NativeGpuPassApi::Version,sizeof(NativeGpuPassApi),request.ContractHash,1});
        }
    } providers{{{4,1},7},std::make_shared<int>(1),&api};
    CapabilityContext context({
        &providers,[](void*,const CapabilityRequirement&) -> Result<CapabilityLeaseData> {
            return Result<CapabilityLeaseData>::Failure("test.unexpected","Expected exact provider selection.");
        },std::make_shared<int>(0),
        [](void* opaque,const CapabilityRequirement& requirement,ModuleGenerationOwner requested) -> Result<CapabilityLeaseData> {
            auto& providers = *static_cast<Providers*>(opaque);
            if (providers.Owner != requested)
                return Result<CapabilityLeaseData>::Failure("test.stale","Provider generation is stale.");
            return providers.RequireCapabilityData(requirement);
        }});
    Check(bool(recipe) && bool(recipe.Value().BindNativeProviders(providers)),"prepare native pass provider identities");
    metal::Renderer renderer;
    recipe.Value().WithGraph([&](const GpuGraphView& graph) {
        Check(renderer.PublishGpuGraph(graph,1,&context)==Status::Ok,"adopt native render and compute passes");
        const auto rejectTarget = [&](std::string_view pass, std::string_view before,
                                      std::string_view after, std::string_view code) {
            auto candidate = std::string(config);
            candidate.replace(candidate.find(before,candidate.find(pass)),before.size(),after);
            auto replacement = PreparedPipeline::Prepare(candidate,94,2,resolve);
            Check(!replacement && replacement.GetError().Code()==code &&
                  replacement.GetError().Message().find(pass)!=std::string_view::npos,
                  "unsupported native targets must identify the pass before provider binding");
        };
        rejectTarget("Seed",R"("platform":"macOS",)","","render.native_target_missing");
        rejectTarget("Draw",R"("backend":"Metal",)","","render.native_target_missing");
        rejectTarget("Seed","macOS","iOS","render.native_target_unsupported");
        rejectTarget("Draw","Metal","Vulkan","render.native_target_unsupported");
        std::array passes{graph.Passes[0],graph.Passes[1],graph.Passes[2]};
        auto bad = graph;
        bad.Version = 2;
        bad.Passes = passes.data();
        ++passes[0].NativeOwner.CodeGeneration;
        Check(renderer.PublishGpuGraph(bad,1,&context)==Status::NotFound,"reject foreign provider generation");
        passes[0].NativeOwner = providers.Owner;
        passes[0].NativeEntry = NativeDraw;
        Check(renderer.PublishGpuGraph(bad,1,&context)==Status::Invalid,"reject unsupported native entry");
    });
    std::weak_ptr<int> original = providers.Code;
    providers.Code.reset();
    Frame frame{};
    frame.Target = Target();
    Ticket ticket{};
    Check(!original.expired() && renderer.Submit(frame,ticket,1)==Status::Ok,
          "accepted graph retains the provider when the project releases its reference");
    Check(renderer.RemoveViewGraph(1)==Status::Ok && !original.expired(),"in-flight commands retain exact native code");
    Completion result{};
    Check(renderer.Wait(ticket)==Status::Ok && renderer.Poll(ticket,result)==Status::Ok &&
          result.PixelsValid && result.GraphVersion==1 && std::abs(int(result.CenterRgba[0])-(61+28))<=1,
          "native render reads the sum of lanes 0..7 from a native Metal threadgroup");
    Check(renderer.Release(ticket)==Status::Ok && original.expired(),"retirement releases the native provider");
}

void PassTriggerTests() {
    using tye::render_pipeline::PreparedPipeline;
    constexpr std::string_view config = R"json({
      "schemaVersion":1,
      "resources":{"Window":"Window","Color":"Color","Sample":"Data"},
      "passes":[
        {"id":"Seed","operation":"Compute","trigger":"manual","workItems":1,
         "buffers":[{"write":"Sample"}],"materials":["SeedProgram"]},
        {"id":"Grade","operation":"FullscreenGraph","trigger":"onChange","color":"Color",
         "buffers":["Sample@Seed"],"materials":["GradeProgram"]},
        {"id":"Copy","operation":"Copy","source":"Color@Grade","color":"Window"},
        {"id":"Present","operation":"Output","color":"Window@Copy"}
      ]
    })json";
    const auto resolve = [](std::string_view name) -> std::optional<std::string> {
        if (name=="Window") return R"({"schemaVersion":1,"type":"RenderTexture","format":"target"})";
        if (name=="Color") return R"({"schemaVersion":1,"type":"RenderTexture","format":"color8","retained":true})";
        if (name=="Data") return R"({"schemaVersion":1,"type":"GpuBuffer","elementCount":1,"stride":4,"retained":true})";
        if (name=="SeedProgram") return R"({"schemaVersion":1,"shader":"Seed.metal"})";
        if (name=="GradeProgram") return R"({"schemaVersion":1,"shader":"Grade.metal"})";
        if (name=="Seed.metal") return R"metal(
            void tye_compute_graph(uint index, constant TyeFullscreenFrame& frame, float4 parameters,
                                   device uint* output) { output[index] = uint(frame.CameraPosition.x); }
        )metal";
        if (name=="Grade.metal") return R"metal(
            float4 tye_fullscreen_graph(float2 uv, constant TyeFullscreenFrame& frame, float4 parameters,
                                        device const uint* input) {
                return float4(float(input[0])/255, 0, 0, 1);
            }
        )metal";
        return std::nullopt;
    };
    const auto prepared = PreparedPipeline::Prepare(config,93,1,resolve);
    Check(bool(prepared) && prepared.Value().PassId("Seed")==1 &&
          prepared.Value().PassId("absent")==0,"resolve author pass names for trigger requests");
    metal::Renderer renderer;
    prepared.Value().WithGraph([&](const GpuGraphView& graph) {
        Check(renderer.PublishGpuGraph(graph,1)==Status::Ok && renderer.PublishGpuGraph(graph,2)==Status::Ok,
              "adopt independent retained graphs");
        auto invalid = graph;
        invalid.Version = 2;
        auto buffer = graph.Buffers[0];
        buffer.Storage = GpuStorage::Frame;
        invalid.Buffers = &buffer;
        Check(renderer.PublishGpuGraph(invalid,1)==Status::Invalid,
              "reject a conditional pass with an ephemeral output");
    });
    GpuGraphInfo first{}, second{};
    Check(renderer.ReadGpuGraph(first,1)==Status::Ok && renderer.ReadGpuGraph(second,2)==Status::Ok &&
          first.Generation != second.Generation,"distinct adopted view generations");
    Frame frame{};
    frame.Target = Target();
    const auto submit = [&](std::uint64_t view,int input,bool capture = false) {
        frame.CameraPosition[0] = static_cast<float>(input);
        Ticket ticket{};
        Check(renderer.Submit(frame,ticket,view,capture)==Status::Ok,"submit retained graph");
        ++frame.Target.Version;
        return ticket;
    };
    const auto verify = [&](Ticket ticket,int byte,std::initializer_list<std::uint32_t> passes) {
        Completion completion{};
        Check(renderer.Wait(ticket)==Status::Ok && renderer.Poll(ticket,completion)==Status::Ok &&
              completion.PixelsValid && std::abs(int(completion.CenterRgba[0])-byte)<=1 &&
              completion.EncodedPassCount==passes.size() &&
              std::equal(passes.begin(),passes.end(),completion.EncodedPasses) &&
              renderer.Release(ticket)==Status::Ok,"verify actual pixels and encoded pass IDs");
    };
    verify(submit(1,37),37,{1,2,3,4});
    verify(submit(2,101),101,{1,2,3,4});
    verify(submit(1,77),37,{3,4});
    GpuPassRequest request{sizeof(GpuPassRequest),1,first.Generation,2};
    Check(renderer.RequestViewGpuPass(2,request)==Status::NotFound &&
          renderer.RequestViewGpuPass(1,request)==Status::Ok,"request applies only to the matching view generation");
    verify(submit(1,55,true),55,{1,2,3,4});
    const auto triggered = submit(1,77);
    // A following frame uses the latest queued output even before retirement.
    const auto follower = submit(1,92);
    verify(triggered,77,{1,2,3,4});
    verify(follower,77,{3,4});
    Check(renderer.RequestViewGpuPass(1,request)==Status::Ok,"retry the accepted revision");
    request.Revision = 1;
    Check(renderer.RequestViewGpuPass(1,request)==Status::Invalid,"reject an older trigger revision");
    verify(submit(1,222),77,{3,4});
    verify(submit(2,222),101,{3,4});
    frame.Target.Width = 48;
    verify(submit(1,112),112,{1,2,3,4});
    const auto beforeRemove = submit(1,123);
    prepared.Value().WithGraph([&](const GpuGraphView& graph) {
        Check(renderer.RemoveViewGraph(1)==Status::Ok && renderer.PublishGpuGraph(graph,1)==Status::Ok &&
              renderer.RequestViewGpuPass(1,request)==Status::NotFound,"remove and republish reject stale requests");
    });
    const auto afterRecreate = submit(1,199);
    verify(beforeRemove,112,{3,4});
    verify(afterRecreate,199,{1,2,3,4});

    std::string uploads(config);
    auto replace=[&](std::string_view from,std::string_view to) {
        uploads.replace(uploads.find(from),from.size(),to);
    };
    replace("Compute","Upload");
    replace(R"("workItems":1,)","");
    replace(R"(,"materials":["SeedProgram"])","");
    replace("onChange","onInputs");
    auto stream=PreparedPipeline::Prepare(uploads,94,1,resolve);
    Check(bool(stream),"prepare manual upload and input-driven field");
    stream.Value().WithGraph([&](const GpuGraphView& graph) {
        Check(renderer.PublishGpuGraph(graph,1)==Status::Ok,"publish upload graph");
    });
    Check(renderer.ReadGpuGraph(first,1)==Status::Ok,"inspect upload generation");
    verify(submit(1,0),0,{1,2,3,4});
    std::uint32_t value=135;
    GpuPassUpload update{{sizeof(GpuPassUpload),1,first.Generation,1},&value,8};
    Check(renderer.RequestViewGpuPass(1,update.Request)==Status::Invalid,"reject oversize payload");
    update.Size=4;
    Check(renderer.RequestViewGpuPass(1,update.Request)==Status::Ok,"snapshot upload");
    value=32;
    Check(renderer.RequestViewGpuPass(1,update.Request)==Status::Invalid,"immutable revision");
    verify(submit(1,50),135,{1,2,3,4});
    verify(submit(1,75),135,{3,4});
    verify(submit(1,75,true),135,{1,2,3,4});
    update.Request.Revision++;
    update.Size=0;
    Check(renderer.RequestViewGpuPass(1,update.Request)==Status::Ok,"clear contact payload");
    verify(submit(1,75),0,{1,2,3,4});
}

void ComputeBufferTests() {
    using tye::render_pipeline::PreparedPipeline;
    constexpr std::string_view config = R"json({
      "schemaVersion": 1,
      "resources": {"Window":"Window","Prepared":"Data","Final":"Data"},
      "passes": [
        {"id":"Seed","operation":"Compute","workItems":7,"buffers":[{"write":"Prepared"}],"materials":["Seed"]},
        {"id":"Transform","operation":"Compute","workItems":7,
         "buffers":["Prepared@Seed",{"write":"Final"}],"materials":["Transform"]},
        {"id":"Show","operation":"FullscreenGraph","color":"Window","buffers":["Final@Transform"],"materials":["Show"]},
        {"id":"Present","operation":"Output","color":"Window@Show"}
      ]
    })json";
    const auto load = [](std::string_view name) -> std::optional<std::string> {
        if (name == "Window") return R"({"schemaVersion":1,"type":"RenderTexture","format":"target"})";
        if (name == "Data") return R"({"schemaVersion":1,"type":"GpuBuffer","elementCount":7,"stride":8})";
        if (name == "Seed") return R"({"schemaVersion":1,"shader":"Seed.metal"})";
        if (name == "Transform") return R"({"schemaVersion":1,"shader":"Transform.metal"})";
        if (name == "Show") return R"({"schemaVersion":1,"shader":"Show.metal"})";
        if (name == "Seed.metal") return R"msl(
            void tye_compute_graph(uint index, constant TyeFullscreenFrame& frame, float4 parameters,
                                   device uint* output) {
                output[index*2] = index + 9;
                output[index*2+1] = uint(frame.OutputSize.x);
            })msl";
        if (name == "Transform.metal") return R"msl(
            void tye_compute_graph(uint index, constant TyeFullscreenFrame& frame, float4 parameters,
                                   device const uint* input, device uint* output) {
                output[index*2] = 2*input[index*2];
                output[index*2+1] = input[index*2+1]+3;
            })msl";
        if (name == "Show.metal") return R"msl(
            float4 tye_fullscreen_graph(float2 uv, constant TyeFullscreenFrame& frame, float4 parameters,
                                        device const uint* input) {
                return float4(float(input[12])/255.0,float(input[13])/255.0,0,1);
            })msl";
        return std::nullopt;
    };
    const auto prepared = PreparedPipeline::Prepare(config,86,1,load);
    Check(bool(prepared), "resolve configured compute material and explicit GPU buffer versions");
    {
        auto shared=std::make_shared<metal::SharedDevice>();
        metal::Renderer a(shared),b(shared);
        auto publish=[&](metal::Renderer& target,std::string role,std::uint64_t revision) {
            bool write=role=="write";
            constexpr auto read=R"({
              "schemaVersion":1,"resources":{"Window":"Window","Final":"Shared"},
              "passes":[{"id":"Show","operation":"FullscreenGraph","color":"Window",
                         "buffers":["Final@published"],"materials":["Show"]},
                        {"id":"Present","operation":"Output","color":"Window@Show"}]})";
            std::string recipe(write?config:read);
            if (write) recipe.replace(recipe.find("\"Final\":\"Data\""),14,"\"Final\":\"Shared\"");
            auto plan=PreparedPipeline::Prepare(recipe,77,revision,[&](std::string_view key)->std::optional<std::string>{
                if (key!="Shared") return load(key);
                return R"({"schemaVersion":1,"type":"GpuBuffer","elementCount":7,"stride":8,
                    "sharing":{"key":"sample","scope":"shared","access":")"+role+R"(","pressure":"Wait"}})";
            });
            Check(bool(plan),"parse a shared buffer role");
            return plan.Value().WithGraph([&](const auto& graph){return target.PublishGpuGraph(graph,1);});
        };
        std::uint64_t frameVersion=0;
        auto pixel=[&](metal::Renderer& renderer) {
            Frame frame{};frame.Target.Identity=1;frame.Target.Version=++frameVersion;
            frame.Target.Width=frame.Target.Height=32;
            Ticket ticket{};
            std::array<std::uint8_t,32*32*4> bytes{};
            ImageReadback output{sizeof(ImageReadback),32,32,128,bytes.data(),bytes.size()};
            Check(renderer.Submit(frame,ticket,1)==Status::Ok && renderer.Wait(ticket)==Status::Ok &&
                renderer.ReadPixels(ticket,output)==Status::Ok && renderer.Release(ticket)==Status::Ok,
                "read a shared buffer through a real GPU frame");
            return bytes[0];
        };
        Check(publish(b,"read",1)==Status::Ok && pixel(b)==0,"defined initial shared data");
        Check(publish(a,"write",1)==Status::Ok && publish(b,"write",2)==Status::Busy,
            "second writer rejected without replacing reader");
        Check(pixel(a)==30 && pixel(b)==30,"reader sees published GPU bytes");
        ScopedGraphInfo info{};info.Graph.StructSize=sizeof(info);
        Check(b.ReadGpuGraph(info.Graph,1)==Status::Ok && info.Buffers[0].WriterActive &&
            info.Buffers[0].Version==1 && info.Buffers[0].SlotCount==2,"one publication after GPU completion");
        Check(a.RemoveViewGraph(1)==Status::Ok && pixel(b)==30 && b.ReadGpuGraph(info.Graph,1)==Status::Ok &&
            !info.Buffers[0].WriterActive,"reader retains last completed bytes after producer retirement");
        Check(publish(b,"clearOnExit",2)==Status::Ok && pixel(b)==0,"reader may clear after owner retires");
    }
    SceneRenderer renderer(Context());
    Check(renderer.Publish({}) == Status::Ok,"publish an empty scene for compute and fullscreen work");
    prepared.Value().WithGraph([&](const GpuGraphView& graph) {
        Check(renderer.PublishViewGpuGraph(1,graph) == Status::Ok,"publish GPU buffer graph");
        auto reordered = std::array{graph.Passes[1],graph.Passes[0],graph.Passes[2],graph.Passes[3]};
        auto candidate = graph;
        candidate.Version = 2;
        candidate.Passes = reordered.data();
        Check(renderer.PublishViewGpuGraph(1,candidate) == Status::Invalid,"reject reading a GPU buffer before its writer");
        std::swap(reordered[0],reordered[1]);
        reordered[0].WorkItems = 6;
        Check(renderer.PublishViewGpuGraph(1,candidate) == Status::Invalid,"require one work item per declared output element");
        GpuGraphInfo accepted{};
        Check(renderer.ReadViewGpuGraph(1,accepted) == Status::Ok && accepted.Version == 1 &&
              accepted.BufferCount == 2 && accepted.Buffers[0].ElementCount == 7,
              "rejected candidates preserve the accepted buffer plan");
    });
    std::array<std::uint8_t,32*32*4> pixels{};
    const ImageReadback output{sizeof(ImageReadback),32,32,128,pixels.data(),pixels.size()};
    Check(renderer.Capture(1,output) == Status::Ok &&
          std::abs(int(pixels[0])-30)<=1 && std::abs(int(pixels[1])-35)<=1,
          "two compute dispatches transmit real GPU buffer data to fragment pixels");
}

void PlanarReflectionTests() {
    Owner owner;
    SceneRenderer renderer(Context());
    Asset above, below;
    for (auto& vertex : above.Vertices) {
        vertex.PositionY = vertex.PositionY * 0.3f + 0.5f;
    }
    for (auto& vertex : below.Vertices) {
        vertex.PositionY = vertex.PositionY * 0.3f - 0.5f;
        vertex.Red = 0;
        vertex.Green = 1;
    }
    auto lowerSource = below.View();
    ++lowerSource.Identity;
    ++lowerSource.Mesh.Identity;
    SourceHandle upperHandle{}, lowerHandle{};
    Check(renderer.Register(above.View(),owner.Token,upperHandle) == Status::Ok &&
          renderer.Register(lowerSource,owner.Token,lowerHandle) == Status::Ok,
          "register meshes on both sides of the reflector");
    auto draws = Snapshot(upperHandle);
    auto lowerDraw = Snapshot(lowerHandle);
    draws.push_back(lowerDraw.front());
    auto distant = draws.front();
    distant.Instance.WorldFromLocal[12] = 500;
    draws.push_back(distant);
    View view{};
    view.Identity = 1;
    view.Pose.Eye = {0,2,2};
    Check(renderer.PublishView(view) == Status::Ok &&
          renderer.Publish(std::move(draws)) == Status::Ok,
          "publish the reflection test view and scene");

    const GpuResource resources[]{
        {1,GpuFormat::TargetColor}, {2,GpuFormat::Color8}, {3,GpuFormat::Depth32}
    };
    GpuPass passes[]{
        {.Id=1,.Operation=GpuOperation::PlanarReflection,.Color=2,.Depth=3,
         .ColorLoad=AttachmentLoad::Clear,.DepthLoad=AttachmentLoad::Clear,
         .ReflectionPlane={0,1,0,0}},
        {.Id=2,.Operation=GpuOperation::Copy,.Color=1,.Source=2},
        {.Id=3,.Operation=GpuOperation::Output,.Color=1}
    };
    GpuGraphView graph{};
    graph.Identity = 81;
    graph.Version = 1;
    graph.Resources = resources;
    graph.ResourceCount = std::size(resources);
    graph.Passes = passes;
    graph.PassCount = std::size(passes);
    Check(renderer.PublishViewGpuGraph(1,graph) == Status::Ok, "accept the planar reflection pass");
    ++graph.Version;
    passes[0].ReflectionPlane[1] = 2;
    GpuGraphInfo accepted{};
    Check(renderer.PublishViewGpuGraph(1,graph) == Status::Invalid &&
          renderer.ReadViewGpuGraph(1,accepted) == Status::Ok && accepted.Version == 1,
          "reject a malformed plane and preserve the accepted plan");
    Presentation submitted{};
    Check(renderer.Present(Target(), 1, submitted) == Status::Ok &&
          submitted.EncodedInstances == 1,
          "mirror excludes geometry behind its plane and outside its frustum");

    std::array<std::uint8_t,32*32*4> pixels{};
    ImageReadback output{sizeof(ImageReadback),32,32,128,pixels.data(),pixels.size()};
    Check(renderer.Capture(1,output) == Status::Ok, "capture the actual mirror attachment");
    unsigned reflectedRed = 0;
    unsigned originalRed = 0;
    unsigned reflectedGreen = 0;
    for (unsigned y = 0; y < 32; ++y) {
        for (unsigned x = 0; x < 32; ++x) {
            const auto offset = (y*32+x)*4;
            if (pixels[offset] >= 240 && pixels[offset+1] < 10) {
                if (y >= 16) ++reflectedRed;
                else ++originalRed;
            }
            if (pixels[offset+1] >= 240 && pixels[offset] < 10) ++reflectedGreen;
        }
    }
    Check(reflectedRed > 30 && originalRed == 0 && reflectedGreen == 0,
          "mirror projection flips visible pixels and clips the far side");

    auto persistent=std::to_array(resources);
    persistent[1].Storage=persistent[2].Storage=GpuStorage::Retained;
    graph.Resources=persistent.data();
    passes[0].ReflectionPlane[1]=1;
    passes[0].Trigger=GpuPassTrigger::OnChange;
    Check(renderer.PublishViewGpuGraph(1,graph)==Status::Ok,"publish retained mirror");
    ViewWithEffectTime timed{view,1.f};
    timed.Camera.StructSize=sizeof(timed);
    const auto expectMirror=[&](unsigned instances) {
        Presentation result{};
        Check(renderer.PublishView(timed.Camera)==Status::Ok &&
              renderer.Present(Target(),1,result)==Status::Ok &&
              result.EncodedInstances==instances,"mirror refresh follows camera and geometry, not clock");
        timed.Seconds+=1.f;
    };
    expectMirror(1);
    expectMirror(0);
    timed.Camera.Pose.Eye[0]=.1f;
    expectMirror(1);
    expectMirror(0);
    Check(renderer.Publish(Snapshot(upperHandle))==Status::Ok,"remove secondary geometry");
    expectMirror(1);

    // A single batch straddling the reflector must keep per-pixel clipping.
    Asset crossing;
    auto source=crossing.View();
    source.Identity+=2;
    source.Mesh.Identity+=2;
    SourceHandle crossingHandle{};
    Check(renderer.Register(source,owner.Token,crossingHandle)==Status::Ok &&
          renderer.Publish(Snapshot(crossingHandle))==Status::Ok &&
          renderer.Capture(1,output)==Status::Ok,"capture geometry crossing the reflection plane");
    unsigned kept=0;
    for (unsigned y=0;y<32;++y) for (unsigned x=0;x<32;++x) {
        if (pixels[(y*32+x)*4]<240) continue;
        Check(y>=16,"far side of crossing batch must be clipped");
        ++kept;
    }
    Check(kept>10,"visible side of crossing batch must survive");
}

void ShadowVisibilityCacheTests() {
    using tye::render_pipeline::PreparedPipeline;
    // Pass 33 is unconditional while pass 1 is cached. A truncated scheduler
    // mask would make the two interfere on the second frame.
    std::string config = R"json({
      "schemaVersion":1,
      "resources":{"Window":"Window","Depth":"Depth","ShadowMap":"ShadowMap"},
      "passes":[
        {"id":"Shadow","operation":"DirectionalShadow","parameters":[1],"trigger":"onChange","depth":"ShadowMap"},
        {"id":"Draw","operation":"Forward","color":"Window","depth":"Depth","shadow":"ShadowMap@Shadow"},)json";
    std::string previous="Draw";
    for(int i=0;i<30;++i) {
        const auto name="Layer"+std::to_string(i);
        config+=R"({"id":")"+name+R"(","operation":"Forward","color":"Window@)"+previous+
                R"(","depth":"Depth@)"+previous+R"(","shadow":"ShadowMap@Shadow"},)";
        previous=name;
    }
    config+=R"({"id":"Present","operation":"Output","color":"Window@Layer29"}]})";
    const auto resolve = [](std::string_view name) -> std::optional<std::string_view> {
        if (name == "Window") return R"({"schemaVersion":1,"type":"RenderTexture","format":"target"})";
        if (name == "Depth") return R"({"schemaVersion":1,"type":"RenderTexture","format":"depth32"})";
        if (name == "ShadowMap") return R"({"schemaVersion":1,"type":"RenderTexture","format":"depth32","width":32,"height":32,"retained":true})";
        return std::nullopt;
    };
    auto recipe = PreparedPipeline::Prepare(config, 96, 1, resolve);
    Check(bool(recipe), "prepare retained shadow graph");
    Owner owner;
    SceneRenderer renderer(Context());
    Asset asset;
    SourceHandle handle{};
    Check(renderer.Register(asset.View(), owner.Token, handle) == Status::Ok,
          "register shadow caster");
    auto draws = Snapshot(handle);
    draws.front().Target = {1, (11ull << 32) | 2};
    auto outsideLight = draws.front();
    outsideLight.Instance.WorldFromLocal[12] = 500;
    outsideLight.Target.Low = 2;
    draws.push_back(outsideLight);
    Check(renderer.Publish(std::move(draws)) == Status::Ok, "publish shadow casters");
    Light sun{};
    LightingView lighting{sizeof(LightingView), {}, &sun, 1};
    DirectionalShadow shadow{};
    Check(renderer.PublishLighting(lighting) == Status::Ok &&
          renderer.PublishShadow(1, shadow) == Status::Ok, "publish light and projection");
    recipe.Value().WithGraph([&](const GpuGraphView& graph) {
        Check(renderer.PublishViewGpuGraph(1, graph) == Status::Ok, "publish retained shadow graph");
    });
    auto verify = [&](bool refresh, std::uint32_t count) {
        Presentation presentation{};
        Completion completion{};
        Check(renderer.Present(Target(), 1, presentation) == Status::Ok &&
              renderer.ObserveCompletion(presentation.Accepted, completion) == Status::Ok &&
              (std::find(completion.EncodedPasses, completion.EncodedPasses + completion.EncodedPassCount,
                         1u) != completion.EncodedPasses + completion.EncodedPassCount) == refresh &&
              completion.EncodedPassCount==(refresh?33u:32u) &&
              completion.EncodedPasses[completion.EncodedPassCount-1]==33 &&
              completion.ShadowDrawCalls == count, "match actual shadow scheduling and caster count");
    };
    verify(true, 1);
    View moving{};
    moving.Identity = 1;
    moving.Pose.Eye = {0, 0, 3};
    Check(renderer.PublishView(moving) == Status::Ok, "move camera without moving the light");
    verify(false, 0);
    shadow.ClipFromWorld[12] = 0.1f;
    Check(renderer.PublishShadow(1, shadow) == Status::Ok, "change light projection");
    verify(true, 1);
    const InstanceRestriction hidden{{1, (11ull << 32) | 2}, true, false};
    const ViewRestrictions restrictions{sizeof(ViewRestrictions), &hidden, 1};
    Check(renderer.PublishViewRestrictions(1, restrictions) == Status::Ok,
          "change caster visibility");
    verify(true, 0);
}

void MeshMaterialRoutingTests() {
    using tye::render_pipeline::PreparedPipeline;
    constexpr std::string_view config = R"json({
      "schemaVersion":1,"resources":{"Window":"Window","Depth":"Depth"},
      "passes":[
        {"id":"Draw","operation":"MeshGraph","tag":"Main(3)","untagged":"skip","color":"Window","depth":"Depth",
         "materials":[{"modelMaterial":true},"Green","Blue"]},
        {"id":"Present","operation":"Output","color":"Window@Draw"}]})json";
    auto resolve = [](std::string_view file) -> std::optional<std::string> {
        if (file == "Window") return R"({"schemaVersion":1,"type":"RenderTexture","format":"target"})";
        if (file == "Depth") return R"({"schemaVersion":1,"type":"RenderTexture","format":"depth32"})";
        if (file == "Green") return R"({"schemaVersion":1,"shader":"Green.metal","useModelInputs":true})";
        if (file == "Blue") return R"({"schemaVersion":1,"shader":"Blue.metal","layout":[{"id":"blue","name":"Blue"}],"parameters":[0.8,0,0,0]})";
        if (file == "Green.metal") return R"msl(
            float4 tye_mesh_graph(TyeMeshSurface m,constant TyeFullscreenFrame& f,float4 p) {
                return float4(0,m.BaseColor.r,0,1);
            })msl";
        if (file == "Blue.metal") return R"msl(
            float4 tye_mesh_graph(TyeMeshSurface m,constant TyeFullscreenFrame& f,float4 p) {
                return float4(0,0,p.x,1);
            })msl";
        return std::nullopt;
    };
    auto recipe = PreparedPipeline::Prepare(config,95,1,resolve,{}, {11,22});
    Check(bool(recipe),"prepare per-model material routes");
    Owner owner;
    SceneRenderer renderer(Context());
    Asset asset;
    std::array<SourceHandle,4> sources{};
    std::vector<ExtractedDraw> draws;
    for (std::uint32_t i = 0; i < sources.size(); ++i) {
        auto source = asset.View(1,false);
        source.Identity += i;
        source.Mesh.DrawRanges = asset.Ranges.data();
        source.Mesh.DrawRangeCount = 1;
        source.Materials = &asset.Material;
        source.MaterialCount = 1;
        asset.Material.PassTags = {};
        if (i < 3) {
            asset.Material.PassTags.Count = 1;
            asset.Material.PassTags.Entries[0] = {tye::MakeTypeId("Main(3)"),i,0};
        }
        Check(renderer.Register(source,owner.Token,sources[i]) == Status::Ok,"register a model material slot");
        auto draw = Snapshot(sources[i]).front();
        draw.Instance.WorldFromLocal[0] = .29f;
        draw.Instance.WorldFromLocal[5] = .38f;
        draw.Instance.WorldFromLocal[12] = -.74f+.49f*float(i);
        draws.push_back(std::move(draw));
    }
    Check(renderer.Publish(draws) == Status::Ok,"publish mixed materials");
    recipe.Value().WithGraph([&](const auto& graph) {
        Check(renderer.PublishViewGpuGraph(1,graph)==Status::Ok,"adopt model material graph");
        std::array passes{graph.Passes[0],graph.Passes[1]};
        passes[0].MeshMaterialCount = 2;
        passes[0].MeshMaterials[2] = {};
        auto bad = graph;
        bad.Version = 2;
        bad.Passes = passes.data();
        Check(renderer.PublishViewGpuGraph(1,bad)==Status::Invalid,"reject unavailable model slot");
    });
    std::array<std::uint8_t,64*32*4> pixels{};
    const ImageReadback output{sizeof(ImageReadback),64,32,64*4,pixels.data(),pixels.size()};
    Check(renderer.Capture(1,output)==Status::Ok,"capture routed mesh pixels");
    const auto pixel = [&](unsigned x,unsigned c) { return pixels[(16*64+x)*4+c]; };
    Check(pixel(8,0)>240 && pixel(8,1)<8 && pixel(24,1)>240 && pixel(24,0)<8 &&
          std::abs(int(pixel(40,2))-204)<=1 && pixel(40,0)<8 &&
          pixel(55,0)<30 && pixel(55,1)<35,"built-in, inherited custom, independent custom and skipped model pixels");
    auto other=PreparedPipeline::Prepare(config,96,1,resolve,{}, {11,23});
    View second{};second.Identity=2;
    Check(other && renderer.PublishView(second)==Status::Ok,"prepare second camera");
    other.Value().WithGraph([&](const auto& graph){
        Check(renderer.PublishViewGpuGraph(2,graph)==Status::Ok,"publish second camera route");
    });
    auto source=asset.View();
    source.Identity+=100;
    source.Mesh.DrawRanges=asset.Ranges.data();source.Mesh.DrawRangeCount=1;
    source.Materials=&asset.Material;source.MaterialCount=1;
    auto& mat=asset.Material;
    const ShaderPassTag tag{tye::MakeTypeId("Main(3)"),2,0};
    mat.PassTags.Count=1;mat.PassTags.Entries[0]=tag;
    const auto blue=tye::MakeTypeId("float:blue");
    mat.PassValues.Count=2;
    mat.PassValues.Rows[0]={{11,22},tag,{blue},{.25f}};
    mat.PassValues.Rows[1]={{},tag,{blue},{.5f}};
    SourceHandle h{};
    Check(renderer.Register(source,owner.Token,h)==Status::Ok,"register shared default and pipeline override");
    std::vector<ExtractedDraw> group(1000,Snapshot(h).front());
    for(unsigned i=0;i<group.size();++i) {
        auto& draw=group[i];
        draw.Instance.WorldFromLocal[0]=.45f;
        draw.Instance.WorldFromLocal[12]=i==0?-.5f:.5f;
        if (!i)continue;
        auto& o=draw.Overrides.emplace_back();
        o.PassValues.Count=1;
        o.PassValues.Rows[0]={{},tag,{blue},{.9f-float(i)/2000.f}};
    }
    Check(renderer.Publish(std::move(group))==Status::Ok,"publish numeric overrides");
    for(unsigned view:{1u,2u,1u}) {
        Check(renderer.Capture(view,output)==Status::Ok,"capture independent pass values");
        Check(std::abs(int(pixel(16,2))-(view==1?64:128))<=1 &&
              std::abs(int(pixel(48,2))-229)<=1,"pipeline override, fallback and instance precedence");
    }
    Presentation submission{};
    Check(renderer.Present(Target(),1,submission)==Status::Ok && submission.EncodedDrawCalls==1 &&
          submission.EncodedInstances==1000,"different pass numbers must remain one instanced draw");

    // Force batch sorting to reverse the two instances. The right quad must
    // keep its own override while the left follows each pipeline's default.
    std::vector<ExtractedDraw> reversed(2,Snapshot(h).front());
    for (unsigned i=0;i<2;++i) {
        auto& draw=reversed[i];
        draw.InstanceGroup=1;
        draw.Instance.DrawLayers=i ? 1 : 3;
        draw.Instance.WorldFromLocal[0]=.45f;
        draw.Instance.WorldFromLocal[12]=i ? .5f : -.5f;
    }
    auto& values=reversed[1].Overrides.emplace_back().PassValues;
    values.Count=1;
    values.Rows[0]={{},tag,{blue},{.8f}};
    Check(renderer.Publish(std::move(reversed))==Status::Ok,"publish interleaved pass overrides");
    for (unsigned view:{1u,2u}) {
        Check(renderer.Capture(view,output)==Status::Ok,"capture reordered instance group");
        Check(std::abs(int(pixel(16,2))-(view==1?64:128))<=1 &&
              std::abs(int(pixel(48,2))-204)<=1,"preserve per-pass overrides after sorting");
    }
    std::vector<ExtractedDraw> split(2,Snapshot(h).front());
    for (unsigned i=0;i<2;++i) {
        auto& draw=split[i];
        draw.InstanceGroup=1;
        draw.Instance.WorldFromLocal[0]=.45f;
        draw.Instance.WorldFromLocal[12]=i?.5f:-.5f;
        auto& routes=draw.Overrides.emplace_back().PassValues;
        routes.Count=2;
        routes.Rows[0]={{11,22},{tag.Tag,i?2u:1u,1},{blue},{.8f}};
        routes.Rows[1]={i?PipelineId{11,23}:PipelineId{},{tag.Tag,2,2},{blue},{.4f}};
    }
    Check(renderer.Publish(std::move(split))==Status::Ok,"publish per-pipeline material slots");
    Check(renderer.Capture(1,output)==Status::Ok && pixel(16,1)>240 &&
          std::abs(int(pixel(48,2))-204)<=1,"distinct selected slots split a shared instance batch");
    Check(renderer.Capture(2,output)==Status::Ok && pixel(16,2)<35 && pixel(16,1)<35 &&
          std::abs(int(pixel(48,2))-102)<=1,"disabled row skips shader default without affecting second instance");
}

void MeshGraphBlendTests() {
    Owner owner;
    SceneRenderer renderer(Context());
    Asset near, far;
    for (auto& vertex : near.Vertices) vertex.PositionZ = 0.25f;
    for (auto& vertex : far.Vertices) {
        vertex.PositionZ = 0.75f;
        vertex.Red = 0;
        vertex.Green = 1;
    }
    auto farSource = far.View();
    ++farSource.Identity;
    ++farSource.Mesh.Identity;
    SourceHandle nearHandle{}, farHandle{};
    Check(renderer.Register(near.View(),owner.Token,nearHandle) == Status::Ok &&
          renderer.Register(farSource,owner.Token,farHandle) == Status::Ok,
          "register independent opaque-source meshes for blended draw passes");
    auto draws = Snapshot(nearHandle);
    draws.front().Instance.DrawLayers = 2;
    auto distant = Snapshot(farHandle);
    distant.front().Instance.DrawLayers = 4;
    draws.push_back(distant.front());
    Check(renderer.Publish(std::move(draws)) == Status::Ok, "publish mesh graph selection layers");

    const GpuResource resources[]{ {1,GpuFormat::TargetColor},{2,GpuFormat::Depth32} };
    const GpuPass passes[]{
        {.Id=1,.Operation=GpuOperation::Clear,.Color=1,.Depth=2,
         .ColorLoad=AttachmentLoad::Clear,.DepthLoad=AttachmentLoad::Clear},
        {.Id=2,.Operation=GpuOperation::MeshGraph,.Color=1,.Depth=2,.Shader=1,
         .DrawLayers=2,.MeshBlend=GpuMeshBlend::PremultipliedAlpha},
        {.Id=3,.Operation=GpuOperation::MeshGraph,.Color=1,.Depth=2,.Shader=1,
         .DrawLayers=4,.MeshBlend=GpuMeshBlend::PremultipliedAlpha},
        {.Id=4,.Operation=GpuOperation::Output,.Color=1},
    };
    static constexpr char program[] = R"metal(
float4 tye_mesh_graph(TyeMeshSurface surface, constant TyeFullscreenFrame& frame, float4 parameters) {
    return float4(surface.BaseColor.rgb * 0.5,0.5);
})metal";
    const FullscreenShader shader{1,sizeof(program)-1,program};
    GpuGraphView graph{};
    graph.Identity = 82;
    graph.Version = 1;
    graph.Resources = resources;
    graph.ResourceCount = std::size(resources);
    graph.Passes = passes;
    graph.PassCount = std::size(passes);
    graph.Shaders = &shader;
    graph.ShaderCount = 1;
    Check(renderer.PublishViewGpuGraph(1,graph) == Status::Ok, "prepare the mesh blend pipelines");
    std::array<std::uint8_t,32*32*4> pixels{};
    ImageReadback output{sizeof(ImageReadback),32,32,128,pixels.data(),pixels.size()};
    Check(renderer.Capture(1,output) == Status::Ok, "capture the programmable mesh colors");
    const auto center = (16*32+16)*4;
    // The farther green mesh is drawn second. Its visibility proves that
    // the first blended pass did not replace the depth for this pixel.
    Check(pixels[center] >= 66 && pixels[center] <= 69 &&
          pixels[center+1] >= 130 && pixels[center+1] <= 135 &&
          pixels[center+2] >= 4 && pixels[center+2] <= 8,
          "layer filtering preserves one draw per group and premultiplied blending uses read-only depth");

    auto discardsDepth = std::to_array(passes);
    discardsDepth[1].DepthStore = AttachmentStore::Discard;
    graph.Version = 2;
    graph.Passes = discardsDepth.data();
    GpuGraphInfo accepted{};
    Check(renderer.PublishViewGpuGraph(1,graph) != Status::Ok &&
          renderer.ReadViewGpuGraph(1,accepted) == Status::Ok && accepted.Version == 1,
          "a depth-read-only pass cannot discard the producer's depth");

    constexpr auto config = R"json({
        "schemaVersion": 1,
        "resources": {"Window": "Window", "Depth": "Depth"},
        "passes": [
            {"id":"Clear","operation":"Clear","color":"Window","depth":"Depth"},
            {"id":"Near","operation":"MeshGraph","color":"Window@Clear","depth":"Depth@Clear",
             "drawLayers":2,"blend":"premultipliedAlpha","materials":["Blend"]},
            {"id":"Far","operation":"MeshGraph","color":"Window@Near","depth":"Depth@Clear",
             "drawLayers":4,"blend":"premultipliedAlpha","materials":["Blend"]},
            {"id":"Present","operation":"Output","color":"Window@Far"}
        ]
    })json";
    const auto resolve = [&](std::string_view name) -> std::optional<std::string> {
        if (name == "Window") return R"({"schemaVersion":1,"type":"RenderTexture","format":"target"})";
        if (name == "Depth") return R"({"schemaVersion":1,"type":"RenderTexture","format":"depth32"})";
        if (name == "Blend") return R"({"schemaVersion":1,"shader":"Blend.metal"})";
        if (name == "Blend.metal") return program;
        return std::nullopt;
    };
    const auto prepared = tye::render_pipeline::PreparedPipeline::Prepare(config,82,2,resolve);
    Check(bool(prepared), "a subsequent blended pass can still reference the original depth producer");
    Check(prepared.Value().WithGraph([&](const auto& viewGraph) {
        return renderer.PublishViewGpuGraph(1,viewGraph);
    }) == Status::Ok, "adopt the graph using the original depth for both blended passes");
}

void MeshVertexDeformationTests() {
    using tye::render_pipeline::PreparedPipeline;
    constexpr std::string_view config = R"json({
      "schemaVersion":1,
      "resources":{"Window":"Window","Scene":"Scene","Depth":"Depth","Offset":"Scene","Data":"Data"},
      "passes":[
        {"id":"Texture","operation":"FullscreenGraph","color":"Offset","materials":["Texture"]},
        {"id":"Compute","operation":"Compute","workItems":1,"buffers":[{"write":"Data"}],"materials":["Compute"]},
        {"id":"Clear","operation":"Clear","color":"Scene","depth":"Depth"},
        {"id":"Mesh","operation":"MeshGraph","color":"Scene@Clear","depth":"Depth@Clear",
         "inputs":["Offset@Texture"],"buffers":["Data@Compute"],"drawLayers":2,"materials":["Mesh"]},
        {"id":"Resolve","operation":"FullscreenGraph","color":"Window",
         "inputs":["Scene@Mesh","Depth@Mesh"],"materials":["Resolve"]},
        {"id":"Output","operation":"Output","color":"Window@Resolve"}
      ]
    })json";
    const auto load = [](std::string_view name) -> std::optional<std::string> {
        if (name == "Window") return R"({"schemaVersion":1,"type":"RenderTexture","format":"target"})";
        if (name == "Scene") return R"({"schemaVersion":1,"type":"RenderTexture","format":"rgba16float"})";
        if (name == "Depth") return R"({"schemaVersion":1,"type":"RenderTexture","format":"depth32"})";
        if (name == "Data") return R"({"schemaVersion":1,"type":"GpuBuffer","elementCount":1,"stride":4})";
        if (name == "Texture") return R"({"schemaVersion":1,"shader":"Texture.metal"})";
        if (name == "Compute") return R"({"schemaVersion":1,"shader":"Compute.metal"})";
        if (name == "Mesh") return R"({"schemaVersion":1,"shader":"Mesh.deform.metal","parameters":[0.25,0,0,0]})";
        if (name == "Resolve") return R"({"schemaVersion":1,"shader":"Resolve.metal"})";
        if (name == "Texture.metal") return R"msl(
            float4 tye_fullscreen_graph(float2 uv, constant TyeFullscreenFrame& frame, float4 parameters) {
                return float4(.5,0,0,1);
            })msl";
        if (name == "Compute.metal") return R"msl(
            void tye_compute_graph(uint index, constant TyeFullscreenFrame& frame, float4 parameters,
                                   device uint* output) { output[index] = 1; })msl";
        if (name == "Mesh.deform.metal") return R"msl(
            void tye_mesh_deform(thread TyeMeshVertex& point, constant TyeFullscreenFrame& frame,
                float4 parameters, texture2d<float> offset, device const uint* data) {
                point.World.x -= offset.read(uint2(0)).r*4.0 + float(data[0]);
                point.World.z -= parameters.x;
                point.Normal = float3(0,1,0);
            }
            float4 tye_mesh_graph(TyeMeshSurface surface, constant TyeFullscreenFrame& frame,
                float4 parameters, texture2d<float> offset, device const uint* data) {
                return float4(surface.Normal.y,float(data[0]),0,1);
            })msl";
        if (name == "Resolve.metal") return R"msl(
            float4 tye_fullscreen_graph(float2 uv, constant TyeFullscreenFrame& frame, float4 parameters,
                texture2d<float> scene, depth2d<float> depth) {
                constexpr sampler nearest(coord::normalized,filter::nearest);
                return float4(scene.sample(nearest,uv).rg,1.0-depth.sample(nearest,uv),1);
            })msl";
        return std::nullopt;
    };
    auto prepared = PreparedPipeline::Prepare(config,96,1,load);
    Check(bool(prepared),"prepare an explicit vertex deformation program");
    Owner owner;
    SceneRenderer renderer(Context());
    Asset asset;
    SourceHandle handle{};
    Check(renderer.Register(asset.View(),owner.Token,handle)==Status::Ok,"register the undisplaced mesh");
    auto draws = Snapshot(handle);
    draws.front().Instance.DrawLayers = 2;
    draws.front().Instance.WorldFromLocal[12] = 3;
    Check(renderer.Publish(std::move(draws))==Status::Ok,"publish a mesh outside its original view bounds");
    prepared.Value().WithGraph([&](const GpuGraphView& graph) {
        Check(renderer.PublishViewGpuGraph(1,graph)==Status::Ok,"compile the vertex and fragment stages");
        std::vector<FullscreenShader> broken(graph.Shaders,graph.Shaders+graph.ShaderCount);
        const auto shader = std::find_if(broken.begin(),broken.end(),[](const auto& program) {
            return program.Format == GpuProgramFormat::MetalMeshDeformationV1;
        });
        Check(shader!=broken.end(),"the asset selects the vertex-stage shader contract");
        constexpr std::string_view noVertex = R"msl(
            float4 tye_mesh_graph(TyeMeshSurface surface, constant TyeFullscreenFrame& frame,
                float4 parameters, texture2d<float> offset, device const uint* data) { return float4(0); }
        )msl";
        shader->Source = noVertex.data();
        shader->SourceBytes = static_cast<std::uint32_t>(noVertex.size());
        auto candidate = graph;
        candidate.Shaders = broken.data();
        candidate.Version = 2;
        GpuGraphInfo info{};
        Check(renderer.PublishViewGpuGraph(1,candidate)==Status::Invalid &&
              renderer.ReadViewGpuGraph(1,info)==Status::Ok && info.Version==1,
              "missing vertex entry rejects the candidate and preserves the accepted graph");
    });
    std::array<std::uint8_t,32*32*4> pixels{};
    const ImageReadback image{sizeof(ImageReadback),32,32,128,pixels.data(),pixels.size()};
    const auto center = (16*32+16)*4;
    Check(renderer.Capture(1,image)==Status::Ok && pixels[center]==255 && pixels[center+1]==255 &&
          std::abs(int(pixels[center+2])-191)<=1 && pixels[2]==0,
          "vertex texture and buffer inputs bring the mesh into view and write its displaced depth");
}

void CoastPostTests() {
    using tye::render_pipeline::PreparedPipeline;
    const auto load = [](std::string_view name) -> std::optional<std::string> {
        std::ifstream input(std::filesystem::path(TYE_RENDER_PIPELINE_FIXTURES) / name);
        if (!input) return std::nullopt;
        return std::string(std::istreambuf_iterator<char>(input), {});
    };
    const auto config = load("Coast.pipeline.json");
    Check(config.has_value(), "read coast pipeline config");
    const auto pipeline = PreparedPipeline::Prepare(*config, 90, 1, load);
    Check(bool(pipeline), "prepare the coast configuration and fullscreen materials");

    Owner owner;
    SceneRenderer renderer(Context());
    const auto published = pipeline.Value().WithGraph([&](const auto& graph) {
        return renderer.PublishViewGpuGraph(1,graph);
    });
    Check(published == Status::Ok, "compile coast GPU programs and adopt ordered view graph");
    View view{};
    view.Identity = 1;
    view.Projection = ViewProjection::Camera;
    view.Pose.Eye = {0.f, 4.4f, 11.f};
    view.Pose.Forward = {0.065f, -0.04f, -1.f};
    Check(renderer.PublishView(view) == Status::Ok, "publish the coast camera");

    std::vector<Vertex> vertices;
    std::vector<std::uint32_t> indices;
    std::vector<DrawRange> ranges;
    const auto box = [&](std::array<float,3> center, std::array<float,3> size,
                         std::array<float,3> color, std::uint32_t material = 0) {
        constexpr std::array corners{
            std::array{-1,-1,-1},std::array{1,-1,-1},std::array{1,1,-1},std::array{-1,1,-1},
            std::array{-1,-1,1},std::array{1,-1,1},std::array{1,1,1},std::array{-1,1,1}};
        constexpr std::array faces{
            std::array{0,3,2,1},std::array{4,5,6,7},std::array{0,4,7,3},
            std::array{1,2,6,5},std::array{0,1,5,4},std::array{3,7,6,2}};
        constexpr std::array normals{
            std::array{0,0,-1},std::array{0,0,1},std::array{-1,0,0},
            std::array{1,0,0},std::array{0,-1,0},std::array{0,1,0}};
        const auto start = static_cast<std::uint32_t>(indices.size());
        for (std::size_t face = 0; face < faces.size(); ++face) {
            const auto first = static_cast<std::uint32_t>(vertices.size());
            for (const auto index : faces[face]) {
                const auto& p = corners[index];
                const auto& n = normals[face];
                vertices.push_back({
                    .PositionX=center[0]+p[0]*size[0]*0.5f,
                    .PositionY=center[1]+p[1]*size[1]*0.5f,
                    .PositionZ=center[2]+p[2]*size[2]*0.5f,
                    .Red=color[0],.Green=color[1],.Blue=color[2],
                    .NormalX=float(n[0]),.NormalY=float(n[1]),.NormalZ=float(n[2])});
            }
            indices.insert(indices.end(),{first,first+1,first+2,first,first+2,first+3});
        }
        ranges.push_back({start,36,material});
    };
    box({0,-0.72f,-83},{340,0.15f,180},{0.17f,0.29f,0.34f});
    std::vector<Vertex> waterVertices;
    std::vector<std::uint32_t> waterIndices;
    waterVertices.swap(vertices);
    waterIndices.swap(indices);
    ranges.clear();
    box({0,0,-5},{11,1,34},{0.39f,0.40f,0.39f});
    for (int row = 0; row < 5; ++row) {
        const float z = -2.f - row*6.f;
        box({-5.25f,1.f,z},{0.12f,1.3f,0.14f},{0.44f,0.31f,0.23f});
        box({5.25f,1.f,z},{0.12f,1.3f,0.14f},{0.44f,0.31f,0.23f});
    }
    box({-5.25f,1.6f,-13},{0.14f,0.12f,26},{0.4f,0.34f,0.27f});
    box({5.25f,1.6f,-13},{0.14f,0.12f,26},{0.4f,0.34f,0.27f});
    box({-5,2.5f,-20},{5,5,8},{0.25f,0.36f,0.36f});
    box({-5,5.2f,-20},{5.4f,0.45f,8.4f},{0.32f,0.30f,0.28f});
    box({-5,7.6f,-21},{0.45f,4.5f,0.45f},{0.28f,0.37f,0.39f});
    box({8,1.25f,-13},{3.2f,2.5f,5.4f},{0.48f,0.25f,0.16f});
    box({8,3.75f,-13},{3.2f,2.5f,5.4f},{0.20f,0.38f,0.39f});
    for (int tower = 0; tower < 3; ++tower) {
        const float x = -16.f + 13.f*tower;
        const float z = -39.f - 12.f*tower;
        box({x,6,z},{0.8f,12,0.8f},{0.24f,0.31f,0.30f});
        box({x+4,12,z},{9,0.45f,0.55f},{0.38f,0.30f,0.22f});
        box({x+7,9.8f,z},{0.08f,4.2f,0.08f},{0.28f,0.27f,0.25f});
        box({x+7,7.55f,z},{0.45f,0.21f,0.5f},{1,0.8f,0.35f},1);
    }
    box({-2.9f,3.1f,-15.97f},{1,0.22f,0.045f},{1,0.77f,0.3f},1);
    box({4.6f,1.2f,-11},{0.68f,0.23f,0.13f},{1,0.7f,0.26f},1);
    std::array<MaterialBinding,2> materials{};
    materials[0].Shader = BuiltinShader::StandardPbr;
    materials[1].Parameters.EmissiveFactor[0] = 5.f;
    materials[1].Parameters.EmissiveFactor[1] = 1.8f;
    materials[1].Parameters.EmissiveFactor[2] = 0.38f;
    SourceView harbor{};
    harbor.Identity = 615; harbor.Version = 1; harbor.ResourceNamespace = 93;
    harbor.Mesh.Identity = 311; harbor.Mesh.Version = 1;
    harbor.Mesh.Vertices = vertices.data();
    harbor.Mesh.VertexCount = static_cast<std::uint32_t>(vertices.size());
    harbor.Mesh.Indices = indices.data();
    harbor.Mesh.IndexCount = static_cast<std::uint32_t>(indices.size());
    harbor.Mesh.DrawRanges = ranges.data();
    harbor.Mesh.DrawRangeCount = static_cast<std::uint32_t>(ranges.size());
    harbor.Materials = materials.data();
    harbor.MaterialCount = materials.size();
    SourceView water{};
    water.Identity = 616; water.Version = 1; water.ResourceNamespace = 93;
    water.Mesh.Identity = 312; water.Mesh.Version = 1;
    water.Mesh.Vertices = waterVertices.data();
    water.Mesh.VertexCount = static_cast<std::uint32_t>(waterVertices.size());
    water.Mesh.Indices = waterIndices.data();
    water.Mesh.IndexCount = static_cast<std::uint32_t>(waterIndices.size());
    Light sun{};
    sun.Color[0] = 1; sun.Color[1] = .76f; sun.Color[2] = .45f;
    sun.Direction[0] = -.54f; sun.Direction[1] = -.106f; sun.Direction[2] = 1.0f;
    sun.Intensity = 2.1f;
    LightingView lighting{};
    lighting.Lights = &sun; lighting.Count = 1;
    lighting.Sky.SkyEnabled = 1;
    const float top[3]{0.24f,0.38f,0.49f}, horizon[3]{0.55f,0.50f,0.44f};
    std::copy_n(top,3,lighting.Sky.SkyTop);
    std::copy_n(horizon,3,lighting.Sky.SkyHorizon);
    lighting.Sky.AmbientIntensity = 0.8f;
    DirectionalShadow shadow{};
    Check(BuildDirectionalShadow(sun,0,{0,0,-20},55,shadow),
          "prepare the light-space projection for geometry and fog");
    SourceHandle source{}, waterHandle{};
    Check(renderer.PublishLighting(lighting) == Status::Ok &&
          renderer.PublishShadow(1,shadow) == Status::Ok &&
          renderer.Register(harbor,owner.Token,source) == Status::Ok &&
          renderer.Register(water,owner.Token,waterHandle) == Status::Ok, "publish coast geometry and lights");
    auto draws = Snapshot(source);
    auto waterDraw = Snapshot(waterHandle);
    waterDraw.front().Instance.DrawLayers = 2;
    draws.push_back(std::move(waterDraw.front()));
    Check(renderer.Publish(std::move(draws)) == Status::Ok, "route the water mesh to its draw pass");
    Presentation first{}, second{};
    Completion advanced{};
    Check(renderer.Present(Target(),1,first) == Status::Ok &&
          renderer.Present(Target(),1,second) == Status::Ok &&
          renderer.ObserveCompletion(second.Accepted,advanced) == Status::Ok &&
          advanced.State == CompletionState::Complete &&
          advanced.GraphIdentity == 90 && advanced.EncodedPassCount == 16,
          "temporal pipeline advances on an unchanged world and camera");
    const char* exportPath = std::getenv("TYE_TEST_COAST_PREVIEW");
    const std::uint32_t width = exportPath ? 960 : 321;
    const std::uint32_t height = exportPath ? 540 : 181;
    std::vector<std::uint8_t> pixels(width * height * 4);
    ImageReadback output{sizeof(ImageReadback),width,height,width*4,pixels.data(),pixels.size()};
    Check(renderer.Capture(1,output) == Status::Ok, "capture coast post-processing pixels");
    const auto sky = (width / 8 + width * (height / 8)) * 4;
    const auto pavement = (width / 2 + width * (height * 7 / 8)) * 4;
    Check(pixels[sky+2] > pixels[sky] && pixels[sky] > 5 &&
          pixels[pavement] > 5 && std::abs(int(pixels[sky]) - int(pixels[pavement])) > 12,
          "coast scene has distinct coast geometry and colored atmosphere");
    if (exportPath) {
        std::ofstream image(exportPath,std::ios::binary);
        image << "P6\n" << width << " " << height << "\n255\n";
        for (std::size_t i = 0; i < pixels.size(); i += 4) {
            image.write(reinterpret_cast<const char*>(pixels.data() + i),3);
        }
        Check(bool(image), "write the requested coast preview");
    }
}

void SourceAndRollbackTests() {
    Owner owner;
    SceneRenderer renderer(Context());
    Asset asset;
    auto view = asset.View();
    SourceHandle handle{};
    Check(renderer.Register(view, owner.Token, handle) == Status::Ok && handle.Value,
          "vertex-color source without materials registers");
    SourceHandle repeated{};
    Check(renderer.Register(view, owner.Token, repeated) == Status::Ok &&
          repeated.Value == handle.Value && owner.References() == 2,
          "identical source registration is idempotent and has one owner pin");
    auto malformedHeader = view;
    malformedHeader.Mesh.StructSize = 0;
    Check(renderer.Register(malformedHeader, owner.Token, repeated) == Status::Invalid &&
          !repeated.Value,
          "cache hit does not bypass source mesh header validation");
    Check(renderer.Publish(Snapshot(handle)) == Status::Ok, "publish original snapshot");

    auto rejected = asset.View(2, true);
    asset.Indices[0] = static_cast<std::uint32_t>(asset.Vertices.size());
    SourceHandle none{.Value = 999};
    Check(renderer.Register(rejected, owner.Token, none) == Status::Invalid && !none.Value &&
          owner.References() == 2,
          "mesh failure after image preparation returns ownership without publication");
    asset.Indices[0] = 0;
    Presentation output{};
    Check(renderer.Present(Target(), DefaultViewIdentity, output) == Status::Ok && output.Snapshot == 1 &&
          output.EncodedDrawCalls == 1 && output.EncodedInstances == 1,
          "failed source replacement leaves old snapshot renderable");
    Check(renderer.Drain() == Status::Ok, "drain original snapshot");

    auto replacement = asset.View(2, true);
    SourceHandle next{};
    Check(renderer.Register(replacement, owner.Token, next) == Status::Ok &&
          next.Value != handle.Value,
          "same image revision succeeds after failed transaction cleanup");
    Check(renderer.Publish(Snapshot(handle)) == Status::NotFound,
          "superseded source handle cannot enter a new snapshot");
    Check(renderer.Publish(Snapshot(next)) == Status::Ok, "publish replacement snapshot");
    auto invalidSnapshot = Snapshot(next);
    invalidSnapshot[0].Instance.WorldFromLocal[0] = __builtin_nanf("");
    Check(renderer.Publish(std::move(invalidSnapshot)) == Status::Invalid,
          "invalid extraction does not publish a partial snapshot");
    Check(renderer.Present(Target(), DefaultViewIdentity, output) == Status::Ok && output.Snapshot == 2 &&
          output.EncodedDrawCalls == 1 && output.EncodedInstances == 1,
          "failed extraction preserves complete replacement snapshot");

    auto malformed = asset.View(3, true);
    asset.Material.Parameters.BaseColorFactor[0] = 2;
    Check(renderer.Register(malformed, owner.Token, none) == Status::Invalid && !none.Value,
          "out-of-range material rejects at registration");
    asset.Material.Parameters.BaseColorFactor[0] = 1;
    asset.Ranges[0].MaterialIndex = 1;
    Check(renderer.Register(malformed, owner.Token, none) == Status::Invalid && !none.Value,
          "material index mismatch rejects at registration");
    asset.Ranges[0].MaterialIndex = 0;
    Check(renderer.Drain() == Status::Ok && owner.References() == 2,
          "superseded source owner pin is released");
}

void RevisionAndAutomaticRetirementTests() {
    Owner owner;
    SceneRenderer renderer(Context());
    Asset asset;
    SourceHandle previous{};
    std::uint64_t previousTicket = 0;
    for (std::uint64_t revision = 1; revision <= MaxResidentMeshes + 32; ++revision) {
        SourceHandle current{};
        Check(renderer.Register(asset.View(revision), owner.Token, current) == Status::Ok,
              "live owner revision replacement stays within resident capacity");
        if (previous.Value)
            Check(renderer.Publish(Snapshot(previous)) == Status::NotFound,
                  "previous revision rejects fresh publication");
        Check(renderer.Publish(Snapshot(current)) == Status::Ok,
              "current revision snapshot publication");
        Presentation output{};
        Check(renderer.Present(Target(), DefaultViewIdentity, output) == Status::Ok &&
              output.Accepted.Sequence > previousTicket &&
              output.Snapshot == revision && output.InFlight > 0 && output.InFlight <= 2 &&
              output.EncodedDrawCalls == 1 && output.EncodedInstances == 1,
              "automatic reap admits more than two frames with bounded in-flight state");
        Check(owner.References() == 2,
              "replaced CPU snapshots do not retain historical owner pins");
        previous = current;
        previousTicket = output.Accepted.Sequence;
    }
    Check(renderer.Drain() == Status::Ok, "drain all automatically managed frames");
    Presentation duplicate{};
    Check(renderer.Present(Target(), DefaultViewIdentity, duplicate) == Status::NotFound &&
          !duplicate.Accepted.Sequence,
          "drained latest snapshot is not presented twice");
    owner.Retire();
    Check(renderer.Publish(Snapshot(previous)) == Status::NotFound,
          "retired source owner cannot publish a new snapshot");
    Check(renderer.Publish({}) == Status::Ok && owner.References() == 1,
          "empty replacement snapshot releases retired source ownership");
    SourceHandle rejected{};
    Check(renderer.Register(asset.View(400), owner.Token, rejected) == Status::Invalid &&
          !rejected.Value, "retired source owner cannot register new content");
}

void FullSourceCapacityTests() {
    Owner owner;
    SceneRenderer renderer(Context());
    Asset asset;
    std::vector<ExtractedDraw> draws;
    draws.reserve(MaxResidentMeshes);
    SourceHandle first{};
    for (std::uint32_t i = 0; i < MaxResidentMeshes; ++i) {
        auto view = asset.View();
        view.Identity = 1000 + i;
        SourceHandle handle{};
        Check(renderer.Register(view, owner.Token, handle) == Status::Ok && handle.Value,
              "fill source capacity with distinct identities and shared immutable geometry");
        if (!i) first = handle;
        auto draw = Snapshot(handle).front();
        draw.Instance.Order = i;
        draws.push_back(std::move(draw));
    }
    Check(owner.References() == std::uint64_t{MaxResidentMeshes} + 1 &&
          renderer.Publish(std::move(draws)) == Status::Ok,
          "full source set owns exactly one token reference per source");
    auto replacement = asset.View(2);
    replacement.Identity = 1000;
    SourceHandle rejected{.Value = 999};
    Check(renderer.Register(replacement, owner.Token, rejected) == Status::Busy &&
          !rejected.Value && owner.References() == std::uint64_t{MaxResidentMeshes} + 1,
          "full-capacity replacement rejects without extra ownership or supersession");
    Presentation output{};
    Check(renderer.Present(Target(), DefaultViewIdentity, output) == Status::Ok && output.Snapshot == 1 &&
          output.EncodedDrawCalls == 1 && output.EncodedInstances == MaxResidentMeshes,
          "capacity rejection preserves the complete original snapshot");
    Check(renderer.Publish(Snapshot(first)) == Status::Ok &&
          renderer.Present(Target(), DefaultViewIdentity, output) == Status::Ok && output.Snapshot == 2 &&
          output.EncodedDrawCalls == 1 && output.EncodedInstances == 1,
          "rejected replacement leaves original source handle valid for fresh extraction");
    Check(renderer.Drain() == Status::Ok, "full-capacity snapshot frames retire normally");
    owner.Retire();
    Check(renderer.Publish({}) == Status::Ok && owner.References() == 1,
          "full source set releases all owner references after retirement");
}

void ScopeAndQuiesceTests() {
    Owner owner;
    SceneRenderer renderer(Context());
    Asset asset;
    SourceHandle handle{};
    Check(renderer.Register(asset.View(), owner.Token, handle) == Status::Ok &&
          renderer.Publish(Snapshot(handle)) == Status::Ok,
          "scope and quiesce initial snapshot");
    auto differentWorld = handle;
    ++differentWorld.WorldGeneration;
    Check(renderer.Publish(Snapshot(differentWorld)) == Status::Invalid,
          "new World generation cannot reuse old source handle");
    auto differentCode = handle;
    ++differentCode.CodeGeneration;
    Check(renderer.Publish(Snapshot(differentCode)) == Status::Invalid,
          "new Render code generation cannot reuse old source handle");
    auto differentOwner = handle;
    ++differentOwner.ModuleGeneration;
    Check(renderer.Publish(Snapshot(differentOwner)) == Status::Invalid,
          "new module generation cannot reuse old source handle");
    const tye::abi::QuiesceTransactionHandle transaction{1, 1};
    const tye::abi::QuiesceTransactionHandle other{2, 1};
    Check(renderer.PrepareQuiesce(transaction) && renderer.PrepareQuiesce(transaction) &&
          !renderer.PrepareQuiesce(other), "prepared quiesce has one exclusive identity");
    SourceHandle rejected{};
    Presentation output{};
    Check(renderer.Register(asset.View(2), owner.Token, rejected) == Status::Busy &&
          renderer.Publish(Snapshot(handle)) == Status::Busy &&
          renderer.Present(Target(), DefaultViewIdentity, output) == Status::Busy,
          "prepared quiesce gates mutation and presentation");
    Check(!renderer.AbortQuiesce(other) && renderer.AbortQuiesce(transaction),
          "only matching transaction can restore admission");
    Check(renderer.Present(Target(), DefaultViewIdentity, output) == Status::Ok && output.Snapshot == 1 &&
          output.EncodedDrawCalls == 1,
          "abort preserves original prepared snapshot");
    Check(renderer.Drain() == Status::Ok && renderer.PrepareQuiesce(other) &&
          renderer.CommitQuiesce(other), "completed frames permit quiesce commit");
}

void PreparedSourceAuthorTests(){
    Owner owner;SceneRenderer renderer(Context());Asset asset;
    for(auto& vertex:asset.Vertices)vertex.Red=vertex.Green=vertex.Blue=1;
    asset.Material.Parameters.BaseColorFactor[0]=1;asset.Material.Parameters.BaseColorFactor[1]=asset.Material.Parameters.BaseColorFactor[2]=0;
    SourceHandle original{};Check(renderer.Register(asset.View(1,true),owner.Token,original)==Status::Ok && renderer.Publish(Snapshot(original))==Status::Ok,"author source initial snapshot");
    std::array<std::uint8_t,32*32*4> pixels{};ImageReadback image{sizeof(image),32,32,128,pixels.data(),pixels.size()};constexpr auto center=(16*32+16)*4;
    Check(renderer.Capture(1,image)==Status::Ok && pixels[center]>250 && pixels[center+2]<3,"author source original pixels");
    const tye::abi::QuiesceTransactionHandle gate{501,1},wrongGate{502,1};
    SceneRenderer::SourceCandidateToken candidate{999,original};const auto unchanged=candidate;
    Check(renderer.PrepareSource(asset.View(2,true),owner.Token,gate,candidate)==Status::Busy && candidate==unchanged,"source candidate admitted without the original author gate");
    Check(renderer.PrepareQuiesce(gate),"open original source author gate");
    auto invalid=asset.View(2,true);invalid.Mesh.IndexCount=2;
    Check(renderer.PrepareSource(invalid,owner.Token,gate,candidate)==Status::Invalid && candidate==unchanged && owner.References()==2,"invalid author source changed output or retained candidate ownership");
    asset.Material.Parameters.BaseColorFactor[0]=0;asset.Material.Parameters.BaseColorFactor[2]=1;
    Check(renderer.PrepareSource(asset.View(2,true),owner.Token,wrongGate,candidate)==Status::Busy && candidate==unchanged,"another gate prepared native source content");
    Check(renderer.PrepareSource(asset.View(2,true),owner.Token,gate,candidate)==Status::Ok && candidate.Value && candidate.Source!=original && renderer.SourceReady(candidate) &&
        renderer.SnapshotVersion()==1 && owner.References()==3,"author source preparation published early or lost exact owner identity");
    const auto cancelled=candidate;auto foreign=candidate;++foreign.Source.WorldGeneration;
    Check(!renderer.SourceReady(foreign) && !renderer.AbortSource(foreign) && !renderer.FinishSource(candidate),"foreign source candidate or premature finish was accepted");
    Check(renderer.AbortSource(candidate) && !renderer.SourceReady(candidate) && !renderer.AbortSource(candidate) && renderer.AbortQuiesce(gate) && owner.References()==2,
        "source abort lost its original release responsibility or accepted an expired candidate");
    Check(renderer.Publish(Snapshot(original))==Status::Ok && renderer.Capture(1,image)==Status::Ok && pixels[center]>250 && pixels[center+2]<3,"source abort changed the accepted snapshot or pixels");
    Check(renderer.PrepareQuiesce(gate) && renderer.PrepareSource(asset.View(2,true),owner.Token,gate,candidate)==Status::Ok && candidate!=cancelled &&
        !renderer.AdoptSource(cancelled),"source preparation reused a cancelled identity or adopted its stale token");
    auto duplicate=unchanged;
    Check(renderer.PrepareSource(asset.View(3,true),owner.Token,gate,duplicate)==Status::Busy && duplicate==unchanged,"parallel versions claimed the same source family");
    Check(renderer.SourceReady(candidate) && renderer.AdoptSource(candidate) && renderer.AdoptSource(candidate) && !renderer.AbortSource(candidate) &&
        !renderer.CommitQuiesce(gate),"source adoption failed, rolled back, or dropped an uncompleted author responsibility");
    Check(renderer.FinishSource(candidate) && !renderer.FinishSource(candidate) && renderer.AbortQuiesce(gate) &&
        renderer.Capture(1,image)==Status::Ok && pixels[center]>250,"source publication rewrote an already accepted immutable snapshot");
    Check(renderer.Publish(Snapshot(candidate.Source))==Status::Ok && renderer.Capture(1,image)==Status::Ok && pixels[center]<3 && pixels[center+2]>250 &&
        renderer.Publish(Snapshot(original))==Status::NotFound,"adopted source did not supply new pixels or supersede only its old source family");
    Check(renderer.PrepareQuiesce(wrongGate),"open bounded author source batch gate");
    std::array<SceneRenderer::SourceCandidateToken,32> pending{};
    for(std::size_t i=0;i<pending.size();++i){auto view=asset.View(4,true);view.Identity=1000+i;
        Check(renderer.PrepareSource(view,owner.Token,wrongGate,pending[i])==Status::Ok && renderer.SourceReady(pending[i]),"prepare bounded source batch");}
    auto excess=unchanged;auto extraView=asset.View(4,true);extraView.Identity=2000;
    Check(renderer.PrepareSource(extraView,owner.Token,wrongGate,excess)==Status::Busy && excess==unchanged,"source author batch exceeded its original fixed capacity or changed rejected output");
    Check(renderer.AbortQuiesce(wrongGate) && !renderer.SourceReady(pending[0]) && !renderer.AdoptSource(pending[31]) &&
        renderer.Publish(Snapshot(candidate.Source))==Status::Ok && renderer.Capture(1,image)==Status::Ok && pixels[center+2]>250,
        "gate abort left private source candidates live or changed unrelated accepted content");
    Check(owner.References()==2,"abandoned source batch kept original project owner references");
    owner.Retire();Check(renderer.Publish({})==Status::Ok && renderer.Drain()==Status::Ok && owner.References()==1,"author sources did not retire through original source/GPU owners");
    ResourceStats retired{};Check(renderer.ReadResourceStats(retired)==Status::Ok && retired.ResidentMeshes==0 && retired.ResidentImages==0,"prepared/adopted source retirement left physical GPU resources resident");
}

void SharedCacheReferenceTests() {
    Owner owner;
    SceneRenderer renderer(Context());
    Asset asset;
    auto firstView = asset.View(1, true);
    SourceHandle first{};
    Check(renderer.Register(firstView, owner.Token, first) == Status::Ok,
          "first shared-cache source registers");
    auto secondView = firstView;
    secondView.Identity = 51;
    SourceHandle second{};
    Check(renderer.Register(secondView, owner.Token, second) == Status::Ok &&
          second.Value != first.Value, "distinct source shares immutable mesh and image");
    auto draws = Snapshot(first);
    draws.push_back(Snapshot(second).front());
    draws.back().Instance.Order = 1;
    Check(renderer.Publish(std::move(draws)) == Status::Ok,
          "publish both shared-cache sources");
    Presentation output{};
    Check(renderer.Present(Target(), DefaultViewIdentity, output) == Status::Ok &&
          output.EncodedDrawCalls == 1 && output.EncodedInstances == 2,
          "shared cached geometry remains eligible for GPU instancing");
    SourceHandle replacement{};
    Check(renderer.Register(asset.View(2, true), owner.Token, replacement) == Status::Ok,
          "replace first source while second still owns original cache entries");
    Check(renderer.Publish(Snapshot(second)) == Status::Ok &&
          renderer.Present(Target(), DefaultViewIdentity, output) == Status::Ok &&
          output.EncodedDrawCalls == 1 && output.EncodedInstances == 1,
          "retiring one source preserves another source's shared image and mesh");
    Check(renderer.Drain() == Status::Ok && owner.References() == 3,
          "only two current shared-cache sources retain the owner");
    owner.Retire();
    Check(renderer.Publish({}) == Status::Ok && owner.References() == 1,
          "shared-cache source references release exactly once on owner retirement");
}

void IndependentViewTests() {
    Owner owner;
    SceneRenderer renderer(Context());
    Asset asset;
    SourceHandle source{};
    Check(renderer.Register(asset.View(), owner.Token, source) == Status::Ok,
          "dual-view source registers");
    auto draws = Snapshot(source);
    draws[0].Instance.WorldFromLocal[12] = 0.25f;
    Check(renderer.Publish(std::move(draws)) == Status::Ok,
          "one World snapshot is shared by both views");

    View world{};
    world.Identity = 2;
    world.ClipFromWorld[12] = -0.25f;
    Check(renderer.PublishView(world) == Status::Ok,
          "independent World camera is accepted");
    Presentation gameFrame{}, worldFrame{};
    auto worldTarget = Target();
    worldTarget.Identity = 32;
    Check(renderer.Present(Target(), DefaultViewIdentity, gameFrame) == Status::Ok &&
          renderer.Present(worldTarget, world.Identity, worldFrame) == Status::Ok &&
          gameFrame.Snapshot == worldFrame.Snapshot &&
          gameFrame.Accepted.Sequence != worldFrame.Accepted.Sequence,
          "two view projections submit the same snapshot independently");
    Presentation duplicate{};
    Check(renderer.Present(Target(), DefaultViewIdentity, duplicate) == Status::NotFound &&
          renderer.Present(worldTarget, world.Identity, duplicate) == Status::NotFound,
          "each view independently suppresses duplicate presentation");
    worldTarget.Width = 48;
    Check(renderer.Present(worldTarget, world.Identity, worldFrame) == Status::Ok &&
          renderer.Present(Target(), DefaultViewIdentity, duplicate) == Status::NotFound,
          "World viewport resize redraws only its view without a new snapshot");

    View invalid = world;
    invalid.ClipFromWorld[0] = __builtin_nanf("");
    Check(renderer.PublishView(invalid) == Status::Invalid &&
          renderer.Present(worldTarget, world.Identity, duplicate) == Status::NotFound,
          "invalid camera cannot replace the last accepted projection");
    world.ClipFromWorld[12] = -0.5f;
    Check(renderer.PublishView(world) == Status::Ok &&
          renderer.Present(worldTarget, world.Identity, worldFrame) == Status::Ok &&
          renderer.Present(Target(), DefaultViewIdentity, duplicate) == Status::NotFound,
          "moving the World camera does not dirty the Game view");

    OverlayView emptyOverlay{};
    Check(renderer.PublishOverlay(world.Identity, emptyOverlay) == Status::Ok &&
          renderer.Present(Target(), DefaultViewIdentity, gameFrame) == Status::NotFound &&
          renderer.Present(worldTarget, world.Identity, worldFrame) == Status::Ok,
          "World UI revision does not redraw or contaminate the Game view");
    Check(renderer.PublishOverlay(MaxViews + 1, emptyOverlay) == Status::NotFound,
          "an overlay cannot be published to an unknown view");

    for (std::uint64_t id = 3; id <= MaxViews; ++id) {
        View extra{};
        extra.Identity = id;
        Check(renderer.PublishView(extra) == Status::Ok,
              "bounded view slot accepts a distinct camera");
    }
    View overflow{};
    overflow.Identity = MaxViews + 1;
    Check(renderer.PublishView(overflow) == Status::Busy,
          "view table refuses overflow without replacing a live camera");
    Check(renderer.Drain() == Status::Ok, "dual-view GPU tickets retire");
}

void StaticCullingTests() {
    Owner owner;
    SceneRenderer renderer(Context());
    Asset asset;
    SourceHandle source{};
    Check(renderer.Register(asset.View(), owner.Token, source) == Status::Ok,
          "static visibility source registers");
    auto draws = Snapshot(source);
    auto distant = draws.front();
    distant.Instance.WorldFromLocal[12] = 100;
    distant.Instance.Order = 1;
    draws.push_back(distant);
    Check(renderer.Publish(std::move(draws)) == Status::Ok,
          "visible and distant static instances share one snapshot");
    View distantCamera{};
    distantCamera.Identity = 2;
    distantCamera.ClipFromWorld[12] = -100;
    Check(renderer.PublishView(distantCamera) == Status::Ok,
          "second view selects the distant instance");
    Presentation game{}, world{};
    auto worldTarget = Target();
    worldTarget.Identity = 32;
    Check(renderer.Present(Target(), DefaultViewIdentity, game) == Status::Ok &&
          game.EncodedDrawCalls == 1 && game.EncodedInstances == 1 &&
          renderer.Present(worldTarget, distantCamera.Identity, world) ==
              Status::Ok && world.EncodedDrawCalls == 1 &&
          world.EncodedInstances == 1,
          "each camera culls only the static instance outside its own view");
    Completion gamePixels{}, worldPixels{};
    Check(renderer.ObserveCompletion(game.Accepted, gamePixels) == Status::Ok &&
          renderer.ObserveCompletion(world.Accepted, worldPixels) == Status::Ok &&
          gamePixels.State == CompletionState::Complete &&
          worldPixels.State == CompletionState::Complete &&
          gamePixels.PixelsValid && worldPixels.PixelsValid &&
          gamePixels.CenterRgba[0] >= 240 && worldPixels.CenterRgba[0] >= 240,
          "both cameras present visible static geometry in actual pixels");
    Check(renderer.Drain() == Status::Ok,
          "two independently culled frames retire");

    draws = Snapshot(source);
    draws[0].Instance.WorldFromLocal[12] = 100;
    Check(renderer.Publish(std::move(draws)) == Status::Ok &&
          renderer.Present(Target(), DefaultViewIdentity, game) == Status::Ok &&
          game.EncodedDrawCalls == 0 && game.EncodedInstances == 0,
          "fully offscreen static snapshot still submits a clear frame");
    Completion clearPixels{};
    Check(renderer.ObserveCompletion(game.Accepted, clearPixels) == Status::Ok &&
          clearPixels.State == CompletionState::Complete &&
          clearPixels.PixelsValid && clearPixels.CenterRgba[0] < 30 &&
          clearPixels.CenterRgba[1] < 35 && clearPixels.CenterRgba[2] < 40,
          "fully culled static frame still clears actual pixels");
    Check(renderer.Drain() == Status::Ok,
          "clear-only culled frame retires");
    Check(renderer.ObserveCompletion(game.Accepted, clearPixels) == Status::NotFound,
          "retired scene ticket cannot be observed");

    draws = Snapshot(source);
    draws[0].Instance.WorldFromLocal[12] = 100;
    draws[0].Instance.WorldFromLocal[3] = 0.1f;
    Check(renderer.Publish(std::move(draws)) == Status::Ok &&
          renderer.Present(Target(), DefaultViewIdentity, game) == Status::Ok &&
          game.EncodedInstances == 1,
          "non-affine transform bypasses unproved static culling");
    Check(renderer.Drain() == Status::Ok,
          "conservative bypass frame retires");

    View extreme{};
    extreme.Identity = 3;
    extreme.ClipFromWorld[0] = 1e38f;
    Check(renderer.PublishView(extreme) == Status::Ok,
          "finite extreme camera is accepted before per-instance validation");
    draws = Snapshot(source);
    draws[0].Instance.WorldFromLocal[12] = 1e38f;
    Check(renderer.Publish(std::move(draws)) == Status::Ok &&
          renderer.Present(Target(), extreme.Identity, game) == Status::Invalid,
          "offscreen culling cannot hide a non-finite composed matrix");
}

void StaticCullingLoadTests() {
    Owner owner;
    SceneRenderer renderer(Context());
    Asset asset;
    SourceHandle source{};
    Check(renderer.Register(asset.View(), owner.Token, source) == Status::Ok,
          "static load source registers");
    constexpr std::size_t instances = 512;
    constexpr std::size_t passes = 12;
    auto draws = Snapshot(source);
    const auto first = draws.front();
    draws.resize(instances, first);
    for (std::size_t i = 0; i < draws.size(); ++i) {
        draws[i].Instance.WorldFromLocal[12] = 100;
        draws[i].Instance.Order = static_cast<std::uint32_t>(i);
    }
    View visible{};
    visible.Identity = 2;
    visible.ClipFromWorld[12] = -100;
    Check(renderer.PublishView(visible) == Status::Ok,
          "visible load camera registers");
    auto target = Target();
    std::chrono::nanoseconds visibleSubmit{}, culledSubmit{};
    for (std::size_t pass = 0; pass < passes; ++pass) {
        Check(renderer.Publish(draws) == Status::Ok,
              "static load snapshot publishes");
        for (std::size_t step = 0; step < 2; ++step) {
            const bool show = (pass + step) % 2 == 0;
            target.Identity = show ? 32 : 31;
            Presentation frame{};
            const auto begin = std::chrono::steady_clock::now();
            const auto status = renderer.Present(target,
                show ? visible.Identity : DefaultViewIdentity, frame);
            const auto elapsed = std::chrono::steady_clock::now() - begin;
            Check(status == Status::Ok && frame.Snapshot == pass + 1 &&
                  frame.EncodedInstances == (show ? instances : 0) &&
                  frame.EncodedDrawCalls == (show ? 1u : 0u),
                  "static load camera encoded the wrong instances");
            if (show) visibleSubmit += elapsed;
            else culledSubmit += elapsed;
            Check(renderer.Drain() == Status::Ok,
                  "static load frame retires before the next sample");
        }
    }
    const auto micros = [](std::chrono::nanoseconds duration) {
        return std::chrono::duration<double, std::micro>(duration).count() /
            static_cast<double>(passes);
    };
    std::printf("static_cull_load instances=%zu passes=%zu visible_submit_us=%.2f "
                "culled_submit_us=%.2f\n", instances, passes,
                micros(visibleSubmit), micros(culledSubmit));
}

void SkinnedCullingBypassTests() {
    Owner owner;
    SceneRenderer renderer(Context());
    Asset asset;
    std::array<SkinInfluence, 3> influences{};
    for (auto& influence : influences) influence.Weight[0] = 1;
    auto view = asset.View();
    view.Mesh.Influences = influences.data();
    view.Mesh.JointCount = 1;
    SourceHandle source{};
    Check(renderer.Register(view, owner.Token, source) == Status::Ok,
          "skinned visibility source registers");
    auto draws = Snapshot(source);
    draws[0].Instance.Skinned = 1;
    draws[0].Instance.WorldFromLocal[12] = 100;
    draws[0].Palette = {1, 0, 0, 0, 0, 1, 0, 0,
                        0, 0, 1, 0, -100, 0, 0, 1};
    Check(renderer.Publish(std::move(draws)) == Status::Ok,
          "animation pose may move a skinned mesh into the view");
    Presentation frame{};
    Check(renderer.Present(Target(), DefaultViewIdentity, frame) == Status::Ok &&
          frame.EncodedInstances == 1,
          "static mesh bounds must not cull an animated instance");
    Completion pixels{};
    Check(renderer.ObserveCompletion(frame.Accepted, pixels) == Status::Ok &&
          pixels.State == CompletionState::Complete && pixels.PixelsValid &&
          pixels.CenterRgba[0] >= 240,
          "animated geometry outside its static bounds must remain visible");
    Check(renderer.Drain() == Status::Ok,
          "animated visibility frame retires");
}

void ModeOwnershipTests() {
    Owner owner;
    Asset asset;
    SceneRenderer viewOnly(Context());
    View defaultCamera{};
    defaultCamera.Identity = DefaultViewIdentity;
    Check(viewOnly.PublishView(defaultCamera) == Status::Ok &&
          viewOnly.Diagnostic([](auto&) { return Status::Ok; }) == Status::Busy,
          "publishing an unchanged default view still selects managed scene mode");
    SceneRenderer diagnostic(Context());
    Frame frame{};
    frame.Target = Target();
    Ticket ticket{};
    Check(diagnostic.Diagnostic([&](auto& backend) { return backend.Submit(frame, ticket); }) ==
              Status::Ok, "diagnostic mode owns submitted ticket");
    SourceHandle rejected{};
    Presentation output{};
    Check(diagnostic.Register(asset.View(), owner.Token, rejected) == Status::Busy &&
          diagnostic.Publish({}) == Status::Busy &&
          diagnostic.Present(Target(), DefaultViewIdentity, output) == Status::Busy &&
          diagnostic.Drain() == Status::Busy,
          "scene mode cannot consume or drain diagnostic tickets");
    Completion completion{};
    Check(diagnostic.Diagnostic([&](auto& backend) {
              if (backend.Wait(ticket) != Status::Ok) return Status::DeviceFailed;
              return backend.Poll(ticket, completion);
          }) == Status::Ok && completion.State == CompletionState::Complete &&
          completion.PixelsValid, "diagnostic ticket survives rejected scene drain");
    const tye::abi::QuiesceTransactionHandle transaction{3, 1};
    Check(diagnostic.PrepareQuiesce(transaction) && diagnostic.AbortQuiesce(transaction),
          "diagnostic quiesce abort preserves completed ticket");
    Check(diagnostic.Diagnostic([&](auto& backend) { return backend.Release(ticket); }) ==
              Status::Ok, "diagnostic owner explicitly retires its ticket");

    SceneRenderer scene(Context());
    SourceHandle source{};
    Check(scene.Register(asset.View(), owner.Token, source) == Status::Ok,
          "source registration selects scene mode");
    bool invoked = false;
    Check(scene.Diagnostic([&](auto&) {
              invoked = true;
              return Status::Ok;
          }) == Status::Busy && !invoked,
          "diagnostic callback cannot bypass scene admission ownership");
}

void DispatchIdentityTests() {
    const auto context = Context();
    const tye::ModuleGenerationOwner owner{context.Owner, context.CodeGeneration};
    auto scene = std::make_shared<SceneRenderer>(context);
    auto otherContext = context;
    ++otherContext.World.Index;
    auto otherScene = std::make_shared<SceneRenderer>(otherContext);
    RenderDispatchService service(owner);
    RenderDispatchToken registration{};
    auto foreignOwner = owner;
    ++foreignOwner.CodeGeneration;
    Check(service.Register(foreignOwner, context.World, scene, registration) ==
              Status::Invalid && !registration.IsValid(),
          "Static dispatch refuses a foreign Render code generation");
    Check(service.Register(owner, otherContext.World, scene, registration) ==
              Status::Invalid && !registration.IsValid() &&
              service.Register(owner, context.World, otherScene, registration) ==
                  Status::Invalid && !registration.IsValid(),
          "Static dispatch refuses a SceneRenderer from another World");
    Check(service.Register(owner, context.World, scene, registration) == Status::Ok &&
              service.Contains(registration) && registration.Id.IsValid() &&
              !registration.IsValid() && registration.Snapshot == 0,
          "World render identity is registered before the first snapshot");
    RenderDispatchToken otherRegistration{};
    Check(service.Register(owner, otherContext.World, otherScene,
              otherRegistration) == Status::Ok &&
              otherRegistration.Id.Registration != registration.Id.Registration,
          "two World renderers register independently with one Static service");
    Check(scene->Publish({}) == Status::Ok && scene->SnapshotVersion() == 1,
          "first prepared scene publishes a snapshot identity");
    Check(otherScene->Publish({}) == Status::Ok &&
              otherScene->SnapshotVersion() == 1,
          "second World prepares an independent snapshot");
    auto token = registration;
    token.Snapshot = scene->SnapshotVersion();
    auto otherToken = otherRegistration;
    otherToken.Snapshot = otherScene->SnapshotVersion();
    Presentation output{};
    Check(service.Present(otherToken, Target(), DefaultViewIdentity, output) ==
              Status::Ok && output.Snapshot == otherToken.Snapshot &&
              service.Drain(otherToken) == Status::Ok,
          "second World presents its own default camera and snapshot");
    Check(service.Present(token, Target(), DefaultViewIdentity, output) ==
              Status::Ok && output.Snapshot == token.Snapshot &&
              service.Drain(token) == Status::Ok,
          "first World remains presentable after second World presentation");
    auto crossed = token;
    crossed.Id.World = otherContext.World;
    Check(service.Present(crossed, Target(), DefaultViewIdentity, output) ==
              Status::NotFound,
          "World identity cannot be swapped onto another registration");
    auto foreign = token;
    ++foreign.Id.ServiceInstance;
    Check(service.Present(foreign, Target(), DefaultViewIdentity, output) ==
              Status::NotFound, "foreign Static service token cannot present");
    foreign = token;
    ++foreign.Id.Registration;
    Check(service.Present(foreign, Target(), DefaultViewIdentity, output) ==
              Status::NotFound, "foreign registration token cannot present");
    foreign = token;
    ++foreign.Id.Owner.CodeGeneration;
    Check(service.Present(foreign, Target(), DefaultViewIdentity, output) ==
              Status::NotFound, "foreign Render code generation cannot present");
    foreign = token;
    ++foreign.Id.World.Generation;
    Check(service.Present(foreign, Target(), DefaultViewIdentity, output) ==
              Status::NotFound, "foreign World generation cannot present");

    RenderDispatchService candidate(owner);
    RenderDispatchToken candidateRegistration{};
    Check(candidate.Register(owner, context.World, scene, candidateRegistration) ==
              Status::Ok, "parallel Static candidate registers the same World");
    auto candidateToken = candidateRegistration;
    candidateToken.Snapshot = token.Snapshot;
    Check(candidate.Present(token, Target(), DefaultViewIdentity, output) ==
              Status::NotFound &&
              service.Present(candidateToken, Target(), DefaultViewIdentity, output) ==
                  Status::NotFound,
          "simultaneously live Static services cannot consume each other's tokens");
    RenderDispatchToken parallel{};
    Check(service.Register(owner, context.World, scene, parallel) == Status::Ok &&
              parallel.Id == registration.Id &&
              service.Contains(parallel),
          "repeated World registration returns its single stable identity");
    Check(service.Present(token, Target(), DefaultViewIdentity, output) ==
              Status::NotFound,
          "an unchanged first World snapshot suppresses duplicate presentation");
    Check(scene->Publish({}) == Status::Ok && scene->SnapshotVersion() == 2 &&
              service.Present(token, Target(), DefaultViewIdentity, output) ==
                  Status::NotFound && service.Drain(token) == Status::Ok,
          "old snapshot cannot present but can drain already admitted work");
    auto fresh = token;
    fresh.Snapshot = scene->SnapshotVersion();
    Check(service.Present(fresh, Target(), DefaultViewIdentity, output) == Status::Ok &&
              output.Snapshot == fresh.Snapshot && service.Drain(fresh) == Status::Ok,
          "fresh snapshot token presents after scene revision");
    service.Unregister(registration);
    Check(service.Present(fresh, Target(), DefaultViewIdentity, output) ==
              Status::NotFound && !service.Contains(parallel) && service.Contains(otherRegistration),
          "unregister invalidates that World identity while keeping the other World");
    service.Retire();
    Check(!service.Contains(parallel) &&
              service.Drain(RenderDispatchToken{
                  parallel.Id, fresh.Snapshot}) == Status::NotFound,
          "Static retirement invalidates surviving registrations");
}
}

void LightingAndSkyTests() {
    Owner owner;
    SceneRenderer scene(Context());
    Asset asset;
    for(auto& v:asset.Vertices){v.Red=v.Green=v.Blue=.5f;v.NormalZ=1;}
    asset.Material.Shader=tye::render::BuiltinShader::StandardPbr;
    auto sourceView=asset.View(1,true);sourceView.Images=nullptr;sourceView.ImageCount=0;
    SourceHandle source{};
    Check(scene.Register(sourceView,owner.Token,source)==Status::Ok &&
          scene.Publish(Snapshot(source))==Status::Ok,"lit source publication");
    View view{};view.Identity=1;view.Projection=ViewProjection::Camera;view.Pose.Eye={0,0,2};
    Check(scene.PublishView(view)==Status::Ok,"lit camera publication");
    std::array<std::uint8_t,32*32*4> pixels{};
    ImageReadback image{sizeof(image),32,32,128,pixels.data(),pixels.size()};
    Light light{};light.Direction[0]=0;light.Direction[1]=0;light.Direction[2]=-1;
    LightingView lights{};lights.Sky.AmbientIntensity=0;lights.Lights=&light;lights.Count=1;
    Check(scene.PublishLighting(lights)==Status::Ok && scene.Capture(1,image)==Status::Ok,"direct light renders");
    const auto center=(16*32+16)*4;const auto bright=pixels[center];
    Check(bright>80 && bright<250,"light computes a real unsaturated response");
    ProbeReadback cube{};
    std::array<std::uint8_t,6*32*32*4> faces{};
    cube.Image={sizeof(cube),32,6*32,128,faces.data(),faces.size()};
    cube.Position={0,0,2};
    const auto originalView=pixels;
    Check(scene.Capture(1,cube.Image)==Status::Ok &&
          faces[5*32*32*4+center]>0 && faces[5*32*32*4+center+3]>100,
          "probe sees forward geometry in negative Z and returns an RGBE exponent");
    Check(scene.Capture(1,image)==Status::Ok && pixels==originalView,
          "probe leaves camera and original graph intact");
    cube.Image.Capacity--;
    faces[0]=0xcc;
    Check(scene.Capture(1,cube.Image)==Status::Invalid && faces[0]==0xcc,
          "incomplete cube readback preserves caller data");
    light.Direction[2]=1;
    Check(scene.PublishLighting(lights)==Status::Ok && scene.Capture(1,image)==Status::Ok &&
          pixels[center]<5,"reversed light leaves an unilluminated face");
    ProbedLighting probes{};
    probes.Probes.SkyStrength=1;
    std::fill_n(probes.Probes.Maps[0],256,0x800000ffu);
    Check(scene.PublishLighting(probes.Base)==Status::Ok,"accept prefiltered sky");
    std::fill_n(probes.Probes.Maps[0],256,0u);
    Check(scene.Capture(1,image)==Status::Ok && pixels[center]>60 && pixels[center+1]==0,
          "probe is copied and RGBE red survives Metal upload");
    probes.Probes.LocalStrength=1;
    std::fill_n(probes.Probes.Maps[1],256,0x8000ff00u);
    Check(scene.PublishLighting(probes.Base)==Status::Invalid && scene.Capture(1,image)==Status::Ok &&
          pixels[center]>60,"empty probe bounds preserve previous lighting");
    std::fill_n(probes.Probes.LocalMin,3,-2.f);
    std::fill_n(probes.Probes.LocalMax,3,2.f);
    Check(scene.PublishLighting(probes.Base)==Status::Ok && scene.Capture(1,image)==Status::Ok &&
          pixels[center]==0 && pixels[center+1]>60,"local probe wins inside volume");
    VolumeLighting room{};
    auto& red=room.Volumes.Items[0];
    red.Strength=1;
    std::fill_n(red.Lower,3,-2.f);
    std::fill_n(red.Upper,3,2.f);
    std::fill_n(red.Map,256,0x800000ffu);
    auto& green=room.Volumes.Items[2];
    green=red;
    green.Parallax=1;
    std::fill_n(green.Map,256,0x8000ff00u);
    Check(scene.PublishLighting(room.Lighting.Base)==Status::Ok && scene.Capture(1,image)==Status::Ok &&
          pixels[center]>40 && pixels[center]==pixels[center+1] && pixels[center+2]==0,
          "overlapping local volumes mix in linear space");
    green.Fade=5;
    Check(scene.PublishLighting(room.Lighting.Base)==Status::Ok && scene.Capture(1,image)==Status::Ok &&
          pixels[center]>pixels[center+1] && pixels[center+1]>10,"a fading probe contributes less");
    const auto blended=pixels;
    green.Position[1]=3;
    Check(scene.PublishLighting(room.Lighting.Base)==Status::Invalid && scene.Capture(1,image)==Status::Ok &&
          pixels==blended,"invalid projection center preserves the previous blend");
    light.Direction[2]=-1;light.Intensity=.15f;
    Check(scene.PublishLighting(lights)==Status::Ok && scene.Capture(1,image)==Status::Ok &&
          pixels[center]>10 && pixels[center]+20<bright,"light intensity affects actual Metal pixels");
    const auto accepted=pixels;
    light.Direction[2]=0;
    Check(scene.PublishLighting(lights)==Status::Invalid && scene.Capture(1,image)==Status::Ok &&
          pixels==accepted,"invalid light preserves prior copied snapshot");
    light.Direction[2]=-1;light.Kind=LightKind::Point;light.Position[2]=2;
    Check(scene.PublishLighting(lights)==Status::Ok && scene.Capture(1,image)==Status::Ok &&
          pixels[center]>10,"point attenuation produces visible lighting");
    light.Kind=LightKind::Spot;
    Check(scene.PublishLighting(lights)==Status::Ok && scene.Capture(1,image)==Status::Ok &&
          pixels[center]>10,"spot cone produces visible lighting");
    light.Direction[2]=1;
    Check(scene.PublishLighting(lights)==Status::Ok && scene.Capture(1,image)==Status::Ok &&
          pixels[center]<5,"spot rejects points outside its cone");
    // Numeric PBR parameters vary per instance; Shader transitions retain order.
    std::vector<ExtractedDraw> materials;
    for (unsigned i=0;i<4;++i) {
        asset.Material.Shader=i==1 ? BuiltinShader::Unlit : BuiltinShader::StandardPbr;
        asset.Material.Parameters.Roughness=i==2 ? .2f : .6f;
        asset.Material.Parameters.Metallic=i==3 ? 1.f : 0.f;
        auto variant=asset.View(1,true);
        variant.Identity=100+i;variant.Images=nullptr;variant.ImageCount=0;
        SourceHandle material{};
        Check(scene.Register(variant,owner.Token,material)==Status::Ok,
              "register shared geometry with distinct PBR materials");
        materials.push_back(Snapshot(material).front());
        if(!i) materials.push_back(materials.back());
    }
    Check(scene.Publish(std::move(materials))==Status::Ok,"publish mixed PBR material instances");
    Presentation mixed{};
    Check(scene.Present(Target(),1,mixed)==Status::Ok && mixed.EncodedInstances==5 &&
          mixed.EncodedDrawCalls==3,"PBR scalar parameters merge while ordered Shader transitions stay separate");
    Check(scene.PublishLighting(lights)==Status::Ok &&
          scene.Present(Target(),1,mixed)==Status::NotFound,
          "unchanged lighting does not force a stationary World to present again");
    Check(scene.Publish({})==Status::Ok,"sky-only snapshot");
    lights.Count=0;lights.Lights=nullptr;lights.Sky.SkyEnabled=1;
    Check(scene.PublishLighting(lights)==Status::Ok && scene.Capture(1,image)==Status::Ok &&
          pixels[0]>50 && pixels[center]>50,"procedural sky fills the background without geometry");
    const auto sky=pixels;
    view.Pose.Eye={7,-3,10};
    Check(scene.PublishView(view)==Status::Ok && scene.Capture(1,image)==Status::Ok,"translated sky camera");
    for(unsigned i=0;i<pixels.size();++i)
        Check(std::abs(int(pixels[i])-int(sky[i]))<=1,"sky must ignore camera translation");
    view.Pose.Forward={0,.8f,-.6f};
    Check(scene.PublishView(view)==Status::Ok && scene.Capture(1,image)==Status::Ok &&
          pixels!=sky,"sky follows camera rotation");
    const auto rotated=pixels;
    lights.Sky.Exposure=NAN;
    Check(scene.PublishLighting(lights)==Status::Invalid && scene.Capture(1,image)==Status::Ok &&
          pixels==rotated,"invalid sky preserves the old environment");
    lights.Sky.Exposure=1;
    lights.Count=MaxLights+1;
    Check(scene.PublishLighting(lights)==Status::Invalid,"light budget is bounded");
    lights.Count=1;lights.Lights=&light;light.Kind=LightKind::Directional;light.Direction[2]=-1;
    Check(scene.PublishLighting(lights)==Status::Ok,"restore directional light");
    DirectionalShadow shadow{};
    Check(BuildDirectionalShadow(light,0,{0,0,0},8,shadow) &&
          scene.PublishShadow(1,shadow)==Status::Ok,"project shadow projection accepted");
    ForwardGraph graph(true);auto description=graph.View(true);
    Check(scene.PublishGpuGraph(description)==Status::Ok && scene.Capture(1,image)==Status::Ok,
          "managed scene uses project GPU graph");
    const auto acceptedShadow=pixels;
    auto invalidShadow=shadow;invalidShadow.LightIndex=MaxLights;
    Check(scene.PublishShadow(1,invalidShadow)==Status::Invalid && scene.Capture(1,image)==Status::Ok &&
          pixels==acceptedShadow,"invalid shadow preserves copied view state");
    invalidShadow=shadow;invalidShadow.ClipFromWorld[0]=NAN;
    Check(scene.PublishShadow(1,invalidShadow)==Status::Invalid,"nonfinite shadow rejected");
    GpuGraphInfo graphBefore{},graphAfter{};
    Check(scene.ReadGpuGraph(graphBefore)==Status::Ok,"managed graph inspection");
    graph.Passes[3].SampleDepth=999;description=graph.View(true,2);
    Check(scene.PublishGpuGraph(description)==Status::Invalid && scene.ReadGpuGraph(graphAfter)==Status::Ok &&
          graphAfter.CompileCount==graphBefore.CompileCount && scene.Capture(1,image)==Status::Ok && pixels==acceptedShadow,
          "invalid graph preserves managed plan and output");
    view.Identity=2;
    Check(scene.PublishView(view)==Status::Ok,"independent second shadow view");
    shadow.Enabled=0;
    Check(scene.PublishShadow(2,shadow)==Status::Ok && scene.Capture(2,image)==Status::Ok,
          "per-view shadow configuration does not share mutable depth state");
    for(unsigned change=0;change<3;++change) {
        lights.Count=1;lights.Lights=&light;light.Kind=LightKind::Directional;light.Enabled=1;
        shadow.Enabled=1;
        Check(scene.PublishLighting(lights)==Status::Ok && scene.PublishShadow(1,shadow)==Status::Ok &&
            scene.PublishShadow(2,shadow)==Status::Ok,"prepare both views before light-list replacement");
        if(change==0)light.Enabled=0;
        else if(change==1)light.Kind=LightKind::Point;
        else {lights.Count=0;lights.Lights=nullptr;}
        Check(scene.PublishLighting(lights)==Status::Ok && scene.Capture(1,image)==Status::Ok &&
            scene.Capture(2,image)==Status::Ok,"accepted light replacement left an invalid copied shadow in a view");
    }
    lights.Count=1;lights.Lights=&light;light.Kind=LightKind::Directional;light.Enabled=1;
    shadow.Enabled=1;
    Check(scene.PublishLighting(lights)==Status::Ok && scene.PublishShadow(1,shadow)==Status::Ok &&
        scene.Capture(1,image)==Status::Ok,"shadow could not be explicitly restored after light replacement");
    Check(scene.Drain()==Status::Ok,"lit, shadow and sky captures retire through existing GPU ledger");
}

void ImageCacheContentTests() {
    auto device=std::make_shared<metal::SharedDevice>();metal::Renderer first(device),second(device);
    std::array<std::uint8_t,32> padded{};
    const std::array<std::uint8_t,16> tight{255,0,0,255,0,255,0,255,0,0,255,255,20,30,40,255};
    std::copy_n(tight.data(),8,padded.data());std::copy_n(tight.data()+8,8,padded.data()+16);
    ImageView image{};image.Identity=29001;image.Version=1;image.Width=image.Height=2;
    image.RowBytes=16;image.Pixels=padded.data();image.Format=ImageFormat::Rgba8Linear;
    const auto space=tye::MakeTypeId("tye.tests.image.digest");
    ImageHandle one{},two{},again{},rejected{};bool uploaded=false;
    Check(first.AcquireImage(image,space,one,uploaded)==Status::Ok && uploaded,"upload padded digest fixture");
    auto packed=image;packed.RowBytes=8;packed.Pixels=tight.data();
    Check(second.AcquireImage(packed,space,two,uploaded)==Status::Ok && !uploaded && one.Value==two.Value,
        "equivalent pixel rows with a different source stride lost cache identity");
    std::fill_n(padded.begin()+8,8,91);std::fill_n(padded.begin()+24,8,17);
    Check(first.AcquireImage(image,space,again,uploaded)==Status::Ok && !uploaded && again.Value==one.Value,
        "unused source row padding was treated as texture content");
    auto changed=tight;changed.back()^=1;packed.Pixels=changed.data();
    Check(second.AcquireImage(packed,space,rejected,uploaded)==Status::Invalid && !rejected.Value && !uploaded,
        "same image key accepted changed pixels in its last row");
    packed=image;packed.Format=ImageFormat::Rgba8Srgb;
    Check(second.AcquireImage(packed,space,rejected,uploaded)==Status::Invalid && !rejected.Value,
        "same image key accepted a changed color-space contract");
    packed=image;packed.Width=1;packed.Height=4;packed.RowBytes=4;packed.Pixels=tight.data();
    Check(second.AcquireImage(packed,space,rejected,uploaded)==Status::Invalid && !rejected.Value,
        "same image key accepted different dimensions with the same byte count");
    ResourceStats stats{};
    Check(first.ReadResourceStats(stats)==Status::Ok && stats.ResidentImages==1 && stats.ImageUploads==1 && stats.ImageCacheHits==2,
        "failed digest validation mutated the shared resource ledger");
    Check(stats.ImageBytes==20,"2x2 RGBA plus its 1x1 mip must count once, excluding source row padding");
    Check(first.ReleaseImage(one)==Status::Ok && first.ReleaseImage(again)==Status::Ok && second.ReleaseImage(two)==Status::Ok &&
        first.ReadResourceStats(stats)==Status::Ok && stats.ResidentImages==0 && stats.ImageBytes==0,
        "image digest cache references did not retire through their original owners");
    image.Identity=29002;auto equivalent=image;equivalent.RowBytes=8;equivalent.Pixels=tight.data();
    std::array<Status,2> results{};std::array<ImageHandle,2> handles{};std::array<bool,2> uploads{};
    std::atomic<unsigned> ready{0};std::atomic<bool> go{false};
    std::thread a([&]{++ready;while(!go.load(std::memory_order_acquire))std::this_thread::yield();
        results[0]=first.AcquireImage(image,space,handles[0],uploads[0]);});
    std::thread b([&]{++ready;while(!go.load(std::memory_order_acquire))std::this_thread::yield();
        results[1]=second.AcquireImage(equivalent,space,handles[1],uploads[1]);});
    while(ready.load()!=2)std::this_thread::yield();go.store(true,std::memory_order_release);a.join();b.join();
    Check(results[0]==Status::Ok && results[1]==Status::Ok && handles[0].Value==handles[1].Value && uploads[0]!=uploads[1],
        "concurrent CPU digest admission duplicated or rejected one immutable image");
    Check(first.ReleaseImage(handles[0])==Status::Ok && second.ReleaseImage(handles[1])==Status::Ok &&
        first.ReadResourceStats(stats)==Status::Ok && stats.ResidentImages==0 && stats.ImageUploads==2 && stats.ImageCacheHits==3,
        "concurrent image cache admission leaked a reference or upload");
}

void MultiWorldResourceAndBatchTests() {
    auto a = Context(), b = a;
    ++b.World.Index;
    const tye::ModuleGenerationOwner generation{a.Owner, a.CodeGeneration};
    RenderDispatchService service(generation);
    auto first = std::make_shared<SceneRenderer>(a, service.Device());
    auto second = std::make_shared<SceneRenderer>(b, service.Device());
    RenderDispatchToken firstToken{}, secondToken{};
    Check(service.Register(generation, a.World, first, firstToken) == Status::Ok &&
          service.Register(generation, b.World, second, secondToken) == Status::Ok &&
          firstToken.Id.IsValid() && secondToken.Id.IsValid() &&
          firstToken.Id != secondToken.Id, "Worlds request independent render identities before publishing");
    Owner firstOwner, secondOwner;
    Asset asset;
    const auto view = asset.View(1, true);
    SourceHandle firstSource{}, secondSource{};
    Status firstStatus{}, secondStatus{};
    std::thread uploadA([&] { firstStatus = first->Register(view, firstOwner.Token, firstSource); });
    std::thread uploadB([&] { secondStatus = second->Register(view, secondOwner.Token, secondSource); });
    uploadA.join(); uploadB.join();
    Check(firstStatus == Status::Ok && secondStatus == Status::Ok &&
          firstSource.Value != secondSource.Value && firstSource.WorldIndex != secondSource.WorldIndex,
          "concurrent Worlds acquire separate local source handles");
    ResourceStats stats{};
    Check(first->ReadResourceStats(stats) == Status::Ok && stats.MeshUploads == 1 &&
          stats.ImageUploads == 1 && stats.MeshCacheHits == 1 && stats.ImageCacheHits == 1 &&
          stats.ResidentMeshes == 1 && stats.ResidentImages == 1,
          "same authoritative assets upload once across concurrent Worlds");
    PreparedInstance row{}; row.Instance.Source = firstSource; row.Instance.Enabled = 1;
    PreparedSnapshot input{sizeof(input), &row, 1};
    Check(second->PublishSnapshot(input) == Status::Invalid && second->SnapshotVersion() == 0,
          "shared GPU resources do not grant cross-World source authority");
    Check(first->PublishSnapshot(input) == Status::Ok, "neutral arrays publish without any ECS producer");
    row.Instance.Source = secondSource;
    Check(second->PublishSnapshot(input) == Status::Ok, "second World owns its prepared snapshot");
    row.Instance.WorldFromLocal[12] = 100;
    firstToken.Snapshot = first->SnapshotVersion(); secondToken.Snapshot = second->SnapshotVersion();
    View alternate{}; alternate.Identity = 2; alternate.ClipFromWorld[12] = .4f;
    Check(first->PublishView(alternate) == Status::Ok, "one render identity hosts independent views");
    Presentation one{}, two{}, three{};
    Check(service.Present(firstToken, Target(), 1, one) == Status::Ok &&
          service.Present(firstToken, Target(), 2, two) == Status::Ok &&
          service.Present(secondToken, Target(), 1, three) == Status::Ok &&
          one.Accepted.Sequence != three.Accepted.Sequence,
          "each World has its own frame slots and every ticket has a unique device identity");
    Completion pixels{};
    Check(first->ObserveCompletion(three.Accepted, pixels) == Status::NotFound &&
          second->ObserveCompletion(three.Accepted, pixels) == Status::Ok &&
          pixels.CenterRgba[0] > 240 && pixels.CenterRgba[1] < 10,
          "tickets do not cross Worlds and publication owns caller data");

    auto changed = view;
    changed.Identity += 100;
    auto modifiedVertices = asset.Vertices; modifiedVertices[0].PositionX += .1f;
    changed.Mesh.Vertices = modifiedVertices.data();
    SourceHandle rejected{};
    Check(second->Register(changed, secondOwner.Token, rejected) == Status::Invalid && !rejected.Value,
          "one immutable resource key cannot alias changed geometry");
    changed.Identity = view.Identity;
    Check(second->Register(changed, secondOwner.Token, rejected) == Status::Invalid && !rejected.Value,
          "idempotent source registration also rejects changed immutable geometry");
    auto alteredImage = asset.Image;
    const std::array<std::uint8_t, 4> black{0,0,0,255}; alteredImage.Pixels = black.data();
    auto alteredImages=asset.Images;alteredImages[0]=alteredImage;
    changed.Mesh.Vertices = asset.Vertices.data(); changed.Images = alteredImages.data();
    Check(second->Register(changed, secondOwner.Token, rejected) == Status::Invalid && !rejected.Value,
          "one immutable image key cannot alias different pixels");
    MaterialBinding changedSameRevision = asset.Material;
    changedSameRevision.Parameters.Roughness = .2f;
    changed = view; changed.Materials = &changedSameRevision;
    Check(second->Register(changed, secondOwner.Token, rejected) == Status::Invalid && !rejected.Value,
          "the same source revision cannot silently change material content");
    Check(second->Register(view, secondOwner.Token, rejected) == Status::Ok &&
          rejected.Value == secondSource.Value && secondOwner.References() == 2,
          "validated idempotence returns the original source without leaking ownership");
    changed = view; changed.Identity += 200;
    MaterialBinding different = asset.Material; different.Parameters.BaseColorFactor[0] = .5f;
    changed.Materials = &different;
    SourceHandle differentMaterial{};
    Check(first->Register(changed, firstOwner.Token, differentMaterial) == Status::Ok,
          "material revisions reuse immutable geometry and image uploads");
    std::array<PreparedInstance, 3> batch{};
    for (auto& item : batch) { item.Instance.Source = firstSource; item.Instance.Enabled = 1; item.InstanceGroup = 1; }
    batch[1].Instance.Source = differentMaterial;
    const PreparedSnapshot grouped{sizeof(grouped), batch.data(), static_cast<std::uint32_t>(batch.size())};
    Presentation groupedFrame{};
    Check(first->PublishSnapshot(grouped) == Status::Ok &&
          first->Present(Target(), 1, groupedFrame) == Status::Ok &&
          groupedFrame.EncodedDrawCalls == 1 && groupedFrame.EncodedInstances == 3,
          "numeric material differences merge inside an explicit opaque group");
    for (auto& item : batch) item.InstanceGroup = 0;
    Check(first->PublishSnapshot(grouped) == Status::Ok &&
          first->Present(Target(), 1, groupedFrame) == Status::Ok && groupedFrame.EncodedDrawCalls == 1,
          "adjacent compatible ordered draws batch without reordering");
    batch[0].InstanceGroup = batch[2].InstanceGroup = 1;
    Check(first->PublishSnapshot(grouped) == Status::Ok &&
          first->Present(Target(), 1, groupedFrame) == Status::Ok && groupedFrame.EncodedDrawCalls == 3,
          "an order-sensitive draw is a hard barrier between instance groups");
    const auto previous = first->SnapshotVersion();
    batch[0].BoneCount = MaxBonesPerInstance + 1;
    Check(first->PublishSnapshot(grouped) == Status::Invalid && first->SnapshotVersion() == previous,
          "failed neutral publication preserves the entire previous snapshot");

    firstOwner.Retire(); service.Unregister(firstToken); first.reset();
    Check(second->ReadResourceStats(stats) == Status::Ok && stats.ResidentMeshes == 1 &&
          stats.ResidentImages == 1 && firstOwner.References() == 1,
          "closing one World returns its references without retiring another World's GPU resources");
    PreparedSnapshot empty{};
    Check(second->PublishSnapshot(empty) == Status::Ok && second->Publish(Snapshot(secondSource)) == Status::Ok,
          "surviving World remains usable after the other source owner retires");
    secondToken.Snapshot = second->SnapshotVersion();
    Check(service.Present(firstToken, Target(), 1, one) == Status::NotFound &&
          service.Present(secondToken, Target(), 1, two) == Status::Ok,
          "closed World routes are invalid and surviving routes still render");
    auto rebuiltContext = a; ++rebuiltContext.World.Generation;
    auto rebuilt = std::make_shared<SceneRenderer>(rebuiltContext, service.Device());
    RenderDispatchToken rebuiltToken{};
    Check(service.Register(generation, rebuiltContext.World, rebuilt, rebuiltToken) == Status::Ok &&
          rebuiltToken.Id != firstToken.Id && service.Present(firstToken, Target(), 1, one) == Status::NotFound,
          "World reconstruction allocates a new identity and never redirects stale routes");
    service.Unregister(rebuiltToken); rebuilt.reset();
    service.Unregister(secondToken); second.reset();
    metal::Renderer observer(service.Device());
    Check(observer.ReadResourceStats(stats) == Status::Ok && stats.ResidentMeshes == 0 &&
          stats.ResidentImages == 0 && stats.MeshBytes == 0 && stats.ImageBytes == 0 &&
          stats.MeshUploads == 1 && stats.ImageUploads == 1,
          "last World and GPU completion release cache storage while Static remains alive");

    // Identical module-local numbers from different asset namespaces do not alias.
    auto isolated = std::make_shared<SceneRenderer>(a, service.Device());
    Owner isolatedOwner;
    auto original = asset.View(1, true); auto separate = original;
    separate.ResourceNamespace += 1;
    SourceHandle originalHandle{}, separateHandle{};
    Check(isolated->Register(original, isolatedOwner.Token, originalHandle) == Status::Ok &&
          isolated->Register(separate, isolatedOwner.Token, separateHandle) == Status::Ok &&
          isolated->ReadResourceStats(stats) == Status::Ok && stats.ResidentMeshes == 2 && stats.ResidentImages == 2,
          "resource namespace prevents unrelated local identity collisions");
    separate.ResourceNamespace = 0;
    Check(isolated->Register(separate, isolatedOwner.Token, rejected) == Status::Invalid,
          "missing authoritative resource namespace is rejected");
}

void MaterialSnapshotTests() {
    auto a=Context(),b=a;++b.World.Index;
    auto device=std::make_shared<tye::render::metal::SharedDevice>();
    SceneRenderer first(a,device),second(b,device);
    Owner firstOwner,secondOwner;
    Asset asset;for(auto& v:asset.Vertices)v.Red=v.Green=v.Blue=1;
    auto view=asset.View(1,true);
    for(unsigned slot=0;slot<TextureSlotCount;++slot){
        asset.Images[slot]=asset.Image;
        asset.Images[slot].Identity=50+slot;
        asset.Images[slot].Format=(slot==0||slot==5)?ImageFormat::Rgba8Srgb:ImageFormat::Rgba8Linear;
    }
    SourceHandle one{},two{};
    Check(first.Register(view,firstOwner.Token,one)==Status::Ok&&
          second.Register(view,secondOwner.Token,two)==Status::Ok,"six-texture material shared across Worlds");
    ResourceStats stats{};
    Check(first.ReadResourceStats(stats)==Status::Ok&&stats.ImageUploads==6&&stats.ImageCacheHits==6,
          "all six texture slots share immutable device uploads");
    MaterialOverride blue{};blue.Fields=1;
    blue.Parameters.BaseColorFactor[0]=blue.Parameters.BaseColorFactor[1]=0;
    PreparedInstance row{};row.Instance.Enabled=1;row.Instance.Source=one;row.Overrides=&blue;row.OverrideCount=1;
    PreparedSnapshot snapshot{sizeof(snapshot),&row,1};
    Check(first.PublishSnapshot(snapshot)==Status::Ok,"publish copied object override");
    row.Instance.Source=two;
    Check(second.PublishSnapshot(snapshot)==Status::Ok,"independent World override snapshot");
    blue.Parameters.BaseColorFactor[0]=1;blue.Parameters.BaseColorFactor[2]=0;
    std::array<std::uint8_t,32*32*4> pixels{};
    ImageReadback image{sizeof(image),32,32,128,pixels.data(),pixels.size()};
    const auto center=(16*32+16)*4;
    Check(first.Capture(1,image)==Status::Ok&&pixels[center]<3&&pixels[center+2]>250,
          "snapshot owns overrides after producer mutation");
    const auto accepted=first.SnapshotVersion();row.Instance.Source=one;blue.MaterialIndex=3;
    Check(first.PublishSnapshot(snapshot)==Status::Invalid&&first.SnapshotVersion()==accepted&&
          first.Capture(1,image)==Status::Ok&&pixels[center+2]>250,"failed override candidate preserves accepted snapshot");
    firstOwner.Retire();
    Check(first.Publish({})==Status::Ok&&first.Drain()==Status::Ok,
          "first World releases material ownership");
    Check(second.Capture(1,image)==Status::Ok&&pixels[center+2]>250&&second.ReadResourceStats(stats)==Status::Ok&&stats.ResidentImages==6,
          "first World retirement leaves second World textures and snapshot valid");
    secondOwner.Retire();
    Check(second.Publish({})==Status::Ok&&second.Drain()==Status::Ok&&
          second.ReadResourceStats(stats)==Status::Ok&&stats.ResidentImages==0,"last World retires all material textures");
}

void SourceInspectionTests() {
    Asset asset; Owner owner; SceneRenderer scene(Context());
    SourceHandle source{};
    auto input = asset.View(1, true);
    Check(scene.Register(input, owner.Token, source) == Status::Ok, "inspection registers source");
    SourceInspectionRequest request{}; request.Source = source;
    SourceInspection output{};
    Check(scene.InspectSource(request, output) == Status::Ok && output.Source == source &&
        output.VertexCount == 3 && output.IndexCount == 3 && output.MaterialTotal == 1 &&
        output.Materials[0].Images[0].Bound && output.Materials[0].Images[0].Width == 1 &&
        !output.TargetPresent, "inspection copies resource metadata, not fabricated target state");
    auto snapshot = Snapshot(source);
    snapshot[0].Target = {42, (std::uint64_t{Context().World.Index} << 32) | Context().World.Generation};
    Check(scene.Publish(std::move(snapshot)) == Status::Ok, "inspection snapshot accepted");
    request.Target = {42, (std::uint64_t{Context().World.Index} << 32) | Context().World.Generation};
    Check(scene.InspectSource(request, output) == Status::Ok && output.TargetPresent &&
        output.AcceptedSnapshot == 1 && output.BoneCount == 0, "inspection identifies exact accepted target");
    request.Target.Low = 43;
    Check(scene.InspectSource(request, output) == Status::Ok && !output.TargetPresent,
        "other entity cannot inherit target readiness");
    const auto unchanged = output;
    for (unsigned field = 0; field < 3; ++field) {
        request.Source = source;
        if (field == 0) ++request.Source.CodeGeneration;
        else if (field == 1) ++request.Source.ModuleIndex;
        else ++request.Source.ModuleGeneration;
        Check(scene.InspectSource(request, output) == Status::Invalid &&
            std::memcmp(&unchanged, &output, sizeof(output)) == 0,
            "code and module identity cannot resolve another resident source");
    }
    request.Source = source;
    request.Source.WorldGeneration++;
    Check(scene.InspectSource(request, output) == Status::Invalid &&
        std::memcmp(&unchanged, &output, sizeof(output)) == 0, "wrong generation preserves output");
    request.Source = source; request.MaterialOffset = 2;
    Check(scene.InspectSource(request, output) == Status::Invalid &&
        std::memcmp(&unchanged, &output, sizeof(output)) == 0, "invalid page preserves output");
    request.MaterialOffset = 0;
    ++request.Target.High;
    Check(scene.InspectSource(request, output) == Status::Invalid &&
        std::memcmp(&unchanged, &output, sizeof(output)) == 0,
        "target from another World preserves output");
    --request.Target.High;
    const tye::abi::QuiesceTransactionHandle inspectionTransaction{91, 1};
    Check(scene.PrepareQuiesce(inspectionTransaction) &&
        scene.InspectSource(request, output) == Status::Busy &&
        std::memcmp(&unchanged, &output, sizeof(output)) == 0 &&
        scene.AbortQuiesce(inspectionTransaction),
        "inspection stops during quiesce without publishing stale data");
    {
        std::array<std::uint32_t, 30> indices{};
        std::array<DrawRange, 10> ranges{};
        std::array<MaterialBinding, 5> materials{};
        for (std::uint32_t i = 0; i < ranges.size(); ++i) {
            for (std::uint32_t j = 0; j < 3; ++j) indices[i*3+j] = j;
            ranges[i] = {i*3, 3, i%5};
        }
        auto paged = input; paged.Identity = 55; paged.Mesh.Identity = 56;
        paged.Mesh.Indices = indices.data(); paged.Mesh.IndexCount = indices.size();
        paged.Mesh.DrawRanges = ranges.data(); paged.Mesh.DrawRangeCount = ranges.size();
        paged.Materials = materials.data(); paged.MaterialCount = materials.size();
        paged.Images = nullptr; paged.ImageCount = 0;
        SourceHandle pageHandle{};
        Check(scene.Register(paged, owner.Token, pageHandle) == Status::Ok, "inspection page source accepted");
        SourceInspectionRequest page{}; page.Source = pageHandle; page.RangeOffset = 8; page.MaterialOffset = 4;
        SourceInspection result{};
        Check(scene.InspectSource(page, result) == Status::Ok && result.RangeTotal == 10 && result.RangeCount == 2 &&
            result.Ranges[0].FirstIndex == 24 && result.MaterialTotal == 5 && result.MaterialCount == 1 &&
            result.Materials[0].Index == 4, "inspection paginates fixed source slots without copying payload arrays");
    }
    SourceHandle next{}; input.Version = 2;
    Check(scene.Register(input, owner.Token, next) == Status::Ok &&
        scene.InspectSource(request, output) == Status::NotFound &&
        std::memcmp(&unchanged, &output, sizeof(output)) == 0, "superseded source cannot appear resident");
    request.Source = next; owner.Retire();
    Check(scene.InspectSource(request, output) == Status::NotFound,
        "retired source rejected even while old frames retain data");
}

void MaterialAssetInspectionTests() {
    Asset asset; Owner owner; SceneRenderer scene(Context());
    auto view=asset.View(1,true); SourceHandle source{};
    Check(scene.Register(view,owner.Token,source)==Status::Ok,"material query accepts sources without authored metadata");
    MaterialAssetInspectionRequest request{};
    std::snprintf(request.Asset.Source,sizeof(request.Asset.Source),"Materials/Shared.material#Material");
    MaterialAssetInspection output{}; output.SourceVersion=999;
    const auto empty=output;
    Check(scene.InspectMaterialAsset(request,output)==Status::NotFound &&
        std::memcmp(&empty,&output,sizeof(output))==0,"unmapped source does not invent an asset identity or overwrite output");
    MaterialAssetDescription description{};
    description.Asset=request.Asset;
    std::snprintf(description.Name,sizeof(description.Name),"Shared");
    std::snprintf(description.Shader.Source,sizeof(description.Shader.Source),"Shaders/Surface.shader#Shader");
    std::snprintf(description.Textures[0].Source,sizeof(description.Textures[0].Source),"Images/Color.png#Image");
    view.MaterialAssets=&description; view.MaterialAssetCount=2;
    SourceHandle rejected{};
    Check(scene.Register(view,owner.Token,rejected)==Status::Invalid && !rejected.Value,
        "material metadata must match the material extent");
    view.MaterialAssetCount=1;
    auto malformed=description; std::fill(std::begin(malformed.Name),std::end(malformed.Name),'a');
    view.MaterialAssets=&malformed;
    Check(scene.Register(view,owner.Token,rejected)==Status::Invalid,"unterminated owner metadata is rejected");
    view.MaterialAssets=&description; view.Version=2;
    Check(scene.Register(view,owner.Token,source)==Status::Ok,"registers explicit material address");
    std::snprintf(description.Name,sizeof(description.Name),"producer changed after registration");
    description.Textures[0]={};
    Check(scene.InspectMaterialAsset(request,output)==Status::Ok && output.Source==source &&
        output.ResourceNamespace==view.ResourceNamespace && output.SourceVersion==2 &&
        std::string_view(output.Material.Asset.Name)=="Shared" &&
        std::string_view(output.Material.Asset.Textures[0].Source)=="Images/Color.png#Image" &&
        output.Material.Images[0].Bound,"asset query owns copied metadata and current texture descriptors");
    request.ResourceNamespace=output.ResourceNamespace;
    SourceInspectionRequest sourceRequest{}; sourceRequest.Source=source; SourceInspection sourceOutput{};
    Check(scene.InspectSource(sourceRequest,sourceOutput)==Status::Ok &&
        std::string_view(sourceOutput.Materials[0].Asset.Asset.Source)==request.Asset.Source,
        "renderer slot and direct material navigation share the same owner identity");
    Check(scene.Register(view,owner.Token,rejected)==Status::Invalid,
        "same source revision cannot silently replace authored identity metadata");
    description=output.Material.Asset;
    MaterialOverride change{};change.Fields=static_cast<std::uint32_t>(OverrideField::Roughness);change.Parameters.Roughness=.1f;
    auto prepared=Snapshot(source);prepared[0].Overrides.push_back(change);
    Check(scene.Publish(std::move(prepared))==Status::Ok &&
        scene.InspectMaterialAsset(request,output)==Status::Ok && output.Material.Binding.Parameters.Roughness==asset.Material.Parameters.Roughness,
        "shared asset query never folds in a selected entity override");
    const auto accepted=output;
    auto otherContext=Context(); ++otherContext.World.Index; SceneRenderer otherWorld(otherContext);
    Check(otherWorld.InspectMaterialAsset(request,output)==Status::NotFound &&
        std::memcmp(&accepted,&output,sizeof(output))==0,"query cannot borrow another World's registered catalog");
    const tye::abi::QuiesceTransactionHandle transaction{92,1};
    Check(scene.PrepareQuiesce(transaction) && scene.InspectMaterialAsset(request,output)==Status::Busy &&
        std::memcmp(&accepted,&output,sizeof(output))==0 && scene.AbortQuiesce(transaction),
        "asset navigation respects quiesce and preserves the last copied result");
    auto invalid=request; invalid.StructSize=0;
    Check(scene.InspectMaterialAsset(invalid,output)==Status::Invalid &&
        std::memcmp(&accepted,&output,sizeof(output))==0,"invalid query extent leaves output untouched");
    invalid=request; std::snprintf(invalid.Asset.Source,sizeof(invalid.Asset.Source),"../outside.material#Material");
    Check(scene.InspectMaterialAsset(invalid,output)==Status::Invalid &&
        std::memcmp(&accepted,&output,sizeof(output))==0,"material catalog addresses reject traversal");
    {
        Owner aliasOwner;
        auto alias=view; ++alias.Identity; SourceHandle aliasHandle{};
        Check(scene.Register(alias,aliasOwner.Token,aliasHandle)==Status::Ok &&
            scene.InspectMaterialAsset(request,output)==Status::Ok,"same shared material on a different source is unambiguous");
        // Capture bytes after the preceding successful query. Its assignment
        // may change C++ struct padding even when all copied fields are equal.
        std::array<unsigned char,sizeof(output)> beforeConflict{};
        std::memcpy(beforeConflict.data(),&output,sizeof(output));
        auto conflict=description; std::snprintf(conflict.Name,sizeof(conflict.Name),"Conflicting owner");
        alias.MaterialAssets=&conflict; ++alias.Version;
        const auto registered=scene.Register(alias,aliasOwner.Token,aliasHandle);
        const auto queried=scene.InspectMaterialAsset(request,output);
        const auto unchanged=std::memcmp(beforeConflict.data(),&output,sizeof(output))==0;
        if(registered!=Status::Ok || queried!=Status::Invalid || !unchanged) {
            std::size_t offset=0;const auto* before=beforeConflict.data();
            const auto* after=reinterpret_cast<const unsigned char*>(&output);
            while(offset<sizeof(output) && before[offset]==after[offset])++offset;
            std::fprintf(stderr,"material conflict: registered=%u query=%u retained=%u first_byte=%zu\n",
                static_cast<unsigned>(registered),static_cast<unsigned>(queried),unchanged,offset);
        }
        Check(registered==Status::Ok && queried==Status::Invalid && unchanged,
            "inconsistent material owners are rejected rather than choosing the first");
        aliasOwner.Retire();
    }
    {
        Owner namespaceOwner;
        auto alias=view; ++alias.ResourceNamespace; SourceHandle aliasHandle{};
        Check(scene.Register(alias,namespaceOwner.Token,aliasHandle)==Status::Ok,"independent asset namespace accepted");
        auto discovery=request; discovery.ResourceNamespace=0;
        Check(scene.InspectMaterialAsset(discovery,output)==Status::Invalid &&
            scene.InspectMaterialAsset(request,output)==Status::Ok && output.ResourceNamespace==request.ResourceNamespace,
            "directory discovery rejects cross-namespace ambiguity while exact targets resolve");
        namespaceOwner.Retire();
    }
    ++view.Version; asset.Material.Parameters.Roughness=.3f;
    SourceHandle next{};
    Check(scene.Register(view,owner.Token,next)==Status::Ok && next!=source &&
        scene.InspectMaterialAsset(request,output)==Status::Ok && output.Source==next &&
        output.SourceVersion==view.Version && output.Material.Binding.Parameters.Roughness==.3f,
        "persistent material target follows the live replacement source without retaining its old slot handle");
    const auto latest=output; owner.Retire();
    Check(scene.InspectMaterialAsset(request,output)==Status::NotFound &&
        std::memcmp(&latest,&output,sizeof(output))==0,"retired producer cannot serve retained frame data as a live asset");
    {
        SceneRenderer budget(Context()); Owner budgetOwner;
        auto large=asset.View();
        large.Mesh.DrawRanges=asset.Ranges.data();
        large.Mesh.DrawRangeCount=static_cast<std::uint32_t>(asset.Ranges.size());
        std::vector<MaterialBinding> materials(MaxMaterials,asset.Material);
        std::vector<MaterialAssetDescription> descriptions(MaxMaterials,description);
        large.Materials=materials.data();large.MaterialCount=MaxMaterials;
        large.MaterialAssets=descriptions.data();large.MaterialAssetCount=MaxMaterials;
        SourceHandle first{},second{};
        Check(budget.Register(large,budgetOwner.Token,first)==Status::Ok,"bounded material metadata allocation accepted");
        ++large.Identity;
        Check(budget.Register(large,budgetOwner.Token,second)==Status::Busy && !second.Value &&
            budget.InspectMaterialAsset(request,output)==Status::Ok && output.Source==first,
            "metadata budget rejects excess registration without losing the accepted catalog");
    }
}

void SourcePreviewTests() {
    Owner owner;
    const auto scope=Context();
    auto scene=std::make_shared<SceneRenderer>(scope);
    RenderDispatchService dispatch({scope.Owner,scope.CodeGeneration});
    RenderDispatchToken token{};
    Check(dispatch.Register({scope.Owner,scope.CodeGeneration},scope.World,scene,token)==Status::Ok,"register preview dispatch");
    Asset asset;
    asset.Material.Shader=BuiltinShader::Unlit;
    // A white vertex and red actual material/texture make channel assertions
    // independent of neutral studio lighting or mesh topology.
    for(auto& vertex:asset.Vertices){vertex.Red=vertex.Green=vertex.Blue=1;}
    asset.Pixels={255,0,0,255};
    SourceHandle source{};
    Check(scene->Register(asset.View(1,true),owner.Token,source)==Status::Ok &&
          scene->Publish(Snapshot(source))==Status::Ok,"preview real resident mesh and material");
    std::array<std::uint8_t,64*64*4> pixels{},worldBefore{},worldAfter{};
    ImageReadback image{sizeof(image),64,64,256,pixels.data(),pixels.size()};
    ImageReadback before{sizeof(before),64,64,256,worldBefore.data(),worldBefore.size()};
    ImageReadback after{sizeof(after),64,64,256,worldAfter.data(),worldAfter.size()};
    ForwardGraph graph(true);DirectionalShadow disabledShadow{};disabledShadow.Enabled=0;
    Check(scene->PublishGpuGraph(graph.View(true))==Status::Ok && scene->PublishShadow(1,disabledShadow)==Status::Ok,"preview uses live graph with neutral shadow state");
    Check(scene->Capture(1,before)==Status::Ok,"capture World before asset preview");
    SourcePreviewRequest request{source,SourcePreviewKind::Mesh,0};
    Check(dispatch.SourcePreview(request,nullptr)==Status::Ok && dispatch.SourcePreview(request,&image)==Status::Ok,"capture exact mesh through dispatch");
    const auto colored=[](const auto& bytes){unsigned count=0;for(std::size_t i=0;i<bytes.size();i+=4)if(bytes[i]>120 && bytes[i+1]<40 && bytes[i+2]<40 && bytes[i+3]==255)++count;return count;};
    Check(colored(pixels)>100,"mesh thumbnail uses actual resident material pixels");
    const auto meshPixels=pixels;
    request.Orientation={0,0,.7071067812f,.7071067812f};
    Check(dispatch.SourcePreview(request,&image)==Status::Ok && colored(pixels)>100 && pixels!=meshPixels,"owner-provided preview basis changes orientation while retaining framing");
    request.Orientation={0,0,0,1};
    request.Kind=SourcePreviewKind::Material;
    const auto materialStatus=dispatch.SourcePreview(request,&image);
    std::fprintf(stderr,"preview material status=%u colored=%u mesh=%u different=%d\n",unsigned(materialStatus),colored(pixels),colored(meshPixels),pixels!=meshPixels);
    Check(materialStatus==Status::Ok && colored(pixels)>300 && pixels!=meshPixels,"sphere preview renders actual material on a distinct geometry");
    Check(scene->Capture(1,after)==Status::Ok && worldBefore==worldAfter,"asset preview preserves World snapshot camera and lighting");
    const auto rejected=[&](SourcePreviewRequest bad){pixels.fill(0xcc);return dispatch.SourcePreview(bad,&image)!=Status::Ok && std::all_of(pixels.begin(),pixels.end(),[](auto v){return v==0xcc;});};
    auto stale=request;stale.Orientation={0,0,0,0};Check(rejected(stale) && dispatch.SourcePreview(stale,nullptr)==Status::Invalid,"invalid basis leaves capture and validation unavailable");
    stale=request; ++stale.Source.CodeGeneration;Check(rejected(stale),"wrong code generation preserves output");
    stale=request;++stale.Source.WorldGeneration;Check(rejected(stale),"wrong World generation preserves output");
    stale=request;++stale.Source.ModuleGeneration;Check(rejected(stale),"wrong module generation preserves output");
    stale=request;stale.MaterialIndex=1;Check(rejected(stale),"invalid material index preserves output");
    image.Width=257;pixels.fill(0xcc);Check(dispatch.SourcePreview(request,&image)==Status::Invalid && pixels[0]==0xcc,"preview size is bounded");image.Width=64;
    SourceHandle newer{};Check(scene->Register(asset.View(2,true),owner.Token,newer)==Status::Ok &&
        dispatch.SourcePreview(request,nullptr)==Status::NotFound && rejected(request),"superseded preview invalidates cached identity");
    request.Source=newer;Check(dispatch.SourcePreview(request,&image)==Status::Ok,"replacement revision renders");
    std::array<SkinInfluence,3> influences{};for(auto& influence:influences)influence.Weight[0]=1;
    auto skin=asset.View(3,true);skin.Mesh.JointCount=1;skin.Mesh.Influences=influences.data();
    Check(scene->Register(skin,owner.Token,newer)==Status::Ok,"register fully weighted thumbnail geometry");
    request.Source=newer;request.Kind=SourcePreviewKind::Mesh;
    Check(dispatch.SourcePreview(request,&image)==Status::Ok && colored(pixels)>100,"skinned thumbnail frames all weighted rest vertices");
    std::array<Vertex,4> withUnused{asset.Vertices[0],asset.Vertices[1],asset.Vertices[2],asset.Vertices[0]};
    withUnused[3].PositionX=100000;
    auto unused=asset.View(4,true);unused.Mesh.Vertices=withUnused.data();unused.Mesh.VertexCount=withUnused.size();
    Check(scene->Register(unused,owner.Token,newer)==Status::Ok,"register unused import outlier");
    request.Source=newer;
    Check(dispatch.SourcePreview(request,&image)==Status::Ok && colored(pixels)>100,"unreferenced import vertex does not shrink thumbnail");
    const std::array<std::uint32_t,6> outsideIndices{0,1,2,1,2,3};
    auto outside=unused;outside.Version=5;outside.Mesh.Version=5;
    outside.Mesh.Indices=outsideIndices.data();outside.Mesh.IndexCount=outsideIndices.size();
    SourceHandle ignored{};const auto accepted=request.Source;
    Check(scene->Register(outside,owner.Token,ignored)==Status::Invalid &&
          dispatch.SourcePreview(request,&image)==Status::Ok && request.Source==accepted && colored(pixels)>100,
          "indexed geometry outside draw ranges is rejected without replacing the accepted preview");
    const tye::abi::QuiesceTransactionHandle transaction{88,1};
    Check(scene->PrepareQuiesce(transaction) && rejected(request) && scene->AbortQuiesce(transaction),"preview retires GPU work and respects quiesce");
    owner.Retire();Check(dispatch.SourcePreview(request,nullptr)==Status::NotFound && rejected(request),"retired owner invalidates previews");
    dispatch.Unregister(token);Check(dispatch.SourcePreview(request,nullptr)==Status::NotFound,"unregistered scene cannot validate cached preview");
}

int Run() {
#ifdef __OBJC__
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    if (!device) {
        std::fprintf(stderr, "SKIP: no Metal device for SceneRenderer tests\n");
        return 77;
    }
    [device release];
#endif
    {
        tye::render::metal::Renderer deviceProbe;
        Frame frame{};
        frame.Target = Target();
        Ticket ticket{};
        const auto status = deviceProbe.Submit(frame, ticket);
        Check(status == Status::Ok && deviceProbe.Drain() == Status::Ok,
              "Metal scene test device probe");
    }
    EditorViewRestrictionAndPickingTests();
    PreparedImageReadbackTests();
    MaterialAssetInspectionTests();
    SourcePreviewTests();
    CameraImageAspectTests();
    OrderedViewPipelineTests();
    ViewEffectTimeTests();
    HdrHistoryTests();
    PlanarReflectionTests();
    ShadowVisibilityCacheTests();
    ComputeBufferTests();
    PassTriggerTests();
    NativePassTests();
    if (const auto* artifact = std::getenv("TYE_TEST_RENDER_HLSL_ARTIFACT"))
        OfflineHlslTests(artifact);
    MeshGraphBlendTests();
    MeshVertexDeformationTests();
    MeshMaterialRoutingTests();
    CoastPostTests();
    LightingAndSkyTests();
    SourceAndRollbackTests();
    RevisionAndAutomaticRetirementTests();
    FullSourceCapacityTests();
    ScopeAndQuiesceTests();
    PreparedSourceAuthorTests();
    SharedCacheReferenceTests();
    IndependentViewTests();
    StaticCullingTests();
    if (std::getenv("TYE_TEST_STAGE2_CULL_LOAD")) StaticCullingLoadTests();
    SkinnedCullingBypassTests();
    ModeOwnershipTests();
    DispatchIdentityTests();
    MultiWorldResourceAndBatchTests();
    ImageCacheContentTests();
    MaterialSnapshotTests();
    SourceInspectionTests();
    std::puts("stage2 Render scene lifecycle passed");
    return 0;
}

int main() {
#ifdef __OBJC__
    @autoreleasepool { return Run(); }
#else
    return Run();
#endif
}
