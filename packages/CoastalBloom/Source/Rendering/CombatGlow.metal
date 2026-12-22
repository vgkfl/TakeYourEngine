float4 tye_mesh_graph(TyeMeshSurface surface, constant TyeFullscreenFrame& frame,
                     float4 parameters) {
    const float2 local = abs(2.0 * surface.UV - 1.0);
    const float core = saturate(1.0 - max(local.x, local.y));
    return float4(surface.BaseColor.rgb * surface.BaseColor.a * parameters.x * (0.45 + 0.55 * core), 0.0);
}
