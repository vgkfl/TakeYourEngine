#include "../fixtures/ExplicitResourceTestBudget.hpp"
#include <ModuleManager/include/coreOnly/tye/module/ModulePlanBudget.hpp>
#include "../fixtures/ModuleProtocolTestHost.hpp"
#include <Executor/include/coreOnly/tye/execution/AsyncCAbiHostBridge.hpp>
#include "../fixtures/TestHostInterfaceSupport.hpp"
#include "../fixtures/ResourceReadAdmissionBarrier.hpp"
#include "../fixtures/ResourceReloadObservation.hpp"
#include "../fixtures/LocalResourceCodecs.hpp"
#include "../fixtures/ResourceViewFixture.h"
#include "Bootstrapper/default/service/ProjectSession.hpp"
#include "Bootstrapper/default/service/RuntimeConfigurationLoader.hpp"
#include "FakeFBX/include/Data/tye/fake_fbx/FakeFbxData.hpp"
#include <common/include/coreOnly/tye/common/NativeLibrary.hpp>
#include <ModuleManager/include/coreOnly/tye/module/AsyncCapabilityPolicy.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <Executor/include/coreOnly/tye/executor/Executor.hpp>
#include <Executor/include/coreOnly/tye/executor/AsyncCommandContext.hpp>
#include <Executor/include/coreOnly/tye/executor/AsyncTaskGroupRuntimeTestHooks.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/Scheduler.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/HostBuildContextAccess.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldManager.hpp>
#include <WorldManager/include/coreOnly/tye/world/AccessRegistry.hpp>
#include <WorldManager/include/coreOnly/tye/world/AccessCAbiBridge.hpp>
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeChangeCoordinator.hpp>
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeControl.hpp>
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeControlTestHooks.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManagerTestHooks.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/detail/ResourcePackage.hpp>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iomanip>
#include <limits>
#include <sstream>
#include <map>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <exception>
#include <optional>
#include <semaphore>
#include <unordered_set>

namespace {
using namespace tye;
thread_local BudgetLedger* CloseAtViewAllocation = nullptr;
void CloseOriginalViewBudget(resource_manager_test::PayloadLeasePhase phase) noexcept {
    if (phase == resource_manager_test::PayloadLeasePhase::BeforeViewAllocation && CloseAtViewAllocation) {
        auto* ledger = std::exchange(CloseAtViewAllocation, nullptr);
        ledger->CloseOrdinaryAdmission();
    }
}
std::string_view AdmissionFacilityProbe;
thread_local std::mutex* AdmissionFacilityMutex = nullptr;
thread_local unsigned AdmissionFacilityCalls = 0;
std::atomic<bool> RegistryEntered{false};
std::atomic<bool> RegistryReleased{false};
void HoldResourceRegistry(resource_manager_test::RegistryPhase phase) noexcept {
    if (phase != resource_manager_test::RegistryPhase::ReleaseLocked) return;
    RegistryEntered.store(true);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!RegistryReleased.load() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
}
std::atomic<bool> CleanupStarted{false}, CleanupContinue{false}, CleanupEnumerated{false};
std::atomic<bool> CandidateWritten{false}, CandidateContinue{false}, CleanupHookTimedOut{false};
void HoldCandidateCleanup(resource_manager_test::PipelineLifecyclePhase phase) noexcept {
    using Phase = resource_manager_test::PipelineLifecyclePhase;
    std::atomic<bool>* release = nullptr;
    if (phase == Phase::CandidateCleanupStarted) {
        CleanupStarted.store(true);
        release = &CleanupContinue;
    } else if (phase == Phase::CandidateFileWritten) {
        CandidateWritten.store(true);
        release = &CandidateContinue;
    } else if (phase == Phase::CandidateCleanupEnumerated) {
        CleanupEnumerated.store(true);
    }
    if (!release) return;
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!release->load() && std::chrono::steady_clock::now() < until)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if (!release->load()) CleanupHookTimedOut.store(true);
}
struct CandidateCleanupHook final {
    explicit CandidateCleanupHook(bool enabled) : Enabled(enabled) {
        if (!Enabled) return;
        CleanupStarted = false; CleanupContinue = false; CleanupEnumerated = false;
        CandidateWritten = false; CandidateContinue = false; CleanupHookTimedOut = false;
        resource_manager_test::SetPipelineLifecycleHook(&HoldCandidateCleanup);
    }
    ~CandidateCleanupHook() {
        if (!Enabled) return;
        CleanupContinue = true; CandidateContinue = true;
        resource_manager_test::SetPipelineLifecycleHook(nullptr);
    }
    bool Enabled;
};
void Require(bool value, std::string_view message) {
    if (!value) {
        // A failed teardown during unwinding can mask the original assertion.
        std::cerr << "Resource test assertion failed: " << message << std::endl;
        throw std::runtime_error(std::string(message));
    }
}
template<class T> void Success(const Result<T>& value, const char* operation) {
    Require(bool(value), value ? operation : std::string(operation) + ": " + std::string(value.GetError().Code()) + " " + std::string(value.GetError().Message()));
}
// A fixture must return the callback's live guards before unwinding its scope.
// This uses the same EndExecution cleanup as the actual Command bridge.
struct ScopeExecutionCleanup final {
    std::shared_ptr<ResourceLoadScope> Scope;
    abi::ExecutionContextIdentity Execution;
    void Finish() noexcept { if (Scope) Scope->EndExecution(Execution); Scope.reset(); }
    ~ScopeExecutionCleanup() { Finish(); }
};
void Environment(const char* name, const char* value) {
#ifdef _WIN32
    _putenv_s(name, value ? value : "");
#else
    if (value) setenv(name, value, 1); else unsetenv(name);
#endif
}
std::string Hex(std::uint64_t value) {
    std::ostringstream out; out << std::hex << value;
    auto text = out.str(); return std::string(16 - text.size(), '0') + text;
}

// Inspect only fixture metadata to author its schema-6 manifest. The actual
// test below loads a separate shadow copy through the normal ModuleManager.
void Manifest(const std::filesystem::path& binary, const std::filesystem::path& path,
              bool sdkConsumer = false, bool singleGeneration = false) {
    auto library = NativeLibrary::Open(binary); Success(library, "open fixture metadata");
    auto symbol = library.Value().FindSymbol(TYE_MODULE_BOOTSTRAP_ENTRY); Success(symbol, "load entry");
    using Entry = TyeModuleBootstrapFunctionV1;
    Entry entry{}; auto address = symbol.Value(); std::memcpy(&entry, &address, sizeof(entry));
    TyeAbiModuleLoadHost host{};
    host.StructSize = sizeof(host); host.AbiVersion = TYE_MODULE_ABI_VERSION;
    host.ContractHash = TYE_ABI_MODULE_HOST_CONTRACT_HASH;
    host.Extensions.StructSize = sizeof(host.Extensions);
    host.Extensions.InterfaceId = TYE_ABI_HOST_EXTENSION_QUERY_INTERFACE_ID;
    host.Extensions.Scope = TYE_ABI_HOST_SCOPE_MODULE_LOAD;
    host.Extensions.QueryExtension = [](void*, const TyeAbiHostExtensionRequest*, void*, uint32_t, TyeAbiModuleError*) -> uint32_t { return 0; };
    if (sdkConsumer) {
        // Read-only metadata inspection with a complete C++ export Host prefix;
        // no objects are created and no services are granted by this callback.
        host.Owner.Module = {1, 1}; host.Owner.CodeGeneration = 1;
        host.Extensions.InterfaceVersion = TYE_ABI_HOST_EXTENSION_QUERY_VERSION;
        host.Extensions.ContractHash = TYE_ABI_HOST_EXTENSION_QUERY_CONTRACT_HASH;
        host.Extensions.Lifetime = TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK;
        host.Extensions.Context = &host;
    }
    TyeModuleRootV15 module{}; TyeAbiModuleError error{};
    const auto bootstrap = test::ModuleBootstrap(host);
    Environment("TYE_TEST_SDK_METADATA", "1");
    const auto inspected = entry(&bootstrap, &module, sizeof(module), &error);
    Environment("TYE_TEST_SDK_METADATA", nullptr);
    Require(inspected != 0, "inspect C fixture descriptor");
    const auto input = test::ModuleManifestInput(module, binary.filename().string(), singleGeneration ? 1u : 0u);
    std::ofstream out(path);
    out << abi::WriteModuleManifestV10(input);
    if (module.Instance && module.Destroy) module.Destroy(module.Instance);
    Require(bool(out), "write schema10 fixture manifest");
}

void TestConfigurationTransactions(ResourceManager& resources, const ResourceManagerConfig& config,
    const abi::ResourceHostApi& host, ModuleGenerationOwner owner, std::shared_ptr<const void> pin, bool stableView = false) {
    const auto deadline = [] { return std::chrono::steady_clock::now() + std::chrono::seconds(2); };
    auto candidate = config;
    candidate.AssetRoot = config.AssetRoot.parent_path() / "CandidateAssets";
    candidate.CacheRoot = config.CacheRoot.parent_path() / "CandidateCache";
    std::filesystem::create_directories(candidate.AssetRoot);
    std::ofstream(candidate.AssetRoot / "shared.fbx") << "9\n";
    TyeAbiResourceLoadRequestV1 request{};
    request.StructSize = sizeof(request); request.StableType = StableTypeIdOf<fake_data::Mesh>();
    request.Address = {"shared.fbx", 10};
    const auto finish = [&](ResourceConfigurationTransaction& transaction, bool commit) {
        const auto until = deadline();
        for (;;) {
            auto result = commit ? transaction.TryCommit(until) : transaction.TryAbort(until);
            Success(result, "configuration control progress");
            if (!result.Value().RetirementPending) return result.Value().Phase;
            Require(std::chrono::steady_clock::now() < until, "configuration retirement did not complete within fixture bound");
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    };
    for (auto policy : {TYE_ABI_RESOURCE_LOAD_INDEPENDENT, TYE_ABI_RESOURCE_LOAD_SHARED_READ_ONLY}) {
        request.Policy = policy;
        auto old = CreateResourceLoadScope(host, owner, {991, 1, 1}, pin);
        Success(old, "old unprepared configuration scope");
        Success(old.Value()->Declare(request), "old declaration before configuration claim");
        auto prepared = resources.PrepareStartupConfiguration(candidate);
        Success(prepared, "prepare retained candidate configuration");
        auto transaction = std::move(prepared).Value();
        EventLog foreignEvents;
        ResourceManager foreign(foreignEvents, test::ExplicitResourceBudget());
        const auto foreignAuthorization = foreign.ValidateConfigurationAuthority(transaction.BindAuthority());
        Require(!foreignAuthorization && foreignAuthorization.GetError().Code() == "resource.configuration_authority_expired",
            "configuration authority cannot authorize a different Manager/provider");
        const auto duplicate = resources.PrepareStartupConfiguration(candidate);
        Require(!duplicate && duplicate.GetError().Code() == "resource.configuration_busy", "only one retained configuration slot is allowed");
        Success(transaction.ActivateForBind(deadline()), "activate candidate for explicit Bind");
        auto oldPrepare = old.Value()->Prepare();
        Require(!oldPrepare && oldPrepare.GetError().Code() == "resource.configuration_busy", "old declaration cannot prepare against candidate configuration");
        auto typed = resources.Load<fake_data::Mesh>("shared.fbx");
        Require(!typed && typed.GetError().Code() == "resource.configuration_busy", "ordinary typed Load cannot bypass explicit configuration authority");
        auto refresh = resources.PrepareResourceUpdates();
        Require(!refresh && refresh.GetError().Code() == "resource.configuration_busy", "ordinary prepare cannot enter candidate configuration");
        Require(resources.TryCommitResourceUpdatesAtEpochBoundary().ErrorCode == MakeTypeId("resource.configuration_busy"),
            "Epoch publication cannot enter candidate configuration");
        resources.RequestResourceRefresh();
        auto scope = CreateResourceLoadScope(host, owner, {992, 1, 1}, pin, transaction.BindAuthority());
        Success(scope, "Host-authorized candidate scope");
        auto token = scope.Value()->Declare(request); Success(token, "candidate resource declaration");
        if (stableView) {
            TyeAbiResourceViewRequestV1 view{};
            view.StructSize = sizeof(view); view.Acquisition = token.Value();
            view.StableType = request.StableType; view.Access = TYE_ABI_ACCESS_READ;
            view.Key = {TEST_MESH_VIEW_ID, TEST_MESH_VIEW_HASH, 1, 0};
            Success(scope.Value()->DeclareView(view), "candidate module-owned view declaration");
        }
        Success(scope.Value()->Prepare(), "candidate synchronous import while services are dormant");
        Success(scope.Value()->Resolve(token.Value()), "candidate resource resolves before commit");
        const abi::ExecutionContextIdentity execution{992, 1, 992, 1, 1};
        ScopeExecutionCleanup executionCleanup{scope.Value(), execution};
        std::optional<TyeAbiResourceViewV1> guard;
        if (stableView) {
            auto borrowed = scope.Value()->BorrowView(token.Value(), execution); Success(borrowed, "candidate module-owned view guard");
            guard = borrowed.Value();
        }
        const auto begin = std::chrono::steady_clock::now();
        auto blocked = transaction.TryAbort(begin + std::chrono::milliseconds(5));
        Success(blocked, "abort with retained candidate holding");
        Require(blocked.Value().Phase == ResourceConfigurationPhase::Aborting && blocked.Value().RetirementPending &&
            std::chrono::steady_clock::now() - begin < std::chrono::milliseconds(200),
            "Abort must retain candidate owners and return bounded pending");
        auto revoked = CreateResourceLoadScope(host, owner, {993, 1, 1}, pin, transaction.BindAuthority());
        Require(!revoked && revoked.GetError().Code() == "resource.configuration_authority_expired", "aborted authority cannot mint another scope");
        scope.Value()->Cancel();
        if (guard) {
            auto guardBlocked = transaction.TryAbort(std::chrono::steady_clock::now() + std::chrono::milliseconds(5));
            Require(guardBlocked && guardBlocked.Value().RetirementPending && resources.DiagnosticSnapshot().ActivePayloadLeases == 1,
                "cancelled scope cannot refund the still-live module-owned guard or complete Abort");
            Success(scope.Value()->ReleaseView({guard->Token.Id, guard->Token.Provider}, execution), "return candidate view guard after cancellation");
        }
        executionCleanup.Finish();
        scope.Value().reset(); old.Value().reset();
        Require(finish(transaction, false) == ResourceConfigurationPhase::Aborted, "Abort restores old configuration");
        Require(finish(transaction, false) == ResourceConfigurationPhase::Aborted, "duplicate Abort is idempotent");
        Require(resources.CountActive() == 0, "candidate slots retire before old configuration is restored");
        auto restored = CreateResourceLoadScope(host, owner, {995, 1, 1}, pin); Success(restored, "restored old scope");
        Success(restored.Value()->Declare(request), "restored old request");
        Success(restored.Value()->Prepare(), "old importer/catalog remain usable after Abort");
        restored.Value()->Cancel(); restored.Value().reset(); resources.PumpScopedLoads();
    }
    if (!stableView) {
        // Existing cooperative work is not cancelled merely because a new
        // configuration attempts to claim the boundary.
        const auto source = config.AssetRoot / "old-block.fbx";
        std::ofstream(source) << "BLOCK";
        auto old = CreateResourceLoadScope(host, owner, {996, 1, 1}, pin); Success(old, "in-flight old scope");
        auto blocking = request; blocking.Address = {"old-block.fbx", 13};
        Success(old.Value()->Declare(blocking), "in-flight old declaration");
        auto imported = Result<void>::Failure("pending", "pending");
        std::jthread worker([&] { imported = old.Value()->Prepare(); });
        const auto enteredDeadline = deadline();
        while (!std::filesystem::exists(source.string() + ".entered") && std::chrono::steady_clock::now() < enteredDeadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        const bool entered = std::filesystem::exists(source.string() + ".entered");
        auto rejected = resources.PrepareStartupConfiguration(candidate);
        std::ofstream(source.string() + ".release").put('1');
        worker.join();
        Require(entered && !rejected && rejected.GetError().Code() == "resource.configuration_busy" && imported,
            "in-flight old import blocks configuration admission without being cancelled");
        old.Value()->Cancel(); old.Value().reset(); resources.PumpScopedLoads();
        for (bool cooperative : {true, false}) {
            const std::string name = cooperative ? "cooperative.fbx" : "uncooperative.fbx";
            const auto path = candidate.AssetRoot / name;
            std::ofstream(path) << (cooperative ? "BLOCK" : "BLOCK_UNCOOPERATIVE");
            auto state = resources.PrepareStartupConfiguration(candidate); Success(state, "prepare importing candidate");
            auto transaction = std::move(state).Value();
            Success(transaction.ActivateForBind(deadline()), "activate importing candidate");
            auto scope = CreateResourceLoadScope(host, owner, {997, 1, 1}, pin, transaction.BindAuthority());
            Success(scope, "importing candidate scope");
            blocking.Address = {name.data(), name.size()};
            Success(scope.Value()->Declare(blocking), "importing candidate declaration");
            std::atomic<bool> returned{false};
            auto result = Result<void>::Failure("pending", "pending");
            std::jthread import([&] { result = scope.Value()->Prepare(); returned.store(true, std::memory_order_release); });
            const auto entryDeadline = deadline();
            while (!std::filesystem::exists(path.string() + ".entered") && std::chrono::steady_clock::now() < entryDeadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            const bool didEnter = std::filesystem::exists(path.string() + ".entered");
            const auto begin = std::chrono::steady_clock::now();
            auto blocked = transaction.TryAbort(begin + std::chrono::milliseconds(5));
            const auto elapsed = std::chrono::steady_clock::now() - begin;
            bool autonomous = false;
            if (cooperative) {
                const auto returnDeadline = deadline();
                while (!returned.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < returnDeadline)
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                autonomous = returned.load(std::memory_order_acquire);
            }
            std::ofstream(path.string() + ".release").put('1');
            import.join();
            Require(didEnter && blocked && blocked.Value().RetirementPending && elapsed < std::chrono::milliseconds(200),
                "Abort returns bounded pending while the actual importer still owns its execution");
            Require(!cooperative || (autonomous && !result), "candidate importer must observe configuration cancellation before registry insertion");
            scope.Value()->Cancel(); scope.Value().reset();
            Require(finish(transaction, false) == ResourceConfigurationPhase::Aborted,
                "candidate importer return permits actual Abort completion");
        }
    }
    // Abandonment transfers cleanup to the existing Manager pump.
    std::shared_ptr<ResourceLoadScope> abandonedScope;
    TyeAbiOpaqueHandle abandonedToken{};
    {
        auto prepared = resources.PrepareStartupConfiguration(candidate); Success(prepared, "prepare abandoned candidate");
        auto transaction = std::move(prepared).Value();
        Success(transaction.ActivateForBind(deadline()), "activate abandoned candidate");
        auto scope = CreateResourceLoadScope(host, owner, {999, 1, 1}, pin, transaction.BindAuthority());
        Success(scope, "abandoned candidate scope");
        abandonedScope = std::move(scope).Value();
        auto token = abandonedScope->Declare(request); Success(token, "abandoned candidate demand");
        abandonedToken = token.Value();
        Success(abandonedScope->Prepare(), "abandoned candidate preparation");
    }
    const auto revokedResolve = abandonedScope->Resolve(abandonedToken);
    Require(!revokedResolve && revokedResolve.GetError().Code() == "resource.configuration_authority_expired",
        "controller abandonment revokes fresh use immediately, before any retirement pump scans entries");
    abandonedScope->Cancel(); abandonedScope.reset();
    const auto until = deadline();
    while (!resources.InspectAsset("shared.fbx") && std::chrono::steady_clock::now() < until) {
        resources.RetireCommittedResourceUpdates();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    Success(resources.InspectAsset("shared.fbx"), "ordinary pump completes abandoned configuration");
    auto prepared = resources.PrepareStartupConfiguration(candidate); Success(prepared, "prepare committed candidate");
    auto transaction = std::move(prepared).Value();
    Success(transaction.ActivateForBind(deadline()), "activate committed candidate");
    auto expiredCommit = transaction.TryCommit(std::chrono::steady_clock::now());
    Require(!expiredCommit && expiredCommit.GetError().Code() == "resource.configuration_busy",
        "expired Commit must not cross its irreversible point");
    auto scope = CreateResourceLoadScope(host, owner, {994, 1, 1}, pin, transaction.BindAuthority());
    Success(scope, "scope retained across configuration commit");
    auto token = scope.Value()->Declare(request); Success(token, "committed scope declaration");
    Success(scope.Value()->Prepare(), "prepare committed scope resource");
    Require(finish(transaction, true) == ResourceConfigurationPhase::Committed, "configuration commit finishes");
    Require(finish(transaction, true) == ResourceConfigurationPhase::Committed, "duplicate Commit is idempotent");
    Require(finish(transaction, false) == ResourceConfigurationPhase::Committed, "Abort after Commit must not restore retired old configuration");
    Success(scope.Value()->Resolve(token.Value()), "Bind scope remains valid after Commit");
    scope.Value()->Cancel(); scope.Value().reset(); resources.PumpScopedLoads();
    Success(resources.Configure(config), "ordinary Configure shares transaction path");
}

void TestConfigurationCandidateCleanup(ResourceManager& resources, EventLog& events,
    const ResourceManagerConfig& config, const abi::ResourceHostApi& host,
    ModuleGenerationOwner owner, const std::shared_ptr<const void>& pin, bool interleave) {
    const auto deadline = [] { return std::chrono::steady_clock::now() + std::chrono::seconds(3); };
    auto candidate = config;
    candidate.AssetRoot = config.AssetRoot.parent_path() / (interleave ? "CleanupRaceAssets" : "CleanupAssets");
    candidate.CacheRoot = config.CacheRoot.parent_path() / (interleave ? "CleanupRaceCache" : "CleanupCache");
    candidate.Updates.MaxCacheMaintenanceRetries = 1;
    std::filesystem::create_directories(candidate.AssetRoot);
    std::ofstream(candidate.AssetRoot / "shared.fbx") << "4\n";
    const auto published = service::ResourceCachePath(candidate.CacheRoot, "shared.fbx");
    std::filesystem::create_directories(published.parent_path());
    const auto orphan = published.parent_path() / "orphan.fbx.tyeasset.candidate.999";
    if (!interleave) std::ofstream(orphan) << "unowned";
    const auto failuresBefore = events.Count("resource.cache_maintenance_failed");
    auto prepared = resources.PrepareStartupConfiguration(candidate); Success(prepared, "cleanup configuration prepare");
    auto transaction = std::move(prepared).Value();
    Success(transaction.ActivateForBind(deadline()), "cleanup configuration activate");
    TyeAbiResourceLoadRequestV1 request{};
    request.StructSize = sizeof(request); request.StableType = StableTypeIdOf<fake_data::Mesh>();
    request.Address = {"shared.fbx", 10}; request.Policy = TYE_ABI_RESOURCE_LOAD_SHARED_READ_ONLY;
    auto first = CreateResourceLoadScope(host, owner, {981, 1, 1}, pin, transaction.BindAuthority());
    Success(first, "cleanup shared scope");
    Success(first.Value()->Declare(request), "cleanup first declaration");
    Success(first.Value()->Prepare(), "cleanup first shared payload");
    auto original = service::ReadResourcePackage(published); Success(original, "cleanup original cache");
    std::ofstream(candidate.AssetRoot / "shared.fbx") << "7\n";
    auto secondPrepared = Result<void>::Failure("pending", "pending");
    std::jthread writer;
    CandidateCleanupHook hook(interleave);
    if (interleave) {
        const auto until = deadline();
        do {
            auto progress = transaction.TryCommit(until); Success(progress, "start cleanup before same-authority preparation");
            Require(progress.Value().Phase == ResourceConfigurationPhase::Committed && progress.Value().RetirementPending,
                "cleanup barrier must retain the Committed transaction");
            if (CleanupStarted.load()) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } while (std::chrono::steady_clock::now() < until);
        Require(CleanupStarted.load(), "candidate maintenance did not enter bounded startup barrier");
    }
    auto second = CreateResourceLoadScope(host, owner, {982, 1, 1}, pin, transaction.BindAuthority());
    Success(second, "cleanup second scope");
    auto missingSubresource = request;
    missingSubresource.Address = {"shared.fbx#Missing", 18};
    Success(second.Value()->Declare(missingSubresource), "cleanup second declaration");
    // EnsurePackage creates a real managed Pending before the subsequent
    // scoped-load admission/join. The second scope's result does not own it.
    if (interleave) {
        writer = std::jthread([&, scope = second.Value()] { secondPrepared = scope->Prepare(); });
        const auto waitFor = [&](const std::atomic<bool>& flag) {
            const auto until = deadline();
            while (!flag.load() && std::chrono::steady_clock::now() < until)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            return flag.load();
        };
        Require(waitFor(CandidateWritten), "same-authority prepare did not write candidate while startup was paused");
        // The file is now real, but its Pending has not been inserted yet.
        // Let the scanner enumerate it while the writer owns PipelineMutex.
        CleanupContinue = true;
        Require(waitFor(CleanupEnumerated), "startup must enumerate the candidate before Pending insertion");
        CandidateContinue = true;
        writer.join();
        Require(!CleanupHookTimedOut.load(), "cleanup interleave must use explicit handshakes, not hook timeout");
    } else secondPrepared = second.Value()->Prepare();
    Require(!secondPrepared && secondPrepared.GetError().Code() == "resource.subresource_not_found",
        "second scope must fail selection after installing the still-valid managed Pending");
    Require(resources.PendingResourceUpdateCount() == 1, "changed source must retain a real Pending before Commit");
    std::filesystem::path ownedPath;
    for (const auto& entry : std::filesystem::directory_iterator(published.parent_path()))
        if (entry.path().filename().string().starts_with(published.filename().string() + ".candidate."))
            ownedPath = entry.path();
    Require(!ownedPath.empty(), "real Pending must own a candidate file");
    auto expected = service::ReadResourcePackage(ownedPath); Success(expected, "cleanup prepared candidate cache");
    Require(expected.Value().SourceHash != original.Value().SourceHash &&
        expected.Value().Entries != original.Value().Entries, "candidate cache must contain changed source and payload");
    const auto until = deadline();
    for (;;) {
        auto progress = transaction.TryCommit(until); Success(progress, "cleanup configuration commit");
        if (!progress.Value().RetirementPending) break;
        Require(std::chrono::steady_clock::now() < until, "cleanup startup did not finish");
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const bool ownedSurvived = std::filesystem::exists(ownedPath);
    Require(!std::filesystem::exists(orphan), "genuinely orphaned candidate must still be cleaned");
    ResourceCommitReport report;
    const auto publishDeadline = deadline();
    do {
        report = resources.TryCommitResourceUpdatesAtEpochBoundary();
        if (report.CommittedSources != 0) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (std::chrono::steady_clock::now() < publishDeadline);
    Require(report.CommittedSources == 1, "cleanup regression must exercise real Epoch publication");
    resources.RetireCommittedResourceUpdates();
    bool persisted = false;
    const auto diskDeadline = deadline();
    do {
        auto disk = service::ReadResourcePackage(published);
        persisted = disk && disk.Value() == expected.Value();
        if (persisted) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (std::chrono::steady_clock::now() < diskDeadline);
    first.Value()->Cancel(); second.Value()->Cancel();
    first.Value().reset(); second.Value().reset(); resources.PumpScopedLoads();
    Require(ownedSurvived && persisted && events.Count("resource.cache_maintenance_failed") == failuresBefore,
        "startup deleted owned candidate or Promote failed: survived=" + std::to_string(ownedSurvived) +
        " persisted=" + std::to_string(persisted) + " maintenanceFailures=" +
        std::to_string(events.Count("resource.cache_maintenance_failed") - failuresBefore));
    Success(resources.Configure(config), "restore configuration after candidate cleanup regression");
}

struct ColdExternalCommand {
    std::size_t* Runs;
    void Bind(CommandBindContext&) {}
    CommandResult Run(CommandRunContext&) { ++*Runs; return CommandResult::Success(); }
};
int ColdFailurePhase = -1;
Scheduler* ColdScheduler = nullptr;
WorldManager* ColdWorlds = nullptr;
std::optional<RuntimePlanResourceLayout> ColdHeldLayout;
ModuleGenerationOwner ColdHeldOwner;
bool ColdRunRejected = false;
bool ColdStartupProbe(runtime_control_test::StartupPhase phase) noexcept {
    if (phase == runtime_control_test::StartupPhase::DefinitionsLoaded && ColdScheduler) {
        auto run = ColdScheduler->Run(1);
        ColdRunRejected = !run && run.GetError().Code() == "scheduler.cold_startup_busy";
    }
    if (ColdFailurePhase == 7 && phase == runtime_control_test::StartupPhase::Bound) {
        try {
            auto plan = ColdWorlds->BuildRuntimePlanSnapshot();
            if (plan) for (const auto& unit : plan.Value()->Units()) {
                for (const auto& layout : unit->Publication().ResourceLayouts) {
                    if (!layout.TryClaim(layout.ValidationContext, layout.Owner, layout.LayoutRevision)) continue;
                    ColdHeldLayout = layout;
                    if (!unit->Publication().ModulePins.empty()) ColdHeldOwner = unit->Publication().ModulePins.front().Owner;
                    return true;
                }
            }
        } catch (...) {}
        return true;
    }
    return static_cast<int>(phase) == ColdFailurePhase;
}

void TestColdAdmission(bool epochPreparation, bool queuePublication) {
    EventLog events;
    ResourceManager resources(events, test::ExplicitResourceBudget());
    ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport()); modules.BindResourceManager(resources);
    WorldManager worlds(events);
    Executor executor;
    Scheduler scheduler(executor, events);
    Success(scheduler.RegisterRootSystemHost(worlds.GetStaticSystemHost()), "admission root");
    Success(scheduler.RegisterScopeProvider(worlds.ScopeProvider()), "admission scope");
    Success(worlds.BindSchedulerTopology(scheduler.TopologyCallbacks()), "admission topology");
    Success(scheduler.SetEpochBoundaryHandler({&worlds, [](void*) noexcept {}, [](void*) noexcept {}, {},
        [](void*) noexcept { return true; }}), "admission boundary");
    Success(scheduler.Run(1), "admission baseline graph");
    RuntimeControl runtime(resources, modules, worlds, scheduler, events);
    Result<RuntimeStartupState> started = Result<RuntimeStartupState>::Failure("pending", "pending");
    if (epochPreparation) {
        struct Probe { RuntimeControl& Runtime; Result<RuntimeStartupState>& Started; } probe{runtime, started};
        Success(scheduler.Run(1, {&probe, [](void* context) noexcept {
            auto& p = *static_cast<Probe*>(context);
            p.Started = p.Runtime.Start(RuntimeAssemblyPlan{});
            return true;
        }}), "existing Run preparation must survive rejected cold Start");
    } else {
        auto plan = worlds.BuildRuntimePlanSnapshot(); Success(plan, "external publication plan");
        auto ticket = scheduler.SubmitPlan(plan.Value()); Success(ticket, "external build");
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (scheduler.QueryBuild(ticket.Value()).State == ExecutionBuildState::Pending && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        Require(scheduler.QueryBuild(ticket.Value()).State == ExecutionBuildState::Ready, "external build becomes ready");
        if (queuePublication) Success(scheduler.QueuePublication(ticket.Value()), "external queue");
        const auto revision = scheduler.PublicationRevision();
        started = runtime.Start(RuntimeAssemblyPlan{});
        Require(scheduler.PublicationRevision() == revision, "rejected Start cannot publish another owner's ticket");
        Success(runtime.Stop(), "rejected startup owner cleanup");
        if (!queuePublication) Success(scheduler.QueuePublication(ticket.Value()), "external ready owner remains valid");
        Success(scheduler.Run(1), "external publication after rejected startup Stop");
        Require(scheduler.QueryBuild(ticket.Value()).State == ExecutionBuildState::Published,
            "failed startup Stop must not cancel another publication");
    }
    Require(!started && started.GetError().Code() == "scheduler.cold_startup_busy",
        "cold Start must fail structurally during Epoch preparation/other publication");
    Success(runtime.Stop(), "admission final Stop");
    Require(runtime.Snapshot().State == RuntimeControlState::Stopped,
        "rejected cold Start must retire its coordinator after Stop");
}

void RunColdStartup(const std::filesystem::path& root, char** argv, bool staticScope, int failurePhase, bool noResources = false) {
    std::cerr << "cold startup case=" << root.filename().string() << '\n';
    std::filesystem::create_directories(root / "OldAssets");
    std::filesystem::create_directories(root / "Assets");
    std::ofstream(root / "OldAssets/old.fbx") << "3\n";
    std::ofstream(root / "Assets/shared.fbx") << "5\n";
    const auto binary = root / std::filesystem::path(argv[1]).filename();
    std::filesystem::copy_file(argv[1], binary);
    Environment("TYE_TEST_CODEC_STATIC", staticScope ? "1" : nullptr);
    Environment("TYE_TEST_RESOURCE_LOAD_TYPE", fake_data::Mesh::TyeStableTypeName);
    Environment("TYE_TEST_RESOURCE_LOAD_ADDRESS", "shared.fbx");
    Manifest(binary, root / "module.json");
    ResourceManagerConfig old;
    old.AssetRoot = root / "OldAssets"; old.CacheRoot = root / "OldCache"; old.Updates.Watch = false;
    old.DataCatalogs = {{"tye.fake.primary_data", "fake-primary-data-build-1", argv[3]},
        {"tye.fake.secondary_data", "fake-secondary-data-build-1", argv[4]}};
    old.Importers = {{"tye.fake_fbx", "fake-fbx-build-1", "1.0.0", argv[2], {".fbx"}}};
    old.Representations.push_back({StableTypeIdOf<fake_data::Mesh>(), MakeTypeId("test.mesh.representation"),
        MakeTypeId("test.mesh.recipe"), "tye.fake.primary_data"});
    EventLog events;
    ResourceManager resources(events, test::ExplicitResourceBudget());
    Success(test::RegisterLocalResourceCodecs(resources), "old local codec");
    Success(resources.Configure(old), "external old configuration");
    ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport()); modules.BindResourceManager(resources);
    WorldManager worlds(events); worlds.BindCapabilityContext(modules.Capabilities());
    Success(worlds.GetStaticSystemHost().ProvideContext(modules.Capabilities()), "startup capability context");
    Executor executor;
    Scheduler scheduler(executor, events);
    Success(scheduler.RegisterRootSystemHost(worlds.GetStaticSystemHost()), "cold root");
    Success(scheduler.RegisterScopeProvider(worlds.ScopeProvider()), "cold scope");
    Success(worlds.BindSchedulerTopology(scheduler.TopologyCallbacks()), "cold topology");
    Success(scheduler.SetEpochBoundaryHandler({&worlds, [](void*) noexcept {}, [](void*) noexcept {}, {},
        [](void*) noexcept { return true; }}), "cold boundary");
    auto external = worlds.CreateWorld("external", ValidationMode::Safe, WorldModuleMode::Manual);
    Success(external, "external World");
    std::size_t runs = 0;
    auto update = worlds.GetStaticSystemHost().BeginUpdate();
    Success(update.Bind<ColdExternalCommand>(CommandSpec{.Name = "External"}, ColdExternalCommand{&runs}), "external command");
    Success(update.Commit(), "external graph command");
    Success(scheduler.Run(1), "old graph run");
    std::shared_ptr<const RuntimePlanUnit> externalUnit;
    if (staticScope) {
        auto plan = worlds.BuildRuntimePlanSnapshot(); Success(plan, "external immutable plan");
        RuntimePlanSnapshotBuilder builder;
        for (const auto& unit : plan.Value()->Units()) Success(builder.AddUnit(unit), "baseline unit");
        for (const auto& relation : plan.Value()->Relations()) Success(builder.AddRelation(relation), "baseline relation");
        const PlanUnitId externalId{MakeTypeId("test.cold.external.unit"), 1, 1};
        CommandPackage<SchedulerCommand> empty;
        empty.SourceHost = 990; empty.SourceRevision = 1;
        const ExecutionPlanVersion version{1, 1, 1};
        const auto fingerprint = MakePlanUnitFingerprint(externalId, {1}, version, empty);
        auto made = RuntimePlanUnit::Create(externalId, {1},
            fingerprint, version, {}, std::move(empty));
        Success(made, "external non-World plan unit"); externalUnit = made.Value();
        Success(builder.AddUnit(externalUnit), "append external unit");
        auto composite = builder.Finish(100, {100, 100, 100}); Success(composite, "external generation 100");
        auto ticket = scheduler.SubmitPlan(composite.Value()); Success(ticket, "external immutable build");
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (scheduler.QueryBuild(ticket.Value()).State == ExecutionBuildState::Pending && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        Success(scheduler.QueuePublication(ticket.Value()), "external immutable queue");
        Success(scheduler.Run(1), "external immutable publication");
    }
    const auto runsBefore = runs;
    const auto before = scheduler.PublicationRevision();
    RuntimeControl runtime(resources, modules, worlds, scheduler, events);
    RuntimeAssemblyPlan plan;
    if (!noResources) {
        plan.Storage.ModuleShadowRoot = root / "shadow";
        plan.Modules = {{root / "module.json", true}};
        if (staticScope) plan.StaticInstall = {"test.abi13.c_fixture"};
        else plan.Worlds = {{"new", "startup", ValidationMode::Safe, {"test.abi13.c_fixture"}, {}, true}};
        plan.Resources = old;
        plan.Resources->AssetRoot = root / "Assets"; plan.Resources->CacheRoot = root / "Cache";
        plan.Resources->Representations.front().ProviderModuleId = "test.abi13.c_fixture";
        plan.Resources->Representations.front().CodecId = MakeTypeId("test.mesh.codec");
    }
    if (failurePhase == 8) Environment("TYE_TEST_RESOURCE_LOAD_ADDRESS", "missing.fbx");
    if (failurePhase == 9) plan.Modules.front().Manifest = root / "missing.json";
    if (failurePhase == 10) plan.Resources->DataCatalogs.front().LibraryPath = root / "missing-catalog.dylib";
    if (failurePhase == 11) Environment("TYE_TEST_CODEC_FAIL_START", "1");
    ColdScheduler = &scheduler; ColdWorlds = &worlds; ColdFailurePhase = failurePhase; ColdRunRejected = false;
    runtime_control_test::SetStartupHook(&ColdStartupProbe);
    const auto started = runtime.Start(plan);
    Environment("TYE_TEST_CODEC_FAIL_START", nullptr);
    if (!started) std::cerr << "cold startup result=" << started.GetError().Code() << ": " << started.GetError().Message() << '\n';
    runtime_control_test::SetStartupHook(nullptr); ColdScheduler = nullptr; ColdWorlds = nullptr;
    if (failurePhase != 9 && failurePhase != 11)
        Require(ColdRunRejected, "Run must reject while cold owner is preparing");
    const auto stop = [&] {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        auto result = runtime.Stop();
        while (!result && std::chrono::steady_clock::now() < deadline) {
            resources.RetireCommittedResourceUpdates();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            result = runtime.Stop();
        }
        Success(result, "cold owner stop/pump");
    };
    if (failurePhase >= 0) {
        Require(!started, "injected startup preparation must fail");
        if (failurePhase == 7) {
            const auto blocked = runtime.Stop();
            const bool retained = ColdHeldLayout && ColdHeldOwner.IsValid() && !blocked &&
                runtime.Snapshot().State == RuntimeControlState::StoppingBlocked && modules.IsLoaded(ColdHeldOwner.Module) &&
                modules.GetCodeGeneration(ColdHeldOwner.Module) == ColdHeldOwner.CodeGeneration &&
                scheduler.PublicationRevision() == before;
            if (ColdHeldLayout) ColdHeldLayout->ReleaseClaim(ColdHeldLayout->ValidationContext);
            ColdHeldLayout.reset();
            Require(retained, "blocked layout claim must retain original startup owner/provider without publishing");
        }
        stop();
        Require(runtime.Snapshot().State == RuntimeControlState::Stopped,
            "failed cold Start must fully retire its coordinator");
        Success(runtime.Stop(), "failed cold Start idempotent Stop");
        Require(scheduler.PublicationRevision() == before && worlds.IsActive(external.Value()),
            "failed startup changed external graph/World");
        Success(scheduler.Run(1), "external graph after failed Start/Stop");
        Require(runs == runsBefore + 1, "failed startup must retain original executable command");
    } else {
        if (!started) stop();
        Success(started, "production cold Start");
        Require(scheduler.PublicationRevision() == before + 1, "Start must publish exactly once");
        resources.RetireCommittedResourceUpdates();
        auto run = scheduler.Run(1); Success(run, "published cold Command");
        Require(!run.Value().CoreFatal && !run.Value().Failed && runs == runsBefore + 1,
            "new resource Command and external Command must run together");
        Require(worlds.IsActive(external.Value()), "successful startup must preserve external World");
        if (externalUnit) {
            auto active = scheduler.SnapshotActivePlanUnits(); Success(active, "composed active units");
            Require(std::find(active.Value().begin(), active.Value().end(), externalUnit) != active.Value().end(),
                "cold composition must retain external non-World units");
            auto next = worlds.BuildRuntimePlanSnapshot(); Success(next, "World next plan identity");
            Require(next.Value()->Generation() > 100, "cold adoption must advance World plan identity beyond foreign baseline");
        }
    }
    if (failurePhase >= 0 || noResources) {
        auto oldLoad = resources.Load<fake_data::Mesh>("old.fbx"); Success(oldLoad, "old configuration still resolves original source");
        Success(resources.Release(oldLoad.Value()), "release old proof");
    }
    if (failurePhase < 0) stop();
    Environment("TYE_TEST_CODEC_STATIC", nullptr);
}

void Run(const std::filesystem::path& root, char** argv, bool moduleCodec, bool localFallback = false) {
    std::filesystem::create_directories(root / "Assets");
    std::ofstream(root / "Assets/shared.fbx") << "5\n";
    const auto binary = root / std::filesystem::path(argv[1]).filename();
    std::filesystem::copy_file(argv[1], binary);
    Manifest(binary, root / "module.json");
    ResourceManagerConfig config;
    config.AssetRoot = root / "Assets"; config.CacheRoot = root / "Cache";
    config.Updates.Watch = false;
    config.DataCatalogs = {{"tye.fake.primary_data", "fake-primary-data-build-1", argv[3]},
        {"tye.fake.secondary_data", "fake-secondary-data-build-1", argv[4]}};
    config.Importers = {{"tye.fake_fbx", "fake-fbx-build-1", "1.0.0", argv[2], {".fbx"}}};
    config.Representations.push_back({StableTypeIdOf<fake_data::Mesh>(), MakeTypeId("test.mesh.representation"),
        MakeTypeId("test.mesh.recipe"), "tye.fake.primary_data"});
    EventLog events;
    ResourceManager resources(events, test::ExplicitResourceBudget());
    if (!moduleCodec || localFallback) Success(test::RegisterLocalResourceCodecs(resources), "local codec configuration");
    const auto trace = root / "codec.trace";
    const auto readTrace = [&]() {
        std::ifstream stream(trace);
        return std::string(std::istreambuf_iterator<char>(stream), {});
    };
    if (moduleCodec) {
        Environment("TYE_TEST_CODEC_TRACE", trace.c_str());
        config.Representations.front().ProviderModuleId = "test.abi13.c_fixture";
        config.Representations.front().CodecId = MakeTypeId("test.mesh.codec");
    }
    ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport()); modules.BindResourceManager(resources);
    const auto loadModule = [&]() { return modules.LoadDefinitions(ModuleLoadRequest{
        .ShadowDirectory = root / "shadow", .InterfaceId = abi::RuntimeModuleInterfaceId,
        .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
        .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor), .WatchSource = false,
        .ManifestPath = root / "module.json"}); };
    if (moduleCodec) {
        Environment("TYE_TEST_CODEC_FAIL_START", "1");
        const auto rejected = loadModule();
        Environment("TYE_TEST_CODEC_FAIL_START", nullptr);
        Require(!rejected && readTrace() == "GX", "failed initial load must withdraw registration before owner disappears");
        { std::ofstream reset(trace, std::ios::trunc); }
    }
    auto loaded = loadModule();
    Success(loaded, "normal module discovery");
    Success(resources.Configure(config), "canonical provider configuration");
    if (moduleCodec) {
        Require(readTrace() == "G", "registration must not decode or retain a live object");
        const auto release = root / "decode.release";
        Environment("TYE_TEST_CODEC_RELEASE", release.c_str());
        auto independent = Result<Handle<fake_data::Mesh>>::Failure("pending", "pending");
        std::jthread decode([&] { independent = resources.Load<fake_data::Mesh>("shared.fbx"); });
        const auto enteredDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (readTrace() != "GD" && std::chrono::steady_clock::now() < enteredDeadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        Require(readTrace() == "GD", "codec Decode did not enter within the fixture bound");
        auto decoding = modules.PreflightUnload(loaded.Value());
        Require(!decoding && decoding.GetError().Code() == "module.generation_busy", "in-flight Decode must block owner revocation");
        { std::ofstream ready(release); ready << "ready"; }
        decode.join();
        Environment("TYE_TEST_CODEC_RELEASE", nullptr);
        Success(independent, "module-owned independent payload");
        auto busy = modules.PreflightUnload(loaded.Value());
        Require(!busy && busy.GetError().Code() == "module.generation_busy" && readTrace() == "GD",
            "actual codec object must retain Context and block owner unload");
        auto native = resources.Read(independent.Value());
        Require(!native && native.GetError().Code() == "resource.data_schema_mismatch",
            "Host-local same-sized T must not borrow a module's native object");
        Success(resources.Release(independent.Value()), "release independent codec object");
        Require(readTrace() == "GDR", "codec Destroy must finish before module Context destruction");
    }
    auto definition = modules.AcquireDefinition(loaded.Value()); Success(definition, "module definition");
    if (!moduleCodec) TestConfigurationTransactions(resources, config, definition.Value().ResourceHost(),
        definition.Value().Owner(), definition.Value().CodeLifetime());
    if (!moduleCodec) for (bool interleave : {false, true})
        TestConfigurationCandidateCleanup(resources, events, config, definition.Value().ResourceHost(),
            definition.Value().Owner(), definition.Value().CodeLifetime(), interleave);
    if (moduleCodec) {
        auto scope = CreateResourceLoadScope(definition.Value().ResourceHost(), definition.Value().Owner(),
            {991, 1, 1}, definition.Value().CodeLifetime()); Success(scope, "foreign native test scope");
        TyeAbiResourceLoadRequestV1 load{};
        load.StructSize = sizeof(load); load.Policy = TYE_ABI_RESOURCE_LOAD_SHARED_READ_ONLY;
        load.StableType = StableTypeIdOf<fake_data::Mesh>(); load.Address = {"shared.fbx", 10};
        auto token = scope.Value()->Declare(load); Success(token, "foreign native declaration");
        TyeAbiResourceNativeRequestV1 native{};
        native.StructSize = sizeof(native); native.Acquisition = token.Value();
        native.StableType = load.StableType; native.NativeType = resource_detail::NativeTypeToken<fake_data::Mesh>();
        native.PayloadSize = sizeof(fake_data::Mesh); native.PayloadAlignment = alignof(fake_data::Mesh);
        native.Access = TYE_ABI_ACCESS_WRITE;
        Require(!scope.Value()->DeclareNative(native), "shared acquisition rejects native write declaration");
        native.Access = TYE_ABI_ACCESS_READ;
        Success(scope.Value()->DeclareNative(native), "record native contract before payload exists");
        auto foreign = scope.Value()->Prepare();
        Require(!foreign && foreign.GetError().Code() == "resource.native_owner_mismatch",
            "same name/size Host type token cannot borrow a module-owned payload");
        scope.Value().reset(); resources.PumpScopedLoads();
        Require(resources.DiagnosticSnapshot().ActivePayloadBindings == 0 && resources.CountActive() == 0,
            "rejected native preparation must return bindings and resources");
        Require(readTrace() == "GDRDR", "foreign native rejection must destroy its prepared object without retiring the provider");
    }
    Require(definition.Value().Descriptor().Async.RequiredFeatures.empty(), "resource loads do not need Async grant");
    WorldManager worlds(events);
    worlds.BindCapabilityContext(modules.Capabilities());
    Success(worlds.GetStaticSystemHost().ProvideContext(modules.Capabilities()), "capability context");
    Executor executor;
    Scheduler scheduler(executor, events);
    Success(scheduler.RegisterRootSystemHost(worlds.GetStaticSystemHost()), "root");
    Success(scheduler.RegisterScopeProvider(worlds.ScopeProvider()), "scopes");
    Success(worlds.BindSchedulerTopology(scheduler.TopologyCallbacks()), "topology");
    Success(scheduler.SetEpochBoundaryHandler({&worlds, [](void*) noexcept {}, [](void*) noexcept {}, {},
        [](void*) noexcept { return true; }}), "boundary");
    auto world = worlds.CreateWorld("C resource loads", ValidationMode::Safe, WorldModuleMode::Manual);
    Success(world, "World");
    Success(worlds.GetWorldSystemHost(world.Value())->ProvideContext(modules.Capabilities()), "World capability context");
    Environment("TYE_TEST_RESOURCE_LOAD_TYPE", fake_data::Mesh::TyeStableTypeName);
    Environment("TYE_TEST_RESOURCE_LOAD_ADDRESS", "missing.fbx");
    auto missing = worlds.PrepareInstall(world.Value(), definition.Value().Owner(), definition.Value().ResourceHost(),
        definition.Value().Descriptor(), definition.Value().CodeLifetime());
    if (missing) {
        auto plan = worlds.BuildCandidatePlan(missing.Value());
        Require(!plan, "missing resource must reject candidate graph");
        Require(plan.GetError().Message().find("missing.fbx") != std::string::npos,
            "missing-resource rejection must reach the actual source preparation path: " + std::string(plan.GetError().Message()));
        worlds.Cancel(missing.Value());
    } else {
        Require(missing.GetError().Message().find("missing.fbx") != std::string::npos,
            "missing-resource rejection must reach the actual source preparation path: " + std::string(missing.GetError().Message()));
    }
    Require(resources.CountActive() == 0, "failed candidate has no prepared resource");
    Environment("TYE_TEST_RESOURCE_LOAD_ADDRESS", "shared.fbx");
    auto candidate = worlds.PrepareInstall(world.Value(), definition.Value().Owner(), definition.Value().ResourceHost(),
        definition.Value().Descriptor(), definition.Value().CodeLifetime());
    Success(candidate, "resource module installation");
    auto plan = worlds.BuildCandidatePlan(candidate.Value()); Success(plan, "prepared resource graph");
    std::size_t accesses = 0;
    for (const auto& unit : plan.Value()->Units()) accesses += unit->Commands().Accesses.size();
    Require(accesses == 1, "two acquisition aliases contribute one final graph access proof");
    Require(resources.CountActive() == 1, "two C acquisitions prepare one shared identity");
    Success(worlds.Commit(candidate.Value()), "commit resource module"); worlds.Retire(candidate.Value());
    candidate = decltype(candidate)::Failure("released", "drop completed candidate owner");
    auto otherWorld = worlds.CreateWorld("Cancelled resource candidate", ValidationMode::Safe, WorldModuleMode::Manual);
    Success(otherWorld, "second World");
    {
        auto cancelled = worlds.PrepareInstall(otherWorld.Value(), definition.Value().Owner(), definition.Value().ResourceHost(),
            definition.Value().Descriptor(), definition.Value().CodeLifetime());
        Success(cancelled, "second World candidate");
        auto cancelledPlan = worlds.BuildCandidatePlan(cancelled.Value()); Success(cancelledPlan, "second prepared graph");
        Require(resources.CountActive() == 1, "different Commands and Worlds share the same domain identity");
        worlds.Cancel(cancelled.Value());
    }
    Require(!worlds.HasModuleBinding(otherWorld.Value(), loaded.Value()), "cancelled candidate is not installed");
    const auto ran = scheduler.Run(3); Success(ran, "C module epochs");
    Require(ran.Value().Executed == 3 && ran.Value().Failed == 0 && !ran.Value().CoreFatal,
        "C callback resolves/releases acquisitions across epochs without Async runtime");
    Require(resources.CountActive() == 1, "first release keeps second C acquisition live");
    plan = decltype(plan)::Failure("released", "drop test plan observer");
    auto uninstall = worlds.PrepareUninstall(world.Value(), definition.Value().Owner()); Success(uninstall, "uninstall");
    auto emptyPlan = worlds.BuildCandidatePlan(uninstall.Value()); Success(emptyPlan, "uninstalled graph");
    Success(worlds.Commit(uninstall.Value()), "commit uninstall");
    Require(worlds.Retire(uninstall.Value()), "uninstall resident retirement must settle");
    uninstall = decltype(uninstall)::Failure("released", "drop retired candidate owner");
    auto ticket = scheduler.SubmitPlan(emptyPlan.Value()); Success(ticket, "compile replacement graph");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    auto status = scheduler.QueryBuild(ticket.Value());
    while (status.State == ExecutionBuildState::Pending && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        status = scheduler.QueryBuild(ticket.Value());
    }
    Require(status.State == ExecutionBuildState::Ready, "replacement graph becomes ready within Host bound");
    Success(scheduler.QueuePublication(ticket.Value()), "queue replacement execution graph");
    const auto drained = scheduler.Run(1); Success(drained, "retire previous execution graph");
    Require(drained.Value().Executed == 0, "uninstalled module no longer enters execution");
    scheduler.DrainRetiredPublications();
    resources.PumpScopedLoads();
    Require(resources.CountActive() == 0, "scope fallback returns final holding after graph retirement");
    if (moduleCodec) {
        Require(readTrace() == "GDRDRDR", "shared first load must add exactly one Decode/Destroy after native rejection");
        definition = decltype(definition)::Failure("released", "release definition snapshot");
        auto fallback = config;
        fallback.Representations.front().ProviderModuleId.clear();
        fallback.Representations.front().CodecId = 0;
        const auto verifyFallback = [&]() {
            auto value = resources.Load<fake_data::Mesh>("shared.fbx");
            Success(value, "fallback must construct after module selection is removed");
            Require(readTrace() == "GDRDRDR" || readTrace() == "GDRDRDRX",
                "fallback must not invoke the previous module codec");
            auto native = resources.Read(value.Value());
            Require(static_cast<bool>(native) == localFallback,
                "fallback must restore the configured catalog or local native owner");
            native = decltype(native)::Failure("released", "release native borrow");
            Success(resources.Release(value.Value()), "release fallback object");
        };
        Success(resources.Configure(fallback), "remove explicit module provider");
        verifyFallback();
        auto invalid = config;
        invalid.Representations.front().CodecId = MakeTypeId("test.absent.codec");
        auto rejected = resources.Configure(invalid);
        Require(!rejected && rejected.GetError().Code() == "resource.codec_selection_unavailable",
            "invalid provider must reject the candidate configuration");
        verifyFallback();
        Success(resources.Configure(config), "reselect module provider");
        fallback.Representations.clear();
        Success(resources.Configure(fallback), "remove complete representation selection");
        TyeAbiResourceLoadRequestV1 request{};
        request.StructSize = sizeof(request);
        request.Policy = TYE_ABI_RESOURCE_LOAD_SHARED_READ_ONLY;
        request.StableType = StableTypeIdOf<fake_data::Mesh>();
        request.Address = {"shared.fbx", 10};
        auto declared = resources.DeclareScopedLoad(request);
        Success(declared, "declare after representation removal");
        auto prepared = resources.PrepareScopedLoad(declared.Value());
        Require(!prepared && prepared.GetError().Code() == "resource.representation_unselected",
            "scoped preparation must reject a removed representation selection");
        Success(resources.ReleaseScopedLoad(declared.Value()), "release rejected declaration");
        verifyFallback();
        Success(modules.ShutdownModuleAtEpochBoundary(loaded.Value()), "codec module retirement");
        Require(readTrace() == "GDRDRDRX", "module Context must retire after all actual codec object destructors");
        verifyFallback();
    }
}

void RunUpgrade(const std::filesystem::path& root, char** argv) {
    std::filesystem::create_directories(root / "Assets");
    std::ofstream(root / "Assets/shared.fbx") << "5\n";
    const auto binary = root / std::filesystem::path(argv[1]).filename();
    std::filesystem::copy_file(argv[1], binary);
    Manifest(binary, root / "module.json");
    const auto trace = root / "codec.trace";
    Environment("TYE_TEST_CODEC_TRACE", trace.c_str());
    const auto readTrace = [&] { std::ifstream in(trace); return std::string(std::istreambuf_iterator<char>(in), {}); };
    ResourceManagerConfig config;
    config.AssetRoot = root / "Assets"; config.CacheRoot = root / "Cache"; config.Updates.Watch = false;
    config.DataCatalogs = {{"tye.fake.primary_data", "fake-primary-data-build-1", argv[3]},
        {"tye.fake.secondary_data", "fake-secondary-data-build-1", argv[4]}};
    config.Importers = {{"tye.fake_fbx", "fake-fbx-build-1", "1.0.0", argv[2], {".fbx"}}};
    config.Representations.push_back({StableTypeIdOf<fake_data::Mesh>(), MakeTypeId("test.mesh.representation"),
        MakeTypeId("test.mesh.recipe"), "tye.fake.primary_data", "test.abi13.c_fixture", MakeTypeId("test.mesh.codec")});
    EventLog events;
    ResourceManager resources(events, test::ExplicitResourceBudget());
    ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport()); modules.BindResourceManager(resources);
    auto loaded = modules.LoadDefinitions(ModuleLoadRequest{.ShadowDirectory = root / "shadow",
        .InterfaceId = abi::RuntimeModuleInterfaceId, .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
        .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor), .WatchSource = false,
        .ManifestPath = root / "module.json"});
    Success(loaded, "load upgrade provider");
    Success(resources.Configure(config), "configure upgrade provider");
    TyeAbiResourceLoadRequestV1 request{};
    request.StructSize = sizeof(request); request.Policy = TYE_ABI_RESOURCE_LOAD_SHARED_READ_ONLY;
    request.StableType = StableTypeIdOf<fake_data::Mesh>(); request.Address = {"shared.fbx", 10};
    auto shared = resources.DeclareScopedLoad(request); Success(shared, "declare upgrade source");
    Success(resources.PrepareScopedLoad(shared.Value()), "prepare old shared version");
    auto before = resources.ResolveScopedLoad(shared.Value()); Success(before, "old identity");
    auto independent = resources.Load<fake_data::Mesh>("shared.fbx"); Success(independent, "independent old version");
    const auto independentBefore = resources.InspectInstance(independent.Value());

    auto leases = resources.PayloadLeaseHostApi();
    abi::ResourceLeaseRequest borrow{};
    borrow.StructSize = sizeof(borrow); borrow.Access = abi::AccessMode::Read;
    borrow.Type = request.StableType;
    borrow.Resource = {before.Value().Resource.Index, before.Value().Resource.Generation};
    borrow.ExpectedPayloadRevision = before.Value().PayloadRevision;
    borrow.PayloadSize = sizeof(fake_data::Mesh); borrow.PayloadAlignment = alignof(fake_data::Mesh);
    borrow.Execution.CommandHost = 712; borrow.Execution.CommandSlot = 1; borrow.Execution.CommandGeneration = 1;
    abi::ResourceAccessBindingView binding{.StructSize = sizeof(binding)};
    abi::ModuleError error{};
    Require(leases.Declare(leases.Context, &borrow, &binding, &error), "declare old Host payload lease");
    borrow.Execution.ExecutionSet = 1; borrow.Execution.Epoch = 1;
    abi::ResourcePayloadView view{.StructSize = sizeof(view)};
    Require(leases.Borrow(leases.Context, binding.Token, &borrow, &view, &error), "borrow old version");

    Environment("TYE_TEST_CODEC_FAIL_DECODE", "1");
    auto failed = modules.PrepareReload(loaded.Value());
    Environment("TYE_TEST_CODEC_FAIL_DECODE", nullptr);
    Require(!failed && modules.GetCodeGeneration(loaded.Value()) == 1 &&
        resources.ResolveScopedLoad(shared.Value()).Value().PayloadRevision == before.Value().PayloadRevision,
        "Decode failure must preserve old provider and payload");
    modules.DrainCommittedRetirements();

    auto cancelled = modules.PrepareReload(loaded.Value()); Success(cancelled, "prepare cancellable codec upgrade");
    std::ofstream(root / "Assets/new.fbx") << "7\n";
    auto newRequest = request;
    newRequest.Address = {"new.fbx", 7};
    auto scope = CreateResourceLoadScope(cancelled.Value().ResourceHost(), cancelled.Value().CandidateOwner(),
        {713, 1, 1}, cancelled.Value().CodeLifetime()); Success(scope, "candidate codec scope");
    auto acquisition = scope.Value()->Declare(request); Success(acquisition, "candidate shared demand");
    Success(scope.Value()->DeclareAccess(acquisition.Value(), CommandAccessMode::Read), "candidate access demand");
    auto newAcquisition = scope.Value()->Declare(newRequest); Success(newAcquisition, "candidate first resource demand");
    Success(scope.Value()->DeclareAccess(newAcquisition.Value(), CommandAccessMode::Read), "candidate first resource access");
    Success(scope.Value()->Prepare(), "candidate proof preparation");
    auto retainedVersion = scope.Value()->CaptureAcquisitionProof(newAcquisition.Value(), CommandAccessMode::Read);
    Success(retainedVersion, "candidate exact version proof");
    auto proofLedger = std::shared_ptr<BudgetLedger>(test::ExplicitResourceBudget(), [](BudgetLedger*) {});
    auto proofDirectory = AccessRegistry::Create(991, proofLedger, 2); Success(proofDirectory, "candidate Resource directory");
    const auto candidateScope = AsyncScopeIdentity::Static(991, 1);
    auto candidateSource = proofDirectory.Value()->FromResource(retainedVersion.Value(), candidateScope);
    Success(candidateSource, "candidate Resource source");
    Require(!scope.Value()->Resolve(newAcquisition.Value()), "candidate first resource must not be publicly resolved before commit");
    auto proof = scope.Value()->Accesses().front();
    const auto beforeAbortTrace = readTrace();
    modules.CancelReload(cancelled.Value());
    const auto afterAbortTrace = readTrace();
    Require(std::count(afterAbortTrace.begin(), afterAbortTrace.end(), 'R') ==
        std::count(beforeAbortTrace.begin(), beforeAbortTrace.end(), 'R') + 1 &&
        std::count(afterAbortTrace.begin(), afterAbortTrace.end(), 'X') ==
        std::count(beforeAbortTrace.begin(), beforeAbortTrace.end(), 'X'),
        "Abort must preserve the exact candidate payload held by the exported proof");
    const auto& retainedAccess = retainedVersion.Value()->Access();
    Require(!retainedAccess.Layout.Validate(retainedAccess.Layout.Context, retainedAccess.Key, retainedAccess.Layout.Revision),
        "Abort must revoke new admission through retained candidate evidence");
    Require(!scope.Value()->CaptureAcquisitionProof(newAcquisition.Value(), CommandAccessMode::Read),
        "cancelled candidate must not export published-provider fallback");
    Require(!proofDirectory.Value()->FromResource(retainedVersion.Value(), candidateScope),
        "cancelled source must not mint another directory view");
    const auto candidateConsumer = retainedVersion.Value()->ConsumerOwner();
    retainedVersion.Value().reset();
    const auto directoryRetainedTrace = readTrace();
    Require(std::count(directoryRetainedTrace.begin(), directoryRetainedTrace.end(), 'R') ==
        std::count(beforeAbortTrace.begin(), beforeAbortTrace.end(), 'R') + 1,
        "directory source must retain the original candidate payload after proof caller exits");
    Success(proofDirectory.Value()->Release(candidateConsumer, candidateSource.Value()),
        "release candidate Resource source");
    const auto afterProofTrace = readTrace();
    Require(std::count(afterProofTrace.begin(), afterProofTrace.end(), 'R') ==
        std::count(beforeAbortTrace.begin(), beforeAbortTrace.end(), 'R') + 2,
        "returning candidate proof must release its original payload exactly once");
    Require(!proof.Layout.Validate(proof.Layout.Context, proof.Key, proof.Layout.Revision), "Abort must revoke candidate proof");
    proof = {};
    scope.Value().reset();
    modules.DrainCommittedRetirements();
    const auto afterScopeTrace = readTrace();
    Require(std::count(afterScopeTrace.begin(), afterScopeTrace.end(), 'X') ==
        std::count(beforeAbortTrace.begin(), beforeAbortTrace.end(), 'X') + 1,
        "candidate Context must retire after the external scope pin is released: " + beforeAbortTrace + " -> " + afterScopeTrace);
    Require(modules.GetCodeGeneration(loaded.Value()) == 1 &&
        resources.ResolveScopedLoad(shared.Value()).Value().PayloadRevision == before.Value().PayloadRevision,
        "Abort must preserve old mapping and shared payload");

    const auto charge = [&] { return test::ExplicitResourceBudget()->Snapshot().Subsystems[
        BudgetSubsystemIndex(BudgetSubsystem::Resource)].ChargedBytes; };
    {
        auto late = modules.PrepareReload(loaded.Value()); Success(late, "late candidate preparation");
        auto lateScope = CreateResourceLoadScope(late.Value().ResourceHost(), late.Value().CandidateOwner(),
            {717, 1, 1}, late.Value().CodeLifetime()); Success(lateScope, "late candidate scope");
        Success(lateScope.Value()->Declare(newRequest), "late candidate declaration");
        test::ReloadPhaseBarrier barrier(resource_manager_test::ReloadLifecyclePhase::CandidateBeforeDecode,
            late.Value().CandidateOwner());
        std::atomic<bool> rejected{false};
        std::thread prepare([&] { rejected = !lateScope.Value()->Prepare(); });
        const bool entered = barrier.Wait();
        modules.CancelReload(late.Value());
        barrier.Release(); prepare.join();
        Require(entered && rejected && !barrier.TimedOut(), "cancelled in-flight candidate cannot publish a late payload");
        lateScope.Value().reset(); modules.DrainCommittedRetirements(); resources.PumpScopedLoads();
        Require(resources.CountActive() == 2 &&
            resources.ResolveScopedLoad(shared.Value()).Value().PayloadRevision == before.Value().PayloadRevision,
            "cancelled late candidate returns its private slot and preserves the old payload");
    }
    const auto beforeRefusal = charge();
    auto refused = modules.PrepareReload(loaded.Value()); Success(refused, "prepare allocation-refusal candidate");
    auto refusedScope = CreateResourceLoadScope(refused.Value().ResourceHost(), refused.Value().CandidateOwner(),
        {715, 1, 1}, refused.Value().CodeLifetime()); Success(refusedScope, "refused candidate scope");
    Success(refusedScope.Value()->Declare(newRequest), "declare allocation-refusal demand");
    resource_manager_test::FailNextReloadCleanup(resource_manager_test::ReloadCleanupFailure::CandidateTrackingAllocation);
    auto refusal = refusedScope.Value()->Prepare();
    Require(!refusal, "candidate slot capacity admission failure must not publish");
    modules.CancelReload(refused.Value());
    refusedScope.Value().reset();
    modules.DrainCommittedRetirements();
    resources.PumpScopedLoads();
    Require(resources.CountActive() == 2 && charge() <= beforeRefusal,
        "failed candidate demand must return slots and transaction charges");

    const auto beforeBudgetRefusal = charge();
    auto budgetCandidate = modules.PrepareReload(loaded.Value()); Success(budgetCandidate, "prepare budget-refusal candidate");
    auto budgetScope = CreateResourceLoadScope(budgetCandidate.Value().ResourceHost(), budgetCandidate.Value().CandidateOwner(),
        {716, 1, 1}, budgetCandidate.Value().CodeLifetime()); Success(budgetScope, "budget-refusal scope");
    Success(budgetScope.Value()->Declare(newRequest), "declare budget-refusal demand");
    const auto account = test::ExplicitResourceBudget()->Snapshot().Subsystems[BudgetSubsystemIndex(BudgetSubsystem::Resource)];
    auto capacity = test::ExplicitResourceBudget()->Reserve({BudgetSubsystem::Resource,
        BudgetAdmissionCategory::Ordinary, BudgetValueKind::Estimated,
        account.Limits.AdmissionLimit - account.ChargedBytes, 1});
    Success(capacity, "reserve remaining resource admission budget");
    const auto budgetRefusal = budgetScope.Value()->Prepare();
    Require(!budgetRefusal && test::ExplicitResourceBudget()->Snapshot().Subsystems[
        BudgetSubsystemIndex(BudgetSubsystem::Resource)].AdmissionRejections > account.AdmissionRejections,
        "real budget exhaustion must reject candidate preparation");
    Success(capacity.Value().Cancel(), "return temporary capacity reservation");
    modules.CancelReload(budgetCandidate.Value());
    budgetScope.Value().reset();
    modules.DrainCommittedRetirements();
    resources.PumpScopedLoads();
    Require(resources.CountActive() == 2 && charge() <= beforeBudgetRefusal &&
        resources.ResolveScopedLoad(shared.Value()).Value().PayloadRevision == before.Value().PayloadRevision,
        "budget rejection must refund candidate state and preserve the published version");

    auto replacement = modules.PrepareReload(loaded.Value()); Success(replacement, "prepare successful codec upgrade");
    auto newScope = CreateResourceLoadScope(replacement.Value().ResourceHost(), replacement.Value().CandidateOwner(),
        {714, 1, 1}, replacement.Value().CodeLifetime()); Success(newScope, "replacement scope");
    auto newA = newScope.Value()->Declare(newRequest); Success(newA, "new shared demand");
    auto newB = newScope.Value()->Declare(newRequest); Success(newB, "same new shared demand");
    Success(newScope.Value()->DeclareAccess(newA.Value(), CommandAccessMode::Read), "new shared access");
    Success(newScope.Value()->Prepare(), "prepare private new shared identity");
    const auto nextGeneration = replacement.Value().CandidateOwner().CodeGeneration;
    const ModuleGenerationOwner otherPrevious{{744, 1}, 1}, otherCandidate{{744, 1}, 2};
    auto otherAdmission = std::make_shared<int>(1);
    ResourceCodeOwnerTicket emptyTicket{.Owner = otherCandidate, .CandidateAdmission = otherAdmission};
    // Fresh Armed transaction for each entry: Load must not mask Access's gate.
    for (int admissionCase : {0, 1, 2}) {
        auto demand = resources.DeclareScopedLoad(request); Success(demand, "live codec demand");
        Success(resources.PrepareScopedLoad(demand.Value()), "prepare Live request outside candidate transaction");
        auto late = resources.BeginReload(otherPrevious, otherCandidate); Success(late, "post-preflight consumer");
        Success(late.Value()->PrepareCodecs(emptyTicket), "post-preflight empty codec");
        Success(late.Value()->Preflight(), "post-preflight empty seal");
        auto* concrete = static_cast<ResourceReloadTransaction*>(late.Value().get());
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        if (admissionCase != 2) {
            if (admissionCase == 0) {
                Success(resources.PrepareScopedLoad(demand.Value(), deadline, concrete), "legal direct Load-only after preflight is preserved");
            } else {
                auto access = resources.PrepareScopedLoadAccess(demand.Value(), {718, 1, 1}, CommandAccessMode::Read, concrete);
                Success(access, "legal direct Access-only after preflight is preserved");
            }
            test::ReloadMutexBarrier held(resources, resource_manager_test::CodecPublicationMutex::Pipeline);
            Require(held.Wait(), "hold lock after candidate access");
            const auto status = late.Value()->CommitAtEpochBoundary();
            held.Release();
            Require(status == ResourceReloadCommitStatus::Busy && !held.TimedOut(),
                "legal candidate admission irreversibly disables empty fast path");
            Require(late.Value()->CommitAtEpochBoundary() == ResourceReloadCommitStatus::Committed,
                "existing ordinary publication after legal admission remains available");
        } else {
            test::ReloadPhaseBarrier barrier(resource_manager_test::ReloadLifecyclePhase::BeforeHostPromotion, otherCandidate);
            std::atomic<bool> committed{false};
            std::thread publish([&] { committed = late.Value()->CommitAtEpochBoundary() == ResourceReloadCommitStatus::Committed; });
            const bool entered = barrier.Wait();
            const auto loadResult = concrete->PrepareCandidateLoad(demand.Value(), deadline);
            const auto accessResult = concrete->PrepareCandidateAccess(demand.Value(), {719, 1, 1}, CommandAccessMode::Read);
            const auto directLoad = resources.PrepareScopedLoad(demand.Value(), deadline, concrete);
            const auto directAccess = resources.PrepareScopedLoadAccess(demand.Value(), {719, 1, 1}, CommandAccessMode::Read, concrete);
            barrier.Release(); publish.join();
            Require(entered && committed && !barrier.TimedOut() && !loadResult && !accessResult &&
                loadResult.GetError().Code() == "resource.codec_candidate_expired" &&
                accessResult.GetError().Code() == "resource.codec_candidate_expired" && !directLoad && !directAccess &&
                directLoad.GetError().Code() == "resource.codec_candidate_expired" &&
                directAccess.GetError().Code() == "resource.codec_candidate_expired",
                "publication claim wins before valid candidate demand can start");
        }
        Success(resources.ReleaseScopedLoad(demand.Value()), "return post-preflight demand");
        Require(late.Value()->RetireCodecVersions(), "post-preflight empty retirement");
    }
    auto empty = resources.BeginReload(otherPrevious, otherCandidate); Success(empty, "independent empty transaction");
    Success(empty.Value()->PrepareCodecs(emptyTicket), "actual empty codec object");
    Success(empty.Value()->Preflight(), "arm before another codec reservation exists");
    Success(modules.PreflightReload(replacement.Value()), "preflight codec publication");
    Require(resource_manager_test::CodecReservationOwner(resources) == replacement.Value().CandidateOwner(),
        "real nonempty transaction must establish its own reservation after empty transaction armed");
    Require(empty.Value()->CommitAtEpochBoundary() == ResourceReloadCommitStatus::Committed,
        "armed no-action transaction ignores a later unrelated real codec reservation");
    Require(resource_manager_test::CodecReservationOwner(resources) == replacement.Value().CandidateOwner(),
        "empty commit must not clear or replace the other transaction's reservation");
    // The real nonempty mapping/version transaction still requires all locks;
    // neither its reservation nor old payload may be changed by empty commit.
    for (auto mutex : {resource_manager_test::CodecPublicationMutex::Pipeline,
                       resource_manager_test::CodecPublicationMutex::Loads,
                       resource_manager_test::CodecPublicationMutex::Resource}) {
        test::ReloadMutexBarrier barrier(resources, mutex);
        Require(barrier.Wait(), "hold actual codec publication lock");
        const bool committed = modules.CommitReload(replacement.Value());
        barrier.Release();
        Require(!committed && !barrier.TimedOut() &&
            module_manager_test::LastReloadCommitStatus(replacement.Value()) == ModuleReloadCommitStatus::Busy &&
            resources.ResolveScopedLoad(shared.Value()).Value().PayloadRevision == before.Value().PayloadRevision &&
            modules.GetCodeGeneration(loaded.Value()) == 1,
            "nonempty real codec remains Busy without changing owner or payload under each lock");
    }
    Require(modules.CommitReload(replacement.Value()), "commit provider and payload together");
    Require(empty.Value()->RetireCodecVersions(), "retire independent empty codec after actual publication");
    auto newIdentityA = newScope.Value()->Resolve(newA.Value());
    auto newIdentityB = newScope.Value()->Resolve(newB.Value());
    Require(newIdentityA && newIdentityB && newIdentityA.Value().Resource.Index == newIdentityB.Value().Resource.Index &&
        newIdentityA.Value().Resource.Generation == newIdentityB.Value().Resource.Generation,
        "two candidate demands must commit one new shared identity");
    auto after = resources.ResolveScopedLoad(shared.Value()); Success(after, "new shared version");
    Require(after.Value().Resource.Index == before.Value().Resource.Index &&
        after.Value().Resource.Generation == before.Value().Resource.Generation &&
        after.Value().PayloadRevision == before.Value().PayloadRevision + 1 &&
        modules.GetCodeGeneration(loaded.Value()) == nextGeneration,
        "codec upgrade must preserve shared identity and publish the new revision");
    Require(!modules.RetireReload(replacement.Value()), "old borrow and independent object must retain old provider");
    abi::ResourcePayloadView oldView{.StructSize = sizeof(oldView)};
    Require(leases.Query(leases.Context, view.Token, &oldView, &error) &&
        oldView.PayloadRevision == before.Value().PayloadRevision, "old borrow must keep its old revision");
    Require(resources.InspectInstance(independent.Value()).Value().ContentRevision == independentBefore.Value().ContentRevision,
        "independent old instance must not be rewritten by provider upgrade");
    Require(leases.Release(leases.Context, view.Token, &error), "release old version borrow");
    Require(leases.Release(leases.Context, binding.Token, &error), "release old binding");
    Require(!modules.RetireReload(replacement.Value()), "independent old instance remains a retirement blocker");
    Success(resources.Release(independent.Value()), "release independent old instance");
    Require(modules.RetireReload(replacement.Value()), "transaction must not retain its own old payload forever");
    newScope.Value().reset();
    Success(resources.ReleaseScopedLoad(shared.Value()), "release shared new payload");
    resources.PumpScopedLoads();
    {
        WorldManager worlds(events);
        worlds.BindCapabilityContext(modules.Capabilities());
        Success(worlds.GetStaticSystemHost().ProvideContext(modules.Capabilities()), "runtime root capability");
        Executor executor;
        Scheduler scheduler(executor, events);
        Success(scheduler.RegisterRootSystemHost(worlds.GetStaticSystemHost()), "runtime root");
        Success(scheduler.RegisterScopeProvider(worlds.ScopeProvider()), "runtime scopes");
        Success(worlds.BindSchedulerTopology(scheduler.TopologyCallbacks()), "runtime topology");
        Success(scheduler.SetEpochBoundaryHandler({&worlds, [](void*) noexcept {}, [](void*) noexcept {}, {},
            [](void*) noexcept { return true; }}), "runtime boundary");
        RuntimeChangeCoordinator runtime(modules, worlds, scheduler);
        modules.BindLifecycleRetirementWake(&scheduler, [](void* context) noexcept {
            static_cast<Scheduler*>(context)->NotifyControlWork();
        });
        struct ClearWake {
            ModuleManager& Modules;
            ~ClearWake() { Modules.BindLifecycleRetirementWake(nullptr, nullptr); }
        } clearWake{modules};
        auto world = worlds.CreateWorld("provider upgrade", ValidationMode::Safe, WorldModuleMode::Manual);
        Success(world, "runtime World");
        Success(worlds.GetWorldSystemHost(world.Value())->ProvideContext(modules.Capabilities()), "runtime World capability");
        Environment("TYE_TEST_RESOURCE_LOAD_TYPE", fake_data::Mesh::TyeStableTypeName);
        Environment("TYE_TEST_RESOURCE_LOAD_ADDRESS", "shared.fbx");
        Environment("TYE_TEST_NATIVE_PREPARED", "1");
        const auto publish = [&](RuntimeChangeTicket ticket, bool checkBusyRetirement = false) {
            const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            RuntimeChangeStatus status;
            do {
                status = runtime.Poll(ticket);
                if (status.State == RuntimeChangeState::Queued || status.State == RuntimeChangeState::Failed) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            } while (std::chrono::steady_clock::now() < until);
            Require(status.State == RuntimeChangeState::Queued, "real runtime change must reach Scheduler queue");
            auto run = scheduler.Run(1); Success(run, "real Scheduler provider publication");
            if (run.Value().Failed != 0 || run.Value().CoreFatal) {
                for (const auto& event : events.Snapshot())
                    std::cerr << event.Code.View() << ": " << event.Message.View() << '\n';
            }
            Require(run.Value().Failed == 0 && !run.Value().CoreFatal, "real Command callback must resolve the committed candidate resource");
            runtime.CompletePublicationsAtEpochBoundary();
            Require(runtime.Query(ticket).State == RuntimeChangeState::Published, "runtime publication must commit all participants");
            if (checkBusyRetirement) {
                auto scratch = resources.Allocate<fake_data::Mesh>({loaded.Value(), modules.GetCodeGeneration(loaded.Value())});
                Success(scratch, "retirement contention identity");
                RegistryEntered = false; RegistryReleased = false;
                resource_manager_test::SetRegistryHook(&HoldResourceRegistry);
                auto released = Result<void>::Failure("pending", "pending");
                std::jthread blocker([&] { released = resources.Release(scratch.Value()); });
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
                while (!RegistryEntered.load() && std::chrono::steady_clock::now() < deadline)
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                const auto revision = scheduler.Snapshot().ControlWorkRevision;
                const auto start = std::chrono::steady_clock::now();
                modules.DrainCommittedRetirements();
                const auto elapsed = std::chrono::steady_clock::now() - start;
                const bool retryNotified = scheduler.Snapshot().ControlWorkRevision > revision;
                RegistryReleased = true;
                blocker.join();
                resource_manager_test::SetRegistryHook(nullptr);
                Require(RegistryEntered && released && retryNotified && elapsed < std::chrono::seconds(1),
                    "busy codec retirement must return promptly and retain a control-work wake");
            }
            struct Preparation { RuntimeChangeCoordinator& Runtime; ResourceManager& Resources; } preparation{runtime, resources};
            const SchedulerEpochPreparationHook prepare{&preparation, [](void* context) noexcept {
                auto& state = *static_cast<Preparation*>(context);
                state.Runtime.PrepareControlThread();
                // Match RuntimeControl::PrepareForEpoch: graph/module owners
                // first, then resource payload retirement. Independent native
                // acquisitions need this original resource-owner pump too.
                state.Resources.RetireCommittedResourceUpdates();
                return true;
            }};
            auto active = scheduler.Run(1, prepare);
            Success(active, "execute published resource graph");
            Require(active.Value().Executed != 0 && active.Value().Failed == 0 && !active.Value().CoreFatal,
                "published resource graph must run its actual C callback");
            Require(resources.DiagnosticSnapshot().ActivePayloadLeases == 0,
                "callback exit must release the SDK lease moved outside the callback");
            if (checkBusyRetirement) {
                // Resource retirement above releases old codec pins after the
                // module pass. The next ordinary preparation observes that wake.
                auto next = scheduler.Run(1, prepare);
                Success(next, "observe resource retirement at the next normal preparation");
                Require(next.Value().Executed != 0 && !next.Value().CoreFatal && next.Value().Failed == 0,
                    "native resource retirement must not stop subsequent callbacks");
                const auto remaining = modules.SnapshotResidentGenerations(loaded.Value());
                if (remaining.size() != 1) {
                    for (const auto& resident : remaining)
                        std::cerr << "resident " << resident.Owner.CodeGeneration << " refs="
                                  << resident.StrongReferences << " leases=" << resident.ExternalLeases << '\n';
                    for (const auto& event : events.Snapshot())
                        std::cerr << event.Code.View() << ": " << event.Message.View() << '\n';
                }
                Require(remaining.size() == 1,
                    "the normal Scheduler preparation pump must complete deferred codec retirement");
            }
        };
        auto install = runtime.Install(world.Value(), loaded.Value()); Success(install, "runtime install");
        publish(install.Value());
        resource_manager_test::FailNextPayloadLeaseAllocation(resource_manager_test::PayloadLeaseAllocationFailure::LeaseToken);
        auto failedBorrow = scheduler.Run(1); Success(failedBorrow, "native borrow allocation failure epoch");
        Require(failedBorrow.Value().Failed != 0 && !failedBorrow.Value().CoreFatal &&
            resources.DiagnosticSnapshot().ActivePayloadLeases == 0,
            "native admission failure must leave no half lease or lock");
        auto recoveredBorrow = scheduler.Run(1); Success(recoveredBorrow, "native borrow retry epoch");
        Require(recoveredBorrow.Value().Executed != 0 && recoveredBorrow.Value().Failed == 0 &&
            !recoveredBorrow.Value().CoreFatal && resources.DiagnosticSnapshot().ActivePayloadLeases == 0,
            "native admission refusal must permit the next ordinary callback");
        std::ofstream(root / "Assets/runtime-new.fbx") << "9\n";
        Environment("TYE_TEST_RESOURCE_LOAD_ADDRESS", "runtime-new.fbx");
        auto reload = runtime.RequestReload(loaded.Value()); Success(reload, "runtime codec reload with first demand");
        publish(reload.Value(), true);
        runtime.PrepareControlThread();
    }
    resources.PumpScopedLoads();
    modules.DrainCommittedRetirements();
    Environment("TYE_TEST_NATIVE_PREPARED", nullptr);
    Success(modules.ShutdownModuleAtEpochBoundary(loaded.Value()), "retire final provider");
    const auto finalTrace = readTrace();
    Require(std::count(finalTrace.begin(), finalTrace.end(), 'X') != 0, "provider contexts must retire");
    Require(std::count(finalTrace.begin(), finalTrace.end(), 'N') >= 2, "real owner SDK callbacks must use prepared native leases before and after reload");
}
}

namespace {
enum class ViewRaceRole { None, Borrow, End };
thread_local ViewRaceRole CurrentViewRaceRole = ViewRaceRole::None;
struct ViewRaceThreads;
ViewRaceThreads* ActiveViewRace = nullptr;

// Only this fixture's two joined threads participate in the global test hook.
// Every exceptional/timeout exit opens both gates before joining either thread.
struct ViewRaceThreads final {
    std::binary_semaphore Inserted{0}, BeforeEndLock{0}, ContinueBorrow{0};
    std::counting_semaphore<2> Ready{0}, Start{0};
    std::atomic<bool> Opened{false}, TimedOut{false}, EndReturned{false};
    std::thread First, Second;
    static void Observe(resource_manager_test::PayloadLeasePhase phase) noexcept {
        if (CurrentViewRaceRole == ViewRaceRole::None) return;
        auto* self = ActiveViewRace;
        if (!self) return;
        if (CurrentViewRaceRole == ViewRaceRole::Borrow &&
            phase == resource_manager_test::PayloadLeasePhase::LeaseInsertedBeforeArm) {
            self->Inserted.release();
            if (!self->ContinueBorrow.try_acquire_for(std::chrono::seconds(5))) self->TimedOut.store(true);
        } else if (CurrentViewRaceRole == ViewRaceRole::End &&
            phase == resource_manager_test::PayloadLeasePhase::EndExecutionBeforeTokenLock) {
            self->BeforeEndLock.release(); // Observation only, never waits here.
        }
    }
    ViewRaceThreads() {
        ActiveViewRace = this;
        resource_manager_test::SetPayloadLeaseHook(&Observe);
    }
    void Open() noexcept {
        if (!Opened.exchange(true)) { ContinueBorrow.release(); Start.release(2); }
    }
    void Join() {
        Open();
        if (First.joinable()) First.join();
        if (Second.joinable()) Second.join();
    }
    ~ViewRaceThreads() {
        Join();
        resource_manager_test::SetPayloadLeaseHook(nullptr);
        ActiveViewRace = nullptr;
    }
};

struct ViewExportBarrier final {
    std::filesystem::path Entered, Release;
    std::thread Borrower, Canceller;
    std::binary_semaphore Cancelled{0};
    bool Opened = false;
    const char* EnteredName;
    const char* ReleaseName;
    explicit ViewExportBarrier(const std::filesystem::path& prefix, bool returning = false)
        : Entered(prefix.string() + ".entered"), Release(prefix.string() + ".release"),
          EnteredName(returning ? "TYE_TEST_VIEW_RETURN_ENTERED" : "TYE_TEST_VIEW_EXPORT_ENTERED"),
          ReleaseName(returning ? "TYE_TEST_VIEW_RETURN_RELEASE" : "TYE_TEST_VIEW_EXPORT_RELEASE") {
        Environment(EnteredName, Entered.c_str());
        Environment(ReleaseName, Release.c_str());
    }
    bool WaitForGuard() const {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (std::chrono::steady_clock::now() < deadline) {
            std::ifstream marker(Entered);
            if (marker.get() == 'G') return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return false;
    }
    void Join() noexcept {
        if (!Opened) {
            if (auto* marker = std::fopen(Release.c_str(), "wb")) { std::fputc('R', marker); std::fclose(marker); }
            Opened = true;
        }
        if (Borrower.joinable()) Borrower.join();
        if (Canceller.joinable()) Canceller.join();
    }
    ~ViewExportBarrier() {
        Join(); // Even an assertion/creation exception releases Export before join.
        Environment(EnteredName, nullptr);
        Environment(ReleaseName, nullptr);
    }
};

// Each case owns a separate provider and Manager: shutdown is a one-way gate.
void RunStableViewShutdown(const std::filesystem::path& root, char** argv) {
    for (const std::string mode : {"export", "return", "drain"}) {
        const auto directory = root / mode;
        std::filesystem::create_directories(directory / "Assets");
        std::ofstream(directory / "Assets/shared.fbx") << "5\n";
        const auto binary = directory / std::filesystem::path(argv[1]).filename();
        std::filesystem::copy_file(argv[1], binary);
        Manifest(binary, directory / "provider.json");
        const auto trace = directory / "owner.trace";
        Environment("TYE_TEST_STABLE_VIEW", "1");
        Environment("TYE_TEST_CODEC_TRACE", trace.c_str());
        const auto readTrace = [&] {
            std::ifstream input(trace);
            return std::string(std::istreambuf_iterator<char>(input), {});
        };
        auto* budget = test::ExplicitResourceBudget();
        const auto accounting = [&] {
            const auto value = budget->Snapshot().Subsystems[BudgetSubsystemIndex(BudgetSubsystem::Resource)];
            return std::array<std::uint64_t, 2>{value.ChargedBytes, value.ReservedBytes};
        };
        const auto baseline = accounting();
        EventLog events; // Must outlive both managers and all provider callbacks.
        {
            ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport());
            auto resources = std::make_unique<ResourceManager>(events, budget);
            modules.BindResourceManager(*resources);
            auto loaded = modules.LoadDefinitions(ModuleLoadRequest{.ShadowDirectory = directory / "shadow",
                .InterfaceId = abi::RuntimeModuleInterfaceId, .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
                .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor), .WatchSource = false,
                .ManifestPath = directory / "provider.json"});
            Success(loaded, "shutdown provider load");
            ResourceManagerConfig config;
            config.AssetRoot = directory / "Assets"; config.CacheRoot = directory / "Cache"; config.Updates.Watch = false;
            config.DataCatalogs = {{"tye.fake.primary_data", "fake-primary-data-build-1", argv[3]},
                {"tye.fake.secondary_data", "fake-secondary-data-build-1", argv[4]}};
            config.Importers = {{"tye.fake_fbx", "fake-fbx-build-1", "1.0.0", argv[2], {".fbx"}}};
            config.Representations.push_back({StableTypeIdOf<fake_data::Mesh>(), MakeTypeId("test.mesh.representation"),
                MakeTypeId("test.mesh.recipe"), "tye.fake.primary_data", "test.abi13.c_fixture", MakeTypeId("test.mesh.codec")});
            Success(resources->Configure(config), "shutdown configuration");
            std::weak_ptr<const void> localPin;
            {
                auto definition = modules.AcquireDefinition(loaded.Value()); Success(definition, "shutdown definition");
                localPin = definition.Value().CodeLifetime(); // LeaseAnchor, not every independent generation pin.
                const LogicalCommandId command{980, 1, 1};
                const abi::ExecutionContextIdentity execution{980, 1, command.Host, command.Slot, command.Generation};
                auto created = CreateResourceLoadScope(definition.Value().ResourceHost(), definition.Value().Owner(),
                    command, definition.Value().CodeLifetime()); Success(created, "shutdown scope");
                auto scope = std::move(created).Value();
                TyeAbiResourceLoadRequestV1 request{};
                request.StructSize = sizeof(request); request.Policy = TYE_ABI_RESOURCE_LOAD_SHARED_READ_ONLY;
                request.StableType = StableTypeIdOf<fake_data::Mesh>(); request.Address = {"shared.fbx", 10};
                auto acquisition = scope->Declare(request); Success(acquisition, "shutdown demand");
                TyeAbiResourceViewRequestV1 view{};
                view.StructSize = sizeof(view); view.StableType = request.StableType; view.Access = TYE_ABI_ACCESS_READ;
                view.Acquisition = acquisition.Value(); view.Key = {TEST_MESH_VIEW_ID, TEST_MESH_VIEW_HASH, 1, 0};
                Success(scope->DeclareView(view), "shutdown view declaration");
                Success(scope->Prepare(), "shutdown scope prepare");
                std::optional<Result<TyeAbiResourceViewV1>> borrowed;
                std::optional<Result<void>> returned;
                abi::ResourceLeaseToken token{};
                if (mode != "export") {
                    borrowed.emplace(scope->BorrowView(acquisition.Value(), execution)); Success(*borrowed, "shutdown armed view");
                    token = {borrowed->Value().Token.Id, borrowed->Value().Token.Provider};
                    Require(borrowed->Value().Arrays[0].Data && borrowed->Value().Arrays[0].Count > 0,
                        "shutdown view retains actual nonempty buffer");
                    // No further array dereferences once cleanup can begin.
                }
                if (mode != "drain") {
                    std::exception_ptr callbackException;
                    {
                        ViewExportBarrier barrier(directory / "callback", mode == "return");
                        barrier.Borrower = std::thread([&] {
                            try {
                                if (mode == "export") borrowed.emplace(scope->BorrowView(acquisition.Value(), execution));
                                else returned.emplace(scope->ReleaseView(token, execution));
                            } catch (...) { callbackException = std::current_exception(); }
                        });
                        Require(barrier.WaitForGuard(), "shutdown must observe actual DSO callback entry");
                        const auto blocked = resources->PrepareHostShutdown(
                            std::chrono::steady_clock::now() + std::chrono::milliseconds(20));
                        Require(!blocked && blocked.GetError().Code() == "resource.host_shutdown_blocked",
                            "in-flight view callback must hold exact shutdown blocker");
                        const auto held = readTrace();
                        Require(std::count(held.begin(), held.end(), 'V') == 1 && held.find('v') == std::string::npos &&
                            held.find('R') == std::string::npos && held.find('X') == std::string::npos && !localPin.expired(),
                            "blocked callback must retain guard, payload and Context/code pin");
                        auto denied = scope->BorrowView(acquisition.Value(), execution);
                        Require(!denied && denied.GetError().Code() == "resource.host_closed", "Draining rejects ordinary Borrow");
                        barrier.Join();
                    }
                    if (callbackException) std::rethrow_exception(callbackException);
                    if (mode == "export") {
                        Require(borrowed.has_value(), "Export callback returned a result");
                        Success(*borrowed, "already admitted Export completes in Draining");
                        token = {borrowed->Value().Token.Id, borrowed->Value().Token.Provider};
                        Success(scope->ReleaseView(token, execution), "allowDraining guard cleanup");
                    } else {
                        Require(returned.has_value(), "ReleaseGuard callback returned a result");
                        Success(*returned, "in-flight ReleaseGuard completes in Draining");
                    }
                    Success(resources->PrepareHostShutdown(std::chrono::steady_clock::now() + std::chrono::seconds(1)),
                        "shutdown retry after joined callback");
                    const auto released = readTrace();
                    Require(std::count(released.begin(), released.end(), 'v') == 1, "joined cleanup returns guard once");
                }
                // The armed-drain case intentionally keeps the lease alive until Manager destruction.
                resources.reset();
                const auto drained = readTrace();
                Require(std::count(drained.begin(), drained.end(), 'V') == 1 &&
                    std::count(drained.begin(), drained.end(), 'v') == 1 && drained.find('X') == std::string::npos &&
                    !localPin.expired(), "Manager drain returns guard once while late scope and module remain alive");
                const auto afterDrain = accounting(); // Surviving ledger only; never inspect destroyed Manager.
                for (int repeat = 0; repeat != 2; ++repeat) {
                    auto late = scope->ReleaseView(token, execution);
                    Require(!late && late.GetError().Code() == "resource.host_closed", "late Release observes closed provider");
                    scope->Cancel(); scope->EndExecution(execution);
                }
                Require(readTrace() == drained && accounting() == afterDrain,
                    "late closed operations are idempotent and never destroy/refund twice");
                scope.reset();
            }
            Require(localPin.expired(), "definition/scope LeaseAnchor pin must expire after local cleanup");
            Success(modules.ShutdownModuleAtEpochBoundary(loaded.Value()), "retired provider binding permits module shutdown");
            modules.DrainCommittedRetirements();
            const auto final = readTrace();
            Require(std::count(final.begin(), final.end(), 'R') == 1 && std::count(final.begin(), final.end(), 'X') == 1 &&
                final.find('v') < final.find('R') && final.find('R') < final.find('X') &&
                final.find('!') == std::string::npos && final.find('T') == std::string::npos,
                "real DSO guard return precedes payload Destroy, then Context retirement, without timeout/buffer movement");
            std::cout << "E4 " << mode << " trace=" << final
                << " local_pin=expired module_shutdown=success\n";
        }
        Require(accounting() == baseline, "all E4 managers/scopes/pins restore surviving Resource ledger baseline");
        std::cout << "E4 " << mode << " charged=" << baseline[0] << " reserved=" << baseline[1] << " restored\n";
    }
}

void RunSdkView(const std::filesystem::path& root, char** argv, unsigned elements = 5, bool cEvidence = false,
    std::array<std::uint64_t, 5>* bindingCost = nullptr) {
    const bool accessView = std::getenv("TYE_TEST_ACCESS_LOAD_VIEW") != nullptr;
    const bool handleView = std::getenv("TYE_TEST_HANDLE_VIEW") != nullptr;
    const bool typed = std::getenv("TYE_TEST_TYPED_RESOURCE") != nullptr;
    const auto* lifecycle = std::getenv("TYE_TEST_TYPED_LIFECYCLE");
    const bool typedReload = std::getenv("TYE_TEST_TYPED_RELOAD") != nullptr;
    const bool evidence = std::getenv("TYE_TEST_VIEW_EVIDENCE") != nullptr;
    const bool benchmark = std::getenv("TYE_TEST_VIEW_BENCHMARK") != nullptr;
    const bool boundaryAbort = lifecycle && std::string_view(lifecycle) == "boundary-abort";
    const unsigned epochs = boundaryAbort || typedReload ? 2 : evidence || benchmark || lifecycle || std::getenv("TYE_TEST_TYPED_COST") ? 1 : 3;
    const unsigned guards = typed ? 0 : handleView ? 3 : accessView ? 6 : cEvidence ? 2 : 4;
    std::filesystem::create_directories(root / "Assets");
    std::ofstream(root / "Assets/shared.fbx") << elements << '\n';
    const auto providerBinary = root / std::filesystem::path(argv[1]).filename();
    const auto consumerBinary = root / std::filesystem::path(argv[6]).filename();
    std::filesystem::copy_file(argv[1], providerBinary);
    std::filesystem::copy_file(argv[6], consumerBinary);
    Manifest(providerBinary, root / "provider.json");
    Manifest(consumerBinary, root / "consumer.json", !cEvidence);
    const auto trace = root / "owner.trace", consumerTrace = root / "consumer.trace";
    Environment("TYE_TEST_STABLE_VIEW", "1"); Environment("TYE_TEST_VIEW_SHAPE", "1");
    Environment("TYE_TEST_CODEC_TRACE", benchmark ? nullptr : trace.c_str());
    Environment("TYE_TEST_VIEW_CONSUMER_TRACE", benchmark ? nullptr : consumerTrace.c_str());
    if (lifecycle || handleView) Environment("TYE_TEST_TYPED_DROPS", (root / "payload-drops.trace").c_str());
    EventLog events;
    auto resourceOwner = std::make_unique<ResourceManager>(events, test::ExplicitResourceBudget());
    auto& resources = *resourceOwner;
    ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport()); modules.BindResourceManager(resources);
    const auto load = [&](const char* manifest) {
        return modules.LoadDefinitions(ModuleLoadRequest{.ShadowDirectory = root / "shadow",
            .InterfaceId = abi::RuntimeModuleInterfaceId, .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
            .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor), .WatchSource = false,
            .ManifestPath = root / manifest});
    };
    auto provider = load("provider.json"); Success(provider, "SDK view provider load");
    auto consumer = load("consumer.json"); Success(consumer, "installed C++ consumer load");
    ResourceManagerConfig config;
    config.AssetRoot = root / "Assets"; config.CacheRoot = root / "Cache"; config.Updates.Watch = false;
    config.DataCatalogs = {{"tye.fake.primary_data", "fake-primary-data-build-1", argv[3]},
        {"tye.fake.secondary_data", "fake-secondary-data-build-1", argv[4]}};
    config.Importers = {{"tye.fake_fbx", "fake-fbx-build-1", "1.0.0", argv[2], {".fbx"}}};
    config.Representations.push_back({StableTypeIdOf<fake_data::Mesh>(), MakeTypeId("test.mesh.representation"),
        MakeTypeId("test.mesh.recipe"), "tye.fake.primary_data", "test.abi13.c_fixture", MakeTypeId("test.mesh.codec")});
    if (typed) config.Representations.front() = {StableTypeIdOf<fake_data::Mesh>(), MakeTypeId("test.typed.representation"),
        MakeTypeId("test.typed.recipe"), "tye.fake.primary_data", "test.installed.sdk_view", MakeTypeId("test.typed.codec")};
    Success(resources.Configure(config), "SDK provider configuration");
    std::vector<std::shared_ptr<detail::ResourceLoadRequest>> typedSources;
    if (typed || handleView) for (const auto policy : {TYE_ABI_RESOURCE_LOAD_SHARED_READ_ONLY, TYE_ABI_RESOURCE_LOAD_INDEPENDENT}) {
        if (handleView && policy == TYE_ABI_RESOURCE_LOAD_INDEPENDENT) continue;
        TyeAbiResourceLoadRequestV1 request{}; request.StructSize = sizeof(request);
        request.Policy = policy; request.StableType = StableTypeIdOf<fake_data::Mesh>(); request.Address = {"shared.fbx", 10};
        auto source = resources.DeclareScopedLoad(request); Success(source, "typed existing Handle declaration");
        typedSources.push_back(source.Value());
        Success(resources.PrepareScopedLoad(source.Value()), "typed existing Handle preparation");
        auto value = resources.ResolveScopedLoad(source.Value()); Success(value, "typed existing Handle resolve");
        const auto identity = std::to_string(value.Value().Resource.Index) + ":" + std::to_string(value.Value().Resource.Generation);
        Environment(policy == TYE_ABI_RESOURCE_LOAD_SHARED_READ_ONLY ? "TYE_TEST_TYPED_READ" : "TYE_TEST_TYPED_WRITE", identity.c_str());
    }
    {
        auto definition = modules.AcquireDefinition(consumer.Value()); Success(definition, "SDK definition");
        WorldManager worlds(events); worlds.BindCapabilityContext(modules.Capabilities());
        if (accessView) {
            const auto features = definition.Value().Descriptor().Async.Grant.GrantedFeatures;
            Require((features & (TYE_ABI_ASYNC_FEATURE_ACCESS_GRANT | TYE_ABI_ASYNC_FEATURE_STRUCTURED_TASK)) ==
                (TYE_ABI_ASYNC_FEATURE_ACCESS_GRANT | TYE_ABI_ASYNC_FEATURE_STRUCTURED_TASK), "Resource Access loader grant");
            auto budget = std::shared_ptr<BudgetLedger>(test::ExplicitResourceBudget(), [](BudgetLedger*) {});
            Success(worlds.BindHostAccessRegistry(992, budget), "Resource Access Host directory");
        }
        Success(worlds.GetStaticSystemHost().ProvideContext(modules.Capabilities()), "SDK context");
        Executor executor; Scheduler scheduler(executor, events);
        std::unique_ptr<RuntimeChangeCoordinator> accessChanges;
        if (accessView) accessChanges = std::make_unique<RuntimeChangeCoordinator>(modules, worlds, scheduler);
        Success(scheduler.RegisterRootSystemHost(worlds.GetStaticSystemHost()), "SDK root");
        Success(scheduler.RegisterScopeProvider(worlds.ScopeProvider()), "SDK scopes");
        Success(worlds.BindSchedulerTopology(scheduler.TopologyCallbacks()), "SDK topology");
        Success(scheduler.SetEpochBoundaryHandler({&worlds, [](void*) noexcept {}, [](void*) noexcept {}, {},
            [](void*) noexcept { return true; }}), "SDK boundary");
        auto world = worlds.CreateWorld("installed SDK view", ValidationMode::Safe, WorldModuleMode::Manual);
        Success(world, "SDK World");
        if (accessView) {
            // A loaded dependency alone is not an installed provider closure.
            if (!typed && !handleView) {
            auto missing = worlds.PrepareInstall(world.Value(), definition.Value().Owner(), definition.Value().ResourceHost(),
                definition.Value().Descriptor(), definition.Value().CodeLifetime()); Success(missing, "missing-closure candidate");
            const auto failureRevision = events.Stats().NextRevision;
            auto rejected = worlds.BuildCandidatePlan(missing.Value());
            Require(!rejected, "uninstalled Resource provider reached Access publication");
            bool precise = false;
            const auto failures = events.Reader().Snapshot(failureRevision, 64);
            for (const auto& e : failures.Events) if (e.Code == "access.provider_outside_closure" &&
                e.Producer.World == world.Value()) precise = true;
            Require(precise, "missing closure did not retain Resource provider diagnostic");
            worlds.Cancel(missing.Value());
            }
            auto providerDefinition = modules.AcquireDefinition(provider.Value()); Success(providerDefinition, "Resource dependency definition");
            if (handleView) Require(providerDefinition.Value().Owner() != definition.Value().Owner(),
                "cross-owner fixture accidentally uses same module generation");
            Require(definition.Value().Descriptor().Dependencies.size() == 1 &&
                definition.Value().Descriptor().Dependencies.front().Id == providerDefinition.Value().Descriptor().Id,
                "Resource dependency identity not resolved from real descriptor");
            // Normal Static installation publishes the actual provider generation
            // in the Host closure; never hand-fill a scope or runtime plan pin.
            auto providerCandidate = worlds.PrepareStaticInstall(providerDefinition.Value().Owner(),
                providerDefinition.Value().ResourceHost(), providerDefinition.Value().Descriptor(), providerDefinition.Value().CodeLifetime());
            Success(providerCandidate, "Resource dependency Static installation");
            auto providerPlan = worlds.BuildCandidatePlan(providerCandidate.Value()); Success(providerPlan, "Resource dependency plan");
            Success(worlds.Commit(providerCandidate.Value()), "Resource dependency commit"); worlds.Retire(providerCandidate.Value());
            if (typed) {
                // Module-owned codecs are Static providers even when a World
                // command in the same image consumes their native objects.
                auto selfProvider = worlds.PrepareStaticInstall(definition.Value().Owner(),
                    definition.Value().ResourceHost(), definition.Value().Descriptor(), definition.Value().CodeLifetime());
                Success(selfProvider, "typed codec Static installation");
                auto selfPlan = worlds.BuildCandidatePlan(selfProvider.Value()); Success(selfPlan, "typed codec Static plan");
                Success(worlds.Commit(selfProvider.Value()), "typed codec Static commit"); worlds.Retire(selfProvider.Value());
            }
        }
        const auto beforeBinding = test::ExplicitResourceBudget()->Snapshot();
        auto candidate = worlds.PrepareInstall(world.Value(), definition.Value().Owner(), definition.Value().ResourceHost(),
            definition.Value().Descriptor(), definition.Value().CodeLifetime()); Success(candidate, "SDK candidate");
        auto plan = worlds.BuildCandidatePlan(candidate.Value()); Success(plan, "SDK prepared graph");
        if (bindingCost) {
            const auto after = test::ExplicitResourceBudget()->Snapshot();
            unsigned i = 0;
            for (auto subsystem : {BudgetSubsystem::Resource, BudgetSubsystem::Graph}) {
                const auto n = BudgetSubsystemIndex(subsystem);
                (*bindingCost)[i++] = after.Subsystems[n].ChargedBytes - beforeBinding.Subsystems[n].ChargedBytes;
                (*bindingCost)[i++] = after.Subsystems[n].ReservedBytes - beforeBinding.Subsystems[n].ReservedBytes;
            }
            (*bindingCost)[4] = resources.DiagnosticSnapshot().ActivePayloadBindings;
        }
        Success(worlds.Commit(candidate.Value()), "SDK commit"); worlds.Retire(candidate.Value());
        if (accessView) {
            plan = worlds.BuildRuntimePlanSnapshot(); Success(plan, "Resource Access resident plan");
            if (handleView) {
                auto providerDefinition = modules.AcquireDefinition(provider.Value()); Success(providerDefinition, "handle View codec owner");
                unsigned entries = 0;
                for (const auto& unit : plan.Value()->Units()) for (const auto& grants : unit->Commands().HostAccessGrants()) {
                    if (grants->Owner() != definition.Value().Owner()) continue;
                    for (const auto& entry : grants->Entries()) {
                        Require(entry.Provider == providerDefinition.Value().Owner() && entry.Provider != grants->Owner() &&
                            entry.Mode == TYE_ABI_ACCESS_READ, "Handle View Grant does not point to actual independent codec owner");
                        ++entries;
                    }
                }
                Require(entries == 2, "failed declarations leaked Grant entries or valid retry missing");
                std::cout << "cross-owner: real installed codec provider differs from consumer; 2 readonly Grants\n";
            }
            auto ticket = scheduler.SubmitPlan(plan.Value()); Success(ticket, "Resource Access submit plan");
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            while (scheduler.QueryBuild(ticket.Value()).State == ExecutionBuildState::Pending &&
                std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            const auto built = scheduler.QueryBuild(ticket.Value());
            Require(built.State == ExecutionBuildState::Ready, built.Failure ? built.Failure->Code() : "Resource Access compile timeout");
            Success(scheduler.QueuePublication(ticket.Value()), "Resource Access publish");
        }
        ViewEvidence("prepared", elements, 0, 0, 0);
        for (unsigned epoch = 1; epoch <= epochs; ++epoch) {
            std::optional<RuntimeChangeTicket> reload;
            std::vector<std::shared_ptr<const HostCommandAccessGrantSet>> originalGrants;
            std::vector<HostCommandAccessGrantSet::Entry> originalEntries;
            std::shared_ptr<PublicationVisibilityGate> originalGate;
            if (typedReload && epoch == 2) {
                {
                    for (const auto& unit : plan.Value()->Units()) for (const auto& grants : unit->Commands().HostAccessGrants()) {
                        if (grants->Owner() != definition.Value().Owner()) continue;
                        auto probe = HostNativeCommandInvocation::Create(grants); Success(probe, "reload original gate probe");
                        Success(probe.Value()->Claim(grants->Command(), grants->Owner(), grants->Scope(), 821, 822, 823, 1), "reload original gate admission");
                        const auto gate = probe.Value()->ClaimOwner()->Gate(); probe.Value()->Finish();
                        Require(!originalGate || originalGate == gate, "reload grants have different publication owners");
                        originalGate = gate;
                        PublicationVisibilityGuard held(gate);
                        Require(grants->PublicationValid(gate.get()), "original installed CAPTURE publication invalid before reload");
                        originalGrants.push_back(grants);
                        for (const auto& entry : grants->Entries()) {
                            Require(entry.Provider == definition.Value().Owner(), "reload evidence mixed a different provider");
                            originalEntries.push_back(entry);
                        }
                    }
                }
                Require(!originalGrants.empty(), "reload did not retain actual installed CAPTURE Grant set");
                auto requested = accessChanges->RequestReload(consumer.Value()); Success(requested, "installed typed reload request");
                reload = requested.Value();
                RuntimeChangeStatus status;
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
                do {
                    status = accessChanges->Poll(*reload);
                    if (status.State == RuntimeChangeState::Queued || status.State == RuntimeChangeState::Failed) break;
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                } while (std::chrono::steady_clock::now() < deadline);
                if (status.Failure) std::cerr << "typed reload " << status.Failure->Code() << ": " << status.Failure->Message() << '\n';
                Require(status.State == RuntimeChangeState::Queued, "installed typed reload did not reach publication");
            }
            std::exception_ptr controlFailure;
            const auto barrier = root / "typed-lifecycle";
            std::atomic<bool> preparationEntered{false};
            SchedulerEpochPreparationHook preparation;
            std::jthread controller; // Join before destroying any referenced local on every exit.
            if (boundaryAbort && epoch == 2) {
                auto prepared = scheduler.PrepareAsyncQuiesce(definition.Value().Owner(), world.Value());
                Success(prepared, "actual installed plan boundary Prepare");
                const auto transaction = prepared.Value();
                Require(transaction->ExecutionOwner && !transaction->Workers.empty() &&
                    std::all_of(transaction->Workers.begin(), transaction->Workers.end(), [&](const auto& p) {
                        return p.Arena && p.Owner == definition.Value().Owner() && p.Scope == AsyncScopeIdentity(world.Value());
                    }), "boundary Prepare had no actual owner/scope Worker participant");
                preparation = {&preparationEntered, [](void* p) noexcept {
                    static_cast<std::atomic<bool>*>(p)->store(true); return true;
                }};
                const auto bytes = std::filesystem::file_size(consumerTrace);
                controller = std::jthread([&, transaction, bytes] {
                    try {
                        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(3);
                        while (!preparationEntered.load() && std::chrono::steady_clock::now() < end) std::this_thread::yield();
                        Require(preparationEntered && transaction->Phase.load() == AsyncQuiesceTransactionPhase::Prepared &&
                            std::filesystem::file_size(consumerTrace) == bytes,
                            "prepared active plan ran callback or did not enter Scheduler");
                        Success(scheduler.AbortAsyncQuiesce(transaction), "installed boundary Abort");
                    } catch (...) {
                        controlFailure = std::current_exception();
                        (void)scheduler.AbortAsyncQuiesce(transaction);
                    }
                });
            } else if (lifecycle && std::string_view(lifecycle) != "queued-cancel" && !boundaryAbort) {
                Environment("TYE_TEST_TYPED_BARRIER", barrier.c_str());
                controller = std::jthread([&] {
                    const auto signal = [&](const char* suffix) { std::ofstream(barrier.string() + suffix) << '1'; };
                    const auto wait = [&](const char* suffix) {
                        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
                        while (std::chrono::steady_clock::now() < end) {
                            std::ifstream f(barrier.string() + suffix); if (f.get() == '1') return;
                            std::this_thread::sleep_for(std::chrono::milliseconds(1));
                        }
                        throw std::runtime_error("Host typed lifecycle barrier timeout");
                    };
                    try {
                        wait(".entered");
                        Require(resources.DiagnosticSnapshot().ActivePayloadLeases == 2,
                            "Running installed Task must hold native and View original guards");
                        if (std::string_view(lifecycle) == "source-drain") {
                            auto draining = resources.PrepareHostShutdown(std::chrono::steady_clock::now());
                            Require(!draining && draining.GetError().Code() == "resource.host_shutdown_blocked",
                                "actual Resource provider drain must retain in-flight admitted calls");
                            signal(".prepared");
                            return;
                        }
                        signal(".prepared"); wait(".observed");
                        wait(".cancelled");
                        scheduler.PumpAsyncRetirements();
                        Require(resources.DiagnosticSnapshot().ActivePayloadLeases == 2 &&
                            !modules.PreflightUnload(consumer.Value()),
                            "cancel pump released Running Resource or installed code");
                        signal(".host-observed");
                    } catch (...) {
                        controlFailure = std::current_exception();
                        signal(".failed");
                        signal(".prepared"); signal(".continue"); signal(".host-observed");
                    }
                });
            }
            const auto firstRunRevision = events.Stats().NextRevision;
            auto run = scheduler.Run(1, preparation);
            if (reload) {
                Success(run, "typed reload publication Epoch");
                Require(!run.Value().Failed && !run.Value().CoreFatal, "typed reload publication failed");
                accessChanges->CompletePublicationsAtEpochBoundary();
                Require(accessChanges->Query(*reload).State == RuntimeChangeState::Published &&
                    modules.GetCodeGeneration(consumer.Value()) == 2, "typed reload did not commit actual generation");
                {
                    PublicationVisibilityGuard held(originalGate);
                    std::size_t i = 0;
                    for (const auto& grants : originalGrants) {
                        Require(!grants->PublicationValid(originalGate.get()), "old consumer/provider publication authority survived replacement");
                        for (const auto& entry : grants->Entries()) {
                            const auto& previous = originalEntries.at(i++);
                            Require(entry.Grant == previous.Grant && entry.Provider == previous.Provider &&
                                entry.ProviderScope == previous.ProviderScope && entry.Begin == previous.Begin && entry.End == previous.End &&
                                entry.LayoutRevision == previous.LayoutRevision && entry.Mode == previous.Mode &&
                                entry.Handle.Index == previous.Handle.Index && entry.Handle.Generation == previous.Handle.Generation &&
                                entry.Handle.Provider == previous.Handle.Provider && entry.AccessCount == previous.AccessCount,
                                "reload mutated an original Grant identity/provider/range/mode");
                            for (std::size_t j = 0; j < entry.AccessCount; ++j) {
                                const auto& a = entry.Accesses[j]; const auto& b = previous.Accesses[j];
                                Require(a.Command == b.Command && a.Key == b.Key && a.Mode == b.Mode &&
                                    a.Layout.Context == b.Layout.Context && a.Layout.Revision == b.Layout.Revision,
                                    "reload changed original captured Key/layout route");
                            }
                        }
                    }
                }
                auto latest = resources.ResolveScopedLoad(typedSources.front()); Success(latest, "reload shared identity");
                Require(latest.Value().PayloadRevision == 2, "reload did not publish actual shared payload revision");
                Require(modules.SnapshotResidentGenerations(consumer.Value()).size() >= 2,
                    "old plan/independent payload lost old generation pin during reload");
                std::cout << "typed reload: original CAPTURE sets=" << originalGrants.size()
                    << " unchanged; old publication rejected; same shared handle revision=2; old generation retained\n";
                struct ReloadPreparation { RuntimeChangeCoordinator* Changes; ResourceManager* Resources; } next{accessChanges.get(), &resources};
                run = scheduler.Run(1, {&next, [](void* p) noexcept {
                    auto& next = *static_cast<ReloadPreparation*>(p);
                    next.Changes->PrepareControlThread(); next.Resources->RetireCommittedResourceUpdates(); return true;
                }});
            }
            if (controller.joinable()) controller.join();
            if (controlFailure) std::rethrow_exception(controlFailure);
            if (!run || run.Value().Executed != 1 || run.Value().Failed != 0 || run.Value().CoreFatal) {
                std::cerr << "view callback failed language=" << (cEvidence ? "C" : "CPP")
                          << " elements=" << elements << " epoch=" << epoch << '\n';
                if (run) {
                    const auto& report = run.Value();
                    std::cerr << "Executed=" << report.Executed << " Failed=" << report.Failed
                              << " Skipped=" << report.Skipped << " CoreFatal=" << report.CoreFatal
                              << " StopReason=" << static_cast<unsigned>(report.StopReason)
                              << " FatalEpoch=" << report.FatalEpoch << '\n';
                } else {
                    std::cerr << "Scheduler report unavailable: " << run.GetError().Code() << ": "
                              << run.GetError().Message() << '\n';
                }
                const auto diagnostic = events.Reader().Snapshot(firstRunRevision, 32);
                for (const auto& event : diagnostic.Events) {
                    const auto& owner = event.Producer.Module;
                    std::cerr << "event revision=" << event.Revision << " code=" << event.Code.View()
                              << " message=" << event.Message.View() << " owner=" << owner.Module.Index
                              << ':' << owner.Module.Generation << ':' << owner.CodeGeneration;
                    for (const auto& subject : event.Subjects) {
                        std::cerr << " subject(kind=" << static_cast<unsigned>(subject.Kind) << ")=";
                        for (const auto value : subject.Values) std::cerr << value << ',';
                    }
                    std::cerr << '\n';
                }
                std::cerr << "diagnostics complete=" << diagnostic.Complete
                          << " hasMore=" << diagnostic.HasMore << " revisionGap=" << diagnostic.RevisionGap << '\n';
            }
            Success(run, "view Scheduler callback");
            Require(run.Value().Executed == 1 && run.Value().Failed == 0 && !run.Value().CoreFatal,
                "installed view callback result rejected; see language and Scheduler diagnostics above");
            Require(resources.DiagnosticSnapshot().ActivePayloadLeases == 0, "SDK callback Finish retained a guard");
            if (lifecycle || handleView) {
                scheduler.PumpAsyncRetirements();
                Require(resources.DiagnosticSnapshot().ActivePayloadOccupations == 0,
                    "installed typed physical Finish retained an occupation");
                std::cout << "typed lifecycle=" << (lifecycle ? lifecycle : "cross-owner") << " actual Task callback/Finish validated\n";
            }
            std::ifstream input(trace); const std::string value(std::istreambuf_iterator<char>(input), {});
            Require(benchmark || (std::count(value.begin(), value.end(), 'V') == epoch * guards &&
                std::count(value.begin(), value.end(), 'v') == epoch * guards && value.find('!') == std::string::npos),
                "all view guards must return exactly once per callback");
        }
        ViewEvidence("callback-finished", elements, 0, 0, 0);
        std::ifstream output(consumerTrace); std::string label; unsigned count = 0, n = 0; double sum = 0;
        if (cEvidence) {
            std::uint32_t index, generation; std::uint64_t revision; std::string address;
            while (output >> index >> generation >> revision >> address >> sum) {
                ++count; Require(generation && revision && sum == 3 * elements * (elements - 1), "C view direct result mismatch");
            }
        } else if (typedReload) while (output >> label >> n >> sum) {
            ++count; Require(label == "reload" && n == count && sum == count, "installed reload exact generation/revision trace");
        } else while (output >> label >> n >> sum) {
            ++count; Require(label == (accessView ? "access" : "sdk") && n == count && sum == 3 * elements * (elements - 1), "SDK direct result trace mismatch");
        }
        Require(benchmark || count == epochs, "missing actual view callback assertions");
        if (lifecycle || handleView) {
            std::ifstream drops(root / "payload-drops.trace");
            const std::string destroyed(std::istreambuf_iterator<char>(drops), {});
            const auto expected = handleView ? epochs : std::string_view(lifecycle) == "running-cancel" ? 1u :
                epochs * (std::string_view(lifecycle) == "source-drain" ? 3u : 2u);
            Require(destroyed == std::string(expected, 'D'), "reclaimed installed typed payload not destroyed exactly once");
        }
        if (boundaryAbort) {
            auto prepared = scheduler.PrepareAsyncQuiesce(definition.Value().Owner(), world.Value());
            Success(prepared, "installed boundary Prepare for Commit");
            Require(prepared.Value()->ExecutionOwner && !prepared.Value()->Workers.empty(), "empty boundary Commit transaction");
            Success(scheduler.CommitAsyncQuiesce(prepared.Value()), "installed boundary Commit");
            Require(!scheduler.AbortAsyncQuiesce(prepared.Value()), "Abort revived committed installed identity");
        }
        if (lifecycle && std::string_view(lifecycle) == "source-drain") {
            const auto closedEvidence = [&](std::uint64_t revision, bool binding = false) {
                bool found = false;
                for (const auto& event : events.Reader().Snapshot(revision, 64).Events) {
                    const auto code = event.Code.View(), message = event.Message.View();
                    std::cout << "typed drain event " << code << ": " << message << '\n';
                    if (code == "resource.host_closed" || code == "resource.host_provider_unavailable" ||
                        message.find("resource.host_closed") != std::string_view::npos ||
                        message.find("resource.host_provider_unavailable") != std::string_view::npos ||
                        (binding && code == "system_host.command_bind_failed" &&
                         message == "resource.load_owner_mismatch: The resource route does not authorize this generation.")) {
                        found = true;
                        std::cout << "typed drain diagnostic " << code << ": " << message << '\n';
                    }
                }
                return found;
            };
            auto another = worlds.CreateWorld("post-drain Bind", ValidationMode::Safe, WorldModuleMode::Manual);
            Success(another, "post-drain World");
            auto install = worlds.PrepareInstall(another.Value(), definition.Value().Owner(), definition.Value().ResourceHost(),
                definition.Value().Descriptor(), definition.Value().CodeLifetime());
            Success(install, "post-drain candidate");
            const auto bindRevision = events.Stats().NextRevision;
            auto rejectedBind = worlds.BuildCandidatePlan(install.Value());
            if (!rejectedBind) std::cout << "typed drain Bind " << rejectedBind.GetError().Code() << ": " << rejectedBind.GetError().Message() << '\n';
            // CreateResourceLoadScope deliberately aggregates a closed Host
            // route with owner mismatch. This is the same definition/Host and
            // generation that bound successfully above, now in Draining.
            Require(!rejectedBind && closedEvidence(bindRevision, true), "new installed Bind lacked Host-drain diagnostic");
            worlds.Cancel(install.Value());
            const auto before = std::filesystem::file_size(consumerTrace);
            const auto claimRevision = events.Stats().NextRevision;
            auto rejected = scheduler.Run(1);
            Require(std::filesystem::file_size(consumerTrace) == before &&
                (!rejected || rejected.Value().Failed || rejected.Value().CoreFatal) && closedEvidence(claimRevision),
                "Host drain admitted a new compiled Command claim");
            std::cout << "typed source-drain: new Bind, Command claim, occupation rejected; admitted queued/Running preserved\n";
        }
        if (typedReload) {
            // The reload assertions deliberately retain the old definition,
            // plan and independent payload. Published is not physical exit:
            // return those fixture owners before destroying the coordinator.
            Require(!accessChanges->PrepareStop(),
                "retained old-generation fixture owners must block physical retirement");
            for (auto source : typedSources)
                Success(resources.ReleaseScopedLoad(source), "typed reload existing owner release");
            typedSources.clear();
            resources.PumpScopedLoads();
            plan = decltype(plan)::Failure("released", "released old plan fixture");
            candidate = decltype(candidate)::Failure("released", "released old candidate fixture");
            definition = decltype(definition)::Failure("released", "released old definition fixture");
            const auto retirementDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            bool retired = accessChanges->PrepareStop();
            while (!retired && std::chrono::steady_clock::now() < retirementDeadline) {
                accessChanges->PrepareControlThread();
                retired = accessChanges->PrepareStop();
                if (!retired) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            Require(retired && modules.SnapshotResidentGenerations(consumer.Value()).size() == 1,
                "old typed codec generation must retire after the final fixture owner returns");
            std::cout << "typed reload: held owners block retirement; final fixture owners returned; old generation retired\n";
        }
        Require(!modules.PreflightUnload(provider.Value()), accessView ?
            "installed provider and prepared payload owners must retain provider code" : "prepared payload must retain provider code");
        Success(scheduler.ClearEpochBoundaryHandler(&worlds), "SDK clear boundary");
        worlds.UnbindSchedulerTopology(&scheduler);
    }
    for (auto source : typedSources) Success(resources.ReleaseScopedLoad(source), "typed existing Handle owner release");
    resources.PumpScopedLoads(); modules.DrainCommittedRetirements();
    if (lifecycle && std::string_view(lifecycle) == "source-drain") {
        typedSources.clear();
        Require(resources.DiagnosticSnapshot().ActivePayloadLeases == 0 &&
            resources.DiagnosticSnapshot().ActivePayloadOccupations == 0, "Host destruction must not clean an in-flight guard");
        Success(resources.PrepareHostShutdown(std::chrono::steady_clock::now() + std::chrono::seconds(2)),
            "Resource Host explicit final drain");
        resourceOwner.reset(); // Complete Host retirement before unloading its codec DSO.
    }
    Success(modules.ShutdownModuleAtEpochBoundary(consumer.Value()), "SDK consumer shutdown");
    if (handleView) {
        std::ifstream before(trace); const std::string held(std::istreambuf_iterator<char>(before), {});
        Require(held.find('X') == std::string::npos && held.find('!') == std::string::npos,
            "consumer shutdown retired independent codec early");
    }
    Success(modules.ShutdownModuleAtEpochBoundary(provider.Value()), "SDK provider shutdown");
    std::ifstream input(trace); const std::string value(std::istreambuf_iterator<char>(input), {});
    Require(benchmark || ((typed || value.find('R') != std::string::npos) && value.back() == 'X' && value.find('!') == std::string::npos),
        "SDK payload/code retirement order");
    if (handleView) Require(value.rfind('v') < value.find('R') && value.find('R') < value.find('X'),
        "cross-owner guard then payload then codec retirement order");
    if (!benchmark) std::cout << "view callbacks=" << epochs << " guards=" << epochs * guards << " elements=" << elements << " C=" << cEvidence << '\n';
}

void RunHBenchmark(const std::filesystem::path& root, char** argv, bool cConsumer) {
    Require(std::string_view(TYE_RESOURCE_TEST_BUILD_CONFIG) == "Release", "H requires the Release build, not Debug or sanitizer timing");
    struct EndBenchmark {
        ~EndBenchmark() {
            Environment("TYE_TEST_VIEW_BENCHMARK", nullptr);
            Environment("TYE_TEST_VIEW_ELEMENTS", nullptr);
        }
    } end;
    resource_manager_test::SetViewEvidenceHook(nullptr);
    Environment("TYE_TEST_VIEW_EVIDENCE", nullptr);
    Environment("TYE_TEST_CODEC_TRACE", nullptr);
    Environment("TYE_TEST_VIEW_CONSUMER_TRACE", nullptr);
    Environment("TYE_TEST_RESOURCE_LOAD_TYPE", fake_data::Mesh::TyeStableTypeName);
    Environment("TYE_TEST_RESOURCE_LOAD_ADDRESS", "shared.fbx");
    for (const unsigned elements : {64u, 4096u, 65536u}) {
        const auto directory = root / std::to_string(elements);
        std::filesystem::create_directories(directory);
        const auto log = directory / "samples.trace";
        const auto size = std::to_string(elements);
        Environment("TYE_TEST_VIEW_BENCHMARK", log.c_str());
        Environment("TYE_TEST_VIEW_ELEMENTS", size.c_str());
        RunSdkView(directory, argv, elements, cConsumer);
        std::ifstream input(log); std::string label, language;
        unsigned rows = 0, batch = 0, mode = 0;
        std::uint64_t n = 0, operations = 0, ns = 0; double sum = 0;
        while (input >> label >> language >> n >> batch >> mode >> operations >> ns >> sum) {
            Require(label == "H" && language == (cConsumer ? "C" : "CPP") && n == elements &&
                batch == rows / 4 && mode == (batch + rows % 4) % 4 && operations == ViewBenchOperations(n) && ns > 0 &&
                sum == static_cast<double>(mode == 3 ? n : 3 * n * (n - 1)) * operations,
                "H sample size/order/checksum mismatch");
            ++rows;
            std::cout << label << ' ' << language << ' ' << n << ' ' << batch << ' ' << mode << ' '
                      << operations << ' ' << ns << ' ' << std::fixed << std::setprecision(0) << sum << '\n';
        }
        Require(input.eof() && rows == 48, "H missing finite sample batches");
    }
}

void ObserveGHost(const char* operation, const TyeAbiResourceViewV1* view) noexcept {
    const auto bytes = !view ? 0 : std::string_view(operation) == "array-descriptor-copy"
        ? view->ArrayCount * sizeof(TyeResourceViewArrayV1) : sizeof(*view);
    ViewEvidence(operation, bytes, view ? view->ArrayCount : 0, view ? view->PayloadRevision : 0, 0);
    if (view) for (std::uint32_t i = 0; i < view->ArrayCount; ++i) {
        const auto& a = view->Arrays[i];
        ViewEvidence("host-array", reinterpret_cast<std::uintptr_t>(a.Data), a.ExtentBytes, a.Count, a.StrideBytes);
    }
}

void RunGEvidence(const std::filesystem::path& root, char** argv, bool cConsumer) {
    struct EndEvidence {
        ~EndEvidence() {
            resource_manager_test::SetViewEvidenceHook(nullptr);
            Environment("TYE_TEST_VIEW_EVIDENCE", nullptr);
            Environment("TYE_TEST_VIEW_ELEMENTS", nullptr);
        }
    } end;
    using Counts = std::map<std::string, std::array<std::uint64_t, 3>>;
    Counts baseline;
    for (const unsigned elements : {5u, 64u}) {
        const auto directory = root / std::to_string(elements);
        std::filesystem::create_directories(directory);
        const auto log = directory / "evidence.trace";
        const auto size = std::to_string(elements);
        Environment("TYE_TEST_VIEW_EVIDENCE", log.c_str());
        Environment("TYE_TEST_VIEW_ELEMENTS", size.c_str());
        Environment("TYE_TEST_RESOURCE_LOAD_TYPE", fake_data::Mesh::TyeStableTypeName);
        Environment("TYE_TEST_RESOURCE_LOAD_ADDRESS", "shared.fbx");
        resource_manager_test::SetViewEvidenceHook(&ObserveGHost);
        RunSdkView(directory, argv, elements, cConsumer);
        resource_manager_test::SetViewEvidenceHook(nullptr);

        Counts counts;
        std::uint64_t decodeBytes = 0, inputBytes = 0, descriptorBytes = 0;
        unsigned phase = 0, loops = 0, outputViews = 0, ownerIndex = 0, hostIndex = 0;
        bool inLoop = false, prepared = false, finished = false;
        std::vector<std::array<std::uint64_t, 4>> arrays;
        std::ifstream input(log); std::string event; std::array<std::uint64_t, 4> fields{};
        while (input >> event >> fields[0] >> fields[1] >> fields[2] >> fields[3]) {
            std::cout << "G " << (cConsumer ? "C" : "CPP") << ' ' << elements << ' ' << event;
            for (const auto value : fields) std::cout << ' ' << value;
            std::cout << '\n';
            if (event == "prepared") { prepared = true; phase = 1; }
            if (event == "consumer-borrow-begin") Require(prepared, "callback preceded actual prepared plan");
            if (event == "loop-begin") { Require(!inLoop && prepared, "loop phase mismatch"); inLoop = true; phase = 2; }
            if (event == "loop-end") {
                Require(inLoop && fields[0] == elements && fields[1] == 3 * elements * (elements - 1) &&
                    fields[2] == (cConsumer ? 0 : elements * sizeof(TestViewVertex)), "actual element loop checksum/copy evidence mismatch");
                inLoop = false; phase = 1; ++loops;
            }
            if (event == "callback-finished") finished = true;
            if (event.starts_with("host-")) {
                Require(!inLoop, "actual Host entry occurred in the element loop");
                ++counts[event][phase];
            }
            if (event.starts_with("owner-")) {
                Require(!inLoop, "owner codec/guard operation occurred in the element loop");
                ++counts[event][phase];
            }
            if (event == "owner-decode") { Require(phase == 0, "Borrow decoded payload"); inputBytes += fields[0]; }
            if (event == "owner-decode-copy") { Require(phase == 0 && fields[2] == 1, "Borrow copied decoded payload"); decodeBytes += fields[0]; }
            if (event == "owner-encode" || event == "owner-clone") Require(phase == 0, "Borrow encoded/cloned payload");
            if (event == "owner-export") { arrays.assign(fields[0], {}); ownerIndex = 0; }
            if (event == "owner-array") { Require(ownerIndex < arrays.size(), "owner array count mismatch"); arrays[ownerIndex++] = fields; }
            if (event == "array-descriptor-copy" || event == "output-descriptor-copy") {
                Require(!inLoop && fields[1] == arrays.size() && fields[2] != 0, "Host revision/array descriptor mismatch");
                Require(fields[0] == (event == "array-descriptor-copy" ? arrays.size() * sizeof(TyeResourceViewArrayV1) : sizeof(TyeAbiResourceViewV1)), "descriptor bytes mismatch");
                descriptorBytes += fields[0]; hostIndex = 0;
                if (event == "output-descriptor-copy") ++outputViews;
            }
            if (event == "host-array") Require(hostIndex < arrays.size() && fields == arrays[hostIndex++], "Host descriptor changed owner buffer/extent/count/stride");
            if (event == "consumer-array") Require(!arrays.empty() && fields[0] == arrays[0][0] && fields[1] == arrays[0][1] && fields[2] == elements && fields[3] != 0, "C consumer buffer/revision differs from owner");
        }
        Require(input.eof() && loops == 1 && finished && !inLoop && decodeBytes != 0 && decodeBytes == inputBytes && outputViews != 0,
            "missing G phase/actual codec/descriptor evidence");
        Require(counts["host-BorrowViewLoad"][1] == (cConsumer ? 2 : 4) && counts["host-ReleaseViewLoad"][1] != 0 &&
            counts["host-QueryViewLoad"][1] != 0 && counts["host-DeclareViewLoad"][0] != 0,
            "actual Host observer did not record prepare/Borrow/Query/Release");
        // Counts must be independent of element scale; byte totals intentionally
        // differ during preparation and SDK local element value copies.
        if (elements == 5) baseline = counts;
        else Require(counts == baseline, "Host/codec entry count grew with element count");
        std::cout << "G SUMMARY " << (cConsumer ? "C" : "CPP") << " elements=" << elements
                  << " decode_copy=" << decodeBytes << " descriptor_copy=" << descriptorBytes
                  << " output_views=" << outputViews << " loop_host=0 evidence=" << log << '\n';
    }
}

void RunProjectColdView(const std::filesystem::path& root, char** argv, std::string_view failure,
                        bool prepareHost = false,unsigned resourceAtStop = 0) {
    std::cerr << "project cold case=" << (failure.empty() ? "success" : failure) << '\n';
    const auto project = root / "Project";
    std::filesystem::create_directories(project / "Assets");
    std::filesystem::create_directories(project / ".tye");
    for (int i : {1, 2, 3, 4, 5, 7})
        std::filesystem::copy_file(argv[i], project / std::filesystem::path(argv[i]).filename());
    const auto name = [&](int i) { return std::filesystem::path(argv[i]).filename().string(); };
    const auto write = [&](const std::filesystem::path& path, const std::string& text) {
        std::ofstream out(path); out << text; Require(bool(out), "write cold project input");
    };
    const auto hexId = [](std::uint64_t value) {
        auto text = Hex(value); return std::string(16 - text.size(), '0') + text;
    };
    write(project / "Assets/shared.fbx", "5\n");
    // Descriptor inspection only authors manifests. No business provider,
    // codec service, objects or resource configuration is installed here.
    Manifest(project / name(1), project / "provider.json");
    Manifest(project / name(7), project / "consumer.json", true);
    Manifest(project / name(5), project / "manager.json", true, true);
    write(project / ".tye/project.json",
        R"({"schemaVersion":1,"id":"test.cold.profile","name":"Cold profile","defaultLaunchProfile":"profile.json"})");
    const auto codec = failure == "codec" ? MakeTypeId("test.absent.codec") : MakeTypeId("test.mesh.codec");
    write(project / "profile.json", std::string(R"({
      "schemaVersion":3,"id":"cold",
      "resources":{"assetRoot":"Assets","updates":{"watch":false,"pollMilliseconds":10,
        "maxPendingMiB":16,"maxPendingMiBPerSource":8,"maxConcurrentPrepares":1,"dirtyPolicy":"reject"},
        "dataCatalogs":[{"id":"tye.fake.primary_data","buildId":"fake-primary-data-build-1","library":")") + name(3) +
        R"("},{"id":"tye.fake.secondary_data","buildId":"fake-secondary-data-build-1","library":")" + name(4) +
        R"("}],"importers":[{"id":"tye.fake_fbx","buildId":"fake-fbx-build-1","version":"1.0.0","library":")" + name(2) +
        R"(","extensions":[".fbx"]}],"representations":[{"stableType":")" + hexId(StableTypeIdOf<fake_data::Mesh>()) +
        R"(","representation":")" + hexId(MakeTypeId("test.mesh.representation")) +
        R"(","recipe":")" + hexId(MakeTypeId("test.mesh.recipe")) +
        R"(","catalogId":"tye.fake.primary_data","providerModuleId":"test.abi13.c_fixture","codecId":")" + hexId(codec) +
        R"("}]},"modules":[{"manifest":"provider.json","watch":false},{"manifest":"consumer.json","watch":false}],
        "staticInstall":["test.installed.sdk_view"],"worlds":[
          {"key":"a","name":"World A","validation":"safe","startActive":true,"install":["test.installed.sdk_view"]},
          {"key":"b","name":"World B","validation":"safe","startActive":true,"install":["test.installed.sdk_view"]}]})");
    write(root / "runtime.json", R"({"schemaVersion":4,
      "projectManager":{"manifest":"Project/manager.json","projectRoot":"Project","launchProfile":"profile.json","restartOnChange":false},
      "scheduler":{"ambiguousAccessPolicy":"reject"}})");
    const auto trace = root / "provider.trace", consumerTrace = root / "consumer.trace";
    if (prepareHost) return; // Reuse input authorship, not the RuntimeControl harness.
    Environment("TYE_TEST_STABLE_VIEW", "1"); Environment("TYE_TEST_VIEW_SHAPE", "1");
    Environment("TYE_TEST_VIEW_COLD", "1"); Environment("TYE_TEST_CODEC_TRACE", trace.c_str());
    Environment("TYE_TEST_VIEW_CONSUMER_TRACE", consumerTrace.c_str());
    Environment("TYE_TEST_CODEC_FAIL_DECODE", failure == "decode" ? "1" : nullptr);
    if (failure == "missing") std::filesystem::rename(project / "Assets/shared.fbx", project / "Assets/other.fbx");
    const auto readTrace = [&] {
        std::ifstream input(trace); return std::string(std::istreambuf_iterator<char>(input), {});
    };
    const auto count = [&](char c) { const auto text = readTrace(); return std::count(text.begin(), text.end(), c); };
    struct Observation { unsigned Run, World, WorldGeneration, Shared, SharedGeneration, Independent, IndependentGeneration; double Sum; };
    const auto observations = [&] {
        std::vector<Observation> result; std::ifstream in(consumerTrace); std::string label; Observation row{};
        while (in >> label >> row.Run >> row.World >> row.WorldGeneration >> row.Shared >>
               row.SharedGeneration >> row.Independent >> row.IndependentGeneration >> row.Sum) {
            Require(label == "cold" && row.Sum == 60, "cold callback did not read actual file values");
            result.push_back(row);
        }
        Require(in.eof(), "partial cold consumer trace");
        return result;
    };
    EventLog events;
    ResourceManager resources(events, test::ExplicitResourceBudget());
    ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport()); modules.BindResourceManager(resources);
    WorldManager worlds(events); worlds.BindCapabilityContext(modules.Capabilities());
    Success(worlds.GetStaticSystemHost().ProvideContext(modules.Capabilities()), "project capability context");
    Executor executor; Scheduler scheduler(executor, events);
    Success(scheduler.RegisterRootSystemHost(worlds.GetStaticSystemHost()), "project static root");
    Success(scheduler.RegisterScopeProvider(worlds.ScopeProvider()), "project scope provider");
    Success(worlds.BindSchedulerTopology(scheduler.TopologyCallbacks()), "project topology");
    auto configuration = service::LoadRuntimeConfiguration(root / "runtime.json");
    Success(configuration, "real runtime.json");
    service::ProjectSession session;
    auto sessionOpened = session.Open({configuration.Value().ProjectManager.Manifest,
        configuration.Value().ProjectManager.ProjectRoot, configuration.Value().ProjectManager.LaunchProfile,
        configuration.Value().Source, std::chrono::milliseconds(1)}, modules);
    Success(sessionOpened, "production ProjectSession v5");
    const auto& assembly = session.Current().Assembly;
    Require(assembly.Resources && assembly.Resources->Representations.size() == 1 &&
        assembly.Resources->Representations.front().CodecId == codec && assembly.Worlds.size() == 2,
        "profile selection did not reach Host assembly");
    Require(count('D') == 0 && count('V') == 0 && resources.DiagnosticSnapshot().ActivePayloadBindings == 0,
        "business resource work happened before Start");
    RuntimeControl runtime(resources, modules, worlds, scheduler, events);
    const auto before = scheduler.PublicationRevision();
    const auto started = runtime.Start(assembly); // The only Start in this scenario.
    struct Boundary {
        RuntimeControl& Runtime;
        Scheduler& Scheduling;
        bool Allowed = true;
        ~Boundary() { static_cast<void>(Scheduling.ClearEpochBoundaryHandler(this)); }
    } boundary{runtime, scheduler};
    if (started) {
        // Same Host lifecycle wiring as DefaultEpochBoundary: cold Start
        // precedes registration, then preparation and boundary own progress.
        Success(scheduler.SetEpochBoundaryHandler({&boundary,
            [](void* context) noexcept {
                auto& value = *static_cast<Boundary*>(context);
                value.Allowed = value.Runtime.CommitReadyAtEpochBoundary().Ready;
            },
            [](void* context) noexcept {
                static_cast<Boundary*>(context)->Runtime.CompleteAtEpochBoundary();
            }, {},
            [](void* context) noexcept { return static_cast<Boundary*>(context)->Allowed; }}),
            "production runtime boundary callbacks");
    }
    Environment("TYE_TEST_CODEC_FAIL_DECODE", nullptr);
    const auto stop = [&] {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        auto result = runtime.Stop();
        while (!result && std::chrono::steady_clock::now() < until) {
            resources.RetireCommittedResourceUpdates();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            result = runtime.Stop();
        }
        if(!result)std::cerr<<"cold Stop failed: "<<result.GetError().Code()<<": "<<result.GetError().Message()<<'\n';
        Success(result, "project cold Stop");
    };
    if (!failure.empty()) {
        Require(!started, "invalid profile/provider must fail before publication");
        std::cout << "rejected " << failure << ": " << started.GetError().Code() << '\n';
        stop();
        Require(scheduler.PublicationRevision() == before && count('V') == 0 &&
            resources.DiagnosticSnapshot().ActivePayloadBindings == 0 &&
            resources.DiagnosticSnapshot().ActivePayloadLeases == 0,
            "failed Start published or retained candidate resource ownership");
    } else {
        if (!started) stop();
        Success(started, "single production Start with installed C++ consumer");
        Require(scheduler.PublicationRevision() == before + 1, "cold project must publish once");
        resources.RetireCommittedResourceUpdates();
        const auto run = [&] {
            auto result = scheduler.Run(1, {&runtime, [](void* context) noexcept {
                return static_cast<RuntimeControl*>(context)->PrepareForEpoch().ErrorCode == 0;
            }});
            Success(result, "cold installed callback");
            Require(!result.Value().CoreFatal && !result.Value().Failed, "cold installed callback failed");
            Require(resources.DiagnosticSnapshot().ActivePayloadLeases == 0,
                    "callback Finish retained a provider guard");
            const auto rows = observations();
            Require(count('V') == static_cast<std::ptrdiff_t>(rows.size() * 4) && count('V') == count('v'),
                    "each real callback must return exactly four provider guards");
            return result.Value().Executed;
        };
        Require(run() == 3, "expected Static plus two World callbacks");
        const auto first = observations();
        Require(first.size() == 3 && count('D') == 4, "expected one shared and three independent decoded payloads");
        std::unordered_set<std::uint64_t> scopes, independent;
        for (const auto& row : first) {
            scopes.insert((std::uint64_t(row.World) << 32) | row.WorldGeneration);
            independent.insert((std::uint64_t(row.Independent) << 32) | row.IndependentGeneration);
            Require(row.Shared == first[0].Shared && row.SharedGeneration == first[0].SharedGeneration,
                    "readonly identity was not shared across Static and Worlds");
        }
        Require(scopes.size() == 3 && independent.size() == 3, "scope/independent identities were coalesced");
        Require(run() == 3, "retained graph did not run second callback");
        std::cerr << "cold proof: two epochs passed; retiring World A\n";
        // Remove only one installation through the existing runtime operation.
        // No dynamic Install is used to bypass cold Bind/configuration.
        auto ticket = runtime.Uninstall(started.Value().WorldsByKey.at("a"),
                                        started.Value().ModulesById.at("test.installed.sdk_view"));
        Success(ticket, "retire one World resource scope");
        std::cerr << "cold proof: uninstall accepted\n";
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (runtime.Query(ticket.Value()).State != RuntimeChangeState::Published &&
               std::chrono::steady_clock::now() < until) {
            run();
            const auto status = runtime.Query(ticket.Value());
            Require(status.State != RuntimeChangeState::Failed, "World retirement failed: " +
                (status.Failure ? std::string(status.Failure->Code()) + ": " + std::string(status.Failure->Message()) : "no diagnostic"));
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        Require(runtime.Query(ticket.Value()).State == RuntimeChangeState::Published, "World retirement timed out");
        Require(run() == 2, "retiring World A disturbed Static or World B callbacks");
        resources.PumpScopedLoads(); modules.DrainCommittedRetirements();
        Require(count('R') == 1 && count('D') == 4, "one scope retirement must destroy only its independent payload");
        const auto last = observations();
        Require(last.back().Shared == first[0].Shared && last.back().SharedGeneration == first[0].SharedGeneration,
                "surviving scope readonly identity changed");
        if (resourceAtStop) {
            if (resourceAtStop == 1) {
                std::filesystem::remove(project / "Assets/shared.fbx");
            } else {
                write(project / "Assets/shared.fbx", "6\n");
                // Fail after decoding, before the candidate can be retained.
                // The two remaining consumers must still see their old data.
                {
                    struct RejectCandidate final {
                        RejectCandidate() {
                            resource_manager_test::SetCandidateRetentionFailureHook(+[]() noexcept { return true; });
                        }
                        ~RejectCandidate() { resource_manager_test::SetCandidateRetentionFailureHook(nullptr); }
                    } rejectCandidate;
                    auto rejected = resources.PrepareResourceUpdates();
                    Require(rejected && rejected.Value().Failed == 1 && rejected.Value().Prepared == 0 &&
                            resources.PendingResourceUpdateCount() == 0,
                            "a failed candidate must not reach publication");
                }
                Require(run() == 2, "a failed candidate interrupted the surviving callbacks");
                const auto afterFailure = observations();
                Require(afterFailure.size() == last.size() + 2, "missing callbacks after failed preparation");
                for (auto i = last.size(); i < afterFailure.size(); ++i) {
                    const auto& row = afterFailure[i];
                    Require(row.Shared == first[0].Shared && row.SharedGeneration == first[0].SharedGeneration,
                            "a failed candidate changed the surviving World or Static binding");
                }
            }
            auto prepared = resources.PrepareResourceUpdates();
            Success(prepared, "prepare last source change before Stop");
            Require(prepared.Value().Failed == 0 && prepared.Value().Prepared == 1,
                    "a final source change must remain retryable");
            if (resourceAtStop == 1) {
                using PipelineLock = resource_manager_test::CodecPublicationMutex;
                {
                    test::ReloadMutexBarrier held(resources, PipelineLock::Pipeline);
                    Require(held.Wait(), "could not block the final publication");
                    const auto busy = resources.TryCommitResourceUpdatesAtEpochBoundary();
                    held.Release();
                    Require(!held.TimedOut() && busy.BusySources == 1 && busy.RemovedSources == 0 &&
                            resources.PendingResourceUpdateCount() == 1,
                            "a blocked publication lost its pending removal");
                }
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
                ResourceCommitReport publication;
                do {
                    publication = resources.TryCommitResourceUpdatesAtEpochBoundary();
                    if (publication.RemovedSources == 1) break;
                    std::this_thread::yield();
                } while (std::chrono::steady_clock::now() < deadline);
                Require(publication.RemovedSources == 1, "pending removal never published");
                test::ReloadMutexBarrier held(resources, PipelineLock::Pipeline);
                Require(held.Wait(), "could not contend the diagnostic snapshot");
                auto snapshot = resources.MemorySnapshot();
                held.Release();
                Require(!held.TimedOut() && !snapshot.PreparedComplete,
                        "a busy pipeline reported complete retirement counters");
                // A partial snapshot omits the retired map. Only re-read
                // diagnostics. Do not pump retirement or issue another commit.
                while (!snapshot.PreparedComplete && std::chrono::steady_clock::now() < deadline) {
                    std::this_thread::yield();
                    snapshot = resources.MemorySnapshot();
                }
                Require(snapshot.PreparedComplete && snapshot.RetiredObjectStorageBytes != 0,
                    "final resource publication did not retain its actual old provider objects");
            } else Require(resources.PendingResourceUpdateCount() == 1,
                           "unpublished source update did not retain its real candidate");
            auto stopped=runtime.Stop();if(!stopped)std::cerr<<"final resource Stop failed: "<<stopped.GetError().Code()<<": "<<stopped.GetError().Message()<<'\n';
            Success(stopped,"Stop must retire the final committed resource payloads without another Epoch or caller pump");
            Require(resources.PendingResourceUpdateCount()==0,"Stop retained unpublished source update payloads");
        }else stop();
        resources.PumpScopedLoads(); modules.DrainCommittedRetirements();
        Require(count('R') == count('D') && resources.DiagnosticSnapshot().ActivePayloadLeases == 0,
                "Stop did not retire all four native payloads");
        std::cout << "cold project: Static + two Worlds, real file sum=60, shared identity, independent cleanup, "
                  << count('v') << " exactly-once guards\n";
    }
    Success(session.Close(), "close ProjectManager session");
    const auto final = readTrace();
    Require(count('X') == 1 && !final.empty() && final.back() == 'X' &&
            final.find('!') == std::string::npos && final.find('T') == std::string::npos,
            "provider must retire once after payload cleanup");
    worlds.UnbindSchedulerTopology(&scheduler);
    Environment("TYE_TEST_VIEW_COLD", nullptr);
    Environment("TYE_TEST_CODEC_TRACE", nullptr); Environment("TYE_TEST_VIEW_CONSUMER_TRACE", nullptr);
}

void CheckOccupationIdentityBoundary(ResourceManager& resources, const ModuleDefinitionLease& definition,
    bool occupationAtMax) {
    const auto owner = definition.Owner();
    const LogicalCommandId command{998, 1, 1};
    auto scope = CreateResourceLoadScope(definition.ResourceHost(), owner, command, definition.CodeLifetime());
    Success(scope, "identity occupation scope");
    TyeAbiResourceLoadRequestV1 request{};
    request.StructSize = sizeof(request); request.Policy = TYE_ABI_RESOURCE_LOAD_SHARED_READ_ONLY;
    request.StableType = StableTypeIdOf<fake_data::Mesh>(); request.Address = {"shared.fbx", 10};
    auto token = scope.Value()->Declare(request); Success(token, "identity occupation request");
    TyeAbiResourceViewRequestV1 view{};
    view.StructSize = sizeof(view); view.Acquisition = token.Value(); view.StableType = request.StableType;
    view.Access = TYE_ABI_ACCESS_READ; view.Key = {TEST_MESH_VIEW_ID, TEST_MESH_VIEW_HASH, 1, 0};
    Success(scope.Value()->DeclareView(view), "identity occupation view");
    Success(scope.Value()->Prepare(), "identity occupation prepare");
    auto proof = scope.Value()->CaptureAcquisitionProof(token.Value(), CommandAccessMode::Read);
    Success(proof, "identity occupation proof");
    const auto maximum = std::numeric_limits<std::uint64_t>::max();
    Require(resource_manager_test::SeedNextPayloadTokenIdentityForTesting(resources,
        occupationAtMax ? maximum : maximum - 1), "seed real occupation identity owner");
    HostBorrowIdentity origin{.Invocation = 1, .Execution = 998, .Plan = 1, .Partition = 1, .OriginEpoch = 1,
        .CommandHost = command.Host, .CommandSlot = command.Slot, .CommandGeneration = command.Generation,
        .OwnerIndex = owner.Module.Index, .OwnerGeneration = owner.Module.Generation, .CodeGeneration = owner.CodeGeneration,
        .ScopeKind = 1, .ScopeIdentity = 1, .ScopeGeneration = 1};
    auto occupation = resources.ReserveAccessProof(*proof.Value(), CommandAccessMode::Read, origin, true);
    Success(occupation, "last legal occupation must be admitted");
    Require(resources.DiagnosticSnapshot().ActivePayloadOccupations == 1, "real occupation record not retained");
    auto identity = origin;
    identity.Kind = HostBorrowKind::Task; identity.GroupProvider = 1;
    identity.GroupGeneration = identity.TaskGeneration = 1;
    auto task = resources.BorrowTaskAccessProof(*proof.Value(), occupation.Value(), identity, CommandAccessMode::Read, true);
    if (occupationAtMax) {
        Require(!task && task.GetError().Code() == "resource.lease_token_exhausted" &&
            resources.DiagnosticSnapshot().ActivePayloadLeases == 0 &&
            resources.DiagnosticSnapshot().ActivePayloadOccupations == 1,
            "token exhaustion after MAX occupation must return only the failed Task borrow");
    } else {
        Success(task, "last Task borrow identity");
        Require(task.Value().Token.Id == maximum, "Task borrow did not use the actual final token");
    }
    auto refused = resources.ReserveAccessProof(*proof.Value(), CommandAccessMode::Read, origin, true);
    Require(!refused && refused.GetError().Code() == "resource.lease_token_exhausted" &&
        resources.DiagnosticSnapshot().ActivePayloadOccupations == 1, "exhaustion minted or consumed the original occupation");
    scope.Value()->RequestCancellation(); scope.Value()->Cancel();
    Require(resources.DiagnosticSnapshot().ActivePayloadBindings == 0 &&
        resources.DiagnosticSnapshot().ActivePayloadOccupations == 1, "scope cancellation prematurely returned Task physical occupation");
    if (task) {
        abi::ModuleError error{}; const auto api = resources.PayloadLeaseHostApi();
        Require(!api.Release(api.Context, task.Value().Token, &error) &&
            std::string_view(error.Code) == "resource.task_authority_mismatch", "Command consumed the final Task token");
        Success(resources.ReleaseTaskPayload(task.Value().Token, identity), "last Task token returns after cancellation");
        Require(!resources.ReleaseTaskPayload(task.Value().Token, identity), "final Task token released twice");
    }
    occupation.Value()->ReleasePhysical(); occupation.Value()->ReleasePhysical();
    occupation.Value().reset(); proof.Value().reset(); scope.Value().reset();
    resources.PumpScopedLoads();
    const auto final = resources.DiagnosticSnapshot();
    Require(final.ActivePayloadBindings == 0 && final.ActivePayloadLeases == 0 &&
        final.ActivePayloadOccupations == 0 && resources.CountActive() == 0,
        "occupation identity boundaries must finish physical/token/scoped cleanup");
    std::cout << "occupation_at_max=" << occupationAtMax << " final_tokens=0 final_resources=0\n";
}

void RunConfigurationView(const std::filesystem::path& root, char** argv,
    bool identityBoundary = false, bool occupationAtMax = false) {
    std::filesystem::create_directories(root / "Assets");
    std::ofstream(root / "Assets/shared.fbx") << "5\n";
    const auto binary = root / std::filesystem::path(argv[1]).filename();
    std::filesystem::copy_file(argv[1], binary);
    Manifest(binary, root / "module.json");
    Environment("TYE_TEST_STABLE_VIEW", "1");
    Environment("TYE_TEST_CODEC_TRACE", nullptr);
    EventLog events;
    auto resourceOwner = std::make_unique<ResourceManager>(events, test::ExplicitResourceBudget());
    auto& resources = *resourceOwner;
    ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport()); modules.BindResourceManager(resources);
    const char* stage = "load provider";
    ModuleHandle loadedHandle;
    try {
    auto loaded = modules.LoadDefinitions(ModuleLoadRequest{.ShadowDirectory = root / "shadow",
        .InterfaceId = abi::RuntimeModuleInterfaceId, .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
        .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor), .WatchSource = false,
        .ManifestPath = root / "module.json"});
    Success(loaded, "configuration view provider");
    loadedHandle = loaded.Value();
    auto definition = modules.AcquireDefinition(loaded.Value()); Success(definition, "configuration view definition");
    ResourceManagerConfig config;
    config.AssetRoot = root / "Assets"; config.CacheRoot = root / "Cache"; config.Updates.Watch = false;
    config.DataCatalogs = {{"tye.fake.primary_data", "fake-primary-data-build-1", argv[3]},
        {"tye.fake.secondary_data", "fake-secondary-data-build-1", argv[4]}};
    config.Importers = {{"tye.fake_fbx", "fake-fbx-build-1", "1.0.0", argv[2], {".fbx"}}};
    config.Representations.push_back({StableTypeIdOf<fake_data::Mesh>(), MakeTypeId("test.mesh.representation"),
        MakeTypeId("test.mesh.recipe"), "tye.fake.primary_data", "test.abi13.c_fixture", MakeTypeId("test.mesh.codec")});
    Success(resources.Configure(config), "configuration view resource setup");
    if (identityBoundary) {
        stage = "occupation identity boundary";
        CheckOccupationIdentityBoundary(resources, definition.Value(), occupationAtMax);
        Success(resources.PrepareHostShutdown(std::chrono::steady_clock::now() + std::chrono::seconds(2)),
            "identity occupation Host shutdown");
        resourceOwner.reset();
        definition = Result<ModuleDefinitionLease>::Failure("released", "released");
        Success(modules.ShutdownModuleAtEpochBoundary(loaded.Value()), "identity occupation provider physical shutdown");
        return;
    }
    stage = "configuration abort/commit matrix";
    TestConfigurationTransactions(resources, config, definition.Value().ResourceHost(),
        definition.Value().Owner(), definition.Value().CodeLifetime(), true);
    const auto deadline = [] { return std::chrono::steady_clock::now() + std::chrono::seconds(2); };
    stage = "guarded Host shutdown";
    auto prepared = resources.PrepareStartupConfiguration(config); Success(prepared, "shutdown guarded transaction");
    auto transaction = std::move(prepared).Value();
    Success(transaction.ActivateForBind(deadline()), "shutdown guarded activation");
    auto scope = CreateResourceLoadScope(definition.Value().ResourceHost(), definition.Value().Owner(),
        {998, 1, 1}, definition.Value().CodeLifetime(), transaction.BindAuthority());
    Success(scope, "shutdown guarded scope");
    TyeAbiResourceLoadRequestV1 load{};
    load.StructSize = sizeof(load); load.Policy = TYE_ABI_RESOURCE_LOAD_SHARED_READ_ONLY;
    load.StableType = StableTypeIdOf<fake_data::Mesh>(); load.Address = {"shared.fbx", 10};
    auto token = scope.Value()->Declare(load); Success(token, "shutdown guarded request");
    TyeAbiResourceViewRequestV1 view{};
    view.StructSize = sizeof(view); view.Acquisition = token.Value(); view.StableType = load.StableType;
    view.Access = TYE_ABI_ACCESS_READ; view.Key = {TEST_MESH_VIEW_ID, TEST_MESH_VIEW_HASH, 1, 0};
    Success(scope.Value()->DeclareView(view), "shutdown guarded view");
    Success(scope.Value()->Prepare(), "shutdown guarded prepare");
    const abi::ExecutionContextIdentity execution{998, 1, 998, 1, 1};
    ScopeExecutionCleanup executionCleanup{scope.Value(), execution};
    auto guard = scope.Value()->BorrowView(token.Value(), execution); Success(guard, "shutdown guarded borrow");
    auto callbackGuard = scope.Value()->BorrowView(token.Value(), execution);
    Success(callbackGuard, "shutdown callback-owned guard");
    auto otherExecution = execution;
    ++otherExecution.Epoch;
    ScopeExecutionCleanup otherExecutionCleanup{scope.Value(), otherExecution};
    auto otherGuard = scope.Value()->BorrowView(token.Value(), otherExecution);
    Success(otherGuard, "shutdown other execution guard");
    auto proof = scope.Value()->CaptureAcquisitionProof(token.Value(), CommandAccessMode::Read);
    Success(proof, "shutdown Task occupation proof");
    const auto owner = definition.Value().Owner();
    HostBorrowIdentity origin{.Invocation = 1, .Execution = execution.ExecutionSet,
        .Plan = 1, .Partition = 1, .OriginEpoch = execution.Epoch,
        .CommandHost = execution.CommandHost, .CommandSlot = execution.CommandSlot,
        .CommandGeneration = execution.CommandGeneration, .OwnerIndex = owner.Module.Index,
        .OwnerGeneration = owner.Module.Generation, .CodeGeneration = owner.CodeGeneration,
        .ScopeKind = 1, .ScopeIdentity = 1, .ScopeGeneration = 1};
    auto occupation = resources.ReserveAccessProof(*proof.Value(), CommandAccessMode::Read, origin, true);
    Success(occupation, "shutdown Task occupation");
    auto taskIdentity = origin;
    taskIdentity.Kind = HostBorrowKind::Task;
    taskIdentity.GroupProvider = 1; taskIdentity.GroupGeneration = 1; taskIdentity.TaskGeneration = 1;
    auto taskGuard = resources.BorrowTaskAccessProof(*proof.Value(), occupation.Value(), taskIdentity,
        CommandAccessMode::Read, true);
    Success(taskGuard, "shutdown Task guard");
    const auto providerBinding = resources.BindProvider();
    const auto leaseHost = resources.PayloadLeaseHostApi();
    const auto begin = std::chrono::steady_clock::now();
    auto blocked = resources.PrepareHostShutdown(begin + std::chrono::milliseconds(5));
    Require(!blocked && blocked.GetError().Code() == "resource.host_shutdown_blocked" &&
        std::chrono::steady_clock::now() - begin < std::chrono::milliseconds(200), "guarded configuration shutdown must return bounded blocker");
    scope.Value()->Cancel();
    const auto cancelledEvidence = resources.DiagnosticSnapshot();
    Require(cancelledEvidence.ActivePayloadBindings == 0 && cancelledEvidence.ActivePayloadLeases == 4 &&
        cancelledEvidence.ActivePayloadOccupations == 1,
        "draining cancellation returns binding without returning the live view guard");
    Success(scope.Value()->ReleaseView({guard.Value().Token.Id, guard.Value().Token.Provider}, execution),
        "draining provider returns retained configuration guard");
    Require(resources.DiagnosticSnapshot().ActivePayloadLeases == 3,
        "explicit release leaves callback-owned guard until execution ends");
    executionCleanup.Finish();
    Require(resources.DiagnosticSnapshot().ActivePayloadLeases == 2 &&
        resources.DiagnosticSnapshot().ActivePayloadOccupations == 1,
        "draining EndExecution must preserve the other execution guard");
    otherExecutionCleanup.Finish();
    Require(resources.DiagnosticSnapshot().ActivePayloadLeases == 1 &&
        resources.DiagnosticSnapshot().ActivePayloadOccupations == 1,
        "Command EndExecution must preserve Task guard and occupation");
    abi::ModuleError leaseError{};
    Require(leaseHost.Release(leaseHost.Context, taskGuard.Value().Token, &leaseError) == 0 &&
        std::string(leaseError.Code) == "resource.task_authority_mismatch",
        "draining Command release cannot return a Task guard");
    abi::ResourceLeaseRequest closedRequest{};
    abi::ResourceAccessBindingView closedBinding{.StructSize = sizeof(closedBinding)};
    abi::ResourcePayloadView closedView{.StructSize = sizeof(closedView)};
    Require(leaseHost.Declare(leaseHost.Context, &closedRequest, &closedBinding, &leaseError) == 0 &&
        std::string(leaseError.Code) == "resource.host_closed" &&
        leaseHost.Borrow(leaseHost.Context, {}, &closedRequest, &closedView, &leaseError) == 0 &&
        std::string(leaseError.Code) == "resource.host_closed",
        "draining provider must still reject new Declare and Borrow admission");
    Success(resources.ReleaseTaskPayload(taskGuard.Value().Token, taskIdentity), "original Task returns guard");
    occupation.Value().reset();
    proof.Value().reset();
    Require(resources.DiagnosticSnapshot().ActivePayloadLeases == 0,
        "draining EndExecution returns the remaining callback-owned guard");
    scope.Value().reset();
    Success(resources.PrepareHostShutdown(deadline()), "subsequent Host pump retires both configurations after guard return");
    std::cout << "configuration shutdown: draining binding/Release/EndExecution isolation and retirement verified\n";
    stage = "successful shutdown owner destruction";
    // The existing root contract retires the Resource provider binding when
    // its Manager is destroyed, before ModuleManager finishes owner cleanup.
    resourceOwner.reset();
    // The original provider binding owns the callback context after retirement.
    Require(leaseHost.Release(leaseHost.Context, taskGuard.Value().Token, &leaseError) == 0 &&
        std::string(leaseError.Code) == "resource.host_closed", "retired provider rejects release safely");
    leaseHost.EndExecution(leaseHost.Context, &execution);
    auto retained = modules.ShutdownModuleAtEpochBoundary(loaded.Value());
    Require(!retained && retained.GetError().Code() == "module.shutdown_retirement_blocked",
        "A live Definition/code consumer must block physical provider retirement.");
    definition = Result<ModuleDefinitionLease>::Failure("released", "released");
    Success(modules.ShutdownModuleAtEpochBoundary(loaded.Value()), "configuration view provider shutdown");
    } catch (const std::exception& error) {
        std::cerr << "Configuration view first failure [" << stage << "]: " << error.what() << std::endl;
        if (resourceOwner) {
            const auto evidence = resources.DiagnosticSnapshot();
            std::cerr << "Configuration view owner evidence: bindings=" << evidence.ActivePayloadBindings
                << " leases=" << evidence.ActivePayloadLeases << " occupations=" << evidence.ActivePayloadOccupations
                << " resources=" << evidence.Resources.size() << " hostCalls=" << evidence.ActiveHostCalls
                << " cleanupTransactions=" << evidence.CleanupTransactions.size() << std::endl;
            auto stopped = resources.PrepareHostShutdown(std::chrono::steady_clock::now() + std::chrono::seconds(2));
            if (!stopped) {
                std::cerr << "Configuration view cleanup remains blocked: " << stopped.GetError().Code() << ": "
                    << stopped.GetError().Message() << "; FAILED_RUNNER_EXIT_1: skipping blocked C++ owner destruction, not a retention proof" << std::endl;
                // Failure exit only: do not destroy a still-blocked Resource/
                // module owner while its callback is active. No success claim,
                // forced pin release, detached thread, or new retention queue.
                std::_Exit(EXIT_FAILURE);
            }
            resourceOwner.reset();
        }
        if (loadedHandle.IsValid()) {
            auto stopped = modules.ShutdownModuleAtEpochBoundary(loadedHandle);
            if (!stopped) {
                std::cerr << "Configuration view module cleanup blocked: " << stopped.GetError().Code()
                    << "; FAILED_RUNNER_EXIT_1" << std::endl;
                std::_Exit(EXIT_FAILURE);
            }
        }
        throw;
    }
}

struct ResourceGrantCommandState {
    ResourceManager* Resources;
    AccessRegistry* Directory;
    abi::ResourceHostApi Host;
    ModuleGenerationOwner Owner;
    std::shared_ptr<const void> Pin;
    const void* NativeType;
    std::shared_ptr<ResourceLoadScope> Scope;
    std::shared_ptr<const ResourceAccessProof> Proof;
    std::shared_ptr<const AccessRegistry::Grant> Read, Write, View;
    std::uint32_t ViewVersion = 1;
    TyeAbiOpaqueHandle Acquisition{};
    unsigned Binds = 0, Runs = 0, Exit = 0;
    std::function<CommandResult(CommandRunContext&)> TaskBody;
    AccessBackingHandle Companion;
    std::shared_ptr<void> AliasLeaseLifetime;
    TyeAccessGrant PublicRead{}, PublicWrite{};
};
struct ResourceGrantCommand {
    std::shared_ptr<ResourceGrantCommandState> State;
    Result<void> Bind(CommandBindContext& context) {
        auto& s = *State; ++s.Binds;
        auto scope = CreateResourceLoadScope(s.Host, s.Owner, context.Command(), s.Pin);
        Success(scope, "native grant scope"); s.Scope = std::move(scope).Value();
        TyeAbiResourceLoadRequestV1 load{};
        load.StructSize = sizeof(load); load.StableType = StableTypeIdOf<fake_data::Mesh>();
        load.Policy = TYE_ABI_RESOURCE_LOAD_INDEPENDENT; load.Address = {"shared.fbx", 10};
        auto acquisition = s.Scope->Declare(load); Success(acquisition, "native grant acquisition"); s.Acquisition = acquisition.Value();
        TyeAbiResourceNativeRequestV1 native{};
        native.StructSize = sizeof(native); native.Acquisition = s.Acquisition; native.StableType = load.StableType;
        native.NativeType = s.NativeType; native.PayloadSize = sizeof(fake_data::Mesh); native.PayloadAlignment = alignof(fake_data::Mesh);
        native.Access = TYE_ABI_ACCESS_WRITE;
        Success(s.Scope->DeclareNative(native), "native grant declaration");
        // Mixed declarations must not make INHERIT choose native by filtering mode.
        TyeAbiResourceViewRequestV1 view{};
        view.StructSize = sizeof(view); view.Acquisition = s.Acquisition; view.StableType = load.StableType;
        view.Access = TYE_ABI_ACCESS_READ; view.Key = {TEST_MESH_VIEW_ID,
            s.ViewVersion == 1 ? TEST_MESH_VIEW_HASH : TEST_MESH_VIEW_HASH_V2, s.ViewVersion, 0};
        Success(s.Scope->DeclareView(view), "native grant companion View");
        Success(s.Scope->Prepare(), "native grant prepare");
        auto proof = s.Scope->CaptureAcquisitionProof(s.Acquisition, CommandAccessMode::Write); Success(proof, "native grant proof");
        s.Proof = proof.Value();
        const auto identity = MakeStaticAsyncScopeIdentity(s.Owner);
        auto source = s.Directory->FromResource(s.Proof, identity); Success(source, "native grant source");
        AccessConsumer consumer{s.Owner, identity, context.Command(), AccessMode::Write};
        auto ambiguous = s.Directory->BindResource(source.Value(), consumer, AccessRepresentation::Inherit, {}, true);
        Require(!ambiguous && ambiguous.GetError().Code() == "access.representation_ambiguous", "mixed View/native was silently selected");
        auto write = s.Directory->BindResource(source.Value(), consumer, AccessRepresentation::Native, {}, true);
        Success(write, "native write grant"); s.Write = write.Value();
        consumer.Mode = AccessMode::Read;
        auto read = s.Directory->BindResource(source.Value(), consumer, AccessRepresentation::Native, {}, true);
        Success(read, "native read grant"); s.Read = read.Value();
        auto stable = s.Directory->BindResource(source.Value(), consumer, AccessRepresentation::StableView, view.Key, true);
        Success(stable, "stable View preparation remains supported"); s.View = stable.Value();
        std::vector<std::shared_ptr<const AccessRegistry::Grant>> grants{s.Read, s.Write, s.View};
        if (s.Companion.IsValid()) {
            auto companion = s.Directory->Bind(s.Companion, 1, 0, consumer, true);
            Success(companion, "Resource Task companion grant"); grants.push_back(companion.Value());
        }
        Success(s.Directory->CaptureCommandGrants(context, identity, grants), "resource grant capture");
        Success(s.Directory->Release(s.Owner, source.Value()), "source token release after independent plan capture");
        return Result<void>::Success();
    }
    CommandResult Run(CommandRunContext& context) {
        auto& s = *State; ++s.Runs;
        if (s.TaskBody) return s.TaskBody(context);
        auto elevated = AsyncCommandContext::BorrowNative(context, s.Read, 0, sizeof(fake_data::Mesh), CommandAccessMode::Write);
        Require(!elevated && elevated.GetError().Code() == "access.mode_denied", "resource read promoted to write");
        auto original = s.Scope->BorrowNative(s.Acquisition, context.Execution()); Success(original, "old native entry");
        auto blocked = AsyncCommandContext::BorrowNative(context, s.Read, 0, sizeof(fake_data::Mesh), CommandAccessMode::Read);
        Require(!blocked && blocked.GetError().Code() == "resource.lease_busy", "new grant bypassed original write guard");
        Success(s.Scope->ReleaseNative(original.Value().Token, context.Execution()), "old entry release");
        auto read = AsyncCommandContext::BorrowNative(context, s.Read, 0, sizeof(fake_data::Mesh), CommandAccessMode::Read);
        Success(read, "new resource read");
        Require(!read.Value().WriteData && reinterpret_cast<const fake_data::Mesh*>(read.Value().ReadData)->UploadState.Token == s.Runs - 1,
            "next Epoch lost prior resource write");
        auto oldBlocked = s.Scope->BorrowNative(s.Acquisition, context.Execution());
        Require(!oldBlocked && oldBlocked.GetError().Code() == "resource.lease_busy", "old entry bypassed new grant read guard");
        Success(AsyncCommandContext::ReleaseNative(context, read.Value().Token), "new read release");
        const auto revision = s.Scope->Resolve(s.Acquisition); Success(revision, "before guard allocation refusal");
        resource_manager_test::FailNextPayloadLeaseAllocation(resource_manager_test::PayloadLeaseAllocationFailure::LeaseToken);
        auto refused = AsyncCommandContext::BorrowNative(context, s.Write, 0, sizeof(fake_data::Mesh), CommandAccessMode::Write);
        Require(!refused && refused.GetError().Code() == "resource.lease_token_allocation_failed" &&
            s.Resources->DiagnosticSnapshot().ActivePayloadLeases == 0, "guard allocation failure published an owner");
        auto unchanged = s.Scope->Resolve(s.Acquisition); Success(unchanged, "after guard allocation refusal");
        Require(unchanged.Value().PayloadRevision == revision.Value().PayloadRevision, "unarmed failure advanced content revision");
        auto write = AsyncCommandContext::BorrowNative(context, s.Write, 0, sizeof(fake_data::Mesh), CommandAccessMode::Write);
        Success(write, "new resource write");
        reinterpret_cast<fake_data::Mesh*>(write.Value().WriteData)->UploadState.Token = s.Runs;
        Require(s.Resources->DiagnosticSnapshot().ActivePayloadLeases == 1, "new grant did not use original lease registry");
        if (s.Exit == 1) throw std::runtime_error("resource grant callback exit");
        if (s.Exit == 2) {
            s.Scope->Cancel(); // original source closure cannot invalidate admitted cleanup
            return CommandResult::Failure(Severity::RecoverableError, "test.resource_cancel", "Source cancelled after admitted write.");
        }
        if (!s.Exit) Success(AsyncCommandContext::ReleaseNative(context, write.Value().Token), "new write release");
        return CommandResult::Success(); // Exit3 deliberately leaves the original guard to Finish
    }
};

struct ResourceAliasCommand {
    std::shared_ptr<ResourceGrantCommandState> State;
    // 0/1: LOAD aliases; 2: LEASE only; 3/4: mixed source orders;
    // 5: explicit LEASE metadata overload; 6/7: stable View LOAD/LEASE.
    unsigned Shape;
    Result<void> Bind(CommandBindContext& context) {
        auto& s = *State;
        auto scope = CreateResourceLoadScope(s.Host, s.Owner, context.Command(), s.Pin); Success(scope, "alias scope");
        s.Scope = scope.Value();
        TyeAbiResourceLoadRequestV1 load{};
        load.StructSize = sizeof(load); load.StableType = StableTypeIdOf<fake_data::Mesh>();
        load.Policy = TYE_ABI_RESOURCE_LOAD_SHARED_READ_ONLY; load.Address = {"shared.fbx", 10};
        std::array<TyeAbiOpaqueHandle, 2> tokens{};
        for (auto& token : tokens) {
            if (Shape == 2 || Shape == 5 || Shape == 7) break;
            auto declared = s.Scope->Declare(load); Success(declared, "alias declaration"); token = declared.Value();
            if (Shape == 6) {
                TyeAbiResourceViewRequestV1 view{}; view.StructSize = sizeof(view);
                view.Acquisition = token; view.StableType = load.StableType; view.Access = TYE_ABI_ACCESS_READ;
                view.Key = {TEST_MESH_VIEW_ID, TEST_MESH_VIEW_HASH, 1, 0};
                Success(s.Scope->DeclareView(view), "alias View declaration");
                continue;
            }
            TyeAbiResourceNativeRequestV1 native{};
            native.StructSize = sizeof(native); native.Acquisition = token; native.StableType = load.StableType;
            native.NativeType = s.NativeType; native.PayloadSize = sizeof(fake_data::Mesh);
            native.PayloadAlignment = alignof(fake_data::Mesh); native.Access = TYE_ABI_ACCESS_READ;
            Success(s.Scope->DeclareNative(native), "alias native declaration");
        }
        const auto identity = MakeStaticAsyncScopeIdentity(s.Owner);
        std::vector<std::shared_ptr<const AccessRegistry::Grant>> grants;
        // Internal bridge fixture: the original real Command supplies its owner,
        // scope and declaration closure. This does not claim loader negotiation.
        AsyncRuntimeGrant runtime;
        runtime.Scope = identity; runtime.GrantedFeatures = TYE_ABI_ASYNC_FEATURE_ACCESS_GRANT;
        runtime.MaxAdmittedTasks = runtime.MaxExecutingTasks = runtime.MaxNestedDepth = 1;
        runtime.WorkBudgetBytes = runtime.ResultBudgetBytes = 4096;
        runtime.PackageRevision = 1; runtime.PolicyRevision = AsyncHostPolicyRevision;
        runtime.DeclarationHash = runtime.ManifestFingerprint = runtime.PlanInputFingerprint = 1;
        TestAttachHostSelection(runtime);
        runtime.PlanFingerprint = ComputeAsyncRuntimePlanFingerprint(s.Owner, runtime);
        ResourceLoadInvocation loads;
        loads.Scope = s.Scope.get(); loads.CallbackScope = TYE_ABI_HOST_SCOPE_COMMAND_BIND;
        loads.Owner = s.Owner; loads.Command = context.Command();
        AccessBindInvocation bridge(s.Directory, context, loads, s.Owner, runtime, {});
        auto query = bridge.QueryApi();
        TyeAbiHostExtensionRequest extension{};
        extension.StructSize = sizeof(extension); extension.MinimumVersion = 1;
        extension.MinimumStructSize = sizeof(TyeAccessBindV1); extension.InterfaceId = TYE_ACCESS_BIND_INTERFACE_ID;
        extension.ContractHash = TYE_ACCESS_BIND_CONTRACT_HASH; extension.Scope = TYE_ABI_HOST_SCOPE_COMMAND_BIND;
        TyeAccessBindV1 table{}; TyeAbiModuleError error{};
        Require(query.QueryExtension(query.Context, &extension, &table, sizeof(table), &error), "alias C Bind query");
        abi::ResourceLeaseToken lease{};
        const auto leases = s.Resources->PayloadLeaseHostApi();
        if (Shape >= 2 && Shape != 6) {
            auto original = s.Resources->DeclareScopedLoad(load); Success(original, "alias lease source");
            Success(s.Resources->PrepareScopedLoad(original.Value()), "alias lease preparation");
            TyeAbiResourceNativeRequestV1 native{};
            native.StructSize = sizeof(native); native.StableType = load.StableType;
            native.NativeType = s.NativeType; native.PayloadSize = sizeof(fake_data::Mesh);
            native.PayloadAlignment = alignof(fake_data::Mesh); native.Access = TYE_ABI_ACCESS_READ;
            TyeAbiResourceViewRequestV1 view{}; view.StructSize = sizeof(view);
            view.StableType = load.StableType; view.Access = TYE_ABI_ACCESS_READ;
            view.Key = {TEST_MESH_VIEW_ID, TEST_MESH_VIEW_HASH, 1, 0};
            auto binding = Shape == 7
                ? s.Resources->DeclareScopedViewAccess(original.Value(), context.Command(), view, nullptr)
                : s.Resources->DeclareScopedNativeAccess(original.Value(), context.Command(), native, s.Owner);
            Success(binding, "alias lease binding"); lease = binding.Value().Token;
            s.AliasLeaseLifetime = std::shared_ptr<void>(nullptr,
                [resources = s.Resources, source = original.Value(), leases, lease](void*) {
                    abi::ModuleError error{};
                    Require(leases.Release(leases.Context, lease, &error), "alias original lease release");
                    Success(resources->ReleaseScopedLoad(source), "alias original source release");
                });
        }
        for (unsigned i = 0; i < tokens.size(); ++i) {
            if (Shape == 1 && i == 0) continue;
            const bool useLease = Shape == 2 || Shape == 5 || Shape == 7 || (Shape == 3 && i == 1) || (Shape == 4 && i == 0);
            auto proof = useLease ? s.Scope->CaptureBindingProof(leases.ProviderIdentity, lease)
                : s.Scope->CaptureAcquisitionProof(tokens[i], CommandAccessMode::Read);
            Success(proof, "alias source proof");
            TyeResourceGrantSourceV1 original{}; original.StructSize = sizeof(original);
            original.Kind = useLease ? TYE_ACCESS_SOURCE_LEASE : TYE_ACCESS_SOURCE_LOAD;
            if (useLease) {
                original.Token.Lease.Provider = leases.ProviderIdentity;
                original.Token.Lease.Id = lease.Id; original.Token.Lease.Generation = lease.Generation;
            }
            else original.Token.Acquisition = tokens[i];
            TyeBacking fromC{};
            Require(table.FromResource(table.Header.Context, &original, &fromC, &error), "alias C FromResource");
            TyeAccessRequestV1 request{}; request.StructSize = sizeof(request); request.Backing = fromC;
            request.Representation = TYE_ACCESS_REPRESENTATION_NATIVE;
            if (Shape >= 6) {
                request.Representation = TYE_ACCESS_REPRESENTATION_STABLE_VIEW;
                request.ViewKey = {TEST_MESH_VIEW_ID, TEST_MESH_VIEW_HASH, 1, 0};
            }
            TyeAccessGrant publicGrant{};
            Require(table.Bind(table.Header.Context, &request, &publicGrant, &error), "Resource layout zero retains original proof");
            request.LayoutRevision = proof.Value()->Access().Layout.Revision;
            Require(table.Bind(table.Header.Context, &request, &publicGrant, &error), "Resource exact layout accepted");
            const auto savedGrant = publicGrant;
            const auto originalCharge = test::ExplicitResourceBudget()->Snapshot().Global.ChargedBytes;
            ++request.LayoutRevision;
            Require(!table.Bind(table.Header.Context, &request, &publicGrant, &error) &&
                std::memcmp(&publicGrant, &savedGrant, sizeof(publicGrant)) == 0, "Resource wrong layout changed output");
            request.LayoutRevision = 0; request.PartitionOrdinal = 1;
            Require(!table.Bind(table.Header.Context, &request, &publicGrant, &error) &&
                std::memcmp(&publicGrant, &savedGrant, sizeof(publicGrant)) == 0, "Resource partition changed output");
            Require(test::ExplicitResourceBudget()->Snapshot().Global.ChargedBytes == originalCharge,
                "invalid Resource layout/partition retained admission charge");
            if (Shape == 5 && i == 1) {
                proof = s.Scope->CaptureBindingProof(leases.ProviderIdentity, lease,
                    proof.Value()->Access().Layout.Revision, CommandAccessMode::Read);
                Success(proof, "alias explicit lease proof");
            }
            auto source = s.Directory->FromResource(proof.Value(), identity); Success(source, "alias source");
            auto grant = s.Directory->BindResource(source.Value(), {s.Owner, identity, context.Command(), AccessMode::Read},
                Shape >= 6 ? AccessRepresentation::StableView : AccessRepresentation::Native,
                request.ViewKey, true); Success(grant, "alias grant");
            grants.push_back(grant.Value());
            Success(s.Directory->Release(s.Owner, source.Value()), "alias source release");
        }
        Success(s.Scope->Prepare(), "alias final preparation");
        Success(s.Directory->CaptureCommandGrants(context, identity, grants), "alias compiled grant capture");
        for (const auto& access : s.Scope->Accesses())
            Success(detail::HostBuildContextAccess::DeclareVerifiedAccess(context, access.Key, access.Mode, access.DebugName, access.Layout), "alias final access merge");
        s.Read = grants.front(); s.View = grants.back();
        bridge.Finish();
        TyeResourceGrantSourceV1 late{}; late.StructSize = sizeof(late); late.Kind = TYE_ACCESS_SOURCE_LOAD;
        TyeBacking unchanged{1, 1, 1}; const auto saved = unchanged;
        Require(!table.FromResource(table.Header.Context, &late, &unchanged, &error) &&
            std::memcmp(&unchanged, &saved, sizeof(saved)) == 0, "C source outlived actual Bind callback");
        if (Shape == 0) {
            auto staleScope = CreateResourceLoadScope(s.Host, s.Owner, context.Command(), s.Pin);
            Success(staleScope, "stale source scope");
            auto token = staleScope.Value()->Declare(load); Success(token, "stale source declaration");
            TyeAbiResourceNativeRequestV1 native{}; native.StructSize = sizeof(native);
            native.Acquisition = token.Value(); native.StableType = load.StableType; native.NativeType = s.NativeType;
            native.PayloadSize = sizeof(fake_data::Mesh); native.PayloadAlignment = alignof(fake_data::Mesh);
            native.Access = TYE_ABI_ACCESS_READ;
            Success(staleScope.Value()->DeclareNative(native), "stale source native");
            ResourceLoadInvocation staleLoads; staleLoads.Scope = staleScope.Value().get();
            staleLoads.CallbackScope = TYE_ABI_HOST_SCOPE_COMMAND_BIND; staleLoads.Owner = s.Owner;
            staleLoads.Command = context.Command();
            AccessBindInvocation staleBridge(s.Directory, context, staleLoads, s.Owner, runtime, {});
            auto staleQuery = staleBridge.QueryApi(); TyeAccessBindV1 staleTable{};
            Require(staleQuery.QueryExtension(staleQuery.Context, &extension, &staleTable, sizeof(staleTable), &error), "stale Bind query");
            late.Token.Acquisition = token.Value(); TyeBacking retained{};
            Require(staleTable.FromResource(staleTable.Header.Context, &late, &retained, &error), "stale FromResource");
            staleScope.Value()->Cancel();
            TyeAccessRequestV1 request{}; request.StructSize = sizeof(request); request.Backing = retained;
            request.Representation = TYE_ACCESS_REPRESENTATION_NATIVE;
            TyeAccessGrant output{17, 19, 23}; const auto sentinel = output;
            Require(!staleTable.Bind(staleTable.Header.Context, &request, &output, &error) &&
                std::memcmp(&output, &sentinel, sizeof(output)) == 0, "zero layout revived cancelled source via current resource");
        }
        return Result<void>::Success();
    }
    CommandResult Run(CommandRunContext& context) {
        const void* first = nullptr;
        for (const auto& grant : {State->Read, State->View}) {
            if (Shape >= 6) {
                auto borrowed = AsyncCommandContext::BorrowView(context, grant); Success(borrowed, "compiled alias View borrow");
                Success(AsyncCommandContext::ReleaseView(context, borrowed.Value().Token), "compiled alias View release");
                continue;
            }
            auto borrowed = AsyncCommandContext::BorrowNative(context, grant, 0, sizeof(fake_data::Mesh), CommandAccessMode::Read);
            Success(borrowed, "compiled alias borrow");
            if (first) Require(first == borrowed.Value().ReadData, "same-source aliases split storage");
            first = borrowed.Value().ReadData;
            auto part = AsyncCommandContext::BorrowNative(context, grant, 1, sizeof(fake_data::Mesh) - 1, CommandAccessMode::Read);
            Success(part, "Command Resource subrange borrow");
            const auto extension = MakeCAbiHostExtensionQuery(TYE_ABI_HOST_SCOPE_COMMAND_RUN, &context, true);
            TyeAbiHostExtensionRequest request{}; request.StructSize = sizeof(request);
            request.MinimumVersion = TYE_RESOURCE_BORROW_QUERY_VERSION; request.MinimumStructSize = sizeof(TyeResourceBorrowQueryHostV1);
            request.Scope = TYE_ABI_HOST_SCOPE_COMMAND_RUN; request.InterfaceId = TYE_RESOURCE_BORROW_QUERY_INTERFACE_ID;
            request.ContractHash = TYE_RESOURCE_BORROW_QUERY_CONTRACT_HASH;
            TyeResourceBorrowQueryHostV1 query{}; TyeAbiModuleError error{};
            Require(extension.QueryExtension(extension.Context, &request, &query, sizeof(query), &error), "Command Resource subrange Query table");
            const auto token = part.Value().Token;
            const TyeBatchBorrow publicToken{static_cast<std::uint32_t>(token.Sequence), static_cast<std::uint32_t>(token.Sequence >> 32), token.Invocation};
            TyeResourceBorrowViewV1 view{}; view.StructSize = sizeof(view);
            Require(query.Query(query.Header.Context, publicToken, &view, &error) &&
                view.ReadData == static_cast<const std::byte*>(first) + 1 && !view.WriteData &&
                view.ByteExtent == sizeof(fake_data::Mesh) - 1, "Command Resource Query expanded original subrange");
            Success(AsyncCommandContext::ReleaseNative(context, token), "Command Resource subrange release");
            const auto captured = view;
            Require(!query.Query(query.Header.Context, publicToken, &view, &error) && std::memcmp(&view, &captured, sizeof(view)) == 0,
                "Command Resource released subrange Query changed output");
            Success(AsyncCommandContext::ReleaseNative(context, borrowed.Value().Token), "compiled alias release");
        }
        ++State->Runs;
        return CommandResult::Success();
    }
};

struct ResourceModeRefreshCommand {
    std::shared_ptr<ResourceGrantCommandState> State;
    bool NativeReadOnly;
    Result<void> Bind(CommandBindContext& context) {
        auto& s = *State;
        auto scope = CreateResourceLoadScope(s.Host, s.Owner, context.Command(), s.Pin); Success(scope, "refresh scope");
        s.Scope = scope.Value();
        TyeAbiResourceLoadRequestV1 load{}; load.StructSize = sizeof(load);
        load.StableType = StableTypeIdOf<fake_data::Mesh>(); load.Policy = TYE_ABI_RESOURCE_LOAD_INDEPENDENT;
        load.Address = {"shared.fbx", 10};
        auto token = s.Scope->Declare(load); Success(token, "refresh acquisition");
        TyeAbiResourceNativeRequestV1 native{}; native.StructSize = sizeof(native);
        native.Acquisition = token.Value(); native.StableType = load.StableType; native.NativeType = s.NativeType;
        native.PayloadSize = sizeof(fake_data::Mesh); native.PayloadAlignment = alignof(fake_data::Mesh);
        native.Access = TYE_ABI_ACCESS_READ;
        TyeAbiResourceViewRequestV1 view{}; view.StructSize = sizeof(view);
        view.Acquisition = token.Value(); view.StableType = load.StableType; view.Access = TYE_ABI_ACCESS_READ;
        view.Key = {TEST_MESH_VIEW_ID, TEST_MESH_VIEW_HASH, 1, 0};
        if (NativeReadOnly) Success(s.Scope->DeclareNative(native), "refresh original native Read");
        else Success(s.Scope->DeclareView(view), "refresh original View Read");
        AsyncRuntimeGrant runtime; runtime.Scope = MakeStaticAsyncScopeIdentity(s.Owner);
        runtime.GrantedFeatures = TYE_ABI_ASYNC_FEATURE_ACCESS_GRANT;
        runtime.MaxAdmittedTasks = runtime.MaxExecutingTasks = runtime.MaxNestedDepth = 1;
        runtime.WorkBudgetBytes = runtime.ResultBudgetBytes = 4096; runtime.PackageRevision = 1;
        runtime.PolicyRevision = AsyncHostPolicyRevision;
        runtime.DeclarationHash = runtime.ManifestFingerprint = runtime.PlanInputFingerprint = 1;
        TestAttachHostSelection(runtime);
        runtime.PlanFingerprint = ComputeAsyncRuntimePlanFingerprint(s.Owner, runtime);
        ResourceLoadInvocation loads; loads.Scope = s.Scope.get(); loads.CallbackScope = TYE_ABI_HOST_SCOPE_COMMAND_BIND;
        loads.Owner = s.Owner; loads.Command = context.Command();
        AccessBindInvocation bridge(s.Directory, context, loads, s.Owner, runtime, {});
        auto query = bridge.QueryApi(); TyeAccessBindV1 table{}; TyeAbiModuleError error{};
        TyeAbiHostExtensionRequest extension{}; extension.StructSize = sizeof(extension); extension.MinimumVersion = 1;
        extension.MinimumStructSize = sizeof(table); extension.InterfaceId = TYE_ACCESS_BIND_INTERFACE_ID;
        extension.ContractHash = TYE_ACCESS_BIND_CONTRACT_HASH; extension.Scope = TYE_ABI_HOST_SCOPE_COMMAND_BIND;
        Require(query.QueryExtension(query.Context, &extension, &table, sizeof(table), &error), "refresh C Bind query");
        TyeResourceGrantSourceV1 source{}; source.StructSize = sizeof(source); source.Kind = TYE_ACCESS_SOURCE_LOAD;
        source.Token.Acquisition = token.Value(); TyeBacking backing{};
        Require(table.FromResource(table.Header.Context, &source, &backing, &error), "refresh public mode-free source");
        TyeAccessRequestV1 request{}; request.StructSize = sizeof(request); request.Backing = backing;
        request.Representation = NativeReadOnly ? TYE_ACCESS_REPRESENTATION_NATIVE : TYE_ACCESS_REPRESENTATION_STABLE_VIEW;
        if (!NativeReadOnly) request.ViewKey = view.Key;
        Require(table.Bind(table.Header.Context, &request, &s.PublicRead, &error), "refresh initial Read grant");
        Success(s.Scope->DeclareAccess(token.Value(), CommandAccessMode::Write), "refresh generic Write");
        request.Mode = TYE_ABI_ACCESS_WRITE;
        auto unchanged = s.PublicRead;
        Require(!table.Bind(table.Header.Context, &request, &unchanged, &error) &&
            std::memcmp(&unchanged, &s.PublicRead, sizeof(unchanged)) == 0, "generic Write elevated native Read or View");
        if (!NativeReadOnly) {
            native.Access = TYE_ABI_ACCESS_WRITE;
            Success(s.Scope->DeclareNative(native), "refresh append first legal native Write");
            request.Representation = TYE_ACCESS_REPRESENTATION_NATIVE; request.ViewKey = {};
            Require(table.Bind(table.Header.Context, &request, &s.PublicWrite, &error), "mode-free source missed new native Write");
        }
        bridge.Finish();
        Success(s.Scope->Prepare(), "refresh final preparation");
        for (const auto& access : s.Scope->Accesses())
            Success(detail::HostBuildContextAccess::DeclareVerifiedAccess(context, access.Key, access.Mode, access.DebugName, access.Layout), "refresh final declarations");
        return Result<void>::Success();
    }
    CommandResult Run(CommandRunContext&) { ++State->Runs; return CommandResult::Success(); }
};

void CheckResourceAliasCommands(ResourceManager& resources, const abi::ResourceHostApi& api,
    ModuleGenerationOwner owner, std::shared_ptr<const void> pin, const void* nativeType) {
    for (unsigned shape = 0; shape != 10; ++shape) {
        EventLog events; WorldManager worlds(events); ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport()); Executor executor; Scheduler scheduler(executor, events);
        auto ledger = std::shared_ptr<BudgetLedger>(test::ExplicitResourceBudget(), [](BudgetLedger*) {});
        Success(worlds.BindHostAccessRegistry(993, ledger), "alias directory");
        Success(worlds.InstallStaticModuleBinding(owner), "alias owner");
        RuntimeChangeCoordinator changes(modules, worlds, scheduler);
        auto state = std::make_shared<ResourceGrantCommandState>();
        state->Resources = &resources; state->Directory = worlds.Accesses(); state->Host = api;
        state->Owner = owner; state->Pin = pin; state->NativeType = nativeType;
        SchedulerSystemHost host("Resource.Alias", owner);
        Success(host.Connect(worlds.GetStaticSystemHost()), "alias host");
        auto update = host.BeginUpdate();
        if (shape < 8)
            Success(update.Bind<ResourceAliasCommand>({.Name = "Resource.Alias"}, ResourceAliasCommand{state, shape}), "alias command");
        else Success(update.Bind<ResourceModeRefreshCommand>({.Name = "Resource.Refresh"},
            ResourceModeRefreshCommand{state, shape == 9}), "refresh command");
        Success(update.Commit(), "alias update");
        HostBuildContext build; const std::array providers{owner};
        Success(build.SetCapabilityProviderScope(providers), "alias closure");
        auto package = worlds.GetStaticSystemHost().BuildPlanChild(host, build); Success(package, "alias Bind");
        if (shape >= 8) {
            const auto& entries = package.Value().HostAccessGrants().front()->Entries();
            Require(entries.size() == (shape == 8 ? 2u : 1u) && entries.front().Mode == TYE_ABI_ACCESS_READ &&
                std::memcmp(&entries.front().Handle, &state->PublicRead, sizeof(state->PublicRead)) == 0, "existing public Read grant changed after declaration refresh");
            if (shape == 8) Require(entries.back().Mode == TYE_ABI_ACCESS_WRITE &&
                std::memcmp(&entries.back().Handle, &state->PublicWrite, sizeof(state->PublicWrite)) == 0,
                "new public Write grant was not separately captured");
        }
        // This trusted core fixture now also exercises a public Command table;
        // publish its access-only grant through the original plan metadata.
        AsyncRuntimeGrant grant; grant.Scope = MakeStaticAsyncScopeIdentity(owner);
        grant.GrantedFeatures = TYE_ABI_ASYNC_FEATURE_ACCESS_GRANT; grant.QueueDepth = 1;
        grant.MaxAdmittedTasks = grant.MaxExecutingTasks = grant.MaxNestedDepth = 1;
        grant.WorkBudgetBytes = grant.ResultBudgetBytes = 4096; grant.PackageRevision = 1;
        grant.PolicyRevision = AsyncHostPolicyRevision; grant.DeclarationHash = 11;
        grant.ManifestFingerprint = 12; grant.PlanInputFingerprint = 13;
        TestAttachHostSelection(grant);
        grant.PlanFingerprint = ComputeAsyncRuntimePlanFingerprint(owner, grant);
        RuntimePlanPublicationMetadata publication; publication.Scope = RuntimePlanUnitScopeKind::Static;
        publication.AsyncScope = grant.Scope;
        publication.ModulePins = {{owner, ModuleGenerationPolicy::MultiGeneration, true, grant.GrantedFeatures, grant}};
        const PlanUnitId id{MakeTypeId("test.resource.alias.query"), 993, 1};
        const PlanUnitRevision revision{1}; const ExecutionPlanVersion version{1, 1, 1};
        auto unit = RuntimePlanUnit::Create(id, revision, MakePlanUnitFingerprint(id, revision, version, package.Value(),
            RuntimePlanValidationMode::Inherit, publication), version, std::nullopt, package.Value(), RuntimePlanValidationMode::Inherit, publication);
        Success(unit, "alias public query unit");
        ExecutionPartitionPlan plan; plan.Id = {793}; plan.Fingerprint = {794};
        plan.Commands = package.Value(); plan.Units = {unit.Value()};
        auto compiled = executor.Compile(plan); Success(compiled, "alias compile");
        ActiveExecutionSet execution; execution.PlanGeneration = 1; execution.Partitions = {compiled.Value()};
        auto report = executor.Execute(execution, {});
        Require(!report.CoreFatal && !report.Failed && state->Runs == 1, "alias compiled Command failed");
    }
}

void CheckResourceCommandGrant(ResourceManager& resources, const abi::ResourceHostApi& api,
    ModuleGenerationOwner owner, std::shared_ptr<const void> pin, const void* nativeType) {
    EventLog events; WorldManager worlds(events); ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport()); Executor executor; Scheduler scheduler(executor, events);
    auto ledger = std::shared_ptr<BudgetLedger>(test::ExplicitResourceBudget(), [](BudgetLedger*) {});
    Success(worlds.BindHostAccessRegistry(996, ledger), "resource Command directory");
    Success(worlds.InstallStaticModuleBinding(owner), "resource Command owner");
    RuntimeChangeCoordinator changes(modules, worlds, scheduler);
    auto state = std::make_shared<ResourceGrantCommandState>();
    state->Resources = &resources; state->Directory = worlds.Accesses(); state->Host = api;
    state->Owner = owner; state->Pin = std::move(pin); state->NativeType = nativeType;
    SchedulerSystemHost host("Resource.Grant", owner);
    Success(host.Connect(worlds.GetStaticSystemHost()), "resource Command host");
    auto update = host.BeginUpdate();
    Success(update.Bind<ResourceGrantCommand>({.Name = "Resource.Grant"}, ResourceGrantCommand{state}), "resource Command registration");
    Success(update.Commit(), "resource Command update");
    HostBuildContext build; const std::array providers{owner};
    Success(build.SetCapabilityProviderScope(providers), "resource Command closure");
    auto package = worlds.GetStaticSystemHost().BuildPlanChild(host, build); Success(package, "resource Command Bind");
    auto compiled = executor.Compile(package.Value(), AmbiguousAccessPolicy::Reject); Success(compiled, "resource Command compile");
    for (unsigned exit : {0u, 0u, 3u, 1u, 0u, 2u}) {
        state->Exit = exit;
        const auto before = state->Scope->Resolve(state->Acquisition); Success(before, "pre-epoch revision");
        auto result = executor.Execute(compiled.Value(), {});
        Require(result.Failed == (exit == 1 || exit == 2 ? 1u : 0u), "resource Command result mismatch");
        Require(resources.DiagnosticSnapshot().ActivePayloadLeases == 0 && state->Binds == 1, "Finish leaked guard or rebound DAG");
        if (exit != 2) {
            auto after = state->Scope->Resolve(state->Acquisition); Success(after, "post-epoch revision");
            Require(after.Value().PayloadRevision == before.Value().PayloadRevision + 2, "each original write guard must settle exactly once");
        } else Require(!state->Scope->Resolve(state->Acquisition), "cancelled acquisition still resolved");
    }
    Require(state->Runs == 6 && !state->Proof->IsCurrent(), "content revision preparation proof did not expire");
    Require(!worlds.Accesses()->FromResource(state->Proof, MakeStaticAsyncScopeIdentity(owner)), "expired preparation proof allowed new Bind");
}

void CheckResourceViewCommand(ResourceManager& resources, const abi::ResourceHostApi& api,
    ModuleGenerationOwner owner, std::shared_ptr<const void> pin, const void* nativeType,
    const std::filesystem::path& root, const std::filesystem::path& trace, std::uint32_t version) {
    EventLog events; WorldManager worlds(events); ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport()); Executor executor; Scheduler scheduler(executor, events);
    auto ledger = std::shared_ptr<BudgetLedger>(test::ExplicitResourceBudget(), [](BudgetLedger*) {});
    Success(worlds.BindHostAccessRegistry(997, ledger), "View Command directory");
    Success(worlds.InstallStaticModuleBinding(owner), "View Command owner");
    RuntimeChangeCoordinator changes(modules, worlds, scheduler);
    auto state = std::make_shared<ResourceGrantCommandState>();
    state->Resources = &resources; state->Directory = worlds.Accesses(); state->Host = api;
    state->Owner = owner; state->Pin = std::move(pin); state->NativeType = nativeType; state->ViewVersion = version;
    TyeAbiResourceViewTokenV1 prior{};
    const auto counts = [&] {
        std::ifstream input(trace); const std::string text(std::istreambuf_iterator<char>(input), {});
        return std::array{std::count(text.begin(), text.end(), 'E'), std::count(text.begin(), text.end(), 'V'), std::count(text.begin(), text.end(), 'v')};
    };
    state->TaskBody = [&](CommandRunContext& context) {
        Require(!AsyncCommandContext::QueryView(context, prior) && !AsyncCommandContext::ReleaseView(context, prior), "previous invocation View token reused");
        Require(!AsyncCommandContext::BorrowView(context, state->Read), "native grant used as View");
        Require(!AsyncCommandContext::BorrowNative(context, state->View, 0, 1, CommandAccessMode::Read) &&
            !AsyncCommandContext::BorrowNative(context, state->View, 0, 1, CommandAccessMode::Write), "View flattened or promoted");
        auto old = state->Scope->BorrowView(state->Acquisition, context.Execution()); Success(old, "old same-callback View");
        Require(!AsyncCommandContext::QueryView(context, old.Value().Token) && !AsyncCommandContext::ReleaseView(context, old.Value().Token), "old token imported into new callback ledger");
        Success(state->Scope->ReleaseView({old.Value().Token.Id, old.Value().Token.Provider}, context.Execution()), "old View release");
        auto writer = state->Scope->BorrowNative(state->Acquisition, context.Execution()); Success(writer, "View original writer");
        Require(!AsyncCommandContext::BorrowView(context, state->View), "View bypassed original writer");
        Success(state->Scope->ReleaseNative(writer.Value().Token, context.Execution()), "View original writer release");
        // Faults are finite original provider/allocator seams, using valid objects.
        for (const char* fault : {"before_guard", "failure"}) {
            const auto before = counts();
            Environment("TYE_TEST_VIEW_EXPORT_FAULT", fault);
            auto refused = AsyncCommandContext::BorrowView(context, state->View);
            Environment("TYE_TEST_VIEW_EXPORT_FAULT", nullptr);
            Require(!refused && resources.DiagnosticSnapshot().ActivePayloadLeases == 0, "failed Export retained lease");
            const auto after = counts(); const auto guard = std::string_view(fault) == "failure" ? 1 : 0;
            Require(after[0] == before[0] + 1 && after[1] == before[1] + guard && after[2] == before[2] + guard, "failed Export guard not returned exactly once");
        }
        const auto before = counts();
        resource_manager_test::FailNextPayloadLeaseAllocation(resource_manager_test::PayloadLeaseAllocationFailure::LeaseToken);
        Require(!AsyncCommandContext::BorrowView(context, state->View), "View token allocation refusal ignored");
        const auto after = counts();
        Require(after[0] == before[0] + 1 && after[1] == before[1] + 1 && after[2] == before[2] + 1,
            "unarmed original View guard leaked");
        auto view = AsyncCommandContext::BorrowView(context, state->View); Success(view, "compiled Command View"); prior = view.Value().Token;
        const auto& arrays = view.Value();
        Require(arrays.ArrayCount == (version == 1 ? 2u : 3u) && arrays.Arrays[0].Layout.ArrayId == 1 &&
            arrays.Arrays[1].Layout.ArrayId == 2 && arrays.Arrays[0].Layout.ElementFormat == TEST_VERTEX_FORMAT &&
            arrays.Arrays[0].Layout.ElementBytes == sizeof(TestViewVertex) && arrays.Arrays[0].Layout.Alignment == alignof(TestViewVertex),
            "View array shape changed");
        Require(arrays.Arrays[0].Data != arrays.Arrays[1].Data && arrays.Arrays[0].Count == 5,
            "View arrays were flattened");
        if (version == 2) Require(arrays.Arrays[1].StrideBytes == 2 * sizeof(std::uint32_t) &&
            arrays.Arrays[1].Count == 2 && arrays.Arrays[2].Layout.ArrayId == 3 &&
            arrays.Arrays[2].Data == nullptr && arrays.Arrays[2].Count == 0 && arrays.Arrays[2].ExtentBytes == 0,
            "strided/empty View shape changed");
        auto queried = AsyncCommandContext::QueryView(context, prior); Success(queried, "current View query");
        Require(queried.Value().Token.Id == prior.Id && queried.Value().Arrays[1].Data == arrays.Arrays[1].Data &&
            queried.Value().Arrays[1].ExtentBytes == arrays.Arrays[1].ExtentBytes, "Query reissued token or storage");
        Require(!state->Scope->BorrowNative(state->Acquisition, context.Execution()) &&
            !AsyncCommandContext::BorrowNative(context, state->Write, 0, sizeof(fake_data::Mesh), CommandAccessMode::Write),
            "View guard failed old/new writer exclusion");
        if (state->Exit == 1) throw std::runtime_error("View callback exception");
        if (state->Exit == 2) {
            state->Scope->Cancel();
            Success(AsyncCommandContext::QueryView(context, prior), "admitted View survives source Cancel");
        }
        if (state->Exit != 3 && state->Exit != 2) {
            Success(AsyncCommandContext::ReleaseView(context, prior), "Command View release");
            Require(!AsyncCommandContext::QueryView(context, prior) && !AsyncCommandContext::ReleaseView(context, prior), "released View reused");
        }
        return CommandResult::Success();
    };
    SchedulerSystemHost host("Resource.ViewCommand", owner); Success(host.Connect(worlds.GetStaticSystemHost()), "View Command host");
    auto update = host.BeginUpdate();
    Success(update.Bind<ResourceGrantCommand>({.Name = "Resource.ViewCommand"}, ResourceGrantCommand{state}), "View Command registration");
    Success(update.Commit(), "View Command update"); HostBuildContext build; const std::array providers{owner};
    Success(build.SetCapabilityProviderScope(providers), "View Command closure");
    auto package = worlds.GetStaticSystemHost().BuildPlanChild(host, build); Success(package, "View Command Bind");
    auto compiled = executor.Compile(package.Value(), AmbiguousAccessPolicy::Reject); Success(compiled, "View Command compile");
    // Obtain the real compiled publication gate through an original Host claim;
    // no test-only accessor or replacement gate is introduced.
    const auto set = package.Value().HostAccessGrants().front();
    auto gateProbe = HostNativeCommandInvocation::Create(set); Success(gateProbe, "View gate claim");
    Success(gateProbe.Value()->Claim(set->Command(), set->Owner(), set->Scope(), 821, 822, 823, 1), "View gate admission");
    auto gate = gateProbe.Value()->ClaimOwner()->Gate(); gateProbe.Value()->Finish();
    auto body = std::move(state->TaskBody);
    for (bool returning : {false, true}) {
        state->TaskBody = [&](CommandRunContext& context) {
            auto view = AsyncCommandContext::BorrowView(context, state->View); Success(view, "View lock boundary borrow");
            Success(AsyncCommandContext::ReleaseView(context, view.Value().Token), "View lock boundary release");
            return CommandResult::Success();
        };
        ViewExportBarrier barrier(root / ("grant-view-" + std::to_string(version) + (returning ? "-return" : "-export")), returning);
        bool failed = true;
        barrier.Borrower = std::thread([&] { failed = executor.Execute(compiled.Value(), {}).Failed != 0; });
        const auto entered = barrier.WaitForGuard();
        const auto unlocked = gate->Mutex.try_lock();
        if (unlocked) gate->Mutex.unlock();
        const auto diagnostic = resources.DiagnosticSnapshot();
        barrier.Join();
        Require(entered && unlocked && diagnostic.Complete && !failed, "module View callback held publication or Resource registry locks");
    }
    state->TaskBody = std::move(body);
    for (unsigned exit : {0u, 3u, 1u, 0u, 2u}) {
        state->Exit = exit; const auto before = counts();
        auto result = executor.Execute(compiled.Value(), {});
        Require(result.Failed == (exit == 1 ? 1u : 0u) && state->Binds == 1, "View Command failed or rebound");
        const auto after = counts();
        Require(after[1] - before[1] == after[2] - before[2] && resources.DiagnosticSnapshot().ActivePayloadLeases == 0,
            "View Finish did not return each original guard exactly once");
    }
    state->TaskBody = {};
}

struct ResourceTaskProbe {
    AsyncTaskGroupRuntime* Runtime = nullptr;
    std::shared_ptr<ResourceGrantCommandState> Source;
    ResourceManager* Resources = nullptr;
    abi::ExecutionContextIdentity Origin;
    HostNativeBorrowToken Prior, CommandToken;
    TyeAbiResourceViewTokenV1 PriorView{}, CommandView{}, ParentView{};
    bool View = false, ViewBarrier = false;
    bool Nested = false, Hold = false, HoldDrop = false;
    std::atomic<bool> Valid{true}, Entered{false}, DropEntered{false}, Continue{false}, DropContinue{false};
    std::atomic<unsigned> Drops{0};
    std::mutex Mutex; std::condition_variable Wake;
    bool Wait(bool drop) {
        std::unique_lock lock(Mutex);
        return Wake.wait_for(lock, std::chrono::seconds(3), [&] { return drop ? DropContinue.load() : Continue.load(); });
    }
    void Release(bool drop) { std::lock_guard lock(Mutex); (drop ? DropContinue : Continue) = true; Wake.notify_all(); }
};
thread_local abi::ResourceLeaseToken ObservedTaskResourceLease;
std::atomic<unsigned> ResourceTaskAdmissionAllocations{0};
std::atomic<unsigned> ResourceOccupationsPublished{0};
struct ResourceTaskPayload {
    std::shared_ptr<ResourceTaskProbe> Probe;
    bool Leaf = false;
    static void Drop(void* p) {
        auto* self = static_cast<ResourceTaskPayload*>(p); auto probe = self->Probe;
        probe->DropEntered = true;
        if (probe->HoldDrop && !probe->Wait(true)) probe->Valid = false;
        ++probe->Drops; delete self;
    }
    static AsyncTaskOutcome Invoke(void* p, const AsyncTaskContext& context) noexcept {
        auto& self = *static_cast<ResourceTaskPayload*>(p); auto& probe = *self.Probe;
        auto& source = *probe.Source;
        try {
            if (probe.ViewBarrier) {
                probe.Entered = true;
                auto view = probe.Runtime->BorrowView(context, source.View); Success(view, "barrier Task View");
                Success(probe.Runtime->ReleaseView(context, view.Value().Token), "barrier Task View return");
                return AsyncTaskOutcome::Succeeded;
            }
            auto copy = context;
            if (probe.View) {
                Require(!probe.Runtime->BorrowView(copy, source.View) && !probe.Runtime->BorrowView(context, source.Read) &&
                    !probe.Runtime->BorrowNative(context, source.View, 0, 1, CommandAccessMode::Read), "Task View representation/context isolation");
                for (auto token : {probe.PriorView, probe.CommandView, probe.ParentView})
                    Require(!probe.Runtime->QueryView(context, token) && !probe.Runtime->ReleaseView(context, token), "foreign Task/Command/Epoch View imported");
                for (const char* fault : {"before_guard", "failure"}) {
                    Environment("TYE_TEST_VIEW_EXPORT_FAULT", fault);
                    auto failed = probe.Runtime->BorrowView(context, source.View);
                    Environment("TYE_TEST_VIEW_EXPORT_FAULT", nullptr);
                    Require(!failed && probe.Resources->DiagnosticSnapshot().ActivePayloadLeases == 0, "Task failed Export leaked");
                }
                resource_manager_test::FailNextPayloadLeaseAllocation(resource_manager_test::PayloadLeaseAllocationFailure::LeaseToken);
                Require(!probe.Runtime->BorrowView(context, source.View) && probe.Resources->DiagnosticSnapshot().ActivePayloadLeases == 0,
                    "Task View failed record leaked guard");
                auto view = probe.Runtime->BorrowView(context, source.View); Success(view, "actual Task View");
                const auto token = view.Value().Token; const abi::ResourceLeaseToken original{token.Id, token.Provider};
                const auto& arrays = view.Value();
                Require(arrays.ArrayCount == (source.ViewVersion == 1 ? 2u : 3u) && arrays.Arrays[0].Count == 5 &&
                    arrays.Arrays[0].Data != arrays.Arrays[1].Data && arrays.Key.Version == source.ViewVersion,
                    "Task View route lost selected key or arrays");
                if (source.ViewVersion == 2) Require(arrays.Arrays[1].StrideBytes == 2 * sizeof(std::uint32_t) &&
                    arrays.Arrays[1].Count == 2 && arrays.Arrays[2].Count == 0 && arrays.Arrays[2].Data == nullptr &&
                    arrays.Arrays[2].ExtentBytes == 0, "Task strided/empty View flattened");
                auto queried = probe.Runtime->QueryView(context, token); Success(queried, "Task original View Query");
                Require(queried.Value().Token.Id == token.Id && queried.Value().Arrays[1].Data == arrays.Arrays[1].Data &&
                    queried.Value().Arrays[1].ExtentBytes == arrays.Arrays[1].ExtentBytes, "Task Query changed original descriptor");
                Require(!probe.Runtime->QueryView(copy, token) && !probe.Runtime->ReleaseView(copy, token) &&
                    !probe.Runtime->BorrowNative(context, source.Write, 0, sizeof(fake_data::Mesh), CommandAccessMode::Write), "Task View conflicting writer/context accepted");
                const auto legacy = probe.Resources->PayloadLeaseHostApi();
                abi::ResourcePayloadView old{}; old.StructSize = sizeof(old); abi::ModuleError error{};
                Require(!legacy.Query(legacy.Context, original, &old, &error) && !legacy.Release(legacy.Context, original, &error) &&
                    !source.Scope->QueryView(original, probe.Origin) && !source.Scope->ReleaseView(original, probe.Origin) &&
                    !probe.Resources->QueryNativePayload(original, probe.Origin) && !probe.Resources->ReleaseNativePayload(original, probe.Origin) &&
                    !probe.Resources->QueryViewPayload(original, probe.Origin) && !probe.Resources->ReleaseViewPayload(original, probe.Origin),
                    "old Command API accepted actual Task View token");
                legacy.EndExecution(legacy.Context, &probe.Origin);
                Success(probe.Runtime->QueryView(context, token), "Task View survived old EndExecution");
                AsyncTaskGroupRequest child; child.ParentGroup = context.Self.Group;
                child.NativeAccess = {{source.Write, CommandAccessMode::Write}};
                auto busy = probe.Runtime->BeginTaskGroup(child);
                Require(!busy && busy.GetError().Code() == "access.borrow_busy", "held View delegated to conflicting child");
                if (probe.Nested && !self.Leaf) {
                    // A readonly child may share physical occupation but never
                    // imports even a still-live parent View token.
                    child.NativeAccess = {{source.View, CommandAccessMode::Read}};
                    auto group = probe.Runtime->BeginTaskGroup(child); Success(group, "readonly View child");
                    probe.ParentView = token;
                    auto payload = std::make_unique<ResourceTaskPayload>(ResourceTaskPayload{self.Probe, true});
                    AsyncTaskRequest request; request.NativeAccess = child.NativeAccess;
                    request.Payload = {payload.get(), [](void* p) { delete static_cast<ResourceTaskPayload*>(p); }, sizeof(ResourceTaskPayload)};
                    request.OwnedInvoke = [](void* p, const AsyncTaskContext& c) noexcept {
                        auto& probe = *static_cast<ResourceTaskPayload*>(p)->Probe;
                        try {
                            Require(!probe.Runtime->QueryView(c, probe.ParentView) && !probe.Runtime->ReleaseView(c, probe.ParentView),
                                "child imported live parent View");
                            auto own = probe.Runtime->BorrowView(c, probe.Source->View); Success(own, "readonly child own View");
                            Success(probe.Runtime->ReleaseView(c, own.Value().Token), "readonly child own return");
                            return AsyncTaskOutcome::Succeeded;
                        } catch (...) { probe.Valid = false; return AsyncTaskOutcome::Failed; }
                    };
                    auto task = probe.Runtime->Submit(group.Value(), request); Success(task, "readonly child Submit"); payload.release();
                    Success(probe.Runtime->Join(group.Value()), "readonly child single-permit Join");
                    auto reclaimed = probe.Runtime->ReclaimPayload(task.Value(), {0, context.Self}); Success(reclaimed, "readonly child Reclaim");
                    reclaimed.Value().Payload.Drop(reclaimed.Value().Payload.Object);
                    Success(probe.Runtime->ReleaseTaskGroup(group.Value()), "readonly child Release");
                    Success(probe.Runtime->QueryView(context, token), "child did not consume parent token");
                }
                Success(probe.Runtime->ReleaseView(context, token), "Task View release"); probe.PriorView = token;
                Require(!probe.Runtime->ReleaseView(context, token) && !probe.Runtime->QueryView(context, token), "released Task View reused");
            }
            if (probe.Prior.Invocation) Require(!probe.Runtime->ReleaseNative(context, probe.Prior), "prior Task/Epoch token reused");
            Require(!probe.Runtime->ReleaseNative(context, probe.CommandToken), "Command token accepted by Task");
            Require(!probe.Runtime->BorrowNative(copy, source.Write, 0, sizeof(fake_data::Mesh), CommandAccessMode::Write), "copied Task context borrowed Resource");
            Require(!probe.Runtime->BorrowNative(context, source.Read, 0, sizeof(fake_data::Mesh), CommandAccessMode::Write), "Task read grant promoted");
            auto read = probe.Runtime->BorrowNative(context, source.Read, 0, sizeof(fake_data::Mesh), CommandAccessMode::Read);
            Success(read, "Task read under normalized writer occupation"); Require(!read.Value().WriteData, "Task read exposed writer pointer");
            const auto queriedRead = probe.Runtime->QueryResource(context, read.Value().Token);
            Success(queriedRead, "Task Resource original borrow Query");
            Require(queriedRead.Value().ReadData == read.Value().ReadData && !queriedRead.Value().WriteData &&
                queriedRead.Value().ByteExtent == sizeof(fake_data::Mesh) &&
                !probe.Runtime->QueryResource(copy, read.Value().Token) &&
                !probe.Runtime->QueryResource(context, probe.CommandToken), "Task Resource Query widened identity or mode");
            auto part = probe.Runtime->BorrowNative(context, source.Read, 1, sizeof(fake_data::Mesh) - 1, CommandAccessMode::Read);
            Success(part, "Task Resource nonzero subrange borrow");
            const auto queriedPart = probe.Runtime->QueryResource(context, part.Value().Token);
            Success(queriedPart, "Task Resource nonzero subrange Query");
            Require(queriedPart.Value().ReadData == static_cast<const std::byte*>(queriedRead.Value().ReadData) + 1 &&
                queriedPart.Value().ByteExtent == sizeof(fake_data::Mesh) - 1 &&
                queriedPart.Value().PayloadRevision == queriedRead.Value().PayloadRevision &&
                queriedPart.Value().PayloadAlignment == alignof(fake_data::Mesh), "Task Resource Query expanded the original subrange");
            Success(probe.Runtime->ReleaseNative(context, part.Value().Token), "Task Resource subrange release");
            Require(!probe.Runtime->QueryResource(context, part.Value().Token), "released subrange remained queryable");
            Success(probe.Runtime->ReleaseNative(context, read.Value().Token), "Task read release");
            Require(!probe.Runtime->QueryResource(context, read.Value().Token), "released Resource remained queryable");
            for (unsigned i = 0; i < 2; ++i) {
                const auto before = source.Scope->Resolve(source.Acquisition); Success(before, "Task current revision");
                resource_manager_test::FailNextPayloadLeaseAllocation(resource_manager_test::PayloadLeaseAllocationFailure::LeaseToken);
                auto refused = probe.Runtime->BorrowNative(context, source.Write, 0, sizeof(fake_data::Mesh), CommandAccessMode::Write);
                Require(!refused && refused.GetError().Code() == "resource.lease_token_allocation_failed" &&
                    source.Scope->Resolve(source.Acquisition).Value().PayloadRevision == before.Value().PayloadRevision,
                    "Task unarmed failure modified revision");
                auto write = probe.Runtime->BorrowNative(context, source.Write, 0, sizeof(fake_data::Mesh), CommandAccessMode::Write);
                Success(write, "Task original Resource writer");
                const auto original = ObservedTaskResourceLease;
                const auto legacy = probe.Resources->PayloadLeaseHostApi();
                abi::ResourcePayloadView legacyView{}; legacyView.StructSize = sizeof(legacyView); abi::ModuleError legacyError{};
                Require(original.IsValid() && !legacy.Query(legacy.Context, original, &legacyView, &legacyError) &&
                    !probe.Resources->QueryNativePayload(original, probe.Origin) &&
                    !probe.Resources->ReleaseNativePayload(original, probe.Origin) &&
                    !probe.Resources->QueryViewPayload(original, probe.Origin) &&
                    !probe.Resources->ReleaseViewPayload(original, probe.Origin) &&
                    !legacy.Release(legacy.Context, original, &legacyError), "old Command entry accepted actual Task token");
                legacy.EndExecution(legacy.Context, &probe.Origin);
                Require(probe.Resources->DiagnosticSnapshot().ActivePayloadLeases == 1, "old EndExecution cleared Task lease");
                ++reinterpret_cast<fake_data::Mesh*>(write.Value().WriteData)->UploadState.Token;
                AsyncTaskGroupRequest child; child.ParentGroup = context.Self.Group;
                child.NativeAccess = {{source.Write, CommandAccessMode::Write}};
                auto busy = probe.Runtime->BeginTaskGroup(child);
                Require(!busy && busy.GetError().Code() == "access.borrow_busy", "parent Resource borrow delegated while live");
                Success(probe.Runtime->ReleaseNative(context, write.Value().Token), "Task writer release");
                probe.Prior = write.Value().Token;
                Require(!probe.Runtime->ReleaseNative(context, write.Value().Token), "Task old token reused");
                Require(source.Scope->Resolve(source.Acquisition).Value().PayloadRevision == before.Value().PayloadRevision + 1,
                    "Task write did not publish exactly one revision");
            }
            if (probe.Nested && !self.Leaf) {
                AsyncTaskGroupRequest child; child.ParentGroup = context.Self.Group;
                child.NativeAccess = {{source.Read, CommandAccessMode::Read}, {source.Write, CommandAccessMode::Write}};
                if (probe.View) { child.NativeAccess.push_back({source.View, CommandAccessMode::Read}); probe.ParentView = probe.PriorView; }
                auto group = probe.Runtime->BeginTaskGroup(child); Success(group, "Resource nested group");
                Require(!probe.Runtime->BorrowNative(context, source.Read, 0, sizeof(fake_data::Mesh), CommandAccessMode::Read), "delegated Resource still borrowed by parent");
                auto payload = std::make_unique<ResourceTaskPayload>(ResourceTaskPayload{self.Probe, true});
                AsyncTaskRequest request; request.NativeAccess = child.NativeAccess;
                request.Payload = {payload.get(), &Drop, sizeof(ResourceTaskPayload)}; request.OwnedInvoke = &Invoke;
                auto task = probe.Runtime->Submit(group.Value(), request); Success(task, "Resource nested submit"); payload.release();
                Success(probe.Runtime->Join(group.Value()), "Resource single permit nested helping");
                auto reclaimed = probe.Runtime->ReclaimPayload(task.Value(), {0, context.Self}); Success(reclaimed, "Resource nested reclaim");
                reclaimed.Value().Payload.Drop(reclaimed.Value().Payload.Object);
                Success(probe.Runtime->ReleaseTaskGroup(group.Value()), "Resource nested release");
            }
            probe.Entered = true;
            if (probe.Hold && !probe.Wait(false)) throw std::runtime_error("Resource child latch timeout");
            // Already admitted Running rights remain usable after cancellation.
            if (probe.View) { auto omitted = probe.Runtime->BorrowView(context, source.View); Success(omitted, "Task omitted View cleanup"); }
            auto omitted = probe.Runtime->BorrowNative(context, source.Read, 0, sizeof(fake_data::Mesh), CommandAccessMode::Read);
            Success(omitted, "Resource Task cleanup borrow");
            return AsyncTaskOutcome::Succeeded;
        } catch (const std::exception& error) {
            std::cerr << "Resource Task: " << error.what() << '\n'; probe.Valid = false; probe.Entered = true;
            return AsyncTaskOutcome::Failed;
        }
    }
};

void CheckResourceTasks(ResourceManager& resources, const abi::ResourceHostApi& api,
    ModuleGenerationOwner owner, std::shared_ptr<const void> pin, const void* nativeType, bool late, unsigned closure = 0,
    std::uint32_t viewVersion = 0, const std::filesystem::path* barrierRoot = nullptr, bool returning = false) {
    EventLog events; WorldManager worlds(events); ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport());
    AsyncTaskGroupRuntimeConfig config; config.MaxJoinNanoseconds = 20'000'000;
    if (barrierRoot) config.MaxJoinNanoseconds = 3'000'000'000;
    Executor executor(config); Scheduler scheduler(executor, events);
    auto ledger = std::shared_ptr<BudgetLedger>(test::ExplicitResourceBudget(), [](BudgetLedger*) {});
    Success(worlds.BindHostAccessRegistry(late ? 999 : 998, ledger), "Task Resource directory");
    Success(worlds.InstallStaticModuleBinding(owner), "Task Resource owner");
    RuntimeChangeCoordinator changes(modules, worlds, scheduler);
    auto state = std::make_shared<ResourceGrantCommandState>();
    state->Resources = &resources; state->Directory = worlds.Accesses(); state->Host = api;
    state->Owner = owner; state->Pin = std::move(pin); state->NativeType = nativeType;
    auto probe = std::make_shared<ResourceTaskProbe>(); probe->Source = state; probe->Resources = &resources;
    probe->View = viewVersion != 0; probe->ViewBarrier = barrierRoot != nullptr;
    if (viewVersion) state->ViewVersion = viewVersion;
    resource_manager_test::SetTaskLeaseEvidenceHook([](std::uint64_t id, std::uint64_t provider) noexcept {
        ObservedTaskResourceLease = {id, provider};
    });
    struct ClearEvidence { ~ClearEvidence() { resource_manager_test::SetTaskLeaseEvidenceHook(nullptr); budget_ledger_test::SetAdmissionHook(nullptr); } } clearEvidence;
    probe->Nested = !late && !closure && !barrierRoot; probe->Hold = late; probe->HoldDrop = late;
    auto blocker = std::make_shared<ResourceTaskProbe>();
    if (closure == 2) {
        auto storage = std::make_shared<std::uint64_t>(0);
        const std::array<AccessRange, 1> ranges{{{0, sizeof(std::uint64_t)}}};
        auto companion = worlds.Accesses()->RegisterNative({owner, MakeStaticAsyncScopeIdentity(owner), storage.get(),
            sizeof(std::uint64_t), alignof(std::uint64_t), 1, ranges, state->Pin, storage,
            [](const void*, const AccessConsumer&, std::uint32_t) -> std::uint32_t { return 1; }});
        Success(companion, "Resource companion source"); state->Companion = companion.Value();
    }
    struct ReleaseOnExit { std::shared_ptr<ResourceTaskProbe> P; ~ReleaseOnExit() { P->Release(false); P->Release(true); } } release{probe};
    ReleaseOnExit unblock{blocker};
    const auto until = [](auto predicate, const char* message) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (!predicate() && std::chrono::steady_clock::now() < end) std::this_thread::yield();
        Require(predicate(), message);
    };
    AsyncTaskGroupHandle root;
    abi::ExecutionContextIdentity executionIdentity;
    // Weak capture avoids a Command->probe->state->Command callback cycle.
    state->TaskBody = [&, weak = std::weak_ptr<ResourceTaskProbe>(probe)](CommandRunContext& context) {
        auto current = weak.lock(); Require(current != nullptr, "Task test owner expired");
        executionIdentity = context.Execution();
        probe->Origin = context.Execution();
        std::vector<HostNativeGrantUse> uses{{state->Read, CommandAccessMode::Read}, {state->Write, CommandAccessMode::Write}};
        if (probe->View && !barrierRoot) {
            uses.insert(uses.begin(), {state->View, CommandAccessMode::Read}); // View first, writer chosen only for occupation.
            auto parentView = AsyncCommandContext::BorrowView(context, state->View); Success(parentView, "Command View before delegation");
            Require(!AsyncCommandContext::BeginNativeTaskGroup(context, uses), "Command View delegated with live conflicting borrow");
            probe->CommandView = parentView.Value().Token;
            Success(AsyncCommandContext::ReleaseView(context, parentView.Value().Token), "parent View release");
        }
        if (barrierRoot) uses = {{state->View, CommandAccessMode::Read}};
        auto original = state->Scope->BorrowNative(state->Acquisition, context.Execution()); Success(original, "old Scope before Task");
        auto refused = AsyncCommandContext::BeginNativeTaskGroup(context, uses);
        Require(!refused && resources.DiagnosticSnapshot().ActivePayloadOccupations == 0, "delegation bypassed old Scope writer");
        Success(state->Scope->ReleaseNative(original.Value().Token, context.Execution()), "old Scope writer release");
        auto parent = AsyncCommandContext::BorrowNative(context, state->Write, 0, sizeof(fake_data::Mesh), CommandAccessMode::Write);
        Success(parent, "Command borrow before delegation");
        Require(!AsyncCommandContext::BeginNativeTaskGroup(context, uses), "parent borrow allowed delegation");
        Success(AsyncCommandContext::ReleaseNative(context, parent.Value().Token), "Command borrow return");
        probe->CommandToken = parent.Value().Token;
        const auto before = state->Scope->Resolve(state->Acquisition).Value().PayloadRevision;
        const auto baseline = resources.DiagnosticSnapshot().GlobalMetadataAllocatorBytes;
        ResourceTaskAdmissionAllocations = 0;
        budget_ledger_test::SetAdmissionHook([](BudgetSubsystem subsystem) noexcept {
            return subsystem != BudgetSubsystem::Resource || ++ResourceTaskAdmissionAllocations != 2;
        });
        auto refusedOccupation = AsyncCommandContext::BeginNativeTaskGroup(context, uses);
        budget_ledger_test::SetAdmissionHook(nullptr);
        Require(!refusedOccupation && ResourceTaskAdmissionAllocations == 2 &&
            resources.DiagnosticSnapshot().GlobalMetadataAllocatorBytes == baseline &&
            resources.DiagnosticSnapshot().ActivePayloadOccupations == 0 &&
            state->Scope->Resolve(state->Acquisition).Value().PayloadRevision == before,
            "failed occupation preparation leaked metadata, permission or write side effect");
        auto empty = AsyncCommandContext::BeginNativeTaskGroup(context, uses); Success(empty, "empty alias group");
        Require(resources.DiagnosticSnapshot().ActivePayloadOccupations == 1, "alias Read/Write occupied same payload twice");
        Success(AsyncCommandContext::Join(context, empty.Value()), "empty Resource group Join");
        Require(resources.DiagnosticSnapshot().ActivePayloadOccupations == 0 &&
            state->Scope->Resolve(state->Acquisition).Value().PayloadRevision == before, "empty occupation wrote or leaked");
        auto group = AsyncCommandContext::BeginNativeTaskGroup(context, uses); Success(group, "Resource root Begin"); root = group.Value();
        Require(!state->Scope->BorrowNative(state->Acquisition, context.Execution()), "old Scope bypassed Resource occupation");
        AsyncTaskHandle blocking;
        if (closure) {
            auto value = std::make_unique<ResourceTaskPayload>(ResourceTaskPayload{blocker});
            AsyncTaskRequest hold; hold.Payload = {value.get(), &ResourceTaskPayload::Drop, sizeof(ResourceTaskPayload)};
            hold.OwnedInvoke = [](void* p, const AsyncTaskContext&) noexcept {
                auto& wait = *static_cast<ResourceTaskPayload*>(p)->Probe; wait.Entered = true;
                return wait.Wait(false) ? AsyncTaskOutcome::Succeeded : AsyncTaskOutcome::Failed;
            };
            auto submitted = AsyncCommandContext::Submit(context, root, hold); Success(submitted, "Resource permit blocker");
            value.release(); blocking = submitted.Value();
            until([&] { return blocker->Entered.load(); }, "Resource permit blocker did not enter");
        }
        auto payload = std::make_unique<ResourceTaskPayload>(ResourceTaskPayload{current});
        AsyncTaskRequest request; request.NativeAccess = uses;
        request.Payload = {payload.get(), &ResourceTaskPayload::Drop, sizeof(ResourceTaskPayload)};
        request.OwnedInvoke = &ResourceTaskPayload::Invoke;
        for (bool dispatcherFailure : {false, true}) {
            // A blocked permit may already own the sole dispatcher, so that
            // path exercises record rollback only, not a nonexistent enqueue.
            if (dispatcherFailure && closure) continue;
            if (dispatcherFailure) async_task_group_runtime_test::FailNextTaskDispatcherPublish();
            else async_task_group_runtime_test::FailNextTaskRecordPublish();
            const auto prior = probe->Runtime->Snapshot();
            auto submitFailure = AsyncCommandContext::Submit(context, root, request);
            const auto after = probe->Runtime->Snapshot();
            Require(!submitFailure && current->Drops == (state->Runs - 1) * (probe->Nested ? 2u : 1u) &&
                prior.BudgetBytes == after.BudgetBytes && prior.QueuedTasks == after.QueuedTasks &&
                prior.Revision == after.Revision && prior.PhysicalShells == after.PhysicalShells,
                "failed Submit transferred payload or retained counters/budget/shell");
        }
        auto task = AsyncCommandContext::Submit(context, root, request); Success(task, "Resource real Task Submit"); payload.release();
        AsyncQuiesceToken prepared;
        if (closure) {
            Require(!probe->Entered, "Resource queued Task stole blocked permit");
            if (closure == 1 || closure == 4) {
                auto token = probe->Runtime->PrepareQuiesce(owner, MakeStaticAsyncScopeIdentity(owner)); Success(token, "Resource Prepare"); prepared = token.Value();
                if (closure == 4) Success(probe->Runtime->CommitQuiesce(prepared), "Resource Commit queued cancellation");
            } else if (closure == 2) Success(worlds.Accesses()->Revoke(owner, state->Companion), "Resource companion Revoke");
            else Success(probe->Runtime->Cancel(root), "Resource queued Cancel");
            if (closure != 3) Require(!AsyncCommandContext::BeginNativeTaskGroup(context, uses), "closed provider accepted Resource Begin");
            auto rejected = std::make_unique<ResourceTaskPayload>(ResourceTaskPayload{current});
            request.Payload.Object = rejected.get();
            Require(!AsyncCommandContext::Submit(context, root, request), "closed Resource Submit accepted payload");
            blocker->Release(false);
        }
        if (late) {
            until([&] { return probe->Entered.load(); }, "Resource child did not enter");
            auto joined = AsyncCommandContext::Join(context, root, 1);
            Require(!joined && joined.GetError().Code() == "async.task_group_join_budget_exceeded", "Resource child timeout not reported");
        } else {
            auto joined = AsyncCommandContext::Join(context, root);
            if (closure == 3 || closure == 4) {
                Require(!joined && joined.GetError().Code() == "async.task_group_cancelled" &&
                    !probe->Entered,
                    "queued cancellation must retain its result, finish explicit Join and skip Invoke");
                auto repeated = AsyncCommandContext::Join(context,root);
                Require(!repeated && repeated.GetError().Code() == "async.task_group_already_joined",
                    "completed cancellation Join was not recorded on its original group");
            } else Success(joined, "Resource root Join");
            auto reclaimed = AsyncCommandContext::ReclaimNativePayload(context, task.Value()); Success(reclaimed, "Resource root reclaim");
            reclaimed.Value().Payload.Drop(reclaimed.Value().Payload.Object);
            Require(resources.DiagnosticSnapshot().ActivePayloadOccupations == 0, "joined Resource tree still occupied");
            if (closure) {
                auto reclaimedBlocker = AsyncCommandContext::ReclaimNativePayload(context, blocking); Success(reclaimedBlocker, "Resource blocker reclaim");
                reclaimedBlocker.Value().Payload.Drop(reclaimedBlocker.Value().Payload.Object);
                if (closure == 3 || closure == 4) Require(state->Scope->Resolve(state->Acquisition).Value().PayloadRevision == before,
                    "queued cancellation caused write side effects");
                if (closure == 1) Success(probe->Runtime->AbortQuiesce(prepared), "Resource Prepare abort");
            }
        }
        return CommandResult::Success();
    };
    SchedulerSystemHost host("Resource.Tasks", owner); Success(host.Connect(worlds.GetStaticSystemHost()), "Task Resource host");
    auto update = host.BeginUpdate(); Success(update.Bind<ResourceGrantCommand>({.Name = "Resource.Tasks"}, ResourceGrantCommand{state}), "Task Resource registration");
    Success(update.Commit(), "Task Resource update"); HostBuildContext build; const std::array providers{owner};
    Success(build.SetCapabilityProviderScope(providers), "Task Resource closure");
    auto package = worlds.GetStaticSystemHost().BuildPlanChild(host, build); Success(package, "Task Resource Bind");
    AsyncRuntimeGrant grant; grant.Scope = MakeStaticAsyncScopeIdentity(owner);
    grant.GrantedFeatures = AsyncHostFeatureBit(AsyncHostFeature::TaskGroup); grant.QueueDepth = 1;
    grant.MaxAdmittedTasks = 8; grant.MaxExecutingTasks = late ? 2 : 1; grant.MaxNestedDepth = 4;
    grant.WorkBudgetBytes = 16384; grant.ResultBudgetBytes = 1024; grant.PackageRevision = 1;
    grant.PolicyRevision = AsyncHostPolicyRevision; grant.DeclarationHash = 11; grant.ManifestFingerprint = 12; grant.PlanInputFingerprint = 13;
    TestAttachHostSelection(grant);
    grant.PlanFingerprint = ComputeAsyncRuntimePlanFingerprint(owner, grant);
    RuntimePlanPublicationMetadata publication; publication.Scope = RuntimePlanUnitScopeKind::Static; publication.AsyncScope = grant.Scope;
    publication.ModulePins = {{owner, ModuleGenerationPolicy::MultiGeneration, true, grant.GrantedFeatures, grant}};
    const PlanUnitId id{MakeTypeId("test.resource.tasks"), 998, 1}; const PlanUnitRevision revision{1}; const ExecutionPlanVersion version{1, 1, 1};
    auto unit = RuntimePlanUnit::Create(id, revision, MakePlanUnitFingerprint(id, revision, version, package.Value(),
        RuntimePlanValidationMode::Inherit, publication), version, std::nullopt, package.Value(), RuntimePlanValidationMode::Inherit, publication);
    Success(unit, "Task Resource unit"); ExecutionPartitionPlan plan; plan.Id = {799}; plan.Fingerprint = {800};
    plan.Commands = package.Value(); plan.Units = {unit.Value()};
    auto compiled = executor.Compile(plan); Success(compiled, "Task Resource compile"); probe->Runtime = compiled.Value()->TaskGroups();
    ActiveExecutionSet execution; execution.PlanGeneration = 88; execution.Partitions = {compiled.Value()};
    if (barrierRoot) {
        const auto set = package.Value().HostAccessGrants().front();
        auto gateProbe = HostNativeCommandInvocation::Create(set); Success(gateProbe, "Task View gate probe");
        Success(gateProbe.Value()->Claim(set->Command(), set->Owner(), set->Scope(), 921, 922, 923, 1), "Task View gate admission");
        auto gate = gateProbe.Value()->ClaimOwner()->Gate(); gateProbe.Value()->Finish();
        ViewExportBarrier barrier(*barrierRoot / (returning ? "task-view-return" : "task-view-export"), returning);
        bool failed = true;
        barrier.Borrower = std::thread([&] { failed = executor.Execute(execution, {}).Failed != 0; });
        const auto entered = barrier.WaitForGuard();
        const bool taskEntered = probe->Entered.load();
        const bool unlocked = gate->Mutex.try_lock(); if (unlocked) gate->Mutex.unlock();
        const auto diagnostic = resources.DiagnosticSnapshot();
        const auto arena = probe->Runtime->Snapshot();
        const auto pending = taskEntered ? probe->Runtime->Query(root) : Result<AsyncTaskGroupSnapshot>::Failure("test", "not entered");
        const bool occupied = pending && pending.Value().PendingTasks == 1 && diagnostic.ActivePayloadOccupations == 1;
        const bool oldWriterBlocked = taskEntered && !state->Scope->BorrowNative(state->Acquisition, executionIdentity);
        barrier.Join();
        Require(entered && taskEntered && unlocked && diagnostic.Complete && occupied && oldWriterBlocked && !failed && probe->Valid,
            "Task Export/Release held Host locks or reported exit before guard return");
        (void)arena; // Snapshot acquires the actual arena mutex while DSO callback is blocked.
    } else for (unsigned epoch = 0; epoch < (late || closure ? 1u : 3u); ++epoch) {
        auto result = executor.Execute(execution, {});
        if (result.Failed && !late) for (const auto& issue : result.Issues) std::cerr << issue.Result.Code() << ": " << issue.Result.Message() << '\n';
        // A completed explicit Join fulfills the callback obligation even when
        // its task result is cancellation. Only the unfinished late Join fails
        // callback cleanup (the original GroupRecord owns this distinction).
        if (result.Failed != (late ? 1u : 0u) || !probe->Valid || state->Binds != 1)
            std::cerr << "Resource Task observation: late=" << late << " closure=" << closure << " epoch=" << epoch
                << " failed=" << result.Failed << " valid=" << probe->Valid << " binds=" << state->Binds
                << " entered=" << probe->Entered << " runs=" << state->Runs << '\n';
        Require(result.Failed == (late ? 1u : 0u) && probe->Valid && state->Binds == 1, "Resource Task execution failed/rebound");
    }
    if (late) {
        Require(resources.DiagnosticSnapshot().ActivePayloadOccupations == 1, "late child occupation ended with parent");
        execution.Partitions.clear(); compiled.Value().reset(); package.Value() = {}; plan = {}; unit.Value().reset();
        Require(!state->Scope->BorrowNative(state->Acquisition, executionIdentity), "graph release freed child occupation");
        probe->Release(false);
        until([&] { const auto snapshot = resources.DiagnosticSnapshot(); return snapshot.Complete && snapshot.ActivePayloadOccupations == 0; },
            "child epilogue failed autonomous Resource settlement");
        until([&] { probe->Runtime->PumpRetirement(); return probe->DropEntered.load(); }, "Resource delayed Drop not started");
        auto old = state->Scope->BorrowNative(state->Acquisition, executionIdentity); Success(old, "delayed Drop no longer occupies Resource");
        Success(state->Scope->ReleaseNative(old.Value().Token, executionIdentity), "post-Task old Scope release");
        Require(probe->Drops == 0, "Resource Drop latch ignored"); probe->Release(true);
        until([&] { probe->Runtime->PumpRetirement(); return !probe->Runtime->Query(root); }, "Resource late retirement did not converge");
    }
    Require(probe->Valid && resources.DiagnosticSnapshot().ActivePayloadLeases == 0 &&
        resources.DiagnosticSnapshot().ActivePayloadOccupations == 0, "Resource Task leaked guard/occupation");
    state->TaskBody = {};
    if (state->Companion.IsValid()) Success(worlds.Accesses()->Release(owner, state->Companion), "Resource companion release");
}

struct ResourceAdmissionState {
    AccessRegistry* Directory;
    abi::ResourceHostApi Host;
    ModuleGenerationOwner Owner;
    std::shared_ptr<const void> Pin;
    const void* NativeType;
    AccessBackingHandle Native;
    std::array<std::shared_ptr<ResourceLoadScope>, 2> Scopes;
    std::array<TyeAbiOpaqueHandle, 2> Acquisitions{};
    unsigned Binds = 0, Runs = 0;
};
struct ResourceAdmissionCommand {
    std::shared_ptr<ResourceAdmissionState> State;
    bool NativeOnly = false;
    Result<void> Bind(CommandBindContext& context) {
        auto& s = *State; ++s.Binds;
        const auto scope = MakeStaticAsyncScopeIdentity(s.Owner);
        AccessConsumer consumer{s.Owner, scope, context.Command(), AccessMode::Write};
        auto native = s.Directory->Bind(s.Native, 1, 0, consumer, true);
        Success(native, "admission native grant");
        std::vector<std::shared_ptr<const AccessRegistry::Grant>> grants{native.Value()};
        if (!NativeOnly) for (std::size_t i = 0; i < s.Scopes.size(); ++i) {
            auto loadScope = CreateResourceLoadScope(s.Host, s.Owner, context.Command(), s.Pin);
            Success(loadScope, "admission Resource scope"); s.Scopes[i] = std::move(loadScope).Value();
            TyeAbiResourceLoadRequestV1 load{};
            load.StructSize = sizeof(load); load.StableType = StableTypeIdOf<fake_data::Mesh>();
            load.Policy = TYE_ABI_RESOURCE_LOAD_INDEPENDENT; load.Address = {"shared.fbx", 10};
            auto acquisition = s.Scopes[i]->Declare(load); Success(acquisition, "admission independent load");
            s.Acquisitions[i] = acquisition.Value();
            TyeAbiResourceNativeRequestV1 request{};
            request.StructSize = sizeof(request); request.Acquisition = acquisition.Value();
            request.StableType = load.StableType; request.NativeType = s.NativeType;
            request.PayloadSize = sizeof(fake_data::Mesh); request.PayloadAlignment = alignof(fake_data::Mesh);
            request.Access = TYE_ABI_ACCESS_WRITE;
            Success(s.Scopes[i]->DeclareNative(request), "admission native declaration");
            Success(s.Scopes[i]->Prepare(), "admission Resource prepare");
            auto proof = s.Scopes[i]->CaptureAcquisitionProof(acquisition.Value(), CommandAccessMode::Write);
            Success(proof, "admission original proof");
            auto source = s.Directory->FromResource(proof.Value(), scope); Success(source, "admission Resource source");
            auto grant = s.Directory->BindResource(source.Value(), consumer, AccessRepresentation::Native, {}, true);
            Success(grant, "admission Resource grant"); grants.push_back(grant.Value());
            Success(s.Directory->Release(s.Owner, source.Value()), "admission source token release");
        }
        return s.Directory->CaptureCommandGrants(context, scope, grants);
    }
    CommandResult Run(CommandRunContext&) { ++State->Runs; return CommandResult::Success(); }
};

// Existing budget hook rejects the second ORIGINAL metadata allocation. It runs
// under the publication gate; inspect the real native root without committing a
// claim, and original layout counters without recursively locking the ledger.
struct ResourceAdmissionRefusal {
    static inline std::atomic<ResourceAdmissionRefusal*> Active{nullptr};
    const HostCommandAccessGrantSet::Entry* Native;
    std::array<std::shared_ptr<const detail::ResourceLayoutProofState>, 2> Layouts;
    unsigned Allocations = 0;
    bool NativeHeld = false, FirstAdmitted = false;
    static bool Admit(BudgetSubsystem subsystem) noexcept {
        auto* self = Active.load();
        if (!self || subsystem != BudgetSubsystem::Resource) return true;
        if (++self->Allocations != 2) return true;
        self->NativeHeld = !self->Native->AcquireNativeUse(self->Native->Grant.get(), 0,
            self->Native->WriteMask, false);
        self->FirstAdmitted = self->Layouts[0]->Claims.load() == 1 && self->Layouts[1]->Claims.load() == 0;
        return false;
    }
    ~ResourceAdmissionRefusal() { budget_ledger_test::SetAdmissionHook(nullptr); Active = nullptr; }
};

void CheckResourceAdmissionRollback(ResourceManager& resources, const abi::ResourceHostApi& api,
    ModuleGenerationOwner owner, std::shared_ptr<const void> pin, const void* nativeType, bool drain = false) {
    EventLog events; WorldManager worlds(events); ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport()); Executor executor; Scheduler scheduler(executor, events);
    auto ledger = std::shared_ptr<BudgetLedger>(test::ExplicitResourceBudget(), [](BudgetLedger*) {});
    Success(worlds.BindHostAccessRegistry(997, ledger), "rollback directory");
    Success(worlds.InstallStaticModuleBinding(owner), "rollback owner");
    RuntimeChangeCoordinator changes(modules, worlds, scheduler);
    auto storage = std::make_shared<std::array<std::uint64_t, 4>>();
    const std::array<AccessRange, 1> ranges{{{0, sizeof(*storage)}}};
    NativeAccessBacking descriptor{owner, MakeStaticAsyncScopeIdentity(owner), storage->data(), sizeof(*storage),
        alignof(std::uint64_t), 1, ranges, pin, storage,
        [](const void*, const AccessConsumer&, std::uint32_t) -> std::uint32_t { return 1; }};
    auto backing = worlds.Accesses()->RegisterNative(descriptor); Success(backing, "rollback native backing");
    auto state = std::make_shared<ResourceAdmissionState>();
    state->Directory = worlds.Accesses(); state->Host = api; state->Owner = owner;
    state->Pin = std::move(pin); state->NativeType = nativeType; state->Native = backing.Value();
    auto peer = std::make_shared<ResourceAdmissionState>(*state);
    SchedulerSystemHost host("Resource.Admission", owner), peerHost("Resource.Admission.Peer", owner);
    Success(host.Connect(worlds.GetStaticSystemHost()), "rollback host");
    Success(peerHost.Connect(worlds.GetStaticSystemHost()), "rollback peer host");
    auto update = host.BeginUpdate();
    Success(update.Bind<ResourceAdmissionCommand>({.Name = "Resource.Admission"}, ResourceAdmissionCommand{state}), "rollback registration");
    Success(update.Commit(), "rollback update");
    auto peerUpdate = peerHost.BeginUpdate();
    Success(peerUpdate.Bind<ResourceAdmissionCommand>({.Name = "Resource.Admission.Peer"}, ResourceAdmissionCommand{peer, true}), "rollback peer registration");
    Success(peerUpdate.Commit(), "rollback peer update");
    HostBuildContext build; const std::array providers{owner};
    Success(build.SetCapabilityProviderScope(providers), "rollback closure");
    auto package = worlds.GetStaticSystemHost().BuildPlanChild(host, build); Success(package, "rollback Bind");
    auto peerPackage = worlds.GetStaticSystemHost().BuildPlanChild(peerHost, build); Success(peerPackage, "rollback peer Bind");
    auto compiled = executor.Compile(package.Value(), AmbiguousAccessPolicy::Reject); Success(compiled, "rollback compile");
    auto peerCompiled = executor.Compile(peerPackage.Value(), AmbiguousAccessPolicy::Reject); Success(peerCompiled, "rollback peer compile");
    const auto& entries = package.Value().HostAccessGrants().front()->Entries();
    Require(entries.size() == 3 && entries[0].AcquireNativeUse && entries[1].AdmitGuard && entries[2].AdmitGuard,
        "rollback must use original native then two independent Resource routes");
    ResourceAdmissionRefusal refusal{&entries[0]};
    std::array<Handle<fake_data::Mesh>, 2> handles;
    std::array<Revision, 2> revisions;
    std::array<bool, 2> detached;
    for (std::size_t i = 0; i < handles.size(); ++i) {
        auto identity = state->Scopes[i]->Resolve(state->Acquisitions[i]); Success(identity, "rollback source identity");
        handles[i] = {identity.Value().Resource.Index, identity.Value().Resource.Generation};
        auto layout = resources.CaptureLayoutProof(handles[i]); Success(layout, "rollback original layout");
        refusal.Layouts[i] = layout.Value().Lifetime;
        auto instance = resources.InspectInstance(handles[i]); Success(instance, "rollback original instance");
        revisions[i] = instance.Value().ContentRevision;
        // Independent loads begin detached; admission must preserve that fact,
        // not manufacture a false source-attached baseline for this fixture.
        detached[i] = instance.Value().SourceDetached;
        Require(refusal.Layouts[i]->Claims.load() == 0, "rollback baseline layout already occupied");
    }
    Require(handles[0] != handles[1] && refusal.Layouts[0] != refusal.Layouts[1], "rollback resources must be independent");
    const auto accounting = [&] {
        const auto manager = resources.DiagnosticSnapshot();
        const auto budget = ledger->Snapshot();
        const auto& resource = budget.Subsystems[BudgetSubsystemIndex(BudgetSubsystem::Resource)];
        const auto& graph = budget.Subsystems[BudgetSubsystemIndex(BudgetSubsystem::Graph)];
        return std::array<std::uint64_t, 7>{manager.ActiveHostCalls, manager.ActivePayloadLeases,
            manager.GlobalMetadataAllocatorBytes, resource.ChargedBytes, resource.ReservedBytes,
            graph.ChargedBytes, graph.ReservedBytes};
    };
    const auto baseline = accounting();
    ResourceAdmissionRefusal::Active = &refusal;
    budget_ledger_test::SetAdmissionHook(&ResourceAdmissionRefusal::Admit);
    auto failed = executor.Execute(compiled.Value(), {});
    budget_ledger_test::SetAdmissionHook(nullptr); ResourceAdmissionRefusal::Active = nullptr;
    Require(refusal.Allocations == 2 && refusal.NativeHeld && refusal.FirstAdmitted,
        "failure did not occur after real native and first Resource admission");
    Require(failed.Failed == 1 && state->Runs == 0 && !failed.Issues.empty() &&
        failed.Issues.front().Result.Code() == "resource.access_allocation_failed", "admission failure did not propagate before Invoke");
    Require(accounting() == baseline, "failed admission leaked provider call, original metadata or Resource/Graph budget");
    for (std::size_t i = 0; i < handles.size(); ++i) {
        auto instance = resources.InspectInstance(handles[i]); Success(instance, "rollback instance after failure");
        Require(refusal.Layouts[i]->Claims.load() == 0 && instance.Value().ContentRevision == revisions[i] &&
            instance.Value().SourceDetached == detached[i], "failed admission leaked layout or changed content/source");
    }
    auto peerRun = executor.Execute(peerCompiled.Value(), {});
    Require(peerRun.Failed == 0 && peer->Runs == 1, "another graph could not immediately acquire original native write root");
    auto retry = executor.Execute(compiled.Value(), {});
    Require(retry.Failed == 0 && state->Runs == 1 && state->Binds == 1 && accounting() == baseline,
        "same graph could not retry after reversible refusal or failed to return owners");
    for (std::size_t i = 0; i < handles.size(); ++i) {
        auto instance = resources.InspectInstance(handles[i]); Success(instance, "rollback instance after retry");
        Require(refusal.Layouts[i]->Claims.load() == 0 && instance.Value().ContentRevision == revisions[i] &&
            instance.Value().SourceDetached == detached[i], "admission-only retry changed content/source or retained layout");
    }
    Success(worlds.Accesses()->Release(owner, backing.Value()), "rollback backing token release");
    // Original compiled claim, with two independent Resource owners. Reject the
    // next original metadata allocation only AFTER the first occupation commits.
    const auto set = package.Value().HostAccessGrants().front();
    auto invocation = HostNativeCommandInvocation::Create(set); Success(invocation, "multiowner delegated claim");
    Success(invocation.Value()->Claim(set->Command(), set->Owner(), set->Scope(), 991, 992, 993, 1), "multiowner claim admission");
    auto claim = invocation.Value()->ClaimOwner();
    Require(claim->AdmissionRoutes().size() == 1, "same Resource provider was not deduplicated at compilation");
    const std::array<HostNativeGrantUse, 2> uses{{{entries[1].Grant, CommandAccessMode::Write}, {entries[2].Grant, CommandAccessMode::Write}}};
    const auto delegatedBaseline = accounting();
    const std::vector<HostNativeGrantUse> excessive(65, uses[0]);
    Require(!claim->PrepareGuardUses(excessive) && accounting() == delegatedBaseline,
        "oversized Resource delegation allocated before capacity rejection");
    ResourceOccupationsPublished = 0;
    resource_manager_test::SetPayloadLeaseHook([](resource_manager_test::PayloadLeasePhase phase) noexcept {
        if (phase == resource_manager_test::PayloadLeasePhase::OccupationInserted) ++ResourceOccupationsPublished;
    });
    budget_ledger_test::SetAdmissionHook([](BudgetSubsystem subsystem) noexcept {
        return subsystem != BudgetSubsystem::Resource || ResourceOccupationsPublished == 0;
    });
    auto rejected = claim->PrepareGuardUses(uses);
    budget_ledger_test::SetAdmissionHook(nullptr); resource_manager_test::SetPayloadLeaseHook(nullptr);
    Require(!rejected && ResourceOccupationsPublished == 1 && accounting() == delegatedBaseline &&
        resources.DiagnosticSnapshot().ActivePayloadOccupations == 0, "partial Resource occupation preparation did not roll back");
    auto prepared = claim->PrepareGuardUses(uses); Success(prepared, "multiowner occupation retry");
    Require(resources.DiagnosticSnapshot().ActivePayloadOccupations == 2, "multiowner retry lost original occupations");
    prepared.Value()->Close(); prepared.Value().reset();
    Require(accounting() == delegatedBaseline, "multiowner occupation retry did not refund owners/budget");
    for (std::size_t i = 0; i < handles.size(); ++i) {
        const auto instance = resources.InspectInstance(handles[i]); Success(instance, "multiowner instance");
        Require(instance.Value().ContentRevision == revisions[i] && instance.Value().SourceDetached == detached[i],
            "occupation-only multiowner transaction changed resource data");
    }
    if (drain) {
        AsyncTaskGroupRuntime arena(98012);
        AsyncTaskGroupRequest request;
        request.Owner = owner; request.World = set->Scope(); request.ParentCommand = set->Command();
        request.CodeLifetime = package.Value().Nodes.front().Command.Instance;
        request.ExecutionSet = 991; request.PlanGeneration = 992; request.Partition = 993; request.OriginEpoch = 1;
        auto& grant = request.Grant;
        grant.Scope = set->Scope(); grant.GrantedFeatures = AsyncHostFeatureBit(AsyncHostFeature::TaskGroup);
        grant.QueueDepth = 1; grant.MaxAdmittedTasks = 8; grant.MaxExecutingTasks = 1; grant.MaxNestedDepth = 4;
        grant.WorkBudgetBytes = 16384; grant.ResultBudgetBytes = 1024; grant.PackageRevision = 1;
        grant.PolicyRevision = AsyncHostPolicyRevision; grant.DeclarationHash = 11; grant.ManifestFingerprint = 12;
        grant.PlanInputFingerprint = 13; TestAttachHostSelection(grant);
        grant.PlanFingerprint = ComputeAsyncRuntimePlanFingerprint(owner, grant);
        request.CommandInvocation = claim->Identity(); request.StructuredPayloads = true;
        request.NativeClaim = claim; request.NativeAccess.assign(uses.begin(), uses.end());
        if (!AdmissionFacilityProbe.empty()) {
            // Reuse the actual compiled/deduplicated Resource route. Inject
            // only after all prior reversible admission tests have completed.
            AdmissionFacilityMutex = claim->AdmissionRoutes().front().Mutex;
            AdmissionFacilityCalls = 0;
            const auto fail = [](const HostAdmissionRoute& route) {
                Require(route.IsValid() && route.Mutex == AdmissionFacilityMutex,
                    "facility target is not the original minted Resource route");
                ++AdmissionFacilityCalls;
                throw std::system_error(std::make_error_code(std::errc::io_error), "test original Host admission mutex failure");
            };
            if (AdmissionFacilityProbe == "create") {
                host_admission_test::SetLockHook(fail);
                auto result = arena.BeginTaskGroup(request);
                host_admission_test::SetLockHook(nullptr);
                std::cout << "admission facility create accepted=" << bool(result) << " code="
                    << (result ? std::string_view{} : result.GetError().Code())
                    << " original_route_locks=" << AdmissionFacilityCalls << std::endl;
            } else {
                Require(AdmissionFacilityProbe == "submit", "unknown admission facility route");
                auto group = arena.BeginTaskGroup(request); Success(group, "facility Submit original group");
                auto payload = std::make_unique<int>(1);
                AsyncTaskRequest task; task.NativeAccess.assign(uses.begin(), uses.end());
                task.Payload = {payload.get(), [](void* p) { delete static_cast<int*>(p); }, sizeof(int)};
                task.OwnedInvoke = [](void*, const AsyncTaskContext&) noexcept { return AsyncTaskOutcome::Succeeded; };
                host_admission_test::SetLockHook(fail);
                auto result = arena.Submit(group.Value(), task);
                host_admission_test::SetLockHook(nullptr);
                if (result) payload.release();
                std::cout << "admission facility submit accepted=" << bool(result) << " code="
                    << (result ? std::string_view{} : result.GetError().Code())
                    << " original_route_locks=" << AdmissionFacilityCalls << std::endl;
            }
            Require(AdmissionFacilityCalls == 1, "facility probe missed or duplicated original route acquisition");
            // Facility probes are separate processes. A normal return here is
            // evidence of the old downgrade; do not claim ordinary cleanup.
            std::_Exit(42);
        }
        struct Interleave {
            std::atomic<unsigned> Occupations{0}; std::atomic<bool> Closed{false}, TimedOut{false};
        } interleave;
        static Interleave* active = nullptr; active = &interleave;
        resource_manager_test::SetPayloadLeaseHook([](resource_manager_test::PayloadLeasePhase phase) noexcept {
            if (phase != resource_manager_test::PayloadLeasePhase::OccupationInserted || ++active->Occupations != 2) return;
            const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            while (!active->Closed && std::chrono::steady_clock::now() < until) std::this_thread::yield();
            if (!active->Closed) active->TimedOut = true;
        });
        struct Clear { ~Clear() { resource_manager_test::SetPayloadLeaseHook(nullptr); active = nullptr; } } clear;
        std::exception_ptr failure;
        const auto before = accounting(); const auto snapshot = arena.Snapshot();
        std::jthread closer([&] {
            try {
                const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
                while (interleave.Occupations != 2 && std::chrono::steady_clock::now() < until) std::this_thread::yield();
                Require(interleave.Occupations == 2, "Begin did not prepare both original occupations");
                auto result = resources.PrepareHostShutdown(std::chrono::steady_clock::now());
                Require(!result && result.GetError().Code() == "resource.host_shutdown_blocked", "Begin preparation did not block Host retirement");
            } catch (...) { failure = std::current_exception(); }
            interleave.Closed = true;
        });
        const auto refused = arena.BeginTaskGroup(request); closer.join();
        if (failure) std::rethrow_exception(failure);
        Require(!interleave.TimedOut && !refused && refused.GetError().Code() == "access.invocation_closed",
            "Host close between preparation and publication failed to reject Begin");
        const auto after = arena.Snapshot();
        Require(after.Groups.empty() && after.Revision == snapshot.Revision && after.BudgetBytes == 0 &&
            after.CleanupShellReservations == 0 && after.PhysicalShells == 0 && accounting() == before &&
            resources.DiagnosticSnapshot().ActivePayloadOccupations == 0, "Begin close rejection leaked capacity, occupation or budget");
        invocation.Value()->Finish();
        const auto peerAfter = executor.Execute(peerCompiled.Value(), {});
        Require(peerAfter.Failed == 0 && peer->Runs == 2,
            "unpublished Begin retained a physical use after Command Finish");
        std::cout << "Begin prepared occupations -> Host Draining -> rejection: budgets/capacity/physical root returned\n";
    } else invocation.Value()->Finish();
}

// Trusted descriptors below reach CAbiPersistentCommand::Bind. Unlike the
// internal bridge fixtures above, only public tables are used by the callback;
// the production adapter owns lazy scope creation, final Prepare and rollback.
struct IncrementalCCommand {
    const void* NativeType = nullptr;
    unsigned Shape = 0, Binds = 0, Runs = 0, Destroys = 0;
    TyeAbiGenerationOwner Owner{};
    TyePlanCommandV2 Command{}; TyePlanHostV1 PlanHost{};
    TyeAccessGrant Grant{};
    TyeAccessBindV1 SavedBind{};
    TyeResourceBindingHostV1 SavedComplete{};
    TyeAbiHandle Existing{};
    TyeAbiOpaqueHandle AliasAcquisition{};
    TyeAccessGrant AliasGrant{};
    std::uint64_t ResourceProvider = 0;
    std::string Failure;
    template<class T> static bool Query(const TyeAbiHostExtensionQueryApi& query,
        std::uint64_t id, std::uint64_t hash, T& table, TyeAbiModuleError* error) {
        TyeAbiHostExtensionRequest request{};
        request.StructSize = sizeof(request); request.MinimumVersion = 1;
        request.MinimumStructSize = sizeof(table); request.Scope = query.Scope;
        request.InterfaceId = id; request.ContractHash = hash;
        return query.QueryExtension(query.Context, &request, &table, sizeof(table), error) != 0;
    }
    bool Bind(const TyeAbiCommandBindHostApi& host, TyeAbiModuleError* error) {
        ++Binds;
        if (Shape >= 5) {
            if (!Query(host.Extensions, TYE_RESOURCE_BINDING_INTERFACE_ID, TYE_RESOURCE_BINDING_CONTRACT_HASH, SavedComplete, error)) return false;
            struct Prefix { TyeHostTableHeaderV1 Header; std::uint64_t Canary; } prefix{};
            prefix.Canary = UINT64_C(0x123456789abcdef0);
            TyeAbiHostExtensionRequest query{};
            query.StructSize = sizeof(query); query.MinimumVersion = 1;
            query.MinimumStructSize = sizeof(prefix.Header); query.Scope = TYE_ABI_HOST_SCOPE_COMMAND_BIND;
            query.InterfaceId = TYE_RESOURCE_BINDING_INTERFACE_ID; query.ContractHash = TYE_RESOURCE_BINDING_CONTRACT_HASH;
            if (!host.Extensions.QueryExtension(host.Extensions.Context, &query, &prefix, sizeof(prefix.Header), error) ||
                prefix.Canary != UINT64_C(0x123456789abcdef0) || prefix.Header.StructSize != sizeof(SavedComplete)) return false;
            const auto savedPrefix = prefix;
            ++query.ContractHash;
            if (host.Extensions.QueryExtension(host.Extensions.Context, &query, &prefix, sizeof(prefix.Header), error) ||
                std::memcmp(&prefix, &savedPrefix, sizeof(prefix))) return false;
            TyeResourceBindingRequestV1 request{};
            request.StructSize = sizeof(request); request.Provider = ResourceProvider;
            request.StableType = StableTypeIdOf<fake_data::Mesh>(); request.Resource = Existing;
            request.VersionPolicy = TYE_RESOURCE_VERSION_CAPTURE;
            request.Representation = Shape == 5 ? TYE_ACCESS_REPRESENTATION_STABLE_VIEW : TYE_ACCESS_REPRESENTATION_NATIVE;
            request.Mode = Shape == 7 ? TYE_ABI_ACCESS_WRITE : TYE_ABI_ACCESS_READ;
            if (Shape == 5) request.ViewKey = {TEST_MESH_VIEW_ID, TEST_MESH_VIEW_HASH, 1, 0};
            else { request.NativeType = NativeType; request.PayloadSize = sizeof(fake_data::Mesh); request.PayloadAlignment = alignof(fake_data::Mesh); }
            if (!SavedComplete.Declare(SavedComplete.Header.Context, &request, &Grant, error)) return false;
            const auto saved = Grant;
            for (unsigned fault = 0; fault != 10; ++fault) {
                auto bad = request;
                switch (fault) {
                    case 0: ++bad.Provider; break;
                    case 1: ++bad.StableType; break;
                    case 2: ++bad.Resource.Generation; break;
                    case 3: bad.Mode = TYE_ACCESS_STRUCTURE_WRITE; break;
                    case 4: bad.Representation = TYE_ACCESS_REPRESENTATION_INHERIT; break;
                    case 5: bad.VersionPolicy = 99; break;
                    case 6: bad.ExpectedPayloadRevision = 1; break;
                    case 7: bad.VersionPolicy = TYE_RESOURCE_VERSION_REQUIRE_EXACT; break;
                    case 8: if (Shape == 5) ++bad.ViewKey.LayoutHash; else bad.NativeType = this; break;
                    case 9: if (Shape == 5) bad.Mode = TYE_ABI_ACCESS_WRITE; else bad.ViewKey.Version = 1; break;
                }
                if (SavedComplete.Declare(SavedComplete.Header.Context, &bad, &Grant, error) ||
                    std::memcmp(&saved, &Grant, sizeof(Grant))) return false;
            }
            TyeAccessGrant second{};
            // Same canonical resource/layout must support two successful
            // declarations despite intervening failures, without reloading it.
            return SavedComplete.Declare(SavedComplete.Header.Context, &request, &second, error) != 0;
        }
        TyeAbiResourceLoadHostV1 loads{}; TyeAbiResourceNativeHostV1 native{};
        TyeAbiResourceViewHostV1 views{};
        if (!Query(host.Extensions, TYE_ABI_RESOURCE_LOAD_INTERFACE_ID, TYE_ABI_RESOURCE_LOAD_CONTRACT_HASH, loads, error) ||
            !Query(host.Extensions, TYE_ABI_RESOURCE_NATIVE_ID, TYE_ABI_RESOURCE_NATIVE_HASH, native, error) ||
            !Query(host.Extensions, TYE_ABI_RESOURCE_VIEW_ID, TYE_ABI_RESOURCE_VIEW_HASH, views, error) ||
            !Query(host.Extensions, TYE_ACCESS_BIND_INTERFACE_ID, TYE_ACCESS_BIND_CONTRACT_HASH, SavedBind, error)) return false;
        TyeAbiResourceLoadRequestV1 load{}; load.StructSize = sizeof(load);
        load.StableType = StableTypeIdOf<fake_data::Mesh>(); load.Policy = TYE_ABI_RESOURCE_LOAD_INDEPENDENT;
        if (Shape == 0) load.Policy = TYE_ABI_RESOURCE_LOAD_SHARED_READ_ONLY;
        load.Address = {"shared.fbx", 10};
        TyeAbiOpaqueHandle a{}, b{};
        if (!loads.Declare(loads.Context, &load, &a, error)) return false;
        if (Shape == 0) AliasAcquisition = a;
        TyeAbiResourceNativeRequestV1 n{}; n.StructSize = sizeof(n); n.Acquisition = a;
        n.StableType = load.StableType; n.NativeType = NativeType; n.PayloadSize = sizeof(fake_data::Mesh);
        n.PayloadAlignment = alignof(fake_data::Mesh); n.Access = Shape == 1 ? TYE_ABI_ACCESS_WRITE : TYE_ABI_ACCESS_READ;
        TyeAbiResourceViewRequestV1 v{}; v.StructSize = sizeof(v); v.Acquisition = a;
        v.StableType = load.StableType; v.Access = TYE_ABI_ACCESS_READ;
        v.Key = {TEST_MESH_VIEW_ID, TEST_MESH_VIEW_HASH, 1, 0};
        const bool explicitView = Shape == 3;
        if (!(explicitView ? views.Declare(views.Context, &v, error) : native.Declare(native.Context, &n, error))) return false;
        TyeResourceGrantSourceV1 source{}; source.StructSize = sizeof(source);
        source.Kind = TYE_ACCESS_SOURCE_LOAD; source.Token.Acquisition = a;
        TyeBacking backing{};
        if (!SavedBind.FromResource(SavedBind.Header.Context, &source, &backing, error)) return false;
        // Shape 1: declarations added after source export must already be seen
        // by Bind. Shape 2: the same ambiguity arises only at final Prepare.
        if (Shape == 1 && !views.Declare(views.Context, &v, error)) return false;
        TyeAccessRequestV1 request{}; request.StructSize = sizeof(request); request.Backing = backing;
        request.Mode = Shape == 1 ? TYE_ABI_ACCESS_WRITE : TYE_ABI_ACCESS_READ;
        request.Representation = Shape == 1 || Shape == 2 ? TYE_ACCESS_REPRESENTATION_INHERIT :
            explicitView ? TYE_ACCESS_REPRESENTATION_STABLE_VIEW : TYE_ACCESS_REPRESENTATION_NATIVE;
        if (explicitView) request.ViewKey = v.Key;
        if (!SavedBind.Bind(SavedBind.Header.Context, &request, &Grant, error)) return false;
        if (Shape == 0) {
            TyeResourceBindingHostV1 completeHost{};
            if (!Query(host.Extensions, TYE_RESOURCE_BINDING_INTERFACE_ID, TYE_RESOURCE_BINDING_CONTRACT_HASH, completeHost, error)) return false;
            TyeResourceBindingRequestV1 complete{}; complete.StructSize = sizeof(complete);
            complete.Provider = ResourceProvider; complete.Resource = Existing;
            complete.StableType = load.StableType; complete.Mode = TYE_ABI_ACCESS_READ;
            complete.Representation = TYE_ACCESS_REPRESENTATION_NATIVE; complete.VersionPolicy = TYE_RESOURCE_VERSION_CAPTURE;
            complete.NativeType = NativeType; complete.PayloadSize = n.PayloadSize; complete.PayloadAlignment = n.PayloadAlignment;
            if (!completeHost.Declare(completeHost.Header.Context, &complete, &AliasGrant, error)) return false;
        }
        if (Shape != 1 && !(explicitView ? native.Declare(native.Context, &n, error) : views.Declare(views.Context, &v, error))) return false;
        // The public export must not have sealed the scope: B remains legal.
        if (Shape == 4) load.Address = {"incremental-missing.fbx", 23};
        return loads.Declare(loads.Context, &load, &b, error) &&
            loads.DeclareAccess(loads.Context, b, TYE_ABI_ACCESS_READ, error);
    }
    ModuleDescriptorSnapshot Descriptor(TypeId type) {
        Command = {}; Command.StructSize = sizeof(Command); Command.DescriptorVersion = TYE_PLAN_COMMAND_VERSION;
        Command.ContractHash = TYE_PLAN_COMMAND_HASH; Command.Identity = {type, 0, 1};
        Command.Name = {"Incremental", 11}; Command.Context = this;
        Command.Bind = [](void* p, const TyeAbiCommandBindHostApi* host, TyeAbiModuleError* error) -> std::uint32_t {
            return static_cast<IncrementalCCommand*>(p)->Bind(*host, error);
        };
        Command.Run = [](void* p, const TyeAbiCommandRunHostApi* host) -> TyeAbiCommandResult {
            auto& self = *static_cast<IncrementalCCommand*>(p);
            TyeAbiCommandResult result{}; result.StructSize = sizeof(result); result.Status = TYE_ABI_COMMAND_SUCCESS;
            TyeAccessRunV1 access{}; TyeAbiModuleError error{};
            bool ok = Query(host->Extensions, TYE_ACCESS_RUN_INTERFACE_ID, TYE_ACCESS_RUN_CONTRACT_HASH, access, &error);
            if (ok && self.Shape == 0) {
                TyeAbiResourceLoadHostV1 loads{};
                TyeAbiResourceLoadResultV1 resolved{}; resolved.StructSize = sizeof(resolved);
                TyeBatchViewV1 alias{}; alias.StructSize = sizeof(alias);
                ok = Query(host->Extensions, TYE_ABI_RESOURCE_LOAD_INTERFACE_ID, TYE_ABI_RESOURCE_LOAD_CONTRACT_HASH, loads, &error) &&
                    loads.Resolve(loads.Context, self.AliasAcquisition, &resolved, &error) &&
                    resolved.Resource.Index == self.Existing.Index && resolved.Resource.Generation == self.Existing.Generation &&
                    access.Borrow(access.Header.Context, self.AliasGrant, &alias, &error) &&
                    alias.ReadData && !alias.WriteData && alias.ByteExtent == sizeof(fake_data::Mesh) &&
                    access.ReleaseBorrow(access.Header.Context, alias.Borrow, &error);
            }
            if (ok && (self.Shape == 3 || self.Shape == 5)) {
                TyeAbiResourceViewV1 view{}; view.StructSize = sizeof(view);
                ok = access.BorrowView(access.Header.Context, self.Grant, &view, &error) &&
                    access.ReleaseView(access.Header.Context, view.Token, &error);
            } else if (ok) {
                TyeBatchViewV1 view{}; view.StructSize = sizeof(view);
                ok = access.Borrow(access.Header.Context, self.Grant, &view, &error) &&
                    view.ReadData && (bool(view.WriteData) == (self.Shape == 7)) && view.ByteExtent == sizeof(fake_data::Mesh);
                if (ok) {
                    TyeResourceBorrowQueryHostV1 query{};
                    TyeResourceBorrowViewV1 metadata{}; metadata.StructSize = sizeof(metadata);
                    TyeAbiHostExtensionRequest prefix{}; prefix.StructSize = sizeof(prefix);
                    prefix.MinimumVersion = TYE_RESOURCE_BORROW_QUERY_VERSION;
                    prefix.InterfaceId = TYE_RESOURCE_BORROW_QUERY_INTERFACE_ID;
                    prefix.ContractHash = TYE_RESOURCE_BORROW_QUERY_CONTRACT_HASH;
                    prefix.Scope = TYE_ABI_HOST_SCOPE_COMMAND_RUN;
                    for (const auto size : {40u, 48u}) {
                        std::array<unsigned char, 56> bytes; bytes.fill(0x6d);
                        prefix.MinimumStructSize = size;
                        Require(host->Extensions.QueryExtension(host->Extensions.Context, &prefix, bytes.data(), size, &error),
                            "Resource Query complete prefix rejected");
                        Require(std::all_of(bytes.begin() + size, bytes.end(), [](auto value) { return value == 0x6d; }),
                            "Resource Query prefix overwrote canary");
                    }
                    for (unsigned fault = 0; fault != 4; ++fault) {
                        auto bad = prefix;
                        if (fault == 0) bad.MinimumStructSize = 41;
                        if (fault == 1) ++bad.MinimumVersion;
                        if (fault == 2) ++bad.ContractHash;
                        if (fault == 3) bad.Scope = TYE_ABI_HOST_SCOPE_TASK_RUN;
                        const auto unchanged = query;
                        Require(!host->Extensions.QueryExtension(host->Extensions.Context, &bad, &query, sizeof(query), &error) &&
                            std::memcmp(&query, &unchanged, sizeof(query)) == 0, "Resource Query rejected prefix changed output");
                    }
                    ok = Query(host->Extensions, TYE_RESOURCE_BORROW_QUERY_INTERFACE_ID, TYE_RESOURCE_BORROW_QUERY_CONTRACT_HASH, query, &error) &&
                        query.Query(query.Header.Context, view.Borrow, &metadata, &error) &&
                        metadata.ReadData == view.ReadData && metadata.WriteData == view.WriteData &&
                        metadata.ByteExtent == view.ByteExtent && metadata.PayloadRevision != 0 &&
                        metadata.StableType == StableTypeIdOf<fake_data::Mesh>() &&
                        metadata.PayloadAlignment == alignof(fake_data::Mesh);
                    const auto captured = metadata;
                    const bool released = access.ReleaseBorrow(access.Header.Context, view.Borrow, &error);
                    ok = ok && released && !query.Query(query.Header.Context, view.Borrow, &metadata, &error) &&
                        std::memcmp(&captured, &metadata, sizeof(metadata)) == 0;
                }
            }
            if (ok) ++self.Runs;
            else { self.Failure = error.Code; result.Status = TYE_ABI_COMMAND_FAILURE;
                result.Code = {"test.incremental_run", 20}; result.Message = {"Public borrow failed", 20}; }
            return result;
        };
        ControlDescriptorSnapshot control; control.Type = type; control.Name = "IncrementalC";
        control.Scope = abi::ObjectScope::World; control.Size = sizeof(std::uint64_t); control.Alignment = alignof(std::uint64_t);
        auto& c = control.CAbiLifecycle; c.StructSize = sizeof(c); c.InterfaceVersion = 2;
        c.ContractHash = TYE_OBJECT_LIFECYCLE_V2_HASH; c.Context = this;
        c.Construct = [](void* p, void*, std::uint64_t, const TyeAbiObjectHostContext* host, TyeAbiModuleError*) -> std::uint32_t {
            static_cast<IncrementalCCommand*>(p)->Owner = host->Owner; return 1;
        };
        c.Destroy = [](void* p, void*) { ++static_cast<IncrementalCCommand*>(p)->Destroys; };
        c.Bind = [](void*, void*, const TyeAbiObjectHostContext*, TyeAbiModuleError*) -> std::uint32_t { return 1; };
        c.Capture = [](void*, const void*, TyeAbiStateWriter*, TyeAbiModuleError*) -> std::uint32_t { return 1; };
        c.Restore = [](void*, void*, const TyeAbiStateReader*, TyeAbiModuleError*) -> std::uint32_t { return 1; };
        c.PrepareQuiesce = [](void*, void*, const TyeAbiObjectQuiesceContext*, TyeAbiModuleError*) -> std::uint32_t { return 1; };
        c.AbortQuiesce = c.CommitQuiesce = [](void*, void*, TyeAbiOpaqueHandle, TyeAbiModuleError*) -> std::uint32_t { return 1; };
        control.Plan.Role = TYE_PLAN_ROLE_PLAN; control.Plan.Kind = TYE_PLAN_OBJECT_CONTROL; control.Plan.ObjectId = type;
        control.Plan.Budget = std::make_shared<ModulePlanBudgetState>();
        control.Plan.Budget->Ledger = test::ExplicitResourceBudget();
        control.Plan.Budget->Policy = test::ExplicitResourceBudget()->Config();
        control.Plan.Protocol.Header = {sizeof(TyeObjectPlanProtocolV1), 1, TYE_MODULE_PLAN_ID,
            TYE_MODULE_PLAN_HASH, TYE_ABI_HOST_SCOPE_OBJECT, TYE_PROTOCOL_LIFETIME_GENERATION, this};
        control.Plan.Protocol.GetSource = [](void* p, std::uint32_t kind, std::uint64_t, void* object,
            const TyeAbiHostExtensionRequest* request, void* output, std::uint32_t bytes, TyeAbiModuleError*) -> std::uint32_t {
            if (!object || kind != TYE_PLAN_OBJECT_CONTROL || !TyeValidatePlanSourceRequestV1(request, output, bytes)) return 0;
            auto* api = static_cast<TyeObjectPlanSourceV1*>(output);
            *api = {}; api->Header = {sizeof(*api), 1, TYE_MODULE_PLAN_SOURCE_ID, TYE_MODULE_PLAN_SOURCE_HASH,
                TYE_ABI_HOST_SCOPE_OBJECT, TYE_PROTOCOL_LIFETIME_OBJECT, p};
            api->Snapshot = [](void* p, std::uint32_t version, std::uint64_t hash, TyePlanViewV1* plan,
                std::uint32_t capacity, TyeAbiModuleError*) -> std::uint32_t {
                if (!plan || version != 1 || hash != TYE_PLAN_VIEW_HASH || capacity < sizeof(*plan)) return 0;
                auto& self = *static_cast<IncrementalCCommand*>(p); *plan = {};
                plan->StructSize = sizeof(*plan); plan->InterfaceVersion = 1;
                plan->ContractHash = TYE_PLAN_VIEW_HASH; plan->Revision = 1;
                plan->Name = {"IncrementalC", 12}; plan->Commands = &self.Command; plan->CommandCount = 1;
                self.PlanHost = {sizeof(TyePlanHostV1), 1, TYE_PLAN_HOST_HASH, self.Command.Identity.Host,
                    0, plan->Name, TYE_ABI_EXECUTION_ANY_WORKER, 0};
                plan->Hosts = &self.PlanHost; plan->HostCount = 1; return 1;
            };
            api->ReleaseSnapshot = [](void*, const TyePlanViewV1*) {}; return 1;
        };
        ModuleDescriptorSnapshot module; module.Controls.push_back(control);
        module.AsyncPresent = true;
        module.Async.PackageRevision = 1;
        module.Async.DeclarationHash = module.Async.ManifestFingerprint = module.Async.PlanInputFingerprint = 1;
        auto& grant = module.Async.Grant; grant.GrantedFeatures = TYE_ABI_ASYNC_FEATURE_ACCESS_GRANT;
        grant.MaxAdmittedTasks = grant.MaxExecutingTasks = grant.MaxNestedDepth = 1;
        grant.WorkBudgetBytes = grant.ResultBudgetBytes = 4096;
        TestAttachHostSelection(grant);
        return module;
    }
};

unsigned CheckActualIncrementalCBind(ResourceManager& resources, const abi::ResourceHostApi& host,
    ModuleGenerationOwner owner, std::shared_ptr<const void> pin, const void* nativeType) {
    EventLog events; std::array<IncrementalCCommand, 8> fixtures;
    std::vector<std::shared_ptr<void>> sourceOwners;
    auto ledger = std::shared_ptr<BudgetLedger>(test::ExplicitResourceBudget(), [](BudgetLedger*) {});
    WorldManager worlds(events); Success(worlds.BindHostAccessRegistry(990, ledger), "public incremental directory");
    Executor executor; Scheduler scheduler(executor, events);
    ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport()); RuntimeChangeCoordinator changes(modules, worlds, scheduler);
    // The loaded codec is a Static provider even when its consumer is World-local.
    auto metadata = fixtures[0].Descriptor(9900); metadata.Controls.clear();
    Success(worlds.InstallStaticModuleBinding(owner, metadata, pin), "public incremental codec provider");
    Success(scheduler.RegisterRootSystemHost(worlds.GetStaticSystemHost()), "public incremental root");
    Success(scheduler.RegisterScopeProvider(worlds.ScopeProvider()), "public incremental scopes");
    Success(worlds.BindSchedulerTopology(scheduler.TopologyCallbacks()), "public incremental topology");
    Success(scheduler.SetEpochBoundaryHandler({&worlds, [](void*) noexcept {}, [](void*) noexcept {}, {},
        [](void*) noexcept { return true; }}), "public incremental boundary");
    for (unsigned shape = 0; shape != fixtures.size(); ++shape) {
        auto& fixture = fixtures[shape]; fixture.Shape = shape; fixture.NativeType = nativeType;
        fixture.ResourceProvider = host.Leases.ProviderIdentity;
        if (shape == 0 || shape >= 5) {
            TyeAbiResourceLoadRequestV1 load{}; load.StructSize = sizeof(load);
            load.StableType = StableTypeIdOf<fake_data::Mesh>(); load.Policy = TYE_ABI_RESOURCE_LOAD_INDEPENDENT;
            if (shape == 0) load.Policy = TYE_ABI_RESOURCE_LOAD_SHARED_READ_ONLY;
            load.Address = {"shared.fbx", 10};
            auto source = resources.DeclareScopedLoad(load); Success(source, "existing handle source");
            Success(resources.PrepareScopedLoad(source.Value()), "existing handle prepare");
            auto resolved = resources.ResolveScopedLoad(source.Value()); Success(resolved, "existing handle identity");
            fixture.Existing = resolved.Value().Resource; fixture.ResourceProvider = host.Leases.ProviderIdentity;
            sourceOwners.emplace_back(nullptr, [&resources, source = source.Value()](void*) {
                static_cast<void>(resources.ReleaseScopedLoad(source));
            });
        }
        auto world = worlds.CreateWorld("Public incremental", ValidationMode::Safe, WorldModuleMode::Manual);
        Success(world, "public incremental world");
        const auto bindings = resources.DiagnosticSnapshot().ActivePayloadBindings;
        const auto active = resources.CountActive();
        const auto beforeBudget = ledger->Snapshot();
        const auto graph = static_cast<std::size_t>(BudgetSubsystem::Graph);
        {
            auto candidate = worlds.PrepareInstall(world.Value(), owner, host, fixture.Descriptor(9900 + shape), pin);
            Success(candidate, "public incremental candidate");
            auto plan = worlds.BuildCandidatePlan(candidate.Value(), ledger.get());
            if (shape == 1 || shape == 2 || shape == 4) {
                Require(!plan && fixture.Binds == 1 && !fixture.Runs, "failed public candidate acquired Run authority");
                Require((fixture.Grant.Provider != 0) == (shape != 1), "candidate failed at an unexpected grant preparation step");
                if (shape != 4) {
                    const auto diagnostics = events.Snapshot();
                    Require(plan.GetError().Code() == "system_host.command_bind_failed" &&
                        std::any_of(diagnostics.begin(), diagnostics.end(), [&](const auto& event) {
                            return event.Code == "access.representation_ambiguous" && event.Producer.World == world.Value();
                        }), "public ambiguity shape=" + std::to_string(shape) + ": " + std::string(plan.GetError().Code()) + " " + std::string(plan.GetError().Message()));
                } else Require(plan.GetError().Message().find("incremental-missing.fbx") != std::string::npos,
                    "later B failure did not reach original Resource preparation: " + std::string(plan.GetError().Message()));
                worlds.Cancel(candidate.Value());
            } else {
                Success(plan, "explicit public selection final preparation");
                Require(!fixture.Runs, "candidate preparation invoked Run");
                // This fixture commits the World owner locally. Scheduler then
                // publishes its resident plan; full Pending proof is Ledger131.
                Success(worlds.Commit(candidate.Value()), "public incremental owner commit"); worlds.Retire(candidate.Value());
            }
        }
        if (shape == 1 || shape == 2 || shape == 4) {
            resources.PumpScopedLoads();
            Require(fixture.Destroys == 1 && !worlds.HasModuleBinding(world.Value(), owner.Module) &&
                resources.DiagnosticSnapshot().ActivePayloadBindings == bindings &&
                resources.CountActive() == active &&
                ledger->Snapshot().Subsystems[graph].ChargedBytes == beforeBudget.Subsystems[graph].ChargedBytes &&
                ledger->Snapshot().Subsystems[graph].ReservedBytes == beforeBudget.Subsystems[graph].ReservedBytes,
                "failed public candidate shape=" + std::to_string(shape) + " destroys=" + std::to_string(fixture.Destroys) +
                " installed=" + std::to_string(worlds.HasModuleBinding(world.Value(), owner.Module)) +
                " bindings=" + std::to_string(resources.DiagnosticSnapshot().ActivePayloadBindings) + "/" + std::to_string(bindings) +
                " active=" + std::to_string(resources.CountActive()) + "/" + std::to_string(active) +
                " graphCharge=" + std::to_string(ledger->Snapshot().Subsystems[graph].ChargedBytes) + "/" +
                    std::to_string(beforeBudget.Subsystems[graph].ChargedBytes));
        } else {
            auto resident = worlds.BuildRuntimePlanSnapshot(); Success(resident, "public resident immutable plan");
            auto ticket = scheduler.SubmitPlan(resident.Value()); Success(ticket, "public resident compile");
            const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            while (scheduler.QueryBuild(ticket.Value()).State == ExecutionBuildState::Pending &&
                std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            Require(scheduler.QueryBuild(ticket.Value()).State == ExecutionBuildState::Ready, "public resident ready");
            Success(scheduler.QueuePublication(ticket.Value()), "public resident publication");
        }
        const auto oldRuns = fixtures[0].Runs; const auto oldGrant = fixtures[0].Grant;
        const auto oldViewRuns = fixtures[3].Runs;
        auto run = scheduler.Run(2); Success(run, "public incremental resident epochs");
        Require(!run.Value().Failed && !run.Value().CoreFatal && fixtures[0].Runs == oldRuns + 2 &&
            fixtures[0].Binds == 1 && std::memcmp(&oldGrant, &fixtures[0].Grant, sizeof(oldGrant)) == 0 && !fixtures[0].Destroys,
            "candidate altered old published grant/plan: " + fixtures[0].Failure);
        if (shape == 3) Require(fixtures[3].Runs > 0, "explicit View candidate never executed: " + fixtures[3].Failure);
        if (shape == 4) Require(fixtures[3].Runs == oldViewRuns + 2 && fixtures[3].Binds == 1,
            "failed candidate disturbed published View execution: " + fixtures[3].Failure);
        Require(resources.DiagnosticSnapshot().ActivePayloadLeases == 0, "public callback retained borrow");
        TyeAccessRequestV1 late{}; late.StructSize = sizeof(late); TyeAbiModuleError error{};
        auto unchanged = fixture.Grant;
        if (shape >= 5) {
            TyeResourceBindingRequestV1 invalid{};
            Require(fixture.Runs > 0 && !fixture.SavedComplete.Declare(fixture.SavedComplete.Header.Context, &invalid, &unchanged, &error) &&
                std::memcmp(&unchanged, &fixture.Grant, sizeof(unchanged)) == 0, "complete declaration escaped callback or never ran");
        } else Require(!fixture.SavedBind.Bind(fixture.SavedBind.Header.Context, &late, &unchanged, &error) &&
            std::memcmp(&unchanged, &fixture.Grant, sizeof(unchanged)) == 0, "public Bind escaped production callback window");
    }
    std::cout << "R1 complete Binding callbacks: shapes=8 LOAD/Handle alias identity checked in Run\n";
    return fixtures[3].Runs + fixtures[5].Runs;
}

void CheckIncrementalPreparation(ResourceManager& resources, const abi::ResourceHostApi& host,
    ModuleGenerationOwner owner, std::shared_ptr<const void> pin, const void* nativeType) {
    const auto baseline = resources.DiagnosticSnapshot().ActivePayloadBindings;
    const auto declare = [&](ResourceLoadScope& scope, const char* address) {
        TyeAbiResourceLoadRequestV1 request{};
        request.StructSize = sizeof(request); request.StableType = StableTypeIdOf<fake_data::Mesh>();
        request.Policy = TYE_ABI_RESOURCE_LOAD_INDEPENDENT;
        request.Address = {address, std::strlen(address)};
        auto token = scope.Declare(request); Success(token, "incremental acquisition");
        TyeAbiResourceNativeRequestV1 native{};
        native.StructSize = sizeof(native); native.Acquisition = token.Value(); native.StableType = request.StableType;
        native.NativeType = nativeType; native.PayloadSize = sizeof(fake_data::Mesh);
        native.PayloadAlignment = alignof(fake_data::Mesh); native.Access = TYE_ABI_ACCESS_READ;
        Success(scope.DeclareNative(native), "incremental native");
        return token.Value();
    };
    auto scope = CreateResourceLoadScope(host, owner, {996, 1, 1}, pin); Success(scope, "incremental scope");
    const auto a = declare(*scope.Value(), "shared.fbx");
    Require(!scope.Value()->CaptureAcquisitionProof(a, CommandAccessMode::Write) &&
        resources.DiagnosticSnapshot().ActivePayloadBindings == baseline,
        "undeclared export must not prepare an acquisition");
    auto first = scope.Value()->CaptureAcquisitionProof(a, CommandAccessMode::Read); Success(first, "prepare A only");
    Require(resources.DiagnosticSnapshot().ActivePayloadBindings == baseline + 1, "A binding not prepared once");
    const auto b = declare(*scope.Value(), "shared.fbx");
    TyeAbiResourceViewRequestV1 view{};
    view.StructSize = sizeof(view); view.Acquisition = a; view.StableType = StableTypeIdOf<fake_data::Mesh>();
    view.Access = TYE_ABI_ACCESS_READ; view.Key = {TEST_MESH_VIEW_ID, TEST_MESH_VIEW_HASH, 1, 0};
    Success(scope.Value()->DeclareView(view), "append View after A source export");
    auto current = scope.Value()->CaptureAcquisitionProof(a, CommandAccessMode::Read); Success(current, "prepare appended View");
    Require(first.Value()->SameVersion(*current.Value()) && current.Value()->View().ViewId == TEST_MESH_VIEW_ID &&
        resources.DiagnosticSnapshot().ActivePayloadBindings == baseline + 2, "incremental View duplicated A payload/binding");
    Success(scope.Value()->Prepare(), "final scope prepare");
    Require(resources.DiagnosticSnapshot().ActivePayloadBindings == baseline + 3 && scope.Value()->Accesses().size() == 2,
        "final prepare did not reuse A or prepare B exactly once");
    auto last = scope.Value()->CaptureAcquisitionProof(a, CommandAccessMode::Read); Success(last, "final A source");
    Require(last.Value()->SameVersion(*first.Value()) && !scope.Value()->DeclareView(view), "final seal/version changed");
    Success(scope.Value()->Prepare(), "repeat final preparation");
    ResourceLoadCancellation cancellation;
    cancellation.Attach(scope.Value());
    cancellation.Request(); cancellation.Request();
    Require(!scope.Value()->SourceLive(a, true) && !scope.Value()->Resolve(a) &&
        resources.DiagnosticSnapshot().ActivePayloadBindings == baseline + 3,
        "cancellation signal revokes admission without releasing physical bindings");
    scope.Value()->Cancel();
    Require(!scope.Value()->Resolve(a) && !scope.Value()->Resolve(b) &&
        resources.DiagnosticSnapshot().ActivePayloadBindings == baseline, "cancel did not return all incremental bindings");

    auto failed = CreateResourceLoadScope(host, owner, {996, 2, 1}, pin); Success(failed, "incremental failing scope");
    const auto good = declare(*failed.Value(), "shared.fbx");
    Success(failed.Value()->PrepareAcquisition(good), "prepare before later failure");
    const auto missing = declare(*failed.Value(), "incremental-missing.fbx");
    Require(!failed.Value()->PrepareAcquisition(missing) && !failed.Value()->Resolve(good) &&
        resources.DiagnosticSnapshot().ActivePayloadBindings == baseline,
        "single acquisition failure must cancel whole candidate and return earlier bindings");

    ResourceLoadCancellation early;
    early.Request();
    std::shared_ptr<ResourceLoadScope> lazy;
    ResourceLoadInvocation invocation{nullptr, TYE_ABI_HOST_SCOPE_COMMAND_BIND, {}, &lazy,
        host, owner, {996, 3, 1}, pin};
    invocation.Cancellation = &early;
    auto attached = EnsureResourceLoadScope(invocation); Success(attached, "cancel-before-lazy scope registration");
    TyeAbiResourceLoadRequestV1 request{}; request.StructSize = sizeof(request);
    request.StableType = StableTypeIdOf<fake_data::Mesh>(); request.Policy = TYE_ABI_RESOURCE_LOAD_INDEPENDENT;
    request.Address = {"shared.fbx", 10};
    Require(!attached.Value()->Declare(request) && !attached.Value()->Prepare(),
        "lazy declaration after cancellation must not start preparation");
}

void CheckIncrementalSelection(const abi::ResourceHostApi& host,
    ModuleGenerationOwner owner, std::shared_ptr<const void> pin, const void* nativeType) {
    auto ledger = std::shared_ptr<BudgetLedger>(test::ExplicitResourceBudget(), [](BudgetLedger*) {});
    auto directory = AccessRegistry::Create(995, ledger, 16); Success(directory, "incremental selection directory");
    const auto identity = AsyncScopeIdentity::Static(995, 1);
    std::shared_ptr<const AccessRegistry::Grant> previous;
    for (unsigned shape : {1u, 0u, 2u, 3u}) {
        const LogicalCommandId command{995, shape + 1, 1};
        auto scope = CreateResourceLoadScope(host, owner, command, pin); Success(scope, "incremental selection scope");
        TyeAbiResourceLoadRequestV1 request{};
        request.StructSize = sizeof(request); request.StableType = StableTypeIdOf<fake_data::Mesh>();
        request.Policy = TYE_ABI_RESOURCE_LOAD_INDEPENDENT; request.Address = {"shared.fbx", 10};
        auto token = scope.Value()->Declare(request); Success(token, "selection acquisition");
        TyeAbiResourceNativeRequestV1 native{};
        native.StructSize = sizeof(native); native.Acquisition = token.Value(); native.StableType = request.StableType;
        native.NativeType = nativeType; native.PayloadSize = sizeof(fake_data::Mesh);
        native.PayloadAlignment = alignof(fake_data::Mesh); native.Access = TYE_ABI_ACCESS_READ;
        Success(scope.Value()->DeclareNative(native), "selection native");
        auto proof = scope.Value()->CaptureAcquisitionProof(token.Value(), CommandAccessMode::Read); Success(proof, "selection source proof");
        auto source = directory.Value()->FromResource(proof.Value(), identity); Success(source, "selection source");
        TyeAbiResourceViewRequestV1 view{};
        view.StructSize = sizeof(view); view.Acquisition = token.Value(); view.StableType = request.StableType;
        view.Access = TYE_ABI_ACCESS_READ; view.Key = {TEST_MESH_VIEW_ID, TEST_MESH_VIEW_HASH, 1, 0};
        if (shape == 2) Success(scope.Value()->DeclareView(view), "View before Bind");
        const AccessConsumer consumer{owner, identity, command, AccessMode::Read};
        auto bound = directory.Value()->BindResource(source.Value(), consumer,
            shape == 1 ? AccessRepresentation::Native : AccessRepresentation::Inherit, {}, false);
        if (shape == 2) {
            Require(!bound && bound.GetError().Code() == "access.representation_ambiguous", "Bind used stale exported declarations");
            Success(scope.Value()->Prepare(), "failed Bind left no dependency");
        } else {
            Success(bound, "incremental selection Bind");
            Require(!bound.Value()->PublicationReady(), "unsealed scope granted publication");
            if (shape == 3) bound.Value().reset();
            Success(scope.Value()->DeclareView(view), "View after Bind");
            auto prepared = scope.Value()->Prepare();
            if (shape == 0) {
                Require(!prepared && prepared.GetError().Code() == "access.representation_ambiguous" &&
                    prepared.GetError().Message().find("995/1/1") != std::string::npos &&
                    !bound.Value()->PublicationReady() && previous->PublicationReady(),
                    "late ambiguity did not reject exact candidate or affected earlier grant");
            } else {
                Success(prepared, "explicit or released inherited selection");
                if (shape == 1) {
                    Require(bound.Value()->PublicationReady() && bound.Value()->Representation() == AccessRepresentation::Native &&
                        bound.Value()->Consumer().Mode == AccessMode::Read &&
                        scope.Value()->Accesses().size() == 1 &&
                        scope.Value()->Accesses()[0].Layout == bound.Value()->Footprint()[0].Layout,
                        "explicit native or exact compiler proof changed after unrelated View");
                    previous = bound.Value();
                }
            }
        }
        Success(directory.Value()->Release(owner, source.Value()), "release provisional selection source");
    }
}

struct BindingRevisionInterleave final {
    static thread_local BindingRevisionInterleave* Current;
    std::binary_semaphore Ready{0}, ContinueWrite{0}, Released{0};
    std::atomic<bool> Opened{false}, Acquired{false}, Returned{false}, Observed{false}, TimedOut{false};
    std::jthread Writer;
    BindingRevisionInterleave(ResourceManager& resources, abi::ResourceLeaseToken binding,
        abi::ExecutionContextIdentity execution) {
        Writer = std::jthread([&, binding, execution] {
            try {
                auto write = resources.BorrowNativePayload(binding, execution);
                Acquired = static_cast<bool>(write);
                Ready.release();
                if (write) {
                    if (!ContinueWrite.try_acquire_for(std::chrono::seconds(5))) TimedOut = true;
                    Returned = static_cast<bool>(resources.ReleaseNativePayload(write.Value().Token, execution));
                }
            } catch (...) { TimedOut = true; }
            Released.release();
        });
        Current = this;
        resource_manager_test::SetPayloadLeaseHook([](resource_manager_test::PayloadLeasePhase phase) noexcept {
            auto* self = Current;
            if (!self || phase != resource_manager_test::PayloadLeasePhase::ProofRevisionValidated) return;
            self->Observed = true;
            self->Open();
            if (!self->Released.try_acquire_for(std::chrono::seconds(5))) self->TimedOut = true;
        });
    }
    void Open() noexcept { if (!Opened.exchange(true)) ContinueWrite.release(); }
    ~BindingRevisionInterleave() {
        resource_manager_test::SetPayloadLeaseHook(nullptr); Current = nullptr;
        Open();
        if (Writer.joinable()) Writer.join();
    }
};
thread_local BindingRevisionInterleave* BindingRevisionInterleave::Current = nullptr;

std::string_view ScopeFacilityRoute;
thread_local bool ScopeFacilityArmed = false;
thread_local resource_manager_test::ResourceMutex ScopeFacilityKind{};
thread_local unsigned ScopeFacilityCalls = 0, ScopeFacilityFailureAt = 1;
void FailScopeFacility(resource_manager_test::ResourceMutex kind, const void*, bool tryOnly) {
    if (ScopeFacilityArmed && kind == ScopeFacilityKind && !tryOnly && ++ScopeFacilityCalls == ScopeFacilityFailureAt)
        throw std::system_error(std::make_error_code(std::errc::io_error), "test original scope mutex failure");
}

void CheckScopeFacility(ResourceLoadScope& scope, const TyeAbiResourceLoadRequestV1& request,
    TyeAbiResourceNativeRequestV1 native, const TyeResourceBindingRequestV1& complete,
    std::uint64_t provider, abi::ResourceLeaseToken binding) {
    const auto route = ScopeFacilityRoute;
    Require(route == "source-live" || route == "binding-live" || route == "prepare-serial" ||
        route == "cancel-data" || route == "binding-serial" || route == "binding-relock" ||
        route == "binding-rollback" || route == "acquisition-prepare" || route == "capture-binding" ||
        route == "cancel-attach" || route == "cancel-request",
        "Unknown scope facility route");
    auto acquisition = scope.Declare(request); Success(acquisition, "facility original acquisition");
    native.Acquisition = acquisition.Value();
    Success(scope.DeclareNative(native), "facility original native declaration");
    using Kind = resource_manager_test::ResourceMutex;
    ResourceLoadCancellation cancellation;
    if (route == "cancel-request") cancellation.Attach(scope.shared_from_this());
    ScopeFacilityKind = route == "prepare-serial" || route == "binding-serial"
        ? Kind::BindingPreparation : route == "cancel-attach" || route == "cancel-request"
        ? Kind::LoadCancellation : Kind::LoadScope;
    ScopeFacilityCalls = 0;
    ScopeFacilityFailureAt = route == "binding-relock" || route == "binding-rollback" ||
        route == "acquisition-prepare" ? 2 : 1;
    ScopeFacilityArmed = true;
    resource_manager_test::SetResourceMutexHook(&FailScopeFacility);
    struct Restore { ~Restore() {
        resource_manager_test::SetResourceMutexHook(nullptr); ScopeFacilityArmed = false;
    } } restore;
    if (route == "cancel-attach") cancellation.Attach(scope.shared_from_this());
    else if (route == "cancel-request") cancellation.Request();
    else if (route == "source-live") static_cast<void>(scope.SourceLive(acquisition.Value(), false));
    else if (route == "binding-live") static_cast<void>(scope.BindingSourceLive(binding.Id, false));
    else if (route == "prepare-serial") static_cast<void>(scope.Prepare());
    else if (route == "cancel-data") scope.Cancel();
    else if (route == "acquisition-prepare") static_cast<void>(scope.PrepareAcquisition(acquisition.Value()));
    else if (route == "capture-binding") static_cast<void>(scope.CaptureBindingProof(provider, binding));
    else {
        static_cast<void>(scope.DeclareCompleteBinding(complete,
            [&](std::shared_ptr<const ResourceAccessProof>) -> Result<TyeAccessGrant> {
                Require(ScopeFacilityCalls == 1, "Scope relock probe did not pass the original first acquisition");
                return route == "binding-rollback"
                    ? Result<TyeAccessGrant>::Failure("test.grant_refused", "Controlled final admission refusal")
                    : Result<TyeAccessGrant>::Success({});
            }));
    }
    throw std::runtime_error("Scope facility failure returned through ordinary recovery");
}

void CheckDerivedBindingSource(ResourceManager& resources, const abi::ResourceHostApi& host,
    ModuleGenerationOwner owner, std::shared_ptr<const void> pin, const void* nativeType) {
    for (unsigned shape = 0; shape != 3; ++shape) {
        const LogicalCommandId command{994, shape + 1, 1};
        auto scope = CreateResourceLoadScope(host, owner, command, pin); Success(scope, "derived Binding scope");
        TyeAbiResourceLoadRequestV1 request{};
        request.StructSize = sizeof(request); request.StableType = StableTypeIdOf<fake_data::Mesh>();
        request.Policy = TYE_ABI_RESOURCE_LOAD_INDEPENDENT; request.Address = {"shared.fbx", 10};
        if (shape == 2) request.Policy = TYE_ABI_RESOURCE_LOAD_SHARED_READ_ONLY;
        auto source = resources.DeclareScopedLoad(request); Success(source, "derived Binding original source");
        Success(resources.PrepareScopedLoad(source.Value()), "derived Binding original prepare");
        const bool writable = shape == 1;
        TyeAbiResourceNativeRequestV1 native{};
        native.StructSize = sizeof(native); native.StableType = request.StableType; native.NativeType = nativeType;
        native.PayloadSize = sizeof(fake_data::Mesh); native.PayloadAlignment = alignof(fake_data::Mesh);
        native.Access = writable ? TYE_ABI_ACCESS_WRITE : TYE_ABI_ACCESS_READ;
        auto binding = resources.DeclareScopedNativeAccess(source.Value(), command, native, owner);
        Success(binding, "derived original Binding");
        const auto api = resources.PayloadLeaseHostApi();
        auto proof = scope.Value()->CaptureBindingProof(api.ProviderIdentity, binding.Value().Token);
        Success(proof, "derive native source");
        Require(proof.Value()->Access().Mode == (writable ? CommandAccessMode::Write : CommandAccessMode::Read) &&
            proof.Value()->HasNativeDeclaration() &&
            proof.Value()->AllowsNative(CommandAccessMode::Write) == writable &&
            !proof.Value()->AllowsView(CommandAccessMode::Read) &&
            !proof.Value()->View().ViewId, "derived source changed original representation or mode");
        auto wrong = binding.Value().Token; ++wrong.Generation;
        Require(!scope.Value()->CaptureBindingProof(api.ProviderIdentity, wrong), "derived source bypassed original generation");
        auto resolved = resources.ResolveScopedLoad(source.Value()); Success(resolved, "complete Binding handle");
        TyeResourceBindingRequestV1 complete{};
        complete.StructSize = sizeof(complete); complete.Mode = native.Access;
        complete.Provider = api.ProviderIdentity; complete.StableType = request.StableType;
        complete.Resource = resolved.Value().Resource;
        complete.Representation = TYE_ACCESS_REPRESENTATION_NATIVE;
        complete.VersionPolicy = TYE_RESOURCE_VERSION_REQUIRE_EXACT;
        complete.ExpectedPayloadRevision = resolved.Value().PayloadRevision;
        complete.ExpectedLayoutRevision = proof.Value()->Access().Layout.Revision;
        complete.NativeType = nativeType; complete.PayloadSize = native.PayloadSize;
        complete.PayloadAlignment = native.PayloadAlignment;
        const auto baseline = resources.DiagnosticSnapshot().ActivePayloadBindings;
        if (!ScopeFacilityRoute.empty()) {
            CheckScopeFacility(*scope.Value(), request, native, complete, api.ProviderIdentity, binding.Value().Token);
            throw std::runtime_error("Scope facility probe did not terminate");
        }
        if (shape == 2) {
            auto bad = complete; bad.Mode = TYE_ABI_ACCESS_WRITE;
            Require(!resources.DeclareCompleteBinding(bad, command, owner) &&
                resources.DiagnosticSnapshot().ActivePayloadBindings == baseline,
                "complete declaration upgraded shared readonly handle to Write");
        }
        for (unsigned fault = 0; fault != 3; ++fault) {
            auto bad = complete;
            if (fault == 0) ++bad.ExpectedPayloadRevision;
            if (fault == 1) ++bad.ExpectedLayoutRevision;
            auto consumer = owner;
            if (fault == 2) ++consumer.CodeGeneration;
            Require(!resources.DeclareCompleteBinding(bad, command, consumer) &&
                resources.DiagnosticSnapshot().ActivePayloadBindings == baseline,
                "exact version or actual codec owner mismatch minted a Binding");
        }
        auto exact = resources.DeclareCompleteBinding(complete, command, owner); Success(exact, "exact complete Binding");
        auto exactProof = scope.Value()->CaptureBindingProof(api.ProviderIdentity, exact.Value().Token);
        Success(exactProof, "exact complete proof");
        if (writable) {
            const abi::ExecutionContextIdentity execution{994, 1, command.Host, command.Slot, command.Generation};
            auto write = resources.BorrowNativePayload(binding.Value().Token, execution); Success(write, "interleaved ordinary write");
            Success(resources.ReleaseNativePayload(write.Value().Token, execution), "publish intervening content revision");
            Require(!scope.Value()->CaptureBindingProof(api.ProviderIdentity, exact.Value().Token),
                "proof recaptured latest content after declaration instead of rejecting interleaving");
            auto nextWrite = resources.BorrowNativePayload(binding.Value().Token,
                {994, 2, command.Host, command.Slot, command.Generation});
            Success(nextWrite, "ordinary next Epoch write must not freeze preparation content revision");
            Success(resources.ReleaseNativePayload(nextWrite.Value().Token,
                {994, 2, command.Host, command.Slot, command.Generation}), "next Epoch write release");
        }
        abi::ModuleError error{};
        Require(api.Release(api.Context, exact.Value().Token, &error), "release exact original Binding");

        complete.VersionPolicy = TYE_RESOURCE_VERSION_CAPTURE;
        complete.ExpectedPayloadRevision = complete.ExpectedLayoutRevision = 0;
        std::shared_ptr<const ResourceAccessProof> retained;
        const auto accesses = scope.Value()->Accesses().size();
        auto refused = scope.Value()->DeclareCompleteBinding(complete,
            [&](std::shared_ptr<const ResourceAccessProof>) -> Result<TyeAccessGrant> {
                return Result<TyeAccessGrant>::Failure("test.grant_refused", "Controlled final admission refusal");
            });
        Require(!refused && resources.DiagnosticSnapshot().ActivePayloadBindings == baseline &&
            scope.Value()->Accesses().size() == accesses, "failed final grant commit left original Binding or layout residue");
        auto accepted = scope.Value()->DeclareCompleteBinding(complete,
            [&](std::shared_ptr<const ResourceAccessProof> value) -> Result<TyeAccessGrant> {
                retained = std::move(value);
                return Result<TyeAccessGrant>::Success({});
            });
        Success(accepted, "retry complete declaration after final refusal");
        Require(retained && retained->IsCurrent() && !retained->PublicationReady(), "unprepared handle proof published");
        Success(scope.Value()->Prepare(), "seal existing handle scope");
        Require(retained->PublicationReady(), "sealed existing handle proof not ready");
        Require(!scope.Value()->DeclareCompleteBinding(complete, {}), "sealed scope accepted a declaration");
        scope.Value()->Cancel();
        Require(!retained->IsCurrent() && !retained->PublicationReady() &&
            resources.DiagnosticSnapshot().ActivePayloadBindings == baseline,
            "cancel did not invalidate proof and release original handle Binding");
        if (writable) for (auto policy : {TYE_RESOURCE_VERSION_CAPTURE, TYE_RESOURCE_VERSION_REQUIRE_EXACT}) {
            auto current = resources.ResolveScopedLoad(source.Value()); Success(current, "capture interleave current version");
            complete.VersionPolicy = policy;
            complete.ExpectedPayloadRevision = policy == TYE_RESOURCE_VERSION_REQUIRE_EXACT ? current.Value().PayloadRevision : 0;
            complete.ExpectedLayoutRevision = policy == TYE_RESOURCE_VERSION_REQUIRE_EXACT ? proof.Value()->Access().Layout.Revision : 0;
            auto capturedBinding = resources.DeclareCompleteBinding(complete, command, owner);
            Success(capturedBinding, "interleaved capture original Binding");
            bool rejectedRevision = false;
            {
                BindingRevisionInterleave interleave(resources, binding.Value().Token,
                    {994, 100 + policy, command.Host, command.Slot, command.Generation});
                Require(interleave.Ready.try_acquire_for(std::chrono::seconds(5)) && interleave.Acquired,
                    "capture interleave writer did not acquire valid payload");
                auto captured = resources.CaptureBindingAccessProof(api.ProviderIdentity, capturedBinding.Value().Token, command, owner);
                Require(interleave.Observed && interleave.Returned && !interleave.TimedOut,
                    "capture interleave did not complete the legitimate Write return");
                auto advanced = resources.ResolveScopedLoad(source.Value()); Success(advanced, "interleave published revision");
                Require(advanced.Value().PayloadRevision == current.Value().PayloadRevision + 1,
                    "capture interleave did not advance exactly one content revision");
                std::cout << "Binding revision interleave policy=" << policy
                    << " original=" << current.Value().PayloadRevision
                    << " current=" << advanced.Value().PayloadRevision
                    << " proof=" << (captured ? captured.Value()->PayloadRevision() : 0)
                    << " publication=" << (captured && captured.Value()->PublicationReady()) << '\n';
                rejectedRevision = !captured || (captured.Value()->PayloadRevision() == current.Value().PayloadRevision &&
                    !captured.Value()->IsCurrent() && !captured.Value()->PublicationReady());
            }
            Require(api.Release(api.Context, capturedBinding.Value().Token, &error), "release interleaved original Binding");
            Require(rejectedRevision, "Binding proof adopted the newer content revision between validation and capture");
        }
        Require(api.Release(api.Context, binding.Value().Token, &error) &&
            !scope.Value()->CaptureBindingProof(api.ProviderIdentity, binding.Value().Token), "source export transferred original Binding ownership");
        Success(resources.ReleaseScopedLoad(source.Value()), "return derived original source");
    }
}

void CheckRepresentationProof(ResourceManager& resources, const abi::ResourceHostApi& host,
    ModuleGenerationOwner owner, std::shared_ptr<const void> pin, const void* nativeType) {
    auto ledger = std::shared_ptr<BudgetLedger>(test::ExplicitResourceBudget(), [](BudgetLedger*) {});
    auto directory = AccessRegistry::Create(997, ledger, 16); Success(directory, "Resource canonical directory");
    const auto scopeIdentity = AsyncScopeIdentity::Static(997, 1);
    for (unsigned shape = 0; shape != 6; ++shape) {
        auto scope = CreateResourceLoadScope(host, owner, {997, shape + 1, 1}, pin);
        Success(scope, "representation scope");
        TyeAbiResourceLoadRequestV1 request{};
        request.StructSize = sizeof(request); request.StableType = StableTypeIdOf<fake_data::Mesh>();
        request.Policy = TYE_ABI_RESOURCE_LOAD_INDEPENDENT; request.Address = {"shared.fbx", 10};
        auto token = scope.Value()->Declare(request); Success(token, "representation acquisition");
        // W+View, R+View, View-only, native-only W, no representation, native-only R.
        const bool hasNative = shape == 0 || shape == 1 || shape == 3 || shape == 5;
        const bool hasView = shape <= 2;
        const bool nativeWrite = shape == 0 || shape == 3;
        if (hasNative) {
            TyeAbiResourceNativeRequestV1 native{};
            native.StructSize = sizeof(native); native.Acquisition = token.Value();
            native.StableType = request.StableType; native.NativeType = nativeType;
            native.PayloadSize = sizeof(fake_data::Mesh); native.PayloadAlignment = alignof(fake_data::Mesh);
            native.Access = nativeWrite ? TYE_ABI_ACCESS_WRITE : TYE_ABI_ACCESS_READ;
            Success(scope.Value()->DeclareNative(native), "representation native declaration");
        }
        if (hasView) {
            TyeAbiResourceViewRequestV1 view{};
            view.StructSize = sizeof(view); view.Acquisition = token.Value(); view.StableType = request.StableType;
            view.Access = TYE_ABI_ACCESS_READ; view.Key = {TEST_MESH_VIEW_ID, TEST_MESH_VIEW_HASH, 1, 0};
            Success(scope.Value()->DeclareView(view), "representation View declaration");
        }
        Success(scope.Value()->DeclareAccess(token.Value(), CommandAccessMode::Write), "resource conflict write declaration");
        Success(scope.Value()->Prepare(), "representation preparation");
        auto write = scope.Value()->CaptureAcquisitionProof(token.Value(), CommandAccessMode::Write);
        Success(write, "representation source write proof");
        Require(write.Value()->Access().Mode == CommandAccessMode::Write &&
            write.Value()->HasNativeDeclaration() == hasNative &&
            write.Value()->AllowsNative(CommandAccessMode::Read) == hasNative &&
            write.Value()->AllowsNative(CommandAccessMode::Write) == nativeWrite &&
            write.Value()->AllowsView(CommandAccessMode::Read) == hasView &&
            !write.Value()->AllowsView(CommandAccessMode::Write),
            "resource conflict permission must not expand representation permissions");
        auto read = scope.Value()->CaptureAcquisitionProof(token.Value(), CommandAccessMode::Read);
        Success(read, "representation source read proof");
        Require(read.Value()->SameVersion(*write.Value()) &&
            !read.Value()->AllowsNative(CommandAccessMode::Write) &&
            read.Value()->NativeDeclarationMode() == (nativeWrite ? CommandAccessMode::Write : CommandAccessMode::Read),
            "read proof must retain original declaration without permitting native writes");
        auto readSource = directory.Value()->FromResource(read.Value(), scopeIdentity);
        auto writeSource = directory.Value()->FromResource(write.Value(), scopeIdentity);
        Success(readSource, "first readonly Resource source"); Success(writeSource, "later writable Resource source");
        AccessConsumer consumer{owner, scopeIdentity, write.Value()->Access().Command, AccessMode::Read};
        const auto bind = [&](AccessBackingHandle source, AccessRepresentation representation, bool view) {
            return directory.Value()->BindResource(source, consumer, representation,
                view ? write.Value()->View() : TyeResourceViewKeyV1{}, false);
        };
        auto inherited = bind(readSource.Value(), AccessRepresentation::Inherit, false);
        if (hasNative && hasView) Require(!inherited && inherited.GetError().Code() == "access.representation_ambiguous", "INHERIT must inspect all declarations");
        else if (!hasNative && !hasView) Require(!inherited && inherited.GetError().Code() == "access.representation_required", "no representation cannot grant bytes");
        else Success(inherited, "unique representation inheritance");
        const auto representation = hasNative ? AccessRepresentation::Native : AccessRepresentation::StableView;
        if (hasNative || hasView) {
            auto first = bind(readSource.Value(), representation, !hasNative);
            auto second = bind(writeSource.Value(), representation, !hasNative);
            Success(first, "read grant"); Success(second, "second source grant");
            Require(first.Value()->SameBackingVersion(*second.Value()) && first.Value()->Footprint().size() == 1 &&
                first.Value()->Footprint()[0].Key == write.Value()->Access().Key &&
                first.Value()->ProviderOwner() == owner, "Resource root or provider provenance split");
            consumer.Mode = AccessMode::Write;
            Require(!bind(readSource.Value(), representation, !hasNative), "read source cannot obtain write grant");
            auto writable = bind(writeSource.Value(), representation, !hasNative);
            Require(static_cast<bool>(writable) == nativeWrite, "root's first consumer froze or expanded representation permissions");
            if (hasNative && hasView) {
                auto ambiguous = bind(writeSource.Value(), AccessRepresentation::Inherit, false);
                Require(!ambiguous && ambiguous.GetError().Code() == "access.representation_ambiguous", "Write must not filter away View to resolve INHERIT");
                Require(!bind(writeSource.Value(), AccessRepresentation::StableView, true), "View remains readonly");
            }
            consumer.Mode = AccessMode::Read;
            Require(!directory.Value()->Alias(owner, writeSource.Value(), 0, 1) &&
                !directory.Value()->Revoke(owner, writeSource.Value()) &&
                !directory.Value()->Bind(writeSource.Value(), write.Value()->Access().Layout.Revision, 0, consumer, false),
                "Resource source must not enter native alias/revoke/Bind path");
            Success(directory.Value()->Release(owner, readSource.Value()), "release one source view");
            Require(first.Value()->AdmissionOpen() && second.Value()->AdmissionOpen(), "source view release revoked retained grants");
        } else Success(directory.Value()->Release(owner, readSource.Value()), "release representation-free source");
        Success(directory.Value()->Release(owner, writeSource.Value()), "release second source view");
    }
}

void CheckReadAdmission(ResourceManager& resources, const abi::ResourceHostApi& host,
    ModuleGenerationOwner owner, std::shared_ptr<const void> pin) {
    auto a = CreateResourceLoadScope(host, owner, {998, 1, 1}, pin);
    auto b = CreateResourceLoadScope(host, owner, {998, 2, 1}, pin);
    Success(a, "admission scope A"); Success(b, "admission scope B");
    const abi::ExecutionContextIdentity ea{998, 1, 998, 1, 1}, eb{998, 1, 998, 2, 1};
    const auto declare = [&](ResourceLoadScope& scope, bool shared) {
        TyeAbiResourceLoadRequestV1 request{};
        request.StructSize = sizeof(request); request.StableType = StableTypeIdOf<fake_data::Mesh>();
        request.Policy = shared ? TYE_ABI_RESOURCE_LOAD_SHARED_READ_ONLY : TYE_ABI_RESOURCE_LOAD_INDEPENDENT;
        request.Address = {"shared.fbx", 10};
        auto token = scope.Declare(request); Success(token, "admission declare");
        TyeAbiResourceViewRequestV1 view{};
        view.StructSize = sizeof(view); view.StableType = request.StableType; view.Access = TYE_ABI_ACCESS_READ;
        view.Key = {TEST_MESH_VIEW_ID, TEST_MESH_VIEW_HASH, 1, 0}; view.Acquisition = token.Value();
        Success(scope.DeclareView(view), "admission view binding");
        return token.Value();
    };
    const auto ta = declare(*a.Value(), true), tb = declare(*b.Value(), true);
    const auto taAgain = declare(*a.Value(), true);
    const auto independent = declare(*b.Value(), false);
    Success(a.Value()->Prepare(), "admission prepare A"); Success(b.Value()->Prepare(), "admission prepare B");
    auto pa = a.Value()->CaptureAcquisitionProof(ta, CommandAccessMode::Read);
    auto paAgain = a.Value()->CaptureAcquisitionProof(taAgain, CommandAccessMode::Read);
    auto pb = b.Value()->CaptureAcquisitionProof(tb, CommandAccessMode::Read);
    auto pi = b.Value()->CaptureAcquisitionProof(independent, CommandAccessMode::Read);
    Success(pa, "source proof A"); Success(paAgain, "source duplicate proof");
    Success(pb, "source proof B"); Success(pi, "source independent proof");
    Require(pa.Value()->SameVersion(*paAgain.Value()) && pa.Value()->SameVersion(*pb.Value()) &&
        !pa.Value()->SameVersion(*pi.Value()) && !pa.Value()->HasNativeDeclaration() &&
        pa.Value()->View().ViewId == TEST_MESH_VIEW_ID,
        "source proof split shared canonical identity or promoted stable View to native");
    auto directoryLedger = std::shared_ptr<BudgetLedger>(test::ExplicitResourceBudget(), [](BudgetLedger*) {});
    auto directory = AccessRegistry::Create(998, directoryLedger, 8); Success(directory, "shared Resource directory");
    const auto scopeA = AsyncScopeIdentity::Static(998, 1), scopeB = AsyncScopeIdentity::World({998, 1});
    auto sourceA = directory.Value()->FromResource(pa.Value(), scopeA);
    auto sourceB = directory.Value()->FromResource(pb.Value(), scopeB);
    auto sourceIndependent = directory.Value()->FromResource(pi.Value(), scopeB);
    Success(sourceA, "shared source A"); Success(sourceB, "shared source B"); Success(sourceIndependent, "independent source");
    AccessConsumer consumerA{owner, scopeA, pa.Value()->Access().Command, AccessMode::Read};
    AccessConsumer consumerB{owner, scopeB, pb.Value()->Access().Command, AccessMode::Read};
    Require(!directory.Value()->BindResource(sourceA.Value(), consumerA, AccessRepresentation::Inherit, {}, false),
        "cross-provider grant requires Host dependency approval");
    auto grantA = directory.Value()->BindResource(sourceA.Value(), consumerA, AccessRepresentation::Inherit, {}, true);
    auto grantB = directory.Value()->BindResource(sourceB.Value(), consumerB, AccessRepresentation::Inherit, {}, true);
    auto grantIndependent = directory.Value()->BindResource(sourceIndependent.Value(), consumerB, AccessRepresentation::Inherit, {}, true);
    Success(grantA, "shared grant A"); Success(grantB, "shared grant B"); Success(grantIndependent, "independent grant");
    auto modeFree = b.Value()->CaptureAcquisitionProof(independent); Success(modeFree, "mode-free original version proof");
    auto modeFreeSource = directory.Value()->FromResource(modeFree.Value(), scopeB); Success(modeFreeSource, "mode-free original source");
    Require(grantA.Value()->SameBackingVersion(*grantB.Value()) &&
        !grantB.Value()->SameBackingVersion(*grantIndependent.Value()) &&
        grantA.Value()->Footprint()[0].Key == pa.Value()->Access().Key &&
        grantB.Value()->Footprint()[0].Layout == pb.Value()->Access().Layout,
        "Resource canonical identity or original layout evidence lost across scopes");
    Require(!directory.Value()->BindResource(sourceA.Value(), consumerB, AccessRepresentation::Inherit, {}, true),
        "another consumer cannot use a source handle as authority");
    auto wrongScope = consumerA; wrongScope.Scope = scopeB;
    Require(!directory.Value()->BindResource(sourceA.Value(), wrongScope, AccessRepresentation::Inherit, {}, true),
        "Host approval must not substitute source scope");
    auto wrongView = pa.Value()->View(); ++wrongView.LayoutHash;
    Require(!directory.Value()->BindResource(sourceA.Value(), consumerA, AccessRepresentation::StableView, wrongView, true),
        "undeclared View contract accepted");
    const auto directoryBaseline = directoryLedger->Snapshot().Global.ChargedBytes;
    directoryLedger->CloseOrdinaryAdmission();
    auto deniedSource = directory.Value()->FromResource(pa.Value(), scopeA);
    auto deniedGrant = directory.Value()->BindResource(sourceA.Value(), consumerA, AccessRepresentation::Inherit, {}, true);
    directoryLedger->OpenOrdinaryAdmission();
    Require(!deniedSource && !deniedGrant && directoryLedger->Snapshot().Global.ChargedBytes == directoryBaseline,
        "directory/grant allocation rejection changed original budget");
    Success(directory.Value()->Release(owner, sourceA.Value()), "return shared source A");
    Require(grantA.Value()->AdmissionOpen() && grantB.Value()->AdmissionOpen(), "source release revoked another consumer");
    const auto proofBaseline = resources.DiagnosticSnapshot();
    auto wrongGeneration = ta; ++wrongGeneration.Generation;
    Require(!a.Value()->CaptureAcquisitionProof(tb, CommandAccessMode::Read) &&
        !a.Value()->CaptureAcquisitionProof(wrongGeneration, CommandAccessMode::Read) &&
        !a.Value()->CaptureAcquisitionProof(ta, CommandAccessMode::Write) &&
        resources.DiagnosticSnapshot().GlobalMetadataAllocatorBytes == proofBaseline.GlobalMetadataAllocatorBytes,
        "invalid source proof changed state or upgraded readonly access");
    auto sourceIdentity = a.Value()->Resolve(ta); Success(sourceIdentity, "proof source identity");
    const auto proofApi = resources.PayloadLeaseHostApi();
    abi::ResourceLeaseRequest proofRequest{};
    proofRequest.StructSize = sizeof(proofRequest); proofRequest.Access = abi::AccessMode::Read;
    proofRequest.Type = StableTypeIdOf<fake_data::Mesh>();
    proofRequest.Resource = {sourceIdentity.Value().Resource.Index, sourceIdentity.Value().Resource.Generation};
    proofRequest.ExpectedPayloadRevision = sourceIdentity.Value().PayloadRevision;
    proofRequest.PayloadSize = sizeof(fake_data::Mesh); proofRequest.PayloadAlignment = alignof(fake_data::Mesh);
    proofRequest.Execution.CommandHost = ea.CommandHost; proofRequest.Execution.CommandSlot = ea.CommandSlot;
    proofRequest.Execution.CommandGeneration = ea.CommandGeneration;
    abi::ResourceAccessBindingView proofBinding{.StructSize = sizeof(proofBinding)};
    abi::ModuleError proofError{};
    Require(proofApi.Declare(proofApi.Context, &proofRequest, &proofBinding, &proofError), "proof binding declaration");
    auto bindingProof = a.Value()->CaptureBindingProof(proofApi.ProviderIdentity, proofBinding.Token,
        proofBinding.LayoutRevision, CommandAccessMode::Read);
    Success(bindingProof, "binding source proof");
    Require(bindingProof.Value()->SameVersion(*pa.Value()), "LOAD and Binding split the same resource version");
    auto derived = a.Value()->CaptureBindingProof(proofApi.ProviderIdentity, proofBinding.Token);
    Success(derived, "derive original Binding metadata");
    Require(derived.Value()->SameVersion(*bindingProof.Value()) && derived.Value()->Access().Mode == CommandAccessMode::Read &&
        derived.Value()->Access().Layout.Revision == proofBinding.LayoutRevision, "derived Binding changed source layout/mode");
    Require(!a.Value()->CaptureBindingProof(proofApi.ProviderIdentity + 1, proofBinding.Token) &&
        !b.Value()->CaptureBindingProof(proofApi.ProviderIdentity, proofBinding.Token), "derived Binding bypassed provider/Command");
    const auto budgetBaseline = resources.DiagnosticSnapshot().GlobalMetadataAllocatorBytes;
    auto* proofBudget = test::ExplicitResourceBudget();
    proofBudget->CloseOrdinaryAdmission();
    auto deniedLoad = a.Value()->CaptureAcquisitionProof(ta, CommandAccessMode::Read);
    auto deniedBinding = a.Value()->CaptureBindingProof(proofApi.ProviderIdentity, proofBinding.Token,
        proofBinding.LayoutRevision, CommandAccessMode::Read);
    proofBudget->OpenOrdinaryAdmission();
    Require(!deniedLoad && !deniedBinding &&
        resources.DiagnosticSnapshot().GlobalMetadataAllocatorBytes == budgetBaseline,
        "proof allocation refusal must return original metadata charge and leave tokens usable");
    Require(!a.Value()->CaptureBindingProof(proofApi.ProviderIdentity + 1, proofBinding.Token, proofBinding.LayoutRevision, CommandAccessMode::Read) &&
        !a.Value()->CaptureBindingProof(proofApi.ProviderIdentity, proofBinding.Token, proofBinding.LayoutRevision + 1, CommandAccessMode::Read) &&
        !b.Value()->CaptureBindingProof(proofApi.ProviderIdentity, proofBinding.Token, proofBinding.LayoutRevision, CommandAccessMode::Read) &&
        !a.Value()->CaptureBindingProof(proofApi.ProviderIdentity, proofBinding.Token, proofBinding.LayoutRevision, CommandAccessMode::Write),
        "binding source accepted foreign provider/Command/layout or permission expansion");
    Require(proofApi.Release(proofApi.Context, proofBinding.Token, &proofError), "return original proof binding");
    Require(bindingProof.Value()->SameVersion(*pa.Value()) &&
        !a.Value()->CaptureBindingProof(proofApi.ProviderIdentity, proofBinding.Token, proofBinding.LayoutRevision, CommandAccessMode::Read),
        "source export stole original token or lost independently retained version");
    Success(a.Value()->Release(taAgain), "return original acquisition after proof export");
    Require(paAgain.Value()->SameVersion(*pa.Value()) &&
        !a.Value()->CaptureAcquisitionProof(taAgain, CommandAccessMode::Read),
        "acquisition release destroyed retained version or permitted new export");
    auto first = a.Value()->BorrowView(ta, ea); Success(first, "admission first reader");
    Require(!a.Value()->CaptureBindingProof(proofApi.ProviderIdentity,
        {first.Value().Token.Id, first.Value().Token.Provider}), "derived metadata accepted a runtime borrow");
    Require(!a.Value()->CaptureBindingProof(proofApi.ProviderIdentity,
        {first.Value().Token.Id, first.Value().Token.Provider}, pa.Value()->Access().Layout.Revision, CommandAccessMode::Read),
        "runtime Lease was accepted as a Bind source");
    auto identity = b.Value()->Resolve(tb); Success(identity, "admission second identity");
    const ResourceSlotHandle handle{first.Value().Resource.Index, first.Value().Resource.Generation};
    Require(identity.Value().Resource.Index == handle.Index && identity.Value().Resource.Generation == handle.Generation,
        "separate Command scopes must address the same shared instance");
    const auto baseline = resources.DiagnosticSnapshot();
    test::ResourceReadAdmissionBarrier held(resources, handle);
    auto compatible = b.Value()->BorrowView(tb, eb);
    held.Finish();
    Require(held.Passed() && held.Readers == 1 && !held.Writer,
        "compatible Borrow must reach the real held mutex and the controller must explicitly release it");
    Success(compatible, "compatible reader after internal contention");
    Require(compatible.Value().Arrays[0].Data == first.Value().Arrays[0].Data &&
        compatible.Value().PayloadRevision == first.Value().PayloadRevision,
        "compatible Command reader sees the same buffer and revision");
    Success(b.Value()->ReleaseView({compatible.Value().Token.Id, compatible.Value().Token.Provider}, eb),
        "return compatible reader");
    const auto after = resources.DiagnosticSnapshot();
    Require(after.ActivePayloadLeases == baseline.ActivePayloadLeases &&
        after.ActivePayloadBindings == baseline.ActivePayloadBindings &&
        after.GlobalMetadataAllocatorBytes == baseline.GlobalMetadataAllocatorBytes,
        "completed admission and return must restore tokens and metadata");
    a.Value()->EndExecution(ea); b.Value()->EndExecution(eb);
    Require(resources.DiagnosticSnapshot().ActivePayloadLeases == 0, "shared reader guards returned");
    std::cout << "admission readers=1 writer=0 short_mutex=held BorrowView=success same_buffer_revision=1\n";

    auto mutableIdentity = b.Value()->Resolve(independent); Success(mutableIdentity, "writer contrast identity");
    const auto leases = resources.PayloadLeaseHostApi();
    abi::ResourceLeaseRequest request{};
    request.StructSize = sizeof(request); request.Access = abi::AccessMode::Write;
    request.Type = StableTypeIdOf<fake_data::Mesh>();
    request.Resource = {mutableIdentity.Value().Resource.Index, mutableIdentity.Value().Resource.Generation};
    request.ExpectedPayloadRevision = mutableIdentity.Value().PayloadRevision;
    request.PayloadSize = sizeof(fake_data::Mesh); request.PayloadAlignment = alignof(fake_data::Mesh);
    request.Execution.CommandHost = eb.CommandHost; request.Execution.CommandSlot = eb.CommandSlot;
    request.Execution.CommandGeneration = eb.CommandGeneration;
    abi::ResourceAccessBindingView binding{.StructSize = sizeof(binding)};
    abi::ModuleError error{};
    Require(leases.Declare(leases.Context, &request, &binding, &error), "declare real C writer contrast");
    struct ReturnWriter {
        abi::ResourceLeaseHostApi Api; abi::ResourceLeaseToken Binding, Lease{};
        ~ReturnWriter() {
            abi::ModuleError error{};
            if (Lease.IsValid()) Api.Release(Api.Context, Lease, &error);
            if (Binding.IsValid()) Api.Release(Api.Context, Binding, &error);
        }
    } cleanup{leases, binding.Token};
    request.Execution = eb;
    abi::ResourcePayloadView writer{.StructSize = sizeof(writer)};
    Require(leases.Borrow(leases.Context, binding.Token, &request, &writer, &error), "real content writer admitted");
    cleanup.Lease = writer.Token;
    auto busy = b.Value()->BorrowView(independent, eb);
    Require(!busy && busy.GetError().Code() == "resource.lease_busy" && resources.DiagnosticSnapshot().ActivePayloadLeases == 1,
        "content writer contrast must reject without minting a reader token");
    Require(leases.Release(leases.Context, cleanup.Lease, &error), "return writer lease"); cleanup.Lease = {};
    Require(leases.Release(leases.Context, cleanup.Binding, &error), "return writer binding"); cleanup.Binding = {};
    auto afterWriter = b.Value()->BorrowView(independent, eb); Success(afterWriter, "writer contrast recovery");
    Require(afterWriter.Value().PayloadRevision == request.ExpectedPayloadRevision + 1,
        "writer release publishes revision before recovery");
    auto changedVersion = b.Value()->CaptureAcquisitionProof(independent, CommandAccessMode::Read);
    Success(changedVersion, "updated content version proof");
    Require(!changedVersion.Value()->SameVersion(*pi.Value()) &&
        changedVersion.Value()->Access().Key == pi.Value()->Access().Key &&
        changedVersion.Value()->PayloadRevision() == pi.Value()->PayloadRevision() + 1,
        "content revision must remain precise without splitting the resource conflict identity");
    Require(!grantIndependent.Value()->AdmissionOpen() &&
        !directory.Value()->FromResource(pi.Value(), scopeB) &&
        !directory.Value()->BindResource(modeFreeSource.Value(), consumerB, AccessRepresentation::Inherit, {}, true) &&
        !directory.Value()->BindResource(sourceIndependent.Value(), consumerB, AccessRepresentation::Inherit, {}, true),
        "old Resource content proof must not admit new grants");
    auto changedSource = directory.Value()->FromResource(changedVersion.Value(), scopeB); Success(changedSource, "new content source");
    auto changedGrant = directory.Value()->BindResource(changedSource.Value(), consumerB, AccessRepresentation::Inherit, {}, true);
    Success(changedGrant, "new content grant");
    Require(!changedGrant.Value()->SameBackingVersion(*grantIndependent.Value()) &&
        changedGrant.Value()->Footprint()[0].Key == grantIndependent.Value()->Footprint()[0].Key,
        "content version separation must not split conflict identity");
    Success(directory.Value()->Release(owner, changedSource.Value()), "release new version source");
    Success(directory.Value()->Release(owner, sourceB.Value()), "release source B");
    Success(directory.Value()->Release(owner, sourceIndependent.Value()), "release independent source");
    Success(directory.Value()->Release(owner, modeFreeSource.Value()), "release mode-free stale source");
    b.Value()->EndExecution(eb);
    Require(resources.DiagnosticSnapshot().ActivePayloadLeases == 0, "writer contrast all guards returned");
    std::cout << "admission content_writer=held BorrowView=resource.lease_busy recovery=success\n";
}

void RunStableView(const std::filesystem::path& root, char** argv, bool admissionDiagnostic = false, bool admissionDrain = false) {
    unsigned incrementalViewGuards = 0;
    std::filesystem::create_directories(root / "Assets");
    std::ofstream(root / "Assets/shared.fbx") << "5\n";
    const auto providerBinary = root / std::filesystem::path(argv[1]).filename();
    const auto consumerBinary = root / std::filesystem::path(argv[6]).filename();
    std::filesystem::copy_file(argv[1], providerBinary);
    std::filesystem::copy_file(argv[6], consumerBinary);
    Manifest(providerBinary, root / "provider.json"); Manifest(consumerBinary, root / "consumer.json");
    const auto trace = root / "owner.trace", consumerTrace = root / "consumer.trace";
    Environment("TYE_TEST_STABLE_VIEW", "1");
    Environment("TYE_TEST_CODEC_TRACE", trace.c_str());
    Environment("TYE_TEST_VIEW_CONSUMER_TRACE", consumerTrace.c_str());
    Environment("TYE_TEST_RESOURCE_LOAD_TYPE", fake_data::Mesh::TyeStableTypeName);
    Environment("TYE_TEST_RESOURCE_LOAD_ADDRESS", "shared.fbx");
    const auto readTrace = [&]() { std::ifstream input(trace); return std::string(std::istreambuf_iterator<char>(input), {}); };
    EventLog events;
    auto* budget = test::ExplicitResourceBudget();
    auto resourceOwner = std::make_unique<ResourceManager>(events, budget);
    auto& resources = *resourceOwner;
    const auto liveAccounting = [&]() {
        const auto resource = resources.DiagnosticSnapshot();
        const auto account = budget->Snapshot().Subsystems[BudgetSubsystemIndex(BudgetSubsystem::Resource)];
        return std::array<std::uint64_t, 4>{resource.ActivePayloadLeases,
            resource.GlobalMetadataAllocatorBytes, account.ChargedBytes, account.ReservedBytes};
    };
    const auto viewCounts = [&]() {
        const auto value = readTrace();
        return std::array<std::uint64_t, 3>{
            static_cast<std::uint64_t>(std::count(value.begin(), value.end(), 'E')),
            static_cast<std::uint64_t>(std::count(value.begin(), value.end(), 'V')),
            static_cast<std::uint64_t>(std::count(value.begin(), value.end(), 'v'))};
    };
    const auto checkFailureAccounting = [&](const auto& before, const auto& counts,
        std::uint64_t exports, std::uint64_t guards, const char* label) {
        const auto after = viewCounts();
        const auto accounting = liveAccounting();
        if (accounting != before) {
            std::cerr << label << " accounting expected/actual [lease,metadata,charged,reserved]:";
            for (std::size_t i = 0; i < before.size(); ++i) std::cerr << ' ' << before[i] << '/' << accounting[i];
            std::cerr << std::endl;
        }
        Require(accounting == before, std::string(label) + ": live lease/metadata/Resource charged/reserved changed");
        Require(after[0] == counts[0] + exports && after[1] == counts[1] + guards &&
            after[2] == counts[2] + guards, std::string(label) + ": Export/create/release counts differ");
        std::cout << "E1 " << label << " exports=" << exports << " guards=" << guards
            << " leases=" << before[0] << " metadata=" << before[1]
            << " charged=" << before[2] << " reserved=" << before[3] << " restored\n";
    };
    const auto checkFailurePrefixes = [&](auto& scope, auto acquisition, const auto& execution,
        abi::ResourceLeaseToken reader, std::uint32_t version) {
        const auto before = liveAccounting();
        auto counts = viewCounts();
        {
            struct ReopenOrdinary {
                BudgetLedger* Ledger;
                ~ReopenOrdinary() {
                    resource_manager_test::SetPayloadLeaseHook(nullptr);
                    CloseAtViewAllocation = nullptr;
                    Ledger->OpenOrdinaryAdmission();
                }
            } reopen{budget};
            // The lease now has its own prior metadata admission. Close at
            // the original ViewRecord allocation so this stays a View probe.
            CloseAtViewAllocation = budget;
            resource_manager_test::SetPayloadLeaseHook(&CloseOriginalViewBudget);
            auto denied = scope.BorrowView(acquisition, execution);
            Require(!denied && denied.GetError().Code() == "resource.view_allocation_failed",
                "closed ordinary admission must reject ViewRecord reservation specifically");
            checkFailureAccounting(before, counts, 0, 0, "reservation");
            Success(scope.QueryView(reader, execution), "existing reader during closed admission");
        }
        counts = viewCounts();
        {
            struct ClearFault { ~ClearFault() { Environment("TYE_TEST_VIEW_EXPORT_FAULT", nullptr); } } clear;
            Environment("TYE_TEST_VIEW_EXPORT_FAULT", "before_guard");
            auto denied = scope.BorrowView(acquisition, execution);
            Require(!denied && denied.GetError().Code() == "resource.view_export_invalid",
                "owner pre-guard refusal must fail view export");
            checkFailureAccounting(before, counts, 1, 0, "before_guard");
            Success(scope.QueryView(reader, execution), "existing reader after pre-guard refusal");
        }
        counts = viewCounts();
        auto recovered = scope.BorrowView(acquisition, execution);
        Success(recovered, "view borrow after clearing prefix failures");
        Require(recovered.Value().Key.Version == version, "prefix recovery must use the requested view version");
        Success(scope.ReleaseView({recovered.Value().Token.Id, recovered.Value().Token.Provider}, execution),
            "release recovered view");
        checkFailureAccounting(before, counts, 1, 1, "prefix_recovery");
        Success(scope.QueryView(reader, execution), "prefix recovery preserves original reader");
        std::cout << "E1 prefix version=" << version << " verified\n";
    };
    const auto checkViewRaces = [&](auto& scope, auto acquisition, const auto& originalExecution,
        abi::ResourceLeaseToken reader, std::uint32_t version) {
        auto execution = originalExecution;
        execution.Epoch += 100; // The original reader belongs to another execution.
        const auto baseline = liveAccounting();
        auto counts = viewCounts();
        std::optional<Result<TyeAbiResourceViewV1>> borrowed;
        std::exception_ptr borrowException;
        bool inserted = false, atEndLock = false, endHeld = false, timedOut = false;
        {
            ViewRaceThreads race;
            race.First = std::thread([&] {
                CurrentViewRaceRole = ViewRaceRole::Borrow;
                try { borrowed.emplace(scope.BorrowView(acquisition, execution)); }
                catch (...) { borrowException = std::current_exception(); }
                CurrentViewRaceRole = ViewRaceRole::None;
            });
            inserted = race.Inserted.try_acquire_for(std::chrono::seconds(2));
            if (inserted) {
                race.Second = std::thread([&] {
                    CurrentViewRaceRole = ViewRaceRole::End;
                    scope.EndExecution(execution);
                    race.EndReturned.store(true);
                    CurrentViewRaceRole = ViewRaceRole::None;
                });
                atEndLock = race.BeforeEndLock.try_acquire_for(std::chrono::seconds(2));
                endHeld = !race.EndReturned.load();
            }
            race.Join(); // Always releases the blocked borrow before any assertion.
            timedOut = race.TimedOut.load();
        }
        if (!inserted || !atEndLock || timedOut || borrowException) scope.EndExecution(execution);
        Require(inserted && atEndLock && endHeld && !timedOut,
            "view race must reach insert-before-Arm and End-before-token-lock without timeout");
        if (borrowException) std::rethrow_exception(borrowException);
        Require(borrowed.has_value(), "view race must record its own Borrow result");
        if (*borrowed) {
            const auto token = abi::ResourceLeaseToken{borrowed->Value().Token.Id, borrowed->Value().Token.Provider};
            auto query = scope.QueryView(token, execution);
            auto released = scope.ReleaseView(token, execution);
            Require(!query && query.GetError().Code() == "resource.view_scope_mismatch" &&
                !released && released.GetError().Code() == "resource.view_scope_mismatch",
                "joined End must reject the successful Borrow's expired view token");
        } else {
            // QueryView may lose at its first lookup, or QueryPayloadLease may
            // lose after that lookup copied the record. No other error is accepted.
            const auto& code = borrowed->GetError().Code();
            Require(code == "resource.view_scope_mismatch" || code == "resource.lease_stale",
                "Borrow/End race returned an unrelated failure: " + std::string(code));
        }
        checkFailureAccounting(baseline, counts, 1, 1, "view_Arm_End");
        Success(scope.QueryView(reader, originalExecution), "Arm/End preserves other execution reader");
        std::cout << "E2 Arm/End version=" << version << " result="
            << (*borrowed ? "success_then_expired" : borrowed->GetError().Code()) << " verified\n";

        counts = viewCounts();
        auto admitted = scope.BorrowView(acquisition, execution);
        Success(admitted, "admit view before simultaneous Release/End");
        const auto token = abi::ResourceLeaseToken{admitted.Value().Token.Id, admitted.Value().Token.Provider};
        std::optional<Result<void>> released;
        std::exception_ptr releaseException;
        bool ready = false;
        {
            ViewRaceThreads race;
            race.First = std::thread([&] {
                race.Ready.release();
                if (!race.Start.try_acquire_for(std::chrono::seconds(5))) { race.TimedOut.store(true); return; }
                try { released.emplace(scope.ReleaseView(token, execution)); }
                catch (...) { releaseException = std::current_exception(); }
            });
            race.Second = std::thread([&] {
                race.Ready.release();
                if (!race.Start.try_acquire_for(std::chrono::seconds(5))) { race.TimedOut.store(true); return; }
                scope.EndExecution(execution);
            });
            ready = race.Ready.try_acquire_for(std::chrono::seconds(2)) &&
                race.Ready.try_acquire_for(std::chrono::seconds(2));
            race.Join();
            timedOut = race.TimedOut.load();
        }
        if (!ready || timedOut || releaseException) scope.EndExecution(execution);
        Require(ready && !timedOut, "Release/End start rendezvous must complete without timeout");
        if (releaseException) std::rethrow_exception(releaseException);
        Require(released.has_value(), "Release thread must record its own result");
        if (!*released) Require(released->GetError().Code() == "resource.view_scope_mismatch" ||
            released->GetError().Code() == "resource.lease_already_released",
            "Release/End race returned an unrelated failure: " + std::string(released->GetError().Code()));
        auto stale = scope.QueryView(token, execution);
        auto duplicate = scope.ReleaseView(token, execution);
        Require(!stale && stale.GetError().Code() == "resource.view_scope_mismatch" &&
            !duplicate && duplicate.GetError().Code() == "resource.view_scope_mismatch",
            "Release/End must leave no queryable or releasable view token");
        checkFailureAccounting(baseline, counts, 1, 1, "view_Release_End");
        Success(scope.QueryView(reader, originalExecution), "Release/End preserves other execution reader");
        std::cout << "E2 Release/End version=" << version << " result="
            << (*released ? "released" : released->GetError().Code()) << " verified\n";
    };
    const auto checkViewCancellation = [&](const auto& host, auto owner, auto codeLifetime, std::uint32_t version) {
        const auto outerBaseline = liveAccounting();
        const LogicalCommandId commandB{950 + version, 1, 1}, commandA{960 + version, 1, 1};
        const abi::ExecutionContextIdentity executionB{950 + version, 1, commandB.Host, commandB.Slot, commandB.Generation};
        const abi::ExecutionContextIdentity executionA{960 + version, 1, commandA.Host, commandA.Slot, commandA.Generation};
        const auto prepare = [&](LogicalCommandId command) {
            auto result = CreateResourceLoadScope(host, owner, command, codeLifetime);
            Success(result, "cancel view scope");
            auto scope = std::move(result).Value();
            TyeAbiResourceLoadRequestV1 load{};
            load.StructSize = sizeof(load); load.Policy = TYE_ABI_RESOURCE_LOAD_SHARED_READ_ONLY;
            load.StableType = StableTypeIdOf<fake_data::Mesh>(); load.Address = {"shared.fbx", 10};
            auto acquisition = scope->Declare(load); Success(acquisition, "cancel shared demand");
            TyeAbiResourceViewRequestV1 view{};
            view.StructSize = sizeof(view); view.StableType = load.StableType; view.Access = TYE_ABI_ACCESS_READ;
            view.Acquisition = acquisition.Value();
            view.Key = {TEST_MESH_VIEW_ID, version == 1 ? TEST_MESH_VIEW_HASH : TEST_MESH_VIEW_HASH_V2, version, 0};
            Success(scope->DeclareView(view), "cancel view declaration");
            Success(scope->Prepare(), "cancel scope prepare");
            return std::pair{std::move(scope), acquisition.Value()};
        };
        auto [scopeB, acquisitionB] = prepare(commandB);
        auto readerB = scopeB->BorrowView(acquisitionB, executionB); Success(readerB, "cancel survivor reader");
        const abi::ResourceLeaseToken tokenB{readerB.Value().Token.Id, readerB.Value().Token.Provider};
        const auto content = [](const TyeAbiResourceViewV1& view) {
            std::uint64_t hash = 14695981039346656037ull;
            for (std::uint32_t a = 0; a < view.ArrayCount; ++a) {
                const auto& array = view.Arrays[a];
                for (std::uint64_t i = 0; i < array.Count; ++i) {
                    const auto* bytes = static_cast<const unsigned char*>(array.Data) + i * array.StrideBytes;
                    for (std::uint64_t b = 0; b < array.Layout.ElementBytes; ++b)
                        hash = (hash ^ bytes[b]) * 1099511628211ull;
                }
            }
            return hash;
        };
        const auto checksum = content(readerB.Value());
        const auto checkSurvivor = [&] {
            auto current = scopeB->QueryView(tokenB, executionB); Success(current, "cancel survivor Query");
            Require(current.Value().Resource.Index == readerB.Value().Resource.Index &&
                current.Value().Resource.Generation == readerB.Value().Resource.Generation &&
                current.Value().PayloadRevision == readerB.Value().PayloadRevision &&
                current.Value().Arrays[0].Data == readerB.Value().Arrays[0].Data &&
                current.Value().Arrays[0].Count == readerB.Value().Arrays[0].Count && content(current.Value()) == checksum,
                "cancel must preserve B identity, revision, buffer and content");
            Require(current.Value().ArrayCount == readerB.Value().ArrayCount, "cancel must preserve B array count");
            for (std::uint32_t i = 0; i < current.Value().ArrayCount; ++i) {
                const auto& before = readerB.Value().Arrays[i];
                const auto& after = current.Value().Arrays[i];
                Require(before.Data == after.Data && before.Count == after.Count &&
                    before.ExtentBytes == after.ExtentBytes && before.StrideBytes == after.StrideBytes,
                    "cancel must preserve every B array address/extent/stride");
            }
        };
        const auto survivorBaseline = liveAccounting();
        std::optional<std::array<std::uint64_t, 4>> cancelledScopeAccounting;
        for (bool useEnd : {false, true}) {
            auto [scopeA, acquisitionA] = prepare(commandA);
            const auto prepared = liveAccounting();
            const auto counts = viewCounts();
            auto readerA = scopeA->BorrowView(acquisitionA, executionA); Success(readerA, "cancel A reader");
            const auto withLease = liveAccounting();
            const abi::ResourceLeaseToken tokenA{readerA.Value().Token.Id, readerA.Value().Token.Provider};
            Require(readerA.Value().Resource.Index == readerB.Value().Resource.Index &&
                readerA.Value().Resource.Generation == readerB.Value().Resource.Generation,
                "independent scopes must resolve one shared identity");
            scopeA->Cancel();
            const auto cancelledBaseline = liveAccounting();
            const auto heldCounts = viewCounts();
            Require(heldCounts[0] == counts[0] + 1 && heldCounts[1] == counts[1] + 1 && heldCounts[2] == counts[2] &&
                cancelledBaseline[0] == withLease[0], "Cancel cannot finish A's admitted view");
            scopeA->Cancel();
            Require(liveAccounting() == cancelledBaseline && viewCounts() == heldCounts,
                "duplicate Cancel must not refund a live guard or scope twice");
            auto denied = scopeA->BorrowView(acquisitionA, executionA);
            Require(!denied && denied.GetError().Code() == "resource.view_scope_mismatch", "cancelled A must reject new Borrow");
            auto retained = scopeA->QueryView(tokenA, executionA); Success(retained, "admitted A view survives Cancel");
            Require(content(retained.Value()) == checksum, "Cancel must not change admitted A content");
            checkSurvivor();
            if (useEnd) scopeA->EndExecution(executionA);
            else Success(scopeA->ReleaseView(tokenA, executionA), "return cancelled A view");
            auto expected = cancelledBaseline;
            for (std::size_t i = 0; i < expected.size(); ++i) expected[i] -= withLease[i] - prepared[i];
            checkFailureAccounting(expected, counts, 1, 1, useEnd ? "cancel_End" : "cancel_Release");
            if (cancelledScopeAccounting) Require(*cancelledScopeAccounting == expected,
                "explicit Release and EndExecution leave the same cancelled scope owners");
            cancelledScopeAccounting = expected;
            auto stale = scopeA->QueryView(tokenA, executionA);
            auto duplicate = scopeA->ReleaseView(tokenA, executionA);
            Require(!stale && stale.GetError().Code() == "resource.view_scope_mismatch" &&
                !duplicate && duplicate.GetError().Code() == "resource.view_scope_mismatch", "returned cancelled A token must stay stale");
            scopeA.reset(); resources.PumpScopedLoads();
            Require(liveAccounting() == survivorBaseline, "A scope/request destruction must restore B-only baseline");
            checkSurvivor();
        }
        {
            auto [scopeA, acquisitionA] = prepare(commandA);
            const auto prepared = liveAccounting();
            const auto counts = viewCounts();
            std::optional<Result<TyeAbiResourceViewV1>> borrowed;
            std::exception_ptr borrowException;
            bool entered = false, cancelled = false;
            auto duringExport = prepared, afterCancel = prepared;
            {
                ViewExportBarrier barrier(root / ("view-cancel-v" + std::to_string(version)));
                barrier.Borrower = std::thread([&] {
                    try { borrowed.emplace(scopeA->BorrowView(acquisitionA, executionA)); }
                    catch (...) { borrowException = std::current_exception(); }
                });
                entered = barrier.WaitForGuard();
                if (entered) {
                    duringExport = liveAccounting();
                    barrier.Canceller = std::thread([&] { scopeA->Cancel(); barrier.Cancelled.release(); });
                    cancelled = barrier.Cancelled.try_acquire_for(std::chrono::seconds(2));
                    if (cancelled) {
                        afterCancel = liveAccounting();
                        auto denied = scopeA->BorrowView(acquisitionA, executionA);
                        Require(!denied && denied.GetError().Code() == "resource.view_scope_mismatch",
                            "Cancel must complete and revoke new admission before Export is released");
                    }
                }
                barrier.Join();
            }
            Require(entered && cancelled, "Export-guard and Cancel-return handshake must complete within deadline");
            if (borrowException) std::rethrow_exception(borrowException);
            Require(borrowed && !*borrowed && borrowed->GetError().Code() == "resource.lease_invalid",
                "post-Export activeBinding recheck must reject the cancelled binding specifically");
            // During Export the copied binding still owns its Preparation.
            // Cancel removes the registry owner, but the copy returns only
            // when Borrow fails. Compare identical final owner sets, not an
            // intermediate cancellation snapshot that still includes that copy.
            Require(cancelledScopeAccounting.has_value(), "completed cancellation accounting baseline");
            const auto expected = *cancelledScopeAccounting;
            Require(afterCancel[0] == duringExport[0], "Cancel cannot return an in-progress Export lease");
            checkFailureAccounting(expected, counts, 1, 1, "cancel_during_Export");
            scopeA->Cancel();
            Require(liveAccounting() == expected, "duplicate Cancel after failed Export must not refund twice");
            checkSurvivor();
            scopeA.reset(); resources.PumpScopedLoads();
            Require(liveAccounting() == survivorBaseline, "failed Export and A scope destruction must restore B-only baseline");
            checkSurvivor();
        }
        Success(scopeB->ReleaseView(tokenB, executionB), "release survivor after cancel cases");
        scopeB.reset(); resources.PumpScopedLoads();
        Require(liveAccounting() == outerBaseline, "local scopes and records must return their final metadata charges");
        std::cout << "E3 cancellation version=" << version << " Release/End/Export verified\n";
    };
    ModuleManager modules(events, test::ExplicitResourceBudget(), TestHostInterfaceSupport()); modules.BindResourceManager(resources);
    const auto load = [&](const char* manifest) {
        return modules.LoadDefinitions(ModuleLoadRequest{.ShadowDirectory = root / "shadow",
            .InterfaceId = abi::RuntimeModuleInterfaceId, .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
            .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor), .WatchSource = false,
            .ManifestPath = root / manifest});
    };
    if (admissionDiagnostic) Environment("TYE_TEST_VIEW_CONTRACT_MODE", "additional");
    auto provider = load("provider.json");
    if (admissionDiagnostic) Environment("TYE_TEST_VIEW_CONTRACT_MODE", nullptr);
    Success(provider, "view provider load");
    auto consumer = load("consumer.json"); Success(consumer, "pure C view consumer load");
    ResourceManagerConfig config;
    config.AssetRoot = root / "Assets"; config.CacheRoot = root / "Cache"; config.Updates.Watch = false;
    config.DataCatalogs = {{"tye.fake.primary_data", "fake-primary-data-build-1", argv[3]},
        {"tye.fake.secondary_data", "fake-secondary-data-build-1", argv[4]}};
    config.Importers = {{"tye.fake_fbx", "fake-fbx-build-1", "1.0.0", argv[2], {".fbx"}}};
    config.Representations.push_back({StableTypeIdOf<fake_data::Mesh>(), MakeTypeId("test.mesh.representation"),
        MakeTypeId("test.mesh.recipe"), "tye.fake.primary_data", "test.abi13.c_fixture", MakeTypeId("test.mesh.codec")});
    Success(resources.Configure(config), "view canonical configuration");
    if (admissionDrain) {
        {
            auto definition = modules.AcquireDefinition(provider.Value()); Success(definition, "drain provider definition");
            bool tested = false;
            for (const auto& entry : std::filesystem::directory_iterator(root / "shadow")) {
                if (!entry.is_regular_file() || entry.path().extension() != providerBinary.extension()) continue;
                auto library = NativeLibrary::Open(entry.path()); Success(library, "drain provider image");
                auto symbol = library.Value().FindSymbol("TestResourceCodecNativeType"); if (!symbol) continue;
                using Entry = const void* (TYE_ABI_CALL *)(); Entry native{}; auto address = symbol.Value();
                std::memcpy(&native, &address, sizeof(native)); Require(!tested, "duplicate drain provider");
                CheckResourceAdmissionRollback(resources, definition.Value().ResourceHost(), definition.Value().Owner(),
                    definition.Value().CodeLifetime(), native(), true); tested = true;
            }
            Require(tested, "drain provider native metadata missing");
        }
        resources.PumpScopedLoads();
        Success(resources.PrepareHostShutdown(std::chrono::steady_clock::now() + std::chrono::seconds(2)), "Begin rejection final provider retirement");
        resourceOwner.reset();
        Success(modules.ShutdownModuleAtEpochBoundary(consumer.Value()), "drain consumer shutdown");
        Success(modules.ShutdownModuleAtEpochBoundary(provider.Value()), "drain provider shutdown");
        return;
    }
    if (admissionDiagnostic) {
        auto providerDefinition = modules.AcquireDefinition(provider.Value()); Success(providerDefinition, "representation provider definition");
        bool checkedNative = false;
        for (const auto& entry : std::filesystem::directory_iterator(root / "shadow")) {
            if (!entry.is_regular_file() || entry.path().extension() != providerBinary.extension()) continue;
            auto library = NativeLibrary::Open(entry.path()); Success(library, "open loaded fixture image");
            auto symbol = library.Value().FindSymbol("TestResourceCodecNativeType");
            if (!symbol) continue;
            using NativeTypeEntry = const void* (TYE_ABI_CALL *)();
            NativeTypeEntry nativeType{}; auto address = symbol.Value(); std::memcpy(&nativeType, &address, sizeof(nativeType));
            Require(!checkedNative, "representation proof must use exactly one provider image");
            if (!ScopeFacilityRoute.empty())
                CheckDerivedBindingSource(resources, providerDefinition.Value().ResourceHost(), providerDefinition.Value().Owner(),
                    providerDefinition.Value().CodeLifetime(), nativeType());
            incrementalViewGuards = CheckActualIncrementalCBind(resources, providerDefinition.Value().ResourceHost(), providerDefinition.Value().Owner(),
                providerDefinition.Value().CodeLifetime(), nativeType());
            CheckIncrementalPreparation(resources, providerDefinition.Value().ResourceHost(), providerDefinition.Value().Owner(),
                providerDefinition.Value().CodeLifetime(), nativeType());
            CheckIncrementalSelection(providerDefinition.Value().ResourceHost(), providerDefinition.Value().Owner(),
                providerDefinition.Value().CodeLifetime(), nativeType());
            CheckDerivedBindingSource(resources, providerDefinition.Value().ResourceHost(), providerDefinition.Value().Owner(),
                providerDefinition.Value().CodeLifetime(), nativeType());
            CheckResourceAliasCommands(resources, providerDefinition.Value().ResourceHost(), providerDefinition.Value().Owner(),
                providerDefinition.Value().CodeLifetime(), nativeType());
            CheckRepresentationProof(resources, providerDefinition.Value().ResourceHost(), providerDefinition.Value().Owner(),
                providerDefinition.Value().CodeLifetime(), nativeType());
            CheckResourceCommandGrant(resources, providerDefinition.Value().ResourceHost(), providerDefinition.Value().Owner(),
                providerDefinition.Value().CodeLifetime(), nativeType());
            for (std::uint32_t version : {1u, 2u}) CheckResourceViewCommand(resources, providerDefinition.Value().ResourceHost(),
                providerDefinition.Value().Owner(), providerDefinition.Value().CodeLifetime(), nativeType(), root, trace, version);
            CheckResourceAdmissionRollback(resources, providerDefinition.Value().ResourceHost(), providerDefinition.Value().Owner(),
                providerDefinition.Value().CodeLifetime(), nativeType());
            CheckResourceTasks(resources, providerDefinition.Value().ResourceHost(), providerDefinition.Value().Owner(),
                providerDefinition.Value().CodeLifetime(), nativeType(), false);
            CheckResourceTasks(resources, providerDefinition.Value().ResourceHost(), providerDefinition.Value().Owner(),
                providerDefinition.Value().CodeLifetime(), nativeType(), true);
            for (unsigned closure = 1; closure <= 4; ++closure)
                CheckResourceTasks(resources, providerDefinition.Value().ResourceHost(), providerDefinition.Value().Owner(),
                    providerDefinition.Value().CodeLifetime(), nativeType(), false, closure);
            for (std::uint32_t version : {1u, 2u}) {
                CheckResourceTasks(resources, providerDefinition.Value().ResourceHost(), providerDefinition.Value().Owner(),
                    providerDefinition.Value().CodeLifetime(), nativeType(), false, 0, version);
                CheckResourceTasks(resources, providerDefinition.Value().ResourceHost(), providerDefinition.Value().Owner(),
                    providerDefinition.Value().CodeLifetime(), nativeType(), true, 0, version);
                for (unsigned closure = 1; closure <= 4; ++closure)
                    CheckResourceTasks(resources, providerDefinition.Value().ResourceHost(), providerDefinition.Value().Owner(),
                        providerDefinition.Value().CodeLifetime(), nativeType(), false, closure, version);
            }
            for (bool returning : {false, true})
                CheckResourceTasks(resources, providerDefinition.Value().ResourceHost(), providerDefinition.Value().Owner(),
                    providerDefinition.Value().CodeLifetime(), nativeType(), false, 0, 2, &root, returning);
            checkedNative = true;
        }
        Require(checkedNative, "real provider native declaration metadata missing");
        auto definition = modules.AcquireDefinition(consumer.Value()); Success(definition, "diagnostic consumer definition");
        CheckReadAdmission(resources, definition.Value().ResourceHost(), definition.Value().Owner(), definition.Value().CodeLifetime());
    } else
    {
        auto definition = modules.AcquireDefinition(consumer.Value()); Success(definition, "view consumer definition");
        WorldManager worlds(events); worlds.BindCapabilityContext(modules.Capabilities());
        Success(worlds.GetStaticSystemHost().ProvideContext(modules.Capabilities()), "view context");
        Executor executor; Scheduler scheduler(executor, events);
        Success(scheduler.RegisterRootSystemHost(worlds.GetStaticSystemHost()), "view root");
        Success(scheduler.RegisterScopeProvider(worlds.ScopeProvider()), "view scopes");
        Success(worlds.BindSchedulerTopology(scheduler.TopologyCallbacks()), "view topology");
        Success(scheduler.SetEpochBoundaryHandler({&worlds, [](void*) noexcept {}, [](void*) noexcept {}, {},
            [](void*) noexcept { return true; }}), "view boundary");
        auto world = worlds.CreateWorld("stable view consumer", ValidationMode::Safe, WorldModuleMode::Manual);
        Success(world, "view World");
        auto candidate = worlds.PrepareInstall(world.Value(), definition.Value().Owner(), definition.Value().ResourceHost(),
            definition.Value().Descriptor(), definition.Value().CodeLifetime()); Success(candidate, "view candidate");
        auto plan = worlds.BuildCandidatePlan(candidate.Value()); Success(plan, "view prepared graph");
        Success(worlds.Commit(candidate.Value()), "view commit"); worlds.Retire(candidate.Value());
        auto run = scheduler.Run(3); Success(run, "view real callback epochs");
        Require(run.Value().Executed == 3 && run.Value().Failed == 0 && !run.Value().CoreFatal,
            "pure C consumer must borrow and loop over actual owner arrays");
        Require(resources.DiagnosticSnapshot().ActivePayloadLeases == 0, "callback exit returns omitted view guards");
        {
            std::ifstream lines(consumerTrace);
            std::uint32_t index, generation, firstIndex = 0, firstGeneration = 0;
            std::uint64_t revision, firstRevision = 0;
            std::string address, firstAddress; double checksum; unsigned count = 0;
            while (lines >> index >> generation >> revision >> address >> checksum) {
                Require(checksum == 60, "C loop must produce the same five-vertex checksum");
                if (!count) { firstIndex = index; firstGeneration = generation; firstRevision = revision; firstAddress = address; }
                Require(index == firstIndex && generation == firstGeneration && revision == firstRevision && address == firstAddress,
                    "ordinary callbacks share one unchanged buffer/identity/revision");
                ++count;
            }
            Require(count == 3, "three real C callbacks must record their direct access result");
        }
        const auto afterRun = readTrace();
        Require(std::count(afterRun.begin(), afterRun.end(), 'D') == 1 &&
            std::count(afterRun.begin(), afterRun.end(), 'V') == 6 &&
            std::count(afterRun.begin(), afterRun.end(), 'v') == 6 && afterRun.find('!') == std::string::npos,
            "two guards per callback must return once without redecoding or buffer changes");
        {
            // Supplemental core-only interleave on the same actual DSO-owned
            // payload. The real C callback chain above remains the public proof.
            const LogicalCommandId command{902, 1, 1};
            auto scope = CreateResourceLoadScope(definition.Value().ResourceHost(), definition.Value().Owner(),
                command, definition.Value().CodeLifetime()); Success(scope, "old-view test scope");
            TyeAbiResourceLoadRequestV1 request{};
            request.StructSize = sizeof(request); request.Policy = TYE_ABI_RESOURCE_LOAD_SHARED_READ_ONLY;
            request.StableType = StableTypeIdOf<fake_data::Mesh>(); request.Address = {"shared.fbx", 10};
            auto shared = scope.Value()->Declare(request); Success(shared, "old-view shared demand");
            request.Policy = TYE_ABI_RESOURCE_LOAD_INDEPENDENT;
            auto independent = scope.Value()->Declare(request); Success(independent, "old-view independent demand");
            TyeAbiResourceViewRequestV1 view{};
            view.StructSize = sizeof(view); view.StableType = request.StableType; view.Access = TYE_ABI_ACCESS_READ;
            view.Key = {TEST_MESH_VIEW_ID, TEST_MESH_VIEW_HASH, 1, 0}; view.Acquisition = shared.Value();
            Success(scope.Value()->DeclareView(view), "old-view read binding");
            view.Acquisition = independent.Value();
            Success(scope.Value()->DeclareView(view), "independent-view read binding");
            Success(scope.Value()->Prepare(), "old-view prepare");
            const abi::ExecutionContextIdentity execution{902, 1, command.Host, command.Slot, command.Generation};
            auto old = scope.Value()->BorrowView(shared.Value(), execution); Success(old, "old view borrow");
            const auto oldToken = abi::ResourceLeaseToken{old.Value().Token.Id, old.Value().Token.Provider};
            const auto oldAddress = old.Value().Arrays[0].Data;
            const auto oldRevision = old.Value().PayloadRevision;
            auto otherExecution = execution; ++otherExecution.Epoch;
            Require(!scope.Value()->QueryView(oldToken, otherExecution) && !scope.Value()->ReleaseView(oldToken, otherExecution),
                "an unrelated execution cannot query or return a live view");
            checkFailurePrefixes(*scope.Value(), shared.Value(), execution, oldToken, 1);
            checkViewRaces(*scope.Value(), shared.Value(), execution, oldToken, 1);
            checkViewCancellation(definition.Value().ResourceHost(), definition.Value().Owner(), definition.Value().CodeLifetime(), 1);
            const auto failureBefore = liveAccounting();
            const auto failureCounts = viewCounts();
            Environment("TYE_TEST_VIEW_EXPORT_FAULT", "failure");
            auto failedReader = scope.Value()->BorrowView(shared.Value(), execution);
            Environment("TYE_TEST_VIEW_EXPORT_FAULT", nullptr);
            Require(!failedReader && resources.DiagnosticSnapshot().ActivePayloadLeases == 1 &&
                scope.Value()->QueryView(oldToken, execution).IsSuccess(),
                "failed export returns only its own guard/admission and preserves the existing reader");
            checkFailureAccounting(failureBefore, failureCounts, 1, 1, "failure_with_reader");
            std::ofstream(root / "Assets/shared.fbx") << "8\n";
            Success(resources.PrepareResourceUpdates(), "new source while old view held");
            auto published = resources.TryCommitResourceUpdatesAtEpochBoundary();
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (!published.CommittedSources && std::chrono::steady_clock::now() < deadline) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                published = resources.TryCommitResourceUpdatesAtEpochBoundary();
            }
            Require(published.CommittedSources == 1, "readonly source replacement must not wait for old buffer readers");
            resources.RetireCommittedResourceUpdates();
            auto previous = scope.Value()->QueryView(oldToken, execution); Success(previous, "retained old view query");
            auto current = scope.Value()->BorrowView(shared.Value(), execution); Success(current, "new view borrow");
            auto isolated = scope.Value()->BorrowView(independent.Value(), execution); Success(isolated, "independent view after update");
            Require(previous.Value().PayloadRevision == oldRevision && previous.Value().Arrays[0].Data == oldAddress &&
                previous.Value().Arrays[0].Count == 5 && current.Value().Arrays[0].Count == 8 &&
                current.Value().PayloadRevision == oldRevision + 1 && current.Value().Arrays[0].Data != oldAddress &&
                current.Value().Resource.Index == previous.Value().Resource.Index &&
                current.Value().Resource.Generation == previous.Value().Resource.Generation &&
                isolated.Value().Arrays[0].Count == 5 && isolated.Value().Resource.Index != previous.Value().Resource.Index,
                "same shared Handle preserves old buffer/revision while new borrow sees new source; independent Load stays unchanged");
            const auto* vertices = static_cast<const TestViewVertex*>(previous.Value().Arrays[0].Data);
            double sum = 0;
            for (std::uint64_t i = 0; i < previous.Value().Arrays[0].Count; ++i) sum += vertices[i].X + vertices[i].Y + vertices[i].Z;
            Require(sum == 60, "old backing buffer contents must remain intact after publication and retirement pump");
            scope.Value()->EndExecution(execution);
            Require(!scope.Value()->QueryView(oldToken, execution) && resources.DiagnosticSnapshot().ActivePayloadLeases == 0,
                "all retained old/current/independent view guards finish on their original execution");
            // This is the same prepared consumer binding throughout provider
            // rejection and additive upgrade: no re-Bind hides incompatibility.
            const auto providerGeneration = modules.GetCodeGeneration(provider.Value());
            const auto currentRevision = current.Value().PayloadRevision;
            for (const char* mode : {"missing", "hash", "layout", "duplicate"}) {
                Environment("TYE_TEST_VIEW_CONTRACT_MODE", mode);
                auto rejected = modules.PrepareReload(provider.Value());
                Environment("TYE_TEST_VIEW_CONTRACT_MODE", nullptr);
                Require(!rejected, "incompatible or duplicate view contracts must reject candidate preparation");
                if (std::string_view(mode) != "duplicate")
                    Require(rejected.GetError().Code() == "resource.codec_view_incompatible",
                        "view removal/hash/layout changes must fail in the original codec transaction");
                modules.DrainCommittedRetirements();
                auto retained = scope.Value()->BorrowView(shared.Value(), execution);
                Success(retained, "unchanged binding after rejected provider upgrade");
                Require(modules.GetCodeGeneration(provider.Value()) == providerGeneration &&
                    retained.Value().PayloadRevision == currentRevision &&
                    retained.Value().Arrays[0].Data == current.Value().Arrays[0].Data &&
                    retained.Value().Arrays[0].Count == 8,
                    "rejected provider must preserve generation, actual buffer and revision without re-Bind");
                scope.Value()->EndExecution(execution);
            }
            Environment("TYE_TEST_VIEW_CONTRACT_MODE", "additional");
            auto replacement = modules.PrepareReload(provider.Value());
            Environment("TYE_TEST_VIEW_CONTRACT_MODE", nullptr);
            Success(replacement, "same ViewId additional version candidate");
            Success(modules.PreflightReload(replacement.Value()), "view additive provider preflight");
            Require(modules.CommitReload(replacement.Value()), "view additive provider publication");
            auto upgraded = scope.Value()->BorrowView(shared.Value(), execution);
            Success(upgraded, "existing v1 binding after additive provider publication");
            Require(upgraded.Value().PayloadRevision == currentRevision + 1 && upgraded.Value().Arrays[0].Count == 8 &&
                upgraded.Value().Resource.Index == current.Value().Resource.Index &&
                upgraded.Value().Resource.Generation == current.Value().Resource.Generation,
                "v1 consumer retains identity across a provider that adds v2");
            scope.Value()->EndExecution(execution);
            {
                auto v2Scope = CreateResourceLoadScope(definition.Value().ResourceHost(), definition.Value().Owner(),
                    {903, 1, 1}, definition.Value().CodeLifetime()); Success(v2Scope, "new v2 consumer scope");
                request.Policy = TYE_ABI_RESOURCE_LOAD_SHARED_READ_ONLY;
                auto v2Load = v2Scope.Value()->Declare(request); Success(v2Load, "v2 shared demand");
                view.Acquisition = v2Load.Value(); view.Key.Version = 2; view.Key.LayoutHash ^= 1;
                Success(v2Scope.Value()->DeclareView(view), "explicit v2 view contract");
                Success(v2Scope.Value()->Prepare(), "v2 prepares independently of existing v1 binding");
                const abi::ExecutionContextIdentity v2Execution{903, 1, 903, 1, 1};
                auto v2 = v2Scope.Value()->BorrowView(v2Load.Value(), v2Execution); Success(v2, "v2 view borrow");
                checkFailurePrefixes(*v2Scope.Value(), v2Load.Value(), v2Execution,
                    {v2.Value().Token.Id, v2.Value().Token.Provider}, 2);
                checkViewRaces(*v2Scope.Value(), v2Load.Value(), v2Execution,
                    {v2.Value().Token.Id, v2.Value().Token.Provider}, 2);
                checkViewCancellation(definition.Value().ResourceHost(), definition.Value().Owner(), definition.Value().CodeLifetime(), 2);
                Require(v2.Value().Arrays[0].Count == 8 &&
                    v2.Value().PayloadRevision == upgraded.Value().PayloadRevision &&
                    v2.Value().Resource.Index == upgraded.Value().Resource.Index,
                    "v1 and v2 describe the same canonical instance and revision");
                v2Scope.Value()->EndExecution(v2Execution);
            }
            Require(!modules.RetireReload(replacement.Value()), "independent old payload retains old provider");
            // Exercise the real C payload lease writer against the same DSO-
            // owned independent payload after the existing view lifecycle
            // assertions have finished. Readers and writer must serialize on
            // the owner payload lock while vector mutations publish revision.
            {
                const auto mutableReaderA = scope.Value()->BorrowView(independent.Value(), execution);
                const auto mutableReaderB = scope.Value()->BorrowView(independent.Value(), execution);
                Success(mutableReaderA, "first independent view reader");
                Success(mutableReaderB, "second independent view reader");
                if (mutableReaderA && mutableReaderB) {
                    auto independentIdentity = scope.Value()->Resolve(independent.Value());
                    Success(independentIdentity, "resolve mutable view identity");
                    auto leases = resources.PayloadLeaseHostApi();
                    abi::ResourceLeaseRequest writeRequest{};
                    writeRequest.StructSize = sizeof(writeRequest); writeRequest.Access = abi::AccessMode::Write;
                    writeRequest.Type = request.StableType;
                    writeRequest.Resource = {independentIdentity.Value().Resource.Index, independentIdentity.Value().Resource.Generation};
                    writeRequest.ExpectedPayloadRevision = independentIdentity.Value().PayloadRevision;
                    writeRequest.PayloadSize = sizeof(fake_data::Mesh); writeRequest.PayloadAlignment = alignof(fake_data::Mesh);
                    writeRequest.Execution.CommandHost = execution.CommandHost;
                    writeRequest.Execution.CommandSlot = execution.CommandSlot;
                    writeRequest.Execution.CommandGeneration = execution.CommandGeneration;
                    abi::ResourceAccessBindingView writeBinding{.StructSize = sizeof(writeBinding)};
                    abi::ModuleError writeError{};
                    Require(leases.Declare(leases.Context, &writeRequest, &writeBinding, &writeError),
                        "declare existing C write entry for independent owner payload");
                    writeRequest.Execution.ExecutionSet = execution.ExecutionSet;
                    writeRequest.Execution.Epoch = execution.Epoch;
                    abi::ResourcePayloadView rejectedWrite{.StructSize = sizeof(rejectedWrite)};
                    Require(!leases.Borrow(leases.Context, writeBinding.Token, &writeRequest, &rejectedWrite, &writeError) &&
                        std::string(writeError.Code) == "resource.lease_busy",
                        "two live view readers exclude the existing C write entry");
                    const auto readerAToken = abi::ResourceLeaseToken{
                        mutableReaderA.Value().Token.Id, mutableReaderA.Value().Token.Provider};
                    const auto readerBToken = abi::ResourceLeaseToken{
                        mutableReaderB.Value().Token.Id, mutableReaderB.Value().Token.Provider};
                    Success(scope.Value()->ReleaseView(readerAToken, execution), "release first independent reader");
                    auto retainedReader = scope.Value()->QueryView(readerBToken, execution);
                    Success(retainedReader, "query second independent reader after first release");
                    Require(retainedReader.Value().Arrays[0].Data == mutableReaderB.Value().Arrays[0].Data &&
                        retainedReader.Value().Arrays[0].Count == mutableReaderB.Value().Arrays[0].Count,
                        "second reader retains its actual address and extent after first release");
                    rejectedWrite = {.StructSize = sizeof(rejectedWrite)}; writeError = {};
                    Require(!leases.Borrow(leases.Context, writeBinding.Token, &writeRequest, &rejectedWrite, &writeError) &&
                        std::string(writeError.Code) == "resource.lease_busy",
                        "the remaining view reader still excludes the C write entry");
                    Success(scope.Value()->ReleaseView(readerBToken, execution), "release final independent reader");
                    abi::ResourcePayloadView writer{.StructSize = sizeof(writer)}; writeError = {};
                    Require(leases.Borrow(leases.Context, writeBinding.Token, &writeRequest, &writer, &writeError),
                        "the C write entry succeeds after the final view reader returns");
                    const auto expectedRevision = writeRequest.ExpectedPayloadRevision + 1;
                    Require(writer.Payload != nullptr && writer.PayloadRevision == writeRequest.ExpectedPayloadRevision,
                        "the owner C writer returns the checked payload without exposing a host-side native cast");
                    Require(leases.Release(leases.Context, writer.Token, &writeError),
                        "release C write lease publishes the revision without host object access");
                    Require(leases.Release(leases.Context, writeBinding.Token, &writeError),
                        "release C write binding");
                    auto changed = scope.Value()->BorrowView(independent.Value(), execution);
                    Success(changed, "borrow independent view after C write");
                    Require(changed.Value().PayloadRevision == expectedRevision && changed.Value().Arrays[0].Count == 5,
                        "C writer release is visible with a new revision while owner mutations stay inside the provider DSO");
                    Success(scope.Value()->ReleaseView(
                        abi::ResourceLeaseToken{changed.Value().Token.Id, changed.Value().Token.Provider}, execution),
                        "release post-write independent reader");
                }
            }
        }
        if (std::getenv("TYE_TEST_VIEW_SHAPE")) {
            Environment("TYE_TEST_VIEW_BAD_INDEX", "1");
            std::ofstream(root / "Assets/shared.fbx") << "6\n";
            Success(resources.PrepareResourceUpdates(), "prepare malformed view payload");
            auto malformedPublication = resources.TryCommitResourceUpdatesAtEpochBoundary();
            const auto malformedDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (!malformedPublication.CommittedSources && std::chrono::steady_clock::now() < malformedDeadline) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                malformedPublication = resources.TryCommitResourceUpdatesAtEpochBoundary();
            }
            Require(malformedPublication.CommittedSources == 1, "malformed view source must publish for callback validation");
            resources.RetireCommittedResourceUpdates();
            auto malformedRun = scheduler.Run(1);
            Success(malformedRun, "malformed view callback epoch");
            Require(malformedRun.Value().Failed != 0 && !malformedRun.Value().CoreFatal &&
                resources.DiagnosticSnapshot().ActivePayloadLeases == 0,
                "valid buffers with an incorrect index must fail the C data check after cleanup");
            Environment("TYE_TEST_VIEW_BAD_INDEX", nullptr);
            std::ofstream(root / "Assets/shared.fbx") << "7\n";
            Success(resources.PrepareResourceUpdates(), "prepare valid view payload recovery");
            auto recoveredPublication = resources.TryCommitResourceUpdatesAtEpochBoundary();
            const auto recoveredDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (!recoveredPublication.CommittedSources && std::chrono::steady_clock::now() < recoveredDeadline) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                recoveredPublication = resources.TryCommitResourceUpdatesAtEpochBoundary();
            }
            Require(recoveredPublication.CommittedSources == 1, "valid view recovery source must publish");
            resources.RetireCommittedResourceUpdates();
            auto recoveredRun = scheduler.Run(1);
            Success(recoveredRun, "valid view callback recovery epoch");
            Require(recoveredRun.Value().Failed == 0 && !recoveredRun.Value().CoreFatal &&
                resources.DiagnosticSnapshot().ActivePayloadLeases == 0,
                "normal view input must recover after the data-only callback failure");
        }
        resources.PumpScopedLoads();
        for (const char* fault : {"failure", "extent", "overflow", "layout"}) {
            const auto before = liveAccounting();
            const auto counts = viewCounts();
            Environment("TYE_TEST_VIEW_EXPORT_FAULT", fault);
            auto refused = scheduler.Run(1); Success(refused, "view export rejection epoch");
            Require(refused.Value().Failed != 0 && !refused.Value().CoreFatal && resources.DiagnosticSnapshot().ActivePayloadLeases == 0,
                "export refusal must return its guard without half admission");
            checkFailureAccounting(before, counts, 1, 1, fault);
        }
        Environment("TYE_TEST_VIEW_EXPORT_FAULT", nullptr);
        const auto tokenBefore = liveAccounting();
        const auto tokenCounts = viewCounts();
        resource_manager_test::FailNextPayloadLeaseAllocation(resource_manager_test::PayloadLeaseAllocationFailure::LeaseToken);
        auto refused = scheduler.Run(1); Success(refused, "view token refusal epoch");
        Require(refused.Value().Failed != 0 && resources.DiagnosticSnapshot().ActivePayloadLeases == 0,
            "post-export insertion failure returns guard and lock");
        checkFailureAccounting(tokenBefore, tokenCounts, 1, 1, "LeaseToken");
        auto recovered = scheduler.Run(1); Success(recovered, "view recovery epoch");
        Require(recovered.Value().Failed == 0 && !recovered.Value().CoreFatal, "next ordinary callback recovers without hidden state");
        const auto final = readTrace();
        Require(std::count(final.begin(), final.end(), 'V') == std::count(final.begin(), final.end(), 'v') && final.find('!') == std::string::npos,
            "every successful or failed export guard is returned exactly once");
        // Run the provider's own C callback with its C++ owner helper. This
        // uses a fresh independent acquisition and keeps all native STL
        // mutation inside the provider DSO; the consumer above remains the
        // stable C view proof.
        auto providerDefinition = modules.AcquireDefinition(provider.Value());
        Success(providerDefinition, "native owner provider definition");
        auto ownerWorld = worlds.CreateWorld("provider native owner", ValidationMode::Safe, WorldModuleMode::Manual);
        Success(ownerWorld, "native owner World");
        Success(worlds.GetWorldSystemHost(ownerWorld.Value())->ProvideContext(modules.Capabilities()),
            "native owner World capability context");
        const auto nativeResultTrace = root / "native-owner.trace";
        Environment("TYE_TEST_NATIVE_OWNER", "1");
        Environment("TYE_TEST_NATIVE_PREPARED", "1");
        Environment("TYE_TEST_NATIVE_RESULT_TRACE", nativeResultTrace.c_str());
        auto ownerCandidate = worlds.PrepareInstall(ownerWorld.Value(), providerDefinition.Value().Owner(),
            providerDefinition.Value().ResourceHost(), providerDefinition.Value().Descriptor(),
            providerDefinition.Value().CodeLifetime());
        Success(ownerCandidate, "native owner provider candidate");
        auto ownerPlan = worlds.BuildCandidatePlan(ownerCandidate.Value());
        Success(ownerPlan, "native owner provider graph");
        Success(worlds.Commit(ownerCandidate.Value()), "native owner provider commit");
        worlds.Retire(ownerCandidate.Value());
        auto ownerRun = scheduler.Run(1);
        Success(ownerRun, "provider owner callback epoch");
        Require(ownerRun.Value().Executed != 0 && ownerRun.Value().Failed == 0 && !ownerRun.Value().CoreFatal,
            "provider owner callback must complete through the real Scheduler chain");
        Require(resources.DiagnosticSnapshot().ActivePayloadLeases == 0,
            "provider owner callback must leave no native or view lease after Finish");
        Environment("TYE_TEST_NATIVE_OWNER", nullptr);
        Environment("TYE_TEST_NATIVE_PREPARED", nullptr);
        Environment("TYE_TEST_NATIVE_RESULT_TRACE", nullptr);
        {
            std::ifstream lines(nativeResultTrace);
            unsigned succeeded = 0, twoReaderBusy = 0, oneReaderBusy = 0, vertexCount = 0, indexCount = 0;
            std::uint64_t revision = 0, address = 0, resourceIndex = TYE_ABI_INVALID_INDEX, resourceGeneration = 0;
            Require(bool(lines >> succeeded >> twoReaderBusy >> oneReaderBusy >> vertexCount >> indexCount >>
                revision >> address >> resourceIndex >> resourceGeneration),
                "provider owner callback must persist its fixed C result");
            Require(succeeded == 1 && twoReaderBusy == 1 && oneReaderBusy == 1 && vertexCount > 1 && indexCount == 3 &&
                revision != 0 && address != 0 && resourceIndex != TYE_ABI_INVALID_INDEX && resourceGeneration != 0,
                "provider owner result must prove reader exclusion and in-lease STL mutation");
        }
        const auto busy = modules.PreflightUnload(provider.Value());
        Require(!busy && busy.GetError().Code() == "module.generation_busy", "view payload must pin actual provider generation");
        Success(scheduler.ClearEpochBoundaryHandler(&worlds), "view clear boundary");
        worlds.UnbindSchedulerTopology(&scheduler);
    }
    resources.PumpScopedLoads(); modules.DrainCommittedRetirements();
    Success(modules.ShutdownModuleAtEpochBoundary(consumer.Value()), "view consumer shutdown");
    Success(modules.ShutdownModuleAtEpochBoundary(provider.Value()), "view provider shutdown");
    const auto final = readTrace();
    Require(final.find('R') != std::string::npos && final.back() == 'X' && final.find('!') == std::string::npos,
        "actual buffers and payload destroy before provider Context");
    if (admissionDiagnostic) {
        // Original read-admission path: 3 guards. Each of two Command contracts:
        // 2 lock-boundary guards + 5 epochs * (old + failed Export + token failure + live View).
        // Each View Task contract: 8 parent Command guards, 9 invoked Tasks
        // (six nested/parent, one late, Prepare and Revoke), four guards each.
        // Three readonly nested children per contract borrow their own View
        // while parent View stays live; two pure-View barriers add one each.
        // LOAD/LEASE View alias shapes each borrow/release two original guards.
        // The newly published World may be suspended at its first boundary.
        // Count one exported/released guard per successful public View callback;
        // the fixture separately proves two more Runs after candidate failure.
        const auto expectedGuards = 3 + 2 * (2 + 5 * 4) + 2 * (8 + 9 * 4 + 3) + 2 + 2 * 2 + incrementalViewGuards;
        Require(std::count(final.begin(), final.end(), 'D') == std::count(final.begin(), final.end(), 'R') &&
            std::count(final.begin(), final.end(), 'V') == expectedGuards && std::count(final.begin(), final.end(), 'v') == expectedGuards &&
            resources.DiagnosticSnapshot().ActivePayloadLeases == 0,
            "diagnostic owner must release all payloads, expected guards and provider pins: " + final);
        std::cout << "admission owner=" << final << '\n';
    }
}
}

#include "tests/benchmarks/AccessTaskBenchmark.inc"

int main(int argc, char** argv) {
    if (argc != 5 && argc != 6 && argc != 7 && argc != 8 && argc != 9) return 2;
    const auto root = std::filesystem::temp_directory_path() / ("tye-resource-load-module-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    struct Cleanup {
        std::filesystem::path Root;
        ~Cleanup() {
            Environment("TYE_TEST_RESOURCE_LOAD_ADDRESS", nullptr);
            Environment("TYE_TEST_RESOURCE_LOAD_TYPE", nullptr);
            Environment("TYE_TEST_CODEC_TRACE", nullptr);
            Environment("TYE_TEST_CODEC_RELEASE", nullptr);
            Environment("TYE_TEST_CODEC_FAIL_START", nullptr);
            Environment("TYE_TEST_CODEC_FAIL_DECODE", nullptr);
            Environment("TYE_TEST_NATIVE_PREPARED", nullptr);
            Environment("TYE_TEST_STABLE_VIEW", nullptr);
            Environment("TYE_TEST_VIEW_CONSUMER_TRACE", nullptr);
            Environment("TYE_TEST_VIEW_COLD", nullptr);
            Environment("TYE_TEST_VIEW_SHAPE", nullptr);
            Environment("TYE_TEST_NATIVE_RESULT_TRACE", nullptr);
            Environment("TYE_TEST_VIEW_EXPORT_FAULT", nullptr);
            Environment("TYE_TEST_VIEW_CONTRACT_MODE", nullptr);
            Environment("TYE_TEST_VIEW_BAD_INDEX", nullptr);
            std::error_code error; std::filesystem::remove_all(Root, error);
        }
    } cleanup{root};
    try {
        if (argc == 6 && std::string_view(argv[5]) == "--access-cost") {
            access_cost::Run(root, argv);
            return 0;
        }
        if (argc == 6 && std::string_view(argv[5]) == "--occupation-identities") {
            RunConfigurationView(root / "occupation-max", argv, true, true);
            RunConfigurationView(root / "task-max", argv, true, false);
            return 0;
        }
        if (argc == 7 && (std::string_view(argv[5]) == "--h-view-c" || std::string_view(argv[5]) == "--h-view-cpp")) {
            cleanup.Root.clear();
            std::cout << "H evidence root=" << root << '\n';
            RunHBenchmark(root, argv, std::string_view(argv[5]) == "--h-view-c");
            return 0;
        }
        if (argc == 7 && (std::string_view(argv[5]) == "--g-view-c" || std::string_view(argv[5]) == "--g-view-cpp")) {
            // Preserve inputs and raw evidence on both success and first failure.
            cleanup.Root.clear();
            std::cout << "G evidence root=" << root << '\n';
            RunGEvidence(root, argv, std::string_view(argv[5]) == "--g-view-c");
            return 0;
        }
        if (argc == 9 && std::string_view(argv[6]) == "--prepare-host") {
            RunProjectColdView(argv[8], argv, "", true);
            return 0;
        }
        if (argc == 8 && std::string_view(argv[6]) == "--sdk-cold-start") {
            for (const auto failure : {"", "codec", "missing", "decode"})
                RunProjectColdView(root / (*failure ? failure : "success"), argv, failure);
            return 0;
        }
        if(argc==8 && std::string_view(argv[6])=="--sdk-cold-stop-resource"){
            RunProjectColdView(root/"stop-resource",argv,"",false,1);
            RunProjectColdView(root/"stop-pending-resource",argv,"",false,2);return 0;
        }
        if (argc == 6 && std::string_view(argv[5]) == "--cold-start") {
            TestColdAdmission(true, false);
            TestColdAdmission(false, false);
            TestColdAdmission(false, true);
            RunColdStartup(root / "world", argv, false, -1);
            RunColdStartup(root / "static", argv, true, -1);
            RunColdStartup(root / "no-resources", argv, false, -1, true);
            for (int phase = 0; phase != 6; ++phase)
                RunColdStartup(root / ("failure-" + std::to_string(phase)), argv, false, phase);
            RunColdStartup(root / "blocked-proof", argv, false, 7);
            for (int phase = 8; phase != 12; ++phase)
                RunColdStartup(root / ("real-failure-" + std::to_string(phase)), argv, false, phase);
            return 0;
        }
        if (argc == 7 && std::string_view(argv[5]) == "--handle-view") {
            cleanup.Root.clear(); std::cout << "Handle View evidence root=" << root << '\n';
            Environment("TYE_TEST_ACCESS_LOAD_VIEW", "1"); Environment("TYE_TEST_CODEC_STATIC", "1");
            Environment("TYE_TEST_HANDLE_VIEW", "1");
            std::array<std::uint64_t, 5> positive{}, negative{};
            Environment("TYE_TEST_HANDLE_POSITIVE_ONLY", "1");
            RunSdkView(root / "positive", argv, 5, false, &positive);
            Environment("TYE_TEST_HANDLE_POSITIVE_ONLY", nullptr);
            RunSdkView(root / "negative", argv, 5, false, &negative);
            Require(positive == negative, "rejected declarations changed original Binding Resource/Graph charges or count");
            std::cout << "cross-owner valid-only / negative paired Binding accounting:";
            for (auto value : negative) std::cout << ' ' << value;
            std::cout << '\n'; return 0;
        }
        if (argc == 7 && std::string_view(argv[5]) == "--typed-cost") {
            cleanup.Root.clear(); std::cout << "Typed cost evidence root=" << root << '\n';
            Environment("TYE_TEST_ACCESS_LOAD_VIEW", "1"); Environment("TYE_TEST_CODEC_STATIC", "1");
            Environment("TYE_TEST_TYPED_RESOURCE", "1"); Environment("TYE_TEST_TYPED_COST", "1");
            RunSdkView(root, argv); return 0;
        }
        if (argc == 7 && std::string_view(argv[5]) == "--typed-reload") {
            cleanup.Root.clear(); std::cout << "Typed reload evidence root=" << root << '\n';
            Environment("TYE_TEST_ACCESS_LOAD_VIEW", "1"); Environment("TYE_TEST_CODEC_STATIC", "1");
            Environment("TYE_TEST_TYPED_RESOURCE", "1"); Environment("TYE_TEST_TYPED_RELOAD", "1");
            RunSdkView(root, argv); return 0;
        }
        if (argc == 7 && std::string_view(argv[5]) == "--typed-lifecycle") {
            cleanup.Root.clear();
            std::cout << "Typed lifecycle evidence root=" << root << '\n';
            Environment("TYE_TEST_ACCESS_LOAD_VIEW", "1"); Environment("TYE_TEST_CODEC_STATIC", "1");
            Environment("TYE_TEST_TYPED_RESOURCE", "1");
            for (const auto* mode : {"queued-cancel", "running-cancel", "boundary-abort", "source-drain"}) {
                Environment("TYE_TEST_TYPED_LIFECYCLE", mode);
                RunSdkView(root / mode, argv);
            }
            return 0;
        }
        if (argc == 7 && (std::string_view(argv[5]) == "--access-load-view" || std::string_view(argv[5]) == "--typed-resource")) {
            cleanup.Root.clear();
            std::cout << "Resource Access evidence root=" << root << '\n';
            Environment("TYE_TEST_ACCESS_LOAD_VIEW", "1");
            Environment("TYE_TEST_CODEC_STATIC", "1");
            Environment("TYE_TEST_TYPED_RESOURCE", std::string_view(argv[5]) == "--typed-resource" ? "1" : nullptr);
            RunSdkView(root, argv);
            Environment("TYE_TEST_TYPED_RESOURCE", nullptr);
            Environment("TYE_TEST_CODEC_STATIC", nullptr);
            Environment("TYE_TEST_ACCESS_LOAD_VIEW", nullptr);
            return 0;
        }
        if (argc == 7 && std::string_view(argv[5]) == "--sdk-view") {
            RunSdkView(root, argv);
            return 0;
        }
        if (argc == 7 && std::string_view(argv[5]) == "--stable-view") {
            RunConfigurationView(root / "configuration", argv);
            RunStableView(root, argv);
            RunStableViewShutdown(root / "shutdown", argv);
            return 0;
        }
        if (argc == 7 && (std::string_view(argv[5]) == "--admission-facility-create" ||
                          std::string_view(argv[5]) == "--admission-facility-submit")) {
            AdmissionFacilityProbe = std::string_view(argv[5]) == "--admission-facility-create" ? "create" : "submit";
            RunStableView(root, argv, true, true);
            throw std::runtime_error("admission facility probe did not reach its real route");
        }
        if (argc == 7 && std::string_view(argv[5]) == "--admission-drain") {
            cleanup.Root.clear(); RunStableView(root, argv, true, true); return 0;
        }
        if (argc == 8 && std::string_view(argv[5]) == "--scope-facility") {
            ScopeFacilityRoute = argv[7];
            RunStableView(root, argv, true);
            throw std::runtime_error("Scope facility probe did not reach its real route");
        }
        if (argc == 7 && std::string_view(argv[5]) == "--admission-diagnostic") {
            RunStableView(root, argv, true);
            return 0;
        }
        const bool moduleCodec = argc == 6 && std::string_view(argv[5]) == "--module-codec";
        Run(root, argv, moduleCodec);
        if (moduleCodec) Run(root / "local-fallback", argv, true, true);
        if (moduleCodec) RunUpgrade(root / "upgrade", argv);
    }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    return 0;
}
