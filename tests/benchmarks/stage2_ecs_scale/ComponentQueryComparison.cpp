#include <entt.hpp>

#include "ConsumerAbi.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <memory>
#include <stdexcept>
#include <vector>

#if defined(__unix__) || defined(__APPLE__)
#include <dlfcn.h>
#endif

namespace {

using Clock = std::chrono::steady_clock;
constexpr std::uint32_t BatchSize = 64;
constexpr std::uint32_t Warmups = 10;

using Position = BenchmarkPosition;
using Velocity = BenchmarkVelocity;
using Consumer = BenchmarkConsumer;
struct Match { std::uint32_t Entity; std::uint64_t X; std::uint32_t Delta; };
constexpr std::uint64_t PositionType = 0x504f534954494f4eull;
constexpr std::uint64_t VelocityType = 0x56454c4f43495459ull;

#if defined(_MSC_VER)
#define BENCH_NOINLINE __declspec(noinline)
#else
#define BENCH_NOINLINE __attribute__((noinline))
#endif

void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

#if defined(__unix__) || defined(__APPLE__)
struct DsoConsumer {
    void* Handle;
    BenchmarkMultiCallback Multi;
    BenchmarkPageCallback Page;

    explicit DsoConsumer(const char* path) : Handle(dlopen(path, RTLD_NOW | RTLD_LOCAL)) {
        if (!Handle) throw std::runtime_error(dlerror());
        Multi = reinterpret_cast<BenchmarkMultiCallback>(dlsym(Handle, "BenchmarkConsumeMulti"));
        Page = reinterpret_cast<BenchmarkPageCallback>(dlsym(Handle, "BenchmarkConsumePage"));
        if (!Multi || !Page) {
            dlclose(Handle);
            throw std::runtime_error("consumer DSO is missing required callbacks");
        }
    }
    DsoConsumer(const DsoConsumer&) = delete;
    DsoConsumer& operator=(const DsoConsumer&) = delete;
    ~DsoConsumer() { dlclose(Handle); }
};
#endif

struct Central {
    entt::registry Registry;
    std::vector<std::uint32_t> Entities;

    explicit Central(std::uint32_t count) {
        Entities.reserve(count);
        for (std::uint32_t index = 0; index < count; ++index) {
            const auto entity = Registry.create();
            Entities.push_back(entt::to_integral(entity));
            Registry.emplace<Position>(entity, index);
            if ((index & 1u) == 0) Registry.emplace<Velocity>(entity, index % 17 + 1);
        }
    }
};

struct Split {
    entt::storage<Position> Positions;
    entt::storage<Velocity> Velocities;
    std::vector<std::uint32_t> Entities;

