// Preserve the pre-F3 native Scene and CoreFatal checks, including an
// independent attempt to bind a host-owned payload from another module.
#include "ModuleProtocolTestHost.hpp"
#include "TestHostInterfaceSupport.hpp"
#include <ModuleManager/include/coreOnly/tye/module/ModuleManifestLoader.hpp>
#include "ExplicitResourceTestBudget.hpp"
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <common/include/coreOnly/tye/common/EventLog.hpp>
#include <Executor/include/coreOnly/tye/executor/Executor.hpp>
#include <ModuleManager/include/coreOnly/tye/module/AsyncCapabilityPolicy.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeControl.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/Scheduler.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldManager.hpp>
#include <Ecs/include/Interface/tye/ecs/EcsApi.hpp>
#include <Foundation/include/Interface/tye/foundation/FoundationApi.hpp>
#include <Gameplay/include/Interface/tye/gameplay/GameplayApi.hpp>
#include <AppKitLauncher/include/Interface/tye/launcher/AppKitLauncherApi.hpp>
#include <ModuleManager/include/Interface/tye/module/RuntimeModuleApi.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleDescriptorBuilder.hpp>

namespace {

using namespace tye;

void Require(bool condition, std::string_view message) {
    if (!condition) {
        std::cerr << "Legacy Scene assertion failed: " << message << std::endl;
        throw std::runtime_error(std::string(message));
    }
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

void Write(const std::filesystem::path& path, std::string_view value) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output) throw std::runtime_error("Could not write stage-nine input.");
    output << value;
}

void Copy(
    const std::filesystem::path& source,
    const std::filesystem::path& destination) {
    std::filesystem::create_directories(destination.parent_path());
    std::error_code error;
    std::filesystem::copy_file(
        source,
        destination,
        std::filesystem::copy_options::overwrite_existing,
        error);
    Require(!error, "Could not copy stage-nine binary: " + error.message());
    if (std::filesystem::exists(source.string() + ".manifest.json"))
        std::filesystem::copy_file(source.string() + ".manifest.json", destination.string() + ".manifest.json",
            std::filesystem::copy_options::overwrite_existing);
}

std::size_t CountShadowFiles(
    const std::filesystem::path& root,
    std::string_view prefix) {
    std::error_code error;
    if (!std::filesystem::exists(root, error)) return 0;
    std::size_t count = 0;
    for (std::filesystem::recursive_directory_iterator iterator(root, error),
         end;
         !error && iterator != end;
         iterator.increment(error)) {
        if (iterator->is_regular_file(error) &&
            iterator->path().filename().string().starts_with(prefix)) {
            ++count;
        }
    }
    return count;
}

std::uint64_t Summary(std::initializer_list<std::uint64_t> values) {
    std::uint64_t hash = 1469598103934665603ull;
    for (const auto value : values) {
        hash ^= value;
        hash *= 1099511628211ull;
    }
    return hash;
}

std::string Hex(std::uint64_t value) {
    std::ostringstream stream;
    stream << std::hex << std::setw(16) << std::setfill('0') << value;
    return stream.str();
}

enum class RealModuleKind {
    Foundation,
    Ecs,
    Gameplay,
    Launcher,
    Fault,
};

std::string Contracts(
    RealModuleKind kind,
    abi::RuntimeContractSummary* summary = nullptr) {
    if (kind == RealModuleKind::Foundation) {
        const auto hash = Summary({
                   real::FoundationControlApi::TyeControlType,
                   static_cast<std::uint8_t>(abi::ObjectScope::Static),
                   abi::ControlAccessRead,
                   real::FoundationControlApi::TyeInterfaceVersion,
                   sizeof(real::FoundationControlApi),
                   real::FoundationControlApi::TyeContractHash});
        if (summary != nullptr) {
            summary->ExportedControlCount = 1;
            summary->ExportedControlHash = hash;
        }
        return "[{\"kind\":\"exported_control\",\"count\":1,\"hash\":\"" +
               Hex(hash) + "\"}]";
    }
    if (kind == RealModuleKind::Ecs) {
        const auto hash = Summary({
                   real::EcsControlApi::TyeControlType,
                   static_cast<std::uint8_t>(abi::ObjectScope::World),
                   abi::ControlAccessRead | abi::ControlAccessWrite,
                   real::EcsControlApi::TyeInterfaceVersion,
                   sizeof(real::EcsControlApi),
                   real::EcsControlApi::TyeContractHash});
        if (summary != nullptr) {
            summary->ExportedControlCount = 1;
            summary->ExportedControlHash = hash;
        }
        return "[{\"kind\":\"exported_control\",\"count\":1,\"hash\":\"" +
               Hex(hash) + "\"}]";
    }
    if (kind == RealModuleKind::Gameplay) {
        const auto required = Summary({
            real::PlatformEventPortType,
            MakeTypeId("tye.real.gameplay.control"),
            static_cast<std::uint8_t>(abi::ObjectScope::Static),
            static_cast<std::uint8_t>(abi::LauncherBindingPolicy::Required),
            real::PlatformEventContractVersion,
            real::PlatformEventFormatVersion,
            real::PlatformEventContractHash,
            real::PlatformEventFormatHash});
        if (summary != nullptr) {
            summary->RequiredHostPortCount = 1;
            summary->RequiredHostPortHash = required;
        }
        return "[{\"kind\":\"required_host_port\",\"count\":1,\"hash\":\"" +
               Hex(required) + "\"}]";
    }
    if (kind == RealModuleKind::Launcher) {
        const auto provided = Summary({
            real::PlatformEventPortType,
            real::AppKitLauncherType,
            static_cast<std::uint8_t>(abi::ObjectScope::Static),
            static_cast<std::uint8_t>(abi::HostPortMultiplicity::Multiple),
            real::PlatformEventContractVersion,
            real::PlatformEventFormatVersion,
            real::PlatformEventContractHash,
            real::PlatformEventFormatHash,
            real::MirrorPlatformEventPortType,
            real::AppKitMirrorLauncherType,
            static_cast<std::uint8_t>(abi::ObjectScope::Static),
            static_cast<std::uint8_t>(abi::HostPortMultiplicity::Multiple),
            real::PlatformEventContractVersion,
            real::PlatformEventFormatVersion,
            real::PlatformEventContractHash,
            real::PlatformEventFormatHash});
        const auto required = Summary({
            real::PlatformEventPortType,
            real::AppKitLauncherControlType,
            static_cast<std::uint8_t>(abi::ObjectScope::Static),
            static_cast<std::uint8_t>(abi::LauncherBindingPolicy::Required),
            real::PlatformEventContractVersion,
            real::PlatformEventFormatVersion,
            real::PlatformEventContractHash,
            real::PlatformEventFormatHash,
            real::MirrorPlatformEventPortType,
            real::AppKitMirrorLauncherControlType,
            static_cast<std::uint8_t>(abi::ObjectScope::Static),
            static_cast<std::uint8_t>(abi::LauncherBindingPolicy::Optional),
            real::PlatformEventContractVersion,
            real::PlatformEventFormatVersion,
            real::PlatformEventContractHash,
            real::PlatformEventFormatHash});
        const auto pairing = Summary({
            real::AppKitLauncherType,
            real::AppKitLauncherControlType,
            1,
            1,
            0xe86157c39d2704bfull,
            0x78fd6944d154052bull,
            real::PlatformEventPortType,
            static_cast<std::uint8_t>(abi::LauncherExecutionKind::InProcess),
            static_cast<std::uint8_t>(abi::LauncherActivation::AlwaysActive),
            real::AppKitMirrorLauncherType,
            real::AppKitMirrorLauncherControlType,
            1,
            1,
            0xa0799b24939fe393ull,
            0xb6e06dc8e564fba9ull,
            real::MirrorPlatformEventPortType,
            static_cast<std::uint8_t>(abi::LauncherExecutionKind::InProcess),
            static_cast<std::uint8_t>(abi::LauncherActivation::OnDemand)});
        if (summary != nullptr) {
            summary->ExportedHostPortCount = 2;
            summary->ExportedHostPortHash = provided;
            summary->RequiredHostPortCount = 2;
            summary->RequiredHostPortHash = required;
            summary->LauncherPairingCount = 2;
            summary->LauncherPairingHash = pairing;
        }
        return "[{\"kind\":\"exported_host_port\",\"count\":2,\"hash\":\"" +
               Hex(provided) +
               "\"},{\"kind\":\"required_host_port\",\"count\":2,\"hash\":\"" +
               Hex(required) +
               "\"},{\"kind\":\"launcher_pairing\",\"count\":2,\"hash\":\"" +
               Hex(pairing) + "\"}]";
    }
    return "[]";
}

