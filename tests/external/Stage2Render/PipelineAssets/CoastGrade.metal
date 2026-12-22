float4 tye_fullscreen_graph(float2 uv, constant TyeFullscreenFrame& frame,
                            float4 parameters, texture2d<float> scene, texture2d<float> bloom,
                            texture2d<float> exposure) {
    constexpr sampler linear(coord::normalized, address::clamp_to_edge, filter::linear);
    float3 color = scene.sample(linear,uv).rgb + bloom.sample(linear,uv).rgb * parameters.x;
    color *= exposure.read(uint2(0)).r;
    const float luminance = dot(color, float3(0.2126,0.7152,0.0722));
    const float3 tint = mix(float3(0.8,1.02,1.13),float3(1.14,0.98,0.83),smoothstep(0.08,0.9,luminance));
    color = mix(float3(luminance),color,parameters.z) * tint;
    color = saturate((color * (2.51 * color + 0.03)) / (color * (2.43 * color + 0.59) + 0.14));
    color = pow(color, float3(1.0 / 2.2));
    const float vignette = smoothstep(0.15,0.68,length((uv - 0.5) * float2(1,0.92)));
    color *= 1.0 - parameters.y * vignette;
    const float noise = fract(sin(dot(floor(uv * frame.OutputSize.xy), float2(12.9898,78.233))) * 43758.5453);
    color += (noise - 0.5) * parameters.w;
    return float4(saturate(color), 1);
}
