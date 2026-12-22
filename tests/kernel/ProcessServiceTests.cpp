#include <chrono>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>

#include <Bootstrapper/include/coreOnly/tye/bootstrapper/Bootstrapper.hpp>
#include <Bootstrapper/include/coreOnly/tye/bootstrapper/ProcessServiceTestHooks.hpp>
#include "Bootstrapper/service/ProcessService.hpp"

namespace {

using namespace std::chrono_literals;
using tye::bootstrap::Bootstrapper;
using tye::bootstrap::IsTerminal;
using tye::bootstrap::ProcessHandle;
using tye::bootstrap::ProcessLaunchRequest;
using tye::bootstrap::ProcessService;
using tye::bootstrap::ProcessState;
using tye::bootstrap::TyeProcessLaunchRequest;
namespace process_service_test = tye::bootstrap::process_service_test;

class TemporaryDirectory final {
public:
    TemporaryDirectory() {
        Path = std::filesystem::temp_directory_path() /
               ("tye_process_service_tests_" +
                std::to_string(static_cast<std::uint64_t>(::getpid())));
        std::error_code error;
        std::filesystem::remove_all(Path, error);
        std::filesystem::create_directories(Path);
    }

    ~TemporaryDirectory() {
        std::error_code error;
        std::filesystem::remove_all(Path, error);
    }

    std::filesystem::path Path;
};

[[noreturn]] void Fail(std::string_view message) {
    std::cerr << "process service test failed: " << message << '\n';
    std::exit(EXIT_FAILURE);
}

void Require(bool condition, std::string_view message) {
    if (!condition) {
        Fail(message);
    }
}

template <typename Predicate>
bool WaitUntil(Predicate&& predicate, std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) {
            return true;
        }
        std::this_thread::sleep_for(5ms);
    }
    return predicate();
}

std::string ReadFile(const std::filesystem::path& path) {
    std::ifstream input(path);
    std::ostringstream content;
    content << input.rdbuf();
    return content.str();
}

ProcessLaunchRequest ProbeRequest(
    const std::filesystem::path& probe,
    std::vector<std::string> arguments,
    std::optional<std::filesystem::path> workingDirectory = std::nullopt) {
    ProcessLaunchRequest request;
    request.Executable = probe;
    request.Arguments = std::move(arguments);
    request.WorkingDirectory = std::move(workingDirectory);
    return request;
}

void TestOneShot(
    const std::filesystem::path& probe,
    const TemporaryDirectory& temporary) {
    Bootstrapper bootstrapper;
    const auto workingDirectory = temporary.Path / "working";
    std::filesystem::create_directories(workingDirectory);
    const auto output = temporary.Path / "record.txt";

    auto launched = bootstrapper.LaunchProcess(ProbeRequest(
        probe,
        {"record", output.string(), "alpha", "two words", "--literal"},
        workingDirectory));
    Require(static_cast<bool>(launched), "one-shot launch was rejected");
    const ProcessHandle handle = launched.Value();
    Require(handle.IsValid(), "one-shot launch returned an invalid handle");

    auto waited = bootstrapper.WaitProcess(handle, 3s);
    Require(waited && waited.Value().has_value(),
            "one-shot process did not finish");
    const auto& snapshot = *waited.Value();
    Require(snapshot.State == ProcessState::Exited,
            "one-shot process did not enter Exited");
    Require(snapshot.ExitCode == 0,
            "one-shot process did not report exit code zero");
    Require(snapshot.SuccessfulLaunches == 1 && snapshot.RestartCount == 0,
            "one-shot process launch counters are invalid");
    Require(
        ReadFile(output) ==
            std::filesystem::canonical(workingDirectory).string() +
                "\nalpha\ntwo words\n--literal\n",
        "arguments or working directory changed across spawn");

    auto released = bootstrapper.ReleaseProcess(handle);
    Require(static_cast<bool>(released), "terminal process was not released");
    const auto stale = bootstrapper.QueryProcess(handle);
    Require(!stale &&
                stale.GetError().Code() == "bootstrap.process.invalid_handle",
            "released process handle remained active");
}

class ClosedStandardDescriptors final {
public:
    ClosedStandardDescriptors() {
        for (int descriptor = 0; descriptor != 3; ++descriptor) {
            _saved[descriptor] = ::fcntl(descriptor, F_DUPFD_CLOEXEC, 3);
            Require(_saved[descriptor] >= 0 || errno == EBADF,
                "could not save standard descriptors for capture regression");
        }
    }
    void Close(unsigned mask) noexcept {
        for (int descriptor = 0; descriptor != 3; ++descriptor)
            if (mask & (1u << descriptor)) ::close(descriptor);
    }
    ~ClosedStandardDescriptors() {
        for (int descriptor = 0; descriptor != 3; ++descriptor) {
            if (_saved[descriptor] < 0) ::close(descriptor);
            else {
                if (::dup2(_saved[descriptor], descriptor) < 0) std::abort();
                ::close(_saved[descriptor]);
            }
        }
    }
    ClosedStandardDescriptors(const ClosedStandardDescriptors&) = delete;
    ClosedStandardDescriptors& operator=(const ClosedStandardDescriptors&) = delete;
private:
    int _saved[3]{-1, -1, -1};
};

