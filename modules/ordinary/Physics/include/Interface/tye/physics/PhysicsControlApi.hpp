#ifndef TYE_PHYSICS_CONTROL_API_HPP
#define TYE_PHYSICS_CONTROL_API_HPP

#include <cstdint>

#include <ModuleSdk/include/Support/tye/common/Handle.hpp>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>
#include <ModuleSdk/include/Support/tye/module/ClientRetirementToken.hpp>

namespace tye::physics {

inline constexpr std::uint32_t MaxBodies = 256;
inline constexpr std::uint32_t MaxStepBatch = 600;
inline constexpr std::uint32_t MaxFixedDeltaMicros = 100'000;
inline constexpr std::uint32_t MaxBodyPairs = 4096;
inline constexpr std::uint32_t MaxContactConstraints = 1024;
inline constexpr std::uint32_t MaxContactRecords = 1024;

enum ResultCode : std::uint32_t {
    Ok = 1,
    Invalid = 2,
    Full = 3,
    Missing = 4,
    Exhausted = 5,
};

enum class ShapeKind : std::uint32_t { Sphere = 1, Box = 2, Capsule = 3 };
enum class MotionKind : std::uint32_t { Static = 1, Dynamic = 2, Kinematic = 3 };

struct Vec3 final {
    float X = 0;
    float Y = 0;
    float Z = 0;
};

struct Shape final {
    ShapeKind Kind = ShapeKind::Sphere;
    // Sphere uses Radius; Box uses local HalfExtents and the body's rotation.
    float Radius = 0;
    Vec3 HalfExtents{};
    // Capsule is aligned with local Y; excludes the hemispherical caps.
    float HalfHeight = 0;
};

struct Quaternion final {
    float X = 0, Y = 0, Z = 0, W = 1;
};

struct BodyDesc final {
    Shape Geometry{};
    MotionKind Motion = MotionKind::Static;
    Vec3 Position{};
    Vec3 Velocity{};
    Quaternion Rotation{};
    Vec3 AngularVelocity{}; // radians/second
    float Mass = 1;        // kilograms, dynamic bodies only
    float Friction = 0.5f;
    float Restitution = 0;
    float GravityFactor = 1;
    std::uint32_t Sensor = 0; // overlap-only body, no collision response
    std::uint32_t Continuous = 0; // linear CCD for dynamic bodies
};

struct BodyHandle final {
    WorldHandle World{};
    ModuleGenerationOwner Owner{};
    std::uint64_t Instance = 0;
    std::uint64_t Serial = 0;

    friend bool operator==(const BodyHandle&, const BodyHandle&) = default;
};

struct BodySnapshot final {
    BodyHandle Handle{};
    BodyDesc Description{};
};

struct SnapshotInfo final {
    std::uint64_t Tick = 0;
    std::uint32_t Count = 0;
    std::uint32_t OverlapPairs = 0;
};

struct RayHit final {
    BodyHandle Body{};
    Vec3 Position{};
    Vec3 Normal{};
    float Distance = 0;
};

// Copied observations from the last tick of a successful Advance. Normal is
// First -> Second; ClosingSpeed is the pre-solver normal approach speed (m/s),
// not a solved impulse. Sensors are identified and may be ignored by consumers.
struct Contact final {
    BodyHandle First{}, Second{};
    Vec3 Position{}, Normal{};
    float ClosingSpeed = 0;
    std::uint32_t Added = 0, Sensor = 0;
};
struct ContactInfo final {
    std::uint64_t Tick = 0;
    std::uint32_t Count = 0, Dropped = 0;
};

struct PhysicsControlApi final {
    static constexpr TypeId TyeControlType =
        MakeTypeId("tye.physics.world.control");
    static constexpr std::uint32_t TyeInterfaceVersion = 4;
    static constexpr std::uint64_t TyeContractHash = 0x70d1be8720a1f904ull;

    // Descriptors are copied; client pointers and callbacks are never retained.
    std::uint32_t (*CreateBody)(void*, const BodyDesc*, BodyHandle*) noexcept = nullptr;
    std::uint32_t (*UpdateBody)(void*, BodyHandle, const BodyDesc*) noexcept = nullptr;
    std::uint32_t (*DestroyBody)(void*, BodyHandle) noexcept = nullptr;
    // Caller owns scheduling. Synchronous Jolt steps; no module-owned workers.
    // Default gravity is (0,-9.81,0), in metres/second squared.
    std::uint32_t (*Advance)(void*, std::uint32_t fixedDeltaMicros,
                             std::uint32_t tickCount) noexcept = nullptr;
    std::uint32_t (*DescribeSnapshot)(void*, SnapshotInfo*) noexcept = nullptr;
    std::uint32_t (*ReadSnapshot)(void*, BodySnapshot*, std::uint32_t,
                                  SnapshotInfo*) noexcept = nullptr;
    // Returns all overlapping body handles in insertion order.
    // On failure, count and output are unchanged.
    std::uint32_t (*QueryOverlap)(void*, const Shape*, Vec3 position,
                                  BodyHandle*, std::uint32_t,
                                  std::uint32_t* count) noexcept = nullptr;
    std::uint32_t (*SetGravity)(void*, Vec3) noexcept = nullptr;
    std::uint32_t (*ApplyImpulse)(void*, BodyHandle, Vec3 impulse) noexcept = nullptr;
    // Direction is normalized internally. Missing leaves output unchanged.
    // A ray starting inside a body has distance 0 and normal opposite its direction.
    std::uint32_t (*Raycast)(void*, Vec3 origin, Vec3 direction,
                             float maxDistance, RayHit*) noexcept = nullptr;
    std::uint32_t (*CreateOwnedBody)(void*,const BodyDesc*,module::ClientRetirementToken*,BodyHandle*) noexcept=nullptr;
    std::uint32_t (*CollectRetiredClients)(void*) noexcept=nullptr;
    // Non-consuming; short output preserves both output and info. Failed
    // Advance preserves the previous contact snapshot. Reset clears it.
    std::uint32_t (*ReadContacts)(void*,Contact*,std::uint32_t,ContactInfo*) noexcept=nullptr;
    // Explicit opt-in. Default off; toggling clears the published observations.
    std::uint32_t (*SetContactReporting)(void*,std::uint32_t enabled) noexcept=nullptr;
};

}  // namespace tye::physics

#endif
