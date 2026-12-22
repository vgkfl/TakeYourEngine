float4 tye_fullscreen(float2 uv, texture2d<float>, float4 transmission) {
    const float2 position = abs(uv - 0.5);
    const bool first = position.x < 0.25 && position.y < 0.25;
    const bool second = abs(uv.x - 0.625) < 0.125 && position.y < 0.25;
    const float4 clear = float4(1);
    return (first ? transmission : clear) * (second ? transmission : clear);
}
