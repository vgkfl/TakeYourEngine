#ifndef TYE_CORE_MODULE_MANAGER_BASE_RUNTIME_MODULE_DESCRIPTOR_BUILDER_HPP
#define TYE_CORE_MODULE_MANAGER_BASE_RUNTIME_MODULE_DESCRIPTOR_BUILDER_HPP

// Public ModuleManager contract, aggregated by TYE::ModuleSdk.

#include <array>
#include <cstdint>

#include <ModuleManager/include/Interface/tye/module/RuntimeModuleApi.hpp>
#include <ModuleManager/include/Support/tye/module/HostRequestAuthor.h>
#include <vector>
#include <stdexcept>

namespace tye::abi {
// Author explicitly owns this array for at least the exported descriptor lifetime.
inline std::vector<TyeHostRequestV1> AuthorHostRequests(const AsyncCapabilityDescriptor& async) {
    std::vector<TyeHostRequestV1> result;
    const auto append = [&](const StringView* features, std::uint32_t count, std::uint32_t flags) {
        for (std::uint32_t i = 0; i < count; ++i) {
            TyeHostRequestV1 rows[7];
            const auto n = TyeAuthorHostRequestsV1({features[i].Data, features[i].Size}, flags, rows, 7);
            if (!n) throw std::invalid_argument("Unknown feature needs an explicit Host request record");
            result.insert(result.end(), rows, rows + n);
        }
    };
    append(async.RequiredFeatures, async.RequiredFeatureCount, TYE_PROTOCOL_REQUIRED);
    append(async.OptionalFeatures, async.OptionalFeatureCount, TYE_PROTOCOL_OPTIONAL);
    return result;
}

constexpr void AppendContractHash(
    std::uint64_t& hash, std::uint64_t value) noexcept {
    hash ^= value;
    hash *= 1099511628211ull;
}

constexpr std::uint64_t HashRuntimeText(StringView text) noexcept {
    std::uint64_t hash = 1469598103934665603ull;
    for (std::size_t index = 0; index < text.Size; ++index) {
        hash ^= static_cast<unsigned char>(text.Data[index]);
        hash *= 1099511628211ull;
    }
    return hash == 0 ? 1 : hash;
}

// Explicit opt-in defaults for an asynchronous module. Synchronous descriptor
// builders leave AsyncPresent false and all demand fields empty.
constexpr AsyncCapabilityDescriptor MakeDefaultAsyncCapability() noexcept {
    return AsyncCapabilityDescriptor{
        .StructSize = sizeof(AsyncCapabilityDescriptor),
        .SynchronousFallback = 1,
        .QueueDepth = 1,
        .MaxAdmittedTasks = 8,
        .MaxExecutingTasks = 8,
        .MaxNestedDepth = 4,
        .WorkBudgetBytes = 64,
        .ResultBudgetBytes = 64,
    };
}

template <
    std::size_t ControlCount,
    std::size_t SystemCount,
    std::size_t HostPortCount,
    std::size_t RequiredHostPortCount,
    std::size_t LauncherCount>
[[nodiscard]] constexpr RuntimeContractSummary MakeRuntimeContractSummary(
    const std::array<ControlDescriptor, ControlCount>& controls,
    const std::array<SystemDescriptor, SystemCount>& systems,
    const std::array<HostPortDescriptor, HostPortCount>& hostPorts,
    const std::array<HostPortRequirementDescriptor, RequiredHostPortCount>&
        requiredHostPorts,
    const std::array<LauncherDescriptor, LauncherCount>& launchers) noexcept {
    RuntimeContractSummary result;
    std::uint64_t controlHash = 1469598103934665603ull;
    for (const auto& control : controls) {
        if (control.Interface == nullptr) continue;
        ++result.ExportedControlCount;
        AppendContractHash(controlHash, control.Type);
        AppendContractHash(controlHash, static_cast<std::uint8_t>(control.Scope));
        AppendContractHash(controlHash, control.AllowedAccess);
        AppendContractHash(controlHash, control.InterfaceVersion);
        AppendContractHash(controlHash, control.InterfaceSize);
        AppendContractHash(controlHash, control.ContractHash);
    }
    result.ExportedControlHash =
        result.ExportedControlCount == 0 ? 0 : controlHash;

    std::uint64_t systemHash = 1469598103934665603ull;
    for (const auto& system : systems) {
        ++result.ExportedSystemCount;
        AppendContractHash(systemHash, system.Type);
        AppendContractHash(systemHash, system.ContractHash);
        AppendContractHash(systemHash, system.Size);
        AppendContractHash(systemHash, system.Alignment);
    }
    result.ExportedSystemHash =
        result.ExportedSystemCount == 0 ? 0 : systemHash;

    std::uint64_t portHash = 1469598103934665603ull;
    for (const auto& port : hostPorts) {
        ++result.ExportedHostPortCount;
        AppendContractHash(portHash, port.Port);
        AppendContractHash(portHash, port.ProviderObject);
        AppendContractHash(portHash, static_cast<std::uint8_t>(port.Scope));
        AppendContractHash(portHash, static_cast<std::uint8_t>(port.Multiplicity));
        AppendContractHash(portHash, port.ContractVersion);
        AppendContractHash(portHash, port.CommandFormatVersion);
        AppendContractHash(portHash, port.ContractHash);
        AppendContractHash(portHash, port.CommandFormatHash);
    }
    result.ExportedHostPortHash =
        result.ExportedHostPortCount == 0 ? 0 : portHash;

    std::uint64_t requirementHash = 1469598103934665603ull;
    for (const auto& requirement : requiredHostPorts) {
        ++result.RequiredHostPortCount;
        AppendContractHash(requirementHash, requirement.Port);
        AppendContractHash(requirementHash, requirement.ConsumerObject);
        AppendContractHash(
            requirementHash, static_cast<std::uint8_t>(requirement.Scope));
        AppendContractHash(
            requirementHash, static_cast<std::uint8_t>(requirement.Policy));
        AppendContractHash(requirementHash, requirement.ContractVersion);
        AppendContractHash(requirementHash, requirement.CommandFormatVersion);
        AppendContractHash(requirementHash, requirement.ContractHash);
        AppendContractHash(requirementHash, requirement.CommandFormatHash);
    }
    result.RequiredHostPortHash =
        result.RequiredHostPortCount == 0 ? 0 : requirementHash;

    std::uint64_t launcherHash = 1469598103934665603ull;
    for (const auto& launcher : launchers) {
        ++result.LauncherPairingCount;
        AppendContractHash(launcherHash, launcher.Launcher);
        AppendContractHash(launcherHash, launcher.Control);
        AppendContractHash(launcherHash, launcher.DescriptorVersion);
        AppendContractHash(launcherHash, launcher.BindingContractVersion);
        AppendContractHash(launcherHash, launcher.DescriptorHash);
        AppendContractHash(launcherHash, launcher.BindingContractHash);
        AppendContractHash(launcherHash, launcher.RequiredPort);
        AppendContractHash(
            launcherHash, static_cast<std::uint8_t>(launcher.Execution));
        AppendContractHash(
            launcherHash, static_cast<std::uint8_t>(launcher.Activation));
    }
    result.LauncherPairingHash =
        result.LauncherPairingCount == 0 ? 0 : launcherHash;
    return result;
}

template <
    std::size_t DependencyCount,
    std::size_t HostServiceCount,
    std::size_t DataTypeCount,
    std::size_t ControlCount,
    std::size_t SystemCount,
    std::size_t HostPortCount,
    std::size_t RequiredHostPortCount,
    std::size_t LauncherCount,
    std::size_t ResourceLoaderCount,
    std::size_t CapabilityCount>
[[nodiscard]] constexpr RuntimeModuleDescriptor MakeRuntimeModuleDescriptor(
    RuntimeModuleKind kind,
    StringView moduleId,
    StringView displayName,
    StringView version,
    const std::array<ModuleDependencyDescriptor, DependencyCount>& dependencies,
    const std::array<StringView, HostServiceCount>& hostServices,
    const std::array<DataTypeDescriptor, DataTypeCount>& dataTypes,
    const std::array<ControlDescriptor, ControlCount>& controls,
    const std::array<SystemDescriptor, SystemCount>& systems,
    const std::array<HostPortDescriptor, HostPortCount>& hostPorts,
    const std::array<HostPortRequirementDescriptor, RequiredHostPortCount>&
        requiredHostPorts,
    const std::array<LauncherDescriptor, LauncherCount>& launchers,
    const std::array<ResourceLoaderDescriptor, ResourceLoaderCount>& loaders,
    const std::array<CapabilityDescriptor, CapabilityCount>& capabilities)
    noexcept {
    const auto contracts = MakeRuntimeContractSummary(
        controls, systems, hostPorts, requiredHostPorts, launchers);
    return RuntimeModuleDescriptor{
        .StructSize = static_cast<std::uint32_t>(sizeof(RuntimeModuleDescriptor)),
        .Kind = kind,
        .ModuleId = moduleId,
        .DisplayName = displayName,
        .Version = version,
        .Dependencies = dependencies.empty() ? nullptr : dependencies.data(),
        .DependencyCount = static_cast<std::uint32_t>(dependencies.size()),
        .HostServices = hostServices.empty() ? nullptr : hostServices.data(),
        .HostServiceCount = static_cast<std::uint32_t>(hostServices.size()),
        .DataTypes = dataTypes.empty() ? nullptr : dataTypes.data(),
        .DataTypeCount = static_cast<std::uint32_t>(dataTypes.size()),
        .Controls = controls.empty() ? nullptr : controls.data(),
        .ControlCount = static_cast<std::uint32_t>(controls.size()),
        .Systems = systems.empty() ? nullptr : systems.data(),
        .SystemCount = static_cast<std::uint32_t>(systems.size()),
        .HostPorts = hostPorts.empty() ? nullptr : hostPorts.data(),
        .HostPortCount = static_cast<std::uint32_t>(hostPorts.size()),
        .RequiredHostPorts = requiredHostPorts.empty()
                                 ? nullptr
                                 : requiredHostPorts.data(),
        .RequiredHostPortCount =
            static_cast<std::uint32_t>(requiredHostPorts.size()),
        .Launchers = launchers.empty() ? nullptr : launchers.data(),
        .LauncherCount = static_cast<std::uint32_t>(launchers.size()),
        .ResourceLoaders = loaders.empty() ? nullptr : loaders.data(),
        .ResourceLoaderCount = static_cast<std::uint32_t>(loaders.size()),
        .Capabilities = capabilities.empty() ? nullptr : capabilities.data(),
        .CapabilityCount = static_cast<std::uint32_t>(capabilities.size()),
        .Async = {},
        .Contracts = contracts,
    };
}

template <
    std::size_t DependencyCount,
    std::size_t HostServiceCount,
    std::size_t DataTypeCount,
    std::size_t ControlCount,
    std::size_t HostPortCount,
    std::size_t RequiredHostPortCount,
    std::size_t LauncherCount,
    std::size_t ResourceLoaderCount,
    std::size_t CapabilityCount>
[[nodiscard]] constexpr RuntimeModuleDescriptor MakeRuntimeModuleDescriptor(
    RuntimeModuleKind kind,
    StringView moduleId,
    StringView displayName,
    StringView version,
    const std::array<ModuleDependencyDescriptor, DependencyCount>& dependencies,
    const std::array<StringView, HostServiceCount>& hostServices,
    const std::array<DataTypeDescriptor, DataTypeCount>& dataTypes,
    const std::array<ControlDescriptor, ControlCount>& controls,
    const std::array<HostPortDescriptor, HostPortCount>& hostPorts,
    const std::array<HostPortRequirementDescriptor, RequiredHostPortCount>&
        requiredHostPorts,
    const std::array<LauncherDescriptor, LauncherCount>& launchers,
    const std::array<ResourceLoaderDescriptor, ResourceLoaderCount>& loaders,
    const std::array<CapabilityDescriptor, CapabilityCount>& capabilities)
    noexcept {
    constexpr std::array<SystemDescriptor, 0> systems{};
    return MakeRuntimeModuleDescriptor(
        kind, moduleId, displayName, version, dependencies, hostServices,
        dataTypes, controls, systems, hostPorts, requiredHostPorts, launchers,
        loaders, capabilities);
}

template <
    std::size_t DependencyCount,
    std::size_t HostServiceCount,
    std::size_t DataTypeCount,
    std::size_t ControlCount,
    std::size_t LauncherCount,
    std::size_t ResourceLoaderCount,
    std::size_t CapabilityCount>
[[nodiscard]] constexpr RuntimeModuleDescriptor MakeRuntimeModuleDescriptor(
    RuntimeModuleKind kind,
    StringView moduleId,
    StringView displayName,
    StringView version,
    const std::array<ModuleDependencyDescriptor, DependencyCount>& dependencies,
    const std::array<StringView, HostServiceCount>& hostServices,
    const std::array<DataTypeDescriptor, DataTypeCount>& dataTypes,
    const std::array<ControlDescriptor, ControlCount>& controls,
    const std::array<LauncherDescriptor, LauncherCount>& launchers,
    const std::array<ResourceLoaderDescriptor, ResourceLoaderCount>& loaders,
    const std::array<CapabilityDescriptor, CapabilityCount>& capabilities)
    noexcept {
    constexpr std::array<HostPortDescriptor, 0> hostPorts{};
    constexpr std::array<HostPortRequirementDescriptor, 0> requiredHostPorts{};
    return MakeRuntimeModuleDescriptor(
        kind, moduleId, displayName, version, dependencies, hostServices,
        dataTypes, controls, hostPorts, requiredHostPorts, launchers, loaders,
        capabilities);
}

template <
    std::size_t DependencyCount,
    std::size_t HostServiceCount,
    std::size_t DataTypeCount,
    std::size_t ControlCount,
    std::size_t LauncherCount,
    std::size_t ResourceLoaderCount>
[[nodiscard]] constexpr RuntimeModuleDescriptor MakeRuntimeModuleDescriptor(
    RuntimeModuleKind kind,
    StringView moduleId,
    StringView displayName,
    StringView version,
    const std::array<ModuleDependencyDescriptor, DependencyCount>& dependencies,
    const std::array<StringView, HostServiceCount>& hostServices,
    const std::array<DataTypeDescriptor, DataTypeCount>& dataTypes,
    const std::array<ControlDescriptor, ControlCount>& controls,
    const std::array<LauncherDescriptor, LauncherCount>& launchers,
    const std::array<ResourceLoaderDescriptor, ResourceLoaderCount>& loaders)
    noexcept {
    constexpr std::array<CapabilityDescriptor, 0> capabilities{};
    return MakeRuntimeModuleDescriptor(
        kind,
        moduleId,
        displayName,
        version,
        dependencies,
        hostServices,
        dataTypes,
        controls,
        launchers,
        loaders,
        capabilities);
}

}  // namespace tye::abi

#endif  // TYE_CORE_MODULE_MANAGER_BASE_RUNTIME_MODULE_DESCRIPTOR_BUILDER_HPP
