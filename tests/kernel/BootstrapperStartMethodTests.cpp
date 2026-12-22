#include <chrono>
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <spawn.h>
#include <sys/wait.h>
#include <sys/resource.h>
#include <signal.h>
#include <unistd.h>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <map>
#include <optional>
#include <string>
#include <sstream>
#include <thread>
#include <utility>
#include <vector>

#include <Bootstrapper/include/coreOnly/tye/bootstrapper/Bootstrapper.hpp>
#include <Bootstrapper/include/coreOnly/tye/bootstrapper/RetainedHostRootTestHooks.hpp>
#include "Bootstrapper/service/RetainedHostRootRegistry.hpp"

extern char** environ;

namespace {

using tye::Result;
using tye::bootstrap::BootstrapReport;
using tye::bootstrap::Bootstrapper;
using tye::bootstrap::RetainedHostRootRegistrySnapshotForTesting;

void Require(bool condition, std::string_view message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

class TemporaryDirectory final {
public:
    TemporaryDirectory() {
        const auto stamp = std::chrono::steady_clock::now()
                               .time_since_epoch()
                               .count();
        Path = std::filesystem::temp_directory_path() /
               ("tye_bootstrapper_start_method_" + std::to_string(stamp));
        std::filesystem::create_directories(Path);
    }

    ~TemporaryDirectory() {
        std::error_code error;
        std::filesystem::remove_all(Path, error);
    }

    std::filesystem::path Path;
};

Result<BootstrapReport> StartWith(
    Bootstrapper& bootstrapper,
    const std::filesystem::path& host,
    const std::filesystem::path& method,
    std::vector<std::string> extra = {}) {
    std::vector<std::string> arguments{
        host.string(), "--start-method", method.string()};
    arguments.insert(
        arguments.end(),
        std::make_move_iterator(extra.begin()),
        std::make_move_iterator(extra.end()));
    std::vector<char*> native;
    native.reserve(arguments.size());
    for (auto& argument : arguments) {
        native.push_back(argument.data());
    }
    return bootstrapper.Start(
        static_cast<int>(native.size()), native.data());
}

Result<BootstrapReport> StartArguments(
    Bootstrapper& bootstrapper,
    std::vector<std::string> arguments) {
    std::vector<char*> native;
    native.reserve(arguments.size());
    for (auto& argument : arguments) {
        native.push_back(argument.data());
    }
    return bootstrapper.Start(
        static_cast<int>(native.size()), native.data());
}

Result<BootstrapReport> StartDefaultOnJoinedThread(
    const std::filesystem::path& host,
    const std::filesystem::path& method) {
    std::optional<Result<BootstrapReport>> result;
    std::thread lifecycle([&] {
        Bootstrapper bootstrapper;
        result.emplace(StartWith(
            bootstrapper, host, method, {"--epochs", "1"}));
    });
    lifecycle.join();
    Require(result.has_value(), "default lifecycle thread returned no result");
    return std::move(*result);
}

void RequireError(
    const Result<BootstrapReport>& result,
    const std::string& code) {
    Require(!result, "expected Bootstrapper::Start to fail with " + code);
    Require(
        result.GetError().Code() == code,
        "expected " + code + ", received " + std::string(result.GetError().Code()) +
            ": " + std::string(result.GetError().Message()));
}

std::string ReadFile(const std::filesystem::path& path) {
    std::ifstream input(path);
    return std::string(
        std::istreambuf_iterator<char>(input),
        std::istreambuf_iterator<char>());
}

std::size_t CountLine(const std::string& contents, std::string_view line) {
    std::size_t count = 0;
    std::size_t offset = 0;
    const auto expected = std::string(line) + "\n";
    while ((offset = contents.find(expected, offset)) != std::string::npos) {
        ++count;
        offset += expected.size();
    }
    return count;
}

void TestSuccessAndSingleAttempt(
    const std::filesystem::path& host,
    const std::filesystem::path& verification) {
    Bootstrapper bootstrapper;
    auto started = StartWith(
        bootstrapper,
        host,
        verification,
        {"--payload", "value"});
    Require(static_cast<bool>(started), "verification StartMethod failed");
    Require(
        started.Value().MethodId == "tye.start.verification" &&
            started.Value().BuildId == "verification-validation",
        "BootstrapReport did not copy the selected method identity");

    auto repeated = StartWith(bootstrapper, host, verification);
    RequireError(repeated, "bootstrap.start_already_attempted");
}

void TestSelectionErrors(
    const std::filesystem::path& host,
    const std::filesystem::path& verification,
    const std::filesystem::path& defaultMethod,
    const TemporaryDirectory& temporary) {
    {
        Bootstrapper bootstrapper;
        auto result = StartArguments(
            bootstrapper, {host.string(), "--start-method"});
        RequireError(result, "bootstrap.start_method_path_missing");
    }
    {
        Bootstrapper bootstrapper;
        auto result = StartArguments(bootstrapper, {
            host.string(),
            "--start-method",
            verification.string(),
            "--start-method",
            verification.string(),
        });
        RequireError(result, "bootstrap.start_method_option_duplicate");
    }
    {
        Bootstrapper bootstrapper;
        auto result = StartWith(
            bootstrapper,
            host,
            temporary.Path / "missing.dylib");
        RequireError(result, "bootstrap.start_method_path_invalid");
    }
    {
        const auto invalidLibrary = temporary.Path / "not_a_library.dylib";
        std::ofstream(invalidLibrary) << "not a dynamic library";
        Bootstrapper bootstrapper;
        auto result = StartWith(bootstrapper, host, invalidLibrary);
        RequireError(result, "bootstrap.start_method_library_open_failed");
    }
    const auto rejectDefault = [&](std::vector<std::string> arguments, const char* code) {
        Bootstrapper bootstrapper;
        RequireError(StartWith(bootstrapper, host, defaultMethod, std::move(arguments)), code);
    };
    rejectDefault({"--epochs"}, "bootstrap.epochs_missing");
    for (const auto* value : {"", "0", "-1", "1.5", "1x", "18446744073709551616"}) {
        rejectDefault({"--epochs", value}, "bootstrap.epochs_invalid");
    }
    rejectDefault({"--epochs", "1", "--epochs", "2"}, "bootstrap.epochs_duplicate");
    rejectDefault({"--runtime-config"}, "bootstrap.runtime_config_missing");
    rejectDefault({"--runtime-config", ""}, "bootstrap.runtime_config_invalid");
    rejectDefault({"--runtime-config", "--epochs"}, "bootstrap.runtime_config_invalid");
    rejectDefault({"--runtime-config", "first.json", "--runtime-config", "second.json"},
        "bootstrap.runtime_config_invalid");
}

void TestInterfaceError(
    const std::filesystem::path& host,
    const std::filesystem::path& method,
    const std::string& code) {
    Bootstrapper bootstrapper;
    RequireError(StartWith(bootstrapper, host, method), code);
}

void TestSuccessfulLifecycle(
    const std::filesystem::path& host,
    const std::filesystem::path& fixture,
    const TemporaryDirectory& temporary) {
    const auto successLog = temporary.Path / "success.lifecycle";
    {
        Bootstrapper bootstrapper;
        auto result = StartWith(
            bootstrapper,
            host,
            fixture,
            {"--lifecycle-file", successLog.string()});
        Require(static_cast<bool>(result), "lifecycle fixture failed");
    }
    Require(
        ReadFile(successLog) == "start\nrelease\nunload\n",
        "successful lifecycle did not run Start -> Release -> unload");
}

void TestFailedLifecycle(
    const std::filesystem::path& host,
    const std::filesystem::path& fixture,
    const TemporaryDirectory& temporary) {
    const auto failureLog = temporary.Path / "failure.lifecycle";
    Bootstrapper bootstrapper;
    auto failed = StartWith(
        bootstrapper,
        host,
        fixture,
        {"--lifecycle-file", failureLog.string(), "--fixture-fail"});
    RequireError(failed, "fixture.start_failed");
    Require(
        ReadFile(failureLog) == "start\nfail\nrelease\nunload\n",
        "failed lifecycle did not release the interface before unload");
    RequireError(
        StartWith(bootstrapper, host, fixture),
        "bootstrap.start_already_attempted");
}

bool ReapSessionRoot(const std::shared_ptr<void>& state) noexcept {
    return static_cast<std::atomic<bool>*>(state.get())->load(
        std::memory_order_acquire);
}

void TestRetainedSessionBoundary() {
    auto first = tye::bootstrap::OpenRetainedHostRootSession();
    auto second = tye::bootstrap::OpenRetainedHostRootSession();
    Require(first && second, "retained-root session allocation failed");
    const auto firstHost = tye::bootstrap::RetainedHostRootServicesForSession(first);
    const auto secondHost = tye::bootstrap::RetainedHostRootServicesForSession(second);
    tye::bootstrap::HostRetainedRootToken token;
    tye::bootstrap::StartMethodError error;
    Require(firstHost.Reserve(firstHost.Context, &token, &error) == 1,
        "first session could not reserve its root");
    tye::bootstrap::SealRetainedHostRootSession(first);
    tye::bootstrap::HostRetainedRootToken rejected;
    Require(firstHost.Reserve(firstHost.Context, &rejected, &error) == 0 &&
            std::string_view(error.Code) == "runtime.host_root_session_sealed",
        "sealed session accepted a new reservation");
    secondHost.Release(secondHost.Context, token);
    Require(!tye::bootstrap::JoinRetainedHostRootSession(first,
        std::chrono::steady_clock::now()),
        "another session released the first session's reservation");
    firstHost.Release(firstHost.Context, token);
    Require(static_cast<bool>(tye::bootstrap::JoinRetainedHostRootSession(first,
        std::chrono::steady_clock::now())),
        "released reservation did not join");

    auto running = std::make_shared<std::atomic<bool>>(false);
    auto code = std::make_shared<int>(1);
    Require(secondHost.Reserve(secondHost.Context, &token, &error) == 1,
        "second session could not reserve its root");
    Require(secondHost.Retain(secondHost.Context, token, running,
        ReapSessionRoot, nullptr, code, &error) == 1,
        "second session could not retain its root");
    tye::bootstrap::SealRetainedHostRootSession(second);
    Require(!tye::bootstrap::JoinRetainedHostRootSession(second,
        std::chrono::steady_clock::now() + std::chrono::milliseconds(20)),
        "active session joined before its callback completed");
    running->store(true, std::memory_order_release);
    secondHost.NotifyProgress(secondHost.Context);
    Require(static_cast<bool>(tye::bootstrap::JoinRetainedHostRootSession(second,
        std::chrono::steady_clock::now() + std::chrono::seconds(3))),
        "session could not join after its callback completed");
}

void TestBlockedLifecycleRetainsCode(
    const std::filesystem::path& host,
    const std::filesystem::path& fixture,
    const TemporaryDirectory& temporary) {
    const auto blockedLog = temporary.Path / "blocked.lifecycle";
    {
        Bootstrapper bootstrapper;
        auto blocked = StartWith(
            bootstrapper,
            host,
            fixture,
            {"--lifecycle-file", blockedLog.string(),
             "--fixture-retirement-blocked"});
        RequireError(blocked, "async.retirement_blocked");
    }
    Require(
        ReadFile(blockedLog) == "start\nblocked\nrelease\n",
        "retirement blocker unloaded its start-method code before process exit");
}

void TestBlockedRootRetainsCode(
    const std::filesystem::path& host,
    const std::filesystem::path& fixture,
    const TemporaryDirectory& temporary) {
    const auto blockedLog = temporary.Path / "root-retained.lifecycle";
    {
        Bootstrapper bootstrapper;
        auto blocked = StartWith(
            bootstrapper,
            host,
            fixture,
            {"--lifecycle-file", blockedLog.string(),
             "--fixture-root-retained"});
        RequireError(blocked, "runtime.host_root_retained");
    }
    Require(
        ReadFile(blockedLog) == "start\nroot-retained\nrelease\n",
        "a retained Host dependency root unloaded its start-method code before process exit");
}

void TestRejectedLocationCustody(const std::filesystem::path& host,
    const std::filesystem::path& method, const TemporaryDirectory& temporary) {
    const auto trace = temporary.Path / "rejected-custody.lifecycle";
    const auto before = RetainedHostRootRegistrySnapshotForTesting();
    Require(::setenv("TYE_TEST_DEFAULT_LOCATION_PENDING", "1", 1) == 0 &&
        ::setenv("TYE_TEST_DEFAULT_LOCATION_CONSTRUCT_FAIL", "1", 1) == 0 &&
        ::setenv("TYE_TEST_DEFAULT_ROOT_LIFECYCLE", trace.c_str(), 1) == 0, "rejected custody environment");
    auto result = StartDefaultOnJoinedThread(host, method);
    ::unsetenv("TYE_TEST_DEFAULT_LOCATION_PENDING");
    ::unsetenv("TYE_TEST_DEFAULT_LOCATION_CONSTRUCT_FAIL");
    RequireError(result, "fixture.location_construct_rejected");
    Require(result.GetError().Message() == "Location fixture declined construction.", "Construct message was replaced");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (RetainedHostRootRegistrySnapshotForTesting().CodeLifetimesReleased != before.CodeLifetimesReleased + 1 &&
        std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    const auto after = RetainedHostRootRegistrySnapshotForTesting();
    const auto evidence = ReadFile(trace);
    std::cout << "Rejected Construct trace:\n" << evidence << std::flush;
    Require(CountLine(evidence, "construct-failed-pending-empty-service-live") == 1 &&
        CountLine(evidence, "location-object-construct") == 1 && CountLine(evidence, "location-object-destroy") == 0,
        "rejected Construct did not leave empty pending index with live service");
    Require(CountLine(evidence, "location-service-stop") == 1 && CountLine(evidence, "location-service-release") == 1 &&
        CountLine(evidence, "location-service-stop-owner") == 1 && CountLine(evidence, "location-service-release-owner") == 1,
        "empty pending index skipped original-owner service Stop/Release");
    Require(after.CodeLifetimesReleased == before.CodeLifetimesReleased + 1 &&
        after.Resident == before.Resident && after.Reserved == before.Reserved &&
        CountLine(evidence, "root-retained") == 1 && CountLine(evidence, "root-destroyed") == 1 &&
        evidence.find("location-service-release\n") < evidence.find("root-destroyed\n"),
        "rejected Construct did not return Host root/code/process custody");
    ::unsetenv("TYE_TEST_DEFAULT_ROOT_LIFECYCLE");
}

void TestRejectedLocationCustodyProcess(int argc, char** argv) {
    std::vector<char*> args(argv, argv + argc);
    char mode[] = "default-root-rejected-custody-child";
    args[1] = mode; args.push_back(nullptr);
    pid_t child = -1;
    Require(posix_spawn(&child, argv[0], nullptr, nullptr, args.data(), environ) == 0,
        "could not spawn isolated rejected Construct regression");
    int status = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    for (;;) {
        if (waitpid(child, &status, WNOHANG) == child) break;
        if (std::chrono::steady_clock::now() >= deadline) {
            kill(child, SIGKILL); waitpid(child, &status, 0);
            Require(false, "rejected Construct regression exceeded bounded process deadline");
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    Require(WIFEXITED(status) && WEXITSTATUS(status) == 0, "isolated rejected Construct regression failed");
}

void TestEarlyLocationCustody(const std::filesystem::path& host,
    const std::filesystem::path& method, const TemporaryDirectory& temporary) {
    const auto trace = temporary.Path / (std::getenv("TYE_TEST_DEFAULT_LOCATION_SYSTEM") ? "early-system-custody.lifecycle" : "early-custody.lifecycle");
    const auto before = RetainedHostRootRegistrySnapshotForTesting();
    Require(::setenv("TYE_TEST_DEFAULT_ROOT_EARLY_CUSTODY", "1", 1) == 0 &&
        ::setenv("TYE_TEST_DEFAULT_LOCATION_PENDING", "1", 1) == 0 &&
        ::setenv("TYE_TEST_DEFAULT_ROOT_LIFECYCLE", trace.c_str(), 1) == 0, "early custody environment");
    auto result = StartDefaultOnJoinedThread(host, method);
    ::unsetenv("TYE_TEST_DEFAULT_ROOT_EARLY_CUSTODY");
    ::unsetenv("TYE_TEST_DEFAULT_LOCATION_PENDING");
    Require(!result && result.GetError().Code() == "runtime.test_early_custody_return", "expected finite early startup failure");
    Require(RetainedHostRootRegistrySnapshotForTesting().CodeLifetimesReleased ==
            before.CodeLifetimesReleased + 1,
        "failed StartMethod returned before its cooperative retained root joined");
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (RetainedHostRootRegistrySnapshotForTesting().CodeLifetimesReleased != before.CodeLifetimesReleased + 1 &&
        std::chrono::steady_clock::now() < end) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    const auto after = RetainedHostRootRegistrySnapshotForTesting();
    Require(after.CodeLifetimesReleased == before.CodeLifetimesReleased + 1 && after.Resident == 0 && after.Reserved == 0,
        "early return did not retire original Host custody");
    const auto evidence = ReadFile(trace);
    Require(CountLine(evidence, "root-retained") == 1 && CountLine(evidence, "root-destroyed") == 1 &&
        CountLine(evidence, "early-custody-before-cleanup-guard") == 1, "early custody/root destruction evidence");
    Require(CountLine(evidence, "location-object-construct") == 1 && CountLine(evidence, "location-object-destroy") == 1 &&
        CountLine(evidence, "location-service-stop") == 1 && CountLine(evidence, "location-service-release") == 1,
        "early return failed to drain the real factory object/service");
    Require(evidence.find("location-object-destroy") < evidence.find("location-service-stop") &&
        evidence.find("location-service-release") < evidence.find("root-destroyed"), "location exit dependency order");
    Require(::setenv("TYE_TEST_DEFAULT_LOCATION_PENDING", "1", 1) == 0, "normal custody environment");
    auto normal = StartDefaultOnJoinedThread(host, method);
    ::unsetenv("TYE_TEST_DEFAULT_LOCATION_PENDING");
    Require(normal.IsSuccess(), "normal Host stop failed with pending rollback object");
    const auto normalEnd = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (RetainedHostRootRegistrySnapshotForTesting().CodeLifetimesReleased != before.CodeLifetimesReleased + 2 &&
        std::chrono::steady_clock::now() < normalEnd) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    Require(RetainedHostRootRegistrySnapshotForTesting().CodeLifetimesReleased == before.CodeLifetimesReleased + 2,
        "normal Host root custody was not retired");
    const auto normalTrace = ReadFile(trace);
    Require(CountLine(normalTrace, "location-object-destroy") == 2 && CountLine(normalTrace, "root-destroyed") == 2 &&
        CountLine(normalTrace, "location-service-release") == 2, "normal root did not drain pending exactly once");
    ::unsetenv("TYE_TEST_DEFAULT_ROOT_LIFECYCLE");
}

void TestProcessMainLocationOwner(
    const std::filesystem::path& host,
    const std::filesystem::path& method,
    const TemporaryDirectory& temporary) {
    const auto normalTrace = temporary.Path / "process-main-normal.lifecycle";
    Require(::setenv("TYE_TEST_DEFAULT_ROOT_LIFECYCLE",
                normalTrace.c_str(), 1) == 0 &&
            ::setenv("TYE_TEST_DEFAULT_LOCATION_PENDING", "1", 1) == 0 &&
            ::setenv("TYE_TEST_DEFAULT_PROCESS_MAIN_OWNER", "1", 1) == 0,
        "process-main test environment");
    {
        Bootstrapper bootstrapper;
        auto started = StartWith(bootstrapper, host, method,
            {"--epochs", "1"});
        Require(started.IsSuccess(),
            "process-main normal start failed: " +
            (started ? std::string{} : std::string(started.GetError().Code()) + ": " +
                std::string(started.GetError().Message())));
    }
    const auto normal = ReadFile(normalTrace);
    for (const auto* event : {"process-main-open-owner",
             "process-main-drive-owner", "process-main-close-owner",
             "process-main-start-control-owner",
             "process-main-run-control-owner",
             "process-main-stop-control-owner", "root-destroyed"}) {
        Require(CountLine(normal, event) == 1,
            std::string("process-main normal lifecycle missing ") + event);
    }
    Require(normal.find("location-object-construct") <
                normal.find("location-object-destroy") &&
            normal.find("location-object-destroy") <
                normal.find("process-main-close-owner") &&
            normal.find("process-main-close-owner") <
                normal.find("root-destroyed"),
        "process-main object and service retirement order changed");

    const auto failureTrace = temporary.Path / "process-main-failure.lifecycle";
    Require(::setenv("TYE_TEST_DEFAULT_ROOT_LIFECYCLE",
                failureTrace.c_str(), 1) == 0 &&
            ::setenv("TYE_TEST_DEFAULT_ROOT_EARLY_CUSTODY", "1", 1) == 0,
        "process-main failure environment");
    {
        Bootstrapper bootstrapper;
        auto rejected = StartWith(bootstrapper, host, method,
            {"--epochs", "1"});
        RequireError(rejected, "runtime.test_early_custody_return");
    }
    const auto deadline = std::chrono::steady_clock::now() +
        std::chrono::seconds(5);
    while (CountLine(ReadFile(failureTrace), "root-destroyed") == 0 &&
           std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    const auto failure = ReadFile(failureTrace);
    for (const auto* event : {"process-main-open-owner",
             "process-main-close-owner", "root-destroyed"}) {
        Require(CountLine(failure, event) == 1,
            std::string("process-main failed start leaked ") + event);
    }
    ::unsetenv("TYE_TEST_DEFAULT_ROOT_EARLY_CUSTODY");

    const auto openFailureTrace = temporary.Path /
        "process-main-open-rejected.lifecycle";
    Require(::setenv("TYE_TEST_DEFAULT_ROOT_LIFECYCLE",
                openFailureTrace.c_str(), 1) == 0 &&
            ::setenv("TYE_TEST_PROCESS_MAIN_OPEN_FAIL", "1", 1) == 0,
        "process-main open failure environment");
    {
        Bootstrapper bootstrapper;
        const auto began = std::chrono::steady_clock::now();
        auto rejected = StartWith(bootstrapper, host, method,
            {"--epochs", "1"});
        RequireError(rejected, "runtime.test_process_main_open_failed");
        Require(std::chrono::steady_clock::now() - began <
                std::chrono::seconds(3),
            "process-main open failure did not terminate within its bound");
    }
    Require(CountLine(ReadFile(openFailureTrace), "root-destroyed") == 1,
        "process-main open failure retained an unopened Host root");
    ::unsetenv("TYE_TEST_PROCESS_MAIN_OPEN_FAIL");

    const auto blockedTrace = temporary.Path /
        "process-main-close-blocked.lifecycle";
    Require(::setenv("TYE_TEST_DEFAULT_ROOT_LIFECYCLE",
                blockedTrace.c_str(), 1) == 0 &&
            ::setenv("TYE_TEST_PROCESS_MAIN_CLOSE_BLOCK", "1", 1) == 0,
        "process-main close failure environment");
    {
        Bootstrapper bootstrapper;
        const auto began = std::chrono::steady_clock::now();
        auto blocked = StartWith(bootstrapper, host, method,
            {"--epochs", "1"});
        RequireError(blocked, "runtime.host_root_retained");
        Require(std::chrono::steady_clock::now() - began <
                std::chrono::seconds(5),
            "process-main close failure exceeded its bounded return");
    }
    const auto blockedEvidence = ReadFile(blockedTrace);
    Require(CountLine(blockedEvidence, "process-main-open-owner") == 1 &&
            CountLine(blockedEvidence, "process-main-close-owner") == 0 &&
            CountLine(blockedEvidence, "root-retained") == 1 &&
            CountLine(blockedEvidence, "root-destroyed") == 0,
        "process-main close failure did not pin its unclosed Host root");
    ::unsetenv("TYE_TEST_PROCESS_MAIN_CLOSE_BLOCK");
    ::unsetenv("TYE_TEST_DEFAULT_PROCESS_MAIN_OWNER");
    ::unsetenv("TYE_TEST_DEFAULT_LOCATION_PENDING");
    ::unsetenv("TYE_TEST_DEFAULT_ROOT_LIFECYCLE");
}

void TestDefaultGraphExport(
    const std::filesystem::path& host,
    const std::filesystem::path& method,
    const TemporaryDirectory& temporary) {
    struct RestoreEnvironment {
        std::optional<std::string> Export, Lifecycle;
        static std::optional<std::string> Read(const char* name) {
            const auto* value = std::getenv(name);
            return value ? std::optional<std::string>(value) : std::nullopt;
        }
        RestoreEnvironment() : Export(Read("TYE_TEST_HOST_DAG_EXPORT")),
            Lifecycle(Read("TYE_TEST_DEFAULT_ROOT_LIFECYCLE")) {}
        ~RestoreEnvironment() {
            const auto restore = [](const char* name, const auto& value) {
                if (value) ::setenv(name, value->c_str(), 1); else ::unsetenv(name);
            };
            restore("TYE_TEST_HOST_DAG_EXPORT", Export);
            restore("TYE_TEST_DEFAULT_ROOT_LIFECYCLE", Lifecycle);
        }
    } restore;
    struct FileSizeLimit {
        struct rlimit Previous{};
        struct sigaction PreviousSignal{};
        FileSizeLimit() {
            Require(::getrlimit(RLIMIT_FSIZE, &Previous) == 0 &&
                (Previous.rlim_cur == RLIM_INFINITY || Previous.rlim_cur >= 1024),
                "export file-limit probe requires at least 1024 bytes of original file quota");
            struct sigaction ignored{};
            ignored.sa_handler = SIG_IGN;
            sigemptyset(&ignored.sa_mask);
            Require(::sigaction(SIGXFSZ, &ignored, &PreviousSignal) == 0, "export SIGXFSZ setup failed");
            auto limited = Previous; limited.rlim_cur = 1024;
            Require(::setrlimit(RLIMIT_FSIZE, &limited) == 0, "export file quota setup failed");
        }
        ~FileSizeLimit() {
            Require(::setrlimit(RLIMIT_FSIZE, &Previous) == 0 &&
                ::sigaction(SIGXFSZ, &PreviousSignal, nullptr) == 0, "export file quota restoration failed");
        }
    };
    const auto baseline = RetainedHostRootRegistrySnapshotForTesting();
    Require(baseline.Reserved == 0 && baseline.Resident == 0, "export requires an idle root registry");
    unsigned attempts = 0;
    const auto run = [&](const std::filesystem::path& output, std::string_view expected,
                         bool limited = false, bool worker = false) {
        const auto trace = temporary.Path / ("export-" + std::to_string(++attempts) + ".lifecycle");
        Require(::setenv("TYE_TEST_HOST_DAG_EXPORT", output.c_str(), 1) == 0 &&
            ::setenv("TYE_TEST_DEFAULT_ROOT_LIFECYCLE", trace.c_str(), 1) == 0, "export environment setup failed");
        std::optional<Result<BootstrapReport>> result;
        {
            std::optional<FileSizeLimit> quota;
            if (limited) quota.emplace();
            if (worker) result.emplace(StartDefaultOnJoinedThread(host, method));
            else {
                Bootstrapper bootstrapper;
                result.emplace(StartWith(bootstrapper, host, method, {"--epochs", "1"}));
            }
        }
        if (expected.empty()) Require(bool(*result), result->IsSuccess() ? "" : result->GetError().Message());
        else RequireError(*result, std::string(expected));
        const auto after = RetainedHostRootRegistrySnapshotForTesting();
        const auto lifecycle = ReadFile(trace);
        Require(after.Reserved == baseline.Reserved && after.Resident == baseline.Resident &&
            after.Retained == baseline.Retained && after.CodeLifetimesReleased == baseline.CodeLifetimesReleased &&
            CountLine(lifecycle, "root-retained") == 0 && CountLine(lifecycle, "root-destroyed") == 1,
            "export result returned without releasing its original Host root");
#if defined(__APPLE__)
        if (!worker) Require(CountLine(lifecycle, "process-main-open-owner") == 1 &&
            CountLine(lifecycle, "process-main-close-owner") == 1 &&
            lifecycle.rfind("process-main-close-owner") < lifecycle.rfind("root-destroyed"),
            "export failure/success did not close the physical process-main owner first");
#endif
        std::cout << "default-export attempt=" << attempts << " result="
            << (*result ? "success" : result->GetError().Code())
            << " limited=" << limited << " worker=" << worker << " root_released=1\n";
    };
    const auto fresh = temporary.Path / "fresh.json";
    run(fresh, {});
    const auto original = ReadFile(fresh);
    Require(original.size() > 1024 && original.starts_with("{\"schemaVersion\":1,"),
        "default Host did not emit a real diagnostic JSON larger than the fault quota");
    run(fresh, "diagnostic.export_open_failed");
    Require(ReadFile(fresh) == original, "exclusive export overwrote prior diagnostic evidence");
    const auto sentinel = temporary.Path / "existing.json";
    const std::string preserved("preserved\0evidence\n", 19);
    std::ofstream(sentinel, std::ios::binary).write(preserved.data(), preserved.size());
    run(sentinel, "diagnostic.export_open_failed");
    Require(ReadFile(sentinel) == preserved, "exclusive export changed existing arbitrary bytes");
    const auto missing = temporary.Path / "missing" / "retry.json";
    run(missing, "diagnostic.export_open_failed");
    Require(!std::filesystem::exists(missing), "failed export created an undeclared parent/output");
    std::filesystem::create_directory(missing.parent_path());
    run(missing, {});
    const auto partial = temporary.Path / "partial.json";
    run(partial, "diagnostic.export_write_failed", true);
    Require(std::filesystem::exists(partial) && std::filesystem::file_size(partial) <= 1024,
        "file quota did not exercise a bounded real export write failure");
    const auto partialBytes = ReadFile(partial);
    run(partial, "diagnostic.export_open_failed");
    Require(ReadFile(partial) == partialBytes, "retry replaced the prior partial evidence file");
    run(temporary.Path / "worker-retry.json", {}, false, true);
    const std::filesystem::path artifact(TYE_TEST_CORE_GRAPH_JSON);
    std::filesystem::create_directories(artifact.parent_path());
    std::filesystem::copy_file(fresh, artifact, std::filesystem::copy_options::overwrite_existing);
    Require(ReadFile(artifact) == original, "JSON consumer artifact changed original export bytes");
}

void TestColdRootCleanup(
    const std::filesystem::path& host,
    const std::filesystem::path& method,
    const TemporaryDirectory& temporary) {
    // The configuration is valid; ProjectSession rejects the existing module
    // manifest after RuntimeControl construction, before its Start can run.
    const auto configuration = temporary.Path / "cold-runtime.json";
    std::filesystem::create_directories(temporary.Path / "Project");
    std::ofstream(temporary.Path / "project-manager.module.json")
        << R"({"schemaVersion":9})";
    std::ofstream(configuration) << R"({"schemaVersion":4,
        "projectManager":{"manifest":"project-manager.module.json",
            "projectRoot":"Project","restartOnChange":false}})";
    const auto baseline = RetainedHostRootRegistrySnapshotForTesting();
    Require(baseline.Reserved == 0 && baseline.Resident == 0,
        "cold-root regression requires an idle registry");
    for (const bool onWorker : {false, true}) {
        const auto trace = temporary.Path /
            (onWorker ? "cold-root-worker.lifecycle" : "cold-root-main.lifecycle");
        Require(::setenv("TYE_TEST_DEFAULT_ROOT_LIFECYCLE", trace.c_str(), 1) == 0,
            "cold-root trace environment");
        for (unsigned attempt = 1; attempt != 3; ++attempt) {
            std::optional<Result<BootstrapReport>> result;
            const auto invoke = [&] {
                Bootstrapper bootstrapper;
                result.emplace(StartWith(bootstrapper, host, method,
                    {"--epochs", "1", "--runtime-config", configuration.string()}));
            };
            if (onWorker) {
                std::thread lifecycle(invoke);
                lifecycle.join();
            } else invoke();
            Require(result.has_value(), "cold-root invocation returned no result");
            const auto after = RetainedHostRootRegistrySnapshotForTesting();
            const auto evidence = ReadFile(trace);
            std::cout << "cold-root owner=" << (onWorker ? "worker" : "main")
                << " attempt=" << attempt << " result="
                << (*result ? "success" : result->GetError().Code())
                << " retained=" << after.Retained - baseline.Retained
                << " resident=" << after.Resident
                << " destroyed=" << CountLine(evidence, "root-destroyed") << '\n';
            RequireError(*result, "module_manifest.schema_version_unsupported");
            Require(after.Reserved == baseline.Reserved &&
                    after.Resident == baseline.Resident &&
                    after.Retained == baseline.Retained &&
                    after.CodeLifetimesReleased == baseline.CodeLifetimesReleased &&
                    CountLine(evidence, "root-retained") == 0 &&
                    CountLine(evidence, "root-destroyed") == attempt,
                "a never-started RuntimeControl retained its Host dependency root");
#if defined(__APPLE__)
            if (!onWorker) Require(
                CountLine(evidence, "process-main-open-owner") == attempt &&
                CountLine(evidence, "process-main-close-owner") == attempt &&
                evidence.rfind("process-main-close-owner") < evidence.rfind("root-destroyed"),
                "cold-root cleanup did not close the physical process-main owner first");
#endif
        }
    }
    const auto trace = temporary.Path / "cold-root-retained.lifecycle";
    const auto blocker = temporary.Path / "cold-root.block";
    std::ofstream(blocker) << "blocked";
    Require(::setenv("TYE_TEST_DEFAULT_ROOT_LIFECYCLE", trace.c_str(), 1) == 0 &&
            ::setenv("TYE_TEST_DEFAULT_ROOT_STOP_BLOCKER", blocker.c_str(), 1) == 0,
        "cold retained-root environment");
    std::optional<Result<BootstrapReport>> retainedResult;
    std::thread lifecycle([&] {
        Bootstrapper bootstrapper;
        retainedResult.emplace(StartWith(bootstrapper, host, method,
            {"--epochs", "1", "--runtime-config", configuration.string()}));
    });
    lifecycle.join();
    const auto blocked = RetainedHostRootRegistrySnapshotForTesting();
    const auto blockedTrace = ReadFile(trace);
    // Release the valid blocker before asserting, including on a failure path.
    std::filesystem::remove(blocker);
    ::unsetenv("TYE_TEST_DEFAULT_ROOT_STOP_BLOCKER");
    tye::bootstrap::NotifyRetainedHostRootProgressForTesting();
    Require(retainedResult.has_value(), "retained cold-root result missing");
    RequireError(*retainedResult, "runtime.host_root_retained");
    Require(blocked.Resident == 1 && blocked.Retained == baseline.Retained + 1 &&
            CountLine(blockedTrace, "root-retained") == 1 &&
            CountLine(blockedTrace, "root-destroyed") == 0,
        "a blocked cold Host lost its complete root");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    auto settled = RetainedHostRootRegistrySnapshotForTesting();
    while ((settled.Resident != 0 || settled.Reserved != 0 ||
            settled.ActiveCallbackWorkers != 0 ||
            settled.CodeLifetimesReleased != baseline.CodeLifetimesReleased + 1) &&
            std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        settled = RetainedHostRootRegistrySnapshotForTesting();
    }
    const auto releasedTrace = ReadFile(trace);
    Require(settled.Resident == 0 && settled.Reserved == 0 &&
            settled.ActiveCallbackWorkers == 0 &&
            settled.Reaped == baseline.Reaped + 1 &&
            settled.CodeLifetimesReleased == baseline.CodeLifetimesReleased + 1 &&
            CountLine(releasedTrace, "root-destroyed") == 1 &&
            CountLine(releasedTrace, "finalize-return") == 1,
        "retained cold Host did not return its root and code lease after owner handoff");
    ::unsetenv("TYE_TEST_DEFAULT_ROOT_LIFECYCLE");
}

std::weak_ptr<const void>* ObservedStartMethodCode = nullptr;
void ObserveStartMethodCode(const std::shared_ptr<const void>& code) noexcept {
    if (ObservedStartMethodCode) *ObservedStartMethodCode = code;
}

void TestFailedLoadCleanupCustody(
    const std::filesystem::path& host,
    const std::filesystem::path& method,
    const TemporaryDirectory& temporary, bool ownerFailure = false) {
    const auto project = temporary.Path / "Project";
    std::filesystem::create_directories(project / ".tye");
    std::filesystem::create_directories(project / "Assets");
    const std::filesystem::path provider(TYE_TEST_PROJECT_MANAGER_PATH);
    std::filesystem::copy_file(provider, temporary.Path / provider.filename());
    std::filesystem::copy_file(provider.string() + ".manifest.json", temporary.Path / "project-manager.module.json");
    std::ofstream(project / ".tye/project.json") << R"({"schemaVersion":1,"id":"test.failed-load-custody",
        "name":"Failed load custody","defaultLaunchProfile":"profile.json"})";
    std::ofstream(project / "profile.json") << R"({"schemaVersion":3,"id":"test","modules":[],"staticInstall":[],"worlds":[]})";
    const auto configuration = temporary.Path / "runtime.json";
    std::ofstream(configuration) << R"({"schemaVersion":4,"projectManager":{"manifest":"project-manager.module.json",
        "projectRoot":"Project","restartOnChange":false}})";
    const auto trace = temporary.Path / "failed-load.lifecycle";
    const auto shadows = [&] {
        std::size_t count = 0;
        const auto folder = temporary.Path / ".tye_hot_reload";
        if (std::filesystem::exists(folder)) for (const auto& entry : std::filesystem::recursive_directory_iterator(folder))
            if (entry.is_regular_file() && entry.path().filename().string().find(".g1.") != std::string::npos) ++count;
        return count;
    };
    const auto before = RetainedHostRootRegistrySnapshotForTesting();
    Require(before.Resident == 0 && before.Reserved == 0, "failed-load observation requires an idle root registry");
    Require(::setenv("TYE_TEST_DEFAULT_ROOT_LIFECYCLE", trace.c_str(), 1) == 0 &&
        ::setenv("TYE_TEST_MODULE_CANDIDATE_ALLOCATION_FAILURE",
            ownerFailure ? "implementation_owner" : "load_services,retire_shadow", 1) == 0,
        "failed-load observation environment");
    std::optional<Result<BootstrapReport>> result;
    std::weak_ptr<const void> implementation;
    ObservedStartMethodCode = &implementation;
    tye::bootstrap::SetStartMethodCodeLifetimeHookForTesting(&ObserveStartMethodCode);
    std::thread caller([&] {
        Bootstrapper bootstrapper;
        result.emplace(StartWith(bootstrapper, host, method, {"--epochs", "1", "--runtime-config", configuration.string()}));
    });
    caller.join();
    tye::bootstrap::SetStartMethodCodeLifetimeHookForTesting(nullptr);
    ObservedStartMethodCode = nullptr;
    const auto blocked = RetainedHostRootRegistrySnapshotForTesting();
    const auto blockedTrace = ReadFile(trace);
    const auto pending = shadows();
    const bool implementationPinned = !implementation.expired();
    ::unsetenv("TYE_TEST_MODULE_CANDIDATE_ALLOCATION_FAILURE");
    tye::bootstrap::NotifyRetainedHostRootProgressForTesting();
    Require(result && !*result, "failed-load observation unexpectedly started");
    std::cout << "failed_load_custody code=" << result->GetError().Code() << " shadows_before=" << pending
        << " roots_before=" << blocked.Resident << " destroyed_before=" << CountLine(blockedTrace, "root-destroyed")
        << " unloaded_before=" << CountLine(blockedTrace, "dso-unloaded")
        << " implementation_pin_before=" << !implementation.expired() << '\n';
    // A second actual invocation supplies the original ModuleManager pump if
    // the implementation image and its retained registry remain available.
    std::thread retry([&] {
        Bootstrapper bootstrapper;
        auto started = StartWith(bootstrapper, host, method, {"--epochs", "1"});
        Require(started.IsSuccess(), "failed-load observation's independent normal retry failed");
    });
    retry.join();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (shadows() && std::chrono::steady_clock::now() < deadline) {
        tye::bootstrap::NotifyRetainedHostRootProgressForTesting();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const auto finalTrace = ReadFile(trace);
    std::cout << "failed_load_custody shadows_after=" << shadows()
        << " roots_after=" << RetainedHostRootRegistrySnapshotForTesting().Resident
        << " destroyed_after=" << CountLine(finalTrace, "root-destroyed")
        << " unloaded_after=" << CountLine(finalTrace, "dso-unloaded")
        << " implementation_pin_after=" << !implementation.expired() << '\n';
    ::unsetenv("TYE_TEST_DEFAULT_ROOT_LIFECYCLE");
    Require(result->GetError().Code() == (ownerFailure ? "module.generation_wrapper_allocation_failed" :
                "module.generation_services_allocation_failed") &&
        pending == (ownerFailure ? 0u : 1u) && implementationPinned == !ownerFailure &&
        shadows() == 0 && implementation.expired(),
        "a retained failed generation lost its original implementation code pin or final cleanup ownership");
}

