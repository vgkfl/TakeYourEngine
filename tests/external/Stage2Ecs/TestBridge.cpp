#include "TestBridge.h"

#include "../../../modules/core/Ecs/control/EcsWorld.hpp"
#include "TestComponents.hpp"

#include <array>
#include <cstring>
#include <new>

namespace {
struct RegistryProbe { uint32_t Marker; };
constexpr uint32_t ProbeMarker = 0x5e17c50a;

tye::ecs::ComponentCatalog UnsafeCatalog() {
    static const std::array catalog{
        tye::ecs::MakeComponentType<PointerComponent>(PointerType, PointerLayout)};
    return catalog;
}
}

tye::ecs::ComponentCatalog Stage2ComponentCatalog();

#if defined(_WIN32)
#define TEST_EXPORT __declspec(dllexport)
#else
#define TEST_EXPORT __attribute__((visibility("default")))
#endif

extern "C" TEST_EXPORT void* Stage2CreateWorld(uint32_t index,
                                                  uint32_t generation) {
    try { return new tye::ecs::World(index, generation, Stage2ComponentCatalog()); }
    catch (...) { return nullptr; }
}

extern "C" TEST_EXPORT void* Stage2CreateEmptyCatalogWorld(
    uint32_t index, uint32_t generation) {
    try { return new tye::ecs::World(index, generation); }
    catch (...) { return nullptr; }
}

extern "C" TEST_EXPORT void* Stage2CreateUnsafeCatalogWorld(
    uint32_t index, uint32_t generation) {
    try { return new tye::ecs::World(index, generation, UnsafeCatalog()); }
    catch (...) { return nullptr; }
}

extern "C" TEST_EXPORT void Stage2DestroyWorld(void* world) {
    delete static_cast<tye::ecs::World*>(world);
}

extern "C" TEST_EXPORT const TyeEcsReadApiV1* Stage2GetReadApi() {
    return &tye::ecs::ReadApi();
}

extern "C" TEST_EXPORT const TyeEcsWriteApiV1* Stage2GetWriteApi() {
    return &tye::ecs::WriteApi();
}

extern "C" TEST_EXPORT uint32_t Stage2ReadEntities(
    const void* world, TyeEcsEntityV1* output,
    uint32_t capacity, uint32_t* count) {
    return tye::ecs::ReadEntities(world, output, capacity, count);
}

extern "C" TEST_EXPORT uint32_t Stage2CommitWorld(void* world) {
    return world ? static_cast<tye::ecs::World*>(world)->Commit()
                 : TYE_ECS_INVALID_V1;
}

extern "C" TEST_EXPORT uint32_t Stage2CaptureWorld(
    const void* world, void* output, uint32_t capacity, uint32_t* needed) {
    if (!world || !needed) return TYE_ECS_INVALID_V1;
    try {
        const auto data = static_cast<const tye::ecs::World*>(world)->Capture();
        if (data.empty()) return TYE_ECS_INVALID_V1;
        *needed = static_cast<uint32_t>(data.size());
        if (capacity < data.size() || !output) return TYE_ECS_CAPACITY_V1;
        std::memcpy(output, data.data(), data.size());
        return TYE_ECS_OK_V1;
    } catch (...) { return TYE_ECS_EXCEPTION_V1; }
}

extern "C" TEST_EXPORT uint32_t Stage2RestoreWorld(
    void* world, const void* data, uint32_t bytes) {
    return world ? static_cast<tye::ecs::World*>(world)->Restore(data, bytes)
                 : TYE_ECS_INVALID_V1;
}

extern "C" TEST_EXPORT uint32_t Stage2SeedRegistryProbe(
    void* world, uint32_t* entity) {
    if (!world || !entity) return 0;
    try {
        auto& registry = static_cast<tye::ecs::World*>(world)->Registry();
        const auto created = registry.create();
        registry.emplace<RegistryProbe>(created, ProbeMarker);
        *entity = static_cast<uint32_t>(created);
        return 1;
    } catch (...) { return 0; }
}

extern "C" TEST_EXPORT uint32_t Stage2RegistryProbeAlive(
    void* world, uint32_t entity) {
    if (!world) return 0;
    const auto& registry = static_cast<tye::ecs::World*>(world)->Registry();
    const auto key = static_cast<entt::entity>(entity);
    return registry.valid(key) && registry.all_of<RegistryProbe>(key) &&
                   registry.get<RegistryProbe>(key).Marker == ProbeMarker;
}

extern "C" TEST_EXPORT uint32_t Stage2RetireRegistryProbe(
    void* world, uint32_t entity) {
    if (!world) return 0;
    try {
        auto& registry = static_cast<tye::ecs::World*>(world)->Registry();
        const auto key = static_cast<entt::entity>(entity);
        if (!registry.valid(key) || !registry.all_of<RegistryProbe>(key)) return 0;
        registry.destroy(key);
        if (registry.storage<RegistryProbe>().empty())
            registry.reset(entt::type_hash<RegistryProbe>::value());
        return 1;
    } catch (...) { return 0; }
}

extern "C" TEST_EXPORT uint32_t Stage2SeedProbeOnPosition(
    void* world, uint32_t* entity) {
    if (!world || !entity) return 0;
    try {
        auto& registry = static_cast<tye::ecs::World*>(world)->Registry();
        for (const auto key : registry.view<Position>()) {
            registry.emplace<RegistryProbe>(key, ProbeMarker);
            *entity = static_cast<uint32_t>(key);
            return 1;
        }
    } catch (...) { return 0; }
    return 0;
}

extern "C" TEST_EXPORT uint32_t Stage2RemoveProbeComponent(
    void* world, uint32_t entity) {
    if (!world) return 0;
    try {
        auto& registry = static_cast<tye::ecs::World*>(world)->Registry();
        const auto key = static_cast<entt::entity>(entity);
        if (!registry.valid(key) || !registry.remove<RegistryProbe>(key)) return 0;
        if (registry.storage<RegistryProbe>().empty())
            registry.reset(entt::type_hash<RegistryProbe>::value());
        return 1;
    } catch (...) { return 0; }
}

extern "C" TEST_EXPORT const void* Stage2PositionAddress(
    void* world, uint32_t valueX) {
    if (!world) return nullptr;
    const auto& registry = static_cast<tye::ecs::World*>(world)->Registry();
    for (const auto entity : registry.view<Position>()) {
        const auto& value = registry.get<Position>(entity);
        if (value.X == static_cast<int32_t>(valueX)) return &value;
    }
    return nullptr;
}
