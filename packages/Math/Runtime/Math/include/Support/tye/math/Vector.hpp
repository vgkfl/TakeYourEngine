#ifndef TYE_MATH_VECTOR_HPP
#define TYE_MATH_VECTOR_HPP

#include <cmath>

namespace tye::math {

struct Vec2 {
    float X = 0.0F;
    float Y = 0.0F;

    friend constexpr bool operator==(const Vec2&, const Vec2&) = default;
};

struct Vec3 {
    float X = 0.0F;
    float Y = 0.0F;
    float Z = 0.0F;

    friend constexpr bool operator==(const Vec3&, const Vec3&) = default;
};

struct Vec4 {
    float X = 0.0F;
    float Y = 0.0F;
    float Z = 0.0F;
    float W = 0.0F;

    friend constexpr bool operator==(const Vec4&, const Vec4&) = default;
};

[[nodiscard]] constexpr Vec2 operator+(Vec2 left, Vec2 right) noexcept {
    return {left.X + right.X, left.Y + right.Y};
}

[[nodiscard]] constexpr Vec2 operator-(Vec2 left, Vec2 right) noexcept {
    return {left.X - right.X, left.Y - right.Y};
}

[[nodiscard]] constexpr Vec2 operator*(Vec2 value, float scalar) noexcept {
    return {value.X * scalar, value.Y * scalar};
}

[[nodiscard]] constexpr Vec3 operator+(Vec3 left, Vec3 right) noexcept {
    return {left.X + right.X, left.Y + right.Y, left.Z + right.Z};
}

[[nodiscard]] constexpr Vec3 operator-(Vec3 left, Vec3 right) noexcept {
    return {left.X - right.X, left.Y - right.Y, left.Z - right.Z};
}

[[nodiscard]] constexpr Vec3 operator-(Vec3 value) noexcept {
    return {-value.X, -value.Y, -value.Z};
}

[[nodiscard]] constexpr Vec3 operator*(Vec3 value, float scalar) noexcept {
    return {value.X * scalar, value.Y * scalar, value.Z * scalar};
}

[[nodiscard]] constexpr Vec3 operator*(float scalar, Vec3 value) noexcept {
    return value * scalar;
}

[[nodiscard]] constexpr Vec3 operator/(Vec3 value, float scalar) noexcept {
    return {value.X / scalar, value.Y / scalar, value.Z / scalar};
}

[[nodiscard]] constexpr Vec4 operator+(Vec4 left, Vec4 right) noexcept {
    return {
        left.X + right.X,
        left.Y + right.Y,
        left.Z + right.Z,
        left.W + right.W,
    };
}

[[nodiscard]] constexpr Vec4 operator*(Vec4 value, float scalar) noexcept {
    return {
        value.X * scalar,
        value.Y * scalar,
        value.Z * scalar,
        value.W * scalar,
    };
}

[[nodiscard]] constexpr float Dot(Vec2 left, Vec2 right) noexcept {
    return left.X * right.X + left.Y * right.Y;
}

[[nodiscard]] constexpr float Dot(Vec3 left, Vec3 right) noexcept {
    return left.X * right.X + left.Y * right.Y + left.Z * right.Z;
}

[[nodiscard]] constexpr float Dot(Vec4 left, Vec4 right) noexcept {
    return left.X * right.X + left.Y * right.Y + left.Z * right.Z +
           left.W * right.W;
}

[[nodiscard]] constexpr Vec3 Cross(Vec3 left, Vec3 right) noexcept {
    return {
        left.Y * right.Z - left.Z * right.Y,
        left.Z * right.X - left.X * right.Z,
        left.X * right.Y - left.Y * right.X,
    };
}

[[nodiscard]] inline float Length(Vec2 value) noexcept {
    return std::sqrt(Dot(value, value));
}

[[nodiscard]] inline float Length(Vec3 value) noexcept {
    return std::sqrt(Dot(value, value));
}

[[nodiscard]] inline Vec2 Normalize(Vec2 value) noexcept {
    const auto length = Length(value);
    return length > 0.0F ? value * (1.0F / length) : Vec2{};
}

[[nodiscard]] inline Vec3 Normalize(Vec3 value) noexcept {
    const auto length = Length(value);
    return length > 0.0F ? value / length : Vec3{};
}

[[nodiscard]] constexpr Vec3 Lerp(
    Vec3 from,
    Vec3 to,
    float amount) noexcept {
    return from + (to - from) * amount;
}

}  // namespace tye::math

#endif  // TYE_MATH_VECTOR_HPP
