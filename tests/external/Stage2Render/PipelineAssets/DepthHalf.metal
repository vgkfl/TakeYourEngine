float4 tye_fullscreen_graph(float2 uv, constant TyeFullscreenFrame& frame,
                            float4 parameters, depth2d<float> sceneDepth) {
    const uint2 extent(sceneDepth.get_width(), sceneDepth.get_height());
    const uint2 base = min(uint2(uv * frame.OutputSize.xy) * 2u, extent - 1u);
    float nearest = 1.0;
    for (uint y = 0; y < 2; ++y) {
        for (uint x = 0; x < 2; ++x) {
            nearest = min(nearest, sceneDepth.read(min(base + uint2(x, y), extent - 1u)));
        }
    }
    return float4(nearest, 0, 0, 1);
}
