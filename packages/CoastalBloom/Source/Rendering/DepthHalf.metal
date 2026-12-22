float4 tye_fullscreen_graph(float2 uv, constant TyeFullscreenFrame& frame,
                            float4 parameters, depth2d<float> sceneDepth) {
    const uint2 extent(sceneDepth.get_width(), sceneDepth.get_height());
    const uint2 base = min(uint2(uv * frame.OutputSize.xy) * 2u, extent - 1u);
    // Match the lower left texel of the reference's 2x2 block in Metal coordinates.
    float nearest = sceneDepth.read(min(base + uint2(0,1), extent - 1u));
    return float4(nearest, 0, 0, 1);
}
