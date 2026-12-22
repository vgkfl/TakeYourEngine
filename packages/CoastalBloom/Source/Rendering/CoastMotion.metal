float4 tye_fullscreen_graph(float2 uv, constant TyeFullscreenFrame& frame, float4 parameters,
                            texture2d<float> scene, depth2d<float> depth) {
    constexpr sampler nearest(coord::normalized, address::clamp_to_edge, filter::nearest);
    constexpr sampler linear(coord::normalized, address::clamp_to_edge, filter::linear);
    const float4 center = scene.sample(linear,uv);
    if (parameters.x == 0 || frame.Temporal.z == 0.0) return center;
    const float z = depth.sample(nearest,uv);
    if (z >= 0.99999) return center;
    const float4 world = frame.WorldFromClip * float4(2 * uv.x - 1, 1 - 2 * uv.y, z, 1);
    const float4 oldClip = frame.PreviousClipFromWorld * world;
    if (oldClip.w <= 0.0) return center;
    const float2 oldUv = oldClip.xy / oldClip.w * float2(0.5,-0.5) + 0.5;
    float2 velocity = (uv - oldUv) * min(0.5, parameters.x / max(0.001,frame.Temporal.y));
    const float motion = length(velocity);
    if (motion * frame.OutputSize.y < 0.75) return center;
    velocity *= min(1.0, parameters.y / motion);
    float3 color = center.rgb;
    float weight = 1;
    for (int i = -4; i <= 4; ++i) {
        const float2 sampleUv = uv + velocity * (float(i) / 8.0);
        if (depth.sample(nearest,sampleUv) < 0.99999) {
            color += scene.sample(linear,sampleUv).rgb;
            weight += 1;
        }
    }
    return float4(color / weight, center.a);
}
