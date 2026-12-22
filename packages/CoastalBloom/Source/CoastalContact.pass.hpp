#pragma once
#include <RenderPipeline/include/Support/tye/render_pipeline/Pipeline.hpp>

// A zeroed buffer is a valid empty waterline until a project supplies a collector.
static inline tye::render_pipeline::PassType tye_pass_CoastalContact() {
    return {"Coastal.WaterContact",R"pass({"schemaVersion":1,"operation":"Upload","trigger":"manual","buffers":[{"write":"WaterSegments"}]})pass"};
}
