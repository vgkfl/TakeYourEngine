#include "WorldHostPortPrivate.hpp"

#include <algorithm>
#include <utility>

#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldManagerTestHooks.hpp>

namespace tye {
namespace {

std::atomic<std::uint32_t> NextHostPortIndex{0};
std::atomic<std::uint32_t> NextHostPortConnectionIndex{0};
std::atomic<world_test::HostPortHook> HostPortMutationLockedHookForTesting{nullptr};
std::atomic<world_test::HostPortHook> HostPortSealAttemptHookForTesting{nullptr};

void NotifyHostPortMutationLockedForTesting() noexcept {
    const auto hook = HostPortMutationLockedHookForTesting.load(std::memory_order_acquire);
    if (hook != nullptr) hook();
}

void NotifyHostPortSealAttemptForTesting() noexcept {
    const auto hook = HostPortSealAttemptHookForTesting.load(std::memory_order_acquire);
    if (hook != nullptr) hook();
}

using abi::SetModuleError;

} // namespace

HostPortObjectBridge::HostPortObjectBridge(
    ModuleGenerationOwner owner, WorldHandle world, TypeId object,
    abi::ObjectScope objectScope, std::vector<HostPortDescriptorSnapshot> ports,
    std::vector<HostPortRequirementSnapshot> requirements,
    std::shared_ptr<const void> codeLifetime)
    : _owner(owner), _world(world), _object(object), _objectScope(objectScope),
      _allowedPorts(std::move(ports)),
      _allowedRequirements(std::move(requirements)),
      _codeLifetime(std::move(codeLifetime)) {}

abi::HostPortHostApi HostPortObjectBridge::Api() noexcept {
    return abi::HostPortHostApi{
        .StructSize = static_cast<std::uint32_t>(sizeof(abi::HostPortHostApi)),
        .InterfaceVersion = abi::HostPortHostApiVersion,
        .Context = this,
        .Register = &RegisterCallback,
        .Unregister = &UnregisterCallback,
        .Connect = &ConnectCallback,
        .Disconnect = &DisconnectCallback,
    };
}

void HostPortObjectBridge::SetHost(ISystemHost* host) noexcept {
    std::scoped_lock lock(_mutex);
    _host = host;
}

void HostPortObjectBridge::ClearHost(ISystemHost* expected) noexcept {
    std::scoped_lock lock(_mutex);
    if (_host == expected) _host = nullptr;
}

bool HostPortObjectBridge::SealForPublication() noexcept {
    NotifyHostPortSealAttemptForTesting();
    std::scoped_lock lock(_mutex);
    auto state = _state.load(std::memory_order_acquire);
    if (state == State::Prepared) return true;
    if (state != State::Staging) return false;
    _state.store(State::Prepared, std::memory_order_release);
    return true;
}

bool HostPortObjectBridge::Activate() noexcept {
    auto expected = State::Prepared;
    if (_state.compare_exchange_strong(expected, State::Active,
            std::memory_order_acq_rel, std::memory_order_acquire)) {
        return true;
    }
    return expected == State::Active;
}

void HostPortObjectBridge::BeginRetire() noexcept {
    auto state = _state.load(std::memory_order_acquire);
    while (state != State::Retired && state != State::Retiring &&
           !_state.compare_exchange_weak(state, State::Retiring,
               std::memory_order_acq_rel, std::memory_order_acquire)) {
    }
}

void HostPortObjectBridge::FinishRetire() noexcept {
    std::scoped_lock lock(_mutex);
    _host = nullptr;
    _state.store(State::Retired, std::memory_order_release);
}

HostPortObjectBridge::Snapshot HostPortObjectBridge::Capture() const {
    std::scoped_lock lock(_mutex);
    return Snapshot{_owner, _world, _object, _objectScope, _host,
        _state.load(std::memory_order_acquire), _allowedPorts,
        _allowedRequirements, _registrations, _connections, _codeLifetime};
}

std::optional<abi::HostPortIdentity> HostPortObjectBridge::FindRegistration(
    TypeId port) const noexcept {
    std::scoped_lock lock(_mutex);
    const auto found = std::find_if(_registrations.begin(), _registrations.end(),
        [&](const auto& value) { return value.Descriptor.Port == port; });
    return found == _registrations.end()
        ? std::nullopt
        : std::optional<abi::HostPortIdentity>(found->Identity);
}

std::uint32_t HostPortObjectBridge::RegisterCallback(
    void* context, const abi::HostPortRegistrationRequest* request,
    abi::HostPortIdentity* output, abi::ModuleError* error) noexcept {
    if (context == nullptr) return 0;
    return static_cast<HostPortObjectBridge*>(context)->Register(request, output, error);
}

std::uint32_t HostPortObjectBridge::UnregisterCallback(
    void* context, abi::HostPortIdentity port, abi::ModuleError* error) noexcept {
    if (context == nullptr) return 0;
    return static_cast<HostPortObjectBridge*>(context)->Unregister(port, error);
}

std::uint32_t HostPortObjectBridge::ConnectCallback(
    void* context, const abi::HostPortConnectionRequest* request,
    abi::HostPortConnectionIdentity* output, abi::ModuleError* error) noexcept {
    if (context == nullptr) return 0;
    return static_cast<HostPortObjectBridge*>(context)->Connect(request, output, error);
}

std::uint32_t HostPortObjectBridge::DisconnectCallback(
    void* context, abi::HostPortConnectionIdentity connection,
    abi::ModuleError* error) noexcept {
    if (context == nullptr) return 0;
    return static_cast<HostPortObjectBridge*>(context)->Disconnect(connection, error);
}

bool HostPortObjectBridge::MutableState() const noexcept {
    const auto state = _state.load(std::memory_order_acquire);
    return state == State::Staging || state == State::Retiring;
}

std::uint32_t HostPortObjectBridge::Register(
    const abi::HostPortRegistrationRequest* request,
    abi::HostPortIdentity* output, abi::ModuleError* error) noexcept {
    if (output != nullptr) *output = {};
    if (request == nullptr || output == nullptr ||
        request->StructSize < sizeof(*request) ||
        request->Reserved0 != 0 || request->Reserved1 != 0 ||
        request->Port == 0 || request->ProviderObject != _object ||
        request->ProviderOwner != _owner ||
        request->Scope != _objectScope ||
        (request->Scope == abi::ObjectScope::World
             ? request->World != _world
             : request->World.IsValid())) {
        SetModuleError(error, "host_port.registration_invalid",
            "A Host Port registration does not match its host-owned object scope.");
        return 0;
    }
    try {
        std::scoped_lock lock(_mutex);
        NotifyHostPortMutationLockedForTesting();
        if (!MutableState()) {
            SetModuleError(error, "host_port.transaction_required",
                "Published Host Port registrations can change only through RuntimeControl.");
            return 0;
        }
        const auto descriptor = std::find_if(_allowedPorts.begin(), _allowedPorts.end(),
            [&](const auto& value) {
                return value.Port == request->Port &&
                       value.ProviderObject == request->ProviderObject &&
                       value.Scope == request->Scope &&
                       value.ContractVersion == request->ContractVersion &&
                       value.CommandFormatVersion == request->CommandFormatVersion &&
                       value.ContractHash == request->ContractHash &&
                       value.CommandFormatHash == request->CommandFormatHash;
            });
        if (descriptor == _allowedPorts.end()) {
            SetModuleError(error, "host_port.registration_contract_mismatch",
                "The registration is not declared by the module descriptor.");
            return 0;
        }
        if (std::any_of(_registrations.begin(), _registrations.end(),
                [&](const auto& value) {
                    return value.Descriptor.Port == request->Port;
                })) {
            SetModuleError(error, "host_port.registration_exists",
                "The object already registered this Host Port.");
            return 0;
        }
        const auto index = AllocateStableIndex(NextHostPortIndex);
        if (!index) {
            SetModuleError(error, "host_port.identity_exhausted",
                "The Host Port identity space is exhausted.");
            return 0;
        }
        const abi::HostPortIdentity identity{*index, 1};
        _registrations.push_back(HostPortRegistrationRecord{identity, *descriptor});
        *output = identity;
        return 1;
    } catch (...) {
        SetModuleError(error, "host_port.registration_storage_failed",
            "Core could not retain the Host Port registration.");
        return 0;
    }
}

std::uint32_t HostPortObjectBridge::Unregister(
    abi::HostPortIdentity identity, abi::ModuleError* error) noexcept {
    std::scoped_lock lock(_mutex);
    NotifyHostPortMutationLockedForTesting();
    if (!MutableState()) {
        SetModuleError(error, "host_port.transaction_required",
            "Published Host Port registrations can change only through RuntimeControl.");
        return 0;
    }
    const auto found = std::find_if(_registrations.begin(), _registrations.end(),
        [&](const auto& value) { return value.Identity == identity; });
    if (found == _registrations.end()) {
        SetModuleError(error, "host_port.registration_stale",
            "The Host Port registration identity is stale or foreign.");
        return 0;
    }
    _registrations.erase(found);
    return 1;
}

std::uint32_t HostPortObjectBridge::Connect(
    const abi::HostPortConnectionRequest* request,
    abi::HostPortConnectionIdentity* output, abi::ModuleError* error) noexcept {
    if (output != nullptr) *output = {};
    if (request == nullptr || output == nullptr ||
        request->StructSize < sizeof(*request) || request->Reserved != 0 ||
        request->Reserved0 != 0 || request->Reserved1 != 0 ||
        request->Port == 0 || request->ConsumerOwner != _owner ||
        (request->Scope == abi::ObjectScope::World
             ? request->World != _world
             : request->World.IsValid())) {
        SetModuleError(error, "host_port.connection_invalid",
            "A Host Port connection does not match its host-owned consumer scope.");
        return 0;
    }
    try {
        std::scoped_lock lock(_mutex);
        NotifyHostPortMutationLockedForTesting();
        if (!MutableState()) {
            SetModuleError(error, "host_port.transaction_required",
                "Published Host Port connections can change only through RuntimeControl.");
            return 0;
        }
        const auto descriptor = std::find_if(
            _allowedRequirements.begin(), _allowedRequirements.end(),
            [&](const auto& value) {
                return value.Port == request->Port &&
                       value.ConsumerObject == _object &&
                       value.Scope == request->Scope &&
                       value.ContractVersion == request->ContractVersion &&
                       value.CommandFormatVersion == request->CommandFormatVersion &&
                       value.ContractHash == request->ContractHash &&
                       value.CommandFormatHash == request->CommandFormatHash;
            });
        if (descriptor == _allowedRequirements.end()) {
            SetModuleError(error, "host_port.connection_contract_mismatch",
                "The connection is not declared by the module descriptor.");
            return 0;
        }
        if (std::any_of(_connections.begin(), _connections.end(),
                [&](const auto& value) {
                    return value.Descriptor.Port == request->Port;
                })) {
            SetModuleError(error, "host_port.connection_exists",
                "The object already connected this Host Port requirement.");
            return 0;
        }
        const auto index = AllocateStableIndex(NextHostPortConnectionIndex);
        if (!index) {
            SetModuleError(error, "host_port.connection_identity_exhausted",
                "The Host Port connection identity space is exhausted.");
            return 0;
        }
        const abi::HostPortConnectionIdentity identity{*index, 1};
        _connections.push_back(
            HostPortConnectionRecord{identity, *descriptor, request->World});
        *output = identity;
        return 1;
    } catch (...) {
        SetModuleError(error, "host_port.connection_storage_failed",
            "Core could not retain the Host Port connection.");
        return 0;
    }
}

std::uint32_t HostPortObjectBridge::Disconnect(
    abi::HostPortConnectionIdentity identity, abi::ModuleError* error) noexcept {
    std::scoped_lock lock(_mutex);
    NotifyHostPortMutationLockedForTesting();
    if (!MutableState()) {
        SetModuleError(error, "host_port.transaction_required",
            "Published Host Port connections can change only through RuntimeControl.");
        return 0;
    }
    const auto found = std::find_if(_connections.begin(), _connections.end(),
        [&](const auto& value) { return value.Identity == identity; });
    if (found == _connections.end()) {
        SetModuleError(error, "host_port.connection_stale",
            "The Host Port connection identity is stale or foreign.");
        return 0;
    }
    _connections.erase(found);
    return 1;
}

std::shared_ptr<HostPortObjectBridge> CreateHostPortBridge(
    ModuleGenerationOwner owner, WorldHandle world, TypeId object,
    abi::ObjectScope scope, const ModuleDescriptorSnapshot& descriptor,
    std::shared_ptr<const void> codeLifetime) {
    std::vector<HostPortDescriptorSnapshot> ports;
    std::vector<HostPortRequirementSnapshot> requirements;
    for (const auto& port : descriptor.HostPorts) {
        if (port.ProviderObject == object && port.Scope == scope) {
            ports.push_back(port);
        }
    }
    for (const auto& requirement : descriptor.RequiredHostPorts) {
        if (requirement.ConsumerObject == object) {
            requirements.push_back(requirement);
        }
    }
    if (ports.empty() && requirements.empty()) return {};
    return std::make_shared<HostPortObjectBridge>(owner, world, object, scope,
        std::move(ports), std::move(requirements), std::move(codeLifetime));
}

void AssociatePlanHost(const std::shared_ptr<HostPortObjectBridge>& ports,
    ISystemHost* host) noexcept {
    if (ports) ports->SetHost(host);
}

void DissociatePlanHost(const std::shared_ptr<HostPortObjectBridge>& ports,
    ISystemHost* host) noexcept {
    if (ports) ports->ClearHost(host);
}

void BeginLocationHostPortRetire(
    const std::shared_ptr<HostPortObjectBridge>& ports) noexcept {
    if (ports) ports->BeginRetire();
}

void FinishLocationHostPortRetire(
    const std::shared_ptr<HostPortObjectBridge>& ports) noexcept {
    if (ports) ports->FinishRetire();
}

namespace world_test {

void SetHostPortMutationLockedHook(HostPortHook hook) noexcept {
    HostPortMutationLockedHookForTesting.store(hook, std::memory_order_release);
}

void SetHostPortSealAttemptHook(HostPortHook hook) noexcept {
    HostPortSealAttemptHookForTesting.store(hook, std::memory_order_release);
}

} // namespace world_test
} // namespace tye
