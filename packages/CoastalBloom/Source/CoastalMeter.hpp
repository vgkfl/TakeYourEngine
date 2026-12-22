#pragma once
#include <Render/include/Interface/tye/render/GpuGraph.hpp>

namespace coastal {
inline constexpr auto NativeMeterCapability = tye::MakeTypeId("coastal.render.exposure");
inline constexpr auto NativeMeterEntry = tye::MakeTypeId("coastal.render.exposure.meter");
extern const tye::render::NativeGpuPassApi NativeMeterApi;
}
