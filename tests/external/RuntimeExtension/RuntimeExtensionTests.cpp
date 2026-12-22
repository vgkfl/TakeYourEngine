#include "../../fixtures/ExplicitResourceTestBudget.hpp"
#include "../../fixtures/ModuleProtocolTestHost.hpp"
#include <ModuleManager/include/coreOnly/tye/module/ModuleManifestLoader.hpp>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <Executor/include/coreOnly/tye/executor/Executor.hpp>
#include <ModuleManager/include/coreOnly/tye/module/AsyncCapabilityPolicy.hpp>
#include <ModuleManager/include/Interface/tye/module/RuntimeModuleApi.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleDescriptorBuilder.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeChangeCoordinator.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/Scheduler.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldManager.hpp>
#include <WorldManager/include/Support/tye/world/WorldCommand.hpp>
#include <common/include/coreOnly/tye/common/EventLog.hpp>
#include "RuntimeExtensionApi.hpp"

namespace {

using namespace tye;

void Require(bool condition, std::string_view message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

Result<void> DestroyWorldCandidateForTest(
    WorldManager& worlds,
    WorldHandle world) {
    auto candidate = worlds.PrepareDestroy(world);
    if (!candidate) {
        return Result<void>::Failure(candidate.GetError());
    }
    auto plan = worlds.BuildCandidatePlan(candidate.Value());
    if (!plan) {
        worlds.Cancel(candidate.Value());
        return Result<void>::Failure(plan.GetError());
    }
    worlds.Commit(candidate.Value());
    worlds.Retire(candidate.Value());
    return Result<void>::Success();
}

class ScopedDirectory final {
public:
    explicit ScopedDirectory(std::filesystem::path path)
        : Path(std::move(path)) {
        std::filesystem::create_directories(Path);
    }
    ~ScopedDirectory() {
        std::error_code error;
        std::filesystem::remove_all(Path, error);
    }
    std::filesystem::path Path;
};

class DsoSilenceBarrier final {
public:
    explicit DsoSilenceBarrier(std::filesystem::path root)
        : _root(std::move(root)) {
        std::filesystem::create_directories(_root);
        static_cast<void>(::setenv(
            "TYE_TEST_RUNTIME_EXTENSION_DSO_BARRIER",
            _root.c_str(),
            1));
    }

    ~DsoSilenceBarrier() {
        for (const auto* scope : {
                 "module", "object", "launcher", "launcher-control"}) {
            for (const auto value : {1, 2, 9}) Release(scope, value);
        }
        static_cast<void>(::unsetenv(
            "TYE_TEST_RUNTIME_EXTENSION_DSO_BARRIER"));
    }

    void Arm(std::string_view scope, int value) {
        std::error_code error;
        std::filesystem::remove(Path("release", scope, value), error);
        error.clear();
        std::filesystem::remove(
            Path("callback-returned", scope, value), error);
        error.clear();
        std::filesystem::remove(Path("destroy-entered", scope, value), error);
        Touch(Path("arm", scope, value));
    }

    void Release(std::string_view scope, int value) noexcept {
        try {
            Touch(Path("release", scope, value));
        } catch (...) {
        }
    }

    [[nodiscard]] bool Wait(
        std::string_view phase,
        std::string_view scope,
        int value) const {
        const auto path = Path(phase, scope, value);
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (std::chrono::steady_clock::now() < deadline) {
            if (std::filesystem::exists(path)) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return std::filesystem::exists(path);
    }

    [[nodiscard]] bool IsSignaled(
        std::string_view phase,
        std::string_view scope,
        int value) const {
        std::error_code error;
        return std::filesystem::exists(Path(phase, scope, value), error) &&
               !error;
    }

private:
    [[nodiscard]] std::filesystem::path Path(
        std::string_view phase,
        std::string_view scope,
        int value) const {
        return _root /
               (std::string(phase) + "-" + std::string(scope) + "-" +
                std::to_string(value));
    }

    static void Touch(const std::filesystem::path& path) {
        std::ofstream stream(path, std::ios::binary | std::ios::trunc);
        stream << "ready\n";
        if (!stream) throw std::runtime_error("Could not signal DSO barrier.");
    }

    std::filesystem::path _root;
};

void CopyModule(
    const std::filesystem::path& source,
    const std::filesystem::path& destination) {
    std::error_code error;
    std::filesystem::copy_file(
        source,
        destination,
        std::filesystem::copy_options::overwrite_existing,
        error);
    Require(!error, "Could not copy the external runtime extension.");
    std::filesystem::copy_file(source.string() + ".manifest.json", destination.string() + ".manifest.json",
        std::filesystem::copy_options::overwrite_existing);
}

std::size_t CountRegularFiles(const std::filesystem::path& root) {
    std::error_code error;
    if (!std::filesystem::exists(root, error) || error) return 0;
    std::size_t count = 0;
    for (std::filesystem::directory_iterator iterator(root, error), end;
         !error && iterator != end;
         iterator.increment(error)) {
        if (iterator->is_regular_file(error) && !error) ++count;
    }
    Require(!error, "Could not inspect external module shadow files.");
    return count;
}

void WriteManifest(
    const std::filesystem::path& path,
    const std::string& binary,
    std::string_view id = "test.external.runtime.extension",
    std::string_view kind = "ordinary") {
    const auto name = kind == "launcher"
                          ? std::string_view{"External Runtime Launcher"}
                          : std::string_view{"External Runtime Extension"};
    const std::string_view version = "1.0.0";
    const auto toHex = [](std::uint64_t value) {
        char buffer[17]{};
        std::snprintf(
            buffer,
            sizeof(buffer),
            "%016llx",
            static_cast<unsigned long long>(value));
        return std::string(buffer);
    };
    std::string contracts = "[]";
    abi::RuntimeContractSummary contractSummary;
    if (kind == "launcher") {
        constexpr auto port = MakeTypeId(
            "test.external.runtime_extension.launcher_port");
        constexpr auto launcher = MakeTypeId(
            "test.external.runtime_extension.launcher");
        constexpr auto control = MakeTypeId(
            "test.external.runtime_extension.launcher_control");
        constexpr std::uint64_t contractHash = 0x6ec68f0527a2b19dull;
        constexpr std::uint64_t formatHash = 0x74e4237981c50a37ull;
        const auto summarize = [](std::initializer_list<std::uint64_t> values) {
            std::uint64_t hash = 1469598103934665603ull;
            for (const auto value : values) {
                hash ^= value;
                hash *= 1099511628211ull;
            }
            return hash;
        };
        const auto exportedPort = summarize({
            port,
            launcher,
            static_cast<std::uint8_t>(abi::ObjectScope::Static),
            static_cast<std::uint8_t>(abi::HostPortMultiplicity::Multiple),
            1,
            1,
            contractHash,
            formatHash,
        });
        const auto requiredPort = summarize({
            port,
            control,
            static_cast<std::uint8_t>(abi::ObjectScope::Static),
            static_cast<std::uint8_t>(abi::LauncherBindingPolicy::Required),
            1,
            1,
            contractHash,
            formatHash,
        });
        const auto launcherPairing = summarize({
            launcher,
            control,
            1,
            1,
            0x2ab7981ea26405f3ull,
            0xcd26f3d4a49b6081ull,
            port,
            static_cast<std::uint8_t>(abi::LauncherExecutionKind::InProcess),
            static_cast<std::uint8_t>(abi::LauncherActivation::OnDemand),
        });
        contracts =
            "[{\"kind\":\"exported_host_port\",\"count\":1,\"hash\":\"" +
            toHex(exportedPort) +
            "\"},{\"kind\":\"required_host_port\",\"count\":1,\"hash\":\"" +
            toHex(requiredPort) +
            "\"},{\"kind\":\"launcher_pairing\",\"count\":1,\"hash\":\"" +
            toHex(launcherPairing) + "\"}]";
        contractSummary.ExportedHostPortCount = 1;
        contractSummary.ExportedHostPortHash = exportedPort;
        contractSummary.RequiredHostPortCount = 1;
        contractSummary.RequiredHostPortHash = requiredPort;
        contractSummary.LauncherPairingCount = 1;
        contractSummary.LauncherPairingHash = launcherPairing;
    }
    const auto sidecar = std::filesystem::path((path.parent_path() / binary).string() + ".manifest.json");
    auto parsed = service::LoadModuleManifest(sidecar);
    Require(bool(parsed), "Missing or invalid extension manifest sidecar: " + sidecar.string());
    auto input = test::CopyManifestInput(parsed.Value());
    Require(input.Contracts.ExportedHostPortHash == contractSummary.ExportedHostPortHash &&
        input.Contracts.RequiredHostPortHash == contractSummary.RequiredHostPortHash &&
        input.Contracts.LauncherPairingHash == contractSummary.LauncherPairingHash,
        "Extension declaration differs from expected contracts");
    input.Id = id; input.Name = name; input.Version = version; input.Binary = binary;
    input.Kind = kind == "launcher" ? TYE_ABI_RUNTIME_MODULE_KIND_LAUNCHER : TYE_ABI_RUNTIME_MODULE_KIND_ORDINARY;
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream << abi::WriteModuleManifestV10(input);
    Require(bool(stream), "Could not write the extension manifest.");
}

RuntimeChangeStatus Drive(
    RuntimeChangeCoordinator& changes,
    Scheduler& scheduler,
    RuntimeChangeTicket ticket,
    RuntimeChangeState target);

void TestExternalLauncherLifecycle(
    const std::filesystem::path& first,
    const std::filesystem::path& second) {
    const auto serial = std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    ScopedDirectory directory(
        std::filesystem::temp_directory_path() /
        ("tye-external-runtime-launcher-" + serial));
    const auto source =
        directory.Path / ("launcher" + first.extension().string());
    const auto manifest = directory.Path / "module.json";
    CopyModule(first, source);
    WriteManifest(
        manifest,
        source.filename().string(),
        "test.external.runtime.launcher",
        "launcher");

    EventLog events;
    ResourceManager resources(events, tye::test::ExplicitResourceBudget());
    ModuleManager modules(events, test::ExplicitResourceBudget());
    modules.BindResourceManager(resources);
    WorldManager worlds(events);
    auto capabilityContext =
        worlds.GetStaticSystemHost().ProvideContext(modules.Capabilities());
    Require(static_cast<bool>(capabilityContext),
            "Could not provide the Launcher capability context.");
    auto world = worlds.CreateWorld(
        "ExternalLauncherWorld",
        ValidationMode::Safe,
        WorldModuleMode::Manual);
    Require(static_cast<bool>(world),
            "Could not create the external Launcher World.");
    Executor executor;
    Scheduler scheduler(executor, events);
    int boundaryContext = 0;
    Require(scheduler.RegisterRootSystemHost(worlds.GetStaticSystemHost()) &&
                scheduler.RegisterScopeProvider(worlds.ScopeProvider()),
            "Could not register the external Launcher Scheduler topology.");
    auto boundary = scheduler.SetEpochBoundaryHandler(
        SchedulerEpochBoundaryHandler{
            &boundaryContext,
            [](void*) noexcept {},
            [](void*) noexcept {},
            {},
            [](void*) noexcept { return true; },
        });
    Require(static_cast<bool>(boundary),
            boundary ? "Could not install the external Launcher boundary."
                     : "Could not install the external Launcher boundary: " +
                           std::string(boundary.GetError().Code()));
    auto prepared = scheduler.Prepare();
    Require(static_cast<bool>(prepared),
            prepared ? "Could not prepare the external Launcher Scheduler."
                     : "Could not prepare the external Launcher Scheduler: " +
                           std::string(prepared.GetError().Code()) + " " +
                           std::string(prepared.GetError().Message()));
    DsoSilenceBarrier dsoBarrier(directory.Path / "dso-barrier");

    auto loaded = modules.LoadDefinitions(ModuleLoadRequest{
        .ShadowDirectory = directory.Path / "shadow",
        .InterfaceId = abi::RuntimeModuleInterfaceId,
        .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
        .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
        .WatchSource = false,
        .ManifestPath = manifest,
    });
    Require(static_cast<bool>(loaded),
            loaded ? "Could not load the external Launcher."
                   : "Could not load the external Launcher: " +
                         std::string(loaded.GetError().Code()) + " " +
                         std::string(loaded.GetError().Message()));
    const auto module = loaded.Value();
    {
        const auto definition = modules.AcquireDefinition(module);
        Require(definition &&
                    definition.Value().Descriptor().Launchers.size() == 1 &&
                    definition.Value().Descriptor().Controls.size() == 1,
                "The external Launcher descriptor lost its explicit pairing.");
    }

    RuntimeChangeCoordinator changes(modules, worlds, scheduler);
    auto install = changes.Install(world.Value(), module);
    Require(static_cast<bool>(install),
            install ? "Could not request external Launcher install."
                    : "Could not request external Launcher install: " +
                          std::string(install.GetError().Code()));
    const auto installed = Drive(
        changes, scheduler, install.Value(), RuntimeChangeState::Published);
    const auto installedSnapshot = worlds.DiagnosticSnapshot();
    Require(installed.State == RuntimeChangeState::Published &&
                installedSnapshot.LauncherInstanceCount == 1 &&
                installedSnapshot.LauncherBindings.size() == 1 &&
                scheduler.Run(1),
            "The external Launcher did not publish one instance and Binding.");

    auto retainedOldPlan = worlds.BuildRuntimePlanSnapshot();
    Require(static_cast<bool>(retainedOldPlan),
            "Could not retain the external Launcher v1 plan.");
    dsoBarrier.Arm("launcher", 1);
    dsoBarrier.Arm("launcher-control", 1);
    Require(dsoBarrier.Wait("callback-returned", "launcher", 1) &&
                dsoBarrier.Wait(
                    "callback-returned", "launcher-control", 1),
            "The external Launcher workers did not reach their DSO barriers: launcher_events=" +
                std::to_string(events.Count(
                    "test.external_runtime_extension.launcher_concurrent")) +
                ", control_events=" +
                std::to_string(events.Count(
                    "test.external_runtime_extension.launcher_control_concurrent")));

    CopyModule(second, source);
    auto reload = changes.RequestReload(module);
    Require(static_cast<bool>(reload),
            reload ? "Could not request external Launcher reload."
                   : "Could not request external Launcher reload: " +
                         std::string(reload.GetError().Code()));
    std::atomic<bool> reloadCompleted{false};
    std::atomic<bool> launcherJoinBlocked{false};
    std::atomic<bool> controlJoinBlocked{false};
    std::jthread launcherObserver([&] {
        if (dsoBarrier.Wait("destroy-entered", "launcher", 1)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
            launcherJoinBlocked.store(
                !reloadCompleted.load(std::memory_order_acquire),
                std::memory_order_release);
        }
        dsoBarrier.Release("launcher", 1);
    });
    std::jthread controlObserver([&] {
        if (dsoBarrier.Wait("destroy-entered", "launcher-control", 1)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
            controlJoinBlocked.store(
                !reloadCompleted.load(std::memory_order_acquire),
                std::memory_order_release);
        }
        dsoBarrier.Release("launcher-control", 1);
    });
    const auto reloaded = Drive(
        changes, scheduler, reload.Value(), RuntimeChangeState::Published);
    reloadCompleted.store(true, std::memory_order_release);
    launcherObserver.join();
    controlObserver.join();
    const auto reloadedSnapshot = worlds.DiagnosticSnapshot();
    Require(reloaded.State == RuntimeChangeState::Published &&
                launcherJoinBlocked.load(std::memory_order_acquire) &&
                controlJoinBlocked.load(std::memory_order_acquire) &&
                reloadedSnapshot.LauncherInstanceCount == 1 &&
                reloadedSnapshot.LauncherBindings.size() == 1 &&
                reloadedSnapshot.LauncherBindings.front().View.Owner ==
                    ModuleGenerationOwner{module, 2} &&
                CountRegularFiles(directory.Path / "shadow") == 2,
            "Launcher reload did not atomically replace the Binding or wait for both DSO objects.");

    retainedOldPlan = decltype(retainedOldPlan)::Failure(
        "released", "released");
    changes.PrepareControlThread();
    Require(CountRegularFiles(directory.Path / "shadow") == 1,
            "The retired Launcher DSO survived after its last plan lifetime.");

    auto uninstall = changes.Uninstall(world.Value(), module);
    Require(static_cast<bool>(uninstall),
            "Could not request external Launcher uninstall.");
    const auto uninstalled = Drive(
        changes, scheduler, uninstall.Value(), RuntimeChangeState::Published);
    const auto uninstalledSnapshot = worlds.DiagnosticSnapshot();
    Require(uninstalled.State == RuntimeChangeState::Published &&
                uninstalledSnapshot.LauncherInstanceCount == 0 &&
                uninstalledSnapshot.LauncherBindings.empty(),
            "External Launcher uninstall retained its instance or Binding.");

    auto unload = changes.RequestUnload(module);
    Require(static_cast<bool>(unload),
            "Could not request external Launcher unload.");
    const auto unloaded = Drive(
        changes, scheduler, unload.Value(), RuntimeChangeState::Published);
    changes.PrepareControlThread();
    Require(unloaded.State == RuntimeChangeState::Published &&
                CountRegularFiles(directory.Path / "shadow") == 0,
            "External Launcher unload retained its shadow DSO.");
}

RuntimeChangeStatus Drive(
    RuntimeChangeCoordinator& changes,
    Scheduler& scheduler,
    RuntimeChangeTicket ticket,
    RuntimeChangeState target) {
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(5);
    RuntimeChangeStatus status;
    while (std::chrono::steady_clock::now() < deadline) {
        changes.PrepareControlThread();
        status = changes.Query(ticket);
        if (status.State == target || status.State == RuntimeChangeState::Failed) {
            return status;
        }
        if (status.State == RuntimeChangeState::Queued) {
            auto run = scheduler.Run(1);
            Require(static_cast<bool>(run), "Scheduler rejected the extension publication.");
            static_cast<void>(changes.CompletePublicationsAtEpochBoundary());
            status = changes.Query(ticket);
            if (status.State == target || status.State == RuntimeChangeState::Published) {
                changes.PrepareControlThread();
                return status;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return changes.Query(ticket);
}

ExecutionBuildStatus WaitForBuild(
    Scheduler& scheduler,
    ExecutionBuildTicket ticket) {
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < deadline) {
        const auto status = scheduler.QueryBuild(ticket);
        if (status.State != ExecutionBuildState::Pending) return status;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return scheduler.QueryBuild(ticket);
}

void TestExternalLifecycle(
    const std::filesystem::path& first,
    const std::filesystem::path& second) {
    const auto serial = std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    ScopedDirectory directory(
        std::filesystem::temp_directory_path() /
        ("tye-external-runtime-extension-" + serial));
    const auto source = directory.Path / ("extension" + first.extension().string());
    const auto manifest = directory.Path / "module.json";
    CopyModule(first, source);
    WriteManifest(manifest, source.filename().string());

    EventLog events;
    ResourceManager resources(events, tye::test::ExplicitResourceBudget());
    ModuleManager modules(events, test::ExplicitResourceBudget());
    modules.BindResourceManager(resources);
    WorldManager worlds(events);
    auto capabilityContext =
        worlds.GetStaticSystemHost().ProvideContext(modules.Capabilities());
    Require(
        static_cast<bool>(capabilityContext),
        "Could not provide the extension capability context.");
    auto world = worlds.CreateWorld(
        "ExternalExtensionWorld",
        ValidationMode::Safe,
        WorldModuleMode::Manual);
    Require(static_cast<bool>(world), "Could not create the extension World.");
    Executor executor;
    Scheduler scheduler(executor, events);
    int boundaryContext = 0;
    Require(scheduler.RegisterRootSystemHost(worlds.GetStaticSystemHost()) &&
                scheduler.RegisterScopeProvider(worlds.ScopeProvider()),
            "Could not connect the external extension Scheduler.");
    Require(static_cast<bool>(scheduler.SetEpochBoundaryHandler(
                SchedulerEpochBoundaryHandler{
                    &boundaryContext,
                    [](void*) noexcept {},
                    [](void*) noexcept {},
                    {},
                    [](void*) noexcept { return true; },
                })),
            "Could not install the extension boundary policy.");
    Require(static_cast<bool>(scheduler.Prepare()),
            "Could not prepare the initial empty execution graph.");

    DsoSilenceBarrier dsoBarrier(directory.Path / "dso-barrier");

    auto loaded = modules.LoadDefinitions(ModuleLoadRequest{
        .ShadowDirectory = directory.Path / "shadow",
        .InterfaceId = abi::RuntimeModuleInterfaceId,
        .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
        .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
        .WatchSource = false,
        .ManifestPath = manifest,
    });
    Require(static_cast<bool>(loaded), "Could not load the external extension.");
    const auto module = loaded.Value();
    {
        const auto definition = modules.AcquireDefinition(module);
        Require(definition && definition.Value().Descriptor().Controls.size() == 1,
                "The external extension did not export its Control descriptor.");
    }

    RuntimeChangeCoordinator changes(modules, worlds, scheduler);
    auto install = changes.Install(world.Value(), module);
    Require(static_cast<bool>(install),
            install ? "" : "Could not stage external extension installation: " +
                std::string(install.GetError().Code()) + " " + std::string(install.GetError().Message()));
    auto installed = Drive(
        changes, scheduler, install.Value(), RuntimeChangeState::Published);
    Require(installed.State == RuntimeChangeState::Published,
            "The external extension was not installed at an Epoch boundary.");
    auto executedInstall = scheduler.Run(1);
    Require(static_cast<bool>(executedInstall),
            "The Scheduler could not execute the installed extension command.");
    auto capability = modules.AcquireCapability<RuntimeExtensionApi>();
    Require(capability && capability.Value()->Value == 1 &&
                capability.Value()->Runs > 0,
            "The v1 extension Capability was not published or its Command did not execute.");

    capability = decltype(capability)::Failure("released", "released");
    auto retainedOldPlan = worlds.BuildRuntimePlanSnapshot();
    Require(static_cast<bool>(retainedOldPlan),
            "Could not retain the old generation runtime plan.");

    auto reservedPlan = worlds.BuildRuntimePlanSnapshot();
    Require(static_cast<bool>(reservedPlan),
            "Could not build the publication reservation probe plan.");
    auto reservedBuild = scheduler.SubmitPlan(reservedPlan.Value());
    Require(reservedBuild &&
                WaitForBuild(scheduler, reservedBuild.Value()).State ==
                    ExecutionBuildState::Ready,
            "Could not compile the publication reservation probe.");
    reservedPlan = decltype(reservedPlan)::Failure("released", "released");
    auto publicationReservation =
        scheduler.ReservePublication(reservedBuild.Value());
    Require(static_cast<bool>(publicationReservation),
            "Could not reserve the Scheduler publication slot.");
    dsoBarrier.Arm("object", 1);
    dsoBarrier.Arm("module", 1);
    Require(dsoBarrier.Wait("callback-returned", "object", 1) &&
                dsoBarrier.Wait("callback-returned", "module", 1),
            "The ABI 13 v1 workers did not pause after returning from Emit.");

    CopyModule(second, source);
    static_cast<void>(::setenv(
        "TYE_TEST_RUNTIME_CHANGE_ALLOCATION_FAILURE", "reload", 1));
    auto allocationFailedReload = changes.RequestReload(module);
    static_cast<void>(::unsetenv(
        "TYE_TEST_RUNTIME_CHANGE_ALLOCATION_FAILURE"));
    Require(!allocationFailedReload &&
                allocationFailedReload.GetError().Code() ==
                    "runtime.change_allocation_failed" &&
                !modules.HasPendingReload(module) &&
                static_cast<bool>(modules.AcquireGeneration(module)),
            "Reload PendingChange allocation failure left a half transaction.");
    {
        auto abandonedReload = modules.PrepareReload(module);
        Require(static_cast<bool>(abandonedReload),
                "Could not prepare the reload RAII probe.");
    }
    Require(!modules.HasPendingReload(module) &&
                static_cast<bool>(modules.AcquireGeneration(module)),
            "Destroying a prepared reload candidate did not restore the module.");

    auto reload = changes.RequestReload(module);
    Require(static_cast<bool>(reload), "Could not request external extension reload.");
    const auto reservationDeadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(5);
    RuntimeChangeStatus reservationBlocked;
    do {
        changes.PrepareControlThread();
        reservationBlocked = changes.Query(reload.Value());
        if (reservationBlocked.State == RuntimeChangeState::ReadyToPublish ||
            reservationBlocked.State == RuntimeChangeState::Failed) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (std::chrono::steady_clock::now() < reservationDeadline);
    Require(reservationBlocked.State == RuntimeChangeState::ReadyToPublish &&
                static_cast<bool>(modules.AcquireGeneration(module)),
            "A busy publication slot preflighted or drained the reload module.");
    publicationReservation.Value().Cancel();
    scheduler.CancelBuild(reservedBuild.Value());

    auto retained = modules.AcquireCapability<RuntimeExtensionApi>();
    Require(static_cast<bool>(retained), "Could not retain the old extension generation.");
    auto waiting = changes.Poll(reload.Value());
    Require(waiting.State == RuntimeChangeState::ReadyToPublish ||
                waiting.State == RuntimeChangeState::Queued ||
                waiting.State == RuntimeChangeState::Compiling ||
                waiting.State == RuntimeChangeState::WaitingToCompile,
            "The reload did not enter a preparatory state.");
    std::atomic<bool> reloadCompleted{false};
    std::atomic<bool> objectReloadBlocked{false};
    std::jthread reloadObserver([&] {
        if (dsoBarrier.Wait("destroy-entered", "object", 1)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
            objectReloadBlocked.store(
                !reloadCompleted.load(std::memory_order_acquire),
                std::memory_order_release);
        }
        dsoBarrier.Release("object", 1);
    });
    auto reloaded = Drive(
        changes, scheduler, reload.Value(), RuntimeChangeState::Published);
    reloadCompleted.store(true, std::memory_order_release);
    reloadObserver.join();
    Require(objectReloadBlocked.load(std::memory_order_acquire),
            "Object retirement did not join a worker still executing DSO code.");
    if (reloaded.State != RuntimeChangeState::Published) {
        throw std::runtime_error(
            "The external extension reload did not publish: " +
            (reloaded.Failure ? std::string(reloaded.Failure->Code()) : "state=" +
                 std::to_string(static_cast<int>(reloaded.State))));
    }
    const auto retainedGeneration = modules.SnapshotResidentGenerations(module);
    const auto retainedState =
        retainedGeneration.empty()
            ? -1
            : static_cast<int>(retainedGeneration.front().State);
    const auto retainedExternalLeases =
        retainedGeneration.empty()
            ? std::numeric_limits<std::size_t>::max()
            : retainedGeneration.front().ExternalLeases;
    const auto retainedStrongReferences =
        retainedGeneration.empty()
            ? std::numeric_limits<std::size_t>::max()
            : retainedGeneration.front().StrongReferences;
    const auto retainedShadowFiles =
        CountRegularFiles(directory.Path / "shadow");
    const auto moduleDestroyEntered =
        dsoBarrier.IsSignaled("destroy-entered", "module", 1);
    Require(retained.Value()->Value == 1 &&
                retainedGeneration.size() == 2 &&
                retainedGeneration.front().State ==
                    ModuleGenerationResidenceState::Retiring &&
                retainedGeneration.front().ExternalLeases == 1 &&
                retainedGeneration.front().StrongReferences > 2 &&
                retainedShadowFiles == 2 && !moduleDestroyEntered,
            "Logical publication did not preserve the old DSO behind its external lease and internal command credentials: value=" +
                std::to_string(retained.Value()->Value) +
                ", residents=" + std::to_string(retainedGeneration.size()) +
                ", state=" + std::to_string(retainedState) +
                ", external=" + std::to_string(retainedExternalLeases) +
                ", strong=" + std::to_string(retainedStrongReferences) +
                ", shadows=" + std::to_string(retainedShadowFiles) +
                ", destroy-entered=" +
                std::to_string(static_cast<int>(moduleDestroyEntered)) + ".");

    retained = decltype(retained)::Failure("released", "released");
    changes.PrepareControlThread();
    const auto commandRetainedGeneration =
        modules.SnapshotResidentGenerations(module);
    Require(commandRetainedGeneration.size() == 2 &&
                commandRetainedGeneration.front().ExternalLeases == 0 &&
                commandRetainedGeneration.front().StrongReferences > 2 &&
                CountRegularFiles(directory.Path / "shadow") == 2 &&
                !dsoBarrier.IsSignaled("destroy-entered", "module", 1),
            "Internal command credentials either counted as external leases or failed to retain the old execution plan.");

    std::atomic<bool> moduleDrainCompleted{false};
    std::atomic<bool> moduleReloadBlocked{false};
    std::jthread moduleReloadObserver([&] {
        if (dsoBarrier.Wait("destroy-entered", "module", 1)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
            moduleReloadBlocked.store(
                !moduleDrainCompleted.load(std::memory_order_acquire) &&
                    CountRegularFiles(directory.Path / "shadow") == 2,
                std::memory_order_release);
        }
        dsoBarrier.Release("module", 1);
    });
    retainedOldPlan = decltype(retainedOldPlan)::Failure(
        "released", "released");
    changes.PrepareControlThread();
    moduleDrainCompleted.store(true, std::memory_order_release);
    moduleReloadObserver.join();
    const auto finalResidents = modules.SnapshotResidentGenerations(module);
    const auto finalShadowFiles = CountRegularFiles(directory.Path / "shadow");
    Require(
        moduleReloadBlocked.load(std::memory_order_acquire) &&
            finalResidents.size() == 1 && finalShadowFiles == 1,
        "The final old-plan release did not join and retire the old DSO exactly once: blocked=" +
            std::to_string(
                moduleReloadBlocked.load(std::memory_order_acquire)) +
            ", residents=" + std::to_string(finalResidents.size()) +
            ", old_leases=" +
            std::to_string(
                finalResidents.size() > 1
                    ? finalResidents.front().ExternalLeases
                    : 0) +
            ", destroy_entered=" +
            std::to_string(dsoBarrier.IsSignaled(
                "destroy-entered", "module", 1)) +
            ", shadow_files=" + std::to_string(finalShadowFiles));

    auto executedReload = scheduler.Run(1);
    Require(static_cast<bool>(executedReload),
            "The Scheduler could not execute the reloaded extension command.");
    capability = modules.AcquireCapability<RuntimeExtensionApi>();
    Require(capability && capability.Value()->Value == 2 &&
                capability.Value()->Runs > 0,
            "The v2 extension Capability was not visible or its Command did not execute after reload.");
    capability = modules.AcquireCapability<RuntimeExtensionApi>();
    Require(capability && capability.Value()->Value == 2,
            "The v2 extension capability could not be reacquired.");

    capability = decltype(capability)::Failure("released", "released");
    dsoBarrier.Arm("object", 2);
    Require(dsoBarrier.Wait("callback-returned", "object", 2),
            "The ABI 13 v2 object worker did not pause after Emit.");
    auto uninstall = changes.Uninstall(world.Value(), module);
    Require(static_cast<bool>(uninstall), "Could not stage extension uninstall.");
    std::atomic<bool> uninstallCompleted{false};
    std::atomic<bool> objectUninstallBlocked{false};
    std::jthread uninstallObserver([&] {
        if (dsoBarrier.Wait("destroy-entered", "object", 2)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
            objectUninstallBlocked.store(
                !uninstallCompleted.load(std::memory_order_acquire),
                std::memory_order_release);
        }
        dsoBarrier.Release("object", 2);
    });
    auto uninstalled = Drive(
        changes, scheduler, uninstall.Value(), RuntimeChangeState::Published);
    uninstallCompleted.store(true, std::memory_order_release);
    uninstallObserver.join();
    Require(objectUninstallBlocked.load(std::memory_order_acquire),
            "World object Destroy did not join its diagnostic worker.");
    Require(uninstalled.State == RuntimeChangeState::Published,
            "The extension uninstall did not publish.");

    auto lease = modules.AcquireGeneration(module);
    Require(static_cast<bool>(lease), "Could not acquire an extension generation lease.");
    auto blocked = changes.RequestUnload(module);
    Require(!blocked && blocked.GetError().Code() == "module.generation_busy",
            "Unload did not reject an active extension generation lease.");
    lease = decltype(lease)::Failure("released", "released");
    {
        auto abandonedUnload = modules.PrepareUnload(module);
        Require(static_cast<bool>(abandonedUnload),
                "Could not prepare the unload RAII probe.");
    }
    Require(static_cast<bool>(modules.AcquireGeneration(module)),
            "Destroying a prepared unload candidate did not reopen leases.");
    static_cast<void>(::setenv(
        "TYE_TEST_RUNTIME_CHANGE_ALLOCATION_FAILURE", "unload", 1));
    auto allocationFailedUnload = changes.RequestUnload(module);
    static_cast<void>(::unsetenv(
        "TYE_TEST_RUNTIME_CHANGE_ALLOCATION_FAILURE"));
    Require(!allocationFailedUnload &&
                allocationFailedUnload.GetError().Code() ==
                    "runtime.change_allocation_failed" &&
                static_cast<bool>(modules.AcquireGeneration(module)),
            "Unload PendingChange allocation failure left a draining module.");
    dsoBarrier.Arm("module", 2);
    Require(dsoBarrier.Wait("callback-returned", "module", 2),
            "The ABI 13 v2 module worker did not pause after Emit.");
    auto unload = changes.RequestUnload(module);
    Require(static_cast<bool>(unload), "Could not request final extension unload.");
    const auto unloadEventsBefore = events.Count("module.module_unloaded");
    const auto countShadowFiles = [&] {
        return CountRegularFiles(directory.Path / "shadow");
    };
    changes.PrepareControlThread();
    auto tokenDriftWorld = worlds.CreateWorld(
        "Unload token drift", ValidationMode::Debug);
    Require(static_cast<bool>(tokenDriftWorld),
            "Could not create a World revision drift probe.");
    Require(changes.ValidateReadyAtEpochBoundary() &&
                changes.CompletePublicationsAtEpochBoundary() == 0,
            "A World revision change did not defer the stale unload claim.");
    Require(modules.IsLoaded(module),
            "Token invalidation committed unload before the boundary claim.");
    changes.PrepareControlThread();
    Require(changes.ValidateReadyAtEpochBoundary() &&
                changes.CompletePublicationsAtEpochBoundary() == 1 &&
                !modules.IsLoaded(module) &&
                events.Count("module.module_unloaded") == unloadEventsBefore &&
                countShadowFiles() != 0,
            "The extension did not unload after its lease was released.");
    std::atomic<bool> unloadDrainCompleted{false};
    std::atomic<bool> moduleUnloadBlocked{false};
    std::jthread unloadObserver([&] {
        if (dsoBarrier.Wait("destroy-entered", "module", 2)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
            moduleUnloadBlocked.store(
                !unloadDrainCompleted.load(std::memory_order_acquire) &&
                    countShadowFiles() != 0,
                std::memory_order_release);
        }
        dsoBarrier.Release("module", 2);
    });
    changes.PrepareControlThread();
    unloadDrainCompleted.store(true, std::memory_order_release);
    unloadObserver.join();
    Require(moduleUnloadBlocked.load(std::memory_order_acquire),
            "Unload removed a shadow library before module-thread join completed.");
    if (events.Count("module.module_unloaded") != unloadEventsBefore + 1 ||
        countShadowFiles() != 0) {
        std::string remaining;
        for (const auto& entry :
             std::filesystem::directory_iterator(directory.Path / "shadow")) {
            if (entry.is_regular_file()) {
                if (!remaining.empty()) remaining += ", ";
                remaining += entry.path().filename().string();
            }
        }
        throw std::runtime_error(
            "Module retirement drain left shadow files: " + remaining);
    }
    static_cast<void>(worlds.RequestPause(
        tokenDriftWorld.Value(), "test.cleanup", "Test cleanup."));
    worlds.FinalizePauses();
    static_cast<void>(
        DestroyWorldCandidateForTest(worlds, tokenDriftWorld.Value()));
    static_cast<void>(DestroyWorldCandidateForTest(worlds, world.Value()));

    const auto diagnostics = events.Reader().Snapshot();
    bool observedConstruct = false;
    bool observedQuiesce = false;
    bool observedDestroy = false;
    for (const auto& event : diagnostics.Events) {
        if (event.Code ==
            "test.external_runtime_extension.constructed") {
            observedConstruct = true;
            Require(event.Producer.Origin == DiagnosticOrigin::Module &&
                        event.Producer.Module.IsValid() &&
                        event.Producer.World.IsValid(),
                    "The external module forged or lost its producer identity.");
        }
        if (event.Code ==
            "test.external_runtime_extension.quiesced") {
            observedQuiesce = true;
            Require(event.Producer.Origin == DiagnosticOrigin::Module &&
                        event.Phase == DiagnosticPhase::Quiesce,
                    "Quiesce diagnostics lost their host-generated phase.");
        }
        if (event.Code ==
            "test.external_runtime_extension.destroyed") {
            observedDestroy = true;
            Require(event.Producer.Origin == DiagnosticOrigin::Module &&
                        event.Phase == DiagnosticPhase::Destroy,
                    "Destructor diagnostics were not accepted before bridge closure.");
        }
    }
    Require(observedConstruct && observedQuiesce && observedDestroy,
            "The ABI 13 external module did not submit lifecycle diagnostics.");
}

void TestCapabilityContractRejection(const std::filesystem::path& bad) {
    const auto serial = std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    ScopedDirectory directory(
        std::filesystem::temp_directory_path() /
        ("tye-external-runtime-extension-bad-" + serial));
    const auto source = directory.Path / ("extension" + bad.extension().string());
    const auto manifest = directory.Path / "module.json";
    CopyModule(bad, source);
    WriteManifest(manifest, source.filename().string());

    EventLog events;
    ResourceManager resources(events, tye::test::ExplicitResourceBudget());
    ModuleManager modules(events, test::ExplicitResourceBudget());
    modules.BindResourceManager(resources);
    auto loaded = modules.LoadDefinitions(ModuleLoadRequest{
        .ShadowDirectory = directory.Path / "shadow",
        .InterfaceId = abi::RuntimeModuleInterfaceId,
        .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
        .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
        .WatchSource = false,
        .ManifestPath = manifest,
    });
    Require(static_cast<bool>(loaded), "The bad capability fixture did not load.");
    auto capability = modules.AcquireCapability<RuntimeExtensionApi>();
    Require(!capability &&
                capability.GetError().Code() == "module.capability_contract_mismatch",
            "An incompatible external capability contract was accepted.");
    Require(static_cast<bool>(modules.UnloadAtEpochBoundary(loaded.Value())),
            "The bad capability fixture did not unload.");
}

}  // namespace

int main(int argc, char** argv) {
    try {
        Require(
            argc == 6,
            "Usage: runtime_extension_tests <v1> <v2> <bad> <launcher-v1> <launcher-v2>");
        TestExternalLifecycle(argv[1], argv[2]);
        TestCapabilityContractRejection(argv[3]);
        TestExternalLauncherLifecycle(argv[4], argv[5]);
        return 0;
    } catch (const std::exception& exception) {
        return (std::fprintf(stderr, "%s\n", exception.what()), 1);
    }
}
