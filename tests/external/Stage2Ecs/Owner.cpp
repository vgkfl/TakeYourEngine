#include "TestComponents.hpp"

#include <thread>

#if defined(_WIN32)
#define TEST_EXPORT __declspec(dllexport)
#else
#define TEST_EXPORT __attribute__((visibility("default")))
#endif

namespace {

#if defined(STAGE2_ECS_VELOCITY)
using Component = Velocity;
constexpr auto Type = VelocityType;
constexpr auto Layout = VelocityLayout;
#else
using Component = Position;
constexpr auto Type = PositionType;
#if defined(STAGE2_ECS_LAYOUT_V2)
constexpr auto Layout = 0x1234fedcba987652ull;
#else
constexpr auto Layout = PositionLayout;
#endif
#endif

}

extern "C" TEST_EXPORT TyeEcsComponentContractV1 Stage2GetContract() {
    return {Type, Layout, 1, sizeof(Component)};
}

extern "C" TEST_EXPORT uint32_t Stage2ReadPage(
    void* context, const TyeEcsEntityV1* entities, const void* values,
    uint32_t count, uint32_t stride) {
    auto& stats = *static_cast<VisitStats*>(context);
    if (!values || stride != sizeof(Component) || !count ||
        count > TYE_ECS_BATCH_LIMIT_V1) return 0;
    const auto firstRow = stats.Rows;
    if (stats.ExpectedEntities &&
        (!entities || firstRow + count > stats.ExpectedEntityCount)) return 0;
    ++stats.Calls;
    stats.Rows += count;
    if (!stats.FirstAddress) stats.FirstAddress = values;
    for (uint32_t row = 0; row < count; ++row) {
        const auto& value = *reinterpret_cast<const Component*>(
            static_cast<const unsigned char*>(values) + row * stride);
        stats.Sum += value.X;
        if (entities && !entities[row].Slot) return 0;
        if (stats.ExpectedEntities) {
            const auto& expected = stats.ExpectedEntities[firstRow + row];
            const auto& actual = entities[row];
            if (actual.WorldIndex != expected.WorldIndex ||
                actual.WorldGeneration != expected.WorldGeneration ||
                actual.Slot != expected.Slot ||
                actual.Generation != expected.Generation) return 0;
        }
    }
    if (stats.Write && stats.Calls == 1) {
        stats.MutationStatus = stats.Write->QueueDestroy(stats.World, stats.Entity);
        const Component replacement{};
        stats.SetStatus = stats.Write->QueueSetComponent(
            stats.World, Type, stats.Entity, &replacement, sizeof(replacement));
        stats.RemoveStatus = stats.Write->QueueRemoveComponent(
            stats.World, Type, stats.Entity);
        if (stats.Commit) stats.CommitStatus = stats.Commit(stats.World);
    }
    return stats.StopAfterFirst ? 0u : 1u;
}

extern "C" TEST_EXPORT uint32_t Stage2WritePage(
    void* context, const TyeEcsEntityV1* entities, void* values,
    uint32_t count, uint32_t stride) {
    auto& stats = *static_cast<VisitStats*>(context);
    if (!values || stride != sizeof(Component) || !count ||
        count > TYE_ECS_BATCH_LIMIT_V1) return 0;
    ++stats.Calls;
    stats.Rows += count;
    if (stats.Barrier && stats.Calls == 1) {
        stats.Barrier->Arrived.fetch_add(1, std::memory_order_acq_rel);
        for (uint32_t spin = 0;
             spin < 1000000 &&
             stats.Barrier->Arrived.load(std::memory_order_acquire) < 2;
             ++spin) std::this_thread::yield();
        if (stats.Barrier->Arrived.load(std::memory_order_acquire) < 2) return 0;
    }
    for (uint32_t row = 0; row < count; ++row) {
        auto& value = *reinterpret_cast<Component*>(
            static_cast<unsigned char*>(values) + row * stride);
        ++value.X;
        stats.Sum += value.X;
        if (entities && !entities[row].Slot) return 0;
    }
    return 1;
}

extern "C" TEST_EXPORT uint32_t Stage2ReadJoin(
    void* context, const TyeEcsEntityV1* entities,
    const void* const* values, uint32_t rows, uint32_t typeCount) {
    auto& stats = *static_cast<VisitStats*>(context);
    if (!entities || !values || typeCount != 2 || !rows ||
        rows > TYE_ECS_BATCH_LIMIT_V1) return 0;
    ++stats.Calls;
    stats.Rows += rows;
    for (uint32_t row = 0; row < rows; ++row) {
        const auto& position = *static_cast<const Position*>(values[row * 2]);
        const auto& velocity = *static_cast<const Velocity*>(values[row * 2 + 1]);
        if (!entities[row].Slot) return 0;
        stats.Sum += position.X + position.Y + velocity.X;
        if (!stats.FirstAddress) stats.FirstAddress = &position;
    }
    return 1;
}

extern "C" TEST_EXPORT uint32_t Stage2WriteJoin(
    void* context, const TyeEcsEntityV1* entities,
    const void* const* values, void* const* writable,
    uint32_t rows, uint32_t typeCount) {
    auto& stats = *static_cast<VisitStats*>(context);
    if (!entities || !values || !writable || typeCount != 2 || !rows ||
        rows > TYE_ECS_BATCH_LIMIT_V1) return 0;
    ++stats.Calls;
    stats.Rows += rows;
    for (uint32_t row = 0; row < rows; ++row) {
        auto* position = static_cast<Position*>(writable[row * 2]);
        const auto* velocity = static_cast<const Velocity*>(values[row * 2 + 1]);
        if (!position || writable[row * 2 + 1] || !velocity ||
            !entities[row].Slot) stats.MixedAccessOk = 0;
        if (position) {
            position->X += velocity->X;
            stats.Sum += position->X;
        }
    }
    return 1;
}
