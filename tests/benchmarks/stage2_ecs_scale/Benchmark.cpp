#include <Ecs/base/EcsComponentCatalog.hpp>
#include <Ecs/control/EcsWorld.hpp>
#include <Transform/base/TransformWorld.hpp>
#include <TransformEcs/include/Support/tye/transform_ecs/WorldApi.hpp>

#include <entt.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;
constexpr std::uint32_t WarmupCount = 10;

struct Position { std::int32_t X, Y; };
struct Velocity { std::int32_t X; };
constexpr std::uint64_t PositionType = 0x455353706f736974ull;
constexpr std::uint64_t VelocityType = 0x45535376656c6f63ull;

void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

const std::array<tye::ecs::ComponentType, 2>& Catalog() {
    static const std::array<tye::ecs::ComponentType, 2> catalog{
        tye::ecs::MakeComponentType<Position>(PositionType, 0x1234fedcba987651ull),
        tye::ecs::MakeComponentType<Velocity>(VelocityType, 0x2234fedcba987651ull)};
    return catalog;
}

std::uint32_t SumPositionVelocity(void* context, const TyeEcsEntityV1*,
                                  const void* const* values, std::uint32_t rows,
                                  std::uint32_t columns) {
    if (columns != 2) return 0;
    auto& sum = *static_cast<std::uint64_t*>(context);
    for (std::uint32_t row = 0; row < rows; ++row) {
        const auto& position = *static_cast<const Position*>(values[row * columns]);
        const auto& velocity = *static_cast<const Velocity*>(values[row * columns + 1]);
        sum += static_cast<std::uint32_t>(position.X) +
               static_cast<std::uint32_t>(velocity.X);
    }
    return 1;
}

TyeTransformTrsV3 Local(float x) {
    return {{x, 0, 0}, {0, 0, 0, 1}, {1, 1, 1}};
}

struct Summary {
    double MedianUs;
    double P95Us;
    double MinUs;
    double MaxUs;
};

template <typename Function>
Summary Measure(std::uint32_t iterations, Function&& function) {
    for (std::uint32_t run = 0; run < WarmupCount; ++run)
        function(iterations + run);
    std::vector<double> samples;
    samples.reserve(iterations);
    for (std::uint32_t run = 0; run < iterations; ++run) {
        const auto begin = Clock::now();
        function(run);
        const auto end = Clock::now();
        samples.push_back(std::chrono::duration<double, std::micro>(end - begin).count());
    }
    std::sort(samples.begin(), samples.end());
    return {samples[samples.size() / 2], samples[(samples.size() * 95) / 100],
            samples.front(), samples.back()};
}

template <typename Prepare, typename Function>
Summary MeasurePrepared(std::uint32_t iterations, Prepare&& prepare,
                        Function&& function) {
    for (std::uint32_t run = 0; run < WarmupCount; ++run) {
        prepare(iterations + run);
        function(iterations + run);
    }
    std::vector<double> samples;
    samples.reserve(iterations);
    for (std::uint32_t run = 0; run < iterations; ++run) {
        prepare(run);
        const auto begin = Clock::now();
        function(run);
        const auto end = Clock::now();
        samples.push_back(std::chrono::duration<double, std::micro>(end - begin).count());
    }
    std::sort(samples.begin(), samples.end());
    return {samples[samples.size() / 2], samples[(samples.size() * 95) / 100],
            samples.front(), samples.back()};
}

template <typename Function, typename Cleanup>
Summary MeasureWithCleanup(std::uint32_t iterations, Function&& function,
                           Cleanup&& cleanup) {
    for (std::uint32_t run = 0; run < WarmupCount; ++run) {
        function(iterations + run);
        cleanup(iterations + run);
    }
    std::vector<double> samples;
    samples.reserve(iterations);
    for (std::uint32_t run = 0; run < iterations; ++run) {
        const auto begin = Clock::now();
        function(run);
        const auto end = Clock::now();
        cleanup(run);
        samples.push_back(std::chrono::duration<double, std::micro>(end - begin).count());
    }
    std::sort(samples.begin(), samples.end());
    return {samples[samples.size() / 2], samples[(samples.size() * 95) / 100],
            samples.front(), samples.back()};
}

void Print(std::uint32_t count, const char* operation, std::uint32_t iterations,
           Summary sample) {
    std::printf("%u,%s,%u,%.3f,%.3f,%.3f,%.3f\n", count, operation,
                iterations, sample.MedianUs, sample.P95Us,
                sample.MinUs, sample.MaxUs);
}

