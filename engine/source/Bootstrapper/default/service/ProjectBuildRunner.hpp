#ifndef TYE_BOOTSTRAPPER_PROJECT_BUILD_RUNNER_HPP
#define TYE_BOOTSTRAPPER_PROJECT_BUILD_RUNNER_HPP

#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
#if defined(__APPLE__)
#include <sys/clonefile.h>
#endif

#include <Bootstrapper/include/coreOnly/tye/bootstrapper/ProcessTypes.hpp>
#include <ModuleSdk/include/Support/tye/common/PathContract.hpp>

#include "../../service/ProcessService.hpp"
#include "ProjectSession.hpp"

namespace tye::service {

struct ProjectBuildToolchain final {
    std::filesystem::path Compiler;
    std::vector<std::filesystem::path> HostIncludeRoots;
    std::filesystem::path CMake;
};

// Host-owned manual build operation. ProjectManager owns request state while
// ProcessService alone owns spawn, cancellation and child reaping.
class ProjectBuildRunner final {
    template <class Operation>
    auto WithProjectLock(Operation&& operation) const {
        if (_projectMutex != nullptr) {
            std::lock_guard lock(*_projectMutex);
            return operation();
        }
        return operation();
    }

public:
    ProjectBuildRunner(
        ProjectSession& project,
        bootstrap::ProcessService& processes,
        ProjectBuildToolchain toolchain,
        std::mutex* projectMutex = nullptr)
        : _project(project),
          _processes(processes),
          _toolchain(std::move(toolchain)),
          _projectMutex(projectMutex) {}

    ProjectBuildRunner(const ProjectBuildRunner&) = delete;
    ProjectBuildRunner& operator=(const ProjectBuildRunner&) = delete;

    ~ProjectBuildRunner() {
        if (!Close() && (_active.has_value() || _unlaunched.has_value()))
            std::terminate();
    }

    Result<project::abi::ProjectBuildHandle> Start(
        std::string_view description = {}) {
        std::lock_guard lock(_mutex);
        if (_active.has_value() || _unlaunched.has_value()) {
            return Result<project::abi::ProjectBuildHandle>::Failure(
                "project.build_active", "A project build is already running.");
        }
        if (_toolchain.Compiler.empty()) {
            return Result<project::abi::ProjectBuildHandle>::Failure(
                "project.build_compiler_missing",
                "The Host has no configured C++ compiler.");
        }
        auto recovered = WithProjectLock([&] {
            return _project.RecoverPreparedBuild();
        });
        if (!recovered) return Result<project::abi::ProjectBuildHandle>::Failure(
            "project.build_cleanup_failed", recovered.GetError().Message());
        auto prepared = WithProjectLock([&] {
            return _project.PrepareBuild(description);
        });
        if (!prepared) {
            return Result<project::abi::ProjectBuildHandle>::Failure(prepared.GetError());
        }
        const auto handle = prepared.Value().Handle;
        bool running = false;
        try {
            auto plan = std::move(prepared).Value();
            auto request = MakeProcessRequest(plan);
            if (!request) {
                return AbandonBeforeSpawn(handle, false, request.GetError());
            }
            auto marked = WithProjectLock([&] {
                return _project.MarkBuildRunning(handle);
            });
            if (!marked) {
                return AbandonBeforeSpawn(handle, false, marked.GetError());
            }
            running = true;
            auto launched = _processes.Launch(std::move(request).Value(), false);
            if (!launched) {
                return AbandonBeforeSpawn(handle, true, launched.GetError());
            }
            _active = Active{handle, launched.Value(), std::move(plan)};
            return Result<project::abi::ProjectBuildHandle>::Success(handle);
        } catch (const std::exception& error) {
            return AbandonBeforeSpawn(handle, running,
                Error{"project.build_launch_failed", error.what()});
        } catch (...) {
            return AbandonBeforeSpawn(handle, running,
                Error{"project.build_launch_failed",
                    "The compiler launch failed unexpectedly."});
        }
    }

