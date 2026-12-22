#pragma once

#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>

namespace tye::render_ecs {

struct Camera final {
    std::uint64_t PipelineHigh = 0;
    std::uint64_t PipelineLow = 0;
    std::uint64_t View = 0;
    std::uint32_t Enabled = 0;
    float VerticalFov = 1.04719755f;
    float Near = 0.05f;
    float Far = 250.f;
    float OrthographicHeight = 0.f;
};

inline constexpr TypeId CameraType = MakeTypeId("tye.render.component.camera");
inline constexpr TypeId CameraLayout = MakeTypeId("tye.render.camera.v1|pipeline:u64x2|view:u64|enabled:u32|lens:f32x4|size48");
static_assert(sizeof(Camera) == 48);

} // namespace tye::render_ecs
