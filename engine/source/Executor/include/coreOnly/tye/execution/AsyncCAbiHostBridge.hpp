#ifndef TYE_CORE_EXECUTION_ASYNC_C_ABI_HOST_BRIDGE_HPP
#define TYE_CORE_EXECUTION_ASYNC_C_ABI_HOST_BRIDGE_HPP

// Internal bridge used by the ABI 13 C Command adapter. This header is never
// installed for runtime modules.

#include <ModuleManager/include/Interface/tye/module/RuntimeModuleCApi.h>
#include <Executor/include/coreOnly/tye/execution/AsyncTaskGroupTypes.hpp>

namespace tye {

class CommandRunContext;
class HostCommandPlacementGrant;
struct CommandCallbackEvidence final {
    CommandRunContext* Context = nullptr;
    const HostCommandPlacementGrant* Placement = nullptr;
    std::span<const AsyncAccessPartition> Accesses;
};
// Read-only evidence from the Executor's original invocation owner.
CommandCallbackEvidence CurrentCommandCallbackEvidence() noexcept;
// C ABI adapters close the original request owner when the actual module
// callback returns; retained physical roots/reentry still drain in Finish.
void CloseCommandCallbackRequests(CommandRunContext&) noexcept;

[[nodiscard]] TyeAbiAsyncWorkHostApi MakeCAbiAsyncCommandRunHost(
    CommandRunContext& context) noexcept;
[[nodiscard]] TyeAbiAsyncTaskGroupHostApi MakeCAbiAsyncTaskGroupCommandRunHost(
    CommandRunContext& context) noexcept;
[[nodiscard]] TyeAbiHostExtensionQueryApi MakeCAbiHostExtensionQuery(
    std::uint32_t scope,
    void* context,
    bool asyncAvailable) noexcept;
void FillCAbiAsyncExecutionScope(
    const CommandRunContext& context,
    TyeAbiExecutionIdentity& execution) noexcept;

}  // namespace tye

#endif  // TYE_CORE_EXECUTION_ASYNC_C_ABI_HOST_BRIDGE_HPP
