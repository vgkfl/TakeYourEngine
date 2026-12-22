#include <Ecs/control/EcsWorld.hpp>
#include <Transform/base/TransformWorld.hpp>
#include <TransformEcs/include/Support/tye/transform_ecs/WorldApi.hpp>

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <string_view>
#include <vector>

// This single-threaded executable tags allocations made inside Transform calls.
// Header/alignment overhead belongs to the probe and is not a requested byte.
namespace allocation_probe {

struct Counters {
    std::size_t Live = 0;
    std::size_t Peak = 0;
    std::size_t Allocations = 0;
    std::size_t Releases = 0;
};

Counters Counts;
thread_local bool Tracking = false;

struct alignas(std::max_align_t) Header {
    void* Raw;
    std::size_t Bytes;
    bool Tracked;
};

void* Allocate(std::size_t bytes, std::size_t alignment) {
    alignment = std::max(alignment, alignof(Header));
    if ((alignment & (alignment - 1)) != 0) throw std::bad_alloc();
    const auto payloadBytes = std::max<std::size_t>(bytes, 1);
    const auto maximum = std::numeric_limits<std::size_t>::max();
    if (alignment - 1 > maximum - sizeof(Header) ||
        payloadBytes > maximum - sizeof(Header) - (alignment - 1) ||
        (Tracking && bytes > maximum - Counts.Live))
        throw std::bad_alloc();
    const auto total = payloadBytes + sizeof(Header) + alignment - 1;
    void* raw = std::malloc(total);
    if (!raw) throw std::bad_alloc();
    void* payload = static_cast<char*>(raw) + sizeof(Header);
    auto available = total - sizeof(Header);
    if (!std::align(alignment, payloadBytes, payload, available)) {
        std::free(raw);
        throw std::bad_alloc();
    }
    ::new (static_cast<char*>(payload) - sizeof(Header)) Header{raw, bytes, Tracking};
    if (Tracking) {
        Counts.Live += bytes;
        Counts.Peak = std::max(Counts.Peak, Counts.Live);
        ++Counts.Allocations;
    }
    return payload;
}

void Release(void* value) noexcept {
    if (!value) return;
    auto* header = reinterpret_cast<Header*>(static_cast<char*>(value) - sizeof(Header));
    if (header->Tracked) {
        if (header->Bytes > Counts.Live) std::abort();
        Counts.Live -= header->Bytes;
        ++Counts.Releases;
    }
    std::free(header->Raw);
}

struct Scope {
    Scope() noexcept {
        if (Tracking) std::abort();
        Tracking = true;
    }
    ~Scope() { Tracking = false; }
};

}  // namespace allocation_probe

void* operator new(std::size_t size) {
    return allocation_probe::Allocate(size, alignof(std::max_align_t));
}
void* operator new[](std::size_t size) { return ::operator new(size); }
void operator delete(void* value) noexcept { allocation_probe::Release(value); }
void operator delete[](void* value) noexcept { allocation_probe::Release(value); }
void operator delete(void* value, std::size_t) noexcept { allocation_probe::Release(value); }
void operator delete[](void* value, std::size_t) noexcept { allocation_probe::Release(value); }
void* operator new(std::size_t size, std::align_val_t alignment) {
    return allocation_probe::Allocate(size, static_cast<std::size_t>(alignment));
}
void* operator new[](std::size_t size, std::align_val_t alignment) {
    return ::operator new(size, alignment);
}
void operator delete(void* value, std::align_val_t) noexcept {
    allocation_probe::Release(value);
}
void operator delete[](void* value, std::align_val_t) noexcept {
    allocation_probe::Release(value);
}
void operator delete(void* value, std::size_t, std::align_val_t) noexcept {
    allocation_probe::Release(value);
}
void operator delete[](void* value, std::size_t, std::align_val_t) noexcept {
    allocation_probe::Release(value);
}
void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
    try { return ::operator new(size); } catch (...) { return nullptr; }
}
void* operator new[](std::size_t size, const std::nothrow_t&) noexcept {
    try { return ::operator new[](size); } catch (...) { return nullptr; }
}
void operator delete(void* value, const std::nothrow_t&) noexcept {
    allocation_probe::Release(value);
}
void operator delete[](void* value, const std::nothrow_t&) noexcept {
    allocation_probe::Release(value);
}
void* operator new(std::size_t size, std::align_val_t alignment,
                   const std::nothrow_t&) noexcept {
    try { return ::operator new(size, alignment); } catch (...) { return nullptr; }
}
void* operator new[](std::size_t size, std::align_val_t alignment,
                     const std::nothrow_t&) noexcept {
    try { return ::operator new[](size, alignment); } catch (...) { return nullptr; }
}
void operator delete(void* value, std::align_val_t, const std::nothrow_t&) noexcept {
    allocation_probe::Release(value);
}
void operator delete[](void* value, std::align_val_t, const std::nothrow_t&) noexcept {
    allocation_probe::Release(value);
}

