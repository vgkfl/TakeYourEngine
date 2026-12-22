#ifndef TYE_CORE_RESOURCE_DETAIL_RESOURCE_LOAD_IDENTITY_HPP
#define TYE_CORE_RESOURCE_DETAIL_RESOURCE_LOAD_IDENTITY_HPP

#include <cstdint>
#include <atomic>
#include <compare>
#include <chrono>
#include <functional>
#include <memory>
#include <memory_resource>
#include <mutex>
#include <string>
#include <common/include/coreOnly/tye/common/WorkLifecycle.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceIdentity.hpp>
#include <ResourceManager/include/Interface/tye/resource/ResourceTypes.hpp>

namespace tye { class ResourceConfigurationAuthority; }
namespace tye::detail {

enum class ResourceLoadPolicy : std::uint8_t {
    Independent,
    SharedReadOnly,
};

// Only shared read-only acquisitions enter this index. Source revisions,
// native code generations and caller identities are deliberately absent:
// replacing a compatible payload cannot create a different logical resource.
struct ResourceLoadKey final {
    explicit ResourceLoadKey(std::pmr::memory_resource* memory = std::pmr::get_default_resource())
        : Asset(memory), Subresource(memory), Parameters(memory) {}
    std::uint64_t Domain = 0;
    std::uint64_t DomainGeneration = 0;
    std::pmr::string Asset;
    std::pmr::string Subresource;
    std::uint64_t StableType = 0;
    std::uint64_t Representation = 0;
    std::uint64_t Recipe = 0;
    std::pmr::string Parameters;

    friend bool operator==(const ResourceLoadKey&, const ResourceLoadKey&) = default;
    friend auto operator<=>(const ResourceLoadKey&, const ResourceLoadKey&) = default;
};

// One marker for every payload version of a logical loaded instance. The
// registry retains it until all actual payload destructors/code pins finish.
// It carries no policy or second lifetime state machine.
struct ResourceLoadLifetime final {};

enum class ResourceLoadPhase : std::uint8_t { Preparing, Live, Retiring };

struct ResourceLoadEntry final {
    explicit ResourceLoadEntry(std::pmr::memory_resource* memory) : Key(memory) {}
    ResourceLoadKey Key;
    ResourceLoadPolicy Policy = ResourceLoadPolicy::Independent;
    ResourceLoadPhase Phase = ResourceLoadPhase::Preparing;
    ResourceSlotHandle Resource;
    WorkLifecycle Work;
    std::chrono::steady_clock::time_point OperationDeadline{};
    std::weak_ptr<const ResourceLoadLifetime> Versions;
    // A Preparing key may be owned by one unpublished ResourceReload. Only
    // that transaction can use its prepared payload/proof before publication.
    std::weak_ptr<std::atomic<bool>> PreparationAuthority;
    std::size_t Holdings = 0;
    std::atomic<std::size_t> Bindings{0};
    bool IdentityReleased = false;
    bool RemovalInProgress = false;
};

// Only the ResourceManager load registry lock may change Released/Entry.
// Request strings are immutable after the declaration has been admitted.
struct ResourceLoadRequest final {
    explicit ResourceLoadRequest(std::pmr::memory_resource* memory) : Address(memory) {}
    std::pmr::string Address;
    std::uint64_t StableType = 0;
    ResourceLoadPolicy Policy = ResourceLoadPolicy::Independent;
    bool Released = false;
    WorkLifecycle Work;
    std::shared_ptr<ResourceLoadEntry> Entry;
    std::shared_ptr<const ResourceConfigurationAuthority> ConfigurationAuthority;
};

struct ResourceLoadBindingPin final {
    std::shared_ptr<ResourceLoadEntry> Entry;
    bool Armed = false;
    explicit ResourceLoadBindingPin(std::shared_ptr<ResourceLoadEntry> entry) noexcept : Entry(std::move(entry)) {}
    void Arm() noexcept { Entry->Bindings.fetch_add(1, std::memory_order_relaxed); Armed = true; }
    ~ResourceLoadBindingPin() { if (Armed) Entry->Bindings.fetch_sub(1, std::memory_order_release); }
};

struct ResourceLoadKeyHash final {
    std::size_t operator()(const ResourceLoadKey& key) const noexcept {
        std::size_t value = 0;
        const auto mix = [&value](std::size_t part) noexcept {
            value ^= part + std::size_t{0x9e3779b9u} + (value << 6u) + (value >> 2u);
        };
        mix(std::hash<std::uint64_t>{}(key.Domain));
        mix(std::hash<std::uint64_t>{}(key.DomainGeneration));
        mix(std::hash<std::string_view>{}(key.Asset));
        mix(std::hash<std::string_view>{}(key.Subresource));
        mix(std::hash<std::uint64_t>{}(key.StableType));
        mix(std::hash<std::uint64_t>{}(key.Representation));
        mix(std::hash<std::uint64_t>{}(key.Recipe));
        mix(std::hash<std::string_view>{}(key.Parameters));
        return value;
    }
};

} // namespace tye::detail
#endif
