#ifndef TYE_BOOTSTRAPPER_SERVICE_START_METHOD_LIBRARY_HPP
#define TYE_BOOTSTRAPPER_SERVICE_START_METHOD_LIBRARY_HPP

#include <chrono>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include <Bootstrapper/include/coreOnly/tye/bootstrapper/StartMethodApi.hpp>
#include "DynamicLibrary.hpp"
#include <ModuleSdk/include/Support/tye/common/Result.hpp>

namespace tye::bootstrap {

class RetainedHostRootSession;

class StartMethodLibrary final {
public:
    ~StartMethodLibrary();

    StartMethodLibrary(StartMethodLibrary&& other) noexcept;
    StartMethodLibrary& operator=(StartMethodLibrary&& other) noexcept;

    StartMethodLibrary(const StartMethodLibrary&) = delete;
    StartMethodLibrary& operator=(const StartMethodLibrary&) = delete;

    static Result<StartMethodLibrary> Load(
        const std::filesystem::path& path);

    Result<void> Execute(const StartMethodRequest& request);
    Result<void> ExecuteWithLocationAssemblyForTesting(
        const StartMethodRequest& request,
        HostLocationAssemblyServices assembly);
    Result<void> JoinRetainedRoots(
        std::chrono::steady_clock::time_point deadline) noexcept;
    void RetainCodeUntilProcessExit() noexcept;

    [[nodiscard]] const std::string& MethodId() const noexcept {
        return _methodId;
    }
    [[nodiscard]] const std::string& BuildId() const noexcept {
        return _buildId;
    }

private:
    StartMethodLibrary(
        DynamicLibrary library,
        IStartMethod* interface) noexcept
        : _library(std::move(library)),
          _interface(interface) {}

    void Reset() noexcept;

    DynamicLibrary _library;
    IStartMethod* _interface = nullptr;
    std::string _methodId;
    std::string _buildId;
    std::vector<std::shared_ptr<RetainedHostRootSession>> _retirementSessions;
};

}  // namespace tye::bootstrap

#endif  // TYE_BOOTSTRAPPER_SERVICE_START_METHOD_LIBRARY_HPP
