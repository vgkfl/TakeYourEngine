#ifndef TYE_CORE_WORLD_MANAGER_BASE_CONTEXT_ENTRY_HPP
#define TYE_CORE_WORLD_MANAGER_BASE_CONTEXT_ENTRY_HPP

// Internal kernel contract. This header is never installed for modules.

#include <memory>
#include <optional>

#include <ModuleSdk/include/Support/tye/common/Handle.hpp>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleDescriptor.hpp>

namespace tye {

class DiagnosticBridge;
class ISystemHost;
class LocationObjectConstruction;
class BudgetReservation;

struct ModuleGenerationOwnerHash final {
    std::size_t operator()(ModuleGenerationOwner owner) const noexcept {
        const auto module = HandleHash<ModuleHandle>{}(owner.Module);
        const auto generation = static_cast<std::size_t>(
            owner.CodeGeneration ^ (owner.CodeGeneration >> 32u));
        return module ^ (generation + 0x9e3779b9u + (module << 6u) +
                         (module >> 2u));
    }
};

struct ContextEntry {
    ModuleGenerationOwner Owner;
    TypeId Type = 0;
    std::shared_ptr<void> Value;
    std::optional<ControlDescriptorSnapshot> Lifecycle;
    std::shared_ptr<DiagnosticBridge> Diagnostics;
    // Host-owned ABI bridge. The erased lifetime deliberately outlives Value's
    // module deleter, so Destroy may finish its registered Port cleanup.
    std::shared_ptr<void> HostPorts;
    std::shared_ptr<ISystemHost> SystemHost;
    std::shared_ptr<void> AbiHostServices;
    std::shared_ptr<LocationObjectConstruction> Location;
    std::shared_ptr<const BudgetReservation> PreparationStorage;
    std::shared_ptr<const void> GenerationMetadata;
};

struct SystemContextEntry {
    ModuleGenerationOwner Owner;
    TypeId Type = 0;
    std::shared_ptr<void> Value;
    std::optional<SystemDescriptorSnapshot> Lifecycle;
    std::shared_ptr<DiagnosticBridge> Diagnostics;
    std::shared_ptr<void> HostPorts;
    std::shared_ptr<ISystemHost> SystemHost;
    std::shared_ptr<void> AbiHostServices;
    std::shared_ptr<LocationObjectConstruction> Location;
    std::shared_ptr<const BudgetReservation> PreparationStorage;
    std::shared_ptr<const void> GenerationMetadata;
};

}  // namespace tye

#endif  // TYE_CORE_WORLD_MANAGER_BASE_CONTEXT_ENTRY_HPP
