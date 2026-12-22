#pragma once
#include <RenderPipeline/include/Support/tye/render_pipeline/Pipeline.hpp>

inline tye::render_pipeline::PassType tye_pass_CoastalMeter() {
    return {"Coastal.Meter",R"pass({
  "schemaVersion": 1,
  "operation": "NativeCompute",
  "inputs": [
    "Scene@Opaque"
  ],
  "buffers": [
    {
      "write": "LuminanceSamples"
    }
  ],
  "native": {
    "platform": "macOS",
    "backend": "Metal",
    "capability": "coastal.render.exposure",
    "entry": "coastal.render.exposure.meter"
  }
})pass"};
}