namespace {

static_assert(sizeof(TyeTransformTrsV3) == 40);

void Check(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "memory probe: %s\n", message);
        std::exit(1);
    }
}

template <typename Function>
void Measure(const char* scenario, std::uint32_t entities, std::uint32_t attached,
             const char* phase, Function&& function) {
    auto& counts = allocation_probe::Counts;
    const auto allocations = counts.Allocations;
    const auto releases = counts.Releases;
    counts.Peak = counts.Live;
    bool success = false;
    {
        allocation_probe::Scope scope;
        success = function();
    }
    Check(success, phase);
    std::printf("%s,%u,%u,%s,%zu,%zu,%zu,%zu,%zu,%zu,%zu\n",
                scenario, entities, attached, phase, sizeof(TyeTransformTrsV3),
                static_cast<std::size_t>(attached) * sizeof(TyeTransformTrsV3) * 2,
                sizeof(tye::transform::World), counts.Live, counts.Peak,
                counts.Allocations - allocations, counts.Releases - releases);
}

enum class Shape { Roots, Wide, TransparentChain, Deep };

TyeTransformTrsV3 Local(float x) {
    return {{x, 0, 0}, {0, 0, 0, 1}, {1, 1, 1}};
}

void Run(const char* scenario, std::uint32_t count, Shape shape, bool attach) {
    Check(!allocation_probe::Tracking && allocation_probe::Counts.Live == 0,
          "previous scenario retained tracked allocations");
    allocation_probe::Counts = {};
    tye::ecs::World ecs(7, 1);
    std::vector<TyeEcsEntityV1> entities(count);
    for (auto& entity : entities)
        Check(ecs.QueueCreate({}, &entity) == TYE_ECS_OK_V1, "create entity");
    Check(ecs.Commit() == TYE_ECS_OK_V1, "commit entities");
    if (shape == Shape::Wide) {
        for (std::uint32_t index = 1; index < count; ++index)
            Check(ecs.QueueReparent(entities[index], entities.front()) == TYE_ECS_OK_V1,
                  "create wide tree");
    } else if (shape == Shape::TransparentChain) {
        for (std::uint32_t index = 0; index + 1 < count; ++index)
            Check(ecs.QueueReparent(entities[index], entities[index + 1]) == TYE_ECS_OK_V1,
                  "create reverse-slot chain");
    }
    Check(ecs.Commit() == TYE_ECS_OK_V1 && ecs.Count() == count, "commit topology");

    const auto attached = !attach ? 0u : shape == Shape::TransparentChain ? 1u : count;
    const auto& read = tye::ecs::ReadApi();
    const tye::transform_ecs::WorldApi api(tye::transform::Api());
    std::optional<tye::transform::World> transform;
    Measure(scenario, count, attached, "construct", [&] {
        transform.emplace(7, 1);
        return true;
    });
    Measure(scenario, count, attached, "build", [&] {
        for (std::uint32_t index = 0; index < attached; ++index) {
            const auto local = Local(1);
            if (api.SetLocal(&*transform, &read, &ecs, entities[index], &local) !=
                TYE_TRANSFORM_OK_V3) return false;
        }
        return true;
    });
    // Attach the optional deep chain after Local setup to avoid quadratic
    // SetLocal descendant walks. ECS construction remains outside tracking.
    if (shape == Shape::Deep) {
        for (std::uint32_t index = 0; index + 1 < count; ++index)
            Check(ecs.QueueReparent(entities[index], entities[index + 1]) == TYE_ECS_OK_V1,
                  "create fully attached reverse-slot chain");
        Check(ecs.Commit() == TYE_ECS_OK_V1, "commit fully attached chain");
    }
    std::uint32_t changed = 0;
    Measure(scenario, count, attached, "propagate_cold", [&] {
        return api.Propagate(&*transform, &read, &ecs, &changed) == TYE_TRANSFORM_OK_V3 &&
               changed == attached;
    });
    const auto coldLive = allocation_probe::Counts.Live;
    Measure(scenario, count, attached, "propagate_warm", [&] {
        return api.Propagate(&*transform, &read, &ecs, &changed) == TYE_TRANSFORM_OK_V3 &&
               changed == 0;
    });
    Check(allocation_probe::Counts.Live == coldLive, "warm propagation changed retained bytes");
    if (!attach) Check(coldLive == 0, "unattached ECS entities allocated Transform state");
    if (attach) {
        const auto edit = shape == Shape::Deep ? count - 1 : 0u;
        const auto local = Local(2);
        Measure(scenario, count, attached, "set_local", [&] {
            return api.SetLocal(&*transform, &read, &ecs, entities[edit], &local) ==
                   TYE_TRANSFORM_OK_V3;
        });
        const auto expectedChanged = shape == Shape::Wide || shape == Shape::Deep ? count : 1u;
        Measure(scenario, count, attached, "propagate_after_edit", [&] {
            return api.Propagate(&*transform, &read, &ecs, &changed) == TYE_TRANSFORM_OK_V3 &&
                   changed == expectedChanged;
        });
        TyeTransformTrsV3 world{};
        Check(api.GetWorld(&*transform, &read, &ecs, entities.front(), &world) ==
                  TYE_TRANSFORM_OK_V3 &&
              world.Position.X == (shape == Shape::Deep ? static_cast<float>(count + 1) : 2),
              "published root or leaf value");
        if (shape == Shape::TransparentChain)
            Check(api.GetWorld(&*transform, &read, &ecs, entities.back(), &world) ==
                      TYE_TRANSFORM_MISSING_V3,
                  "temporary ancestor became a persistent Transform");
    }
    Measure(scenario, count, attached, "destroy", [&] {
        transform.reset();
        return true;
    });
    Check(allocation_probe::Counts.Live == 0 &&
              allocation_probe::Counts.Allocations == allocation_probe::Counts.Releases,
          "Transform teardown retained tracked allocations");
}

}  // namespace

