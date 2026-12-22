// Recover projected sun coordinates from the perspective frustum rays.
float3 FarRay(float2 ndc,constant TyeFullscreenFrame& f) {
    float4 p=f.WorldFromClip*float4(ndc,1,1);
    return p.xyz-f.CameraPosition.xyz*p.w;
}
float4 tye_fullscreen_graph(float2 uv,constant TyeFullscreenFrame& frame,float4 params,
                            texture2d<float> previous,depth2d<float> depth,device const uint* samples) {
    float sum=0;
    for(uint i=0;i<64;i++)sum+=as_type<float>(samples[i]);
    float target=clamp(1.25*pow(params.x/max(.001,exp(sum/64.)),.85),params.y,params.z);
    float4 last=previous.read(uint2(0));
    float3 forward=FarRay(float2(0),frame);
    float3 right=FarRay(float2(1,0),frame)-forward;
    float3 up=FarRay(float2(0,1),frame)-forward;
    float3 sun=frame.SunDirection.xyz;
    float cosine=dot(normalize(forward),sun);
    float3 offset=sun*length(forward)/max(.001,cosine)-forward;
    float2 center=.5+.5*float2(dot(right,offset)/max(1e-7,dot(right,right)),
                                -dot(up,offset)/max(1e-7,dot(up,up)));
    float visible=0;
    if(cosine>0 && all(center>=0) && all(center<=1)) {
        constexpr sampler point(address::clamp_to_edge,filter::nearest);
        for(int i=0;i<12;i++) {
            float a=float(i)*2.399963;
            float2 tap=center+.011*sqrt((float(i)+.5)/12.)*float2(cos(a)*float(depth.get_height())/float(depth.get_width()),sin(a));
            visible+=step(.99999,depth.sample(point,tap))/12.;
        }
    }
    float delta=frame.Temporal.y;
    float2 weight=frame.Temporal.w>0 ? 1.-exp(-delta/float2(max(params.w,.001),.08)) : float2(1);
    return float4(mix(last.xy,float2(target,visible),weight),clamp(center,-2.,3.));
}
