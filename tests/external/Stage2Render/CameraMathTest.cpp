#include <Render/include/Support/tye/render/CameraMath.hpp>

#include <array>
#include <cmath>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <string>

namespace {

void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

std::array<float, 4> Project(const std::array<float, 16>& matrix,
                             const std::array<float, 3>& point) {
    std::array<float, 4> clip{};
    for (int row = 0; row < 4; ++row)
        clip[row] = matrix[row] * point[0] + matrix[4 + row] * point[1] +
                    matrix[8 + row] * point[2] + matrix[12 + row];
    return clip;
}

bool Near(float a, float b) { return std::abs(a - b) < 0.0001f; }

void TestPerspective() {
    tye::render::CameraPose pose{};
    pose.Forward = {0, 0, 1};
    tye::render::CameraLens lens{};
    lens.Near = 1;
    lens.Far = 11;
    std::array<float, 16> matrix{};
    Check(tye::render::BuildClipFromWorld(pose, lens, matrix),
          "Perspective camera build failed");
    const auto nearPoint = Project(matrix, {0, 0, 1});
    const auto farPoint = Project(matrix, {0, 0, 11});
    Check(Near(nearPoint[2] / nearPoint[3], 0) &&
              Near(farPoint[2] / farPoint[3], 1),
          "Perspective depth is not Metal [0, 1]");
    bool visible = false;
    Check(tye::render::SphereInView(matrix, {0, 0, 5}, 0.5f, visible) &&
              visible, "Centered sphere was culled");
    Check(tye::render::SphereInView(matrix, {0, 0, 0}, 0.25f, visible) &&
              !visible, "Sphere behind near plane was visible");
    Check(tye::render::SphereInView(matrix, {0, 0, 12}, 0.25f, visible) &&
              !visible, "Sphere beyond far plane was visible");
    Check(tye::render::SphereInView(matrix, {100, 0, 5}, 0.5f, visible) &&
              !visible, "Sphere beyond side plane was visible");
    Check(tye::render::SphereInView(matrix, {0, 0, 1}, 0.25f, visible) &&
              visible, "Sphere touching near plane was culled");
}

void TestOrthographicAndPose() {
    tye::render::CameraPose pose{};
    pose.Eye = {2, 0, 0};
    pose.Forward = {0, 0, 1};
    tye::render::CameraLens lens{};
    lens.Kind = tye::render::ProjectionKind::Orthographic;
    lens.Aspect = 2;
    lens.OrthographicHeight = 4;
    lens.Near = 1;
    lens.Far = 11;
    std::array<float, 16> matrix{};
    Check(tye::render::BuildClipFromWorld(pose, lens, matrix),
          "Orthographic camera build failed");
    const auto center = Project(matrix, {2, 0, 1});
    const auto edge = Project(matrix, {6, 2, 11});
    Check(Near(center[0], 0) && Near(center[1], 0) &&
              Near(center[2], 0) && Near(center[3], 1) &&
              Near(std::abs(edge[0]), 1) && Near(edge[1], 1) &&
              Near(edge[2], 1), "Orthographic extent or pose is wrong");
    bool visible = false;
    Check(tye::render::SphereInView(matrix, {6, 0, 5}, 0, visible) &&
              visible, "Orthographic edge was culled");
    Check(tye::render::SphereInView(matrix, {6.1f, 0, 5}, 0, visible) &&
              !visible, "Orthographic exterior was visible");
}

void TestRejectedInput() {
    tye::render::CameraPose pose{};
    tye::render::CameraLens lens{};
    std::array<float, 16> matrix{};
    matrix.fill(42);
    lens.Aspect = 0;
    Check(!tye::render::BuildClipFromWorld(pose, lens, matrix) &&
              matrix[0] == 42, "Invalid lens changed output");
    lens.Aspect = 1;
    pose.Up = pose.Forward;
    Check(!tye::render::BuildClipFromWorld(pose, lens, matrix) &&
              matrix[0] == 42, "Parallel camera axes were accepted");
    pose.Up = {0, 1, 0};
    Check(tye::render::BuildClipFromWorld(pose, lens, matrix),
          "Valid camera rejected after invalid input");
    bool visible = true;
    Check(!tye::render::SphereInView(
              matrix, {0, 0, 0}, std::numeric_limits<float>::infinity(),
              visible) && visible, "Invalid sphere changed result");
}

void TestPreparedFrustumAndResize() {
    tye::render::CameraPose pose{};
    pose.Forward = {0, 0, 1};
    tye::render::CameraLens lens{};
    lens.Near = 1;
    lens.Far = 11;
    std::array<float, 16> narrow{}, wide{};
    Check(tye::render::BuildClipFromWorld(pose, lens, narrow),
          "narrow camera build failed");
    lens.Aspect = 2;
    Check(tye::render::BuildClipFromWorld(pose, lens, wide),
          "wide camera build failed");
    tye::render::Frustum frustum{};
    bool visible = true;
    Check(tye::render::BuildFrustum(narrow, frustum) &&
          tye::render::SphereInFrustum(frustum, {4, 0, 5}, 0, visible) &&
          !visible, "narrow camera accepted a sphere outside its side plane");
    Check(tye::render::BuildFrustum(wide, frustum) &&
          tye::render::SphereInFrustum(frustum, {4, 0, 5}, 0, visible) &&
          visible, "wider viewport did not reveal the sphere");
    Check(tye::render::SphereInFrustumPrecise(
              frustum, std::array<double, 3>{4, 0, 5}, 0, visible) &&
          visible, "double-precision world bound disagrees with the view");
    for (const auto& center : std::array<std::array<float, 3>, 4>{{
             {0, 0, 5}, {4, 0, 5}, {0, 0, 0}, {0, 0, 12}}}) {
        bool single = false, prepared = false;
        Check(tye::render::SphereInView(wide, center, 0.25f, single) &&
              tye::render::SphereInFrustum(frustum, center, 0.25f,
                                            prepared) &&
              single == prepared,
              "prepared and single-sphere frustum paths disagree");
    }
    auto invalid = wide;
    invalid[0] = std::numeric_limits<float>::infinity();
    Check(!tye::render::BuildFrustum(invalid, frustum) && frustum.Valid &&
          tye::render::SphereInFrustum(frustum, {4, 0, 5}, 0, visible) &&
          visible, "invalid camera changed the last accepted frustum");
    Check(!tye::render::SphereInFrustum(frustum, {0, 0, 5}, -1, visible) &&
          visible, "invalid sphere changed the last visibility result");
}

} // namespace

int main() {
    TestPerspective();
    TestOrthographicAndPose();
    TestRejectedInput();
    TestPreparedFrustumAndResize();
    std::puts("render_camera_math=ok");
}
