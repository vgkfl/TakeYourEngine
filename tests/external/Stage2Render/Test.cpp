#include <Render/Metal/base/PassGraph.hpp>
#include <Render/Metal/control/MetalRenderer.hpp>

#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>

namespace {

static_assert(sizeof(tye::render::Vertex) == 64); // v16 includes tangent space.

void Check(bool condition, const char* message) {
    if (!condition) { std::fprintf(stderr, "%s\n", message); std::abort(); }
}

void GraphTests() {
    using namespace tye::render::metal;
    std::vector<PassId> order;
    PassGraph good;
    Check(good.Add(Pass{.Id = 1, .Writes = {7}}), "add clear");
    Check(good.Add(Pass{.Id = 2, .Reads = {7}, .Writes = {7}, .DependsOn = {1}}),
          "add draw");
    Check(good.Add(Pass{.Id = 3, .Reads = {7}, .DependsOn = {2}}), "add present");
    Check(good.Compile(order) && order == std::vector<PassId>{1, 2, 3},
          "ordered passes");

    PassGraph noWriter;
    Check(noWriter.Add(Pass{.Id = 1, .Reads = {7}}), "add orphan read");
    Check(!noWriter.Compile(order), "read before write must fail");
    PassGraph noEdge;
    Check(noEdge.Add(Pass{.Id = 1, .Writes = {7}}), "add writer");
    Check(noEdge.Add(Pass{.Id = 2, .Reads = {7}}), "add reader");
    Check(!noEdge.Compile(order), "incidental pass order must fail");
    PassGraph cycle;
    Check(cycle.Add(Pass{.Id = 1, .Writes = {7}, .DependsOn = {2}}), "cycle a");
    Check(cycle.Add(Pass{.Id = 2, .Reads = {7}, .DependsOn = {1}}), "cycle b");
    Check(!cycle.Compile(order), "cycle must fail");
    PassGraph parallelWriters;
    Check(parallelWriters.Add(Pass{.Id = 1, .Writes = {7}}), "first writer");
    Check(parallelWriters.Add(Pass{.Id = 2, .Writes = {7}}), "second writer");
    Check(!parallelWriters.Compile(order), "unordered writers must fail");
    PassGraph missingDependency;
    Check(missingDependency.Add(Pass{.Id = 1, .DependsOn = {99}}),
          "unknown predecessor");
    Check(!missingDependency.Compile(order), "missing predecessor must fail");
}

#ifndef TYE_RENDER_GRAPH_ONLY
void MetalTests() {
    using namespace tye::render;
    using namespace tye::render::metal;
    Renderer renderer;
    std::array<Vertex, 4> vertices{{
        {-0.8f, -0.8f, 0.5f, 1, 0, 0, 1},
        { 0.8f, -0.8f, 0.5f, 1, 0, 0, 1},
        { 0.8f,  0.8f, 0.5f, 1, 0, 0, 1},
        {-0.8f,  0.8f, 0.5f, 1, 0, 0, 1},
    }};
    std::array<std::uint32_t, 6> indices{{0, 1, 2, 0, 2, 3}};
    MeshView mesh;
    mesh.Identity = 23;
    mesh.Version = 1;
    mesh.Vertices = vertices.data();
    mesh.VertexCount = vertices.size();
    mesh.Indices = indices.data();
    mesh.IndexCount = indices.size();
    Frame frame;
    frame.Target.Identity = 17;
    frame.Target.Version = 1;
    frame.Target.Width = 64;
    frame.Target.Height = 64;
    frame.ClearGreen = 0.5f;
    frame.ClearBlue = 0.25f;
    frame.Geometry = &mesh;

    Ticket ticket;
    auto invalid = mesh;
    invalid.Identity = 0;
    frame.Geometry = &invalid;
    Check(renderer.Submit(frame, ticket) == Status::Invalid,
          "geometry identity is required");
    invalid = mesh;
    invalid.VertexCount = MaxGeometryBytes;
    frame.Geometry = &invalid;
    Check(renderer.Submit(frame, ticket) == Status::Invalid,
          "geometry copy budget is bounded before reading vertices");
    invalid = mesh;
    invalid.IndexCount = 5;
    frame.Geometry = &invalid;
    Check(renderer.Submit(frame, ticket) == Status::Invalid,
          "incomplete triangle rejected");
    indices[0] = vertices.size();
    frame.Geometry = &mesh;
    Check(renderer.Submit(frame, ticket) == Status::Invalid,
          "out-of-range index rejected");
    indices[0] = 0;
    invalid = mesh;
    invalid.ClipFromLocal[0] = __builtin_nanf("");
    frame.Geometry = &invalid;
    Check(renderer.Submit(frame, ticket) == Status::Invalid,
          "nonfinite transform rejected");
    frame.Geometry = &mesh;
    const auto submitted = renderer.Submit(frame, ticket);
    if (submitted != Status::Ok)
        std::fprintf(stderr, "Submit status=%u\n", static_cast<unsigned>(submitted));
    Check(submitted == Status::Ok && ticket.Sequence, "Metal frame submit");
    // The submitted frame must not keep borrowing caller-owned geometry.
    for (auto& vertex : vertices) vertex.Red = 0;
    indices.fill(3);
    Ticket rejected;
    Check(renderer.Submit(frame, rejected) == Status::Invalid && !rejected.Sequence,
          "occupied first slot does not bypass stale version rejection");
    Frame secondFrame = frame;
    secondFrame.Geometry = nullptr;
    secondFrame.Target.Version = 2;
    secondFrame.ClearRed = 0.75f;
    Ticket secondTicket;
    Check(renderer.Submit(secondFrame, secondTicket) == Status::Ok &&
          secondTicket.Sequence == ticket.Sequence + 1,
          "second frame admitted while first ticket remains owned");
    secondFrame.Target.Version = 3;
    Check(renderer.Submit(secondFrame, rejected) == Status::Busy && !rejected.Sequence,
          "two owned frame slots enforce bounded admission");
    Completion result;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < deadline) {
        Check(renderer.Poll(ticket, result) == Status::Ok, "Metal poll");
        if (result.State != CompletionState::Pending) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (result.State == CompletionState::Pending) {
        std::fprintf(stderr, "Metal did not complete in three seconds\n");
        std::_Exit(3); // Keep the in-flight GPU allocation alive on timeout.
    }
    Check(result.State == CompletionState::Complete && result.PixelsValid,
          "Metal completion and readback");
    Check(result.CornerRgba[0] == 0 && result.CornerRgba[1] >= 125 &&
          result.CornerRgba[1] <= 130 && result.CornerRgba[2] >= 61 &&
          result.CornerRgba[2] <= 66 && result.CornerRgba[3] == 255,
          "clear pixel");
    Check(result.CenterRgba[0] >= 250 && result.CenterRgba[1] <= 5 &&
          result.CenterRgba[2] <= 5 && result.CenterRgba[3] == 255,
          "triangle center pixel");
    Check(renderer.Release(ticket) == Status::Ok &&
          renderer.Poll(ticket, result) == Status::NotFound,
          "first GPU ticket retires independently");
    Check(renderer.Wait(secondTicket) == Status::Ok &&
          renderer.Poll(secondTicket, result) == Status::Ok &&
          result.State == CompletionState::Complete && result.PixelsValid &&
          result.CenterRgba[0] >= 189 && result.CenterRgba[0] <= 193,
          "second slot retains its own clear image after first slot retirement");
    Check(renderer.Release(secondTicket) == Status::Ok && renderer.CanRetire() &&
          renderer.Wait(secondTicket) == Status::NotFound,
          "both GPU slots retire and released tickets cannot be waited");
    for (auto& vertex : vertices) vertex.Red = 1;
    indices = {{0, 1, 2, 0, 2, 3}};
    Check(renderer.Submit(frame, rejected) == Status::Invalid,
          "stale surface version rejection");
    frame.Target.Version = 3;
    mesh.Version = 2;
    mesh.ClipFromLocal[12] = 1.7f;
    Check(renderer.Submit(frame, ticket) == Status::Ok, "new surface version");
    while (std::chrono::steady_clock::now() < deadline + std::chrono::seconds(3)) {
        Check(renderer.Poll(ticket, result) == Status::Ok, "second poll");
        if (result.State != CompletionState::Pending) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    Check(result.State == CompletionState::Complete && result.PixelsValid,
          "second completion");
    Check(result.CenterRgba[0] == 0 && result.CenterRgba[1] >= 125 &&
          result.CenterRgba[1] <= 130 && result.CenterRgba[2] >= 61 &&
          result.CenterRgba[2] <= 66,
          "local-to-clip transform moves indexed mesh away from center");
    Check(renderer.CanRetire(), "quiesce can observe a completed frame");
    Check(renderer.Poll(ticket, result) == Status::Ok &&
          result.State == CompletionState::Complete,
          "aborted quiesce preserves the completed ticket");
    Check(renderer.Release(ticket) == Status::Ok,
          "completed ticket remains releasable after aborted quiesce");

    const std::array<Vertex, 6> overlapping{{
        {-0.8f, -0.8f, 0.8f, 1, 0, 0, 1},
        { 0.8f, -0.8f, 0.8f, 1, 0, 0, 1},
        { 0.0f,  0.8f, 0.8f, 1, 0, 0, 1},
        {-0.8f, -0.8f, 0.2f, 0, 1, 0, 1},
        { 0.8f, -0.8f, 0.2f, 0, 1, 0, 1},
        { 0.0f,  0.8f, 0.2f, 0, 1, 0, 1},
    }};
    std::array<std::uint32_t, 6> overlappingIndices{{0, 1, 2, 3, 4, 5}};
    mesh.Vertices = overlapping.data();
    mesh.VertexCount = overlapping.size();
    mesh.Indices = overlappingIndices.data();
    mesh.IndexCount = overlappingIndices.size();
    mesh.ClipFromLocal[12] = 0;
    for (unsigned order = 0; order != 2; ++order) {
        if (order) overlappingIndices = {{3, 4, 5, 0, 1, 2}};
        frame.Target.Version++;
        mesh.Version++;
        Check(renderer.Submit(frame, ticket) == Status::Ok,
              "overlapping indexed triangles submit");
        const auto depthDeadline = std::chrono::steady_clock::now() +
                                   std::chrono::seconds(3);
        do {
            Check(renderer.Poll(ticket, result) == Status::Ok,
                  "overlapping indexed triangles poll");
            if (result.State != CompletionState::Pending) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } while (std::chrono::steady_clock::now() < depthDeadline);
        Check(result.State == CompletionState::Complete && result.PixelsValid,
              "overlapping indexed triangles complete");
        Check(result.CenterRgba[0] <= 5 && result.CenterRgba[1] >= 250 &&
              result.CenterRgba[2] <= 5 && result.CenterRgba[3] == 255,
              "nearest triangle wins regardless of submission order");
        Check(renderer.Release(ticket) == Status::Ok && renderer.CanRetire(),
              "depth attachment retires with its frame");
    }
    for (unsigned step = 0; step != 3; ++step) {
        frame.Target.Width = step == 2 ? 64 : 96;
        frame.Target.Height = step == 2 ? 64 : 48;
        frame.Geometry = step == 1 ? nullptr : &mesh;
        frame.Target.Version++;
        mesh.Version++;
        Check(renderer.Submit(frame, ticket) == Status::Ok,
              "resized or clear-only frame submit");
        const auto resizedDeadline = std::chrono::steady_clock::now() +
                                     std::chrono::seconds(3);
        do {
            Check(renderer.Poll(ticket, result) == Status::Ok,
                  "resized or clear-only frame poll");
            if (result.State != CompletionState::Pending) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } while (std::chrono::steady_clock::now() < resizedDeadline);
        Check(result.State == CompletionState::Complete && result.PixelsValid,
              "resized or clear-only frame complete");
        Check(result.CenterRgba[0] <= 5 && result.CenterRgba[2] <= 66 &&
              (step == 1 ? result.CenterRgba[1] >= 125 && result.CenterRgba[1] <= 130
                         : result.CenterRgba[1] >= 250),
              "resized depth and clear-only frame preserve expected pixels");
        Check(renderer.Release(ticket) == Status::Ok,
              "resized or clear-only frame retirement");
    }
}

void TexturedMaterialTests() {
    using namespace tye::render;
    using namespace tye::render::metal;
    Renderer renderer;
    std::array<std::uint8_t, 16> red{};
    std::array<std::uint8_t, 16> green{};
    for (unsigned i = 0; i < 4; ++i) {
        red[i * 4] = 128;
        green[i * 4 + 1] = 255;
        red[i * 4 + 3] = green[i * 4 + 3] = 255;
    }
    ImageView image;
    image.Identity = 11;
    image.Version = 1;
    image.Width = image.Height = 2;
    image.RowBytes = 8;
    image.Pixels = red.data();
    ImageHandle redHandle;
    auto invalidImage = image;
    invalidImage.RowBytes = 7;
    Check(renderer.UploadImage(invalidImage, redHandle) == Status::Invalid &&
          !redHandle.Value, "undersized image row rejected");
    invalidImage = image;
    invalidImage.Width = invalidImage.Height = 16384;
    invalidImage.RowBytes = 65536;
    Check(renderer.UploadImage(invalidImage, redHandle) == Status::Invalid,
          "over-budget image rejected before reading pixels");
    Check(renderer.UploadImage(image, redHandle) == Status::Ok && redHandle.Value,
          "red image uploaded");
    ImageHandle duplicate;
    Check(renderer.UploadImage(image, duplicate) == Status::Invalid &&
          !duplicate.Value, "duplicate image revision rejected");
    image.Identity = 12;
    image.Pixels = green.data();
    ImageHandle greenHandle;
    Check(renderer.UploadImage(image, greenHandle) == Status::Ok &&
          greenHandle.Value != redHandle.Value, "green image uploaded");
    image.Identity = 11;
    image.Version = 2;
    ImageHandle nextRevision;
    Check(renderer.UploadImage(image, nextRevision) == Status::Ok &&
          nextRevision.Value != redHandle.Value,
          "new source revision gets an independent image handle");
    red.fill(0);
    green.fill(0);

    std::array<Vertex, 8> vertices{{
        {-1, -1, 0.5f, 1, 1, 1, 1, 0.5f, 0.5f},
        { 0, -1, 0.5f, 1, 1, 1, 1, 0.5f, 0.5f},
        { 0,  1, 0.5f, 1, 1, 1, 1, 0.5f, 0.5f},
        {-1,  1, 0.5f, 1, 1, 1, 1, 0.5f, 0.5f},
        { 0, -1, 0.5f, 1, 1, 1, 1, 0.5f, 0.5f},
        { 1, -1, 0.5f, 1, 1, 1, 1, 0.5f, 0.5f},
        { 1,  1, 0.5f, 1, 1, 1, 1, 0.5f, 0.5f},
        { 0,  1, 0.5f, 1, 1, 1, 1, 0.5f, 0.5f},
    }};
    std::array<std::uint32_t, 12> indices{{0, 1, 2, 0, 2, 3,
                                           4, 5, 6, 4, 6, 7}};
    std::array<DrawRange, 2> ranges{{{0, 6, 0}, {6, 6, 1}}};
    std::array<MaterialBinding, 2> materials{{{redHandle}, {greenHandle}}};
    MeshView mesh;
    mesh.Identity = 20;
    mesh.Version = 1;
    mesh.Vertices = vertices.data();
    mesh.VertexCount = vertices.size();
    mesh.Indices = indices.data();
    mesh.IndexCount = indices.size();
    mesh.DrawRanges = ranges.data();
    mesh.DrawRangeCount = ranges.size();
    mesh.Materials = materials.data();
    mesh.MaterialCount = materials.size();
    Frame frame;
    frame.Target.Identity = 21;
    frame.Target.Version = 1;
    frame.Target.Width = frame.Target.Height = 64;
    frame.Geometry = &mesh;
    Ticket ticket;
    ranges[1].FirstIndex = 3;
    Check(renderer.Submit(frame, ticket) == Status::Invalid,
          "noncontiguous draw ranges rejected");
    ranges[1].FirstIndex = 6;
    materials[1].BaseColorImage.Value = 999999;
    Check(renderer.Submit(frame, ticket) == Status::Invalid,
          "unknown material image rejected");
    materials[1].BaseColorImage = greenHandle;
    materials[1].Parameters.BaseColorFactor[1] = __builtin_nanf("");
    Check(renderer.Submit(frame, ticket) == Status::Invalid,
          "nonfinite material factor rejected");
    materials[1].Parameters.BaseColorFactor[1] = 0.5f;
    vertices[0].TexCoordU = __builtin_nanf("");
    Check(renderer.Submit(frame, ticket) == Status::Invalid,
          "nonfinite UV rejected");
    vertices[0].TexCoordU = 0.5f;
    Check(renderer.Submit(frame, ticket) == Status::Ok && ticket.Sequence,
          "two textured material ranges submitted");
    Check(renderer.ReleaseImage(redHandle) == Status::Busy &&
          renderer.ReleaseImage(greenHandle) == Status::Busy,
          "submitted frame pins both images");
    Check(renderer.ReleaseImage(nextRevision) == Status::Ok,
          "an unreferenced revision can retire during another frame");
    Completion completion;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    do {
        Check(renderer.Poll(ticket, completion) == Status::Ok, "texture frame poll");
        if (completion.State != CompletionState::Pending) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (std::chrono::steady_clock::now() < deadline);
    Check(completion.State == CompletionState::Complete && completion.PixelsValid,
          "texture frame completed");
    Check(completion.CornerRgba[0] >= 126 && completion.CornerRgba[0] <= 130 &&
          completion.CornerRgba[1] <= 5 &&
          completion.CenterRgba[0] <= 5 &&
          completion.CenterRgba[1] >= 184 && completion.CenterRgba[1] <= 192,
          "draw ranges apply independent images and linear material factors");
    Check(renderer.ReleaseImage(redHandle) == Status::Busy,
          "completed but unretired frame still pins image");
    Check(renderer.Release(ticket) == Status::Ok && renderer.CanRetire(),
          "texture frame retirement");
    Check(renderer.ReleaseImage(redHandle) == Status::Ok &&
          renderer.ReleaseImage(greenHandle) == Status::Ok &&
          renderer.ReleaseImage(redHandle) == Status::NotFound,
          "images release exactly once after ticket retirement");
}

void AlphaCutoutTests() {
    using namespace tye::render;
    using namespace tye::render::metal;
    Renderer renderer;
    std::array<std::uint8_t, 16> foreground{};
    std::array<std::uint8_t, 16> background{};
    for (unsigned pixel = 0; pixel < 4; ++pixel) {
        foreground[pixel * 4] = 255;
        background[pixel * 4 + 1] = 255;
        background[pixel * 4 + 3] = 255;
    }
    ImageView image;
    image.Identity = 31;
    image.Version = 1;
    image.Width = image.Height = 2;
    image.RowBytes = 8;
    image.Pixels = foreground.data();
    ImageHandle transparent;
    Check(renderer.UploadImage(image, transparent) == Status::Ok,
          "transparent foreground image uploaded");
    image.Identity = 32;
    image.Pixels = background.data();
    ImageHandle opaqueBackground;
    Check(renderer.UploadImage(image, opaqueBackground) == Status::Ok,
          "opaque background image uploaded");

    std::array<Vertex, 6> vertices{{
        {-0.8f, -0.8f, 0.2f, 1, 1, 1, 1, 0.5f, 0.5f},
        { 0.8f, -0.8f, 0.2f, 1, 1, 1, 1, 0.5f, 0.5f},
        { 0.0f,  0.8f, 0.2f, 1, 1, 1, 1, 0.5f, 0.5f},
        {-0.8f, -0.8f, 0.8f, 1, 1, 1, 1, 0.5f, 0.5f},
        { 0.8f, -0.8f, 0.8f, 1, 1, 1, 1, 0.5f, 0.5f},
        { 0.0f,  0.8f, 0.8f, 1, 1, 1, 1, 0.5f, 0.5f},
    }};
    std::array<std::uint32_t, 6> indices{{0, 1, 2, 3, 4, 5}};
    std::array<DrawRange, 2> ranges{{{0, 3, 0}, {3, 3, 1}}};
    std::array<MaterialBinding, 2> materials{{{transparent}, {opaqueBackground}}};
    materials[0].Alpha=AlphaMode::Clip;
    MeshView mesh;
    mesh.Identity = 33;
    mesh.Version = 1;
    mesh.Vertices = vertices.data();
    mesh.VertexCount = vertices.size();
    mesh.Indices = indices.data();
    mesh.IndexCount = indices.size();
    mesh.DrawRanges = ranges.data();
    mesh.DrawRangeCount = ranges.size();
    mesh.Materials = materials.data();
    mesh.MaterialCount = materials.size();
    Frame frame;
    frame.Target.Identity = 34;
    frame.Target.Version = 1;
    frame.Target.Width = frame.Target.Height = 64;
    frame.Geometry = &mesh;

    auto checkCenter = [&](bool foregroundVisible) {
        Ticket ticket;
        Check(renderer.Submit(frame, ticket) == Status::Ok,
              "alpha cutout frame submitted");
        Completion completion;
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::seconds(3);
        do {
            Check(renderer.Poll(ticket, completion) == Status::Ok,
                  "alpha cutout frame polled");
            if (completion.State != CompletionState::Pending) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } while (std::chrono::steady_clock::now() < deadline);
        Check(completion.State == CompletionState::Complete &&
              completion.PixelsValid, "alpha cutout frame completed");
        Check((foregroundVisible
                   ? completion.CenterRgba[0] >= 250 &&
                         completion.CenterRgba[1] <= 5
                   : completion.CenterRgba[0] <= 5 &&
                         completion.CenterRgba[1] >= 250),
              "transparent foreground must not occlude opaque background");
        Check(renderer.Release(ticket) == Status::Ok,
              "alpha cutout frame retired");
    };
    checkCenter(false);

    foreground.fill(0);
    for (unsigned pixel = 0; pixel < 4; ++pixel) {
        foreground[pixel * 4] = 255;
        foreground[pixel * 4 + 3] = 255;
    }
    image.Identity = 31;
    image.Version = 2;
    image.Pixels = foreground.data();
    ImageHandle opaqueForeground;
    Check(renderer.UploadImage(image, opaqueForeground) == Status::Ok,
          "opaque foreground revision uploaded");
    materials[0].BaseColorImage = opaqueForeground;
    materials[0].Parameters.BaseColorFactor[3] = 0;
    ++mesh.Version;
    ++frame.Target.Version;
    checkCenter(false);
    materials[0].Parameters.BaseColorFactor[3] = 1;
    ++mesh.Version;
    ++frame.Target.Version;
    checkCenter(true);
    Check(renderer.ReleaseImage(transparent) == Status::Ok &&
          renderer.ReleaseImage(opaqueForeground) == Status::Ok &&
          renderer.ReleaseImage(opaqueBackground) == Status::Ok &&
          renderer.CanRetire(), "alpha cutout images retired");
}

void UvOrientationTests() {
    using namespace tye::render;
    using namespace tye::render::metal;
    Renderer renderer;
    constexpr std::array<std::uint8_t, 16> topDown{
        255, 0, 0, 255, 0, 255, 0, 255,
        0, 0, 255, 255, 255, 255, 0, 255,
    };
    ImageView image;
    image.Identity = 41;
    image.Version = 1;
    image.Width = image.Height = 2;
    image.RowBytes = 8;
    image.Pixels = topDown.data();
    ImageHandle handle;
    Check(renderer.UploadImage(image, handle) == Status::Ok,
          "directional image uploaded");
    std::array<Vertex, 3> vertices{{
        {-0.8f, -0.8f, 0.5f, 1, 1, 1, 1},
        { 0.8f, -0.8f, 0.5f, 1, 1, 1, 1},
        { 0.0f,  0.8f, 0.5f, 1, 1, 1, 1},
    }};
    std::array<std::uint32_t, 3> indices{{0, 1, 2}};
    std::array<DrawRange, 1> ranges{{{0, 3, 0}}};
    std::array<MaterialBinding, 1> materials{{{handle}}};
    MeshView mesh;
    mesh.Identity = 42;
    mesh.Version = 1;
    mesh.Vertices = vertices.data();
    mesh.VertexCount = vertices.size();
    mesh.Indices = indices.data();
    mesh.IndexCount = indices.size();
    mesh.DrawRanges = ranges.data();
    mesh.DrawRangeCount = ranges.size();
    mesh.Materials = materials.data();
    mesh.MaterialCount = materials.size();
    Frame frame;
    frame.Target.Identity = 43;
    frame.Target.Version = 1;
    frame.Target.Width = frame.Target.Height = 64;
    frame.Geometry = &mesh;

    constexpr std::array samples{
        std::array<float, 2>{0.25f, 0.75f},
        std::array<float, 2>{0.75f, 0.75f},
        std::array<float, 2>{0.25f, 0.25f},
        std::array<float, 2>{0.75f, 0.25f},
    };
    constexpr std::array expected{
        std::array<std::uint8_t, 3>{255, 0, 0},
        std::array<std::uint8_t, 3>{0, 255, 0},
        std::array<std::uint8_t, 3>{0, 0, 255},
        std::array<std::uint8_t, 3>{255, 255, 0},
    };
    for (std::size_t sample = 0; sample < samples.size(); ++sample) {
        for (auto& vertex : vertices) {
            vertex.TexCoordU = samples[sample][0];
            vertex.TexCoordV = samples[sample][1];
        }
        Ticket ticket;
        Check(renderer.Submit(frame, ticket) == Status::Ok,
              "directional UV frame submitted");
        Completion completion;
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::seconds(3);
        do {
            Check(renderer.Poll(ticket, completion) == Status::Ok,
                  "directional UV frame polled");
            if (completion.State != CompletionState::Pending) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } while (std::chrono::steady_clock::now() < deadline);
        Check(completion.State == CompletionState::Complete &&
              completion.PixelsValid,
              "directional UV frame completed");
        for (std::size_t channel = 0; channel < 3; ++channel)
            Check(completion.CenterRgba[channel] == expected[sample][channel],
                  "FBX UV did not sample the expected top-down image corner");
        Check(renderer.Release(ticket) == Status::Ok,
              "directional UV frame retired");
        ++frame.Target.Version;
        ++mesh.Version;
    }
    Check(renderer.ReleaseImage(handle) == Status::Ok && renderer.CanRetire(),
          "directional image retired");
}

void ResidentMeshTests() {
    using namespace tye::render;
    using namespace tye::render::metal;
    Renderer renderer;
    const std::array<Vertex, 4> vertices{{
        {-0.5f, -0.5f, 0.5f, 1, 0, 0, 1},
        { 0.5f, -0.5f, 0.5f, 1, 0, 0, 1},
        { 0.5f,  0.5f, 0.5f, 1, 0, 0, 1},
        {-0.5f,  0.5f, 0.5f, 1, 0, 0, 1},
    }};
    const std::array<std::uint32_t, 6> indices{{0, 1, 2, 0, 2, 3}};
    const std::array<DrawRange, 1> ranges{{{0, 6, 0}}};
    ResidentMeshView mesh;
    mesh.Identity = 101;
    mesh.Version = 1;
    mesh.Vertices = vertices.data();
    mesh.VertexCount = vertices.size();
    mesh.Indices = indices.data();
    mesh.IndexCount = indices.size();
    mesh.DrawRanges = ranges.data();
    mesh.DrawRangeCount = ranges.size();
    MeshHandle handle;
    auto invalidMesh = mesh;
    invalidMesh.IndexCount = MaxGeometryBytes;
    Check(renderer.UploadMesh(invalidMesh, handle) == Status::Invalid &&
          !handle.Value, "resident mesh budget rejected before array access");
    invalidMesh = mesh;
    invalidMesh.JointCount = 1;
    Check(renderer.UploadMesh(invalidMesh, handle) == Status::Invalid,
          "skin joint count requires influences");
    Check(renderer.UploadMesh(mesh, handle) == Status::Ok && handle.Value,
          "resident mesh upload");
    MeshHandle duplicate;
    Check(renderer.UploadMesh(mesh, duplicate) == Status::Invalid &&
          !duplicate.Value, "duplicate resident revision rejected");

    const std::array<MaterialBinding, 1> materials{};
    const std::array<MaterialBinding, 1> equivalentMaterials{};
    std::array<DrawItem, 2> draws{};
    for (auto& draw : draws) {
        draw.Mesh = handle;
        draw.Materials = materials.data();
        draw.MaterialCount = materials.size();
    }
    draws[1].Materials = equivalentMaterials.data();
    draws[0].ClipFromLocal[0] = 0.4f;
    draws[0].ClipFromLocal[5] = 0.4f;
    draws[0].ClipFromLocal[12] = -0.8f;
    draws[0].ClipFromLocal[13] = 0.8f;
    draws[1].ClipFromLocal[0] = 0.8f;
    draws[1].ClipFromLocal[5] = 0.8f;
    Frame frame;
    frame.Target.Identity = 111;
    frame.Target.Version = 1;
    frame.Target.Width = frame.Target.Height = 64;
    frame.Draws = draws.data();
    frame.DrawCount = draws.size();
    Ticket ticket;
    draws[1].Mesh = MeshHandle{999999};
    Check(renderer.Submit(frame, ticket) == Status::Invalid,
          "unknown resident mesh rejected");
    draws[1].Mesh = handle;
    draws[1].MaterialCount = 0;
    draws[1].Materials = nullptr;
    Check(renderer.Submit(frame, ticket) == Status::Invalid,
          "missing range material rejected");
    draws[1].MaterialCount = materials.size();
    draws[1].Materials = equivalentMaterials.data();
    draws[1].ClipFromLocal[0] = __builtin_nanf("");
    Check(renderer.Submit(frame, ticket) == Status::Invalid,
          "nonfinite instance transform rejected");
    draws[1].ClipFromLocal[0] = 0.8f;
    Check(renderer.Submit(frame, ticket) == Status::Ok && ticket.Sequence,
          "two instances submitted");
    Check(renderer.ReleaseMesh(handle) == Status::Busy,
          "unretired frame pins resident mesh");
    mesh.Version = 2;
    MeshHandle replacement;
    Check(renderer.UploadMesh(mesh, replacement) == Status::Ok &&
          replacement.Value != handle.Value,
          "new mesh revision may upload while old frame is in flight");
    mesh.Version = 1;
    Check(renderer.UploadMesh(mesh, duplicate) == Status::Invalid,
          "stale mesh revision rejected");
    Check(renderer.ReleaseMesh(replacement) == Status::Ok,
          "unreferenced replacement can retire during old frame");
    Completion completion;
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::seconds(3);
    do {
        Check(renderer.Poll(ticket, completion) == Status::Ok,
              "instanced frame poll");
        if (completion.State != CompletionState::Pending) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (std::chrono::steady_clock::now() < deadline);
    Check(completion.State == CompletionState::Complete &&
          completion.PixelsValid && completion.EncodedDrawCalls == 1 &&
          completion.EncodedInstances == 2, "two instances must use one GPU draw");
    Check(completion.CornerRgba[0] >= 250 &&
          completion.CenterRgba[0] >= 250,
          "both instanced positions must render");
    Check(renderer.ReleaseMesh(handle) == Status::Busy,
          "completed but unretired frame still pins mesh");
    Check(renderer.Release(ticket) == Status::Ok,
          "instanced frame retirement");

    const std::array<std::uint8_t, 4> blackPixel{{0, 0, 0, 255}};
    ImageView blackImage;
    blackImage.Identity = 102;
    blackImage.Version = 1;
    blackImage.Width = blackImage.Height = 1;
    blackImage.RowBytes = 4;
    blackImage.Pixels = blackPixel.data();
    ImageHandle blackHandle;
    Check(renderer.UploadImage(blackImage, blackHandle) == Status::Ok,
          "interleaved draw texture upload");
    auto darkMaterial = materials;
    darkMaterial[0].BaseColorImage = blackHandle;
    std::array<DrawItem, 3> ordered{};
    for (auto& draw : ordered) {
        draw.Mesh = handle;
        draw.Materials = materials.data();
        draw.MaterialCount = materials.size();
    }
    ordered[0].ClipFromLocal[14] = 0.1f;
    ordered[1].Materials = darkMaterial.data();
    ordered[1].ClipFromLocal[14] = -0.1f;
    ordered[2].ClipFromLocal[14] = -0.1f;
    frame.Draws = ordered.data();
    frame.DrawCount = ordered.size();
    ++frame.Target.Version;
    Check(renderer.Submit(frame, ticket) == Status::Ok,
          "interleaved A-B-A resident draws submit");
    const auto orderDeadline = std::chrono::steady_clock::now() +
                               std::chrono::seconds(3);
    do {
        Check(renderer.Poll(ticket, completion) == Status::Ok,
              "interleaved resident frame poll");
        if (completion.State != CompletionState::Pending) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (std::chrono::steady_clock::now() < orderDeadline);
    Check(completion.State == CompletionState::Complete &&
          completion.CenterRgba[0] <= 5 &&
          completion.EncodedDrawCalls == 3 &&
          completion.EncodedInstances == 3,
          "nonadjacent matching draws must not cross an intervening draw");
    Check(renderer.Release(ticket) == Status::Ok &&
          renderer.ReleaseImage(blackHandle) == Status::Ok &&
          renderer.ReleaseMesh(handle) == Status::Ok &&
          renderer.ReleaseMesh(handle) == Status::NotFound,
          "resident mesh retirement");

    const std::array<SkinInfluence, 4> influences{{
        {{0, 0, 0, 0}, {1, 0, 0, 0}},
        {{0, 0, 0, 0}, {1, 0, 0, 0}},
        {{0, 0, 0, 0}, {1, 0, 0, 0}},
        {{0, 0, 0, 0}, {1, 0, 0, 0}},
    }};
    mesh.Version = 2;
    mesh.Influences = influences.data();
    mesh.JointCount = 1;
    frame.Draws = draws.data();
    Check(renderer.UploadMesh(mesh, handle) == Status::Ok,
          "skinned resident mesh upload");
    std::array<float, 16> bone{{
        1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}};
    draws[0] = DrawItem{};
    draws[0].Mesh = handle;
    draws[0].Materials = materials.data();
    draws[0].MaterialCount = materials.size();
    draws[0].BonePalette = bone.data();
    draws[0].BoneCount = 1;
    frame.DrawCount = 1;
    ++frame.Target.Version;
    bone[12] = __builtin_nanf("");
    Check(renderer.Submit(frame, ticket) == Status::Invalid,
          "nonfinite bone palette rejected");
    bone[12] = 0;
    auto secondBone = bone;
    secondBone[12] = -0.8f;
    secondBone[13] = 0.8f;
    draws[1] = draws[0];
    draws[1].BonePalette = secondBone.data();
    frame.DrawCount = 2;
    Check(renderer.Submit(frame, ticket) == Status::Ok,
          "two skinned resident instances submit");
    const auto skinDeadline = std::chrono::steady_clock::now() +
                              std::chrono::seconds(3);
    do {
        Check(renderer.Poll(ticket, completion) == Status::Ok,
              "skinned resident frame poll");
        if (completion.State != CompletionState::Pending) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (std::chrono::steady_clock::now() < skinDeadline);
    Check(completion.State == CompletionState::Complete &&
          completion.CenterRgba[0] >= 250 &&
          completion.CornerRgba[0] >= 250 &&
          completion.EncodedDrawCalls == 1 &&
          completion.EncodedInstances == 2,
          "distinct GPU skin palettes draw in one instance batch");
    Check(renderer.Release(ticket) == Status::Ok,
          "skinned frame retirement before buffer reuse");

    auto thirdBone = bone;
    thirdBone[12] = 0.8f;
    thirdBone[13] = 0.8f;
    std::array<DrawItem, 3> repeated{{draws[0], draws[1], draws[0]}};
    repeated[2].BonePalette = thirdBone.data();
    frame.Draws = repeated.data();
    for (const auto count : {1u, 3u, 1u}) {
        bone[12] = count == 3 ? 0.0f : 1.7f;
        frame.DrawCount = count;
        ++frame.Target.Version;
        Check(renderer.Submit(frame, ticket) == Status::Ok,
              "reused skinned slot accepts changing buffer sizes");
        Check(renderer.Wait(ticket) == Status::Ok &&
              renderer.Poll(ticket, completion) == Status::Ok &&
              completion.State == CompletionState::Complete &&
              completion.EncodedDrawCalls == 1 &&
              completion.EncodedInstances == count &&
              (count == 3 ? completion.CenterRgba[0] >= 250
                          : completion.CenterRgba[0] <= 5),
              "reused palette and instance buffers preserve current frame pixels");
        Check(renderer.Release(ticket) == Status::Ok,
              "reused skinned slot retires");
    }

    bone[12] = 0;
    frame.DrawCount = 1;
    ++frame.Target.Version;
    Ticket firstInFlight;
    Check(renderer.Submit(frame, firstInFlight) == Status::Ok,
          "first skinned slot starts");
    repeated[0].BonePalette = secondBone.data();
    ++frame.Target.Version;
    Ticket secondInFlight;
    Check(renderer.Submit(frame, secondInFlight) == Status::Ok,
          "second skinned slot starts independently");
    Check(renderer.Wait(firstInFlight) == Status::Ok &&
          renderer.Poll(firstInFlight, completion) == Status::Ok &&
          completion.CenterRgba[0] >= 250 &&
          renderer.Release(firstInFlight) == Status::Ok,
          "first skinned slot retires while second remains owned");
    repeated[0].BonePalette = bone.data();
    bone[12] = 1.7f;
    ++frame.Target.Version;
    Ticket reusedFirst;
    Check(renderer.Submit(frame, reusedFirst) == Status::Ok,
          "retired first slot can reuse its buffer before second retires");
    Check(renderer.Wait(secondInFlight) == Status::Ok &&
          renderer.Poll(secondInFlight, completion) == Status::Ok &&
          completion.EncodedInstances == 1 &&
          completion.CornerRgba[0] >= 250 &&
          renderer.Release(secondInFlight) == Status::Ok,
          "second slot keeps its original palette across first-slot reuse");
    Check(renderer.Wait(reusedFirst) == Status::Ok &&
          renderer.Poll(reusedFirst, completion) == Status::Ok &&
          completion.CenterRgba[0] <= 5 &&
          renderer.Release(reusedFirst) == Status::Ok &&
          renderer.ReleaseMesh(handle) == Status::Ok,
          "reused first slot renders its replacement palette and retires");
}

void TaggedResidentRetirementTests() {
    using namespace tye::render;
    using namespace tye::render::metal;
    Renderer renderer;
    const std::array<std::uint8_t, 4> pixel{{255, 255, 255, 255}};
    ImageView image;
    image.Identity = 501;
    image.Version = 1;
    image.Width = image.Height = 1;
    image.RowBytes = 4;
    image.Pixels = pixel.data();
    const std::array<Vertex, 3> vertices{{
        {-0.6f, -0.6f, 0.5f, 1, 0, 0, 1},
        { 0.6f, -0.6f, 0.5f, 1, 0, 0, 1},
        { 0.0f,  0.6f, 0.5f, 1, 0, 0, 1},
    }};
    const std::array<std::uint32_t, 3> indices{{0, 1, 2}};
    const std::array<DrawRange, 1> ranges{{{0, 3, 0}}};
    ResidentMeshView mesh;
    mesh.Identity = 502;
    mesh.Version = 1;
    mesh.Vertices = vertices.data();
    mesh.VertexCount = vertices.size();
    mesh.Indices = indices.data();
    mesh.IndexCount = indices.size();
    mesh.DrawRanges = ranges.data();
    mesh.DrawRangeCount = ranges.size();

    auto* firstOwner = tye::module::CreateClientRetirementToken();
    Check(firstOwner, "create first resident owner marker");
    ImageHandle firstImage;
    MeshHandle firstMesh;
    Check(renderer.UploadImage(image, firstImage, firstOwner) == Status::Ok &&
          renderer.UploadMesh(mesh, firstMesh, firstOwner) == Status::Ok,
          "tagged resident upload");
    ImageHandle rejectedImage;
    MeshHandle rejectedMesh;
    Check(renderer.UploadImage(image, rejectedImage, firstOwner) == Status::Invalid &&
          renderer.UploadMesh(mesh, rejectedMesh, firstOwner) == Status::Invalid,
          "abort leaves unretired revision intact");

    MaterialBinding material;
    material.BaseColorImage = firstImage;
    DrawItem draw;
    draw.Mesh = firstMesh;
    draw.Materials = &material;
    draw.MaterialCount = 1;
    Frame frame;
    frame.Target.Identity = 503;
    frame.Target.Version = 1;
    frame.Target.Width = frame.Target.Height = 32;
    frame.Draws = &draw;
    frame.DrawCount = 1;
    Ticket ticket;
    Check(renderer.Submit(frame, ticket) == Status::Ok, "tagged frame submit");
    frame.Target.Version = 2;
    const auto originalMesh = draw.Mesh;
    draw.Mesh = MeshHandle{originalMesh.Value + 1000};
    Ticket secondTicket;
    Check(renderer.Submit(frame, secondTicket) == Status::Invalid && !secondTicket.Sequence,
          "failed second-slot admission publishes no ticket");
    draw.Mesh = originalMesh;
    Check(renderer.Submit(frame, secondTicket) == Status::Ok &&
          secondTicket.Sequence == ticket.Sequence + 1,
          "failed admission preserves capacity, surface version and sequence");
    tye::module::RetireClientRetirementToken(firstOwner);
    tye::module::ReleaseClientRetirementToken(firstOwner);
    auto* secondOwner = tye::module::CreateClientRetirementToken();
    Check(secondOwner, "create replacement resident owner marker");
    Check(renderer.UploadImage(image, rejectedImage, secondOwner) == Status::Busy &&
          renderer.UploadMesh(mesh, rejectedMesh, secondOwner) == Status::Busy,
          "in-flight ticket blocks same-revision retired replacement");
    Completion completion;
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::seconds(3);
    do {
        Check(renderer.Poll(ticket, completion) == Status::Ok,
              "tagged frame poll");
        if (completion.State != CompletionState::Pending) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (std::chrono::steady_clock::now() < deadline);
    Check(completion.State == CompletionState::Complete &&
          renderer.Wait(secondTicket) == Status::Ok && renderer.CanRetire(),
          "both completed tagged frames permit observation-only quiesce");
    Check(renderer.UploadImage(image, rejectedImage, secondOwner) == Status::Busy &&
          renderer.UploadMesh(mesh, rejectedMesh, secondOwner) == Status::Busy,
          "completed but unretired ticket still pins resources");
    Check(renderer.Release(ticket) == Status::Ok,
          "tagged GPU ticket retirement");
    Check(renderer.ReleaseImage(firstImage) == Status::Busy &&
          renderer.ReleaseMesh(firstMesh) == Status::Busy &&
          renderer.UploadImage(image, rejectedImage, secondOwner) == Status::Busy &&
          renderer.UploadMesh(mesh, rejectedMesh, secondOwner) == Status::Busy,
          "second slot retains shared image and mesh pins after first retirement");
    Check(renderer.Poll(secondTicket, completion) == Status::Ok &&
          completion.State == CompletionState::Complete &&
          completion.PixelsValid && completion.CenterRgba[0] >= 250,
          "second slot remains readable after first ticket release");
    Check(renderer.Release(secondTicket) == Status::Ok,
          "last shared-resource GPU ticket retirement");
    ++frame.Target.Version;
    Check(renderer.Submit(frame, ticket) == Status::Invalid,
          "retired owner handles reject a new frame before admission sweep");
    ImageHandle nextImage;
    MeshHandle nextMesh;
    Check(renderer.UploadImage(image, nextImage, secondOwner) == Status::Ok &&
          renderer.UploadMesh(mesh, nextMesh, secondOwner) == Status::Ok &&
          nextImage.Value != firstImage.Value &&
          nextMesh.Value != firstMesh.Value,
          "same-revision replacement sweeps retired owner resources");
    Check(renderer.ReleaseImage(firstImage) == Status::NotFound &&
          renderer.ReleaseMesh(firstMesh) == Status::NotFound,
          "swept handles are invalid");
    for (unsigned reload = 0; reload < 3; ++reload) {
        tye::module::RetireClientRetirementToken(secondOwner);
        tye::module::ReleaseClientRetirementToken(secondOwner);
        secondOwner = tye::module::CreateClientRetirementToken();
        Check(secondOwner, "create repeated reload owner marker");
        ImageHandle replacementImage;
        MeshHandle replacementMesh;
        Check(renderer.UploadImage(image, replacementImage, secondOwner) == Status::Ok &&
              renderer.UploadMesh(mesh, replacementMesh, secondOwner) == Status::Ok &&
              replacementImage.Value != nextImage.Value &&
              replacementMesh.Value != nextMesh.Value,
              "repeated same-revision reload does not accumulate duplicates");
        Check(renderer.ReleaseImage(nextImage) == Status::NotFound &&
              renderer.ReleaseMesh(nextMesh) == Status::NotFound,
              "previous reload resources were swept");
        nextImage = replacementImage;
        nextMesh = replacementMesh;
    }
    Check(renderer.ReleaseImage(nextImage) == Status::Ok &&
          renderer.ReleaseMesh(nextMesh) == Status::Ok,
          "live replacement releases normally");
    tye::module::RetireClientRetirementToken(secondOwner);
    tye::module::ReleaseClientRetirementToken(secondOwner);

    auto* survivingOwner = tye::module::CreateClientRetirementToken();
    Check(survivingOwner, "create owner surviving provider teardown");
    {
        Renderer provider;
        ImageHandle imageHandle;
        MeshHandle meshHandle;
        Check(provider.UploadImage(image, imageHandle, survivingOwner) == Status::Ok &&
              provider.UploadMesh(mesh, meshHandle, survivingOwner) == Status::Ok,
              "provider-first teardown setup");
        Check(std::atomic_ref(survivingOwner->References).load() == 3,
              "both provider records retain their owner marker");
        material.BaseColorImage = imageHandle;
        draw.Mesh = meshHandle;
        frame.Target.Version = 1;
        Ticket first;
        Ticket second;
        Check(provider.Submit(frame, first) == Status::Ok,
              "provider drain first slot submit");
        ++frame.Target.Version;
        Check(provider.Submit(frame, second) == Status::Ok,
              "provider drain second slot submit");
        Check(provider.Drain() == Status::Ok && provider.CanRetire() &&
              provider.Poll(first, completion) == Status::NotFound &&
              provider.Poll(second, completion) == Status::NotFound,
              "provider drain waits and releases both ticket slots");
        Check(provider.ReleaseImage(imageHandle) == Status::Ok &&
              provider.ReleaseMesh(meshHandle) == Status::Ok &&
              std::atomic_ref(survivingOwner->References).load() == 1,
              "drain returns both slots' resource pins");
        Check(provider.UploadImage(image, imageHandle, survivingOwner) == Status::Ok &&
              provider.UploadMesh(mesh, meshHandle, survivingOwner) == Status::Ok,
              "provider-first teardown still retains live resources");
    }
    Check(std::atomic_ref(survivingOwner->References).load() == 1,
          "provider teardown releases both owner references");
    tye::module::RetireClientRetirementToken(survivingOwner);
    tye::module::ReleaseClientRetirementToken(survivingOwner);
}
#endif

} // namespace

int main() {
    GraphTests();
#ifndef TYE_RENDER_GRAPH_ONLY
    MetalTests();
    TexturedMaterialTests();
    AlphaCutoutTests();
    UvOrientationTests();
    ResidentMeshTests();
    TaggedResidentRetirementTests();
#endif
#ifdef TYE_RENDER_GRAPH_ONLY
    std::puts("stage2 Render pass graph passed");
#else
    std::puts("stage2 Render Metal offscreen passed");
#endif
}
