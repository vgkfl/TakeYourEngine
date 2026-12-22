#ifndef TYE_CORE_MODULE_MANAGER_BASE_MODULE_KIND_HPP
#define TYE_CORE_MODULE_MANAGER_BASE_MODULE_KIND_HPP

// Internal kernel contract. This header is never installed for modules.

#include <cstdint>

namespace tye {

enum class ModuleKind : std::uint8_t {
    Core,
    Launcher,
    Ordinary,
    Infrastructure,
};

}  // namespace tye

#endif  // TYE_CORE_MODULE_MANAGER_BASE_MODULE_KIND_HPP
