float3 WorldPosition(float2 uv, float depth, constant TyeFullscreenFrame& frame) {
    const float4 homogeneous = frame.WorldFromClip * float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1);
    return homogeneous.xyz / homogeneous.w;
}

float CloudHash(float2 cell) {
    return fract(sin(dot(cell, float2(419.2, 371.9))) * 12643.92);
}

float CloudNoise(float2 point) {
    const float2 cell = floor(point);
    float2 f = fract(point);
    f = f * f * (3.0 - 2.0 * f);
    return mix(mix(CloudHash(cell), CloudHash(cell + float2(1,0)), f.x),
               mix(CloudHash(cell + float2(0,1)), CloudHash(cell + 1), f.x), f.y);
}

float fbm5(float2 p){ float a = 0.5, s = 0.0; for (int i = 0; i < 5; i++){ s += a * CloudNoise(p); p = float2x2(float2(1.6,1.2),float2(-1.2,1.6)) * p + 17.3; a *= 0.5; } return s / 0.96875; }
float fbm3(float2 p){ float a = 0.5, s = 0.0; for (int i = 0; i < 3; i++){ s += a * CloudNoise(p); p = float2x2(float2(1.6,1.2),float2(-1.2,1.6)) * p + 17.3; a *= 0.5; } return s / 0.875; }
float skyToSun(float3 d,float3 uSunDir){ return clamp(dot(normalize(d.xz + float2(1e-5)), normalize(uSunDir.xz)) * 0.5 + 0.5, 0.0, 1.0); }
float3 horizonColor(float3 d,float3 uSunDir){
  float ts = skyToSun(d,uSunDir);
  float3 c = mix(float3(.16,.22,.30), float3(.16,.22,.30) * 1.25 + float3(0.05, 0.03, 0.02), smoothstep(0.2, 0.75, ts));
  c = mix(c, float3(.95,.55,.28) * float3(1.9, 1.55, 1.2), pow(ts, 6.0));
  c = mix(c, float3(1.0, 0.60, 0.24) * 3.4, pow(ts, 34.0));
  return c;
}
float3 CloudDeck(float3 d,float3 uSunDir,float uTime,float uFlash) {
  float3 uSunCol=float3(1,.72,.42),uHor=float3(.95,.55,.28),uHorAway=float3(.16,.22,.30);
  float3 uFlashDir=normalize(float3(-.5,.5,-.7));
  float uEnv=0;
  float h = max(d.y, 0.0);
  float mu = dot(d, uSunDir);
  float s = max(mu, 0.0);
  float ts = skyToSun(d,uSunDir);

  // ---- clear sky behind / below the deck ----
  float3 hc = horizonColor(d,uSunDir);
  float3 midC = mix(float3(0.15, 0.24, 0.36), float3(0.72, 0.50, 0.34), pow(ts, 3.0));   // pale band above the fire
  float3 clearC = mix(hc, midC, smoothstep(0.0, 0.17, h));
  clearC = mix(clearC, float3(0.085, 0.145, 0.24), smoothstep(0.10, 0.5, h));
  // aureole (mie glow round the sun)
  clearC += uSunCol * float3(1.0, 0.86, 0.68) * (pow(s, 8.0) * 0.14 + pow(s, 64.0) * 0.55 + pow(s, 600.0) * 2.2 + pow(s, 6000.0) * 14.0);

  // ---- cloud deck ----
  float2 cuv = d.xz / (h + 0.10) * float2(0.62, 0.95);          // rolls of cloud run roughly east-west
  float2 wind = float2(-0.012, 0.004) * uTime;
  float2 q = cuv + wind;
  float warp = fbm3(q * 0.45 + 7.1);
  float2 qq = q + (warp - 0.5) * 1.3;
  float dens = fbm5(qq);
  // rippled underside (ridged detail), fading with distance so the horizon does not alias
  float ridg = 1.0 - abs(2.0 * fbm3(qq * 3.1 + 5.0) - 1.0);
  dens = dens * 0.86 + (ridg - 0.6) * 0.16 * smoothstep(0.03, 0.25, h);
  float big = CloudNoise(q * 0.19 + 3.7);
  float body = dens * 0.74 + big * 0.36;
  float cov = smoothstep(0.31, 0.50, body);
  // the deck ends above the eastern horizon: clear, burning gap toward the sun; almost down to the sea elsewhere
  float edge = mix(0.030, 0.285, pow(ts, 1.7));
  float rag = (CloudNoise(q * 0.9 + 11.0) - 0.5) * 0.16 + (dens - 0.5) * 0.10;
  float deck = smoothstep(edge - 0.035, edge + 0.11, h + rag * (0.35 + ts));
  cov *= deck;
  // the sun always burns through a ragged hole in the gap, never sits behind solid cloud
  float hole = smoothstep(0.972, 0.9985, mu + (dens - 0.5) * 0.012);
  cov *= 1.0 - 0.93 * hole;
  // thin scud drifting in the gap (veils the sun a little, catches fire)
  float scud = smoothstep(0.55, 0.85, fbm3(q * float2(0.55, 1.9) + 31.0)) * (1.0 - deck) * smoothstep(0.02, 0.10, h) * 0.55 * (1.0 - 0.8 * hole);

  // lighting: density gradient toward the sun = self shadowing of the underside relief
  float2 sd = normalize(uSunDir.xz);
  float densS = fbm5(qq + sd * 0.22);
  float relief = clamp((dens - densS) * 4.5 + 0.5, 0.0, 1.0);
  float thick = smoothstep(0.40, 0.72, body);
  float3 cool = mix(float3(0.155, 0.195, 0.255), float3(0.030, 0.042, 0.064), thick);       // slate, darker where the deck is thick
  cool *= 0.55 + 0.9 * relief * relief;
  cool += float3(0.07, 0.10, 0.15) * pow(1.0 - thick, 3.0);                             // thin spots let cold light through
  // warm light raking the underside from the gap: strongest near the sun and near the deck edge
  float nearSun = pow(ts, 5.0) * exp(-max(h - edge, 0.0) * 4.5) * 0.9 + pow(s, 7.0) * 0.9;
  float3 warm = (uHor * float3(1.30, 0.66, 0.40)) * nearSun * (0.05 + 2.2 * relief * relief * relief) * 1.15;
  // burning rim where cloud thins at the edge of the gap
  float rim = cov * (1.0 - cov) * 4.0;
  warm += uSunCol * rim * pow(ts, 4.0) * (0.5 + 1.6 * pow(s, 6.0)) * (1.0 - 0.85 * hole);
  float3 cloudC = cool + warm;
  // sheet lightning inside the deck
  float fl = uFlash * pow(max(dot(d, uFlashDir), 0.0), 5.0);
  cloudC += float3(0.55, 0.68, 1.0) * fl * (0.4 + 2.2 * dens * dens);
  // aerial perspective: far cloud melts into the horizon colour
  cloudC = mix(cloudC, hc * 0.55 + cloudC * 0.45, exp(-h * 11.0));

  float3 col = mix(clearC, cloudC, cov * 0.985);
  float3 scudC = mix(float3(0.10, 0.11, 0.14), uHor * 1.5, pow(ts, 3.0)) + uSunCol * pow(s, 24.0) * 2.0;
  col = mix(col, scudC, scud);

  // sun disk (not in the environment capture: the directional light is the sun there)
  float veil = (1.0 - cov * 0.92) * (1.0 - scud * 0.7);
  float disk = smoothstep(0.999905, 0.999955, mu);
  col += float3(1.0, 0.80, 0.52) * disk * 110.0 * veil * (1.0 - uEnv);

  // below the horizon: sea haze / ground bounce (mostly hidden by geometry)
  if (d.y < 0.0) {
    float t = clamp(-d.y * 5.0, 0.0, 1.0);
    float3 low = mix(uHorAway * 0.42, float3(0.060, 0.064, 0.070), uEnv);
    low += uHor * 0.55 * pow(ts, 6.0) * exp(d.y * 7.0);
    col = mix(hc + uSunCol * pow(s, 48.0) * 1.5, low, smoothstep(0.0, 1.0, t));
  }
  return max(col,float3(0));
}
float4 ResampleVolume(float2 uv, float sceneDistance, constant TyeFullscreenFrame& frame,
                      texture2d<float> reducedDepth, texture2d<float> volume, texture2d<float> ao, thread float& ambient) {
    constexpr sampler nearest(coord::normalized, address::clamp_to_edge, filter::nearest);
    const float2 size(reducedDepth.get_width(), reducedDepth.get_height());
    const float2 texel = uv * size - 0.5;
    const float2 origin = floor(texel);
    const float2 fraction = fract(texel);
    float4 result = float4(0);
    float total = 0;
    for (uint y = 0; y < 2; ++y) {
        for (uint x = 0; x < 2; ++x) {
            const float2 at = saturate((origin + float2(x,y) + 0.5) / size);
            const float depth = reducedDepth.sample(nearest,at).r;
            const float dist = length(WorldPosition(at,depth,frame) - frame.CameraPosition.xyz);
            const float spatial = (x ? fraction.x : 1.0-fraction.x) * (y ? fraction.y : 1.0-fraction.y);
            const float weight = max(1e-5, spatial / (.015 + abs(dist - sceneDistance) / max(sceneDistance,.01)));
            ambient += ao.sample(nearest,at).r * weight;
            result += volume.sample(nearest,at) * weight;
            total += weight;
        }
    }
    ambient /= total;
    return result / total;
}

