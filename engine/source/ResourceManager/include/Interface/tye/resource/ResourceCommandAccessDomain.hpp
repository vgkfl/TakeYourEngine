#ifndef TYE_CORE_RESOURCE_MANAGER_BASE_RESOURCE_COMMAND_ACCESS_DOMAIN_HPP
#define TYE_CORE_RESOURCE_MANAGER_BASE_RESOURCE_COMMAND_ACCESS_DOMAIN_HPP

// Public ResourceManager access-declaration contract.

#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>

namespace tye {

inline constexpr TypeId ResourceCommandAccessDomain =
    MakeTypeId("tye.command_access.resource");

}  // namespace tye

#endif  // TYE_CORE_RESOURCE_MANAGER_BASE_RESOURCE_COMMAND_ACCESS_DOMAIN_HPP