void TestProjectOpenCleanup(
    const std::filesystem::path& host,
    const std::filesystem::path& method,
    const TemporaryDirectory& temporary) {
    const auto project = temporary.Path / "Project";
    std::filesystem::create_directories(project / ".tye");
    std::filesystem::create_directories(project / "Assets");
    const std::filesystem::path provider(TYE_TEST_PROJECT_MANAGER_PATH);
    std::filesystem::copy_file(provider, temporary.Path / provider.filename());
    std::filesystem::copy_file(provider.string() + ".manifest.json",
        temporary.Path / "project-manager.module.json");
    std::ofstream(project / ".tye/project.json") << R"({"schemaVersion":1,
        "id":"test.open-cleanup","name":"Open cleanup",
        "defaultLaunchProfile":"profile.json"})";
    // The provider creates a session. Host CompletePlan subsequently rejects
    // this otherwise well-formed selection's unknown catalog.
    std::ofstream(project / "profile.json") << R"({"schemaVersion":3,"id":"test",
        "resources":{"assetRoot":"Assets","updates":{"watch":false,
        "pollMilliseconds":1,"maxPendingMiB":8,"maxPendingMiBPerSource":4,
        "maxConcurrentPrepares":1,"dirtyPolicy":"reject"},
        "dataCatalogs":[],"importers":[],"representations":[{
        "stableType":"0000000000000001","representation":"0000000000000002",
        "recipe":"0000000000000003","catalogId":"missing","codecId":"0000000000000000"}]},
        "modules":[],"staticInstall":[],"worlds":[]})";
    const auto configuration = temporary.Path / "runtime.json";
    std::ofstream(configuration) << R"({"schemaVersion":4,
        "projectManager":{"manifest":"project-manager.module.json",
        "projectRoot":"Project","restartOnChange":false}})";
    const auto baseline = RetainedHostRootRegistrySnapshotForTesting();
    Require(baseline.Resident == 0 && baseline.Reserved == 0,
        "project-open regression requires an idle registry");
    const auto trace = temporary.Path / "project-open.lifecycle";
    Require(::setenv("TYE_TEST_DEFAULT_ROOT_LIFECYCLE", trace.c_str(), 1) == 0 &&
            ::setenv("TYE_TEST_PROJECT_MANAGER_FAILURE", "close", 1) == 0,
        "project-open failure environment");
    std::optional<Result<BootstrapReport>> result;
    std::thread lifecycle([&] {
        Bootstrapper bootstrapper;
        result.emplace(StartWith(bootstrapper, host, method,
            {"--epochs", "1", "--runtime-config", configuration.string()}));
    });
    lifecycle.join();
    const auto blocked = RetainedHostRootRegistrySnapshotForTesting();
    const auto blockedTrace = ReadFile(trace);
    // Always release the finite failure before checking captured observations.
    ::unsetenv("TYE_TEST_PROJECT_MANAGER_FAILURE");
    tye::bootstrap::NotifyRetainedHostRootProgressForTesting();
    Require(result.has_value(), "project-open invocation returned no result");
    std::cout << "project-open result="
        << (result && *result ? "success" : result->GetError().Code())
        << " retained=" << blocked.Retained - baseline.Retained
        << " resident=" << blocked.Resident
        << " destroyed=" << CountLine(blockedTrace, "root-destroyed") << '\n';
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    auto settled = RetainedHostRootRegistrySnapshotForTesting();
    while ((settled.Resident != 0 || settled.Reserved != 0 ||
            settled.ActiveCallbackWorkers != 0 ||
            settled.CodeLifetimesReleased != baseline.CodeLifetimesReleased + 1) &&
            std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        settled = RetainedHostRootRegistrySnapshotForTesting();
    }
    RequireError(*result, "runtime.host_root_retained");
    Require(result->GetError().Message().find("project.session_close_retryable") !=
                std::string::npos &&
            blocked.Resident == 1 && blocked.Retained == baseline.Retained + 1 &&
            CountLine(blockedTrace, "root-retained") == 1 &&
            CountLine(blockedTrace, "root-destroyed") == 0,
        "a failed Open discarded the session whose Close is still blocked");
    const auto finalTrace = ReadFile(trace);
    Require(settled.Resident == 0 && settled.Reserved == 0 &&
            settled.ActiveCallbackWorkers == 0 &&
            settled.Reaped == baseline.Reaped + 1 &&
            settled.CodeLifetimesReleased == baseline.CodeLifetimesReleased + 1 &&
            CountLine(finalTrace, "root-destroyed") == 1 &&
            CountLine(finalTrace, "finalize-return") == 1,
        "failed-open session did not close and return its complete root after retry");
    ::unsetenv("TYE_TEST_DEFAULT_ROOT_LIFECYCLE");
}

