#include <Bootstrapper/include/coreOnly/tye/bootstrapper/Bootstrapper.hpp>

#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <Bootstrapper/include/coreOnly/tye/bootstrapper/StartMethodApi.hpp>
#include "../service/ProcessService.hpp"
#include "../service/StartMethodLibrary.hpp"

namespace tye::bootstrap {
namespace {

#ifndef TYE_DEFAULT_START_METHOD_FILENAME
#define TYE_DEFAULT_START_METHOD_FILENAME ""
#endif

struct StartSelection final {
    std::filesystem::path Library;
    std::vector<std::string> Arguments;
};

Result<std::filesystem::path> NormalizeExecutable(
    const char* executableArgument) {
    if (executableArgument == nullptr || executableArgument[0] == '\0') {
        return Result<std::filesystem::path>::Failure(
            "bootstrap.executable_path_invalid",
            "Bootstrapper requires a non-empty executable path.");
    }

    std::error_code error;
    auto executable = std::filesystem::absolute(executableArgument, error);
    if (error) {
        return Result<std::filesystem::path>::Failure(
            "bootstrap.executable_path_invalid",
            "The executable path could not be resolved: " + error.message());
    }
    executable = std::filesystem::canonical(executable, error);
    if (error || !std::filesystem::is_regular_file(executable, error)) {
        return Result<std::filesystem::path>::Failure(
            "bootstrap.executable_path_invalid",
            "The executable path does not name an existing file.");
    }
    return Result<std::filesystem::path>::Success(std::move(executable));
}

Result<std::filesystem::path> NormalizeStartMethod(
    const std::filesystem::path& path) {
    if (path.empty()) {
        return Result<std::filesystem::path>::Failure(
            "bootstrap.start_method_path_invalid",
            "The start-method path is empty.");
    }

    std::error_code error;
    auto resolved = std::filesystem::absolute(path, error);
    if (!error) {
        resolved = std::filesystem::canonical(resolved, error);
    }
    if (error || !std::filesystem::is_regular_file(resolved, error)) {
        return Result<std::filesystem::path>::Failure(
            "bootstrap.start_method_path_invalid",
            "The start-method path does not name an existing dynamic-library file: " +
                path.string());
    }
    return Result<std::filesystem::path>::Success(std::move(resolved));
}

Result<std::filesystem::path> ResolveDefaultStartMethod(
    const std::filesystem::path& executable) {
    if (TYE_DEFAULT_START_METHOD_FILENAME[0] == '\0') {
        return Result<std::filesystem::path>::Failure(
            "bootstrap.default_start_method_unconfigured",
            "The default start-method library filename is not configured.");
    }
    return NormalizeStartMethod(
        executable.parent_path() /
        "start_methods" /
        TYE_DEFAULT_START_METHOD_FILENAME);
}

Result<StartSelection> SelectStartMethod(
    const std::filesystem::path& executable,
    int argumentCount,
    char* arguments[]) {
    StartSelection selection;
    selection.Arguments.reserve(static_cast<std::size_t>(argumentCount));
    selection.Arguments.push_back(executable.string());

    std::optional<std::filesystem::path> replacement;
    for (int index = 1; index < argumentCount; ++index) {
        if (arguments[index] == nullptr) {
            return Result<StartSelection>::Failure(
                "bootstrap.arguments_invalid",
                "Bootstrapper received a null argument.");
        }
        if (std::string(arguments[index]) != "--start-method") {
            selection.Arguments.emplace_back(arguments[index]);
            continue;
        }
        if (replacement.has_value()) {
            return Result<StartSelection>::Failure(
                "bootstrap.start_method_option_duplicate",
                "--start-method may be specified only once.");
        }
        if (index + 1 >= argumentCount || arguments[index + 1] == nullptr ||
            arguments[index + 1][0] == '\0') {
            return Result<StartSelection>::Failure(
                "bootstrap.start_method_path_missing",
                "--start-method requires a dynamic-library path.");
        }
        replacement.emplace(arguments[++index]);
    }

    auto resolved = replacement.has_value()
                        ? NormalizeStartMethod(*replacement)
                        : ResolveDefaultStartMethod(executable);
    if (!resolved) {
        return Result<StartSelection>::Failure(resolved.GetError());
    }
    selection.Library = std::move(resolved).Value();
    return Result<StartSelection>::Success(std::move(selection));
}

}  // namespace

Bootstrapper::Bootstrapper()
    : _processes(std::make_unique<ProcessService>()) {}

Bootstrapper::~Bootstrapper() = default;

Result<BootstrapReport> Bootstrapper::Start(
    int argumentCount,
    char* arguments[]) {
    if (_startAttempted.exchange(true)) {
        return Result<BootstrapReport>::Failure(
            "bootstrap.start_already_attempted",
            "Each Bootstrapper instance may attempt startup exactly once.");
    }
    if (argumentCount <= 0 || arguments == nullptr) {
        return Result<BootstrapReport>::Failure(
            "bootstrap.arguments_invalid",
            "Bootstrapper requires the executable argument.");
    }

    auto executable = NormalizeExecutable(arguments[0]);
    if (!executable) {
        return Result<BootstrapReport>::Failure(executable.GetError());
    }
    auto processExecutable = _processes->SetTyeExecutable(executable.Value());
    if (!processExecutable) {
        return Result<BootstrapReport>::Failure(processExecutable.GetError());
    }

    auto selected = SelectStartMethod(
        executable.Value(), argumentCount, arguments);
    if (!selected) {
        return Result<BootstrapReport>::Failure(selected.GetError());
    }
    auto selection = std::move(selected).Value();

    auto loaded = StartMethodLibrary::Load(selection.Library);
    if (!loaded) {
        return Result<BootstrapReport>::Failure(loaded.GetError());
    }
    auto method = std::move(loaded).Value();

    std::vector<const char*> nativeArguments;
    nativeArguments.reserve(selection.Arguments.size());
    for (const auto& argument : selection.Arguments) {
        nativeArguments.push_back(argument.c_str());
    }
    const StartMethodRequest request{
        sizeof(StartMethodRequest),
        StartMethodRequestVersion,
        this,
        selection.Arguments.front().c_str(),
        static_cast<std::int32_t>(nativeArguments.size()),
        nativeArguments.data(),
        {},
        {},
        {},
        {},
    };
    auto executed = method.Execute(request);
    const bool externallyBlocked = !executed &&
        (executed.GetError().Code() == "async.retirement_blocked" ||
         executed.GetError().Code() == "runtime.host_root_retained");
    auto retired = method.JoinRetainedRoots(
        std::chrono::steady_clock::now() +
        (externallyBlocked ? std::chrono::steady_clock::duration::zero()
                           : std::chrono::seconds(5)));
    if (!executed) {
        if (externallyBlocked || !retired) {
            // A non-cooperative async callback may still execute code from the
            // start-method DSO. Keep that mapping resident as the Host's
            // explicit safety isolation policy; process teardown reclaims it.
            // runtime.host_root_retained uses the bounded retained-root
            // registry and carries its own reclaimable DSO lifetime lease.
            method.RetainCodeUntilProcessExit();
        }
        if (!retired && !externallyBlocked) {
            return Result<BootstrapReport>::Failure(
                retired.GetError().Code(),
                "StartMethod failed with " + std::string(executed.GetError().Code()) + ": " +
                    std::string(executed.GetError().Message()) + "; " + std::string(retired.GetError().Message()));
        }
        return Result<BootstrapReport>::Failure(executed.GetError());
    }
    if (!retired) {
        method.RetainCodeUntilProcessExit();
        return Result<BootstrapReport>::Failure(retired.GetError());
    }

    return Result<BootstrapReport>::Success(BootstrapReport{
        method.MethodId(),
        method.BuildId(),
    });
}

Result<ProcessHandle> Bootstrapper::LaunchProcess(
    ProcessLaunchRequest request) {
    return _processes->Launch(std::move(request), false);
}

Result<ProcessHandle> Bootstrapper::LaunchRestartingProcess(
    ProcessLaunchRequest request) {
    return _processes->Launch(std::move(request), true);
}

Result<std::uint64_t> Bootstrapper::LaunchDetachedProcess(
    ProcessLaunchRequest request) {
    return _processes->LaunchDetached(std::move(request));
}

Result<ProcessHandle> Bootstrapper::LaunchTyeProcess(
    TyeProcessLaunchRequest request) {
    auto processRequest = _processes->MakeTyeRequest(std::move(request));
    if (!processRequest) {
        return Result<ProcessHandle>::Failure(processRequest.GetError());
    }
    return LaunchProcess(std::move(processRequest).Value());
}

Result<ProcessHandle> Bootstrapper::LaunchRestartingTyeProcess(
    TyeProcessLaunchRequest request) {
    auto processRequest = _processes->MakeTyeRequest(std::move(request));
    if (!processRequest) {
        return Result<ProcessHandle>::Failure(processRequest.GetError());
    }
    return LaunchRestartingProcess(std::move(processRequest).Value());
}

Result<std::uint64_t> Bootstrapper::LaunchDetachedTyeProcess(
    TyeProcessLaunchRequest request) {
    auto processRequest = _processes->MakeTyeRequest(std::move(request));
    if (!processRequest) {
        return Result<std::uint64_t>::Failure(processRequest.GetError());
    }
    return LaunchDetachedProcess(std::move(processRequest).Value());
}

Result<ProcessSnapshot> Bootstrapper::QueryProcess(
    ProcessHandle handle) const {
    return _processes->Query(handle);
}

Result<std::optional<ProcessSnapshot>> Bootstrapper::WaitProcess(
    ProcessHandle handle,
    std::optional<std::chrono::milliseconds> timeout) {
    return _processes->Wait(handle, timeout);
}

Result<ProcessSnapshot> Bootstrapper::StopProcess(ProcessHandle handle) {
    return _processes->Stop(handle);
}

Result<void> Bootstrapper::ReleaseProcess(ProcessHandle handle) {
    return _processes->Release(handle);
}

}  // namespace tye::bootstrap
