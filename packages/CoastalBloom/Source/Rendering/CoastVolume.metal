float SolarVisibility(float3 point, constant TyeFullscreenFrame& frame, depth2d<float> shadowMap) {
    if (frame.SunRadiance.w == 0.0) return 1.0;
    const float4 clip = frame.ShadowClipFromWorld * float4(point, 1);
    if (clip.w <= 0) return 1.0;
    const float3 projected = clip.xyz / clip.w;
    if (any(abs(projected.xy) > 1.0) || projected.z < 0.0 || projected.z > 1.0) return 1.0;
    constexpr sampler shadow(coord::normalized, address::clamp_to_edge,
                             filter::linear, compare_func::less_equal);
    const float2 uv = float2(projected.x * 0.5 + 0.5, 0.5 - projected.y * 0.5);
    return shadowMap.sample_compare(shadow, uv, projected.z - 0.0006);
}

float skyToSun(float3 d,float3 uSunDir){ return clamp(dot(normalize(d.xz + float2(1e-5)), normalize(uSunDir.xz)) * 0.5 + 0.5, 0.0, 1.0); }
float3 horizonColor(float3 d,float3 uSunDir){
  float ts = skyToSun(d,uSunDir);
  float3 c = mix(float3(.16,.22,.30), float3(.16,.22,.30) * 1.25 + float3(0.05, 0.03, 0.02), smoothstep(0.2, 0.75, ts));
  c = mix(c, float3(.95,.55,.28) * float3(1.9, 1.55, 1.2), pow(ts, 6.0));
  c = mix(c, float3(1.0, 0.60, 0.24) * 3.4, pow(ts, 34.0));
  return c;
}
float shape(float h){ return 0.30 + 0.70 * exp(-max(h, 0.0) / 5.5); }
float hg(float mu, float g){ float g2 = g * g; return (1.0 - g2) / (12.566371 * pow(max(1.0 + g2 - 2.0 * g * mu, 1e-4), 1.5)); }
float4 tye_fullscreen_graph(float2 uv, constant TyeFullscreenFrame& frame, float4 parameters,
                            texture2d<float> sceneDepth, depth2d<float> shadowMap) {
    constexpr sampler nearest(coord::normalized, address::clamp_to_edge, filter::nearest);
    const float depth = sceneDepth.sample(nearest, uv).r;
    const float4 clip = frame.WorldFromClip * float4(2 * uv.x - 1, 1 - 2 * uv.y, depth, 1);
    const float3 fromCamera = clip.xyz / clip.w - frame.CameraPosition.xyz;
    const float3 direction = normalize(fromCamera);
    float dist = length(fromCamera);
    bool isSky = depth>.99999;
    float uMaxDist=parameters.y, uSigma=parameters.x, uBoxDust=parameters.w, uFarHaze=.42;
    float maxD=min(dist,uMaxDist*(isSky?.55:1.));
    float3 rd=direction,uSunDir=frame.SunDirection.xyz,uCamPos=frame.CameraPosition.xyz;
    float3 uAmb=float3(.084,.094,.104),uSunRad=frame.SunRadiance.rgb*.85;
    float3 uBoxMin=float3(-16,0,-28),uBoxMax=float3(12,9.5,-11);
    int steps=int(clamp(parameters.z,8.,40.));
    float j=fract(52.9829189*fract(dot(floor(uv*frame.OutputSize.xy)+.5,float2(.06711056,.00583715))));
  float mu = dot(rd, uSunDir);
  // two-lobe phase: tight forward lobe for the gold glow toward the sun + a broad lobe so side-lit shafts stay visible
  float ph = min(hg(mu, 0.78) * 0.55 + hg(mu, 0.25) * 0.45, 1.15);

  float3 acc = float3(0.0); float T = 1.0; float tPrev = 0.0;
  for (int i = 0; i < steps; i++) {
    float f = (float(i) + 1.0) / float(steps);
    float t1 = maxD * f * (0.35 + 0.65 * f);              // denser sampling near the eye
    float ds = t1 - tPrev;
    float3 p = uCamPos + rd * (tPrev + ds * j);
    float sh = SolarVisibility(p,frame,shadowMap);
    // dusty interior (the shed): thicker air so sun shafts through doors, louvres and roof holes read; less sky ambient
    float3 bq = step(uBoxMin, p) * step(p, uBoxMax); float inb = bq.x * bq.y * bq.z;
    float ext = uSigma * shape(p.y) * (1.0 + uBoxDust * inb);
    float Ti = exp(-ext * ds);
    // art direction: beams near the eye read strongly (shafts between stacks), the far field stays a restrained veil
    float nearW = mix(2.3, 0.55, smoothstep(4.0, 85.0, tPrev + ds * j));
    float3 src = uSunRad * (ph * sh * mix(nearW, 1.6, inb)) + uAmb * (0.40 + 0.60 * sh) * mix(1.0, 0.22, inb);
    acc += T * src * (1.0 - Ti);
    T *= Ti; tPrev = t1;
  }
  // analytic continuation for far geometry (ship, cranes, skyline): fades into the horizon colour of that direction
  if (!isSky && dist > uMaxDist) {
    float h1 = uCamPos.y + rd.y * uMaxDist, h2 = uCamPos.y + rd.y * dist;
    float tau = uSigma * uFarHaze * (dist - uMaxDist) * 0.5 * (shape(h1) + shape(h2));
    float Tf = exp(-tau);
    float3 hc = horizonColor(rd,uSunDir) * 0.50 + uAmb * 0.6;
    acc += T * hc * (1.0 - Tf);
    T *= Tf;
  }
  return float4(acc,T);
}
