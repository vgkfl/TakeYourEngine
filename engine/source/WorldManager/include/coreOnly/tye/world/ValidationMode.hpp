#ifndef TYE_CORE_WORLD_MANAGER_BASE_VALIDATION_MODE_HPP
#define TYE_CORE_WORLD_MANAGER_BASE_VALIDATION_MODE_HPP

// Internal kernel contract. This header is never installed for modules.

#include <cstdint>

namespace tye {

enum class ValidationMode : std::uint8_t {
    Release = 0,
    Debug = 1,
    Safe = 2,
};

}  // namespace tye

#endif  // TYE_CORE_WORLD_MANAGER_BASE_VALIDATION_MODE_HPP
