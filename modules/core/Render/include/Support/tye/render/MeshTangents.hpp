#pragma once
#include <Render/include/Interface/tye/render/RenderControlApi.hpp>
#include <array>
#include <cmath>
#include <span>
#include <vector>

namespace tye::render {
// Preparation-only. Mesh producers already split UV/normal seams. Degenerate
// UVs leave zero tangents, which selects the Shader's derivative fallback.
inline bool GenerateTangents(std::span<Vertex> vertices,std::span<const std::uint32_t> indices) {
    if(indices.size()%3 || vertices.size()*sizeof(Vertex)+indices.size()*sizeof(std::uint32_t)>MaxGeometryBytes)return false;
    using V3=std::array<float,3>;
    std::vector<V3> tangents(vertices.size()),bitangents(vertices.size());
    const auto dot=[](V3 a,V3 b){return a[0]*b[0]+a[1]*b[1]+a[2]*b[2];};
    const auto cross=[](V3 a,V3 b){return V3{a[1]*b[2]-a[2]*b[1],a[2]*b[0]-a[0]*b[2],a[0]*b[1]-a[1]*b[0]};};
    for(std::size_t i=0;i<indices.size();i+=3) {
        const auto ia=indices[i],ib=indices[i+1],ic=indices[i+2];
        if(ia>=vertices.size()||ib>=vertices.size()||ic>=vertices.size())return false;
        const auto& a=vertices[ia];const auto& b=vertices[ib];const auto& c=vertices[ic];
        const V3 ab{b.PositionX-a.PositionX,b.PositionY-a.PositionY,b.PositionZ-a.PositionZ};
        const V3 ac{c.PositionX-a.PositionX,c.PositionY-a.PositionY,c.PositionZ-a.PositionZ};
        const float bu=b.TexCoordU-a.TexCoordU,bv=b.TexCoordV-a.TexCoordV;
        const float cu=c.TexCoordU-a.TexCoordU,cv=c.TexCoordV-a.TexCoordV,d=bu*cv-bv*cu;
        if(!std::isfinite(d))return false;
        if(std::abs(d)<1e-10f)continue;
        for(unsigned axis=0;axis<3;++axis) {
            const float t=(ab[axis]*cv-ac[axis]*bv)/d,bt=(ac[axis]*bu-ab[axis]*cu)/d;
            if(!std::isfinite(t)||!std::isfinite(bt))return false;
            for(auto index:{ia,ib,ic}){tangents[index][axis]+=t;bitangents[index][axis]+=bt;}
        }
    }
    // Validate the complete candidate before modifying the producer's array.
    std::vector<std::array<float,4>> output(vertices.size());
    for(std::size_t i=0;i<vertices.size();++i) {
        const auto& v=vertices[i];V3 n{v.NormalX,v.NormalY,v.NormalZ};auto t=tangents[i];
        const auto nn=dot(n,n);if(!std::isfinite(nn))return false;
        if(nn>1e-12f) {const auto projection=dot(n,t)/nn;for(unsigned a=0;a<3;++a)t[a]-=n[a]*projection;}
        const auto tt=dot(t,t);if(!std::isfinite(tt))return false;
        if(tt>1e-12f)for(unsigned a=0;a<3;++a)t[a]/=std::sqrt(tt);
        else t={};
        output[i]={t[0],t[1],t[2],dot(cross(n,t),bitangents[i])<0?-1.f:1.f};
    }
    for(std::size_t i=0;i<vertices.size();++i) {
        auto& v=vertices[i];v.TangentX=output[i][0];v.TangentY=output[i][1];v.TangentZ=output[i][2];v.TangentSign=output[i][3];
    }
    return true;
}
} // namespace tye::render