void TestClosedStandardCapture(
    const std::filesystem::path& probe,
    const TemporaryDirectory& temporary) {
    for (const unsigned mask : {3u, 6u, 7u}) {
        bool completed = false;
        bool released = false;
        std::string output;
        {
            ClosedStandardDescriptors closed;
            Bootstrapper bootstrapper;
            closed.Close(mask);
            auto request = ProbeRequest(probe, {"raw-output"});
            request.CaptureOutputBytes = 512;
            const auto launched = bootstrapper.LaunchProcess(std::move(request));
            if (launched) {
                const auto waited = bootstrapper.WaitProcess(launched.Value(), 3s);
                completed = waited && waited.Value() && waited.Value()->ExitCode == 0;
                if (waited && waited.Value()) output = waited.Value()->CapturedOutput;
                else static_cast<void>(bootstrapper.StopProcess(launched.Value()));
                released = bool(bootstrapper.ReleaseProcess(launched.Value()));
            }
        }
        Require(completed && released && output.find("raw-stdout\n") != std::string::npos &&
            output.find("raw-stderr\n") != std::string::npos,
            "closed standard descriptors lost a raw child output stream");
    }
    const auto twice = [](const std::string& output, std::string_view token) {
        const auto first = output.find(token);
        return first != std::string::npos &&
            output.find(token, first + token.size()) != std::string::npos;
    };
    bool restarted = false;
    bool stopped = false;
    bool released = false;
    {
        ClosedStandardDescriptors closed;
        Bootstrapper bootstrapper;
        closed.Close(7);
        auto request = ProbeRequest(probe, {"raw-output"});
        request.CaptureOutputBytes = 512;
        const auto launched = bootstrapper.LaunchRestartingProcess(std::move(request));
        if (launched) {
            restarted = WaitUntil([&] {
                const auto snapshot = bootstrapper.QueryProcess(launched.Value());
                return snapshot && snapshot.Value().SuccessfulLaunches >= 2 &&
                    twice(snapshot.Value().CapturedOutput, "raw-stdout\n") &&
                    twice(snapshot.Value().CapturedOutput, "raw-stderr\n");
            }, 3s);
            const auto result = bootstrapper.StopProcess(launched.Value());
            stopped = result && result.Value().State == ProcessState::Stopped;
            released = bool(bootstrapper.ReleaseProcess(launched.Value()));
        }
    }
    Require(restarted && stopped && released,
        "restarting capture lost raw output or ownership with closed standard descriptors");

    const auto marker = temporary.Path / "detached-closed-stdio.txt";
    bool detached = false;
    {
        ClosedStandardDescriptors closed;
        Bootstrapper bootstrapper;
        closed.Close(7);
        const auto launched = bootstrapper.LaunchDetachedProcess(
            ProbeRequest(probe, {"raw-output", marker.string()}));
        detached = launched && launched.Value() != 0;
    }
    Require(detached && WaitUntil([&] { return ReadFile(marker) == "raw-output-ok\n"; }, 3s),
        "detached handoff or /dev/null streams failed with closed standard descriptors");
}

void TestWaitStopAndRelease(const std::filesystem::path& probe) {
    Bootstrapper bootstrapper;
    auto launched = bootstrapper.LaunchProcess(
        ProbeRequest(probe, {"sleep", "5000"}));
    Require(static_cast<bool>(launched), "sleep process launch failed");
    const auto handle = launched.Value();

    const auto prematureRelease = bootstrapper.ReleaseProcess(handle);
    Require(!prematureRelease &&
                prematureRelease.GetError().Code() ==
                    "bootstrap.process.not_terminal",
            "running process could be released");
    auto timed = bootstrapper.WaitProcess(handle, 20ms);
    Require(timed && !timed.Value().has_value(),
            "WaitProcess did not report its timeout");

    auto stopped = bootstrapper.StopProcess(handle);
    Require(stopped && stopped.Value().State == ProcessState::Stopped,
            "StopProcess did not reach Stopped");
    Require(stopped.Value().TerminationSignal == SIGTERM,
            "StopProcess did not preserve the termination signal");
    Require(static_cast<bool>(bootstrapper.ReleaseProcess(handle)),
            "stopped process was not releasable");
}

void TestRestarting(const std::filesystem::path& probe) {
    Bootstrapper bootstrapper;
    auto launched = bootstrapper.LaunchRestartingProcess(
        ProbeRequest(probe, {"exit", "7", "30"}));
    Require(static_cast<bool>(launched), "restarting launch failed");
    const auto handle = launched.Value();
    std::set<std::uint64_t> processIds;
    bool observedBackoff = false;
    const auto startedAt = std::chrono::steady_clock::now();

    const auto restarted = WaitUntil([&] {
        const auto snapshot = bootstrapper.QueryProcess(handle);
        if (!snapshot) {
            return false;
        }
        observedBackoff = observedBackoff ||
                          snapshot.Value().State ==
                              ProcessState::RestartBackoff;
        if (snapshot.Value().CurrentProcessId != 0) {
            processIds.insert(snapshot.Value().CurrentProcessId);
        }
        return snapshot.Value().SuccessfulLaunches >= 3;
    }, 5s);
    Require(restarted, "process did not restart at least twice");
    Require(observedBackoff &&
                std::chrono::steady_clock::now() - startedAt >= 250ms,
            "automatic restart did not apply its bounded backoff");
    Require(processIds.size() >= 2,
            "automatic restart did not replace the native PID");

    auto stopped = bootstrapper.StopProcess(handle);
    Require(stopped && stopped.Value().State == ProcessState::Stopped,
            "restarting process did not stop");
    Require(stopped.Value().RestartCount >= 2,
            "restart counter did not record replacement launches");
    const auto launches = stopped.Value().SuccessfulLaunches;
    std::this_thread::sleep_for(250ms);
    auto afterStop = bootstrapper.QueryProcess(handle);
    Require(afterStop &&
                afterStop.Value().SuccessfulLaunches == launches &&
                afterStop.Value().Handle == handle,
            "stopped process restarted or changed its stable handle");
    Require(static_cast<bool>(bootstrapper.ReleaseProcess(handle)),
            "restarting process was not releasable after stop");
}