    Result<ProjectBuildSnapshot> Poll(
        project::abi::ProjectBuildHandle handle) {
        std::lock_guard lock(_mutex);
        if (!_active.has_value() || _active->Build.Value != handle.Value) {
            return WithProjectLock([&] { return _project.QueryBuild(handle); });
        }
        auto process = _processes.Query(_active->Process);
        if (!process) {
            return Result<ProjectBuildSnapshot>::Failure(process.GetError());
        }
        auto status = WithProjectLock([&] { return _project.QueryBuild(handle); });
        if (!status && status.GetError().Code() ==
                "project.build_artifact_invalid") {
            auto statusOnly = WithProjectLock([&] {
                return _project.QueryBuildWithoutArtifact(handle);
            });
            if (statusOnly) {
                auto snapshot = std::move(statusOnly).Value();
                snapshot.DiagnosticCode = "project.build_artifact_invalid";
                snapshot.DiagnosticMessage = status.GetError().Message();
                status = Result<ProjectBuildSnapshot>::Success(
                    std::move(snapshot));
            }
        }
        if (status && status.Value().Phase ==
            project::abi::ProjectBuildPhase::CancelRequested) {
            auto stopped = _processes.Stop(_active->Process);
            if (!stopped) {
                return Result<ProjectBuildSnapshot>::Failure(stopped.GetError());
            }
            return Finish(stopped.Value(), true);
        }
        if (!bootstrap::IsTerminal(process.Value().State)) return status;
        return Finish(process.Value(), false);
    }

    Result<ProjectBuildSnapshot> Cancel(
        project::abi::ProjectBuildHandle handle) {
        std::lock_guard lock(_mutex);
        auto cancelled = WithProjectLock([&] {
            return _project.CancelBuild(handle);
        });
        if (!cancelled) {
            return Result<ProjectBuildSnapshot>::Failure(cancelled.GetError());
        }
        if (!_active.has_value() || _active->Build.Value != handle.Value) {
            return WithProjectLock([&] { return _project.QueryBuild(handle); });
        }
        auto stopped = _processes.Stop(_active->Process);
        if (!stopped) {
            return Result<ProjectBuildSnapshot>::Failure(stopped.GetError());
        }
        return Finish(stopped.Value(), true);
    }

    Result<void> Close() {
        std::lock_guard lock(_mutex);
        if (_unlaunched.has_value()) {
            auto recovered = RecoverUnlaunched();
            if (!recovered) return recovered;
        }
        if (!_active.has_value()) return WithProjectLock([&] {
            return _project.RecoverPreparedBuild();
        });
        const auto handle = _active->Build;
        auto cancelled = WithProjectLock([&] {
            return _project.CancelBuild(handle);
        });
        if (!cancelled) return cancelled;
        auto stopped = _processes.Stop(_active->Process);
        if (!stopped) {
            return Result<void>::Failure(stopped.GetError());
        }
        auto finished = Finish(stopped.Value(), true);
        if (!finished) {
            return Result<void>::Failure(finished.GetError());
        }
        return WithProjectLock([&] {
            return _project.RecoverPreparedBuild();
        });
    }

private:
    Result<void> RecoverUnlaunched() {
        const auto handle = *_unlaunched;
        auto status = WithProjectLock([&] {
            return _project.QueryBuildWithoutArtifact(handle);
        });
        if (!status) return Result<void>::Failure(status.GetError());
        using Phase = project::abi::ProjectBuildPhase;
        const auto phase = status.Value().Phase;
        if (phase == Phase::Prepared) {
            auto cancelled = WithProjectLock([&] {
                return _project.CancelBuild(handle);
            });
            if (!cancelled) return cancelled;
        } else if (phase == Phase::Running ||
                   phase == Phase::CancelRequested) {
            auto reported = WithProjectLock([&] {
                return _project.ReportBuildResult(handle,
                    phase == Phase::CancelRequested
                        ? project::abi::ProjectBuildCompletion::Cancelled
                        : project::abi::ProjectBuildCompletion::Failed,
                    std::nullopt, "project.build_launch_failed",
                    "The compiler did not start.");
            });
            if (!reported) return reported;
        }
        auto released = WithProjectLock([&] {
            return _project.ReleaseBuild(handle);
        });
        if (!released) return released;
        _unlaunched.reset();
        return Result<void>::Success();
    }