void Run(std::uint32_t count, std::uint32_t iterations) {
    tye::ecs::World ecs(7, 1, Catalog());
    tye::transform::World transform(7, 1);
    const auto& ecsRead = tye::ecs::ReadApi();
    const auto& ecsWrite = tye::ecs::WriteApi();
    const tye::transform_ecs::WorldApi transformApi(tye::transform::Api());
    TyeEcsEntityV1 firstRoot{};
    TyeEcsEntityV1 secondRoot{};
    Check(ecs.QueueCreate({}, &firstRoot) == TYE_ECS_OK_V1 &&
          ecs.QueueCreate({}, &secondRoot) == TYE_ECS_OK_V1 &&
          ecs.Commit() == TYE_ECS_OK_V1, "root setup failed");

    std::vector<TyeEcsEntityV1> entities(count);
    entities[0] = firstRoot;
    entities[1] = secondRoot;
    for (std::uint32_t index = 2; index < count; ++index) {
        Check(ecs.QueueCreate(firstRoot, &entities[index]) == TYE_ECS_OK_V1,
              "entity setup failed");
    }
    Check(ecs.Commit() == TYE_ECS_OK_V1 && ecs.Count() == count,
          "bulk entity setup failed");

    for (std::uint32_t index = 0; index < count; ++index) {
        const Position position{static_cast<std::int32_t>(index),
                                static_cast<std::int32_t>(index * 2)};
        Check(ecsWrite.QueueSetComponent(&ecs, PositionType, entities[index],
                                         &position, sizeof(position)) == TYE_ECS_OK_V1,
              "position setup failed");
        if ((index & 1u) == 0) {
            const Velocity velocity{static_cast<std::int32_t>(index)};
            Check(ecsWrite.QueueSetComponent(&ecs, VelocityType, entities[index],
                                             &velocity, sizeof(velocity)) == TYE_ECS_OK_V1,
                  "velocity setup failed");
        }
        const auto local = Local(static_cast<float>(index));
        Check(transformApi.SetLocal(&transform, &ecsRead, &ecs, entities[index],
                                    &local) == TYE_TRANSFORM_OK_V3,
              "transform setup failed");
    }
    Check(ecs.Commit() == TYE_ECS_OK_V1 &&
          ecsRead.ComponentCount(&ecs, PositionType) == count &&
          ecsRead.ComponentCount(&ecs, VelocityType) == (count + 1) / 2,
          "component setup commit failed");
    std::uint32_t changed = 0;
    Check(transformApi.Propagate(&transform, &ecsRead, &ecs, &changed) ==
              TYE_TRANSFORM_OK_V3 && changed == count,
          "initial propagation failed");

    // These are direct production-module operations, not a scheduled Host Epoch.
    Print(count, "static_commit_plus_propagate", iterations,
          Measure(iterations, [&](std::uint32_t) {
              Check(ecs.Commit() == TYE_ECS_OK_V1 &&
                    transformApi.Propagate(&transform, &ecsRead, &ecs, &changed) ==
                        TYE_TRANSFORM_OK_V3 && changed == 0,
                    "static domain pass failed");
          }));
    constexpr std::uint32_t CommitBatch = 1000;
    auto emptyCommit = Measure(iterations, [&](std::uint32_t) {
        for (std::uint32_t index = 0; index < CommitBatch; ++index)
            Check(ecs.Commit() == TYE_ECS_OK_V1, "static commit failed");
    });
    emptyCommit.MedianUs /= CommitBatch;
    emptyCommit.P95Us /= CommitBatch;
    emptyCommit.MinUs /= CommitBatch;
    emptyCommit.MaxUs /= CommitBatch;
    Print(count, "static_commit_only", iterations, emptyCommit);
    Print(count, "static_propagate_only", iterations,
          Measure(iterations, [&](std::uint32_t) {
              Check(transformApi.Propagate(&transform, &ecsRead, &ecs, &changed) ==
                        TYE_TRANSFORM_OK_V3 && changed == 0,
                    "static propagation failed");
          }));

    const auto leaf = entities.back();
    Print(count, "leaf_set_local_plus_propagate", iterations,
          Measure(iterations, [&](std::uint32_t run) {
              const auto local = Local(static_cast<float>(count + run + 1));
              Check(transformApi.SetLocal(&transform, &ecsRead, &ecs, leaf,
                                          &local) == TYE_TRANSFORM_OK_V3 &&
                    transformApi.Propagate(&transform, &ecsRead, &ecs, &changed) ==
                        TYE_TRANSFORM_OK_V3 && changed == 1,
                    "local update failed");
          }));
    Print(count, "leaf_set_local_only", iterations,
          Measure(iterations, [&](std::uint32_t run) {
              const auto local = Local(static_cast<float>(count + iterations + run + 1));
              Check(transformApi.SetLocal(&transform, &ecsRead, &ecs, leaf,
                                          &local) == TYE_TRANSFORM_OK_V3,
                    "leaf local assignment failed");
          }));
    Check(transformApi.Propagate(&transform, &ecsRead, &ecs, &changed) ==
              TYE_TRANSFORM_OK_V3 && changed == 1,
          "leaf local assignment cleanup failed");
    Print(count, "leaf_propagate_only", iterations,
          MeasurePrepared(iterations,
              [&](std::uint32_t run) {
                  const auto local = Local(static_cast<float>(count + 2 * iterations + run + 1));
                  Check(transformApi.SetLocal(&transform, &ecsRead, &ecs, leaf,
                                              &local) == TYE_TRANSFORM_OK_V3,
                        "leaf propagation preparation failed");
              },
              [&](std::uint32_t) {
                  Check(transformApi.Propagate(&transform, &ecsRead, &ecs, &changed) ==
                            TYE_TRANSFORM_OK_V3 && changed == 1,
                        "leaf propagation failed");
              }));

    std::uint64_t checksum = 0;
    const auto matching = count / 2;
    const std::uint64_t expectedChecksum =
        2ull * matching * (matching - 1);
    const std::array<std::uint64_t, 2> types{PositionType, VelocityType};
    Print(count, "position_velocity_borrowed_join", iterations,
          Measure(iterations, [&](std::uint32_t) {
              std::uint64_t runChecksum = 0;
              Check(ecsRead.VisitJoin(&ecs, types.data(), types.size(),
                                      &SumPositionVelocity, &runChecksum) == TYE_ECS_OK_V1,
                    "component join failed");
              Check(runChecksum == expectedChecksum, "component join result disagrees");
              checksum += runChecksum;
          }));
    Check(checksum != 0, "component intersection was optimized away");

    TyeEcsEntityV1 parent = firstRoot;
    Print(count, "leaf_reparent_queue_plus_commit", iterations,
          Measure(iterations, [&](std::uint32_t) {
              parent = parent.Slot == firstRoot.Slot ? secondRoot : firstRoot;
              Check(ecs.QueueReparent(leaf, parent) == TYE_ECS_OK_V1 &&
                    ecs.Commit() == TYE_ECS_OK_V1,
                    "structural reparent failed");
          }));
    TyeEcsEntityV1 transient{};
    Print(count, "leaf_create_queue_plus_commit", iterations,
          MeasureWithCleanup(iterations,
              [&](std::uint32_t) {
                  Check(ecs.QueueCreate(firstRoot, &transient) == TYE_ECS_OK_V1 &&
                        ecs.Commit() == TYE_ECS_OK_V1 && ecs.Alive(transient),
                        "transient create failed");
              },
              [&](std::uint32_t) {
                  Check(ecs.QueueDestroy(transient) == TYE_ECS_OK_V1 &&
                        ecs.Commit() == TYE_ECS_OK_V1,
                        "transient create cleanup failed");
              }));
    Print(count, "leaf_destroy_queue_plus_commit", iterations,
          MeasurePrepared(iterations,
              [&](std::uint32_t) {
                  Check(ecs.QueueCreate(firstRoot, &transient) == TYE_ECS_OK_V1 &&
                        ecs.Commit() == TYE_ECS_OK_V1,
                        "transient destroy preparation failed");
              },
              [&](std::uint32_t) {
                  Check(ecs.QueueDestroy(transient) == TYE_ECS_OK_V1 &&
                        ecs.Commit() == TYE_ECS_OK_V1 && !ecs.Alive(transient),
                        "transient destroy failed");
              }));
    TyeEcsEntityV1 actualParent{};
    Check(ecs.Parent(leaf, &actualParent) == TYE_ECS_OK_V1 &&
          actualParent.Slot == parent.Slot && ecs.Count() == count &&
          ecsRead.ComponentCount(&ecs, PositionType) == count &&
          ecsRead.ComponentCount(&ecs, VelocityType) == (count + 1) / 2,
          "post-benchmark invariant failed");
}