void TestManagedCapacityRejectsBeforeSpawn(
    const std::filesystem::path& probe,
    const TemporaryDirectory& temporary) {
    const auto baselineReserved =
        process_service_test::LateReaperReservedCount();
    process_service_test::SetManagedProcessLimit(1);
    Bootstrapper bootstrapper;
    auto first = bootstrapper.LaunchProcess(
        ProbeRequest(probe, {"sleep", "5000"}));
    Require(first.IsSuccess(),
            "bounded managed process slot did not admit its first process");

    const auto marker = temporary.Path / "capacity-rejected.txt";
    auto rejected = bootstrapper.LaunchProcess(
        ProbeRequest(probe, {"touch-delay", marker.string(), "100"}));
    Require(!rejected &&
                rejected.GetError().Code() ==
                    "bootstrap.process.capacity_exhausted",
            "managed capacity exhaustion did not reject before spawn");
    std::this_thread::sleep_for(200ms);
    Require(!std::filesystem::exists(marker),
            "capacity-rejected managed process reached module code");

    Require(bootstrapper.StopProcess(first.Value()).IsSuccess() &&
                bootstrapper.ReleaseProcess(first.Value()).IsSuccess(),
            "managed capacity owner did not stop and release");
    auto reused = bootstrapper.LaunchProcess(
        ProbeRequest(probe, {"exit", "0", "0"}));
    Require(reused && reused.Value().Index == first.Value().Index &&
                reused.Value().Generation != first.Value().Generation &&
                !bootstrapper.QueryProcess(first.Value()),
            "managed process slot reuse did not advance generation");
    auto reusedExit = bootstrapper.WaitProcess(reused.Value(), 2s);
    Require(reusedExit && reusedExit.Value().has_value() &&
                bootstrapper.ReleaseProcess(reused.Value()).IsSuccess(),
            "reused managed process slot did not settle");
    process_service_test::SetManagedProcessLimit(
        process_service_test::LateReaperCapacity());
    Require(WaitUntil(
                [&] {
                    return process_service_test::LateReaperReservedCount() ==
                           baselineReserved;
                },
                1s),
            "capacity rejection retained a waitpid reservation");
}

void TestLateReapCapacityRejectsBeforeSpawn(
    const std::filesystem::path& probe,
    const TemporaryDirectory& temporary) {
    const auto baselineReserved =
        process_service_test::LateReaperReservedCount();
    process_service_test::SetLateReapLimit(baselineReserved + 1);
    Bootstrapper bootstrapper;
    auto first = bootstrapper.LaunchProcess(
        ProbeRequest(probe, {"sleep", "5000"}));
    Require(first.IsSuccess(),
            "late-reap capacity probe did not reserve its first owner");

    const auto marker = temporary.Path / "reap-capacity-rejected.txt";
    auto rejected = bootstrapper.LaunchProcess(
        ProbeRequest(probe, {"touch-delay", marker.string(), "100"}));
    Require(!rejected &&
                rejected.GetError().Code() ==
                    "bootstrap.process.reap_capacity_exhausted",
            "late-reap capacity exhaustion did not reject before spawn");
    std::this_thread::sleep_for(200ms);
    Require(!std::filesystem::exists(marker),
            "late-reap capacity rejection created an unowned process");
    Require(bootstrapper.StopProcess(first.Value()).IsSuccess() &&
                bootstrapper.ReleaseProcess(first.Value()).IsSuccess(),
            "late-reap capacity owner did not stop and release");
    process_service_test::SetLateReapLimit(
        process_service_test::LateReaperCapacity());
    Require(WaitUntil(
                [&] {
                    return process_service_test::LateReaperReservedCount() ==
                           baselineReserved;
                },
                1s),
            "late-reap capacity rejection changed reservation usage");
}

void TestManagedLaunchCommitFailureIsOwned(
    const std::filesystem::path& probe,
    const TemporaryDirectory& temporary) {
    const auto baselineReserved =
        process_service_test::LateReaperReservedCount();
    const auto baselinePending =
        process_service_test::LateReaperPendingCount();
    const auto marker = temporary.Path / "commit-rejected.txt";
    Bootstrapper bootstrapper;
    process_service_test::FailNextManagedLaunchCommit();
    auto rejected = bootstrapper.LaunchProcess(
        ProbeRequest(probe, {"touch-delay", marker.string(), "200"}));
    Require(!rejected &&
                rejected.GetError().Code() ==
                    "bootstrap.process.commit_failed",
            "post-spawn managed commit fault did not fail closed");
    Require(WaitUntil(
                [&] {
                    return process_service_test::LateReaperReservedCount() ==
                               baselineReserved &&
                           process_service_test::LateReaperPendingCount() ==
                               baselinePending;
                },
                2s),
            "post-spawn commit fault lost or retained waitpid ownership");
    std::this_thread::sleep_for(250ms);
    Require(!std::filesystem::exists(marker),
            "post-spawn commit fault allowed rejected process work to run");

    auto recovered = bootstrapper.LaunchProcess(
        ProbeRequest(probe, {"exit", "0", "0"}));
    Require(recovered.IsSuccess(),
            "managed process slot did not recover after commit rollback");
    auto waited = bootstrapper.WaitProcess(recovered.Value(), 2s);
    Require(waited && waited.Value().has_value() &&
                waited.Value()->State == ProcessState::Exited &&
                bootstrapper.ReleaseProcess(recovered.Value()).IsSuccess(),
            "managed process recovery launch did not complete and release");
}