    Result<project::abi::ProjectBuildHandle> AbandonBeforeSpawn(
        project::abi::ProjectBuildHandle handle,
        bool running,
        const Error& cause) {
        Result<void> completed = WithProjectLock([&] {
            return running
                ? _project.ReportBuildResult(handle,
                      project::abi::ProjectBuildCompletion::Failed,
                      std::nullopt, cause.Code(), cause.Message())
                : _project.CancelBuild(handle);
        });
        if (!completed && running) {
            auto cancelled = WithProjectLock([&] {
                return _project.CancelBuild(handle);
            });
            if (cancelled) {
                completed = WithProjectLock([&] {
                    return _project.ReportBuildResult(handle,
                        project::abi::ProjectBuildCompletion::Cancelled,
                        std::nullopt, cause.Code(), cause.Message());
                });
            }
        }
        if (!completed) {
            _unlaunched = handle;
            return Result<project::abi::ProjectBuildHandle>::Failure(
                "project.build_cleanup_failed",
                "The compiler did not start, but its build request could not "
                "be completed: " + std::string(completed.GetError().Message()));
        }
        auto released = WithProjectLock([&] {
            return _project.ReleaseBuild(handle);
        });
        if (!released) {
            _unlaunched = handle;
            return Result<project::abi::ProjectBuildHandle>::Failure(
                "project.build_cleanup_failed",
                "The compiler did not start, but its completed build request "
                "could not be released: " + std::string(released.GetError().Message()));
        }
        return Result<project::abi::ProjectBuildHandle>::Failure(cause);
    }

    struct Active final {
        project::abi::ProjectBuildHandle Build;
        bootstrap::ProcessHandle Process;
        ProjectBuildPlan Plan;
        bool Reported = false;
    };

