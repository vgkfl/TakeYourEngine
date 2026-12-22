#include "ProcessService.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <climits>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <Bootstrapper/include/coreOnly/tye/bootstrapper/ProcessServiceTestHooks.hpp>
#include <common/include/coreOnly/tye/common/CheckedIdentity.hpp>

#if defined(__APPLE__)
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <poll.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;
#endif

namespace tye::bootstrap {
namespace {

#if !defined(__APPLE__)
template <typename T>
Result<T> UnsupportedPlatform() {
    return Result<T>::Failure(
        "bootstrap.process.platform_unsupported",
        "Process launching is currently implemented only for macOS.");
}
#endif

#if defined(__APPLE__)
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

constexpr std::array RestartBackoff{
    100ms,
    200ms,
    400ms,
    800ms,
    1600ms,
    2000ms,
};
constexpr auto StableRunDuration = 10s;
constexpr auto StopGracePeriod = 2s;
constexpr auto KillReapTimeout = 1s;
constexpr auto DetachedHandshakeTimeout = 5s;
constexpr auto DetachedCleanupTimeout = 500ms;
constexpr auto MonitorInterval = 10ms;
constexpr std::size_t ManagedProcessCapacity = 256;
constexpr std::size_t LateReapCapacity = 256;
constexpr std::size_t MaximumCapturedOutputBytes = 64 * 1024;
std::atomic<bool> ManagedReapingPausedForTesting{false};
std::atomic<std::size_t> ManagedProcessLimitForTesting{
    ManagedProcessCapacity};
std::atomic<std::size_t> LateReapLimitForTesting{LateReapCapacity};
std::atomic<bool> FailNextManagedLaunchCommitForTesting{false};
std::atomic<bool> FailNextRestartCommitForTesting{false};

template <typename Function>
class ScopeExit final {
public:
    explicit ScopeExit(Function function) noexcept
        : _function(std::move(function)) {}

    ~ScopeExit() noexcept {
        if (_active) _function();
    }

    ScopeExit(const ScopeExit&) = delete;
    ScopeExit& operator=(const ScopeExit&) = delete;

    void Release() noexcept { _active = false; }

private:
    Function _function;
    bool _active = true;
};

template <typename Function>
ScopeExit(Function) -> ScopeExit<Function>;

enum class DetachedTestDelay : std::uint8_t {
    None,
    BeforeSpawned,
    AfterAck,
    BeforeExec,
};

DetachedTestDelay RequestedDetachedTestDelay() noexcept {
    const auto* value = std::getenv("TYE_TEST_DETACHED_DELAY");
    if (value == nullptr) return DetachedTestDelay::None;
    if (std::strcmp(value, "before-spawned") == 0) {
        return DetachedTestDelay::BeforeSpawned;
    }
    if (std::strcmp(value, "after-ack") == 0) {
        return DetachedTestDelay::AfterAck;
    }
    if (std::strcmp(value, "before-exec") == 0) {
        return DetachedTestDelay::BeforeExec;
    }
    return DetachedTestDelay::None;
}

void ApplyDetachedTestDelay(
    DetachedTestDelay configured,
    DetachedTestDelay stage) noexcept {
    if (configured != stage) return;
    struct timespec delay{0, 500'000'000};
    struct timespec remaining{};
    while (::nanosleep(&delay, &remaining) != 0 && errno == EINTR) {
        delay = remaining;
    }
}

bool ContainsNull(const std::string& value) {
    return value.find('\0') != std::string::npos;
}

Result<ProcessLaunchRequest> ValidateRequest(ProcessLaunchRequest request) {
    if (request.InheritedDescriptor != -1 &&
        (request.InheritedDescriptor < 3 || ::fcntl(request.InheritedDescriptor, F_GETFD) < 0)) {
        return Result<ProcessLaunchRequest>::Failure("bootstrap.process.descriptor_invalid",
            "An inherited descriptor must be open and outside the standard streams.");
    }
    if (request.Executable.empty()) {
        return Result<ProcessLaunchRequest>::Failure(
            "bootstrap.process.executable_missing",
            "A process executable path is required.");
    }
    if (ContainsNull(request.Executable.native())) {
        return Result<ProcessLaunchRequest>::Failure(
            "bootstrap.process.executable_invalid",
            "A process executable path cannot contain embedded null bytes.");
    }
    if (request.WorkingDirectory && ContainsNull(request.WorkingDirectory->native())) {
        return Result<ProcessLaunchRequest>::Failure(
            "bootstrap.process.working_directory_invalid",
            "A process working directory cannot contain embedded null bytes.");
    }
    for (const auto& argument : request.Arguments) {
        if (ContainsNull(argument)) {
            return Result<ProcessLaunchRequest>::Failure(
                "bootstrap.process.argument_invalid",
                "Process arguments cannot contain embedded null bytes.");
        }
    }
    for (const auto& [name, value] : request.EnvironmentOverrides) {
        if (name.empty() || name.find('=') != std::string::npos ||
            ContainsNull(name) || ContainsNull(value)) {
            return Result<ProcessLaunchRequest>::Failure(
                "bootstrap.process.environment_invalid",
                "Child environment overrides require non-empty names without '=' or null bytes.");
        }
    }
    for (std::size_t index = 0; index < request.EnvironmentOverrides.size(); ++index) {
        for (std::size_t prior = 0; prior < index; ++prior) {
            if (request.EnvironmentOverrides[index].first ==
                request.EnvironmentOverrides[prior].first) {
                return Result<ProcessLaunchRequest>::Failure(
                    "bootstrap.process.environment_duplicate",
                    "Child environment overrides must have unique names.");
            }
        }
    }
    if (request.CaptureOutputBytes > MaximumCapturedOutputBytes) {
        return Result<ProcessLaunchRequest>::Failure(
            "bootstrap.process.capture_limit_invalid",
            "Managed process capture cannot exceed 64 KiB.");
    }

    std::error_code error;
    auto executable = std::filesystem::canonical(
        std::filesystem::absolute(request.Executable, error), error);
    if (error || !std::filesystem::is_regular_file(executable, error)) {
        return Result<ProcessLaunchRequest>::Failure(
            "bootstrap.process.executable_invalid",
            "The process executable does not name a regular file: " +
                request.Executable.string());
    }
    if (::access(executable.c_str(), X_OK) != 0) {
        return Result<ProcessLaunchRequest>::Failure(
            "bootstrap.process.executable_not_executable",
            "The process executable cannot be executed: " +
                executable.string());
    }
    request.Executable = std::move(executable);

    if (request.WorkingDirectory.has_value()) {
        error.clear();
        auto directory = std::filesystem::canonical(
            std::filesystem::absolute(*request.WorkingDirectory, error), error);
        if (error || !std::filesystem::is_directory(directory, error)) {
            return Result<ProcessLaunchRequest>::Failure(
                "bootstrap.process.working_directory_invalid",
                "The process working directory does not name a directory: " +
                    request.WorkingDirectory->string());
        }
        request.WorkingDirectory = std::move(directory);
    }
    return Result<ProcessLaunchRequest>::Success(std::move(request));
}

struct SpawnEnvironment final {
    explicit SpawnEnvironment(const ProcessLaunchRequest& request) {
        for (char** entry = environ; entry && *entry; ++entry) {
            const std::string_view original(*entry);
            const auto separator = original.find('=');
            const auto name = original.substr(0, separator);
            const bool replaced = std::any_of(
                request.EnvironmentOverrides.begin(),
                request.EnvironmentOverrides.end(),
                [&](const auto& item) { return item.first == name; });
            if (!replaced) Storage.emplace_back(original);
        }
        for (const auto& [name, value] : request.EnvironmentOverrides)
            Storage.push_back(name + "=" + value);
        Pointers.reserve(Storage.size() + 1);
        for (auto& item : Storage) Pointers.push_back(item.data());
        Pointers.push_back(nullptr);
    }

    std::vector<std::string> Storage;
    std::vector<char*> Pointers;
};

std::string NativeError(int code) {
    return std::strerror(code);
}

class SpawnAttributes final {
public:
    SpawnAttributes() : _error(posix_spawnattr_init(&_value)) {}
    ~SpawnAttributes() {
        if (_error == 0) {
            posix_spawnattr_destroy(&_value);
        }
    }

    SpawnAttributes(const SpawnAttributes&) = delete;
    SpawnAttributes& operator=(const SpawnAttributes&) = delete;

