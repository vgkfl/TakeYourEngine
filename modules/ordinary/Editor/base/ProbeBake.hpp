#pragma once
#include <Editor/include/Interface/tye/editor/EditorDirectoryPanelApi.hpp>
#include <Render/include/Interface/tye/render/RenderDispatchApi.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace tye::editor::probe {
using Vector=std::array<float,3>;
inline Vector Unit(Vector v) {
    const float inv=1.f/std::hypot(v[0],v[1],v[2]);
    for(auto& x:v)x*=inv;
    return v;
}
inline Vector OctDirection(int x,int y) {
    float u=(x+.5f)/4-1,v=(y+.5f)/4-1,z=1-std::abs(u)-std::abs(v);
    if(z<0) {
        const float old=u;
        u=std::copysign(1-std::abs(v),old);
        v=std::copysign(1-std::abs(old),v);
    }
    return Unit({u,v,z});
}
constexpr unsigned Size=128;
struct Texel { Vector Direction,Color; float Area; };
// Integrate whole faces with the cubemap solid-angle Jacobian. Tiny bright
// windows contribute to every lobe even when very few samples hit them.
inline Texel Decode(unsigned face,unsigned x,unsigned y,const std::uint8_t* src) {
    const float u=(2*x+1.f)/Size-1,v=1-(2*y+1.f)/Size;
    const float sign=face%2?-1.f:1.f;
    Vector dir=face<2?Vector{sign,v,sign*u}:face<4?Vector{u,sign,-sign*v}:Vector{-sign*u,v,sign};
    const float scale=std::ldexp(1.f,int(src[3])-128)/255;
    const float inv=1/std::sqrt(1+u*u+v*v);
    return {Unit(dir),{src[0]*scale,src[1]*scale,src[2]*scale},inv*inv*inv};
}
inline std::uint32_t Encode(Vector c) {
    const int e=std::clamp(int(std::ceil(std::log2(std::max({1.e-12f,c[0],c[1],c[2]})))),-100,12);
    std::uint32_t word=unsigned(e+128)<<24;
    for(unsigned i=0;i<3;++i)word|=unsigned(std::lround(255*std::clamp(std::ldexp(c[i],-e),0.f,1.f)))<<(8*i);
    return word;
}
inline std::uint32_t Filter(const std::vector<Texel>& cube,Vector n,unsigned level) {
    const float alpha=std::max(.015f,float(level*level)/9.f);
    Vector sum{};
    float weight=0;
    for(const auto& s:cube) {
        const auto& d=s.Direction;
        const float cosine=n[0]*d[0]+n[1]*d[1]+n[2]*d[2];
        if(cosine<=0)continue;
        const float denom=1+.5f*(1+cosine)*(alpha*alpha-1);
        const float w=cosine*s.Area/(denom*denom);
        weight+=w;
        for(unsigned j=0;j<3;++j)sum[j]+=w*s.Color[j];
    }
    for(auto& v:sum)v/=weight;
    return Encode(sum);
}
inline bool Bake(const render::RenderDispatchApi* api,void* instance,WorldHandle world,ProbeRegion& region) try {
    auto& output=region.Data;
    if(!api || !instance || !api->CapturePreparedWorld)return false;
    std::vector<std::uint8_t> data(6*Size*Size*4);
    render::MaterialProbeReadback request{};
    request.MeshLayers=region.MeshLayers;
    auto& cube=request.Probe;
    cube.Image={region.MeshLayers?std::uint32_t(sizeof(request)):std::uint32_t(sizeof(cube)),Size,Size*6,Size*4,data.data(),data.size()};
    cube.DrawLayers=output.ForwardLayers;
    cube.CasterLayers=output.CasterLayers;
    std::copy_n(output.Position,3,cube.Position.begin());
    if(api->CapturePreparedWorld(instance,world,2,&cube.Image)!=render::Status::Ok)return false;
    std::vector<Texel> samples;
    samples.reserve(6*Size*Size);
    for(unsigned i=0;i<6*Size*Size;++i)
        samples.push_back(Decode(i/(Size*Size),i%Size,i/Size%Size,data.data()+4*i));
    for(unsigned i=0;i<256;++i)output.Map[i]=Filter(samples,OctDirection(i%8,i/8%8),i/64);
    return true;
} catch(...) {return false;}
}
