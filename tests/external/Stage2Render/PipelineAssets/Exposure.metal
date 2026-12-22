float4 tye_fullscreen_graph(float2 uv, constant TyeFullscreenFrame& frame,
                            float4 parameters, texture2d<float> scene, texture2d<float> previous) {
    constexpr sampler linear(coord::normalized, address::clamp_to_edge, filter::linear);
    float sum = 0;
    for (uint y = 0; y < 8; ++y) {
        for (uint x = 0; x < 8; ++x) {
            const float3 sampleColor = scene.sample(linear, (float2(x,y) + 0.5) / 8.0).rgb;
            sum += log(max(0.001, dot(sampleColor, float3(0.2126, 0.7152, 0.0722))));
        }
    }
    const float target = clamp(parameters.x / exp(sum / 64.0), parameters.y, parameters.z);
    const float last = previous.read(uint2(0)).r;
    const float weight = 1 - exp(-frame.Temporal.y / max(parameters.w, 0.01));
    return float4(frame.Temporal.w > 0 ? mix(last, target, weight) : target, 0, 0, 1);
}
