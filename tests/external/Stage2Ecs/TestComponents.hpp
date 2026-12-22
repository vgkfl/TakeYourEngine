#ifndef TYE_STAGE2_ECS_TEST_COMPONENTS_HPP
#define TYE_STAGE2_ECS_TEST_COMPONENTS_HPP

#include <Ecs/include/Interface/tye/ecs/EcsWorldApi.h>

#include <atomic>
#include <cstdint>

constexpr std::uint64_t PositionType = 0x455353706f736974ull;
constexpr std::uint64_t VelocityType = 0x45535376656c6f63ull;
constexpr std::uint64_t PointerType = 0x455353706f696e74ull;
constexpr std::uint64_t PositionLayout = 0x1234fedcba987651ull;
constexpr std::uint64_t VelocityLayout = 0x2234fedcba987651ull;
constexpr std::uint64_t PointerLayout = 0x3234fedcba987651ull;

struct Position { std::int32_t X, Y; };
struct Velocity { std::int32_t X; };
struct PointerComponent { void* Address; };

struct VisitBarrier { std::atomic_uint32_t Arrived{0}; };

struct VisitStats {
    std::uint32_t Calls = 0;
    std::uint32_t Rows = 0;
    std::int64_t Sum = 0;
    const void* FirstAddress = nullptr;
    void* World = nullptr;
    const TyeEcsWriteApiV1* Write = nullptr;
    std::uint32_t (*Commit)(void*) = nullptr;
    TyeEcsEntityV1 Entity{};
    std::uint32_t MutationStatus = TYE_ECS_OK_V1;
    std::uint32_t SetStatus = TYE_ECS_OK_V1;
    std::uint32_t RemoveStatus = TYE_ECS_OK_V1;
    std::uint32_t CommitStatus = TYE_ECS_OK_V1;
    std::uint32_t MixedAccessOk = 1;
    std::uint32_t StopAfterFirst = 0;
    VisitBarrier* Barrier = nullptr;
    const TyeEcsEntityV1* ExpectedEntities = nullptr;
    std::uint32_t ExpectedEntityCount = 0;
};

#endif