void WriteManifest(
    const std::filesystem::path& manifest,
    RealModuleKind moduleKind,
    std::string_view id,
    std::string_view displayName,
    std::string_view kind,
    std::string_view version,
    std::string_view binary) {
    const auto sidecar = std::filesystem::path(
        (manifest.parent_path() / std::string(binary)).string() + ".manifest.json");
    auto parsed = service::LoadModuleManifest(sidecar);
    Require(bool(parsed), "Missing or invalid build-time module manifest: " + sidecar.string());
    auto input = test::CopyManifestInput(parsed.Value());
    abi::RuntimeContractSummary expected;
    static_cast<void>(Contracts(moduleKind, &expected));
    Require(input.Contracts.ExportedSystemHash == expected.ExportedSystemHash &&
        input.Contracts.ExportedControlHash == expected.ExportedControlHash &&
        input.Contracts.ExportedHostPortHash == expected.ExportedHostPortHash &&
        input.Contracts.RequiredHostPortHash == expected.RequiredHostPortHash &&
        input.Contracts.LauncherPairingHash == expected.LauncherPairingHash,
        "Real module declaration differs from the expected public contracts");
    input.Id = id; input.Name = displayName; input.Version = version; input.Binary = binary;
    input.Kind = kind == "core" ? TYE_ABI_RUNTIME_MODULE_KIND_CORE : kind == "launcher" ? TYE_ABI_RUNTIME_MODULE_KIND_LAUNCHER : TYE_ABI_RUNTIME_MODULE_KIND_ORDINARY;
    input.GenerationPolicy = 0;
    Write(manifest, abi::WriteModuleManifestV10(input));
}

std::filesystem::path MakeManifest(
    const std::filesystem::path& root,
    RealModuleKind moduleKind,
    std::string_view id,
    std::string_view displayName,
    std::string_view kind,
    std::string_view version,
    const std::filesystem::path& library) {
    const auto directory = root / std::string(id);
    const auto binary = directory / library.filename();
    Copy(library, binary);
    const auto manifest = directory / "module.json";
    WriteManifest(
        manifest,
        moduleKind,
        id,
        displayName,
        kind,
        version,
        binary.filename().string());
    return manifest;
}

struct Boundary final {
    RuntimeControl* Runtime = nullptr;
    void Before() noexcept {
        static_cast<void>(Runtime->CommitReadyAtEpochBoundary());
    }
    void After() noexcept {
        static_cast<void>(Runtime->CompleteAtEpochBoundary());
    }
};

Result<SchedulerRunReport> RunEpoch(
    RuntimeControl& runtime,
    Scheduler& scheduler) {
    return scheduler.Run(
        1,
        SchedulerEpochPreparationHook{
            &runtime,
            [](void* context) noexcept {
                return static_cast<RuntimeControl*>(context)
                           ->PrepareForEpoch()
                           .ErrorCode == 0;
            }});
}

bool HasResident(
    const ModuleManager& modules,
    ModuleHandle module,
    ModuleGenerationOwner owner,
    ModuleGenerationResidenceState state) {
    const auto residents = modules.SnapshotResidentGenerations(module);
    return std::any_of(
        residents.begin(), residents.end(), [&](const auto& resident) {
            return resident.Owner == owner && resident.State == state;
        });
}

