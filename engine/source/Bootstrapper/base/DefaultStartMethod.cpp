#include <Bootstrapper/include/coreOnly/tye/bootstrapper/StartMethodApi.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <exception>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <new>
#include <string>
#include <string_view>
#include <optional>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <vector>

#if defined(__APPLE__)
#include <pthread.h>
#endif

#if defined(TYE_START_METHOD_TESTING) && defined(__APPLE__)
#include <libproc.h>
#include <unistd.h>
#endif

#include <Bootstrapper/include/coreOnly/tye/bootstrapper/Bootstrapper.hpp>
#include <Executor/include/coreOnly/tye/executor/Executor.hpp>
#include <Executor/include/coreOnly/tye/execution/LocationDirectory.hpp>
#include <Executor/include/coreOnly/tye/execution/LocationRoot.hpp>
#include <Executor/include/coreOnly/tye/executor/AsyncHostExtensionRegistry.hpp>
#include <WorldManager/include/coreOnly/tye/world/AccessCAbiBridge.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/Scheduler.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldManager.hpp>
#include <WorldManager/include/coreOnly/tye/world/AccessRegistry.hpp>
#include <WorldManager/include/coreOnly/tye/world/LocationObjectConstruction.hpp>
#include <common/include/coreOnly/tye/common/EventLog.hpp>
#include <common/include/coreOnly/tye/common/BudgetLedger.hpp>
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeControl.hpp>
#include <Editor/include/Interface/tye/editor/EditorDirectoryPanelApi.hpp>
#include <Editor/include/Interface/tye/editor/EditorProjectBuildPanelApi.hpp>
#include <Editor/include/Interface/tye/editor/EditorConsolePanelApi.hpp>
#include <ProjectManager/include/Interface/tye/project/ProjectLaunchIntentApi.hpp>
#include <ProjectManager/include/Interface/tye/project/ProjectContextApi.hpp>
#include <ModuleSdk/include/Interface/tye/module/HostExitIntentApi.hpp>
#include "../default/service/ProjectSession.hpp"
#include "../default/service/ProjectBuildRunner.hpp"
#include "../default/service/ProjectWorldBuild.hpp"
#include "../default/service/ProjectWorkspacePanelBridge.hpp"
#include "../default/service/ProjectWorldOpenBridge.hpp"
#include "../default/service/ProjectPlaybackBridge.hpp"
#include "../default/service/ProjectContentPublishBridge.hpp"
#include "../default/service/RuntimeConfigurationLoader.hpp"
#include "../default/service/EngineLaunch.hpp"
#include "../default/service/FailureDiagnostics.hpp"
#include "../default/service/CompiledGraphExport.hpp"

#ifndef TYE_START_METHOD_BUILD_ID
#define TYE_START_METHOD_BUILD_ID "development"
#endif

namespace tye::bootstrap {
namespace {

void CopyText(
    char* target,
    std::size_t capacity,
    std::string_view value) noexcept {
    if (target == nullptr || capacity == 0) {
        return;
    }
    const auto count = std::min(capacity - 1, value.size());
    std::memcpy(target, value.data(), count);
    target[count] = '\0';
}

struct BoundaryFailureRecord final {
    char Code[64]{};
    char Message[384]{};
};

class BoundaryFailureMailbox final {
public:
    static constexpr std::uint64_t Capacity = 8;

    [[nodiscard]] bool Push(
        std::string_view code,
        std::string_view message) noexcept {
        const auto write = _write.load(std::memory_order_relaxed);
        const auto read = _read.load(std::memory_order_acquire);
        if (write - read >= Capacity) return false;
        auto& slot = _records[write % Capacity];
        slot = {};
        CopyText(slot.Code, sizeof(slot.Code), code);
        CopyText(slot.Message, sizeof(slot.Message), message);
        _write.store(write + 1, std::memory_order_release);
        return true;
    }

    [[nodiscard]] bool Pop(BoundaryFailureRecord& record) noexcept {
        const auto read = _read.load(std::memory_order_relaxed);
        const auto write = _write.load(std::memory_order_acquire);
        if (read == write) return false;
        record = _records[read % Capacity];
        _read.store(read + 1, std::memory_order_release);
        return true;
    }

private:
    std::array<BoundaryFailureRecord, Capacity> _records{};
    std::atomic<std::uint64_t> _write{0};
    std::atomic<std::uint64_t> _read{0};
};

void SetError(
    StartMethodError* error,
    std::string_view code,
    std::string_view message) noexcept {
    if (error == nullptr) {
        return;
    }
    CopyText(error->Code, sizeof(error->Code), code);
    CopyText(error->Message, sizeof(error->Message), message);
}

bool ValidateRequest(
    const StartMethodRequest& request,
    StartMethodError* error) noexcept {
    if (!HasSupportedStartMethodContract(request) ||
        request.Bootstrap == nullptr || request.ExecutablePath == nullptr ||
        request.ExecutablePath[0] == '\0' || request.ArgumentCount <= 0 ||
        request.Arguments == nullptr || request.Arguments[0] == nullptr) {
        SetError(
            error,
            "bootstrap.default.request_invalid",
            "The default start method received an invalid request.");
        return false;
    }
    return true;
}

void ReportStartupFailure(const Error& failure) noexcept {
    // Preserve the original Start reason before a later cleanup blocker takes
    // the bounded outward error slot. Use existing fixed-size error storage;
    // diagnostic output never changes the cleanup state or its result.
    StartMethodError bounded{};
    SetError(&bounded, failure.Code(), failure.Message());
    std::fprintf(stderr, "Host startup failure: code=%s message=%s truncated=%d\n",
        bounded.Code, bounded.Message,
        failure.Code().size() >= sizeof(bounded.Code) ||
            failure.Message().size() >= sizeof(bounded.Message));
}

void ReportFailureEvents(const EventLog& events, std::uint64_t firstRevision,
                         const SchedulerRunReport* run = nullptr) noexcept {
    detail::ReportFailureEvents(events, firstRevision, run);
}

struct DefaultStartOptions final {
    std::uint64_t Epochs = 1;
    bool EpochsSpecified = false;
    std::optional<std::string> RuntimeConfigPath;
    int EngineLease = -1;
};

bool ParseOptions(
    const StartMethodRequest& request,
    DefaultStartOptions& options,
    StartMethodError* error) noexcept {
    for (std::int32_t index = 1; index < request.ArgumentCount; ++index) {
        if (request.Arguments[index] == nullptr) {
            SetError(
                error,
                "bootstrap.default.argument_invalid",
                "The default start method received a null argument.");
            return false;
        }
        const std::string_view argument(request.Arguments[index]);
        if (argument == "--engine-lease-fd") {
            if (++index < request.ArgumentCount && request.Arguments[index] && options.EngineLease == -1) {
                const std::string_view value(request.Arguments[index]);
                const auto parsed = std::from_chars(value.data(), value.data() + value.size(), options.EngineLease);
                if (parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size() && options.EngineLease >= 3)
                    continue;
            }
            SetError(error, "bootstrap.engine_lease_invalid", "A single inherited engine lease descriptor is required.");
            return false;
        }
        if (argument != "--epochs" && argument != "--runtime-config") {
            continue;
        }
        if (++index >= request.ArgumentCount ||
            request.Arguments[index] == nullptr) {
            SetError(
                error,
                argument == "--runtime-config"
                    ? "bootstrap.runtime_config_missing"
                    : "bootstrap.epochs_missing",
                argument == "--runtime-config"
                    ? "--runtime-config requires a path."
                    : "--epochs requires an integer value.");
            return false;
        }
        const std::string_view value(request.Arguments[index]);
        if (argument == "--runtime-config") {
            if (options.RuntimeConfigPath.has_value() || value.empty() ||
                value.starts_with("--")) {
                SetError(
                    error,
                    "bootstrap.runtime_config_invalid",
                    "--runtime-config must be specified exactly once with a path.");
                return false;
            }
            try {
                options.RuntimeConfigPath = std::string(value);
            } catch (const std::exception& exception) {
                SetError(error, "bootstrap.default.exception", exception.what());
                return false;
            } catch (...) {
                SetError(error, "bootstrap.default.exception",
                    "The default start method could not copy its configuration path.");
                return false;
            }
            continue;
        }
        if (options.EpochsSpecified) {
            SetError(
                error,
                "bootstrap.epochs_duplicate",
                "--epochs may be specified only once.");
            return false;
        }
        const auto parsed = std::from_chars(
            value.data(), value.data() + value.size(), options.Epochs);
        if (parsed.ec != std::errc{} ||
            parsed.ptr != value.data() + value.size() || options.Epochs == 0) {
            SetError(
                error,
                "bootstrap.epochs_invalid",
                "--epochs must be a positive integer.");
            return false;
        }
        options.EpochsSpecified = true;
    }
    if (options.EngineLease >= 0 && !options.RuntimeConfigPath) {
        SetError(error, "bootstrap.engine_lease_invalid", "An inherited engine lease requires a runtime configuration.");
        return false;
    }
    return true;
}

struct DefaultEpochBoundary final {
    RuntimeControl& Runtime;
    WorldManager& RuntimeWorlds;
    Scheduler& Scheduling;
    EventLog& Events;
    EventLogStats LastConsoleStats;
    ModuleGenerationOwner LastConsoleOwner{};
    bool LastConsoleComplete = false;

    DefaultEpochBoundary(
        RuntimeControl& runtime,
        Scheduler& scheduling,
        EventLog& events, WorldManager& worlds) noexcept
        : Runtime(runtime),
          RuntimeWorlds(worlds),
          Scheduling(scheduling),
          Events(events) {}

    ~DefaultEpochBoundary() {
        // The worker borrows this object's mutex, wake condition and owners.
        // Join before member destruction, including exceptional scope exits.
        StopProjectMonitor();
    }

    service::ProjectSession* Project = nullptr;
    std::mutex* ProjectMutex = nullptr;
    ModuleManager* Modules = nullptr;
    service::ProjectWorldOpenBridge WorldOpen;
    service::ProjectPlaybackBridge Playback;
    std::function<bool(WorldHandle)> CanStartPlayback;
    std::function<void()> UpdateProjectBuild;
    std::function<void()> UpdateProjectLaunch;
    std::function<void()> UpdateProjectWorkspace;
    std::function<void()> UpdateProjectContent;
    bool RestartOnChange = false;
    std::atomic<bool> RestartRequested{false};
    std::atomic<bool> PublicationAllowed{true};
    std::string LastMonitorErrorKey;
    BoundaryFailureMailbox BoundaryFailures;
    std::atomic<bool> BoundaryFailureOverflow{false};

    template <class Operation>
    auto WithProjectLock(Operation&& operation) {
        if (ProjectMutex != nullptr) {
            std::lock_guard lock(*ProjectMutex);
            return operation();
        }
        return operation();
    }

    void DrainBoundaryFailures() noexcept {
        const auto record = [this](
                                std::string_view code,
                                std::string_view message) noexcept {
            try {
                Runtime.RecordBoundaryFailure(
                    std::string(code), std::string(message));
                Events.EmitKernel([&] {
                    return Event::Create(
                        Severity::CoreFatal,
                        DiagnosticPhase::EpochBoundary,
                        KernelDiagnosticProducer(
                            MakeTypeId("tye.bootstrap.default_start_method")),
                        std::string(code),
                        std::string(message),
                        {});
                });
            } catch (...) {
            }
        };
        BoundaryFailureRecord failure;
        while (BoundaryFailures.Pop(failure)) {
            record(failure.Code, failure.Message);
        }
        if (BoundaryFailureOverflow.exchange(
                false, std::memory_order_acq_rel)) {
            record(
                "runtime.boundary_failure_mailbox_overflow",
                "The fixed EpochBoundary failure mailbox exhausted its capacity.");
        }
    }

    void EmitMonitorError(
        std::string_view code, std::string_view message) noexcept {
        try {
            const auto key = std::string(code) + "\n" + std::string(message);
            if (key == LastMonitorErrorKey) {
                return;
            }
            LastMonitorErrorKey = key;
            Events.EmitKernel([&] {
                return Event::Create(
                    Severity::RecoverableError,
                    DiagnosticPhase::Runtime,
                    KernelDiagnosticProducer(
                        MakeTypeId("tye.bootstrap.default_start_method")),
                    std::move(code),
                    std::move(message),
                    {});
            });
        } catch (...) {
        }
    }

    void ClearMonitorError() noexcept {
        try {
            LastMonitorErrorKey.clear();
        } catch (...) {
        }
    }

    void StartProjectMonitor() {
        if (Project == nullptr || !RestartOnChange ||
            ProjectMonitor.joinable()) {
            return;
        }
        ProjectMonitor = std::jthread(
            [this](std::stop_token stop) {
                auto backoff = std::chrono::milliseconds(5);
                while (!stop.stop_requested() &&
                       !RestartRequested.load(std::memory_order_acquire)) {
                    bool hadError = false;
                    try {
                        auto refresh = WithProjectLock([&] {
                            return Project->Refresh();
                        });
                        if (!refresh) {
                            hadError = true;
                            EmitMonitorError(
                                refresh.GetError().Code(),
                                refresh.GetError().Message());
                        } else if (
                            refresh.Value().Kind ==
                            service::ProjectSessionRefreshKind::ManagerRestartRequired) {
                            RestartRequested.store(
                                true, std::memory_order_release);
                            break;
                        } else if (
                            refresh.Value().Kind ==
                                service::ProjectSessionRefreshKind::CandidateReady &&
                            refresh.Value().Plan.has_value()) {
                            const auto& candidate = *refresh.Value().Plan;
                            auto action = Runtime.EvaluateAssemblyCandidate(
                                candidate.Assembly);
                            const bool identityChanged = WithProjectLock([&] {
                                const auto& active = Project->Current();
                                return candidate.Project.ProjectId !=
                                        active.Project.ProjectId ||
                                    candidate.Project.ProjectRoot !=
                                        active.Project.ProjectRoot ||
                                    candidate.Project.CacheRoot !=
                                        active.Project.CacheRoot;
                            });
                            if (!action) {
                                WithProjectLock([&] {
                                    Project->Cancel(refresh.Value().Candidate);
                                });
                                hadError = true;
                                EmitMonitorError(
                                    action.GetError().Code(),
                                    action.GetError().Message());
                            } else if (
                                action.Value() == RuntimeAssemblyAction::Unchanged &&
                                !identityChanged) {
                                auto committed = WithProjectLock([&] {
                                    return Project->Commit(
                                        refresh.Value().Candidate);
                                });
                                if (!committed) {
                                    WithProjectLock([&] {
                                        Project->Cancel(refresh.Value().Candidate);
                                    });
                                    hadError = true;
                                    EmitMonitorError(
                                        committed.GetError().Code(),
                                        committed.GetError().Message());
                                }
                            } else {
                                WithProjectLock([&] {
                                    Project->Cancel(refresh.Value().Candidate);
                                });
                                RestartRequested.store(
                                    true, std::memory_order_release);
                                break;
                            }
                        }
                    } catch (const std::exception& exception) {
                        hadError = true;
                        EmitMonitorError(
                            "project.monitor_exception", exception.what());
                    } catch (...) {
                        hadError = true;
                        EmitMonitorError(
                            "project.monitor_exception",
                            "ProjectSession monitoring threw an unknown exception.");
                    }
                    if (!hadError) {
                        ClearMonitorError();
                    }
                    if (hadError) {
                        backoff = std::min(
                            backoff * 2, std::chrono::milliseconds(1000));
                    } else {
                        backoff = std::chrono::milliseconds(5);
                    }
                    std::unique_lock wakeLock(MonitorMutex);
                    MonitorWake.wait_for(
                        wakeLock,
                        stop,
                        backoff,
                        [this] {
                            return RestartRequested.load(
                                std::memory_order_acquire);
                        });
                }
            });
    }