void TestRestartCommitFailureKeepsMonitorAlive(
    const std::filesystem::path& probe) {
    const auto baselineReserved =
        process_service_test::LateReaperReservedCount();
    Bootstrapper bootstrapper;
    process_service_test::FailNextRestartCommit();
    auto launched = bootstrapper.LaunchRestartingProcess(
        ProbeRequest(probe, {"exit", "7", "30"}));
    Require(launched.IsSuccess(),
            "restart commit fault probe did not launch initially");
    const auto handle = launched.Value();
    Require(WaitUntil(
                [&] {
                    const auto snapshot = bootstrapper.QueryProcess(handle);
                    return snapshot && snapshot.Value().LastLaunchError &&
                           snapshot.Value().LastLaunchError->Code() ==
                               "bootstrap.process.restart_commit_failed";
                },
                2s),
            "restart post-spawn commit fault was not retained by the monitor");
    auto stopped = bootstrapper.StopProcess(handle);
    Require(stopped && stopped.Value().State == ProcessState::Stopped &&
                bootstrapper.ReleaseProcess(handle).IsSuccess(),
            "restart commit fault left an unstoppably owned process record");
    Require(WaitUntil(
                [&] {
                    return process_service_test::LateReaperReservedCount() ==
                           baselineReserved;
                },
                2s),
            "restart commit rollback retained a waitpid reservation");
}

void TestBootstrapperShutdown(
    const std::filesystem::path& probe,
    const TemporaryDirectory& temporary) {
    const auto marker = temporary.Path / "terminated.txt";
    std::uint64_t processId = 0;
    {
        Bootstrapper bootstrapper;
        auto launched = bootstrapper.LaunchProcess(
            ProbeRequest(probe, {"term-aware", marker.string()}));
        Require(static_cast<bool>(launched),
                "termination-aware process launch failed");
        auto snapshot = bootstrapper.QueryProcess(launched.Value());
        Require(static_cast<bool>(snapshot),
                "termination-aware process was not queryable");
        processId = snapshot.Value().CurrentProcessId;
        Require(WaitUntil(
                    [&] { return std::filesystem::exists(
                                     marker.string() + ".ready"); },
                    2s),
                "termination-aware process did not become ready");
    }
    Require(WaitUntil(
                [&] { return std::filesystem::exists(marker); },
                2s),
            "Bootstrapper shutdown did not allow graceful SIGTERM cleanup");
    Require(ReadFile(marker) == std::to_string(SIGTERM) + "\n",
            "child did not observe SIGTERM during Bootstrapper shutdown");
    errno = 0;
    Require(::kill(static_cast<pid_t>(processId), 0) == -1 && errno == ESRCH,
            "managed process survived Bootstrapper destruction");
}

void TestForcedStop(
    const std::filesystem::path& probe,
    const TemporaryDirectory& temporary) {
    Bootstrapper bootstrapper;
    const auto ready = temporary.Path / "force-ready.txt";
    auto launched = bootstrapper.LaunchProcess(
        ProbeRequest(probe, {"ignore-term", ready.string()}));
    Require(static_cast<bool>(launched),
            "SIGTERM-ignoring process launch failed");
    Require(WaitUntil(
                [&] { return std::filesystem::exists(ready); },
                2s),
            "SIGTERM-ignoring process did not become ready");

    const auto startedAt = std::chrono::steady_clock::now();
    auto stopped = bootstrapper.StopProcess(launched.Value());
    const auto elapsed = std::chrono::steady_clock::now() - startedAt;
    Require(stopped && stopped.Value().State == ProcessState::Stopped,
            "forced StopProcess did not reach Stopped");
    Require(stopped.Value().TerminationSignal == SIGKILL,
            "forced StopProcess did not preserve SIGKILL");
    Require(elapsed >= 1900ms && elapsed < 4s,
            "forced StopProcess did not apply the two-second grace period");
    Require(static_cast<bool>(bootstrapper.ReleaseProcess(launched.Value())),
            "force-stopped process was not releasable");
}

void TestBoundedKillReapTimeout(
    const std::filesystem::path& probe,
    const TemporaryDirectory& temporary) {
    Bootstrapper bootstrapper;
    const auto ready = temporary.Path / "bounded-reap-ready.txt";
    auto launched = bootstrapper.LaunchProcess(
        ProbeRequest(probe, {"ignore-term", ready.string()}));
    Require(static_cast<bool>(launched),
            "bounded reap process launch failed");
    Require(WaitUntil([&] { return std::filesystem::exists(ready); }, 2s),
            "bounded reap process did not become ready");

    process_service_test::SetManagedReapingPaused(true);
    const auto startedAt = std::chrono::steady_clock::now();
    auto stopped = bootstrapper.StopProcess(launched.Value());
    const auto elapsed = std::chrono::steady_clock::now() - startedAt;
    Require(!stopped &&
                stopped.GetError().Code() ==
                    "bootstrap.process.kill_reap_timeout" &&
                elapsed >= 2900ms && elapsed < 5s,
            "StopProcess did not return the bounded SIGKILL reap timeout");

    process_service_test::SetManagedReapingPaused(false);
    auto reaped = bootstrapper.WaitProcess(launched.Value(), 2s);
    Require(reaped && reaped.Value().has_value() &&
                reaped.Value()->State == ProcessState::Stopped &&
                reaped.Value()->TerminationSignal == SIGKILL,
            "ProcessService did not retain and later reap the timed-out child");
    Require(static_cast<bool>(bootstrapper.ReleaseProcess(launched.Value())),
            "the eventually reaped child was not releasable");
}

