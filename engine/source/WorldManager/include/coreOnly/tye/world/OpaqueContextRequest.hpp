#ifndef TYE_CORE_WORLD_MANAGER_BASE_OPAQUE_CONTEXT_REQUEST_HPP
#define TYE_CORE_WORLD_MANAGER_BASE_OPAQUE_CONTEXT_REQUEST_HPP

// Internal kernel contract. This header is never installed for modules.

#include <memory>

#include <ModuleManager/include/coreOnly/tye/module/ModuleDescriptor.hpp>

namespace tye {
class LocationObjectConstruction;

struct OpaqueControlRequest {
    ModuleGenerationOwner Owner;
    abi::ResourceHostApi Resources;
    ControlDescriptorSnapshot Descriptor;
    std::shared_ptr<const void> CodeLifetime;
    // Trusted internal candidate construction only; publication remains closed.
    std::shared_ptr<LocationObjectConstruction> LocationConstruction;
};

struct OpaqueSystemRequest {
    ModuleGenerationOwner Owner;
    abi::ResourceHostApi Resources;
    SystemDescriptorSnapshot Descriptor;
    std::shared_ptr<const void> CodeLifetime;
    // Same unpublished candidate owner as Control; kind is checked by the factory.
    std::shared_ptr<LocationObjectConstruction> LocationConstruction;
};

}  // namespace tye

#endif  // TYE_CORE_WORLD_MANAGER_BASE_OPAQUE_CONTEXT_REQUEST_HPP
