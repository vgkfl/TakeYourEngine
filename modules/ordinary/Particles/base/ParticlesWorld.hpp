#ifndef TYE_PARTICLES_PRIVATE_WORLD_HPP
#define TYE_PARTICLES_PRIVATE_WORLD_HPP

#include <Particles/include/Interface/tye/particles/ParticlesControlApi.hpp>

#include <mutex>
#include <vector>

namespace tye::particles {

class World final {
public:
    World(WorldHandle world, ModuleGenerationOwner owner);
    World(const World&) = delete;
    World& operator=(const World&) = delete;

    std::uint32_t Create(const EmitterDesc* desc,
                         EmitterHandle* output) noexcept;
    std::uint32_t Update(EmitterHandle handle,
                         const EmitterDesc* desc) noexcept;
    std::uint32_t DestroyEmitter(EmitterHandle handle) noexcept;
    std::uint32_t Advance(std::uint32_t fixedDeltaMicros,
                          std::uint32_t tickCount) noexcept;
    std::uint32_t Describe(SnapshotInfo* info) const noexcept;
    std::uint32_t Read(Particle* output, std::uint32_t capacity,
                       SnapshotInfo* info) const noexcept;
    void Reset() noexcept;

private:
    struct Emitter final {
        EmitterHandle Handle{};
        EmitterDesc Desc{};
        std::uint64_t Remainder = 0;
        std::uint64_t NextOrdinal = 0;
    };

    void EraseEmitter(std::size_t index) noexcept;
    void Publish() noexcept;
    bool Owns(EmitterHandle handle) const noexcept;

    WorldHandle _world;
    ModuleGenerationOwner _owner;
    std::uint64_t _instance = 0;
    std::uint64_t _nextSerial = 1;
    mutable std::mutex _mutex;
    std::vector<Emitter> _emitters;
    std::vector<Particle> _live;
    std::vector<Particle> _published;
    SnapshotInfo _info{};
};

}  // namespace tye::particles

#endif
