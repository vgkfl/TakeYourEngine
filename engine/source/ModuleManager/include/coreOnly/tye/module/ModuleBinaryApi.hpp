#ifndef TYE_CORE_ONLY_MODULE_MANAGER_MODULE_BINARY_API_HPP
#define TYE_CORE_ONLY_MODULE_MANAGER_MODULE_BINARY_API_HPP

// Host-internal native load/result declarations, never installed for modules.
// The production entry uses ModuleProtocolCApi.h's C bootstrap/Root15 instead.

#include <ModuleManager/include/Interface/tye/module/RuntimeModuleHostApi.hpp>

namespace tye::abi {

struct ModuleLoadHostContext final {
    std::uint32_t StructSize = 0;
    std::uint32_t Reserved = 0;
    ModuleGenerationOwner Owner;
    ResourceHostApi Resources;
    ControlAccessHostApi Controls;
    HostPortHostApi Ports;
    DiagnosticHostApi Diagnostics;
};

struct ModuleBinaryApi final {
    std::uint32_t AbiVersion = 0;
    std::uint32_t StructSize = 0;
    std::uint64_t BuildId = 0;
    std::uint64_t InterfaceId = 0;
    std::uint32_t InterfaceVersion = 0;
    std::uint32_t InterfaceSize = 0;
    const void* Interface = nullptr;
    void* Instance = nullptr;
    void (*Destroy)(void* instance) noexcept = nullptr;
    CaptureModuleInstanceStateFunction CaptureInstanceState = nullptr;
    RestoreModuleInstanceStateFunction RestoreInstanceState = nullptr;
};

using LoadModuleFunction = std::uint32_t (*) (
    std::uint32_t hostAbiVersion,
    const ModuleLoadHostContext* host,
    ModuleBinaryApi* outApi,
    ModuleError* outError) noexcept;

}  // namespace tye::abi

#endif  // TYE_CORE_ONLY_MODULE_MANAGER_MODULE_BINARY_API_HPP
