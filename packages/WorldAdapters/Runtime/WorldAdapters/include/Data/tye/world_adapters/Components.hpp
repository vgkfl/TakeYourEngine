#pragma once
#include <cstdint>
namespace tye::world_adapters {
struct PhysicsBody {
    std::uint64_t Revision=1;
    std::uint32_t Enabled=1,Shape=1,Motion=2;
    float Radius=0.5f,HalfX=0.5f,HalfY=0.5f,HalfZ=0.5f,HalfHeight=0.5f;
    float Mass=1,Friction=0.5f,Restitution=0,GravityFactor=1;
    std::uint32_t Sensor=0,Continuous=0;
    bool operator==(const PhysicsBody&) const=default;
};
struct AudioSource {
    std::uint64_t Clip=0,Playback=1;
    std::uint32_t Enabled=1,Playing=1,Loop=0;
    float Gain=1,Pitch=1,SpatialBlend=1,MinDistance=1,MaxDistance=100;
};
struct AudioListener {std::uint32_t Enabled=1;};
}
