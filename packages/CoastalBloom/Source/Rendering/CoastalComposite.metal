float4 tye_fullscreen_graph(float2 uv, constant TyeFullscreenFrame& frame, float4 p,
                            texture2d<float> scene, texture2d<float> bloom, device const uint* meter) {
    constexpr sampler linear(coord::normalized,address::clamp_to_edge,filter::linear);
    float light=0;
    for (uint i=0;i<64;++i) light+=as_type<float>(meter[i]);
    float exposure=clamp(.18/exp(light/64),.5,2.);
    float3 hdr=(scene.sample(linear,uv).rgb+p.x*bloom.sample(linear,uv).rgb)*exposure;
    return float4(hdr/(1.+hdr),1);
}
