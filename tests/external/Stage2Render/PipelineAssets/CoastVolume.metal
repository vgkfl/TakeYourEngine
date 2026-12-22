float SolarVisibility(float3 point, constant TyeFullscreenFrame& frame, depth2d<float> shadowMap) {
    if (frame.SunRadiance.w == 0.0) return 1.0;
    const float4 clip = frame.ShadowClipFromWorld * float4(point, 1);
    if (clip.w <= 0) return 1.0;
    const float3 projected = clip.xyz / clip.w;
    if (any(abs(projected.xy) > 1.0) || projected.z < 0.0 || projected.z > 1.0) return 1.0;
    constexpr sampler shadow(coord::normalized, address::clamp_to_edge,
                             filter::linear, compare_func::less_equal);
    const float2 uv = float2(projected.x * 0.5 + 0.5, 0.5 - projected.y * 0.5);
    return shadowMap.sample_compare(shadow, uv, projected.z - 0.0015);
}

float4 tye_fullscreen_graph(float2 uv, constant TyeFullscreenFrame& frame, float4 parameters,
                            texture2d<float> sceneDepth, depth2d<float> shadowMap) {
    constexpr sampler nearest(coord::normalized, address::clamp_to_edge, filter::nearest);
    const float depth = sceneDepth.sample(nearest, uv).r;
    const float4 clip = frame.WorldFromClip * float4(2 * uv.x - 1, 1 - 2 * uv.y, depth, 1);
    const float3 fromCamera = clip.xyz / clip.w - frame.CameraPosition.xyz;
    const float3 direction = normalize(fromCamera);
    const float distance = min(length(fromCamera), parameters.y * (depth < 0.99999 ? 1.0 : 0.7));
    const float phase = 0.19 + 0.81 * pow(max(dot(direction, frame.SunDirection.xyz),0.0),12.0);
    float3 scattered = float3(0);
    float transmission = 1;
    float last = 0;
    for (uint i = 0; i < 16; ++i) {
        const float fraction = float(i + 1) / 16.0;
        const float next = distance * fraction * (0.35 + 0.65 * fraction);
        const float3 point = frame.CameraPosition.xyz + direction * (last + next) * 0.5;
        const float density = parameters.x * (0.27 + 0.73 * exp(-max(point.y,0.0) / 5.5));
        const float stepTransmit = exp(-density * (next - last));
        const float visibility = SolarVisibility(point, frame, shadowMap);
        const float3 glow = frame.SunRadiance.rgb * (visibility * phase * parameters.w);
        scattered += transmission * (1 - stepTransmit) * (float3(parameters.z) + glow);
        transmission *= stepTransmit;
        last = next;
    }
    return float4(scattered, transmission);
}