int main(int argc, char** argv) {
    std::uint32_t count = 10000;
    if (argc > 3) {
        std::fprintf(stderr, "usage: stage2_transform_memory [2..100000] [--deep]\n");
        return 1;
    }
    if (argc >= 2) {
        const std::string_view value(argv[1]);
        const auto parsed = std::from_chars(value.data(), value.data() + value.size(), count);
        Check(parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size() &&
                  count >= 2 && count <= 100000, "entity count must be 2..100000");
    }
    const bool deep = argc == 3 && std::string_view(argv[2]) == "--deep";
    Check(argc != 3 || deep, "optional argument must be --deep");
    std::puts("scenario,ecs_entities,attached_transforms,phase,trs_value_bytes,"
              "local_world_value_bytes,world_object_bytes,heap_live_requested_bytes,"
              "phase_peak_requested_bytes,phase_allocations,phase_releases");
    try {
        Run("roots_with_transform", count, Shape::Roots, true);
        Run("wide_with_transform", count, Shape::Wide, true);
        Run("roots_without_transform", count, Shape::Roots, false);
        Run("transparent_chain_one_transform", count, Shape::TransparentChain, true);
        if (deep) Run("deep_with_transform", count, Shape::Deep, true);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "memory probe: %s\n", error.what());
        return 1;
    }
    return 0;
}
