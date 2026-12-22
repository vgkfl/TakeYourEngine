#ifndef TYE_BOOTSTRAPPER_CONTROL_BOOTSTRAPPER_HPP
#define TYE_BOOTSTRAPPER_CONTROL_BOOTSTRAPPER_HPP

// Internal kernel contract. This header is never installed for modules.

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include <Bootstrapper/include/coreOnly/tye/bootstrapper/ProcessTypes.hpp>
#include <ModuleSdk/include/Support/tye/common/Result.hpp>

namespace tye::bootstrap {

class ProcessService;

struct BootstrapReport final {
    std::string MethodId;
    std::string BuildId;
};

class Bootstrapper final {
public:
    static constexpr const char* TyeStableTypeName =
        "tye.core.bootstrapper.control";

    Bootstrapper();
    ~Bootstrapper();

    Bootstrapper(const Bootstrapper&) = delete;
    Bootstrapper& operator=(const Bootstrapper&) = delete;
    Bootstrapper(Bootstrapper&&) = delete;
    Bootstrapper& operator=(Bootstrapper&&) = delete;

    Result<BootstrapReport> Start(int argumentCount, char* arguments[]);

    Result<ProcessHandle> LaunchProcess(ProcessLaunchRequest request);
    Result<ProcessHandle> LaunchRestartingProcess(
        ProcessLaunchRequest request);
    Result<std::uint64_t> LaunchDetachedProcess(
        ProcessLaunchRequest request);

    Result<ProcessHandle> LaunchTyeProcess(TyeProcessLaunchRequest request);
    Result<ProcessHandle> LaunchRestartingTyeProcess(
        TyeProcessLaunchRequest request);
    Result<std::uint64_t> LaunchDetachedTyeProcess(
        TyeProcessLaunchRequest request);

    Result<ProcessSnapshot> QueryProcess(ProcessHandle handle) const;
    Result<std::optional<ProcessSnapshot>> WaitProcess(
        ProcessHandle handle,
        std::optional<std::chrono::milliseconds> timeout = std::nullopt);
    Result<ProcessSnapshot> StopProcess(ProcessHandle handle);
    Result<void> ReleaseProcess(ProcessHandle handle);

private:
    std::atomic_bool _startAttempted = false;
    std::unique_ptr<ProcessService> _processes;
};

}  // namespace tye::bootstrap

#endif  // TYE_BOOTSTRAPPER_CONTROL_BOOTSTRAPPER_HPP