    [[nodiscard]] int Error() const noexcept { return _error; }
    [[nodiscard]] posix_spawnattr_t* Get() noexcept { return &_value; }

private:
    posix_spawnattr_t _value = nullptr;
    int _error = 0;
};

class SpawnFileActions final {
public:
    SpawnFileActions() : _error(posix_spawn_file_actions_init(&_value)) {}
    ~SpawnFileActions() {
        if (_error == 0) {
            posix_spawn_file_actions_destroy(&_value);
        }
    }

    SpawnFileActions(const SpawnFileActions&) = delete;
    SpawnFileActions& operator=(const SpawnFileActions&) = delete;

    [[nodiscard]] int Error() const noexcept { return _error; }
    [[nodiscard]] posix_spawn_file_actions_t* Get() noexcept {
        return &_value;
    }

private:
    posix_spawn_file_actions_t _value = nullptr;
    int _error = 0;
};

int AddWorkingDirectory(
    posix_spawn_file_actions_t* actions,
    const std::filesystem::path& directory) {
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#endif
    const auto result = posix_spawn_file_actions_addchdir_np(
        actions, directory.c_str());
#if defined(__clang__)
#pragma clang diagnostic pop
#endif
    return result;
}

Result<std::uint64_t> Spawn(
    const ProcessLaunchRequest& request,
    bool discardStandardStreams,
    int* captureRead = nullptr) {
    if (captureRead != nullptr) *captureRead = -1;
    SpawnAttributes attributes;
    if (attributes.Error() != 0) {
        return Result<std::uint64_t>::Failure(
            "bootstrap.process.spawn_setup_failed",
            "posix_spawnattr_init failed: " +
                NativeError(attributes.Error()));
    }
    auto error = posix_spawnattr_setpgroup(attributes.Get(), 0);
    if (error == 0) {
        error = posix_spawnattr_setflags(
            attributes.Get(), POSIX_SPAWN_SETPGROUP);
    }
    if (error != 0) {
        return Result<std::uint64_t>::Failure(
            "bootstrap.process.spawn_setup_failed",
            "Could not configure the child process group: " +
                NativeError(error));
    }

    SpawnFileActions actions;
    if (actions.Error() != 0) {
        return Result<std::uint64_t>::Failure(
            "bootstrap.process.spawn_setup_failed",
            "posix_spawn_file_actions_init failed: " +
                NativeError(actions.Error()));
    }
    if (request.WorkingDirectory.has_value()) {
        error = AddWorkingDirectory(
            actions.Get(), *request.WorkingDirectory);
        if (error != 0) {
            return Result<std::uint64_t>::Failure(
                "bootstrap.process.spawn_setup_failed",
                "Could not configure the child working directory: " +
                    NativeError(error));
        }
    }
    if (discardStandardStreams) {
        error = posix_spawn_file_actions_addopen(
            actions.Get(), STDIN_FILENO, "/dev/null", O_RDONLY, 0);
        if (error == 0) {
            error = posix_spawn_file_actions_addopen(
                actions.Get(), STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
        }
        if (error == 0) {
            error = posix_spawn_file_actions_addopen(
                actions.Get(), STDERR_FILENO, "/dev/null", O_WRONLY, 0);
        }
        if (error != 0) {
            return Result<std::uint64_t>::Failure(
                "bootstrap.process.spawn_setup_failed",
                "Could not redirect detached process streams: " +
                    NativeError(error));
        }
    }
    int capturePipe[2]{-1, -1};
    ScopeExit closeCapture([&] {
        if (capturePipe[0] >= 0) ::close(capturePipe[0]);
        if (capturePipe[1] >= 0) ::close(capturePipe[1]);
    });
    if (captureRead != nullptr && request.CaptureOutputBytes != 0) {
        if (::pipe(capturePipe) != 0) {
            return Result<std::uint64_t>::Failure(
                "bootstrap.process.capture_setup_failed",
                "Could not create an output capture pipe.");
        }
        if (capturePipe[1] <= STDERR_FILENO) {
            // Keep the writer distinct from both child output destinations.
            // A same-fd dup2 may retain CLOEXEC, and closing the original
            // writer after redirection must not close a standard stream.
            const int writer = ::fcntl(capturePipe[1], F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
            if (writer < 0) {
                return Result<std::uint64_t>::Failure(
                    "bootstrap.process.capture_setup_failed",
                    "Could not reserve a distinct output capture descriptor.");
            }
            ::close(capturePipe[1]);
            capturePipe[1] = writer;
        }
        const auto readFlags = ::fcntl(capturePipe[0], F_GETFL);
        if (readFlags < 0 ||
            ::fcntl(capturePipe[0], F_SETFL, readFlags | O_NONBLOCK) != 0 ||
            ::fcntl(capturePipe[0], F_SETFD, FD_CLOEXEC) != 0 ||
            ::fcntl(capturePipe[1], F_SETFD, FD_CLOEXEC) != 0) {
            return Result<std::uint64_t>::Failure(
                "bootstrap.process.capture_setup_failed",
                "Could not configure the output capture pipe.");
        }
        error = posix_spawn_file_actions_addclose(
            actions.Get(), capturePipe[0]);
        if (error == 0) error = posix_spawn_file_actions_adddup2(
            actions.Get(), capturePipe[1], STDOUT_FILENO);
        if (error == 0) error = posix_spawn_file_actions_adddup2(
            actions.Get(), capturePipe[1], STDERR_FILENO);
        if (error == 0) error = posix_spawn_file_actions_addclose(
            actions.Get(), capturePipe[1]);
        if (error != 0) {
            return Result<std::uint64_t>::Failure(
                "bootstrap.process.capture_setup_failed",
                "Could not redirect the child output into the capture pipe.");
        }
    }

    std::vector<std::string> nativeArguments;
    nativeArguments.reserve(request.Arguments.size() + 1);
    nativeArguments.push_back(request.Executable.string());
    nativeArguments.insert(
        nativeArguments.end(),
        request.Arguments.begin(),
        request.Arguments.end());
    std::vector<char*> argumentPointers;
    argumentPointers.reserve(nativeArguments.size() + 1);
    for (auto& argument : nativeArguments) {
        argumentPointers.push_back(argument.data());
    }
    argumentPointers.push_back(nullptr);
    std::optional<SpawnEnvironment> childEnvironment;
    if (!request.EnvironmentOverrides.empty()) childEnvironment.emplace(request);
    pid_t processId = -1;
    error = posix_spawn(
        &processId,
        request.Executable.c_str(),
        actions.Get(),
        attributes.Get(),
        argumentPointers.data(),
        childEnvironment ? childEnvironment->Pointers.data() : environ);
    if (error != 0) {
        return Result<std::uint64_t>::Failure(
            "bootstrap.process.spawn_failed",
            "posix_spawn failed: " + NativeError(error));
    }
    if (capturePipe[1] >= 0) {
        ::close(capturePipe[1]);
        capturePipe[1] = -1;
        *captureRead = capturePipe[0];
        capturePipe[0] = -1;
    }
    return Result<std::uint64_t>::Success(
        static_cast<std::uint64_t>(processId));
}

struct DetachedHandshake final {
    std::uint32_t Version = 2;
    std::uint32_t State = 0;
    std::uint64_t Pid = 0;
    std::int32_t ErrorNumber = 0;
};

static_assert(sizeof(DetachedHandshake) < PIPE_BUF);

constexpr std::uint32_t DetachedHandshakeSpawned = 1;
constexpr std::uint32_t DetachedHandshakeSuccess = 2;
constexpr std::uint32_t DetachedHandshakeFailure = 3;

bool WriteDetachedHandshake(int descriptor, DetachedHandshake value) noexcept {
    const auto* bytes = reinterpret_cast<const char*>(&value);
    std::size_t written = 0;
    while (written < sizeof(value)) {
        const auto count = ::write(
            descriptor, bytes + written, sizeof(value) - written);
        if (count > 0) {
            written += static_cast<std::size_t>(count);
            continue;
        }
        if (count < 0 && errno == EINTR) continue;
        return false;
    }
    return true;
}

enum class DetachedReadResult : std::uint8_t {
    Complete,
    Timeout,
    Closed,
    Failed,
};

DetachedReadResult ReadDetachedHandshake(
    int descriptor,
    DetachedHandshake& value,
    Clock::time_point deadline) noexcept {
    auto* bytes = reinterpret_cast<char*>(&value);
    std::size_t received = 0;
    while (received < sizeof(value)) {
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - Clock::now());
        if (remaining <= 0ms) return DetachedReadResult::Timeout;
        struct pollfd pollDescriptor{descriptor, POLLIN | POLLHUP, 0};
        const auto polled = ::poll(
            &pollDescriptor,
            1,
            static_cast<int>(std::min<std::int64_t>(
                remaining.count(), std::numeric_limits<int>::max())));
        if (polled < 0 && errno == EINTR) continue;
        if (polled < 0) return DetachedReadResult::Failed;
        if (polled == 0) return DetachedReadResult::Timeout;
        const auto count = ::read(
            descriptor, bytes + received, sizeof(value) - received);
        if (count > 0) {
            received += static_cast<std::size_t>(count);
            continue;
        }
        if (count < 0 && errno == EINTR) continue;
        return count == 0 ? DetachedReadResult::Closed
                          : DetachedReadResult::Failed;
    }
    return DetachedReadResult::Complete;
}

bool WriteDetachedAck(int descriptor) noexcept {
    constexpr std::uint8_t ack = 1;
    for (;;) {
        const auto written = ::write(descriptor, &ack, sizeof(ack));
        if (written == sizeof(ack)) return true;
        if (written < 0 && errno == EINTR) continue;
        return false;
    }
}

bool ReapProcessBounded(pid_t process, bool terminateFirst) noexcept {
    if (process <= 0) return true;
    if (terminateFirst) static_cast<void>(::kill(process, SIGKILL));
    constexpr std::size_t attempts = static_cast<std::size_t>(
        DetachedCleanupTimeout / 1ms);
    for (std::size_t attempt = 0; attempt != attempts; ++attempt) {
        int status = 0;
        const auto waited = ::waitpid(process, &status, WNOHANG);
        if (waited == process || (waited < 0 && errno == ECHILD)) return true;
        if (waited < 0 && errno != EINTR) return false;
        struct timespec pause{0, 1000000};
        static_cast<void>(::nanosleep(&pause, nullptr));
    }
    if (!terminateFirst) {
        static_cast<void>(::kill(process, SIGKILL));
        for (std::size_t attempt = 0; attempt != attempts; ++attempt) {
            int status = 0;
            const auto waited = ::waitpid(process, &status, WNOHANG);
            if (waited == process || (waited < 0 && errno == ECHILD)) {
                return true;
            }
            if (waited < 0 && errno != EINTR) return false;
            struct timespec pause{0, 1000000};
            static_cast<void>(::nanosleep(&pause, nullptr));
        }
    }
    return false;
}

class LateChildReaper final {
    friend struct process_service_test::Access;
public:
    struct Reservation final {
        std::uint32_t Index = Handle<void>::InvalidIndex;
        std::uint32_t Generation = 0;

        [[nodiscard]] bool IsValid() const noexcept {
            return Index != Handle<void>::InvalidIndex && Generation != 0;
        }
    };

    static LateChildReaper& Instance() {
        static LateChildReaper instance;
        return instance;
    }

    [[nodiscard]] bool Reserve(Reservation& reservation) noexcept {
        std::lock_guard lock(_mutex);
        if (_stopping) return false;
        const auto limit = std::min(
            LateReapLimitForTesting.load(std::memory_order_acquire),
            _slots.size());
        for (std::size_t index = 0; index < limit; ++index) {
            auto& slot = _slots[index];
            if (slot.Generation == 0 || slot.Reserved || slot.Process > 0) continue;
            slot.Reserved = true;
            reservation = Reservation{
                static_cast<std::uint32_t>(index), slot.Generation};
            return true;
        }
        return false;
    }

    void Release(Reservation reservation) noexcept {
        if (!reservation.IsValid()) return;
        std::lock_guard lock(_mutex);
        if (!Matches(reservation) || !_slots[reservation.Index].Reserved ||
            _slots[reservation.Index].Process > 0) {
            return;
        }
        Clear(_slots[reservation.Index]);
        _changed.notify_all();
    }

    [[nodiscard]] bool Adopt(
        Reservation reservation, pid_t process) noexcept {
        if (!reservation.IsValid() || process <= 0) return false;
        std::lock_guard lock(_mutex);
        if (_stopping || !Matches(reservation)) return false;
        auto& slot = _slots[reservation.Index];
        if (!slot.Reserved || slot.Process > 0) return false;
        slot.Process = process;
        _changed.notify_all();
        return true;
    }

    [[nodiscard]] std::size_t ReservedCount() const noexcept {
        std::lock_guard lock(_mutex);
        return static_cast<std::size_t>(std::count_if(
            _slots.begin(), _slots.end(), [](const auto& slot) {
                return slot.Reserved && slot.Process <= 0;
            }));
    }

    [[nodiscard]] std::size_t Capacity() const noexcept {
        return _slots.size();
    }

    [[nodiscard]] std::size_t PendingCount() const noexcept {
        std::lock_guard lock(_mutex);
        return static_cast<std::size_t>(std::count_if(
            _slots.begin(), _slots.end(), [](const auto& slot) {
                return slot.Process > 0;
            }));
    }

private:
    struct Slot final {
        pid_t Process = -1;
        std::uint32_t Generation = 1;
        bool Reserved = false;
    };

    [[nodiscard]] bool Matches(Reservation reservation) const noexcept {
        return reservation.Index < _slots.size() &&
               _slots[reservation.Index].Generation == reservation.Generation;
    }

    static void Clear(Slot& slot) noexcept {
        slot.Process = -1;
        slot.Reserved = false;
        AdvanceIdentity(slot.Generation);
    }

    LateChildReaper() : _monitor(&LateChildReaper::Monitor, this) {}

    ~LateChildReaper() {
        {
            std::lock_guard lock(_mutex);
            _stopping = true;
            _changed.notify_all();
        }
        if (_monitor.joinable()) {
            _monitor.join();
        }
        for (auto& slot : _slots) {
            if (slot.Process > 0) {
                static_cast<void>(ReapProcessBounded(slot.Process, false));
            }
        }
    }

    void Monitor() noexcept {
        std::unique_lock lock(_mutex);
        while (!_stopping) {
            const auto hasPending = [&] {
                return std::any_of(
                    _slots.begin(), _slots.end(), [](const auto& slot) {
                        return slot.Process > 0;
                    });
            };
            if (!hasPending()) {
                _changed.wait(lock, [this] {
                    return _stopping || std::any_of(
                        _slots.begin(), _slots.end(), [](const auto& slot) {
                            return slot.Process > 0;
                        });
                });
                continue;
            }
            if (ManagedReapingPausedForTesting.load(
                    std::memory_order_acquire)) {
                _changed.wait_for(lock, MonitorInterval);
                continue;
            }
            for (auto& slot : _slots) {
                if (slot.Process <= 0) continue;
                int status = 0;
                const auto waited = ::waitpid(slot.Process, &status, WNOHANG);
                if (waited == slot.Process ||
                    (waited < 0 && errno == ECHILD)) {
                    Clear(slot);
                } else if (waited < 0 && errno != EINTR) {
                    Clear(slot);
                }
            }
            _changed.wait_for(lock, MonitorInterval);
        }
    }

    mutable std::mutex _mutex;
    std::condition_variable _changed;
    std::array<Slot, LateReapCapacity> _slots{};
    bool _stopping = false;
    std::thread _monitor;
};

void ReleaseOrAdoptSpawnedProcess(
    pid_t process,
    LateChildReaper::Reservation reservation) noexcept {
    if (process <= 0) {
        LateChildReaper::Instance().Release(reservation);
        return;
    }
    static_cast<void>(::kill(-process, SIGKILL));
    if (ReapProcessBounded(process, true)) {
        LateChildReaper::Instance().Release(reservation);
        return;
    }
    static_cast<void>(LateChildReaper::Instance().Adopt(
        reservation, process));
}

void AbortDetachedAttempt(
    pid_t intermediate,
    std::optional<pid_t> detached) noexcept {
    if (detached.has_value() && *detached > 0) {
        static_cast<void>(::kill(-*detached, SIGKILL));
        static_cast<void>(::kill(*detached, SIGKILL));
    }
    ReapProcessBounded(intermediate, true);
}

Result<std::uint64_t> SpawnDetached(const ProcessLaunchRequest& request) {
    // All dynamic data and argument pointers are built before fork.  The
    // grandchild path below uses only async-signal-safe POSIX operations.
    std::vector<std::string> nativeArguments;
    nativeArguments.reserve(request.Arguments.size() + 1);
    nativeArguments.push_back(request.Executable.string());
    nativeArguments.insert(
        nativeArguments.end(),
        request.Arguments.begin(),
        request.Arguments.end());
    std::vector<char*> argumentPointers;
    argumentPointers.reserve(nativeArguments.size() + 1);
    for (auto& argument : nativeArguments) {
        argumentPointers.push_back(argument.data());
    }
    argumentPointers.push_back(nullptr);
    std::optional<SpawnEnvironment> childEnvironment;
    if (!request.EnvironmentOverrides.empty()) childEnvironment.emplace(request);
    char* const* nativeArgumentPointers = argumentPointers.data();
    char* const* nativeEnvironment = childEnvironment
        ? childEnvironment->Pointers.data() : environ;
    const char* executablePath = request.Executable.c_str();
    const char* workingDirectory = request.WorkingDirectory.has_value()
                                       ? request.WorkingDirectory->c_str()
                                       : nullptr;
    const auto testDelay = RequestedDetachedTestDelay();

    int statusPipe[2]{-1, -1};
    int execPipe[2]{-1, -1};
    int ackPipe[2]{-1, -1};
    int releasePipe[2]{-1, -1};
    if (::pipe(statusPipe) != 0 || ::pipe(execPipe) != 0 ||
        ::pipe(ackPipe) != 0 || ::pipe(releasePipe) != 0) {
        for (const auto descriptor : {
                 statusPipe[0], statusPipe[1], execPipe[0], execPipe[1],
                 ackPipe[0], ackPipe[1], releasePipe[0], releasePipe[1]}) {
            if (descriptor >= 0) static_cast<void>(::close(descriptor));
        }
        return Result<std::uint64_t>::Failure(
            "bootstrap.process.detached_unsupported",
            "Could not create the detached process handoff pipes.");
    }
    const int descriptorFlags = ::fcntl(execPipe[1], F_GETFD, 0);
    if (descriptorFlags < 0 ||
        ::fcntl(execPipe[1], F_SETFD, descriptorFlags | FD_CLOEXEC) != 0) {
        for (const auto descriptor : {
                 statusPipe[0], statusPipe[1], execPipe[0], execPipe[1],
                 ackPipe[0], ackPipe[1], releasePipe[0], releasePipe[1]}) {
            static_cast<void>(::close(descriptor));
        }
        return Result<std::uint64_t>::Failure(
            "bootstrap.process.detached_unsupported",
            "Could not configure the detached process exec handshake.");
    }

    const pid_t intermediate = ::fork();
    if (intermediate < 0) {
        for (const auto descriptor : {
                 statusPipe[0], statusPipe[1], execPipe[0], execPipe[1],
                 ackPipe[0], ackPipe[1], releasePipe[0], releasePipe[1]}) {
            static_cast<void>(::close(descriptor));
        }
        return Result<std::uint64_t>::Failure(
            "bootstrap.process.detached_unsupported",
            "The operating system could not fork a detached process.");
    }
    if (intermediate == 0) {
        static_cast<void>(::close(statusPipe[0]));
        static_cast<void>(::close(ackPipe[1]));
        const pid_t detached = ::fork();
        if (detached < 0) {
            const auto error = errno;
            WriteDetachedHandshake(
                statusPipe[1], DetachedHandshake{
                    2, DetachedHandshakeFailure, 0, error});
            ::_exit(127);
        }
        if (detached > 0) {
            static_cast<void>(::close(execPipe[1]));
            static_cast<void>(::close(releasePipe[0]));
            ApplyDetachedTestDelay(
                testDelay, DetachedTestDelay::BeforeSpawned);
            if (!WriteDetachedHandshake(
                    statusPipe[1], DetachedHandshake{
                        2,
                        DetachedHandshakeSpawned,
                        static_cast<std::uint64_t>(detached),
                        0})) {
                static_cast<void>(::close(releasePipe[1]));
                static_cast<void>(::kill(detached, SIGKILL));
                ReapProcessBounded(detached, false);
                ::_exit(127);
            }
            std::uint8_t ack = 0;
            ssize_t ackRead = -1;
            do {
                ackRead = ::read(ackPipe[0], &ack, sizeof(ack));
            } while (ackRead < 0 && errno == EINTR);
            static_cast<void>(::close(ackPipe[0]));
            ApplyDetachedTestDelay(
                testDelay, DetachedTestDelay::AfterAck);
            if (ackRead != sizeof(ack) || ack != 1 ||
                !WriteDetachedAck(releasePipe[1])) {
                static_cast<void>(::close(releasePipe[1]));
                static_cast<void>(::kill(detached, SIGKILL));
                ReapProcessBounded(detached, false);
                ::_exit(127);
            }
            static_cast<void>(::close(releasePipe[1]));
            DetachedHandshake handshake{};
            std::size_t received = 0;
            while (received < sizeof(handshake)) {
                const auto count = ::read(
                    execPipe[0],
                    reinterpret_cast<char*>(&handshake) + received,
                    sizeof(handshake) - received);
                if (count > 0) {
                    received += static_cast<std::size_t>(count);
                    continue;
                }
                if (count < 0 && errno == EINTR) continue;
                break;
            }
            if (received == 0) {
                WriteDetachedHandshake(
                    statusPipe[1], DetachedHandshake{
                        2,
                        DetachedHandshakeSuccess,
                        static_cast<std::uint64_t>(detached),
                        0});
                static_cast<void>(::close(execPipe[0]));
                ::_exit(0);
            } else if (received == sizeof(handshake) &&
                       handshake.Version == 2 &&
                       handshake.State == DetachedHandshakeFailure) {
                handshake.Pid = static_cast<std::uint64_t>(detached);
                WriteDetachedHandshake(statusPipe[1], handshake);
            } else {
                WriteDetachedHandshake(
                    statusPipe[1], DetachedHandshake{
                        2,
                        DetachedHandshakeFailure,
                        static_cast<std::uint64_t>(detached),
                        EPROTO});
            }
            static_cast<void>(::close(execPipe[0]));
            ReapProcessBounded(detached, false);
            ::_exit(0);
        }

        static_cast<void>(::close(statusPipe[1]));
        static_cast<void>(::close(ackPipe[0]));
        static_cast<void>(::close(execPipe[0]));
        static_cast<void>(::close(releasePipe[1]));
        std::uint8_t release = 0;
        ssize_t releaseRead = -1;
        do {
            releaseRead = ::read(releasePipe[0], &release, sizeof(release));
        } while (releaseRead < 0 && errno == EINTR);
        static_cast<void>(::close(releasePipe[0]));
        if (releaseRead != sizeof(release) || release != 1) {
            ::_exit(127);
        }
        ApplyDetachedTestDelay(
            testDelay, DetachedTestDelay::BeforeExec);
        if (::setsid() < 0) {
            const auto error = errno;
            WriteDetachedHandshake(
                execPipe[1], DetachedHandshake{
                    2, DetachedHandshakeFailure, 0, error});
            ::_exit(127);
        }
        if (workingDirectory != nullptr &&
            ::chdir(workingDirectory) != 0) {
            const auto error = errno;
            WriteDetachedHandshake(
                execPipe[1], DetachedHandshake{
                    2, DetachedHandshakeFailure, 0, error});
            ::_exit(127);
        }
        if (request.InheritedDescriptor >= 0 &&
            ::fcntl(request.InheritedDescriptor, F_SETFD, 0) == -1) {
            WriteDetachedHandshake(execPipe[1], DetachedHandshake{
                2, DetachedHandshakeFailure, 0, errno});
            ::_exit(127);
        }
        const int input = ::open("/dev/null", O_RDONLY);
        const int output = ::open("/dev/null", O_WRONLY);
        if (input < 0 || output < 0 ||
            ::dup2(input, STDIN_FILENO) < 0 ||
            ::dup2(output, STDOUT_FILENO) < 0 ||
            ::dup2(output, STDERR_FILENO) < 0) {
            const auto error = errno;
            WriteDetachedHandshake(
                execPipe[1], DetachedHandshake{
                    2, DetachedHandshakeFailure, 0, error});
            ::_exit(127);
        }
        if (input > STDERR_FILENO) static_cast<void>(::close(input));
        if (output > STDERR_FILENO) static_cast<void>(::close(output));
        ::execve(
            executablePath, nativeArgumentPointers, nativeEnvironment);
        const auto error = errno;
        WriteDetachedHandshake(
            execPipe[1], DetachedHandshake{
                2, DetachedHandshakeFailure, 0, error});
        ::_exit(127);
    }

    static_cast<void>(::close(statusPipe[1]));
    static_cast<void>(::close(ackPipe[0]));
    static_cast<void>(::close(execPipe[0]));
    static_cast<void>(::close(execPipe[1]));
    static_cast<void>(::close(releasePipe[0]));
    static_cast<void>(::close(releasePipe[1]));
    const auto deadline = Clock::now() +
        (testDelay == DetachedTestDelay::None
             ? DetachedHandshakeTimeout
             : 100ms);
    DetachedHandshake spawned{};
    const auto spawnedRead = ReadDetachedHandshake(
        statusPipe[0], spawned, deadline);
    if (spawnedRead != DetachedReadResult::Complete || spawned.Version != 2 ||
        spawned.State != DetachedHandshakeSpawned || spawned.Pid == 0) {
        static_cast<void>(::close(ackPipe[1]));
        static_cast<void>(::close(statusPipe[0]));
        AbortDetachedAttempt(intermediate, std::nullopt);
        return Result<std::uint64_t>::Failure(
            spawnedRead == DetachedReadResult::Timeout
                ? "bootstrap.process.detached_exec_timeout"
                : "bootstrap.process.detached_exec_failed",
            spawnedRead == DetachedReadResult::Timeout
                ? "The detached process did not report its PID before the deadline."
                : "The detached process returned an invalid spawn handshake.");
    }
    const auto detached = static_cast<pid_t>(spawned.Pid);
    if (!WriteDetachedAck(ackPipe[1])) {
        static_cast<void>(::close(ackPipe[1]));
        static_cast<void>(::close(statusPipe[0]));
        AbortDetachedAttempt(intermediate, detached);
        return Result<std::uint64_t>::Failure(
            "bootstrap.process.detached_exec_failed",
            "The detached process could not acknowledge its cancellable handoff.");
    }
    static_cast<void>(::close(ackPipe[1]));

    DetachedHandshake completed{};
    const auto completedRead = ReadDetachedHandshake(
        statusPipe[0], completed, deadline);
    static_cast<void>(::close(statusPipe[0]));

    // A complete, versioned Failure record confirms the intermediate has
    // taken ownership of detached cleanup: it forwards the record first,
    // reaps the detached child, and then exits.  Once the parent observes this
    // record it only waits for the intermediate; it must not signal the
    // reported PID, which may already have been reused by another process.
    if (completedRead == DetachedReadResult::Complete &&
        completed.Version == 2 && completed.Pid == spawned.Pid &&
        completed.State == DetachedHandshakeFailure) {
        ReapProcessBounded(intermediate, false);
        return Result<std::uint64_t>::Failure(
            "bootstrap.process.detached_exec_failed",
            "The detached process failed before execve: " +
                NativeError(completed.ErrorNumber));
    }
    if (completedRead != DetachedReadResult::Complete ||
        completed.Version != 2 || completed.Pid != spawned.Pid ||
        completed.State != DetachedHandshakeSuccess) {
        AbortDetachedAttempt(intermediate, detached);
        return Result<std::uint64_t>::Failure(
            completedRead == DetachedReadResult::Timeout
                ? "bootstrap.process.detached_exec_timeout"
                : "bootstrap.process.detached_exec_failed",
            completedRead == DetachedReadResult::Timeout
                ? "The detached process did not complete its exec handshake before the deadline."
                : "The detached process could not complete its OS-level handoff.");
    }
    ReapProcessBounded(intermediate, false);
    return Result<std::uint64_t>::Success(completed.Pid);
}

#endif

}  // namespace

namespace process_service_test {

void SetManagedReapingPaused(bool paused) noexcept {
    ManagedReapingPausedForTesting.store(paused, std::memory_order_release);
}

std::size_t LateReaperPendingCount() noexcept {
    return LateChildReaper::Instance().PendingCount();
}

std::size_t LateReaperReservedCount() noexcept {
    return LateChildReaper::Instance().ReservedCount();
}

std::size_t LateReaperCapacity() noexcept {
    return LateChildReaper::Instance().Capacity();
}

void SetManagedProcessLimit(std::size_t limit) noexcept {
    ManagedProcessLimitForTesting.store(
        std::min(limit, ManagedProcessCapacity), std::memory_order_release);
}

void SetLateReapLimit(std::size_t limit) noexcept {
    LateReapLimitForTesting.store(
        std::min(limit, LateReapCapacity), std::memory_order_release);
}

void FailNextManagedLaunchCommit() noexcept {
    FailNextManagedLaunchCommitForTesting.store(true, std::memory_order_release);
}

void FailNextRestartCommit() noexcept {
    FailNextRestartCommitForTesting.store(true, std::memory_order_release);
}

}  // namespace process_service_test

class ProcessService::Impl final {
    friend struct process_service_test::Access;
    struct DetachedLaunchLifetime final {
        std::mutex Mutex;
        std::condition_variable Changed;
        std::size_t InFlight = 0;
    };

public:
    Impl() {
#if defined(__APPLE__)
        static_cast<void>(LateChildReaper::Instance());
        _monitor = std::thread(&Impl::Monitor, this);
#endif
    }

