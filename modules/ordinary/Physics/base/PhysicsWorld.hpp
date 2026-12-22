#ifndef TYE_PHYSICS_PRIVATE_WORLD_HPP
#define TYE_PHYSICS_PRIVATE_WORLD_HPP

#include <Physics/include/Interface/tye/physics/PhysicsControlApi.hpp>

#include <array>
#include <mutex>
#include <memory>

namespace tye::physics {

class World final {
public:
    World(WorldHandle world, ModuleGenerationOwner owner);
    ~World();
    World(const World&) = delete;
    World& operator=(const World&) = delete;

    std::uint32_t Create(const BodyDesc* desc, BodyHandle* output,module::ClientRetirementToken* client=nullptr) noexcept;
    std::uint32_t CollectRetiredClients() noexcept;
    std::uint32_t Update(BodyHandle handle, const BodyDesc* desc) noexcept;
    std::uint32_t Destroy(BodyHandle handle) noexcept;
    std::uint32_t Advance(std::uint32_t fixedDeltaMicros,
                          std::uint32_t tickCount) noexcept;
    std::uint32_t Describe(SnapshotInfo* info) const noexcept;
    std::uint32_t Read(BodySnapshot* output, std::uint32_t capacity,
                       SnapshotInfo* info) const noexcept;
    std::uint32_t Query(const Shape* shape, Vec3 position, BodyHandle* output,
                        std::uint32_t capacity, std::uint32_t* count) const noexcept;
    void Reset() noexcept;
    std::uint32_t SetGravity(Vec3 gravity) noexcept;
    std::uint32_t ApplyImpulse(BodyHandle, Vec3 impulse) noexcept;
    std::uint32_t Raycast(Vec3 origin, Vec3 direction, float maxDistance,
                          RayHit* output) const noexcept;
    std::uint32_t ReadContacts(Contact*,std::uint32_t,ContactInfo*) const noexcept;
    std::uint32_t SetContactReporting(std::uint32_t) noexcept;

private:
    struct Body final {
        BodyHandle Handle{};
        BodyDesc Desc{};
        std::uint32_t BackendId = 0;
        module::ClientRetirementToken* Client=nullptr;
    };

    bool Owns(BodyHandle handle) const noexcept;
    void RefreshPairs() noexcept;
    void SweepClients() noexcept;
    std::uint32_t PairsWith(std::uint32_t index, const BodyDesc& desc) const noexcept;
    struct Backend;
    std::unique_ptr<Backend> _backend;

    WorldHandle _world;
    ModuleGenerationOwner _owner;
    std::uint64_t _instance = 0;
    std::uint64_t _nextSerial = 1;
    mutable std::mutex _mutex;
    std::array<Body, MaxBodies> _bodies{};
    SnapshotInfo _info{};
    std::array<Contact,MaxContactRecords> _contacts{};
    ContactInfo _contactInfo{};
};

}  // namespace tye::physics

#endif