    void StopProjectMonitor() noexcept {
        if (!ProjectMonitor.joinable()) return;
        ProjectMonitor.request_stop();
        MonitorWake.notify_all();
        ProjectMonitor.join();
    }

    void UpdateProjectDirectory() noexcept {
        if (Project == nullptr || Modules == nullptr) return;
        CapabilityLease<editor::EditorDirectoryPanelApi> api;
        editor::DirectoryPanelRequest request{};
        const auto text = [](std::string_view value) noexcept {
            return editor::DirectoryPanelText{value.data(), value.size()};
        };
        try {
            auto acquired = Modules->AcquireCapability<editor::EditorDirectoryPanelApi>();
            if (!acquired) return;
            api = std::move(acquired).Value();
            if (!api->TakeRequest || !api->Publish) return;
            if (!api->TakeRequest(api->Context, &request) ||
                request.Size > editor::MaxDirectoryPanelPathBytes) return;
            const std::string directory(request.Directory, request.Size);
            std::string projectName;
            auto listed = WithProjectLock([&] {
                projectName = Project->Current().Project.ProjectName;
                return Project->ListDirectory(directory);
            });
            std::vector<editor::DirectoryPanelEntryInput> entries;
            std::string error;
            if (listed) {
                const auto& found = listed.Value();
                entries.reserve(found.size());
                for (const auto& item : found) {
                    entries.push_back({
                        text(item.Path), text(item.Name),
                        static_cast<editor::DirectoryPanelEntryKind>(item.Kind),
                    });
                }
                const editor::DirectoryPanelInput input{
                    sizeof(editor::DirectoryPanelInput), text(projectName),
                    text(directory), entries.data(),
                    static_cast<std::uint32_t>(entries.size()), {},
                };
                static_cast<void>(api->Publish(api->Context, &input));
                return;
            }
            error = listed.GetError().Message();
            const editor::DirectoryPanelInput input{
                sizeof(editor::DirectoryPanelInput), text(projectName),
                text(directory), nullptr, 0, text(error),
            };
            static_cast<void>(api->Publish(api->Context, &input));
        } catch (...) {
            if (!api || !api->Publish) return;
            constexpr std::string_view message =
                "The project directory could not be displayed.";
            const editor::DirectoryPanelInput input{
                sizeof(editor::DirectoryPanelInput), {},
                text(std::string_view(request.Directory, request.Size)),
                nullptr, 0, text(message),
            };
            static_cast<void>(api->Publish(api->Context, &input));
        }
    }

    void UpdateEditorConsole() noexcept {
        if (Modules == nullptr) return;
        try {
            auto acquired = Modules->AcquireCapability<
                editor::EditorConsolePanelApi>();
            if (!acquired) return;
            auto api = std::move(acquired).Value();
            if (!api->ReadRequest || !api->Publish) return;
            editor::ConsolePanelRequest request{};
            if (!api->ReadRequest(api->Context, &request) ||
                request.StructSize < sizeof(request) ||
                request.FromRevision == 0 ||
                request.MaximumEvents == 0 ||
                request.MaximumEvents > editor::MaxConsoleBatchEvents)
                return;
            const auto stats = Events.Stats();
            if (LastConsoleComplete && LastConsoleOwner == api.Owner() &&
                request.FromRevision == stats.NextRevision &&
                LastConsoleStats.NextRevision == stats.NextRevision &&
                LastConsoleStats.DroppedCount == stats.DroppedCount &&
                LastConsoleStats.FailedEmitCount == stats.FailedEmitCount &&
                LastConsoleStats.BudgetRejectedCount ==
                    stats.BudgetRejectedCount)
                return;
            auto read = Runtime.ReadDiagnosticChanges(
                request.FromRevision, request.MaximumEvents);
            const auto& changes = read.Changes;
            std::vector<editor::ConsolePanelEventInput> events;
            events.reserve(changes.Events.size());
            for (const auto& event : changes.Events) {
                if(const auto* path=std::getenv("TYE_TEST_PROJECT_CONSOLE_TRACE"))if(auto* trace=std::fopen(path,"a")){
                    std::fprintf(trace,"%llu %.*s %.*s\n",static_cast<unsigned long long>(event.Revision),
                        static_cast<int>(event.Code.size()),event.Code.data(),static_cast<int>(event.Message.size()),event.Message.data());std::fclose(trace);
                }
                events.push_back(editor::ConsolePanelEventInput{
                    event.Revision, event.Level,
                    event.Producer.World,
                    {event.Code.data(), event.Code.size()},
                    {event.Message.data(), event.Message.size()},
                });
            }
            editor::ConsolePanelBatchInput batch{};
            batch.EventCount = static_cast<std::uint32_t>(events.size());
            batch.Events = events.data();
            batch.FromRevision = request.FromRevision;
            batch.OldestRevision = changes.OldestRevision;
            batch.NextRevision = changes.NextRevision;
            batch.ContinuationRevision = changes.ContinuationRevision;
            batch.DroppedCount = changes.DroppedCount;
            batch.FailedEmitCount = changes.FailedEmitCount;
            batch.BudgetRejectedCount = changes.BudgetRejectedCount;
            batch.RevisionGap = changes.RevisionGap ? 1u : 0u;
            batch.HasMore = changes.HasMore ? 1u : 0u;
            batch.Complete = changes.Complete ? 1u : 0u;
            if (api->Publish(api->Context, &batch) && changes.Complete) {
                LastConsoleStats = stats;
                LastConsoleOwner = api.Owner();
                LastConsoleComplete = true;
            } else {
                LastConsoleComplete = false;
            }
        } catch (...) {
            // Diagnostic display must not change the Epoch boundary result.
        }
    }

    bool PrepareForEpoch() noexcept {
        DrainBoundaryFailures();
        PublicationAllowed.store(true, std::memory_order_release);
        if (RestartRequested.load(std::memory_order_acquire)) {
            PublicationAllowed.store(false, std::memory_order_release);
            return true;
        }
        const auto runtimeAdvance = Runtime.PrepareForEpoch();
        if (runtimeAdvance.ErrorCode != 0) {
            PublicationAllowed.store(false, std::memory_order_release);
            return false;
        }
        UpdateProjectDirectory();
        if (Project && Modules) WithProjectLock([&] {
            WorldOpen.Update(*Project, *Modules, Runtime, RuntimeWorlds);
            Playback.Update(*Project, *Modules, Runtime, RuntimeWorlds, Events,
                [&](WorldHandle author) { return !CanStartPlayback || CanStartPlayback(author); });
        });
        UpdateEditorConsole();
        if (UpdateProjectBuild) UpdateProjectBuild();
        if (UpdateProjectLaunch) UpdateProjectLaunch();
        if (UpdateProjectWorkspace) UpdateProjectWorkspace();
        if (UpdateProjectContent) UpdateProjectContent();
        return true;
    }

    void BeforeExecutionSwap() noexcept {
        PublicationAllowed.store(true, std::memory_order_release);
        if (RestartRequested.load(std::memory_order_acquire)) {
            PublicationAllowed.store(false, std::memory_order_release);
            Scheduling.RequestStop();
            return;
        }
        if (Modules != nullptr) {
            try {
                auto acquired = Modules->AcquireCapability<abi::HostExitIntentApi>();
                if (acquired) {
                    auto api = std::move(acquired).Value();
                    if (api->IsRequested != nullptr &&
                        api->IsRequested(api->Context) != 0) {
                        PublicationAllowed.store(false, std::memory_order_release);
                        Scheduling.RequestStop();
                        return;
                    }
                }
            } catch (...) {
                // Optional exit providers cannot throw across the boundary.
            }
        }
        const auto boundary = Runtime.CommitReadyAtEpochBoundary();
        if (!boundary.Ready) {
            PublicationAllowed.store(false, std::memory_order_release);
            return;
        }
    }

    bool AllowExecutionSwap() const noexcept {
        return PublicationAllowed.load(std::memory_order_acquire);
    }

    void AfterExecutionSwap() noexcept {
        Runtime.CompleteAtEpochBoundary();
    }

    std::jthread ProjectMonitor;
    std::mutex MonitorMutex;
    std::condition_variable_any MonitorWake;
};

class SchedulerRegistrationGuard final {
public:
    SchedulerRegistrationGuard(
        WorldManager& worlds,
        Scheduler& scheduler,
        void* boundaryContext) noexcept
        : _worlds(worlds),
          _scheduler(scheduler),
          _boundaryContext(boundaryContext) {}

    ~SchedulerRegistrationGuard() {
        Reset();
    }

    void Reset() noexcept {
        if (!_active) return;
        _worlds.UnbindSchedulerTopology(&_scheduler);
        static_cast<void>(
            _scheduler.ClearEpochBoundaryHandler(_boundaryContext));
        static_cast<void>(_scheduler.UnregisterRootSystemHost(
            _worlds.GetStaticSystemHost()));
        _active = false;
    }

private:
    WorldManager& _worlds;
    Scheduler& _scheduler;
    void* _boundaryContext = nullptr;
    bool _active = true;
};

#if defined(TYE_START_METHOD_TESTING)
void AppendDefaultRootLifecycle(const char* event) noexcept {
    const auto* path = std::getenv("TYE_TEST_DEFAULT_ROOT_LIFECYCLE");
    if (path == nullptr || path[0] == '\0') return;
    auto* file = std::fopen(path, "a");
    if (file == nullptr) return;
    std::fputs(event, file);
    std::fputc('\n', file);
    std::fclose(file);
}

void AppendW4CostValue(const char* key, std::uint64_t value) noexcept {
    if (std::getenv("TYE_TEST_W4_COST_TRACE") == nullptr) return;
    char line[128]{};
    std::snprintf(line, sizeof(line), "%s:%llu", key,
        static_cast<unsigned long long>(value));
    AppendDefaultRootLifecycle(line);
}

void AppendW4CostStamp(const char* key) noexcept {
    if (std::getenv("TYE_TEST_W4_COST_SAMPLE") == nullptr) return;
    AppendW4CostValue(key, LocationDirectory::NowNs());
}

void AppendW4ProcessThreads() noexcept {
#if defined(__APPLE__)
    if (std::getenv("TYE_TEST_W4_COST_TRACE") == nullptr) return;
    proc_taskinfo info{};
    if (proc_pidinfo(getpid(), PROC_PIDTASKINFO, 0, &info, sizeof(info)) == sizeof(info))
        AppendW4CostValue("process_threads_after_service_open", info.pti_threadnum);
#endif
}

bool DefaultRootStopBlockedForTesting() noexcept {
    const auto* path = std::getenv("TYE_TEST_DEFAULT_ROOT_STOP_BLOCKER");
    if (path == nullptr || path[0] == '\0') return false;
    std::error_code error;
    return std::filesystem::exists(path, error) && !error;
}

void AppendDefaultGrantLifecycle(const char* event, std::uint64_t identity) noexcept {
    char line[128]{};
    std::snprintf(line, sizeof(line), "%s:%llu", event, static_cast<unsigned long long>(identity));
    AppendDefaultRootLifecycle(line);
}
#else
void AppendDefaultRootLifecycle(const char*) noexcept {}
void AppendW4CostValue(const char*, std::uint64_t) noexcept {}
void AppendW4CostStamp(const char*) noexcept {}
void AppendW4ProcessThreads() noexcept {}
bool DefaultRootStopBlockedForTesting() noexcept { return false; }
#endif

// This role is a Host execution location, not a window or renderer contract.
// It is present only when the StartMethod caller is the physical process main.
constexpr TypeId ProcessMainLocationRole =
    MakeTypeId("tye.location.process_main");

class ProcessMainLocationBridge final {
public:
    Result<void> OpenFromControl(
        std::shared_ptr<LocationRoot> location,
        const HostLocationServiceSpec& service) {
        std::unique_lock lock(_mutex);
        if (_openRequested) {
            return Result<void>::Failure("runtime.process_main_duplicate",
                "The process-main location was requested more than once.");
        }
        _location = std::move(location);
        _input = {*service.Factory, service.CodeLifetime, service.Role,
            service.QueueBytes, service.MaxIdleSliceNs,
            service.QueueEntries, service.CleanupEntries};
        _openRequested = true;
        _changed.notify_all();
        if (!_changed.wait_for(lock, std::chrono::seconds(5),
                [&] { return _openCompleted || _ownerGone; })) {
            _abandoned = true;
            return Result<void>::Failure("runtime.process_main_open_timeout",
                "The process-main thread did not register its location.");
        }
        if (_ownerGone) {
            return Result<void>::Failure("runtime.process_main_owner_gone",
                "The process-main owner left before registration completed.");
        }
        if (_openFailure.has_value()) {
            return Result<void>::Failure(
                _openFailure->Code(), _openFailure->Message());
        }
        return Result<void>::Success();
    }

    Result<void> CloseFromControl() {
        std::unique_lock lock(_mutex);
        if (!_openRequested || (_abandoned && !_openStarted) ||
            (_openCompleted && _openFailure.has_value()) ||
            _closeCompleted) return Result<void>::Success();
        if (_ownerGone) return Result<void>::Failure(
            "runtime.process_main_retirement_blocked",
            "The process-main owner exited before closing its service; the Host root and code must remain pinned until process exit.");
        _closeRequested = true;
        _changed.notify_all();
        if (!_changed.wait_for(lock, std::chrono::milliseconds(100),
                [&] { return _closeCompleted || _ownerGone; }) ||
            !_closeCompleted) {
            return Result<void>::Failure(
                _ownerGone ? "runtime.process_main_retirement_blocked"
                           : "runtime.location_cleanup_pending",
                _ownerGone
                    ? "The process-main owner exited before closing its service; the Host root and code must remain pinned until process exit."
                    : "The process-main owner has not closed its location service.");
        }
        return Result<void>::Success();
    }

