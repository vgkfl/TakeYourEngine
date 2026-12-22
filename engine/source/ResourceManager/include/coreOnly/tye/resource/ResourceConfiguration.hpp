#ifndef TYE_CORE_RESOURCE_CONFIGURATION_HPP
#define TYE_CORE_RESOURCE_CONFIGURATION_HPP

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <ModuleSdk/include/Support/tye/common/Result.hpp>

namespace tye {
class ResourceManager;
namespace detail { struct ResourceHostProviderState; }

enum class ResourceConfigurationPhase : std::uint8_t {
    Prepared, ActiveForBind, Aborting, Aborted, Committed
};

// Host-only authority. The module request ABI has no field that can mint or
// substitute this credential. The Manager still validates provider/generation
// and admission on every operation; possession alone is not admission.
class ResourceConfigurationAuthority final {
public:
    struct ConstructionKey {
    private:
        ConstructionKey() = default;
        friend class ResourceManager;
    };
    explicit ResourceConfigurationAuthority(ConstructionKey, std::uint64_t provider,
        std::uint64_t generation) noexcept : _provider(provider), _generation(generation) {}
    [[nodiscard]] bool IsCancellationRequested() const noexcept {
        const auto phase = _phase.load(std::memory_order_acquire);
        return _cancelled.load(std::memory_order_acquire) ||
            phase == ResourceConfigurationPhase::Aborting || phase == ResourceConfigurationPhase::Aborted;
    }
private:
    friend class ResourceManager;
    friend class ResourceConfigurationTransaction;
    std::uint64_t _provider;
    std::uint64_t _generation;
    std::atomic<ResourceConfigurationPhase> _phase{ResourceConfigurationPhase::Prepared};
    std::atomic<bool> _cancelled{false};
    std::atomic<bool> _controllerPresent{true};
};

struct ResourceConfigurationProgress final {
    ResourceConfigurationPhase Phase = ResourceConfigurationPhase::Prepared;
    bool RetirementPending = false;
};

// Owns control permission, not a second copy of configuration or the lifetime
// of a stack ResourceManager. Abandonment only revokes/request-aborts; the
// Manager's single slot and existing pump retain unfinished work.
class ResourceConfigurationTransaction final {
public:
    ResourceConfigurationTransaction() noexcept = default;
    ResourceConfigurationTransaction(const ResourceConfigurationTransaction&) = delete;
    ResourceConfigurationTransaction& operator=(const ResourceConfigurationTransaction&) = delete;
    ResourceConfigurationTransaction(ResourceConfigurationTransaction&&) noexcept;
    ResourceConfigurationTransaction& operator=(ResourceConfigurationTransaction&&) noexcept;
    ~ResourceConfigurationTransaction();
    Result<void> ActivateForBind(std::chrono::steady_clock::time_point deadline);
    Result<ResourceConfigurationProgress> TryCommit(std::chrono::steady_clock::time_point deadline);
    Result<ResourceConfigurationProgress> TryAbort(std::chrono::steady_clock::time_point deadline);
    [[nodiscard]] ResourceConfigurationPhase Phase() const noexcept {
        return _authority ? _authority->_phase.load(std::memory_order_acquire)
                          : ResourceConfigurationPhase::Aborted;
    }
    [[nodiscard]] std::shared_ptr<const ResourceConfigurationAuthority> BindAuthority() const noexcept {
        return _authority;
    }
private:
    friend class ResourceManager;
    ResourceConfigurationTransaction(std::shared_ptr<detail::ResourceHostProviderState> provider,
        std::shared_ptr<ResourceConfigurationAuthority> authority) noexcept
        : _provider(std::move(provider)), _authority(std::move(authority)) {}
    void Abandon() noexcept;
    std::shared_ptr<detail::ResourceHostProviderState> _provider;
    std::shared_ptr<ResourceConfigurationAuthority> _authority;
};
}
#endif
