constant float2 WaveDirections[] = {
    float2(-.92,.39), float2(-.75,-.66), float2(-.99,.12), float2(-.5,.87),
    float2(-.8,.6), float2(-.95,-.31), float2(-.35,-.94), float2(-.6,.8),
    float2(-1,.05), float2(.3,.95), float2(-.86,-.51)
};
constant float WaveLengths[] = {9.5,5.7,3.3,2,1.31,.83,.57,.39,.27,.47,.21};
constant float WaveAmplitudes[] = {.06,.04,.026,.016,.02,.014,.01,.007,.005,.006,.0035};

float SwellAmplitude(float2 xz) {
    return 1.0-smoothstep(50.0,220.0,distance(xz,float2(30,0)));
}

void tye_mesh_deform(thread TyeMeshVertex& point, constant TyeFullscreenFrame& frame,
                     float4 parameters, texture2d<float> apronReflection,
                     depth2d<float> shadowMap, texture2d<float> reflection,
                     texture2d<float> field, device const uint* contacts) {
    const float2 xz = point.World.xz;
    const float swell = SwellAmplitude(xz);
    float3 displacement = float3(0);
    for (uint wave = 0; wave < 4; ++wave) {
        const float2 direction = normalize(WaveDirections[wave]);
        const float frequency = 6.2831853 / WaveLengths[wave];
        const float phase = dot(xz,direction)*frequency-frame.Temporal.x*sqrt(9.81*frequency);
        displacement.y += WaveAmplitudes[wave]*sin(phase);
        displacement.xz += direction*(.6*WaveAmplitudes[wave]*cos(phase));
    }
    point.World += displacement*swell;
}

float2 WaterNoise(float2 cell) {
    return fract(sin(float2(dot(cell, float2(89.7, 127.1)),
                            dot(cell, float2(269.5, 183.3)))) * 43758.5453);
}

float2 WaterDetail(float2 point) {
    const float2 cell = floor(point);
    const float2 f = smoothstep(float2(0),float2(1),fract(point));
    return mix(mix(WaterNoise(cell),WaterNoise(cell+float2(1,0)),f.x),
               mix(WaterNoise(cell+float2(0,1)),WaterNoise(cell+1),f.x),f.y);
}

float2 WaveSlope(float2 position, float time, float distance, float footprint) {
    float2 slope = float2(0);
    const float swell = SwellAmplitude(position);
    const float chop = 1.0 - smoothstep(25.0,110.0,distance);
    for (uint wave = 0; wave < 11; ++wave) {
        const float2 direction = normalize(WaveDirections[wave]);
        const float frequency = 6.2831853 / WaveLengths[wave];
        const float phase = dot(position,direction)*frequency-time*sqrt(9.81*frequency);
        const float mask = (wave < 4 ? swell : chop) *
            (1.0 - smoothstep(.23,.84,footprint/WaveLengths[wave]));
        slope += direction * (cos(phase)*WaveAmplitudes[wave]*frequency*mask);
    }
    return slope;
}

float4 WaterContact(float2 p,texture2d<float> field,device const uint* contacts) {
    constexpr sampler linear(coord::normalized,address::clamp_to_edge,filter::linear);
    float4 bounds=as_type<float4>(uint4(contacts[0],contacts[1],contacts[2],contacts[3]));
    float2 uv=(p-bounds.xy)/max(bounds.zw,1.);
    float2 border=min(uv,1.-uv)*bounds.zw;
    float4 hit=field.sample(linear,uv);
    hit.y*=smoothstep(0.,2.,min(border.x,border.y));
    return hit;
}

float WaterSunVisibility(float3 world, constant TyeFullscreenFrame& frame, depth2d<float> shadowMap) {
    if (frame.SunRadiance.w < .5) return 1.;
    const float4 clip = frame.ShadowClipFromWorld*float4(world+float3(0,.02,0),1);
    if (clip.w <= 0.) return 1.;
    const float3 projected = clip.xyz/clip.w;
    if (any(abs(projected.xy) > 1.) || projected.z < 0. || projected.z > 1.)
        return 1.;
    constexpr sampler compare(coord::normalized,address::clamp_to_edge,
                              filter::linear,compare_func::less_equal);
    return shadowMap.sample_compare(compare,projected.xy*float2(.5,-.5)+.5,projected.z-.002);
}