    void DriveOnCaller(const std::atomic<bool>& controlDone) noexcept {
        bool openAttempted = false;
        [[maybe_unused]] bool driveRecorded = false;
        std::optional<std::chrono::steady_clock::time_point> exitDeadline;
        for (;;) {
            std::shared_ptr<LocationRoot> location;
            LocationRoot::ServiceInput input;
            TyeAbiOpaqueHandle handle{};
            bool open = false;
            bool close = false;
            {
                std::unique_lock lock(_mutex);
                if (!_openRequested && !controlDone.load(std::memory_order_acquire)) {
                    _changed.wait_for(lock, std::chrono::milliseconds(1));
                }
                if (_openRequested && !openAttempted && !_abandoned) {
                    openAttempted = true;
                    _openStarted = true;
                    location = _location;
                    input = _input;
                    open = true;
                } else if (_openCompleted && !_openFailure.has_value() &&
                           !_closeCompleted) {
                    location = _location;
                    input = _input;
                    handle = _handle;
                    close = _closeRequested;
                } else if (controlDone.load(std::memory_order_acquire)) {
                    _ownerGone = true;
                    _changed.notify_all();
                    return;
                }
            }
            if (open) {
#if defined(TYE_START_METHOD_TESTING)
                auto registered = std::getenv("TYE_TEST_PROCESS_MAIN_OPEN_FAIL")
                    ? Result<TyeAbiOpaqueHandle>::Failure(
                        "runtime.test_process_main_open_failed",
                        "The process-main open failure was injected.")
                    : location->OpenCurrent(input);
#else
                auto registered = location->OpenCurrent(input);
#endif
#if defined(TYE_START_METHOD_TESTING) && defined(__APPLE__)
                if (registered && pthread_main_np() != 0)
                    AppendDefaultRootLifecycle("process-main-open-owner");
#endif
                std::lock_guard lock(_mutex);
                if (registered) _handle = registered.Value();
                else _openFailure = registered.GetError();
                _openCompleted = true;
                _changed.notify_all();
                continue;
            }
            if (!location) {
                std::unique_lock lock(_mutex);
                if (controlDone.load(std::memory_order_acquire)) {
                    _ownerGone = true;
                    _changed.notify_all();
                    return;
                }
                _changed.wait_for(lock, std::chrono::milliseconds(1));
                continue;
            }
            const auto now = LocationDirectory::NowNs();
            const auto pollWithSlack = input.MaxIdleSliceNs > UINT64_MAX - 1000000
                ? UINT64_MAX : input.MaxIdleSliceNs + 1000000;
            const auto slice = std::max<std::uint64_t>(10000000, pollWithSlack);
            const auto deadline = slice > UINT64_MAX - now
                ? UINT64_MAX : now + slice;
            if (close) {
                TyeLocationDriveRequestV1 drive{sizeof(drive), 1,
                    TYE_LOCATION_DRIVE_REQUEST_HASH, 4, 1, 0, 0,
                    deadline};
#if defined(TYE_START_METHOD_TESTING)
                const bool closeBlocked =
                    std::getenv("TYE_TEST_PROCESS_MAIN_CLOSE_BLOCK") != nullptr;
#else
                constexpr bool closeBlocked = false;
#endif
                if (!closeBlocked && location->CloseAndDriveCurrent(handle, drive)) {
#if defined(TYE_START_METHOD_TESTING) && defined(__APPLE__)
                    if (pthread_main_np() != 0)
                        AppendDefaultRootLifecycle("process-main-close-owner");
#endif
                    std::lock_guard lock(_mutex);
                    _closeCompleted = true;
                    _changed.notify_all();
                } else {
                    location->Directory()->DriveCurrentOwner(
                        deadline, 4);
                }
            } else {
                location->Directory()->DriveCurrentOwner(
                    deadline, 4);
#if defined(TYE_START_METHOD_TESTING) && defined(__APPLE__)
                if (!driveRecorded && pthread_main_np() != 0) {
                    AppendDefaultRootLifecycle("process-main-drive-owner");
                    driveRecorded = true;
                }
#endif
            }
            if (controlDone.load(std::memory_order_acquire)) {
                std::lock_guard lock(_mutex);
                if (!exitDeadline) exitDeadline =
                    std::chrono::steady_clock::now() +
                    std::chrono::milliseconds(100);
                if (!_closeRequested || _closeCompleted ||
                    std::chrono::steady_clock::now() >= *exitDeadline) {
                    _ownerGone = true;
                    _changed.notify_all();
                    return;
                }
            }
        }
    }

    void Notify() noexcept { _changed.notify_all(); }

private:
    std::mutex _mutex;
    std::condition_variable _changed;
    std::shared_ptr<LocationRoot> _location;
    LocationRoot::ServiceInput _input;
    TyeAbiOpaqueHandle _handle{};
    std::optional<Error> _openFailure;
    bool _openRequested = false;
    bool _openStarted = false;
    bool _openCompleted = false;
    bool _closeRequested = false;
    bool _closeCompleted = false;
    bool _abandoned = false;
    bool _ownerGone = false;
};

class DefaultHostRoot final {
public:
    struct OwnedLocationService final {
        std::jthread Thread;
        std::atomic<bool> Done{false};
    };

    DefaultHostRoot(
        HostRetainedRootServices services,
        HostRetainedRootToken reservation) noexcept
        : Services(services), Reservation(reservation) {}

    ~DefaultHostRoot() {
        for (auto& owner : OwnedLocationThreads) owner->Thread.request_stop();
        if (LocationRoot) LocationRoot->NotifyOwners();
        for (auto& owner : OwnedLocationThreads)
            if (owner->Thread.joinable()) owner->Thread.join();
        if (Modules != nullptr) {
            Modules->BindLifecycleRetirementWake(nullptr, nullptr);
        }
        if (Reservation.IsValid() && Services.IsValid()) {
            Services.Release(Services.Context, Reservation);
        }
        AppendDefaultRootLifecycle("root-destroyed");
    }

    DefaultHostRoot(const DefaultHostRoot&) = delete;
    DefaultHostRoot& operator=(const DefaultHostRoot&) = delete;

    Result<void> StopRuntimeWithOwnerPump() {
        if (RuntimeControlOwner == nullptr) return Result<void>::Success();
#if defined(TYE_START_METHOD_TESTING) && defined(__APPLE__)
        if (ProcessMainOwner && std::this_thread::get_id() == TestControlThread &&
            pthread_main_np() == 0)
            AppendDefaultRootLifecycle("process-main-stop-control-owner");
#endif
        auto stopped = RuntimeControlOwner->Stop();
        bool retried = false;
        for (unsigned pass = 0; !stopped && pass != 64 &&
            (stopped.GetError().Code() == "location.work_not_next" ||
             stopped.GetError().Code() == "world.destroy_quiesce_busy" ||
             stopped.GetError().Code() == "world.location_cleanup_pending" ||
             stopped.GetError().Code() == "world.shutdown_retirement_blocked" ||
             stopped.GetError().Code() == "world.static_shutdown_retirement_blocked" ||
             stopped.GetError().Code() == "runtime.startup_build_retirement_pending" ||
             stopped.GetError().Code() == "runtime.stop_resource_retirement_pending" ||
             stopped.GetError().Code() == "runtime.startup_configuration_retirement_pending"); ++pass) {
            retried = true;
#if defined(TYE_START_METHOD_TESTING)
            char retry[128]{};
            const auto code = stopped.GetError().Code();
            std::snprintf(retry, sizeof(retry), "stop-retry-reason=%.*s",
                static_cast<int>(code.size()), code.data());
            AppendDefaultRootLifecycle(retry);
#endif
            if (LocationRoot && LocationRoot->Directory()->OwnsServiceCurrent()) {
                AppendDefaultRootLifecycle("stop-owner-drive");
                LocationRoot->Directory()->DriveCurrentOwner(
                    tye::LocationDirectory::NowNs() + 1000000, 4);
            }
            if (Worlds) Worlds->PumpLocationObjectRetirement();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            stopped = RuntimeControlOwner->Stop();
        }
        if (retried && stopped) AppendDefaultRootLifecycle("stop-retry-complete");
        return stopped;
    }

    void UpdateProjectLaunch() noexcept {
        if (Modules == nullptr || BootstrapOwner == nullptr ||
            HubRuntimeConfiguration.empty() || HubProjectRoot.empty()) return;
        try {
            auto acquired = Modules->AcquireCapability<
                project::abi::ProjectLaunchIntentApi>();
            if (!acquired) return;
            auto api = std::move(acquired).Value();
            if (!api->Take || !api->Publish) return;
            project::abi::ProjectLaunchIntent intent{};
            if (!api->Take(api->Context, &intent)) return;

            project::abi::ProjectLaunchOutcome outcome{};
            outcome.RequestId = intent.RequestId;
            std::string message;
            try {
                std::string targetName;
                const auto launch = [&]() -> Result<std::uint64_t> {
                    const auto reject = [](std::string_view reason) {
                        return Result<std::uint64_t>::Failure(
                            "project.launch_rejected", std::move(reason));
                    };
                    if (intent.StructSize < sizeof(intent) ||
                        intent.RequestId == 0 || intent.PathSize == 0 ||
                        intent.PathSize >= project::abi::MaxProjectLaunchPathBytes ||
                        std::memchr(intent.RuntimeConfiguration, '\0',
                                    intent.PathSize))
                        return reject("invalid project launch request");

                    std::error_code error;
                    const auto requested = std::filesystem::canonical(
                        std::filesystem::path(std::string(
                            intent.RuntimeConfiguration, intent.PathSize)), error);
                    if (error || requested.filename() != "runtime.json" ||
                        requested.parent_path().filename() != ".tye" ||
                        requested == HubRuntimeConfiguration)
                        return reject("the runtime configuration is outside the Hub project set");

                    auto configuration = service::LoadRuntimeConfiguration(requested);
                    if (!configuration)
                        return reject(configuration.GetError().Message());
                    const auto root = std::filesystem::canonical(
                        configuration.Value().ProjectManager.ProjectRoot, error);
                    if (error || root == HubProjectRoot ||
                        root.parent_path() != HubProjectRoot.parent_path() ||
                        requested != root / ".tye/runtime.json" ||
                        !std::filesystem::is_regular_file(root / ".tye/project.json", error))
                        return reject("the target is not a sibling TYE project");

                    const auto layoutDirectory = root / ".tye/User";
                    std::filesystem::create_directories(layoutDirectory, error);
                    if (error)
                        return reject("the project Editor layout directory is unavailable");
                    {
                        std::lock_guard ownerLock(ProjectBuildOwnerMutex);
                        if (ProjectBuildClosing || ProjectClosed)
                            return reject("the Host is closing");
                    }
                    targetName = root.filename().string();
                    if (auto release = configuration.Value().EngineRelease) {
                        ProcessLaunchRequest child{
                            .Executable = release->Host(),
                            .Arguments = {"--runtime-config", requested.string(), "--epochs", "1000000000"},
                            .WorkingDirectory = root,
                            .EnvironmentOverrides = {{"TYE_EDITOR_LAYOUT_PATH", (layoutDirectory / "layout.ini").string()}},
                        };
                        service::AttachEngineLease(child, *release);
                        return BootstrapOwner->LaunchDetachedProcess(std::move(child));
                    }
                    TyeProcessLaunchRequest child{
                        .Arguments = {"--runtime-config", requested.string(),
                                      "--epochs", "1000000000"},
                        .WorkingDirectory = root,
                        .EnvironmentOverrides = {{
                            "TYE_EDITOR_LAYOUT_PATH",
                            (layoutDirectory / "layout.ini").string()}},
                    };
                    return BootstrapOwner->LaunchDetachedTyeProcess(std::move(child));
                };
                auto started = launch();
                if (started) {
                    outcome.Launched = true;
                    message = "Process started: " + targetName + " (PID " +
                        std::to_string(started.Value()) + "); readiness unverified";
                } else {
                    message = "Open failed: " + std::string(started.GetError().Message());
                }
            } catch (...) {
                message = "Open failed: unexpected launch failure";
            }
            outcome.MessageSize = static_cast<std::uint32_t>(std::min(
                message.size(), sizeof(outcome.Message) - 1));
            std::memcpy(outcome.Message, message.data(), outcome.MessageSize);
            static_cast<void>(api->Publish(api->Context, &outcome));
        } catch (...) {
            // A project chooser is optional; it cannot fail the Host Epoch.
        }
    }

    Result<project::abi::ProjectBuildHandle> StartProjectBuild(
        std::string_view description = {}) {
        std::lock_guard ownerLock(ProjectBuildOwnerMutex);
        if (ProjectBuildClosing || ProjectClosed ||
            ProjectSessionOwner == nullptr ||
            !ProjectSessionOwner->IsOpen()) {
            return Result<project::abi::ProjectBuildHandle>::Failure(
                "project.session_closed", "No project is open for a manual build.");
        }
        if (ProjectBuildRunnerOwner == nullptr) {
            if (ProjectProcessService == nullptr)
                ProjectProcessService = std::make_unique<ProcessService>();
            ProjectBuildRunnerOwner = std::make_unique<service::ProjectBuildRunner>(
                *ProjectSessionOwner, *ProjectProcessService,
                service::ProjectBuildToolchain{"/usr/bin/clang++", {}, TYE_PROJECT_CMAKE_PATH},
                &ProjectSessionMutex);
        }
        return ProjectBuildRunnerOwner->Start(description);
    }

    Result<service::ProjectBuildSnapshot> PollProjectBuild(
        project::abi::ProjectBuildHandle handle) {
        std::lock_guard ownerLock(ProjectBuildOwnerMutex);
        if (ProjectBuildRunnerOwner == nullptr)
            return Result<service::ProjectBuildSnapshot>::Failure(
                "project.build_not_started", "No manual build was started.");
        return ProjectBuildRunnerOwner->Poll(handle);
    }

    Result<service::ProjectBuildSnapshot> CancelProjectBuild(
        project::abi::ProjectBuildHandle handle) {
        std::lock_guard ownerLock(ProjectBuildOwnerMutex);
        if (ProjectBuildRunnerOwner == nullptr)
            return Result<service::ProjectBuildSnapshot>::Failure(
                "project.build_not_started", "No manual build was started.");
        return ProjectBuildRunnerOwner->Cancel(handle);
    }

    Result<void> ReleaseProjectBuild(
        project::abi::ProjectBuildHandle handle) {
        std::lock_guard ownerLock(ProjectBuildOwnerMutex);
        if (ProjectBuildClosing || ProjectClosed ||
            ProjectSessionOwner == nullptr ||
            !ProjectSessionOwner->IsOpen()) {
            return Result<void>::Failure(
                "project.session_closed", "No project is open for a manual build.");
        }
        std::lock_guard projectLock(ProjectSessionMutex);
        return ProjectSessionOwner->ReleaseBuild(handle);
    }

    Result<void> RecoverFailedProjectBuildStart() {
        std::lock_guard ownerLock(ProjectBuildOwnerMutex);
        if (ProjectBuildRunnerOwner == nullptr) return Result<void>::Success();
        auto recovered = ProjectBuildRunnerOwner->Close();
        if (!recovered) return recovered;
        ProjectBuildRunnerOwner.reset();
        ProjectProcessService.reset();
        return Result<void>::Success();
    }

    void RecordBuildStartFailure(const Error& failure) {
        EditorBuildErrorCode = failure.Code();
        EditorBuildErrorMessage = failure.Message();
        if (failure.Code() != "project.build_cleanup_failed") return;
        EditorBuildRecoveryRequired = true;
        RetryBuildStartCleanup();
    }

    void RetryBuildStartCleanup() {
        if (!EditorBuildRecoveryRequired) return;
        auto recovered = RecoverFailedProjectBuildStart();
        if (recovered) {
            EditorBuildRecoveryRequired = false;
        } else {
            EditorBuildErrorCode = recovered.GetError().Code();
            EditorBuildErrorMessage = recovered.GetError().Message();
        }
    }

    struct WorldBuildRequest final {
        WorldHandle World;
        ModuleHandle Module;
        std::filesystem::path Library;
        std::filesystem::file_time_type LibraryTime;
        std::string Key;
        std::uint64_t InputDigest;
        bool ReloadWhilePlaying = false;
        bool WaitForGroup = false;
        bool AwaitingRetry = false;
        std::chrono::steady_clock::time_point RetryAfter{};
    };

    struct WorldBuildReload final {
        RuntimeChangeTicket Ticket;
        WorldHandle World;
        ModuleHandle Module;
        std::string Key;
        bool Group = false;
    };

    void ReportWorldBuild(Severity level, std::string_view code, std::string_view message) {
        Events->EmitKernel([&] {
            return Event::Create(level, DiagnosticPhase::Runtime,
                KernelDiagnosticProducer(MakeTypeId("tye.project.build")), code, message, {});
        });
    }

    void ReportWorldBuildFailure(const Error& error) {
        ReportWorldBuild(Severity::RecoverableError, error.Code(), error.Message());
    }

    bool CanStartWorldPlayback(WorldHandle author) const {
        if (!EditorWorldReload) return true;
        const auto& reload = *EditorWorldReload;
        return reload.Group ? !Worlds->HasModuleBinding(author, reload.Module) : reload.World != author;
    }

