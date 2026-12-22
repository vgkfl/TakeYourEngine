#pragma once
#include <RenderPipeline/include/Support/tye/render_pipeline/Pipeline.hpp>
inline tye::render_pipeline::PassType tye_pass_BasicForward() {
    return {"Basic.Forward",R"pass({"schemaVersion": 1, "operation": "Forward", "color": "Color@Sky", "depth": "Depth@Sky", "shadow": "Shadow@Shadow"})pass"};
}
