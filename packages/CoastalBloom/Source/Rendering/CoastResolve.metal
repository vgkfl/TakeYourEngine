float grainHash(float2 p){return fract(52.9829189*fract(dot(p,float2(.06711056,.00583715))));}
// Edge-directed antialiasing on display RGB. Leave low contrast texture intact.
float4 tye_fullscreen_graph(float2 uv, constant TyeFullscreenFrame& frame,
                            float4 parameters, texture2d<float> source) {
    constexpr sampler s(coord::normalized,address::clamp_to_edge,filter::linear);
    const float2 px=1./float2(source.get_width(),source.get_height());
    const float3 weights=float3(.299,.587,.114);
    const float3 center=source.sample(s,uv).rgb;
    const float m=dot(weights,center);
    float nw=dot(weights,source.sample(s,uv+px*float2(-1,-1)).rgb);
    float ne=dot(weights,source.sample(s,uv+px*float2(1,-1)).rgb);
    float sw=dot(weights,source.sample(s,uv+px*float2(-1,1)).rgb);
    float se=dot(weights,source.sample(s,uv+px).rgb);
    float low=min(m,min(min(nw,ne),min(sw,se)));
    float high=max(m,max(max(nw,ne),max(sw,se)));
    float3 result=center;
    if(high-low>=max(.03125,high*parameters.y)){
    float2 axis=float2(sw+se-nw-ne,nw+sw-ne-se);
    float reduce=max(.0078125,(nw+ne+sw+se)*.03125);
    axis=clamp(axis/(min(abs(axis.x),abs(axis.y))+reduce),-8.,8.)*px;
    float3 a=.5*(source.sample(s,uv-axis/6.).rgb+source.sample(s,uv+axis/6.).rgb);
    float3 b=a*.5+.25*(source.sample(s,uv-axis*.5).rgb+source.sample(s,uv+axis*.5).rgb);
    float3 edge=dot(weights,b)<low || dot(weights,b)>high ? a : b;
    result=mix(center,edge,saturate(parameters.z));
    }
    float3 blur=.25*(source.sample(s,uv+px).rgb+source.sample(s,uv-px).rgb+
        source.sample(s,uv+px*float2(-1,1)).rgb+source.sample(s,uv+px*float2(1,-1)).rgb);
    result+=(center-blur)*parameters.w*(1.-smoothstep(.04,.22,high-low));
    float2 seed=floor(uv*frame.OutputSize.xy)+fract(frame.Temporal.x*float2(7.31,17.13))*311.;
    float g=grainHash(seed)+grainHash(seed.yx+57.3)-1.;
    float l=dot(result,weights);
    result+=g*parameters.x*mix(1.,.3,smoothstep(.25,.9,l))*(.35+.65*smoothstep(0.,.08,l));
    result+=(grainHash(seed*1.37+11.)+grainHash(seed*.71+3.)-1.)/255.;
    return float4(saturate(result),1);
}
