#ifndef TYE_BOOTSTRAPPER_SERVICE_RETAINED_HOST_ROOT_REGISTRY_HPP
#define TYE_BOOTSTRAPPER_SERVICE_RETAINED_HOST_ROOT_REGISTRY_HPP

#include <cstddef>
#include <chrono>
#include <memory>

#include <Bootstrapper/include/coreOnly/tye/bootstrapper/RetainedHostRootTestHooks.hpp>
#include <Bootstrapper/include/coreOnly/tye/bootstrapper/StartMethodApi.hpp>
#include <ModuleSdk/include/Support/tye/common/Result.hpp>

namespace tye::bootstrap {

class RetainedHostRootSession;

[[nodiscard]] std::shared_ptr<RetainedHostRootSession>
OpenRetainedHostRootSession() noexcept;
[[nodiscard]] HostRetainedRootServices RetainedHostRootServicesForSession(
    const std::shared_ptr<RetainedHostRootSession>& session) noexcept;
void SealRetainedHostRootSession(
    const std::shared_ptr<RetainedHostRootSession>& session) noexcept;
[[nodiscard]] bool RetainedHostRootSessionIdle(
    const std::shared_ptr<RetainedHostRootSession>& session) noexcept;
[[nodiscard]] Result<void> JoinRetainedHostRootSession(
    const std::shared_ptr<RetainedHostRootSession>& session,
    std::chrono::steady_clock::time_point deadline) noexcept;

[[nodiscard]] HostRetainedRootServices RetainedHostRootServicesForProcess()
    noexcept;
[[nodiscard]] RetainedHostRootSnapshot SnapshotRetainedHostRoots() noexcept;

}  // namespace tye::bootstrap

#endif  // TYE_BOOTSTRAPPER_SERVICE_RETAINED_HOST_ROOT_REGISTRY_HPP
