#ifndef TYE_MODULE_MODULE_ERROR_HPP
#define TYE_MODULE_MODULE_ERROR_HPP

// Public ModuleManager contract, aggregated by TYE::ModuleSdk.

#include <cstddef>

namespace tye::abi {

inline constexpr std::size_t ModuleErrorCodeCapacity = 64;
inline constexpr std::size_t ModuleErrorMessageCapacity = 384;

struct ModuleError final {
    char Code[ModuleErrorCodeCapacity]{};
    char Message[ModuleErrorMessageCapacity]{};
};

}  // namespace tye::abi

#endif  // TYE_MODULE_MODULE_ERROR_HPP