    Result<bootstrap::ProcessLaunchRequest> MakeProcessRequest(
        const ProjectBuildPlan& plan) const {
        const auto root = WithProjectLock(
            [&] { return _project.Current().Project.ProjectRoot; });
        auto directory = project::ValidateExistingPathWithinRoot(
            root, plan.CandidateDirectory);
        auto output = project::ValidateCreatablePathWithinRoot(
            root, plan.OutputArtifact);
        if (!directory || !output ||
            directory.Value() != plan.CandidateDirectory ||
            output.Value().parent_path() != directory.Value()) {
            return Result<bootstrap::ProcessLaunchRequest>::Failure(
                "project.build_plan_invalid",
                "The candidate directory or artifact changed before launch.");
        }
        bootstrap::ProcessLaunchRequest request;
        request.Executable = _toolchain.Compiler;
        request.WorkingDirectory = directory.Value();
        request.CaptureOutputBytes = 64 * 1024;
        if (!plan.CmakeDirectory.empty()) {
            if (_toolchain.CMake.empty())
                return Result<bootstrap::ProcessLaunchRequest>::Failure(
                    "project.build_cmake_missing", "The Host has no configured local CMake.");
            auto build = project::ValidateExistingPathWithinRoot(root, plan.CmakeDirectory);
            if (!build || build.Value() != plan.CmakeDirectory)
                return Result<bootstrap::ProcessLaunchRequest>::Failure(
                    "project.build_path_invalid", "The project build directory changed.");
            std::ifstream cache(build.Value() / "CMakeCache.txt");
            std::string line;
            bool ownsProject = false;
            constexpr std::string_view prefix = "CMAKE_HOME_DIRECTORY:INTERNAL=";
            while (std::getline(cache, line))
                if (line.starts_with(prefix)) {
                    std::error_code error;
                    ownsProject = std::filesystem::equivalent(line.substr(prefix.size()), root, error) && !error;
                }
            if (!ownsProject)
                return Result<bootstrap::ProcessLaunchRequest>::Failure(
                    "project.build_cache_invalid", "CMake must be configured for this project, independently of the engine.");
            request.Executable = _toolchain.CMake;
            request.Arguments = {"--build", build.Value().string(), "--target",
                plan.CmakeTarget, "--parallel", "6"};
            return Result<bootstrap::ProcessLaunchRequest>::Success(std::move(request));
        }
        request.Arguments = {"-std=c++20", "-dynamiclib", "-o",
            output.Value().string()};
        for (const auto& include : _toolchain.HostIncludeRoots) {
            std::error_code error;
            const auto canonical = std::filesystem::canonical(include, error);
            if (error || !std::filesystem::is_directory(canonical, error)) {
                return Result<bootstrap::ProcessLaunchRequest>::Failure(
                    "project.build_host_include_invalid",
                    "A Host-owned SDK include root is unavailable.");
            }
            request.Arguments.push_back("-I" + canonical.string());
        }
        for (const auto& include : plan.IncludeRoots) {
            auto validated = project::ValidateExistingPathWithinRoot(root, include);
            if (!validated || !std::filesystem::is_directory(validated.Value())) {
                return Result<bootstrap::ProcessLaunchRequest>::Failure(
                    "project.build_include_invalid",
                    "A project include root changed before launch.");
            }
            request.Arguments.push_back("-I" + validated.Value().string());
        }
        for (const auto& source : plan.Sources) {
            auto validated = project::ValidateExistingPathWithinRoot(root, source);
            if (!validated || !std::filesystem::is_regular_file(validated.Value())) {
                return Result<bootstrap::ProcessLaunchRequest>::Failure(
                    "project.build_source_invalid",
                    "A project source changed before launch.");
            }
            request.Arguments.push_back(validated.Value().string());
        }
        return Result<bootstrap::ProcessLaunchRequest>::Success(
            std::move(request));
    }

