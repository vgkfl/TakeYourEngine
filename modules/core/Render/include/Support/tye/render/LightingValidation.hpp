#pragma once
#include <Render/include/Interface/tye/render/RenderControlApi.hpp>
#include <algorithm>
#include <cmath>

namespace tye::render {
// Shared by authoring and publication. An invalid edit can be rejected before
// replacing the component that a later Render command will consume.
inline bool ValidLighting(const LightingView& view) noexcept {
    if (auto volumes=ReadVolumes(view)) {
        for (const auto& item:volumes->Items) {
            if (!(item.Strength>=0 && item.Strength<=8 && item.Fade>=0 &&
                  std::isfinite(item.Fade) && item.Parallax>=0 && item.Parallax<=1)) return false;
            for (unsigned i=0;i<3;++i)
                if (!(item.Tint[i]>=0 && item.Tint[i]<=4) || !std::isfinite(item.Lower[i]) || !std::isfinite(item.Upper[i]) ||
                    !std::isfinite(item.Position[i]) || (item.Strength>0 &&
                    (!(item.Upper[i]>item.Lower[i]) || item.Position[i]<item.Lower[i] ||
                      item.Position[i]>item.Upper[i]))) return false;
            for (auto word:item.Map) if ((word>>24)>140) return false;
        }
    }
    if (auto probes=ReadProbes(view)) {
        if (!(probes->SkyStrength>=0 && probes->SkyStrength<=8 &&
              probes->LocalStrength>=0 && probes->LocalStrength<=8)) return false;
        for (unsigned i=0;i<3;++i)
            if (!std::isfinite(probes->LocalMin[i]) || !std::isfinite(probes->LocalMax[i]) ||
                (probes->LocalStrength>0 && probes->LocalMax[i]<=probes->LocalMin[i])) return false;
        for (const auto& map:probes->Maps)
            for (auto value:map) if ((value>>24)>140) return false;
    } else if (view.StructSize!=sizeof(view)) return false;
    if (view.Count > MaxLights ||
        (view.Count && !view.Lights) ||
        view.Sky.SkyEnabled > 1 || !std::isfinite(view.Sky.Exposure) ||
        view.Sky.Exposure < 0 || view.Sky.Exposure > 8 ||
        !std::isfinite(view.Sky.AmbientIntensity) ||
        view.Sky.AmbientIntensity < 0 || view.Sky.AmbientIntensity > 8) return false;
    const auto color = [](const float* rgb) {
        return std::all_of(rgb, rgb + 3, [](float v) {
            return std::isfinite(v) && v >= 0 && v <= 1;
        });
    };
    if (!color(view.Sky.SkyTop) || !color(view.Sky.SkyHorizon) ||
        !color(view.Sky.SkyGround)) return false;
    for (std::uint32_t i = 0; i < view.Count; ++i) {
        const auto& light = view.Lights[i];
        if (light.Kind > LightKind::Spot || light.Enabled > 1 ||
            !color(light.Color) || !std::isfinite(light.Intensity) ||
            light.Intensity < 0 || light.Intensity > 100000 ||
            !std::all_of(light.Position, light.Position + 3,
                [](float v) { return std::isfinite(v); }) ||
            !std::all_of(light.Direction, light.Direction + 3,
                [](float v) { return std::isfinite(v); }) ||
            !std::isfinite(light.Range) || light.Range <= 0 ||
            !std::isfinite(light.InnerCos) || !std::isfinite(light.OuterCos) ||
            light.OuterCos < -1 || light.InnerCos > 1 ||
            light.InnerCos <= light.OuterCos) return false;
        const double length = double(light.Direction[0]) * light.Direction[0] +
            double(light.Direction[1]) * light.Direction[1] +
            double(light.Direction[2]) * light.Direction[2];
        if (!std::isfinite(length) || length < 1e-12) return false;
    }
    return true;
}
} // namespace tye::render
