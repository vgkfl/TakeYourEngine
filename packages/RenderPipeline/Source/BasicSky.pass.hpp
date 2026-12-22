#pragma once
#include <RenderPipeline/include/Support/tye/render_pipeline/Pipeline.hpp>
inline tye::render_pipeline::PassType tye_pass_BasicSky() {
    return {"Basic.Sky",R"pass({"schemaVersion": 1, "operation": "Sky", "color": "Color@Clear", "depth": "Depth@Clear"})pass"};
}