    void QueueBuiltWorlds(const WorldBuildRequest& build) {
        std::filesystem::path root;
        std::vector<std::pair<std::string, WorldHandle>> worlds;
        {
            std::lock_guard lock(ProjectSessionMutex);
            if (!ProjectSessionOwner->IsOpen()) return;
            const auto& current = ProjectSessionOwner->Current();
            root = current.Project.ProjectRoot;
            for (const auto& definition : current.Assembly.Worlds) {
                const auto handle = RuntimeControlOwner->FindWorldByKey(definition.Key);
                if (Worlds->HasModuleBinding(handle, build.Module)) worlds.emplace_back(definition.Key, handle);
            }
        }
        auto config = service::ProjectWorldBuild::Read(root);
        if (!config) {
            ReportWorldBuildFailure(config.GetError());
            return;
        }
        if (!config.Value() || config.Value()->PublishedLibrary != build.Library) return;
        const auto preferred = Modules->GetPreferredGeneration(build.Module);
        auto changed = Modules->PreferredSourceChanged(preferred);
        if (!changed) {
            ReportWorldBuildFailure(changed.GetError());
            return;
        }
        for (const auto& [key, world] : worlds) {
            const auto policy = config.Value()->Policy(key);
            if (!policy.Reload ||
                (!changed.Value() && Worlds->ModuleBindingOwner(world, build.Module) == preferred)) {
                PendingWorldBuildReloads.erase(key);
                continue;
            }
            auto request = build;
            request.Key = key;
            request.World = world;
            request.ReloadWhilePlaying = policy.ReloadWhilePlaying;
            const auto pending = PendingWorldBuildReloads.find(key);
            if (pending != PendingWorldBuildReloads.end() && pending->second.World == world &&
                pending->second.LibraryTime == build.LibraryTime) {
                if (!pending->second.AwaitingRetry) continue;
                request.WaitForGroup = pending->second.WaitForGroup;
            }
            PendingWorldBuildReloads.insert_or_assign(key, std::move(request));
            if (!policy.ReloadWhilePlaying)
                ReportWorldBuild(Severity::Info, "project.world_build_waiting_for_stop",
                    "Built code will be adopted when World " + key + " is stopped.");
        }
    }

    void WaitForWorldReload(WorldBuildRequest& request) {
        if (request.RetryAfter == std::chrono::steady_clock::time_point{})
            ReportWorldBuild(Severity::Info, "project.world_build_waiting_for_module",
                "World " + request.Key + " will retry automatically when the module is free. "
                "Worlds holding older code must adopt it or release their bindings first.");
        request.RetryAfter = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    }

    void DeferWorldReload(const WorldBuildReload& reload) {
        for (auto& [key, request] : PendingWorldBuildReloads) {
            if (key == reload.Key || (reload.Group && request.Module == reload.Module)) {
                request.AwaitingRetry = true;
                request.WaitForGroup |= reload.Group;
            }
        }
    }

    void ProcessWorldBuildReloads(const editor::EditorProjectBuildPanelApi* api) {
        if (EditorWorldReload) {
            const auto reload = *EditorWorldReload;
            const auto status = RuntimeControlOwner->Query(reload.Ticket);
            if (status.State == RuntimeChangeState::Published) {
                // Joining a resident generation may only be the first step.
                // Keep the build queued until this World runs the published image.
                const auto owner = Worlds->ModuleBindingOwner(reload.World, reload.Module);
                if (owner.IsValid() && owner == Modules->GetPreferredGeneration(reload.Module)) {
                    auto changed = Modules->PreferredSourceChanged(owner);
                    if (!changed) {
                        ReportWorldBuildFailure(changed.GetError());
                        DeferWorldReload(reload);
                    } else if (!changed.Value()) {
                        ReportWorldBuild(Severity::Info, "project.world_build_reloaded",
                            reload.Group ? "The built code is active in the stopped Worlds." :
                                "The built code is active in World " + reload.Key + ".");
                        PendingWorldBuildReloads.erase(reload.Key);
                    }
                }
            } else if (status.State == RuntimeChangeState::Failed ||
                       status.State == RuntimeChangeState::Cancelled) {
                if (status.Failure) ReportWorldBuildFailure(*status.Failure);
                auto request = PendingWorldBuildReloads.find(reload.Key);
                if (request != PendingWorldBuildReloads.end() && !reload.Group && status.Failure &&
                    status.Failure->Code() == "runtime.scoped_reload_shared_coupling")
                    request->second.WaitForGroup = true;
                else
                    DeferWorldReload(reload);
            } else return;
            EditorWorldReload.reset();
        }
        if (PendingWorldBuildReloads.empty() || !api || !api->IsWorldStopped ||
            EditorBuildHandle.IsValid() || ProjectBuildClosing ||
            std::chrono::steady_clock::now() < EditorReloadNextCheck) return;
        EditorReloadNextCheck = std::chrono::steady_clock::now() + std::chrono::milliseconds(50);
        const auto isStopped = [&](WorldHandle world) { return api->IsWorldStopped(api->Context, world) != 0; };
        for (auto it = PendingWorldBuildReloads.begin(); it != PendingWorldBuildReloads.end();) {
            auto& request = it->second;
            const auto installed = Worlds->ModuleBindingOwner(request.World, request.Module);
            if (!installed.IsValid() || RuntimeControlOwner->FindWorldByKey(request.Key) != request.World ||
                Modules->GetSourceLibrary(request.Module) != request.Library) {
                it = PendingWorldBuildReloads.erase(it);
                continue;
            }
            if (request.AwaitingRetry || std::chrono::steady_clock::now() < request.RetryAfter) {
                ++it;
                continue;
            }
            if (!request.ReloadWhilePlaying && !isStopped(request.World)) { ++it; continue; }
            const auto preferred = Modules->GetPreferredGeneration(request.Module);
            if (installed == preferred) {
                // Allow lagging Worlds later in the queue to release their pins.
                // Do not request another image while the old one is draining.
                const auto residents = Modules->SnapshotResidentGenerations(request.Module);
                if (std::any_of(residents.begin(), residents.end(), [](const auto& resident) {
                        return resident.State == ModuleGenerationResidenceState::Retiring;
                    })) {
                    WaitForWorldReload(request);
                    ++it;
                    continue;
                }
                auto changed = Modules->PreferredSourceChanged(preferred);
                if (!changed || !changed.Value()) {
                    if (!changed) ReportWorldBuildFailure(changed.GetError());
                    it = PendingWorldBuildReloads.erase(it);
                    continue;
                }
            }
            bool group = false;
            if (request.WaitForGroup) {
                if (Worlds->HasStaticModuleBinding(request.Module)) { ++it; continue; }
                const auto active = Worlds->GetActiveWorlds();
                const bool allStopped = std::all_of(active.begin(), active.end(), [&](WorldHandle world) {
                    if (!Worlds->HasModuleBinding(world, request.Module)) return true;
                    return isStopped(world) && std::any_of(PendingWorldBuildReloads.begin(),
                        PendingWorldBuildReloads.end(), [&](const auto& entry) {
                            return entry.second.World == world && entry.second.Module == request.Module;
                        });
                });
                if (!allStopped) { ++it; continue; }
                group = installed == preferred;
            }
            auto reload = group ? RuntimeControlOwner->Reload(request.Module)
                                : RuntimeControlOwner->Reload(request.World, request.Module);
            WorldBuildReload pending{{}, request.World, request.Module, request.Key, group};
            if (!reload) {
                const auto code = reload.GetError().Code();
                if (code == "runtime.module_retirement_pending" ||
                    code == "runtime.module_change_in_progress" ||
                    code == "runtime.world_change_in_progress") {
                    WaitForWorldReload(request);
                    ++it;
                    continue;
                }
                ReportWorldBuildFailure(reload.GetError());
                if (!group && reload.GetError().Code() == "runtime.scoped_reload_shared_coupling") {
                    if (request.WaitForGroup) request.AwaitingRetry = true;
                    request.WaitForGroup = true;
                } else {
                    DeferWorldReload(pending);
                }
                ++it;
                continue;
            }
            pending.Ticket = reload.Value();
            EditorWorldReload = std::move(pending);
            break;
        }
    }

    void StartWorldBuild(const editor::BuildPanelAction& action) {
        if (!ProjectSessionOwner || ProjectBuildClosing || !action.World.IsValid()) return;
        const bool onFocus = action.Kind == editor::BuildPanelActionKind::WorldFocus;
        std::filesystem::path root;
        std::string key;
        std::vector<RuntimeModulePlan> modulePlans;
        {
            std::lock_guard lock(ProjectSessionMutex);
            if (!ProjectSessionOwner->IsOpen()) return;
            const auto& project = ProjectSessionOwner->Current();
            root = project.Project.ProjectRoot;
            modulePlans = project.Assembly.Modules;
            for (const auto& world : project.Assembly.Worlds)
                if (RuntimeControlOwner->FindWorldByKey(world.Key) == action.World) {
                    key = world.Key;
                    break;
                }
        }
        auto config = service::ProjectWorldBuild::Read(root);
        if (!config) {
            ReportWorldBuildFailure(config.GetError());
            return;
        }
        if (!config.Value()) {
            if (!onFocus)
                ReportWorldBuild(Severity::Warning, "project.world_build_config_missing",
                    "Configure this project's .tye/Settings/WorldBuild.json to build a World.");
            return;
        }
        const auto& settings = *config.Value();
        const auto module = Modules->FindById(settings.Module);
        const auto installed = Worlds->ModuleBindingOwner(action.World, module);
        if (key.empty() || !Worlds->IsActive(action.World) ||
            !installed.IsValid() || Modules->GetSourceLibrary(module) != settings.PublishedLibrary) {
            if (!onFocus)
                ReportWorldBuild(Severity::Warning, "project.world_build_target_invalid",
                    "The selected World must use the module published by its build description.");
            return;
        }
        const auto policy = settings.Policy(key);
        if (onFocus && !policy.OnFocus) return;
        const auto manifest = settings.PublishedLibrary.string() + ".manifest.json";
        const auto watched = std::any_of(modulePlans.begin(), modulePlans.end(),
            [&](const auto& entry) { return entry.Manifest == manifest && entry.Watch; });
        if (watched) {
            ReportWorldBuild(Severity::Warning, "project.world_build_module_watch_active",
                "Use the World build policy with artifact watching disabled for its module.");
            return;
        }
        auto inputs = service::ObserveWorldBuildInputs(settings);
        if (!inputs) {
            ReportWorldBuildFailure(inputs.GetError());
            return;
        }
        std::error_code ioError;
        const auto libraryTime = std::filesystem::last_write_time(settings.PublishedLibrary, ioError);
        if (ioError) {
            ReportWorldBuild(Severity::Warning, "project.world_build_artifact_missing",
                "The current World module library is unavailable.");
            return;
        }
        WorldBuildRequest request{action.World, module, settings.PublishedLibrary, libraryTime,
            key, inputs.Value().Digest};
        if (onFocus) {
            using Action = service::WorldBuildHistory::Action;
            const auto decision = EditorWorldBuildHistory.OnFocus(request.Library, libraryTime, inputs.Value());
            if (decision == Action::Skip) return;
            if (decision == Action::Adopt) {
                QueueBuiltWorlds(request);
                return;
            }
        }
        auto started = StartProjectBuild(settings.Description);
        if (!started) {
            RecordBuildStartFailure(started.GetError());
            ReportWorldBuildFailure(started.GetError());
            return;
        }
        EditorBuildHandle = started.Value();
        EditorBuildSnapshot.reset();
        EditorBuildErrorCode.clear();
        EditorBuildErrorMessage.clear();
        EditorWorldBuild = std::move(request);
        ReportWorldBuild(Severity::Info, "project.world_build_started",
            "Building World " + key + ".");
    }

    void CompleteWorldBuild(service::ProjectBuildSnapshot const& snapshot) {
        if (!EditorWorldBuild) return;
        auto request = std::move(*EditorWorldBuild);
        EditorWorldBuild.reset();
        if (snapshot.Phase != project::abi::ProjectBuildPhase::Succeeded) {
            const bool cancelled = snapshot.Phase == project::abi::ProjectBuildPhase::Cancelled;
            ReportWorldBuild(cancelled ? Severity::Info : Severity::RecoverableError,
                cancelled ? "project.world_build_cancelled" : "project.world_build_failed",
                "World " + request.Key + ": " + snapshot.DiagnosticMessage);
            return;
        }
        std::error_code error;
        const auto published = std::filesystem::last_write_time(request.Library, error);
        if (error) {
            ReportWorldBuild(Severity::RecoverableError, "project.world_build_artifact_missing",
                "The built World module library became unavailable.");
            return;
        }
        request.LibraryTime = published;
        EditorWorldBuildHistory = {request.Library, published, request.InputDigest, true};
        ReportWorldBuild(Severity::Info, "project.world_build_succeeded",
            "Build completed for World " + request.Key + ".");
        QueueBuiltWorlds(request);
    }

