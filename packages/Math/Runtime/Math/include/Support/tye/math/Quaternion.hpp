#ifndef TYE_MATH_QUATERNION_HPP
#define TYE_MATH_QUATERNION_HPP

#include <cmath>

#include <Math/include/Support/tye/math/Vector.hpp>

namespace tye::math {

struct Quaternion {
    float X = 0.0F;
    float Y = 0.0F;
    float Z = 0.0F;
    float W = 1.0F;

    friend constexpr bool operator==(
        const Quaternion&,
        const Quaternion&) = default;
};

[[nodiscard]] constexpr Quaternion operator*(
    Quaternion left,
    Quaternion right) noexcept {
    return {
        left.W * right.X + left.X * right.W + left.Y * right.Z -
            left.Z * right.Y,
        left.W * right.Y - left.X * right.Z + left.Y * right.W +
            left.Z * right.X,
        left.W * right.Z + left.X * right.Y - left.Y * right.X +
            left.Z * right.W,
        left.W * right.W - left.X * right.X - left.Y * right.Y -
            left.Z * right.Z,
    };
}

[[nodiscard]] inline Quaternion Normalize(Quaternion value) noexcept {
    const auto length = std::sqrt(
        value.X * value.X + value.Y * value.Y + value.Z * value.Z +
        value.W * value.W);
    if (length <= 0.0F) {
        return {};
    }
    const auto inverse = 1.0F / length;
    return {
        value.X * inverse,
        value.Y * inverse,
        value.Z * inverse,
        value.W * inverse,
    };
}

[[nodiscard]] inline Quaternion FromAxisAngle(
    Vec3 axis,
    float radians) noexcept {
    const auto normalized = Normalize(axis);
    const auto half = radians * 0.5F;
    const auto sine = std::sin(half);
    return Normalize(Quaternion{
        normalized.X * sine,
        normalized.Y * sine,
        normalized.Z * sine,
        std::cos(half),
    });
}

[[nodiscard]] constexpr Quaternion Conjugate(Quaternion value) noexcept {
    return {-value.X, -value.Y, -value.Z, value.W};
}

[[nodiscard]] constexpr Vec3 Rotate(
    Quaternion rotation,
    Vec3 vector) noexcept {
    const Quaternion source{vector.X, vector.Y, vector.Z, 0.0F};
    const auto result = rotation * source * Conjugate(rotation);
    return {result.X, result.Y, result.Z};
}

}  // namespace tye::math

#endif  // TYE_MATH_QUATERNION_HPP
