#ifndef TYE_RENDER_CAMERA_MATH_HPP
#define TYE_RENDER_CAMERA_MATH_HPP

#include <Render/include/Interface/tye/render/CameraTypes.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace tye::render {

// Column-major, right-handed view with Metal's [0, 1] depth interval.
inline bool BuildClipFromWorld(const CameraPose& pose, const CameraLens& lens,
                               std::array<float, 16>& output) noexcept {
    const auto finite3 = [](const auto& value) {
        return std::all_of(value.begin(), value.end(),
                           [](float n) { return std::isfinite(n); });
    };
    if (!finite3(pose.Eye) || !finite3(pose.Forward) || !finite3(pose.Up) ||
        !std::isfinite(lens.Aspect) || lens.Aspect <= 0 ||
        !std::isfinite(lens.Near) || lens.Near <= 0 ||
        !std::isfinite(lens.Far) || lens.Far <= lens.Near)
        return false;
    if (lens.Kind == ProjectionKind::Perspective) {
        if (!std::isfinite(lens.VerticalFovRadians) ||
            lens.VerticalFovRadians <= 0 ||
            lens.VerticalFovRadians >= 3.14159265358979323846f)
            return false;
    } else if (lens.Kind == ProjectionKind::Orthographic) {
        if (!std::isfinite(lens.OrthographicHeight) ||
            lens.OrthographicHeight <= 0) return false;
    } else return false;

    const auto normalize = [](std::array<double, 3>& value) {
        const double length = std::hypot(value[0], value[1], value[2]);
        if (!std::isfinite(length) || length <= 1e-12) return false;
        for (auto& part : value) part /= length;
        return true;
    };
    std::array<double, 3> forward{pose.Forward[0], pose.Forward[1],
                                  pose.Forward[2]};
    std::array<double, 3> up{pose.Up[0], pose.Up[1], pose.Up[2]};
    if (!normalize(forward) || !normalize(up)) return false;
    std::array<double, 3> right{
        forward[1] * up[2] - forward[2] * up[1],
        forward[2] * up[0] - forward[0] * up[2],
        forward[0] * up[1] - forward[1] * up[0]};
    if (!normalize(right)) return false;
    up = {right[1] * forward[2] - right[2] * forward[1],
          right[2] * forward[0] - right[0] * forward[2],
          right[0] * forward[1] - right[1] * forward[0]};

    std::array<double, 16> view{
        right[0], up[0], -forward[0], 0,
        right[1], up[1], -forward[1], 0,
        right[2], up[2], -forward[2], 0,
        -(right[0] * pose.Eye[0] + right[1] * pose.Eye[1] + right[2] * pose.Eye[2]),
        -(up[0] * pose.Eye[0] + up[1] * pose.Eye[1] + up[2] * pose.Eye[2]),
        forward[0] * pose.Eye[0] + forward[1] * pose.Eye[1] +
            forward[2] * pose.Eye[2], 1};
    std::array<double, 16> projection{};
    if (lens.Kind == ProjectionKind::Perspective) {
        const double scale = 1.0 / std::tan(lens.VerticalFovRadians * 0.5);
        projection = {scale / lens.Aspect, 0, 0, 0,
                      0, scale, 0, 0,
                      0, 0, lens.Far / (lens.Near - lens.Far), -1,
                      0, 0, (double(lens.Near) * lens.Far) /
                                 (lens.Near - lens.Far), 0};
    } else {
        const double height = lens.OrthographicHeight;
        projection = {2.0 / (height * lens.Aspect), 0, 0, 0,
                      0, 2.0 / height, 0, 0,
                      0, 0, 1.0 / (lens.Near - lens.Far), 0,
                      0, 0, double(lens.Near) / (lens.Near - lens.Far), 1};
    }
    std::array<float, 16> candidate{};
    for (std::uint32_t column = 0; column < 4; ++column)
        for (std::uint32_t row = 0; row < 4; ++row) {
            double value = 0;
            for (std::uint32_t inner = 0; inner < 4; ++inner)
                value += projection[inner * 4 + row] *
                         view[column * 4 + inner];
            if (!std::isfinite(value) ||
                std::abs(value) > std::numeric_limits<float>::max())
                return false;
            candidate[column * 4 + row] = static_cast<float>(value);
        }
    output = candidate;
    return true;
}

struct Frustum final {
    std::array<std::array<double, 4>, 6> Planes{};
    std::array<double, 6> NormalLengths{};
    bool Valid = false;
};

// Prepare once per camera revision before testing many world-space bounds.
inline bool BuildFrustum(const std::array<float, 16>& clipFromWorld,
                         Frustum& output) noexcept {
    if (!std::all_of(clipFromWorld.begin(), clipFromWorld.end(),
                     [](float n) { return std::isfinite(n); })) return false;
    Frustum candidate{};
    const auto addPlane = [&](int index, int axis, double sign, bool zeroNear) {
        auto& plane = candidate.Planes[index];
        for (int column = 0; column < 4; ++column) {
            const double w = clipFromWorld[column * 4 + 3];
            const double coordinate = clipFromWorld[column * 4 + axis];
            plane[column] = zeroNear ? coordinate : w + sign * coordinate;
        }
        candidate.NormalLengths[index] =
            std::hypot(plane[0], plane[1], plane[2]);
        return std::isfinite(candidate.NormalLengths[index]) &&
               candidate.NormalLengths[index] > 1e-12;
    };
    if (!addPlane(0, 0, 1, false) || !addPlane(1, 0, -1, false) ||
        !addPlane(2, 1, 1, false) || !addPlane(3, 1, -1, false) ||
        !addPlane(4, 2, 0, true) || !addPlane(5, 2, -1, false)) return false;
    candidate.Valid = true;
    output = candidate;
    return true;
}

// Conservative: intersecting spheres remain visible; invalid inputs do not
// change the caller's previous result.
inline bool SphereInFrustumPrecise(const Frustum& frustum,
                                   const std::array<double, 3>& center,
                                   double radius, bool& visible) noexcept {
    if (!frustum.Valid ||
        !std::all_of(center.begin(), center.end(),
                     [](float n) { return std::isfinite(n); }) ||
        !std::isfinite(radius) || radius < 0) return false;
    bool inside = true;
    for (std::size_t i = 0; i < frustum.Planes.size(); ++i) {
        const auto& plane = frustum.Planes[i];
        const double distance = plane[0] * center[0] +
                                plane[1] * center[1] +
                                plane[2] * center[2] + plane[3];
        if (!std::isfinite(distance)) return false;
        const double limit = -radius * frustum.NormalLengths[i];
        const double tolerance = 1e-12 *
            (1.0 + std::abs(distance) + std::abs(limit));
        inside &= distance + tolerance >= limit;
    }
    visible = inside;
    return true;
}

inline bool SphereInFrustum(const Frustum& frustum,
                            const std::array<float, 3>& center, float radius,
                            bool& visible) noexcept {
    return SphereInFrustumPrecise(frustum,
        std::array<double, 3>{center[0], center[1], center[2]},
        double(radius), visible);
}

inline bool SphereInView(const std::array<float, 16>& clipFromWorld,
                         const std::array<float, 3>& center, float radius,
                         bool& visible) noexcept {
    Frustum frustum{};
    return BuildFrustum(clipFromWorld, frustum) &&
           SphereInFrustum(frustum, center, radius, visible);
}

} // namespace tye::render

#endif
