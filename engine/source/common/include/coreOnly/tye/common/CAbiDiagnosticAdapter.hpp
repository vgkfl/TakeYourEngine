#ifndef TYE_COMMON_C_ABI_DIAGNOSTIC_ADAPTER_HPP
#define TYE_COMMON_C_ABI_DIAGNOSTIC_ADAPTER_HPP

// Internal kernel contract. This header is never installed for modules.

#include <ModuleManager/include/Interface/tye/module/RuntimeModuleCApi.h>

namespace tye {

class DiagnosticBridge;

[[nodiscard]] TyeAbiDiagnosticHostApi MakeCAbiDiagnosticHostApi(
    DiagnosticBridge* bridge) noexcept;

}  // namespace tye

#endif  // TYE_COMMON_C_ABI_DIAGNOSTIC_ADAPTER_HPP
