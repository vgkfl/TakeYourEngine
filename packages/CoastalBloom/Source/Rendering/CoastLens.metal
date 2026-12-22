float3 flare(float2 uv, float2 sun, float vis,float uAspect){
  float3 uSunCol=float3(1,.72,.42);
  float2 asp = float2(uAspect, 1.0);
  float2 p = (uv - 0.5) * asp, s = (sun - 0.5) * asp;
  float2 dv = p - s; float r = length(dv);
  float3 c = float3(0.0);
  // veiling glare + a few soft diffraction spikes
  float ang = atan2(dv.y, dv.x);
  float spikes = pow(abs(cos(ang * 3.0 + 0.4)), 24.0) + 0.6 * pow(abs(cos(ang * 4.0 - 1.1)), 40.0);
  c += uSunCol * (0.020 / (r * r * 9.0 + 0.010) + 0.10 * exp(-r * 3.2));
  c += uSunCol * spikes * 0.30 * exp(-r * 5.5);
  // ghosts along the sun -> centre axis
  float3 g = float3(0.0);
  float k0 = length(p + s * 0.38);  g += float3(0.30, 0.75, 0.55) * (1.-smoothstep(0.06,0.085,k0)) * 0.050;
  float k1 = length(p + s * 0.82);  g += float3(0.85, 0.45, 0.25) * (1.-smoothstep(0.030,0.045,k1)) * 0.075;
  float k2 = length(p + s * 1.35);  g += float3(0.35, 0.50, 0.95) * (1.-smoothstep(0.12,0.17,k2)) * (0.4 + 0.6 * smoothstep(0.05, 0.16, k2)) * 0.040;
  float k3 = length(p - s * 0.45);  g += float3(0.80, 0.70, 0.35) * (1.-smoothstep(0.018,0.030,k3)) * 0.060;
  // halo ring opposite the sun
  float hr = length(p + s * 0.15);
  g += float3(0.45, 0.55, 0.85) * exp(-pow(abs(hr - 0.52) * 16.0, 2.0)) * 0.035 * smoothstep(0.1, 0.5, length(s));
  c += g * uSunCol * 2.4;
  return c * vis;
}
float dust(float2 p){
    float2 cell=floor(p),f=fract(p);
    float2 h=fract(sin(float2(dot(cell,float2(41,97)),dot(cell,float2(173,53))))*13723.45);
    float r=length((f-.25-.5*h)*2.);
    return (.15+.4*h.x)*(1.-smoothstep(.21,.51,r))*(.45+.55*smoothstep(.08,.46,r));
}
float4 tye_fullscreen_graph(float2 uv,constant TyeFullscreenFrame& frame,float4 params,
    texture2d<float> src,texture2d<float> bloom,texture2d<float> streak,texture2d<float> exposure) {

    constexpr sampler linear(address::clamp_to_edge,filter::linear);
    float4 ad=exposure.read(uint2(0));
    float aspect=frame.OutputSize.x/frame.OutputSize.y;
    float2 p=(uv-.5)*float2(aspect,1.);
    float r2=4.*dot(p,p)/(1.+aspect*aspect);
    float3 col=src.sample(linear,uv).rgb;
    float3 glow=bloom.sample(linear,uv).rgb;
    float dirt=(dust(p*6.3)+dust(p*14.2)*.45+.24+.07*sin(32.*p.x+cos(8.*p.y)))*(.5+.85*r2);
    col=mix(col,glow,params.x)+params.y*dirt*glow*float3(1.,.96,.9);
    col+=streak.sample(linear,uv).rgb*float3(.45,.62,1.)*params.z;
    if(ad.g>.002)col+=flare(uv,ad.zw,ad.g,aspect)*params.w*(1.+15.*params.y*dirt);
    return float4(max(col*ad.r,0.),1);
}
