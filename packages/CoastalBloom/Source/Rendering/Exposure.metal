float4 tye_fullscreen_graph(float2 uv, constant TyeFullscreenFrame& frame,
                            float4 parameters, texture2d<float> previous,
                            device const uint* samples) {
    float sum = 0;
    for (uint i = 0; i < 64; ++i) sum += as_type<float>(samples[i]);
    const float target = clamp(parameters.x / exp(sum / 64.0), parameters.y, parameters.z);
    const float last = previous.read(uint2(0)).r;
    const float weight = 1 - exp(-frame.Temporal.y / max(parameters.w, 0.01));
    return float4(frame.Temporal.w > 0 ? mix(last, target, weight) : target, 0, 0, 1);
}
