// Reconstruct view space from the inverse projection, independent of world orientation.
// The depth buffer remains in Metal device coordinates for glass and fog.
float viewZ(float d, constant TyeFullscreenFrame& frame) {
    return 1.0 / max(1e-6, frame.WorldFromClip[2].w*d + frame.WorldFromClip[3].w);
}
float3 positionAt(float2 uv, float2 slope, texture2d<float> depth, constant TyeFullscreenFrame& frame) {
    constexpr sampler point(address::clamp_to_edge,filter::nearest);
    float z=viewZ(depth.sample(point,uv).r,frame);
    return float3((uv*2.-1.)*slope*z,-z);
}
float4 tye_fullscreen_graph(float2 uv, constant TyeFullscreenFrame& frame,
                            float4 parameters, texture2d<float> depth) {
    float2 slope=float2(length(frame.WorldFromClip[0].xyz),length(frame.WorldFromClip[1].xyz));
    float3 p=positionAt(uv,slope,depth,frame);
    float z=-p.z;
    if (z<.05 || z>140. || parameters.x<=0. || parameters.y<=0.) return float4(1.);
    float2 tx=frame.OutputSize.zw;
    float2 x=float2(tx.x,0),y=float2(0,tx.y);
    float3 l=p-positionAt(uv-x,slope,depth,frame),r=positionAt(uv+x,slope,depth,frame)-p;
    float3 u=p-positionAt(uv-y,slope,depth,frame),d=positionAt(uv+y,slope,depth,frame)-p;
    float3 normal=cross(abs(l.z)<abs(r.z)?l:r,abs(u.z)<abs(d.z)?u:d);
    normal*=rsqrt(max(dot(normal,normal),1e-20));
    float radius=parameters.x*(.6+.4*saturate(z/12.));
    float footprint=clamp(radius/(2.*z*slope.y),min(3.*tx.y,.14),.14);
    float2 pixel=frame.OutputSize.xy*float2(uv.x,1.-uv.y);
    float rotation=fract(52.9829189*fract(dot(pixel,float2(.06711056,.00583715))));
    int samples=int(clamp(parameters.z,1.,32.));
    float sum=0.;
    for(int i=0;i<samples;++i) {
        float a=(float(i)+.5)/float(samples);
        float theta=(3.*a+rotation)*6.2831853;
        float2 at=uv+float2(cos(theta)*slope.y/slope.x,-sin(theta))*(a*footprint);
        float3 v=positionAt(at,slope,depth,frame)-p;
        float vv=dot(v,v);
        float falloff=saturate(1.-vv/max(radius*radius,1e-8));
        sum+=falloff*falloff*falloff*max(dot(v,normal)-(.015+.004*z),0.)/(vv+.004);
    }
    float occlusion=saturate(parameters.y*sum*5./float(samples));
    return float4(1.-saturate(parameters.w)*occlusion*(1.-smoothstep(70.,140.,z)));
}