void RunTree(std::uint32_t count, std::uint32_t iterations, bool chain) {
    tye::ecs::World ecs(8, 1);
    tye::transform::World transform(8, 1);
    const auto& ecsRead = tye::ecs::ReadApi();
    const tye::transform_ecs::WorldApi transformApi(tye::transform::Api());
    std::vector<TyeEcsEntityV1> entities(count);
    for (auto& entity : entities) {
        Check(ecs.QueueCreate({}, &entity) == TYE_ECS_OK_V1,
              "tree entity setup failed");
    }
    Check(ecs.Commit() == TYE_ECS_OK_V1 && ecs.Count() == count,
          "tree entity commit failed");

    // Assign while flat; the measured phase uses the final tree topology.
    for (std::uint32_t index = 0; index < count; ++index) {
        const auto local = Local(static_cast<float>(index));
        Check(transformApi.SetLocal(&transform, &ecsRead, &ecs, entities[index],
                                    &local) == TYE_TRANSFORM_OK_V3,
              "tree local setup failed");
    }
    if (chain) {
        // The first (lowest-slot) entry resolves through the entire chain.
        for (std::uint32_t index = 0; index + 1 < count; ++index) {
            Check(ecs.QueueReparent(entities[index], entities[index + 1]) ==
                      TYE_ECS_OK_V1,
                  "chain topology setup failed");
        }
    } else {
        for (std::uint32_t index = 1; index < count; ++index) {
            Check(ecs.QueueReparent(entities[index], entities[0]) ==
                      TYE_ECS_OK_V1,
                  "wide tree topology setup failed");
        }
    }
    Check(ecs.Commit() == TYE_ECS_OK_V1,
          "tree topology commit failed");
    std::uint32_t changed = 0;
    Check(transformApi.Propagate(&transform, &ecsRead, &ecs, &changed) ==
              TYE_TRANSFORM_OK_V3 && changed == count,
          "tree initial propagation failed");

    const auto root = chain ? entities.back() : entities.front();
    Print(count, chain ? "chain_root_set_local_plus_propagate"
                       : "wide_root_set_local_plus_propagate",
          iterations,
          Measure(iterations, [&](std::uint32_t run) {
              const auto local = Local(static_cast<float>(count + run + 1));
              Check(transformApi.SetLocal(&transform, &ecsRead, &ecs, root,
                                          &local) == TYE_TRANSFORM_OK_V3 &&
                    transformApi.Propagate(&transform, &ecsRead, &ecs, &changed) ==
                        TYE_TRANSFORM_OK_V3 && changed == count,
                    "tree root update failed");
          }));
    Print(count, chain ? "chain_root_set_local_only"
                       : "wide_root_set_local_only",
          iterations,
          Measure(iterations, [&](std::uint32_t run) {
              const auto local = Local(static_cast<float>(count + 2 * iterations + run + 1));
              Check(transformApi.SetLocal(&transform, &ecsRead, &ecs, root,
                                          &local) == TYE_TRANSFORM_OK_V3,
                    "tree root local assignment failed");
          }));
    Check(transformApi.Propagate(&transform, &ecsRead, &ecs, &changed) ==
              TYE_TRANSFORM_OK_V3 && changed == count,
          "tree root assignment cleanup failed");
    Print(count, chain ? "chain_root_propagate_only"
                       : "wide_root_propagate_only",
          iterations,
          MeasurePrepared(iterations,
              [&](std::uint32_t run) {
                  const auto local = Local(static_cast<float>(count + 3 * iterations + run + 1));
                  Check(transformApi.SetLocal(&transform, &ecsRead, &ecs, root,
                                              &local) == TYE_TRANSFORM_OK_V3,
                        "tree propagation preparation failed");
              },
              [&](std::uint32_t) {
                  Check(transformApi.Propagate(&transform, &ecsRead, &ecs, &changed) ==
                            TYE_TRANSFORM_OK_V3 && changed == count,
                        "tree root propagation failed");
              }));
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc != 3 && argc != 4) {
            std::fprintf(stderr,
                "usage: stage2_ecs_scale <entities:1000|10000> <iterations>\n"
                "       stage2_ecs_scale --root <entities:1000|10000> <iterations:1..30>\n"
                "       stage2_ecs_scale --chain <entities:2..512> <iterations:1..30>\n");
            return 2;
        }
        const bool treeMode = argc == 4;
        const std::string mode = treeMode ? argv[1] : "";
        const auto count = std::stoul(argv[treeMode ? 2 : 1]);
        const auto iterations = std::stoul(argv[treeMode ? 3 : 2]);
        if (treeMode) {
            if (iterations == 0 || iterations > 30 ||
                !((mode == "--root" && (count == 1000 || count == 10000)) ||
                  (mode == "--chain" && count >= 2 && count <= 512))) return 2;
        } else if ((count != 1000 && count != 10000) || iterations == 0 ||
                   iterations > 100000) return 2;
        std::puts("entities,operation,iterations,median_us,p95_us,min_us,max_us");
        if (treeMode)
            RunTree(static_cast<std::uint32_t>(count),
                    static_cast<std::uint32_t>(iterations), mode == "--chain");
        else
            Run(static_cast<std::uint32_t>(count),
                static_cast<std::uint32_t>(iterations));
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "stage2_ecs_scale: %s\n", error.what());
        return 1;
    }
}
