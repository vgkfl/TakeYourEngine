constant float3x3 SL_REC2020_TO_SRGB = float3x3(float3(1.6605, -0.1246, -0.0182), float3(-0.5876, 1.1329, -0.1006), float3(-0.0728, -0.0083, 1.1187));
constant float3x3 SL_SRGB_TO_REC2020 = float3x3(float3(0.6274, 0.0691, 0.0164), float3(0.3293, 0.9195, 0.0880), float3(0.0433, 0.0113, 0.8956));
float3 slAgxContrast(float3 x){ float3 x2 = x * x; float3 x4 = x2 * x2; return 15.5 * x4 * x2 - 40.14 * x4 * x + 31.96 * x4 - 6.868 * x2 * x + 0.4298 * x2 + 0.1191 * x - 0.00232; }
float3 slAgx(float3 color){
  const float3x3 inset = float3x3(float3(0.856627153315983, 0.137318972929847, 0.11189821299995), float3(0.0951212405381588, 0.761241990602591, 0.0767994186031903), float3(0.0482516061458583, 0.101439036467562, 0.811302368396859));
  const float3x3 outset = float3x3(float3(1.1271005818144368, -0.1413297634984383, -0.14132976349843826), float3(-0.11060664309660323, 1.157823702216272, -0.11060664309660294), float3(-0.016493938717834573, -0.016493938717834257, 1.2519364065950405));
  const float minEv = -12.47393, maxEv = 4.026069;
  color = inset * (SL_SRGB_TO_REC2020 * color);
  color = clamp((log2(max(color, 1e-10)) - minEv) / (maxEv - minEv), 0.0, 1.0);
  color = slAgxContrast(color);
  // "punchy"-style look: a little more contrast and chroma than the base AgX rendering
  float l = dot(color, float3(0.2126, 0.7152, 0.0722));
  color = pow(max(color, float3(0.0)), float3(1.18));
  color = l + (color - l) * 1.22;
  color = outset * color;
  color = pow(max(color, float3(0.0)), float3(2.2));
  return clamp(SL_REC2020_TO_SRGB * color, 0.0, 1.0);
}
float3 slRRTODT(float3 v){ float3 a = v * (v + 0.0245786) - 0.000090537; float3 b = v * (0.983729 * v + 0.4329510) + 0.238081; return a / b; }
float3 slAces(float3 c){
  const float3x3 inM = float3x3(float3(0.59719, 0.07600, 0.02840), float3(0.35458, 0.90834, 0.13383), float3(0.04823, 0.01566, 0.83777));
  const float3x3 outM = float3x3(float3(1.60475, -0.10208, -0.00327), float3(-0.53108, 1.10813, -0.07276), float3(-0.07367, -0.00605, 1.07602));
  return clamp(outM * slRRTODT(inM * (c * 1.3)), 0.0, 1.0);
}
float4 tye_fullscreen_graph(float2 uv,constant TyeFullscreenFrame& frame,float4 params,texture2d<float> hdr) {
    constexpr sampler linear(address::clamp_to_edge,filter::linear);
    float3 col=max(hdr.sample(linear,uv).rgb*params.w,0.);
    col=mix(slAces(col),slAgx(col),params.x);
    float l=dot(col,float3(.2126,.7152,.0722));
    col*=mix(float3(.80,1.01,1.13),float3(1.07,1.,.90),smoothstep(.03,.55,l));
    col=mix(col,col*col*(3.-2.*col),.22);
    col=col*.988+float3(.006,.0085,.011);
    col=mix(float3(dot(col,float3(.2126,.7152,.0722))),col,params.z);
    float2 p=(uv-.5)*float2(frame.OutputSize.x/frame.OutputSize.y,1);
    float vr=smoothstep(.15,1.05,4.*dot(p,p)/(1.+pow(frame.OutputSize.x/frame.OutputSize.y,2.)));
    col=saturate(col*(1.-params.y*vr*vr*(3.-2.*vr)));
    return float4(select(12.92*col,1.055*pow(col,float3(1./2.4))-.055,col>.0031308),1);
}
