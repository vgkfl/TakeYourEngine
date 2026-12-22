#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <span>
#include <vector>

namespace coastal {
using Point = std::array<float,3>;
using Triangle = std::array<Point,3>;
using Row = std::array<float,4>;
using Matrix = std::array<float,16>;
struct Segment {
    Row Ends;    // ax, az, bx, bz
    Row Motion;  // outward normal xz, velocity xz (metres/sec)
};

// Intersect only edges that straddle the plane. The half-open test handles
// vertices on the plane and rejects horizontal caps and degenerate segments.
inline std::vector<Segment> Slice(std::span<const Triangle> triangles,const Matrix& m,float level) {
    std::vector<Segment> result;
    for (const auto& tri : triangles) {
        Triangle q{};
        for (unsigned i=0;i<3;++i)
            for (unsigned j=0;j<3;++j)
                q[i][j]=m[j]*tri[i][0]+m[j+4]*tri[i][1]+m[j+8]*tri[i][2]+m[j+12];
        Row ends{};
        unsigned count=0;
        for (unsigned i=0;i<3;++i) {
            const auto& a=q[i];
            const auto& b=q[(i+1)%3];
            if ((a[1]<level)==(b[1]<level)) continue;
            float t=(level-a[1])/(b[1]-a[1]);
            ends[count++]=std::lerp(a[0],b[0],t);
            ends[count++]=std::lerp(a[2],b[2],t);
        }
        if (!count || std::hypot(ends[0]-ends[2],ends[1]-ends[3])<.0001f) continue;
        auto normal=[&](unsigned a,unsigned b) {
            return (q[1][a]-q[0][a])*(q[2][b]-q[0][b])-(q[1][b]-q[0][b])*(q[2][a]-q[0][a]);
        };
        float nx=normal(1,2),nz=normal(0,1),len=std::hypot(nx,nz);
        if (len>1.e-8f) result.push_back({ends,{nx/len,nz/len,0,0}});
    }
    return result;
}

// Row zero describes the world footprint. The next 128 rows point to
// tile-local records, including an 8 m halo so interpolation has no seams.
struct ContactGrid {
    static constexpr unsigned Columns=8,Rows=16;
    Row Bounds;
    std::array<std::vector<Segment>,Columns*Rows> Tiles;
    void Add(Segment line) {
        for (unsigned y=0;y<Rows;++y) for (unsigned x=0;x<Columns;++x) {
            float dx=Bounds[2]/Columns,dz=Bounds[3]/Rows;
            float left=Bounds[0]+x*dx,top=Bounds[1]+y*dz;
            const auto& p=line.Ends;
            if (std::max(p[0],p[2])<left-8 || std::min(p[0],p[2])>left+dx+8 ||
                std::max(p[1],p[3])<top-8 || std::min(p[1],p[3])>top+dz+8) continue;
            Tiles[y*Columns+x].push_back(line);
        }
    }
    std::vector<Row> Pack() const {
        std::vector<Row> data(1+Tiles.size());
        data[0]=Bounds;
        for (unsigned i=0;i<Tiles.size();++i) {
            data[1+i]={float(data.size()),float(Tiles[i].size()),0,0};
            for (auto& line:Tiles[i]) {
                data.push_back(line.Ends);
                data.push_back(line.Motion);
            }
        }
        return data;
    }
};
}
