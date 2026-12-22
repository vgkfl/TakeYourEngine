#ifndef TYE_PARTICLES_CONTROL_API_HPP
#define TYE_PARTICLES_CONTROL_API_HPP

#include <cstdint>

#include <ModuleSdk/include/Support/tye/common/Handle.hpp>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>

namespace tye::particles {

inline constexpr std::uint32_t MaxEmitters = 64;
inline constexpr std::uint32_t MaxParticles = 4096;
inline constexpr std::uint32_t MaxAdvanceBatch = 600;
inline constexpr std::uint32_t MaxFixedDeltaMicros = 100'000;

enum ResultCode : std::uint32_t {
    Ok = 1,
    Invalid = 2,
    Full = 3,
    Missing = 4,
    Exhausted = 5,
};

struct Vec3 final {
    float X = 0;
    float Y = 0;
    float Z = 0;
};

struct EmitterDesc final {
    std::uint32_t Seed = 0;
    std::uint32_t RatePerSecond = 0;
    std::uint32_t LifetimeTicks = 0;
    Vec3 Position{};
    Vec3 Velocity{};
    Vec3 VelocityJitter{};
};

struct EmitterHandle final {
    WorldHandle World{};
    ModuleGenerationOwner Owner{};
    std::uint64_t Instance = 0;
    std::uint64_t Serial = 0;

    friend bool operator==(const EmitterHandle&, const EmitterHandle&) = default;
};

struct Particle final {
    EmitterHandle Emitter{};
    std::uint64_t SpawnOrdinal = 0;
    Vec3 Position{};
    Vec3 Velocity{};
    std::uint32_t AgeTicks = 0;
    std::uint32_t LifetimeTicks = 0;
};

struct SnapshotInfo final {
    std::uint64_t Tick = 0;
    std::uint64_t Dropped = 0;
    std::uint32_t Count = 0;
};

struct ParticlesControlApi final {
    static constexpr TypeId TyeControlType =
        MakeTypeId("tye.particles.world.control");
    static constexpr std::uint32_t TyeInterfaceVersion = 1;
    static constexpr std::uint64_t TyeContractHash = 0x17739d6acbc85129ull;

    // The descriptor is copied; no client pointer or callback is retained.
    std::uint32_t (*CreateEmitter)(
        void*, const EmitterDesc*, EmitterHandle*) noexcept = nullptr;
    std::uint32_t (*UpdateEmitter)(
        void*, EmitterHandle, const EmitterDesc*) noexcept = nullptr;
    // Destroy also removes that emitter's currently live particles.
    std::uint32_t (*DestroyEmitter)(void*, EmitterHandle) noexcept = nullptr;
    // The caller owns scheduling and supplies a fixed duration for each tick.
    std::uint32_t (*Advance)(void*, std::uint32_t fixedDeltaMicros,
                             std::uint32_t tickCount) noexcept = nullptr;
    std::uint32_t (*DescribeSnapshot)(void*, SnapshotInfo*) noexcept = nullptr;
    // A complete caller-owned copy. Any failure leaves info and output untouched;
    // query DescribeSnapshot first to size the buffer, then retry if it grew.
    std::uint32_t (*ReadSnapshot)(void*, Particle*, std::uint32_t,
                                  SnapshotInfo*) noexcept = nullptr;
};

}  // namespace tye::particles

#endif