float4 tye_fullscreen_graph(float2 uv, constant TyeFullscreenFrame& frame,
                            float4 parameters, texture2d<float> scene,
                            depth2d<float> depth, texture2d<float> reducedDepth,
                            texture2d<float> volume, texture2d<float> ao) {
    constexpr sampler nearest(coord::normalized, address::clamp_to_edge, filter::nearest);
    constexpr sampler linear(coord::normalized, address::clamp_to_edge, filter::linear);
    const float center = depth.sample(nearest, uv);
    const float3 world = WorldPosition(uv, center, frame);
    const float3 ray = world - frame.CameraPosition.xyz;
    const float distance = length(ray);
    const float3 sun = frame.SunDirection.xyz;
    const float glow = pow(max(0.0, dot(normalize(ray), sun)), 28.0);
    float3 color = scene.sample(linear, uv).rgb;
    float ambient = 0.;
    const float4 scatter = ResampleVolume(uv, distance, frame, reducedDepth, volume, ao, ambient);
    if (center >= 0.99999) {
        float t=frame.Temporal.x;
        float pulse=fract(t/19.+.42);
        float flash=parameters.w*exp(-80.*pulse)*(1.+.55*cos(200.*pulse));
        color=mix(color,CloudDeck(normalize(ray),sun,t,flash),parameters.x);
        return float4(color * scatter.a + scatter.rgb, 1);
    }

    // Ambient contact only. Protect direct highlights before volume compositing.
    const float lit = smoothstep(.16,.85,dot(color,float3(.2126,.7152,.0722))*1.25);
    color *= 1. - (1. - ambient) * (1. - .8 * lit) * float3(1.,.97,.93);
    return float4(color*scatter.a+scatter.rgb,1);
}
