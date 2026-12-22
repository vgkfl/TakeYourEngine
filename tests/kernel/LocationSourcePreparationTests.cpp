#include <WorldManager/include/coreOnly/tye/world/WorldManager.hpp>
#include <WorldManager/include/coreOnly/tye/world/LocationObjectConstruction.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldManagerTestHooks.hpp>
#include <WorldManager/include/coreOnly/tye/world/OwnedSourceSnapshot.hpp>
#include <WorldManager/control/WorldSourcePlanPrivate.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManifestLoader.hpp>
#include <common/include/coreOnly/tye/common/NativeLibrary.hpp>
#include "../fixtures/ModuleProtocolTestHost.hpp"
#include "../fixtures/LocationSourceFixture.h"
#include "../fixtures/LocationBridgeFixture.hpp"
#include "../fixtures/LocalResourceCodecs.hpp"
#include "../fixtures/TestHostInterfaceSupport.hpp"
#include "FakeFBX/include/Data/tye/fake_fbx/FakeFbxData.hpp"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <array>
#include <algorithm>
#include <optional>
#include <string>
#include <vector>
#include <cstdint>
#include <thread>
#include <cstdlib>
#include <new>
#if defined(_WIN32)
#include <malloc.h>
#endif
#include <future>
#include <condition_variable>
#include <oneapi/tbb/global_control.h>
#include <oneapi/tbb/version.h>
#include "../fixtures/W4CostAttestation.hpp"
#include <Executor/include/coreOnly/tye/execution/CommandPlacementGrant.hpp>
#include <Executor/include/coreOnly/tye/executor/Executor.hpp>
#include <Executor/include/coreOnly/tye/executor/GraphCompileTestHooks.hpp>
#include <Executor/include/coreOnly/tye/executor/AsyncTaskGroupRuntime.hpp>
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeDiagnosticSnapshot.hpp>
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeControl.hpp>
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeChangeCoordinator.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/Scheduler.hpp>
using namespace tye;
namespace {
std::atomic<const void*> WatchedCandidateState{nullptr};
std::atomic<bool> CandidateStateFreed{false}, CandidateRefundAfterFree{false};
std::atomic<const BudgetLedger*> CandidateBudgetLedger{nullptr};
std::atomic<std::uint64_t> CandidateBudgetId{0};
std::atomic<unsigned> CandidateRefunds{0};
const ModulePlanBudgetState* SnapshotBudgetAtFree = nullptr;
std::uint64_t SnapshotBytesAtFree = 0;
std::weak_ptr<const void> SnapshotCodeAtFree;
bool SnapshotCodeLiveAtFree = false;
struct PlanAllocation { void* Data = nullptr; std::size_t Size = 0; };
thread_local std::array<PlanAllocation, 4096> PlanAllocations{};
thread_local bool TracePlanAllocations = false, PlanAllocationOverflow = false;
bool ObserveCandidateStorage = false;
bool ObservePreparationStorage = false;
bool ObserveQuiesceStorage = false, QuiesceObserveTarget = false, QuiesceKeepWeak = false;
unsigned QuiesceStorageObservations = 0, QuiesceStorageEarlyRefunds = 0, QuiesceStorageWeakDelays = 0;
unsigned PreparationStorageObservations = 0, PreparationStorageEarlyRefunds = 0,
    PreparationStorageWeakDelays = 0;
bool ObserveFailedLocationStorage = false;
unsigned FailedLocationStorageObservations = 0, FailedLocationEarlyRefunds = 0;
unsigned CandidateStorageObservations = 0, CandidateStorageEarlyRefunds = 0;
void ObserveCandidateRefund(const BudgetLedger* ledger, std::uint64_t id, BudgetReservationState) noexcept {
    if (CandidateBudgetLedger.load(std::memory_order_acquire) != ledger ||
        CandidateBudgetId.load(std::memory_order_acquire) != id) return;
    CandidateRefundAfterFree.store(CandidateStateFreed.load(std::memory_order_acquire), std::memory_order_relaxed);
    CandidateRefunds.fetch_add(1, std::memory_order_release);
}
void FreeCandidateObserved(void* pointer, bool aligned = false) noexcept {
    if (TracePlanAllocations)
        for (auto& allocation : PlanAllocations)
            if (allocation.Data == pointer) allocation = {};
    auto expected = static_cast<const void*>(pointer);
    const bool observed = pointer && WatchedCandidateState.compare_exchange_strong(expected, nullptr);
    if (observed && SnapshotBudgetAtFree) {
        SnapshotBytesAtFree = SnapshotBudgetAtFree->Bytes;
        SnapshotCodeLiveAtFree = !SnapshotCodeAtFree.expired();
    }
#if defined(_WIN32)
    if (aligned) _aligned_free(pointer); else std::free(pointer);
#else
    static_cast<void>(aligned);
    std::free(pointer);
#endif
    if (observed) CandidateStateFreed.store(true, std::memory_order_release);
}
}
void* operator new(std::size_t bytes) {
    if (auto* pointer = std::malloc(bytes ? bytes : 1)) {
        if (TracePlanAllocations) {
            bool recorded = false;
            for (auto& allocation : PlanAllocations)
                if (!allocation.Data) { allocation = {pointer, bytes}; recorded = true; break; }
            if (!recorded) PlanAllocationOverflow = true;
        }
        return pointer;
    }
    throw std::bad_alloc{};
}
void* operator new[](std::size_t bytes) { return ::operator new(bytes); }
void operator delete(void* pointer) noexcept { FreeCandidateObserved(pointer); }
void operator delete[](void* pointer) noexcept { FreeCandidateObserved(pointer); }
void operator delete(void* pointer, std::size_t) noexcept { FreeCandidateObserved(pointer); }
void operator delete[](void* pointer, std::size_t) noexcept { FreeCandidateObserved(pointer); }
void* operator new(std::size_t bytes, std::align_val_t requested) {
    const auto alignment = std::max(std::size_t(requested), sizeof(void*));
    void* pointer = nullptr;
#if defined(_WIN32)
    pointer = _aligned_malloc(bytes ? bytes : 1, alignment);
#else
    if (bytes <= SIZE_MAX - (alignment - 1))
        pointer = std::aligned_alloc(alignment, ((bytes ? bytes : 1) + alignment - 1) / alignment * alignment);
#endif
    if (pointer) return pointer;
    throw std::bad_alloc{};
}
void* operator new[](std::size_t bytes, std::align_val_t alignment) { return ::operator new(bytes, alignment); }
void operator delete(void* pointer, std::align_val_t) noexcept { FreeCandidateObserved(pointer, true); }
void operator delete[](void* pointer, std::align_val_t) noexcept { FreeCandidateObserved(pointer, true); }
void operator delete(void* pointer, std::size_t, std::align_val_t) noexcept { FreeCandidateObserved(pointer, true); }
void operator delete[](void* pointer, std::size_t, std::align_val_t) noexcept { FreeCandidateObserved(pointer, true); }
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " #x "\n"; std::abort(); } } while (0)

