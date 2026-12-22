#ifndef TYE_CORE_MODULE_MANAGER_BASE_MODULE_GENERATION_POLICY_HPP
#define TYE_CORE_MODULE_MANAGER_BASE_MODULE_GENERATION_POLICY_HPP

// Internal kernel contract. This header is never installed for modules.

#include <cstdint>

namespace tye {

enum class ModuleGenerationPolicy : std::uint8_t {
    MultiGeneration,
    SingleGenerationOnly,
};

}  // namespace tye

#endif  // TYE_CORE_MODULE_MANAGER_BASE_MODULE_GENERATION_POLICY_HPP