void TestShutdownTransfersTimedOutReaping(
    const std::filesystem::path& probe,
    const TemporaryDirectory& temporary) {
    const auto ready = temporary.Path / "shutdown-reap-ready.txt";
    pid_t processId = -1;
    process_service_test::SetManagedReapingPaused(true);
    const auto reservedBefore =
        process_service_test::LateReaperReservedCount();
    const auto shutdownStarted = std::chrono::steady_clock::now();
    {
        Bootstrapper bootstrapper;
        auto launched = bootstrapper.LaunchProcess(
            ProbeRequest(probe, {"ignore-term", ready.string()}));
        Require(static_cast<bool>(launched),
                "shutdown reap process launch failed");
        Require(WaitUntil([&] { return std::filesystem::exists(ready); }, 2s),
                "shutdown reap process did not become ready");
        auto snapshot = bootstrapper.QueryProcess(launched.Value());
        Require(static_cast<bool>(snapshot),
                "shutdown reap process was not queryable");
        processId = static_cast<pid_t>(snapshot.Value().CurrentProcessId);
        Require(
            process_service_test::LateReaperReservedCount() ==
                reservedBefore + 1,
            "managed process did not reserve late-reap ownership before spawn");
    }

    Require(processId > 0 &&
                process_service_test::LateReaperPendingCount() >= 1,
            "ProcessService shutdown did not transfer timed-out reap ownership");
    const auto shutdownElapsed =
        std::chrono::steady_clock::now() - shutdownStarted;
    Require(shutdownElapsed >= 2900ms && shutdownElapsed < 5s,
            "ProcessService shutdown did not honor its shared stop deadline");
    process_service_test::SetManagedReapingPaused(false);
    Require(WaitUntil(
                [&] {
                    errno = 0;
                    return process_service_test::LateReaperPendingCount() == 0 &&
                           ::kill(processId, 0) == -1 && errno == ESRCH;
                },
                2s),
            "the process-level reaper did not reclaim the transferred child");
}

void TestDetached(
    const std::filesystem::path& probe,
    const TemporaryDirectory& temporary) {
    const auto marker = temporary.Path / "detached.txt";
    std::uint64_t processId = 0;
    {
        Bootstrapper bootstrapper;
        auto launched = bootstrapper.LaunchDetachedProcess(
            ProbeRequest(
                probe, {"touch-delay", marker.string(), "200"}));
        Require(static_cast<bool>(launched), "detached launch failed");
        processId = launched.Value();
    }
    Require(processId != 0, "detached launch did not return a PID");
    Require(WaitUntil(
                [&] { return std::filesystem::exists(marker); },
                3s),
            "detached process did not outlive Bootstrapper");
    Require(WaitUntil(
                [&] {
                    errno = 0;
                    return ::kill(static_cast<pid_t>(processId), 0) == -1 &&
                           errno == ESRCH;
                },
                2s),
            "the completed detached process remained as a live or zombie PID");
}

void TestChildEnvironmentOverride(
    const std::filesystem::path& probe,
    const TemporaryDirectory& temporary) {
    constexpr auto name = "TYE_TEST_CHILD_ENV_OVERRIDE";
    Require(::setenv(name, "parent", 1) == 0,
            "could not establish parent environment sentinel");
    Bootstrapper bootstrapper;
    const auto managedOutput = temporary.Path / "managed-environment.txt";
    auto managedRequest = ProbeRequest(
        probe, {"environment", managedOutput.string(), name});
    managedRequest.EnvironmentOverrides.emplace_back(name, "managed");
    auto managed = bootstrapper.LaunchProcess(std::move(managedRequest));
    Require(managed && bootstrapper.WaitProcess(managed.Value(), 3s),
            "managed child environment probe failed");
    Require(ReadFile(managedOutput) == "managed",
            "managed child did not receive its environment override");
    Require(static_cast<bool>(bootstrapper.ReleaseProcess(managed.Value())),
            "managed child environment probe was not released");

    const auto detachedOutput = temporary.Path / "detached-environment.txt";
    auto detachedRequest = ProbeRequest(
        probe, {"environment", detachedOutput.string(), name});
    detachedRequest.EnvironmentOverrides.emplace_back(name, "detached");
    auto detached = bootstrapper.LaunchDetachedProcess(
        std::move(detachedRequest));
    Require(static_cast<bool>(detached),
            "detached child environment probe failed");
    Require(WaitUntil([&] { return std::filesystem::exists(detachedOutput); }, 3s),
            "detached child did not write its environment result");
    Require(ReadFile(detachedOutput) == "detached",
            "detached child did not receive its environment override");
    Require(std::string(std::getenv(name)) == "parent",
            "child environment override mutated the parent");
    ::unsetenv(name);
}

