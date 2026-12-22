Texture2D<float4> SourceColor : register(t0, space0);
SamplerState SourceSampler : register(s0, space0);
cbuffer PassParameters : register(b0, space0) {
    float4 Parameters;
};

float4 MainPS(float2 uv : TEXCOORD0) : SV_Target0 {
    float4 color = SourceColor.Sample(SourceSampler, uv);
    float gray = dot(color.rgb, float3(0.2126, 0.7152, 0.0722));
    return float4(lerp(color.rgb, gray.xxx, saturate(Parameters.x)), color.a);
}
