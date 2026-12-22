float4 tye_fullscreen(float2 uv, texture2d<float> transmission, float4 light) {
    constexpr sampler readTexel(coord::normalized, address::clamp_to_edge, filter::nearest);
    return transmission.sample(readTexel, uv) * light;
}