void TestInvalidRequests(
    const std::filesystem::path& probe,
    const TemporaryDirectory& temporary) {
    Bootstrapper bootstrapper;
    auto missing = bootstrapper.LaunchProcess({});
    Require(!missing &&
                missing.GetError().Code() ==
                    "bootstrap.process.executable_missing",
            "missing executable did not return its stable error");

    auto absent = bootstrapper.LaunchProcess(
        ProbeRequest(temporary.Path / "absent", {}));
    Require(!absent &&
                absent.GetError().Code() ==
                    "bootstrap.process.executable_invalid",
            "absent executable did not return its stable error");

    for (bool executable : {true, false}) {
        auto path = executable ? probe.string() : temporary.Path.string();
        path.push_back('\0');
        path += "/missing";
        auto request = ProbeRequest(probe, {"exit", "0", "0"}, temporary.Path);
        if (executable) request.Executable = std::filesystem::path(path);
        else request.WorkingDirectory = std::filesystem::path(path);
        const auto code = executable ? "bootstrap.process.executable_invalid" :
                                      "bootstrap.process.working_directory_invalid";
        auto managed = bootstrapper.LaunchProcess(request);
        auto restarting = bootstrapper.LaunchRestartingProcess(request);
        auto detached = bootstrapper.LaunchDetachedProcess(std::move(request));
        Require(!managed && managed.GetError().Code() == code &&
                !restarting && restarting.GetError().Code() == code &&
                !detached && detached.GetError().Code() == code,
                "an embedded NUL path was truncated by a process launch entry");
    }

    const auto nonExecutable = temporary.Path / "plain.txt";
    {
        std::ofstream output(nonExecutable);
        output << "not executable\n";
    }
    auto denied = bootstrapper.LaunchProcess(
        ProbeRequest(nonExecutable, {}));
    Require(!denied &&
                denied.GetError().Code() ==
                    "bootstrap.process.executable_not_executable",
            "non-executable file did not return its stable error");

    const auto invalidExecutable = temporary.Path / "invalid-executable";
    {
        std::ofstream output(invalidExecutable);
        output << "this is not a Mach-O image\n";
    }
    Require(::chmod(invalidExecutable.c_str(), 0755) == 0,
            "could not make the invalid executable fixture executable");
    auto detachedFailure = bootstrapper.LaunchDetachedProcess(
        ProbeRequest(invalidExecutable, {}));
    Require(!detachedFailure &&
                detachedFailure.GetError().Code() ==
                    "bootstrap.process.detached_exec_failed",
            "an executable-format failure was reported as a successful detached launch");

    for (const auto* stage : {
             "before-spawned", "after-ack", "before-exec"}) {
        const auto marker = temporary.Path /
            (std::string("detached-timeout-") + stage + ".txt");
        static_cast<void>(::setenv("TYE_TEST_DETACHED_DELAY", stage, 1));
        const auto started = std::chrono::steady_clock::now();
        const auto timeout = bootstrapper.LaunchDetachedProcess(
            ProbeRequest(probe, {"touch-delay", marker.string(), "0"}));
        const auto elapsed = std::chrono::steady_clock::now() - started;
        static_cast<void>(::unsetenv("TYE_TEST_DETACHED_DELAY"));
        Require(!timeout &&
                    timeout.GetError().Code() ==
                        "bootstrap.process.detached_exec_timeout" &&
                    elapsed < 2s,
                std::string("detached handshake timeout was not bounded at ") +
                    stage);
        std::this_thread::sleep_for(600ms);
        Require(!std::filesystem::exists(marker),
                std::string("a timed-out detached process executed after ") +
                    stage);
    }

    auto badDirectory = bootstrapper.LaunchProcess(ProbeRequest(
        probe,
        {"sleep", "1"},
        temporary.Path / "missing-directory"));
    Require(!badDirectory &&
                badDirectory.GetError().Code() ==
                    "bootstrap.process.working_directory_invalid",
            "invalid working directory did not return its stable error");

    auto unavailableHost = bootstrapper.LaunchTyeProcess({});
    Require(!unavailableHost &&
                unavailableHost.GetError().Code() ==
                    "bootstrap.process.tye_executable_unavailable",
            "TYE launch without a started Bootstrapper was accepted");
    for (const auto suffix : {"", "/not-the-requested-method"}) {
        auto method = probe.string();
        method.push_back('\0');
        method += suffix;
        TyeProcessLaunchRequest request;
        request.StartMethod = std::filesystem::path(method);
        const auto managed = bootstrapper.LaunchTyeProcess(request);
        const auto restarting = bootstrapper.LaunchRestartingTyeProcess(request);
        const auto detached = bootstrapper.LaunchDetachedTyeProcess(std::move(request));
        Require(!managed && managed.GetError().Code() == "bootstrap.process.start_method_invalid" &&
                !restarting && restarting.GetError().Code() == "bootstrap.process.start_method_invalid" &&
                !detached && detached.GetError().Code() == "bootstrap.process.start_method_invalid",
                "a TYE StartMethod NUL path was canonicalized to a different image before request rejection");
    }
}

void EstablishTyeExecutable(
    Bootstrapper& bootstrapper,
    const std::filesystem::path& host) {
    std::vector<std::string> arguments{
        host.string(), "--epochs", "1"};
    std::vector<char*> native;
    native.reserve(arguments.size());
    for (auto& argument : arguments) {
        native.push_back(argument.data());
    }
    auto started = bootstrapper.Start(
        static_cast<int>(native.size()), native.data());
    Require(static_cast<bool>(started),
            "Bootstrapper could not establish the TYE executable: " +
                (started ? std::string{} : std::string(started.GetError().Message())));
}

TyeProcessLaunchRequest TyeRequest(
    const std::filesystem::path& method) {
    TyeProcessLaunchRequest request;
    request.StartMethod = method;
    request.Arguments = {"--epochs", "not-an-integer"};
    return request;
}

