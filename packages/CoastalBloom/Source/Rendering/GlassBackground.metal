float4 tye_fullscreen_graph(float2 uv, constant TyeFullscreenFrame& frame,
                            float4 parameters, texture2d<float> scene) {
    constexpr sampler filtered(coord::normalized,address::clamp_to_edge,filter::linear);
    return scene.sample(filtered,uv);
}
