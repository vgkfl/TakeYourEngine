#ifndef TYE_CORE_WORLD_MANAGER_CORE_WORLD_COMMAND_ACCESS_DOMAIN_HPP
#define TYE_CORE_WORLD_MANAGER_CORE_WORLD_COMMAND_ACCESS_DOMAIN_HPP

// Internal kernel contract. This header is never installed for modules.

#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>

namespace tye {

inline constexpr TypeId WorldCommandAccessDomain =
    MakeTypeId("tye.command_access.world");

}  // namespace tye

#endif  // TYE_CORE_WORLD_MANAGER_CORE_WORLD_COMMAND_ACCESS_DOMAIN_HPP
