float4 tye_fullscreen_graph(float2 uv,constant TyeFullscreenFrame& frame,float4 parameters,
    texture2d<float> src, texture2d<float> exposure) {
    constexpr sampler linear(address::clamp_to_edge,filter::linear);
    float threshold=parameters.y/max(.2,exposure.read(uint2(0)).r);
    float3 total=0;
    float weight=0;
    for(int i=-7;i<=7;++i){
        float w=exp(-float(i*i)/18.);
        float3 c=src.sample(linear,uv+float2(parameters.x*i*frame.OutputSize.z,0)).rgb;
        total+=max(c-threshold,0.)*w;
        weight+=w;
    }
    return float4(total/weight,1);
}
