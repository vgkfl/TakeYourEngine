#pragma once
#include <RenderPipeline/include/Support/tye/render_pipeline/Pipeline.hpp>

inline tye::render_pipeline::PassType tye_pass_CoastalBloom() {
    return {"Coastal.Bloom",R"pass({
  "schemaVersion": 1,
  "operation": "FullscreenGraph",
  "inputs": [
    "BloomHalf@BloomExtract",
    "BloomQuarter@BloomDown"
  ],
  "color": "BloomCombined",
  "materials": [
    "BloomUp.fullscreen.json"
  ]
})pass"};
}
