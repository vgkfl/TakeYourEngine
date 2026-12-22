#pragma once

namespace tye::render::metal {
// PBR and procedural sky equations adapted from Infernux v0.4.0 (MIT).
// See InfernuxLightingNotice.md for original files and retained license.
inline constexpr const char* SceneShaders = R"metal(
#include <metal_stdlib>
using namespace metal;
constant float Pi = 3.14159265359;
struct V { float x,y,z,r,g,b,a,u,v,nx,ny,nz,tx,ty,tz,ts; };
struct O { float4 position [[position]]; float4 color; float2 uv; float3 world; float3 normal;
    float4 tangent; uint materialIndex [[flat]]; };
struct S { uint4 joint; float4 weight; };
struct Inst { float4x4 clip; float4x4 world; uint paletteOffset,materialIndex,p1,p2; };
struct GpuLight { float4 positionRange; float4 directionKind; float4 colorIntensity; float4 spot; };
struct Lighting { float4 top; float4 horizon; float4 ground; float4 camera;
    float4x4 worldFromClip; uint4 counts; GpuLight lights[16]; float4 clipPlane;
    uint probes[512]; float4 probeMin,probeMax; float4 controls; };
struct Material { float4 baseColor,emissive,surface,uv,controls; uint4 meta,channels; };
struct Shadow { float4x4 clip; float4 params; uint4 meta; };
struct SceneView { float4x4 clip; uint4 mode; };
float3 SafeNormal(float3 v, float3 fallback) { float l=dot(v,v); return l>1e-12 ? v*rsqrt(l) : fallback; }
float3 NormalToWorld(float4x4 m, float3 n) {
    float3 a=m[0].xyz,b=m[1].xyz,c=m[2].xyz;
    float d=dot(a,cross(b,c));
    return abs(d)>1e-12 ? (cross(b,c)*n.x+cross(c,a)*n.y+cross(a,b)*n.z)/d : float3(0);
}
float4 TangentToWorld(float4x4 m,float3 t,float sign) {
    float3 a=m[0].xyz,b=m[1].xyz,c=m[2].xyz;
    return float4(a*t.x+b*t.y+c*t.z,sign*(dot(a,cross(b,c))<0?-1.0:1.0));
}
float3 SurfaceNormal(O in,float3 towardCamera) {
    float3 geometric=SafeNormal(cross(dfdx(in.world),dfdy(in.world)),float3(0,1,0));
    if(dot(geometric,towardCamera)<0)geometric=-geometric;
    return SafeNormal(in.normal,geometric);
}
vertex O vertex_main(uint i [[vertex_id]], const device V* v [[buffer(0)]],
    constant float4x4& clip [[buffer(1)]]) {
    O o; o.position=clip*float4(v[i].x,v[i].y,v[i].z,1);
    o.world=float3(v[i].x,v[i].y,v[i].z); o.normal=float3(v[i].nx,v[i].ny,v[i].nz);
    o.color=float4(v[i].r,v[i].g,v[i].b,v[i].a); o.uv=float2(v[i].u,v[i].v);
    o.tangent=float4(v[i].tx,v[i].ty,v[i].tz,v[i].ts);o.materialIndex=0;return o;
}
O RigidVertex(uint i, uint instance, const device V* v, const device Inst* inst,
    constant SceneView& view) {
    O o; float4 p=float4(v[i].x,v[i].y,v[i].z,1);
    const float4 world = inst[instance].world*p;
    o.position=view.mode.x ? view.clip*world : inst[instance].clip*p; o.world=world.xyz;
    o.normal=NormalToWorld(inst[instance].world,float3(v[i].nx,v[i].ny,v[i].nz));
    o.color=float4(v[i].r,v[i].g,v[i].b,v[i].a); o.uv=float2(v[i].u,v[i].v);
    o.tangent=TangentToWorld(inst[instance].world,float3(v[i].tx,v[i].ty,v[i].tz),v[i].ts);
    o.materialIndex=inst[instance].materialIndex;return o;
}
O SkinnedVertex(uint i, uint instance, const device V* v, const device Inst* inst,
    const device float4x4* bones, const device S* skin, constant SceneView& view) {
    O o; float4 source=float4(v[i].x,v[i].y,v[i].z,1); float4 p=0;
    float3 n=0,t=0; float sum=0; float3 sourceNormal=float3(v[i].nx,v[i].ny,v[i].nz);
    float3 sourceTangent=float3(v[i].tx,v[i].ty,v[i].tz);
    for(uint j=0;j<4;j++){float w=skin[i].weight[j]; if(w>0){
        float4x4 bone=bones[inst[instance].paletteOffset+skin[i].joint[j]];
        p+=w*(bone*source); n+=w*NormalToWorld(bone,sourceNormal);
        t+=w*(bone*float4(sourceTangent,0)).xyz;sum+=w;}}
    if(sum>0){p/=sum;n/=sum;t/=sum;}else{p=source;n=sourceNormal;t=sourceTangent;}
    const float4 world = inst[instance].world*p;
    o.position=view.mode.x ? view.clip*world : inst[instance].clip*p; o.world=world.xyz;
    o.normal=NormalToWorld(inst[instance].world,n);
    o.color=float4(v[i].r,v[i].g,v[i].b,v[i].a); o.uv=float2(v[i].u,v[i].v);
    o.tangent=TangentToWorld(inst[instance].world,t,v[i].ts);o.materialIndex=inst[instance].materialIndex;return o;
}
vertex O vertex_instanced(uint i [[vertex_id]], uint instance [[instance_id]],
    const device V* v [[buffer(0)]], const device Inst* inst [[buffer(1)]],
    constant SceneView& view [[buffer(5)]]) {
    return RigidVertex(i,instance,v,inst,view);
}
vertex O vertex_skinned_instanced(uint i [[vertex_id]], uint instance [[instance_id]],
    const device V* v [[buffer(0)]], const device Inst* inst [[buffer(1)]],
    const device float4x4* bones [[buffer(2)]], const device S* skin [[buffer(3)]],
    constant SceneView& view [[buffer(5)]]) {
    return SkinnedVertex(i,instance,v,inst,bones,skin,view);
}
float3 Encode(float3 c) { c=saturate(c);return select(c*12.92,1.055*pow(c,float3(1.0/2.4))-0.055,c>0.0031308); }
float3 Decode(float3 c) { return select(c/12.92,pow((c+0.055)/1.055,float3(2.4)),c>0.04045); }
float3 SkyGradient(float y,float3 sky,float3 equator,float3 ground) {
    float3 base=mix(ground,sky,smoothstep(-0.10,0.45,y));
    float s=1.0-smoothstep(0.0,y<0 ? 0.10 : 0.45,abs(y));
    return mix(base,equator,(y<0 ? s*s : s)*0.35);
}
float Schlick(float f0,float f90,float u) { float x=1-u;float x2=x*x;return (f90-f0)*x*x2*x2+f0; }
float3 Fresnel(float3 f0,float f90,float u) { float x=1-u;float x2=x*x;float x5=x*x2*x2;return f0*(1-x5)+f90*x5; }
float2 EnvBrdf(float p,float nv) {
    float4 r=p*float4(-1,-0.0275,-0.572,0.022)+float4(1,0.0425,1.04,-0.04);
    float a=min(r.x*r.x,exp2(-9.28*nv))*r.x+r.y;return float2(-1.04,1.04)*a+r.zw;
}
float3 Evaluate(float3 n,float3 v,float3 l,float3 radiance,float3 albedo,
    float metallic,float p,float roughness,float3 f0,float f90,float3 energy) {
    float nl=max(dot(n,l),0.0); if(nl<=0)return float3(0);
    float nv=max(dot(n,v),0.0); float3 h=SafeNormal(v+l,n);
    float nh=max(dot(n,h),0.0),lh=max(dot(l,h),0.0),lv=max(dot(l,v),0.0);
    float a2=roughness*roughness,s=(nh*a2-nh)*nh+1;
    float gv=nl*sqrt((-nv*a2+nv)*nv+a2),gl=nv*sqrt((-nl*a2+nl)*nl+a2);
    float dv=0.5*a2/(Pi*max(s*s*(gv+gl),1e-8));
    float fd90=0.5+p*(1+lv);
    float diffuse=Schlick(1,fd90,nl)*Schlick(1,fd90,nv)/(Pi*1.03571);
    return (albedo*(1-metallic)*diffuse+Fresnel(f0,f90,lh)*dv*energy)*radiance*(nl*Pi);
}
float3 ProbeTexel(constant uint* map,int2 p) {
    if(p.x<0||p.x>7) p=int2(clamp(p.x,0,7),7-p.y);
    if(p.y<0||p.y>7) p=int2(7-p.x,clamp(p.y,0,7));
    uint c=map[p.y*8+p.x];
    return float3(c&255u,(c>>8)&255u,(c>>16)&255u)*(exp2(float(c>>24)-128.)/255.);
}
float3 ProbeSlice(constant uint* map,float2 uv) {
    int2 p=int2(floor(uv));float2 w=fract(uv);
    return mix(mix(ProbeTexel(map,p),ProbeTexel(map,p+int2(1,0)),w.x),
               mix(ProbeTexel(map,p+int2(0,1)),ProbeTexel(map,p+int2(1,1)),w.x),w.y);
}
float3 ProbeSample(constant uint* map,float3 d,float roughness) {
    float2 oct=d.xy/max(dot(abs(d),float3(1)),1e-6);
    if(d.z<0)oct=(1.-abs(oct.yx))*select(float2(-1),float2(1),oct>=0);
    float2 uv=oct*4.+3.5;
    float level=saturate(roughness)*3.;
    if (level>=3.) return ProbeSlice(map+64*3,uv);
    uint lo=uint(level);
    return mix(ProbeSlice(map+64*lo,uv),ProbeSlice(map+64*(lo+1),uv),level-float(lo));
}
struct TyeProbeVolume { uint map[256]; float4 lower,upper,origin,tint; };
struct TyeIndirect { float3 diffuse,specular; float coverage; };
TyeIndirect SampleEnvironment(float3 world,float3 n,float3 v,float p,constant Lighting& env,
                              constant TyeProbeVolume* volumes) {
    float3 ray=SafeNormal(mix(reflect(-v,n),n,p*p),n);
    bool legacy=env.probeMax.w>0 && all(world>=env.probeMin.xyz) && all(world<=env.probeMax.xyz);
    float strength=legacy ? env.probeMax.w : env.probeMin.w;
    constant uint* map=env.probes+(legacy?256:0);
    float3 sky=SkyGradient(n.y,env.top.xyz,env.horizon.xyz,env.ground.xyz)*env.horizon.w;
    float3 diffuse=strength>0 ? ProbeSample(map,n,1.)*strength : sky;
    float3 spec=strength>0 ? ProbeSample(map,ray,p)*strength : float3(0);
    float total=0;
    float3 localDiffuse=0,localSpec=0;
    for(uint i=0;i<3;++i) {
        constant TyeProbeVolume& box=volumes[i];
        if(box.lower.w<=0)continue;
        float3 d=min(world-box.lower.xyz,box.upper.xyz-world);
        float edge=min(d.x,min(d.y,d.z));
        if(edge<0)continue;
        float weight=box.upper.w>0 ? smoothstep(0.,box.upper.w,edge) : 1.;
        float3 direction=ray;
        if(box.origin.w>0) {
            float3 plane=select(box.lower.xyz,box.upper.xyz,ray>=0.);
            float3 distance=select(float3(1e20),abs(plane-world)/max(abs(ray),float3(1e-6)),abs(ray)>1e-6);
            float3 projected=world+ray*min(distance.x,min(distance.y,distance.z))-box.origin.xyz;
            direction=SafeNormal(mix(ray,SafeNormal(projected,ray),box.origin.w*(1.-p*p)),ray);
        }
        localDiffuse+=ProbeSample(box.map,n,1.)*(weight*box.lower.w)*box.tint.xyz;
        localSpec+=ProbeSample(box.map,direction,p)*(weight*box.lower.w)*box.tint.xyz;
        total+=weight;
    }
    float coverage=saturate(total);
    return {diffuse*(1.-coverage)+localDiffuse/max(total,1.),
            spec*(1.-coverage)+localSpec/max(total,1.),legacy?1.:coverage};
}
float3 Shade(O in,float3 albedo,float3 n,constant Lighting& env,constant TyeProbeVolume* volumes,Material mat,
             float visibility=1.0,uint shadowLight=0) {
    if(!mat.meta.x)return env.counts.z ? float3(0) : albedo;
    float3 v=SafeNormal(env.camera.xyz-in.world,float3(0,0,1));
    float p=max(mat.surface.y,0.045),roughness=p*p;
    float3 du=dfdx(n),dv=dfdy(n);
    roughness=max(roughness,sqrt(roughness*roughness+min(0.25*(dot(du,du)+dot(dv,dv)),0.18)));
    float nv=max(dot(n,v),0.0);float3 f0=mix(float3(0.04),albedo,mat.surface.x);
    float f90=saturate(50.0*dot(f0,float3(0.33333)));float2 fgd=EnvBrdf(p,nv);
    float3 energy=1+f0*(1/max(fgd.x+fgd.y,0.001)-1);
    auto indirect=SampleEnvironment(in.world,n,v,p,env,volumes);
    float3 result=indirect.diffuse*albedo*(1.-mat.surface.x)*mat.surface.z;
    float3 specular=indirect.specular*(f0*fgd.x+fgd.y)*energy*mat.surface.z;
    if(env.counts.z==7)return result;
    if(env.counts.z==8)return specular;
    result=env.counts.z==6 ? float3(0) : result+specular;
    for(uint i=0;i<env.counts.x;++i){GpuLight light=env.lights[i];if(light.spot.z==0)continue;
        float3 l;float atten=1;
        if(light.directionKind.w==0){l=-light.directionKind.xyz;}else{
            float3 delta=light.positionRange.xyz-in.world;float d2=dot(delta,delta);
            l=SafeNormal(delta,n);float ratio=d2/(light.positionRange.w*light.positionRange.w);
            float f=saturate(1-ratio*ratio);atten=f*f/(d2+1);
            if(light.directionKind.w==2)atten*=saturate((dot(l,-light.directionKind.xyz)-light.spot.y)/max(light.spot.x-light.spot.y,1e-4));}
        if(i==shadowLight)atten*=visibility;
        if(atten==0)continue;
        result+=Evaluate(n,v,l,light.colorIntensity.xyz*light.colorIntensity.w*atten,
            albedo,mat.surface.x,p,roughness,f0,f90,energy);
    }
    return result;
}
float2 MaterialUv(O in,Material m) { float2 uv=in.uv*m.uv.xy+m.uv.zw;return float2(uv.x,1-uv.y); }
float4 MaterialSurface(Material m, float2 uv, texture2d<float> metal,
                       texture2d<float> rough, texture2d<float> ao) {
    constexpr sampler s(filter::linear,mip_filter::linear,max_anisotropy(8),address::repeat);
    float4 surface=m.surface;
    float4 metallic=1, roughness=1;
    if (m.meta.w&4) {
        metallic=metal.sample(s,uv);
        surface.x*=metallic[m.channels.x];
    }
    if (m.meta.w&8) {
        roughness=(m.channels.w&1) ? metallic : rough.sample(s,uv);
        surface.y*=roughness[m.channels.y];
    }
    if (m.meta.w&16) {
        float4 occlusion=(m.channels.w&2) ? metallic : (m.channels.w&4) ? roughness : ao.sample(s,uv);
        surface.z*=occlusion[m.channels.z];
    }
    return surface;
}
float3 MappedNormal(O in,float3 n,float3 map,float scale) {
    float3 t=in.tangent.xyz-n*dot(n,in.tangent.xyz);float3 b;
    if(dot(t,t)>1e-12) { t=normalize(t);b=cross(n,t)*in.tangent.w; }
    else {
        float3 dx=dfdx(in.world),dy=dfdy(in.world);float2 ux=dfdx(in.uv),uy=dfdy(in.uv);
        float d=ux.x*uy.y-ux.y*uy.x;
        if(abs(d)<1e-10)return n;
        t=(dx*uy.y-dy*ux.y)/d;t=SafeNormal(t-n*dot(n,t),float3(0));
        b=(dy*ux.x-dx*uy.x)/d;
        b=cross(n,t)*(dot(cross(n,t),b)<0?-1.0:1.0);
    }
    float3 local=map*2-1;local.xy*=scale;
    return SafeNormal(t*local.x+b*local.y+n*local.z,n);
}
float SurfaceHash(float3 p) {
    return fract(p.x*p.y*p.z*(p.x+p.y+p.z));
}
float SurfaceNoise(float3 p) {
    float3 i=floor(p),f=fract(p);
    f=f*f*(3.-2.*f);
    // Every lattice corner uses one of two values per axis.
    const float3 offset=float3(.71,.113,.419);
    float3 lo=fract(i*.3183099+offset)*17.;
    float3 hi=fract((i+1.)*.3183099+offset)*17.;
    float4 corners;
    for(int k=0;k<4;++k) {
        float2 yz=float2((k&1)?hi.y:lo.y,(k&2)?hi.z:lo.z);
        corners[k]=mix(SurfaceHash(float3(lo.x,yz)),SurfaceHash(float3(hi.x,yz)),f.x);
    }
    return mix(mix(corners.x,corners.y,f.y),mix(corners.z,corners.w,f.y),f.z);
}
struct SkyOut { float4 position [[position]]; float2 ndc; };
float2 ShadowDisk(int i,int count,float angle) {
    float a=angle+float(i)*2.39996323;
    return sqrt((float(i)+.5)/float(count))*float2(cos(a),sin(a));
}
float Visibility(O in,float3 n,constant Shadow& shadow,depth2d<float> map) {
    if(!shadow.meta.x)return 1;
    float4 h=shadow.clip*float4(in.world+n*shadow.params.y,1);
    if(h.w<=0)return 1;
    float3 p=h.xyz/h.w;
    if(any(p.xy<float2(-1))||any(p.xy>float2(1))||p.z<0||p.z>1)return 1;
    float2 uv=float2(p.x*0.5+0.5,0.5-p.y*0.5);
    constexpr sampler s(coord::normalized,filter::linear,address::clamp_to_edge,compare_func::less_equal);
    float value=0; float2 texel=1.0/float2(map.get_width(),map.get_height());
    // Each PCF tap compares against the receiver plane at that tap, rather
    // than the centre depth. Half a texel covers the hardware bilinear taps.
    float3 dx=dfdx(float3(uv,p.z)),dy=dfdy(float3(uv,p.z));
    float determinant=dx.x*dy.y-dx.y*dy.x;
    float2 gradient=abs(determinant)>1e-12 ?
        float2(dx.z*dy.y-dy.z*dx.y,dy.z*dx.x-dx.z*dy.x)/determinant : float2(0);
    float footprint=min(dot(abs(gradient),texel)*0.5,0.01);
    if(shadow.params.z>0) {
        // Directional clip rows give UV and depth scale per metre.
        float4x4 rows=transpose(shadow.clip);
        float2 scale=.5*float2(length(rows[0].xyz),length(rows[1].xyz))*shadow.params.z;
        float angle=6.2831853*fract(52.9829189*fract(dot(in.position.xy,float2(.06711056,.00583715))));
        constexpr sampler point(coord::normalized,address::clamp_to_edge,filter::nearest);
        float blockers=0, delta=0;
        float receiver=p.z-shadow.params.x-footprint;
        for(int i=0;i<8;++i) {
            float2 o=ShadowDisk(i,8,angle)*scale*.55;
            float dz=receiver+clamp(dot(o,gradient),-.02,.02)-map.sample(point,uv+o);
            if(dz>0){blockers+=1; delta+=dz;}
        }
        if(blockers==0)return 1;
        float separation=delta/(blockers*max(1e-6,length(rows[2].xyz)));
        float2 radius=max(scale*clamp(.022*separation,.012,.60),1.25*texel);
        for(int i=0;i<16;++i) {
            float2 o=ShadowDisk(i,16,angle+1.7)*radius;
            value+=map.sample_compare(s,uv+o,receiver+clamp(dot(o,gradient),-.02,.02));
        }
        float2 rim=min(uv,1.-uv);
        return mix(1.,value/16.,smoothstep(0.,.02,min(rim.x,rim.y)));
    }
    for(int y=-1;y<=1;++y)for(int x=-1;x<=1;++x) {
        float2 offset=float2(x,y)*texel;
        float reference=p.z+clamp(dot(gradient,offset),-0.02,0.02)-shadow.params.x-footprint;
        value+=map.sample_compare(s,uv+offset,reference);
    }
    return value/9.0;
}
template<bool CanDiscard>
float4 SurfaceColor(O in,constant Lighting& env,constant TyeProbeVolume* volumes,Material m,bool front,
    texture2d<float> base,texture2d<float> normalMap,texture2d<float> metalMap,
    texture2d<float> roughMap,texture2d<float> aoMap,texture2d<float> emissiveMap,
    constant Shadow* shadow,depth2d<float> shadowMap) {
    if (CanDiscard && env.counts.y && dot(float4(in.world,1),env.clipPlane) < 0.0) discard_fragment();
    constexpr sampler s(filter::linear,mip_filter::linear,max_anisotropy(8),address::repeat);
    float2 uv=MaterialUv(in,m);
    float4 tint=in.color*m.baseColor;
    float4 c=float4(Decode(in.color.rgb)*m.baseColor.rgb,tint.a);
    if(m.meta.w&1)c*=base.sample(s,uv);
    if(CanDiscard && m.meta.y==1) {
        float cutoff=m.controls.x;
        if((m.meta.w&1) && env.controls.w>0) {
            float2 width=fwidth(uv)*float2(base.get_width(),base.get_height());
            float lod=log2(max(1.,max(width.x,width.y)));
            float dither=fract(52.9829189*fract(dot(in.position.xy,float2(.06711056,.00583715))));
            float filtered=cutoff*exp2(-clamp(lod-1.,0.,4.));
            cutoff=mix(filtered,cutoff*(.1+1.6*dither),smoothstep(3.5,5.5,lod));
            cutoff=mix(m.controls.x,cutoff,env.controls.w);
            c.rgb*=mix(1.,.45,smoothstep(1.5,4.5,lod)*env.controls.w);
        }
        if(c.a<cutoff)discard_fragment();
    }
    // Skip shadow filtering for discarded fragments, unlit materials and
    // inspection channels that do not consume direct illumination.
    const uint channel=env.counts.z;
    float3 n=SurfaceNormal(in,env.camera.xyz-in.world);
    const bool direct=channel==5 || (m.meta.x && (channel==0 || channel==6 || channel>9));
    float visibility=shadow && direct ? Visibility(in,n,*shadow,shadowMap) : 1;
    if (channel==5) return float4(float3(visibility),1);
    m.surface=MaterialSurface(m,uv,metalMap,roughMap,aoMap);
    if(m.meta.z && !front && dot(in.normal,in.normal)>1e-12)n=-n;
    // Optional weathering for textured opaque surfaces. Preserve the model ORM.
    float normalVariance=0.;
    if(env.controls.y>0 && (m.meta.w&8) && m.meta.y==0) {
        float3 p=in.world;
        float macroA=SurfaceNoise(p*.4),macroB=SurfaceNoise(p*1.48+11.3);
        float up=smoothstep(.15,.85,n.y),exposed=smoothstep(-.4,-.05,n.y);
        float runs=0;
        if (up<1 && exposed>0) {
            float side=p.x+p.z;
            runs=SurfaceNoise(float3(side*9.,p.y*.55,side*.7+3.))*
                 SurfaceNoise(float3(side*29.,p.y*1.1,7.));
            runs=smoothstep(.12,.42,runs)*smoothstep(.3,.7,SurfaceNoise(float3(side*1.1,p.y*.25,1.7)));
        }
        float low=(1.-smoothstep(0.,.5,p.y))*(1.-up);
        float wet=saturate(env.controls.y*exposed*(mix(.65*(.55+.9*runs),.75+.5*macroA,up)+.6*low));
        float closeUp=saturate(1.-length(fwidth(p))*120.);
        float beads=closeUp>0 && wet>0 ? smoothstep(.60,.68,.6*SurfaceNoise(p*170.)+.4*SurfaceNoise(p*410.+5.))*closeUp*wet : 0.;
        float grime=smoothstep(.5,.85,macroA*.6+macroB*.4+(1.-m.surface.z)*.3);
        c.rgb*=1.-.175*grime*env.controls.y;
        float variation=(macroB-.5)*1.4+(macroA-.5)*.8;
        m.surface.y=saturate(mix((m.surface.y+variation*.16*env.controls.y)*mix(1.,env.controls.z,wet),.05,beads));
        m.surface.w*=1.-.45*wet*up;
        c.rgb*=1.+env.controls.y*(.4*(macroA*.65+macroB*.35-.5)-low*.16)-wet*.05;
    }
    if(m.meta.w&2) {
        float3 mapped=normalMap.sample(s,uv).xyz;
        normalVariance=saturate(1.-length(mapped*2.-1.));
        n=MappedNormal(in,n,mapped,m.surface.w);
        if (env.controls.y>0 && (m.meta.w&8) && m.meta.y==0)
            m.surface.y=saturate(sqrt(m.surface.y*m.surface.y+.6*normalVariance*env.controls.y));
    }
    float3 emission=m.emissive.xyz;
    if(m.meta.w&32)emission*=emissiveMap.sample(s,uv).rgb;
    if(channel==2)return float4(n*.5+.5,1);
    if(channel==3)return float4(float3(m.surface.y),1);
    if(channel==4)return float4(float3(m.surface.x),1);
    float3 color = channel==1 ? c.rgb : channel==9 ? emission :
        Shade(in,c.rgb,n,env,volumes,m,visibility,shadow ? shadow->meta.y : 0)+(channel ? float3(0) : emission);
    return float4(env.counts.w ? color : Encode(color), c.a);
}
#define SURFACE_INPUTS constant TyeProbeVolume* volumes [[buffer(6)]],O in [[stage_in]],bool front [[front_facing]],constant Lighting& env [[buffer(1)]],const device Material* materials [[buffer(2)]],texture2d<float> base [[texture(0)]],texture2d<float> normals [[texture(1)]],texture2d<float> metals [[texture(2)]],texture2d<float> roughs [[texture(3)]],texture2d<float> aos [[texture(4)]],texture2d<float> emissives [[texture(5)]]
fragment float4 fragment_main(SURFACE_INPUTS) {
    return SurfaceColor<true>(in,env,volumes,materials[in.materialIndex],front,base,normals,metals,roughs,aos,emissives,nullptr,depth2d<float>());
}
fragment float4 fragment_opaque(SURFACE_INPUTS) {
    return SurfaceColor<false>(in,env,volumes,materials[in.materialIndex],front,base,normals,metals,roughs,aos,emissives,nullptr,depth2d<float>());
}
fragment float4 fragment_main_shadow(SURFACE_INPUTS,
    constant Shadow& shadow [[buffer(3)]],depth2d<float> map [[texture(6)]]) {
    return SurfaceColor<true>(in,env,volumes,materials[in.materialIndex],front,base,normals,metals,roughs,aos,emissives,&shadow,map);
}
fragment float4 fragment_opaque_shadow(SURFACE_INPUTS,
    constant Shadow& shadow [[buffer(3)]],depth2d<float> map [[texture(6)]]) {
    return SurfaceColor<false>(in,env,volumes,materials[in.materialIndex],front,base,normals,metals,roughs,aos,emissives,&shadow,map);
}
vertex O vertex_shadow_instanced(uint i [[vertex_id]],uint instance [[instance_id]],
    const device V* v [[buffer(0)]],const device Inst* inst [[buffer(1)]],constant Shadow& shadow [[buffer(4)]]) {
    O o; o.position=shadow.clip*inst[instance].world*float4(v[i].x,v[i].y,v[i].z,1);
    o.color=float4(v[i].r,v[i].g,v[i].b,v[i].a);o.uv=float2(v[i].u,v[i].v);
    o.world=float3(0);o.normal=float3(0);o.tangent=0;o.materialIndex=inst[instance].materialIndex;return o;
}
vertex O vertex_shadow_skinned(uint i [[vertex_id]],uint instance [[instance_id]],
    const device V* v [[buffer(0)]],const device Inst* inst [[buffer(1)]],
    const device float4x4* bones [[buffer(2)]],const device S* skin [[buffer(3)]],constant Shadow& shadow [[buffer(4)]]) {
    float4 source=float4(v[i].x,v[i].y,v[i].z,1),p=0;float sum=0;
    for(uint j=0;j<4;++j){float w=skin[i].weight[j];if(w>0){p+=w*(bones[inst[instance].paletteOffset+skin[i].joint[j]]*source);sum+=w;}}
    p=sum>0?p/sum:source;O o;o.position=shadow.clip*inst[instance].world*p;
    o.color=float4(v[i].r,v[i].g,v[i].b,v[i].a);o.uv=float2(v[i].u,v[i].v);o.world=float3(0);o.normal=float3(0);o.tangent=0;o.materialIndex=inst[instance].materialIndex;return o;
}
fragment void fragment_shadow_alpha(O in [[stage_in]],texture2d<float> base [[texture(0)]],
    const device Material* materials [[buffer(2)]]) {
    Material m=materials[in.materialIndex];
    constexpr sampler s(filter::linear,mip_filter::linear,max_anisotropy(8),address::repeat);
    if(m.meta.y==1 && base.sample(s,MaterialUv(in,m)).a*in.color.a*m.baseColor.a<m.controls.x)discard_fragment();
}
fragment void fragment_shadow_plain(O in [[stage_in]],const device Material* materials [[buffer(2)]]) {
    Material m=materials[in.materialIndex];
    if(m.meta.y==1 && in.color.a*m.baseColor.a<m.controls.x)discard_fragment();
}
vertex SkyOut vertex_sky(uint id [[vertex_id]]) {
    float2 p=float2(id==1 ? 3.0 : -1.0,id==2 ? 3.0 : -1.0);
    SkyOut o;o.position=float4(p,1,1);o.ndc=p;return o;
}
fragment float4 fragment_sky(SkyOut in [[stage_in]],constant Lighting& env [[buffer(1)]]) {
    float4 farPoint=env.worldFromClip*float4(in.ndc,1,1);
    float3 dir=SafeNormal(farPoint.xyz/farPoint.w-env.camera.xyz,float3(0,1,0));
    float3 c=SkyGradient(dir.y,env.top.xyz,env.horizon.xyz,env.ground.xyz);
    c+=pow(1-abs(dir.y),8.0)*0.15;
    c *= env.top.w;
    return float4(env.counts.w ? c : Encode(c),1);
}
struct UiV { float x,y,u,v; uchar r,g,b,a; };
struct UiOut { float4 position [[position]]; float2 uv; float4 color; };
vertex UiOut vertex_ui(uint i [[vertex_id]],const device UiV* v [[buffer(0)]],
                       constant float2& dimensions [[buffer(1)]]) {
    UiOut o;o.position=float4(2*v[i].x/dimensions.x-1,1-2*v[i].y/dimensions.y,0,1);
    o.uv=float2(v[i].u,v[i].v);o.color=float4(v[i].r,v[i].g,v[i].b,v[i].a)/255.0;return o;
}
fragment float4 fragment_ui(UiOut in [[stage_in]],texture2d<float> image [[texture(0)]],
                            constant uint& textured [[buffer(0)]]) {
    constexpr sampler sampling(address::repeat,filter::linear);
    return in.color*(textured?image.sample(sampling,in.uv):float4(1));
}
)metal";
} // namespace tye::render::metal
