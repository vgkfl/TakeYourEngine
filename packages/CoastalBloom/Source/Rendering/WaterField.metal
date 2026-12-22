// R signed metres, G falloff, BA horizontal velocity.
float4 tye_fullscreen_graph(float2 uv,constant TyeFullscreenFrame& frame,float4 params,
                            device const uint* data) {
    device const float4* rows=reinterpret_cast<device const float4*>(data);
    float4 bounds=rows[0];
    if (bounds.z<=0 || bounds.w<=0) return float4(8,0,0,0);
    float2 p=bounds.xy+uv*bounds.zw;
    uint2 tile=min(uint2(uv*float2(8,16)),uint2(7,15));
    uint2 span=uint2(rows[1+tile.y*8+tile.x].xy);
    float best=64.,side=1.;
    float2 speed=0.;
    for (uint i=0;i<span.y;++i) {
        uint k=span.x+i*2;
        float4 seg=rows[k];
        float2 ab=seg.zw-seg.xy,ap=p-seg.xy;
        float2 d=ap-ab*saturate(dot(ap,ab)/max(dot(ab,ab),1.e-9));
        float r2=dot(d,d);
        if (r2<best) {
            best=r2;
            float4 motion=rows[k+1];
            side=dot(motion.xy,d)<0.?-1.:1.;
            speed=motion.zw;
        }
    }
    float dist=sqrt(best);
    return float4(side*dist,saturate(params.x)*(1.-smoothstep(0.,8.,dist)),speed);
}
