#include <Bootstrapper/include/coreOnly/tye/bootstrapper/Bootstrapper.hpp>
#include <Bootstrapper/include/coreOnly/tye/bootstrapper/RetainedHostRootTestHooks.hpp>
#include <Bootstrapper/service/StartMethodLibrary.hpp>
#include <Executor/include/coreOnly/tye/execution/LocationDirectory.hpp>
#include <common/include/coreOnly/tye/common/NativeLibrary.hpp>
#include "../fixtures/ModuleProtocolTestHost.hpp"
#include "../fixtures/LocationBridgeFixture.hpp"
#include "../fixtures/LocationSourceFixture.h"
#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <optional>
#include <string_view>
#include <thread>
#include <atomic>

using namespace tye;
namespace fs = std::filesystem;

#define CHECK(value) do { if (!(value)) { std::cerr << __LINE__ << ": " #value "\n"; std::abort(); } } while (0)

namespace {
struct JointOwner {
    std::shared_ptr<const void> Code;
    BudgetReservation Budget;
    std::shared_ptr<void> Storage;
    JointOwner(std::shared_ptr<const void> code, BudgetReservation budget,
        std::shared_ptr<void> storage)
        : Code(std::move(code)), Budget(std::move(budget)), Storage(std::move(storage)) {}
};

std::shared_ptr<void> Retain(std::shared_ptr<void> storage,
    std::shared_ptr<const void> code, BudgetReservation budget) {
    return std::make_shared<JointOwner>(std::move(code), std::move(budget),
        std::move(storage));
}
const HostCodeOwnerFactory Owners{sizeof(JointOwner), Retain};

template<class Function>
Function Symbol(NativeLibrary& library, const char* name) {
    auto symbol = library.FindSymbol(name);
    CHECK(symbol);
    auto* address = symbol.Value();
    Function function = nullptr;
    static_assert(sizeof(function) == sizeof(address));
    std::memcpy(&function, &address, sizeof(function));
    return function;
}

void Write(const fs::path& path, const std::string& value) {
    std::ofstream output(path);
    CHECK(output);
    output << value;
    CHECK(output);
}

void Close(LocationDirectory& directory, TyeAbiOpaqueHandle location) {
    CHECK(directory.RequestClose(location));
    for (unsigned attempt = 0; attempt != 8; ++attempt) {
        TyeLocationDriveRequestV1 drive{sizeof(drive), 1,
            TYE_LOCATION_DRIVE_REQUEST_HASH, 1, 1, 0, 0,
            LocationDirectory::NowNs() + 1000000};
        auto result = directory.Drive(location, drive);
        CHECK(result);
        if (result.Value().State == TYE_LOCATION_EXITED) break;
    }
    CHECK(directory.Unregister(location));
}
}