    void UpdateEditorProjectBuild() noexcept {
        if (Modules == nullptr) return;
        try {
            auto acquired = Modules->AcquireCapability<editor::EditorProjectBuildPanelApi>();
            const editor::EditorProjectBuildPanelApi* api = acquired
                ? acquired.Value().operator->() : nullptr;
            if (api && (!api->TakeAction || !api->Publish)) api = nullptr;
            if (EditorCancelFuture.valid() &&
                EditorCancelFuture.wait_for(std::chrono::seconds(0)) ==
                    std::future_status::ready) {
                try {
                    auto cancelled = EditorCancelFuture.get();
                    if (cancelled) {
                        EditorBuildSnapshot = std::move(cancelled).Value();
                        EditorBuildCancellationFailed = false;
                        EditorBuildErrorCode.clear();
                        EditorBuildErrorMessage.clear();
                    } else {
                        EditorBuildCancellationFailed = true;
                        EditorBuildErrorCode = cancelled.GetError().Code();
                        EditorBuildErrorMessage = cancelled.GetError().Message();
                        EditorBuildRetryAfter =
                            std::chrono::steady_clock::now() +
                            std::chrono::milliseconds(100);
                    }
                } catch (const std::exception& error) {
                    EditorBuildCancellationFailed = true;
                    EditorBuildErrorCode = "project.build_cancel_failed";
                    EditorBuildErrorMessage = error.what();
                    EditorBuildRetryAfter =
                        std::chrono::steady_clock::now() +
                        std::chrono::milliseconds(100);
                } catch (...) {
                    EditorBuildCancellationFailed = true;
                    EditorBuildErrorCode = "project.build_cancel_failed";
                    EditorBuildErrorMessage = "The Host could not cancel the build.";
                    EditorBuildRetryAfter =
                        std::chrono::steady_clock::now() +
                        std::chrono::milliseconds(100);
                }
            }
            RetryBuildStartCleanup();
            const auto refreshAvailability = [&] {
                EditorBuildNextCheck = std::chrono::steady_clock::now() +
                    std::chrono::milliseconds(500);
                EditorBuildAvailable = false;
                EditorBuildAvailabilityError.clear();
                if (ProjectClosed || ProjectSessionOwner == nullptr ||
                    !ProjectSessionOwner->IsOpen()) return;
                std::lock_guard projectLock(ProjectSessionMutex);
                auto listed = ProjectSessionOwner->ListDirectory("");
                if (!listed) {
                    EditorBuildAvailabilityError = listed.GetError().Message();
                    return;
                }
                const auto& entries = listed.Value();
                EditorBuildAvailable = std::any_of(entries.begin(), entries.end(),
                    [](const service::ProjectDirectoryEntry& entry) {
                        return entry.Path == "build.json" &&
                            entry.Kind == project::abi::ProjectEntryKind::File;
                    });
            };

            if (std::chrono::steady_clock::now() >= EditorBuildNextCheck)
                refreshAvailability();

            editor::BuildPanelAction action{};
            if (api && api->TakeAction(api->Context, &action)) {
                if (action.Kind == editor::BuildPanelActionKind::WorldFocus ||
                    action.Kind == editor::BuildPanelActionKind::WorldBuild) {
                    if (!QueuedWorldBuild || QueuedWorldBuild->Kind != editor::BuildPanelActionKind::WorldBuild ||
                        action.Kind == editor::BuildPanelActionKind::WorldBuild)
                        QueuedWorldBuild = action;
                } else if (action.Kind == editor::BuildPanelActionKind::Start) {
                    refreshAvailability();
                    if (!EditorBuildAvailable) {
                        EditorBuildErrorCode = "project.build_description_missing";
                        EditorBuildErrorMessage = EditorBuildAvailabilityError.empty()
                            ? "No build.json file exists at the project root."
                            : EditorBuildAvailabilityError;
                    } else if (EditorBuildHandle.IsValid() ||
                               EditorBuildRecoveryRequired) {
                        EditorBuildErrorCode = "project.build_active";
                        EditorBuildErrorMessage =
                            "The previous build has not been released.";
                    } else {
                        const auto* end = static_cast<const char*>(std::memchr(
                            action.Description, 0, sizeof(action.Description)));
                        auto started = end ? StartProjectBuild({action.Description,
                            static_cast<std::size_t>(end - action.Description)})
                            : Result<project::abi::ProjectBuildHandle>::Failure(
                                "project.build_description_invalid", "Build description is not terminated.");
                        if (started) {
                            EditorBuildHandle = started.Value();
                            EditorBuildSnapshot.reset();
                            EditorBuildCancellationFailed = false;
                            EditorBuildErrorCode.clear();
                            EditorBuildErrorMessage.clear();
                        } else {
                            RecordBuildStartFailure(started.GetError());
                        }
                    }
                } else if (action.Kind == editor::BuildPanelActionKind::Cancel &&
                           EditorBuildHandle.IsValid() &&
                           !EditorCancelFuture.valid()) {
                    try {
                        const auto handle = EditorBuildHandle;
                        EditorCancelFuture = std::async(std::launch::async,
                            [this, handle] { return CancelProjectBuild(handle); });
                        EditorBuildCancellationFailed = false;
                        EditorBuildErrorCode.clear();
                        EditorBuildErrorMessage.clear();
                    } catch (const std::exception& error) {
                        EditorBuildCancellationFailed = true;
                        EditorBuildErrorCode = "project.build_cancel_failed";
                        EditorBuildErrorMessage = error.what();
                    }
                }
            }

            if (EditorBuildCancellationFailed &&
                EditorBuildHandle.IsValid() && !EditorCancelFuture.valid() &&
                std::chrono::steady_clock::now() >= EditorBuildRetryAfter) {
                try {
                    const auto handle = EditorBuildHandle;
                    EditorCancelFuture = std::async(std::launch::async,
                        [this, handle] { return PollProjectBuild(handle); });
                } catch (const std::exception& error) {
                    EditorBuildErrorCode = "project.build_poll_failed";
                    EditorBuildErrorMessage = error.what();
                    EditorBuildRetryAfter =
                        std::chrono::steady_clock::now() +
                        std::chrono::milliseconds(100);
                }
            }

            if (EditorBuildHandle.IsValid() && !EditorCancelFuture.valid() &&
                !EditorBuildCancellationFailed) {
                auto polled = PollProjectBuild(EditorBuildHandle);
                if (polled) {
                    EditorBuildSnapshot = std::move(polled).Value();
                    EditorBuildErrorCode.clear();
                    EditorBuildErrorMessage.clear();
                } else {
                    EditorBuildErrorCode = polled.GetError().Code();
                    EditorBuildErrorMessage = polled.GetError().Message();
                }
                if (EditorBuildSnapshot.has_value()) {
                    using Phase = project::abi::ProjectBuildPhase;
                    const auto phase = EditorBuildSnapshot->Phase;
                    if (phase == Phase::Succeeded || phase == Phase::Failed ||
                        phase == Phase::Cancelled) {
                        auto released = ReleaseProjectBuild(EditorBuildHandle);
                        if (released) {
                            EditorBuildHandle = {};
                            EditorBuildErrorCode.clear();
                            EditorBuildErrorMessage.clear();
                            CompleteWorldBuild(*EditorBuildSnapshot);
                        } else {
                            EditorBuildErrorCode = released.GetError().Code();
                            EditorBuildErrorMessage = released.GetError().Message();
                        }
                    }
                }
            }

            ProcessWorldBuildReloads(api);
            if (QueuedWorldBuild && !EditorBuildHandle.IsValid() &&
                !EditorWorldReload && !EditorBuildRecoveryRequired && !ProjectBuildClosing) {
                const auto request = *QueuedWorldBuild;
                QueuedWorldBuild.reset();
                StartWorldBuild(request);
            }
            editor::BuildPanelInput input{};
            input.CanStart = EditorBuildAvailable &&
                !EditorBuildHandle.IsValid() && !ProjectBuildClosing &&
                !EditorBuildRecoveryRequired;
            if (EditorBuildHandle.IsValid()) {
                input.CanCancel = !EditorCancelFuture.valid() &&
                    (EditorBuildCancellationFailed ||
                    !EditorBuildSnapshot.has_value() ||
                    (EditorBuildSnapshot->Phase ==
                        project::abi::ProjectBuildPhase::Prepared ||
                     EditorBuildSnapshot->Phase ==
                        project::abi::ProjectBuildPhase::Running));
            }
            if (EditorBuildSnapshot.has_value()) {
                const auto& snapshot = *EditorBuildSnapshot;
                switch (snapshot.Phase) {
                case project::abi::ProjectBuildPhase::Prepared:
                    input.Phase = editor::BuildPanelPhase::Prepared; break;
                case project::abi::ProjectBuildPhase::Running:
                    input.Phase = editor::BuildPanelPhase::Running; break;
                case project::abi::ProjectBuildPhase::CancelRequested:
                    input.Phase = editor::BuildPanelPhase::CancelRequested; break;
                case project::abi::ProjectBuildPhase::Succeeded:
                    input.Phase = editor::BuildPanelPhase::Succeeded; break;
                case project::abi::ProjectBuildPhase::Failed:
                    input.Phase = editor::BuildPanelPhase::Failed; break;
                case project::abi::ProjectBuildPhase::Cancelled:
                    input.Phase = editor::BuildPanelPhase::Cancelled; break;
                }
                if (snapshot.ExitCode) {
                    input.ExitCode = *snapshot.ExitCode;
                    input.HasExitCode = 1;
                }
            } else if (EditorBuildHandle.IsValid()) {
                input.Phase = editor::BuildPanelPhase::Running;
            }
            if (EditorCancelFuture.valid())
                input.Phase = editor::BuildPanelPhase::CancelRequested;
            const auto text = [](std::string_view value) noexcept {
                return editor::BuildPanelText{value.data(),
                    std::min(value.size(), editor::MaxBuildPanelTextBytes)};
            };
            std::string activeArtifact;
            if (EditorBuildSnapshot.has_value())
                activeArtifact = EditorBuildSnapshot->ActiveArtifact.string();
            input.ActiveArtifact = text(activeArtifact);
            if (EditorBuildSnapshot.has_value()) {
                input.DiagnosticCode = text(EditorBuildSnapshot->DiagnosticCode);
                input.DiagnosticMessage = text(EditorBuildSnapshot->DiagnosticMessage);
            }
            if (!EditorBuildAvailable && !EditorBuildHandle.IsValid() &&
                EditorBuildErrorCode.empty() &&
                !EditorBuildAvailabilityError.empty()) {
                input.ErrorCode = text("project.build_workspace_unavailable");
                input.ErrorMessage = text(EditorBuildAvailabilityError);
            } else {
                input.ErrorCode = text(EditorBuildErrorCode);
                input.ErrorMessage = text(EditorBuildErrorMessage);
            }
            if (api) static_cast<void>(api->Publish(api->Context, &input));
        } catch (...) {
            // The next epoch can retry without losing the Host-owned handle.
        }
    }

    void UpdateEditorProjectWorkspace() noexcept {
        if (ProjectClosed || ProjectSessionOwner == nullptr || Modules == nullptr)
            return;
        ProjectWorkspacePanels.Update(*ProjectSessionOwner, *Modules,
                                      ProjectSessionMutex, RuntimeControlOwner.get());
    }

    Result<void> CloseProjectBuild() {
        if (EditorCancelFuture.valid()) {
            try {
                static_cast<void>(EditorCancelFuture.get());
            } catch (...) {
            }
        }
        std::lock_guard ownerLock(ProjectBuildOwnerMutex);
        ProjectBuildClosing = true;
        if (ProjectBuildRunnerOwner == nullptr) return Result<void>::Success();
        auto closed = ProjectBuildRunnerOwner->Close();
        if (!closed) return closed;
        ProjectBuildRunnerOwner.reset();
        ProjectProcessService.reset();
        return Result<void>::Success();
    }

    Result<void> TryCleanup() noexcept {
        try {
            if(ContentPublisher){auto closed=ContentPublisher->Close();if(!closed)return closed;}
            if (!RuntimeStopped) {
                if (DefaultRootStopBlockedForTesting()) {
                    if (!StopBlockerRecorded) {
                        AppendDefaultRootLifecycle("stop-blocked");
                        StopBlockerRecorded = true;
                    }
                    return Result<void>::Failure(
                        "runtime.test_host_stop_blocked",
                        "The deterministic test blocker retained the Host root.");
                }
                // Cold has no Start lifecycle to Stop or adopt. Keep even this
                // control in the root until the remaining cleanup gates pass;
                // its unbound destructor returns the cold coordinator then.
                if (RuntimeControlOwner != nullptr &&
                    RuntimeControlOwner->Snapshot().State != RuntimeControlState::Cold) {
                    auto adopted =
                        RuntimeControlOwner->AdoptRetainedHostStopThread();
                    if (!adopted) return adopted;
                    auto stopped = StopRuntimeWithOwnerPump();
                    if (!stopped) return stopped;
                }
                RuntimeStopped = true;
            }
            if (Worlds) {
                auto objects = Worlds->PrepareLocationObjectShutdown();
                if (!objects) { if (LocationRoot) LocationRoot->NotifyOwners(); return objects; }
            }
            if (!OwnedLocationThreads.empty()) {
                for (auto& owner : OwnedLocationThreads) owner->Thread.request_stop();
                LocationRoot->NotifyOwners();
                const auto allDone = [&] {
                    return std::all_of(OwnedLocationThreads.begin(), OwnedLocationThreads.end(),
                        [](const auto& owner) { return owner->Done.load(std::memory_order_acquire); });
                };
                for (unsigned pass = 0; pass != 64 && !allDone(); ++pass)
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                if (!allDone()) {
                    return Result<void>::Failure("runtime.location_cleanup_pending",
                        "An original Host location owner is still closing its service.");
                }
                for (auto& owner : OwnedLocationThreads)
                    if (owner->Thread.joinable()) owner->Thread.join();
                OwnedLocationThreads.clear();
            }
            if (ProcessMainOwner) {
                auto closed = ProcessMainOwner->CloseFromControl();
                if (!closed) return closed;
            }
            // Runtime Stop retires module objects before their service. Only
            // the physical owner may drive the final service callbacks.
            if (LocationRoot) static_cast<void>(LocationRoot->CloseOwnedServicesCurrent());
            if (LocationRoot && !LocationRoot->SealForHostCleanup()) {
                LocationRoot->NotifyOwners();
                return Result<void>::Failure("runtime.location_cleanup_pending",
                    "Original location owners and business cleanup routing are required.");
            }
            auto buildClosed = CloseProjectBuild();
            if (!buildClosed) return buildClosed;
            if (!ProjectClosed) {
                if (ProjectSessionOwner != nullptr) {
                    ProjectWorkspacePanels.Close(*ProjectSessionOwner,
                                                 ProjectSessionMutex);
                    std::lock_guard projectLock(ProjectSessionMutex);
                    auto closed = ProjectSessionOwner->Close();
                    if (!closed) return closed;
                }
                ProjectClosed = true;
            }
            if (Resources != nullptr) {
                auto resourceShutdown = Resources->PrepareHostShutdown(
                    std::chrono::steady_clock::now() +
                    std::chrono::milliseconds(50));
                if (!resourceShutdown) return resourceShutdown;
            }
            if (Budget) AppendW4CostValue("budget_high_water_bytes",
                Budget->Snapshot().Global.HighWaterBytes);
            return Result<void>::Success();
        } catch (const std::exception& exception) {
            return Result<void>::Failure(
                "runtime.host_cleanup_exception", exception.what());
        } catch (...) {
            return Result<void>::Failure(
                "runtime.host_cleanup_exception",
                "Host cleanup threw an unknown exception.");
        }
    }

