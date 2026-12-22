float4 tye_mesh_graph(TyeMeshSurface surface, constant TyeFullscreenFrame& frame,
                      float4 parameters, texture2d<float> depth) {
    constexpr sampler nearest(coord::normalized,address::clamp_to_edge,filter::nearest);
    const float3 eyeToSmoke = surface.World-frame.CameraPosition.xyz;
    const float distance = length(eyeToSmoke);
    const float edge = saturate(dot(surface.Normal,-eyeToSmoke/max(distance,.0001)));
    const float sceneDepth = depth.sample(nearest,surface.ScreenUV).r;
    const float2 xy = surface.ScreenUV*float2(2,-2)+float2(-1,1);
    const float4 scene = frame.WorldFromClip*float4(xy,sceneDepth,1);
    const float sceneDistance = length(scene.xyz/scene.w-frame.CameraPosition.xyz);
    const float softness = smoothstep(.015,.32,sceneDistance-distance);
    const float grain = .76+.24*sin(dot(surface.World,float3(38.3,57.4,41.7)) +
        1.9*sin(dot(surface.World,float3(11.4,24.6,-27.))));
    const float opacity = surface.BaseColor.a*pow(edge,1.6)*grain*softness;
    const float light = .29+.38*saturate(dot(surface.Normal,frame.SunDirection.xyz));
    return float4(surface.BaseColor.rgb*light*opacity,opacity);
}
