float4 tye_mesh_graph(TyeMeshSurface surface, constant TyeFullscreenFrame& frame,
                      float4 parameters, texture2d<float> scene, texture2d<float> depth) {
    constexpr sampler filtered(coord::normalized,address::clamp_to_edge,filter::linear);
    constexpr sampler nearest(coord::normalized,address::clamp_to_edge,filter::nearest);
    const float3 view = normalize(frame.CameraPosition.xyz-surface.World);
    const float3 normal = dot(surface.Normal,view) < 0 ? -surface.Normal : surface.Normal;
    const float fresnel = .04 + .96*pow(1.-saturate(dot(normal,view)),5.);
    const float3 skyReflection = reflect(-view,normal);
    const float3 sky = mix(float3(.21,.24,.27),float3(.52,.6,.68),saturate(skyReflection.y));
    const float3 reflected = mix(sky,surface.EnvironmentSpecular,surface.LocalProbeWeight) + frame.SunRadiance.rgb *
        pow(max(0.,dot(skyReflection,frame.SunDirection.xyz)),90.);
    const float2 shift = normal.xz*float2(4,2) +
        .85*sin(surface.World.xy*18.);
    const float2 offset = saturate(surface.ScreenUV+shift*frame.OutputSize.zw);
    const float originalDepth = depth.sample(nearest,surface.ScreenUV).r;
    const float shiftedDepth = depth.sample(nearest,offset).r;
    const float refraction = 1.-smoothstep(.0008,.008,abs(originalDepth-shiftedDepth));
    const float3 background = scene.sample(filtered,mix(surface.ScreenUV,offset,refraction)).rgb;
    const float opacity = saturate(surface.BaseColor.a*.75 + .12);
    const float3 transmission = mix(background,background*surface.BaseColor.rgb,opacity*.53);
    const float3 tint = mix(transmission,reflected,fresnel*.73);
    return float4(tint*opacity,opacity);
}