    ~Impl() {
        Shutdown();
    }

    Result<void> SetTyeExecutable(
        const std::filesystem::path& executable) {
#if !defined(__APPLE__)
        if (executable.empty()) {
            return Result<void>::Failure(
                "bootstrap.process.executable_missing",
                "The current TYE executable path is required.");
        }
        std::error_code error;
        auto resolved = std::filesystem::weakly_canonical(
            std::filesystem::absolute(executable, error), error);
        if (error) {
            return Result<void>::Failure(
                "bootstrap.process.executable_invalid",
                "The current TYE executable path could not be resolved: " +
                    error.message());
        }
        std::lock_guard lock(_mutex);
        _tyeExecutable = std::move(resolved);
        return Result<void>::Success();
#else
        ProcessLaunchRequest request;
        request.Executable = executable;
        auto validated = ValidateRequest(std::move(request));
        if (!validated) {
            return Result<void>::Failure(validated.GetError());
        }
        std::lock_guard lock(_mutex);
        _tyeExecutable = std::move(validated).Value().Executable;
        return Result<void>::Success();
#endif
    }

    Result<ProcessHandle> Launch(
        ProcessLaunchRequest request,
        bool restartOnExit) {
        if (request.InheritedDescriptor != -1) {
            return Result<ProcessHandle>::Failure("bootstrap.process.descriptor_invalid",
                "Descriptor handoff is supported for detached launches.");
        }
#if !defined(__APPLE__)
        static_cast<void>(request);
        static_cast<void>(restartOnExit);
        return UnsupportedPlatform<ProcessHandle>();
#else
        auto validated = ValidateRequest(std::move(request));
        if (!validated) {
            return Result<ProcessHandle>::Failure(validated.GetError());
        }

        LateChildReaper::Reservation reapReservation;
        if (!LateChildReaper::Instance().Reserve(reapReservation)) {
            return Result<ProcessHandle>::Failure(
                "bootstrap.process.reap_capacity_exhausted",
                "The bounded process waitpid ownership registry is full.");
        }
        ScopeExit releaseReservation([&] {
            LateChildReaper::Instance().Release(reapReservation);
        });

        std::lock_guard lock(_mutex);
        if (_shuttingDown) {
            return Result<ProcessHandle>::Failure(
                "bootstrap.process.service_stopping",
                "Cannot launch a process while Bootstrapper is stopping.");
        }
        Record provisional;
        provisional.Request = std::move(validated).Value();
        provisional.CapturedOutput.reserve(
            provisional.Request.CaptureOutputBytes);
        provisional.RestartOnExit = restartOnExit;
        provisional.StartedAt = Clock::now();
        const auto handle = Emplace(std::move(provisional));
        if (!handle.has_value()) {
            return Result<ProcessHandle>::Failure(
                "bootstrap.process.capacity_exhausted",
                "The bounded managed process registry is full.");
        }
        ScopeExit discardRecord([&] { Discard(*handle); });

        int captureFd = -1;
        ScopeExit closeCapture([&] {
            if (captureFd >= 0) ::close(captureFd);
        });
        Result<std::uint64_t> spawned = Result<std::uint64_t>::Failure(
            "bootstrap.process.spawn_failed",
            "The managed process spawn did not run.");
        try {
            spawned = Spawn(Get(*handle)->Request, false, &captureFd);
        } catch (...) {
            return Result<ProcessHandle>::Failure(
                "bootstrap.process.spawn_allocation_failed",
                "The Host could not retain bounded process spawn state.");
        }
        if (!spawned) {
            return Result<ProcessHandle>::Failure(spawned.GetError());
        }
        const auto process = static_cast<pid_t>(spawned.Value());
        releaseReservation.Release();
        ScopeExit releaseProcess([&] {
            ReleaseOrAdoptSpawnedProcess(process, reapReservation);
        });
        if (FailNextManagedLaunchCommitForTesting.exchange(
                false, std::memory_order_acq_rel)) {
            return Result<ProcessHandle>::Failure(
                "bootstrap.process.commit_failed",
                "The Host rejected the spawned process before publication.");
        }

        auto* record = Get(*handle);
        record->ProcessId = process;
        record->State = ProcessState::Running;
        record->SuccessfulLaunches = 1;
        record->StartedAt = Clock::now();
        record->ReapReservation = reapReservation;
        record->CaptureFd = captureFd;
        captureFd = -1;
        releaseProcess.Release();
        discardRecord.Release();
        _changed.notify_all();
        return Result<ProcessHandle>::Success(*handle);
#endif
    }