    explicit Split(std::uint32_t count) {
        Entities.reserve(count);
        for (std::uint32_t index = 0; index < count; ++index) {
            const auto entity = static_cast<entt::entity>(index);
            Entities.push_back(index);
            Positions.emplace(entity, Position{index});
            if ((index & 1u) == 0) Velocities.emplace(entity, Velocity{index % 17 + 1});
        }
    }
};

// The C-compatible callback borrows component pointers only until it returns.
extern "C" BENCH_NOINLINE void ConsumeBatch(
    void* context, const std::uint32_t* entities, void* const* positions,
    void* const* velocities, std::uint32_t count) {
    auto& consumer = *static_cast<Consumer*>(context);
    for (std::uint32_t index = 0; index < count; ++index) {
        auto& position = *static_cast<Position*>(positions[index]);
        const auto& velocity = *static_cast<const Velocity*>(velocities[index]);
        if (consumer.Write) position.X += velocity.Delta;
        consumer.Checksum += position.X + velocity.Delta;
    }
    (void)entities;
}

extern "C" BENCH_NOINLINE void ConsumeOnePosition(
    void* context, std::uint32_t entity, void* component) {
    auto& consumer = *static_cast<Consumer*>(context);
    auto& position = *static_cast<Position*>(component);
    if (consumer.Write) ++position.X;
    consumer.Checksum += position.X;
    (void)entity;
}

extern "C" BENCH_NOINLINE void ConsumePositionBatch(
    void* context, const std::uint32_t* entities,
    void* const* components, std::uint32_t count) {
    auto& consumer = *static_cast<Consumer*>(context);
    for (std::uint32_t index = 0; index < count; ++index) {
        auto& position = *static_cast<Position*>(components[index]);
        if (consumer.Write) ++position.X;
        consumer.Checksum += position.X;
    }
    (void)entities;
}

extern "C" BENCH_NOINLINE void ConsumePositionPage(
    void* context, const void* entities, void* components, std::uint32_t count) {
    auto& consumer = *static_cast<Consumer*>(context);
    auto* positions = static_cast<Position*>(components);
    for (std::uint32_t index = 0; index < count; ++index) {
        if (consumer.Write) ++positions[index].X;
        consumer.Checksum += positions[index].X;
    }
    (void)entities;
}

using Getter = void* (*)(void*, entt::entity);
struct PoolEntry {
    std::uint64_t Type;
    entt::sparse_set* Set;
    void* Storage;
    Getter Get;
};

template <typename Component>
void* GetComponent(void* storage, entt::entity entity) {
    return &static_cast<entt::storage<Component>*>(storage)->get(entity);
}

std::uint64_t ForwardedWithCallback(
    Central& data, bool write, BenchmarkMultiCallback callback) {
    auto& positions = data.Registry.storage<Position>();
    auto& velocities = data.Registry.storage<Velocity>();
    const std::array<PoolEntry, 2> catalog{{
        {PositionType, &positions, &positions, GetComponent<Position>},
        {VelocityType, &velocities, &velocities, GetComponent<Velocity>}}};
    const std::array<std::uint64_t, 2> requested{PositionType, VelocityType};
    std::array<const PoolEntry*, 2> resolved{};
    entt::runtime_view view;
    for (std::size_t index = 0; index < requested.size(); ++index) {
        for (const auto& entry : catalog) {
            if (entry.Type != requested[index]) continue;
            resolved[index] = &entry;
            view.iterate(*entry.Set);
            break;
        }
        Check(resolved[index] != nullptr, "unregistered component type");
    }

    Consumer consumer{static_cast<std::uint32_t>(write), 0, 0};
    std::array<std::uint32_t, BatchSize> entities{};
    std::array<void*, BatchSize> positionPointers{};
    std::array<void*, BatchSize> velocityPointers{};
    std::uint32_t batch = 0;
    for (const auto entity : view) {
        entities[batch] = entt::to_integral(entity);
        positionPointers[batch] = resolved[0]->Get(resolved[0]->Storage, entity);
        velocityPointers[batch] = resolved[1]->Get(resolved[1]->Storage, entity);
        if (++batch == BatchSize) {
            callback(&consumer, entities.data(), positionPointers.data(),
                     velocityPointers.data(), batch);
            batch = 0;
        }
    }
    if (batch != 0)
        callback(&consumer, entities.data(), positionPointers.data(),
                 velocityPointers.data(), batch);
    return consumer.Checksum;
}

std::uint64_t Forwarded(Central& data, bool write) {
    return ForwardedWithCallback(data, write, ConsumeBatch);
}

extern "C" BENCH_NOINLINE void ReadPositions(
    const void* context, const std::uint32_t* entities, std::uint32_t count,
    std::uint8_t* present, Position* values) {
    const auto& storage = static_cast<const Split*>(context)->Positions;
    for (std::uint32_t index = 0; index < count; ++index) {
        const auto entity = static_cast<entt::entity>(entities[index]);
        present[index] = storage.contains(entity) ? 1 : 0;
        if (present[index]) values[index] = storage.get(entity);
    }
}

extern "C" BENCH_NOINLINE void ReadVelocities(
    const void* context, const std::uint32_t* entities, std::uint32_t count,
    std::uint8_t* present, Velocity* values) {
    const auto& storage = static_cast<const Split*>(context)->Velocities;
    for (std::uint32_t index = 0; index < count; ++index) {
        const auto entity = static_cast<entt::entity>(entities[index]);
        present[index] = storage.contains(entity) ? 1 : 0;
        if (present[index]) values[index] = storage.get(entity);
    }
}

extern "C" BENCH_NOINLINE void WritePositions(
    void* context, const Match* matches, std::uint32_t count) {
    auto& storage = static_cast<Split*>(context)->Positions;
    for (std::uint32_t index = 0; index < count; ++index)
        storage.get(static_cast<entt::entity>(matches[index].Entity)).X = matches[index].X;
}

std::uint64_t Direct(Central& data, bool write) {
    std::uint64_t checksum = 0;
    auto view = data.Registry.view<Position, Velocity>();
    for (const auto entity : view) {
        auto& position = view.get<Position>(entity);
        const auto& velocity = view.get<Velocity>(entity);
        if (write) position.X += velocity.Delta;
        checksum += position.X + velocity.Delta;
    }
    return checksum;
}

std::uint64_t SingleDirect(Central& data, bool write) {
    std::uint64_t checksum = 0;
    for (auto [entity, position] : data.Registry.storage<Position>().each()) {
        if (write) ++position.X;
        checksum += position.X;
        (void)entity;
    }
    return checksum;
}

std::uint64_t SingleElement(Central& data, bool write) {
    Consumer consumer{static_cast<std::uint32_t>(write), 0, 0};
    for (auto [entity, position] : data.Registry.storage<Position>().each())
        ConsumeOnePosition(&consumer, entt::to_integral(entity), &position);
    return consumer.Checksum;
}

std::uint64_t SingleBatch(Central& data, bool write) {
    Consumer consumer{static_cast<std::uint32_t>(write), 0, 0};
    std::array<std::uint32_t, BatchSize> entities{};
    std::array<void*, BatchSize> components{};
    std::uint32_t batch = 0;
    for (auto [entity, position] : data.Registry.storage<Position>().each()) {
        entities[batch] = entt::to_integral(entity);
        components[batch] = &position;
        if (++batch == BatchSize) {
            ConsumePositionBatch(&consumer, entities.data(), components.data(), batch);
            batch = 0;
        }
    }
    if (batch != 0)
        ConsumePositionBatch(&consumer, entities.data(), components.data(), batch);
    return consumer.Checksum;
}

std::uint64_t SinglePageWithCallback(
    Central& data, bool write, BenchmarkPageCallback callback) {
    auto& storage = data.Registry.storage<Position>();
    Check(storage.contiguous(), "page callback requires packed storage");
    constexpr auto pageSize = entt::component_traits<Position>::page_size;
    static_assert(pageSize > 0 && pageSize <= UINT32_MAX);
    Consumer consumer{static_cast<std::uint32_t>(write), 0, 0};
    for (std::size_t offset = 0; offset < storage.size(); offset += pageSize) {
        const auto count = static_cast<std::uint32_t>(
            std::min<std::size_t>(pageSize, storage.size() - offset));
        callback(&consumer, storage.data() + offset,
                 storage.raw()[offset / pageSize], count);
    }
    return consumer.Checksum;
}

std::uint64_t SinglePage(Central& data, bool write) {
    return SinglePageWithCallback(data, write, ConsumePositionPage);
}

std::uint64_t SplitCopyModel(Split& data, bool write) {
    std::uint64_t checksum = 0;
    std::array<std::uint8_t, BatchSize> hasPosition{};
    std::array<std::uint8_t, BatchSize> hasVelocity{};
    std::array<Position, BatchSize> positions{};
    std::array<Velocity, BatchSize> velocities{};
    std::array<Match, BatchSize> matches{};
    for (std::uint32_t offset = 0; offset < data.Entities.size(); offset += BatchSize) {
        const auto count = std::min<std::uint32_t>(BatchSize, data.Entities.size() - offset);
        const auto* ids = data.Entities.data() + offset;
        ReadPositions(&data, ids, count, hasPosition.data(), positions.data());
        ReadVelocities(&data, ids, count, hasVelocity.data(), velocities.data());
        std::uint32_t found = 0;
        for (std::uint32_t index = 0; index < count; ++index) {
            if (!hasPosition[index] || !hasVelocity[index]) continue;
            auto value = positions[index].X;
            if (write) value += velocities[index].Delta;
            checksum += value + velocities[index].Delta;
            if (write) matches[found++] = {ids[index], value, velocities[index].Delta};
        }
        if (write) WritePositions(&data, matches.data(), found);
    }
    return checksum;
}

struct Summary { double Median; double P95; double Minimum; double Maximum; };
volatile std::uint64_t Sink = 0;

template <typename Data, typename Operation>
Summary Measure(std::uint32_t count, std::uint32_t iterations, bool write,
                Operation operation) {
    Data data(count);
    for (std::uint32_t index = 0; index < Warmups; ++index)
        Sink = operation(data, write);
    std::vector<double> samples;
    samples.reserve(iterations);
    for (std::uint32_t index = 0; index < iterations; ++index) {
        const auto start = Clock::now();
        Sink = operation(data, write);
        const auto end = Clock::now();
        samples.push_back(std::chrono::duration<double, std::micro>(end - start).count());
    }
    Check(Sink != 0, "unexpected zero checksum");
    std::sort(samples.begin(), samples.end());
    return {samples[samples.size() / 2], samples[(samples.size() * 95) / 100],
            samples.front(), samples.back()};
}

void Print(std::uint32_t entities, std::uint32_t iterations,
           std::uint32_t dispatchSize, const char* path,
           const char* operation, Summary summary) {
    std::printf("%u,50,%u,%u,%s,%s,%.3f,%.3f,%.3f,%.3f\n", entities,
                dispatchSize, iterations, path, operation, summary.Median, summary.P95,
                summary.Minimum, summary.Maximum);
}

void Validate(std::uint32_t entities,
              BenchmarkMultiCallback dsoMulti = nullptr,
              BenchmarkPageCallback dsoPage = nullptr) {
    Central direct(entities);
    Central forwarded(entities);
    Split split(entities);
    Check(Direct(direct, false) == Forwarded(forwarded, false) &&
          Direct(direct, false) == SplitCopyModel(split, false),
          "read paths disagree");
    Check(Direct(direct, true) == Forwarded(forwarded, true) &&
          Direct(direct, false) == SplitCopyModel(split, true),
          "write paths disagree");
    for (const bool write : {false, true}) {
        Central singleDirect(entities);
        Central singleElement(entities);
        Central singleBatch(entities);
        Central singlePage(entities);
        Check(SingleDirect(singleDirect, write) == SingleElement(singleElement, write) &&
              SingleDirect(singleDirect, false) == SingleBatch(singleBatch, write) &&
              SingleDirect(singleDirect, false) == SinglePage(singlePage, write),
              "single-component paths disagree");
        if (dsoMulti) {
            Central expected(entities);
            Central actual(entities);
            Check(Direct(expected, write) ==
                      ForwardedWithCallback(actual, write, dsoMulti),
                  "DSO multi-component callback disagrees");
        }
        if (dsoPage) {
            Central expected(entities);
            Central actual(entities);
            Check(SingleDirect(expected, write) ==
                      SinglePageWithCallback(actual, write, dsoPage),
                  "DSO page callback disagrees");
        }
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc != 3 && argc != 4) {
            std::fprintf(stderr, "usage: stage2_component_query_comparison <entities:1000|10000> <iterations:1..10000> [consumer-dso]\n");
            return 2;
        }
        const auto count = std::stoul(argv[1]);
        const auto iterations = std::stoul(argv[2]);
        if ((count != 1000 && count != 10000) || iterations == 0 || iterations > 10000)
            return 2;
#if defined(__unix__) || defined(__APPLE__)
        std::unique_ptr<DsoConsumer> dso;
        if (argc == 4) dso = std::make_unique<DsoConsumer>(argv[3]);
        Validate(static_cast<std::uint32_t>(count),
                 dso ? dso->Multi : nullptr, dso ? dso->Page : nullptr);
#else
        if (argc == 4) throw std::runtime_error("DSO benchmark requires POSIX dlopen");
        Validate(static_cast<std::uint32_t>(count));
#endif
        std::puts("entities,velocity_density_pct,dispatch_size,iterations,path,operation,median_us,p95_us,min_us,max_us");
        for (const bool write : {false, true}) {
            const char* operation = write ? "read_modify_write" : "read_intersection";
            Print(count, iterations, 0, "direct_entt_view", operation,
                  Measure<Central>(count, iterations, write, Direct));
            Print(count, iterations, BatchSize, "synthetic_runtime_view_borrow", operation,
                  Measure<Central>(count, iterations, write, Forwarded));
#if defined(__unix__) || defined(__APPLE__)
            if (dso)
                Print(count, iterations, BatchSize, "synthetic_runtime_view_dso_borrow", operation,
                      Measure<Central>(count, iterations, write,
                          [&](Central& data, bool mutate) {
                              return ForwardedWithCallback(data, mutate, dso->Multi);
                          }));
#endif
            Print(count, iterations, BatchSize, "legacy_split_batch_copy_model", operation,
                  Measure<Split>(count, iterations, write, SplitCopyModel));
            const char* single = write ? "single_read_modify_write" : "single_read";
            Print(count, iterations, 0, "direct_storage", single,
                  Measure<Central>(count, iterations, write, SingleDirect));
            Print(count, iterations, 1, "single_element_callback", single,
                  Measure<Central>(count, iterations, write, SingleElement));
            Print(count, iterations, BatchSize, "single_batch_callback", single,
                  Measure<Central>(count, iterations, write, SingleBatch));
            Print(count, iterations,
                  entt::component_traits<Position>::page_size, "single_page_callback", single,
                  Measure<Central>(count, iterations, write, SinglePage));
#if defined(__unix__) || defined(__APPLE__)
            if (dso)
                Print(count, iterations, entt::component_traits<Position>::page_size,
                      "single_page_dso_callback", single,
                      Measure<Central>(count, iterations, write,
                          [&](Central& data, bool mutate) {
                              return SinglePageWithCallback(data, mutate, dso->Page);
                          }));
#endif
        }
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "stage2_component_query_comparison: %s\n", error.what());
        return 1;
    }
}
