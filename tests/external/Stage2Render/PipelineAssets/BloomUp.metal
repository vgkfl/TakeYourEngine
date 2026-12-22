float4 tye_fullscreen_graph(float2 uv, constant TyeFullscreenFrame& frame,
                            float4 parameters, texture2d<float> detail, texture2d<float> coarse) {
    constexpr sampler linear(coord::normalized, address::clamp_to_edge, filter::linear);
    const float2 texel = 1.0 / float2(coarse.get_width(), coarse.get_height());
    float3 wide = float3(0);
    for (int x = -2; x <= 2; ++x) {
        wide += coarse.sample(linear, uv + texel * float2(x * 2.5, 0)).rgb * float(3 - abs(x));
    }
    return float4(detail.sample(linear, uv).rgb * 0.55 + wide * 0.05, 1);
}
