#pragma once
#include <Render/include/Support/tye/render/CameraMath.hpp>
#include <limits>

namespace tye::render {

struct VisibilityBounds final {
    std::array<double, 3> Low{}, High{};
    bool Valid = false;
};

inline VisibilityBounds TransformVisibilityBounds(const VisibilityBounds& local,
                                                  const float* worldFromLocal) noexcept {
    if (!local.Valid || worldFromLocal[3] != 0 || worldFromLocal[7] != 0 ||
        worldFromLocal[11] != 0 || worldFromLocal[15] != 1) return {};
    VisibilityBounds world{};
    for (std::size_t row = 0; row < 3; ++row) {
        double low = worldFromLocal[12 + row], high = low;
        for (std::size_t column = 0; column < 3; ++column) {
            const double coefficient = worldFromLocal[column * 4 + row];
            const double a = coefficient * local.Low[column];
            const double b = coefficient * local.High[column];
            low += std::min(a, b);
            high += std::max(a, b);
        }
        if (!std::isfinite(low) || !std::isfinite(high)) return {};
        world.Low[row] = low;
        world.High[row] = high;
    }
    world.Valid = true;
    return world;
}

template<class Plane>
inline bool OutsidePlane(const VisibilityBounds& bounds, const Plane& plane) noexcept {
    if (!bounds.Valid) return false;
    double distance = plane[3];
    double magnitude = std::abs(distance);
    for (std::size_t axis = 0; axis < bounds.Low.size(); ++axis) {
        const double coefficient = plane[axis];
        distance += coefficient * (coefficient < 0 ? bounds.Low[axis] : bounds.High[axis]);
        magnitude += std::abs(coefficient) *
            std::max(std::abs(bounds.Low[axis]), std::abs(bounds.High[axis]));
    }
    // The shader transforms and clips at float precision. Keep uncertain edges.
    const double tolerance = 32 * std::numeric_limits<float>::epsilon() * (1 + magnitude);
    return distance < -tolerance;
}

inline bool OutsideFrustum(const VisibilityBounds& bounds, const Frustum& frustum) noexcept {
    return bounds.Valid && frustum.Valid &&
        std::any_of(frustum.Planes.begin(), frustum.Planes.end(),
            [&](const auto& plane) { return OutsidePlane(bounds, plane); });
}

// Test the exact instance clip transform used by the rigid vertex shader.
// The enclosing clip-space box may intersect a corner even if the original
// range misses it. Keep such ranges, as well as near-plane rounding cases.
inline bool OutsideLocalClip(const VisibilityBounds& local, const float* clip) noexcept {
    if (!local.Valid) return false;
    double center[4]{}, extent[4]{}, size[4]{};
    for (unsigned row=0;row<4;++row) {
        center[row]=clip[12+row];
        size[row]=std::abs(center[row]);
        for (unsigned axis=0;axis<3;++axis) {
            const double a=clip[4*axis+row]*local.Low[axis];
            const double b=clip[4*axis+row]*local.High[axis];
            center[row]+=(a+b)*.5;
            extent[row]+=std::abs(b-a)*.5;
            size[row]+=std::max(std::abs(a),std::abs(b));
        }
    }
    const auto wMax=center[3]+extent[3];
    for (unsigned row=0;row<3;++row) {
        const double tolerance=32*std::numeric_limits<float>::epsilon()*(1+size[row]+size[3]);
        if (center[row]-extent[row]>wMax+tolerance ||
            center[row]+extent[row]<(row==2 ? 0.0 : -wMax)-tolerance) return true;
    }
    return false;
}

inline void IncludeInBatch(VisibilityBounds& batch, const VisibilityBounds* instance) noexcept {
    if (!batch.Valid || !instance || !instance->Valid) {
        batch.Valid = false;
        return;
    }
    for (std::size_t axis = 0; axis < batch.Low.size(); ++axis) {
        batch.Low[axis] = std::min(batch.Low[axis], instance->Low[axis]);
        batch.High[axis] = std::max(batch.High[axis], instance->High[axis]);
    }
}
} // namespace tye::render
