void tye_compute_graph(uint index, constant TyeFullscreenFrame& frame, float4 parameters,
                       texture2d<float> scene, device uint* samples) {
    constexpr sampler linear(coord::normalized,address::clamp_to_edge,filter::linear);
    const float2 uv = (float2(index % 8,index / 8) + 0.5) / 8.0;
    const float luminance = dot(scene.sample(linear,uv,level(0)).rgb,float3(0.2126,0.7152,0.0722));
    samples[index] = as_type<uint>(log(max(0.001,luminance)));
}
