#ifndef TYE_MATH_MATRIX_HPP
#define TYE_MATH_MATRIX_HPP

#include <array>
#include <cmath>

#include <Math/include/Support/tye/math/Quaternion.hpp>
#include <Math/include/Support/tye/math/Vector.hpp>

namespace tye::math {

struct Mat4 {
    std::array<float, 16> Values{
        1.0F, 0.0F, 0.0F, 0.0F,
        0.0F, 1.0F, 0.0F, 0.0F,
        0.0F, 0.0F, 1.0F, 0.0F,
        0.0F, 0.0F, 0.0F, 1.0F,
    };

    [[nodiscard]] constexpr float& At(
        std::size_t row,
        std::size_t column) noexcept {
        return Values[row * 4 + column];
    }

    [[nodiscard]] constexpr float At(
        std::size_t row,
        std::size_t column) const noexcept {
        return Values[row * 4 + column];
    }

    friend constexpr bool operator==(const Mat4&, const Mat4&) = default;
};

[[nodiscard]] constexpr Mat4 Identity() noexcept { return {}; }

[[nodiscard]] constexpr Mat4 operator*(
    const Mat4& left,
    const Mat4& right) noexcept {
    Mat4 result{};
    result.Values.fill(0.0F);
    for (std::size_t row = 0; row < 4; ++row) {
        for (std::size_t column = 0; column < 4; ++column) {
            for (std::size_t inner = 0; inner < 4; ++inner) {
                result.At(row, column) +=
                    left.At(row, inner) * right.At(inner, column);
            }
        }
    }
    return result;
}

[[nodiscard]] constexpr Vec4 operator*(
    const Mat4& matrix,
    Vec4 value) noexcept {
    return {
        matrix.At(0, 0) * value.X + matrix.At(0, 1) * value.Y +
            matrix.At(0, 2) * value.Z + matrix.At(0, 3) * value.W,
        matrix.At(1, 0) * value.X + matrix.At(1, 1) * value.Y +
            matrix.At(1, 2) * value.Z + matrix.At(1, 3) * value.W,
        matrix.At(2, 0) * value.X + matrix.At(2, 1) * value.Y +
            matrix.At(2, 2) * value.Z + matrix.At(2, 3) * value.W,
        matrix.At(3, 0) * value.X + matrix.At(3, 1) * value.Y +
            matrix.At(3, 2) * value.Z + matrix.At(3, 3) * value.W,
    };
}

[[nodiscard]] constexpr Mat4 Translation(Vec3 value) noexcept {
    Mat4 result = Identity();
    result.At(0, 3) = value.X;
    result.At(1, 3) = value.Y;
    result.At(2, 3) = value.Z;
    return result;
}

[[nodiscard]] constexpr Mat4 Scale(Vec3 value) noexcept {
    Mat4 result{};
    result.Values.fill(0.0F);
    result.At(0, 0) = value.X;
    result.At(1, 1) = value.Y;
    result.At(2, 2) = value.Z;
    result.At(3, 3) = 1.0F;
    return result;
}

[[nodiscard]] inline Mat4 Rotation(Quaternion input) noexcept {
    const auto value = Normalize(input);
    const auto xx = value.X * value.X;
    const auto yy = value.Y * value.Y;
    const auto zz = value.Z * value.Z;
    const auto xy = value.X * value.Y;
    const auto xz = value.X * value.Z;
    const auto yz = value.Y * value.Z;
    const auto wx = value.W * value.X;
    const auto wy = value.W * value.Y;
    const auto wz = value.W * value.Z;

    Mat4 result = Identity();
    result.At(0, 0) = 1.0F - 2.0F * (yy + zz);
    result.At(0, 1) = 2.0F * (xy - wz);
    result.At(0, 2) = 2.0F * (xz + wy);
    result.At(1, 0) = 2.0F * (xy + wz);
    result.At(1, 1) = 1.0F - 2.0F * (xx + zz);
    result.At(1, 2) = 2.0F * (yz - wx);
    result.At(2, 0) = 2.0F * (xz - wy);
    result.At(2, 1) = 2.0F * (yz + wx);
    result.At(2, 2) = 1.0F - 2.0F * (xx + yy);
    return result;
}

[[nodiscard]] inline Mat4 Compose(
    Vec3 translation,
    Quaternion rotation,
    Vec3 scale) noexcept {
    return Translation(translation) * Rotation(rotation) * Scale(scale);
}

[[nodiscard]] inline Mat4 Perspective(
    float verticalFieldOfViewRadians,
    float aspectRatio,
    float nearPlane,
    float farPlane) noexcept {
    Mat4 result{};
    result.Values.fill(0.0F);
    const auto tangent = std::tan(verticalFieldOfViewRadians * 0.5F);
    if (tangent <= 0.0F || aspectRatio <= 0.0F ||
        farPlane <= nearPlane || nearPlane <= 0.0F) {
        return result;
    }
    result.At(0, 0) = 1.0F / (aspectRatio * tangent);
    result.At(1, 1) = 1.0F / tangent;
    result.At(2, 2) = -(farPlane + nearPlane) / (farPlane - nearPlane);
    result.At(2, 3) =
        -(2.0F * farPlane * nearPlane) / (farPlane - nearPlane);
    result.At(3, 2) = -1.0F;
    return result;
}

[[nodiscard]] constexpr Mat4 Orthographic(
    float left,
    float right,
    float bottom,
    float top,
    float nearPlane,
    float farPlane) noexcept {
    Mat4 result{};
    result.Values.fill(0.0F);
    if (right == left || top == bottom || farPlane == nearPlane) {
        return result;
    }
    result.At(0, 0) = 2.0F / (right - left);
    result.At(1, 1) = 2.0F / (top - bottom);
    result.At(2, 2) = -2.0F / (farPlane - nearPlane);
    result.At(0, 3) = -(right + left) / (right - left);
    result.At(1, 3) = -(top + bottom) / (top - bottom);
    result.At(2, 3) = -(farPlane + nearPlane) / (farPlane - nearPlane);
    result.At(3, 3) = 1.0F;
    return result;
}

[[nodiscard]] inline Mat4 LookAt(
    Vec3 eye,
    Vec3 target,
    Vec3 up) noexcept {
    const auto forward = Normalize(target - eye);
    const auto right = Normalize(Cross(forward, up));
    const auto correctedUp = Cross(right, forward);

    Mat4 result = Identity();
    result.At(0, 0) = right.X;
    result.At(0, 1) = right.Y;
    result.At(0, 2) = right.Z;
    result.At(0, 3) = -Dot(right, eye);
    result.At(1, 0) = correctedUp.X;
    result.At(1, 1) = correctedUp.Y;
    result.At(1, 2) = correctedUp.Z;
    result.At(1, 3) = -Dot(correctedUp, eye);
    result.At(2, 0) = -forward.X;
    result.At(2, 1) = -forward.Y;
    result.At(2, 2) = -forward.Z;
    result.At(2, 3) = Dot(forward, eye);
    return result;
}

}  // namespace tye::math

#endif  // TYE_MATH_MATRIX_HPP