    Result<void> OpenLocation(const HostLocationServiceSpec& input) {
        auto location = LocationRoot;
        if (input.Role == ProcessMainLocationRole && ProcessMainOwner) {
            return ProcessMainOwner->OpenFromControl(location, input);
        }
        std::promise<Result<void>> opened;
        auto ready = opened.get_future();
        OwnedLocationService* owner = nullptr;
        try {
            auto storage = std::make_unique<OwnedLocationService>();
            owner = storage.get();
            OwnedLocationThreads.push_back(std::move(storage));
            owner->Thread = std::jthread([owner, location, input,
                result = std::move(opened)](std::stop_token stop) mutable {
                auto registered = location->OpenCurrent({*input.Factory, input.CodeLifetime,
                    input.Role, input.QueueBytes, input.MaxIdleSliceNs,
                    input.QueueEntries, input.CleanupEntries});
                if (!registered) {
                    result.set_value(Result<void>::Failure(registered.GetError()));
                    owner->Done.store(true, std::memory_order_release);
                    return;
                }
                const auto handle = registered.Value();
                result.set_value(Result<void>::Success());
                auto directory = location->Directory();
                while (!stop.stop_requested()) {
                    directory->DriveCurrentOwner(tye::LocationDirectory::NowNs() + 10000000, 4);
                    auto health = directory->Inspect(handle);
                    if (health) static_cast<void>(directory->WaitForProgress(handle,
                        health.Value().ProgressRevision,
                        tye::LocationDirectory::NowNs() + 1000000));
                }
                for (;;) {
                    TyeLocationDriveRequestV1 drive{sizeof(drive), 1,
                        TYE_LOCATION_DRIVE_REQUEST_HASH, 4, 1, 0, 0,
                        tye::LocationDirectory::NowNs() + 10000000};
                    if (location->CloseAndDriveCurrent(handle, drive)) break;
                    directory->DriveCurrentOwner(tye::LocationDirectory::NowNs() + 10000000, 4);
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                owner->Done.store(true, std::memory_order_release);
            });
        } catch (...) {
            if (owner && !owner->Thread.joinable()) OwnedLocationThreads.pop_back();
            return Result<void>::Failure("runtime.location_owner_unavailable",
                "The Host could not start the original location owner.");
        }
        return ready.get();
    }

    bool Retain(
        const std::shared_ptr<DefaultHostRoot>& self,
        std::shared_ptr<const void> codeLifetime,
        StartMethodError* error) noexcept {
        std::lock_guard custodyLock(CustodyMutex);
        if (CustodyRetained) return true;
        if (!Reservation.IsValid() || !Services.IsValid() || self == nullptr ||
            codeLifetime == nullptr) {
            SetError(
                error,
                "runtime.host_root_retention_invalid",
                "The default StartMethod could not transfer its dependency root.");
            return false;
        }
        const auto retained = Services.Retain(
            Services.Context,
            Reservation,
            std::static_pointer_cast<void>(self),
            &Reap,
            &FinalizeHost,
            std::move(codeLifetime),
            error);
        if (retained == 0) return false;
        CustodyRetained = true;
        Reservation = {};
        if (Modules != nullptr) {
            Modules->BindLifecycleRetirementWake(
                Services.Context, Services.NotifyProgress);
        }
        AppendDefaultRootLifecycle("root-retained");
        return true;
    }

    static bool Reap(const std::shared_ptr<void>& opaque) noexcept {
        const auto root = std::static_pointer_cast<DefaultHostRoot>(opaque);
        return root != nullptr && root->ReapEnabled.load(std::memory_order_acquire) &&
            root->TryCleanup().IsSuccess() && opaque.use_count() == 2;
    }

    static bool EnsureLocationCustody(const std::shared_ptr<void>& opaque,
        WorldManager* worlds, LocationDirectory* directory) noexcept {
        auto root = std::static_pointer_cast<DefaultHostRoot>(opaque);
        if (!root || root->Worlds.get() != worlds || !root->LocationRoot ||
            root->LocationRoot->Directory().get() != directory || root->ReapEnabled.load(std::memory_order_acquire)) return false;
        StartMethodError error{};
        if (!root->Retain(root, root->ImplementationCode, &error)) return false;
        if (root->RetainedFlag) *root->RetainedFlag = true;
        return true;
    }

    static void FinalizeHost() noexcept {
        AppendDefaultRootLifecycle("finalize-enter");
        static_cast<void>(
            AsyncTaskGroupRuntime::ShutdownRetainedHostLifecycle());
        AppendDefaultRootLifecycle("finalize-return");
    }

#if defined(TYE_START_METHOD_TESTING)
    Result<void> PrepareLocationObjectForTesting() {
        if (!std::getenv("TYE_TEST_DEFAULT_LOCATION_PENDING")) return Result<void>::Success();
        TestLocationOwner = std::this_thread::get_id();
        TyeLocationFactoryV1 factory{};
        factory.Header = {sizeof(factory), 1, TYE_LOCATION_FACTORY_ID, TYE_LOCATION_FACTORY_HASH,
            TYE_LOCATION_SCOPE_HOST, TYE_PROTOCOL_LIFETIME_GENERATION, this};
        factory.Open = [](void* context, uint64_t, TyeLocationServiceV1* out, uint32_t, TyeAbiModuleError*) -> uint32_t {
            *out = {{sizeof(*out), 1, TYE_LOCATION_SERVICE_ID, TYE_LOCATION_SERVICE_HASH,
                TYE_LOCATION_SCOPE_HOST, TYE_LOCATION_LIFETIME_REGISTRATION, context}, 0, 0,
                [](void*, TyeAbiModuleError*) -> uint32_t { return 1; },
                [](void*, uint32_t, uint64_t, uint32_t* count, TyeAbiModuleError*) -> uint32_t { *count = 0; return 1; }, nullptr,
                [](void*, uint64_t nonce, uint64_t, uint64_t* echo, TyeAbiModuleError*) -> uint32_t { *echo = nonce; return 1; },
                [](void* context, TyeAbiModuleError*) -> uint32_t {
                    if (static_cast<DefaultHostRoot*>(context)->TestLocationOwner == std::this_thread::get_id())
                        AppendDefaultRootLifecycle("location-service-stop-owner");
                    AppendDefaultRootLifecycle("location-service-stop"); return 1;
                },
                [](void*, uint32_t* exited, TyeAbiModuleError*) -> uint32_t { *exited = 1; return 1; },
                [](void* context) {
                    if (static_cast<DefaultHostRoot*>(context)->TestLocationOwner == std::this_thread::get_id())
                        AppendDefaultRootLifecycle("location-service-release-owner");
                    AppendDefaultRootLifecycle("location-service-release"); }};
            return 1;
        };
        auto location = LocationRoot->OpenCurrent({factory, ImplementationCode,
            777, 4096, 1000000, 8, 2});
        if (!location) return Result<void>::Failure(location.GetError());
        const ModuleGenerationOwner owner{{777, 1}, 1};
        ControlDescriptorSnapshot descriptor;
        descriptor.Type = MakeTypeId("tye.test.location.rollback"); descriptor.Name = "HostExitRollback";
        descriptor.Scope = abi::ObjectScope::Static; descriptor.Size = sizeof(uint64_t); descriptor.Alignment = alignof(uint64_t);
        auto& lifecycle = descriptor.CAbiLifecycle;
        lifecycle.StructSize = sizeof(lifecycle); lifecycle.InterfaceVersion = 2; lifecycle.ContractHash = TYE_OBJECT_LIFECYCLE_V2_HASH;
        lifecycle.Construct = [](void*, void*, uint64_t, const TyeAbiObjectHostContext*, TyeAbiModuleError* error) -> uint32_t {
            AppendDefaultRootLifecycle("location-object-construct");
            if (std::getenv("TYE_TEST_DEFAULT_LOCATION_CONSTRUCT_FAIL")) {
                std::snprintf(error->Code, sizeof(error->Code), "%s", "fixture.location_construct_rejected");
                std::snprintf(error->Message, sizeof(error->Message), "%s", "Location fixture declined construction.");
                return 0;
            }
            return 1;
        };
        lifecycle.Destroy = [](void*, void*) {
            AppendDefaultRootLifecycle("location-object-destroy");
        };
        lifecycle.Bind = [](void*, void*, const TyeAbiObjectHostContext*, TyeAbiModuleError*) -> uint32_t {
            AppendDefaultRootLifecycle("location-object-bind"); return 1;
        };
        const bool system = std::getenv("TYE_TEST_DEFAULT_LOCATION_SYSTEM") != nullptr;
        const auto kind = system ? LocationObjectConstruction::Kind::System : LocationObjectConstruction::Kind::Control;
        auto controller = LocationObjectConstruction::Create(LocationRoot->Directory(), location.Value(), owner, kind, descriptor.Type, {},
            ImplementationCode, LocationOwners);
        if (!controller) return Result<void>::Failure(controller.GetError());
        auto attach = [&]() -> Result<void> {
            if (!system) return Worlds->AttachStaticControl({owner, {}, descriptor, ImplementationCode, controller.Value()});
            SystemDescriptorSnapshot sys;
            sys.Type = descriptor.Type; sys.Name = descriptor.Name; sys.Size = descriptor.Size;
            sys.Alignment = descriptor.Alignment; sys.CAbiLifecycle = descriptor.CAbiLifecycle;
            return Worlds->AttachStaticSystem({owner, {}, sys, ImplementationCode, controller.Value()});
        };
        auto attached = attach();
        if (std::getenv("TYE_TEST_DEFAULT_LOCATION_CONSTRUCT_FAIL")) {
            if (attached || attached.GetError().Code() != "fixture.location_construct_rejected" ||
                Worlds->HasPendingLocationObjects() || !LocationRoot->HasPendingServices())
                return Result<void>::Failure("runtime.test_location_failure_state", "Expected rejected Construct, empty pending index and live service.");
            AppendDefaultRootLifecycle("construct-failed-pending-empty-service-live");
            return attached; // Preserve the actual Construct error before the late cleanup guard.
        }
        if (attached || attached.GetError().Code() != "world.location_publication_unavailable")
            return Result<void>::Failure("runtime.test_location_factory",
                attached ? "Direct Attach unexpectedly succeeded." :
                    "Direct Attach failed before expected publication: " +
                    std::string(attached.GetError().Code()) + ": " +
                    std::string(attached.GetError().Message()));
        return Result<void>::Success(); // caller drops controller, Host registry owns pending
    }

    Result<void> RetainGrantForTesting(ModuleGenerationOwner owner,
                                     std::shared_ptr<const void> code) {
        const auto* barrier = std::getenv("TYE_TEST_DEFAULT_ROOT_GRANT_BLOCKER");
        if (!barrier || !*barrier) return Result<void>::Success();
        const auto identity = (std::uint64_t{Reservation.Generation} << 32) | Reservation.Index;
        const std::filesystem::path cleanupBarrier(barrier);
        auto storage = std::shared_ptr<std::array<std::uint64_t, 8>>(
            new std::array<std::uint64_t, 8>{}, [identity, cleanupBarrier](auto* value) noexcept {
                AppendDefaultGrantLifecycle("grant-cleanup-enter", identity);
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
                std::error_code error;
                while (std::filesystem::exists(cleanupBarrier, error) && !error &&
                       std::chrono::steady_clock::now() < deadline)
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                if (std::filesystem::exists(cleanupBarrier, error))
                    AppendDefaultGrantLifecycle("grant-cleanup-timeout", identity);
                delete value;
                AppendDefaultGrantLifecycle("grant-cleanup-return", identity);
            });
        auto& directory = *Worlds->Accesses();
        const auto scope = AsyncScopeIdentity::Core(identity, 1);
        const std::array<AccessRange, 1> ranges{{{0, sizeof(*storage)}}};
        NativeAccessBacking descriptor{owner, scope, storage->data(), sizeof(*storage),
            alignof(std::uint64_t), 1, ranges, std::move(code), storage,
            [](const void*, const AccessConsumer&, std::uint32_t) -> std::uint32_t { return 1; }, {}};
        auto backing = directory.RegisterNative(descriptor);
        if (!backing) return Result<void>::Failure(backing.GetError());
        auto grant = directory.Bind(backing.Value(), 1, 0,
            {owner, scope, {scope.Identity, 1, 1}, AccessMode::Read}, false);
        auto released = directory.Release(owner, backing.Value());
        if (!released) return released;
        if (!grant) return Result<void>::Failure(grant.GetError());
        RetainedTestGrant = std::move(grant).Value();
        descriptor.StorageOwner.reset(); descriptor.CodeLifetime.reset(); storage.reset();
        // No local Grant/storage/code reference survives. The root holds only
        // the Grant; storage does not capture the root. After Start returns,
        // the existing process slot supplies the external cleanup-return pin.
        AppendDefaultGrantLifecycle("grant-retained", identity);
        return Result<void>::Success();
    }
#endif


    static void NotifyModuleLifecycleWork(void* context) noexcept {
        auto* scheduler = static_cast<Scheduler*>(context);
        if (scheduler != nullptr) scheduler->NotifyControlWork();
    }

    HostRetainedRootServices Services;
    std::shared_ptr<const void> ImplementationCode;
    const HostCodeOwnerFactory* LocationOwners = nullptr;
    std::atomic<bool>* RetainedFlag = nullptr; // active Start stack only; Reap never accesses it
    std::mutex CustodyMutex;
    bool CustodyRetained = false;
    std::atomic<bool> ReapEnabled{false};
    HostRetainedRootToken Reservation;
    std::shared_ptr<BudgetLedger> Budget;
    std::shared_ptr<tye::LocationRoot> LocationRoot;
    std::shared_ptr<ProcessMainLocationBridge> ProcessMainOwner;
    std::vector<std::unique_ptr<OwnedLocationService>> OwnedLocationThreads;
    StartMethodLocationInput EmbeddedLocations;
    std::unique_ptr<EventLog> Events;
    std::unique_ptr<ResourceManager> Resources;
    std::unique_ptr<WorldManager> Worlds;
    std::unique_ptr<ModuleManager> Modules;
    std::unique_ptr<Executor> Execution;
    std::unique_ptr<Scheduler> Scheduling;
    std::unique_ptr<service::ProjectSession> ProjectSessionOwner;
    project::abi::ProjectContextV1 ProjectContext;
    project::abi::ProjectAuthorContextV1 ProjectAuthorContext;
    std::unique_ptr<service::ProjectContentPublishBridge> ContentPublisher;
    service::ProjectWorkspacePanelBridge ProjectWorkspacePanels;
    Bootstrapper* BootstrapOwner = nullptr;
    std::filesystem::path HubRuntimeConfiguration;
    std::filesystem::path HubProjectRoot;
    std::shared_ptr<service::SharedEngineRelease> EngineRelease;
    std::mutex ProjectSessionMutex;
    std::mutex ProjectBuildOwnerMutex;
    bool ProjectBuildClosing = false;
    std::unique_ptr<ProcessService> ProjectProcessService;
    std::unique_ptr<service::ProjectBuildRunner> ProjectBuildRunnerOwner;
    project::abi::ProjectBuildHandle EditorBuildHandle;
    std::optional<service::ProjectBuildSnapshot> EditorBuildSnapshot;
    std::optional<editor::BuildPanelAction> QueuedWorldBuild;
    std::optional<WorldBuildRequest> EditorWorldBuild;
    service::WorldBuildHistory EditorWorldBuildHistory;
    std::optional<WorldBuildReload> EditorWorldReload;
    std::map<std::string, WorldBuildRequest, std::less<>> PendingWorldBuildReloads;
    std::chrono::steady_clock::time_point EditorReloadNextCheck{};
    std::future<Result<service::ProjectBuildSnapshot>> EditorCancelFuture;
    bool EditorBuildCancellationFailed = false;
    std::chrono::steady_clock::time_point EditorBuildRetryAfter{};
    std::string EditorBuildErrorCode;
    std::string EditorBuildErrorMessage;
    std::string EditorBuildAvailabilityError;
    bool EditorBuildAvailable = false;
    bool EditorBuildRecoveryRequired = false;
    std::chrono::steady_clock::time_point EditorBuildNextCheck{};
    std::unique_ptr<RuntimeControl> RuntimeControlOwner;
#if defined(TYE_START_METHOD_TESTING)
    std::thread::id TestLocationOwner;
    std::thread::id TestControlThread;
    std::shared_ptr<const AccessRegistry::Grant> RetainedTestGrant;
#endif
    bool RuntimeStopped = false;
    bool ProjectClosed = false;
    bool StopBlockerRecorded = false;
};

class DefaultStartMethod final : public IStartMethod {
public:
    [[nodiscard]] StartMethodView Describe() const noexcept override {
        return StartMethodView{
            sizeof(StartMethodView),
            "tye.start.default",
            TYE_START_METHOD_BUILD_ID,
        };
    }