void TestDefaultRootRetirement(
    const std::filesystem::path& host,
    const std::filesystem::path& defaultMethod,
    const TemporaryDirectory& temporary) {
    const auto blocker = temporary.Path / "default-root.block";
    const auto grantBlocker = temporary.Path / "default-root-grant.block";
    const auto lifecycle = temporary.Path / "default-root.lifecycle";
    const auto before = RetainedHostRootRegistrySnapshotForTesting();
    Require(
        before.Reserved == 0 && before.Resident == 0 && before.Capacity >= 2,
        "retained-root registry did not begin idle and bounded");
    std::ofstream(blocker) << "blocked";
    std::ofstream(grantBlocker) << "blocked";
    Require(::setenv("TYE_TEST_DEFAULT_ROOT_GRANT_BLOCKER", grantBlocker.c_str(), 1) == 0,
        "could not configure the Grant cleanup blocker");
    Require(
        ::setenv(
            "TYE_TEST_DEFAULT_ROOT_STOP_BLOCKER",
            blocker.c_str(),
            1) == 0,
        "could not configure the default root Stop blocker");
    Require(
        ::setenv(
            "TYE_TEST_DEFAULT_ROOT_LIFECYCLE",
            lifecycle.c_str(),
            1) == 0,
        "could not configure the default root lifecycle trace");

    const auto identified = [](const std::string& trace, std::string_view event) {
        std::map<std::string, std::size_t> counts;
        std::istringstream input(trace);
        std::string line;
        const auto prefix = std::string(event) + ":";
        while (std::getline(input, line))
            if (line.starts_with(prefix)) ++counts[line.substr(prefix.size())];
        return counts;
    };
    // Do not exit on intermediate assertion failure with either barrier held.
    // Capture observations, release both barriers, wait for cleanup, then assert.
    bool allStarted = true;
    std::size_t attemptedStarts = 0;
    std::size_t retainedStarts = 0;
    std::string firstStartupCode;
    std::string firstStartupMessage;
    for (std::size_t index = 0; index < before.Capacity; ++index) {
        ++attemptedStarts;
        const auto blocked =
            StartDefaultOnJoinedThread(host, defaultMethod);
        if (blocked || blocked.GetError().Code() != "runtime.host_root_retained") {
            allStarted = false;
            firstStartupCode = blocked ? "unexpected_success" : blocked.GetError().Code();
            firstStartupMessage = blocked ? "Expected the deliberate root blocker." : blocked.GetError().Message();
            break;
        }
        ++retainedStarts;
    }
    const auto retained = RetainedHostRootRegistrySnapshotForTesting();
    const auto retainedTrace = ReadFile(lifecycle);
    const bool retainedValid = allStarted &&
        retained.Reserved == 0 && retained.Resident == before.Capacity &&
            retained.Retained == before.Retained + before.Capacity &&
            retained.WorkerRunning &&
            CountLine(retainedTrace, "location-root-created") == before.Capacity &&
            CountLine(retainedTrace, "root-retained") == before.Capacity &&
            CountLine(retainedTrace, "root-destroyed") == 0 &&
            CountLine(retainedTrace, "dso-unloaded") == 0;
    const auto expectedOwners = identified(retainedTrace, "grant-retained");
    const bool ownersValid = expectedOwners.size() == before.Capacity &&
        std::all_of(expectedOwners.begin(), expectedOwners.end(), [](const auto& entry) {
            return !entry.first.empty() && entry.second == 1;
        }) && identified(retainedTrace, "grant-cleanup-enter").empty();

    bool capacityError = false;
    if (allStarted) {
        const auto exhausted = StartDefaultOnJoinedThread(host, defaultMethod);
        capacityError = !exhausted && exhausted.GetError().Code() == "runtime.host_root_capacity_exhausted";
    }
    const auto exhaustedSnapshot =
        RetainedHostRootRegistrySnapshotForTesting();
    const bool capacityValid = capacityError &&
        exhaustedSnapshot.Resident == before.Capacity &&
            exhaustedSnapshot.CapacityFailures == before.CapacityFailures + 1;

    std::error_code removeError;
    const bool stopReleased = std::filesystem::remove(blocker, removeError) && !removeError;
    const auto enteredDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    auto cleanupTrace = ReadFile(lifecycle);
    while (allStarted && identified(cleanupTrace, "grant-cleanup-enter") != expectedOwners &&
           std::chrono::steady_clock::now() < enteredDeadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        cleanupTrace = ReadFile(lifecycle);
    }
    const auto cleaning = RetainedHostRootRegistrySnapshotForTesting();
    const bool cleanupHeld = ownersValid && identified(cleanupTrace, "grant-cleanup-enter") == expectedOwners &&
        identified(cleanupTrace, "grant-cleanup-return").empty() &&
        identified(cleanupTrace, "grant-cleanup-timeout").empty() &&
        cleaning.Resident == before.Capacity && cleaning.Reaped == before.Reaped &&
        cleaning.CodeLifetimesReleased == before.CodeLifetimesReleased &&
        CountLine(cleanupTrace, "root-destroyed") == before.Capacity &&
        CountLine(cleanupTrace, "finalize-enter") == 0 && CountLine(cleanupTrace, "dso-unloaded") == 0;
    // root-destroyed above is intentionally only the destructor-body marker;
    // every real Grant owner is still inside its DSO cleanup callback here.
    removeError.clear();
    const bool grantReleased = std::filesystem::remove(grantBlocker, removeError) && !removeError;
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(8);
    auto settled = RetainedHostRootRegistrySnapshotForTesting();
    while ((settled.Resident != 0 || settled.WorkerRunning || settled.ActiveCallbackWorkers != 0 ||
            settled.CodeLifetimesReleased !=
                before.CodeLifetimesReleased + before.Capacity) &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        settled = RetainedHostRootRegistrySnapshotForTesting();
    }
    const auto settledTrace = ReadFile(lifecycle);
    static_cast<void>(::unsetenv("TYE_TEST_DEFAULT_ROOT_STOP_BLOCKER"));
    static_cast<void>(::unsetenv("TYE_TEST_DEFAULT_ROOT_GRANT_BLOCKER"));
    static_cast<void>(::unsetenv("TYE_TEST_DEFAULT_ROOT_LIFECYCLE"));
    // Report only after both barriers have been removed and cleanup observed.
    // A failed startup makes full-capacity assertions inapplicable; preserve
    // that first cause instead of presenting the final conjunction as a Grant
    // cleanup diagnosis. The original strict assertion remains unchanged.
    if (!allStarted || !retainedValid || !capacityValid || !cleanupHeld ||
        !stopReleased || !grantReleased || settled.Resident != 0 || settled.WorkerRunning ||
        settled.ActiveCallbackWorkers != 0 || settled.Reaped != before.Reaped + before.Capacity ||
        settled.CodeLifetimesReleased != before.CodeLifetimesReleased + before.Capacity) {
        std::cerr << "default-root-retirement stages: first="
                  << (allStarted ? "post-startup" : "startup")
                  << " attempted=" << attemptedStarts << " retainedStarts=" << retainedStarts
                  << " capacity=" << before.Capacity << " code=" << firstStartupCode
                  << " message=" << firstStartupMessage << '\n'
                  << "retainedValid=" << retainedValid << " capacityValid=" << capacityValid
                  << " cleanupHeld=" << cleanupHeld << " stopReleased=" << stopReleased
                  << " grantReleased=" << grantReleased << " resident=" << settled.Resident
                  << " workers=" << settled.ActiveCallbackWorkers << " reapedDelta="
                  << settled.Reaped - before.Reaped << " codeReleaseDelta="
                  << settled.CodeLifetimesReleased - before.CodeLifetimesReleased << '\n';
    }
    Require(
        retainedValid && capacityValid && stopReleased && grantReleased && cleanupHeld &&
        settled.Reserved == 0 && settled.Resident == 0 && !settled.WorkerRunning && settled.ActiveCallbackWorkers == 0 &&
            settled.Reaped == before.Reaped + before.Capacity &&
            settled.CodeLifetimesReleased ==
                before.CodeLifetimesReleased + before.Capacity &&
            CountLine(settledTrace, "root-destroyed") == before.Capacity &&
            identified(settledTrace, "grant-cleanup-enter") == expectedOwners &&
            identified(settledTrace, "grant-cleanup-return") == expectedOwners &&
            identified(settledTrace, "grant-cleanup-timeout").empty() &&
            CountLine(settledTrace, "finalize-enter") == 1 && CountLine(settledTrace, "finalize-return") == 1 &&
            settledTrace.rfind("grant-cleanup-return:") < settledTrace.find("finalize-enter\n") &&
            settledTrace.find("finalize-enter\n") < settledTrace.find("finalize-return\n") &&
            CountLine(settledTrace, "dso-unloaded") <= 1,
        "Grant owner cleanup/State.reset/finalization did not finish before every process-slot DSO lease returned");
    std::cout << "Grant cleanup owners=" << expectedOwners.size()
              << " held_code_releases=" << cleaning.CodeLifetimesReleased - before.CodeLifetimesReleased
              << " returned_code_releases=" << settled.CodeLifetimesReleased - before.CodeLifetimesReleased
              << " finalize_returns=" << CountLine(settledTrace, "finalize-return")
              << " active_workers=" << settled.ActiveCallbackWorkers << '\n';
}

}  // namespace