RuntimeChangeStatus WaitFor(
    RuntimeControl& runtime,
    Scheduler& scheduler,
    RuntimeChangeTicket ticket) {
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(8);
    while (std::chrono::steady_clock::now() < deadline) {
        const auto run = RunEpoch(runtime, scheduler);
        if (!run &&
            run.GetError().Code() != "scheduler.boundary_publication_busy") {
            throw std::runtime_error(
                "Stage-nine Scheduler failure: " + std::string(run.GetError().Code()) +
                ": " + std::string(run.GetError().Message()));
        }
        const auto status = runtime.Query(ticket);
        if (status.State == RuntimeChangeState::Published ||
            status.State == RuntimeChangeState::Failed ||
            status.State == RuntimeChangeState::Cancelled) {
            return status;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return runtime.Query(ticket);
}

void PrepareForeignScene(ResourceManager& resources, const ResourceManagerConfig& resourceConfig,
                         const std::filesystem::path& assets, const ScopedDirectory& root,
                         const std::vector<std::filesystem::path>& input) {
    Require(static_cast<bool>(resources.Configure(resourceConfig)),
            "Could not configure real Resource plugins.");
    const auto initialResourcePrepare = resources.PrepareResourceUpdates();
    Require(static_cast<bool>(initialResourcePrepare),
            initialResourcePrepare
                ? ""
                : "Could not prepare the initial Scene Resource: " +
                      std::string(initialResourcePrepare.GetError().Code()) + " " +
                      std::string(initialResourcePrepare.GetError().Message()));
    std::size_t initialCommittedSources = 0;
    for (std::size_t attempt = 0;
         attempt < 500 && initialCommittedSources == 0;
         ++attempt) {
        initialCommittedSources +=
            resources.TryCommitResourceUpdatesAtEpochBoundary()
                .CommittedSources;
        if (initialCommittedSources == 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }
    resources.RetireCommittedResourceUpdates();
    Require(initialCommittedSources == 1,
            "The initial Scene Resource did not publish.");
    auto scene = resources.LoadManaged<real::SceneResource>(
        "Scenes/main.scene#Main");
    Require(static_cast<bool>(scene),
            scene ? "" : "Could not load real Scene Resource: " +
                               std::string(scene.GetError().Code()) + " " +
                               std::string(scene.GetError().Message()));
    const auto sceneHandle = scene.Value();
    const auto sceneLayoutV1 = resources.CaptureLayout(sceneHandle);
    Require(static_cast<bool>(sceneLayoutV1),
            "Could not capture the real Scene v1 layout identity.");
    {
        EventLog layoutEvents;
        ResourceManager layoutResources(layoutEvents);
        ResourceManagerConfig layoutConfig;
        layoutConfig.AssetRoot = assets;
        layoutConfig.CacheRoot = root.Path / "LayoutCacheV2";
        layoutConfig.DataCatalogs.push_back(ResourceDataCatalogManifest{
            "tye.real.scene.catalog", "real-scene-catalog-2", input[11]});
        layoutConfig.Importers.push_back(ResourceImporterManifest{
            "tye.real.scene.importer",
            "real-scene-importer-1",
            "1.0.0",
            input[12],
            {".scene"}});
        Require(static_cast<bool>(layoutResources.Configure(layoutConfig)),
                "Could not configure the real Scene v2 layout catalog.");
        const auto prepared = layoutResources.PrepareResourceUpdates();
        Require(static_cast<bool>(prepared),
                "Could not prepare the real Scene v2 layout source.");
        std::size_t committed = 0;
        for (std::size_t attempt = 0; attempt < 500 && committed == 0;
             ++attempt) {
            committed += layoutResources
                             .TryCommitResourceUpdatesAtEpochBoundary()
                             .CommittedSources;
            if (committed == 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        }
        layoutResources.RetireCommittedResourceUpdates();
        auto sceneV2 = layoutResources.LoadManaged<real::SceneResource>(
            "Scenes/main.scene#Main");
        Require(static_cast<bool>(sceneV2),
                "Could not load the real Scene through the v2 layout catalog.");
        const auto sceneLayoutV2 =
            layoutResources.CaptureLayout(sceneV2.Value());
        Require(sceneLayoutV2 &&
                    sceneLayoutV2.Value().SchemaVersion == 2 &&
                    sceneLayoutV1.Value().SchemaVersion == 1 &&
                    MakeResourceLayoutRevision(sceneLayoutV2.Value()) !=
                        MakeResourceLayoutRevision(sceneLayoutV1.Value()),
                "A real Resource schema/layout change did not change its publication proof identity.");
    }
    const auto sceneIndex = std::to_string(sceneHandle.Index);
    const auto sceneGeneration = std::to_string(sceneHandle.Generation);
    static_cast<void>(::setenv(
        "TYE_REAL_SCENE_INDEX", sceneIndex.c_str(), 1));
    static_cast<void>(::setenv(
        "TYE_REAL_SCENE_GENERATION", sceneGeneration.c_str(), 1));
}

int Run(const std::vector<std::filesystem::path>& input, bool foreign) {
    const auto serial = std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    ScopedDirectory root(
        std::filesystem::temp_directory_path() /
        ("tye-real-module-acceptance-" + serial));
    const auto manifestRoot = root.Path / "modules";
    const auto foundationManifest = MakeManifest(
        manifestRoot,
        RealModuleKind::Foundation,
        "tye.real.foundation",
        "Real Foundation",
        "core",
        "1.0.0",
        input[0]);
    const auto launcherManifest = MakeManifest(
        manifestRoot,
        RealModuleKind::Launcher,
        "tye.real.appkit_launcher",
        "Real AppKit Launcher",
        "launcher",
        "1.0.0",
        input[2]);
    const auto ecsManifest = MakeManifest(
        manifestRoot,
        RealModuleKind::Ecs,
        "tye.real.ecs",
        "Real ECS",
        "ordinary",
        "1.0.0",
        input[4]);
    const auto gameplayManifest = MakeManifest(
        manifestRoot,
        RealModuleKind::Gameplay,
        "tye.real.gameplay",
        "Real Gameplay",
        "ordinary",
        "1.0.0",
        input[6]);
    const auto faultManifest = MakeManifest(
        manifestRoot,
        RealModuleKind::Fault,
        "tye.real.fault",
        "Real Fault Module",
        "ordinary",
        "1.0.0",
        input[8]);

    const auto assets = root.Path / "Assets";
    const auto cache = root.Path / "Cache";
    Write(assets / "Scenes/main.scene", "2:1");

    EventLog events;
    ResourceManager resources(events, tye::test::ExplicitResourceBudget());
    ResourceManagerConfig resourceConfig;
    resourceConfig.AssetRoot = assets;
    resourceConfig.CacheRoot = cache;
    resourceConfig.DataCatalogs.push_back(ResourceDataCatalogManifest{
        "tye.real.scene.catalog", "real-scene-catalog-1", input[10]});
    resourceConfig.Importers.push_back(ResourceImporterManifest{
        "tye.real.scene.importer",
        "real-scene-importer-1",
        "1.0.0",
        input[12],
        {".scene"}});
    if (foreign) PrepareForeignScene(resources, resourceConfig, assets, root, input);

    ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport());
    modules.BindResourceManager(resources);
    WorldManager worlds(events);
    auto budget = std::shared_ptr<BudgetLedger>(test::ExplicitResourceBudget(), [](BudgetLedger*) {});
    Require(bool(worlds.BindHostAccessRegistry(993, budget)), "Legacy Scene Host Access directory");
    Require(static_cast<bool>(
                worlds.GetStaticSystemHost().ProvideContext(
                    modules.Capabilities())),
            "Could not publish the real module Capability context.");
    Executor executor;
    Scheduler scheduler(executor, events);
    RuntimeControlConfig controlConfig;
    controlConfig.PollMilliseconds = 5;
    controlConfig.MaxPendingChanges = 32;
    controlConfig.MaxConcurrentBuilds = 4;
    RuntimeControl runtime(
        resources,
        modules,
        worlds,
        scheduler,
        events,
        controlConfig);
    const auto enqueueReload = [&](ModuleHandle module) {
        Result<RuntimeChangeTicket> ticket =
            Result<RuntimeChangeTicket>::Failure(
                "real.test.reload_not_dispatched",
                "The reload worker did not dispatch.");
        std::thread worker([&] { ticket = runtime.Reload(module); });
        worker.join();
        return ticket;
    };

    RuntimeAssemblyPlan plan;
    if (!foreign) {
        resourceConfig.Updates.Watch = true;
        resourceConfig.Updates.PollMilliseconds = 10;
        resourceConfig.Representations.push_back({StableTypeIdOf<real::SceneResource>(),
            MakeTypeId("legacy.scene.native"), MakeTypeId("legacy.scene.recipe"),
            "tye.real.scene.catalog", "tye.real.gameplay", MakeTypeId("legacy.scene.codec")});
        plan.Resources = resourceConfig;
    }
    plan.Storage.ModuleShadowRoot = root.Path / "shadow";
    plan.Modules = {
        {foundationManifest, false},
        {launcherManifest, false},
        {ecsManifest, false},
        {gameplayManifest, false},
        {faultManifest, false},
    };
    plan.StaticInstall = {"tye.real.foundation"};
    plan.Worlds = {
        {"a", "Real World A", ValidationMode::Safe,
         {"tye.real.appkit_launcher", "tye.real.ecs", "tye.real.gameplay"}, {}, true},
        {"b", "Real World B", ValidationMode::Debug,
         {"tye.real.appkit_launcher", "tye.real.ecs", "tye.real.gameplay"}, {}, true},
    };
    Require(scheduler.RegisterRootSystemHost(worlds.GetStaticSystemHost()) &&
                scheduler.RegisterScopeProvider(worlds.ScopeProvider()) &&
                worlds.BindSchedulerTopology(scheduler.TopologyCallbacks()),
            "Could not connect real module Scheduler topology.");
    auto startup = runtime.Start(plan);
    if (foreign) {
        Require(!startup && startup.GetError().Code() == "system_host.command_bind_failed" &&
                startup.GetError().Message() == "Host-owned Scene rejected at Bind",
                "Gameplay must reject the Host's foreign native payload at Bind");
        Require(bool(runtime.Stop()), "Failed native Bind did not unwind");
        worlds.UnbindSchedulerTopology(&scheduler);
        ::unsetenv("TYE_REAL_SCENE_INDEX");
        ::unsetenv("TYE_REAL_SCENE_GENERATION");
        return 0;
    }
    Require(static_cast<bool>(startup),
            startup ? "" : "Real module startup failed: " +
                                   std::string(startup.GetError().Code()) + " " +
                                   std::string(startup.GetError().Message()));
    Boundary boundary{&runtime};
    Require(static_cast<bool>(scheduler.SetEpochBoundaryHandler(
                SchedulerEpochBoundaryHandler{
                    &boundary,
                    [](void* value) noexcept {
                        static_cast<Boundary*>(value)->Before();
                    },
                    [](void* value) noexcept {
                        static_cast<Boundary*>(value)->After();
                    },
                    {},
                    [](void*) noexcept { return true; }})),
            "Could not install the real module boundary handler.");

    const auto initialRun = RunEpoch(runtime, scheduler);
    if (initialRun && initialRun.Value().CoreFatal) {
        const auto state = scheduler.Snapshot();
        std::cerr << "initial graph=" << state.GraphGeneration
                  << " publication=" << scheduler.PublicationRevision()
                  << " executed=" << initialRun.Value().Executed
                  << " failed=" << initialRun.Value().Failed << '\n';
        for (const auto& event : events.Reader().Snapshot().Events) {
            std::cerr << event.Revision << ' ' << event.Code.View() << ": " << event.Message.View()
                      << " owner=" << event.Producer.Module.Module.Index << '/'
                      << event.Producer.Module.Module.Generation << '/'
                      << event.Producer.Module.CodeGeneration;
            for (const auto& subject : event.Subjects) {
                std::cerr << " subject=" << static_cast<unsigned>(subject.Kind);
                for (const auto value : subject.Values) std::cerr << '/' << value;
            }
            std::cerr << '\n';
        }
    }
    Require(initialRun && !initialRun.Value().CoreFatal,
            initialRun ? "Real module graph reported CoreFatal."
                       : "Real module graph failed: " +
                             std::string(initialRun.GetError().Code()) + " " +
                             std::string(initialRun.GetError().Message()));
    auto gameplay = modules.AcquireCapability<real::GameplayTelemetryApi>();
    auto launcher = modules.AcquireCapability<real::LauncherTelemetryApi>();
    auto foundation = modules.AcquireCapability<real::FoundationCapabilityApi>();
    const auto coldLauncherBindings =
        worlds.DiagnosticSnapshot().LauncherBindings.size();
    Require(gameplay && launcher && foundation &&
                gameplay.Value()->Runs() >= 2 &&
                gameplay.Value()->EntitiesCreated() >= 4 &&
                gameplay.Value()->LastSceneVersion() == 1 &&
                launcher.Value()->BackendProbes() != 0 &&
                coldLauncherBindings == 4,
            "Cold-start data flow did not cross Control, Resource Lease, Host Port and Launcher boundaries: runs=" +
                std::to_string(gameplay ? gameplay.Value()->Runs() : 0) +
                ", entities=" +
                std::to_string(
                    gameplay ? gameplay.Value()->EntitiesCreated() : 0) +
                ", scene=" +
                std::to_string(
                    gameplay ? gameplay.Value()->LastSceneVersion() : 0) +
                ", probes=" +
                std::to_string(
                    launcher ? launcher.Value()->BackendProbes() : 0) +
                ", bindings=" + std::to_string(coldLauncherBindings));

    Handle<real::SceneResource> sceneHandle{};
    for (const auto& record : resources.DiagnosticSnapshot().Resources) {
        if (record.Type != StableTypeIdOf<real::SceneResource>()) continue;
        Require(!sceneHandle.IsValid(), "Worlds did not share their native Scene");
        sceneHandle = {record.Handle.Index, record.Handle.Generation};
    }
    Require(sceneHandle.IsValid(), "Missing native Scene after startup");
    const auto initialSceneRevision = resources.GetRevision(sceneHandle);
    Require(bool(initialSceneRevision), initialSceneRevision ? "" : initialSceneRevision.GetError().Message());
    Write(assets / "Scenes/main.scene", "3:2");
    resources.RequestResourceRefresh();
    bool observedSceneUpdate = false;
    for (std::size_t attempt = 0; attempt < 100 && !observedSceneUpdate;
         ++attempt) {
        const auto run = RunEpoch(runtime, scheduler);
        Require(static_cast<bool>(run), "Scene update Epoch failed.");
        const auto revision = resources.GetRevision(sceneHandle);
        observedSceneUpdate = revision && initialSceneRevision &&
                              revision.Value() > initialSceneRevision.Value() &&
                              gameplay.Value()->LastSceneVersion() == 2;
        if (!observedSceneUpdate) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }
    Require(observedSceneUpdate,
            "Same-layout Scene content publication was not observed through a Resource Lease.");
    const auto stableSceneRevision = resources.GetRevision(sceneHandle);
    Write(assets / "Scenes/main.scene", "FAIL requested importer rollback");
    resources.RequestResourceRefresh();
    for (std::size_t attempt = 0; attempt < 20; ++attempt) {
        const auto run = RunEpoch(runtime, scheduler);
        Require(static_cast<bool>(run), "Failed Scene import Epoch failed.");
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    const auto failedSceneRevision = resources.GetRevision(sceneHandle);
    Require(failedSceneRevision && stableSceneRevision &&
                failedSceneRevision.Value() == stableSceneRevision.Value() &&
                gameplay.Value()->LastSceneVersion() == 2,
            "A failed real Scene import changed the published payload or revision.");
    Write(assets / "Scenes/main.scene", "4:3");
    resources.RequestResourceRefresh();
    bool recoveredSceneUpdate = false;
    for (std::size_t attempt = 0; attempt < 100 && !recoveredSceneUpdate;
         ++attempt) {
        const auto run = RunEpoch(runtime, scheduler);
        Require(static_cast<bool>(run), "Recovered Scene update Epoch failed.");
        const auto revision = resources.GetRevision(sceneHandle);
        recoveredSceneUpdate = revision && stableSceneRevision &&
                               revision.Value() > stableSceneRevision.Value() &&
                               gameplay.Value()->LastSceneVersion() == 3;
        if (!recoveredSceneUpdate) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }
    Require(recoveredSceneUpdate,
            "A real Scene source did not recover after importer rollback.");

    const auto worldA = startup.Value().WorldsByKey.at("a");
    const auto worldB = startup.Value().WorldsByKey.at("b");
    const auto foundationModule =
        startup.Value().ModulesById.at("tye.real.foundation");
    const auto foundationOwnerV1 = modules.GetPreferredGeneration(
        foundationModule);
    const auto foundationSource = modules.GetSourceLibrary(foundationModule);
    Copy(input[1], foundationSource);
    auto foundationReload = enqueueReload(foundationModule);
    Require(static_cast<bool>(foundationReload),
            foundationReload
                ? ""
                : "Could not request the real Foundation replacement: " +
                      std::string(foundationReload.GetError().Code()) + " " +
                      std::string(foundationReload.GetError().Message()));
    const auto foundationStatus =
        WaitFor(runtime, scheduler, foundationReload.Value());
    Require(
        foundationStatus.State == RuntimeChangeState::Failed &&
            foundationStatus.Failure.has_value() &&
            modules.GetPreferredGeneration(foundationModule) ==
                foundationOwnerV1 &&
            worlds.StaticModuleBindingOwner(foundationModule) ==
                foundationOwnerV1 &&
            foundation.Value().Owner() == foundationOwnerV1,
        "A Foundation replacement with live Consumer credentials did not fail closed or preserve generation one.");

    const auto ecsModule = startup.Value().ModulesById.at("tye.real.ecs");
    const auto ecsOwnerV1 = modules.GetPreferredGeneration(ecsModule);
    const auto ecsSource = modules.GetSourceLibrary(ecsModule);
    Copy(input[5], ecsSource);
    auto ecsReload = enqueueReload(ecsModule);
    Require(static_cast<bool>(ecsReload),
            ecsReload ? "" : "Could not request the real ECS replacement: " +
                                     std::string(ecsReload.GetError().Code()) + " " +
                                     std::string(ecsReload.GetError().Message()));
    const auto ecsStatus = WaitFor(runtime, scheduler, ecsReload.Value());
    Require(
        ecsStatus.State == RuntimeChangeState::Failed &&
            ecsStatus.Failure.has_value() &&
            modules.GetPreferredGeneration(ecsModule) == ecsOwnerV1 &&
            worlds.ModuleBindingOwner(worldA, ecsModule) == ecsOwnerV1 &&
            worlds.ModuleBindingOwner(worldB, ecsModule) == ecsOwnerV1,
        "An ECS replacement with live Consumer Control credentials did not fail closed or preserve both Worlds.");

    const auto gameplayModule =
        startup.Value().ModulesById.at("tye.real.gameplay");
    const auto gameplayOwnerV1 = modules.GetPreferredGeneration(gameplayModule);
    const auto gameplaySource = modules.GetSourceLibrary(gameplayModule);
    Copy(input[7], gameplaySource);
    auto cancelledGameplayReload = runtime.Reload(gameplayModule);
    Require(cancelledGameplayReload &&
                runtime.Cancel(cancelledGameplayReload.Value()) &&
                runtime.Query(cancelledGameplayReload.Value()).State ==
                    RuntimeChangeState::Cancelled &&
                modules.GetPreferredGeneration(gameplayModule) ==
                    gameplayOwnerV1 &&
                worlds.ModuleBindingOwner(worldA, gameplayModule) ==
                    gameplayOwnerV1 &&
                worlds.ModuleBindingOwner(worldB, gameplayModule) ==
                    gameplayOwnerV1,
            "Cancelling a real Gameplay replacement changed its graph or generation pins.");

    const auto launcherModule =
        startup.Value().ModulesById.at("tye.real.appkit_launcher");
    const auto launcherSource = modules.GetSourceLibrary(launcherModule);
    Copy(input[3], launcherSource);
    auto launcherReload = runtime.Reload(launcherModule);
    Require(static_cast<bool>(launcherReload),
            launcherReload
                ? ""
                : "Could not request real Launcher replacement: " +
                      std::string(launcherReload.GetError().Code()) + " " +
                      std::string(launcherReload.GetError().Message()));
    const auto launcherStatus =
        WaitFor(runtime, scheduler, launcherReload.Value());
    Require(launcherStatus.State == RuntimeChangeState::Published,
            "Real Launcher v2 replacement did not publish: " +
                (launcherStatus.Failure ? std::string(launcherStatus.Failure->Code())
                                        : std::string{"no failure"}));
    const auto launcherOwnerV1 = ModuleGenerationOwner{
        launcherModule, launcher.Value().Owner().CodeGeneration};
    Require(HasResident(
                modules,
                launcherModule,
                launcherOwnerV1,
                ModuleGenerationResidenceState::Retiring),
            "The real Launcher v1 generation retired before its Capability lease released.");
    Require(CountShadowFiles(
                root.Path / "shadow", "tye_real_appkit_launcher.g1.") == 1,
            "The real Launcher v1 shadow DSO disappeared before its Capability lease released.");
    auto launcherV2 =
        modules.AcquireCapability<real::LauncherTelemetryApi>();
    Require(launcherV2 && launcherV2.Value()->Generation == 2 &&
                worlds.DiagnosticSnapshot().LauncherBindings.size() == 4,
            "Launcher replacement did not atomically migrate both World bindings.");
    launcher = decltype(launcher)::Failure("released", "released");
    launcher = std::move(launcherV2);
    for (std::size_t attempt = 0;
         attempt < 50 &&
         HasResident(
             modules,
             launcherModule,
             launcherOwnerV1,
             ModuleGenerationResidenceState::Retiring);
         ++attempt) {
        static_cast<void>(runtime.PrepareForEpoch());
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    Require(!HasResident(
                modules,
                launcherModule,
                launcherOwnerV1,
                ModuleGenerationResidenceState::Retiring) &&
                CountShadowFiles(
                    root.Path / "shadow", "tye_real_appkit_launcher.g1.") == 0,
            "The real Launcher v1 generation or shadow DSO remained after its final lease released.");

    Copy(input[7], gameplaySource);
    auto gameplayReload = runtime.Reload(gameplayModule);
    Require(static_cast<bool>(gameplayReload),
            "Could not request real Gameplay replacement.");
    const auto gameplayStatus =
        WaitFor(runtime, scheduler, gameplayReload.Value());
    Require(gameplayStatus.State == RuntimeChangeState::Published,
            "Real Gameplay v2 replacement did not publish: " +
                (gameplayStatus.Failure ? std::string(gameplayStatus.Failure->Code())
                                        : std::string{"no failure"}));
    Require(HasResident(
                modules,
                gameplayModule,
                gameplayOwnerV1,
                ModuleGenerationResidenceState::Retiring),
            "The real Gameplay v1 generation retired before its Capability lease released.");
    Require(CountShadowFiles(
                root.Path / "shadow", "tye_real_gameplay.g1.") == 1,
            "The real Gameplay v1 shadow DSO disappeared before its Capability lease released.");
    auto gameplayV2 =
        modules.AcquireCapability<real::GameplayTelemetryApi>();
    Require(gameplayV2 && gameplayV2.Value()->Generation == 2,
            "Gameplay v2 Capability was not preferred after publication.");
    gameplay = decltype(gameplay)::Failure("released", "released");
    gameplay = std::move(gameplayV2);
    for (std::size_t attempt = 0;
         attempt < 50 &&
         HasResident(
             modules,
             gameplayModule,
             gameplayOwnerV1,
             ModuleGenerationResidenceState::Retiring);
         ++attempt) {
        static_cast<void>(runtime.PrepareForEpoch());
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    Require(!HasResident(
                modules,
                gameplayModule,
                gameplayOwnerV1,
                ModuleGenerationResidenceState::Retiring),
            "The real Gameplay v1 generation did not retire after its final Capability lease released.");
    Require(CountShadowFiles(
                root.Path / "shadow", "tye_real_gameplay.g1.") == 0,
            "The real Gameplay v1 shadow DSO remained after physical retirement.");

    const auto faultModule = startup.Value().ModulesById.at("tye.real.fault");
    const auto graphBeforeFault = scheduler.Snapshot().GraphGeneration;
    static_cast<void>(::setenv("TYE_REAL_FAULT_PHASE", "host_port", 1));
    Result<RuntimeChangeTicket> failedPortInstall =
        Result<RuntimeChangeTicket>::Failure(
            "real.test.not_dispatched",
            "The Host Port mismatch worker did not dispatch.");
    std::thread failedPortWorker([&] {
        failedPortInstall = runtime.Install(worldA, faultModule);
    });
    failedPortWorker.join();
    Require(failedPortInstall &&
                WaitFor(runtime, scheduler, failedPortInstall.Value()).State ==
                    RuntimeChangeState::Failed &&
                scheduler.Snapshot().GraphGeneration == graphBeforeFault &&
                !worlds.HasModuleBinding(worldA, faultModule),
            "A mismatched real Host Port changed the active graph or World binding.");
    static_cast<void>(::unsetenv("TYE_REAL_FAULT_PHASE"));
    static_cast<void>(::setenv("TYE_REAL_FAULT_PHASE", "construct", 1));
    Result<RuntimeChangeTicket> failedInstall =
        Result<RuntimeChangeTicket>::Failure(
            "real.test.not_dispatched",
            "The fault install worker did not dispatch.");
    std::thread failedInstallWorker([&] {
        failedInstall = runtime.Install(worldA, faultModule);
    });
    failedInstallWorker.join();
    Require(static_cast<bool>(failedInstall),
            "Fault install request was not assigned a Ticket.");
    const auto failedStatus = WaitFor(runtime, scheduler, failedInstall.Value());
    Require(failedStatus.State == RuntimeChangeState::Failed &&
                scheduler.Snapshot().GraphGeneration == graphBeforeFault &&
                !worlds.HasModuleBinding(worldA, faultModule),
            "Construct failure changed the active graph or World binding.");
    static_cast<void>(::unsetenv("TYE_REAL_FAULT_PHASE"));
    static_cast<void>(::setenv("TYE_REAL_FAULT_PHASE", "bind", 1));
    Result<RuntimeChangeTicket> failedBindInstall =
        Result<RuntimeChangeTicket>::Failure(
            "real.test.not_dispatched",
            "The fault bind install worker did not dispatch.");
    std::thread failedBindWorker([&] {
        failedBindInstall = runtime.Install(worldA, faultModule);
    });
    failedBindWorker.join();
    Require(failedBindInstall &&
                WaitFor(runtime, scheduler, failedBindInstall.Value()).State ==
                    RuntimeChangeState::Failed &&
                !worlds.HasModuleBinding(worldA, faultModule),
            "Control bind failure changed the active World binding.");
    static_cast<void>(::unsetenv("TYE_REAL_FAULT_PHASE"));
    auto installedFault = runtime.Install(worldA, faultModule);
    Require(installedFault &&
                WaitFor(runtime, scheduler, installedFault.Value()).State ==
                    RuntimeChangeState::Published,
            "Fault module could not publish after failure injection was removed.");

    const auto faultOwnerV1 = modules.GetPreferredGeneration(faultModule);
    const auto faultSource = modules.GetSourceLibrary(faultModule);
    Copy(input[9], faultSource);
    static_cast<void>(::setenv("TYE_REAL_FAULT_PHASE", "capture", 1));
    auto failedCapture = enqueueReload(faultModule);
    Require(failedCapture &&
                WaitFor(runtime, scheduler, failedCapture.Value()).State ==
                    RuntimeChangeState::Failed &&
                modules.GetPreferredGeneration(faultModule) == faultOwnerV1 &&
                worlds.ModuleBindingOwner(worldA, faultModule) == faultOwnerV1,
            "State capture failure changed the active fault generation.");
    static_cast<void>(::unsetenv("TYE_REAL_FAULT_PHASE"));
    static_cast<void>(::setenv("TYE_REAL_FAULT_PHASE", "restore", 1));
    auto failedRestore = enqueueReload(faultModule);
    Require(failedRestore &&
                WaitFor(runtime, scheduler, failedRestore.Value()).State ==
                    RuntimeChangeState::Failed &&
                modules.GetPreferredGeneration(faultModule) == faultOwnerV1 &&
                worlds.ModuleBindingOwner(worldA, faultModule) == faultOwnerV1,
            "State restore failure changed the active fault generation.");
    static_cast<void>(::unsetenv("TYE_REAL_FAULT_PHASE"));
    auto reloadedFault = enqueueReload(faultModule);
    Require(reloadedFault &&
                WaitFor(runtime, scheduler, reloadedFault.Value()).State ==
                    RuntimeChangeState::Published &&
                modules.GetPreferredGeneration(faultModule) != faultOwnerV1,
            "The fault module did not recover after state migration failures.");

    static_cast<void>(::setenv("TYE_REAL_FAULT_PHASE", "command_fatal", 1));
    const auto fatalRun = RunEpoch(runtime, scheduler);
    Require(fatalRun && fatalRun.Value().CoreFatal,
            "The real fault Command did not surface a fatal execution result.");
    static_cast<void>(::unsetenv("TYE_REAL_FAULT_PHASE"));
    const auto recoveredRun = RunEpoch(runtime, scheduler);
    Require(recoveredRun && !recoveredRun.Value().CoreFatal,
            "The execution graph did not recover after the deterministic Command fault cleared.");

    static_cast<void>(::setenv("TYE_REAL_FAULT_PHASE", "quiesce", 1));
    Result<RuntimeChangeTicket> failedUninstall =
        Result<RuntimeChangeTicket>::Failure(
            "real.test.not_dispatched",
            "The fault uninstall worker did not dispatch.");
    std::thread failedUninstallWorker([&] {
        failedUninstall = runtime.Uninstall(worldA, faultModule);
    });
    failedUninstallWorker.join();
    Require(static_cast<bool>(failedUninstall),
            "Fault uninstall request was not assigned a Ticket.");
    const auto failedUninstallStatus =
        WaitFor(runtime, scheduler, failedUninstall.Value());
    Require(failedUninstallStatus.State == RuntimeChangeState::Failed &&
                worlds.HasModuleBinding(worldA, faultModule),
            "Quiesce failure removed the active fault module.");
    static_cast<void>(::unsetenv("TYE_REAL_FAULT_PHASE"));
    auto uninstalledFault = runtime.Uninstall(worldA, faultModule);
    Require(uninstalledFault &&
                WaitFor(runtime, scheduler, uninstalledFault.Value()).State ==
                    RuntimeChangeState::Published,
            "Fault module did not uninstall after quiesce recovered.");

    static_cast<void>(runtime.PrepareForEpoch());
    const auto snapshot = runtime.ReadDiagnosticSnapshot();
    Require(snapshot != nullptr && snapshot->Complete &&
                snapshot->EvidenceComplete && snapshot->Worlds.Worlds.size() == 2 &&
                snapshot->Modules.Modules.size() == 5,
            "Host diagnostic snapshot omitted real module state.");
    const auto incremental = runtime.ReadDiagnosticChanges(
        snapshot->Events.OldestRevision,
        snapshot->Events.Retained + snapshot->Events.CriticalRetained);
    Require(!incremental.RequiresFullSnapshot &&
                incremental.Changes.Complete &&
                !incremental.Changes.RevisionGap &&
                !incremental.Changes.Events.empty(),
            "The real diagnostic consumer could not read a complete incremental window.");
    const auto future = runtime.ReadDiagnosticChanges(
        snapshot->Events.NextRevision + 7, 16);
    Require(future.RequiresFullSnapshot && future.Current == snapshot &&
                future.Changes.RevisionGap,
            "A future diagnostic cursor did not require a full snapshot refresh.");
    for (const auto& ticket : snapshot->Tickets) {
        Require(ticket.AcceptedEmitted && ticket.TerminalEmitted &&
                    (ticket.Status.State == RuntimeChangeState::Published ||
                     ticket.Status.State == RuntimeChangeState::Failed ||
                     ticket.Status.State == RuntimeChangeState::Cancelled),
                "A real RuntimeControl Ticket has incomplete terminal evidence.");
        const auto encodedModule =
            abi::EncodeDiagnosticHandle(ticket.Ticket.Module);
        std::vector<const Event*> evidence;
        for (const auto& event : incremental.Changes.Events) {
            const auto found = std::find_if(
                event.Subjects.begin(),
                event.Subjects.end(),
                [&](const auto& subject) {
                    return subject.Kind == abi::DiagnosticSubjectKind::Ticket &&
                           subject.Values[0] == encodedModule &&
                           subject.Values[1] ==
                               ticket.Ticket.RequestGeneration;
                });
            if (found != event.Subjects.end()) evidence.push_back(&event);
        }
        const auto expectedEvidence = ticket.Status.RebaseAttemptCount + 2;
        Require(
            evidence.size() == expectedEvidence &&
                !evidence.empty() &&
                evidence.front()->Code == "runtime.change_accepted" &&
                evidence.back()->Code != "runtime.change_accepted" &&
                evidence.back()->Code != "runtime.publication_rebased",
            "A real RuntimeControl Ticket duplicated or reordered evidence: ticket=" +
                std::to_string(ticket.Ticket.RequestGeneration) +
                ", actual=" + std::to_string(evidence.size()) +
                ", expected=" + std::to_string(expectedEvidence) +
                ", first=" +
                (evidence.empty() ? std::string{"missing"}
                                  : std::string(evidence.front()->Code.View())) +
                ", last=" +
                (evidence.empty() ? std::string{"missing"}
                                  : std::string(evidence.back()->Code.View())));
    }
    const auto json = FormatHostDiagnosticSnapshotJson(*snapshot);
    Require(static_cast<bool>(json),
            "Could not format real module diagnostic snapshot.");
    Write(input[14], json.Value());

    gameplay = decltype(gameplay)::Failure("released", "released");
    launcher = decltype(launcher)::Failure("released", "released");
    foundation = decltype(foundation)::Failure("released", "released");
    const auto stopped = runtime.Stop();
    Require(static_cast<bool>(stopped),
            stopped
                ? ""
                : "RuntimeControl could not stop the real module assembly: " +
                      std::string(stopped.GetError().Code()) + " " +
                      std::string(stopped.GetError().Message()));
    static_cast<void>(::unsetenv("TYE_REAL_SCENE_INDEX"));
    static_cast<void>(::unsetenv("TYE_REAL_SCENE_GENERATION"));
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    try {
        Require(
            argc == 16,
            "Usage: real_module_acceptance_tests <foundation-v1> <foundation-v2> <launcher-v1> <launcher-v2> <ecs-v1> <ecs-v2> <gameplay-v1> <gameplay-v2> <fault-v1> <fault-v2> <catalog-v1> <catalog-v2> <importer> <diagnostic-consumer> <snapshot-json>");
        std::vector<std::filesystem::path> paths;
        paths.reserve(15);
        for (int index = 1; index < argc; ++index) paths.emplace_back(argv[index]);
        Run(paths, true);
        return Run(paths, false);
    } catch (const std::exception& exception) {
        std::fprintf(stderr, "%s\n", exception.what());
        return 1;
    }
}