    Result<ProjectBuildSnapshot> Finish(
        const bootstrap::ProcessSnapshot& process,
        bool cancelled) {
        if (!_active.has_value() || !bootstrap::IsTerminal(process.State)) {
            return Result<ProjectBuildSnapshot>::Failure(
                "project.build_process_active",
                "The compiler must exit before its result is reported.");
        }
        const auto handle = _active->Build;
        auto succeeded = !cancelled && process.ExitCode == 0 &&
            !process.LastLaunchError.has_value();
        std::string collectionError;
        if (succeeded && !_active->Plan.CmakeDirectory.empty() && !_active->Reported) {
            try {
                const auto root = WithProjectLock([&] { return _project.Current().Project.ProjectRoot; });
                const auto& plan = _active->Plan;
                for (const auto& path : {plan.CmakeDirectory, plan.CandidateDirectory}) {
                    auto checked = project::ValidateExistingPathWithinRoot(root, path);
                    if (!checked || checked.Value() != path)
                        throw std::runtime_error("A project build directory changed before collection.");
                }
                const auto collect = [&](const std::filesystem::path& source,
                                         const std::filesystem::path& destination) {
                    auto checked = project::ValidateExistingPathWithinRoot(root, source);
                    if (!checked || checked.Value() != source ||
                        std::filesystem::is_symlink(source) || !std::filesystem::is_regular_file(source) ||
                        !project::ValidateCreatablePathWithinRoot(root, destination))
                        throw std::runtime_error("A CMake artifact changed before collection.");
                    // APFS clones preserve the owned candidate when a later
                    // CMake build rewrites its output, without copying all bytes.
#if defined(__APPLE__)
                    if (::clonefile(source.c_str(), destination.c_str(), CLONE_NOFOLLOW) == 0) return;
#endif
                    std::filesystem::copy_file(source, destination,
                        std::filesystem::copy_options::overwrite_existing);
                };
                collect(plan.CmakeArtifact, plan.OutputArtifact);
                const auto sidecar = plan.CmakeArtifact.string() + ".manifest.json";
                if (std::filesystem::exists(sidecar))
                    collect(sidecar, plan.OutputArtifact.string() + ".manifest.json");
            } catch (const std::exception& error) {
                succeeded = false;
                collectionError = error.what();
            }
        }
        auto completion = cancelled
            ? project::abi::ProjectBuildCompletion::Cancelled
            : succeeded ? project::abi::ProjectBuildCompletion::Succeeded
                        : project::abi::ProjectBuildCompletion::Failed;
        std::string diagnosticCode = cancelled
            ? "project.build_cancelled"
            : succeeded ? "project.build_succeeded"
                        : "project.build_compiler_failed";
        if (process.LastLaunchError.has_value()) {
            diagnosticCode = process.LastLaunchError->Code();
        }
        std::string diagnostic = process.CapturedOutput;
        if (!collectionError.empty()) diagnostic += "\n" + collectionError;
        if (process.OutputTruncated) diagnostic += "\n[output truncated]";
        if (diagnostic.size() > 65536) diagnostic.resize(65536);
        if (!_active->Reported) {
            auto reported = WithProjectLock([&] {
                return _project.ReportBuildResult(handle, completion,
                    process.ExitCode, diagnosticCode, diagnostic);
            });
            if (!reported && succeeded) {
                diagnosticCode = reported.GetError().Code();
                diagnostic = reported.GetError().Message();
                reported = WithProjectLock([&] {
                    return _project.ReportBuildResult(handle,
                        project::abi::ProjectBuildCompletion::Failed,
                        process.ExitCode, diagnosticCode, diagnostic);
                });
            }
            if (!reported) {
                return Result<ProjectBuildSnapshot>::Failure(reported.GetError());
            }
            _active->Reported = true;
        }
        auto released = _processes.Release(_active->Process);
        if (!released) {
            return Result<ProjectBuildSnapshot>::Failure(released.GetError());
        }
        _active.reset();
        auto finalStatus = WithProjectLock([&] {
            return _project.QueryBuild(handle);
        });
        if (!finalStatus && finalStatus.GetError().Code() ==
                "project.build_artifact_invalid") {
            auto statusOnly = WithProjectLock([&] {
                return _project.QueryBuildWithoutArtifact(handle);
            });
            if (statusOnly) {
                auto snapshot = std::move(statusOnly).Value();
                snapshot.DiagnosticCode = "project.build_artifact_invalid";
                snapshot.DiagnosticMessage = finalStatus.GetError().Message();
                finalStatus = Result<ProjectBuildSnapshot>::Success(
                    std::move(snapshot));
            }
        }
        if (finalStatus) return finalStatus;
        // ReportBuildResult already made this record terminal. Preserve that
        // proof so a changed artifact path cannot prevent its release.
        ProjectBuildSnapshot fallback;
        fallback.Phase = completion == project::abi::ProjectBuildCompletion::Succeeded
            ? project::abi::ProjectBuildPhase::Succeeded
            : completion == project::abi::ProjectBuildCompletion::Cancelled
                ? project::abi::ProjectBuildPhase::Cancelled
                : project::abi::ProjectBuildPhase::Failed;
        fallback.DiagnosticCode = finalStatus.GetError().Code();
        fallback.DiagnosticMessage = finalStatus.GetError().Message();
        fallback.ExitCode = process.ExitCode;
        return Result<ProjectBuildSnapshot>::Success(std::move(fallback));
    }

    ProjectSession& _project;
    bootstrap::ProcessService& _processes;
    ProjectBuildToolchain _toolchain;
    std::mutex* _projectMutex = nullptr;
    std::mutex _mutex;
    std::optional<Active> _active;
    std::optional<project::abi::ProjectBuildHandle> _unlaunched;
};

}  // namespace tye::service

#endif  // TYE_BOOTSTRAPPER_PROJECT_BUILD_RUNNER_HPP
