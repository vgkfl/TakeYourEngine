float4 tye_fullscreen_graph(float2 uv, constant TyeFullscreenFrame& frame,
                            float4 parameters, texture2d<float> input) {
    constexpr sampler linear(coord::normalized, address::clamp_to_edge, filter::linear);
    const float2 texel = 1.0 / float2(input.get_width(), input.get_height());
    float3 color = float3(0);
    float total = 0;
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            const float weight = float((2 - abs(x)) * (2 - abs(y)));
            const float3 sampleColor = input.sample(linear, uv + texel * float2(x, y)).rgb;
            color += max(sampleColor - parameters.x, 0.0) * weight;
            total += weight;
        }
    }
    return float4(color / total, 1);
}
