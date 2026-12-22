#include "BoundaryAbi.h"

#include <entt.hpp>

#include <cstring>
#include <limits>
#include <new>
#include <type_traits>

static_assert(ENTT_VERSION_MAJOR == 3 && ENTT_VERSION_MINOR == 15 && ENTT_VERSION_PATCH == 0);

namespace {

#if defined(STAGE2_POSITION)
struct Component {
    int32_t X;
    int32_t Y;
#if defined(STAGE2_POSITION_LAYOUT_V2)
    int32_t Z;
#endif
};
constexpr Stage2ComponentContract Contract{
    0x737461676532706full,
#if defined(STAGE2_POSITION_LAYOUT_V2)
    0x706f736974696f32ull,
#else
    0x706f736974696f31ull,
#endif
    1, sizeof(Component)};
#else
struct Component { int32_t X; };
constexpr Stage2ComponentContract Contract{
    0x7374616765327665ull, 0x76656c6f63697431ull, 1, sizeof(Component)};
#endif

struct Store {
    entt::storage<Component> Components;
    uint64_t Revision = 1;
};

void* Create() noexcept {
    return new (std::nothrow) Store{};
}

void Destroy(void* opaque) noexcept {
    delete static_cast<Store*>(opaque);
}

uint32_t Insert(void* opaque, uint32_t entity, const void* data, uint32_t bytes) noexcept {
    if (!opaque || !data || bytes != sizeof(Component) || entity == 0 ||
        entity >= static_cast<uint32_t>(entt::entt_traits<entt::entity>::entity_mask)) {
        return 0;
    }
    auto& store = *static_cast<Store*>(opaque);
    const auto key = static_cast<entt::entity>(entity);
    if (store.Components.contains(key)) return 0;
    Component component{};
    std::memcpy(&component, data, sizeof(component));
    try {
        store.Components.emplace(key, component);
        ++store.Revision;
        return 1;
    } catch (...) {
        return 0;
    }
}

uint32_t Count(const void* opaque) noexcept {
    if (!opaque) return 0;
    const auto size = static_cast<const Store*>(opaque)->Components.size();
    return size > std::numeric_limits<uint32_t>::max() ? 0 : static_cast<uint32_t>(size);
}

uint64_t Revision(const void* opaque) noexcept {
    return opaque ? static_cast<const Store*>(opaque)->Revision : 0;
}

uint64_t TypedSum(const void* opaque) noexcept {
    if (!opaque) return 0;
    uint64_t sum = 0;
    for (auto [entity, component] : static_cast<const Store*>(opaque)->Components.each()) {
        (void)entity;
        sum += static_cast<uint64_t>(component.X);
#if defined(STAGE2_POSITION)
        sum += static_cast<uint64_t>(component.Y);
#if defined(STAGE2_POSITION_LAYOUT_V2)
        sum += static_cast<uint64_t>(component.Z);
#endif
#endif
    }
    return sum;
}

uint32_t Enumerate(const void* opaque, uint32_t offset, uint32_t capacity,
                   uint32_t* entities, void* data, uint32_t stride,
                   uint32_t* written) noexcept {
    if (!opaque || !entities || !data || !written || capacity == 0 ||
        capacity > STAGE2_BATCH_LIMIT || stride < sizeof(Component)) return 0;
    *written = 0;
    uint32_t seen = 0;
    auto* bytes = static_cast<unsigned char*>(data);
    for (auto [entity, component] : static_cast<const Store*>(opaque)->Components.each()) {
        if (seen++ < offset) continue;
        entities[*written] = static_cast<uint32_t>(entt::to_integral(entity));
        std::memcpy(bytes + (*written) * stride, &component, sizeof(component));
        if (++*written == capacity) break;
    }
    return 1;
}

uint32_t ReadBatch(const void* opaque, const uint32_t* entities, uint32_t count,
                   uint8_t* present, void* data, uint32_t stride) noexcept {
    if (!opaque || !entities || !present || !data || count == 0 ||
        count > STAGE2_BATCH_LIMIT || stride < sizeof(Component)) return 0;
    const auto& store = *static_cast<const Store*>(opaque);
    auto* bytes = static_cast<unsigned char*>(data);
    for (uint32_t index = 0; index < count; ++index) {
        const auto key = static_cast<entt::entity>(entities[index]);
        present[index] = store.Components.contains(key) ? 1 : 0;
        if (present[index]) {
            const auto& component = store.Components.get(key);
            std::memcpy(bytes + index * stride, &component, sizeof(component));
        }
    }
    return 1;
}

}  // namespace

extern "C" STAGE2_EXPORT uint32_t Stage2GetComponentApi(
    Stage2ComponentApi* output, uint32_t bytes) {
    if (!output || bytes < sizeof(Stage2ComponentApi)) return 0;
    *output = Stage2ComponentApi{sizeof(Stage2ComponentApi), 1, Contract,
                                 &Create, &Destroy, &Insert, &Count, &Revision,
                                 &TypedSum, &Enumerate, &ReadBatch};
    return 1;
}
