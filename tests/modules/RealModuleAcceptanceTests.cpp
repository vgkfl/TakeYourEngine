#include "../fixtures/ExplicitResourceTestBudget.hpp"
#include "../fixtures/ModuleProtocolTestHost.hpp"
#include <ModuleManager/include/coreOnly/tye/module/ModuleManifestLoader.hpp>
#include "../fixtures/ResourceReadAdmissionBarrier.hpp"
#include "../fixtures/ResourceReloadObservation.hpp"
#include "Bootstrapper/default/service/ProjectSession.hpp"
#include "Bootstrapper/default/service/RuntimeConfigurationLoader.hpp"
#include <Ecs/include/Interface/tye/ecs/SceneView.h>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <semaphore>
#include <optional>
#include <vector>

#include <common/include/coreOnly/tye/common/EventLog.hpp>
#include <Executor/include/coreOnly/tye/executor/Executor.hpp>
#include <ModuleManager/include/coreOnly/tye/module/AsyncCapabilityPolicy.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManagerTestHooks.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceLoadScope.hpp>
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
    if (!condition) throw std::runtime_error(std::string(message));
}

class ScopedDirectory final {
public:
    explicit ScopedDirectory(std::filesystem::path path, bool cleanup = true)
        : Path(std::move(path)), Cleanup(cleanup) {
        std::filesystem::create_directories(Path);
    }
    ~ScopedDirectory() {
        if (!Cleanup) return;
        if (std::uncaught_exceptions() > InitialExceptions) {
            // Keep only this fixture's own directory, after failure unwinding
            // has begun. Normal runs retain the original cleanup behavior.
            try { std::cerr << "real-module-failure-workspace=" << Path << '\n'; }
            catch (...) {}
            return;
        }
        std::error_code error;
        std::filesystem::remove_all(Path, error);
    }
    std::filesystem::path Path;
    bool Cleanup;
    int InitialExceptions = std::uncaught_exceptions();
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
    std::string_view binary, bool singleGeneration = false) {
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
    input.GenerationPolicy = singleGeneration ? 1 : 0;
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
    bool Allowed = true;
    void Before() noexcept {
        Allowed = Runtime->CommitReadyAtEpochBoundary().Ready;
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

void TestCatalogLayouts(const std::vector<std::filesystem::path>& input, const ScopedDirectory& root) {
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
}

int Run(const std::vector<std::filesystem::path>& input, bool catalogOnly, bool ownerFailure,
        const std::filesystem::path& prepareHost = {}, bool admissionDiagnostic = false) {
    const auto serial = std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    ScopedDirectory workspace(
        prepareHost.empty() ? std::filesystem::temp_directory_path() /
        ("tye-real-module-acceptance-" + serial) : prepareHost, prepareHost.empty());
    ScopedDirectory root(workspace.Path / "Project", prepareHost.empty());
    const auto manifestRoot = root.Path / "modules";
    if (catalogOnly) { TestCatalogLayouts(input, root); return 0; }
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
    if (ownerFailure) {
        const auto trace = root.Path / "registration.trace";
        static_cast<void>(::setenv("TYE_REAL_SCENE_OWNER_TRACE", trace.c_str(), 1));
        EventLog events;
        ResourceManager resources(events); // No ledger: existing structured registration rejection.
        ModuleManager modules(events, test::ExplicitResourceBudget()); modules.BindResourceManager(resources);
        auto loaded = modules.LoadDefinitions(ModuleLoadRequest{
            .ShadowDirectory = root.Path / "shadow", .InterfaceId = abi::RuntimeModuleInterfaceId,
            .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
            .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor), .WatchSource = false,
            .ManifestPath = ecsManifest});
        std::ifstream stream(trace);
        const std::string recorded(std::istreambuf_iterator<char>(stream), {});
        Require(!loaded && recorded == "OX", "Rejected Scene registration must destroy exactly one owner: " + recorded);
        static_cast<void>(::unsetenv("TYE_REAL_SCENE_OWNER_TRACE"));
        return 0;
    }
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

    const auto local = [&](std::size_t index) {
        const auto dest = root.Path / "plugins" / input[index].filename();
        Copy(input[index], dest);
        return dest.lexically_relative(root.Path).generic_string();
    };
    const auto catalog = local(10), importer = local(12), manager = local(15);
    WriteManifest(root.Path / "manager.json", RealModuleKind::Fault, "tye.project.default",
                  "Default ProjectManager", "ordinary", "2.0.0", manager, true);
    Write(root.Path / ".tye/project.json", R"({"schemaVersion":1,"id":"real.scene.project","name":"Real Scene",
        "defaultLaunchProfile":"profile.json","cacheRoot":"Cache"})");
    std::ostringstream profile;
    profile << R"({"schemaVersion":3,"id":"scene","resources":{"assetRoot":"Assets",
        "updates":{"watch":true,"pollMilliseconds":10,"maxPendingMiB":16,"maxPendingMiBPerSource":8,
        "maxConcurrentPrepares":2,"dirtyPolicy":"reject"},"dataCatalogs":[{"id":"tye.real.scene.catalog",
        "buildId":"real-scene-catalog-1","library":")" << catalog << R"("}],
        "importers":[{"id":"tye.real.scene.importer","buildId":"real-scene-importer-1","version":"1.0.0",
        "library":")" << importer << R"(","extensions":[".scene"]}],"representations":[{"stableType":")"
        << Hex(StableTypeIdOf<real::SceneResource>()) << R"(","representation":")" << Hex(TYE_REAL_SCENE_REPRESENTATION)
        << R"(","recipe":")" << Hex(TYE_REAL_SCENE_RECIPE)
        << R"(","catalogId":"tye.real.scene.catalog","providerModuleId":"tye.real.ecs","codecId":")"
        << Hex(TYE_REAL_SCENE_CODEC_ID) << R"("}]},"modules":[)";
    bool first = true;
    for (const auto& manifest : {foundationManifest, launcherManifest, ecsManifest, gameplayManifest, faultManifest}) {
        if (!first) profile << ',';
        first = false;
        profile << "{\"manifest\":\"" << manifest.lexically_relative(root.Path).generic_string() << "\",\"watch\":false}";
    }
    profile << R"(],"staticInstall":["tye.real.foundation"],"worlds":[
        {"key":"a","name":"Real World A","validation":"safe","startActive":true,"install":["tye.real.appkit_launcher","tye.real.ecs","tye.real.gameplay"]})";
    if (!admissionDiagnostic) profile << R"(,
        {"key":"b","name":"Real World B","validation":"debug","startActive":true,"install":["tye.real.appkit_launcher","tye.real.ecs","tye.real.gameplay"]})";
    profile << "]}";
    Write(root.Path / "profile.json", profile.str());
    Write(workspace.Path / "runtime.json", R"({"schemaVersion":4,"projectManager":{"manifest":"Project/manager.json",
        "projectRoot":"Project","launchProfile":"profile.json","restartOnChange":false}})");
    if (!prepareHost.empty()) return 0; // Author inputs only; Host owns execution.

    EventLog events;
    ResourceManager resources(events, tye::test::ExplicitResourceBudget());
    const auto sceneTrace = root.Path / "scene-view.trace";
    const auto ownerTrace = root.Path / "scene-owner.trace";
    static_cast<void>(::setenv("TYE_REAL_SCENE_VIEW_TRACE", sceneTrace.c_str(), 1));
    static_cast<void>(::setenv("TYE_REAL_SCENE_OWNER_TRACE", ownerTrace.c_str(), 1));
    struct SceneObservation {
        std::uint32_t World, WorldGeneration, Index, Generation;
        std::uint64_t Revision;
        std::uint32_t SpawnCount, SceneVersion;
    };
    const auto sceneObservations = [&] {
        std::ifstream in(sceneTrace); std::vector<SceneObservation> rows; SceneObservation row{};
        while (in >> row.World >> row.WorldGeneration >> row.Index >> row.Generation >>
               row.Revision >> row.SpawnCount >> row.SceneVersion) rows.push_back(row);
        Require(in.eof(), "Incomplete actual Scene callback trace.");
        return rows;
    };
    const auto sceneRevision = [&]() -> Result<std::uint64_t> {
        const auto rows = sceneObservations();
        if (rows.empty()) return Result<std::uint64_t>::Failure("real.scene.no_callback", "No Scene callback evidence.");
        return Result<std::uint64_t>::Success(rows.back().Revision);
    };

    ModuleManager modules(events, test::ExplicitResourceBudget());
    modules.BindResourceManager(resources);
    WorldManager worlds(events);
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
    auto diagnosticLedgerResult = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(static_cast<bool>(diagnosticLedgerResult), "Could not create the execution diagnostic budget.");
    auto diagnosticLedger = std::move(diagnosticLedgerResult).Value();
    Require(static_cast<bool>(runtime.ConfigureCompiledDiagnostics(*diagnosticLedger)),
        "Could not enable compiled graph diagnostics before real module compilation.");
    const auto enqueueReload = [&](ModuleHandle module) {
        Result<RuntimeChangeTicket> ticket =
            Result<RuntimeChangeTicket>::Failure(
                "real.test.reload_not_dispatched",
                "The reload worker did not dispatch.");
        std::thread worker([&] { ticket = runtime.Reload(module); });
        worker.join();
        return ticket;
    };

    const auto config = service::LoadRuntimeConfiguration(workspace.Path / "runtime.json");
    Require(static_cast<bool>(config), config ? "" : std::string(config.GetError().Code()) + ": " + std::string(config.GetError().Message()));
    service::ProjectSession session;
    auto sessionOpened = session.Open({config.Value().ProjectManager.Manifest,
        config.Value().ProjectManager.ProjectRoot, config.Value().ProjectManager.LaunchProfile,
        config.Value().Source, std::chrono::milliseconds(5)}, modules);
    Require(static_cast<bool>(sessionOpened), sessionOpened ? "" : std::string(sessionOpened.GetError().Code()) + ": " + std::string(sessionOpened.GetError().Message()));
    const auto plan = session.Current().Assembly;
    Require(plan.Resources && plan.Resources->Representations.size() == 1,
            "Actual profile did not carry Scene selection.");
    Require(scheduler.RegisterRootSystemHost(worlds.GetStaticSystemHost()) &&
                scheduler.RegisterScopeProvider(worlds.ScopeProvider()) &&
                worlds.BindSchedulerTopology(scheduler.TopologyCallbacks()),
            "Could not connect real module Scheduler topology.");
    auto startup = runtime.Start(plan);
    if (!startup) {
        auto stopped = runtime.Stop();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (!stopped && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1)); stopped = runtime.Stop();
        }
        Require(static_cast<bool>(stopped), stopped ? "" : "Scene cold Start cleanup remained blocked: " + std::string(stopped.GetError().Code()));
    }
    Require(static_cast<bool>(startup),
            startup ? "" : "Real module startup failed: " +
                                   std::string(startup.GetError().Code()) + " " +
                                   std::string(startup.GetError().Message()));
    Require(static_cast<bool>(session.Close()), "ProjectManager close after assembly copy failed.");
    Boundary boundary{&runtime};
    struct RegistrationGuard {
        WorldManager& Worlds; Scheduler& Scheduling; Boundary& Callbacks;
        ~RegistrationGuard() {
            Worlds.UnbindSchedulerTopology(&Scheduling);
            static_cast<void>(Scheduling.ClearEpochBoundaryHandler(&Callbacks));
        }
    } registration{worlds, scheduler, boundary};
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
                    [](void* value) noexcept { return static_cast<Boundary*>(value)->Allowed; }})),
            "Could not install the real module boundary handler.");

    if (admissionDiagnostic) {
        // One real Gameplay World isolates the controlled refusal and recovery.
        // Existing startup authority owns its bindings; do not mint a test bypass.
        const auto owner = modules.GetPreferredGeneration(startup.Value().ModulesById.at("tye.real.gameplay"));
        ResourceSlotHandle handle{};
        for (const auto& record : resources.DiagnosticSnapshot().Resources) {
            if (record.Type != StableTypeIdOf<real::SceneResource>()) continue;
            Require(!handle.IsValid(), "diagnostic expected one shared Scene payload");
            handle = record.Handle;
        }
        Require(handle.IsValid(), "cold Bind must have prepared the Scene payload");
        test::ResourceReadAdmissionBarrier held(resources, handle);
        const auto eventStart = events.Stats().NextRevision;
        const auto run = RunEpoch(runtime, scheduler);
        held.Finish();
        Require(held.Passed() && held.Readers == 0 && !held.Writer,
            "real Gameplay Borrow must await explicit short-state release, not the holder timeout");
        Require(run && !run.Value().CoreFatal && run.Value().Failed == 0 &&
            run.Value().StopReason == ExecutionStopReason::None && run.Value().FatalEpoch == 0,
            "unchanged real Gameplay must consume normally despite internal contention");
        for (const auto& event : events.Reader().Snapshot(eventStart, 128).Events)
            Require(event.Code != "resource.lease_busy" || event.Producer.Module != owner,
                "internal bookkeeping contention cannot escape as Gameplay lease_busy");
        Require(resources.DiagnosticSnapshot().ActivePayloadLeases == 0,
            "successful callback must return payload token");
        const auto next = RunEpoch(runtime, scheduler);
        Require(next && !next.Value().CoreFatal && next.Value().Failed == 0,
            "same Gameplay graph must remain usable in the next Epoch");
        Require(sceneObservations().size() == 2, "both actual callbacks must consume the Scene");
        Require(bool(runtime.Stop()), "diagnostic assembly stop must return provider pins");
        std::ifstream log(ownerTrace); const std::string trace(std::istreambuf_iterator<char>(log), {});
        const auto count = [&](char value) { return std::count(trace.begin(), trace.end(), value); };
        Require(count('D') == 1 && count('D') == count('R') && count('V') == 2 && count('V') == count('v') &&
            count('O') == count('X') && !trace.empty() && trace.back() == 'X' &&
            resources.DiagnosticSnapshot().ActivePayloadLeases == 0,
            "diagnostic payload/guard/provider pins must return exactly once: " + trace);
        std::cout << "admission: readers=0 writer=0 short_mutex=held real_Gameplay=success"
            " Scheduler=success next_epoch=success owner=" << trace << " historical_cause=unproven\n";
        static_cast<void>(::unsetenv("TYE_REAL_SCENE_VIEW_TRACE"));
        static_cast<void>(::unsetenv("TYE_REAL_SCENE_OWNER_TRACE"));
        return 0;
    }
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
    Require(resources.DiagnosticSnapshot().ActivePayloadLeases == 0, "Scene callback guards escaped Finish.");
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

    const auto firstViews = sceneObservations();
    Require(firstViews.size() >= 2 && firstViews[0].World != firstViews[1].World &&
                firstViews[0].Index == firstViews[1].Index && firstViews[0].Generation == firstViews[1].Generation &&
                firstViews[0].SpawnCount == 2 && firstViews[1].SpawnCount == 2,
            "Two Worlds did not share the actual Scene view identity/value.");
    const auto initialSceneRevision = sceneRevision();
    Write(assets / "Scenes/main.scene", "3:2");
    resources.RequestResourceRefresh();
    bool observedSceneUpdate = false;
    for (std::size_t attempt = 0; attempt < 100 && !observedSceneUpdate;
         ++attempt) {
        const auto run = RunEpoch(runtime, scheduler);
        Require(static_cast<bool>(run), "Scene update Epoch failed.");
        const auto revision = sceneRevision();
        observedSceneUpdate = revision && initialSceneRevision &&
                              revision.Value() > initialSceneRevision.Value() &&
                              gameplay.Value()->LastSceneVersion() == 2;
        if (!observedSceneUpdate) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }
    Require(observedSceneUpdate,
            "Same-layout Scene content publication was not observed through a Resource Lease.");
    const auto stableSceneRevision = sceneRevision();
    Write(assets / "Scenes/main.scene", "FAIL requested importer rollback");
    resources.RequestResourceRefresh();
    for (std::size_t attempt = 0; attempt < 20; ++attempt) {
        const auto run = RunEpoch(runtime, scheduler);
        Require(static_cast<bool>(run), "Failed Scene import Epoch failed.");
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    const auto failedSceneRevision = sceneRevision();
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
        const auto revision = sceneRevision();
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
                plan.Storage.ModuleShadowRoot, "tye_real_appkit_launcher.g1.") == 1,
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
                    plan.Storage.ModuleShadowRoot, "tye_real_appkit_launcher.g1.") == 0,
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
                plan.Storage.ModuleShadowRoot, "tye_real_gameplay.g1.") == 1,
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
                plan.Storage.ModuleShadowRoot, "tye_real_gameplay.g1.") == 0,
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
    const auto describeRecoveryFailure = [&](const RuntimeChangeStatus* status) {
        const auto owner = [](std::string_view label, ModuleGenerationOwner value) {
            std::cerr << ' ' << label << '=' << value.Module.Index << '/'
                      << value.Module.Generation << '/' << value.CodeGeneration;
        };
        std::cerr << "fault-reload-recovery request=" << (reloadedFault ? "accepted" : "failed");
        if (!reloadedFault) {
            std::cerr << " error=" << reloadedFault.GetError().Code() << ':'
                      << reloadedFault.GetError().Message();
        } else {
            const auto ticket = reloadedFault.Value();
            std::cerr << " ticket=" << ticket.RequestGeneration
                      << " module=" << ticket.Module.Index << '/' << ticket.Module.Generation
                      << " world=" << ticket.World.Index << '/' << ticket.World.Generation;
        }
        if (status != nullptr) {
            std::cerr << " state=" << static_cast<unsigned>(status->State)
                      << " published=" << (status->State == RuntimeChangeState::Published)
                      << " plan=" << status->PlanGeneration
                      << " compiled=" << status->CompiledPartitions << '/' << status->PlannedPartitions
                      << " retirement-blocked=" << status->RetirementBlocked
                      << " blockers=" << status->RetirementBlockerCount;
            if (status->Failure) std::cerr << " error=" << status->Failure->Code() << ':' << status->Failure->Message();
            owner("ticket-owner", status->Owner);
        }
        owner("previous", faultOwnerV1);
        owner("preferred", modules.GetPreferredGeneration(faultModule));
        owner("world-binding", worlds.ModuleBindingOwner(worldA, faultModule));
        std::cerr << '\n';
        const auto residents = modules.SnapshotResidentGenerations(faultModule);
        std::cerr << "fault-resident-count=" << residents.size() << '\n';
        for (std::size_t index = 0; index < std::min<std::size_t>(residents.size(), 16); ++index) {
            const auto& resident = residents[index];
            owner("resident", resident.Owner);
            std::cerr << " state=" << static_cast<unsigned>(resident.State)
                      << " refs=" << resident.StrongReferences << " leases=" << resident.ExternalLeases << '\n';
        }
        const auto next = events.Reader().Snapshot(1, 0).NextRevision;
        const auto recent = events.Reader().Snapshot(next > 64 ? next - 64 : 1, 64);
        std::cerr << "fault-events next=" << next << " complete=" << recent.Complete
                  << " gap=" << recent.RevisionGap << " dropped=" << recent.DroppedCount << '\n';
        for (const auto& event : recent.Events) {
            std::cerr << event.Revision << ' ' << event.Code.View() << ':' << event.Message.View();
            owner("producer", event.Producer.Module);
            std::cerr << '\n';
        }
    };
    if (!reloadedFault) {
        describeRecoveryFailure(nullptr);
        Require(false, "Fault recovery reload request was rejected.");
    }
    RuntimeChangeStatus recoveryStatus;
    try {
        recoveryStatus = WaitFor(runtime, scheduler, reloadedFault.Value());
    } catch (...) {
        const auto status = runtime.Query(reloadedFault.Value());
        describeRecoveryFailure(&status);
        throw;
    }
    if (recoveryStatus.State != RuntimeChangeState::Published) {
        describeRecoveryFailure(&recoveryStatus);
        Require(false, "Fault recovery reload Ticket did not publish.");
    }
    if (modules.GetPreferredGeneration(faultModule) == faultOwnerV1) {
        describeRecoveryFailure(&recoveryStatus);
        Require(false, "Fault recovery reload did not change preferred generation.");
    }
    std::cerr << "fault-reload-recovery: request accepted, Ticket Published, preferred generation changed\n";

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

    Require(static_cast<bool>(runtime.StartExecutionTrace(*diagnosticLedger, 1024)), "Could not start real module execution trace.");
    Require(static_cast<bool>(RunEpoch(runtime, scheduler)) && static_cast<bool>(RunEpoch(runtime, scheduler)),
        "Could not run real module trace window.");
    Require(static_cast<bool>(runtime.StopExecutionTrace()), "Could not stop and publish real module trace.");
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
    auto stopped = runtime.Stop();
    const auto stopDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!stopped && std::chrono::steady_clock::now() < stopDeadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        stopped = runtime.Stop();
    }
    Require(static_cast<bool>(stopped),
            stopped
                ? ""
                : "RuntimeControl could not stop the real module assembly: " +
                      std::string(stopped.GetError().Code()) + " " +
                      std::string(stopped.GetError().Message()));
    std::ifstream ownerLog(ownerTrace);
    const std::string trace(std::istreambuf_iterator<char>(ownerLog), {});
    const auto count = [&](char event) { return std::count(trace.begin(), trace.end(), event); };
    Require(count('D') >= 3 && count('D') == count('R') && count('V') > 0 && count('V') == count('v') &&
                count('O') == count('X') && !trace.empty() && trace.back() == 'X' &&
                resources.DiagnosticSnapshot().ActivePayloadLeases == 0,
            "Scene owner payload/guard/code lifetime did not retire exactly once: " + trace);
    std::cout << "Scene owner: payloads=" << count('D') << " guards=" << count('V') << " owners=" << count('O') << '\n';
    static_cast<void>(::unsetenv("TYE_REAL_SCENE_VIEW_TRACE"));
    static_cast<void>(::unsetenv("TYE_REAL_SCENE_OWNER_TRACE"));
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    test::ReloadObservations reloadObservations;
    struct PrintReloadObservations {
        const test::ReloadObservations& Values;
        ~PrintReloadObservations() { Values.Print(std::cerr); }
    } printReloadObservations{reloadObservations};
    try {
        Require(
            argc == 17 || (argc == 19 && std::string_view(argv[17]) == "--prepare-host") ||
            (argc == 18 && (std::string_view(argv[17]) == "--catalog-only" || std::string_view(argv[17]) == "--owner-failure" || std::string_view(argv[17]) == "--admission-diagnostic")),
            "Usage: real_module_acceptance_tests <foundation-v1> <foundation-v2> <launcher-v1> <launcher-v2> <ecs-v1> <ecs-v2> <gameplay-v1> <gameplay-v2> <fault-v1> <fault-v2> <catalog-v1> <catalog-v2> <importer> <diagnostic-consumer> <snapshot-json> <project-manager> [--catalog-only|--owner-failure]");
        std::vector<std::filesystem::path> paths;
        paths.reserve(16);
        for (int index = 1; index < 17; ++index) paths.emplace_back(argv[index]);
        return Run(paths, argc == 18 && std::string_view(argv[17]) == "--catalog-only",
                   argc == 18 && std::string_view(argv[17]) == "--owner-failure",
                   argc == 19 ? std::filesystem::path(argv[18]) : std::filesystem::path{},
                   argc == 18 && std::string_view(argv[17]) == "--admission-diagnostic");
    } catch (const std::exception& exception) {
        std::fprintf(stderr, "%s\n", exception.what());
        return 1;
    }
}