    Result<std::uint64_t> LaunchDetached(ProcessLaunchRequest request) {
#if !defined(__APPLE__)
        static_cast<void>(request);
        return UnsupportedPlatform<std::uint64_t>();
#else
        if (request.CaptureOutputBytes != 0) {
            return Result<std::uint64_t>::Failure(
                "bootstrap.process.detached_capture_unsupported",
                "Detached launches cannot retain bounded output capture.");
        }
        auto validated = ValidateRequest(std::move(request));
        if (!validated) {
            return Result<std::uint64_t>::Failure(validated.GetError());
        }
        std::shared_ptr<DetachedLaunchLifetime> lifetime;
        {
            std::lock_guard lock(_mutex);
            if (_shuttingDown) {
                return Result<std::uint64_t>::Failure(
                    "bootstrap.process.service_stopping",
                    "Cannot launch a process while Bootstrapper is stopping.");
            }
            lifetime = _detachedLaunchLifetime;
            {
                std::lock_guard lifetimeLock(lifetime->Mutex);
                ++lifetime->InFlight;
            }
        }
        auto spawned = Result<std::uint64_t>::Failure(
            "bootstrap.process.detached_exec_failed",
            "The detached process handshake could not be started.");
        try {
            spawned = SpawnDetached(validated.Value());
        } catch (...) {
            spawned = Result<std::uint64_t>::Failure(
                "bootstrap.process.detached_exec_failed",
                "The detached process handshake could not retain its launch state.");
        }
        {
            std::lock_guard lifetimeLock(lifetime->Mutex);
            if (lifetime->InFlight != 0) {
                --lifetime->InFlight;
            }
        }
        lifetime->Changed.notify_all();
        return spawned;
#endif
    }