void TestTyeProcesses(
    const std::filesystem::path& host,
    const std::filesystem::path& method,
    const TemporaryDirectory& temporary) {
    Bootstrapper bootstrapper;
    EstablishTyeExecutable(bootstrapper, host);

    auto conflictRequest = TyeRequest(method);
    conflictRequest.Arguments = {"--start-method", method.string()};
    auto conflict = bootstrapper.LaunchTyeProcess(
        std::move(conflictRequest));
    Require(!conflict &&
                conflict.GetError().Code() ==
                    "bootstrap.process.start_method_option_conflict",
            "duplicate --start-method was accepted");

    TyeProcessLaunchRequest invalidMethod;
    invalidMethod.StartMethod = temporary.Path / "missing-method.dylib";
    auto invalid = bootstrapper.LaunchTyeProcess(
        std::move(invalidMethod));
    Require(!invalid &&
                invalid.GetError().Code() ==
                    "bootstrap.process.start_method_invalid",
            "missing start-method library was accepted");

    TyeProcessLaunchRequest defaultMethod;
    defaultMethod.Arguments = {"--epochs", "1"};
    auto defaultChild = bootstrapper.LaunchTyeProcess(std::move(defaultMethod));
    Require(static_cast<bool>(defaultChild),
            "TYE child could not select the default StartMethod");
    auto defaultWaited = bootstrapper.WaitProcess(defaultChild.Value(), 5s);
    Require(defaultWaited && defaultWaited.Value().has_value() &&
                defaultWaited.Value()->ExitCode == 0,
            "TYE child default StartMethod did not complete");
    Require(static_cast<bool>(bootstrapper.ReleaseProcess(defaultChild.Value())),
            "default TYE child handle was not released");

    auto launched = bootstrapper.LaunchTyeProcess(TyeRequest(method));
    Require(static_cast<bool>(launched), "TYE child launch failed");
    auto waited = bootstrapper.WaitProcess(launched.Value(), 5s);
    Require(waited && waited.Value().has_value() &&
                waited.Value()->State == ProcessState::Exited &&
                waited.Value()->ExitCode == 0,
            "TYE child did not load the replacement StartMethod");
    Require(static_cast<bool>(bootstrapper.ReleaseProcess(launched.Value())),
            "TYE child handle was not released");

    auto restarting = bootstrapper.LaunchRestartingTyeProcess(
        TyeRequest(method));
    Require(static_cast<bool>(restarting),
            "restarting TYE child launch failed");
    Require(WaitUntil([&] {
                const auto snapshot =
                    bootstrapper.QueryProcess(restarting.Value());
                return snapshot && snapshot.Value().SuccessfulLaunches >= 2;
            }, 5s),
            "TYE child did not restart");
    auto stopped = bootstrapper.StopProcess(restarting.Value());
    if (!stopped) {
        Fail(
            "restarting TYE child could not be stopped: " +
            std::string(stopped.GetError().Code()) + ": " +
            std::string(stopped.GetError().Message()));
    }
    if (stopped.Value().State != ProcessState::Stopped) {
        Fail(
            "restarting TYE child stopped in unexpected state " +
            std::to_string(static_cast<int>(stopped.Value().State)) +
            " with pid " +
            std::to_string(stopped.Value().CurrentProcessId) +
            " after " +
            std::to_string(stopped.Value().SuccessfulLaunches) +
            " successful launches");
    }
    Require(static_cast<bool>(
                bootstrapper.ReleaseProcess(restarting.Value())),
            "restarting TYE child was not released");

    auto detached = bootstrapper.LaunchDetachedTyeProcess(
        TyeRequest(method));
    Require(static_cast<bool>(detached) && detached.Value() != 0,
            "detached TYE child launch failed");
    Require(WaitUntil([&] {
                errno = 0;
                return ::kill(static_cast<pid_t>(detached.Value()), 0) == -1 &&
                       errno == ESRCH;
            }, 5s),
            "detached TYE child did not exit");
}

bool FinishGenerationProbe(ProcessService& service, ProcessHandle handle) {
    const auto waited = service.Wait(handle, 3s);
    const bool complete = waited && waited.Value() && waited.Value()->ExitCode == 0;
    if (!waited || !waited.Value()) static_cast<void>(service.Stop(handle));
    const bool released = bool(service.Release(handle));
    return complete && released;
}

bool RejectGenerationReuse(ProcessService& service, const std::filesystem::path& probe,
    const std::filesystem::path& marker, std::string_view code) {
    const auto launched = service.Launch(ProbeRequest(probe, {"record", marker.string()}), false);
    const bool rejected = !launched && launched.GetError().Code() == code;
    const bool staleInvalid = !service.Query(ProcessHandle{0, 1});
    if (launched) static_cast<void>(FinishGenerationProbe(service, launched.Value()));
    const bool noSpawn = !std::filesystem::exists(marker);
    std::cout << "exhaustion=" << marker.filename().string() << " rejected=" << rejected
              << " stale_invalid=" << staleInvalid << " no_spawn=" << noSpawn << '\n';
    return rejected && staleInvalid && noSpawn;
}

