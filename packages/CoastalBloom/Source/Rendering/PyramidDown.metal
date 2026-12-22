float kw(float3 c){return 1./(1.+dot(c,float3(.2126,.7152,.0722))*.08);}
float4 tye_fullscreen_graph(float2 uv,constant TyeFullscreenFrame& frame,float4 parameters,texture2d<float> src) {
    constexpr sampler linear(address::clamp_to_edge,filter::linear);
    float2 stepUV=1./float2(src.get_width(),src.get_height());
    #define tap(o) clamp(src.sample(linear,uv+(o)*stepUV).rgb,0.,400.)
  float3 a = tap(float2(-2.0, 2.0)), b = tap(float2(0.0, 2.0)), c = tap(float2(2.0, 2.0));
  float3 d = tap(float2(-2.0, 0.0)), e = tap(float2(0.0, 0.0)), f = tap(float2(2.0, 0.0));
  float3 g = tap(float2(-2.0, -2.0)), h = tap(float2(0.0, -2.0)), i = tap(float2(2.0, -2.0));
  float3 j = tap(float2(-1.0, 1.0)), k = tap(float2(1.0, 1.0)), l = tap(float2(-1.0, -1.0)), m = tap(float2(1.0, -1.0));
  float3 col;
  if (parameters.x > 0.5) {
    // partial Karis average on the first downsample: tames fireflies without killing the sun
    float3 g0 = (a + b + d + e) * 0.25, g1 = (b + c + e + f) * 0.25, g2 = (d + e + g + h) * 0.25, g3 = (e + f + h + i) * 0.25, g4 = (j + k + l + m) * 0.25;
    float w0 = kw(g0) * 0.125, w1 = kw(g1) * 0.125, w2 = kw(g2) * 0.125, w3 = kw(g3) * 0.125, w4 = kw(g4) * 0.5;
    col = (g0 * w0 + g1 * w1 + g2 * w2 + g3 * w3 + g4 * w4) / (w0 + w1 + w2 + w3 + w4);
  } else {
    col = e * 0.125 + (a + c + g + i) * 0.03125 + (b + d + f + h) * 0.0625 + (j + k + l + m) * 0.125;
  }
  return float4(col, 1.0);
    #undef tap
}