    Result<ProcessLaunchRequest> MakeTyeRequest(
        TyeProcessLaunchRequest request) const {
#if !defined(__APPLE__)
        static_cast<void>(request);
        return UnsupportedPlatform<ProcessLaunchRequest>();
#else
        if (std::find(
                request.Arguments.begin(),
                request.Arguments.end(),
                "--start-method") != request.Arguments.end()) {
            return Result<ProcessLaunchRequest>::Failure(
                "bootstrap.process.start_method_option_conflict",
                "TYE child arguments must not contain --start-method; use the StartMethod field.");
        }

        std::filesystem::path method;
        if (!request.StartMethod.empty()) {
            if (ContainsNull(request.StartMethod.native())) {
                return Result<ProcessLaunchRequest>::Failure(
                    "bootstrap.process.start_method_invalid",
                    "A TYE start method path cannot contain embedded null bytes.");
            }
            std::error_code error;
            method = std::filesystem::canonical(
                std::filesystem::absolute(request.StartMethod, error), error);
            if (error || !std::filesystem::is_regular_file(method, error)) {
                return Result<ProcessLaunchRequest>::Failure(
                    "bootstrap.process.start_method_invalid",
                    "The TYE start method does not name a dynamic-library file: " +
                        request.StartMethod.string());
            }
        }

        std::filesystem::path executable;
        {
            std::lock_guard lock(_mutex);
            executable = _tyeExecutable;
        }
        if (executable.empty()) {
            return Result<ProcessLaunchRequest>::Failure(
                "bootstrap.process.tye_executable_unavailable",
                "Bootstrapper::Start must establish the current TYE executable before launching a TYE child.");
        }

        ProcessLaunchRequest result;
        result.Executable = std::move(executable);
        result.WorkingDirectory = std::move(request.WorkingDirectory);
        result.EnvironmentOverrides = std::move(request.EnvironmentOverrides);
        result.Arguments.reserve(request.Arguments.size() + 2);
        if (!method.empty()) {
            result.Arguments.emplace_back("--start-method");
            result.Arguments.push_back(method.string());
        }
        result.Arguments.insert(
            result.Arguments.end(),
            std::make_move_iterator(request.Arguments.begin()),
            std::make_move_iterator(request.Arguments.end()));
        return Result<ProcessLaunchRequest>::Success(std::move(result));
#endif
    }

