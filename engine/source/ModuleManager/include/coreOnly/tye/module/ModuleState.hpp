#ifndef TYE_CORE_MODULE_MANAGER_BASE_MODULE_STATE_HPP
#define TYE_CORE_MODULE_MANAGER_BASE_MODULE_STATE_HPP

// Internal kernel contract. This header is never installed for modules.

#include <cstdint>

namespace tye {

enum class ModuleState : std::uint8_t {
    Loading,
    Active,
    Draining,
    Quarantined,
};

}  // namespace tye

#endif  // TYE_CORE_MODULE_MANAGER_BASE_MODULE_STATE_HPP
