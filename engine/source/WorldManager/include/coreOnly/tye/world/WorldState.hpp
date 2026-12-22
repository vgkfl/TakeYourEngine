#ifndef TYE_CORE_WORLD_MANAGER_BASE_WORLD_STATE_HPP
#define TYE_CORE_WORLD_MANAGER_BASE_WORLD_STATE_HPP

// Internal kernel contract. This header is never installed for modules.

#include <cstdint>

namespace tye {

enum class WorldState : std::uint8_t {
    Running,
    Pausing,
    Paused,
    Recovering,
    Destroying,
};

}  // namespace tye

#endif  // TYE_CORE_WORLD_MANAGER_BASE_WORLD_STATE_HPP
