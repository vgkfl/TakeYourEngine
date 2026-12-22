#ifndef TYE_BOOTSTRAPPER_CORE_PROCESS_TYPES_HPP
#define TYE_BOOTSTRAPPER_CORE_PROCESS_TYPES_HPP

// Internal kernel contract. This header is never installed for modules.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <ModuleSdk/include/Support/tye/common/Handle.hpp>
#include <ModuleSdk/include/Support/tye/common/Result.hpp>

namespace tye::bootstrap {

struct ProcessTag;
using ProcessHandle = Handle<ProcessTag>;

struct ProcessLaunchRequest final {
    std::filesystem::path Executable;
    std::vector<std::string> Arguments;
    std::optional<std::filesystem::path> WorkingDirectory;
    // Child-only overrides; the parent environment is never mutated.
    std::vector<std::pair<std::string, std::string>> EnvironmentOverrides;
    // Managed launches may capture a bounded combined stdout/stderr stream.
    // Zero preserves inherited streams.
    std::size_t CaptureOutputBytes = 0;
    // Detached launch only. The caller holds this descriptor through exec.
    int InheritedDescriptor = -1;
};

struct TyeProcessLaunchRequest final {
    // Empty selects the child Host's configured default StartMethod.
    std::filesystem::path StartMethod;
    std::vector<std::string> Arguments;
    std::optional<std::filesystem::path> WorkingDirectory;
    std::vector<std::pair<std::string, std::string>> EnvironmentOverrides;
};

enum class ProcessState : std::uint8_t {
    Running,
    RestartBackoff,
    Exited,
    Stopped,
};

struct ProcessSnapshot final {
    ProcessHandle Handle;
    std::uint64_t CurrentProcessId = 0;
    ProcessState State = ProcessState::Exited;
    std::uint64_t SuccessfulLaunches = 0;
    std::uint64_t RestartCount = 0;
    std::optional<std::int32_t> ExitCode;
    std::optional<std::int32_t> TerminationSignal;
    std::optional<Error> LastLaunchError;
    std::string CapturedOutput;
    bool OutputTruncated = false;
};

[[nodiscard]] constexpr bool IsTerminal(ProcessState state) noexcept {
    return state == ProcessState::Exited || state == ProcessState::Stopped;
}

}  // namespace tye::bootstrap

#endif  // TYE_BOOTSTRAPPER_CORE_PROCESS_TYPES_HPP
