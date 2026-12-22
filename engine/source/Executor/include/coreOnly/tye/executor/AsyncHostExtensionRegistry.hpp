#ifndef TYE_CORE_EXECUTOR_ASYNC_HOST_EXTENSION_REGISTRY_HPP
#define TYE_CORE_EXECUTOR_ASYNC_HOST_EXTENSION_REGISTRY_HPP

#include <cstdint>
#include <span>
#include <vector>
#include <common/include/coreOnly/tye/common/HostInterfaceSupport.hpp>

#include <ModuleManager/include/Interface/tye/module/RuntimeModuleCApi.h>

namespace tye::detail {
void AppendExecutorHostInterfaces(std::vector<HostInterfaceContract>&);

struct CommandRunHostExtensionDescriptor final {
    std::uint64_t InterfaceId = 0;
    std::uint64_t ContractHash = 0;
    std::uint32_t InterfaceVersion = 0;
    std::uint32_t MinimumPrefixSize = 0;
    std::uint32_t StructSize = 0;
    bool (*Available)(const void*, std::uint64_t) noexcept = nullptr;
    void (*Write)(void*, std::uint64_t, void*, std::uint32_t) noexcept = nullptr;
};

[[nodiscard]] bool ResolveCommandRunHostExtension(
    std::span<const CommandRunHostExtensionDescriptor> registry,
    const TyeAbiHostExtensionRequest* request,
    const void* availabilityContext,
    void* callbackContext,
    std::uint64_t grantedFeatures,
    void* output,
    std::uint32_t outputSize,
    std::uint32_t scope = TYE_ABI_HOST_SCOPE_COMMAND_RUN) noexcept;

}  // namespace tye::detail

#endif  // TYE_CORE_EXECUTOR_ASYNC_HOST_EXTENSION_REGISTRY_HPP