    std::uint32_t Start(
        const StartMethodRequest& request,
        StartMethodError* error) noexcept override {
        if (!ValidateRequest(request, error)) {
            return 0;
        }

        DefaultStartOptions options;
        if (!ParseOptions(request, options, error)) {
            return 0;
        }

        std::atomic<bool> hostRootRetained{false};
        try {
            bool needsProcessMain = false;
            if (request.Locations.IsEmpty() && request.LocationAssembly.IsValid()) {
                for (std::uint32_t index = 0;
                     index < request.LocationAssembly.ServiceCount; ++index) {
                    needsProcessMain |= request.LocationAssembly.Services[index].Role ==
                        ProcessMainLocationRole;
                }
            }
            if (needsProcessMain) {
#if defined(__APPLE__)
                if (pthread_main_np() == 0) {
#else
                {
#endif
                    SetError(error, "runtime.process_main_owner_required",
                        "The process-main location requires the physical main thread.");
                    return 0;
                }
            }
            auto processMainOwner = needsProcessMain
                ? std::make_shared<ProcessMainLocationBridge>()
                : std::shared_ptr<ProcessMainLocationBridge>{};
            bool hostLifecycleParticipated = false;
            const auto runSession = [&]() -> std::uint32_t {
                AppendW4CostStamp("session_begin_ns");
                if (!request.RetainedRoots.IsValid() ||
                    request.CodeLifetime == nullptr) {
                    SetError(
                        error,
                        "runtime.host_root_services_unavailable",
                        "The default StartMethod requires Host-owned retained-root services.");
                    return 0;
                }
                HostRetainedRootToken rootReservation;
                if (request.RetainedRoots.Reserve(
                        request.RetainedRoots.Context,
                        &rootReservation,
                        error) == 0) {
                    return 0;
                }
                hostLifecycleParticipated = true;
                std::shared_ptr<DefaultHostRoot> root;
                try {
                    root = std::make_shared<DefaultHostRoot>(
                        request.RetainedRoots, rootReservation);
                } catch (...) {
                    request.RetainedRoots.Release(
                        request.RetainedRoots.Context, rootReservation);
                    SetError(
                        error,
                        "runtime.host_root_allocation_failed",
                        "The Host could not allocate its dependency-root owner.");
                    return 0;
                }
                std::optional<RuntimeBootstrapConfiguration>
                    runtimeConfiguration;
                root->ImplementationCode = request.CodeLifetime;
                root->BootstrapOwner = request.Bootstrap;
                root->LocationOwners = request.LocationAssembly.Owners;
                root->ProcessMainOwner = processMainOwner;
#if defined(TYE_START_METHOD_TESTING) && defined(__APPLE__)
                if (processMainOwner && pthread_main_np() == 0)
                    root->TestControlThread = std::this_thread::get_id();
#endif
                root->RetainedFlag = &hostRootRetained;
                // Covers early returns before cleanupGuard is installed too.
                auto enableReap = [&](DefaultHostRoot*) noexcept {
                    // Custody covers the whole root, including services whose
                    // object registration was already cleared after failure.
                    if (root->LocationRoot) {
                        const auto cleaned = root->TryCleanup();
                        if (!cleaned && !root->CustodyRetained) {
                            if (root->Retain(root, request.CodeLifetime, error)) {
                                hostRootRetained = true;
                                char message[sizeof(error->Message)]{};
                                std::snprintf(message, sizeof(message), "%s: %s",
                                    cleaned.GetError().Code().data(),
                                    cleaned.GetError().Message().data());
                                SetError(error, "runtime.host_root_retained", message);
                            } else std::terminate();
                        }
                    }
                    root->RetainedFlag = nullptr;
                    root->ReapEnabled.store(true, std::memory_order_release);
                    if (root->CustodyRetained) root->Services.NotifyProgress(root->Services.Context);
                };
                std::unique_ptr<DefaultHostRoot, decltype(enableReap)> activeSession(root.get(), enableReap);
                if (options.RuntimeConfigPath.has_value()) {
                    auto loaded = service::LoadRuntimeConfiguration(
                        *options.RuntimeConfigPath, request.ExecutablePath, options.EngineLease);
                    if (!loaded) {
                        SetError(error, loaded.GetError().Code(),
                                 loaded.GetError().Message());
                        return 0;
                    }
                    runtimeConfiguration = std::move(loaded).Value();
                    root->EngineRelease = runtimeConfiguration->EngineRelease;
                }
                if (request.Locations.IsEmpty()) {
                    auto budgetResult = BudgetLedger::Create(runtimeConfiguration.has_value()
                        ? runtimeConfiguration->Budget : BudgetLedgerConfig::Defaults());
                    if (!budgetResult) {
                        SetError(error, budgetResult.GetError().Code(),
                                 budgetResult.GetError().Message());
                        return 0;
                    }
                    root->Budget = std::move(budgetResult).Value();
                } else {
                    root->Budget = request.Locations.Budget;
                }
                auto& budget = root->Budget;
                AppendW4CostValue("budget_reservation_slots", budget->Config().ReservationSlots);
                AppendW4CostValue("budget_emergency_slots", budget->Config().EmergencyReservationSlots);
                AppendW4CostValue("budget_emergency_arena_bytes", budget->Config().EmergencyArenaBytes);
                if (!request.LocationAssembly.IsValid()) {
                    SetError(error, "runtime.location_assembly_unavailable", "Resident Host location assembly services required.");
                    return 0;
                }
                if (!request.Locations.IsEmpty() &&
                    !request.Locations.DirectoryOwner->UsesHostCustody(
                        budget, request.Locations.CodeLifetime)) {
                    SetError(error, "runtime.location_embedded_custody_mismatch",
                        "Embedded location input must retain the directory's original budget and code owner.");
                    return 0;
                }
                auto locations = request.Locations.IsEmpty()
                    ? LocationDirectory::Create(request.LocationAssembly.TakeProvider(), budget, 64, nullptr,
                        request.CodeLifetime, request.LocationAssembly.Owners)
                    : Result<std::shared_ptr<LocationDirectory>>::Success(request.Locations.DirectoryOwner);
                if (!locations) {
                    SetError(error, locations.GetError().Code(), locations.GetError().Message());
                    return 0;
                }
                auto locationRoot = tye::LocationRoot::Create(std::move(locations).Value(),
                    request.CodeLifetime, request.LocationAssembly.Owners);
                if (!locationRoot) {
                    SetError(error, locationRoot.GetError().Code(), locationRoot.GetError().Message());
                    return 0;
                }
                root->LocationRoot = std::move(locationRoot).Value();
                AppendW4CostValue("requested_service_count", request.LocationAssembly.ServiceCount);
                if (!request.Locations.IsEmpty()) {
                    auto ready = root->LocationRoot->Directory()->FindReadyRole(request.Locations.ReadyRole);
                    if (!ready) {
                        SetError(error, ready.GetError().Code(), ready.GetError().Message());
                        return 0;
                    }
                    root->EmbeddedLocations = request.Locations;
                } else if (request.LocationAssembly.ServiceCount
#if defined(TYE_START_METHOD_TESTING)
                    && (!std::getenv("TYE_TEST_DEFAULT_LOCATION_PENDING") ||
                        std::getenv("TYE_TEST_DEFAULT_PROCESS_MAIN_OWNER"))
#endif
                    ) {
                    const auto* services = request.LocationAssembly.Services;
                    for (std::uint32_t index = 0; index < request.LocationAssembly.ServiceCount; ++index) {
                        const auto& service = services[index];
                        if (!service.Factory || !service.CodeLifetime || !service.Role ||
                            !service.QueueBytes || !service.MaxIdleSliceNs || !service.QueueEntries ||
                            !service.CleanupEntries || service.CleanupEntries > service.QueueEntries) {
                            SetError(error, "runtime.location_assembly_invalid", "Trusted service input is incomplete.");
                            return 0;
                        }
                        for (std::uint32_t earlier = 0; earlier < index; ++earlier)
                            if (services[earlier].Role == service.Role) {
                                SetError(error, "runtime.location_assembly_invalid", "Trusted service roles must be unique.");
                                return 0;
                            }
                    }
                    root->OwnedLocationThreads.reserve(request.LocationAssembly.ServiceCount);
                    for (std::uint32_t index = 0; index < request.LocationAssembly.ServiceCount; ++index) {
                        auto opened = root->OpenLocation(services[index]);
                        if (!opened) {
                            SetError(error, opened.GetError().Code(), opened.GetError().Message());
                            return 0;
                        }
                    }
                }
                AppendW4CostValue("opened_service_threads", root->OwnedLocationThreads.size());
                AppendW4ProcessThreads();
                // A process-resident outer control block pins this DSO through
                // the final root destructor return, including an owner caller
                // that outlives the registry's successful Reap observation.
                auto rootOwnerBudget = root->LocationRoot->Directory()->ReserveHostStorage(request.LocationAssembly.Owners->StorageBytes);
                if (!rootOwnerBudget || !rootOwnerBudget.Value().Commit()) {
                    SetError(error, "runtime.host_root_owner_budget", "Host root resident owner reservation failed."); return 0;
                }
                auto jointRoot = request.LocationAssembly.Owners->Create(root, request.CodeLifetime, std::move(rootOwnerBudget).Value());
                if (!jointRoot) { SetError(error, "runtime.host_root_owner", "Host root resident owner unavailable."); return 0; }
                root = std::shared_ptr<DefaultHostRoot>(std::move(jointRoot), root.get());
                AppendDefaultRootLifecycle("location-root-created");
                root->Events = std::make_unique<EventLog>();
                auto& events = *root->Events;
                auto diagnosticBudget = events.BindBudget(*budget);
                if (!diagnosticBudget) {
                    SetError(error, diagnosticBudget.GetError().Code(),
                             diagnosticBudget.GetError().Message());
                    return 0;
                }
                root->Resources = std::make_unique<ResourceManager>(
                    events, budget.get());
                auto& resources = *root->Resources;
                root->Worlds = std::make_unique<WorldManager>(events);
                auto& worlds = *root->Worlds;
                auto locationBound = worlds.BindLocationObjectHost(root->LocationRoot->Directory(),
                    root, &DefaultHostRoot::EnsureLocationCustody, 64,
                    request.CodeLifetime, request.LocationAssembly.Owners);
                if (!locationBound) {
                    SetError(error, locationBound.GetError().Code(), locationBound.GetError().Message());
                    return 0;
                }
#if defined(TYE_START_METHOD_TESTING)
                auto testLocation = root->PrepareLocationObjectForTesting();
                if (!testLocation) { SetError(error, testLocation.GetError().Code(), testLocation.GetError().Message()); return 0; }
                if (std::getenv("TYE_TEST_DEFAULT_ROOT_EARLY_CUSTODY")) {
                    if (!DefaultHostRoot::EnsureLocationCustody(root, &worlds, root->LocationRoot->Directory().get())) {
                        SetError(error, "runtime.test_custody_failed", "Host custody could not be established."); return 0;
                    }
                    AppendDefaultRootLifecycle("early-custody-before-cleanup-guard");
                    SetError(error, "runtime.test_early_custody_return", "Finite startup failure before the late cleanup guard.");
                    return 0;
                }
#endif
                // This token is allocated by the process-owned root registry,
                // not by a reloadable StartMethod's static counter. Both halves
                // are preserved; exhausted generations are never reissued.
                if (!rootReservation.IsValid()) {
                    SetError(error, "access.host_identity_invalid",
                             "The process Host root reservation is invalid.");
                    return 0;
                }
                const auto accessHostIdentity =
                    (std::uint64_t{rootReservation.Generation} << 32) |
                    rootReservation.Index;
                auto accessBound = worlds.BindHostAccessRegistry(
                    accessHostIdentity, budget);
                if (!accessBound) {
                    SetError(error, accessBound.GetError().Code(),
                             accessBound.GetError().Message());
                    return 0;
                }
                std::vector<HostInterfaceContract> hostInterfaces;
                tye::detail::AppendExecutorHostInterfaces(hostInterfaces);
                AppendAccessHostInterfaces(hostInterfaces);
                root->Modules = std::make_unique<ModuleManager>(
                    events, budget.get(), hostInterfaces);
                auto& modules = *root->Modules;
                auto sourceBudget = modules.BindSourceBudgetOwner(budget);
                if (!sourceBudget) {
                    SetError(error, sourceBudget.GetError().Code(),
                             sourceBudget.GetError().Message());
                    return 0;
                }
                auto implementationOwner = modules.BindImplementationOwner(
                    request.CodeLifetime, *request.LocationAssembly.Owners);
                if (!implementationOwner) {
                    SetError(error, implementationOwner.GetError().Code(), implementationOwner.GetError().Message());
                    return 0;
                }
                modules.BindResourceManager(resources);
                auto capabilityContext =
                    worlds.GetStaticSystemHost().ProvideContext(
                        modules.Capabilities());
                if (!capabilityContext) {
                    SetError(error, capabilityContext.GetError().Code(),
                             capabilityContext.GetError().Message());
                    return 0;
                }
#if defined(TYE_START_METHOD_TESTING)
                if (std::getenv("TYE_TEST_W4_COST_TRACE")) {
                    root->Execution = std::make_unique<Executor>(
                        AsyncTaskGroupRuntimeConfig{.WorkerConcurrency = 2});
                    AppendW4CostValue("worker_concurrency", 2);
                } else
#endif
                root->Execution = std::make_unique<Executor>();
                auto& execution = *root->Execution;
                SchedulerConfig schedulerConfig;
                if (runtimeConfiguration.has_value()) {
                    schedulerConfig.AccessPolicy =
                        runtimeConfiguration->AccessPolicy;
                    schedulerConfig.Mode = runtimeConfiguration->Mode;
                    schedulerConfig.MaxConcurrentBuilds = runtimeConfiguration->MaxConcurrentSchedulerBuilds;
                    schedulerConfig.MaxQueuedBuilds = runtimeConfiguration->MaxQueuedSchedulerBuilds;
                }
                root->Scheduling = std::make_unique<Scheduler>(
                    execution, events, schedulerConfig, budget.get());
                auto& scheduling = *root->Scheduling;
                modules.BindLifecycleRetirementWake(
                    &scheduling,
                    &DefaultHostRoot::NotifyModuleLifecycleWork);
                auto owner =
                    modules.RegisterHostGeneration("tye.runtime.session");
                if (!owner) {
                    SetError(error, owner.GetError().Code(),
                             owner.GetError().Message());
                    return 0;
                }
                const auto attachStatic = [&](auto &value) {
                    return worlds.AttachExistingStaticControl(owner.Value(),
                                                              value);
                };
#if defined(TYE_START_METHOD_TESTING)
                auto retainedTestGrant = root->RetainGrantForTesting(
                    {owner.Value(), 1}, request.CodeLifetime);
                if (!retainedTestGrant) {
                    SetError(error, retainedTestGrant.GetError().Code(),
                             retainedTestGrant.GetError().Message());
                    return 0;
                }
#endif
                auto attached = attachStatic(resources);
                if (attached)
                    attached = attachStatic(worlds);
                if (attached)
                    attached = attachStatic(modules);
                if (attached)
                    attached = attachStatic(execution);
                if (attached)
                    attached = attachStatic(scheduling);
                if (!attached) {
                    SetError(error, attached.GetError().Code(),
                             attached.GetError().Message());
                    return 0;
                }
                if (!modules.IsActive(owner.Value()) ||
                    worlds.GetStatic<ResourceManager>() != &resources ||
                    worlds.GetStatic<WorldManager>() != &worlds ||
                    worlds.GetStatic<ModuleManager>() != &modules ||
                    worlds.GetStatic<Executor>() != &execution ||
                    worlds.GetStatic<Scheduler>() != &scheduling) {
                    SetError(error,
                             "bootstrap.default.core_activation_rejected",
                             "Core activation did not retain the runtime "
                             "kernel identities.");
                    return 0;
                }

                RuntimeControlConfig controlConfig;
                if (runtimeConfiguration.has_value()) {
                    controlConfig.PollMilliseconds =
                        runtimeConfiguration->Changes.PollMilliseconds;
                    controlConfig.MaxPendingChanges =
                        runtimeConfiguration->Changes.MaxPendingChanges;
                    controlConfig.MaxConcurrentBuilds =
                        runtimeConfiguration->Changes.MaxConcurrentBuilds;
                    controlConfig.MaxStateBytes =
                        runtimeConfiguration->Changes.MaxStateBytes;
                    controlConfig.MaxStateBytesPerChange =
                        runtimeConfiguration->Changes.MaxStateBytesPerChange;
                    controlConfig.MaxQueuedRequests =
                        runtimeConfiguration->Changes.MaxQueuedRequests;
                    controlConfig.MaxRequestsPerEpoch =
                        runtimeConfiguration->Changes.MaxRequestsPerEpoch;
                    controlConfig.RequestAgingEpochs =
                        runtimeConfiguration->Changes.RequestAgingEpochs;
                    controlConfig.MaxAutomaticRetries =
                        runtimeConfiguration->Changes.MaxAutomaticRetries;
                }
                root->ProjectSessionOwner = runtimeConfiguration.has_value()
                                                ? std::make_unique<service::ProjectSession>()
                                                : std::unique_ptr<service::ProjectSession>{};
                root->RuntimeControlOwner = std::make_unique<RuntimeControl>(
                    resources,
                    modules,
                    worlds,
                    scheduling,
                    events,
                    controlConfig,
                    budget.get());
                auto& runtimeControl = *root->RuntimeControlOwner;
                detail::CompiledGraphExport graphExport;
                auto graphConfigured = graphExport.Configure(runtimeControl, *budget);
                if (!graphConfigured) {
                    SetError(error, graphConfigured.GetError().Code(),
                             graphConfigured.GetError().Message());
                    return 0;
                }
                const auto retainBlockedRoot = [&](
                    std::string_view failureCode,
                    std::string_view failureMessage) noexcept {
                    hostRootRetained = true;
                    try {
                        SetError(
                            error,
                            "runtime.host_root_retained",
                            std::string(failureCode) + ": " +
                                std::string(failureMessage));
                    } catch (...) {
                        SetError(
                            error,
                            "runtime.host_root_retained",
                            "Host cleanup remained blocked; the dependency root was retained until process exit.");
                    }
                    if (!root->Retain(root, request.CodeLifetime, error)) {
                        std::terminate();
                    }
                    return std::uint32_t{0};
                };
                const RuntimeAssemblyPlan* assembly = nullptr;
                const auto coreOnly = ProjectOpenResult::CoreOnly();
                if (runtimeConfiguration.has_value()) {
                    root->HubRuntimeConfiguration = runtimeConfiguration->Source;
                    root->HubProjectRoot = runtimeConfiguration->ProjectManager.ProjectRoot;
                    auto session = root->ProjectSessionOwner->Open(
                        service::ProjectSessionOpenRequest{
                            runtimeConfiguration->ProjectManager.Manifest,
                            runtimeConfiguration->ProjectManager.ProjectRoot,
                            runtimeConfiguration->ProjectManager.LaunchProfile,
                            runtimeConfiguration->Source,
                            std::chrono::milliseconds(
                                runtimeConfiguration->Changes.PollMilliseconds),
                            root->EngineRelease ? root->EngineRelease->Modules() : std::filesystem::path{},
                            root->EngineRelease,
                        },
                        modules);
                    if (!session) {
                        SetError(error, session.GetError().Code(),
                                 session.GetError().Message());
                        return 0;
                    }
                    assembly = &root->ProjectSessionOwner->Current().Assembly;
                    const auto& project = root->ProjectSessionOwner->Current().Project;
                    const auto projectRoot = project.ProjectRoot.string();
                    if (project.ProjectId.empty() || project.ProjectId.size() >= sizeof(root->ProjectContext.ProjectId) ||
                        projectRoot.empty() || projectRoot.size() >= sizeof(root->ProjectContext.ProjectRoot)) {
                        SetError(error, "project.context_invalid", "Project identity or root exceeds the binding contract.");
                        return 0;
                    }
                    CopyText(root->ProjectContext.ProjectId, sizeof(root->ProjectContext.ProjectId), project.ProjectId);
                    CopyText(root->ProjectContext.ProjectRoot, sizeof(root->ProjectContext.ProjectRoot), projectRoot);
                    auto provided = worlds.GetStaticSystemHost().ProvideContext(root->ProjectContext);
                    if (!provided) {
                        SetError(error, provided.GetError().Code(), provided.GetError().Message());
                        return 0;
                    }
                    root->ProjectAuthorContext=root->ProjectSessionOwner->AuthorContext();
                    auto authorProvided=worlds.GetStaticSystemHost().ProvideContext(root->ProjectAuthorContext);
                    if(!authorProvided){SetError(error,authorProvided.GetError().Code(),authorProvided.GetError().Message());return 0;}
                    root->ContentPublisher=std::make_unique<service::ProjectContentPublishBridge>(worlds,modules,scheduling,resources,*budget,runtimeControl);
                    auto publisherBound=root->ContentPublisher->Bind(*root->ProjectSessionOwner);
                    if(!publisherBound){SetError(error,publisherBound.GetError().Code(),publisherBound.GetError().Message());return 0;}
                    auto publisherContext=worlds.GetStaticSystemHost().ProvideContext(root->ContentPublisher->Interface());
                    if(!publisherContext){SetError(error,publisherContext.GetError().Code(),publisherContext.GetError().Message());return 0;}
                } else {
                    assembly = &coreOnly.Assembly;
                }
                DefaultEpochBoundary epochBoundary{runtimeControl, scheduling, events, worlds};
                epochBoundary.Project = root->ProjectSessionOwner.get();
                epochBoundary.ProjectMutex = &root->ProjectSessionMutex;
                epochBoundary.Modules = &modules;
                epochBoundary.UpdateProjectBuild = [root] {
                    root->UpdateEditorProjectBuild();
                };
                epochBoundary.CanStartPlayback = [root](WorldHandle author) {
                    return root->CanStartWorldPlayback(author);
                };
                epochBoundary.UpdateProjectLaunch = [root] {
                    root->UpdateProjectLaunch();
                };
                epochBoundary.UpdateProjectWorkspace = [root] {
                    root->UpdateEditorProjectWorkspace();
                };
                epochBoundary.UpdateProjectContent=[root]{if(root->ContentPublisher)root->ContentPublisher->Update();};
                epochBoundary.RestartOnChange = runtimeConfiguration.has_value() &&
                    runtimeConfiguration->ProjectManager.RestartOnChange;
                auto schedulerRoot = scheduling.RegisterRootSystemHost(worlds.GetStaticSystemHost());
                auto schedulerScopes = scheduling.RegisterScopeProvider(worlds.ScopeProvider());
                SchedulerRegistrationGuard schedulerRegistration(worlds, scheduling, &epochBoundary);
                if (!schedulerRoot || !schedulerScopes) {
                    const auto& failure = !schedulerRoot ? schedulerRoot.GetError() : schedulerScopes.GetError();
                    SetError(error, failure.Code(), failure.Message());
                    return 0;
                }
                auto schedulerTopology = worlds.BindSchedulerTopology(scheduling.TopologyCallbacks());
                if (!schedulerTopology) {
                    SetError(error, schedulerTopology.GetError().Code(), schedulerTopology.GetError().Message());
                    return 0;
                }
                const auto startupFirstRevision = events.Stats().NextRevision;
#if defined(TYE_START_METHOD_TESTING) && defined(__APPLE__)
                if (processMainOwner &&
                    std::this_thread::get_id() == root->TestControlThread &&
                    pthread_main_np() == 0)
                    AppendDefaultRootLifecycle("process-main-start-control-owner");
#endif
                auto started = runtimeControl.Start(*assembly);
                if (!started) {
                    AppendDefaultRootLifecycle("startup-failed-enter");
                    const auto startupFailure = started.GetError();
                    ReportStartupFailure(startupFailure);
                    ReportFailureEvents(events, startupFirstRevision);
                    // The publisher owns author capabilities from the project
                    // provider. Return them before Runtime retires definitions,
                    // just as the ordinary TryCleanup path does.
                    if (root->ContentPublisher) {
                        auto closed = root->ContentPublisher->Close();
                        if (!closed) {
                            return retainBlockedRoot(
                                closed.GetError().Code(),
                                closed.GetError().Message());
                        }
                    }
                    auto stopped = root->StopRuntimeWithOwnerPump();
                    if (!stopped) {
                        return retainBlockedRoot(
                            stopped.GetError().Code(),
                            stopped.GetError().Message());
                    }
                    auto buildClosed = root->CloseProjectBuild();
                    if (!buildClosed) {
                        return retainBlockedRoot(
                            buildClosed.GetError().Code(),
                            buildClosed.GetError().Message());
                    }
                    if (root->ProjectSessionOwner != nullptr) {
                        std::lock_guard projectLock(root->ProjectSessionMutex);
                        auto closed = root->ProjectSessionOwner->Close();
                        if (!closed) {
                            return retainBlockedRoot(
                                closed.GetError().Code(),
                                closed.GetError().Message());
                        }
                    }
                    SetError(
                        error, startupFailure.Code(), startupFailure.Message());
                    return 0;
                }
                AppendW4CostStamp("startup_complete_ns");

                bool cleanupRequired = true;
                const auto shutdownRoot = [&]() noexcept {
                    if (!cleanupRequired) return true;
                    // This guard runs before epochBoundary's destructor on an
                    // exception. Stop its borrower before retiring the root.
                    epochBoundary.StopProjectMonitor();
                    cleanupRequired = false;
                    auto cleaned = root->TryCleanup();
                    if (cleaned) return true;
                    retainBlockedRoot(
                        cleaned.GetError().Code(),
                        cleaned.GetError().Message());
                    return false;
                };
                const auto cleanupDeleter = [&](bool*) noexcept {
                    static_cast<void>(shutdownRoot());
                };
                std::unique_ptr<bool, decltype(cleanupDeleter)> cleanupGuard(
                    &cleanupRequired, cleanupDeleter);

                auto graphTracing = graphExport.Start(runtimeControl, *budget);
                if (!graphTracing) {
                    SetError(error, graphTracing.GetError().Code(),
                             graphTracing.GetError().Message());
                    return 0;
                }

                auto schedulerBoundary = scheduling.SetEpochBoundaryHandler(
                    SchedulerEpochBoundaryHandler{
                        &epochBoundary,
                        [](void *context) noexcept {
                            static_cast<DefaultEpochBoundary *>(context)
                                ->BeforeExecutionSwap();
                        },
                        [](void *context) noexcept {
                            static_cast<DefaultEpochBoundary *>(context)
                                ->AfterExecutionSwap();
                        },
                        {},
                        [](void *context) noexcept {
                            return static_cast<DefaultEpochBoundary *>(context)
                                ->AllowExecutionSwap();
                        },
                    });
                if (!schedulerBoundary) {
                    const auto &failure = schedulerBoundary.GetError();
                    SetError(error, failure.Code(), failure.Message());
                    return 0;
                }
                epochBoundary.StartProjectMonitor();

                events.EmitKernel([&] {
                    return Event::Create(
                        Severity::Info, DiagnosticPhase::Load,
                        KernelDiagnosticProducer(
                            MakeTypeId("tye.bootstrap.default_start_method"),
                            ModuleGenerationOwner{owner.Value(), 1}),
                        "bootstrap.default.core_activated",
                        "The default start method activated Core and handed "
                        "control to Scheduler.",
                        {HostVerifiedDiagnosticSubject(abi::MakeModuleSubject(
                            ModuleGenerationOwner{owner.Value(), 1}))});
                });
                const auto runFirstRevision = events.Stats().NextRevision;
#if defined(TYE_START_METHOD_TESTING) && defined(__APPLE__)
                if (processMainOwner &&
                    std::this_thread::get_id() == root->TestControlThread &&
                    pthread_main_np() == 0)
                    AppendDefaultRootLifecycle("process-main-run-control-owner");
#endif
                AppendW4CostStamp("epochs_begin_ns");
                auto run = scheduling.Run(
                    static_cast<std::size_t>(options.Epochs),
                    SchedulerEpochPreparationHook{
                        &epochBoundary,
                        [](void *context) noexcept {
                            return static_cast<DefaultEpochBoundary *>(context)
                                ->PrepareForEpoch();
                        },
                    });
                AppendW4CostStamp("epochs_end_ns");
                epochBoundary.DrainBoundaryFailures();
                epochBoundary.StopProjectMonitor();
                epochBoundary.WorldOpen.Cancel(runtimeControl, worlds);
                epochBoundary.Playback.Close();
                auto graphWritten = graphExport.Write(runtimeControl);
                if (!run) {
                    SetError(error, run.GetError().Code(),
                             run.GetError().Message());
                    return 0;
                }
                if (run.Value().CoreFatal) {
                    SetError(error, "bootstrap.default.scheduler_fatal",
                             "Scheduler stopped because Core entered a fatal "
                             "state.");
                    ReportFailureEvents(events, runFirstRevision, &run.Value());
                    return 0;
                }
                std::fprintf(stderr, "Host execution: mode=%s orderVersion=%llu orderFingerprint=%llu commands=%zu\n",
                    ExecutionModeName(run.Value().Mode),
                    static_cast<unsigned long long>(run.Value().OrderVersion),
                    static_cast<unsigned long long>(run.Value().OrderFingerprint), run.Value().Executed);
                if (!graphWritten) {
                    SetError(error, graphWritten.GetError().Code(),
                             graphWritten.GetError().Message());
                    return 0;
                }
                AppendW4CostValue("completed_epochs", options.Epochs);
                schedulerRegistration.Reset();
                AppendW4CostStamp("stop_begin_ns");
                if (!shutdownRoot()) return 0;
                AppendW4CostStamp("stop_complete_ns");
                if (epochBoundary.RestartRequested.load(
                        std::memory_order_acquire)) {
                    ProcessLaunchRequest replacement;
                    replacement.Executable = request.ExecutablePath;
                    replacement.WorkingDirectory =
                        std::filesystem::current_path();
                    replacement.Arguments.reserve(
                        static_cast<std::size_t>(request.ArgumentCount - 1));
                    for (std::int32_t index = 1; index < request.ArgumentCount;
                         ++index) {
                        replacement.Arguments.emplace_back(
                            request.Arguments[index]);
                    }
                    if (root->EngineRelease) service::AttachEngineLease(replacement, *root->EngineRelease);
                    auto launched = request.Bootstrap->LaunchDetachedProcess(
                        std::move(replacement));
                    if (!launched) {
                        SetError(error, launched.GetError().Code(),
                                 launched.GetError().Message());
                        return 0;
                    }
                }
                return 1;
            };
            std::uint32_t sessionResult = 0;
            if (processMainOwner) {
                std::atomic<bool> controlDone{false};
                std::jthread control([&] {
                    try {
                        sessionResult = runSession();
                    } catch (const std::exception& exception) {
                        SetError(error, "bootstrap.default.exception",
                            exception.what());
                    } catch (...) {
                        SetError(error, "bootstrap.default.exception",
                            "The default start method threw on its control thread.");
                    }
                    if (!hostRootRetained.load(std::memory_order_acquire) &&
                        hostLifecycleParticipated) {
                        auto stopped = AsyncTaskGroupRuntime::ShutdownHostLifecycle();
                        if (!stopped) {
                            SetError(error, stopped.GetError().Code(),
                                stopped.GetError().Message());
                            sessionResult = 0;
                        }
                    }
                    controlDone.store(true, std::memory_order_release);
                    processMainOwner->Notify();
                });
                processMainOwner->DriveOnCaller(controlDone);
                control.join();
                return sessionResult;
            } else {
                sessionResult = runSession();
            }
            if (hostRootRetained) return sessionResult;
            if (!hostLifecycleParticipated) return sessionResult;
            const auto hostShutdown =
                AsyncTaskGroupRuntime::ShutdownHostLifecycle();
            if (!hostShutdown) {
                SetError(error, hostShutdown.GetError().Code(),
                         hostShutdown.GetError().Message());
                return 0;
            }
            return sessionResult;
        } catch (const std::exception &exception) {
            if (hostRootRetained.load(std::memory_order_acquire)) {
                SetError(error, "runtime.host_root_retained", exception.what()); return 0;
            }
            const auto hostShutdown =
                AsyncTaskGroupRuntime::ShutdownHostLifecycle();
            if (!hostShutdown) {
                SetError(
                    error,
                    hostShutdown.GetError().Code(),
                    hostShutdown.GetError().Message());
                return 0;
            }
            SetError(
                error,
                "bootstrap.default.exception",
                exception.what());
            return 0;
        } catch (...) {
            if (hostRootRetained.load(std::memory_order_acquire)) {
                SetError(error, "runtime.host_root_retained", "Host exception left cleanup with the original retained root."); return 0;
            }
            const auto hostShutdown =
                AsyncTaskGroupRuntime::ShutdownHostLifecycle();
            if (!hostShutdown) {
                SetError(
                    error,
                    hostShutdown.GetError().Code(),
                    hostShutdown.GetError().Message());
                return 0;
            }
            SetError(
                error,
                "bootstrap.default.exception",
                "The default start method threw an unknown exception.");
            return 0;
        }
    }

    void Release() noexcept override {
        delete this;
    }
};

}  // namespace
}  // namespace tye::bootstrap

#if defined(TYE_START_METHOD_TESTING) && \
    (defined(__GNUC__) || defined(__clang__))
__attribute__((destructor)) void RecordDefaultStartMethodUnload() {
    tye::bootstrap::AppendDefaultRootLifecycle("dso-unloaded");
}
#endif

TYE_START_METHOD_EXPORT std::uint32_t TYE_START_METHOD_CALL
TYE_GetStartMethodInterface_v4(
    tye::bootstrap::IStartMethod** output,
    tye::bootstrap::StartMethodError* error) noexcept {
    if (output == nullptr) {
        tye::bootstrap::SetError(
            error,
            "bootstrap.default.output_missing",
            "The default start-method output pointer is null.");
        return 0;
    }
    *output = new (std::nothrow) tye::bootstrap::DefaultStartMethod();
    if (*output == nullptr) {
        tye::bootstrap::SetError(
            error,
            "bootstrap.default.allocation_failed",
            "The default start-method interface could not be allocated.");
        return 0;
    }
    return 1;
}
