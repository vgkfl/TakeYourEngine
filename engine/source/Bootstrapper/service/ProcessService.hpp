#ifndef TYE_BOOTSTRAPPER_SERVICE_PROCESS_SERVICE_HPP
#define TYE_BOOTSTRAPPER_SERVICE_PROCESS_SERVICE_HPP

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>

#include <Bootstrapper/include/coreOnly/tye/bootstrapper/ProcessTypes.hpp>
#include <ModuleSdk/include/Support/tye/common/Result.hpp>

namespace tye::bootstrap {

namespace process_service_test { struct Access; }

class ProcessService final {
public:
    ProcessService();
    ~ProcessService();

    ProcessService(const ProcessService&) = delete;
    ProcessService& operator=(const ProcessService&) = delete;
    ProcessService(ProcessService&&) = delete;
    ProcessService& operator=(ProcessService&&) = delete;

    Result<void> SetTyeExecutable(const std::filesystem::path& executable);

    Result<ProcessHandle> Launch(
        ProcessLaunchRequest request,
        bool restartOnExit);
    Result<std::uint64_t> LaunchDetached(ProcessLaunchRequest request);
    Result<ProcessLaunchRequest> MakeTyeRequest(
        TyeProcessLaunchRequest request) const;

    Result<ProcessSnapshot> Query(ProcessHandle handle) const;
    Result<std::optional<ProcessSnapshot>> Wait(
        ProcessHandle handle,
        std::optional<std::chrono::milliseconds> timeout);
    Result<ProcessSnapshot> Stop(ProcessHandle handle);
    Result<void> Release(ProcessHandle handle);

private:
    friend struct process_service_test::Access;
    class Impl;
    std::unique_ptr<Impl> _impl;
};

}  // namespace tye::bootstrap

#endif  // TYE_BOOTSTRAPPER_SERVICE_PROCESS_SERVICE_HPP
