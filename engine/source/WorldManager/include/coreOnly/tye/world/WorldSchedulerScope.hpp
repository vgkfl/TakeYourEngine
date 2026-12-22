#ifndef TYE_CORE_WORLD_MANAGER_CORE_WORLD_SCHEDULER_SCOPE_HPP
#define TYE_CORE_WORLD_MANAGER_CORE_WORLD_SCHEDULER_SCOPE_HPP

// Internal kernel contract. This header is never installed for modules.

#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>

namespace tye {

inline constexpr TypeId WorldSchedulerScopeDomain =
    MakeTypeId("tye.scheduler.scope.world");

}  // namespace tye

#endif  // TYE_CORE_WORLD_MANAGER_CORE_WORLD_SCHEDULER_SCOPE_HPP