float4 tye_mesh_graph(TyeMeshSurface surface, constant TyeFullscreenFrame& frame,
                      float4 parameters, texture2d<float> apronReflection,
                      depth2d<float> shadowMap, texture2d<float> reflection,
                     texture2d<float> field, device const uint* contacts) {
    constexpr sampler linear(coord::normalized, address::clamp_to_edge, filter::linear);
    const float3 eyeDelta = frame.CameraPosition.xyz - surface.World;
    const float distance = length(eyeDelta);
    const float3 toEye = eyeDelta/max(distance,.01);
    const float2 xz = surface.World.xz;
    const float footprint = max(length(dfdx(xz)),length(dfdy(xz)));
    const float2 fine = WaterDetail(xz*5.8+frame.Temporal.x*float2(.48,-.29))-.5;
    const float fineWeight = 1.-smoothstep(.052,.25,footprint);
    const float time=frame.Temporal.x;
    float4 hit=WaterContact(xz,field,contacts);
    float contact=hit.y*saturate(parameters.w);
    // Close to the camera the mirror resolves individual ripples. Fade in
    // the broader sky response only as those ripples become subpixel.
    float farWater=smoothstep(11.,24.,distance);
    float edge=abs(hit.x);
    float2 velocity=hit.zw;
    float wake=contact*saturate(length(velocity)*.32);
    float2 fn=WaterDetail(xz*3.6+time*float2(-.12,.07));
    float2 fn2=WaterDetail(xz*.59+time*float2(.04,.03));
    float2 fn3=WaterDetail(xz*.083+time*float2(.016,.011));
    float foamWidth=mix(.07+.32*fn2.y,.2+fn2.y*fn2.y*2.2,farWater);
    float band=1.-smoothstep(0.,foamWidth+wake,edge);
    float foam=contact*band*smoothstep(.50,.68,fn.x*.55+fn.y*.25+fn2.y*.3+band*.2)
              *(1.-smoothstep(.2,.85,footprint));
    float scum=contact*(1.-smoothstep(0.,5.,edge))*smoothstep(.4,.7,fn2.y);
    float gust=smoothstep(.38,.62,fn2.y*.45+fn3.x*.75-.1);
    float swell=.5+.5*sin(dot(xz,float2(-.118,.05))-time*.55+fn3.y*5.);
    float nearB=1.-smoothstep(25.,110.,distance);
    float2 detail=(WaterDetail(xz*1.8+time*float2(-.21,.09))-.5)*.20
                 +(WaterDetail(xz*.49+time*float2(-.07,-.04))-.5)*.24
                 +(WaterDetail(xz.yx*6.24+time*float2(.31,-.27))-.5)*.10*nearB;
    float2 ripple=(WaterDetail(xz*2.7-time*.45*velocity)-.5)*wake;
    float2 waves=WaveSlope(xz,time,distance,footprint);
    float2 slope=(waves+detail+fine*.31*fineWeight+ripple*.35)
                 *mix(.4,1.35,gust)+float2(-.92,.39)*(swell-.5)*.07;
    float breeze=smoothstep(.28,.71,WaterDetail(xz*.028+time*.007).x);
    float2 closeSlope=(WaterDetail(xz*.48+time*float2(-.36,.21))-.5)*.18*nearB;
    closeSlope+=waves*mix(.47,1.4,breeze)+fine*.31*fineWeight+ripple*.35;
    slope=mix(closeSlope,slope,farWater)*(1.-foam*.6);
    float rough=mix(mix(.1,.32,smoothstep(12.,380.,distance))*mix(.62,1.5,gust),.65,
                    max(foam,scum*.3));
    const float3 normal = normalize(float3(-slope.x,1,-slope.y));
    const float facing = max(dot(normal,toEye),0.0);
    const float fresnel = 0.02 + 0.98 * pow(1.0 - facing,5.0);
    const float2 distorted = surface.ScreenUV + slope * float2(1,-0.54) *
        (parameters.x * mix(0.35,1.0,facing));
    const float3 mirrored = reflection.sample(linear,distorted).rgb;
    const float value = dot(mirrored,float3(.2126,.7152,.0722));
    float3 water=mix(float3(.0045,.013,.017),float3(.03,.04,.034),scum*.6);
    water=mix(water,float3(.30,.32,.30),foam*.7)*mix(1.,.6,gust);
    float occ=(1.-.7*contact)*mix(.8,1.05,swell);
    float3 ambient=float3(.057,.070,.083)*occ*(.45+fresnel);
    float3 closeWater=mix(float3(.008,.019,.024),float3(.18,.205,.20),foam*.82);
    float3 shaded=mix(mix(closeWater,water+ambient,farWater),mix(float3(value),mirrored,.49),
                      saturate((.15+fresnel*.85)*parameters.y)*(1.-rough*.64*farWater));
    // Grazing ripples alternate between the dark hull and exposed sky.
    // Keep the large-scale mirror and only break up the contact footprint.
    float2 capillary=WaterDetail(xz*float2(2.7,4.6)+time*float2(-.51,.15))-.5;
    float facets=dot(slope+capillary*.61,toEye.xz);
    float crest=smoothstep(-.16,.28,facets);
    float skyWeight=farWater*sqrt(contact)*(1.-smoothstep(.62,2.2,footprint));
    float3 scatter=mix(float3(.013,.021,.028),float3(.15,.18,.20),crest*crest);
    shaded=mix(shaded,scatter,skyWeight*.94);
    if (frame.SunDirection.w > 0.0) {
        const float3 halfway = normalize(toEye + frame.SunDirection.xyz);
        const float specular = max(dot(halfway,normal),0.0);
        const float azimuth = max(dot(normalize(-toEye.xz+1e-5),normalize(frame.SunDirection.xz)),0.0);
        const float shimmer = smoothstep(.0,.35,fine.x+.27*fine.y);
        const float glints = 7.2*pow(specular,105.)*mix(.57,.14+.86*shimmer,fineWeight);
        const float spread = .36*pow(specular,22.);
        const float visibility = WaterSunVisibility(surface.World,frame,shadowMap);
        float sparkle=mix(1.,mix(.55,1.,swell)*mix(1.,.6,gust),farWater);
        shaded += parameters.z*sparkle*(glints+spread)*pow(azimuth,3.)*(1.-foam*.8)*
            frame.SunRadiance.rgb*visibility;
        const float horizon = smoothstep(7.0,145.0,distance)*pow(azimuth,5.0);
        shaded = mix(shaded,float3(.59,.29,.105),horizon*.64*(1.-farWater*sqrt(contact)));
    }
    return float4(shaded,1.0);
}
