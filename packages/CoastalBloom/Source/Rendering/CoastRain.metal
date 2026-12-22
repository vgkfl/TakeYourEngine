float2 rainSeed(float2 p) {
    uint2 q=uint2(int2(p));
    uint h=q.x*1597334677u+q.y*3812015801u;
    h=(h^(h>>16))*2246822519u;
    return float2(h&65535u,h>>16)/65536.;
}
float rainOpen(float3 p) {
    if(p.y>9.5 || p.x< -16 || p.x>12 || p.z< -28 || p.z> -11) return 1.;
    // Drips through gaps in the workshop roof.
    return step(.94,rainSeed(floor(p.xz*float2(.8,.35))).y);
}
float4 tye_fullscreen_graph(float2 uv,constant TyeFullscreenFrame& f,float4 params,
                           texture2d<float> src,depth2d<float> depth) {
    constexpr sampler point(address::clamp_to_edge,filter::nearest);
    constexpr sampler linear(address::clamp_to_edge,filter::linear);
    float aspect=f.OutputSize.x/f.OutputSize.y;
    float2 c=(uv-.5)*float2(aspect,1.);
    float2 offset=(uv-.5)*params.w*(4.*dot(c,c)/(1.+aspect*aspect));
    float3 color=float3(src.sample(linear,uv+offset).r,src.sample(point,uv).g,src.sample(linear,uv-offset).b);
    float4 h=f.WorldFromClip*float4(uv*float2(2,-2)+float2(-1,1),depth.sample(point,uv),1);
    float3 hit=h.xyz/h.w;
    float3 eye=f.CameraPosition.xyz;
    float3 ray=normalize(hit-eye);
    float farT=length(hit-eye), t=f.Temporal.x;
    float rain=0;
    // Intersect the visible ray with world-space sheets facing each horizontal axis.
    for(int axis=0;axis<2;axis++){
        int k=axis*2,other=2-k;
        if(abs(ray[k])<.24)continue;
        float dir=sign(ray[k]);
        float boundary=(floor(eye[k]/2.)+step(0.,dir))*2.;
        for(int n=0;n<8;n++){
            float plane=boundary+dir*float(n)*2.;
            float d=(plane-eye[k])/ray[k];
            if(d>farT)break;
            float3 p=eye+ray*d;
            float2 grid=float2((p[other]-.17*p.y)*2.,(p.y+params.z*t)*.42);
            float2 seed=rainSeed(floor(grid)+plane*139.);
            float2 dv=abs(fract(grid)-(.1+.8*seed));
            float width=max(.004,d*f.OutputSize.w*1.8);
            float line=(1.-smoothstep(.0,width,dv.x))*(1.-smoothstep(.0,.07,dv.y));
            rain+=line*rainOpen(p)*smoothstep(.8,2.,d)*(1.-smoothstep(9.,16.,d))*.008/width;
        }
    }
    // Ray/ground proximity bounds the small ballistic crowns in world space.
    float splash=0;
    if(ray.y<-.04 && eye.y>0){
        float d=-eye.y/ray.y;
        float2 ground=eye.xz+ray.xz*d;
        float2 seed=rainSeed(floor(ground*3.));
        float age=fract(t*2.2+seed.x);
        float2 center=(floor(ground*3.)+.25+.5*seed)/3.;
        float u=dot(center-eye.xz,ray.xz)/max(.001,dot(ray.xz,ray.xz));
        float3 p=eye+ray*u;
        float r=length(p.xz-center);
        float height=.13*age*(1.-age);
        float arc=abs(p.y-height*(.6+.4*sin(r*240.)))+abs(r-.013-.043*age);
        float drops=length(float2(r-.08*age,p.y-height*1.8));
        splash=(1.-smoothstep(.001,.009,min(arc,drops)))*(1.-age)*step(0.,u)*step(u,farT+.01)*
            rainOpen(p)*(1.-smoothstep(4.,12.,d))*step(.46,seed.y);
    }
    float light=.35+.65*saturate(dot(color,float3(.21,.72,.07)));
    return float4(color+float3(.65,.81,1.)*(rain*params.x+splash*params.y)*light,1);
}