int RunNoncooperativeRootChild() {
    using namespace tye::bootstrap;
    static std::atomic<bool> entered{false};
    const auto services = RetainedHostRootServicesForProcess();
    HostRetainedRootToken blockedToken, readyToken;
    StartMethodError error{};
    Require(services.Reserve(services.Context, &blockedToken, &error) != 0 &&
                services.Reserve(services.Context, &readyToken, &error) != 0,
            "Could not reserve noncooperative root fixtures.");
    struct PermanentRoot final { std::mutex Mutex; std::condition_variable Condition; };
    auto blocked = std::make_shared<PermanentRoot>();
    std::weak_ptr<PermanentRoot> retained = blocked;
    Require(services.Retain(services.Context, blockedToken, std::move(blocked),
                [](const std::shared_ptr<void>& state) noexcept -> bool {
                    auto& root = *static_cast<PermanentRoot*>(state.get());
                    std::unique_lock lock(root.Mutex);
                    entered.store(true, std::memory_order_release);
                    root.Condition.wait(lock, [] { return false; });
                    return false;
                }, nullptr, std::make_shared<int>(2), &error) != 0,
            "Could not retain noncooperative callback.");
    const auto startDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!entered.load(std::memory_order_acquire) &&
           std::chrono::steady_clock::now() < startDeadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if (!entered.load(std::memory_order_acquire)) std::_Exit(2);
    Require(services.Retain(services.Context, readyToken, std::make_shared<int>(3),
                [](const std::shared_ptr<void>&) noexcept { return true; },
                nullptr, std::make_shared<int>(4), &error) != 0,
            "Could not retain ready callback beside permanent blocker.");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (SnapshotRetainedHostRoots().Reaped == 0 &&
           std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if (SnapshotRetainedHostRoots().Reaped != 1 || retained.expired()) std::_Exit(3);
    const auto settledDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    while (SnapshotRetainedHostRoots().ActiveCallbackWorkers != 1 &&
           std::chrono::steady_clock::now() < settledDeadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    const auto asleep = SnapshotRetainedHostRoots();
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    const auto idle = SnapshotRetainedHostRoots();
    if (idle.ActiveCallbackWorkers != 1 || idle.Resident != 1 ||
        idle.PumpPasses > asleep.PumpPasses + 1) std::_Exit(4);
    // Normal process exit must run the production atexit path within the
    // parent's deadline, while the permanent callback and full root stay live.
    return 0;
}

void TestNoncooperativeRootProcess(int argc, char** argv) {
    std::vector<char*> childArgs(argv, argv + argc);
    char mode[] = "retained-noncooperative-child";
    childArgs[1] = mode;
    childArgs.push_back(nullptr);
    pid_t child = -1;
    Require(posix_spawn(&child, argv[0], nullptr, nullptr, childArgs.data(), environ) == 0,
            "Could not spawn isolated retained-root probe.");
    int status = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    for (;;) {
        if (waitpid(child, &status, WNOHANG) == child) break;
        if (std::chrono::steady_clock::now() >= deadline) {
            kill(child, SIGKILL);
            waitpid(child, &status, 0);
            Require(false, "Noncooperative root blocked process-exit cleanup beyond its deadline.");
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    Require(WIFEXITED(status) && WEXITSTATUS(status) == 0,
            "Noncooperative root prevented independent ready-root progress or safe exit.");
}

void TestDefaultProjectFailureRoot(
    const std::filesystem::path& host,
    const std::filesystem::path& method,
    const std::filesystem::path& configuration,
    const std::filesystem::path& evidence) {
    const auto blocker = evidence / "import-root.block";
    const auto lifecycle = evidence / "import-root.lifecycle";
    const auto before = RetainedHostRootRegistrySnapshotForTesting();
    Require(before.Reserved == 0 && before.Resident == 0,
            "project failure observer must start with an idle registry");
    std::ofstream(blocker) << "hold only the retained callback for observation";
    Require(::setenv("TYE_TEST_DEFAULT_ROOT_STOP_BLOCKER", blocker.c_str(), 1) == 0 &&
            ::setenv("TYE_TEST_DEFAULT_ROOT_LIFECYCLE", lifecycle.c_str(), 1) == 0,
            "could not configure existing default-root observation hooks");
    std::optional<Result<BootstrapReport>> result;
    std::thread lifecycleThread([&] {
        Bootstrapper bootstrapper;
        result.emplace(StartWith(bootstrapper, host, method,
            {"--runtime-config", configuration.string(), "--epochs", "3"}));
    });
    lifecycleThread.join();
    Require(result.has_value(), "actual default StartMethod returned no result");
    Require(!*result, "import failure unexpectedly started successfully");
    const auto& failure = result->GetError();
    const bool wasRetained = failure.Code() == "runtime.host_root_retained";
    Require(wasRetained || failure.Code() == "runtime.startup_cleanup_blocked" ||
            failure.Code() == "system_host.command_bind_failed",
            "failed-start observer received an unrelated final error: " + std::string(failure.Code()));
    std::cout << "start-error: " << result->GetError().Code() << ": "
              << result->GetError().Message() << '\n';
    const auto retained = RetainedHostRootRegistrySnapshotForTesting();
    const auto retainedTrace = ReadFile(lifecycle);
    std::cout << "observed-branch: " << (wasRetained ? "retained" : "immediate") << '\n';
    std::cout << "retained: resident=" << retained.Resident << " reserved=" << retained.Reserved
              << " retained=" << retained.Retained << " released=" << retained.CodeLifetimesReleased
              << " pump=" << retained.PumpPasses << std::endl;
    if (wasRetained) {
        Require(retained.Reserved == 0 && retained.Resident == 1 &&
            retained.Retained == before.Retained + 1 && retained.WorkerRunning &&
            retained.CodeLifetimesReleased == before.CodeLifetimesReleased &&
            CountLine(retainedTrace, "root-retained") == 1 &&
            CountLine(retainedTrace, "root-destroyed") == 0 &&
            CountLine(retainedTrace, "dso-unloaded") == 0,
            "actual failed-start root and default DSO pin were not retained together");
    } else {
        Require(retained.Reserved == 0 && retained.Resident == 0 &&
                retained.Retained == before.Retained && retained.Reaped == before.Reaped &&
                retained.CodeLifetimesReleased == before.CodeLifetimesReleased &&
                CountLine(retainedTrace, "root-retained") == 0 &&
                CountLine(retainedTrace, "root-destroyed") == 1,
                "immediate failed-start cleanup left a retained root or registry ownership");
    }
    std::error_code removal;
    Require(std::filesystem::remove(blocker, removal) && !removal,
            "could not release the retained-callback observation blocker");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    auto settled = RetainedHostRootRegistrySnapshotForTesting();
    while ((settled.Reserved != 0 || settled.Resident != 0 || settled.WorkerRunning ||
            settled.ActiveCallbackWorkers != 0 ||
            settled.CodeLifetimesReleased != before.CodeLifetimesReleased + wasRetained) &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        settled = RetainedHostRootRegistrySnapshotForTesting();
    }
    const auto trace = ReadFile(lifecycle);
    std::cout << "settled: resident=" << settled.Resident << " reserved=" << settled.Reserved
              << " reaped=" << settled.Reaped << " released=" << settled.CodeLifetimesReleased
              << " workers=" << settled.ActiveCallbackWorkers << " running=" << settled.WorkerRunning
              << " pump=" << settled.PumpPasses << '\n' << trace << std::flush;
    static_cast<void>(::unsetenv("TYE_TEST_DEFAULT_ROOT_STOP_BLOCKER"));
    static_cast<void>(::unsetenv("TYE_TEST_DEFAULT_ROOT_LIFECYCLE"));
    Require(settled.Reserved == 0 && settled.Resident == 0 && !settled.WorkerRunning &&
            settled.ActiveCallbackWorkers == 0 &&
            settled.Retained == before.Retained + wasRetained &&
            settled.Reaped == before.Reaped + wasRetained &&
            settled.CodeLifetimesReleased == before.CodeLifetimesReleased + wasRetained &&
            CountLine(trace, "root-retained") == static_cast<std::size_t>(wasRetained) &&
            CountLine(trace, "root-destroyed") == 1 &&
            CountLine(trace, "dso-unloaded") <= 1,
            "failed-start root did not autonomously return its registry slot and DSO pin");
    // A loader may retain its mapping; the registry pin counter, not dlclose
    // mapping disappearance, proves code-lifetime ownership was returned.
    Require(CountLine(trace, "dso-unloaded") == 0 ||
            trace.find("root-destroyed") < trace.find("dso-unloaded"),
            "default DSO unloaded before its retained root was destroyed");
}

int main(int argc, char* argv[]) {
    if (argc == 6 && std::string_view(argv[1]) == "default-project-failure-root") {
        TestDefaultProjectFailureRoot(argv[2], argv[3], argv[4], argv[5]);
        return EXIT_SUCCESS;
    }
    if (argc != 10) {
        std::cerr << "usage: bootstrapper_start_method_tests MODE HOST "
                     "DEFAULT VERIFICATION FIXTURE NULL INVALID ENTRY_FAILURE LEGACY\n";
        return EXIT_FAILURE;
    }

    const std::string mode(argv[1]);
    if (mode == "retained-noncooperative-child") return RunNoncooperativeRootChild();
    if (mode == "retained-noncooperative") {
        TestNoncooperativeRootProcess(argc, argv);
        return EXIT_SUCCESS;
    }
    const std::filesystem::path host(argv[2]);
    const std::filesystem::path defaultMethod(argv[3]);
    const std::filesystem::path verification(argv[4]);
    const std::filesystem::path fixture(argv[5]);
    const std::filesystem::path nullInterface(argv[6]);
    const std::filesystem::path invalidDescription(argv[7]);
    const std::filesystem::path entryFailure(argv[8]);
    const std::filesystem::path legacyEntry(argv[9]);
    TemporaryDirectory temporary;

    if (mode == "success") {
        TestSuccessAndSingleAttempt(host, verification);
    } else if (mode == "selection-errors") {
        TestSelectionErrors(host, verification, defaultMethod, temporary);
    } else if (mode == "null-interface") {
        TestInterfaceError(
            host,
            nullInterface,
            "bootstrap.start_method_interface_invalid");
    } else if (mode == "invalid-description") {
        TestInterfaceError(
            host,
            invalidDescription,
            "bootstrap.start_method_description_invalid");
    } else if (mode == "entry-failure") {
        TestInterfaceError(host, entryFailure, "fixture.entry_failed");
    } else if (mode == "legacy-entry") {
        TestInterfaceError(
            host,
            legacyEntry,
            "bootstrap.start_method_entry_missing");
    } else if (mode == "lifecycle-success") {
        TestSuccessfulLifecycle(host, fixture, temporary);
    } else if (mode == "lifecycle-failure") {
        TestFailedLifecycle(host, fixture, temporary);
        TestRetainedSessionBoundary();
    } else if (mode == "lifecycle-blocked") {
        TestBlockedLifecycleRetainsCode(host, fixture, temporary);
    } else if (mode == "lifecycle-root-retained") {
        TestBlockedRootRetainsCode(host, fixture, temporary);
    } else if (mode == "default-root-retirement") {
        TestDefaultRootRetirement(host, defaultMethod, temporary);
    } else if (mode == "default-graph-export") {
        TestDefaultGraphExport(host, defaultMethod, temporary);
    } else if (mode == "default-root-cold-cleanup") {
        TestColdRootCleanup(host, defaultMethod, temporary);
    } else if (mode == "default-root-project-open-cleanup") {
        TestProjectOpenCleanup(host, defaultMethod, temporary);
    } else if (mode == "default-root-failed-load-custody" || mode == "default-root-implementation-owner-failure") {
        TestFailedLoadCleanupCustody(host, defaultMethod, temporary, mode == "default-root-implementation-owner-failure");
    } else if (mode == "default-root-early-custody") {
        TestRejectedLocationCustodyProcess(argc, argv);
        TestEarlyLocationCustody(host, defaultMethod, temporary);
        Require(::setenv("TYE_TEST_DEFAULT_LOCATION_SYSTEM", "1", 1) == 0, "System custody environment");
        TestRejectedLocationCustodyProcess(argc, argv);
        TestEarlyLocationCustody(host, defaultMethod, temporary);
        ::unsetenv("TYE_TEST_DEFAULT_LOCATION_SYSTEM");
        TestProcessMainLocationOwner(host, defaultMethod, temporary);
    } else if (mode == "default-root-rejected-custody-child") {
        TestRejectedLocationCustody(host, defaultMethod, temporary);
    } else {
        std::cerr << "unknown test mode: " << mode << '\n';
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
