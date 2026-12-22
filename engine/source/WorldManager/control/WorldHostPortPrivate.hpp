#pragma once

#include <WorldManager/include/coreOnly/tye/world/WorldManager.hpp>

#include <atomic>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

namespace tye {

inline std::optional<std::uint32_t> AllocateStableIndex(
    std::atomic<std::uint32_t>& next) noexcept {
    auto value = next.load(std::memory_order_relaxed);
    while (value != std::numeric_limits<std::uint32_t>::max()) {
        if (next.compare_exchange_weak(value, value + 1,
                std::memory_order_relaxed, std::memory_order_relaxed)) {
            return value;
        }
    }
    return std::nullopt;
}

struct HostPortRegistrationRecord final {
    abi::HostPortIdentity Identity;
    HostPortDescriptorSnapshot Descriptor;
};

struct HostPortConnectionRecord final {
    abi::HostPortConnectionIdentity Identity;
    HostPortRequirementSnapshot Descriptor;
    WorldHandle TargetWorld;
};

class HostPortObjectBridge final {
public:
    enum class State : std::uint8_t { Staging, Prepared, Active, Retiring, Retired };

    HostPortObjectBridge(ModuleGenerationOwner owner, WorldHandle world, TypeId object,
        abi::ObjectScope objectScope, std::vector<HostPortDescriptorSnapshot> ports,
        std::vector<HostPortRequirementSnapshot> requirements,
        std::shared_ptr<const void> codeLifetime);

    [[nodiscard]] abi::HostPortHostApi Api() noexcept;
    void SetHost(ISystemHost* host) noexcept;
    void ClearHost(ISystemHost* expected) noexcept;
    [[nodiscard]] bool SealForPublication() noexcept;
    [[nodiscard]] bool Activate() noexcept;
    void BeginRetire() noexcept;
    void FinishRetire() noexcept;

    struct Snapshot final {
        ModuleGenerationOwner Owner;
        WorldHandle World;
        TypeId Object = 0;
        abi::ObjectScope ObjectScope = abi::ObjectScope::World;
        ISystemHost* Host = nullptr;
        State Current = State::Staging;
        std::vector<HostPortDescriptorSnapshot> AllowedPorts;
        std::vector<HostPortRequirementSnapshot> AllowedRequirements;
        std::vector<HostPortRegistrationRecord> Registrations;
        std::vector<HostPortConnectionRecord> Connections;
        std::shared_ptr<const void> CodeLifetime;
    };

    [[nodiscard]] Snapshot Capture() const;
    [[nodiscard]] std::optional<abi::HostPortIdentity> FindRegistration(TypeId port) const noexcept;

private:
    static std::uint32_t RegisterCallback(void* context,
        const abi::HostPortRegistrationRequest* request,
        abi::HostPortIdentity* output, abi::ModuleError* error) noexcept;
    static std::uint32_t UnregisterCallback(void* context,
        abi::HostPortIdentity port, abi::ModuleError* error) noexcept;
    static std::uint32_t ConnectCallback(void* context,
        const abi::HostPortConnectionRequest* request,
        abi::HostPortConnectionIdentity* output, abi::ModuleError* error) noexcept;
    static std::uint32_t DisconnectCallback(void* context,
        abi::HostPortConnectionIdentity connection, abi::ModuleError* error) noexcept;
    [[nodiscard]] bool MutableState() const noexcept;
    std::uint32_t Register(const abi::HostPortRegistrationRequest* request,
        abi::HostPortIdentity* output, abi::ModuleError* error) noexcept;
    std::uint32_t Unregister(abi::HostPortIdentity identity, abi::ModuleError* error) noexcept;
    std::uint32_t Connect(const abi::HostPortConnectionRequest* request,
        abi::HostPortConnectionIdentity* output, abi::ModuleError* error) noexcept;
    std::uint32_t Disconnect(abi::HostPortConnectionIdentity identity,
        abi::ModuleError* error) noexcept;

    ModuleGenerationOwner _owner;
    WorldHandle _world;
    TypeId _object = 0;
    abi::ObjectScope _objectScope = abi::ObjectScope::World;
    std::vector<HostPortDescriptorSnapshot> _allowedPorts;
    std::vector<HostPortRequirementSnapshot> _allowedRequirements;
    std::shared_ptr<const void> _codeLifetime;
    mutable std::mutex _mutex;
    std::atomic<State> _state{State::Staging};
    ISystemHost* _host = nullptr;
    std::vector<HostPortRegistrationRecord> _registrations;
    std::vector<HostPortConnectionRecord> _connections;
};

std::shared_ptr<HostPortObjectBridge> CreateHostPortBridge(
    ModuleGenerationOwner owner, WorldHandle world, TypeId object,
    abi::ObjectScope scope, const ModuleDescriptorSnapshot& descriptor,
    std::shared_ptr<const void> codeLifetime);
void AssociatePlanHost(const std::shared_ptr<HostPortObjectBridge>& ports,
    ISystemHost* host) noexcept;
void DissociatePlanHost(const std::shared_ptr<HostPortObjectBridge>& ports,
    ISystemHost* host) noexcept;
void BeginLocationHostPortRetire(const std::shared_ptr<HostPortObjectBridge>& ports) noexcept;
void FinishLocationHostPortRetire(const std::shared_ptr<HostPortObjectBridge>& ports) noexcept;

} // namespace tye