// Parallel processes may observe the same clock tick. Claim the directory
// atomically and never share a fixture with another invocation.
static std::filesystem::path CreateFixtureDirectory(const std::string& prefix) {
    const auto base = prefix + std::to_string(LocationDirectory::NowNs()) + "-";
    const auto root = std::filesystem::temp_directory_path();
    for (unsigned i = 0; i < 128; ++i) {
        auto path = root / (base + std::to_string(i));
        if (std::filesystem::create_directory(path)) return path;
    }
    throw std::runtime_error("Could not reserve an isolated fixture directory.");
}
static std::atomic<unsigned> PublishedOwnerWakeAccepted{0};
static std::atomic<unsigned> PublishedOwnerWakeComplete{0};
static std::atomic<unsigned> PublishedOwnerWakeAttempts{0};
static std::atomic<unsigned> PublishedOwnerWakeRejected{0};
static std::atomic<std::uint64_t> PublishedOwnerWakePlanGeneration{0};
static void ObservePublishedOwnerWake(const graph_compile_test::OwnerWakeObservation& wake) noexcept {
    PublishedOwnerWakeAttempts.fetch_add(1, std::memory_order_relaxed);
    if (!wake.Accepted) {
        PublishedOwnerWakeRejected.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    PublishedOwnerWakeAccepted.fetch_add(1, std::memory_order_relaxed);
    if (wake.ExecutionSet && wake.PlanGeneration && wake.Partition && wake.Epoch) {
        PublishedOwnerWakeComplete.fetch_add(1, std::memory_order_relaxed);
        PublishedOwnerWakePlanGeneration.store(wake.PlanGeneration, std::memory_order_relaxed);
    }
}
template<class F> F Symbol(NativeLibrary& library, const char* name) {
    auto result = library.FindSymbol(name); CHECK(result); F f; auto p = result.Value(); std::memcpy(&f, &p, sizeof(f)); return f;
}
struct SourceRootOwner {
    NativeLibrary Library;
    TyeModuleRootV15 Root{};
    ~SourceRootOwner() { if (Root.Destroy) Root.Destroy(Root.Instance); }
};
struct WindowHost {
    EventLog Events;
    WorldManager Worlds{Events};
    std::shared_ptr<LocationDirectory> Directory;
    std::shared_ptr<WindowHost>* Custodian = nullptr;
    static bool Custody(const std::shared_ptr<void>& opaque, WorldManager* w, LocationDirectory* d) noexcept {
        auto self = std::static_pointer_cast<WindowHost>(opaque);
        if (&self->Worlds != w || self->Directory.get() != d || !self->Custodian) return false;
        *self->Custodian = self; return true;
    }
};
static auto BeginQuiesceStorageObservation(const WorldQuiesceTransaction& transaction, BudgetLedger& ledger) {
    CHECK(!PlanAllocationOverflow);
    auto storage = world_test::QuiesceStorageAccess::Capture(transaction, QuiesceObserveTarget);
    CHECK(storage.Storage && storage.Reservation && !storage.Owner.expired());
    const auto address = reinterpret_cast<std::uintptr_t>(storage.Storage);
    const void* allocation = nullptr;
    for (const auto& entry : PlanAllocations) {
        const auto start = reinterpret_cast<std::uintptr_t>(entry.Data);
        if (entry.Data && address >= start && address - start < entry.Size) {
            CHECK(!allocation); allocation = entry.Data;
        }
    }
    CHECK(allocation);
    if (!QuiesceKeepWeak) storage.Owner.reset();
    WatchedCandidateState = allocation;
    CandidateStateFreed = false; CandidateRefundAfterFree = false; CandidateRefunds = 0;
    CandidateBudgetLedger = &ledger; CandidateBudgetId = storage.Reservation;
    budget_ledger_test::SetRetirementHook(&ObserveCandidateRefund);
    return storage;
}
static void FinishQuiesceStorageObservation(world_test::QuiesceStorageAccess::Observation& storage) {
    budget_ledger_test::SetRetirementHook(nullptr);
    CHECK(CandidateRefunds == 1 && storage.Owner.expired());
    ++QuiesceStorageObservations;
    QuiesceStorageEarlyRefunds += !CandidateRefundAfterFree.load();
    QuiesceStorageWeakDelays += !CandidateStateFreed.load();
    storage.Owner.reset();
    CandidateBudgetId = 0; CandidateBudgetLedger = nullptr;
}
static void CancelAndRetrySources(WindowHost& host, BudgetLedger& ledger,
    const std::shared_ptr<LocationDirectory>& directory, TyeAbiOpaqueHandle location,
    std::vector<WorldManager::LocationQuiesceTarget> targets, LocationSourceEvidence& evidence) {
    ResourceManager resources(host.Events, &ledger);
    ModuleManager modules(host.Events, &ledger);
    modules.BindResourceManager(resources);
    Executor executor;
    Scheduler scheduler(executor, host.Events);
    CHECK(scheduler.RegisterRootSystemHost(host.Worlds.GetStaticSystemHost()));
    CHECK(scheduler.RegisterScopeProvider(host.Worlds.ScopeProvider()));
    RuntimeControl runtime(resources, modules, host.Worlds, scheduler, host.Events, {}, &ledger);
    auto started = runtime.Start(RuntimeAssemblyPlan::CoreOnly());
    if (!started) std::cerr << started.GetError().Code() << ": " << started.GetError().Message() << '\n';
    CHECK(started);
    const auto prepare = [&] {
        for (auto& target : targets) {
            auto controller = LocationObjectConstruction::Create(directory, location,
                target.Request.Preparation()->Owner(), LocationObjectConstruction::Kind::System,
                target.Request.Selected()->Id, target.World);
            CHECK(controller); target.Controller = std::move(controller).Value();
        }
        return host.Worlds.PrepareSourceInstall(targets);
    };
    // More rounds than the two-slot registry can hold without actual reclaim.
    // Alternate immediate and delayed final snapshot release. No Shutdown,
    // RequestClose, successful publication or direct retirement pump in loop.
    for (unsigned round = 0; round != 4; ++round) {
        if (ObservePreparationStorage) {
            PlanAllocations.fill({}); PlanAllocationOverflow = false;
            TracePlanAllocations = true;
        }
        auto candidate = prepare(); CHECK(candidate);
        TracePlanAllocations = false;
        std::weak_ptr<const void> preparationOwner;
        if (ObservePreparationStorage) {
            CHECK(!PlanAllocationOverflow);
            auto storage = world_test::CandidateStorageAccess::CapturePreparation(candidate.Value());
            CHECK(storage.Storage && storage.Reservation && !storage.Owner.expired());
            const auto address = reinterpret_cast<std::uintptr_t>(storage.Storage);
            const void* allocation = nullptr;
            for (const auto& entry : PlanAllocations) {
                const auto start = reinterpret_cast<std::uintptr_t>(entry.Data);
                if (entry.Data && address >= start && address - start < entry.Size) {
                    CHECK(!allocation); allocation = entry.Data;
                }
            }
            CHECK(allocation);
            preparationOwner = std::move(storage.Owner);
            if (!(round % 2)) preparationOwner.reset();
            WatchedCandidateState = allocation;
            CandidateStateFreed = false; CandidateRefundAfterFree = false; CandidateRefunds = 0;
            CandidateBudgetLedger = &ledger; CandidateBudgetId = storage.Reservation;
            budget_ledger_test::SetRetirementHook(&ObserveCandidateRefund);
        }
        auto plan = host.Worlds.BuildCandidatePlan(candidate.Value(), &ledger); CHECK(plan);
        auto snapshot = std::move(plan).Value();
        if (!(round % 2)) snapshot.reset();
        if (ObserveCandidateStorage) {
            const auto storage = world_test::CandidateStorageAccess::Capture(candidate.Value());
            CHECK(storage.State && storage.Reservation);
            CandidateStateFreed = false; CandidateRefundAfterFree = false; CandidateRefunds = 0;
            WatchedCandidateState = storage.State; CandidateBudgetLedger = &ledger; CandidateBudgetId = storage.Reservation;
            budget_ledger_test::SetRetirementHook(&ObserveCandidateRefund);
        }
        if ((ObserveCandidateStorage || ObservePreparationStorage) && round == 1) candidate.Value() = WorldChangeCandidate{};
        else if ((ObserveCandidateStorage || ObservePreparationStorage) && round == 2)
            candidate = decltype(candidate)::Failure("test.drop_candidate", "Destroy the original uncommitted wrapper.");
        else host.Worlds.Cancel(candidate.Value());
        CHECK((!candidate || !candidate.Value().IsValid()) && evidence.Destroys == round * 2);
        CHECK(!runtime.PrepareForEpoch().ErrorCode);
        if (snapshot) {
            CHECK(evidence.Destroys == round * 2 && evidence.Live == 2);
            snapshot.reset();
            CHECK(evidence.Destroys == round * 2); // no deleter callbacks
        }
        for (unsigned pass = 0; pass != 2; ++pass) CHECK(!runtime.PrepareForEpoch().ErrorCode);
        CHECK(evidence.Destroys == (round + 1) * 2 && !evidence.Live);
        CHECK(!host.Worlds.HasPendingLocationObjects());
        if (ObservePreparationStorage) {
            budget_ledger_test::SetRetirementHook(nullptr);
            CHECK(CandidateRefunds == 1 && preparationOwner.expired());
            ++PreparationStorageObservations;
            PreparationStorageEarlyRefunds += !CandidateRefundAfterFree.load();
            PreparationStorageWeakDelays += !CandidateStateFreed.load();
            preparationOwner.reset();
            CHECK(CandidateStateFreed && !WatchedCandidateState);
            CandidateBudgetId = 0; CandidateBudgetLedger = nullptr;
        }
        if (ObserveCandidateStorage) {
            budget_ledger_test::SetRetirementHook(nullptr);
            CHECK(CandidateRefunds == 1 && CandidateStateFreed && !WatchedCandidateState);
            ++CandidateStorageObservations;
            CandidateStorageEarlyRefunds += !CandidateRefundAfterFree.load();
            CandidateBudgetId = 0; CandidateBudgetLedger = nullptr;
        }
    }
    auto candidate = prepare(); CHECK(candidate);
    auto plan = host.Worlds.BuildCandidatePlan(candidate.Value(), &ledger); CHECK(plan);
    CHECK(host.Worlds.Commit(candidate.Value()) && host.Worlds.Retire(candidate.Value()));
    for (const auto& target : targets) CHECK(host.Worlds.HasModuleBinding(target.World, target.Request.Preparation()->Owner()));
    host.Worlds.Cancel(candidate.Value());
    for (const auto& target : targets) {
        auto removal = host.Worlds.PrepareUninstall(target.World, target.Request.Preparation()->Owner()); CHECK(removal);
        CHECK(host.Worlds.BuildCandidatePlan(removal.Value(), &ledger));
        CHECK(host.Worlds.Commit(removal.Value()) && host.Worlds.Retire(removal.Value()));
    }
    CHECK(!runtime.PrepareForEpoch().ErrorCode);
    CHECK(evidence.Destroys == 8 && evidence.Live == 2);
    plan = decltype(plan)::Failure("test.release", "release graph after successful retirement");
    CHECK(evidence.Destroys == 8); // last snapshot release is not Destroy
    for (unsigned pass = 0; pass != 2; ++pass) CHECK(!runtime.PrepareForEpoch().ErrorCode);
    CHECK(evidence.Constructs == 10 && evidence.Destroys == 10 && !evidence.Live && !evidence.BadOrder);
    CHECK(!host.Worlds.HasPendingLocationObjects());
    CHECK(runtime.Stop());
}
static void Scenario(const char* servicePath, const char* modulePath, unsigned mode, unsigned failure, bool control, bool execute = false, unsigned runtimeFailure = 0, bool sdk = false, bool launcher = false, unsigned restoreMode = 99, bool reuseRejected = false, unsigned quiesceMode = 0) {
    LocationSourceEvidence evidence{}; evidence.Mode = mode; evidence.Failure = failure; evidence.Control = control;
    evidence.Executable = execute;
    evidence.RuntimeFailure = runtimeFailure;
    evidence.Launcher = launcher;
    evidence.QuiesceMode = quiesceMode;
    const bool runsAfterQuiesce = quiesceMode != 6 && quiesceMode != 7 && quiesceMode != 8;
    const bool candidate = restoreMode != 99;
    evidence.Candidate = candidate; evidence.RestoreMode = restoreMode;
    LocationBridgeEvidence service;
    auto library = NativeLibrary::Open(modulePath); CHECK(library);
    auto root = std::make_shared<SourceRootOwner>(); root->Library = std::move(library).Value();
    std::weak_ptr<const void> codeLifetime = root->Library.CodeLifetime();
    Symbol<void (*)(LocationSourceEvidence*)>(root->Library, "ConfigureLocationSource")(&evidence);
    TyeAbiModuleLoadHost host{}; host.StructSize = sizeof(host); host.AbiVersion = TYE_MODULE_ABI_VERSION; host.ContractHash = TYE_ABI_MODULE_HOST_CONTRACT_HASH;
    auto bootstrap = test::ModuleBootstrap(host); TyeAbiModuleError error{};
    CHECK(Symbol<TyeModuleBootstrapFunctionV1>(root->Library, TYE_MODULE_BOOTSTRAP_ENTRY)(&bootstrap, &root->Root, sizeof(root->Root), &error));
    CHECK(root->Root.Instance && root->Root.Destroy);
    const auto folder = CreateFixtureDirectory("tye-source-window-");
    const auto path = folder / "module.json";
    { std::ofstream out(path); out << abi::WriteModuleManifestV10(test::ModuleManifestInput(root->Root, std::filesystem::path(modulePath).filename().string())); CHECK(out); }
    auto manifest = service::LoadModuleManifest(path); CHECK(manifest);
    auto ledgerResult = BudgetLedger::Create(BudgetLedgerConfig::Defaults()); CHECK(ledgerResult);
    std::shared_ptr<BudgetLedger> ledger = std::move(ledgerResult).Value();
    auto dir = LocationDirectory::Create(9301, ledger, 2); CHECK(dir);
    auto directory = std::move(dir).Value();
    auto serviceResult = NativeLibrary::Open(servicePath); CHECK(serviceResult); auto serviceLibrary = std::move(serviceResult).Value();
    auto open = Symbol<TyeLocationServiceV1 (*)(LocationBridgeEvidence*)>(serviceLibrary, "OpenLocationService");
    TyeLocationRegistrationV1 registration{sizeof(registration), 1, TYE_LOCATION_REGISTRATION_HASH, 9, 4096,
        quiesceMode && quiesceMode != 3 ? 8u : (failure == 6 ? 3u : 4u) + (candidate ? 1u : 0u), 1, 1000000000, open(&service)};
    auto registered = directory->RegisterCurrent(registration, serviceLibrary.CodeLifetime()); CHECK(registered);
    const auto location = registered.Value();
    std::shared_ptr<WindowHost> custody;
    auto worldHost = std::make_shared<WindowHost>(); worldHost->Custodian = &custody; worldHost->Directory = directory;
    CHECK(worldHost->Worlds.BindHostAccessRegistry(9932, ledger));
    CHECK(worldHost->Worlds.BindLocationObjectHost(directory, worldHost, WindowHost::Custody));
    auto world = worldHost->Worlds.CreateWorld("source", ValidationMode::Safe); CHECK(world);
    const auto scope = launcher ? WorldHandle{} : world.Value();
    const ModuleGenerationOwner owner{{51, 1}, 1};
    {
        auto proof = service::ModuleSourcePreparation::Create(root->Root, manifest.Value(), owner, ledger, root);
        if (!proof) std::cerr << proof.GetError().Code() << ": " << proof.GetError().Message() << '\n';
        CHECK(proof);
        const auto kind = launcher ? TYE_PLAN_OBJECT_LAUNCHER : control ? TYE_PLAN_OBJECT_CONTROL : TYE_PLAN_OBJECT_SYSTEM;
        const auto type = launcher ? proof.Value()->Descriptor().Launchers.front().Launcher :
            control ? proof.Value()->Descriptor().Controls.front().Type : proof.Value()->Descriptor().Systems.front().Type;
        auto request = service::ModuleSourcePreparation::PrepareObject(proof.Value(), kind, type); CHECK(request);
        if (launcher) {
            CHECK(!service::ModuleSourcePreparation::PrepareObject(proof.Value(), TYE_PLAN_OBJECT_CONTROL, type));
            CHECK(!service::ModuleSourcePreparation::PrepareObject(proof.Value(), TYE_PLAN_OBJECT_SYSTEM, type));
            CHECK(!LocationObjectConstruction::Create(directory, location, owner, LocationObjectConstruction::Kind::Launcher, type, world.Value()));
            auto wrongKind = LocationObjectConstruction::Create(directory, location, owner, LocationObjectConstruction::Kind::Control, type, scope); CHECK(wrongKind);
            CHECK(!worldHost->Worlds.PrepareLocationSource(scope, request.Value(), wrongKind.Value()));
            CHECK(evidence.Constructs == 0);
        }
        auto controller = LocationObjectConstruction::Create(directory, location, owner,
            launcher ? LocationObjectConstruction::Kind::Launcher : control ? LocationObjectConstruction::Kind::Control : LocationObjectConstruction::Kind::System, type, scope); CHECK(controller);
        struct Observation { LocationSourceEvidence* Evidence; LocationDirectory* Directory; TyeAbiOpaqueHandle Location;
            LocationObjectConstruction* Object; WorldManager* Worlds; unsigned Mode; std::thread::id Owner;
            BudgetLedger* Ledger; const service::ModuleSourcePreparation::ObjectRequest* Request; WorldHandle Scope;
            std::shared_ptr<LocationObjectConstruction> Controller; WorldQuiesceTransaction* Active = nullptr; } observation{
                &evidence, directory.get(), location, controller.Value().get(), &worldHost->Worlds, failure, std::this_thread::get_id(),
                ledger.get(), &request.Value(), scope, controller.Value()};
        evidence.Host = &observation;
        evidence.Observe = [](void* p, uint32_t phase) {
            auto& o = *static_cast<Observation*>(p);
            if (phase == 16) {
                if (ObserveFailedLocationStorage) {
                    const auto storage = world_test::LocationStorageAccess::Capture(*o.Controller);
                    CHECK(storage.Storage && storage.Reservation);
                    WatchedCandidateState = storage.Storage; CandidateStateFreed = false;
                    CandidateRefundAfterFree = false; CandidateRefunds = 0;
                    CandidateBudgetLedger = o.Ledger; CandidateBudgetId = storage.Reservation;
                    budget_ledger_test::SetRetirementHook(&ObserveCandidateRefund);
                }
                return;
            }
            CHECK(std::this_thread::get_id() == o.Owner);
            if (phase == 12) {
                CHECK(o.Object->Inspect() == LocationObjectConstruction::Phase::Constructing);
                CHECK(o.Directory->Inspect(o.Location).Value().Running == 1);
                CHECK(o.Directory->RequestClose(o.Location));
                CHECK(!o.Evidence->Destroys && !o.Evidence->RootDestroys);
                return;
            }
            CHECK(o.Object->Inspect() == (phase <= 2 ? LocationObjectConstruction::Phase::Sourcing :
                phase == 5 ? LocationObjectConstruction::Phase::Binding : phase == 6 ? LocationObjectConstruction::Phase::Destroying :
                phase == 7 ? LocationObjectConstruction::Phase::Restoring : phase >= 8 ? LocationObjectConstruction::Phase::QuiesceCallback : LocationObjectConstruction::Phase::CommandCallback));
            CHECK(!o.Evidence->Destroys && !o.Evidence->RootDestroys);
            if ((o.Mode == 4 && phase == 1) || (o.Mode == 5 && phase == 2)) CHECK(o.Directory->RequestClose(o.Location));
            if (phase == 4 && o.Evidence->RuntimeFailure >= 3) CHECK(o.Directory->RequestClose(o.Location));
            if (phase == 5 && o.Mode == 9) CHECK(o.Directory->RequestClose(o.Location));
            if (phase == 7 && o.Evidence->RestoreMode == 4) CHECK(o.Directory->RequestClose(o.Location));
            if (phase == 7) {
                CHECK(!o.Worlds->PrepareLocationCandidate(o.Scope, *o.Request, o.Controller, std::nullopt));
                if (o.Evidence->RestoreMode == 5) o.Ledger->CloseOrdinaryAdmission();
            }
            if (phase == 2 && !o.Evidence->QuiesceMode) { CHECK(!o.Worlds->PrepareLocationObjectShutdown()); CHECK(!o.Evidence->Destroys); }
            if (phase >= 8) {
                CHECK(o.Directory->Inspect(o.Location).Value().Running == 1);
                WorldManager::LocationQuiesceTarget target{o.Scope, *o.Request, o.Controller};
                CHECK(!o.Worlds->PrepareLocationQuiescence(std::span(&target, 1)));
            }
            if (phase == 9 && o.Active) {
                CHECK(!o.Worlds->CaptureQuiescedOwnedStateAtEpochBoundary(*o.Active));
                CHECK(!o.Worlds->CommitInstanceQuiescence(*o.Active) && !o.Worlds->AbortInstanceQuiescence(*o.Active));
            }
            if ((phase == 8 && o.Evidence->QuiesceMode == 7) || (phase == 9 && o.Evidence->QuiesceMode == 8))
                CHECK(o.Directory->RequestClose(o.Location));
            if (phase == 9 && o.Evidence->QuiesceMode == 9) o.Ledger->CloseOrdinaryAdmission();
        };
        auto wrong = WorldHandle{world.Value().Index, world.Value().Generation + 1};
        CHECK(!worldHost->Worlds.PrepareLocationSource(wrong, request.Value(), controller.Value()));
        CHECK(evidence.Constructs == 0);
        Result<WorldManager::LocationSourceObservation> result = Result<WorldManager::LocationSourceObservation>::Failure("unset", "unset");
        std::thread foreign([&] { result = worldHost->Worlds.PrepareLocationSource(scope, request.Value(), controller.Value()); }); foreign.join();
        CHECK(!result && evidence.Constructs == 0);
        if (reuseRejected) {
            auto wrongOwner = owner; ++wrongOwner.CodeGeneration;
            auto wrongProof = service::ModuleSourcePreparation::Create(root->Root, manifest.Value(), wrongOwner, ledger, root); CHECK(wrongProof);
            auto wrongRequest = service::ModuleSourcePreparation::PrepareObject(wrongProof.Value(), kind, type); CHECK(wrongRequest);
            CHECK(!worldHost->Worlds.PrepareLocationCandidate(scope, wrongRequest.Value(), controller.Value(), std::nullopt));
            CHECK(controller.Value()->Inspect() == LocationObjectConstruction::Phase::Empty && !evidence.Constructs);
        }
        auto prepareCandidate = [&](WorldHandle candidateScope) {
            std::optional<std::vector<uint8_t>> bytes;
            if (restoreMode != 2) bytes.emplace(restoreMode == 0 ? std::vector<uint8_t>{42} : std::vector<uint8_t>{});
            return worldHost->Worlds.PrepareLocationCandidate(candidateScope, request.Value(), controller.Value(), std::move(bytes));
        };
        if (candidate) {
            CHECK(!prepareCandidate(wrong));
            std::thread foreignCandidate([&] { CHECK(!prepareCandidate(scope)); }); foreignCandidate.join();
            const auto objectKind = launcher ? LocationObjectConstruction::Kind::Launcher :
                control ? LocationObjectConstruction::Kind::Control : LocationObjectConstruction::Kind::System;
            for (unsigned mismatch = 0; mismatch != 3; ++mismatch) {
                auto mismatchedOwner = owner;
                if (mismatch == 0) ++mismatchedOwner.CodeGeneration;
                auto other = LocationObjectConstruction::Create(directory, location, mismatchedOwner,
                    mismatch == 1 ? (objectKind == LocationObjectConstruction::Kind::Control ?
                        LocationObjectConstruction::Kind::System : LocationObjectConstruction::Kind::Control) : objectKind,
                    mismatch == 2 ? type + 1 : type, scope); CHECK(other);
                CHECK(!worldHost->Worlds.PrepareLocationCandidate(scope, request.Value(), other.Value(), std::nullopt));
            }
            CHECK(!evidence.Constructs);
        }
        if (candidate && (restoreMode >= 3 || failure == 6)) {
            auto plan = prepareCandidate(scope); CHECK(!plan);
            if (restoreMode == 4 && failure != 6) CHECK(plan.GetError().Code() == "world.location_restore_cancelled");
            result = Result<WorldManager::LocationSourceObservation>::Failure(plan.GetError());
        } else if (execute) {
            auto plan = candidate ? prepareCandidate(scope) : worldHost->Worlds.PrepareLocationPlan(scope, request.Value(), controller.Value());
            if (!plan) std::cerr << plan.GetError().Code() << ": " << plan.GetError().Message() << '\n';
            if (runtimeFailure == 1) CHECK(!plan && plan.GetError().Code() == (sdk ? "location.plan_role_ungranted" : "location.command_object_ungranted"));
            else if (runtimeFailure >= 5) CHECK(!plan && plan.GetError().Code() == "world.location_snapshot_failed");
            else {
            CHECK(plan);
            CHECK((sdk || evidence.Releases == 1) && evidence.CommandBinds == 0 && evidence.Runs == 0);
            if (sdk && control) CHECK(evidence.Snapshots == 1 && evidence.Releases == 1);
            HostBuildContext build;
            auto package = plan.Value()->BuildCAbiPackage(build);
            if (!package) std::cerr << package.GetError().Code() << ": " << package.GetError().Message() << '\n';
            CHECK(evidence.CommandBinds == 1);
            if (runtimeFailure == 2) CHECK(!package && package.GetError().Code() == "system_host.command_bind_failed");
            else {
            CHECK(package);
            CHECK(package.Value().HostPlacements().size() == 1 && package.Value().HostPlacements().front().Grant);
            Executor executor;
            auto wrongOwner = package.Value(); ++wrongOwner.Nodes.front().Command.Owner.CodeGeneration;
            auto rejectedOwner = executor.Compile(wrongOwner, AmbiguousAccessPolicy::Reject);
            CHECK(!rejectedOwner && rejectedOwner.GetError().Code() == "location.command_grant_mismatch");
            auto wrongScope = RuntimePlanUnit::Create({}, {}, {}, {}, {}, package.Value());
            CHECK(!wrongScope && wrongScope.GetError().Code() == "location.plan_scope_mismatch");
            if (launcher && !quiesceMode) {
                std::weak_ptr<ISystemHost> weakHost = plan.Value();
                plan.Value().reset();
                CHECK(weakHost.expired()); // package owns the object, not the temporary Host
                CHECK(controller.Value()->Inspect() == LocationObjectConstruction::Phase::Constructed);
                CHECK(!worldHost->Worlds.PrepareLocationObjectShutdown() && evidence.Destroys == 0);
            }
            CHECK(executor.ConfigureCompiledDiagnostics(*ledger));
            if (quiesceMode) {
                WorldManager::LocationQuiesceTarget target{scope, request.Value(), controller.Value()};
                auto wrongTarget = target; wrongTarget.World = wrong;
                CHECK(!worldHost->Worlds.PrepareLocationQuiescence(std::span(&wrongTarget, 1)));
                std::thread wrongThread([&] { CHECK(!worldHost->Worlds.PrepareLocationQuiescence(std::span(&target, 1))); }); wrongThread.join();
                const auto before = ledger->Snapshot().Global.ChargedBytes;
                ledger->CloseOrdinaryAdmission();
                CHECK(!worldHost->Worlds.PrepareLocationQuiescence(std::span(&target, 1)));
                ledger->OpenOrdinaryAdmission();
                CHECK(ledger->Snapshot().Global.ChargedBytes == before && !evidence.Prepares);
                if (ObserveQuiesceStorage) {
                    PlanAllocations.fill({}); PlanAllocationOverflow = false; TracePlanAllocations = true;
                }
                auto transaction = worldHost->Worlds.PrepareLocationQuiescence(std::span(&target, 1));
                if (ObserveQuiesceStorage) TracePlanAllocations = false;
                if (quiesceMode == 3 || quiesceMode == 4 || quiesceMode == 7) {
                    CHECK(!transaction);
                    CHECK(evidence.Prepares == (quiesceMode == 3 ? 0u : 1u));
                    CHECK(evidence.Aborts == (quiesceMode == 7 ? 1u : 0u));
                    CHECK(ledger->Snapshot().Global.ChargedBytes == before);
                } else {
                    if (!transaction) std::cerr << transaction.GetError().Code() << '\n';
                    CHECK(transaction && evidence.Prepares == 1);
                    CHECK(!worldHost->Worlds.PrepareInstanceQuiescence(owner));
                    CHECK(!worldHost->Worlds.PrepareLocationQuiescence(std::span(&target, 1)));
                    observation.Active = &transaction.Value();
                    auto captured = worldHost->Worlds.CaptureQuiescedOwnedStateAtEpochBoundary(transaction.Value());
                    observation.Active = nullptr;
                    if (quiesceMode == 5 || quiesceMode == 8 || quiesceMode == 9) CHECK(!captured);
                    else {
                        CHECK(captured && evidence.Captures == 1);
                        const auto& bytes = launcher ? captured.Value().StaticLaunchers.at(type) :
                            control ? captured.Value().Worlds.front().Controls.at(type) : captured.Value().Worlds.front().Systems.at(type);
                        CHECK(bytes == std::vector<std::uint8_t>{73});
                        if (quiesceMode == 1) {
                            const auto originalCharge = ledger->Snapshot().Global.ChargedBytes;
                            {
                                auto copy = captured.Value();
                                CHECK(ledger->Snapshot().Global.ChargedBytes > originalCharge);
                                ledger->CloseOrdinaryAdmission();
                                bool rejected = false;
                                try { auto denied = copy; } catch (const std::bad_alloc&) { rejected = true; }
                                CHECK(rejected);
                                copy = WorldManager::OwnedStateSnapshot{};
                                CHECK(ledger->Snapshot().Global.ChargedBytes == originalCharge);
                                ledger->OpenOrdinaryAdmission();
                            }
                            CHECK(ledger->Snapshot().Global.ChargedBytes == originalCharge);
                            auto repeated = worldHost->Worlds.CaptureQuiescedOwnedStateAtEpochBoundary(transaction.Value());
                            CHECK(repeated && evidence.Captures == 2);
                        }
                    }
                    world_test::QuiesceStorageAccess::Observation quiesceStorage{};
                    if (ObserveQuiesceStorage) {
                        if (!QuiesceKeepWeak)
                            captured = decltype(captured)::Failure("test.release", "release weak snapshot provenance");
                        quiesceStorage = BeginQuiesceStorageObservation(transaction.Value(), *ledger);
                    }
                    const auto aborted = worldHost->Worlds.AbortInstanceQuiescence(transaction.Value());
                    CHECK(bool(aborted) == (quiesceMode != 6));
                    CHECK(evidence.Aborts == 1);
                    if (ObserveQuiesceStorage) {
                        transaction = decltype(transaction)::Failure("test.release", "release terminal original transaction");
                        FinishQuiesceStorageObservation(quiesceStorage);
                        captured = decltype(captured)::Failure("test.release", "release remaining weak snapshot provenance");
                        CHECK(CandidateStateFreed && !WatchedCandidateState);
                    }
                    if (quiesceMode == 6) {
                        CHECK(transaction.Value().Phase() == WorldQuiescePhase::ResidentRetiring);
                        // A module's diagnostic spelling is not Host pending
                        // authority. Pump must not re-enter its failed Abort.
                        worldHost->Worlds.PumpLocationObjectRetirement();
                        CHECK(evidence.Aborts == 1);
                        ledger->CloseOrdinaryAdmission();
                        CHECK(!worldHost->Worlds.PrepareLocationObjectShutdown());
                        CHECK(transaction.Value().Phase() == WorldQuiescePhase::Retired && evidence.Commits == 1 && evidence.Aborts == 1);
                    }
                    ledger->OpenOrdinaryAdmission();
                }
            }
            for (auto executionMode : {ExecutionMode::Parallel, ExecutionMode::StrictStable}) {
                if (!runsAfterQuiesce) break;
                auto compiled = executor.Compile(package.Value(), AmbiguousAccessPolicy::Reject, false, executionMode);
                if (!compiled) std::cerr << compiled.GetError().Code() << ": " << compiled.GetError().Message() << '\n';
                CHECK(compiled);
                auto graph = compiled.Value().DiagnosticGraph(); CHECK(graph.Value);
                CHECK(graph.Value->Nodes.front().PlacementKind == TYE_LOCATION_NAMED && graph.Value->Nodes.front().PlacementRole == 9);
                HostDiagnosticSnapshot diagnostic;
                diagnostic.Scheduler.Plans.emplace_back();
                diagnostic.Scheduler.Plans.back().Compiled = executor.CaptureCompiledDiagnostic(graph, 1, 1);
                auto json = FormatHostDiagnosticSnapshotJson(diagnostic); CHECK(json);
                CHECK(json.Value().find("\"placementKind\":\"named\"") != std::string::npos);
                CHECK(json.Value().find(executionMode == ExecutionMode::Parallel ? "named_location_queue" : "named_location_strict") != std::string::npos);
                for (unsigned epoch = 0; epoch != 3; ++epoch) {
                    auto report = executor.Execute(compiled.Value(), ScopeExecutionSnapshot{});
                    if (runtimeFailure >= 3) {
                        CHECK(report.Failed == 1 && evidence.Runs == 1);
                        if (runtimeFailure == 4) {
                            CHECK(report.CoreFatal && report.Issues.front().Result.Impact == CommandFailureImpact::StopScheduler);
                            CHECK(report.Issues.front().Result.Code() == "fixture.named_fatal");
                            CHECK(report.Issues.front().Result.Message().find("location.command_cancelled") != std::string::npos);
                        }
                        CHECK(!executor.Compile(package.Value(), AmbiguousAccessPolicy::Reject));
                        break;
                    }
                    if (report.Failed) for (const auto& issue : report.Issues) std::cerr << issue.Result.Code() << ": " << issue.Result.Message() << '\n';
                    CHECK(report.Executed == 1 && report.Failed == 0);
                }
                if (runtimeFailure >= 3) break;
                const auto callsBefore = evidence.Runs;
                CHECK(executor.StartExecutionTrace(*ledger));
                std::atomic<bool> foreignDone{false};
                std::thread foreignRun([&] {
                    auto report = executor.Execute(compiled.Value(), ScopeExecutionSnapshot{});
                    CHECK(report.Failed == 0 && report.Executed == 1);
                    foreignDone = true;
                });
                const auto foreignDeadline = LocationDirectory::NowNs() + 2000000000;
                while (!foreignDone.load() && LocationDirectory::NowNs() < foreignDeadline) {
                    directory->DriveCurrentOwner(LocationDirectory::NowNs() + 1000000);
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                CHECK(foreignDone); foreignRun.join();
                CHECK(evidence.Runs == callsBefore + 1);
                executor.StopExecutionTrace();
                auto trace = executor.ReadExecutionTrace(); CHECK(trace && trace.Value());
                CHECK(std::count_if(trace.Value()->Records.begin(), trace.Value()->Records.end(), [](const auto& event) {
                    return event.Kind == ExecutionTraceKind::CallbackBegin;
                }) == 1);
                CHECK(std::count_if(trace.Value()->Records.begin(), trace.Value()->Records.end(), [](const auto& event) {
                    return event.Kind == ExecutionTraceKind::CallbackEnd;
                }) == 1);
            }
            CHECK(evidence.Runs == (!runsAfterQuiesce ? 0u : runtimeFailure >= 3 ? 1u : 8u) && !evidence.BadOrder);
            if (quiesceMode == 1 || quiesceMode == 2 || quiesceMode == 5 || quiesceMode == 9) {
                WorldManager::LocationQuiesceTarget target{scope, request.Value(), controller.Value()};
                auto transaction = worldHost->Worlds.PrepareLocationQuiescence(std::span(&target, 1)); CHECK(transaction);
                if (quiesceMode == 1) {
                    auto captured = worldHost->Worlds.CaptureQuiescedOwnedStateAtEpochBoundary(transaction.Value()); CHECK(captured);
                    const ModuleGenerationOwner next{owner.Module, owner.CodeGeneration + 1};
                    auto replacement = worldHost->Worlds.PrepareReplacement(owner, next, {}, proof.Value()->Descriptor(),
                        captured.Value(), std::move(transaction).Value(), root);
                    CHECK(!replacement && replacement.GetError().Code() == "module.invalid_world_state_snapshot");
                    transaction = worldHost->Worlds.PrepareLocationQuiescence(std::span(&target, 1)); CHECK(transaction);
                }
                evidence.CommitFailures = quiesceMode == 2 ? 2 : 0;
                const auto first = worldHost->Worlds.CommitInstanceQuiescence(transaction.Value()); CHECK(first);
                if (quiesceMode == 2) {
                    CHECK(first.Value().HasBlockers() && evidence.Commits == 1 && !evidence.Destroys);
                    ledger->CloseOrdinaryAdmission();
                    CHECK(!worldHost->Worlds.PrepareLocationObjectShutdown());
                    CHECK(evidence.Commits == 2 && transaction.Value().Phase() == WorldQuiescePhase::ResidentRetiring);
                    CHECK(!worldHost->Worlds.PrepareLocationObjectShutdown());
                    CHECK(evidence.Commits == 3 && transaction.Value().Phase() == WorldQuiescePhase::Retired);
                    CHECK(!worldHost->Worlds.PrepareLocationObjectShutdown()); CHECK(evidence.Commits == 3);
                    ledger->OpenOrdinaryAdmission();
                } else CHECK(!first.Value().HasBlockers() && transaction.Value().Phase() == WorldQuiescePhase::Retired);
                CHECK(!worldHost->Worlds.CommitInstanceQuiescence(transaction.Value()));
                auto compiled = executor.Compile(package.Value(), AmbiguousAccessPolicy::Reject); CHECK(compiled);
                auto stopped = executor.Execute(compiled.Value(), ScopeExecutionSnapshot{});
                CHECK(stopped.Failed == 1 && evidence.Runs == 8);
            }
            }
            }
            result = Result<WorldManager::LocationSourceObservation>::Success({});
        } else result = worldHost->Worlds.PrepareLocationSource(scope, request.Value(), controller.Value());
        if (failure == 0 && !result) std::cerr << result.GetError().Code() << ": " << result.GetError().Message() << '\n';
        CHECK(bool(result) == (failure == 0 && (!candidate || restoreMode < 3)));
        if (candidate) {
            const auto calls = evidence.Restores;
            CHECK(!prepareCandidate(scope)); CHECK(evidence.Restores == calls);
            CHECK(calls == (failure == 6 || (control && !launcher && restoreMode == 2) ? 0u : 1u));
            if (restoreMode >= 3 || failure == 6) CHECK(evidence.CommandBinds == 0 && evidence.Runs == 0);
        } else CHECK(evidence.Restores == 0);
        CHECK(!worldHost->Worlds.GetLocalSystemOpaque(world.Value(), type) && !worldHost->Worlds.GetLocalOpaque(world.Value(), type));
        CHECK(!worldHost->Worlds.GetStaticSystemOpaque(type) && !worldHost->Worlds.GetStaticOpaque(type));
        if (failure == 6) { CHECK(evidence.Constructs == 0 && result.GetError().Code() == "location.work_capacity"); }
        else if (failure == 12) {
            CHECK(result.GetError().Code() == "world.location_construct_cancelled");
            CHECK(evidence.Constructs == 1 && !evidence.Binds && !evidence.Snapshots);
            CHECK(controller.Value()->Inspect() == LocationObjectConstruction::Phase::PendingDestroy);
        }
        else if (candidate) {
            CHECK(evidence.Constructs == 1 && controller.Value()->Inspect() == LocationObjectConstruction::Phase::PendingDestroy);
            CHECK(evidence.GetsOld == 0 && !evidence.BadOrder);
        }
        else if (launcher && !sdk) {
            CHECK(evidence.Constructs == (failure == 10 ? 0u : 1u));
            CHECK(evidence.Binds == (failure == 7 || failure == 10 ? 0u : 1u));
            const bool beforeSource = failure >= 7 && failure <= 10;
            CHECK(evidence.GetsNew == (beforeSource ? 0u : 1u) && evidence.GetsOld == 0);
            CHECK(evidence.Snapshots == (failure == 1 || failure == 2 || beforeSource ? 0u : 1u));
            CHECK(evidence.Releases == evidence.Snapshots);
            CHECK(evidence.PortRegisters == evidence.Binds && evidence.PortRejects == evidence.Binds);
            if (!execute) CHECK(evidence.CommandBinds == 0 && evidence.Runs == 0);
            if (failure == 4 || failure == 5) CHECK(result.GetError().Code() == "world.location_source_cancelled");
            if (failure == 9) CHECK(result.GetError().Code() == "world.location_bind_cancelled");
            if (failure == 10) CHECK(result.GetError().Code() == "location.plan_role_ungranted");
            if (failure == 11) CHECK(result.GetError().Code() == "location.command_object_ungranted");
        }
        else if (sdk) {
            CHECK(evidence.Constructs == (runtimeFailure == 1 ? 0u : 1u));
            if (control) CHECK(evidence.Snapshots == (runtimeFailure == 1 || runtimeFailure >= 5 || failure ? 0u : 1u) && evidence.Releases == evidence.Snapshots);
            CHECK(controller.Value()->Inspect() == (runtimeFailure == 1 ? LocationObjectConstruction::Phase::Empty : LocationObjectConstruction::Phase::PendingDestroy));
            if (launcher) {
                CHECK(evidence.GetsOld == 0);
                CHECK(evidence.Binds == evidence.Constructs && evidence.PortRegisters == evidence.Constructs && evidence.PortRejects == evidence.Constructs);
                if (failure) CHECK(evidence.CommandBinds == 0 && evidence.Runs == 0);
                if (failure == 9) CHECK(result.GetError().Code() == "world.location_bind_cancelled");
            }
        } else {
            CHECK(evidence.Constructs == 1 && evidence.Binds == 1);
            CHECK(evidence.GetsOld == (mode == 0 ? 1u : 0u) && evidence.GetsNew == (mode != 0 ? 1u : 0u));
            CHECK(evidence.Snapshots == (failure == 1 || failure == 2 ? 0u : 1u) && evidence.Releases == evidence.Snapshots);
            CHECK(controller.Value()->Inspect() == LocationObjectConstruction::Phase::PendingDestroy);
            if (!failure && !execute) CHECK(result.Value().SourceFingerprint && result.Value().PlanPolicyFingerprint == proof.Value()->Budget()->PolicyFingerprint() && result.Value().CommandCount == 1);
            if (failure == 4 || failure == 5) CHECK(result.GetError().Code() == "world.location_source_cancelled");
        }
        request = decltype(request)::Failure("released", "caller released its proof request");
        proof.Value().reset(); root.reset();
        const bool noObject = failure == 6 || (launcher && (failure == 7 || failure == 10)) || (sdk && runtimeFailure == 1);
        CHECK(evidence.RootDestroys == (noObject ? 1u : 0u));
        CHECK(worldHost->Worlds.PrepareLocationObjectShutdown());
        if (evidence.BadOrder || evidence.Destroys != (noObject ? 0u : 1u))
            std::cerr << "failure=" << failure << " destroy=" << evidence.Destroys << " badOrder=" << evidence.BadOrder
                << " ports=" << evidence.PortRegisters << '/' << evidence.PortUnregisters << '\n';
        CHECK(evidence.Destroys == (noObject ? 0u : 1u) && !evidence.BadOrder);
        if (launcher) CHECK(evidence.PortUnregisters == evidence.PortRegisters);
    }
    CHECK(evidence.RootDestroys == 1 && !evidence.BadOrder && codeLifetime.expired());
    if (ObserveFailedLocationStorage) {
        budget_ledger_test::SetRetirementHook(nullptr);
        CHECK(CandidateRefunds == 1 && CandidateStateFreed && !WatchedCandidateState);
        ++FailedLocationStorageObservations;
        FailedLocationEarlyRefunds += !CandidateRefundAfterFree.load();
        CandidateBudgetId = 0; CandidateBudgetLedger = nullptr;
    }
    CHECK(directory->RequestClose(location));
    TyeLocationDriveRequestV1 drive{sizeof(drive), 1, TYE_LOCATION_DRIVE_REQUEST_HASH, 1, 1, 0, 0, LocationDirectory::NowNs() + 1000000000};
    CHECK(directory->Drive(location, drive)); CHECK(directory->Unregister(location));
    CHECK(!service.WrongThreadCalls && service.Releases == 1);
    CHECK(worldHost->Worlds.PrepareLocationObjectShutdown()); custody.reset(); worldHost.reset(); directory.reset(); serviceLibrary.Release();
    CHECK(ledger->Snapshot().Global.ChargedBytes == 0 && ledger->Snapshot().Global.ReservedBytes == 0);
    std::filesystem::remove(path); std::filesystem::remove(folder);
}
static void MultiObjectQuiesce(const char* servicePath, const char* modulePath, unsigned mode) {
    LocationSourceEvidence evidence{}; evidence.Mode = 1; evidence.Executable = 1; evidence.QuiesceMode = mode;
    const unsigned objectCount = mode >= 12 ? 4 : mode == 10 ? 3 : 2;
    const bool installed = mode >= 14;
    evidence.Installation = installed;
    auto library = NativeLibrary::Open(modulePath); CHECK(library);
    auto root = std::make_shared<SourceRootOwner>(); root->Library = std::move(library).Value();
    std::weak_ptr<const void> code = root->Library.CodeLifetime();
    Symbol<void (*)(LocationSourceEvidence*)>(root->Library, "ConfigureLocationSource")(&evidence);
    TyeAbiModuleLoadHost host{}; host.StructSize = sizeof(host); host.AbiVersion = TYE_MODULE_ABI_VERSION; host.ContractHash = TYE_ABI_MODULE_HOST_CONTRACT_HASH;
    auto bootstrap = test::ModuleBootstrap(host); TyeAbiModuleError error{};
    CHECK(Symbol<TyeModuleBootstrapFunctionV1>(root->Library, TYE_MODULE_BOOTSTRAP_ENTRY)(&bootstrap, &root->Root, sizeof(root->Root), &error));
    const auto folder = CreateFixtureDirectory("tye-quiesce-pair-");
    const auto path = folder / "module.json";
    { std::ofstream out(path); out << abi::WriteModuleManifestV10(test::ModuleManifestInput(root->Root, std::filesystem::path(modulePath).filename().string())); CHECK(out); }
    auto manifest = service::LoadModuleManifest(path); CHECK(manifest);
    auto ledgerResult = BudgetLedger::Create(BudgetLedgerConfig::Defaults()); CHECK(ledgerResult);
    std::shared_ptr<BudgetLedger> ledger = std::move(ledgerResult).Value();
    auto dir = LocationDirectory::Create(9302, ledger, 2); CHECK(dir);
    auto directory = std::move(dir).Value();
    LocationBridgeEvidence service;
    auto serviceResult = NativeLibrary::Open(servicePath); CHECK(serviceResult);
    auto serviceLibrary = std::move(serviceResult).Value();
    auto open = Symbol<TyeLocationServiceV1 (*)(LocationBridgeEvidence*)>(serviceLibrary, "OpenLocationService");
    TyeLocationRegistrationV1 registration{sizeof(registration), 1, TYE_LOCATION_REGISTRATION_HASH, 9, 4096,
        mode >= 12 ? 32u : 16u, 1, 1000000000, open(&service)};
    auto registered = directory->RegisterCurrent(registration, serviceLibrary.CodeLifetime()); CHECK(registered);
    const auto location = registered.Value();
    std::shared_ptr<WindowHost> custody;
    auto worldHost = std::make_shared<WindowHost>(); worldHost->Custodian = &custody; worldHost->Directory = directory;
    CHECK(worldHost->Worlds.BindHostAccessRegistry(9933, ledger));
    CHECK(worldHost->Worlds.BindLocationObjectHost(directory, worldHost, WindowHost::Custody));
    struct ReentryObservation { WorldManager* Worlds; unsigned Pumps = 0; } reentry{&worldHost->Worlds};
    if (mode == 16) {
        evidence.Host = &reentry;
        evidence.Observe = [](void* p, uint32_t phase) {
            if (phase < 8 || phase > 11) return;
            auto& observation = *static_cast<ReentryObservation*>(p);
            ++observation.Pumps;
            observation.Worlds->PumpLocationObjectRetirement();
        };
    }
    const ModuleGenerationOwner owner{{51, 1}, 1};
    {
        auto proof = service::ModuleSourcePreparation::Create(root->Root, manifest.Value(), owner, ledger, root);
        if (!proof) std::cerr << proof.GetError().Code() << ": " << proof.GetError().Message() << '\n';
        CHECK(proof);
        const auto type = proof.Value()->Descriptor().Systems.front().Type;
        auto request = service::ModuleSourcePreparation::PrepareObject(proof.Value(), TYE_PLAN_OBJECT_SYSTEM, type); CHECK(request);
        std::vector<WorldManager::LocationQuiesceTarget> targets;
        std::vector<std::shared_ptr<ISystemHost>> plans;
        auto otherProof = mode == 13 ? service::ModuleSourcePreparation::Create(root->Root, manifest.Value(), {{52, 1}, 1}, ledger, root) : proof; CHECK(otherProof);
        auto otherRequest = service::ModuleSourcePreparation::PrepareObject(otherProof.Value(), TYE_PLAN_OBJECT_SYSTEM, type); CHECK(otherRequest);
        for (unsigned i = 0; i != objectCount; ++i) {
            auto world = worldHost->Worlds.CreateWorld("paired", ValidationMode::Safe); CHECK(world);
            const auto scope = mode == 15 && i == 0 ? WorldHandle{} : world.Value();
            const auto& selectedRequest = mode == 13 && i >= 2 ? otherRequest.Value() : request.Value();
            const auto selectedOwner = mode == 13 && i >= 2 ? ModuleGenerationOwner{{52, 1}, 1} : owner;
            auto controller = LocationObjectConstruction::Create(directory, location, selectedOwner,
                LocationObjectConstruction::Kind::System, type, scope); CHECK(controller);
            if (!installed) {
                auto plan = worldHost->Worlds.PrepareLocationPlan(scope, selectedRequest, controller.Value()); CHECK(plan);
                plans.push_back(std::move(plan).Value());
            }
            targets.push_back({scope, selectedRequest, controller.Value()});
        }
        if (installed) {
            auto candidate = worldHost->Worlds.PrepareSourceInstall(targets);
            if (!candidate) std::cerr << "Mixed installed candidate mode=" << mode << ' ' << candidate.GetError().Code() << ": " << candidate.GetError().Message() << '\n';
            CHECK(candidate);
            auto plan = worldHost->Worlds.BuildCandidatePlan(candidate.Value(), ledger.get()); CHECK(plan);
            CHECK(worldHost->Worlds.Commit(candidate.Value()) && worldHost->Worlds.Retire(candidate.Value()));
            for (const auto& target : targets) CHECK(target.World.IsValid() ?
                worldHost->Worlds.HasModuleBinding(target.World, owner) : worldHost->Worlds.HasStaticModuleBinding(owner));
        }
        CHECK(evidence.Constructs == objectCount && evidence.Live == objectCount);
        const auto before = ledger->Snapshot().Global.ChargedBytes;
        auto duplicate = targets; duplicate[1] = duplicate[0];
        CHECK(!worldHost->Worlds.PrepareLocationQuiescence(duplicate));
        CHECK(!evidence.Prepares && ledger->Snapshot().Global.ChargedBytes == before);
        auto transaction = installed ? worldHost->Worlds.PrepareInstanceQuiescence(owner) :
                                       worldHost->Worlds.PrepareLocationQuiescence(targets);
        CHECK(evidence.Prepares == (mode >= 12 ? 3u : 2u) && evidence.PreparedObjects[0] != evidence.PreparedObjects[1]);
        if (mode >= 12) {
            CHECK(!transaction && evidence.Aborts == 2 && evidence.ObjectAborts[0] == 1 && evidence.ObjectAborts[1] == 1);
            evidence.CommitFailures = 1;
            CHECK(!worldHost->Worlds.PrepareLocationObjectShutdown());
            CHECK(evidence.Commits == 1 && evidence.ObjectCommits[0] == 1 && !evidence.ObjectCommits[1] &&
                !evidence.ObjectCommits[2] && !evidence.ObjectCommits[3] && !evidence.Destroys && !evidence.BadOrder);
            const auto charged = ledger->Snapshot().Global.ChargedBytes;
            budget_ledger_test::SetAdmissionHook([](BudgetSubsystem subsystem) noexcept { return subsystem != BudgetSubsystem::Runtime; });
            const auto rejectedBudget = worldHost->Worlds.PrepareLocationObjectShutdown();
            budget_ledger_test::SetAdmissionHook(nullptr);
            const auto afterReject = ledger->Snapshot().Global.ChargedBytes;
            CHECK(!rejectedBudget && afterReject <= charged && evidence.Prepares == 3 && evidence.Commits == 2 &&
                evidence.ObjectCommits[0] == 2 && !evidence.ObjectCommits[1] && !evidence.ObjectCommits[2] &&
                !evidence.ObjectCommits[3] && !evidence.Destroys && !code.expired());
            budget_ledger_test::SetAdmissionHook([](BudgetSubsystem subsystem) noexcept { return subsystem != BudgetSubsystem::Runtime; });
            const auto rejectedAgain = worldHost->Worlds.PrepareLocationObjectShutdown();
            budget_ledger_test::SetAdmissionHook(nullptr);
            CHECK(!rejectedAgain && ledger->Snapshot().Global.ChargedBytes == afterReject && evidence.Prepares == 3 &&
                evidence.Commits == 2 && !evidence.Destroys && !code.expired());
            ledger->CloseOrdinaryAdmission();
            CHECK(!worldHost->Worlds.PrepareLocationObjectShutdown());
            if (mode == 16) {
                CHECK(evidence.Prepares == 5 && evidence.Commits == 2 && evidence.Aborts == 3 &&
                    evidence.ObjectAborts[1] == 2 && !evidence.ObjectCommits[1] && !evidence.Destroys && !evidence.BadOrder);
                CHECK(!worldHost->Worlds.PrepareLocationObjectShutdown());
            }
            CHECK(evidence.Prepares == (mode == 16 ? 7u : 6u) && evidence.Commits == 5 && evidence.ObjectCommits[0] == 2 &&
                evidence.ObjectCommits[1] == 1 && evidence.ObjectCommits[2] == 1 && evidence.ObjectCommits[3] == 1 &&
                !evidence.Destroys && !evidence.BadOrder);
            const std::vector<uint32_t> expected = mode == 16 ?
                std::vector<uint32_t>{100, 101, 102, 201, 200, 300, 300, 101, 102, 201, 301, 102, 103, 302, 303} :
                std::vector<uint32_t>{100, 101, 102, 201, 200, 300, 300, 101, 102, 103, 301, 302, 303};
            CHECK(evidence.QuiesceEventCount == expected.size() &&
                std::equal(expected.begin(), expected.end(), evidence.QuiesceEvents));
            if (mode == 16) CHECK(reentry.Pumps == expected.size());
            CHECK(!worldHost->Worlds.PrepareLocationObjectShutdown() && evidence.Commits == 5);
            if (installed) {
                for (const auto& target : targets) {
                    const auto removed = target.World.IsValid() ?
                        worldHost->Worlds.RemoveModuleFromWorldAtEpochBoundary(target.World, owner.Module) :
                        worldHost->Worlds.RemoveStaticModuleAtEpochBoundary(owner.Module);
                    CHECK(removed && removed.Value() == 1);
                }
                CHECK(evidence.Commits == 5 && evidence.Prepares == (mode == 16 ? 7u : 6u));
            }
            std::cout << "Location mixed rollback round: mode=" << mode << " prepares=" << evidence.Prepares
                << " commits=" << evidence.Commits << " invalid=" << evidence.BadOrder << '\n';
        } else if (mode == 10) {
            CHECK(!transaction && evidence.Aborts == 1 && evidence.ObjectAborts[0] == 1 && evidence.ObjectAborts[1] == 0);
            CHECK(ledger->Snapshot().Global.ChargedBytes == before);
            for (const auto& target : targets) CHECK(target.Controller->Inspect() == LocationObjectConstruction::Phase::Constructed);
            // The second Prepare fails; the original transaction must cancel
            // the third dependent ticket, then let a new independent operation
            // on that actual object proceed through the same production path.
            auto next = worldHost->Worlds.PrepareLocationQuiescence(std::span(&targets.back(), 1));
            CHECK(next && evidence.Prepares == 3);
            CHECK(worldHost->Worlds.AbortInstanceQuiescence(next.Value()) && evidence.Aborts == 2);
            CHECK(evidence.ObjectAborts[2] == 1 && evidence.PreparedObjects[2] != evidence.PreparedObjects[1]);
            next = decltype(next)::Failure("test.released", "release terminal transaction storage");
            CHECK(ledger->Snapshot().Global.ChargedBytes == before);
        } else {
            CHECK(transaction);
            auto captured = worldHost->Worlds.CaptureQuiescedOwnedStateAtEpochBoundary(transaction.Value());
            CHECK(captured && captured.Value().Worlds.size() == 2 && evidence.Captures == 2);
            for (const auto& world : captured.Value().Worlds) CHECK(world.Systems.at(type) == std::vector<std::uint8_t>{73});
            auto committed = worldHost->Worlds.CommitInstanceQuiescence(transaction.Value());
            CHECK(committed && committed.Value().HasBlockers() && evidence.Commits == 2);
            CHECK(evidence.ObjectCommits[0] == 1 && evidence.ObjectCommits[1] == 1);
            CHECK(directory->Inspect(location).Value().Running == 0);
            ledger->CloseOrdinaryAdmission();
            CHECK(!worldHost->Worlds.PrepareLocationObjectShutdown());
            CHECK(transaction.Value().Phase() == WorldQuiescePhase::Retired && evidence.Commits == 3);
            CHECK(evidence.ObjectCommits[0] == 1 && evidence.ObjectCommits[1] == 2 && !evidence.Destroys);
            CHECK(!worldHost->Worlds.PrepareLocationObjectShutdown() && evidence.Commits == 3);
        }
        plans.clear();
        const auto firstCleanup = worldHost->Worlds.PrepareLocationObjectShutdown();
        if (!firstCleanup && mode >= 12) {
            bool drained = false;
            for (unsigned pass = 0; pass != objectCount && !drained; ++pass)
                drained = static_cast<bool>(worldHost->Worlds.PrepareLocationObjectShutdown());
            CHECK(drained);
        } else if (!firstCleanup) {
            CHECK(evidence.Destroys == 1); // Registry order may differ from accepted FIFO.
            auto drained = worldHost->Worlds.PrepareLocationObjectShutdown();
            if (!drained && objectCount == 3) drained = worldHost->Worlds.PrepareLocationObjectShutdown();
            CHECK(drained);
        }
        CHECK(evidence.Commits == (mode >= 12 ? 5u : mode == 10 ? 0u : 3u));
        CHECK(evidence.Destroys == objectCount && !evidence.Live && !evidence.BadOrder);
    }
    root.reset(); CHECK(evidence.RootDestroys == 1 && code.expired());
    CHECK(directory->RequestClose(location));
    TyeLocationDriveRequestV1 drive{sizeof(drive), 1, TYE_LOCATION_DRIVE_REQUEST_HASH, 1, 1, 0, 0, LocationDirectory::NowNs() + 1000000000};
    CHECK(directory->Drive(location, drive)); CHECK(directory->Unregister(location));
    CHECK(!service.WrongThreadCalls && service.Releases == 1);
    custody.reset(); worldHost.reset(); directory.reset(); serviceLibrary.Release();
    CHECK(!ledger->Snapshot().Global.ChargedBytes && !ledger->Snapshot().Global.ReservedBytes);
    std::filesystem::remove(path); std::filesystem::remove(folder);
}
static void CandidateTopology(const char* servicePath, const char* modulePath, unsigned mode, bool borrow = false) {
    const bool publish = mode == 10 || mode == 11;
    LocationSourceEvidence evidence{}; evidence.Mode = 1; evidence.Executable = 1; evidence.Topology = 1;
    evidence.Installation = 1;
    if (publish) evidence.QuiesceMode = 1;
    // The service DSO keeps its last evidence pointer through final unload.
    LocationBridgeEvidence otherService;
    evidence.ControlBorrow = borrow; evidence.StaticControl = mode == 0 || mode == 11;
    evidence.ExpectedDenied = borrow && (mode == 5 || mode == 8);
    if (mode == 3) evidence.RuntimeFailure = 2;
    if (borrow && mode == 6) evidence.RuntimeFailure = 3;
    if (borrow && mode == 7) evidence.RuntimeFailure = 7;
    auto library = NativeLibrary::Open(modulePath); CHECK(library);
    auto root = std::make_shared<SourceRootOwner>(); root->Library = std::move(library).Value();
    std::weak_ptr<const void> code = root->Library.CodeLifetime();
    Symbol<void (*)(LocationSourceEvidence*)>(root->Library, "ConfigureLocationSource")(&evidence);
    TyeAbiModuleLoadHost host{}; host.StructSize = sizeof(host); host.AbiVersion = TYE_MODULE_ABI_VERSION; host.ContractHash = TYE_ABI_MODULE_HOST_CONTRACT_HASH;
    auto bootstrap = test::ModuleBootstrap(host); TyeAbiModuleError error{};
    CHECK(Symbol<TyeModuleBootstrapFunctionV1>(root->Library, TYE_MODULE_BOOTSTRAP_ENTRY)(&bootstrap, &root->Root, sizeof(root->Root), &error));
    const auto folder = CreateFixtureDirectory("tye-topology-");
    const auto path = folder / "module.json";
    { std::ofstream out(path); out << abi::WriteModuleManifestV10(test::ModuleManifestInput(root->Root, std::filesystem::path(modulePath).filename().string())); CHECK(out); }
    auto manifest = service::LoadModuleManifest(path); CHECK(manifest);
    auto createdLedger = BudgetLedger::Create(BudgetLedgerConfig::Defaults()); CHECK(createdLedger);
    std::shared_ptr<BudgetLedger> ledger = std::move(createdLedger).Value();
    auto createdDirectory = LocationDirectory::Create(9303, ledger, 2); CHECK(createdDirectory);
    auto directory = std::move(createdDirectory).Value();
    LocationBridgeEvidence service;
    auto openedService = NativeLibrary::Open(servicePath); CHECK(openedService);
    auto serviceLibrary = std::move(openedService).Value();
    auto open = Symbol<TyeLocationServiceV1 (*)(LocationBridgeEvidence*)>(serviceLibrary, "OpenLocationService");
    TyeLocationRegistrationV1 registration{sizeof(registration), 1, TYE_LOCATION_REGISTRATION_HASH, 9, 4096,
        16, 1, 1000000000, open(&service)};
    auto registered = directory->RegisterCurrent(registration, serviceLibrary.CodeLifetime()); CHECK(registered);
    const auto location = registered.Value();
    std::shared_ptr<WindowHost> custody;
    auto worldHost = std::make_shared<WindowHost>(); worldHost->Custodian = &custody; worldHost->Directory = directory;
    CHECK(worldHost->Worlds.BindHostAccessRegistry(9934, ledger));
    CHECK(worldHost->Worlds.BindLocationObjectHost(directory, worldHost, WindowHost::Custody, mode == 12 ? 2 : 64));
    const ModuleGenerationOwner owner{{51, 1}, 1};
    {
        auto world = worldHost->Worlds.CreateWorld("topology", ValidationMode::Safe); CHECK(world);
        auto secondWorld = worldHost->Worlds.CreateWorld("topology-second", ValidationMode::Safe); CHECK(secondWorld);
        auto* worldRoot = worldHost->Worlds.Get(world.Value())->RootSystemHost.get();
        SystemHost<WorldCommand> sibling("resident-sibling", ModuleHandle{});
        CHECK(sibling.Connect(*worldRoot, BoundaryContract::ScopedServices()));
        auto original = worldHost->Worlds.BuildRuntimePlanSnapshot(1, ledger.get()); CHECK(original);
        const auto revision = worldRoot->Revision();
        auto proof = service::ModuleSourcePreparation::Create(root->Root, manifest.Value(), owner, ledger, root);
        if (!proof) std::cerr << proof.GetError().Code() << ": " << proof.GetError().Message() << '\n';
        CHECK(proof);
        const auto type = proof.Value()->Descriptor().Systems.front().Type;
        auto request = service::ModuleSourcePreparation::PrepareObject(proof.Value(), TYE_PLAN_OBJECT_SYSTEM, type); CHECK(request);
        std::vector<WorldManager::LocationQuiesceTarget> targets;
        for (unsigned i = 0; i != 2; ++i) {
            // The production object maps allow one System of a type per scope.
            // Keep two real instances using distinct scopes, not a test-only
            // duplicate Host that cannot ever be published.
            const auto scope = borrow
                ? (mode == 0 || mode == 11 ? WorldHandle{} : world.Value())
                : (i == 0 && (mode == 0 || mode == 2 || mode == 11) ? WorldHandle{}
                    : (i == 0 ? secondWorld.Value() : world.Value()));
            const bool provider = borrow && i == 0;
            auto selected = provider ? service::ModuleSourcePreparation::PrepareObject(proof.Value(), TYE_PLAN_OBJECT_CONTROL, 9901) : request;
            CHECK(selected);
            auto controller = LocationObjectConstruction::Create(directory, location, owner, provider ? LocationObjectConstruction::Kind::Control : LocationObjectConstruction::Kind::System,
                provider ? 9901 : type, scope); CHECK(controller);
            targets.push_back({scope, selected.Value(), controller.Value()});
        }
        if (mode == 12) {
            CancelAndRetrySources(*worldHost, *ledger, directory, location, targets, evidence);
        } else {
        auto duplicate = targets; duplicate[1] = duplicate[0];
        CHECK(!worldHost->Worlds.PrepareSourceInstall(duplicate) && !evidence.Constructs);
        auto wrongController = LocationObjectConstruction::Create(directory, location, ModuleGenerationOwner{owner.Module, 2},
            LocationObjectConstruction::Kind::System, type, targets[1].World); CHECK(wrongController);
        auto wrongOwner = targets; wrongOwner[1].Controller = wrongController.Value();
        CHECK(!worldHost->Worlds.PrepareSourceInstall(wrongOwner) && !evidence.Constructs);
        if (borrow) {
            auto secondDirectory = LocationDirectory::Create(9940, ledger, 1); CHECK(secondDirectory);
            auto otherDirectory = std::move(secondDirectory).Value();
            auto otherRegistration = registration; otherRegistration.Service = open(&otherService);
            auto other = otherDirectory->RegisterCurrent(otherRegistration, serviceLibrary.CodeLifetime()); CHECK(other);
            {
                auto foreign = LocationObjectConstruction::Create(otherDirectory, other.Value(), owner,
                    LocationObjectConstruction::Kind::System, type, targets[1].World); CHECK(foreign);
                auto different = targets; different[1].Controller = foreign.Value();
                auto rejected = worldHost->Worlds.PrepareSourceInstall(different);
                CHECK(!rejected && rejected.GetError().Code() == "world.location_topology_owner" && !evidence.Constructs);
            }
            CHECK(otherDirectory->RequestClose(other.Value()));
            TyeLocationDriveRequestV1 drain{sizeof(drain), 1, TYE_LOCATION_DRIVE_REQUEST_HASH, 1, 1, 0, 0, LocationDirectory::NowNs() + 1000000000};
            CHECK(otherDirectory->Drive(other.Value(), drain)); CHECK(otherDirectory->Unregister(other.Value()));
            CHECK(!otherService.WrongThreadCalls && otherService.Releases == 1);
        }
        auto candidate = worldHost->Worlds.PrepareSourceInstall(targets);
        if (!candidate) std::cerr << candidate.GetError().Code() << ": " << candidate.GetError().Message() << '\n';
        CHECK(candidate && evidence.Constructs == 2 && !evidence.CommandBinds && !evidence.Runs);
        CHECK(worldRoot->Revision() == revision && sibling.Parent() == worldRoot);
        WorldChangeCandidate otherCandidate;
        std::shared_ptr<const RuntimePlanSnapshot> otherSnapshot;
        if (borrow && mode == 9) {
            auto otherTargets = targets;
            for (auto& target : otherTargets) {
                auto controller = LocationObjectConstruction::Create(directory, location, owner,
                    target.Request.Control() ? LocationObjectConstruction::Kind::Control : LocationObjectConstruction::Kind::System,
                    target.Request.Selected()->Id, target.World);
                CHECK(controller); target.Controller = std::move(controller).Value();
            }
            auto other = worldHost->Worlds.PrepareSourceInstall(otherTargets); CHECK(other);
            otherCandidate = std::move(other).Value();
            auto plan = worldHost->Worlds.BuildCandidatePlan(otherCandidate, ledger.get()); CHECK(plan);
            otherSnapshot = std::move(plan).Value();
            CHECK(evidence.Constructs == 4 && !evidence.Runs && !evidence.Destroys);
        }
        if (mode != 4) {
            auto snapshot = worldHost->Worlds.BuildCandidatePlan(candidate.Value(), ledger.get());
            if (mode == 3) CHECK(!snapshot && snapshot.GetError().Code() == "system_host.command_bind_failed");
            else {
                if (!snapshot) std::cerr << snapshot.GetError().Code() << ": " << snapshot.GetError().Message() << '\n';
                CHECK(snapshot);
                if (publish) {
                    CHECK(worldHost->Worlds.Commit(candidate.Value()));
                    for (const auto& target : targets)
                        CHECK(target.World.IsValid() ? worldHost->Worlds.HasModuleBinding(target.World, owner)
                            : worldHost->Worlds.HasStaticModuleBinding(owner));
                    CHECK(worldHost->Worlds.Retire(candidate.Value()));
                }
                CommandPackageBuilder<SchedulerCommand> merged(9934, 1);
                for (const auto& unit : snapshot.Value()->Units()) CHECK(merged.Merge(unit->Commands()));
                auto package = std::move(merged).Finish();
                const auto count = borrow ? 2u : 4u;
                CHECK(package.Nodes.size() == count && package.Edges.size() >= (borrow ? 1u : 2u) && package.HostPlacements().size() == count);
                CHECK(package.Nodes[0].Id != package.Nodes[1].Id);
                if (borrow) {
                    CHECK(package.Accesses.size() == 2);
                    CHECK(package.Accesses[0].Key == package.Accesses[1].Key);
                    CHECK(package.Accesses[0].Mode != package.Accesses[1].Mode);
                }
                for (const auto& node : package.Nodes) CHECK(node.Command.Owner == owner && node.Command.Affinity == ExecutionAffinity::AnyWorker);
                Executor executor;
                CHECK(executor.ConfigureCompiledDiagnostics(*ledger));
                if (borrow) {
                    auto ambiguous = package; ambiguous.Edges.clear();
                    CHECK(!executor.Compile(ambiguous, AmbiguousAccessPolicy::Reject));
                }
                if (borrow && mode == 5) package.Accesses.clear();
                auto wrong = package; ++wrong.Nodes.front().Command.Owner.CodeGeneration;
                CHECK(!executor.Compile(wrong, AmbiguousAccessPolicy::Reject));
                for (auto executionMode : {ExecutionMode::Parallel, ExecutionMode::StrictStable}) {
                    auto compiled = executor.Compile(package, AmbiguousAccessPolicy::Reject, false, executionMode);
                    if (!compiled) std::cerr << compiled.GetError().Code() << ": " << compiled.GetError().Message() << '\n';
                    CHECK(compiled);
                    const auto diagnostic = compiled.Value().DiagnosticGraph(); CHECK(diagnostic.Value);
                    unsigned namedCommands = 0;
                    for (const auto& node : diagnostic.Value->Nodes) if (node.Kind == GraphDiagnosticNodeKind::Command) {
                        CHECK(node.PlacementKind == TYE_LOCATION_NAMED && node.PlacementRole == 9);
                        CHECK(std::any_of(package.Nodes.begin(), package.Nodes.end(), [&](const auto& source) { return source.Id == node.Command; }));
                        ++namedCommands;
                    }
                    CHECK(namedCommands == count);
                    const auto scope = worldHost->Worlds.ScopeOf(world.Value());
                    const auto provider = worldHost->Worlds.ScopeProvider();
                    const auto secondScope = worldHost->Worlds.ScopeOf(secondWorld.Value());
                    ScopeExecutionSnapshot scopes({{scope, provider.Query(provider.Context, scope)},
                        {secondScope, provider.Query(provider.Context, secondScope)}});
                    for (unsigned epoch = 0; epoch != (borrow && (mode == 6 || mode == 7) ? 1u : 3u); ++epoch) {
                        const auto result = executor.Execute(compiled.Value(), scopes);
                        if (mode == 8) {
                            CHECK(result.CoreFatal && result.StopReason == ExecutionStopReason::CallbackReentryRejected);
                            CHECK(!result.Executed && !evidence.Runs && !evidence.Denied);
                            continue;
                        }
                        if (result.Failed) for (const auto& issue : result.Issues) std::cerr << issue.Result.Code() << '\n';
                        if (borrow && (mode == 6 || mode == 7)) {
                            CHECK(result.Failed > 0);
                        } else CHECK(result.Executed == count && result.Failed == 0);
                        if (borrow && !evidence.ExpectedDenied)
                            CHECK(evidence.CheckExpired && evidence.CheckExpired(evidence.Consumer));
                        if (!publish && borrow && epoch == 0 && !evidence.ExpectedDenied && mode != 6 && mode != 7)
                            worldHost->Worlds.Cancel(candidate.Value());
                    }
                }
                if (mode != 8 && (!borrow || (mode != 6 && mode != 7))) CHECK(evidence.Runs == count * 6);
                if (borrow && !evidence.ExpectedDenied && mode != 6 && mode != 7)
                    CHECK(evidence.Reads == 6 && evidence.Writes == 6 && evidence.MappedIdentity == 12);
                if (borrow && evidence.ExpectedDenied && mode != 8) CHECK(evidence.Denied == 12);
                if (otherSnapshot) {
                    const auto* firstProvider = evidence.LastProvider; CHECK(firstProvider);
                    CommandPackageBuilder<SchedulerCommand> otherMerged(9934, 1);
                    for (const auto& unit : otherSnapshot->Units()) CHECK(otherMerged.Merge(unit->Commands()));
                    auto otherGraph = executor.Compile(std::move(otherMerged).Finish(), AmbiguousAccessPolicy::Reject); CHECK(otherGraph);
                    auto firstGraph = executor.Compile(package, AmbiguousAccessPolicy::Reject); CHECK(firstGraph);
                    const auto scope = worldHost->Worlds.ScopeOf(world.Value());
                    const auto provider = worldHost->Worlds.ScopeProvider();
                    ScopeExecutionSnapshot scopes({{scope, provider.Query(provider.Context, scope)}});
                    worldHost->Worlds.Cancel(otherCandidate);
                    CHECK(executor.Execute(otherGraph.Value(), scopes).Executed == 2);
                    CHECK(evidence.LastProvider && evidence.LastProvider != firstProvider);
                    CHECK(executor.Execute(firstGraph.Value(), scopes).Executed == 2);
                    CHECK(evidence.LastProvider == firstProvider && evidence.Reads == 8 && evidence.Writes == 8 && !evidence.BadOrder);
                }
                worldHost->Worlds.Cancel(candidate.Value());
                CHECK(!candidate.Value().IsValid() && !evidence.Destroys);
                if (!publish) {
                    worldHost->Worlds.PumpLocationObjectRetirement();
                    CHECK(!evidence.Destroys);
                }
            }
        }
        otherSnapshot.reset();
        worldHost->Worlds.Cancel(otherCandidate);
        CHECK(worldRoot->Revision() == revision && sibling.Parent() == worldRoot);
        worldHost->Worlds.Cancel(candidate.Value());
        if (publish) {
            auto transaction = worldHost->Worlds.PrepareInstanceQuiescence(owner);
            CHECK(transaction && evidence.Prepares == 2);
            const auto beforeCapture = ledger->Snapshot().Global.ChargedBytes;
            auto captured = worldHost->Worlds.CaptureQuiescedOwnedStateAtEpochBoundary(transaction.Value());
            CHECK(captured && evidence.Captures == 2 && ledger->Snapshot().Global.ChargedBytes > beforeCapture);
            CHECK(worldHost->Worlds.AbortInstanceQuiescence(transaction.Value()) && evidence.Aborts == 2);
            captured = decltype(captured)::Failure("test.released", "release capture pin");
            std::vector<WorldHandle> removed;
            for (const auto& target : targets) {
                if (std::find(removed.begin(), removed.end(), target.World) != removed.end()) continue;
                removed.push_back(target.World);
                auto removal = target.World.IsValid() ? worldHost->Worlds.PrepareUninstall(target.World, owner)
                    : worldHost->Worlds.PrepareStaticUninstall(owner);
                if (!removal) std::cerr << removal.GetError().Code() << ": " << removal.GetError().Message() << '\n';
                CHECK(removal && worldHost->Worlds.BuildCandidatePlan(removal.Value(), ledger.get()));
                CHECK(worldHost->Worlds.Commit(removal.Value()) && worldHost->Worlds.Retire(removal.Value()));
            }
            CHECK(evidence.Prepares == 4 && evidence.Commits == 2);
        }
        auto after = worldHost->Worlds.BuildRuntimePlanSnapshot(1, ledger.get()); CHECK(after);
        CHECK(after.Value()->Units().size() == original.Value()->Units().size());
        if (!publish) for (std::size_t i = 0; i != after.Value()->Units().size(); ++i)
            CHECK(after.Value()->Units()[i] == original.Value()->Units()[i]);
        for (unsigned pass = 0; pass != 2 && worldHost->Worlds.HasPendingLocationObjects(); ++pass)
            worldHost->Worlds.PumpLocationObjectRetirement();
        CHECK(evidence.Destroys == (borrow && mode == 9 ? 4u : 2u) && !evidence.Live && !evidence.BadOrder);
        }
        sibling.Disconnect(); CHECK(sibling.Parent() == nullptr);
    }
    root.reset(); CHECK(evidence.RootDestroys == 1 && code.expired());
    CHECK(directory->RequestClose(location));
    TyeLocationDriveRequestV1 drive{sizeof(drive), 1, TYE_LOCATION_DRIVE_REQUEST_HASH, 1, 1, 0, 0, LocationDirectory::NowNs() + 1000000000};
    CHECK(directory->Drive(location, drive)); CHECK(directory->Unregister(location));
    CHECK(!service.WrongThreadCalls && service.Releases == 1);
    custody.reset(); worldHost.reset(); directory.reset(); serviceLibrary.Release();
    CHECK(!ledger->Snapshot().Global.ChargedBytes && !ledger->Snapshot().Global.ReservedBytes);
    std::filesystem::remove(path); std::filesystem::remove(folder);
}
static void StaticLauncherInstallation(const char* servicePath, const char* modulePath) {
    LocationSourceEvidence evidence{};
    evidence.Mode = 1; evidence.Executable = 1; evidence.Topology = 1;
    evidence.Launcher = 1; evidence.Installation = 1; evidence.QuiesceMode = 1;
    auto library = NativeLibrary::Open(modulePath); CHECK(library);
    auto root = std::make_shared<SourceRootOwner>(); root->Library = std::move(library).Value();
    Symbol<void (*)(LocationSourceEvidence*)>(root->Library, "ConfigureLocationSource")(&evidence);
    TyeAbiModuleLoadHost host{}; host.StructSize = sizeof(host); host.AbiVersion = TYE_MODULE_ABI_VERSION;
    host.ContractHash = TYE_ABI_MODULE_HOST_CONTRACT_HASH;
    auto bootstrap = test::ModuleBootstrap(host); TyeAbiModuleError error{};
    CHECK(Symbol<TyeModuleBootstrapFunctionV1>(root->Library, TYE_MODULE_BOOTSTRAP_ENTRY)(
        &bootstrap, &root->Root, sizeof(root->Root), &error));
    const auto folder = CreateFixtureDirectory("tye-source-install-");
    const auto path = folder / "module.json";
    { std::ofstream out(path); out << abi::WriteModuleManifestV10(test::ModuleManifestInput(root->Root,
        std::filesystem::path(modulePath).filename().string())); CHECK(out); }
    auto manifest = service::LoadModuleManifest(path); CHECK(manifest);
    auto madeLedger = BudgetLedger::Create(BudgetLedgerConfig::Defaults()); CHECK(madeLedger);
    std::shared_ptr<BudgetLedger> ledger = std::move(madeLedger).Value();
    auto madeDirectory = LocationDirectory::Create(9962, ledger, 1); CHECK(madeDirectory);
    auto directory = std::move(madeDirectory).Value();
    LocationBridgeEvidence service;
    auto opened = NativeLibrary::Open(servicePath); CHECK(opened);
    auto serviceLibrary = std::move(opened).Value();
    auto open = Symbol<TyeLocationServiceV1 (*)(LocationBridgeEvidence*)>(serviceLibrary, "OpenLocationService");
    TyeLocationRegistrationV1 registration{sizeof(registration), 1, TYE_LOCATION_REGISTRATION_HASH, 9, 4096,
        16, 1, 1000000000, open(&service)};
    auto registered = directory->RegisterCurrent(registration, serviceLibrary.CodeLifetime()); CHECK(registered);
    std::shared_ptr<WindowHost> custody;
    auto worldHost = std::make_shared<WindowHost>(); worldHost->Custodian = &custody; worldHost->Directory = directory;
    CHECK(worldHost->Worlds.BindHostAccessRegistry(9962, ledger));
    CHECK(worldHost->Worlds.BindLocationObjectHost(directory, worldHost, WindowHost::Custody));
    const ModuleGenerationOwner owner{{62, 1}, 1};
    {
        auto proof = service::ModuleSourcePreparation::Create(root->Root, manifest.Value(), owner, ledger, root);
        if (!proof) std::cerr << proof.GetError().Code() << ": " << proof.GetError().Message() << '\n';
        CHECK(proof);
        const auto type = proof.Value()->Descriptor().Launchers.front().Launcher;
        auto request = service::ModuleSourcePreparation::PrepareObject(proof.Value(), TYE_PLAN_OBJECT_LAUNCHER, type); CHECK(request);
        auto controller = LocationObjectConstruction::Create(directory, registered.Value(), owner,
            LocationObjectConstruction::Kind::Launcher, type, {}); CHECK(controller);
        WorldManager::LocationQuiesceTarget input{{}, request.Value(), controller.Value()};
        auto candidate = worldHost->Worlds.PrepareSourceInstall(std::span(&input, 1));
        if (!candidate) std::cerr << candidate.GetError().Code() << ": " << candidate.GetError().Message() << '\n';
        CHECK(candidate && evidence.Constructs == 1 && evidence.Binds == 1 && evidence.Restores == 1 && evidence.PortRegisters == 1);
        {
            auto snapshot = worldHost->Worlds.BuildCandidatePlan(candidate.Value(), ledger.get());
            if (!snapshot) std::cerr << snapshot.GetError().Code() << ": " << snapshot.GetError().Message() << '\n';
            CHECK(snapshot);
            CommandPackageBuilder<SchedulerCommand> merged(9962, 1);
            for (const auto& unit : snapshot.Value()->Units()) CHECK(merged.Merge(unit->Commands()));
            auto package = std::move(merged).Finish(); CHECK(package.Nodes.size() == 2 && package.HostPlacements().size() == 2);
            CHECK(worldHost->Worlds.Commit(candidate.Value()) && worldHost->Worlds.HasStaticModuleBinding(owner));
            CHECK(worldHost->Worlds.Retire(candidate.Value()));
            worldHost->Worlds.Cancel(candidate.Value());
            Executor executor;
            for (auto mode : {ExecutionMode::Parallel, ExecutionMode::StrictStable}) {
                auto compiled = executor.Compile(package, AmbiguousAccessPolicy::Reject, false, mode); CHECK(compiled);
                auto report = executor.Execute(compiled.Value(), ScopeExecutionSnapshot{});
                CHECK(report.Executed == 2 && !report.Failed);
            }
            CHECK(evidence.Runs == 4 && !evidence.BadOrder);
        }
        auto removal = worldHost->Worlds.PrepareStaticUninstall(owner); CHECK(removal);
        CHECK(worldHost->Worlds.BuildCandidatePlan(removal.Value(), ledger.get()));
        CHECK(worldHost->Worlds.Commit(removal.Value()) && worldHost->Worlds.Retire(removal.Value()));
        CHECK(!worldHost->Worlds.HasStaticModuleBinding(owner) && evidence.Prepares == 1 && evidence.Commits == 1);
        worldHost->Worlds.Cancel(removal.Value());
        CHECK(worldHost->Worlds.PrepareLocationObjectShutdown());
        CHECK(evidence.Destroys == 1 && evidence.PortUnregisters == 1 && !evidence.Live && !evidence.BadOrder);
    }
    root.reset(); CHECK(evidence.RootDestroys == 1);
    CHECK(directory->RequestClose(registered.Value()));
    TyeLocationDriveRequestV1 drain{sizeof(drain), 1, TYE_LOCATION_DRIVE_REQUEST_HASH, 1, 1, 0, 0, LocationDirectory::NowNs() + 1000000000};
    CHECK(directory->Drive(registered.Value(), drain)); CHECK(directory->Unregister(registered.Value()));
    CHECK(!service.WrongThreadCalls && service.Releases == 1);
    custody.reset(); worldHost.reset(); directory.reset(); serviceLibrary.Release();
    CHECK(!ledger->Snapshot().Global.ChargedBytes && !ledger->Snapshot().Global.ReservedBytes);
    std::filesystem::remove(path); std::filesystem::remove(folder);
}

static void PlacementTransport() {
    const ExecutionNodeId node{{51, 1, 1}, 0};
    auto calls = std::make_shared<unsigned>(0);
    SchedulerCommand command;
    command.Name = "placement"; command.Instance = calls;
    command.Invoke = [](void* p, CommandRunContext&) noexcept {
        ++*static_cast<unsigned*>(p); return CommandResult::Success();
    };
    CommandPackageBuilder<SchedulerCommand> builder(51, 1);
    CHECK(builder.AddNode(node, command));
    auto legacy = std::move(builder).Finish();
    auto named = legacy;
    CHECK(HostCommandPlacementAccess::Declare(named, node, TYE_LOCATION_NAMED, 9));
    CHECK(!HostCommandPlacementAccess::Declare(named, node, TYE_LOCATION_NAMED, 9));
    CHECK(MakePlanUnitFingerprint({}, {}, {}, named) != MakePlanUnitFingerprint({}, {}, {}, legacy));
    auto otherRole = legacy;
    CHECK(HostCommandPlacementAccess::Declare(otherRole, node, TYE_LOCATION_NAMED, 10));
    CHECK(MakePlanUnitFingerprint({}, {}, {}, named) != MakePlanUnitFingerprint({}, {}, {}, otherRole));
    Executor executor;
    const auto reject = [&](const auto& package, const char* code) {
        for (auto mode : {ExecutionMode::Parallel, ExecutionMode::StrictStable}) {
            auto compiled = executor.Compile(package, AmbiguousAccessPolicy::Reject, false, mode);
            CHECK(!compiled && compiled.GetError().Code() == code);
        }
        CHECK(*calls == 0);
    };
    reject(named, "location.command_grant_required");
    CommandPackageBuilder<SchedulerCommand> merged(51, 1);
    CHECK(merged.Merge(named));
    reject(std::move(merged).Finish(), "location.command_grant_required");
    CommandPackageBuilder<SchedulerCommand> transformed(51, 1);
    CHECK(transformed.TransformFrom(named, [](const auto& input) { return Result<SchedulerCommand>::Success(input); }));
    reject(std::move(transformed).Finish(), "location.command_grant_required");
    CommandPackageBuilder<SchedulerCommand> mapped(51, 1);
    CHECK(mapped.AddNode(node, command));
    const CommandBoundaryMapping identity{node, {{node}, {node}}};
    CHECK(mapped.ImportMappedMetadata(named, std::span(&identity, 1)));
    reject(std::move(mapped).Finish(), "location.command_grant_required");
    CommandPackageBuilder<SchedulerCommand> fanout(51, 1);
    const ExecutionNodeId other{node.Origin, 1};
    const CommandBoundaryMapping expanded{node, {{node, other}, {node, other}}};
    auto unsupported = fanout.ImportMappedMetadata(named, std::span(&expanded, 1));
    CHECK(!unsupported && unsupported.GetError().Code() == "location.command_mapping_unsupported");
    auto conflict = named; conflict.Nodes.front().Command.Affinity = ExecutionAffinity::SchedulerThread;
    reject(conflict, "location.command_affinity_conflict");
    auto missing = named; missing.Nodes.clear();
    reject(missing, "location.command_node_missing");
    for (auto mode : {ExecutionMode::Parallel, ExecutionMode::StrictStable}) {
        auto compiled = executor.Compile(legacy, AmbiguousAccessPolicy::Reject, false, mode); CHECK(compiled);
        const auto report = executor.Execute(compiled.Value(), ScopeExecutionSnapshot{});
        CHECK(report.Failed == 0 && report.Executed == 1);
    }
    CHECK(*calls == 2);
}
// The same real C/SDK authors also exercise ordinary Plan1 through the common
// installation transaction. This path has no Location controller or projection.
static void OrdinaryControlCandidate(const char* modulePath, bool staticScope) {
    LocationSourceEvidence evidence{};
    evidence.Ordinary = 1; evidence.Mode = 0; evidence.Topology = 1;
    evidence.ControlBorrow = 1; evidence.StaticControl = staticScope;
    auto library = NativeLibrary::Open(modulePath); CHECK(library);
    auto root = std::make_shared<SourceRootOwner>(); root->Library = std::move(library).Value();
    Symbol<void (*)(LocationSourceEvidence*)>(root->Library, "ConfigureLocationSource")(&evidence);
    TyeAbiModuleLoadHost host{}; host.StructSize = sizeof(host); host.AbiVersion = TYE_MODULE_ABI_VERSION;
    host.ContractHash = TYE_ABI_MODULE_HOST_CONTRACT_HASH;
    auto bootstrap = test::ModuleBootstrap(host); TyeAbiModuleError error{};
    CHECK(Symbol<TyeModuleBootstrapFunctionV1>(root->Library, TYE_MODULE_BOOTSTRAP_ENTRY)(
        &bootstrap, &root->Root, sizeof(root->Root), &error));
    const auto folder = CreateFixtureDirectory("tye-common-control-");
    const auto path = folder / "module.json";
    { std::ofstream out(path); out << abi::WriteModuleManifestV10(test::ModuleManifestInput(root->Root,
        std::filesystem::path(modulePath).filename().string())); CHECK(out); }
    auto manifest = service::LoadModuleManifest(path); CHECK(manifest);
    auto madeLedger = BudgetLedger::Create(BudgetLedgerConfig::Defaults()); CHECK(madeLedger);
    std::shared_ptr<BudgetLedger> ledger = std::move(madeLedger).Value();
    const ModuleGenerationOwner owner{{52, 1}, 1};
    {
        EventLog events; WorldManager worlds(events); Executor executor;
        CHECK(worlds.BindHostAccessRegistry(9951, ledger));
        auto world = worlds.CreateWorld("ordinary-control", ValidationMode::Safe); CHECK(world);
        // Ordinary Plan1 uses the existing loader's selection/copy rules. Its
        // legal zero minimum is not a Location Source preparation floor.
        TyeModuleProtocolSelectionV1 selected{};
        CHECK(TyeSelectModuleProtocolsV1(&root->Root, 16, &selected) && selected.Plan);
        auto copied = service::CopyRuntimeModuleDescriptor(*selected.Metadata->Descriptor,
            {root->Root.Protocols, root->Root.ProtocolCount}, selected.Plan);
        CHECK(copied && service::ValidateRuntimeDescriptorMatchesManifest(copied.Value(), manifest.Value()));
        auto descriptor = std::move(copied).Value();
        auto planBudget = std::make_shared<ModulePlanBudgetState>();
        planBudget->Ledger = ledger.get(); planBudget->Policy = ledger->Config();
        planBudget->Owner = {MakeTypeId("tye.module.plan"), (std::uint64_t(owner.Module.Generation) << 32) | owner.Module.Index, owner.CodeGeneration};
        CHECK(planBudget->Supports(*selected.Plan->Declaration));
        descriptor.PlanPolicyFingerprint = planBudget->PolicyFingerprint();
        descriptor.Async.ManifestFingerprint = manifest.Value().Async.ManifestFingerprint;
        for (auto& control : descriptor.Controls) control.Plan.Budget = planBudget;
        for (auto& system : descriptor.Systems) system.Plan.Budget = planBudget;
        auto candidate = staticScope
            ? worlds.PrepareStaticInstall(owner, {}, descriptor, root)
            : worlds.PrepareInstall(world.Value(), owner, {}, descriptor, root);
        if (!candidate) std::cerr << candidate.GetError().Code() << ": " << candidate.GetError().Message() << '\n';
        CHECK(candidate && evidence.Constructs == 2 && !evidence.CommandBinds);
        auto snapshot = worlds.BuildCandidatePlan(candidate.Value(), ledger.get());
        if (!snapshot) std::cerr << snapshot.GetError().Code() << ": " << snapshot.GetError().Message() << '\n';
        CHECK(snapshot && evidence.CommandBinds == 2);
        CommandPackageBuilder<SchedulerCommand> merged(9951, 1);
        for (const auto& unit : snapshot.Value()->Units()) CHECK(merged.Merge(unit->Commands()));
        auto package = std::move(merged).Finish();
        CHECK(package.Nodes.size() == 2 && package.Accesses.size() == 2 && package.HostPlacements().empty());
        CHECK(worlds.Commit(candidate.Value()));
        const auto scope = worlds.ScopeOf(world.Value());
        const auto scopes = worlds.ScopeProvider();
        for (auto mode : {ExecutionMode::Parallel, ExecutionMode::StrictStable}) {
            auto graph = executor.Compile(package, AmbiguousAccessPolicy::Reject, false, mode); CHECK(graph);
            auto report = executor.Execute(graph.Value(), ScopeExecutionSnapshot({{scope, scopes.Query(scopes.Context, scope)}}));
            CHECK(report.Executed == 2 && !report.Failed);
            CHECK(evidence.CheckExpired && evidence.CheckExpired(evidence.Consumer));
        }
        CHECK(evidence.Reads == 2 && evidence.Writes == 2 && evidence.CommandBinds == 2 && !evidence.BadOrder);
        if(!staticScope){
            const auto type=descriptor.Controls.front().Type;const auto original=worlds.Get(world.Value())->Locals.at(type).Value;const auto revision=worlds.Get(world.Value())->BindingRevision;
            auto unchanged=worlds.PrepareSourceRefresh(world.Value(),type,owner);CHECK(!unchanged && unchanged.GetError().Code()=="world.source_refresh_unchanged");
            auto wrong=owner;++wrong.CodeGeneration;auto rejected=worlds.PrepareSourceRefresh(world.Value(),type,wrong);CHECK(!rejected && evidence.CommandBinds==2);
            CHECK(Symbol<std::uint32_t(*)()>(root->Library,"RebuildOrdinarySource")());
            const auto bindsBefore=evidence.CommandBinds;evidence.RuntimeFailure=2;
            auto rejectedRefresh=worlds.PrepareSourceRefresh(world.Value(),type,owner);
            if (!rejectedRefresh) std::cerr << rejectedRefresh.GetError().Code() << ": " << rejectedRefresh.GetError().Message() << '\n';
            CHECK(rejectedRefresh);
            auto refusedPlan=worlds.BuildCandidatePlan(rejectedRefresh.Value(),ledger.get());CHECK(!refusedPlan && evidence.CommandBinds==bindsBefore+1 && !evidence.BadOrder);
            worlds.Cancel(rejectedRefresh.Value());evidence.RuntimeFailure=0;
            auto refresh=worlds.PrepareSourceRefresh(world.Value(),type,owner);CHECK(refresh);auto fresh=worlds.BuildCandidatePlan(refresh.Value(),ledger.get());
            if(!fresh)std::cerr<<fresh.GetError().Code()<<": "<<fresh.GetError().Message()<<'\n';CHECK(fresh && evidence.CommandBinds==bindsBefore+3 && !evidence.BadOrder);
            worlds.Cancel(refresh.Value());fresh.Value().reset();CHECK(worlds.Get(world.Value())->Locals.at(type).Value==original && worlds.Get(world.Value())->BindingRevision==revision && evidence.Destroys==0);
            auto oldGraph=executor.Compile(package,AmbiguousAccessPolicy::Reject,false,ExecutionMode::Parallel);CHECK(oldGraph);auto oldReport=executor.Execute(oldGraph.Value(),ScopeExecutionSnapshot({{scope,scopes.Query(scopes.Context,scope)}}));CHECK(oldReport.Executed==2 && !oldReport.Failed);
            auto retry=worlds.PrepareSourceRefresh(world.Value(),type,owner);CHECK(retry);auto accepted=worlds.BuildCandidatePlan(retry.Value(),ledger.get());CHECK(accepted && worlds.Commit(retry.Value()));
            CHECK(worlds.Get(world.Value())->Locals.at(type).Value==original && worlds.Get(world.Value())->BindingRevision==revision+1 && evidence.Constructs==2 && !evidence.Destroys);
            CommandPackageBuilder<SchedulerCommand> next(9951,2);for(const auto& unit:accepted.Value()->Units())CHECK(next.Merge(unit->Commands()));auto commands=std::move(next).Finish();
            // Refresh adds two provider commands. The consumer's two original
            // commands must still use the same live Control.
            auto graph=executor.Compile(commands,AmbiguousAccessPolicy::Reject,false,ExecutionMode::StrictStable);CHECK(graph);auto report=executor.Execute(graph.Value(),ScopeExecutionSnapshot({{scope,scopes.Query(scopes.Context,scope)}}));CHECK(report.Executed==4 && !report.Failed && !evidence.BadOrder);
            CHECK(evidence.Reads == 4 && evidence.Writes == 4);
            CHECK(worlds.Retire(retry.Value()));
        }
    }
    CHECK(evidence.Destroys == 2 && !evidence.Live && !evidence.BadOrder);
    root.reset(); CHECK(evidence.RootDestroys == 1);
    CHECK(!ledger->Snapshot().Global.ChargedBytes && !ledger->Snapshot().Global.ReservedBytes);
    std::filesystem::remove(path); std::filesystem::remove(folder);
}

struct OwnerCpuEvidence {
    std::atomic<bool> Busy{false};
    std::atomic<bool> EpilogueBusy{false};
    std::atomic<unsigned> Order{0}, MainTicks{0}, OtherTicks{0};
    std::atomic<unsigned> MainEpilogueTicks{0}, OtherEpilogueTicks{0}, Epilogues{0};
    std::atomic<std::uint64_t> Value{0};
    static inline OwnerCpuEvidence* Active = nullptr;
};
struct OwnerCpuCommand {
    OwnerCpuEvidence* Evidence;
    explicit OwnerCpuCommand(OwnerCpuEvidence* value) : Evidence(value) {}
    void Bind(CommandBindContext&) noexcept {}
    CommandResult Run(CommandRunContext&) noexcept {
        CHECK(Evidence->Order.load() == 1);
        Evidence->Busy = true;
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
        std::uint64_t value = 1;
        do {
            for (unsigned n = 0; n != 4096; ++n) { value ^= value << 13; value ^= value >> 7; value ^= value << 17; }
            Evidence->Value.store(value, std::memory_order_relaxed);
        } while (std::chrono::steady_clock::now() < until);
        Evidence->Busy = false;
        Evidence->Order = 2;
        return CommandResult::Success();
    }
};
static void TwoOwnerExecution(const char* servicePath, const char* modulePath, bool isolatedRoots) {
    LocationSourceEvidence evidence[2]{};
    LocationBridgeEvidence services[2];
    OwnerCpuEvidence cpu;
    struct PrepareHold {
        std::atomic<bool> Active{false}, Entered{false}, Release{false};
        std::atomic<unsigned> Phase{8};
    } prepareHold;
    struct Observation {
        OwnerCpuEvidence* Cpu; std::thread::id Owner; unsigned Index;
        LocationDirectory* Directory = nullptr; TyeAbiOpaqueHandle Location{};
        bool SawCleanupBeforeNamed = false;
        PrepareHold* Hold = nullptr;
    } observations[2];
    auto madeLedger = BudgetLedger::Create(BudgetLedgerConfig::Defaults()); CHECK(madeLedger);
    std::shared_ptr<BudgetLedger> ledger = std::move(madeLedger).Value();
    auto madeDirectory = LocationDirectory::Create(9980, ledger, 2); CHECK(madeDirectory);
    auto directory = std::move(madeDirectory).Value();
    std::shared_ptr<WindowHost> custody;
    auto host = std::make_shared<WindowHost>(); host->Directory = directory; host->Custodian = &custody;
    CHECK(host->Worlds.BindHostAccessRegistry(9981, ledger));
    CHECK(host->Worlds.BindLocationObjectHost(directory, host, WindowHost::Custody));
    auto serviceOpened = NativeLibrary::Open(servicePath); CHECK(serviceOpened);
    auto serviceLibrary = std::move(serviceOpened).Value();
    auto open = Symbol<TyeLocationServiceV1 (*)(LocationBridgeEvidence*)>(serviceLibrary, "OpenLocationService");
    const auto folder = CreateFixtureDirectory("tye-two-owner-");
    std::shared_ptr<SourceRootOwner> roots[2];
    std::shared_ptr<const service::ModuleSourcePreparation> proofs[2];
    WorldHandle worlds[2];
    TyeAbiOpaqueHandle locations[2]{};
    std::optional<WorldManager::LocationQuiesceTarget> targets[2];
    WorldChangeCandidate publishedHistory[2];
    std::optional<WorldManager::LocationQuiesceTarget> scratchTargets[2];
    std::shared_ptr<ISystemHost> scratchPlans[2];
    std::atomic<unsigned> scratchRequested{0}, scratchPrepared{0};
    std::atomic<unsigned> remoteTurns{0};
    for (unsigned i = 0; i != 2; ++i) {
        evidence[i].Mode = 1; evidence[i].Executable = 1; evidence[i].Installation = 1; evidence[i].Role = 9 + i;
        observations[i] = {&cpu, {}, i}; evidence[i].Host = &observations[i];
        observations[i].Hold = &prepareHold;
        evidence[i].QuiesceMode = 1;
        evidence[i].Observe = [](void* p, std::uint32_t phase) {
            auto& o = *static_cast<Observation*>(p);
            CHECK(o.Owner == std::this_thread::get_id());
            if (phase == o.Hold->Phase.load() && o.Index == 1 && o.Hold->Active.load()) {
                o.Hold->Entered = true;
                const auto deadline = LocationDirectory::NowNs() + 2000000000;
                while (!o.Hold->Release.load() && LocationDirectory::NowNs() < deadline)
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                CHECK(o.Hold->Release);
            }
            if (phase == 4) {
                const auto expected = o.Index == 0 ? 0u : 2u;
                CHECK(o.Cpu->Order.fetch_add(1) == expected);
            }
        };
        services[i].PollContext = &observations[i];
        services[i].OnPoll = [](void* p, std::uint64_t deadline) {
            auto& o = *static_cast<Observation*>(p);
            CHECK(o.Owner == std::this_thread::get_id());
            if (o.Index == 0 && !o.SawCleanupBeforeNamed && o.Directory &&
                o.Directory->Inspect(o.Location).Value().CleanupPending == 1) {
                // Consume at most this service slice while the graph schedules
                // its ready node. Never invent a longer platform deadline.
                if (o.Directory->Inspect(o.Location).Value().Queued == 2) o.SawCleanupBeforeNamed = true;
                else {
                    const auto now = LocationDirectory::NowNs();
                    if (now < deadline) std::this_thread::sleep_for(std::chrono::nanoseconds(deadline - now));
                }
            }
            if (o.Cpu->Busy.load()) (o.Index ? o.Cpu->OtherTicks : o.Cpu->MainTicks).fetch_add(1);
            if (o.Cpu->EpilogueBusy.load()) (o.Index ? o.Cpu->OtherEpilogueTicks : o.Cpu->MainEpilogueTicks).fetch_add(1);
        };
        const auto image = isolatedRoots ? folder / ("owner-" + std::to_string(i) + std::filesystem::path(modulePath).extension().string()) : std::filesystem::path(modulePath);
        if (isolatedRoots) CHECK(std::filesystem::copy_file(modulePath, image));
        auto opened = NativeLibrary::Open(image); CHECK(opened);
        roots[i] = std::make_shared<SourceRootOwner>(); roots[i]->Library = std::move(opened).Value();
        Symbol<void (*)(LocationSourceEvidence*)>(roots[i]->Library, "ConfigureLocationSource")(&evidence[i]);
        TyeAbiModuleLoadHost moduleHost{}; moduleHost.StructSize = sizeof(moduleHost);
        moduleHost.AbiVersion = TYE_MODULE_ABI_VERSION; moduleHost.ContractHash = TYE_ABI_MODULE_HOST_CONTRACT_HASH;
        auto bootstrap = test::ModuleBootstrap(moduleHost); TyeAbiModuleError error{};
        CHECK(Symbol<TyeModuleBootstrapFunctionV1>(roots[i]->Library, TYE_MODULE_BOOTSTRAP_ENTRY)(
            &bootstrap, &roots[i]->Root, sizeof(roots[i]->Root), &error));
        const auto path = folder / (std::to_string(i) + ".json");
        { std::ofstream out(path); out << abi::WriteModuleManifestV10(test::ModuleManifestInput(roots[i]->Root,
            std::filesystem::path(modulePath).filename().string())); CHECK(out); }
        auto manifest = service::LoadModuleManifest(path); CHECK(manifest);
        auto proof = service::ModuleSourcePreparation::Create(roots[i]->Root, manifest.Value(), {{61 + i, 1}, 1}, ledger, roots[i]); CHECK(proof);
        proofs[i] = std::move(proof).Value();
        auto world = host->Worlds.CreateWorld("two-owner", ValidationMode::Safe); CHECK(world); worlds[i] = world.Value();
    }
    const auto install = [&](unsigned i) {
        observations[i].Owner = std::this_thread::get_id();
        TyeLocationRegistrationV1 registration{sizeof(registration), 1, TYE_LOCATION_REGISTRATION_HASH,
            9 + i, 4096, 16, 2, 1000000, open(&services[i])};
        auto registered = directory->RegisterCurrent(registration, serviceLibrary.CodeLifetime()); CHECK(registered);
        locations[i] = registered.Value();
        observations[i].Directory = directory.get(); observations[i].Location = locations[i];
        auto request = service::ModuleSourcePreparation::PrepareObject(proofs[i], TYE_PLAN_OBJECT_SYSTEM,
            proofs[i]->Descriptor().Systems.front().Type); CHECK(request);
        auto controller = LocationObjectConstruction::Create(directory, locations[i], proofs[i]->Owner(),
            LocationObjectConstruction::Kind::System, request.Value().Selected()->Id, worlds[i]); CHECK(controller);
        WorldManager::LocationQuiesceTarget target{worlds[i], request.Value(), controller.Value()};
        targets[i] = target;
        auto candidate = host->Worlds.PrepareSourceInstall(std::span{&target, 1});
        if (!candidate) std::cerr << "two owner install index=" << i << ' ' << candidate.GetError().Code() << ": " << candidate.GetError().Message() << '\n';
        CHECK(candidate);
        auto plan = host->Worlds.BuildCandidatePlan(candidate.Value(), ledger.get()); CHECK(plan);
        CHECK(host->Worlds.Commit(candidate.Value()) && host->Worlds.Retire(candidate.Value()));
        // A completed transaction remains queryable after later uninstall;
        // its preparation pins must not keep either owner registration alive.
        publishedHistory[i] = std::move(candidate).Value();
    };
    const auto retire = [&](unsigned i) {
        auto removal = host->Worlds.PrepareUninstall(worlds[i], proofs[i]->Owner()); CHECK(removal);
        CHECK(host->Worlds.BuildCandidatePlan(removal.Value(), ledger.get()));
        CHECK(host->Worlds.Commit(removal.Value()) && host->Worlds.Retire(removal.Value()));
        host->Worlds.Cancel(removal.Value());
        host->Worlds.PumpLocationObjectRetirement();
        std::cout << "Two owner retired objects: owner=" << i << " destroys=" << evidence[i].Destroys
            << " constructs=" << evidence[i].Constructs << " retirement_rounds=3\n";
        CHECK(evidence[i].Destroys == (i == 0 ? 6u : isolatedRoots ? 7u : 10u) &&
            evidence[i].Destroys == evidence[i].Constructs && !evidence[i].Live);
        CHECK(directory->RequestClose(locations[i]));
        directory->DriveCurrentOwner(LocationDirectory::NowNs() + 1000000);
        CHECK(directory->Unregister(locations[i]));
        CHECK(!publishedHistory[i].IsValid() && publishedHistory[i].CandidateOwner() == proofs[i]->Owner());
    };
    install(0);
    const auto makeScratch = [&](unsigned i) {
        auto world = host->Worlds.CreateWorld("commit-scratch", ValidationMode::Safe); CHECK(world);
        auto request = service::ModuleSourcePreparation::PrepareObject(proofs[i], TYE_PLAN_OBJECT_SYSTEM,
            proofs[i]->Descriptor().Systems.front().Type); CHECK(request);
        auto object = LocationObjectConstruction::Create(directory, locations[i], proofs[i]->Owner(),
            LocationObjectConstruction::Kind::System, request.Value().Selected()->Id, world.Value()); CHECK(object);
        auto plan = host->Worlds.PrepareLocationPlan(world.Value(), request.Value(), object.Value()); CHECK(plan);
        scratchTargets[i].emplace(WorldManager::LocationQuiesceTarget{world.Value(), request.Value(), object.Value()});
        scratchPlans[i] = std::move(plan).Value();
    };
    std::promise<void> prepared;
    std::atomic<bool> finish{false};
    std::thread other([&] {
        install(1); prepared.set_value();
        while (!finish.load()) {
            if (scratchRequested.load() != scratchPrepared.load()) {
                // Preparation is still owner-local in W2's current input;
                // management waits for this handoff and does not concurrently
                // access World containers. This is not remote construction.
                makeScratch(1);
                scratchPrepared = scratchRequested.load();
            }
            directory->DriveCurrentOwner(LocationDirectory::NowNs() + 1000000);
            ++remoteTurns;
            auto health = directory->Inspect(locations[1]); CHECK(health);
            CHECK(directory->WaitForProgress(locations[1], health.Value().ProgressRevision,
                LocationDirectory::NowNs() + 1000000));
        }
        retire(1);
    });
    prepared.get_future().get();
    CHECK(observations[0].Owner != observations[1].Owner);
    {
        // Management stays on this thread. Only the owned lifecycle payload is
        // sent to the second owner; no coordinator/World lock surrounds wait.
        auto remote = host->Worlds.PrepareLocationQuiescence(std::span(&*targets[1], 1),
            LocationDirectory::NowNs() + 2000000000);
        CHECK(remote && remote.Value().Phase() == WorldQuiescePhase::Prepared);
        const auto abort = host->Worlds.AbortInstanceQuiescence(remote.Value());
        CHECK(!abort && remote.Value().Phase() != WorldQuiescePhase::Aborted);
        const auto deadline = LocationDirectory::NowNs() + 2000000000;
        while (remote.Value().Phase() != WorldQuiescePhase::Aborted && LocationDirectory::NowNs() < deadline) {
            host->Worlds.PumpLocationObjectRetirement();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if (remote.Value().Phase() != WorldQuiescePhase::Aborted) {
            const auto health = directory->Inspect(locations[1]); CHECK(health);
            std::cerr << "remote Abort: " << abort.GetError().Code() << ", phase=" << static_cast<unsigned>(remote.Value().Phase())
                << ", queued=" << health.Value().Queued << ", running=" << health.Value().Running
                << ", cleanup=" << health.Value().CleanupPending << '\n';
        }
        CHECK(remote.Value().Phase() == WorldQuiescePhase::Aborted);
        CHECK(evidence[1].Prepares == 1 && evidence[1].Aborts == 1 && !evidence[1].Destroys);
    }
    {
        SystemHost<WorldCommand> cpuHost("independent-cpu", ModuleHandle{});
        auto update = cpuHost.BeginUpdate(); update.Bind<OwnerCpuCommand>(CommandSpec{"CPU.200ms"}, &cpu); CHECK(update.Commit());
        CHECK(cpuHost.Connect(*host->Worlds.Get(worlds[0])->RootSystemHost, BoundaryContract::ScopedServices()));
        auto snapshot = host->Worlds.BuildRuntimePlanSnapshot(1, ledger.get()); CHECK(snapshot);
        CommandPackageBuilder<SchedulerCommand> merged(9981, 1);
        for (const auto& unit : snapshot.Value()->Units()) CHECK(merged.Merge(unit->Commands()));
        auto package = std::move(merged).Finish(); CHECK(package.Nodes.size() == 3);
        ExecutionNodeId named[2], cpuNode;
        for (const auto& node : package.Nodes) {
            if (node.Command.Owner == proofs[0]->Owner()) named[0] = node.Id;
            else if (node.Command.Owner == proofs[1]->Owner()) named[1] = node.Id;
            else cpuNode = node.Id;
        }
        CHECK(named[0].IsValid() && named[1].IsValid() && cpuNode.IsValid());
        package.Edges.push_back({named[0], cpuNode, ExecutionEdgeKind::Dependency});
        package.Edges.push_back({cpuNode, named[1], ExecutionEdgeKind::Dependency});
        const auto provider = host->Worlds.ScopeProvider();
        const auto firstScope = host->Worlds.ScopeOf(worlds[0]), secondScope = host->Worlds.ScopeOf(worlds[1]);
        ScopeExecutionSnapshot scopes({{firstScope, provider.Query(provider.Context, firstScope)},
            {secondScope, provider.Query(provider.Context, secondScope)}});
        Executor executor; CHECK(executor.ConfigureCompiledDiagnostics(*ledger));
        OwnerCpuEvidence::Active = &cpu;
        graph_compile_test::SetEpilogueObserver([]() noexcept {
            auto& e = *OwnerCpuEvidence::Active;
            e.EpilogueBusy = true;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            e.EpilogueBusy = false; ++e.Epilogues;
        });
        for (auto mode : {ExecutionMode::Parallel, ExecutionMode::StrictStable}) {
            cpu.Order = 0; cpu.MainTicks = 0; cpu.OtherTicks = 0;
            cpu.MainEpilogueTicks = 0; cpu.OtherEpilogueTicks = 0; cpu.Epilogues = 0;
            auto compiled = executor.Compile(package, AmbiguousAccessPolicy::Reject, false, mode); CHECK(compiled);
            // Release a real cancelled candidate after the last normal World
            // pump. Its original-owner cleanup must progress inside Execute;
            // no next PrepareForEpoch, publication or Shutdown can rescue it.
            const auto destroyedBefore = evidence[0].Destroys;
            observations[0].SawCleanupBeforeNamed = false;
            auto scratchWorld = host->Worlds.CreateWorld("queued-cleanup", ValidationMode::Safe); CHECK(scratchWorld);
            {
                auto request = service::ModuleSourcePreparation::PrepareObject(proofs[0], TYE_PLAN_OBJECT_SYSTEM,
                    proofs[0]->Descriptor().Systems.front().Type); CHECK(request);
                auto controller = LocationObjectConstruction::Create(directory, locations[0], proofs[0]->Owner(),
                    LocationObjectConstruction::Kind::System, request.Value().Selected()->Id, scratchWorld.Value()); CHECK(controller);
                WorldManager::LocationQuiesceTarget target{scratchWorld.Value(), request.Value(), controller.Value()};
                auto candidate = host->Worlds.PrepareSourceInstall(std::span{&target, 1}); CHECK(candidate);
                auto retained = host->Worlds.BuildCandidatePlan(candidate.Value(), ledger.get()); CHECK(retained);
                host->Worlds.Cancel(candidate.Value());
                CHECK(evidence[0].Destroys == destroyedBefore);
            }
            CHECK(evidence[0].Destroys == destroyedBefore);
            CHECK(directory->Inspect(locations[0]).Value().CleanupPending == 1);
            auto result = executor.Execute(compiled.Value(), scopes);
            if (result.Failed) for (const auto& issue : result.Issues) std::cerr << issue.Result.Code() << '\n';
            CHECK(result.Executed == 3 && !result.Failed && cpu.Order == 3 && cpu.Value != 0);
            CHECK(cpu.MainTicks > 2 && cpu.OtherTicks > 2);
            CHECK(cpu.Epilogues == 1 && !cpu.EpilogueBusy && cpu.MainEpilogueTicks > 2 && cpu.OtherEpilogueTicks > 2);
            CHECK(evidence[0].Destroys == destroyedBefore + 1);
            CHECK(observations[0].SawCleanupBeforeNamed);
            CHECK(directory->Inspect(locations[0]).Value().CleanupPending == 0);
        }
        graph_compile_test::SetEpilogueObserver(nullptr); OwnerCpuEvidence::Active = nullptr;
        // Failed wake still accepts exactly one real Named invocation, then
        // cancels it before owner entry. Dependent CPU/remote callbacks must not
        // run, and health recovery must not replay the cancelled invocation.
        for (auto mode : {ExecutionMode::Parallel, ExecutionMode::StrictStable}) {
            auto compiled = executor.Compile(package, AmbiguousAccessPolicy::Reject, false, mode); CHECK(compiled);
            services[0].FailWake = true;
            auto cancelled = executor.Execute(compiled.Value(), scopes);
            CHECK(cancelled.Failed == 1 && !cancelled.Executed);
            CHECK(evidence[0].Runs == 2 && evidence[1].Runs == 2);
            services[0].FailWake = false;
            auto health = directory->Inspect(locations[0]); CHECK(health && health.Value().Health == TYE_LOCATION_BLOCKED);
            TyeLocationResumeRequestV1 resume{sizeof(resume), 1, TYE_LOCATION_RESUME_REQUEST_HASH,
                health.Value().LastWakeFailureRevision, 9980, LocationDirectory::NowNs() + 1000000000};
            CHECK(directory->ResumeCurrent(locations[0], resume));
            CHECK(directory->Inspect(locations[0]).Value().Queued == 0);
        }
        cpuHost.Disconnect();
    }
    {
        prepareHold.Active = true;
        auto cancelled = host->Worlds.PrepareLocationQuiescence(std::span(&*targets[1], 1),
            LocationDirectory::NowNs() + 250000000);
        CHECK(!cancelled && prepareHold.Entered && !prepareHold.Release);
        host->Worlds.PumpLocationObjectRetirement();
        CHECK(evidence[1].Aborts == 1 && !evidence[1].Destroys);
        CHECK(!host->Worlds.PrepareLocationQuiescence(std::span(&*targets[1], 1),
            LocationDirectory::NowNs() + 100000000));
        prepareHold.Active = false; prepareHold.Release = true;
        Result<WorldQuiesceTransaction> next = Result<WorldQuiesceTransaction>::Failure("test.pending", "pending original rollback");
        const auto deadline = LocationDirectory::NowNs() + 2000000000;
        while (!next && LocationDirectory::NowNs() < deadline) {
            host->Worlds.PumpLocationObjectRetirement();
            next = host->Worlds.PrepareLocationQuiescence(std::span(&*targets[1], 1), deadline);
            if (!next) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        CHECK(next && evidence[1].Prepares == 3 && evidence[1].Aborts == 2);
        CHECK(!host->Worlds.AbortInstanceQuiescence(next.Value()));
        while (next.Value().Phase() != WorldQuiescePhase::Aborted && LocationDirectory::NowNs() < deadline) {
            host->Worlds.PumpLocationObjectRetirement();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        CHECK(next.Value().Phase() == WorldQuiescePhase::Aborted && evidence[1].Aborts == 3);
    }
    {
        const std::array selected{*targets[0], *targets[1]};
        const auto before = ledger->Snapshot().Global;
        const auto mainAborts = evidence[0].Aborts, remoteAborts = evidence[1].Aborts;
        prepareHold.Entered = false; prepareHold.Release = false;
        prepareHold.Phase = 8; prepareHold.Active = true;
        auto cancelled = host->Worlds.PrepareLocationQuiescence(selected,
            LocationDirectory::NowNs() + 250000000);
        CHECK(!cancelled && prepareHold.Entered && !prepareHold.Release);
        // Later Prepare still physically owns B. Earlier A cannot Abort yet,
        // even though cancellation has logically returned to management.
        host->Worlds.PumpLocationObjectRetirement();
        CHECK(evidence[0].Aborts == mainAborts && evidence[1].Aborts == remoteAborts);
        for (const auto& target : selected)
            CHECK(!host->Worlds.PrepareLocationQuiescence(std::span(&target, 1),
                LocationDirectory::NowNs() + 100000000));
        prepareHold.Active = false; prepareHold.Release = true;
        {
            Result<WorldQuiesceTransaction> next = Result<WorldQuiesceTransaction>::Failure("test.pending", "rollback pending");
            const auto deadline = LocationDirectory::NowNs() + 2000000000;
            while (!next && LocationDirectory::NowNs() < deadline) {
                host->Worlds.PumpLocationObjectRetirement();
                next = host->Worlds.PrepareLocationQuiescence(selected, deadline);
                if (!next) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            CHECK(next && evidence[0].Aborts == mainAborts + 1 && evidence[1].Aborts == remoteAborts + 1);
            CHECK(!next.Value().Owner().IsValid());
            const auto capture = host->Worlds.CaptureQuiescedOwnedStateAtEpochBoundary(next.Value());
            CHECK(!capture && capture.GetError().Code() == "world.quiescence_capture_owner");
            // Now hold the later Abort itself. Dispatch order alone is not
            // physical inverse order across these two actual owner threads.
            prepareHold.Entered = false; prepareHold.Release = false;
            prepareHold.Phase = 11; prepareHold.Active = true;
            CHECK(!host->Worlds.AbortInstanceQuiescence(next.Value()));
            while (!prepareHold.Entered && LocationDirectory::NowNs() < deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            CHECK(prepareHold.Entered && !prepareHold.Release);
            host->Worlds.PumpLocationObjectRetirement();
            CHECK(evidence[0].Aborts == mainAborts + 1);
            CHECK(next.Value().Phase() == WorldQuiescePhase::ResidentRetiring);
            prepareHold.Active = false; prepareHold.Release = true;
            while (next.Value().Phase() != WorldQuiescePhase::Aborted && LocationDirectory::NowNs() < deadline) {
                host->Worlds.PumpLocationObjectRetirement();
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            CHECK(next.Value().Phase() == WorldQuiescePhase::Aborted);
            CHECK(evidence[0].Aborts == mainAborts + 2 && evidence[1].Aborts == remoteAborts + 2);
        }
        CHECK(ledger->Snapshot().Global.ChargedBytes == before.ChargedBytes);
        CHECK(ledger->Snapshot().Global.ReservedBytes == before.ReservedBytes);
        // Both original object tokens were released, not merely the aggregate
        // transaction phase. A subsequent complete transaction must succeed.
        auto next = host->Worlds.PrepareLocationQuiescence(selected, LocationDirectory::NowNs() + 2000000000);
        CHECK(next);
        CHECK(!host->Worlds.AbortInstanceQuiescence(next.Value()));
        const auto deadline = LocationDirectory::NowNs() + 2000000000;
        while (next.Value().Phase() != WorldQuiescePhase::Aborted && LocationDirectory::NowNs() < deadline) {
            host->Worlds.PumpLocationObjectRetirement();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        CHECK(next.Value().Phase() == WorldQuiescePhase::Aborted);
        CHECK(evidence[0].Aborts == mainAborts + 3 && evidence[1].Aborts == remoteAborts + 3);
    }
    for (const bool dropHandle : {false, true}) {
        const auto before = ledger->Snapshot().Global;
        const auto priorAborts = evidence[1].Aborts;
        {
            auto transaction = host->Worlds.PrepareLocationQuiescence(std::span(&*targets[1], 1),
                LocationDirectory::NowNs() + 2000000000);
            CHECK(transaction);
            {
                const auto calls = evidence[1].Captures;
                auto noWaitAuthority = host->Worlds.CaptureQuiescedOwnedStateAtEpochBoundary(transaction.Value());
                CHECK(!noWaitAuthority && noWaitAuthority.GetError().Code() == "world.location_owner");
                CHECK(evidence[1].Captures == calls);
                auto captured = host->Worlds.CaptureQuiescedOwnedStateAtEpochBoundary(transaction.Value(),
                    LocationDirectory::NowNs() + 2000000000);
                CHECK(captured && captured.Value().Worlds.front().Systems.at(targets[1]->Request.Selected()->Id) ==
                    std::vector<std::uint8_t>{73});
            }
            prepareHold.Entered = false; prepareHold.Release = false;
            prepareHold.Phase = 9; prepareHold.Active = true;
            const auto captured = host->Worlds.CaptureQuiescedOwnedStateAtEpochBoundary(transaction.Value(),
                LocationDirectory::NowNs() + 250000000);
            CHECK(!captured && prepareHold.Entered && !prepareHold.Release);
            CHECK(!host->Worlds.CaptureQuiescedOwnedStateAtEpochBoundary(transaction.Value(),
                LocationDirectory::NowNs() + 100000000));
            CHECK(!host->Worlds.CommitInstanceQuiescence(transaction.Value()));
            if (dropHandle)
                transaction = decltype(transaction)::Failure("test.dropped", "caller abandoned timed-out capture");
            host->Worlds.PumpLocationObjectRetirement();
            CHECK(evidence[1].Aborts == priorAborts && !evidence[1].Destroys);
            prepareHold.Active = false; prepareHold.Release = true;
            const auto deadline = LocationDirectory::NowNs() + 2000000000;
            if (dropHandle) {
                Result<WorldQuiesceTransaction> next = Result<WorldQuiesceTransaction>::Failure("test.pending", "capture tail");
                while (!next && LocationDirectory::NowNs() < deadline) {
                    host->Worlds.PumpLocationObjectRetirement();
                    next = host->Worlds.PrepareLocationQuiescence(std::span(&*targets[1], 1), deadline);
                    if (!next) std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                CHECK(next && evidence[1].Aborts == priorAborts + 1);
                transaction = std::move(next);
            } else {
                Result<WorldManager::OwnedStateSnapshot> retried = Result<WorldManager::OwnedStateSnapshot>::Failure("test.pending", "capture tail");
                while (!retried && LocationDirectory::NowNs() < deadline) {
                    host->Worlds.PumpLocationObjectRetirement();
                    retried = host->Worlds.CaptureQuiescedOwnedStateAtEpochBoundary(transaction.Value(), deadline);
                    if (!retried) std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                CHECK(retried && evidence[1].Aborts == priorAborts);
                CHECK(retried.Value().Worlds.front().Systems.at(targets[1]->Request.Selected()->Id) == std::vector<std::uint8_t>{73});
            }
            CHECK(!host->Worlds.AbortInstanceQuiescence(transaction.Value()));
            while (transaction.Value().Phase() != WorldQuiescePhase::Aborted && LocationDirectory::NowNs() < deadline) {
                host->Worlds.PumpLocationObjectRetirement();
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            CHECK(transaction.Value().Phase() == WorldQuiescePhase::Aborted);
            CHECK(evidence[1].Aborts == priorAborts + (dropHandle ? 2u : 1u));
        }
        CHECK(ledger->Snapshot().Global.ChargedBytes == before.ChargedBytes);
        CHECK(ledger->Snapshot().Global.ReservedBytes == before.ReservedBytes);
    }
    const auto verifyShutdown = [&] {
    for (unsigned round = 0; round != 3; ++round) {
        const unsigned destroysBefore[2]{evidence[0].Destroys, evidence[1].Destroys};
        makeScratch(0);
        scratchRequested = round + 1;
        const auto deadline = LocationDirectory::NowNs() + 2000000000;
        while (scratchPrepared != round + 1 && LocationDirectory::NowNs() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        CHECK(scratchPrepared == round + 1);
        {
            const std::array selected{*scratchTargets[0], *scratchTargets[1]};
            auto transaction = host->Worlds.PrepareLocationQuiescence(selected, deadline); CHECK(transaction);
            const unsigned commitsBefore[2]{evidence[0].Commits, evidence[1].Commits};
            if (round != 0) {
                const auto beforeAbort = evidence[0].Aborts;
                evidence[round == 2 ? 1 : 0].QuiesceMode = 6;
                CHECK(!host->Worlds.AbortInstanceQuiescence(transaction.Value()));
                while (evidence[0].Aborts == beforeAbort && LocationDirectory::NowNs() < deadline) {
                    host->Worlds.PumpLocationObjectRetirement();
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                CHECK(evidence[0].Aborts == beforeAbort + 1);
                CHECK(transaction.Value().Phase() == WorldQuiescePhase::ResidentRetiring);
                evidence[round == 2 ? 1 : 0].QuiesceMode = 1;
            } else {
                evidence[0].CommitFailures = 1;
                evidence[1].CommitFailures = 1;
            }
            prepareHold.Entered = false; prepareHold.Release = false;
            prepareHold.Phase = round == 1 ? 8 : 10; prepareHold.Active = true;
            if (round == 2) CHECK(!host->Worlds.PrepareLocationObjectShutdown());
            else {
                auto commit = host->Worlds.CommitInstanceQuiescence(transaction.Value());
                CHECK(commit && commit.Value().HasBlockers());
            }
            while (!prepareHold.Entered && LocationDirectory::NowNs() < deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            CHECK(prepareHold.Entered && !prepareHold.Release);
            // Drop every fixture-held actual Value owner while B is still
            // physically running. Only the original transaction/payload may
            // keep these unpublished instances alive now.
            scratchPlans[0].reset(); scratchPlans[1].reset();
            for (unsigned attempt = 0; attempt != 8; ++attempt) {
                host->Worlds.PumpLocationObjectRetirement();
                CHECK(evidence[0].Commits == commitsBefore[0] + (round == 2 ? 0u : 1u));
                CHECK(evidence[1].Commits == commitsBefore[1] + (round == 1 ? 0u : 1u));
                CHECK(evidence[0].Destroys == destroysBefore[0] && evidence[1].Destroys == destroysBefore[1]);
            }
            const auto turn = remoteTurns.load();
            prepareHold.Active = false; prepareHold.Release = true;
            while (remoteTurns == turn && LocationDirectory::NowNs() < deadline) {
                host->Worlds.PumpLocationObjectRetirement();
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            CHECK(remoteTurns != turn); // Original owner Drive/frame returned.
            for (unsigned attempt = 0; attempt != 8; ++attempt) host->Worlds.PumpLocationObjectRetirement();
            if (round == 1) while (transaction.Value().Phase() != WorldQuiescePhase::Retired && LocationDirectory::NowNs() < deadline) {
                host->Worlds.PumpLocationObjectRetirement();
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            CHECK(evidence[0].Commits == commitsBefore[0] + 1 && evidence[1].Commits == commitsBefore[1] + 1);
            if (round == 0) {
                CHECK(transaction.Value().Phase() == WorldQuiescePhase::ResidentRetiring);
                CHECK(directory->Inspect(locations[1]).Value().CleanupPending == 1); // Explicit retry still reserved.
                auto retry = host->Worlds.CommitInstanceQuiescence(transaction.Value());
                CHECK(retry && retry.Value().HasBlockers());
                while (transaction.Value().Phase() != WorldQuiescePhase::Retired && LocationDirectory::NowNs() < deadline) {
                    host->Worlds.PumpLocationObjectRetirement();
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                CHECK(evidence[0].Commits == commitsBefore[0] + 2 && evidence[1].Commits == commitsBefore[1] + 2);
            }
            CHECK(transaction.Value().Phase() == WorldQuiescePhase::Retired);
        }
        scratchPlans[0].reset(); scratchPlans[1].reset();
        while ((scratchTargets[0]->Controller->Inspect() != LocationObjectConstruction::Phase::Destroyed ||
                scratchTargets[1]->Controller->Inspect() != LocationObjectConstruction::Phase::Destroyed) &&
            LocationDirectory::NowNs() < deadline) {
            host->Worlds.PumpLocationObjectRetirement();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        for (unsigned i = 0; i != 2; ++i) {
            CHECK(scratchTargets[i]->Controller->Inspect() == LocationObjectConstruction::Phase::Destroyed);
            CHECK(evidence[i].Destroys == destroysBefore[i] + 1);
            scratchTargets[i].reset();
        }
    }
    };
    std::weak_ptr<LocationObjectConstruction> previousCandidateController;
    // The automatic SDK System source has no author Construct/Bind/Snapshot
    // observation hook. Its real Restore and command Bind hooks remain tested;
    // the native author path retains every original phase assertion.
    const std::vector<unsigned> candidatePhases = isolatedRoots ? std::vector<unsigned>{0, 7, 3} :
        std::vector<unsigned>{0, 12, 5, 1, 7, 3};
    for (unsigned phase : candidatePhases) {
        CHECK(previousCandidateController.expired());
        // Management owns the actual candidate; the second thread only drives
        // its Directory. No World container access is handed to that thread.
        auto world = host->Worlds.CreateWorld("remote-candidate", ValidationMode::Safe); CHECK(world);
        auto request = service::ModuleSourcePreparation::PrepareObject(proofs[1], TYE_PLAN_OBJECT_SYSTEM,
            proofs[1]->Descriptor().Systems.front().Type); CHECK(request);
        auto object = LocationObjectConstruction::Create(directory, locations[1], proofs[1]->Owner(),
            LocationObjectConstruction::Kind::System, request.Value().Selected()->Id, world.Value()); CHECK(object);
        WorldManager::LocationQuiesceTarget input{world.Value(), request.Value(), object.Value()};
        const auto before = ledger->Snapshot().Global;
        const auto destroys = evidence[1].Destroys;
        const auto binds = evidence[1].CommandBinds;
        CHECK(!host->Worlds.PrepareSourceInstall(std::span(&input, 1))); // no remote authority by default
        prepareHold.Entered = false; prepareHold.Release = false;
        prepareHold.Phase = phase; prepareHold.Active = phase != 0;
        evidence[1].Failure = phase == 12 ? 12 : 0;
        const auto deadline = LocationDirectory::NowNs() + (phase ? 200000000 : 2000000000);
        auto candidate = host->Worlds.PrepareSourceInstall(std::span(&input, 1), deadline);
        if (!phase || phase == 3) {
            if (!candidate) std::cerr << candidate.GetError().Code() << ": " << candidate.GetError().Message() << '\n';
            CHECK(candidate);
            auto plan = host->Worlds.BuildCandidatePlan(candidate.Value(), ledger.get());
            if (!phase && !plan) std::cerr << plan.GetError().Code() << ": " << plan.GetError().Message() << '\n';
            CHECK(bool(plan) == !phase);
            // Timeout proves no callback completion. Acquire the fixture's
            // entered marker before observing counters written by that owner.
            if (phase) CHECK(prepareHold.Entered.load(std::memory_order_acquire));
            CHECK(evidence[1].CommandBinds == binds + 1);
            host->Worlds.Cancel(candidate.Value());
            if (phase) {
                CHECK(prepareHold.Entered && !prepareHold.Release && evidence[1].Destroys == destroys);
                for (unsigned pass = 0; pass != 4; ++pass) host->Worlds.PumpLocationObjectRetirement();
                CHECK(evidence[1].Destroys == destroys);
                prepareHold.Active = false; prepareHold.Release = true;
            }
        } else {
            if (candidate || !prepareHold.Entered)
                std::cerr << "candidate wait phase=" << phase << " entered=" << prepareHold.Entered
                    << " result=" << (candidate ? "success" : candidate.GetError().Code()) << '\n';
            CHECK(!candidate && prepareHold.Entered && !prepareHold.Release);
            CHECK(evidence[1].Destroys == destroys);
            for (unsigned pass = 0; pass != 4; ++pass) host->Worlds.PumpLocationObjectRetirement();
            CHECK(evidence[1].Destroys == destroys);
            prepareHold.Active = false; prepareHold.Release = true;
        }
        const auto until = LocationDirectory::NowNs() + 2000000000;
        while (object.Value()->Inspect() != LocationObjectConstruction::Phase::Destroyed && LocationDirectory::NowNs() < until) {
            host->Worlds.PumpLocationObjectRetirement();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        CHECK(object.Value()->Inspect() == LocationObjectConstruction::Phase::Destroyed);
        // Consume the terminal registry entry while this scope still owns the
        // controller; otherwise the next round's baseline includes that old
        // controller until its first retirement pump.
        host->Worlds.PumpLocationObjectRetirement();
        // Directory frame tail may still own the charged payload after Destroy.
        while ((ledger->Snapshot().Global.ChargedBytes != before.ChargedBytes ||
                ledger->Snapshot().Global.ReservedBytes != before.ReservedBytes) && LocationDirectory::NowNs() < until) {
            host->Worlds.PumpLocationObjectRetirement();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        CHECK(evidence[1].Destroys == destroys + 1);
        if (ledger->Snapshot().Global.ChargedBytes != before.ChargedBytes)
            std::cerr << "remote candidate phase=" << phase << " charged=" << ledger->Snapshot().Global.ChargedBytes
                << " before=" << before.ChargedBytes << '\n';
        CHECK(ledger->Snapshot().Global.ChargedBytes == before.ChargedBytes);
        CHECK(ledger->Snapshot().Global.ReservedBytes == before.ReservedBytes);
        CHECK(!host->Worlds.HasModuleBinding(world.Value(), proofs[1]->Owner()));
        previousCandidateController = object.Value();
    }
    CHECK(previousCandidateController.expired());
    evidence[1].Failure = 0;
    verifyShutdown();
    targets[0].reset(); targets[1].reset();
    // Stop remote owner only after every graph/snapshot and callback has drained.
    finish = true; CHECK(directory->Wake(locations[1])); other.join();
    retire(0);
    for (unsigned i = 0; i != 2; ++i) {
        CHECK(!evidence[i].BadOrder && evidence[i].Runs == 2 && !services[i].WrongThreadCalls && services[i].Releases == 1);
        CHECK(!publishedHistory[i].IsValid() && publishedHistory[i].CandidateOwner() == proofs[i]->Owner());
        publishedHistory[i] = {}; // historical container budget ends after both registrations exit
        proofs[i].reset(); roots[i].reset(); CHECK(evidence[i].RootDestroys == 1);
        std::filesystem::remove(folder / (std::to_string(i) + ".json"));
        if (isolatedRoots) CHECK(std::filesystem::remove(folder / ("owner-" + std::to_string(i) + std::filesystem::path(modulePath).extension().string())));
    }
    std::filesystem::remove(folder);
    custody.reset(); host.reset(); directory.reset(); serviceLibrary.Release();
    CHECK(!ledger->Snapshot().Global.ChargedBytes && !ledger->Snapshot().Global.ReservedBytes);
}

static void RemoteCandidateBind(const char* servicePath, const char* modulePath, bool statics, bool cancel,
    unsigned loadCase = 0, char** resourcePaths = nullptr) {
    if (loadCase) std::cerr << "remote resource Bind scope=" << (statics ? "Static" : "World") << " case=" << loadCase << '\n';
    LocationSourceEvidence evidence{};
    evidence.Mode = evidence.Executable = evidence.Installation = evidence.Topology = evidence.ControlBorrow = 1;
    evidence.StaticControl = statics; evidence.RemoteContextChecks = 1;
    evidence.ResourceMode = loadCase; evidence.ResourceStableType = StableTypeIdOf<fake_data::Mesh>();
    struct Hold { std::atomic<bool> Entered{false}, Release{false}; bool Cancel; std::thread::id Owner; } hold{{false}, {false}, cancel && (!loadCase || loadCase == 5), {}};
    evidence.Host = &hold;
    evidence.Observe = [](void* opaque, std::uint32_t phase) {
        auto& state = *static_cast<Hold*>(opaque);
        CHECK(std::this_thread::get_id() == state.Owner);
        if (phase == 15 && state.Cancel) {
            state.Entered = true;
            const auto until = LocationDirectory::NowNs() + 2000000000;
            while (!state.Release && LocationDirectory::NowNs() < until)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            CHECK(state.Release);
        }
    };
    auto madeLedger = BudgetLedger::Create(BudgetLedgerConfig::Defaults()); CHECK(madeLedger);
    std::shared_ptr<BudgetLedger> ledger = std::move(madeLedger).Value();
    std::unique_ptr<ResourceManager> resources;
    ResourceHostApiBinding resourceHost;
    auto madeDirectory = LocationDirectory::Create(9990, ledger, 1); CHECK(madeDirectory);
    auto directory = std::move(madeDirectory).Value();
    std::shared_ptr<WindowHost> custody;
    auto host = std::make_shared<WindowHost>(); host->Directory = directory; host->Custodian = &custody;
    CHECK(host->Worlds.BindHostAccessRegistry(9991, ledger));
    CHECK(host->Worlds.BindLocationObjectHost(directory, host, WindowHost::Custody));
    auto serviceOpened = NativeLibrary::Open(servicePath); CHECK(serviceOpened);
    auto serviceLibrary = std::move(serviceOpened).Value();
    LocationBridgeEvidence service;
    auto open = Symbol<TyeLocationServiceV1 (*)(LocationBridgeEvidence*)>(serviceLibrary, "OpenLocationService");
    std::promise<TyeAbiOpaqueHandle> ready;
    std::atomic<bool> stop{false}, resumeRequested{false};
    std::jthread owner([&] {
        hold.Owner = std::this_thread::get_id();
        TyeLocationRegistrationV1 registration{sizeof(registration), 1, TYE_LOCATION_REGISTRATION_HASH,
            9, 4096, 16, 2, 1000000, open(&service)};
        auto location = directory->RegisterCurrent(registration, serviceLibrary.CodeLifetime()); CHECK(location);
        ready.set_value(location.Value());
        while (!stop) {
            if (resumeRequested.exchange(false)) {
                auto health = directory->Inspect(location.Value()); CHECK(health);
                TyeLocationResumeRequestV1 resume{sizeof(resume), 1, TYE_LOCATION_RESUME_REQUEST_HASH,
                    health.Value().LastWakeFailureRevision, 123, LocationDirectory::NowNs() + 1000000000};
                CHECK(directory->ResumeCurrent(location.Value(), resume));
            }
            directory->DriveCurrentOwner(LocationDirectory::NowNs() + 1000000);
            auto state = directory->Inspect(location.Value()); CHECK(state);
            CHECK(directory->WaitForProgress(location.Value(), state.Value().ProgressRevision, LocationDirectory::NowNs() + 1000000));
        }
        CHECK(directory->RequestClose(location.Value()));
        directory->DriveCurrentOwner(LocationDirectory::NowNs() + 1000000);
        CHECK(directory->Unregister(location.Value()));
    });
    const auto location = ready.get_future().get();
    CHECK(hold.Owner != std::this_thread::get_id());
    auto opened = NativeLibrary::Open(modulePath); CHECK(opened);
    auto root = std::make_shared<SourceRootOwner>(); root->Library = std::move(opened).Value();
    Symbol<void (*)(LocationSourceEvidence*)>(root->Library, "ConfigureLocationSource")(&evidence);
    TyeAbiModuleLoadHost moduleHost{}; moduleHost.StructSize = sizeof(moduleHost);
    moduleHost.AbiVersion = TYE_MODULE_ABI_VERSION; moduleHost.ContractHash = TYE_ABI_MODULE_HOST_CONTRACT_HASH;
    auto bootstrap = test::ModuleBootstrap(moduleHost); TyeAbiModuleError error{};
    CHECK(Symbol<TyeModuleBootstrapFunctionV1>(root->Library, TYE_MODULE_BOOTSTRAP_ENTRY)(&bootstrap, &root->Root, sizeof(root->Root), &error));
    const auto folder = CreateFixtureDirectory("tye-remote-bind-");
    const auto path = folder / "module.json";
    { std::ofstream out(path); out << abi::WriteModuleManifestV10(test::ModuleManifestInput(root->Root,
        std::filesystem::path(modulePath).filename().string())); CHECK(out); }
    auto manifest = service::LoadModuleManifest(path); CHECK(manifest);
    const ModuleGenerationOwner generation{{77, 1}, 1};
    if (loadCase) {
        CHECK(resourcePaths && std::filesystem::create_directory(folder / "Assets"));
        { std::ofstream source(folder / "Assets/remote.fbx");
          source << (loadCase == 2 ? "FAIL" : loadCase == 4 ? "BLOCK_UNCOOPERATIVE" :
              (loadCase == 3 || loadCase >= 7) ? "BLOCK" : "5"); CHECK(source); }
        ResourceManagerConfig config;
        config.AssetRoot = folder / "Assets"; config.CacheRoot = folder / "Cache"; config.Updates.Watch = false;
        config.Importers = {{"tye.fake_fbx", "fake-fbx-build-1", "1.0.0", resourcePaths[0], {".fbx"}}};
        config.DataCatalogs = {{"tye.fake.primary_data", "fake-primary-data-build-1", resourcePaths[1]},
            {"tye.fake.secondary_data", "fake-secondary-data-build-1", resourcePaths[2]}};
        config.Representations.push_back({StableTypeIdOf<fake_data::Mesh>(), MakeTypeId("test.mesh.representation"),
            MakeTypeId("test.mesh.recipe"), "tye.fake.primary_data"});
        resources = std::make_unique<ResourceManager>(host->Events, config, ledger.get(), test::LocalResourceCodecs());
        auto binding = resources->CreateResourceHostApi(generation); CHECK(binding);
        resourceHost = std::move(binding).Value();
    }
    std::vector<std::shared_ptr<LocationObjectConstruction>> controllers;
    {
        if (loadCase >= 6 && std::string_view(modulePath).find("sdk") == std::string_view::npos) {
            const auto before = ledger->Snapshot().Global;
            auto unsupported = service::ModuleSourcePreparation::Create(root->Root, manifest.Value(), generation, ledger, root);
            CHECK(!unsupported && unsupported.GetError().Code() == "runtime_module.required_host_extension_unavailable");
            CHECK(ledger->Snapshot().Global.ChargedBytes == before.ChargedBytes &&
                ledger->Snapshot().Global.ReservedBytes == before.ReservedBytes);
            std::shared_ptr<const HostContractSelection> onlySelection;
            std::weak_ptr<const void> metadata;
            {
                auto temporary = service::ModuleSourcePreparation::Create(root->Root, manifest.Value(), generation, ledger, root,
                    TestHostInterfaceSupport()); CHECK(temporary);
                onlySelection = temporary.Value()->Descriptor().Async.Grant.Selection;
                CHECK(onlySelection && onlySelection->MetadataBudgetLifetime);
                metadata = onlySelection->MetadataBudgetLifetime;
            }
            CHECK(!metadata.expired() && ledger->Snapshot().Global.ChargedBytes > before.ChargedBytes);
            onlySelection.reset();
            CHECK(metadata.expired() && ledger->Snapshot().Global.ChargedBytes == before.ChargedBytes &&
                ledger->Snapshot().Global.ReservedBytes == before.ReservedBytes);
        }
        auto proof = service::ModuleSourcePreparation::Create(root->Root, manifest.Value(), generation, ledger, root,
            TestHostInterfaceSupport()); CHECK(proof);
        if (proof.Value()->Descriptor().AsyncPresent) {
            const auto& selected = proof.Value()->Descriptor().Async.Grant;
            CHECK(selected.Selection && selected.SelectionFingerprint == selected.Selection->Fingerprint() &&
                selected.Selection->Allows(TYE_ACCESS_BIND_INTERFACE_ID, TYE_ACCESS_BIND_CONTRACT_HASH, 1,
                    TYE_ABI_HOST_SCOPE_COMMAND_BIND, TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK));
        }
        auto world = host->Worlds.CreateWorld("remote-bind", ValidationMode::Safe); CHECK(world);
        evidence.ExpectedStaticContext = &host->Worlds.GetWorldSystemHost(world.Value())->Context().GetStaticContext();
        const auto scope = statics ? WorldHandle{} : world.Value();
        auto original = host->Worlds.BuildRuntimePlanSnapshot(1, ledger.get()); CHECK(original);
        const auto revision = host->Worlds.GetWorldSystemHost(world.Value())->Revision();
        std::vector<WorldManager::LocationQuiesceTarget> targets;
        for (bool provider : {true, false}) {
            auto request = service::ModuleSourcePreparation::PrepareObject(proof.Value(),
                provider ? TYE_PLAN_OBJECT_CONTROL : TYE_PLAN_OBJECT_SYSTEM,
                provider ? 9901 : proof.Value()->Descriptor().Systems.front().Type); CHECK(request);
            auto controller = LocationObjectConstruction::Create(directory, location, generation,
                provider ? LocationObjectConstruction::Kind::Control : LocationObjectConstruction::Kind::System,
                request.Value().Selected()->Id, scope); CHECK(controller);
            targets.push_back({scope, request.Value(), controller.Value()});
            controllers.push_back(controller.Value());
        }
        auto candidate = host->Worlds.PrepareSourceInstall(targets,
            LocationDirectory::NowNs() + (loadCase >= 8 ? 10000000000ull :
                cancel ? (loadCase ? 500000000ull : 200000000ull) : 2000000000ull), resourceHost.Api); CHECK(candidate);
        std::jthread canceller;
        if (loadCase >= 8) canceller = std::jthread([&] {
            const auto until = LocationDirectory::NowNs() + 2000000000;
            while (!std::filesystem::exists(folder / "Assets/remote.fbx.entered") && LocationDirectory::NowNs() < until)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            CHECK(std::filesystem::exists(folder / "Assets/remote.fbx.entered"));
            if (loadCase == 8) CHECK(directory->RequestClose(location));
            else {
                service.FailWake = true;
                auto failed = directory->Wake(location); CHECK(!failed && failed.GetError().Code() == "location.wake_failed");
                service.FailWake = false; resumeRequested = true;
            }
        });
        const auto buildStarted = LocationDirectory::NowNs();
        auto plan = host->Worlds.BuildCandidatePlan(candidate.Value(), ledger.get());
        if (loadCase && !plan) std::cerr << "Bind rejected: " << plan.GetError().Code() << ": " << plan.GetError().Message() << '\n';
        if (canceller.joinable()) {
            canceller.join();
            CHECK(LocationDirectory::NowNs() - buildStarted < 2000000000); // cancellation, not the 10s wait deadline
        }
        const bool expectedFailure = cancel || loadCase == 2;
        if (!expectedFailure && !plan) std::cerr << plan.GetError().Code() << ": " << plan.GetError().Message() << '\n';
        CHECK(bool(plan) != expectedFailure);
        CHECK(host->Worlds.GetWorldSystemHost(world.Value())->Revision() == revision);
        CHECK(!host->Worlds.HasModuleBinding(world.Value(), generation) && !host->Worlds.HasStaticModuleBinding(generation));
        if (expectedFailure) {
            if (hold.Cancel) CHECK(hold.Entered && !hold.Release && evidence.CommandBinds == 1);
            if (loadCase == 3 || loadCase == 4 || loadCase >= 7)
                CHECK(std::filesystem::exists(folder / "Assets/remote.fbx.entered"));
            host->Worlds.Cancel(candidate.Value());
            for (unsigned i = 0; i != 4; ++i) host->Worlds.PumpLocationObjectRetirement();
            if (hold.Cancel || loadCase == 4) CHECK(!evidence.Destroys && evidence.Live == 2);
            // The unpublished candidate cannot keep a borrowed World slot
            // alive. The remote SDK callback must retain its own context.
            original = Result<std::shared_ptr<const RuntimePlanSnapshot>>::Failure("test.released", "");
            CHECK(host->Worlds.RequestPause(world.Value(), "test.remote_bind", "Retire the cancelled candidate World."));
            host->Worlds.FinalizePauses();
            auto removal = host->Worlds.PrepareDestroy(world.Value());
            if (!removal) std::cerr << removal.GetError().Code() << ": " << removal.GetError().Message() << '\n';
            CHECK(removal);
            CHECK(host->Worlds.BuildCandidatePlan(removal.Value(), ledger.get()));
            CHECK(host->Worlds.Commit(removal.Value()) && host->Worlds.Retire(removal.Value()));
            CHECK(!host->Worlds.IsActive(world.Value()));
            hold.Release = true;
            if (loadCase == 4) { std::ofstream release(folder / "Assets/remote.fbx.release"); release.put('1'); CHECK(release); }
        } else {
            CommandPackageBuilder<SchedulerCommand> merged(9992, 1);
            for (const auto& unit : plan.Value()->Units()) CHECK(merged.Merge(unit->Commands()));
            auto package = std::move(merged).Finish();
            if (!loadCase) CHECK(package.Accesses.size() == 2 && package.Accesses[0].Key == package.Accesses[1].Key);
            Executor executor;
            const auto worldScope = host->Worlds.ScopeOf(world.Value());
            const auto provider = host->Worlds.ScopeProvider();
            ScopeExecutionSnapshot scopes({{worldScope, provider.Query(provider.Context, worldScope)}});
            for (auto mode : {ExecutionMode::Parallel, ExecutionMode::StrictStable}) {
                auto compiled = executor.Compile(package, AmbiguousAccessPolicy::Reject, false, mode); CHECK(compiled);
                auto report = executor.Execute(compiled.Value(), scopes);
                if (report.Failed) for (const auto& issue : report.Issues) std::cerr << issue.Result.Code() << '\n';
                CHECK(report.Executed == 2 && !report.Failed);
            }
            CHECK(evidence.CommandBinds == 2 && evidence.Runs == 4 && evidence.Reads == 2 && evidence.Writes == 2);
            if (loadCase) CHECK(evidence.ResourceResolved == 4 && resources->CountActive() == 2);
            host->Worlds.Cancel(candidate.Value());
        }
    }
    const auto until = LocationDirectory::NowNs() + 2000000000;
    const auto destroyed = [&] { return std::all_of(controllers.begin(), controllers.end(), [](const auto& object) {
        return object->Inspect() == LocationObjectConstruction::Phase::Destroyed;
    }); };
    while (!destroyed() && LocationDirectory::NowNs() < until) {
        host->Worlds.PumpLocationObjectRetirement(); std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(destroyed());
    CHECK(evidence.Destroys == 2 && !evidence.Live && !evidence.BadOrder);
    if (loadCase) {
        CHECK(!evidence.ResourceResolved || !cancel);
        if (loadCase == 3 || loadCase >= 7) CHECK(!std::filesystem::exists(folder / "Assets/remote.fbx.release"));
        resources->PumpScopedLoads();
        CHECK(!resources->CountActive() && !resources->DiagnosticSnapshot().ActivePayloadBindings);
    }
    host->Worlds.PumpLocationObjectRetirement();
    auto wake = directory->Wake(location); CHECK(wake);
    stop = true; owner.join();
    controllers.clear();
    CHECK(!service.WrongThreadCalls && service.Releases == 1);
    root.reset(); CHECK(evidence.RootDestroys == 1);
    resourceHost = {}; resources.reset(); // EventLog must outlive resource/importer shutdown
    custody.reset(); host.reset(); directory.reset(); serviceLibrary.Release();
    CHECK(!ledger->Snapshot().Global.ChargedBytes && !ledger->Snapshot().Global.ReservedBytes);
    if (loadCase) std::filesystem::remove_all(folder);
    else { std::filesystem::remove(path); std::filesystem::remove(folder); }
}

struct W4MixedCostOptions {
    ExecutionMode Mode = ExecutionMode::Parallel;
    bool Sample = false;
    std::filesystem::path Output;
    std::string Revision;
    bool Dirty = false;
    std::string Head;
    std::string CardSha256;
    std::array<std::uint8_t, 4096> Payload{};
    std::uint64_t Checksum = 0;
};

static std::uint64_t W4CostChecksum(const std::array<std::uint8_t, 4096>& payload) noexcept {
    std::uint64_t value = 1469598103934665603ull;
    for (unsigned round = 0; round != 8192; ++round) {
        value ^= payload[round & 4095u];
        value *= 1099511628211ull;
        value ^= value >> 29u;
    }
    return value;
}

static std::uint64_t W4Quantile(std::vector<std::uint64_t> values, unsigned percentile) {
    CHECK(!values.empty());
    std::sort(values.begin(), values.end());
    return values[(values.size() * percentile + 99) / 100 - 1];
}

static void MixedGeneration(const char* servicePath, const char* modulePath,
    W4MixedCostOptions* cost = nullptr) {
    std::optional<oneapi::tbb::global_control> parallelism;
    if (cost) parallelism.emplace(oneapi::tbb::global_control::max_allowed_parallelism, 2);
    const auto setupStart = cost && cost->Sample ? std::chrono::steady_clock::now() :
        std::chrono::steady_clock::time_point{};
    LocationSourceEvidence evidence[3]{};
    LocationBridgeEvidence services[2];
    OwnerCpuEvidence cpu;
    struct ManagementProbe {
        RuntimeControl* Runtime = nullptr;
        RuntimeChangeTicket Observe, Cancel;
        bool Queried = false, Cancelled = false;
        std::mutex Mutex;
        std::condition_variable Wake;
        bool Hold = false, Entered = false, Released = false, TimedOut = false;
    } management;
    struct Observation {
        unsigned Index; std::thread::id Owner; OwnerCpuEvidence* Cpu;
        ManagementProbe* Management = nullptr;
        W4MixedCostOptions* Cost = nullptr;
        std::atomic<unsigned> Aborts{0};
    } observations[3];
    for (unsigned i = 0; i != 3; ++i) {
        evidence[i].Mode = i == 2 ? 0 : 2;
        evidence[i].Executable = i != 2; evidence[i].Installation = 1;
        evidence[i].Mixed = 1; evidence[i].QuiesceMode = 1;
        evidence[i].Ordinary = i == 2; evidence[i].Role = 9 + i;
        observations[i].Index = i;
        observations[i].Owner = std::this_thread::get_id();
        observations[i].Cpu = &cpu;
        observations[i].Cost = cost;
        evidence[i].Host = &observations[i];
        evidence[i].Observe = [](void* p, std::uint32_t phase) {
            auto& o = *static_cast<Observation*>(p);
            if (o.Index < 2) CHECK(o.Owner == std::this_thread::get_id());
            if (phase == 11) o.Aborts.fetch_add(1, std::memory_order_release);
            if (phase == 8 && o.Index == 1 && o.Management) {
                auto& m = *o.Management;
                const auto observed = m.Runtime->Query(m.Observe);
                m.Queried = observed.BuildTicket.IsValid() && !observed.Failure;
                if (m.Cancel.IsValid()) m.Cancelled = m.Runtime->Cancel(m.Cancel).IsSuccess();
                std::unique_lock lock(m.Mutex);
                m.Entered = true;
                if (m.Hold) m.TimedOut = !m.Wake.wait_for(lock, std::chrono::seconds(2), [&] { return m.Released; });
            }
            if (phase != 4) return;
            if (o.Index < 2) { CHECK(o.Cpu->Order.fetch_add(1) == (o.Index ? 2u : 0u)); return; }
            CHECK(o.Cpu->Order == 1);
            if (o.Cost) {
                o.Cpu->Value.store(W4CostChecksum(o.Cost->Payload), std::memory_order_release);
                o.Cpu->Order = 2;
                return;
            }
            o.Cpu->Busy = true;
            const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
            std::uint64_t value = 1;
            do {
                for (unsigned n = 0; n != 4096; ++n) { value ^= value << 13; value ^= value >> 7; value ^= value << 17; }
                o.Cpu->Value.store(value, std::memory_order_relaxed);
            } while (std::chrono::steady_clock::now() < until);
            o.Cpu->Busy = false; o.Cpu->Order = 2;
        };
    }
    auto madeLedger = BudgetLedger::Create(BudgetLedgerConfig::Defaults()); CHECK(madeLedger);
    std::shared_ptr<BudgetLedger> ledger = std::move(madeLedger).Value();
    auto madeDirectory = LocationDirectory::Create(9984, ledger, 2); CHECK(madeDirectory);
    auto directory = std::move(madeDirectory).Value();
    std::shared_ptr<WindowHost> custody;
    auto host = std::make_shared<WindowHost>(); host->Directory = directory; host->Custodian = &custody;
    CHECK(host->Worlds.BindHostAccessRegistry(9985, ledger));
    CHECK(host->Worlds.BindLocationObjectHost(directory, host, WindowHost::Custody));
    auto openedService = NativeLibrary::Open(servicePath); CHECK(openedService);
    auto serviceLibrary = std::move(openedService).Value();
    auto open = Symbol<TyeLocationServiceV1 (*)(LocationBridgeEvidence*)>(serviceLibrary, "OpenLocationService");
    TyeAbiOpaqueHandle locations[2]{};
    const auto registerOwner = [&](unsigned i) {
        observations[i].Owner = std::this_thread::get_id();
        services[i].PollContext = &observations[i];
        services[i].OnPoll = [](void* p, std::uint64_t) {
            auto& o = *static_cast<Observation*>(p); CHECK(o.Owner == std::this_thread::get_id());
            if (o.Cpu->Busy) (o.Index ? o.Cpu->OtherTicks : o.Cpu->MainTicks).fetch_add(1);
        };
        TyeLocationRegistrationV1 registration{sizeof(registration), 1, TYE_LOCATION_REGISTRATION_HASH,
            9 + i, 4096, 16, 2, 1000000, open(&services[i])};
        auto registered = directory->RegisterCurrent(registration, serviceLibrary.CodeLifetime()); CHECK(registered);
        locations[i] = registered.Value();
    };
    registerOwner(0);
    std::promise<void> ready; std::atomic<bool> stop{false};
    std::thread remote([&] {
        registerOwner(1); ready.set_value();
        while (!stop.load()) {
            directory->DriveCurrentOwner(LocationDirectory::NowNs() + 1000000);
            const auto health = directory->Inspect(locations[1]); CHECK(health);
            CHECK(directory->WaitForProgress(locations[1], health.Value().ProgressRevision, LocationDirectory::NowNs() + 1000000));
        }
        CHECK(directory->RequestClose(locations[1]));
        directory->DriveCurrentOwner(LocationDirectory::NowNs() + 1000000);
        CHECK(directory->Unregister(locations[1]));
    });
    ready.get_future().get(); CHECK(observations[0].Owner != observations[1].Owner);
    auto opened = NativeLibrary::Open(modulePath); CHECK(opened);
    auto root = std::make_shared<SourceRootOwner>(); root->Library = std::move(opened).Value();
    TyeAbiModuleLoadHost moduleHost{}; moduleHost.StructSize = sizeof(moduleHost);
    moduleHost.AbiVersion = TYE_MODULE_ABI_VERSION; moduleHost.ContractHash = TYE_ABI_MODULE_HOST_CONTRACT_HASH;
    auto bootstrap = test::ModuleBootstrap(moduleHost); TyeAbiModuleError error{};
    CHECK(Symbol<uint32_t (*)(const TyeModuleBootstrapV1*, TyeModuleRootV15*, LocationSourceEvidence*, TyeAbiModuleError*)>(
        root->Library, "OpenMixedLocationSource")(&bootstrap, &root->Root, evidence, &error));
    const auto folder = CreateFixtureDirectory("tye-mixed-source-");
    const auto path = folder / "module.json";
    { std::ofstream out(path); out << abi::WriteModuleManifestV10(test::ModuleManifestInput(root->Root,
        std::filesystem::path(modulePath).filename().string())); CHECK(out); }
    auto manifest = service::LoadModuleManifest(path); CHECK(manifest);
    auto madeProof = service::ModuleSourcePreparation::Create(root->Root, manifest.Value(), {{68, 1}, 1}, ledger, root);
    if (!madeProof) std::cerr << madeProof.GetError().Code() << ": " << madeProof.GetError().Message() << '\n';
    CHECK(madeProof);
    auto proof = std::move(madeProof).Value(); CHECK(proof->Descriptor().Systems.size() == 3);
    const auto makeTargets = [&](WorldHandle world) {
        std::vector<WorldManager::LocationQuiesceTarget> targets;
        for (unsigned i = 0; i != 2; ++i) {
            auto request = service::ModuleSourcePreparation::PrepareObject(proof, TYE_PLAN_OBJECT_SYSTEM, proof->Descriptor().Systems[i].Type); CHECK(request);
            auto object = LocationObjectConstruction::Create(directory, locations[i], proof->Owner(),
                LocationObjectConstruction::Kind::System, request.Value().Selected()->Id, world); CHECK(object);
            targets.push_back({world, request.Value(), object.Value()});
        }
        return targets;
    };
    auto world = host->Worlds.CreateWorld("mixed-published", ValidationMode::Safe); CHECK(world);
    std::vector<std::uint64_t> costSamples;
    std::uint64_t setupNs = 0, compileNs = 0;
    {
        auto targets = makeTargets(world.Value());
        auto candidate = host->Worlds.PrepareSourceInstall(targets, LocationDirectory::NowNs() + 2000000000);
        if (!candidate) std::cerr << candidate.GetError().Code() << ": " << candidate.GetError().Message() << '\n';
        CHECK(candidate);
        auto plan = host->Worlds.BuildCandidatePlan(candidate.Value(), ledger.get()); CHECK(plan);
        CHECK(host->Worlds.Commit(candidate.Value()) && host->Worlds.Retire(candidate.Value()));
        CommandPackageBuilder<SchedulerCommand> merged(9985, 1);
        for (const auto& unit : plan.Value()->Units()) CHECK(merged.Merge(unit->Commands()));
        auto package = std::move(merged).Finish(); CHECK(package.Nodes.size() == 3 && package.HostPlacements().size() == 2);
        ExecutionNodeId nodes[3];
        for (const auto& node : package.Nodes) {
            CHECK(node.Command.Owner == proof->Owner());
            const auto i = node.Command.Name == "mixed-main" ? 0 : node.Command.Name == "mixed-remote" ? 1 : 2;
            CHECK(!nodes[i].IsValid()); nodes[i] = node.Id;
        }
        for (auto id : nodes) CHECK(id.IsValid());
        package.Edges.push_back({nodes[0], nodes[2], ExecutionEdgeKind::Dependency});
        package.Edges.push_back({nodes[2], nodes[1], ExecutionEdgeKind::Dependency});
        const auto scope = host->Worlds.ScopeOf(world.Value()); const auto provider = host->Worlds.ScopeProvider();
        ScopeExecutionSnapshot scopes({{scope, provider.Query(provider.Context, scope)}});
        Executor executor(cost ? AsyncTaskGroupRuntimeConfig{.WorkerConcurrency = 2} : AsyncTaskGroupRuntimeConfig{});
        CHECK(executor.ConfigureCompiledDiagnostics(*ledger));
        if (cost) {
            CHECK(package.Nodes.size() == 3 && package.Edges.size() == 2);
            const auto compileStart = cost->Sample ? std::chrono::steady_clock::now() :
                std::chrono::steady_clock::time_point{};
            if (cost->Sample) setupNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                compileStart - setupStart).count();
            auto graph = executor.Compile(package, AmbiguousAccessPolicy::Reject, false, cost->Mode); CHECK(graph);
            if (cost->Sample) compileNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - compileStart).count();
            const unsigned epochs = cost->Sample ? 3100u : 2u;
            if (cost->Sample) costSamples.reserve(3000);
            for (unsigned epoch = 0; epoch != epochs; ++epoch) {
                cpu.Order = 0;
                const auto before = cost->Sample && epoch >= 100 ? std::chrono::steady_clock::now() :
                    std::chrono::steady_clock::time_point{};
                const auto result = executor.Execute(graph.Value(), scopes);
                if (cost->Sample && epoch >= 100) costSamples.push_back(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now() - before).count());
                CHECK(result.Executed == 3 && !result.Failed && cpu.Order == 3 &&
                    cpu.Value.load(std::memory_order_acquire) == cost->Checksum);
                for (auto& item : evidence) CHECK(item.Runs == epoch + 1 && !item.BadOrder);
            }
        }
        const auto run = [&] {
            for (auto mode : {ExecutionMode::Parallel, ExecutionMode::StrictStable}) {
                cpu.Order = 0; cpu.MainTicks = 0; cpu.OtherTicks = 0;
                auto graph = executor.Compile(package, AmbiguousAccessPolicy::Reject, false, mode); CHECK(graph);
                const auto result = executor.Execute(graph.Value(), scopes);
                CHECK(result.Executed == 3 && !result.Failed && cpu.Order == 3 && cpu.Value != 0);
                CHECK(cpu.MainTicks > 2 && cpu.OtherTicks > 2);
            }
        };
        if (!cost) run();
        // A later complete candidate shares the generation but not its objects.
        // Failure of the second location object or last CPU object must return
        // all earlier objects without changing the already published graph.
        if (!cost) for (unsigned failing : {1u, 2u}) {
            auto scratch = host->Worlds.CreateWorld("mixed-failed", ValidationMode::Safe); CHECK(scratch);
            const auto fingerprint = host->Worlds.PublicationFingerprint();
            auto rejectedTargets = makeTargets(scratch.Value());
            {
                const auto bindsBefore = evidence[failing].CommandBinds;
                evidence[failing].RuntimeFailure = 2;
                auto rejected = host->Worlds.PrepareSourceInstall(rejectedTargets, LocationDirectory::NowNs() + 2000000000);
                CHECK(rejected);
                auto rejectedPlan = host->Worlds.BuildCandidatePlan(rejected.Value(), ledger.get());
                CHECK(!rejectedPlan);
                const auto& failure = rejectedPlan.GetError();
                CHECK(evidence[failing].CommandBinds == bindsBefore + 1);
                CHECK(failure.Code() == "system_host.command_bind_failed" &&
                    failure.Message() == "The selected mixed-generation Command rejected Bind.");
                host->Worlds.Cancel(rejected.Value());
                evidence[failing].RuntimeFailure = 0;
                CHECK(!host->Worlds.HasModuleBinding(scratch.Value(), proof->Owner()));
                CHECK(host->Worlds.PublicationFingerprint() == fingerprint);
            }
            const auto physicallyReturned = [&] {
                return std::all_of(rejectedTargets.begin(), rejectedTargets.end(), [](const auto& target) {
                    return target.Controller->Inspect() == LocationObjectConstruction::Phase::Destroyed;
                });
            };
            const auto deadline = LocationDirectory::NowNs() + 2000000000;
            while (!physicallyReturned() && LocationDirectory::NowNs() < deadline) {
                host->Worlds.PumpLocationObjectRetirement();
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            CHECK(physicallyReturned());
            for (auto& e : evidence) CHECK(e.Live == 1);
            run();
        }
        auto removal = host->Worlds.PrepareUninstall(world.Value(), proof->Owner(), LocationDirectory::NowNs() + 2000000000);
        if (!removal) std::cerr << removal.GetError().Code() << ": " << removal.GetError().Message() << '\n';
        CHECK(removal);
        CHECK(host->Worlds.BuildCandidatePlan(removal.Value(), ledger.get()));
        CHECK(host->Worlds.Commit(removal.Value()));
        const auto retireDeadline = LocationDirectory::NowNs() + 2000000000;
        bool retired = host->Worlds.Retire(removal.Value());
        while (!retired && LocationDirectory::NowNs() < retireDeadline) {
            host->Worlds.PumpLocationObjectRetirement();
            retired = host->Worlds.Retire(removal.Value());
            if (!retired) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        CHECK(retired);
    }
    const auto initialRetirementDeadline = LocationDirectory::NowNs() + 2000000000;
    while (host->Worlds.HasPendingLocationObjects() && LocationDirectory::NowNs() < initialRetirementDeadline) {
        host->Worlds.PumpLocationObjectRetirement(); std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(!host->Worlds.HasPendingLocationObjects());
    // The common candidate above supplies real two-owner objects. Their
    // removal now enters RuntimeControl's production preparation/publication
    // path; ordinary module loading remains the separate W3 gate.
    if (!cost) {
        ResourceManager resources(host->Events, ledger.get());
        ModuleManager modules(host->Events, ledger.get()); modules.BindResourceManager(resources);
        Executor executor; Scheduler scheduler(executor, host->Events);
        CHECK(scheduler.RegisterRootSystemHost(host->Worlds.GetStaticSystemHost()));
        CHECK(scheduler.RegisterScopeProvider(host->Worlds.ScopeProvider()));
        CHECK(host->Worlds.BindSchedulerTopology(scheduler.TopologyCallbacks()));
        RuntimeControlConfig config; config.LocationPreparationMilliseconds = 100;
        RuntimeControl runtime(resources, modules, host->Worlds, scheduler, host->Events, config, ledger.get());
        auto assembly = RuntimeAssemblyPlan::CoreOnly();
        assembly.Worlds.push_back({"managed-stop", "managed-stop", ValidationMode::Safe, {}, {}, true});
        auto started = runtime.Start(assembly); CHECK(started);
        struct Boundary { RuntimeControl* Runtime; bool Ready = true; } boundary{&runtime};
        CHECK(scheduler.SetEpochBoundaryHandler({&boundary,
            [](void* p) noexcept { auto& b = *static_cast<Boundary*>(p); b.Ready = b.Runtime->CommitReadyAtEpochBoundary().Ready; },
            [](void* p) noexcept { static_cast<Boundary*>(p)->Runtime->CompleteAtEpochBoundary(); }, {},
            [](void* p) noexcept { return static_cast<Boundary*>(p)->Ready; }}));
        const auto step = [&] {
            CHECK(scheduler.Run(1, {&runtime, [](void* p) noexcept {
                return static_cast<RuntimeControl*>(p)->PrepareForEpoch().ErrorCode == 0;
            }}));
        };
        const auto settle = [&](RuntimeChangeTicket ticket) {
            const auto until = LocationDirectory::NowNs() + 2000000000;
            while (LocationDirectory::NowNs() < until) {
                step(); const auto status = runtime.Query(ticket);
                if (status.State == RuntimeChangeState::Published || status.State == RuntimeChangeState::Failed ||
                    status.State == RuntimeChangeState::Cancelled) return status;
            }
            CHECK(false); return RuntimeChangeStatus{};
        };
        for (unsigned mode = 0; mode != 3; ++mode) {
            auto managedWorld = host->Worlds.CreateWorld("managed-remote-wait", ValidationMode::Safe); CHECK(managedWorld);
            auto targets = makeTargets(managedWorld.Value());
            {
                auto candidate = host->Worlds.PrepareSourceInstall(targets, LocationDirectory::NowNs() + 2000000000);
                if (!candidate) std::cerr << "managed source: " << candidate.GetError().Code() << ": " << candidate.GetError().Message() << '\n';
                CHECK(candidate);
                CHECK(host->Worlds.BuildCandidatePlan(candidate.Value(), ledger.get()));
                CHECK(host->Worlds.Commit(candidate.Value()) && host->Worlds.Retire(candidate.Value()));
            }
            CHECK(host->Worlds.RequestPause(managedWorld.Value(), "test.pause", "prepare remote destruction"));
            host->Worlds.FinalizePauses();
            auto observe = runtime.SetValidationMode(world.Value(),
                host->Worlds.GetValidationMode(world.Value()) == ValidationMode::Safe ? ValidationMode::Debug : ValidationMode::Safe);
            CHECK(observe);
            auto destroy = runtime.DestroyWorld(managedWorld.Value()); CHECK(destroy);
            management.Runtime = &runtime; management.Observe = observe.Value();
            management.Cancel = mode == 1 ? destroy.Value() : RuntimeChangeTicket{};
            management.Queried = false; management.Cancelled = false;
            management.Hold = mode == 2; management.Entered = false; management.Released = false; management.TimedOut = false;
            observations[1].Management = &management;
            const auto destroysBefore = evidence[1].Destroys;
            const auto abortsBefore = observations[1].Aborts.load(std::memory_order_acquire);
            CHECK(!runtime.PrepareForEpoch().ErrorCode);
            if (mode == 2) {
                std::lock_guard lock(management.Mutex);
                CHECK(management.Entered && management.Queried && !management.TimedOut);
                const auto rejected = runtime.Query(destroy.Value());
                CHECK(rejected.State == RuntimeChangeState::Failed && rejected.Failure &&
                    rejected.Failure->Code() == "world.destroy_quiesce_busy");
                CHECK(host->Worlds.Get(managedWorld.Value()) && evidence[1].Destroys == destroysBefore);
                management.Released = true; management.Wake.notify_all();
            }
            // Wait for the real callback tail and rollback through the normal
            // owner pump before dropping its test observation storage.
            const auto until = LocationDirectory::NowNs() + 2000000000;
            if (mode != 0) {
                while (LocationDirectory::NowNs() < until &&
                    observations[1].Aborts.load(std::memory_order_acquire) == abortsBefore) {
                    CHECK(!runtime.PrepareForEpoch().ErrorCode);
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                CHECK(observations[1].Aborts.load(std::memory_order_acquire) == abortsBefore + 1);
                CHECK(management.Queried && (mode != 1 || management.Cancelled));
                CHECK(runtime.Query(destroy.Value()).State ==
                    (mode == 1 ? RuntimeChangeState::Cancelled : RuntimeChangeState::Failed));
            }
            CHECK(management.Queried);
            observations[1].Management = nullptr;
            if (mode != 0) { destroy = runtime.DestroyWorld(managedWorld.Value()); CHECK(destroy); }
            const auto result = settle(destroy.Value());
            if (result.Failure) std::cerr << result.Failure->Code() << ": " << result.Failure->Message() << '\n';
            CHECK(result.State == RuntimeChangeState::Published);
            CHECK(settle(observe.Value()).State == RuntimeChangeState::Published);
            const auto retiredByOwner = [&] {
                return std::all_of(targets.begin(), targets.end(), [](const auto& target) {
                    return target.Controller->Inspect() == LocationObjectConstruction::Phase::Destroyed;
                });
            };
            while (!retiredByOwner() && LocationDirectory::NowNs() < until) {
                CHECK(!runtime.PrepareForEpoch().ErrorCode);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            CHECK(retiredByOwner() && !host->Worlds.Get(managedWorld.Value()) && evidence[1].Destroys == destroysBefore + 1);
        }
        const auto stopWorld = started.Value().WorldsByKey.at("managed-stop");
        auto stopTargets = makeTargets(stopWorld);
        {
            auto candidate = host->Worlds.PrepareSourceInstall(stopTargets, LocationDirectory::NowNs() + 2000000000); CHECK(candidate);
            CHECK(host->Worlds.BuildCandidatePlan(candidate.Value(), ledger.get()));
            CHECK(host->Worlds.Commit(candidate.Value()) && host->Worlds.Retire(candidate.Value()));
        }
        // Exhaust only the original retirement reserve. Stop must retain the
        // live World, close ordinary admission, and remain retryable.
        std::vector<BudgetReservation> heldExitBudget;
        for (;;) {
            auto held = ledger->Reserve({BudgetSubsystem::Runtime,
                BudgetAdmissionCategory::Retirement, BudgetValueKind::Known, 1});
            if (!held) {
                CHECK(held.GetError().Code() == "budget.reservation_capacity_exhausted");
                break;
            }
            heldExitBudget.push_back(std::move(held).Value());
        }
        CHECK(!heldExitBudget.empty());
        auto blockedStop = runtime.Stop();
        CHECK(!blockedStop && runtime.Snapshot().State == RuntimeControlState::StoppingBlocked);
        CHECK(host->Worlds.Get(stopWorld));
        CHECK(!ledger->OrdinaryAdmissionOpen());
        auto ordinary = ledger->Reserve({BudgetSubsystem::Runtime,
            BudgetAdmissionCategory::Ordinary, BudgetValueKind::Known, 1});
        CHECK(!ordinary && ordinary.GetError().Code() == "budget.admission_closed");
        heldExitBudget.clear();
        const auto stopDeadline = LocationDirectory::NowNs() + 2000000000;
        auto stopped = runtime.Stop();
        while (!stopped && LocationDirectory::NowNs() < stopDeadline) {
            CHECK(runtime.Snapshot().State == RuntimeControlState::StoppingBlocked);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            stopped = runtime.Stop();
        }
        if (!stopped) std::cerr << "managed stop: " << stopped.GetError().Code() << ": " << stopped.GetError().Message() << '\n';
        CHECK(stopped && !host->Worlds.Get(stopWorld));
        CHECK(scheduler.ClearEpochBoundaryHandler(&boundary));
        host->Worlds.UnbindSchedulerTopology(&scheduler);
    }
    const auto deadline = LocationDirectory::NowNs() + 2000000000;
    while (host->Worlds.HasPendingLocationObjects() && LocationDirectory::NowNs() < deadline) {
        host->Worlds.PumpLocationObjectRetirement(); std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(!host->Worlds.HasPendingLocationObjects());
    CHECK(directory->Wake(locations[1])); stop = true; remote.join();
    CHECK(directory->RequestClose(locations[0])); directory->DriveCurrentOwner(LocationDirectory::NowNs() + 1000000);
    CHECK(directory->Unregister(locations[0]));
    for (auto& e : evidence) CHECK(e.Constructs == e.Destroys && !e.Live && !e.BadOrder &&
        e.Runs == (cost ? (cost->Sample ? 3100u : 2u) : 6u));
    CHECK(evidence[0].GetsNew && !evidence[0].GetsOld && evidence[1].GetsNew && !evidence[1].GetsOld);
    CHECK(evidence[2].GetsOld && !evidence[2].GetsNew);
    proof.reset(); root.reset(); for (auto& e : evidence) CHECK(e.RootDestroys == 1);
    custody.reset(); host.reset(); directory.reset(); serviceLibrary.Release();
    CHECK(!ledger->Snapshot().Global.ChargedBytes && !ledger->Snapshot().Global.ReservedBytes);
    CHECK(std::filesystem::remove(path) && std::filesystem::remove(folder));
    if (cost && cost->Sample) {
        CHECK(costSamples.size() == 3000 && !cost->Output.empty() && !cost->Revision.empty());
        CHECK(cost->Revision.size() == 40 &&
            cost->Revision.find_first_not_of("0123456789abcdef") == std::string::npos);
        const auto pending = cost->Output.string() + ".pending";
        CHECK(!std::filesystem::exists(cost->Output) && !std::filesystem::exists(pending));
        std::ofstream output(pending); CHECK(output);
        output << "{\"schema\":\"tye.w4.mixed-cost.v1\",\"scenario\":\"two-owner-mixed\","
            << "\"revision\":\"" << cost->Revision << "\",\"dirty\":" << (cost->Dirty ? "true" : "false")
            << ",\"head\":\"" << cost->Head << "\",\"card_sha256\":\"" << cost->CardSha256 << "\""
            << ",\"mode\":\"" << (cost->Mode == ExecutionMode::Parallel ? "parallel" : "strict-stable")
            << "\",\"worker_concurrency\":2,\"tbb_max_parallelism\":2,"
            << "\"compiler\":\"" << TYE_W4_COMPILER_ID
            << "\",\"compiler_version\":\"" << TYE_W4_COMPILER_VERSION
            << "\",\"cmake_version\":\"" << TYE_W4_CMAKE_VERSION
            << "\",\"onetbb_version\":\"" << TBB_VERSION_MAJOR << '.' << TBB_VERSION_MINOR
            << "\",\"o3\":" << TYE_W4_O3 << ",\"ndebug\":"
#if defined(NDEBUG)
            << "true"
#else
            << "false"
#endif
            << ",\"graph\":{\"nodes\":3,\"edges\":2,\"layout\":\"named9-cpu-named10\"},"
            << "\"payload_bytes\":4096,\"integer_rounds\":8192,\"checksum\":" << cost->Checksum
            << ",\"setup_ns\":" << setupNs << ",\"compile_ns\":" << compileNs
            << ",\"warmup_epochs\":100,\"batches\":3,\"epochs_per_batch\":1000,"
            << "\"validation\":{\"executed_per_epoch\":3,\"failed\":0,\"distinct_owners\":true,"
            << "\"ordered_callbacks\":true,\"checksum_valid\":true},\"failure\":null,"
            << "\"raw_epoch_ns\":[";
        for (std::size_t index = 0; index != costSamples.size(); ++index)
            output << (index ? "," : "") << costSamples[index];
        output << "],\"batch_p50_ns\":[";
        for (unsigned batch = 0; batch != 3; ++batch) {
            std::vector<std::uint64_t> values(costSamples.begin() + batch * 1000,
                costSamples.begin() + (batch + 1) * 1000);
            output << (batch ? "," : "") << W4Quantile(values, 50);
        }
        output << "],\"batch_p95_ns\":[";
        for (unsigned batch = 0; batch != 3; ++batch) {
            std::vector<std::uint64_t> values(costSamples.begin() + batch * 1000,
                costSamples.begin() + (batch + 1) * 1000);
            output << (batch ? "," : "") << W4Quantile(values, 95);
        }
        output << "]}\n";
        output.close(); CHECK(output);
        std::filesystem::rename(pending, cost->Output);
    }
}

static void LoadedSourceInstall(const char* servicePath, const char* modulePath, bool remoteOwner = false,
    const std::filesystem::path& diagnosticOutput = {}, ExecutionMode diagnosticMode = ExecutionMode::Parallel,
    bool scopedReload = false) {
    LocationSourceEvidence authorEvidence{};
    authorEvidence.Mode = 1;
    authorEvidence.Executable = 1;
    authorEvidence.Installation = 1;
    authorEvidence.QuiesceMode = 1;
    auto author = std::make_shared<SourceRootOwner>();
    auto opened = NativeLibrary::Open(modulePath); CHECK(opened);
    author->Library = std::move(opened).Value();
    Symbol<void (*)(LocationSourceEvidence*)>(author->Library, "ConfigureLocationSource")(&authorEvidence);
    TyeAbiModuleLoadHost loadHost{};
    loadHost.StructSize = sizeof(loadHost);
    loadHost.AbiVersion = TYE_MODULE_ABI_VERSION;
    loadHost.ContractHash = TYE_ABI_MODULE_HOST_CONTRACT_HASH;
    auto bootstrap = test::ModuleBootstrap(loadHost);
    TyeAbiModuleError error{};
    CHECK(Symbol<TyeModuleBootstrapFunctionV1>(author->Library, TYE_MODULE_BOOTSTRAP_ENTRY)(
        &bootstrap, &author->Root, sizeof(author->Root), &error));
    const auto folder = CreateFixtureDirectory("tye-loaded-source-");
    CHECK(std::filesystem::copy_file(modulePath,
        folder / std::filesystem::path(modulePath).filename()));
    const auto manifest = folder / "module.json";
    {
        std::ofstream output(manifest);
        output << abi::WriteModuleManifestV10(test::ModuleManifestInput(
            author->Root, std::filesystem::path(modulePath).filename().string()));
        CHECK(output);
    }
    author.reset();
    auto ledgerResult = BudgetLedger::Create(BudgetLedgerConfig::Defaults()); CHECK(ledgerResult);
    std::shared_ptr<BudgetLedger> ledger = std::move(ledgerResult).Value();
    auto directoryResult = LocationDirectory::Create(9914, ledger, 2); CHECK(directoryResult);
    auto directory = std::move(directoryResult).Value();
    auto serviceResult = NativeLibrary::Open(servicePath); CHECK(serviceResult);
    auto serviceLibrary = std::move(serviceResult).Value();
    LocationBridgeEvidence service;
    LocationBridgeEvidence remoteService;
    auto open = Symbol<TyeLocationServiceV1 (*)(LocationBridgeEvidence*)>(serviceLibrary, "OpenLocationService");
    TyeLocationRegistrationV1 registration{sizeof(registration), 1, TYE_LOCATION_REGISTRATION_HASH,
        remoteOwner ? 37u : 9u, 4096, scopedReload ? 32u : 8u, 2, 1000000000, open(&service)};
    std::shared_ptr<WindowHost> custody;
    auto worldHost = std::make_shared<WindowHost>();
    worldHost->Custodian = &custody;
    worldHost->Directory = directory;
    CHECK(worldHost->Worlds.BindHostAccessRegistry(9914, ledger));
    CHECK(worldHost->Worlds.BindLocationObjectHost(directory, worldHost, WindowHost::Custody));
    auto world = worldHost->Worlds.CreateWorld("loaded-source", ValidationMode::Safe); CHECK(world);
    WorldHandle otherWorld;
    if (scopedReload) {
        auto created = worldHost->Worlds.CreateWorld("loaded-source-peer", ValidationMode::Safe);
        CHECK(created);
        otherWorld = created.Value();
    }
    ResourceManager resources(worldHost->Events, ledger.get());
    ModuleManager modules(worldHost->Events, ledger.get(), TestHostInterfaceSupport());
    CHECK(modules.BindSourceBudgetOwner(ledger));
    modules.BindResourceManager(resources);
    auto loaded = modules.LoadDefinitions(ModuleLoadRequest{
        .ShadowDirectory = folder / "shadow",
        .InterfaceId = abi::RuntimeModuleInterfaceId,
        .InterfaceVersion = abi::RuntimeModuleInterfaceVersion,
        .MinimumInterfaceSize = sizeof(abi::RuntimeModuleDescriptor),
        .WatchSource = false,
        .ManifestPath = manifest});
    if (!loaded) std::cerr << loaded.GetError().Code() << ": " << loaded.GetError().Message() << '\n';
    CHECK(loaded);
    worldHost->Worlds.BindCapabilityContext(modules.Capabilities());
    {
        auto definition = modules.AcquireDefinition(loaded.Value()); CHECK(definition);
        auto unavailable = worldHost->Worlds.SelectSourceTargets(world.Value(),
            definition.Value().SourcePreparation());
        CHECK(!unavailable && !worldHost->Worlds.HasModuleBinding(world.Value(), definition.Value().Owner()));
    }
    auto registered = directory->RegisterCurrent(registration, serviceLibrary.CodeLifetime()); CHECK(registered);
    std::atomic<bool> stopRemote{false};
    std::optional<TyeAbiOpaqueHandle> remoteLocation;
    std::thread remote;
    if (remoteOwner) {
        std::promise<Result<TyeAbiOpaqueHandle>> ready;
        auto future = ready.get_future();
        remote = std::thread([&] {
            TyeLocationRegistrationV1 input{sizeof(input), 1, TYE_LOCATION_REGISTRATION_HASH,
                9, 4096, 8, 2, 1000000000, open(&remoteService)};
            auto opened = directory->RegisterCurrent(input, serviceLibrary.CodeLifetime());
            if (!opened) { ready.set_value(std::move(opened)); return; }
            const auto location = opened.Value();
            ready.set_value(std::move(opened));
            while (!stopRemote.load(std::memory_order_acquire)) {
                directory->DriveCurrentOwner(LocationDirectory::NowNs() + 1000000);
                auto health = directory->Inspect(location);
                if (health) static_cast<void>(directory->WaitForProgress(location,
                    health.Value().ProgressRevision, LocationDirectory::NowNs() + 1000000));
            }
            CHECK(directory->RequestClose(location));
            const auto deadline = LocationDirectory::NowNs() + 2000000000;
            while (LocationDirectory::NowNs() < deadline) {
                directory->DriveCurrentOwner(LocationDirectory::NowNs() + 1000000);
                auto health = directory->Inspect(location);
                if (health && health.Value().State == TYE_LOCATION_EXITED) break;
            }
            CHECK(directory->Unregister(location));
        });
        auto opened = future.get(); CHECK(opened);
        remoteLocation = opened.Value();
        CHECK(directory->FindReadyRole(9) && directory->FindReadyRole(37));
    }
    if (!remoteOwner) {
      {
        auto definition = modules.AcquireDefinition(loaded.Value()); CHECK(definition);
        CHECK(definition.Value().SourcePreparation());
        auto staticTargets = worldHost->Worlds.SelectSourceTargets({},
            definition.Value().SourcePreparation());
        CHECK(staticTargets && staticTargets.Value().size() == 1);
        auto targets = worldHost->Worlds.SelectSourceTargets(world.Value(),
            definition.Value().SourcePreparation());
        if (!targets) std::cerr << targets.GetError().Code() << ": " << targets.GetError().Message() << '\n';
        CHECK(targets && targets.Value().size() == 1);
        auto candidate = worldHost->Worlds.PrepareInstall(world.Value(), definition.Value().Owner(),
            definition.Value().ResourceHost(), definition.Value().Descriptor(),
            definition.Value().CodeLifetime(), {}, targets.Value());
        if (!candidate) std::cerr << candidate.GetError().Code() << ": " << candidate.GetError().Message() << '\n';
        CHECK(candidate);
        auto plan = worldHost->Worlds.BuildCandidatePlan(candidate.Value(), ledger.get()); CHECK(plan);
        CHECK(worldHost->Worlds.Commit(candidate.Value()));
        CHECK(worldHost->Worlds.Retire(candidate.Value()));
        CHECK(worldHost->Worlds.HasModuleBinding(world.Value(), definition.Value().Owner()));
        plan = decltype(plan)::Failure("test.release", "Release compiled plan before retirement.");
      }
        auto removalDefinition = modules.AcquireDefinition(loaded.Value()); CHECK(removalDefinition);
        auto removal = worldHost->Worlds.PrepareUninstall(world.Value(), removalDefinition.Value().Owner()); CHECK(removal);
        auto emptyPlan = worldHost->Worlds.BuildCandidatePlan(removal.Value(), ledger.get()); CHECK(emptyPlan);
        CHECK(worldHost->Worlds.Commit(removal.Value()) && worldHost->Worlds.Retire(removal.Value()));
        emptyPlan = decltype(emptyPlan)::Failure("test.release", "Release removal plan.");
        removalDefinition = decltype(removalDefinition)::Failure("test.release", "Release definition.");
        worldHost->Worlds.PumpLocationObjectRetirement();
    }
    {
        std::filesystem::path shadowPath;
        for (const auto& entry : std::filesystem::directory_iterator(folder / "shadow"))
            if (entry.is_regular_file() && entry.path().extension() == std::filesystem::path(modulePath).extension())
                shadowPath = entry.path();
        CHECK(!shadowPath.empty());
        auto shadow = NativeLibrary::Open(shadowPath); CHECK(shadow);
        auto shadowLibrary = std::move(shadow).Value();
        auto* runtimeEvidence = Symbol<LocationSourceEvidence* (*)()>(
            shadowLibrary, "DefaultLocationSourceEvidence")();
        CHECK(runtimeEvidence && runtimeEvidence->Installation && !runtimeEvidence->Runs);
        Executor executor;
        SchedulerConfig schedulerConfig;
        schedulerConfig.Mode = diagnosticMode;
        Scheduler scheduler(executor, worldHost->Events, schedulerConfig, ledger.get());
        if (!diagnosticOutput.empty()) CHECK(scheduler.ConfigureCompiledDiagnostics(*ledger, 4 * 1024 * 1024));
        CHECK(scheduler.RegisterRootSystemHost(worldHost->Worlds.GetStaticSystemHost()));
        CHECK(scheduler.RegisterScopeProvider(worldHost->Worlds.ScopeProvider()));
        CHECK(worldHost->Worlds.BindSchedulerTopology(scheduler.TopologyCallbacks()));
        RuntimeChangeCoordinator runtime(modules, worldHost->Worlds, scheduler, {}, ledger.get());
        int boundary = 0;
        CHECK(scheduler.SetEpochBoundaryHandler({&boundary, [](void*) noexcept {},
            [](void*) noexcept {}, {}, [](void*) noexcept { return true; }}));
        const auto progress = [&] {
            auto ran = scheduler.Run(1, SchedulerEpochPreparationHook{&runtime, [](void* p) noexcept {
                static_cast<RuntimeChangeCoordinator*>(p)->PrepareControlThread();
                return true;
            }});
            runtime.CompletePublicationsAtEpochBoundary();
            runtime.PrepareControlThread();
            return ran;
        };
        const auto waitQueued = [&](RuntimeChangeTicket ticket) {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            RuntimeChangeStatus status;
            do {
                status = runtime.Poll(ticket);
                if (status.State == RuntimeChangeState::Queued || status.State == RuntimeChangeState::Failed)
                    return status;
                std::this_thread::yield();
            } while (std::chrono::steady_clock::now() < deadline);
            return status;
        };
        auto install = runtime.Install(world.Value(), loaded.Value());
        if (!install) std::cerr << install.GetError().Code() << ": " << install.GetError().Message() << '\n';
        CHECK(install);
        auto queued = waitQueued(install.Value());
        if (queued.State == RuntimeChangeState::Failed && queued.Failure)
            std::cerr << queued.Failure->Code() << ": " << queued.Failure->Message() << '\n';
        CHECK(queued.State == RuntimeChangeState::Queued);
        CHECK(progress());
        CHECK(runtime.Query(install.Value()).State == RuntimeChangeState::Published);
        if (scopedReload) {
            auto peerInstall = runtime.Install(otherWorld, loaded.Value()); CHECK(peerInstall);
            CHECK(waitQueued(peerInstall.Value()).State == RuntimeChangeState::Queued);
            CHECK(progress());
            CHECK(runtime.Query(peerInstall.Value()).State == RuntimeChangeState::Published);
            CHECK(worldHost->Worlds.ModuleBindingOwner(otherWorld, loaded.Value()) ==
                worldHost->Worlds.ModuleBindingOwner(world.Value(), loaded.Value()));
        }
        if (!remoteOwner) {
            PublishedOwnerWakeAccepted = 0;
            PublishedOwnerWakeComplete = 0;
            PublishedOwnerWakeAttempts = 0;
            PublishedOwnerWakeRejected = 0;
            graph_compile_test::SetOwnerWakeObserver(ObservePublishedOwnerWake);
        }
        CHECK(progress() && runtimeEvidence->Runs > 0);
        if (!diagnosticOutput.empty()) {
            HostDiagnosticSnapshot snapshot;
            snapshot.Scheduler = scheduler.DiagnosticSnapshot();
            auto json = FormatHostDiagnosticSnapshotJson(snapshot); CHECK(json);
            std::filesystem::create_directories(diagnosticOutput.parent_path());
            std::ofstream output(diagnosticOutput, std::ios::binary | std::ios::trunc);
            output << json.Value(); CHECK(output);
        }
        if (!remoteOwner) {
            graph_compile_test::SetOwnerWakeObserver(nullptr);
            CHECK(PublishedOwnerWakeAttempts > 0 && PublishedOwnerWakeRejected == 0 &&
                PublishedOwnerWakeAccepted == PublishedOwnerWakeAttempts &&
                PublishedOwnerWakeComplete == PublishedOwnerWakeAccepted);
        }
        const auto publishedPlan = PublishedOwnerWakePlanGeneration.load(std::memory_order_relaxed);
        const auto previousGeneration = modules.GetCodeGeneration(loaded.Value());
        const auto previousOwner = worldHost->Worlds.ModuleBindingOwner(world.Value(), loaded.Value());
        const auto runsBeforeFailure = runtimeEvidence->Runs;
        CHECK(::setenv("TYE_TEST_MODULE_CANDIDATE_ALLOCATION_FAILURE", "reload", 1) == 0);
        auto refused = scopedReload
            ? runtime.RequestReload(world.Value(), loaded.Value())
            : runtime.RequestReload(loaded.Value());
        auto refusedState = refused ? waitQueued(refused.Value()) : RuntimeChangeStatus{};
        CHECK(::unsetenv("TYE_TEST_MODULE_CANDIDATE_ALLOCATION_FAILURE") == 0);
        CHECK(refused
            ? refusedState.State == RuntimeChangeState::Failed && refusedState.Failure &&
                  refusedState.Failure->Code() == "module.reload_candidate_allocation_failed"
            : refused.GetError().Code() == "module.reload_candidate_allocation_failed");
        CHECK(modules.GetCodeGeneration(loaded.Value()) == previousGeneration);
        if (scopedReload) {
            CHECK(worldHost->Worlds.ModuleBindingOwner(world.Value(), loaded.Value()) == previousOwner &&
                worldHost->Worlds.ModuleBindingOwner(otherWorld, loaded.Value()) == previousOwner);
            CHECK(progress() && runtimeEvidence->Runs == runsBeforeFailure + 2);
        } else {
            CHECK(progress() && runtimeEvidence->Runs > runsBeforeFailure);
        }
        if (scopedReload) {
            auto cancelled = runtime.RequestReload(world.Value(), loaded.Value());
            if (!cancelled) std::cerr << "scoped cancellation admission: " <<
                cancelled.GetError().Code() << ": " << cancelled.GetError().Message() << '\n';
            CHECK(cancelled);
            CHECK(runtime.Cancel(cancelled.Value()));
            runtime.PrepareControlThread();
            CHECK(runtime.Query(cancelled.Value()).State == RuntimeChangeState::Cancelled);
            CHECK(worldHost->Worlds.ModuleBindingOwner(world.Value(), loaded.Value()) == previousOwner &&
                worldHost->Worlds.ModuleBindingOwner(otherWorld, loaded.Value()) == previousOwner);
            for (unsigned attempt = 0;
                 attempt != 10 && modules.SnapshotResidentGenerations(loaded.Value()).size() != 1;
                 ++attempt) CHECK(progress());
            CHECK(modules.SnapshotResidentGenerations(loaded.Value()).size() == 1);
            const auto runsAfterCancel = runtimeEvidence->Runs;
            CHECK(progress() && runtimeEvidence->Runs == runsAfterCancel + 2 &&
                worldHost->Worlds.ModuleBindingOwner(world.Value(), loaded.Value()) == previousOwner &&
                worldHost->Worlds.ModuleBindingOwner(otherWorld, loaded.Value()) == previousOwner);
        }
        auto reload = scopedReload
            ? runtime.RequestReload(world.Value(), loaded.Value())
            : runtime.RequestReload(loaded.Value());
        if (!reload) std::cerr << reload.GetError().Code() << ": " << reload.GetError().Message() << '\n';
        CHECK(reload);
        auto reloadQueued = waitQueued(reload.Value());
        if (reloadQueued.State == RuntimeChangeState::Failed && reloadQueued.Failure)
            std::cerr << reloadQueued.Failure->Code() << ": " << reloadQueued.Failure->Message() << '\n';
        CHECK(reloadQueued.State == RuntimeChangeState::Queued);
        CHECK(progress());
        CHECK(runtime.Query(reload.Value()).State == RuntimeChangeState::Published);
        CHECK(modules.GetCodeGeneration(loaded.Value()) > previousGeneration);
        if (scopedReload) {
            const auto newOwner = worldHost->Worlds.ModuleBindingOwner(world.Value(), loaded.Value());
            const auto residents = modules.SnapshotResidentGenerations(loaded.Value());
            CHECK(reload.Value().Module == loaded.Value() && newOwner.IsValid() &&
                newOwner != previousOwner &&
                worldHost->Worlds.ModuleBindingOwner(otherWorld, loaded.Value()) == previousOwner &&
                residents.size() == 2 && residents.front().Owner == previousOwner &&
                residents.front().State == ModuleGenerationResidenceState::Retiring &&
                std::filesystem::exists(shadowPath));
            std::filesystem::path newShadowPath;
            for (const auto& entry : std::filesystem::directory_iterator(folder / "shadow")) {
                if (entry.is_regular_file() && entry.path().filename().string().find(
                    ".g" + std::to_string(newOwner.CodeGeneration) + ".") != std::string::npos)
                    newShadowPath = entry.path();
            }
            CHECK(!newShadowPath.empty() && newShadowPath != shadowPath);
            auto openedNew = NativeLibrary::Open(newShadowPath); CHECK(openedNew);
            auto newShadow = std::move(openedNew).Value();
            auto* newEvidence = Symbol<LocationSourceEvidence* (*)()>(
                newShadow, "DefaultLocationSourceEvidence")();
            CHECK(newEvidence && newEvidence != runtimeEvidence);
            const auto oldRuns = runtimeEvidence->Runs;
            const auto newRuns = newEvidence->Runs;
            CHECK(progress() && runtimeEvidence->Runs == oldRuns + 1 &&
                newEvidence->Runs == newRuns + 1);
            shadowLibrary.Release();
            auto adoption = runtime.RequestReload(otherWorld, loaded.Value()); CHECK(adoption);
            CHECK(waitQueued(adoption.Value()).State == RuntimeChangeState::Queued);
            CHECK(progress());
            CHECK(runtime.Query(adoption.Value()).State == RuntimeChangeState::Published &&
                adoption.Value().Module == loaded.Value() &&
                adoption.Value().RequestGeneration != reload.Value().RequestGeneration &&
                worldHost->Worlds.ModuleBindingOwner(world.Value(), loaded.Value()) == newOwner &&
                worldHost->Worlds.ModuleBindingOwner(otherWorld, loaded.Value()) == newOwner);
            runtime.PrepareControlThread();
            for (unsigned attempt = 0; attempt != 10 && std::filesystem::exists(shadowPath); ++attempt)
                CHECK(progress());
            const auto retired = modules.SnapshotResidentGenerations(loaded.Value());
            CHECK(retired.size() == 1 && retired.front().Owner == newOwner &&
                retired.front().State == ModuleGenerationResidenceState::Preferred &&
                !std::filesystem::exists(shadowPath));
            const auto adoptedRuns = newEvidence->Runs;
            CHECK(progress() && newEvidence->Runs == adoptedRuns + 2);
            newShadow.Release();
        }
        if (!remoteOwner) {
            PublishedOwnerWakeAccepted = 0;
            PublishedOwnerWakeComplete = 0;
            PublishedOwnerWakeAttempts = 0;
            PublishedOwnerWakeRejected = 0;
            PublishedOwnerWakePlanGeneration = 0;
            graph_compile_test::SetOwnerWakeObserver(ObservePublishedOwnerWake);
            CHECK(progress());
            graph_compile_test::SetOwnerWakeObserver(nullptr);
            CHECK(PublishedOwnerWakeAttempts > 0 && PublishedOwnerWakeRejected == 0 &&
                PublishedOwnerWakeAccepted == PublishedOwnerWakeAttempts &&
                PublishedOwnerWakeComplete == PublishedOwnerWakeAccepted &&
                PublishedOwnerWakePlanGeneration > publishedPlan);
        }
        auto latest = modules.AcquireDefinition(loaded.Value()); CHECK(latest);
        CHECK(worldHost->Worlds.HasModuleBinding(world.Value(), latest.Value().Owner()));
        latest = decltype(latest)::Failure("test.release", "Release latest definition.");
        auto uninstall = runtime.Uninstall(world.Value(), loaded.Value()); CHECK(uninstall);
        CHECK(waitQueued(uninstall.Value()).State == RuntimeChangeState::Queued);
        CHECK(progress());
        CHECK(runtime.Query(uninstall.Value()).State == RuntimeChangeState::Published);
        if (scopedReload) {
            auto peerUninstall = runtime.Uninstall(otherWorld, loaded.Value()); CHECK(peerUninstall);
            CHECK(waitQueued(peerUninstall.Value()).State == RuntimeChangeState::Queued);
            CHECK(progress());
            CHECK(runtime.Query(peerUninstall.Value()).State == RuntimeChangeState::Published);
        }
        // Published is not the direct coordinator's physical destruction
        // precondition. Keep its original owners and remote cleanup routing
        // alive until the existing retirement slots have actually drained.
        shadowLibrary.Release();
        const auto stopDeadline = LocationDirectory::NowNs() + 3000000000ull;
        unsigned stopPasses = 0;
        bool stopReady = runtime.PrepareStop();
        while (!stopReady && LocationDirectory::NowNs() < stopDeadline) {
            runtime.PrepareControlThread();
            worldHost->Worlds.PumpLocationObjectRetirement();
            directory->DriveCurrentOwner(LocationDirectory::NowNs() + 1000000);
            ++stopPasses;
            std::this_thread::yield();
            stopReady = runtime.PrepareStop();
        }
        std::cout << "Loaded Source coordinator physical stop: remote=" << remoteOwner <<
            " ready=" << stopReady << " drain_passes=" << stopPasses << '\n';
        CHECK(stopReady);
        CHECK(scheduler.ClearEpochBoundaryHandler(&boundary));
        worldHost->Worlds.UnbindSchedulerTopology(&scheduler);
        shadowLibrary.Release();
    }
    worldHost->Worlds.PumpLocationObjectRetirement();
    if (remoteOwner) {
        // Pump only wakes a foreign owner. Join its existing bounded drain
        // before asserting physical module retirement; a wake is not an exit.
        stopRemote.store(true, std::memory_order_release);
        CHECK(directory->Wake(*remoteLocation));
        remote.join();
        CHECK(!remoteService.WrongThreadCalls && remoteService.Polls && remoteService.Stops == 1 &&
            remoteService.Releases == 1);
        worldHost->Worlds.PumpLocationObjectRetirement();
    }
    auto shutdown = modules.ShutdownModuleAtEpochBoundary(loaded.Value());
    if (!shutdown) std::cerr << shutdown.GetError().Code() << ": " << shutdown.GetError().Message() << '\n';
    CHECK(shutdown);
    CHECK(directory->RequestClose(registered.Value()));
    TyeLocationDriveRequestV1 drive{sizeof(drive), 1, TYE_LOCATION_DRIVE_REQUEST_HASH,
        1, 1, 0, 0, LocationDirectory::NowNs() + 1000000};
    CHECK(directory->Drive(registered.Value(), drive));
    CHECK(directory->Unregister(registered.Value()));
    if (scopedReload) CHECK(service.Stops == 1 && service.Releases == 1 && !service.WrongThreadCalls);
    custody.reset(); worldHost.reset(); directory.reset(); serviceLibrary.Release();
    std::filesystem::remove(manifest);
    std::filesystem::remove_all(folder);
}

static bool SourceBindingInstanceLifetime(){
    struct Evidence {std::shared_ptr<int> Instance=std::make_shared<int>(7);std::weak_ptr<int> Code;unsigned Acquires=0,Releases=0;bool CodeLive=false,Reject=false;};
    struct Lease {std::shared_ptr<int> Instance;Evidence* Stats;};Evidence evidence;
    auto made=BudgetLedger::Create(BudgetLedgerConfig::Defaults());CHECK(made);auto ledger=std::move(made).Value();auto budget=std::make_shared<ModulePlanBudgetState>();budget->Ledger=ledger.get();budget->Policy=ledger->Config();budget->Owner={MakeTypeId("test.binding_instance"),1,1};
    auto object=std::make_shared<int>(1),code=std::make_shared<int>(2);evidence.Code=code;std::weak_ptr<int> instance=evidence.Instance;
    TyePlanHostV1 host{};host.StructSize=sizeof(host);host.Version=1;host.ContractHash=TYE_PLAN_HOST_HASH;host.LocalHost=9711;host.Name={"Source",6};
    TyePlanCommandV2 command{};command.StructSize=sizeof(command);command.DescriptorVersion=2;command.ContractHash=TYE_PLAN_COMMAND_HASH;command.Identity={9711,1,1};command.Name={"Command",7};
    TyePlanViewV1 view{};view.StructSize=sizeof(view);view.InterfaceVersion=1;view.ContractHash=TYE_PLAN_VIEW_HASH;view.Revision=1;view.Hosts=&host;view.HostCount=1;view.Commands=&command;view.CommandCount=1;view.Name={"Source",6};
    TyePlanBindInstanceV1 entry{sizeof(entry),1,TYE_PLAN_BIND_INSTANCE_HASH,command.Identity,&evidence,
        +[](void* raw,void** retained,const void** identity,TyeAbiModuleError*)->std::uint32_t{auto& value=*static_cast<Evidence*>(raw);++value.Acquires;auto* lease=new Lease{value.Instance,&value};*retained=lease;*identity=lease->Instance.get();return value.Reject?0u:1u;},
        +[](void* raw){auto* lease=static_cast<Lease*>(raw);++lease->Stats->Releases;lease->Stats->CodeLive=!lease->Stats->Code.expired();delete lease;}};
    TyePlanBindInstancesViewV1 bindings{sizeof(bindings),1,TYE_PLAN_BIND_INSTANCES_VIEW_HASH,&entry,1,0};
    bindings.StructSize=4;auto denied=OwnedSourceSnapshot<TyePlanViewV1>::Copy(view,budget,object,code,nullptr,&bindings);CHECK(!denied && !evidence.Acquires && budget->Bytes==0);bindings.StructSize=sizeof(bindings);
    evidence.Reject=true;denied=OwnedSourceSnapshot<TyePlanViewV1>::Copy(view,budget,object,code,nullptr,&bindings);CHECK(!denied && evidence.Acquires==1 && evidence.Releases==1 && budget->Bytes==0);evidence.Reject=false;
    auto copied=OwnedSourceSnapshot<TyePlanViewV1>::Copy(view,budget,object,code,nullptr,&bindings);CHECK(copied);auto retained=copied.Value()->BindingInstance(0);CHECK(retained.get()==evidence.Instance.get());
    code.reset();object.reset();evidence.Instance.reset();copied.Value().reset();CHECK(!instance.expired() && !evidence.Code.expired() && evidence.Releases==1);
    retained.reset();CHECK(instance.expired() && evidence.Code.expired() && evidence.Releases==2 && evidence.CodeLive && budget->Bytes==0);return true;
}

template<class View> static bool SourceCaptureStorageBudget(bool located) {
    auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults()); CHECK(made);
    auto ledger = std::move(made).Value();
    auto state = std::make_shared<ModulePlanBudgetState>();
    state->Ledger = ledger.get(); state->Policy = ledger->Config();
    state->Owner = {MakeTypeId("test.source_capture_storage"), 1, 1};
    TyePlanHostV1 host{}; host.StructSize = sizeof(host); host.Version = 1;
    host.ContractHash = TYE_PLAN_HOST_HASH; host.LocalHost = 9711;
    host.Name = {"Source", 6};
    View view{}; view.StructSize = sizeof(view); view.InterfaceVersion = 1; view.Revision = 1;
    view.ContractHash = located ? TYE_LOCATION_PLAN_VIEW_HASH : TYE_PLAN_VIEW_HASH;
    view.Name = {"Capture storage", 15}; view.Hosts = &host; view.HostCount = 1;
    auto object = std::make_shared<int>(1), code = std::make_shared<int>(2);
    auto copied = OwnedSourceSnapshot<View>::Copy(view, state, object, code); CHECK(copied);
    const auto charged = copied.Value()->Reservation()->Bytes(); CHECK(charged && state->Bytes == charged);
    std::weak_ptr<OwnedSourceSnapshot<View>> weak = copied.Value();
    SnapshotCodeAtFree = code; SnapshotCodeLiveAtFree = false;
    object.reset(); code.reset();
    WatchedCandidateState = copied.Value().get(); CandidateStateFreed = false;
    SnapshotBytesAtFree = 0; SnapshotBudgetAtFree = state.get();
    copied.Value().reset();
    SnapshotBudgetAtFree = nullptr;
    CHECK(CandidateStateFreed && !WatchedCandidateState && weak.expired());
    CHECK(!state->Bytes && !state->Records && !ledger->Snapshot().Global.ChargedBytes && !ledger->Snapshot().Global.ReservedBytes);
    CHECK(SnapshotCodeAtFree.expired());
    // The weak control block still exists here; it must not delay refund.
    std::cout << "source_capture located=" << located << " charged=" << charged
        << " at_deallocation=" << SnapshotBytesAtFree << " code_live=" << SnapshotCodeLiveAtFree
        << " final_bytes=" << state->Bytes << '\n';
    return SnapshotBytesAtFree == charged && SnapshotCodeLiveAtFree;
}

static bool SourcePlanHostStorageBudget(bool world, bool retainPackage = false) {
    auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults()); CHECK(made);
    auto ledger = std::move(made).Value();
    auto state = std::make_shared<ModulePlanBudgetState>();
    state->Ledger = ledger.get(); state->Policy = ledger->Config();
    state->Owner = {MakeTypeId("test.source_plan_host_storage"), 1, 1};
    constexpr char name[] = "Original source plan name retained by the materialized World or Static Host";
    TyePlanHostV1 root{}; root.StructSize = sizeof(root); root.Version = 1;
    root.ContractHash = TYE_PLAN_HOST_HASH; root.LocalHost = 9712; root.Name = {"Root", 4};
    TyeLocationPlanViewV1 view{}; view.StructSize = sizeof(view); view.InterfaceVersion = 1;
    view.ContractHash = TYE_LOCATION_PLAN_VIEW_HASH; view.Revision = 1;
    view.Name = {name, sizeof(name) - 1}; view.Hosts = &root; view.HostCount = 1;
    auto object = std::make_shared<int>(1), code = std::make_shared<int>(2);
    auto copied = OwnedSourceSnapshot<TyeLocationPlanViewV1>::Copy(view, state, object, code); CHECK(copied);
    auto prepared = PrepareSourcePlan(copied.Value()); CHECK(prepared);
    copied.Value().reset();
    const ModuleGenerationOwner owner{{17, 1}, 1};
    auto materialized = world ? MaterializeWorldLocationSourcePlan(std::move(prepared).Value(), object,
        owner, WorldHandle{18, 1}, code, {}, {}, {}, {}, {}, {}, {}) :
        MaterializeStaticLocationSourcePlan(std::move(prepared).Value(), object,
        owner, WorldHandle{}, code, {}, {}, {}, {}, {}, {}, {});
    CHECK(materialized);
    auto host = std::move(materialized).Value();
    const auto charged = state->Bytes; CHECK(charged && host->Name() == name);
    std::optional<CommandPackage<SchedulerCommand>> package;
    if (retainPackage) {
        HostBuildContext context;
        auto built = host->BuildCAbiPackage(context); CHECK(built);
        package.emplace(std::move(built).Value());
        CHECK(!package->Hosts.empty() && package->Hosts.front().Name == name);
    }
    std::weak_ptr<ISystemHost> weak = host;
    SnapshotCodeAtFree = code; SnapshotCodeLiveAtFree = false;
    object.reset(); code.reset();
    WatchedCandidateState = retainPackage ? package->Hosts.front().Name.data() : host->Name().data();
    CandidateStateFreed = false;
    SnapshotBytesAtFree = 0; SnapshotBudgetAtFree = state.get();
    host.reset();
    if (retainPackage) {
        CHECK(state->Bytes == charged && !SnapshotCodeAtFree.expired() && !CandidateStateFreed);
        package.reset();
    }
    SnapshotBudgetAtFree = nullptr;
    CHECK(CandidateStateFreed && !WatchedCandidateState && weak.expired());
    CHECK(!state->Bytes && !state->Records && !ledger->Snapshot().Global.ChargedBytes &&
        !ledger->Snapshot().Global.ReservedBytes && SnapshotCodeAtFree.expired());
    std::cout << "source_plan_host world=" << world << " package=" << retainPackage << " charged=" << charged
        << " at_name_deallocation=" << SnapshotBytesAtFree << " code_live=" << SnapshotCodeLiveAtFree
        << " final_bytes=" << state->Bytes << '\n';
    return SnapshotBytesAtFree == charged && SnapshotCodeLiveAtFree;
}

static bool SourceCommandRecordStorageBudget(bool world, unsigned planStorage = 0, bool empty = false) {
    auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults()); CHECK(made);
    auto ledger = std::move(made).Value();
    auto state = std::make_shared<ModulePlanBudgetState>();
    state->Ledger = ledger.get(); state->Policy = ledger->Config();
    state->Owner = {MakeTypeId("test.source_command_record_storage"), 1, 1};
    constexpr char name[] = "Original Command spec name retained by an original source HostPlan snapshot";
    TyePlanHostV1 root{}; root.StructSize = sizeof(root); root.Version = 1;
    root.ContractHash = TYE_PLAN_HOST_HASH; root.LocalHost = 9713; root.Name = {"Root", 4};
    TyePlanCommandV2 command{}; command.StructSize = sizeof(command);
    command.DescriptorVersion = TYE_PLAN_COMMAND_VERSION; command.ContractHash = TYE_PLAN_COMMAND_HASH;
    command.Identity = {root.LocalHost, 1, 1}; command.Name = {name, sizeof(name) - 1};
    command.Run = [](void*, const TyeAbiCommandRunHostApi*) {
        TyeAbiCommandResult result{}; result.StructSize = sizeof(result); return result;
    };
    struct Borrowed { TyePlanViewV1 View{}; unsigned Snapshots = 0, Releases = 0; } source;
    source.View.StructSize = sizeof(source.View); source.View.InterfaceVersion = 1;
    source.View.ContractHash = TYE_PLAN_VIEW_HASH; source.View.Revision = 1;
    source.View.Name = {"Command source", 14}; source.View.Hosts = &root; source.View.HostCount = 1;
    source.View.Commands = empty ? nullptr : &command; source.View.CommandCount = empty ? 0 : 1;
    ObjectPlanBinding binding{}; binding.Role = TYE_PLAN_ROLE_PLAN;
    binding.Kind = TYE_PLAN_OBJECT_SYSTEM; binding.ObjectId = 9714; binding.Budget = state;
    const TyePlanDeclarationV1 declaration{sizeof(TyePlanDeclarationV1), 1, TYE_PLAN_DECLARATION_HASH,
        1, sizeof(TyePlanViewV1), TYE_PLAN_VIEW_HASH, 0, 0, 0, 0};
    binding.Protocol.Header = {sizeof(binding.Protocol), 1, TYE_MODULE_PLAN_ID, TYE_MODULE_PLAN_HASH,
        TYE_ABI_HOST_SCOPE_MODULE_LOAD, TYE_PROTOCOL_LIFETIME_GENERATION, &source};
    binding.Protocol.Declaration = &declaration;
    CHECK(TyeValidatePlanDeclarationV1(&declaration));
    binding.Protocol.GetSource = [](void* context, std::uint32_t, std::uint64_t, void*,
        const TyeAbiHostExtensionRequest* request, void* output, std::uint32_t bytes, TyeAbiModuleError*) {
        if (!TyeValidatePlanSourceRequestV1(request, output, bytes)) return 0u;
        auto& table = *static_cast<TyeObjectPlanSourceV1*>(output); table = {};
        table.Header = {sizeof(table), 1, TYE_MODULE_PLAN_SOURCE_ID, TYE_MODULE_PLAN_SOURCE_HASH,
            TYE_ABI_HOST_SCOPE_OBJECT, TYE_PROTOCOL_LIFETIME_OBJECT, context};
        table.Snapshot = [](void* p, std::uint32_t version, std::uint64_t hash,
            TyePlanViewV1* output, std::uint32_t bytes, TyeAbiModuleError*) {
            if (version != 1 || hash != TYE_PLAN_VIEW_HASH || bytes != sizeof(*output)) return 0u;
            auto& original = *static_cast<Borrowed*>(p); ++original.Snapshots;
            *output = original.View; return 1u;
        };
        table.ReleaseSnapshot = [](void* p, const TyePlanViewV1*) { ++static_cast<Borrowed*>(p)->Releases; };
        return 1u;
    };
    auto object = std::make_shared<int>(1), code = std::make_shared<int>(2);
    PlanAllocations.fill({}); PlanAllocationOverflow = false;
    TracePlanAllocations = planStorage == 2;
    auto materialized = CreateCAbiSystemHost(binding, object, {{19, 1}, 1},
        world ? WorldHandle{20, 1} : WorldHandle{}, code, {}, {}, {}, {}, {}); CHECK(materialized);
    TracePlanAllocations = false;
    CHECK(!PlanAllocationOverflow);
    CHECK(source.Snapshots == 1 && source.Releases == 1);
    auto host = std::move(materialized).Value();
    auto plan = SystemHostTopologyTransaction::BindingPlan(*host);
    CHECK(plan && plan->Commands.size() == (empty ? 0u : 1u));
    if (!empty) CHECK(plan->Commands.front()->Spec.Name == name);
    const void* planAllocation = nullptr;
    if (planStorage == 2) {
        const auto address = reinterpret_cast<std::uintptr_t>(plan.get());
        for (const auto& allocation : PlanAllocations) {
            const auto base = reinterpret_cast<std::uintptr_t>(allocation.Data);
            if (allocation.Data && address >= base && address - base <= allocation.Size &&
                sizeof(HostPlan) <= allocation.Size - (address - base)) {
                CHECK(!planAllocation); planAllocation = allocation.Data;
            }
        }
        CHECK(planAllocation);
    }
    const auto charged = state->Bytes; CHECK(charged);
    SnapshotCodeAtFree = code; SnapshotCodeLiveAtFree = false;
    object.reset(); code.reset(); host.reset();
    const bool heldBefore = state->Bytes == charged && !SnapshotCodeAtFree.expired();
    std::weak_ptr<const HostPlan> weakPlan = plan;
    std::weak_ptr<HostCommandRecord> weak;
    if (!empty) weak = plan->Commands.front();
    WatchedCandidateState = planStorage == 2 ? planAllocation : empty ? nullptr : planStorage ? static_cast<const void*>(plan->Commands.data()) :
        static_cast<const void*>(plan->Commands.front()->Spec.Name.data());
    CandidateStateFreed = false;
    SnapshotBytesAtFree = 0; SnapshotBudgetAtFree = state.get();
    plan.reset();
    SnapshotBudgetAtFree = nullptr;
    const bool observed = !empty || planStorage == 2;
    CHECK((!observed || CandidateStateFreed) && !WatchedCandidateState && weak.expired() && weakPlan.expired());
    CHECK(!state->Bytes && !state->Records && !ledger->Snapshot().Global.ChargedBytes &&
        !ledger->Snapshot().Global.ReservedBytes && SnapshotCodeAtFree.expired());
    std::cout << "source_command_record world=" << world << " plan=" << planStorage << " empty=" << empty
        << " held_before=" << heldBefore << " charged=" << charged
        << " at_name_deallocation=" << SnapshotBytesAtFree << " code_live=" << SnapshotCodeLiveAtFree
        << " final_bytes=" << state->Bytes << '\n';
    return heldBefore && (!observed || (SnapshotBytesAtFree == charged && SnapshotCodeLiveAtFree));
}

static bool LocationControllerStorageBudget(const char* servicePath, bool indexStorage = false) {
    auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults()); CHECK(made);
    std::shared_ptr<BudgetLedger> ledger = std::move(made).Value();
    auto created = LocationDirectory::Create(9771, ledger, 2); CHECK(created);
    auto directory = std::move(created).Value();
    auto library = NativeLibrary::Open(servicePath); CHECK(library);
    auto serviceLibrary = std::move(library).Value();
    LocationBridgeEvidence service;
    auto open = Symbol<TyeLocationServiceV1 (*)(LocationBridgeEvidence*)>(serviceLibrary, "OpenLocationService");
    const TyeLocationRegistrationV1 registration{sizeof(TyeLocationRegistrationV1), 1,
        TYE_LOCATION_REGISTRATION_HASH, 9, 4096, 4, 1, 1000000000, open(&service)};
    auto registered = directory->RegisterCurrent(registration, serviceLibrary.CodeLifetime()); CHECK(registered);
    unsigned observations = 0, early = 0;
    for (bool stateAllocation : {true, false}) {
        const auto before = ledger->Snapshot().Global.ChargedBytes;
        if (indexStorage) {
            std::shared_ptr<WindowHost> custody;
            auto host = std::make_shared<WindowHost>(); host->Custodian = &custody; host->Directory = directory;
            CHECK(host->Worlds.BindLocationObjectHost(directory, host, WindowHost::Custody));
            const auto storage = world_test::LocationStorageAccess::CaptureIndex(host->Worlds);
            CHECK(storage.Storage && storage.Reservation && ledger->Snapshot().Global.ChargedBytes > before);
            std::weak_ptr<WindowHost> weak = host;
            WatchedCandidateState = storage.Storage;
            CandidateStateFreed = false; CandidateRefundAfterFree = false; CandidateRefunds = 0;
            CandidateBudgetLedger = ledger.get(); CandidateBudgetId = storage.Reservation;
            budget_ledger_test::SetRetirementHook(&ObserveCandidateRefund);
            host.reset();
            budget_ledger_test::SetRetirementHook(nullptr);
            CHECK(weak.expired() && CandidateStateFreed && !WatchedCandidateState && CandidateRefunds == 1);
            CHECK(ledger->Snapshot().Global.ChargedBytes == before && !custody);
            ++observations; early += !CandidateRefundAfterFree.load();
            CandidateBudgetId = 0; CandidateBudgetLedger = nullptr;
            continue;
        }
        auto madeController = LocationObjectConstruction::Create(directory, registered.Value(), {{72, 1}, 1},
            LocationObjectConstruction::Kind::System, 9772, WorldHandle{73, 1}); CHECK(madeController);
        auto controller = std::move(madeController).Value();
        const auto storage = world_test::LocationStorageAccess::CaptureController(*controller);
        CHECK(storage.Storage && storage.Reservation && ledger->Snapshot().Global.ChargedBytes > before);
        std::weak_ptr<LocationObjectConstruction> weak = controller;
        WatchedCandidateState = stateAllocation ? storage.Storage : controller.get();
        CandidateStateFreed = false; CandidateRefundAfterFree = false; CandidateRefunds = 0;
        CandidateBudgetLedger = ledger.get(); CandidateBudgetId = storage.Reservation;
        budget_ledger_test::SetRetirementHook(&ObserveCandidateRefund);
        controller.reset();
        budget_ledger_test::SetRetirementHook(nullptr);
        CHECK(weak.expired() && CandidateStateFreed && !WatchedCandidateState && CandidateRefunds == 1);
        CHECK(ledger->Snapshot().Global.ChargedBytes == before);
        ++observations; early += !CandidateRefundAfterFree.load();
        CandidateBudgetId = 0; CandidateBudgetLedger = nullptr;
    }
    CHECK(directory->RequestClose(registered.Value()));
    TyeLocationDriveRequestV1 drive{sizeof(drive), 1, TYE_LOCATION_DRIVE_REQUEST_HASH,
        1, 1, 0, 0, LocationDirectory::NowNs() + 1000000000};
    CHECK(directory->Drive(registered.Value(), drive) && directory->Unregister(registered.Value()));
    directory.reset(); serviceLibrary.Release();
    CHECK(!ledger->Snapshot().Global.ChargedBytes && !ledger->Snapshot().Global.ReservedBytes &&
        service.Stops == 1 && service.Releases == 1 && !service.WrongThreadCalls);
    std::cout << (indexStorage ? "location_index_storage" : "location_controller_storage")
        << " observations=" << observations << " early_refunds=" << early << '\n';
    return observations == 2 && early == 0;
}

static bool StateCaptureStorageBudget() {
    unsigned observations = 0, early = 0, weakDelays = 0;
    for (bool located : {false, true}) {
        auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults()); CHECK(made);
        std::shared_ptr<BudgetLedger> ledger = std::move(made).Value();
        {
            std::shared_ptr<WindowHost> custody;
            auto host = std::make_shared<WindowHost>(); host->Custodian = &custody;
            if (located) {
                auto directory = LocationDirectory::Create(9781, ledger, 2); CHECK(directory);
                host->Directory = std::move(directory).Value();
                CHECK(host->Worlds.BindLocationObjectHost(host->Directory, host, WindowHost::Custody));
            } else CHECK(host->Worlds.BindHostAccessRegistry(9782, ledger));
            auto world = host->Worlds.CreateWorld("Capture storage", ValidationMode::Debug); CHECK(world);
            const ModuleGenerationOwner owner{{78, 1}, 1};
            CHECK(host->Worlds.InstallModuleBinding(world.Value(), owner));
            auto transaction = host->Worlds.PrepareInstanceQuiescence(owner); CHECK(transaction);
            for (bool copied : {false, true}) for (bool keepWeak : {false, true}) {
                const auto before = ledger->Snapshot().Global.ChargedBytes;
                PlanAllocations.fill({}); PlanAllocationOverflow = false; TracePlanAllocations = true;
                auto captured = host->Worlds.CaptureQuiescedOwnedStateAtEpochBoundary(transaction.Value()); CHECK(captured);
                CHECK(captured.Value().Worlds.size() == 1 && captured.Value().Worlds.front().Handle == world.Value());
                const auto originalCharge = ledger->Snapshot().Global.ChargedBytes;
                std::optional<WorldManager::OwnedStateSnapshot> copy;
                if (copied) copy.emplace(captured.Value());
                TracePlanAllocations = false; CHECK(!PlanAllocationOverflow);
                auto storage = world_test::StateCaptureStorageAccess::Capture(copied ? *copy : captured.Value());
                CHECK(storage.Storage && storage.Reservation && !storage.Owner.expired());
                if (copied) {
                    CHECK(storage.Reservation != world_test::StateCaptureStorageAccess::Capture(captured.Value()).Reservation);
                    CHECK(ledger->Snapshot().Global.ChargedBytes > originalCharge);
                }
                const auto address = reinterpret_cast<std::uintptr_t>(storage.Storage);
                const void* allocation = nullptr;
                for (const auto& entry : PlanAllocations) {
                    const auto start = reinterpret_cast<std::uintptr_t>(entry.Data);
                    if (entry.Data && address >= start && address - start < entry.Size) {
                        CHECK(!allocation); allocation = entry.Data;
                    }
                }
                CHECK(allocation);
                if (!keepWeak) storage.Owner.reset();
                WatchedCandidateState = allocation;
                CandidateStateFreed = false; CandidateRefundAfterFree = false; CandidateRefunds = 0;
                CandidateBudgetLedger = ledger.get(); CandidateBudgetId = storage.Reservation;
                budget_ledger_test::SetRetirementHook(&ObserveCandidateRefund);
                if (copied) copy.reset();
                else captured.Value() = WorldManager::OwnedStateSnapshot{};
                budget_ledger_test::SetRetirementHook(nullptr);
                CHECK(CandidateRefunds == 1 && storage.Owner.expired());
                ++observations; early += !CandidateRefundAfterFree.load();
                weakDelays += !CandidateStateFreed.load();
                storage.Owner.reset();
                CHECK(CandidateStateFreed && !WatchedCandidateState);
                CandidateBudgetId = 0; CandidateBudgetLedger = nullptr;
                CHECK(ledger->Snapshot().Global.ChargedBytes == (copied ? originalCharge : before));
                captured.Value() = WorldManager::OwnedStateSnapshot{};
                CHECK(ledger->Snapshot().Global.ChargedBytes == before);
            }
            CHECK(host->Worlds.AbortInstanceQuiescence(transaction.Value()));
            transaction = decltype(transaction)::Failure("test.release", "release original transaction");
            CHECK(host->Worlds.RemoveModuleBinding(world.Value(), owner.Module));
            host.reset(); CHECK(!custody);
        }
        CHECK(!ledger->Snapshot().Global.ChargedBytes && !ledger->Snapshot().Global.ReservedBytes);
    }
    std::cout << "state_capture_storage observations=" << observations << " early_refunds=" << early
        << " weak_delays=" << weakDelays << '\n';
    return observations == 8 && !early && !weakDelays;
}

struct QuiesceStorageControl { static constexpr const char* TyeStableTypeName = "test.quiesce.storage.control"; };
static void NativeQuiesceStorageCase() {
    auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults()); CHECK(made);
    std::shared_ptr<BudgetLedger> ledger = std::move(made).Value();
    {
        EventLog events; WorldManager worlds(events);
        CHECK(worlds.BindHostAccessRegistry(9791, ledger));
        auto world = worlds.CreateWorld("Native quiesce storage", ValidationMode::Debug); CHECK(world);
        const ModuleGenerationOwner owner{{79, 1}, 1};
        CHECK(worlds.AttachLocalControl<QuiesceStorageControl>(world.Value(), owner));
        PlanAllocations.fill({}); PlanAllocationOverflow = false; TracePlanAllocations = true;
        auto transaction = worlds.PrepareInstanceQuiescence(owner); CHECK(transaction);
        TracePlanAllocations = false;
        auto captured = worlds.CaptureQuiescedOwnedStateAtEpochBoundary(transaction.Value()); CHECK(captured);
        CHECK(captured.Value().Worlds.size() == 1 &&
            captured.Value().Worlds.front().Controls.contains(TypeIdOf<QuiesceStorageControl>()));
        if (!QuiesceKeepWeak)
            captured = decltype(captured)::Failure("test.release", "release weak snapshot provenance");
        auto storage = BeginQuiesceStorageObservation(transaction.Value(), *ledger);
        CHECK(worlds.AbortInstanceQuiescence(transaction.Value()));
        transaction = decltype(transaction)::Failure("test.release", "release terminal original transaction");
        FinishQuiesceStorageObservation(storage);
        captured = decltype(captured)::Failure("test.release", "release remaining weak snapshot provenance");
        CHECK(CandidateStateFreed && !WatchedCandidateState);
        CHECK(worlds.RemoveLocalsOwnedBy(owner.Module) == 1);
        CHECK(worlds.RemoveModuleBinding(world.Value(), owner.Module));
    }
    CHECK(!ledger->Snapshot().Global.ChargedBytes && !ledger->Snapshot().Global.ReservedBytes);
}

int main(int argc, char** argv) {
    if (argc == 4 && std::string_view(argv[3]) == "quiesce-storage-budget") {
        ObserveQuiesceStorage = true;
        for (bool target : {false, true}) for (bool weak : {false, true}) {
            QuiesceObserveTarget = target; QuiesceKeepWeak = weak;
            NativeQuiesceStorageCase();
            Scenario(argv[1], argv[2], 1, 0, false, true, 0, false, false, 99, false, 1);
        }
        std::cout << "quiesce_storage observations=" << QuiesceStorageObservations
            << " early_refunds=" << QuiesceStorageEarlyRefunds << " weak_delays=" << QuiesceStorageWeakDelays << '\n';
        return QuiesceStorageObservations == 8 && !QuiesceStorageEarlyRefunds && !QuiesceStorageWeakDelays ? 0 : 1;
    }
    if (argc == 2 && std::string_view(argv[1]) == "state-capture-storage-budget")
        return StateCaptureStorageBudget() ? 0 : 1;
    if (argc == 4 && std::string_view(argv[3]) == "preparation-storage-budget") {
        ObservePreparationStorage = true;
        CandidateTopology(argv[1], argv[2], 12);
        std::cout << "preparation_storage observations=" << PreparationStorageObservations
            << " early_refunds=" << PreparationStorageEarlyRefunds
            << " weak_delays=" << PreparationStorageWeakDelays << '\n';
        return PreparationStorageObservations == 4 && !PreparationStorageEarlyRefunds &&
            !PreparationStorageWeakDelays ? 0 : 1;
    }
    if (argc == 3 && std::string_view(argv[2]) == "index-storage-budget")
        return LocationControllerStorageBudget(argv[1], true) ? 0 : 1;
    if (argc == 3 && std::string_view(argv[2]) == "controller-storage-budget")
        return LocationControllerStorageBudget(argv[1]) ? 0 : 1;
    if (argc == 4 && std::string_view(argv[3]) == "failed-storage-budget") {
        ObserveFailedLocationStorage = true;
        for (bool explicitSource : {false, true})
            Scenario(argv[1], argv[2], 1, 7, explicitSource, false, 0, false, true);
        std::cout << "failed_location_storage observations=" << FailedLocationStorageObservations
            << " early_refunds=" << FailedLocationEarlyRefunds << '\n';
        return FailedLocationStorageObservations == 2 && !FailedLocationEarlyRefunds ? 0 : 1;
    }
    if (argc == 2 && std::string_view(argv[1]) == "host-plan-storage-budget") {
        const bool world = SourceCommandRecordStorageBudget(true, true);
        const bool statics = SourceCommandRecordStorageBudget(false, true);
        const bool worldAllocation = SourceCommandRecordStorageBudget(true, 2);
        const bool staticAllocation = SourceCommandRecordStorageBudget(false, 2);
        const bool emptyWorld = SourceCommandRecordStorageBudget(true, 2, true);
        const bool emptyStatics = SourceCommandRecordStorageBudget(false, 2, true);
        return world && statics && worldAllocation && staticAllocation && emptyWorld && emptyStatics ? 0 : 1;
    }
    if (argc == 2 && std::string_view(argv[1]) == "command-record-storage-budget") {
        const bool world = SourceCommandRecordStorageBudget(true);
        const bool statics = SourceCommandRecordStorageBudget(false);
        return world && statics ? 0 : 1;
    }
    if (argc == 2 && std::string_view(argv[1]) == "plan-package-storage-budget") {
        const bool world = SourcePlanHostStorageBudget(true, true);
        const bool statics = SourcePlanHostStorageBudget(false, true);
        return world && statics ? 0 : 1;
    }
    if (argc == 2 && std::string_view(argv[1]) == "plan-host-storage-budget") {
        const bool world = SourcePlanHostStorageBudget(true);
        const bool statics = SourcePlanHostStorageBudget(false);
        return world && statics ? 0 : 1;
    }
    if (argc == 2 && std::string_view(argv[1]) == "capture-storage-budget") {
        const bool ordinary = SourceCaptureStorageBudget<TyePlanViewV1>(false);
        const bool located = SourceCaptureStorageBudget<TyeLocationPlanViewV1>(true);
        return ordinary && located ? 0 : 1;
    }
    if(argc==2 && std::string_view(argv[1])=="binding-instance-lifetime")return SourceBindingInstanceLifetime()?0:1;
    if (argc == 4 && std::string_view(argv[3]) == "storage-budget") {
        ObserveCandidateStorage = true;
        CandidateTopology(argv[1], argv[2], 12);
        std::cout << "candidate_storage observations=" << CandidateStorageObservations
            << " early_refunds=" << CandidateStorageEarlyRefunds << '\n';
        return CandidateStorageObservations == 4 && CandidateStorageEarlyRefunds == 0 ? 0 : 1;
    }
    if ((argc == 5 || argc == 8) &&
        (std::string_view(argv[3]) == "w4-mixed-smoke" ||
         std::string_view(argv[3]) == "w4-mixed-sample")) {
        W4MixedCostOptions cost;
        const std::string_view mode = argv[4];
        CHECK(mode == "parallel" || mode == "strict-stable");
        cost.Mode = mode == "parallel" ? ExecutionMode::Parallel : ExecutionMode::StrictStable;
        cost.Sample = std::string_view(argv[3]) == "w4-mixed-sample";
        CHECK((argc == 8) == cost.Sample);
        if (cost.Sample) {
            CHECK(std::string_view(argv[7]) == "0" || std::string_view(argv[7]) == "1");
            const bool dirty = std::string_view(argv[7]) == "1";
            const auto attestation = w4cost::FromEnvironment(argv[6], dirty);
            if (!attestation) {
                std::cerr << "W4 sample requires accepted local preflight\n";
                return 2;
            }
#if defined(NDEBUG)
            CHECK(TYE_W4_O3);
#else
            CHECK(false && "W4 sampling requires NDEBUG");
#endif
            cost.Output = argv[5]; cost.Revision = argv[6];
            cost.Dirty = dirty;
            cost.Head = attestation->Head;
            cost.CardSha256 = attestation->CardSha256;
        }
        for (unsigned i = 0; i != cost.Payload.size(); ++i)
            cost.Payload[i] = static_cast<std::uint8_t>((i * 37u + 11u) & 255u);
        cost.Checksum = W4CostChecksum(cost.Payload);
        CHECK(W4Quantile({1, 2, 3, 4}, 50) == 2 &&
            W4Quantile({1, 2, 3, 4}, 95) == 4);
        MixedGeneration(argv[1], argv[2], &cost);
        return 0;
    }
    if (argc == 4 && std::string_view(argv[3]) == "loaded-remote") {
        LoadedSourceInstall(argv[1], argv[2], true); return 0;
    }
    if (argc == 4 && std::string_view(argv[3]) == "loaded-sdk") {
        LoadedSourceInstall(argv[1], argv[2]); return 0;
    }
    if (argc == 4 && std::string_view(argv[3]) == "loaded-scoped") {
        LoadedSourceInstall(argv[1], argv[2], false, {}, ExecutionMode::Parallel, true);
        return 0;
    }
    if (argc == 6 && std::string_view(argv[3]) == "loaded-named-json") {
        const std::string_view mode = argv[4];
        CHECK(mode == "parallel" || mode == "strict-stable");
        LoadedSourceInstall(argv[1], argv[2], false, argv[5],
            mode == "parallel" ? ExecutionMode::Parallel : ExecutionMode::StrictStable);
        return 0;
    }
    if (argc == 4 && std::string_view(argv[3]) == "mixed-generation") {
        MixedGeneration(argv[1], argv[2]); return 0;
    }
    if (argc == 7 && std::string_view(argv[3]) == "resource-bind") {
        for (bool statics : {false, true}) for (unsigned scenario : {1u, 2u, 3u, 4u, 5u})
            RemoteCandidateBind(argv[1], argv[2], statics, scenario >= 3, scenario, argv + 4);
        if (std::string_view(argv[2]).find("sdk") == std::string_view::npos)
            for (unsigned scenario : {6u, 7u}) RemoteCandidateBind(argv[1], argv[2], false, scenario == 7, scenario, argv + 4);
        for (unsigned scenario : {8u, 9u}) RemoteCandidateBind(argv[1], argv[2], false, true, scenario, argv + 4);
        return 0;
    }
    if (argc == 4 && (std::string_view(argv[3]) == "two-owners" || std::string_view(argv[3]) == "sdk-two-owners")) {
        TwoOwnerExecution(argv[1], argv[2], std::string_view(argv[3]) == "sdk-two-owners"); return 0;
    }
    if (argc == 4 && std::string_view(argv[3]) == "topology") {
        for (unsigned mode = 0; mode != 5; ++mode) CandidateTopology(argv[1], argv[2], mode);
        CandidateTopology(argv[1], argv[2], 10);
        CandidateTopology(argv[1], argv[2], 11);
        CandidateTopology(argv[1], argv[2], 12);
        StaticLauncherInstallation(argv[1], argv[2]);
        return 0;
    }
    if (argc == 4 && (std::string_view(argv[3]) == "control" || std::string_view(argv[3]) == "control-single-task")) {
        if (std::string_view(argv[3]) == "control")
            for (bool statics : {false, true}) for (bool cancel : {false, true})
                RemoteCandidateBind(argv[1], argv[2], statics, cancel);
        const bool single = std::string_view(argv[3]) == "control-single-task";
        if (!single) for (bool staticScope : {false, true}) OrdinaryControlCandidate(argv[2], staticScope);
        std::uint64_t next = UINT32_MAX - 1ull;
        const auto first = world_test::TakeControlIdentityForTesting(next, 9939);
        const auto last = world_test::TakeControlIdentityForTesting(next, 9939);
        CHECK(first.Index == UINT32_MAX - 1 && last.Index == UINT32_MAX && last.Provider == 9939);
        CHECK(!world_test::TakeControlIdentityForTesting(next, 9939).Index && next == UINT32_MAX + 1ull);
        if (!single) for (unsigned mode : {0u, 1u, 3u, 4u, 5u, 6u, 7u, 9u, 10u, 11u}) CandidateTopology(argv[1], argv[2], mode, true);
        // A real Task invokes the real candidate/Executor chain on its own thread.
        // Executor refuses Task reentry before starting the nested graph.
        AsyncTaskGroupRuntime tasks(9939, {.WorkerConcurrency = 1});
        AsyncTaskGroupRequest groupRequest;
        groupRequest.Owner = {{51, 1}, 1}; groupRequest.World = WorldHandle{1, 1};
        groupRequest.ParentCommand = {991, 1, 1}; groupRequest.CodeLifetime = std::make_shared<int>(1);
        groupRequest.ExecutionSet = 1; groupRequest.PlanGeneration = 1; groupRequest.Partition = 1; groupRequest.OriginEpoch = 1;
        groupRequest.ParentAccess = {{{1, 2, 3, 4}, CommandAccessMode::Read, 0, 1}};
        auto group = tasks.BeginTaskGroup(std::move(groupRequest)); CHECK(group);
        struct Paths { const char* Service; const char* Module; };
        AsyncTaskRequest task; task.Instance = std::make_shared<Paths>(Paths{argv[1], argv[2]});
        task.Invoke = [](void* p, const AsyncTaskContext&) noexcept {
            CHECK(AsyncTaskGroupRuntime::HasActiveTaskInvocation());
            const auto& paths = *static_cast<Paths*>(p); CandidateTopology(paths.Service, paths.Module, 8, true); return true;
        };
        CHECK(tasks.Submit(group.Value(), std::move(task)));
        auto joined = tasks.Join(group.Value(), 10000000000);
        if (!joined) std::cerr << joined.GetError().Code() << ": " << joined.GetError().Message() << '\n';
        CHECK(joined); CHECK(tasks.ReleaseTaskGroup(group.Value()));
        return 0;
    }
    if (argc == 4 && (std::string_view(argv[3]) == "quiesce" || std::string_view(argv[3]) == "sdk-quiesce")) {
        const bool sdk = std::string_view(argv[3]) == "sdk-quiesce";
        for (unsigned kind = 0; kind != 3; ++kind)
            for (unsigned mode = 1; mode != 10; ++mode)
                Scenario(argv[1], argv[2], 1, 0, kind == 0, true, 0, sdk, kind == 2, 99, false, mode);
        MultiObjectQuiesce(argv[1], argv[2], 10);
        MultiObjectQuiesce(argv[1], argv[2], 11);
        MultiObjectQuiesce(argv[1], argv[2], 12);
        MultiObjectQuiesce(argv[1], argv[2], 13);
        MultiObjectQuiesce(argv[1], argv[2], 14);
        MultiObjectQuiesce(argv[1], argv[2], 15);
        MultiObjectQuiesce(argv[1], argv[2], 16);
        return 0;
    }
    if (argc == 4 && (std::string_view(argv[3]) == "restore" || std::string_view(argv[3]) == "sdk-restore")) {
        const bool sdk = std::string_view(argv[3]) == "sdk-restore";
        for (unsigned kind = 0; kind != 3; ++kind) {
            for (unsigned mode = 0; mode != 6; ++mode)
                Scenario(argv[1], argv[2], 1, 0, kind == 0, true, 0, sdk, kind == 2, mode);
            Scenario(argv[1], argv[2], 1, 6, kind == 0, true, 0, sdk, kind == 2, 0);
            Scenario(argv[1], argv[2], 1, 0, kind == 0, true, 0, sdk, kind == 2, 99, true);
        }
        return 0;
    }
    if (argc == 4 && std::string_view(argv[3]) == "sdk-launcher") {
        for (bool explicitSource : {false, true}) {
            for (unsigned failure = 0; failure != 7; ++failure)
                Scenario(argv[1], argv[2], 1, 0, explicitSource, true, failure, true, true);
            for (unsigned failure : {6u, 8u, 9u})
                Scenario(argv[1], argv[2], 1, failure, explicitSource, false, 0, true, true);
        }
        for (unsigned failure : {1u, 2u})
            Scenario(argv[1], argv[2], 1, failure, true, false, 0, true, true);
        return 0;
    }
    if (argc == 4 && std::string_view(argv[3]) == "launcher") {
        for (unsigned failure = 0; failure != 12; ++failure)
            Scenario(argv[1], argv[2], 1, failure, false, false, failure == 11 ? 1 : 0, false, true);
        Scenario(argv[1], argv[2], 1, 0, false, true, 0, false, true);
        return 0;
    }
    if (argc == 4 && std::string_view(argv[3]) == "sdk") {
        for (bool control : {false, true}) for (unsigned failure = 0; failure != 7; ++failure)
            Scenario(argv[1], argv[2], 1, 0, control, true, failure, true);
        return 0;
    }
    PlacementTransport();
    CHECK(argc == 3);
    LoadedSourceInstall(argv[1], argv[2]);
    for (bool control : {false, true}) for (unsigned mode = 0; mode != 3; ++mode)
        for (unsigned failure = 0; failure != 7; ++failure) Scenario(argv[1], argv[2], mode, failure, control);
    for (bool control : {false, true}) for (unsigned failure = 0; failure != 5; ++failure)
        Scenario(argv[1], argv[2], 1, 0, control, true, failure);
    for (bool control : {false, true}) Scenario(argv[1], argv[2], 1, 12, control);
    std::cout << "stateful C Source window: old/new/mixed, Control/System, cancellation and Release passed\n";
}
