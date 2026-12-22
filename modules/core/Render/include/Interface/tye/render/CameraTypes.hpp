#ifndef TYE_RENDER_CAMERA_TYPES_HPP
#define TYE_RENDER_CAMERA_TYPES_HPP

#include <array>
#include <cstdint>

namespace tye::render {

enum class ProjectionKind : std::uint8_t { Perspective, Orthographic };

struct CameraPose final {
    std::array<float, 3> Eye{};
    std::array<float, 3> Forward{0, 0, -1};
    std::array<float, 3> Up{0, 1, 0};
    friend bool operator==(const CameraPose&, const CameraPose&) = default;
};

struct CameraLens final {
    ProjectionKind Kind = ProjectionKind::Perspective;
    float Aspect = 1;
    float VerticalFovRadians = 1.0471975512f;
    float OrthographicHeight = 2;
    float Near = 0.05f;
    float Far = 250;
    friend bool operator==(const CameraLens&, const CameraLens&) = default;
};

} // namespace tye::render
#endif
