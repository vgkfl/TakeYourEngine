#ifndef TYE_MATH_GEOMETRY_HPP
#define TYE_MATH_GEOMETRY_HPP

#include <array>

#include <Math/include/Support/tye/math/Vector.hpp>

namespace tye::math {

struct Ray {
    Vec3 Origin{};
    Vec3 Direction{0.0F, 0.0F, -1.0F};
};

struct Plane {
    Vec3 Normal{0.0F, 1.0F, 0.0F};
    float Distance = 0.0F;
};

struct Aabb {
    Vec3 Minimum{};
    Vec3 Maximum{};
};

struct Sphere {
    Vec3 Center{};
    float Radius = 0.5F;
};

struct Capsule {
    Vec3 Start{0.0F, -0.5F, 0.0F};
    float Radius = 0.5F;
    Vec3 End{0.0F, 0.5F, 0.0F};
    float Padding = 0.0F;
};

struct Frustum {
    std::array<Plane, 6> Planes{};
};

[[nodiscard]] constexpr bool Contains(
    const Aabb& bounds,
    Vec3 point) noexcept {
    return point.X >= bounds.Minimum.X && point.X <= bounds.Maximum.X &&
           point.Y >= bounds.Minimum.Y && point.Y <= bounds.Maximum.Y &&
           point.Z >= bounds.Minimum.Z && point.Z <= bounds.Maximum.Z;
}

[[nodiscard]] constexpr float SignedDistance(
    const Plane& plane,
    Vec3 point) noexcept {
    return Dot(plane.Normal, point) + plane.Distance;
}

}  // namespace tye::math

#endif  // TYE_MATH_GEOMETRY_HPP
