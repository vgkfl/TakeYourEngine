float4 tye_fullscreen_graph(float2 uv, constant TyeFullscreenFrame& frame, float4 parameters,
                            texture2d<float> source, texture2d<float> depth) {
    constexpr sampler point(address::clamp_to_edge,filter::nearest);
    float2 axis=frame.OutputSize.zw*parameters.xy;
    float2 zw=float2(frame.WorldFromClip[2].w,frame.WorldFromClip[3].w);
    float center=1./max(1./300.,zw.x*depth.sample(point,uv).r+zw.y);
    float4 sum=0.; float weights=0.;
    for(int i=-3;i<=3;++i) {
        float2 at=uv+axis*float(i);
        float z=1./max(1./300.,zw.x*depth.sample(point,at).r+zw.y);
        float weight=(1.-abs(float(i))*.22)*saturate(1.-abs(z-center)/(max(parameters.z,0.)*center+.02));
        sum+=source.sample(point,at)*weight;
        weights+=weight;
    }
    return float4(sum/weights);
}
