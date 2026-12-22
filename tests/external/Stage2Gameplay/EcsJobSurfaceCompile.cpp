#include <Ecs/include/Support/tye/ecs/EcsJob.hpp>

#include <cstdint>
#include <type_traits>
#include <utility>

struct JobSurfacePosition final { std::int32_t Value = 0; };
struct JobSurfaceVelocity final { std::int32_t Value = 0; };

namespace tye::ecs {
template <>
struct EcsComponentTraits<JobSurfacePosition> {
    static constexpr TypeId Type = MakeTypeId("stage2.job.surface.position");
    static constexpr std::uint64_t LayoutHash = 0x3108506fed1e9221ull;
    static constexpr std::uint32_t Version = 1;
};

template <>
struct EcsComponentTraits<JobSurfaceVelocity> {
    static constexpr TypeId Type = MakeTypeId("stage2.job.surface.velocity");
    static constexpr std::uint64_t LayoutHash = 0x896cfec3db52a477ull;
    static constexpr std::uint32_t Version = 1;
};
}  // namespace tye::ecs

using MoveBuilder = decltype(tye::ecs::Job("Move")
    .Read<JobSurfaceVelocity>().Write<JobSurfacePosition>());
static_assert(MoveBuilder::AccessCount == 2);
static_assert(std::is_move_constructible_v<MoveBuilder::Binding>);
static_assert(!std::is_copy_constructible_v<MoveBuilder::Binding>);

void CheckJobSurface(tye::CommandBindContext& bind,
                     tye::CommandRunContext& run,
                     MoveBuilder::Binding& move) {
    tye::ecs::EcsJobBindContext ecs(bind);
    auto built = ecs.Job("Move").Read<JobSurfaceVelocity>()
        .Write<JobSurfacePosition>().Build();
    if (!built) return;
    move = std::move(built).Value();
    auto each = move.Each(run, [](TyeEcsEntityV1,
                                  const JobSurfaceVelocity& velocity,
                                  JobSurfacePosition& position) {
        position.Value += velocity.Value;
    });
    auto batch = move.ForEachBatch(run, [](auto& view) {
        for (auto row : view.Rows()) {
            view.template Write<JobSurfacePosition>(row).Value +=
                view.template Read<JobSurfaceVelocity>(row).Value;
        }
    });
    static_cast<void>(each);
    static_cast<void>(batch);
}