    Result<ProcessSnapshot> Query(ProcessHandle handle) const {
#if !defined(__APPLE__)
        static_cast<void>(handle);
        return UnsupportedPlatform<ProcessSnapshot>();
#else
        std::lock_guard lock(_mutex);
        const auto* record = Get(handle);
        if (record == nullptr) {
            return InvalidHandle<ProcessSnapshot>();
        }
        return Result<ProcessSnapshot>::Success(Snapshot(handle, *record));
#endif
    }

    Result<std::optional<ProcessSnapshot>> Wait(
        ProcessHandle handle,
        std::optional<std::chrono::milliseconds> timeout) {
#if !defined(__APPLE__)
        static_cast<void>(handle);
        static_cast<void>(timeout);
        return UnsupportedPlatform<std::optional<ProcessSnapshot>>();
#else
        std::unique_lock lock(_mutex);
        if (Get(handle) == nullptr) {
            return InvalidHandle<std::optional<ProcessSnapshot>>();
        }
        const auto finished = [&] {
            const auto* record = Get(handle);
            return record == nullptr || IsTerminal(record->State);
        };
        if (timeout.has_value()) {
            if (!_changed.wait_for(lock, *timeout, finished)) {
                return Result<std::optional<ProcessSnapshot>>::Success(
                    std::nullopt);
            }
        } else {
            _changed.wait(lock, finished);
        }
        const auto* record = Get(handle);
        if (record == nullptr) {
            return InvalidHandle<std::optional<ProcessSnapshot>>();
        }
        return Result<std::optional<ProcessSnapshot>>::Success(
            Snapshot(handle, *record));
#endif
    }

    Result<ProcessSnapshot> Stop(ProcessHandle handle) {
#if !defined(__APPLE__)
        static_cast<void>(handle);
        return UnsupportedPlatform<ProcessSnapshot>();
#else
        std::unique_lock lock(_mutex);
        auto* record = Get(handle);
        if (record == nullptr) {
            return InvalidHandle<ProcessSnapshot>();
        }
        if (IsTerminal(record->State)) {
            if (record->RestartOnExit &&
                record->State == ProcessState::Exited) {
                record->StopRequested = true;
                record->State = ProcessState::Stopped;
                _changed.notify_all();
            }
            return Result<ProcessSnapshot>::Success(
                Snapshot(handle, *record));
        }
        record->StopRequested = true;
        if (record->State == ProcessState::RestartBackoff) {
            record->State = ProcessState::Stopped;
            _changed.notify_all();
            return Result<ProcessSnapshot>::Success(
                Snapshot(handle, *record));
        }

        PollRecord(*record, Clock::now());
        if (IsTerminal(record->State)) {
            return Result<ProcessSnapshot>::Success(
                Snapshot(handle, *record));
        }

        const auto processId = record->ProcessId;
        const auto termResult = ::kill(-processId, SIGTERM);
        if (termResult != 0 && errno != ESRCH) {
            PollRecord(*record, Clock::now());
            if (IsTerminal(record->State)) {
                return Result<ProcessSnapshot>::Success(
                    Snapshot(handle, *record));
            }
        }
        const auto terminal = [&] {
            const auto* current = Get(handle);
            return current == nullptr || IsTerminal(current->State);
        };
        if (!_changed.wait_for(lock, StopGracePeriod, terminal)) {
            record = Get(handle);
            if (record != nullptr && record->ProcessId > 0 &&
                ::kill(-record->ProcessId, SIGKILL) != 0 && errno != ESRCH) {
                const auto signalError = errno;
                PollRecord(*record, Clock::now());
                if (IsTerminal(record->State)) {
                    return Result<ProcessSnapshot>::Success(
                        Snapshot(handle, *record));
                }
                return Result<ProcessSnapshot>::Failure(
                    "bootstrap.process.kill_signal_failed",
                    "Could not send SIGKILL to the child process group: " +
                        NativeError(signalError));
            }
            if (!_changed.wait_for(lock, KillReapTimeout, terminal)) {
                return Result<ProcessSnapshot>::Failure(
                    "bootstrap.process.kill_reap_timeout",
                    "The child process did not become waitable within the bounded SIGKILL reap period; ProcessService retains ownership and will continue monitoring it.");
            }
        }
        record = Get(handle);
        if (record == nullptr) {
            return InvalidHandle<ProcessSnapshot>();
        }
        return Result<ProcessSnapshot>::Success(Snapshot(handle, *record));
#endif
    }

