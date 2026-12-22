#ifndef TYE_CORE_COMMON_SEVERITY_HPP
#define TYE_CORE_COMMON_SEVERITY_HPP

#include <cstdint>

namespace tye {

enum class Severity : std::uint8_t {
    Info,
    Warning,
    RecoverableError,
    CoreFatal,
};

}  // namespace tye

#endif  // TYE_CORE_COMMON_SEVERITY_HPP
