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

float CloudDensity(float2 point) {
    float density = 0.0;
    float weight = 0.53;
    for (uint octave = 0; octave < 4; ++octave) {
        density += weight * CloudNoise(point);
        point = float2(1.65 * point.x - 1.12 * point.y,
                       1.12 * point.x + 1.65 * point.y) + 7.0;
        weight *= 0.5;
    }
    return density;
}

float3 CloudDeck(float3 sky, float3 ray, float3 sun, float time) {
    const float towardSun = saturate(dot(ray, sun));
    const float height = max(ray.y, 0.0);
    const float2 point = ray.xz / (height + 0.065) * float2(0.95, 1.34) + float2(-0.016,0.005) * time;
    const float density = CloudDensity(point);
    const float coverage = smoothstep(0.37,0.65,density) *
        smoothstep(0.015 + 0.16 * towardSun,0.13 + 0.23 * towardSun,height);
    const float light = saturate(0.48 + 3.0 * (density - CloudDensity(point + sun.xz * 0.22)));
    const float3 cloud = mix(float3(0.034,0.053,0.079), float3(0.19,0.21,0.25), light) +
        float3(0.29,0.12,0.048) * (light + 0.2) * pow(towardSun, 5.0);
    return mix(sky, cloud, coverage * 0.91);
}

float4 ResampleVolume(float2 uv, float sceneDistance, constant TyeFullscreenFrame& frame,
                      texture2d<float> reducedDepth, texture2d<float> volume) {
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
            const float weight = spatial / (1.0 + abs(dist - sceneDistance) * 2.5);
            result += volume.sample(nearest,at) * weight;
            total += weight;
        }
    }
    return result / max(total, 0.000001);
}

float4 tye_fullscreen_graph(float2 uv, constant TyeFullscreenFrame& frame,
                            float4 parameters, texture2d<float> scene,
                            depth2d<float> depth, texture2d<float> reducedDepth,
                            texture2d<float> volume) {
    constexpr sampler nearest(coord::normalized, address::clamp_to_edge, filter::nearest);
    constexpr sampler linear(coord::normalized, address::clamp_to_edge, filter::linear);
    const float center = depth.sample(nearest, uv);
    const float3 world = WorldPosition(uv, center, frame);
    const float3 ray = world - frame.CameraPosition.xyz;
    const float distance = length(ray);
    const float3 sun = frame.SunDirection.xyz;
    const float glow = pow(max(0.0, dot(normalize(ray), sun)), 28.0);
    float3 color = scene.sample(linear, uv).rgb;
    const float4 scatter = ResampleVolume(uv, distance, frame, reducedDepth, volume);
    if (center >= 0.99999) {
        const float alignment = max(0.0, dot(normalize(ray), sun));
        color = CloudDeck(color, normalize(ray), sun, frame.Temporal.x);
        color += float3(1.0, 0.62, 0.28) * (0.85 * glow + 9.5 * pow(alignment, 1500.0));
        return float4(color * scatter.a + scatter.rgb, 1);
    }

    // A screen-space contact approximation based on nearby depth samples.
    const float2 stepUv = 1.0 / float2(reducedDepth.get_width(), reducedDepth.get_height());
    const float2 directions[4] = {float2(1,0),float2(-1,0),float2(0,1),float2(0,-1)};
    float obstruction = 0.0;
    for (uint i = 0; i < 4; ++i) {
        const float2 sampleUv = saturate(uv + directions[i] * stepUv * 2.0);
        const float sampleDepth = reducedDepth.sample(nearest, sampleUv).r;
        const float delta = distance - length(WorldPosition(sampleUv, sampleDepth, frame) -
                                               frame.CameraPosition.xyz);
        obstruction += smoothstep(0.08, 0.7, delta) * (1.0 - smoothstep(0.85, 4.5, delta));
    }
    color *= 1.0 - 0.10 * obstruction;
    const float visibility = exp(-parameters.x * max(0.0,distance - 140.0));
    const float3 air = parameters.yzw + float3(0.26, 0.13, 0.048) * glow;
    return float4(mix(air, color * scatter.a + scatter.rgb, visibility), 1);
}
