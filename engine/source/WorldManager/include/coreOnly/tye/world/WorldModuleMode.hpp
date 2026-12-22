#ifndef TYE_CORE_WORLD_MANAGER_BASE_WORLD_MODULE_MODE_HPP
#define TYE_CORE_WORLD_MANAGER_BASE_WORLD_MODULE_MODE_HPP

// Internal kernel contract. This header is never installed for modules.

#include <cstdint>

namespace tye {

enum class WorldModuleMode : std::uint8_t {
    Manual,
    Auto,
};

}  // namespace tye

#endif  // TYE_CORE_WORLD_MANAGER_BASE_WORLD_MODULE_MODE_HPP