    Result<void> Release(ProcessHandle handle) {
#if !defined(__APPLE__)
        static_cast<void>(handle);
        return UnsupportedPlatform<void>();
#else
        std::lock_guard lock(_mutex);
        auto* record = Get(handle);
        if (record == nullptr) {
            return InvalidHandle<void>();
        }
        if (!IsTerminal(record->State)) {
            return Result<void>::Failure(
                "bootstrap.process.not_terminal",
                "A managed process can be released only after it reaches a terminal state.");
        }
        Discard(handle);
        _changed.notify_all();
        return Result<void>::Success();
#endif
    }

private:
#if defined(__APPLE__)
    struct Record final {
        ProcessLaunchRequest Request;
        pid_t ProcessId = -1;
        ProcessState State = ProcessState::Running;
        bool RestartOnExit = false;
        bool StopRequested = false;
        std::uint64_t SuccessfulLaunches = 0;
        std::uint64_t RestartCount = 0;
        std::size_t BackoffStep = 0;
        Clock::time_point StartedAt;
        Clock::time_point RestartAt;
        std::optional<std::int32_t> ExitCode;
        std::optional<std::int32_t> TerminationSignal;
        std::optional<Error> LastLaunchError;
        LateChildReaper::Reservation ReapReservation;
        int CaptureFd = -1;
        std::string CapturedOutput;
        bool OutputTruncated = false;
    };

    struct Slot final {
        std::uint32_t Generation = 1;
        std::optional<Record> Value;
    };

    std::optional<ProcessHandle> Emplace(Record record) {
        const auto limit = std::min(
            ManagedProcessLimitForTesting.load(std::memory_order_acquire),
            _slots.size());
        for (std::size_t index = 0; index < limit; ++index) {
            auto& slot = _slots[index];
            if (slot.Generation == 0 || slot.Value.has_value()) continue;
            slot.Value.emplace(std::move(record));
            return ProcessHandle{
                static_cast<std::uint32_t>(index), slot.Generation};
        }
        return std::nullopt;
    }

    void Discard(ProcessHandle handle) noexcept {
        if (handle.Index >= _slots.size()) return;
        auto& slot = _slots[handle.Index];
        if (slot.Generation != handle.Generation || !slot.Value.has_value()) {
            return;
        }
        if (slot.Value->CaptureFd >= 0) ::close(slot.Value->CaptureFd);
        slot.Value.reset();
        AdvanceIdentity(slot.Generation);
    }

    Record* Get(ProcessHandle handle) {
        if (!handle.IsValid() || handle.Index >= _slots.size()) {
            return nullptr;
        }
        auto& slot = _slots[handle.Index];
        if (slot.Generation != handle.Generation || !slot.Value.has_value()) {
            return nullptr;
        }
        return &*slot.Value;
    }

    const Record* Get(ProcessHandle handle) const {
        if (!handle.IsValid() || handle.Index >= _slots.size()) {
            return nullptr;
        }
        const auto& slot = _slots[handle.Index];
        if (slot.Generation != handle.Generation || !slot.Value.has_value()) {
            return nullptr;
        }
        return &*slot.Value;
    }

    ProcessSnapshot Snapshot(
        ProcessHandle handle,
        const Record& record) const {
        return ProcessSnapshot{
            handle,
            record.ProcessId > 0
                ? static_cast<std::uint64_t>(record.ProcessId)
                : 0,
            record.State,
            record.SuccessfulLaunches,
            record.RestartCount,
            record.ExitCode,
            record.TerminationSignal,
            record.LastLaunchError,
            record.CapturedOutput,
            record.OutputTruncated,
        };
    }

    static void DrainCapture(Record& record) noexcept {
        if (record.CaptureFd < 0) return;
        std::array<char, 4096> buffer{};
        std::size_t drained = 0;
        while (drained < MaximumCapturedOutputBytes) {
            const auto count = ::read(record.CaptureFd,
                buffer.data(), buffer.size());
            if (count > 0) {
                drained += static_cast<std::size_t>(count);
                const auto remaining = record.Request.CaptureOutputBytes -
                    record.CapturedOutput.size();
                const auto retained = std::min(
                    remaining, static_cast<std::size_t>(count));
                record.CapturedOutput.append(buffer.data(), retained);
                record.OutputTruncated |= retained < static_cast<std::size_t>(count);
            } else if (count == 0) {
                ::close(record.CaptureFd);
                record.CaptureFd = -1;
                return;
            } else if (errno != EINTR) {
                return;
            }
        }
    }

    void RecordExit(Record& record, int status, Clock::time_point now) {
        DrainCapture(record);
        if (record.CaptureFd >= 0) {
            ::close(record.CaptureFd);
            record.CaptureFd = -1;
        }
        LateChildReaper::Instance().Release(record.ReapReservation);
        record.ReapReservation = {};
        record.ProcessId = -1;
        record.ExitCode.reset();
        record.TerminationSignal.reset();
        if (WIFEXITED(status)) {
            record.ExitCode = WEXITSTATUS(status);
        } else if (WIFSIGNALED(status)) {
            record.TerminationSignal = WTERMSIG(status);
        }

        if (_shuttingDown || record.StopRequested) {
            record.State = ProcessState::Stopped;
            return;
        }
        if (!record.RestartOnExit) {
            record.State = ProcessState::Exited;
            return;
        }
        if (now - record.StartedAt >= StableRunDuration) {
            record.BackoffStep = 0;
        }
        const auto delay = RestartBackoff[std::min(
            record.BackoffStep, RestartBackoff.size() - 1)];
        if (record.BackoffStep + 1 < RestartBackoff.size()) {
            ++record.BackoffStep;
        }
        record.RestartAt = now + delay;
        record.State = ProcessState::RestartBackoff;
    }

    static void ScheduleRestartRetry(
        Record& record, Clock::time_point now) noexcept {
        const auto delay = RestartBackoff[std::min(
            record.BackoffStep, RestartBackoff.size() - 1)];
        if (record.BackoffStep + 1 < RestartBackoff.size()) {
            ++record.BackoffStep;
        }
        record.RestartAt = now + delay;
        record.State = ProcessState::RestartBackoff;
    }

    void PollRecord(Record& record, Clock::time_point now) {
        if (record.State == ProcessState::Running) {
            DrainCapture(record);
            if (ManagedReapingPausedForTesting.load(
                    std::memory_order_acquire)) {
                return;
            }
            int status = 0;
            const auto waited = waitpid(record.ProcessId, &status, WNOHANG);
            if (waited == record.ProcessId) {
                RecordExit(record, status, now);
                _changed.notify_all();
            } else if (waited < 0 && errno == ECHILD) {
                if (record.CaptureFd >= 0) {
                    ::close(record.CaptureFd);
                    record.CaptureFd = -1;
                }
                LateChildReaper::Instance().Release(
                    record.ReapReservation);
                record.ReapReservation = {};
                record.ProcessId = -1;
                try {
                    record.LastLaunchError = Error{
                        "bootstrap.process.wait_failed",
                        "waitpid reported that the managed child no longer belongs to this Host.",
                    };
                } catch (...) {
                    record.LastLaunchError.reset();
                }
                record.State = record.StopRequested
                                   ? ProcessState::Stopped
                                   : ProcessState::Exited;
                _changed.notify_all();
            } else if (waited < 0 && errno != EINTR) {
                // A transient or platform wait failure cannot discard PID
                // ownership. Keep the record Running and retry on a later
                // monitor pass.
                _changed.notify_all();
            }
            return;
        }
        if (record.State != ProcessState::RestartBackoff ||
            record.StopRequested || now < record.RestartAt) {
            return;
        }

        LateChildReaper::Reservation reapReservation;
        if (!LateChildReaper::Instance().Reserve(reapReservation)) {
            ScheduleRestartRetry(record, now);
            _changed.notify_all();
            return;
        }
        ScopeExit releaseReservation([&] {
            LateChildReaper::Instance().Release(reapReservation);
        });

        int captureFd = -1;
        ScopeExit closeCapture([&] {
            if (captureFd >= 0) ::close(captureFd);
        });
        std::optional<Result<std::uint64_t>> spawned;
        try {
            spawned.emplace(Spawn(record.Request, false, &captureFd));
        } catch (...) {
            ScheduleRestartRetry(record, now);
            _changed.notify_all();
            return;
        }
        if (!*spawned) {
            try {
                record.LastLaunchError = spawned->GetError();
            } catch (...) {
                record.LastLaunchError.reset();
            }
            ScheduleRestartRetry(record, now);
            _changed.notify_all();
            return;
        }
        const auto process = static_cast<pid_t>(spawned->Value());
        releaseReservation.Release();
        ScopeExit releaseProcess([&] {
            ReleaseOrAdoptSpawnedProcess(process, reapReservation);
        });
        if (FailNextRestartCommitForTesting.exchange(
                false, std::memory_order_acq_rel)) {
            try {
                record.LastLaunchError = Error{
                    "bootstrap.process.restart_commit_failed",
                    "The Host rejected the restarted process before publication."};
            } catch (...) {
                record.LastLaunchError.reset();
            }
            ScheduleRestartRetry(record, now);
            _changed.notify_all();
            return;
        }

        record.ProcessId = process;
        record.State = ProcessState::Running;
        record.StartedAt = now;
        record.ExitCode.reset();
        record.TerminationSignal.reset();
        record.LastLaunchError.reset();
        record.ReapReservation = reapReservation;
        record.CaptureFd = captureFd;
        captureFd = -1;
        ++record.SuccessfulLaunches;
        ++record.RestartCount;
        releaseProcess.Release();
        _changed.notify_all();
    }

