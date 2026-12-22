float2 WaveSlope(float2 position, float time) {
    float2 slope = float2(0);
    const float2 directions[] = {
        float2(0.98,0.20), float2(-0.42,0.91), float2(0.22,0.97), float2(0.73,-0.68)};
    const float frequencies[] = {0.65,1.27,2.97,5.82};
    const float amplitudes[] = {0.21,0.12,0.058,0.025};
    for (uint wave = 0; wave < 4; ++wave) {
        const float phase = dot(position,directions[wave]) * frequencies[wave] -
            time * sqrt(9.81 * frequencies[wave]);
        slope += directions[wave] * (cos(phase) * amplitudes[wave]);
    }
    return slope;
}

float4 tye_mesh_graph(TyeMeshSurface surface, constant TyeFullscreenFrame& frame,
                      float4 parameters, texture2d<float> reflection) {
    constexpr sampler linear(coord::normalized, address::clamp_to_edge, filter::linear);
    const float3 toEye = normalize(frame.CameraPosition.xyz - surface.World);
    const float2 slope = WaveSlope(surface.World.xz,frame.Temporal.x);
    const float3 normal = normalize(float3(-slope.x,1,-slope.y));
    const float facing = max(dot(normal,toEye),0.0);
    const float fresnel = 0.02 + 0.98 * pow(1.0 - facing,5.0);
    const float2 distorted = surface.ScreenUV + slope * float2(1,-0.54) *
        (parameters.x * mix(0.35,1.0,facing));
    const float3 mirrored = reflection.sample(linear,distorted).rgb;
    float3 shaded = mix(surface.BaseColor.rgb, mirrored,
                        saturate((0.07 + fresnel * 0.93) * parameters.y));
    if (frame.SunDirection.w > 0.0) {
        const float3 halfway = normalize(toEye + frame.SunDirection.xyz);
        const float glint = pow(max(dot(halfway,normal),0.0),135.0);
        shaded += parameters.z * glint * frame.SunRadiance.rgb;
    }
    return float4(shaded,1.0);
}