void TestGenerationExhaustion(const std::filesystem::path& probe,
    const TemporaryDirectory& temporary) {
    constexpr auto maximum = std::numeric_limits<std::uint32_t>::max();
    process_service_test::SetManagedProcessLimit(1);
    bool normal = false;
    {
        ProcessService service;
        const bool seeded = process_service_test::SeedFreeManagedGeneration(service, 0, maximum - 1);
        auto first = service.Launch(ProbeRequest(probe, {"exit", "0", "0"}), false);
        const bool firstIdentity = first && first.Value().Generation == maximum - 1;
        const bool firstFinished = first && FinishGenerationProbe(service, first.Value());
        const bool firstStale = first && !service.Query(first.Value());
        auto last = service.Launch(ProbeRequest(probe, {"exit", "0", "0"}), false);
        const bool lastIdentity = last && last.Value().Index == 0 && last.Value().Generation == maximum;
        const bool lastFinished = last && FinishGenerationProbe(service, last.Value());
        const bool lastStale = last && !service.Query(last.Value());
        const bool noReseed = !process_service_test::SeedFreeManagedGeneration(service, 0, 1);
        const bool rejected = RejectGenerationReuse(service, probe,
            temporary.Path / "normal-release.txt", "bootstrap.process.capacity_exhausted");
        process_service_test::SetManagedProcessLimit(2);
        auto alternate = service.Launch(ProbeRequest(probe, {"exit", "0", "0"}), false);
        const bool otherSlot = alternate && alternate.Value().Index == 1 && alternate.Value().Generation == 1;
        const bool otherFinished = alternate && FinishGenerationProbe(service, alternate.Value());
        process_service_test::SetManagedProcessLimit(1);
        normal = seeded && firstIdentity && firstFinished && firstStale && lastIdentity &&
            lastFinished && lastStale && noReseed && rejected && otherSlot && otherFinished;
    }
    bool failedSpawn = false;
    bool failedCommit = false;
    const auto invalidExecutable = temporary.Path / "invalid-generation-program";
    { std::ofstream output(invalidExecutable); output << "not an executable image\n"; }
    Require(::chmod(invalidExecutable.c_str(), 0755) == 0, "generation invalid executable setup");
    for (const bool afterSpawn : {false, true}) {
        ProcessService service;
        const bool seeded = process_service_test::SeedFreeManagedGeneration(service, 0, maximum);
        if (afterSpawn) process_service_test::FailNextManagedLaunchCommit();
        const auto failed = service.Launch(ProbeRequest(afterSpawn ? probe : invalidExecutable,
            afterSpawn ? std::vector<std::string>{"sleep", "5000"} : std::vector<std::string>{}), false);
        const bool failure = !failed && failed.GetError().Code() ==
            (afterSpawn ? "bootstrap.process.commit_failed" : "bootstrap.process.spawn_failed");
        if (failed) static_cast<void>(FinishGenerationProbe(service, failed.Value()));
        const bool noReseed = !process_service_test::SeedFreeManagedGeneration(service, 0, 1);
        const bool rejected = RejectGenerationReuse(service, probe,
            temporary.Path / (afterSpawn ? "commit-discard.txt" : "spawn-discard.txt"),
            "bootstrap.process.capacity_exhausted");
        (afterSpawn ? failedCommit : failedSpawn) = seeded && failure && noReseed && rejected;
    }
    process_service_test::SetManagedProcessLimit(std::numeric_limits<std::size_t>::max());

    process_service_test::SetLateReapLimit(1);
    const bool idle = process_service_test::LateReaperPendingCount() == 0 &&
        process_service_test::LateReaperReservedCount() == 0;
    const bool seeded = process_service_test::SeedFreeReapGeneration(0, maximum - 1);
    bool released = false;
    {
        ProcessService service;
        auto first = service.Launch(ProbeRequest(probe, {"exit", "0", "0"}), false);
        released = first && FinishGenerationProbe(service, first.Value());
    }
    // The final reservation is transferred to the actual late reaper, then
    // physically waitpid'd after the original finite pause is released.
    TestShutdownTransfersTimedOutReaping(probe, temporary);
    const bool noReseed = !process_service_test::SeedFreeReapGeneration(0, 1);
    bool reapRejected = false;
    {
        ProcessService service;
        reapRejected = RejectGenerationReuse(service, probe, temporary.Path / "reap-retired.txt",
            "bootstrap.process.reap_capacity_exhausted");
        process_service_test::SetLateReapLimit(2);
        auto alternate = service.Launch(ProbeRequest(probe, {"exit", "0", "0"}), false);
        const bool recovered = alternate && FinishGenerationProbe(service, alternate.Value());
        reapRejected = recovered && reapRejected;
    }
    process_service_test::SetLateReapLimit(process_service_test::LateReaperCapacity());
    std::cout << "generation_boundary normal=" << normal << " spawn_discard=" << failedSpawn
              << " commit_discard=" << failedCommit << " late_reap="
              << (idle && seeded && released && noReseed && reapRejected) << '\n';
    Require(normal && failedSpawn && failedCommit && idle && seeded && released && noReseed && reapRejected,
        "process or late-reap generation wrapped or exhaustion acquired a new child");
}

}  // namespace

int main(int argc, char* argv[]) {
    if (argc != 4 && argc != 5) {
        std::cerr << "usage: process_service_tests PROBE TYE_HOST START_METHOD\n";
        return EXIT_FAILURE;
    }
    const std::filesystem::path probe(argv[1]);
    const std::filesystem::path host(argv[2]);
    const std::filesystem::path method(argv[3]);
    TemporaryDirectory temporary;

    if (argc == 5) {
        Require(std::string_view(argv[4]) == "--generation-exhaustion", "unknown process test mode");
        TestGenerationExhaustion(probe, temporary);
        return EXIT_SUCCESS;
    }

    TestOneShot(probe, temporary);
    TestClosedStandardCapture(probe, temporary);
    TestWaitStopAndRelease(probe);
    TestRestarting(probe);
    TestManagedCapacityRejectsBeforeSpawn(probe, temporary);
    TestLateReapCapacityRejectsBeforeSpawn(probe, temporary);
    TestManagedLaunchCommitFailureIsOwned(probe, temporary);
    TestRestartCommitFailureKeepsMonitorAlive(probe);
    TestBootstrapperShutdown(probe, temporary);
    TestForcedStop(probe, temporary);
    TestBoundedKillReapTimeout(probe, temporary);
    TestShutdownTransfersTimedOutReaping(probe, temporary);
    TestDetached(probe, temporary);
    TestChildEnvironmentOverride(probe, temporary);
    TestInvalidRequests(probe, temporary);
    TestTyeProcesses(host, method, temporary);
    return EXIT_SUCCESS;
}
