#ifndef TYE_CORE_RESOURCE_RESOURCE_IDENTITY_HPP
#define TYE_CORE_RESOURCE_RESOURCE_IDENTITY_HPP

// Internal resource identity and binding contract. This header is never
// installed for runtime modules.

#include <cstdint>

#include <ModuleSdk/include/Support/tye/common/Handle.hpp>

namespace tye {

struct ResourceSlotTag;
using ResourceSlotHandle = Handle<ResourceSlotTag>;

enum class ResourceTransition : std::uint8_t {
    Unbound,
    Ready,
    Updating,
};

struct ResourceBinding final {
    std::uint64_t Token = 0;
    ModuleGenerationOwner Owner;

    friend constexpr bool operator==(
        const ResourceBinding&,
        const ResourceBinding&) = default;
};

}  // namespace tye

#endif  // TYE_CORE_RESOURCE_RESOURCE_IDENTITY_HPP
