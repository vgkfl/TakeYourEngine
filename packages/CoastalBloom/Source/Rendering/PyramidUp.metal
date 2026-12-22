float4 tye_fullscreen_graph(float2 uv,constant TyeFullscreenFrame& frame,float4 parameters,
    texture2d<float> fine, texture2d<float> coarse) {
    constexpr sampler linear(address::clamp_to_edge,filter::linear);
    float2 stepUV=1./float2(coarse.get_width(),coarse.get_height());
    float3 total=0;
    for(int y=-1;y<=1;y++)for(int x=-1;x<=1;x++){
        total+=coarse.sample(linear,uv+stepUV*float2(x,y)).rgb*float((2-abs(x))*(2-abs(y)));
    }
    return float4(mix(fine.sample(linear,uv).rgb,total/16.,parameters.x),1);
}
