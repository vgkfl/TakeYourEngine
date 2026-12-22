#pragma once
#include <cstdint>

namespace tye::render {
inline constexpr std::uint32_t MaxLights = 16;
enum class LightKind : std::uint32_t { Directional, Point, Spot };

// Author colors are sRGB; intensity is a linear multiplier. Direction is the
// world-space direction travelled by light rays, not the direction to the sun.
// These values contain no GPU identity and can be saved as ordinary fields.
struct Light final {
    LightKind Kind = LightKind::Directional;
    float Color[3]{1, 1, 1};
    float Intensity = 1;
    float Position[3]{};
    float Range = 10;
    float Direction[3]{0, -1, 0};
    float InnerCos = 0.94f;
    float OuterCos = 0.86f;
    std::uint32_t Enabled = 1;
};

// The builtin procedural sky follows Infernux v0.4.0 SceneEnvironment and
// skybox_procedural.frag. The environment belongs to this World, not a shared
// mutable builtin material. It has no Transform or renderable mesh.
struct Environment final {
    std::uint32_t SkyEnabled = 0;
    float SkyTop[3]{0.431f, 0.494f, 0.612f};
    float SkyHorizon[3]{0.651f, 0.725f, 0.816f};
    float SkyGround[3]{0.345f, 0.345f, 0.345f};
    float Exposure = 1;
    float AmbientIntensity = 1;
};
} // namespace tye::render
