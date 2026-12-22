float4 tye_mesh_graph(TyeMeshSurface surface, constant TyeFullscreenFrame& frame,
                      float4 parameters, depth2d<float> shadowMap) {
    float visibility = 1;
    if (frame.SunRadiance.w != 0) {
        const float4 clip = frame.ShadowClipFromWorld*float4(surface.World + surface.Normal*.008,1);
        const float3 projected = clip.xyz / clip.w;
        if (all(abs(projected.xy) <= 1) && projected.z >= 0 && projected.z <= 1) {
            constexpr sampler compare(coord::normalized, address::clamp_to_edge,
                                      filter::linear, compare_func::less_equal);
            visibility = shadowMap.sample_compare(compare,projected.xy*float2(.5,-.5)+.5,projected.z-.001);
        }
    }
    const float sunlight = max(0.,dot(surface.Normal,frame.SunDirection.xyz))*visibility;
    const float3 light = float3(.32,.35,.39) + .32*sunlight*frame.SunRadiance.rgb;
    return float4(surface.BaseColor.rgb*light*surface.BaseColor.a,surface.BaseColor.a);
}
