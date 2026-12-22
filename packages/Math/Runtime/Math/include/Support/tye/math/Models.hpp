#ifndef TYE_MATH_MODELS_HPP
#define TYE_MATH_MODELS_HPP

#include <cstdint>

#include <Math/include/Support/tye/math/Geometry.hpp>
#include <Math/include/Support/tye/math/Matrix.hpp>

namespace tye::math {

struct TransformModel {
    Vec3 Position{};
    float Padding0 = 0.0F;
    Quaternion Rotation{};
    Vec3 Scale{1.0F, 1.0F, 1.0F};
    float Padding1 = 0.0F;
};

enum class ProjectionKind : std::uint8_t {
    Perspective,
    Orthographic,
};

struct CameraModel {
    ProjectionKind Projection = ProjectionKind::Perspective;
    std::uint8_t Reserved0 = 0;
    std::uint16_t Reserved1 = 0;
    float VerticalFieldOfViewRadians = 1.0471975512F;
    float OrthographicHeight = 10.0F;
    float NearPlane = 0.1F;
    float FarPlane = 1000.0F;
    float AspectRatio = 16.0F / 9.0F;
};

enum class LightKind : std::uint8_t {
    Directional,
    Point,
    Spot,
};

struct ColorLinear {
    float R = 1.0F;
    float G = 1.0F;
    float B = 1.0F;
    float A = 1.0F;
};

struct LightModel {
    LightKind Kind = LightKind::Directional;
    std::uint8_t CastShadows = 1;
    std::uint16_t Reserved = 0;
    ColorLinear Color{};
    float Intensity = 1.0F;
    float Range = 10.0F;
    float InnerConeRadians = 0.35F;
    float OuterConeRadians = 0.7F;
};

[[nodiscard]] inline Mat4 ProjectionMatrix(
    const CameraModel& camera) noexcept {
    if (camera.Projection == ProjectionKind::Orthographic) {
        const auto halfHeight = camera.OrthographicHeight * 0.5F;
        const auto halfWidth = halfHeight * camera.AspectRatio;
        return Orthographic(
            -halfWidth,
            halfWidth,
            -halfHeight,
            halfHeight,
            camera.NearPlane,
            camera.FarPlane);
    }
    return Perspective(
        camera.VerticalFieldOfViewRadians,
        camera.AspectRatio,
        camera.NearPlane,
        camera.FarPlane);
}

[[nodiscard]] inline Mat4 LocalMatrix(
    const TransformModel& transform) noexcept {
    return Compose(
        transform.Position,
        transform.Rotation,
        transform.Scale);
}

}  // namespace tye::math

#endif  // TYE_MATH_MODELS_HPP