int main(int argc, char** argv) {
    CHECK(argc == 6 || argc == 7);
    const std::string_view mode = argv[5];
    const bool dual = mode == "dual-embedded";
    const bool crossStaticRead = mode == "cross-static-read-embedded";
    const bool crossStatic = mode == "cross-static-embedded" || crossStaticRead;
    const bool wrongLocation = mode == "cross-wrong-location-embedded";
    const bool fatalDenied = mode == "cross-wrong-world-fatal-embedded";
    const bool wrongWorld = mode == "cross-wrong-world-embedded" || fatalDenied;
    const bool denied = wrongLocation || wrongWorld;
    const bool cross = mode == "cross-embedded" || crossStatic || denied;
    const bool paired = dual || cross;
    CHECK((argc == 7) == paired);
    const bool embedded = mode == "embedded" || mode == "mixed-embedded" || paired;
    const bool mixed = mode == "mixed-default" || mode == "mixed-embedded";
    const bool remote = mode == "remote-default";
    CHECK(embedded || mode == "default" || mode == "mixed-default" || remote);
    const fs::path root = fs::temp_directory_path() /
        ("tye-location-project-" + std::to_string(LocationDirectory::NowNs()));
    const auto project = root / "Project";
    const auto plugins = project / "plugins";
    fs::create_directories(plugins);
    fs::create_directories(project / "Assets");
    fs::create_directories(project / ".tye");
    const fs::path methodPath = argv[1], managerPath = argv[2], modulePath = argv[3];
    const auto copiedManager = plugins / managerPath.filename();
    const auto copiedModule = plugins / modulePath.filename();
    fs::copy_file(managerPath, copiedManager);
    fs::copy_file(managerPath.string() + ".manifest.json",
        copiedManager.string() + ".manifest.json");
    fs::copy_file(modulePath, copiedModule);
    if (mixed) CHECK(setenv("TYE_LOCATION_PROJECT_MIXED", "1", 1) == 0);
    if (cross) CHECK(setenv("TYE_LOCATION_PROJECT_CROSS_MODULE", "1", 1) == 0);
    if (crossStatic) CHECK(setenv("TYE_LOCATION_PROJECT_CROSS_STATIC", "1", 1) == 0);
    if (crossStaticRead) CHECK(setenv("TYE_LOCATION_PROJECT_CROSS_STATIC_MULTI_READ", "1", 1) == 0);
    if (wrongLocation) CHECK(setenv("TYE_LOCATION_PROJECT_CONSUMER_ROLE_37", "1", 1) == 0);
    if (wrongWorld) CHECK(setenv("TYE_LOCATION_PROJECT_CROSS_WORLD_DENIED", "1", 1) == 0);
    if (fatalDenied) CHECK(setenv("TYE_LOCATION_PROJECT_BIND_DENIAL_FATAL", "1", 1) == 0);
    if (remote || dual) CHECK(setenv("TYE_LOCATION_PROJECT_ROLE", "37", 1) == 0);

    auto opened = NativeLibrary::Open(copiedModule);
    CHECK(opened);
    auto module = std::move(opened).Value();
    auto* evidence = Symbol<LocationSourceEvidence* (*)()>(
        module, "DefaultLocationSourceEvidence")();
    CHECK(evidence && evidence->Executable && !evidence->BadOrder);
    TyeAbiModuleLoadHost host{};
    host.StructSize = sizeof(host);
    host.AbiVersion = TYE_MODULE_ABI_VERSION;
    host.ContractHash = TYE_ABI_MODULE_HOST_CONTRACT_HASH;
    auto bootstrap = test::ModuleBootstrap(host);
    TyeModuleRootV15 moduleRoot{};
    TyeAbiModuleError error{};
    CHECK(Symbol<TyeModuleBootstrapFunctionV1>(module,
        TYE_MODULE_BOOTSTRAP_ENTRY)(&bootstrap, &moduleRoot,
        sizeof(moduleRoot), &error));
    const auto manifest = test::ModuleManifestInput(moduleRoot,
        copiedModule.filename().string());
    Write(copiedModule.string() + ".manifest.json",
        abi::WriteModuleManifestV10(manifest));
    moduleRoot.Destroy(moduleRoot.Instance);

    std::optional<NativeLibrary> secondModule;
    std::string secondId;
    fs::path copiedSecond;
    if (paired) {
        const fs::path secondPath = argv[6];
        copiedSecond = plugins / secondPath.filename();
        fs::copy_file(secondPath, copiedSecond);
        auto secondOpened = NativeLibrary::Open(copiedSecond);
        CHECK(secondOpened);
        secondModule.emplace(std::move(secondOpened).Value());
        TyeModuleRootV15 secondRoot{};
        TyeAbiModuleError secondError{};
        CHECK(Symbol<TyeModuleBootstrapFunctionV1>(*secondModule,
            TYE_MODULE_BOOTSTRAP_ENTRY)(&bootstrap, &secondRoot,
            sizeof(secondRoot), &secondError));
        auto secondManifest = test::ModuleManifestInput(secondRoot,
            copiedSecond.filename().string());
        secondId = secondManifest.Id;
        CHECK(secondId != manifest.Id);
        Write(copiedSecond.string() + ".manifest.json",
            abi::WriteModuleManifestV10(secondManifest));
        secondRoot.Destroy(secondRoot.Instance);
    }

    Write(project / ".tye/project.json", R"({"schemaVersion":1,"id":"location.project","name":"Location Project","defaultLaunchProfile":"profile.json","cacheRoot":"Cache"})");
    const auto staticInstall = mixed || crossStatic ? std::string("\"") + manifest.Id + "\"" : "";
    std::string moduleEntries = "{\"manifest\":\"plugins/" +
        copiedModule.filename().string() + ".manifest.json\",\"watch\":false}";
    std::string worldInstalls = "\"" + manifest.Id + "\"";
    if (paired) {
        moduleEntries += ",{\"manifest\":\"plugins/" +
            copiedSecond.filename().string() + ".manifest.json\",\"watch\":false}";
        if (crossStatic || wrongWorld) worldInstalls = "\"" +
            manifest.Id + "\"";
        else worldInstalls += ",\"" + secondId + "\"";
    }
    if (crossStatic) worldInstalls = "\"" + secondId + "\"";
    const auto secondWorld = crossStaticRead || wrongWorld ?
        std::string(",{\"key\":\"location-b\",\"name\":\"Location B\",\"validation\":\"safe\",\"startActive\":true,\"install\":[\"") +
            secondId + "\"]}" : "";
    Write(project / "profile.json", std::string(R"({"schemaVersion":3,"id":"location","resources":{"assetRoot":"Assets","updates":{"watch":false,"pollMilliseconds":10,"maxPendingMiB":16,"maxPendingMiBPerSource":8,"maxConcurrentPrepares":2,"dirtyPolicy":"reject"},"dataCatalogs":[],"importers":[],"representations":[]},"staticInstall":[)" ) +
        staticInstall + R"(],"modules":[)" + moduleEntries +
        R"(],"worlds":[{"key":"location","name":"Location","validation":"safe","startActive":true,"install":[)" +
        worldInstalls + R"(]})" + secondWorld + R"(]})");
    Write(root / "runtime.json", std::string(R"({"schemaVersion":4,"projectManager":{"manifest":"Project/plugins/)" ) +
        copiedManager.filename().string() + R"(.manifest.json","projectRoot":"Project","launchProfile":"profile.json","restartOnChange":false}})");

    auto method = bootstrap::StartMethodLibrary::Load(methodPath);
    CHECK(method);
    bootstrap::Bootstrapper bootstrapper;
    const auto runtimePath = (root / "runtime.json").string();
    const char* arguments[] = {"location-project", "--runtime-config",
        runtimePath.c_str(), "--epochs", "2"};
    bootstrap::StartMethodRequest request;
    request.Bootstrap = &bootstrapper;
    request.ExecutablePath = arguments[0];
    request.ArgumentCount = 5;
    request.Arguments = arguments;

    std::shared_ptr<LocationDirectory> directory;
    TyeAbiOpaqueHandle mainLocation{};
    LocationBridgeEvidence mainEvidence{}, secondEvidence{};
    std::jthread secondOwner;
    std::atomic<bool> releaseSecond{false};
    if (embedded) {
        auto service = NativeLibrary::Open(argv[4]);
        CHECK(service);
        auto serviceLibrary = std::move(service).Value();
        auto openService = Symbol<TyeLocationServiceV1 (*)(LocationBridgeEvidence*)>(
            serviceLibrary, "OpenLocationService");
        auto budget = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
        CHECK(budget);
        request.Locations.Budget = std::move(budget).Value();
        request.Locations.CodeLifetime = serviceLibrary.CodeLifetime();
        auto created = LocationDirectory::Create(8611,
            request.Locations.Budget, 4, nullptr,
            request.Locations.CodeLifetime, &Owners);
        CHECK(created);
        directory = std::move(created).Value();
        request.Locations.DirectoryOwner = directory;
        request.Locations.ReadyRole = 9;
        auto registerRole = [&](std::uint64_t role, LocationBridgeEvidence& state) {
            TyeLocationRegistrationV1 registration{sizeof(registration), 1,
                TYE_LOCATION_REGISTRATION_HASH, role, 4096, 16, 8,
                1000000, openService(&state)};
            auto result = directory->RegisterCurrent(registration,
                serviceLibrary.CodeLifetime());
            if (!result) std::cerr << "Register role " << role << ": "
                                   << result.GetError().Code() << ": "
                                   << result.GetError().Message() << '\n';
            CHECK(result);
            return result.Value();
        };
        mainLocation = registerRole(9, mainEvidence);
        std::promise<TyeAbiOpaqueHandle> secondReady;
        auto secondResult = secondReady.get_future();
        secondOwner = std::jthread([&, ready = std::move(secondReady)]() mutable {
            auto location = registerRole(37, secondEvidence);
            ready.set_value(location);
            while (!releaseSecond.load(std::memory_order_acquire)) {
                directory->DriveCurrentOwner(LocationDirectory::NowNs() + 1000000, 4);
                const auto health = directory->Inspect(location);
                CHECK(health);
                CHECK(directory->WaitForProgress(location, health.Value().ProgressRevision,
                    LocationDirectory::NowNs() + 1000000));
            }
            Close(*directory, location);
        });
        CHECK(secondResult.get().Provider);
        CHECK(directory->FindReadyRole(9) && directory->FindReadyRole(37));
    }

    const auto tracePath = (root / "location.trace").string();
    CHECK(setenv("TYE_LOCATION_PROJECT_TRACE", tracePath.c_str(), 1) == 0);
    const auto stopTracePath = (root / "stop.trace").string();
    if (fatalDenied) CHECK(setenv("TYE_TEST_DEFAULT_ROOT_LIFECYCLE", stopTracePath.c_str(), 1) == 0);
    const auto rootsBefore = bootstrap::RetainedHostRootRegistrySnapshotForTesting();
    auto ran = method.Value().Execute(request);
    unsetenv("TYE_LOCATION_PROJECT_TRACE");
    if (fatalDenied) unsetenv("TYE_TEST_DEFAULT_ROOT_LIFECYCLE");
    if (mixed) unsetenv("TYE_LOCATION_PROJECT_MIXED");
    if (cross) unsetenv("TYE_LOCATION_PROJECT_CROSS_MODULE");
    if (crossStatic) unsetenv("TYE_LOCATION_PROJECT_CROSS_STATIC");
    if (crossStaticRead) unsetenv("TYE_LOCATION_PROJECT_CROSS_STATIC_MULTI_READ");
    if (wrongLocation) unsetenv("TYE_LOCATION_PROJECT_CONSUMER_ROLE_37");
    if (wrongWorld) unsetenv("TYE_LOCATION_PROJECT_CROSS_WORLD_DENIED");
    if (fatalDenied) unsetenv("TYE_LOCATION_PROJECT_BIND_DENIAL_FATAL");
    if (remote || dual) unsetenv("TYE_LOCATION_PROJECT_ROLE");
    if (!ran) std::cerr << ran.GetError().Code() << ": "
                        << ran.GetError().Message() << '\n';
    if (denied) {
        if (fatalDenied) CHECK(!ran &&
            ran.GetError().Code() == "system_host.command_bind_failed" &&
            ran.GetError().Message() == "Control binding requires the actual same-location Command bind window.");
        else CHECK(ran);
        std::ifstream deniedTrace(tracePath);
        CHECK(deniedTrace);
        std::string deniedEvent;
        unsigned deniedRuns, deniedLive, deniedBadOrder;
        unsigned deniedCount = 0, deniedExecutions = 0;
        while (deniedTrace >> deniedEvent >> deniedRuns >> deniedLive >> deniedBadOrder) {
            std::string tail;
            std::getline(deniedTrace, tail);
            CHECK(!deniedBadOrder);
            if (deniedEvent == "bind-denied") {
                ++deniedCount;
            } else if (deniedEvent == "run") ++deniedExecutions;
        }
        CHECK(deniedCount == (fatalDenied ? 1u : 2u) &&
            (fatalDenied ? !deniedExecutions : deniedExecutions >= 4));
        if (fatalDenied) {
            std::ifstream stopTrace(stopTracePath);
            CHECK(stopTrace);
            std::string stopEvent;
            bool sawStartup = false, sawBusy = false, sawOwnerDrive = false, sawComplete = false;
            while (std::getline(stopTrace, stopEvent)) {
                if (stopEvent == "startup-failed-enter") sawStartup = true;
                else if (stopEvent == "stop-retry-reason=world.destroy_quiesce_busy" ||
                         stopEvent == "stop-retry-reason=location.work_not_next" ||
                         stopEvent == "stop-retry-reason=runtime.startup_configuration_retirement_pending")
                    sawBusy = sawStartup;
                else if (stopEvent == "stop-owner-drive") sawOwnerDrive = sawBusy;
                else if (stopEvent == "stop-retry-complete") sawComplete = sawOwnerDrive;
            }
            CHECK(sawStartup && sawBusy && sawOwnerDrive && sawComplete);
        }
        CHECK(directory->FindReadyRole(9) && directory->FindReadyRole(37));
        Close(*directory, mainLocation);
        releaseSecond.store(true, std::memory_order_release);
        secondOwner.join();
        auto joined = method.Value().JoinRetainedRoots(
            std::chrono::steady_clock::now() + std::chrono::seconds(3));
        if (!joined) std::cerr << joined.GetError().Code() << ": " << joined.GetError().Message() << '\n';
        CHECK(joined);
        CHECK(!mainEvidence.WrongThreadCalls && !secondEvidence.WrongThreadCalls);
        const auto roots = bootstrap::RetainedHostRootRegistrySnapshotForTesting();
        CHECK(roots.Resident == rootsBefore.Resident &&
            roots.ActiveCallbackWorkers == 0 &&
            roots.CodeLifetimesReleased >= rootsBefore.CodeLifetimesReleased + 1);
        request.Locations = {};
        directory.reset();
        CHECK(secondEvidence.ServiceUnloads == 1);
        std::cout << "StartMethod project location: " << mode << " rejected\n";
        return 0;
    }
    CHECK(ran);
    std::ifstream trace(tracePath);
    CHECK(trace);
    std::string event;
    unsigned runs = 0, live = 0, badOrder = 0, reads = 0, writes = 0;
    std::uint64_t role = 0;
    unsigned providerIndex = 0, consumerIndex = 0;
    std::uint64_t providerGeneration = 0, consumerGeneration = 0;
    unsigned worldIndex = 0, worldGeneration = 0;
    std::uint64_t firstWorld = 0, otherWorld = 0;
    unsigned constructs = 0, destroys = 0, executions = 0;
    unsigned mainRuns = 0, secondRuns = 0;
    unsigned borrowedReads = 0, borrowedWrites = 0;
    bool distinctGenerations = false;
    while (trace >> event >> runs >> live >> badOrder >> role >> reads >> writes >>
        providerIndex >> providerGeneration >> consumerIndex >> consumerGeneration >>
        worldIndex >> worldGeneration) {
        CHECK(!badOrder);
        if (event == "construct") ++constructs;
        else if (event == "run") {
            ++executions;
            if (role == 9) ++mainRuns;
            if (role == 37) ++secondRuns;
            borrowedReads = std::max(borrowedReads, reads);
            borrowedWrites = std::max(borrowedWrites, writes);
            distinctGenerations |= providerIndex && consumerIndex &&
                providerIndex != consumerIndex && providerGeneration && consumerGeneration;
            if (worldGeneration) {
                const auto world = (std::uint64_t(worldIndex) << 32u) | worldGeneration;
                if (!firstWorld) firstWorld = world;
                else if (world != firstWorld) otherWorld = world;
            }
        }
        else if (event == "destroy") ++destroys;
        else CHECK(false);
    }
    CHECK(constructs && executions >= 2 && destroys == constructs && !live);
    if (dual) CHECK(mainRuns && secondRuns);
    if (cross) CHECK(mainRuns && borrowedReads &&
        (crossStaticRead || borrowedWrites) && distinctGenerations);
    if (crossStaticRead) CHECK(firstWorld && otherWorld && !borrowedWrites);
    if (embedded) {
        CHECK(directory->FindReadyRole(9) && directory->FindReadyRole(37));
        CHECK(!mainEvidence.Stops && !mainEvidence.Releases &&
            !secondEvidence.Stops && !secondEvidence.Releases);
        Close(*directory, mainLocation);
        releaseSecond.store(true, std::memory_order_release);
        secondOwner.join();
        CHECK(mainEvidence.Stops == 1 && mainEvidence.Releases == 1 &&
            secondEvidence.Stops == 1 && secondEvidence.Releases == 1 &&
            !mainEvidence.WrongThreadCalls && !secondEvidence.WrongThreadCalls);
    }
    auto joined = method.Value().JoinRetainedRoots(
        std::chrono::steady_clock::now() + std::chrono::seconds(3));
    if (!joined) std::cerr << joined.GetError().Code() << ": "
                           << joined.GetError().Message() << '\n';
    CHECK(joined);
    if (embedded) {
        const auto roots = bootstrap::RetainedHostRootRegistrySnapshotForTesting();
        CHECK(roots.Resident == rootsBefore.Resident &&
            roots.ActiveCallbackWorkers == 0 &&
            roots.CodeLifetimesReleased >= rootsBefore.CodeLifetimesReleased + 1);
        request.Locations = {};
        directory.reset();
        CHECK(secondEvidence.ServiceUnloads == 1);
    }
    std::cout << "StartMethod project location: " << argv[5]
              << " runs=" << executions << '\n';
}