    bool AllTerminal() const {
        return std::all_of(
            _slots.begin(), _slots.end(), [](const Slot& slot) {
                return !slot.Value.has_value() ||
                       IsTerminal(slot.Value->State);
            });
    }

    void Monitor() {
        std::unique_lock lock(_mutex);
        while (!_monitorStopping) {
            const auto now = Clock::now();
            for (auto& slot : _slots) {
                if (slot.Value.has_value()) {
                    try {
                        PollRecord(*slot.Value, now);
                    } catch (...) {
                        auto& record = *slot.Value;
                        if (record.State == ProcessState::RestartBackoff) {
                            ScheduleRestartRetry(record, now);
                        }
                        _changed.notify_all();
                    }
                }
            }
            _changed.wait_for(lock, MonitorInterval, [this] {
                return _monitorStopping;
            });
        }
    }

    void Shutdown() {
        std::shared_ptr<DetachedLaunchLifetime> lifetime;
        {
            std::lock_guard lock(_mutex);
            if (_shuttingDown) {
                return;
            }
            _shuttingDown = true;
            lifetime = _detachedLaunchLifetime;
        }
        // Detached handoff is bounded by the same deadline as the public
        // handshake.  Waiting on the shared lifetime object keeps a launch
        // thread from touching Impl after its owner begins teardown.
        {
            std::unique_lock lifetimeLock(lifetime->Mutex);
            const auto launchDeadline = Clock::now() +
                DetachedHandshakeTimeout + 500ms;
            lifetime->Changed.wait_until(
                lifetimeLock,
                launchDeadline,
                [&lifetime] { return lifetime->InFlight == 0; });
        }
        std::unique_lock lock(_mutex);
        for (auto& slot : _slots) {
            if (!slot.Value.has_value() ||
                IsTerminal(slot.Value->State)) {
                continue;
            }
            auto& record = *slot.Value;
            record.StopRequested = true;
            if (record.State == ProcessState::RestartBackoff) {
                record.State = ProcessState::Stopped;
            } else if (record.ProcessId > 0) {
                static_cast<void>(::kill(-record.ProcessId, SIGTERM));
            }
        }
        _changed.notify_all();

        const auto deadline = Clock::now() + StopGracePeriod;
        _changed.wait_until(lock, deadline, [this] { return AllTerminal(); });
        if (!AllTerminal()) {
            for (auto& slot : _slots) {
                if (slot.Value.has_value() &&
                    slot.Value->State == ProcessState::Running &&
                    slot.Value->ProcessId > 0) {
                    static_cast<void>(
                        ::kill(-slot.Value->ProcessId, SIGKILL));
                }
            }
            const auto killDeadline = Clock::now() + KillReapTimeout;
            _changed.wait_until(
                lock, killDeadline, [this] { return AllTerminal(); });
        }
        _monitorStopping = true;
        _changed.notify_all();
        lock.unlock();
        if (_monitor.joinable()) {
            _monitor.join();
        }

        // Every running record acquired this exact handoff slot before spawn,
        // so shutdown only performs no-throw scalar ownership transfers.
        for (auto& slot : _slots) {
            if (!slot.Value.has_value()) continue;
            auto& record = *slot.Value;
            if (record.CaptureFd >= 0) {
                ::close(record.CaptureFd);
                record.CaptureFd = -1;
            }
            if (record.State == ProcessState::Running &&
                record.ProcessId > 0) {
                const auto process = record.ProcessId;
                const auto reservation = record.ReapReservation;
                record.ProcessId = -1;
                record.ReapReservation = {};
                static_cast<void>(LateChildReaper::Instance().Adopt(
                    reservation, process));
            } else if (record.ReapReservation.IsValid()) {
                LateChildReaper::Instance().Release(record.ReapReservation);
                record.ReapReservation = {};
            }
        }
        {
            std::lock_guard lifetimeLock(lifetime->Mutex);
            _detachedLaunchLifetime.reset();
        }
    }
#else
    void Shutdown() {}
#endif

    template <typename T>
    static Result<T> InvalidHandle() {
        return Result<T>::Failure(
            "bootstrap.process.invalid_handle",
            "The process handle is inactive or belongs to an older generation.");
    }

    mutable std::mutex _mutex;
    std::condition_variable _changed;
    std::filesystem::path _tyeExecutable;
    bool _shuttingDown = false;
    bool _monitorStopping = false;
    std::shared_ptr<DetachedLaunchLifetime> _detachedLaunchLifetime =
        std::make_shared<DetachedLaunchLifetime>();
    std::thread _monitor;
#if defined(__APPLE__)
    std::array<Slot, ManagedProcessCapacity> _slots{};
#endif
};

namespace process_service_test {
struct Access final {
#if defined(__APPLE__)
    static bool SeedManaged(ProcessService& service, std::size_t index, std::uint32_t generation) noexcept {
        auto& owner = *service._impl;
        std::lock_guard lock(owner._mutex);
        if (index >= owner._slots.size() || !generation) return false;
        auto& slot = owner._slots[index];
        if (slot.Value || !slot.Generation || generation < slot.Generation) return false;
        slot.Generation = generation;
        return true;
    }
    static bool SeedReap(std::size_t index, std::uint32_t generation) noexcept {
        auto& owner = LateChildReaper::Instance();
        std::lock_guard lock(owner._mutex);
        if (index >= owner._slots.size() || !generation) return false;
        auto& slot = owner._slots[index];
        if (slot.Reserved || slot.Process > 0 || !slot.Generation || generation < slot.Generation) return false;
        slot.Generation = generation;
        return true;
    }
#endif
};
bool SeedFreeManagedGeneration(ProcessService& service, std::size_t index, std::uint32_t generation) noexcept {
#if defined(__APPLE__)
    return Access::SeedManaged(service, index, generation);
#else
    static_cast<void>(service); static_cast<void>(index); static_cast<void>(generation);
    return false;
#endif
}
bool SeedFreeReapGeneration(std::size_t index, std::uint32_t generation) noexcept {
#if defined(__APPLE__)
    return Access::SeedReap(index, generation);
#else
    static_cast<void>(index); static_cast<void>(generation);
    return false;
#endif
}
} // namespace process_service_test

ProcessService::ProcessService() : _impl(std::make_unique<Impl>()) {}
ProcessService::~ProcessService() = default;

Result<void> ProcessService::SetTyeExecutable(
    const std::filesystem::path& executable) {
    return _impl->SetTyeExecutable(executable);
}

Result<ProcessHandle> ProcessService::Launch(
    ProcessLaunchRequest request,
    bool restartOnExit) {
    return _impl->Launch(std::move(request), restartOnExit);
}

Result<std::uint64_t> ProcessService::LaunchDetached(
    ProcessLaunchRequest request) {
    return _impl->LaunchDetached(std::move(request));
}

Result<ProcessLaunchRequest> ProcessService::MakeTyeRequest(
    TyeProcessLaunchRequest request) const {
    return _impl->MakeTyeRequest(std::move(request));
}

Result<ProcessSnapshot> ProcessService::Query(ProcessHandle handle) const {
    return _impl->Query(handle);
}

Result<std::optional<ProcessSnapshot>> ProcessService::Wait(
    ProcessHandle handle,
    std::optional<std::chrono::milliseconds> timeout) {
    return _impl->Wait(handle, timeout);
}

Result<ProcessSnapshot> ProcessService::Stop(ProcessHandle handle) {
    return _impl->Stop(handle);
}

Result<void> ProcessService::Release(ProcessHandle handle) {
    return _impl->Release(handle);
}

}  // namespace tye::bootstrap
