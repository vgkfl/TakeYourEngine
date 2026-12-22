#ifndef TYE_ECS_PRIVATE_COMPONENT_CATALOG_HPP
#define TYE_ECS_PRIVATE_COMPONENT_CATALOG_HPP

#include <Ecs/include/Interface/tye/ecs/EcsWorldApi.h>
#include <Ecs/include/Interface/tye/ecs/EcsCatalogApi.hpp>

#include <entt.hpp>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <type_traits>
#include <vector>

namespace tye::ecs {

enum class ComponentSnapshotMode : std::uint8_t {
    Unsupported, NativeBytes, StableFields, Presence
};

struct ComponentType final {
    TyeEcsComponentContractV1 Contract;
    std::uint32_t PageSize;
    std::uint32_t ElementAlignment;
    ComponentSnapshotMode SnapshotMode;
    void* (*Prepare)(entt::registry&);
    void (*Set)(void*, entt::entity, const void*);
    void (*Remove)(void*, entt::entity) noexcept;
    bool (*Contains)(const void*, entt::entity) noexcept;
    std::size_t (*Count)(const void*) noexcept;
    entt::entity (*EntityAt)(const void*, std::size_t) noexcept;
    const void* (*ReadAt)(const void*, entt::entity) noexcept;
    void* (*WriteAt)(void*, entt::entity) noexcept;
    const void* (*ReadPage)(const void*, std::size_t) noexcept;
    void* (*WritePage)(void*, std::size_t) noexcept;
    bool (*Encode)(const void*, std::vector<std::uint8_t>&) noexcept;
    bool (*DecodeSet)(void*, entt::entity,
                      std::span<const std::uint8_t>) noexcept;
    std::uint32_t Kind = TYE_ECS_COMPONENT_DATA_V1;
    const char* StableName = "";
    const char* DisplayName = "";
};

inline bool IsMarker(const ComponentType& type) noexcept {
    return type.Kind >= TYE_ECS_COMPONENT_MARKER_V1 &&
           type.Kind <= TYE_ECS_COMPONENT_LAYER_V1;
}

inline bool DescribeComponent(const ComponentType& type,
                              EcsCatalogEntry& output) noexcept {
    const bool marker = IsMarker(type);
    if (!type.Contract.TypeId || !type.Contract.LayoutHash ||
        !type.Contract.Version || type.Kind > TYE_ECS_COMPONENT_LAYER_V1 ||
        !type.StableName || !type.DisplayName ||
        std::strlen(type.StableName) >= sizeof(output.StableName) ||
        std::strlen(type.DisplayName) >= sizeof(output.DisplayName) ||
        (marker ? (type.Contract.ElementBytes != 0 ||
                   type.ElementAlignment != 1 || type.PageSize != 0 ||
                   type.SnapshotMode != ComponentSnapshotMode::Presence ||
                   !*type.StableName || !*type.DisplayName) :
                  (type.Contract.ElementBytes == 0 ||
                   type.ElementAlignment == 0 ||
                   (type.ElementAlignment & (type.ElementAlignment - 1)) ||
                   type.Contract.ElementBytes % type.ElementAlignment != 0 ||
                   type.SnapshotMode == ComponentSnapshotMode::Presence)))
        return false;
    EcsCatalogEntry candidate{};
    candidate.Contract = type.Contract;
    candidate.ElementAlignment = type.ElementAlignment;
    candidate.Kind = type.Kind;
    std::strcpy(candidate.StableName, type.StableName);
    std::strcpy(candidate.DisplayName, type.DisplayName);
    output = candidate;
    return true;
}

using ComponentCatalog = std::span<const ComponentType>;

// Supplied by the project's ECS catalog translation unit.
ComponentCatalog ProjectCatalog() noexcept;

template <typename T, typename Codec = void>
ComponentType MakeComponentType(std::uint64_t typeId, std::uint64_t layoutHash,
                                std::uint32_t version = 1,
                                ComponentSnapshotMode snapshotMode =
                                    ComponentSnapshotMode::Unsupported) {
    static_assert(std::is_trivially_copyable_v<T> &&
                  std::is_trivially_destructible_v<T>);
    static_assert(sizeof(T) <= std::numeric_limits<std::uint32_t>::max());
    static_assert(alignof(T) <= std::numeric_limits<std::uint32_t>::max());
    static_assert(entt::component_traits<T>::page_size <=
                  std::numeric_limits<std::uint32_t>::max());
    static_assert(entt::component_traits<T>::page_size != 0 &&
                  !entt::component_traits<T>::in_place_delete);
    ComponentType component{
        {typeId, layoutHash, version, static_cast<std::uint32_t>(sizeof(T))},
        static_cast<std::uint32_t>(entt::component_traits<T>::page_size),
        static_cast<std::uint32_t>(alignof(T)),
        snapshotMode,
        [](entt::registry& registry) -> void* { return &registry.storage<T>(); },
        [](void* pool, entt::entity entity, const void* bytes) {
            T value;
            std::memcpy(&value, bytes, sizeof(T));
            auto& storage = *static_cast<entt::storage<T>*>(pool);
            if (storage.contains(entity))
                std::memcpy(&storage.get(entity), &value, sizeof(T));
            else
                storage.emplace(entity, value);
        },
        [](void* pool, entt::entity entity) noexcept {
            static_cast<entt::storage<T>*>(pool)->remove(entity);
        },
        [](const void* pool, entt::entity entity) noexcept {
            return static_cast<const entt::storage<T>*>(pool)->contains(entity);
        },
        [](const void* pool) noexcept -> std::size_t {
            return static_cast<const entt::storage<T>*>(pool)->size();
        },
        [](const void* pool, std::size_t index) noexcept {
            return static_cast<const entt::storage<T>*>(pool)->data()[index];
        },
        [](const void* pool, entt::entity entity) noexcept -> const void* {
            const auto& storage = *static_cast<const entt::storage<T>*>(pool);
            return storage.contains(entity) ? &storage.get(entity) : nullptr;
        },
        [](void* pool, entt::entity entity) noexcept -> void* {
            auto& storage = *static_cast<entt::storage<T>*>(pool);
            return storage.contains(entity) ? &storage.get(entity) : nullptr;
        },
        [](const void* pool, std::size_t page) noexcept -> const void* {
            return static_cast<const entt::storage<T>*>(pool)->raw()[page];
        },
        [](void* pool, std::size_t page) noexcept -> void* {
            return static_cast<entt::storage<T>*>(pool)->raw()[page];
        }, nullptr, nullptr};
    if constexpr (!std::is_void_v<Codec>) {
        component.Encode = [](const void* source,
                              std::vector<std::uint8_t>& bytes) noexcept {
            return source && Codec::Encode(*static_cast<const T*>(source), bytes);
        };
        component.DecodeSet = [](void* pool, entt::entity entity,
                                 std::span<const std::uint8_t> bytes) noexcept {
            if (!pool) return false;
            try {
                T candidate{};
                if (!Codec::Decode(bytes, candidate)) return false;
                auto& storage = *static_cast<entt::storage<T>*>(pool);
                if (storage.contains(entity))
                    std::memcpy(&storage.get(entity), &candidate, sizeof(T));
                else
                    storage.emplace(entity, candidate);
                return true;
            } catch (...) { return false; }
        };
    }
    return component;
}

// EnTT's empty storage has entity indices but no per-entity value/page.
template <typename T>
ComponentType MakeMarkerType(std::uint64_t typeId, std::uint64_t layoutHash,
                             std::uint32_t version, std::uint32_t kind,
                             const char* stableName, const char* displayName) {
    static_assert(std::is_empty_v<T> && std::is_trivially_copyable_v<T> &&
                  std::is_trivially_destructible_v<T>);
    static_assert(entt::component_traits<T>::page_size == 0 &&
                  !entt::component_traits<T>::in_place_delete);
    return {{typeId, layoutHash, version, 0}, 0, 1,
        ComponentSnapshotMode::Presence,
        [](entt::registry& registry) -> void* { return &registry.storage<T>(); },
        [](void* pool, entt::entity entity, const void*) {
            auto& storage = *static_cast<entt::storage<T>*>(pool);
            if (!storage.contains(entity)) storage.emplace(entity);
        },
        [](void* pool, entt::entity entity) noexcept {
            static_cast<entt::storage<T>*>(pool)->remove(entity);
        },
        [](const void* pool, entt::entity entity) noexcept {
            return static_cast<const entt::storage<T>*>(pool)->contains(entity);
        },
        [](const void* pool) noexcept -> std::size_t {
            return static_cast<const entt::storage<T>*>(pool)->size();
        },
        [](const void* pool, std::size_t index) noexcept {
            return static_cast<const entt::storage<T>*>(pool)->data()[index];
        }, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
        kind, stableName, displayName};
}

}  // namespace tye::ecs

#endif
