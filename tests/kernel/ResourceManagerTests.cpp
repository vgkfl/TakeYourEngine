#include "../fixtures/ExplicitResourceTestBudget.hpp"
#include "../fixtures/LocalResourceCodecs.hpp"
#include "../fixtures/ResourceReloadObservation.hpp"
#include "ResourceManager/service/ResourceImportPreparation.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <latch>
#include <limits>
#include <memory>
#include <optional>
#include <semaphore>
#include <string>
#include <thread>
#include <utility>
#include <new>
#include <system_error>
#if defined(__unix__) || defined(__APPLE__)
#include <sys/mman.h>
#include <unistd.h>
#endif

#include "FakeFBX/include/Data/tye/fake_fbx/FakeFbxData.hpp"
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManagerTestHooks.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceCommandAccess.hpp>
#include <ResourceManager/include/Support/tye/resource/ResourceClient.hpp>
#include <ResourceManager/include/Support/tye/resource/ResourceSerialization.hpp>
#include <ResourceManager/include/Support/tye/resource/ResourceImporterAuthor.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/detail/ResourcePackage.hpp>
#include <Executor/include/coreOnly/tye/executor/Executor.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/Scheduler.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldManager.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldManagerTestHooks.hpp>
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeControl.hpp>
#include <common/include/coreOnly/tye/common/BudgetLedger.hpp>
#include <common/include/coreOnly/tye/common/EventLog.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>

struct PayloadAllocation { void* Address = nullptr; std::size_t Bytes = 0; };
static thread_local std::array<PayloadAllocation, 1024> PayloadAllocations{};
static thread_local bool TracePayloadStorage = false, PayloadTraceOverflow = false;
static thread_local std::ptrdiff_t PayloadRejectAfter = -1, PayloadFailureIndex = 0;
static thread_local unsigned PayloadAllocationFailures = 0;
static thread_local const void* WatchedPayloadStorage = nullptr;
static thread_local const tye::BudgetLedger* PayloadStorageLedger = nullptr;
static thread_local std::uint64_t PayloadStorageReservation = 0;
static thread_local bool PayloadStorageFreed = false, PayloadRefundAfterFree = false, PayloadOwnerAtFree = false;
static thread_local std::weak_ptr<const void> PayloadValueOwner;
static thread_local unsigned PayloadRefunds = 0;
struct ReloadBaseAllocation { const void* Address=nullptr; bool Freed=false; };
static thread_local std::array<ReloadBaseAllocation,16> ReloadBaseAllocations{};
static thread_local bool WatchReloadBase=false, ReloadBaseRefundAfterFree=false;
static thread_local const tye::BudgetLedger* ReloadBaseLedger=nullptr;
static thread_local std::uint64_t ReloadBaseReservation=0;
static thread_local unsigned ReloadBaseRefunds=0;
void FreePayloadAllocation(void* pointer) noexcept {
    if (TracePayloadStorage) for (auto& entry : PayloadAllocations)
        if (entry.Address == pointer) entry = {};
    const bool watched = pointer && pointer == WatchedPayloadStorage;
    if (watched) PayloadOwnerAtFree = !PayloadValueOwner.expired();
    std::free(pointer);
    if (WatchReloadBase) for (auto& allocation : ReloadBaseAllocations)
        if (allocation.Address==pointer) allocation.Freed=true;
    if (watched) { PayloadStorageFreed = true; WatchedPayloadStorage = nullptr; }
}
void* operator new(std::size_t bytes) {
    if (PayloadRejectAfter == 0) {
        PayloadRejectAfter = -1; ++PayloadAllocationFailures; throw std::bad_alloc{};
    }
    if (PayloadRejectAfter > 0) --PayloadRejectAfter;
    if (auto* pointer = std::malloc(bytes ? bytes : 1)) {
        if (TracePayloadStorage) {
            bool found = false;
            for (auto& entry : PayloadAllocations) if (!entry.Address) {
                entry = {pointer, bytes}; found = true; break;
            }
            if (!found) PayloadTraceOverflow = true;
        }
        return pointer;
    }
    throw std::bad_alloc{};
}
void* operator new[](std::size_t bytes) { return ::operator new(bytes); }
void operator delete(void* pointer) noexcept { FreePayloadAllocation(pointer); }
void operator delete[](void* pointer) noexcept { FreePayloadAllocation(pointer); }
void operator delete(void* pointer, std::size_t) noexcept { FreePayloadAllocation(pointer); }
void operator delete[](void* pointer, std::size_t) noexcept { FreePayloadAllocation(pointer); }

namespace {

using tye::fake_data::Animation;
using tye::fake_data::Mesh;

inline constexpr auto MeshStableTypeId = tye::StableTypeIdOf<Mesh>();

// Value-oriented schema assertions explicitly acquire, copy in the local
// native owner, then release the independently loaded instance.
template <typename T>
tye::Result<T> LoadLocalCopy(tye::ResourceManager& resources, tye::ResourceAddress address) {
    auto handle = resources.Load<T>(std::move(address));
    if (!handle) return tye::Result<T>::Failure(handle.GetError());
    auto value = resources.Copy(handle.Value());
    auto released = resources.Release(handle.Value());
    if (!released) return tye::Result<T>::Failure(released.GetError());
    return value;
}

struct ReloadResourceProbe final {
    static constexpr const char* TyeStableTypeName =
        "test.resource.reload_identity";
};

struct RegistryBarrier final {
    std::latch Locked{1};
    std::latch Release{1};
};

RegistryBarrier* ActiveRegistryBarrier = nullptr;

void BlockLockedResourceRegistry(
    tye::resource_manager_test::RegistryPhase phase) noexcept {
    if (phase !=
            tye::resource_manager_test::RegistryPhase::ReleaseLocked ||
        ActiveRegistryBarrier == nullptr) {
        return;
    }
    ActiveRegistryBarrier->Locked.count_down();
    ActiveRegistryBarrier->Release.wait();
}

class ScopedRegistryBarrier final {
public:
    ScopedRegistryBarrier() {
        ActiveRegistryBarrier = &_barrier;
        tye::resource_manager_test::SetRegistryHook(
            &BlockLockedResourceRegistry);
    }

    ~ScopedRegistryBarrier() {
        Release();
        tye::resource_manager_test::SetRegistryHook(nullptr);
        ActiveRegistryBarrier = nullptr;
    }

    void WaitUntilLocked() { _barrier.Locked.wait(); }
    void Release() {
        if (_released) return;
        _barrier.Release.count_down();
        _released = true;
    }

private:
    RegistryBarrier _barrier;
    bool _released = false;
};

struct ResourceHostCallBarrier final {
    std::latch Claimed{1};
    std::latch Release{1};
};

ResourceHostCallBarrier* ActiveResourceHostCallBarrier = nullptr;
tye::resource_manager_test::RegistryPhase ActiveResourceHostCallPhase =
    tye::resource_manager_test::RegistryPhase::ResourceHostClaimed;

void BlockClaimedResourceHostCall(
    tye::resource_manager_test::RegistryPhase phase) noexcept {
    if (phase != ActiveResourceHostCallPhase ||
        ActiveResourceHostCallBarrier == nullptr) {
        return;
    }
    ActiveResourceHostCallBarrier->Claimed.count_down();
    ActiveResourceHostCallBarrier->Release.wait();
}

class ScopedResourceHostCallBarrier final {
public:
    explicit ScopedResourceHostCallBarrier(
        tye::resource_manager_test::RegistryPhase phase =
            tye::resource_manager_test::RegistryPhase::ResourceHostClaimed) {
        ActiveResourceHostCallPhase = phase;
        ActiveResourceHostCallBarrier = &_barrier;
        tye::resource_manager_test::SetRegistryHook(
            &BlockClaimedResourceHostCall);
    }

    ~ScopedResourceHostCallBarrier() {
        Release();
        tye::resource_manager_test::SetRegistryHook(nullptr);
        ActiveResourceHostCallBarrier = nullptr;
    }

    void WaitUntilClaimed() { _barrier.Claimed.wait(); }
    void Release() noexcept {
        if (_released) return;
        _barrier.Release.count_down();
        _released = true;
    }

private:
    ResourceHostCallBarrier _barrier;
    bool _released = false;
};

std::atomic<std::size_t>* ActiveProviderClaimCount = nullptr;

void CountProviderClaims(
    tye::resource_manager_test::RegistryPhase phase) noexcept {
    if (phase == tye::resource_manager_test::RegistryPhase::ProviderClaimed &&
        ActiveProviderClaimCount != nullptr) {
        ActiveProviderClaimCount->fetch_add(1, std::memory_order_acq_rel);
    }
}

struct PayloadLeaseBarrier final {
    std::latch Inserted{1};
    std::latch Release{1};
};

PayloadLeaseBarrier* ActivePayloadLeaseBarrier = nullptr;

void BlockInsertedPayloadLease(
    tye::resource_manager_test::PayloadLeasePhase phase) noexcept {
    if (phase != tye::resource_manager_test::PayloadLeasePhase::
                     LeaseInsertedBeforeArm ||
        ActivePayloadLeaseBarrier == nullptr) {
        return;
    }
    ActivePayloadLeaseBarrier->Inserted.count_down();
    ActivePayloadLeaseBarrier->Release.wait();
}

class ScopedPayloadLeaseBarrier final {
public:
    ScopedPayloadLeaseBarrier() {
        ActivePayloadLeaseBarrier = &_barrier;
        tye::resource_manager_test::SetPayloadLeaseHook(
            &BlockInsertedPayloadLease);
    }

    ~ScopedPayloadLeaseBarrier() {
        Release();
        tye::resource_manager_test::SetPayloadLeaseHook(nullptr);
        ActivePayloadLeaseBarrier = nullptr;
    }

    void WaitUntilInserted() { _barrier.Inserted.wait(); }
    void Release() {
        if (_released) return;
        _barrier.Release.count_down();
        _released = true;
    }

private:
    PayloadLeaseBarrier _barrier;
    bool _released = false;
};

struct TestContext final {
    int Failures = 0;

    void Check(bool condition, std::string_view message) {
        if (!condition) {
            ++Failures;
            std::cerr << "FAIL: " << message << '\n';
        }
    }
};

tye::ResourceMemorySnapshot CompleteMemorySnapshot(TestContext& test, tye::ResourceManager& resources) {
    // Exact accounting assertions require the advisory snapshot to have
    // acquired its locks. A maintenance rename may temporarily own the
    // pipeline; incomplete counters are explicitly not zero-byte evidence.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    auto snapshot = resources.MemorySnapshot();
    while ((!snapshot.ManagedComplete || !snapshot.PreparedComplete) &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        snapshot = resources.MemorySnapshot();
    }
    test.Check(snapshot.ManagedComplete && snapshot.PreparedComplete,
               "exact accounting must obtain a complete advisory Resource snapshot within its deadline");
    return snapshot;
}

class ScopedDirectory final {
public:
    explicit ScopedDirectory(std::filesystem::path path)
        : Path(std::move(path)) {
        std::error_code error;
        std::filesystem::remove_all(Path, error);
        std::filesystem::create_directories(Path, error);
    }

    ~ScopedDirectory() {
        std::error_code error;
        std::filesystem::remove_all(Path, error);
    }

    std::filesystem::path Path;
};

struct ResourceAccessCommand final {
    tye::ResourceManager* Resources = nullptr;
    tye::Handle<Mesh> MeshHandle;
    bool Writable = false;
    std::atomic<std::size_t>* Runs = nullptr;
    std::atomic<std::size_t>* Concurrent = nullptr;
    std::atomic<std::size_t>* MaxConcurrent = nullptr;
    tye::ResourceRead<Mesh> ReadToken;
    tye::ResourceWrite<Mesh> WriteToken;

    tye::Result<void> Bind(tye::CommandBindContext& context) {
        if (Writable) {
            auto token = context.Write(*Resources, MeshHandle);
            if (!token) {
                return tye::Result<void>::Failure(token.GetError());
            }
            WriteToken = std::move(token).Value();
        } else {
            auto token = context.Read(*Resources, MeshHandle);
            if (!token) {
                return tye::Result<void>::Failure(token.GetError());
            }
            ReadToken = std::move(token).Value();
        }
        return tye::Result<void>::Success();
    }

    tye::CommandResult Run(tye::CommandRunContext& context) {
        if (Concurrent != nullptr) {
            const auto concurrent =
                Concurrent->fetch_add(1, std::memory_order_acq_rel) + 1;
            auto observed = MaxConcurrent->load(std::memory_order_relaxed);
            while (observed < concurrent &&
                   !MaxConcurrent->compare_exchange_weak(
                       observed,
                       concurrent,
                       std::memory_order_relaxed)) {
            }
        }
        if (Writable) {
            auto mesh = context.Write(WriteToken);
            if (!mesh) {
                return tye::CommandResult::Failure(
                    tye::Severity::CoreFatal, mesh.GetError());
            }
            ++mesh.Value()->UploadState.Token;
        } else {
            auto mesh = context.Read(ReadToken);
            if (!mesh) {
                return tye::CommandResult::Failure(
                    tye::Severity::CoreFatal, mesh.GetError());
            }
            static_cast<void>(mesh.Value()->Label);
        }
        if (Concurrent != nullptr) {
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            Concurrent->fetch_sub(1, std::memory_order_acq_rel);
        }
        Runs->fetch_add(1, std::memory_order_relaxed);
        return tye::CommandResult::Success();
    }
};

struct ResourceTokenOwnerCommand final {
    tye::ResourceManager* Resources = nullptr;
    tye::Handle<Mesh> MeshHandle;
    tye::ResourceRead<Mesh>* SharedToken = nullptr;

    tye::Result<void> Bind(tye::CommandBindContext& context) {
        auto token = context.Read(*Resources, MeshHandle);
        if (!token) {
            return tye::Result<void>::Failure(token.GetError());
        }
        *SharedToken = std::move(token).Value();
        return tye::Result<void>::Success();
    }

    tye::CommandResult Run(tye::CommandRunContext&) {
        return tye::CommandResult::Success();
    }
};

struct ForeignResourceTokenCommand final {
    tye::ResourceRead<Mesh>* SharedToken = nullptr;
    std::atomic<std::size_t>* Rejections = nullptr;

    void Bind(tye::CommandBindContext&) {}

    tye::CommandResult Run(tye::CommandRunContext& context) {
        auto read = context.Read(*SharedToken);
        if (!read &&
            read.GetError().Code() ==
                "scheduler.command_access_token_mismatch") {
            Rejections->fetch_add(1, std::memory_order_relaxed);
            return tye::CommandResult::Success();
        }
        return tye::CommandResult::Failure(
            tye::Severity::CoreFatal,
            "test.resource_token_not_rejected",
            "A command used a ResourceRead token owned by another command.");
    }
};

struct ResourceAddressReadCommand final {
    tye::ResourceManager* Resources = nullptr;
    std::atomic<std::size_t>* Runs = nullptr;
    tye::ResourceRead<Mesh> Token;

    tye::Result<void> Bind(tye::CommandBindContext& context) {
        auto token = context.Read<Mesh>(
            *Resources, "Scheduling/access.fbx#Body");
        if (!token) {
            return tye::Result<void>::Failure(token.GetError());
        }
        Token = std::move(token).Value();
        return tye::Result<void>::Success();
    }

    tye::CommandResult Run(tye::CommandRunContext& context) {
        auto read = context.Read(Token);
        if (!read) {
            return tye::CommandResult::Failure(
                tye::Severity::CoreFatal, read.GetError());
        }
        Runs->fetch_add(1, std::memory_order_relaxed);
        return tye::CommandResult::Success();
    }
};

struct ResourceLeaseApiBridge final {
    tye::ResourceManager* Resources = nullptr;
};

tye::abi::ResourceHostApi MakeResourceLeaseApi(
    ResourceLeaseApiBridge& bridge) {
    return tye::abi::ResourceHostApi{
        .StructSize = static_cast<std::uint32_t>(
            sizeof(tye::abi::ResourceHostApi)),
        .Context = &bridge,
        .GetRevision = [](void* context,
                          tye::TypeId type,
                          tye::abi::ResourceIdentity resource,
                          std::uint64_t* outRevision,
                          tye::abi::ModuleError*) noexcept {
            if (context == nullptr || outRevision == nullptr ||
                type != MeshStableTypeId) {
                return 0u;
            }
            const auto& value =
                *static_cast<ResourceLeaseApiBridge*>(context);
            if (value.Resources == nullptr) return 0u;
            const auto revision = value.Resources->GetRevision(
                tye::Handle<Mesh>{resource.Index, resource.Generation});
            if (!revision) return 0u;
            *outRevision = revision.Value();
            return 1u;
        },
        .Leases = bridge.Resources->PayloadLeaseHostApi(),
    };
}

struct ResourcePayloadReadCommand final {
    tye::abi::ResourceHostApi Resources{};
    tye::Handle<Mesh> MeshHandle;
    std::atomic<std::size_t>* Runs = nullptr;
    std::size_t* Vertices = nullptr;
    std::optional<tye::ResourceLease<const Mesh>>* Escaped = nullptr;
    tye::ResourceLeaseBinding<const Mesh> Binding;

    tye::Result<void> Bind(tye::CommandBindContext& context) {
        auto bound = context.Read<Mesh>(Resources, MeshHandle);
        if (!bound) {
            return tye::Result<void>::Failure(bound.GetError());
        }
        Binding = std::move(bound).Value();
        return tye::Result<void>::Success();
    }

    tye::CommandResult Run(tye::CommandRunContext& context) {
        auto borrowed = context.Read(Binding);
        if (!borrowed) {
            return tye::CommandResult::Failure(
                tye::Severity::CoreFatal, borrowed.GetError());
        }
        *Vertices = borrowed.Value()->Vertices.size();
        if (Escaped != nullptr) {
            Escaped->emplace(std::move(borrowed).Value());
        } else {
            auto released = borrowed.Value().Release();
            if (!released) {
                return tye::CommandResult::Failure(
                    tye::Severity::CoreFatal, released.GetError());
            }
        }
        Runs->fetch_add(1, std::memory_order_relaxed);
        return tye::CommandResult::Success();
    }
};

struct ResourcePayloadWriteCommand final {
    tye::abi::ResourceHostApi Resources{};
    tye::Handle<Mesh> MeshHandle;
    std::atomic<std::size_t>* Runs = nullptr;
    tye::ResourceLeaseBinding<Mesh> Binding;

    tye::Result<void> Bind(tye::CommandBindContext& context) {
        auto bound = context.Write<Mesh>(Resources, MeshHandle);
        if (!bound) {
            return tye::Result<void>::Failure(bound.GetError());
        }
        Binding = std::move(bound).Value();
        return tye::Result<void>::Success();
    }

    tye::CommandResult Run(tye::CommandRunContext& context) {
        auto borrowed = context.Write(Binding);
        if (!borrowed) {
            return tye::CommandResult::Failure(
                tye::Severity::CoreFatal, borrowed.GetError());
        }
        ++borrowed.Value()->UploadState.Token;
        Runs->fetch_add(1, std::memory_order_relaxed);
        return tye::CommandResult::Success();
    }
};

void WriteText(const std::filesystem::path& path, std::string_view text) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream.write(text.data(), static_cast<std::streamsize>(text.size()));
}

tye::ResourceImporterManifest FakeImporter(
    const std::filesystem::path& library) {
    return tye::ResourceImporterManifest{
        "tye.fake_fbx",
        "fake-fbx-build-1",
        "1.0.0",
        library,
        {".fbx"},
    };
}

tye::ResourceManagerConfig MakeConfig(
    const ScopedDirectory& directory,
    const std::filesystem::path& importer,
    const std::filesystem::path& primaryCatalog,
    const std::filesystem::path& secondaryCatalog) {
    return tye::ResourceManagerConfig{
        directory.Path / "Assets",
        directory.Path / "Engine",
        {
            tye::ResourceDataCatalogManifest{
                "tye.fake.primary_data",
                "fake-primary-data-build-1",
                primaryCatalog,
            },
            tye::ResourceDataCatalogManifest{
                "tye.fake.secondary_data",
                "fake-secondary-data-build-1",
                secondaryCatalog,
            },
        },
        {FakeImporter(importer)},
        {.Watch = false},
    };
}

std::filesystem::path UniqueTestRoot() {
    const auto ticks = std::chrono::steady_clock::now()
                           .time_since_epoch()
                           .count();
    return std::filesystem::temp_directory_path() /
           ("tye_resource_manager_tests_" + std::to_string(ticks));
}

struct PipelineReturnBarrier final {
    std::latch Returning{1};
    std::latch AllowReturn{1};
    std::latch Observing{1};
    std::latch AllowObserve{1};
};
PipelineReturnBarrier* ActiveReturnBarrier = nullptr;
void BlockPipelineReturn(tye::resource_manager_test::PipelineLifecyclePhase phase) noexcept {
    auto* barrier = ActiveReturnBarrier;
    if (barrier == nullptr) return;
    if (phase == tye::resource_manager_test::PipelineLifecyclePhase::BeforeReturn) {
        barrier->Returning.count_down();
        barrier->AllowReturn.wait();
    } else {
        barrier->Observing.count_down();
        barrier->AllowObserve.wait();
    }
}

void TestEpochReturnDoesNotWaitForShutdownObserver(TestContext& test) {
    for (int round = 0; round < 16; ++round) {
        tye::EventLog events;
        auto resources = std::make_unique<tye::ResourceManager>(events, tye::test::ExplicitResourceBudget());
        auto* borrowed = resources.get();
        // Open admission, no pending updates, ordinary Epoch path.
        for (int epoch = 0; epoch < 4; ++epoch) {
            const auto empty = borrowed->TryCommitResourceUpdatesAtEpochBoundary();
            test.Check(empty.ErrorCode == 0, "open empty Epoch unexpectedly failed");
        }
        PipelineReturnBarrier barrier;
        ActiveReturnBarrier = &barrier;
        tye::resource_manager_test::SetPipelineLifecycleHook(&BlockPipelineReturn);
        std::atomic<bool> returned{false};
        std::atomic<bool> retired{false};
        // Deliberately NO pending update: even this hot path used to take the
        // observer mutex from ~Activity on every Epoch.
        std::thread epoch([&] {
            static_cast<void>(borrowed->TryCommitResourceUpdatesAtEpochBoundary());
            returned.store(true, std::memory_order_release);
        });
        barrier.Returning.wait();
        std::thread shutdown([&] {
            auto result = resources->PrepareHostShutdown(std::chrono::steady_clock::now() + std::chrono::seconds(2));
            retired.store(result.IsSuccess(), std::memory_order_release);
            if (result) resources.reset(); // race last atomic return with destruction
        });
        barrier.Observing.wait();
        barrier.AllowReturn.count_down();
        bool returnedWhileObserverBlocked = true;
        if (round % 2 == 0) {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
            while (!returned.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < deadline)
                std::this_thread::yield();
            returnedWhileObserverBlocked = returned.load(std::memory_order_acquire);
        }
        // Odd rounds release both sides together, racing the last owner access
        // against the trusted Host observation and immediate manager destruction.
        barrier.AllowObserve.count_down();
        epoch.join(); shutdown.join();
        tye::resource_manager_test::SetPipelineLifecycleHook(nullptr);
        ActiveReturnBarrier = nullptr;
        test.Check(returnedWhileObserverBlocked && retired.load(),
                   "empty Epoch return waited for shutdown observer or falsely blocked retirement");
    }
}

RegistryBarrier* ActivePipelineBarrier = nullptr;
void BlockPipelineService() noexcept {
    if (ActivePipelineBarrier == nullptr) return;
    ActivePipelineBarrier->Locked.count_down();
    ActivePipelineBarrier->Release.wait();
}

void TestMaintenanceShutdownRegistration(
    TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    ScopedDirectory directory(UniqueTestRoot());
    tye::EventLog events;
    tye::ResourceManager resources(events, tye::test::ExplicitResourceBudget());
    RegistryBarrier barrier;
    ActivePipelineBarrier = &barrier;
    tye::resource_manager_test::SetPipelineServiceHook(&BlockPipelineService);
    auto configured = resources.Configure(MakeConfig(directory, importer, primary, secondary));
    if (configured) {
        barrier.Locked.wait();
        auto blocked = resources.PrepareHostShutdown(std::chrono::steady_clock::now() + std::chrono::milliseconds(20));
        test.Check(!blocked && blocked.GetError().Code() == "resource.host_shutdown_blocked",
                   "maintenance registration was omitted from shutdown");
    }
    barrier.Release.count_down();
    auto retired = resources.PrepareHostShutdown(std::chrono::steady_clock::now() + std::chrono::seconds(1));
    tye::resource_manager_test::SetPipelineServiceHook(nullptr);
    ActivePipelineBarrier = nullptr;
    test.Check(configured && retired, "maintenance did not drain after Host service return");
}

void TestBlockedPublicationKeepsMaintenanceOwned(
    TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    for (const bool removeSubresource : {false, true}) {
        ScopedDirectory directory(UniqueTestRoot());
        WriteText(directory.Path / "Assets/blocked.fbx", "4\n");
        WriteText(directory.Path / "Assets/queued.fbx", "2\n");
        tye::EventLog events;
        tye::ResourceManager resources(events, tye::test::ExplicitResourceBudget());
        RegistryBarrier barrier;
        ActivePipelineBarrier = &barrier;
        tye::resource_manager_test::SetPipelineServiceHook(&BlockPipelineService);
        auto config = MakeConfig(directory, importer, primary, secondary);
        config.Updates.MaxCacheMaintenanceOperations = 1;
        config.Updates.MaxCacheMaintenanceRetries = 0;
        const auto configured = resources.Configure(std::move(config));
        test.Check(configured.IsSuccess(), "blocked maintenance fixture configures");
        if (configured) {
            barrier.Locked.wait();
            auto mesh = resources.LoadManaged<Mesh>("blocked.fbx#Body");
            auto animation = resources.LoadManaged<Animation>("blocked.fbx#Idle");
            auto queued = resources.LoadManaged<Mesh>("queued.fbx#Body");
            test.Check(mesh && animation && queued, "blocked maintenance fixtures load");
            if (mesh && animation && queued) {
                auto meshProof = resources.CaptureLayoutProof(mesh.Value());
                auto animationProof = resources.CaptureLayoutProof(animation.Value());
                test.Check(meshProof && animationProof, "blocked maintenance captures both layout proofs");
                if (meshProof && animationProof) {
                    const auto layoutAvailable = [&](const tye::ResourceLayoutProofSnapshot& proof) {
                        auto* state = const_cast<tye::detail::ResourceLayoutProofState*>(proof.Lifetime.get());
                        const auto revision = tye::MakeResourceLayoutRevision(proof.Identity);
                        const bool admitted = state->TryClaim(revision);
                        if (admitted) state->ReleaseClaim();
                        return admitted && resources.ValidateLayoutUntyped(
                            proof.Identity.StableType, proof.Identity.Handle, revision);
                    };
                    // Removing the whole source first claims Mesh, then meets
                    // the claimed Animation. Removing only Body blocks Mesh.
                    auto* blocker = const_cast<tye::detail::ResourceLayoutProofState*>(
                        (removeSubresource ? meshProof : animationProof).Value().Lifetime.get());
                    const auto blockerRevision = blocker->Revision.load(std::memory_order_acquire);
                    const bool claimed = blocker->TryClaim(blockerRevision);
                    test.Check(claimed, "blocked maintenance claims a current layout");
                    if (removeSubresource) WriteText(directory.Path / "Assets/blocked.fbx", "4\nOMIT_BODY\n");
                    else std::filesystem::remove(directory.Path / "Assets/blocked.fbx");
                    auto prepared = resources.PrepareResourceUpdates();
                    test.Check(prepared && prepared.Value().Prepared == 1, "blocked maintenance prepares one candidate");
                    for (int attempt = 0; attempt != 3; ++attempt) {
                        const auto blocked = resources.TryCommitResourceUpdatesAtEpochBoundary();
                        test.Check(blocked.BusySources == 1 && blocked.RetryableSources == 0 &&
                                       blocked.ErrorCode == tye::MakeTypeId("resource.layout_publication_busy") &&
                                       blocked.CommittedSources == 0 && blocked.RemovedSources == 0,
                                   "layout-blocked retries must not consume the maintenance queue");
                        test.Check(layoutAvailable(meshProof.Value()) && layoutAvailable(animationProof.Value()),
                                   "layout-blocked publication restores every earlier layout claim");
                    }

                    // Occupy the only maintenance slot with an unrelated,
                    // successfully published source. A failed admission below
                    // must also restore the complete invalidation set.
                    WriteText(directory.Path / "Assets/queued.fbx", "3\n");
                    auto queuePrepared = resources.PrepareResourceUpdates();
                    const auto queueCommit = resources.TryCommitResourceUpdatesAtEpochBoundary();
                    test.Check(queuePrepared && queueCommit.CommittedSources == 1 && queueCommit.BusySources == 1,
                               "blocked candidate leaves queue capacity for a successful source");
                    resources.RetireCommittedResourceUpdates();
                    if (claimed) blocker->ReleaseClaim();
                    const auto full = resources.TryCommitResourceUpdatesAtEpochBoundary();
                    test.Check(full.RetryableSources == 1 && full.CommittedSources == 0 && full.RemovedSources == 0 &&
                                   full.ErrorCode == tye::MakeTypeId("resource.cache_maintenance_budget_exhausted"),
                               "full maintenance queue defers publication without consuming its operation");
                    for (const auto* proof : {&meshProof.Value(), &animationProof.Value()}) {
                        test.Check(layoutAvailable(*proof),
                                   "maintenance backpressure restores all layout proofs");
                    }
                    const auto cache = tye::service::ResourceCachePath(directory.Path / "Engine", "blocked.fbx");
                    auto oldCache = tye::service::ReadResourcePackage(cache);
                    test.Check(oldCache && std::any_of(oldCache.Value().Entries.begin(), oldCache.Value().Entries.end(),
                                   [](const auto& entry) { return entry.Name == "Body"; }),
                               "deferred publication preserves the previous complete disk cache");
                    barrier.Release.count_down();
                    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
                    bool published = false;
                    bool cacheUpdated = false;
                    do {
                        if (!published) {
                            const auto committed = resources.TryCommitResourceUpdatesAtEpochBoundary();
                            published = (removeSubresource ? committed.CommittedSources : committed.RemovedSources) == 1;
                        }
                        if (published) {
                            if (!removeSubresource) cacheUpdated = !std::filesystem::exists(cache);
                            else {
                                auto package = tye::service::ReadResourcePackage(cache);
                                cacheUpdated = package && std::none_of(package.Value().Entries.begin(), package.Value().Entries.end(),
                                    [](const auto& entry) { return entry.Name == "Body"; });
                            }
                        }
                        if (!cacheUpdated) std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    } while (!cacheUpdated && std::chrono::steady_clock::now() < deadline);
                    test.Check(published && cacheUpdated && !resources.IsActive(mesh.Value()) &&
                                   resources.PendingResourceUpdateCount() == 0 &&
                                   resources.CountActive() == (removeSubresource ? 2u : 1u),
                               "deferred publication and its original cache operation recover together");
                    resources.RetireCommittedResourceUpdates();
                } else barrier.Release.count_down();
            } else barrier.Release.count_down();
        } else barrier.Release.count_down();
        // The worker has returned from the one-shot startup barrier before
        // removing its hook. Shutdown also drains any queued maintenance.
        const auto stopped = resources.PrepareHostShutdown(std::chrono::steady_clock::now() + std::chrono::seconds(2));
        tye::resource_manager_test::SetPipelineServiceHook(nullptr);
        ActivePipelineBarrier = nullptr;
        test.Check(stopped && events.Count("resource.cache_maintenance_failed") == 0 &&
                       events.Count("resource.cache_maintenance_dropped") == 0,
                   "retries must not create moved-from or duplicate cache operations");
    }
}

struct CacheRetryBarrier final {
    std::binary_semaphore Failed{0};
    std::binary_semaphore Continue{0};
    std::binary_semaphore Retried{0};
    std::atomic<unsigned> Failures{0};
    std::atomic<bool> TimedOut{false};
    std::atomic<bool> RetryObserved{false};
};

CacheRetryBarrier* ActiveCacheRetryBarrier = nullptr;
void ObserveCacheRetry(tye::resource_manager_test::PipelineLifecyclePhase phase) noexcept {
    auto* barrier = ActiveCacheRetryBarrier;
    if (barrier == nullptr) return;
    using Phase = tye::resource_manager_test::PipelineLifecyclePhase;
    if (phase == Phase::CacheMaintenanceFailed && barrier->Failures.fetch_add(1) == 0) {
        barrier->Failed.release();
        if (!barrier->Continue.try_acquire_for(std::chrono::seconds(5))) barrier->TimedOut.store(true);
    }
    if (phase == Phase::CacheMaintenanceRetryFinished && !barrier->RetryObserved.exchange(true))
        barrier->Retried.release();
}

void TestCacheRetryCannotOverwriteNewerSource(
    TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    // Old Promote -> new Promote; old Promote -> new Remove;
    // old Remove -> a new direct cache write after source recreation;
    // unchanged source -> the original operation must still retry successfully.
    for (int scenario = 0; scenario != 4; ++scenario) {
        ScopedDirectory directory(UniqueTestRoot());
        const auto source = directory.Path / "Assets/retry.fbx";
        WriteText(source, "2\n");
        auto config = MakeConfig(directory, importer, primary, secondary);
        const auto cache = tye::service::ResourceCachePath(config.CacheRoot, "retry.fbx");
        const auto backup = directory.Path / "previous.tyeasset";
        auto budget = tye::BudgetLedger::Create(tye::BudgetLedgerConfig::Defaults());
        if (!budget) { test.Check(false, "cache retry budget"); return; }
        auto eventOwner = std::make_unique<tye::EventLog>();
        auto& events = *eventOwner;
        CacheRetryBarrier barrier;
        ActiveCacheRetryBarrier = &barrier;
        tye::resource_manager_test::SetPipelineLifecycleHook(&ObserveCacheRetry);
        {
            tye::ResourceManager resources(events, config, budget.Value().get(), tye::test::LocalResourceCodecs());
            auto mesh = resources.LoadManaged<Mesh>("retry.fbx#Body");
            test.Check(mesh.IsSuccess(), "cache retry loads the original managed instance");
            bool firstFailed = false;
            std::filesystem::path oldCandidate;
            const auto publish = [&](bool removed) {
                auto prepared = resources.PrepareResourceUpdates();
                if (!prepared || prepared.Value().Prepared != 1) return false;
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
                do {
                    const auto committed = resources.TryCommitResourceUpdatesAtEpochBoundary();
                    if ((removed ? committed.RemovedSources : committed.CommittedSources) == 1) {
                        resources.RetireCommittedResourceUpdates();
                        return true;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                } while (std::chrono::steady_clock::now() < deadline);
                return false;
            };
            const bool staged = mesh && [&] {
                // A real, private filesystem error: rename/remove cannot
                // replace a nonempty directory. No shared fixture is changed.
                std::filesystem::rename(cache, backup);
                std::filesystem::create_directory(cache);
                WriteText(cache / "blocker", "temporary cache target conflict\n");
                if (scenario == 2) std::filesystem::remove(source);
                else WriteText(source, "4\n");
                if (!publish(scenario == 2)) return false;
                firstFailed = barrier.Failed.try_acquire_for(std::chrono::seconds(2));
                if (!firstFailed) return false;
                if (scenario != 2) {
                    for (const auto& file : std::filesystem::directory_iterator(cache.parent_path()))
                        if (file.path().filename().string().starts_with("retry.fbx.tyeasset.candidate."))
                            oldCandidate = file.path();
                    if (oldCandidate.empty()) return false;
                }
                std::filesystem::remove(cache / "blocker");
                std::filesystem::remove(cache);
                std::filesystem::rename(backup, cache);
                if (scenario == 3) {
                    auto current = resources.Read(mesh.Value());
                    return current && current.Value()->Vertices.size() == 4;
                }
                if (scenario == 1) {
                    std::filesystem::remove(source);
                    return publish(true) && resources.CountActive() == 0;
                }
                WriteText(source, "9\n");
                if (scenario == 2) {
                    mesh = resources.LoadManaged<Mesh>("retry.fbx#Body");
                    if (!mesh) return false;
                } else if (!publish(false)) return false;
                auto current = resources.Read(mesh.Value());
                return current && current.Value()->Vertices.size() == 9;
            }();
            test.Check(staged && firstFailed && !barrier.TimedOut.load(),
                       "cache recovery setup completes while the failed old operation is held");
            barrier.Continue.release();
            const bool retried = firstFailed && barrier.Retried.try_acquire_for(std::chrono::seconds(2));
            test.Check(retried, "observe actual completion of the late cache retry before shutdown");
            bool cacheCurrent = false;
            const auto hash = tye::service::Sha256File(source);
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            do {
                if (scenario == 1) cacheCurrent = !std::filesystem::exists(cache);
                else {
                    auto package = tye::service::ReadResourcePackage(cache);
                    cacheCurrent = package && hash && package.Value().SourceHash == hash.Value();
                }
                if (!cacheCurrent) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            } while (!cacheCurrent && std::chrono::steady_clock::now() < deadline);
            test.Check(cacheCurrent, "late old cache retry must preserve the latest source cache or deletion");
            test.Check(oldCandidate.empty() || !std::filesystem::exists(oldCandidate),
                       "discarding an obsolete promotion must clean only its own candidate file");
            if (scenario != 1 && mesh) {
                {
                    auto current = resources.Read(mesh.Value());
                    test.Check(current && current.Value()->Vertices.size() == (scenario == 3 ? 4u : 9u),
                               "cache retry must preserve the already published managed value");
                }
                test.Check(resources.Release(mesh.Value()).IsSuccess(), "release the final cache retry instance");
            }
            test.Check(resources.CountActive() == 0 && resources.PendingResourceUpdateCount() == 0,
                       "cache retry leaves no runtime instance or source candidate");
            const auto stopped = resources.PrepareHostShutdown(std::chrono::steady_clock::now() + std::chrono::seconds(2));
            test.Check(stopped && barrier.Failures.load() == 1 && !barrier.TimedOut.load() &&
                           events.Count("resource.cache_maintenance_failed") == 0 &&
                           events.Count("resource.cache_maintenance_dropped") == 0,
                       "one temporary I/O failure must drain without duplicate work or exhausted retries");
        }
        tye::resource_manager_test::SetPipelineLifecycleHook(nullptr);
        ActiveCacheRetryBarrier = nullptr;
        test.Check(budget.Value()->Snapshot().Subsystems[
                       tye::BudgetSubsystemIndex(tye::BudgetSubsystem::Resource)].ChargedBytes == 0,
                   "cache retry must return all Resource charges at Manager shutdown");
    }
}

void TestDroppedMaintenanceRetryReportsActualRecovery(
    TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    ScopedDirectory directory(UniqueTestRoot());
    WriteText(directory.Path / "Assets/deleted.fbx", "2\n");
    WriteText(directory.Path / "Assets/queued.fbx", "2\n");
    auto config = MakeConfig(directory, importer, primary, secondary);
    config.Updates.Watch = false;
    config.Updates.MaxCacheMaintenanceOperations = 1;
    const auto cache = tye::service::ResourceCachePath(config.CacheRoot, "deleted.fbx");
    const auto backup = directory.Path / "previous.tyeasset";
    tye::EventLog events;
    CacheRetryBarrier barrier;
    ActiveCacheRetryBarrier = &barrier;
    tye::resource_manager_test::SetPipelineLifecycleHook(&ObserveCacheRetry);
    std::string originalFailure;
    {
        tye::ResourceManager resources(events, config, tye::test::ExplicitResourceBudget(), tye::test::LocalResourceCodecs());
        auto deleted = resources.LoadManaged<Mesh>("deleted.fbx#Body");
        auto queued = resources.LoadManaged<Mesh>("queued.fbx#Body");
        test.Check(deleted && queued, "dropped retry loads both actual sources");
        const bool staged = deleted && queued && [&] {
            std::filesystem::rename(cache, backup);
            std::filesystem::create_directory(cache);
            WriteText(cache / "blocker", "nonempty target prevents removal\n");
            std::error_code error;
            std::filesystem::remove(cache, error);
            if (!error) return false;
            originalFailure = error.message();
            std::filesystem::remove(directory.Path / "Assets/deleted.fbx");
            const auto publish = [&] {
                auto prepared = resources.PrepareResourceUpdates();
                if (!prepared || prepared.Value().Prepared != 1) return false;
                const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
                do {
                    const auto committed = resources.TryCommitResourceUpdatesAtEpochBoundary();
                    if (committed.RemovedSources + committed.CommittedSources == 1) {
                        resources.RetireCommittedResourceUpdates();
                        return true;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                } while (std::chrono::steady_clock::now() < until);
                return false;
            };
            if (!publish() || !barrier.Failed.try_acquire_for(std::chrono::seconds(2))) return false;
            // The worker owns the failed, popped Remove. Fill its sole ring
            // slot with another source while its original barrier is held.
            WriteText(directory.Path / "Assets/queued.fbx", "4\n");
            if (!publish()) return false;
            std::filesystem::remove(cache / "blocker");
            std::filesystem::remove(cache);
            std::filesystem::rename(backup, cache);
            return true;
        }();
        barrier.Continue.release();
        test.Check(staged && !barrier.TimedOut.load(), "real popped retry and full ring are staged without timeout");
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (events.Count("resource.cache_maintenance_dropped") == 0 && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        bool truthful = false;
        for (const auto& event : events.Snapshot()) if (event.Code == "resource.cache_maintenance_dropped") {
            const auto message = event.Message.View();
            truthful = message.find(originalFailure) != std::string_view::npos &&
                message.find("retried on startup") == std::string_view::npos;
            std::cout << "dropped maintenance cause=" << originalFailure << " message=" << message << '\n';
        }
        test.Check(truthful, "dropped maintenance retry must retain its I/O cause without promising startup replay");
        auto current = resources.Read(queued.Value());
        test.Check(events.Count("resource.cache_maintenance_dropped") == 1 &&
                       !resources.IsActive(deleted.Value()) && current && current.Value()->Vertices.size() == 4 &&
                       std::filesystem::is_regular_file(cache),
                   "dropped Remove leaves a cache file while authoritative memory and the other source remain valid");
    }
    tye::resource_manager_test::SetPipelineLifecycleHook(nullptr);
    ActiveCacheRetryBarrier = nullptr;
    {
        // Startup orphan hygiene only owns candidate filenames. A normal
        // published file is validated against its source on a later Load;
        // startup has no retained Remove to replay for this deleted source.
        tye::ResourceManager restarted(events, config, tye::test::ExplicitResourceBudget(), tye::test::LocalResourceCodecs());
        auto absent = restarted.LoadManaged<Mesh>("deleted.fbx#Body");
        test.Check(!absent && std::filesystem::is_regular_file(cache),
                   "restart must reject the missing source without pretending to replay its dropped Remove");
    }
}

struct CandidateAttemptBarrier final {
    std::binary_semaphore Prepared{0};
    std::binary_semaphore Continue{0};
    std::binary_semaphore Cleaned{0};
    std::atomic<unsigned> Preparations{0};
    std::atomic<unsigned> MaintenanceCount{0};
    unsigned ExpectedMaintenance = 1;
    std::atomic<bool> TimedOut{false};
    std::atomic<unsigned> RejectedAllocations{0};
};
CandidateAttemptBarrier* ActiveCandidateAttemptBarrier = nullptr;
thread_local bool RejectCandidateRetention = false;

void HoldFirstCandidateAttempt() noexcept {
    auto* barrier = ActiveCandidateAttemptBarrier;
    if (!barrier || barrier->Preparations.fetch_add(1) != 0) return;
    barrier->Prepared.release();
    if (!barrier->Continue.try_acquire_for(std::chrono::seconds(5))) barrier->TimedOut = true;
}

bool RejectCandidateOwnerAllocation() noexcept {
    if (!RejectCandidateRetention) return false;
    RejectCandidateRetention = false;
    ActiveCandidateAttemptBarrier->RejectedAllocations.fetch_add(1);
    return true;
}

void ObserveCandidateAttemptCleanup(tye::resource_manager_test::PipelineLifecyclePhase phase) noexcept {
    auto* barrier = ActiveCandidateAttemptBarrier;
    if (barrier && phase == tye::resource_manager_test::PipelineLifecyclePhase::CacheMaintenanceFinished &&
        barrier->MaintenanceCount.fetch_add(1) + 1 == barrier->ExpectedMaintenance) barrier->Cleaned.release();
}

void TestOverlappingCandidateFileOwnership(
    TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    for (unsigned scenario = 0; scenario != 3; ++scenario) {
        const bool rejectLateOwner = scenario != 0;
        const bool publishPeerFirst = scenario == 2;
        ScopedDirectory directory(UniqueTestRoot());
        const auto source = directory.Path / "Assets/attempt.fbx";
        WriteText(source, "2\n");
        auto config = MakeConfig(directory, importer, primary, secondary);
        const auto cache = tye::service::ResourceCachePath(config.CacheRoot, "attempt.fbx");
        auto budget = tye::BudgetLedger::Create(tye::BudgetLedgerConfig::Defaults());
        if (!budget) { test.Check(false, "candidate attempt budget"); return; }
        auto events = std::make_unique<tye::EventLog>();
        {
            tye::ResourceManager resources(*events, config, budget.Value().get(), tye::test::LocalResourceCodecs());
            auto managed = resources.LoadManaged<Mesh>("attempt.fbx#Body");
            test.Check(managed.IsSuccess(), "candidate attempt loads the original managed value");
            if (!managed) continue;
            WriteText(source, "4\n");
            CandidateAttemptBarrier barrier;
            barrier.ExpectedMaintenance = publishPeerFirst ? 2 : 1;
            ActiveCandidateAttemptBarrier = &barrier;
            tye::resource_manager_test::SetReplacementVersionHook(&HoldFirstCandidateAttempt);
            tye::resource_manager_test::SetCandidateRetentionFailureHook(&RejectCandidateOwnerAllocation);
            tye::resource_manager_test::SetPipelineLifecycleHook(&ObserveCandidateAttemptCleanup);
            std::optional<tye::Result<tye::ResourcePrepareReport>> delayed;
            std::thread first([&] {
                RejectCandidateRetention = rejectLateOwner;
                delayed.emplace(resources.PrepareResourceUpdates());
                RejectCandidateRetention = false;
            });
            const bool prepared = barrier.Prepared.try_acquire_for(std::chrono::seconds(2));
            std::optional<tye::Result<tye::Handle<Mesh>>> independent;
            const auto candidateFiles = [&] {
                std::vector<std::filesystem::path> paths;
                for (const auto& entry : std::filesystem::directory_iterator(cache.parent_path()))
                    if (entry.path().filename().string().starts_with("attempt.fbx.tyeasset.candidate."))
                        paths.push_back(entry.path());
                return paths;
            };
            if (prepared) independent.emplace(resources.Load<Mesh>("attempt.fbx#Body"));
            const auto earlierFiles = candidateFiles();
            test.Check(prepared && independent && *independent && earlierFiles.size() == 1 &&
                           resources.PendingResourceUpdateCount() == 1,
                       "an ordinary same-hash load installs a candidate while the first attempt is off-lock");
            const auto publish = [&] {
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
                bool committed = false;
                do {
                    const auto publication = resources.TryCommitResourceUpdatesAtEpochBoundary();
                    committed = publication.CommittedSources == 1;
                    if (!committed) std::this_thread::sleep_for(std::chrono::milliseconds(1));
                } while (!committed && std::chrono::steady_clock::now() < deadline);
                resources.RetireCommittedResourceUpdates();
                return committed;
            };
            const bool peerCommitted = publishPeerFirst && publish();
            if (publishPeerFirst)
                test.Check(peerCommitted, "the peer candidate publishes before the delayed admission returns");
            barrier.Continue.release();
            first.join();
            const bool cleaned = barrier.Cleaned.try_acquire_for(std::chrono::seconds(2));
            test.Check(cleaned && !barrier.TimedOut && barrier.Preparations == 2,
                       "overlapping attempts finish their actual predecessor or failed-file cleanup before shutdown");
            const auto retainedFiles = candidateFiles();
            test.Check(earlierFiles.size() == 1 && (publishPeerFirst ? retainedFiles.empty() :
                           retainedFiles.size() == 1 &&
                           (rejectLateOwner ? retainedFiles[0] == earlierFiles[0] : retainedFiles[0] != earlierFiles[0])),
                       "each attempt owns a distinct file: failure preserves the earlier owner; replacement cleans its predecessor");
            const auto afterAttempt = resources.InspectAsset("attempt.fbx");
            test.Check(afterAttempt && !afterAttempt.Value().LastErrorCode &&
                           afterAttempt.Value().State == (publishPeerFirst ? tye::AssetState::Current : tye::AssetState::Pending),
                       "a late attempt failure must not replace a usable peer candidate or publication with ImportFailed");
            if (rejectLateOwner) {
                test.Check(delayed && *delayed && delayed->Value().Prepared == 0 &&
                               delayed->Value().Failed == 1 &&
                               delayed->Value().Issues.size() == 1 &&
                               delayed->Value().Issues[0].Code == "resource.pending_allocation_failed" &&
                               barrier.RejectedAllocations == 1,
                           "late candidate allocation failure keeps the installed owner and reports the original error");
            } else {
                test.Check(delayed && *delayed && delayed->Value().Prepared == 1 &&
                               delayed->Value().Superseded == 1 && barrier.RejectedAllocations == 0,
                           "successful late admission replaces exactly one pending owner");
            }
            tye::resource_manager_test::SetReplacementVersionHook(nullptr);
            tye::resource_manager_test::SetCandidateRetentionFailureHook(nullptr);
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            const bool committed = peerCommitted || publish();
            const auto hash = tye::service::Sha256File(source);
            bool diskCurrent = false;
            do {
                auto package = tye::service::ReadResourcePackage(cache);
                diskCurrent = package && hash && package.Value().SourceHash == hash.Value();
                if (!diskCurrent) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            } while (!diskCurrent && std::chrono::steady_clock::now() < deadline);
            const auto afterPublication = resources.InspectAsset("attempt.fbx");
            test.Check(afterPublication && afterPublication.Value().State == tye::AssetState::Current &&
                           !afterPublication.Value().LastErrorCode,
                       "successful peer publication must retain a current source diagnostic after a late failure");
            {
                auto current = resources.Read(managed.Value());
                test.Check(committed && diskCurrent && current && current.Value()->Vertices.size() == 4 &&
                               resources.PendingResourceUpdateCount() == 0,
                           "the surviving candidate publishes its runtime value and real disk cache");
            }
            if (independent && *independent) static_cast<void>(resources.Release(independent->Value()));
            static_cast<void>(resources.Release(managed.Value()));
            const auto stopped = resources.PrepareHostShutdown(std::chrono::steady_clock::now() + std::chrono::seconds(2));
            tye::resource_manager_test::SetPipelineLifecycleHook(nullptr);
            ActiveCandidateAttemptBarrier = nullptr;
            test.Check(stopped && resources.CountActive() == 0 && candidateFiles().empty() &&
                           events->Count("resource.cache_maintenance_failed") == 0 &&
                           events->Count("resource.cache_maintenance_dropped") == 0,
                       "candidate ownership drains without leaked files, exhausted retries or live instances");
        }
        test.Check(budget.Value()->Snapshot().Subsystems[
                       tye::BudgetSubsystemIndex(tye::BudgetSubsystem::Resource)].ChargedBytes == 0,
                   "candidate attempt shutdown refunds every Resource owner");
    }
}

void TestGroupedImporterUseInterleaving(
    TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    for (const bool scopedPeer : {false, true}) {
        ScopedDirectory directory(UniqueTestRoot());
        WriteText(directory.Path / "Assets/group-a.fbx", "4\n");
        WriteText(directory.Path / "Assets/group-b.fbx", "4\n");
        auto config = MakeConfig(directory, importer, primary, secondary);
        config.Representations.push_back({MeshStableTypeId, tye::MakeTypeId("test.group.representation"),
            tye::MakeTypeId("test.group.recipe"), "tye.fake.primary_data"});
        tye::EventLog events;
        tye::ResourceManager resources(events, config, tye::test::ExplicitResourceBudget(), tye::test::LocalResourceCodecs());
        auto a = resources.LoadManaged<Mesh>("group-a.fbx#Body");
        auto b = resources.LoadManaged<Mesh>("group-b.fbx#Body");
        test.Check(a && b, "group interleave seeds two actual managed sources");
        if (!a || !b) continue;
        WriteText(directory.Path / "Assets/group-a.fbx", "5\n");
        WriteText(directory.Path / "Assets/group-b.fbx", "5\n");
        CandidateAttemptBarrier barrier;
        ActiveCandidateAttemptBarrier = &barrier;
        tye::resource_manager_test::SetReplacementVersionHook(&HoldFirstCandidateAttempt);
        std::optional<tye::Result<tye::ResourcePrepareReport>> grouped;
        std::thread scan([&] { grouped.emplace(resources.PrepareResourceUpdates()); });
        const bool entered = barrier.Prepared.try_acquire_for(std::chrono::seconds(2));
        const auto unloadsBeforePeer = events.Count("resource.importer_unloaded");
        std::optional<tye::Handle<Mesh>> peerHandle;
        std::shared_ptr<tye::detail::ResourceLoadRequest> peerRequest;
        bool peerSucceeded = false;
        if (entered) {
            // Created after the group snapshot, so it is a separate actual Load.
            WriteText(directory.Path / "Assets/group-peer.fbx", "6\n");
            if (scopedPeer) {
                TyeAbiResourceLoadRequestV1 request{};
                request.StructSize = sizeof(request); request.Policy = TYE_ABI_RESOURCE_LOAD_SHARED_READ_ONLY;
                request.StableType = MeshStableTypeId; request.Address = {"group-peer.fbx#Body", 19};
                auto declared = resources.DeclareScopedLoad(request);
                if (declared) { peerRequest = declared.Value(); peerSucceeded = resources.PrepareScopedLoad(peerRequest).IsSuccess(); }
            } else {
                auto loaded = resources.Load<Mesh>("group-peer.fbx#Body");
                if (loaded) { peerHandle = loaded.Value(); peerSucceeded = true; }
            }
        }
        const auto unloadsAfterPeer = events.Count("resource.importer_unloaded");
        barrier.Continue.release();
        scan.join();
        tye::resource_manager_test::SetReplacementVersionHook(nullptr);
        ActiveCandidateAttemptBarrier = nullptr;
        test.Check(entered && !barrier.TimedOut && peerSucceeded,
            "a legal same-importer direct or scoped peer enters while grouped replacement is off-lock");
        test.Check(peerSucceeded && unloadsAfterPeer == unloadsBeforePeer,
            "peer Load return must retain the importer instance still owned by the grouped preparation");
        if (grouped && *grouped) for (const auto& issue : grouped->Value().Issues)
            std::cerr << "group interleave issue: " << issue.Code << ' ' << issue.SourcePath << '\n';
        test.Check(grouped && *grouped && grouped->Value().Prepared == 2 && grouped->Value().Failed == 0,
            "both grouped sources must import through their live instance after the peer returns");
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (resources.PendingResourceUpdateCount() && std::chrono::steady_clock::now() < deadline) {
            static_cast<void>(resources.TryCommitResourceUpdatesAtEpochBoundary());
            resources.RetireCommittedResourceUpdates();
            std::this_thread::yield();
        }
        {
            auto first = resources.Read(a.Value()); auto second = resources.Read(b.Value());
            test.Check(first && second && first.Value()->Vertices.size() == 5 && second.Value()->Vertices.size() == 5,
                "group interleave publishes both original source followers without internal importer-not-loaded poisoning");
        }
        if (peerRequest) static_cast<void>(resources.ReleaseScopedLoad(peerRequest));
        if (peerHandle) static_cast<void>(resources.Release(*peerHandle));
        static_cast<void>(resources.Release(a.Value())); static_cast<void>(resources.Release(b.Value()));
        resources.PumpScopedLoads();
    }
}

void TestOldDeletionRetirementKeepsNewPreparationReservation(
    TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    ScopedDirectory directory(UniqueTestRoot());
    const auto source = directory.Path / "Assets/retirement-reservation.fbx";
    WriteText(source, "4\n");
    tye::EventLog events;
    tye::ResourceManager resources(events, MakeConfig(directory, importer, primary, secondary),
        tye::test::ExplicitResourceBudget(), tye::test::LocalResourceCodecs());
    auto old = resources.LoadManaged<Mesh>("retirement-reservation.fbx#Body");
    test.Check(old.IsSuccess(), "retirement reservation seeds one real managed source");
    if (!old) return;
    std::filesystem::remove(source);
    auto deletion = resources.PrepareResourceUpdates();
    bool removed = false;
    const auto removeDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    do {
        removed = resources.TryCommitResourceUpdatesAtEpochBoundary().RemovedSources == 1;
        if (!removed) std::this_thread::yield();
    } while (!removed && std::chrono::steady_clock::now() < removeDeadline);
    test.Check(deletion && removed && resources.CountActive() == 0,
        "source deletion publishes before its original retired owner is reclaimed");
    WriteText(source, "5\n");
    auto prepared = resources.PrepareResourceUpdates();
    test.Check(prepared && prepared.Value().Prepared == 1 && resources.PendingResourceUpdateCount() == 1,
        "restored source prepares a new candidate and reserves its empty publication slots before old retirement");
    resources.RetireCommittedResourceUpdates();
    bool committed = false;
    tye::ResourceCommitReport last;
    const auto publishDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    do {
        last = resources.TryCommitResourceUpdatesAtEpochBoundary();
        committed = last.CommittedSources == 1;
        if (!committed) std::this_thread::yield();
    } while (!committed && std::chrono::steady_clock::now() < publishDeadline);
    if (!committed) std::cerr << "new reservation after old retirement: retryable=" << last.RetryableSources
        << " error=" << last.ErrorCode << " missing-slot=" << tye::MakeTypeId("resource.active_artifact_slot_missing") << '\n';
    test.Check(committed && resources.PendingResourceUpdateCount() == 0,
        "old RemoveSource retirement must preserve the newer observation's active artifact and budget reservations");
    resources.RetireCommittedResourceUpdates();
}

struct ServiceReleaseBarrier final {
    std::binary_semaphore Entered{0};
    std::binary_semaphore Continue{0};
    std::atomic<unsigned> Calls{0};
};

void TestMaintenanceConfigurationPause(
    TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    ScopedDirectory directory(UniqueTestRoot());
    tye::EventLog events;
    tye::ResourceManager resources(events, tye::test::ExplicitResourceBudget());
    RegistryBarrier barrier;
    ActivePipelineBarrier = &barrier;
    tye::resource_manager_test::SetPipelineServiceHook(&BlockPipelineService);
    auto config = MakeConfig(directory, importer, primary, secondary);
    config.Updates.Watch = false;
    const auto initial = resources.Configure(config);
    bool rejected = false;
    if (initial) {
        barrier.Locked.wait();
        const auto charge = resources.DiagnosticSnapshot().GlobalMetadataAllocatorBytes;
        const auto start = std::chrono::steady_clock::now();
        auto candidate = config;
        candidate.CacheRoot = directory.Path / "CandidateCache";
        const auto blocked = resources.Configure(std::move(candidate));
        rejected = !blocked && blocked.GetError().Code() == "resource.configuration_busy" &&
            std::chrono::steady_clock::now() - start < std::chrono::seconds(1) &&
            resources.DiagnosticSnapshot().GlobalMetadataAllocatorBytes == charge;
    }
    tye::resource_manager_test::SetPipelineServiceHook(nullptr);
    barrier.Release.count_down();
    // Successful reconfiguration joins the original worker before the test's
    // barrier owner is cleared; no cancellation of the Manager is required.
    const auto retry = resources.Configure(config);
    ActivePipelineBarrier = nullptr;
    test.Check(initial && rejected && retry,
               "maintenance pause must reject boundedly, retain old storage, and recover without Host cancellation");
}
std::atomic<bool> CleanupControlStarted{false}, CleanupControlStartRelease{false};
std::atomic<bool> CleanupControlIoEntered{false}, CleanupControlIoRelease{false}, CleanupControlTimedOut{false};
void HoldCleanupFileOperation(tye::resource_manager_test::PipelineLifecyclePhase phase) noexcept {
    using Phase = tye::resource_manager_test::PipelineLifecyclePhase;
    std::atomic<bool>* release = nullptr;
    if (phase == Phase::CandidateCleanupStarted) {
        CleanupControlStarted = true;
        release = &CleanupControlStartRelease;
    } else if (phase == Phase::CandidateCleanupBeforeFileOperation) {
        CleanupControlIoEntered = true;
        release = &CleanupControlIoRelease;
    }
    if (!release) return;
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!release->load() && std::chrono::steady_clock::now() < until)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if (!release->load()) CleanupControlTimedOut = true;
}

std::atomic<bool> ConfigurationReady{false}, ConfigurationLocked{false}, ConfigurationRelease{false};
std::atomic<bool> ConfigurationHookTimedOut{false};
void HoldCommittedConfiguration(tye::resource_manager_test::PipelineLifecyclePhase phase) noexcept {
    if (phase != tye::resource_manager_test::PipelineLifecyclePhase::ConfigurationCommittedReady) return;
    ConfigurationReady = true;
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!ConfigurationLocked.load() && std::chrono::steady_clock::now() < until)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if (!ConfigurationLocked.load()) ConfigurationHookTimedOut = true;
}
void HoldConfigurationRegistry(tye::resource_manager_test::RegistryPhase phase) noexcept {
    if (phase != tye::resource_manager_test::RegistryPhase::ReleaseLocked) return;
    ConfigurationLocked = true;
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!ConfigurationRelease.load() && std::chrono::steady_clock::now() < until)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if (!ConfigurationRelease.load()) ConfigurationHookTimedOut = true;
}
void TestConfigurationPumpContention(TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    ScopedDirectory directory(UniqueTestRoot());
    tye::EventLog events;
    auto budget = tye::BudgetLedger::Create(tye::BudgetLedgerConfig::Defaults());
    test.Check(budget.IsSuccess(), "pump contention ledger");
    if (!budget) return;
    {
    tye::ResourceManager resources(events, budget.Value().get());
    auto config = MakeConfig(directory, importer, primary, secondary); config.Updates.Watch = false;
    test.Check(resources.Configure(config).IsSuccess(), "pump contention old configuration");
    auto scratch = resources.Allocate<ReloadResourceProbe>({tye::ModuleHandle{1, 1}, 1});
    test.Check(scratch.IsSuccess(), "pump contention unmanaged identity");
    auto candidate = config; candidate.CacheRoot = directory.Path / "NextCache";
    auto prepared = resources.PrepareStartupConfiguration(candidate);
    test.Check(prepared.IsSuccess(), "pump contention prepare");
    if (!prepared || !scratch) return;
    auto control = std::move(prepared).Value();
    test.Check(control.ActivateForBind(std::chrono::steady_clock::now() + std::chrono::seconds(2)).IsSuccess(), "pump contention activate");
    ConfigurationReady = false; ConfigurationLocked = false; ConfigurationRelease = false; ConfigurationHookTimedOut = false;
    tye::resource_manager_test::SetPipelineLifecycleHook(&HoldCommittedConfiguration);
    tye::resource_manager_test::SetRegistryHook(&HoldConfigurationRegistry);
    std::binary_semaphore returned{0}, pumped{0};
    auto progress = tye::Result<tye::ResourceConfigurationProgress>::Failure("pending", "pending");
    std::jthread caller([&] {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        do {
            progress = control.TryCommit(until);
            if (ConfigurationReady.load() || !progress) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } while (std::chrono::steady_clock::now() < until);
        returned.release();
    });
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!ConfigurationReady.load() && std::chrono::steady_clock::now() < until)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    auto released = tye::Result<void>::Failure("pending", "pending");
    std::jthread blocker([&] { released = resources.Release(scratch.Value()); });
    const bool commitReturned = returned.try_acquire_for(std::chrono::milliseconds(200));
    std::jthread pump([&] { resources.RetireCommittedResourceUpdates(); pumped.release(); });
    const bool pumpReturned = pumped.try_acquire_for(std::chrono::milliseconds(200));
    ConfigurationRelease = true;
    blocker.join(); caller.join(); pump.join();
    tye::resource_manager_test::SetPipelineLifecycleHook(nullptr);
    tye::resource_manager_test::SetRegistryHook(nullptr);
    test.Check(ConfigurationReady && ConfigurationLocked && !ConfigurationHookTimedOut && commitReturned && pumpReturned && released && progress &&
        progress.Value().Phase == tye::ResourceConfigurationPhase::Committed && progress.Value().RetirementPending,
        "resource lock contention must return committed pending and original pump before explicit release");
    resources.RetireCommittedResourceUpdates();
    auto finished = control.TryCommit(std::chrono::steady_clock::now() + std::chrono::seconds(2));
    test.Check(finished && !finished.Value().RetirementPending,
        "original pump must finish committed cleanup after resource lock release");
    test.Check(resources.Configure(config).IsSuccess(), "committed slot and authority must actually return to admission");
    test.Check(resources.PrepareHostShutdown(std::chrono::steady_clock::now() + std::chrono::seconds(2)).IsSuccess(),
        "contention recovery must settle original service owners");
    }
    test.Check(budget.Value()->Snapshot().Subsystems[
        tye::BudgetSubsystemIndex(tye::BudgetSubsystem::Resource)].ChargedBytes == 0,
        "contention recovery must return Resource charge after actual owner shutdown");
}

void HoldAbortedConfiguration(tye::resource_manager_test::PipelineLifecyclePhase phase) noexcept {
    if (phase != tye::resource_manager_test::PipelineLifecyclePhase::ConfigurationAbortedReady) return;
    ConfigurationReady = true;
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!ConfigurationLocked.load() && std::chrono::steady_clock::now() < until)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if (!ConfigurationLocked.load()) ConfigurationHookTimedOut = true;
}
void TestConfigurationAbortPumpContention(TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    ScopedDirectory directory(UniqueTestRoot());
    tye::EventLog events;
    auto budget = tye::BudgetLedger::Create(tye::BudgetLedgerConfig::Defaults());
    test.Check(budget.IsSuccess(), "abort contention ledger");
    if (!budget) return;
    {
    tye::ResourceManager resources(events, budget.Value().get());
    auto config = MakeConfig(directory, importer, primary, secondary); config.Updates.Watch = false;
    test.Check(resources.Configure(config).IsSuccess(), "abort contention original configuration");
    auto scratch = resources.Allocate<ReloadResourceProbe>({tye::ModuleHandle{1, 1}, 1});
    test.Check(scratch.IsSuccess(), "abort contention unmanaged identity");
    const auto originalGeneration = tye::resource_manager_test::ConfigurationGeneration(resources);
    auto candidate = config; candidate.CacheRoot = directory.Path / "AbortedCache";
    auto prepared = resources.PrepareStartupConfiguration(candidate);
    test.Check(prepared.IsSuccess(), "abort contention prepare");
    if (!prepared || !scratch) return;
    auto control = std::move(prepared).Value();
    test.Check(control.ActivateForBind(std::chrono::steady_clock::now() + std::chrono::seconds(2)).IsSuccess(), "abort contention activate");
    ConfigurationReady = false; ConfigurationLocked = false; ConfigurationRelease = false; ConfigurationHookTimedOut = false;
    tye::resource_manager_test::SetPipelineLifecycleHook(&HoldAbortedConfiguration);
    tye::resource_manager_test::SetRegistryHook(&HoldConfigurationRegistry);
    std::binary_semaphore returned{0}, pumped{0};
    auto progress = tye::Result<tye::ResourceConfigurationProgress>::Failure("pending", "pending");
    std::jthread caller([&] {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        do {
            progress = control.TryAbort(std::min(until, std::chrono::steady_clock::now() + std::chrono::milliseconds(5)));
            if (ConfigurationReady.load() || !progress) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } while (std::chrono::steady_clock::now() < until);
        returned.release();
    });
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!ConfigurationReady.load() && std::chrono::steady_clock::now() < until)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    auto released = tye::Result<void>::Failure("pending", "pending");
    std::jthread blocker([&] { released = resources.Release(scratch.Value()); });
    const bool abortReturned = returned.try_acquire_for(std::chrono::milliseconds(200));
    std::jthread pump([&] { resources.RetireCommittedResourceUpdates(); pumped.release(); });
    const bool pumpReturned = pumped.try_acquire_for(std::chrono::milliseconds(200));
    ConfigurationRelease = true;
    blocker.join(); caller.join(); pump.join();
    tye::resource_manager_test::SetPipelineLifecycleHook(nullptr);
    tye::resource_manager_test::SetRegistryHook(nullptr);
    test.Check(ConfigurationReady && ConfigurationLocked && !ConfigurationHookTimedOut && abortReturned && pumpReturned && released && progress &&
        progress.Value().Phase == tye::ResourceConfigurationPhase::Aborting && progress.Value().RetirementPending,
        "Abort final resource-lock contention must return pending before original Release returns");
    resources.RetireCommittedResourceUpdates();
    auto finished = control.TryAbort(std::chrono::steady_clock::now() + std::chrono::seconds(2));
    test.Check(finished && finished.Value().Phase == tye::ResourceConfigurationPhase::Aborted && !finished.Value().RetirementPending &&
        tye::resource_manager_test::ConfigurationGeneration(resources) == originalGeneration + 3,
        "Abort retry must finish the original slot without repeating the restored configuration exchange");
    test.Check(resources.Configure(config).IsSuccess(), "aborted slot and authority must actually return to admission");
    test.Check(resources.PrepareHostShutdown(std::chrono::steady_clock::now() + std::chrono::seconds(2)).IsSuccess(),
        "abort contention original service owners must exit");
    }
    test.Check(budget.Value()->Snapshot().Subsystems[tye::BudgetSubsystemIndex(tye::BudgetSubsystem::Resource)].ChargedBytes == 0,
        "abort contention must return original Resource charge after owner shutdown");
}

void TestCandidateCleanupBoundedControl(
    TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    enum class Action { Commit, AbortAfterCommit, Shutdown };
    for (const auto action : {Action::Commit, Action::AbortAfterCommit, Action::Shutdown}) {
        ScopedDirectory directory(UniqueTestRoot());
        auto budget = tye::BudgetLedger::Create(tye::BudgetLedgerConfig::Defaults());
        test.Check(budget.IsSuccess(), "cleanup control ledger setup");
        if (!budget) return;
        tye::EventLog events;
        {
            tye::ResourceManager resources(events, budget.Value().get());
            auto config = MakeConfig(directory, importer, primary, secondary);
            config.Updates.Watch = false;
            test.Check(resources.Configure(config).IsSuccess(), "cleanup control original configuration");
            const auto baseline = resources.DiagnosticSnapshot().GlobalMetadataAllocatorBytes;
            auto candidate = config;
            candidate.CacheRoot = directory.Path / "SlowCleanupCache";
            const auto orphan = candidate.CacheRoot / "Imported/orphan.fbx.tyeasset.candidate.999";
            WriteText(orphan, "unowned normal file");
            auto prepared = resources.PrepareStartupConfiguration(candidate);
            test.Check(prepared.IsSuccess(), "cleanup control prepare");
            if (!prepared) return;
            auto control = std::move(prepared).Value();
            const auto until = [] { return std::chrono::steady_clock::now() + std::chrono::seconds(2); };
            test.Check(control.ActivateForBind(until()).IsSuccess(), "cleanup control activate");
            CleanupControlStarted = false; CleanupControlStartRelease = false;
            CleanupControlIoEntered = false; CleanupControlIoRelease = false; CleanupControlTimedOut = false;
            tye::resource_manager_test::SetPipelineLifecycleHook(&HoldCleanupFileOperation);
            // Startup first stops before any Pipeline/Maintenance lock. This
            // lets the initial Commit return before testing the actual I/O lock window.
            const auto startDeadline = until();
            while (!CleanupControlStarted.load() && std::chrono::steady_clock::now() < startDeadline) {
                auto progress = control.TryCommit(startDeadline);
                test.Check(progress.IsSuccess(), "cleanup control startup progress");
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            const bool started = CleanupControlStarted.load();
            CleanupControlStartRelease = true;
            const auto entryDeadline = until();
            while (!CleanupControlIoEntered.load() && std::chrono::steady_clock::now() < entryDeadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            const bool ioEntered = CleanupControlIoEntered.load();
            auto progress = tye::Result<tye::ResourceConfigurationProgress>::Failure("pending", "pending");
            auto shutdown = tye::Result<void>::Failure("pending", "pending");
            std::binary_semaphore begun{0}, returned{0};
            std::thread caller([&] {
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(5);
                begun.release();
                if (action == Action::Shutdown) shutdown = resources.PrepareHostShutdown(deadline);
                else progress = action == Action::Commit ? control.TryCommit(deadline) : control.TryAbort(deadline);
                returned.release();
            });
            begun.acquire();
            const bool returnedBeforeRelease = returned.try_acquire_for(std::chrono::milliseconds(200));
            // Always release the real worker and join before reporting failure;
            // the pre-fix test must not hang until its hook or CTest timeout.
            CleanupControlIoRelease = true;
            caller.join();
            tye::resource_manager_test::SetPipelineLifecycleHook(nullptr);
            const bool expected = action == Action::Shutdown
                ? !shutdown && shutdown.GetError().Code() == "resource.host_shutdown_blocked"
                : progress && progress.Value().Phase == tye::ResourceConfigurationPhase::Committed &&
                    progress.Value().RetirementPending;
            test.Check(started && ioEntered && !CleanupControlTimedOut.load() && returnedBeforeRelease && expected,
                action == Action::Shutdown ? "startup I/O must not hold Host shutdown beyond deadline before explicit release"
                : action == Action::Commit ? "startup I/O must return Commit pending before explicit release"
                : "startup I/O must return committed Abort pending before explicit release");
            const auto finishDeadline = until();
            if (action == Action::Shutdown) {
                test.Check(resources.PrepareHostShutdown(finishDeadline).IsSuccess(),
                    "released cleanup must actually finish Host shutdown through original pump");
            } else {
                auto finished = control.TryCommit(finishDeadline);
                while (finished && finished.Value().RetirementPending && std::chrono::steady_clock::now() < finishDeadline) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    finished = control.TryCommit(finishDeadline);
                }
                test.Check(finished && !finished.Value().RetirementPending,
                    "released cleanup must finish Commit through original pump");
                test.Check(resources.PrepareHostShutdown(until()).IsSuccess(),
                    "completed configuration must allow actual service shutdown");
            }
            control = {};
            test.Check(!std::filesystem::exists(orphan) &&
                resources.DiagnosticSnapshot().GlobalMetadataAllocatorBytes == baseline,
                "cleanup must remove the orphan and return retained transaction/service charge");
        }
        test.Check(budget.Value()->Snapshot().Subsystems[
            tye::BudgetSubsystemIndex(tye::BudgetSubsystem::Resource)].ChargedBytes == 0,
            "cleanup control fixture must return all Resource charge after actual service retirement");
    }
}

void TestRetainedConfigurationState(
    TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    ScopedDirectory directory(UniqueTestRoot());
    tye::EventLog events;
    tye::ResourceManager resources(events, tye::test::ExplicitResourceBudget());
    const auto until = [] { return std::chrono::steady_clock::now() + std::chrono::seconds(2); };
    auto config = MakeConfig(directory, importer, primary, secondary);
    config.Updates.Watch = false;
    test.Check(resources.Configure(config).IsSuccess(), "retained configuration initial setup");
    WriteText(config.AssetRoot / "pending.fbx", "4\n");
    WriteText(config.AssetRoot / "failed.fbx", "FAIL");
    auto updates = resources.PrepareResourceUpdates();
    test.Check(updates && updates.Value().Prepared == 1 && updates.Value().Failed == 1,
        "retained configuration must own one real pending update and one recorded import error");
    const auto oldError = resources.InspectAsset("failed.fbx");
    const auto count = resources.PendingResourceUpdateCount();
    const auto bytes = resources.PendingResourceUpdateBytes();
    const auto memory = resources.MemorySnapshot();
    const auto originalGeneration = tye::resource_manager_test::ConfigurationGeneration(resources);
    auto candidate = config;
    candidate.AssetRoot = directory.Path / "CandidateAssets";
    candidate.CacheRoot = directory.Path / "CandidateCache";
    std::filesystem::create_directories(candidate.AssetRoot);
    auto prepared = resources.PrepareStartupConfiguration(candidate);
    test.Check(prepared.IsSuccess(), "retained pending update must not prevent configuration preparation");
    if (!prepared) return;
    auto transaction = std::move(prepared).Value();
    const auto activated = transaction.ActivateForBind(until());
    // The first Configure already burned its unused recovery identity.
    test.Check(tye::resource_manager_test::ConfigurationGeneration(resources) == originalGeneration + 2,
        "activation must skip the prior committed transaction's reserved recovery generation");
    test.Check(activated && resources.PendingResourceUpdateCount() == 0 && !resources.MemorySnapshot().PreparedComplete,
        "candidate configuration must isolate old pending state and mark retained snapshot incomplete");
    // No disk rebuild may replace the retained package; change the original
    // source while the old configuration is retained, then publish its old work.
    WriteText(config.AssetRoot / "pending.fbx", "7\n");
    auto expired = transaction.TryAbort(std::chrono::steady_clock::now());
    test.Check(expired && expired.Value().RetirementPending, "expired Abort returns pending without synchronous cleanup");
    const auto deadline = until();
    auto restored = transaction.TryAbort(deadline);
    while (restored && restored.Value().RetirementPending && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        restored = transaction.TryAbort(deadline);
    }
    test.Check(restored && !restored.Value().RetirementPending &&
        resources.PendingResourceUpdateCount() == count && resources.PendingResourceUpdateBytes() == bytes &&
        resources.MemorySnapshot().PreparedObjectStorageBytes == memory.PreparedObjectStorageBytes,
        "Abort must restore original pending objects and budget accounting without rebuilding from changed files");
    test.Check(tye::resource_manager_test::ConfigurationGeneration(resources) == originalGeneration + 3,
        "Abort must use the reserved recovery generation instead of rewinding identity");
    const auto restoredError = resources.InspectAsset("failed.fbx");
    test.Check(oldError && restoredError && oldError.Value().LastErrorCode &&
        oldError.Value().LastErrorCode == restoredError.Value().LastErrorCode,
        "Abort must restore the old import diagnostics alongside its observations");
    std::size_t committed = 0;
    const auto commitDeadline = until();
    while (!committed && std::chrono::steady_clock::now() < commitDeadline) {
        committed += resources.TryCommitResourceUpdatesAtEpochBoundary().CommittedSources;
        if (!committed) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    test.Check(committed == count, "restored pending update must remain publishable");
    resources.RetireCommittedResourceUpdates();
    test.Check(tye::resource_manager_test::AdvanceConfigurationGeneration(resources,
        std::numeric_limits<std::uint64_t>::max() - 1), "configuration exhaustion fixture advance");
    auto exhausted = resources.PrepareStartupConfiguration(candidate);
    test.Check(!exhausted && exhausted.GetError().Code() == "resource.configuration_generation_exhausted" &&
        tye::resource_manager_test::ConfigurationGeneration(resources) == originalGeneration + 3,
        "candidate/recovery generation reservation must reject before wrap or active-state mutation");
    // Both dormant and activated transactions must be driven by Host shutdown;
    // a controller is not a substitute for Manager/root lifetime ownership.
    for (bool activate : {false, true}) {
        tye::ResourceManager host(events, tye::test::ExplicitResourceBudget());
        test.Check(host.Configure(config).IsSuccess(), "shutdown transaction initial setup");
        auto state = host.PrepareStartupConfiguration(candidate);
        test.Check(state.IsSuccess(), "shutdown transaction prepare");
        if (!state) continue;
        auto control = std::move(state).Value();
        if (activate) test.Check(control.ActivateForBind(until()).IsSuccess(), "shutdown candidate activation");
        auto closed = host.PrepareHostShutdown(until());
        test.Check(closed.IsSuccess(), "Host shutdown must wake and retire old and dormant candidate services");
        auto final = control.TryAbort(until());
        test.Check(!final || final.Value().Phase == tye::ResourceConfigurationPhase::Aborted,
            "shutdown must revoke the transaction authorization");
    }
}

ServiceReleaseBarrier* ActiveServiceReleaseBarrier = nullptr;
void ObserveServiceStorageRelease(tye::resource_manager_test::PipelineLifecyclePhase phase) noexcept {
    if (phase != tye::resource_manager_test::PipelineLifecyclePhase::ServiceStorageReleasing) return;
    auto* barrier = ActiveServiceReleaseBarrier;
    if (!barrier || barrier->Calls.fetch_add(1) != 0) return;
    barrier->Entered.release();
    barrier->Continue.acquire();
}

void ObserveCatalogOwnerRelease(tye::resource_manager_test::PipelineLifecyclePhase phase) noexcept {
    if (phase != tye::resource_manager_test::PipelineLifecyclePhase::CatalogOwnerReleasing) return;
    auto* barrier = ActiveServiceReleaseBarrier;
    if (!barrier || barrier->Calls.fetch_add(1) != 0) return;
    barrier->Entered.release();
    barrier->Continue.acquire();
}
void TestFailedCatalogOwnerReturnsOutsideManagerLocks(TestContext& test,
    const std::filesystem::path& importer, const std::filesystem::path& primary,
    const std::filesystem::path& secondary) {
    ScopedDirectory directory(UniqueTestRoot());
    tye::EventLog events;
    auto ledger = tye::BudgetLedger::Create(tye::BudgetLedgerConfig::Defaults());
    test.Check(ledger.IsSuccess(), "failed catalog original ledger");
    if (!ledger) return;
    {
        tye::ResourceManager resources(events, ledger.Value().get());
        auto config = MakeConfig(directory, importer, primary, secondary); config.Updates.Watch = false;
        ServiceReleaseBarrier barrier; ActiveServiceReleaseBarrier = &barrier;
        tye::resource_manager_test::SetPipelineLifecycleHook(&ObserveCatalogOwnerRelease);
        // Reuse the original metadata-allocation failure path after a real,
        // version/hash-valid catalog has transferred its Context to Host.
        static_cast<void>(::setenv("TYE_TEST_RESOURCE_CONFIGURE_FAILURE", "catalog_metadata", 1));
        auto result = tye::Result<void>::Success();
        std::jthread caller([&] { result = resources.Configure(config); });
        const bool entered = barrier.Entered.try_acquire_for(std::chrono::seconds(2));
        std::binary_semaphore observed{0};
        std::jthread observer([&] {
            static_cast<void>(resources.PendingResourceUpdateCount());
            static_cast<void>(resources.DiagnosticSnapshot());
            observed.release();
        });
        const bool outsideLocks = observed.try_acquire_for(std::chrono::milliseconds(200));
        barrier.Continue.release(); caller.join(); observer.join();
        static_cast<void>(::unsetenv("TYE_TEST_RESOURCE_CONFIGURE_FAILURE"));
        tye::resource_manager_test::SetPipelineLifecycleHook(nullptr); ActiveServiceReleaseBarrier = nullptr;
        test.Check(entered && outsideLocks && !result && result.GetError().Code() == "resource.catalog_allocation_failed",
            "failed validated catalog owner must return outside both Manager locks");
        test.Check(resources.Configure(config).IsSuccess(), "failed catalog preparation must return the original admission slot");
        test.Check(resources.PrepareHostShutdown(std::chrono::steady_clock::now() + std::chrono::seconds(2)).IsSuccess(),
            "catalog rejection retry must release real service owners");
    }
    test.Check(ledger.Value()->Snapshot().Subsystems[tye::BudgetSubsystemIndex(tye::BudgetSubsystem::Resource)].ChargedBytes == 0,
        "failed catalog owner must return original Host metadata charge");
}

void ObserveImporterOwnerRelease(tye::resource_manager_test::PipelineLifecyclePhase phase) noexcept {
    if (phase != tye::resource_manager_test::PipelineLifecyclePhase::ImporterOwnerReleasing) return;
    auto* barrier = ActiveServiceReleaseBarrier;
    if (!barrier || barrier->Calls.fetch_add(1) != 0) return;
    barrier->Entered.release(); barrier->Continue.acquire();
}
void TestImporterOwnerReturnsOutsidePipeline(TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    for (const bool metadataFailure : {false, true}) {
        ScopedDirectory directory(UniqueTestRoot()); tye::EventLog events;
        tye::ResourceManager resources(events, tye::test::ExplicitResourceBudget());
        test.Check(tye::test::RegisterLocalResourceCodecs(resources).IsSuccess(), "import owner original native codecs");
        auto config = MakeConfig(directory, importer, primary, secondary); config.Updates.Watch = false;
        test.Check(resources.Configure(config).IsSuccess(), "import owner original configuration");
        WriteText(config.AssetRoot / "owner.fbx", "4\n");
        ServiceReleaseBarrier barrier; ActiveServiceReleaseBarrier = &barrier;
        tye::resource_manager_test::SetPipelineLifecycleHook(&ObserveImporterOwnerRelease);
        if (metadataFailure) static_cast<void>(::setenv("TYE_TEST_RESOURCE_CONFIGURE_FAILURE", "importer_metadata", 1));
        auto loaded = tye::Result<tye::Handle<Mesh>>::Failure("pending", "pending");
        std::jthread caller([&] { loaded = resources.LoadManaged<Mesh>("owner.fbx#Body"); });
        const bool entered = barrier.Entered.try_acquire_for(std::chrono::seconds(2));
        std::binary_semaphore observed{0};
        std::jthread observer([&] {
            static_cast<void>(resources.PendingResourceUpdateCount());
            static_cast<void>(resources.DiagnosticSnapshot()); observed.release();
        });
        const bool outside = observed.try_acquire_for(std::chrono::milliseconds(200));
        barrier.Continue.release(); caller.join(); observer.join();
        static_cast<void>(::unsetenv("TYE_TEST_RESOURCE_CONFIGURE_FAILURE"));
        tye::resource_manager_test::SetPipelineLifecycleHook(nullptr); ActiveServiceReleaseBarrier = nullptr;
        test.Check(entered && outside && (metadataFailure ? !loaded &&
            loaded.GetError().Code() == "resource.importer_metadata_allocation_failed" : bool(loaded)),
            metadataFailure ? "rejected importer owner must return outside pipeline lock" : "completed importer owner must return outside pipeline lock");
        if (!loaded) loaded = resources.LoadManaged<Mesh>("owner.fbx#Body");
        test.Check(loaded.IsSuccess(), "original import owner path must retry and remain usable");
        if (loaded) test.Check(resources.Release(loaded.Value()).IsSuccess(), "original imported payload return");
        test.Check(resources.PrepareHostShutdown(std::chrono::steady_clock::now() + std::chrono::seconds(2)).IsSuccess(),
            "import owner original physical cleanup");
    }
}

void TestImportSinkInvocationIdentity(TestContext& test) {
    const auto data = tye::test::LocalResourceCodecs()[0].Data;
    tye::resource_author::CatalogCodec author(*data, tye::RuntimeTypeRequestOf<Mesh>(), data->Schema().Name);
    tye::detail::ResourceCodec codec(author.Api());
    auto lease = std::make_shared<std::shared_ptr<const tye::IResourceData>>(data);
    tye::service::ResourcePackage package;
    package.TargetAbiFingerprint = tye::service::CurrentResourceTargetAbiFingerprint();
    std::atomic<unsigned> resolutions{0};
    tye::resource_internal::PackageImportSink sink(package, [&](tye::TypeId type) {
        ++resolutions;
        using R = tye::Result<tye::resource_internal::PackageImportSink::ResolvedData>;
        if (type != data->Type()) return R::Failure("test.schema_missing", "unknown test encoding");
        return R::Success({&codec, lease, "fixture", "fixture1", codec.Schema().LayoutHash, codec.Schema().Serialization});
    });
    TyeResourceImportSinkV1 previous{};
    Mesh value; value.Label = "valid";
    {
        tye::HostCallbackContext<tye::resource_internal::PackageImportSink> original(sink, tye::AllocateHostInvocationIdentity());
        previous = sink.Api(); TyeResourceError error{};
        test.Check(tye::resource_author::AddEncoded(previous, "Original", *data, &value, &error) != 0,
            "original live import sink accepts real owner encoding");
    }
    {
        tye::HostCallbackContext<tye::resource_internal::PackageImportSink> next(sink, tye::AllocateHostInvocationIdentity());
        const auto fresh = sink.Api(); TyeResourceError error{};
        TyeResourceEncodingV1 encoding{}; encoding.StructSize = sizeof(encoding); const auto unchanged = encoding;
        const auto before = package;
        const auto calls = resolutions.load();
        const bool oldQueryRejected = !previous.GetEncoding(previous.Context, data->Type(), &encoding, &error) &&
            !std::memcmp(&encoding, &unchanged, sizeof(encoding));
        const bool oldOutputRejected = !tye::resource_author::AddEncoded(previous, "Expired", *data, &value, &error);
        bool foreignQueryRejected = false, foreignOutputRejected = false;
        std::jthread foreign([&] {
            TyeResourceError threadError{}; auto output = unchanged;
            foreignQueryRejected = !fresh.GetEncoding(fresh.Context, data->Type(), &output, &threadError) &&
                !std::memcmp(&output, &unchanged, sizeof(output));
            foreignOutputRejected = !tye::resource_author::AddEncoded(fresh, "Foreign", *data, &value, &threadError);
        });
        foreign.join();
        test.Check(oldQueryRejected && oldOutputRejected && foreignQueryRejected && foreignOutputRejected &&
            resolutions == calls && package == before && !sink.Failed,
            "expired or foreign-thread import sink must not resolve schemas or mutate the live package");
        test.Check(fresh.GetEncoding(fresh.Context, data->Type(), &encoding, &error) &&
            tye::resource_author::AddEncoded(fresh, "Fresh", *data, &value, &error) && package.Entries.size() == 2,
            "fresh original import thread keeps its own encoding and output authority");
    }
    ScopedDirectory directory(UniqueTestRoot());
    const auto path = directory.Path / "wire.tyeasset";
    const auto size = tye::service::ResourcePackageSerializedSize(package);
    const auto written = tye::service::WriteResourcePackageAtomically(path, package);
    const auto read = tye::service::ReadResourcePackage(path);
    test.Check(size && written && read && read.Value() == package && std::filesystem::file_size(path) == size.Value(),
        "actual small package wire size and reader/writer roundtrip must agree");
    // Pure layout values: no huge provider buffer, pointer claim or allocation.
    const tye::service::ResourcePackageEntrySize oversized{1, 0, 0, 4ull * 1024 * 1024 * 1024};
    const tye::service::ResourcePackageEntrySize wideName{std::uint64_t{std::numeric_limits<std::uint32_t>::max()} + 1, 0, 0, 0};
    test.Check(!tye::service::ResourcePackageSerializedSize(package, &oversized) &&
        !tye::service::ResourcePackageSerializedSize(package, &wideName),
        "format-only projected output must reject unencodable wire text and package size");
}

void TestImportSinkManyOutputs(TestContext& test) {
    const auto data = tye::test::LocalResourceCodecs()[0].Data;
    tye::resource_author::CatalogCodec author(*data, tye::RuntimeTypeRequestOf<Mesh>(), data->Schema().Name);
    tye::detail::ResourceCodec codec(author.Api());
    const auto resolve = [&](tye::TypeId) {
        using R = tye::Result<tye::resource_internal::PackageImportSink::ResolvedData>;
        return R::Success({&codec, {}, "fixture", "fixture1", codec.Schema().LayoutHash, codec.Schema().Serialization});
    };
    Mesh value;
    value.Label = "many-outputs";
    tye::resource_author::EncodedWriter bytes;
    TyeResourceError error{};
    test.Check(data->Serialize(&value, bytes, &error) != 0, "encode multi-output test value once");
    tye::service::ResourcePackage package;
    package.SourcePath = "many.fbx";
    package.ImporterModuleId = "fixture";
    package.TargetAbiFingerprint = tye::service::CurrentResourceTargetAbiFingerprint();
    bool rejectAdmission = false;
    const auto admit = [&](std::uint64_t) {
        return rejectAdmission ? tye::Result<void>::Failure("test.output_budget", "output admission rejected") :
            tye::Result<void>::Success();
    };
    tye::resource_internal::PackageImportSink sink(package, resolve, admit);
    TyeResourceEncodedOutputV1 output{};
    output.StructSize = sizeof(output);
    output.Encoding.StructSize = sizeof(output.Encoding);
    output.Bytes = {bytes.Bytes.data(), bytes.Bytes.size()};
    {
        tye::HostCallbackContext callback(sink, tye::AllocateHostInvocationIdentity());
        const auto api = sink.Api();
        test.Check(api.GetEncoding(api.Context, data->Type(), &output.Encoding, &error) != 0,
            "multi-output callback resolves its actual catalog contract");
        constexpr std::size_t count = 2049;
        for (std::size_t i = 0; i < count; ++i) {
            // Alternate SSO and heap-backed names across entry/index growth.
            const auto name = (i % 2 ? "long-resource-output-name-" : "") + std::to_string(i);
            output.Name = {name.data(), name.size()};
            if (!api.AddEncoded(api.Context, &output, &error)) {
                test.Check(false, "distinct subresources survive repeated entry and lookup growth");
                break;
            }
        }
        test.Check(package.Entries.size() == count && !sink.Failed,
            "every emitted multi-output entry remains retained");
        const auto before = package;
        rejectAdmission = true;
        constexpr std::string_view denied = "denied-output";
        output.Name = {denied.data(), denied.size()};
        test.Check(!api.AddEncoded(api.Context, &output, &error) && package == before &&
            std::string_view(error.Code) == "test.output_budget" &&
            sink.FailureKind == tye::resource_internal::ImportFailureKind::Retryable,
            "admission refusal preserves every previous output and remains retryable");
        rejectAdmission = false;
    }
    // Seeded packages exercise the first index build; duplicates from every
    // region must still be rejected synchronously after another successful add.
    const auto seeded = package;
    if (seeded.Entries.empty()) return;
    for (const auto duplicate : {std::size_t{0}, seeded.Entries.size() / 2, seeded.Entries.size() - 1}) {
        package = seeded;
        tye::resource_internal::PackageImportSink next(package, resolve, admit);
        tye::HostCallbackContext callback(next, tye::AllocateHostInvocationIdentity());
        const auto api = next.Api();
        constexpr std::string_view fresh = "fresh-output";
        output.Name = {fresh.data(), fresh.size()};
        test.Check(api.AddEncoded(api.Context, &output, &error) != 0,
            "a seeded package accepts a new output and builds lookup from existing entries");
        const auto before = package;
        output.Name = {seeded.Entries[duplicate].Name.data(), seeded.Entries[duplicate].Name.size()};
        test.Check(!api.AddEncoded(api.Context, &output, &error) && package == before && next.Failed &&
            std::string_view(error.Code) == "resource.import_output_duplicate" &&
            next.FailureKind == tye::resource_internal::ImportFailureKind::Deterministic,
            "first/middle/last duplicate names preserve all entries and retain deterministic failure");
    }
    ScopedDirectory directory(UniqueTestRoot());
    const auto path = directory.Path / "many.tyeasset";
    const auto size = tye::service::ResourcePackageSerializedSize(package);
    const auto written = tye::service::WriteResourcePackageAtomically(path, package);
    const auto read = tye::service::ReadResourcePackage(path);
    test.Check(size && written && read && read.Value() == package && std::filesystem::file_size(path) == size.Value(),
        "many-output packages keep byte-identical size projection and disk roundtrip");

    // Pure projections hit wire limits without claiming giant provider buffers.
    constexpr auto limit = 4ull * 1024 * 1024 * 1024;
    const auto emptySize = tye::service::ResourcePackageSerializedSize({});
    const auto oneEmpty = tye::service::AppendResourcePackageSerializedSize(emptySize.Value(), 0, {});
    const auto fixed = oneEmpty.Value() - emptySize.Value();
    const auto exact = tye::service::AppendResourcePackageSerializedSize(limit - fixed, 999'999, {});
    const auto over = tye::service::AppendResourcePackageSerializedSize(limit - fixed + 1, 0, {});
    const auto countOver = tye::service::AppendResourcePackageSerializedSize(emptySize.Value(), 1'000'000, {});
    const auto wrapped = tye::service::AppendResourcePackageSerializedSize(std::numeric_limits<std::uint64_t>::max(), 0, {});
    const auto textOver = tye::service::AppendResourcePackageSerializedSize(emptySize.Value(), 0,
        {0, std::uint64_t{std::numeric_limits<std::uint32_t>::max()} + 1, 0, 0});
    test.Check(exact && exact.Value() == limit && !over && !countOver && !wrapped && !textOver,
        "incremental wire sizing preserves exact size/count/text boundaries and rejects overflow");
}

void TestConfigurationServiceStorage(
    TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    ScopedDirectory directory(UniqueTestRoot());
    auto budget = tye::BudgetLedger::Create(tye::BudgetLedgerConfig::Defaults());
    test.Check(budget.IsSuccess(), "service storage ledger creation failed");
    if (!budget) return;
    tye::EventLog events;
    {
        tye::ResourceManager resources(events, budget.Value().get());
        test.Check(resources.DiagnosticSnapshot().GlobalMetadataAllocatorBytes == 0,
                   "never configured services must not allocate metadata");
        auto config = MakeConfig(directory, importer, primary, secondary);
        config.Updates.Watch = false;
        config.Updates.MaxCacheMaintenanceOperations = 2;
        auto configured = resources.Configure(config);
        test.Check(configured.IsSuccess(), "small service queue configuration failed");
        if (!configured) return;
        const auto small = resources.DiagnosticSnapshot().GlobalMetadataAllocatorBytes;
        config.Updates.MaxCacheMaintenanceOperations = 17;
        auto enlarged = resources.Configure(config);
        const auto large = resources.DiagnosticSnapshot().GlobalMetadataAllocatorBytes;
        test.Check(enlarged && large > small && small != 0,
                   "service queue backing storage must be charged to the Manager allocator");
        for (const auto* stage : {"maintenance-ring", "maintenance-thread", "watcher-thread"}) {
            auto candidate = config;
            candidate.Updates.Watch = true;
            candidate.Updates.MaxCacheMaintenanceOperations = 31;
            static_cast<void>(::setenv("TYE_TEST_RESOURCE_CONFIGURE_FAILURE", stage, 1));
            const auto failed = resources.Configure(std::move(candidate));
            static_cast<void>(::unsetenv("TYE_TEST_RESOURCE_CONFIGURE_FAILURE"));
            test.Check(!failed && resources.DiagnosticSnapshot().GlobalMetadataAllocatorBytes == large,
                       "failed service preparation must return all candidate metadata charge");
        }
        config.Updates.MaxCacheMaintenanceOperations = 2;
        const auto restored = resources.Configure(config);
        test.Check(restored && resources.DiagnosticSnapshot().GlobalMetadataAllocatorBytes == small,
                   "reconfiguration must release the old service storage after joining its workers");
        // Pause the detached old control block immediately before its members
        // and allocator are destroyed. Both Manager locks must be available
        // from another thread on success AND candidate preparation rejection.
        for (const bool fail : {false, true}) {
            ServiceReleaseBarrier barrier;
            ActiveServiceReleaseBarrier = &barrier;
            tye::resource_manager_test::SetPipelineLifecycleHook(&ObserveServiceStorageRelease);
            if (fail) static_cast<void>(::setenv("TYE_TEST_RESOURCE_CONFIGURE_FAILURE", "maintenance-thread", 1));
            std::atomic<bool> expectedOutcome{false};
            std::thread configure([&] {
                const auto result = resources.Configure(config);
                expectedOutcome.store(result.IsSuccess() != fail);
            });
            const bool entered = barrier.Entered.try_acquire_for(std::chrono::seconds(2));
            std::atomic<bool> inspected{false};
            std::thread observer([&] {
                static_cast<void>(resources.PendingResourceUpdateCount());
                static_cast<void>(resources.DiagnosticSnapshot());
                inspected.store(true, std::memory_order_release);
            });
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
            while (!inspected.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < deadline)
                std::this_thread::yield();
            const bool outsideLocks = inspected.load(std::memory_order_acquire);
            barrier.Continue.release();
            configure.join();
            observer.join();
            static_cast<void>(::unsetenv("TYE_TEST_RESOURCE_CONFIGURE_FAILURE"));
            tye::resource_manager_test::SetPipelineLifecycleHook(nullptr);
            ActiveServiceReleaseBarrier = nullptr;
            test.Check(entered && outsideLocks && expectedOutcome.load(),
                       "service metadata destruction held a Manager lock or changed Configure outcome");
        }
    }
    test.Check(budget.Value()->Snapshot().Subsystems[
                   tye::BudgetSubsystemIndex(tye::BudgetSubsystem::Resource)].ChargedBytes == 0,
               "service teardown must return its complete allocator charge");
}

void TestPipelineShutdownKeepsSlowImporter(
    TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    for (bool cooperative : {false, true}) {
        for (bool watch : {false, true}) {
            ScopedDirectory directory(UniqueTestRoot());
            std::filesystem::create_directories(directory.Path / "Assets");
            const auto source = directory.Path / "Assets" / "blocked.fbx";
            std::ofstream(source) << (cooperative ? "BLOCK" : "BLOCK_UNCOOPERATIVE");
            tye::EventLog events;
            tye::ResourceManager resources(events, tye::test::ExplicitResourceBudget());
            auto config = MakeConfig(directory, importer, primary, secondary);
            config.Updates.Watch = watch;
            config.Updates.PollMilliseconds = 1;
            auto configured = resources.Configure(std::move(config));
            test.Check(configured.IsSuccess(), "slow importer config failed");
            if (!configured) continue;
            std::thread explicitImport;
            if (!watch) explicitImport = std::thread([&] { static_cast<void>(resources.PrepareResourceUpdates()); });
            const auto entered = source.string() + ".entered";
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (!std::filesystem::exists(entered) && std::chrono::steady_clock::now() < deadline)
                std::this_thread::yield();
            const bool didEnter = std::filesystem::exists(entered);
            const auto start = std::chrono::steady_clock::now();
            auto blocked = resources.PrepareHostShutdown(start + (cooperative ? std::chrono::milliseconds(1000) : std::chrono::milliseconds(20)));
            const auto elapsed = std::chrono::steady_clock::now() - start;
            auto rejected = resources.PrepareResourceUpdates();
            // Another root can retire while this root is pinned inside its DSO.
            tye::ResourceManager other(events, tye::test::ExplicitResourceBudget());
            auto otherRetired = other.PrepareHostShutdown(std::chrono::steady_clock::now());
            if (!cooperative) std::ofstream(source.string() + ".release").put('1');
            if (explicitImport.joinable()) explicitImport.join();
            auto retired = resources.PrepareHostShutdown(std::chrono::steady_clock::now() + std::chrono::seconds(1));
            if (cooperative) {
                test.Check(didEnter && blocked && retired && !rejected && otherRetired &&
                           resources.PendingResourceUpdateCount() == 0 &&
                           !std::filesystem::exists(directory.Path / "Engine" / "Imported" / "blocked.fbx.tyeasset"),
                           "cooperative C import must observe live cancellation, drain without external release and publish no artifact");
            } else test.Check(didEnter && !blocked && blocked.GetError().Code() == "resource.host_shutdown_blocked" &&
                       elapsed < std::chrono::milliseconds(200) && !rejected &&
                       rejected.GetError().Code() == "resource.host_closed" && otherRetired && retired,
                       "slow DSO import did not block bounded shutdown or drain independently");
        }
    }
}

void TestReplacementPreparationDetachesConcurrently(
    TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    ScopedDirectory directory(UniqueTestRoot());
    std::filesystem::create_directories(directory.Path / "Assets");
    const auto source = directory.Path / "Assets" / "detach.fbx";
    std::ofstream(source) << "4";
    auto budget = tye::BudgetLedger::Create(tye::BudgetLedgerConfig::Defaults());
    if (!budget) { test.Check(false, "detach fixture budget failed"); return; }
    const auto resourceIndex = tye::BudgetSubsystemIndex(tye::BudgetSubsystem::Resource);
    tye::EventLog events;
    {
        tye::ResourceManager resources(events, budget.Value().get());
        test.Check(tye::test::RegisterLocalResourceCodecs(resources).IsSuccess(), "native codecs must precede configuration");
        auto configured = resources.Configure(MakeConfig(directory, importer, primary, secondary));
        auto handle = resources.LoadManaged<tye::fake_data::Mesh>("detach.fbx#Body");
        if (!configured || !handle) { test.Check(false, "detach fixture failed to load"); return; }
        const auto initialCharge = budget.Value()->Snapshot().Subsystems[resourceIndex].ChargedBytes;
        const auto initialArtifact = CompleteMemorySnapshot(test, resources).ActiveArtifactPackageBytes;
        const auto identity = resources.GetResourceInstanceId(handle.Value());
        // Change source hash while retaining identical serialized capacity.
        std::ofstream(source) << "4\n";
        RegistryBarrier barrier;
        ActivePipelineBarrier = &barrier;
        tye::resource_manager_test::SetReplacementVersionHook(&BlockPipelineService);
        bool prepared = false;
        std::thread prepare([&] { prepared = resources.PrepareResourceUpdates().IsSuccess(); });
        barrier.Locked.wait();
        {
            auto write = resources.Write(handle.Value(), tye::ResourceWriteIntent::RuntimeOnly);
            test.Check(write.IsSuccess(), "RuntimeOnly detach must complete while preparation is off-lock");
            if (write) write.Value()->Vertices.resize(17);
        }
        barrier.Release.count_down();
        prepare.join();
        tye::resource_manager_test::SetReplacementVersionHook(nullptr);
        ActivePipelineBarrier = nullptr;
        const auto stale = resources.TryCommitResourceUpdatesAtEpochBoundary();
        const auto detached = resources.InspectInstance(handle.Value());
        test.Check(prepared && stale.CommittedSources == 0 && stale.RetryableSources == 1 &&
                   stale.ErrorCode == tye::MakeTypeId("resource.pending_handle_set_changed") &&
                   detached && detached.Value().Id == identity && detached.Value().SourceDetached &&
                   detached.Value().Origin == tye::ResourceInstanceOrigin::DetachedRuntimeCopy,
                   "prepare/detach interleaving must reject the stale candidate and retain detached identity");
        auto recaptured = resources.PrepareResourceUpdates();
        const auto published = resources.TryCommitResourceUpdatesAtEpochBoundary();
        resources.RetireCommittedResourceUpdates();
        const auto finalArtifact = CompleteMemorySnapshot(test, resources).ActiveArtifactPackageBytes;
        const auto finalCharge = budget.Value()->Snapshot().Subsystems[resourceIndex].ChargedBytes;
        auto read = resources.Read(handle.Value());
        test.Check(recaptured && published.CommittedSources == 1 && read && read.Value()->Vertices.size() == 17 &&
                   resources.PendingResourceUpdateCount() == 0 &&
                   initialArtifact == finalArtifact && finalCharge == initialCharge,
                   "recapture must drop obsolete replacement ownership and refund it without overwriting detached data");
    }
    test.Check(budget.Value()->Snapshot().Subsystems[resourceIndex].ChargedBytes == 0,
               "prepare/detach fixture must release its final object and budget owners");
}

struct PreparationExitBarrier final {
    std::binary_semaphore Entered{0};
    std::binary_semaphore Continue{0};
    std::atomic<bool> Armed{true};
    std::atomic<bool> TimedOut{false};
};

struct PreparationExitObservation final {
    tye::ResourceManager* Resources = nullptr;
    std::atomic<bool> Observe{false};
    bool RejectSecondDecode = false;
    bool RejectSerialize = false;
    std::size_t Decodes = 0;
    std::size_t Destroys = 0;
    std::size_t LockedDestroys = 0;
    tye::BudgetLedger* Budget = nullptr;
    std::uint64_t ChargeDuringDestroy = 0;
    std::size_t ResourceLockedDestroys = 0;
    PreparationExitBarrier* Barrier = nullptr;
    bool InspectPipeline = true;
};

// A valid native codec which delegates its representation/operations unchanged.
// Destroy's probe never waits for the pipeline mutex, even on the old bug path.
class PreparationExitData final : public tye::IResourceData {
public:
    PreparationExitData(std::shared_ptr<const tye::IResourceData> delegate,
                        PreparationExitObservation& observation)
        : _delegate(std::move(delegate)), _observation(observation) {}
    tye::TypeId Type() const noexcept override { return _delegate->Type(); }
    tye::ResourceSchemaView Schema() const noexcept override { return _delegate->Schema(); }
    std::size_t Size() const noexcept override { return _delegate->Size(); }
    std::size_t Alignment() const noexcept override { return _delegate->Alignment(); }
    std::uint32_t Serialize(const void* object, tye::ResourceWriter& writer,
                            tye::ResourceModuleError* error) const noexcept override {
        if (_observation.Observe && _observation.RejectSerialize) {
            tye::SetResourceModuleError(error, "test.schema_encode_rejected", "Converted payload rejected.");
            return 0;
        }
        return _delegate->Serialize(object, writer, error);
    }
    std::uint32_t Deserialize(tye::ResourceReader& reader, tye::ResourceObjectStorage storage,
                              tye::ResourceModuleError* error) const noexcept override {
        if (_observation.Observe && ++_observation.Decodes == 2 &&
            _observation.RejectSecondDecode) {
            tye::SetResourceModuleError(error, "test.second_decode_failed", "Second replacement rejected.");
            return 0;
        }
        return _delegate->Deserialize(reader, storage, error);
    }
    std::uint32_t CopyConstruct(const void* object, tye::ResourceObjectStorage storage,
                                tye::ResourceModuleError* error) const noexcept override {
        return _delegate->CopyConstruct(object, storage, error);
    }
    std::uint32_t MoveConstruct(void* object, tye::ResourceObjectStorage storage,
                                tye::ResourceModuleError* error) const noexcept override {
        return _delegate->MoveConstruct(object, storage, error);
    }
    void Destroy(void* object) const noexcept override {
        if (_observation.Observe) {
            ++_observation.Destroys;
            if (_observation.Budget) _observation.ChargeDuringDestroy = _observation.Budget->Snapshot().Subsystems[
                tye::BudgetSubsystemIndex(tye::BudgetSubsystem::Resource)].ChargedBytes;
            bool unlocked = false;
            bool resourceUnlocked = false;
            try {
                std::thread probe([&] {
                    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
                    do {
                        unlocked = !_observation.InspectPipeline || tye::resource_manager_test::TryWithCodecPublicationMutex(
                            *_observation.Resources, tye::resource_manager_test::CodecPublicationMutex::Pipeline,
                            +[](void*) noexcept {}, nullptr);
                        if (_observation.Budget) resourceUnlocked = tye::resource_manager_test::TryWithCodecPublicationMutex(
                            *_observation.Resources, tye::resource_manager_test::CodecPublicationMutex::Resource,
                            +[](void*) noexcept {}, nullptr);
                        if (!_observation.Budget || (unlocked && resourceUnlocked)) break;
                        // Destroy is blocked on this thread's join, so a mutex
                        // held by its caller cannot become available. Let an
                        // unrelated finite cache promotion finish its own I/O.
                        std::this_thread::yield();
                    } while (std::chrono::steady_clock::now() < until);
                });
                probe.join();
            } catch (...) {}
            if (!unlocked) ++_observation.LockedDestroys;
            if (_observation.Budget && !resourceUnlocked) ++_observation.ResourceLockedDestroys;
            if (_observation.Barrier && _observation.Barrier->Armed.exchange(false)) {
                _observation.Barrier->Entered.release();
                if (!_observation.Barrier->Continue.try_acquire_for(std::chrono::seconds(5)))
                    _observation.Barrier->TimedOut.store(true);
            }
        }
        _delegate->Destroy(object);
    }
private:
    std::shared_ptr<const tye::IResourceData> _delegate;
    PreparationExitObservation& _observation;
};

void TestFinalManagerDestructionReturnsOutsideRegistry(
    TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    ScopedDirectory directory(UniqueTestRoot());
    WriteText(directory.Path / "Assets/final.fbx", "3\n");
    auto budget = tye::BudgetLedger::Create(tye::BudgetLedgerConfig::Defaults());
    if (!budget) { test.Check(false, "final destruction ledger"); return; }
    tye::EventLog events;
    auto owner = std::make_unique<tye::ResourceManager>(events, budget.Value().get());
    PreparationExitObservation data;
    data.Resources = owner.get(); data.Budget = budget.Value().get();
    data.InspectPipeline = false; // Implementation has returned before final payload teardown.
    const auto original = tye::test::LocalResourceCodecs();
    auto wrapped = std::make_shared<PreparationExitData>(original[0].Data, data);
    test.Check(owner->RegisterLocalCodec<Mesh>(wrapped).IsSuccess() &&
                   owner->RegisterLocalCodec<Animation>(original[1].Data).IsSuccess(),
               "final destruction installs the real delegated native codec");
    auto config = MakeConfig(directory, importer, primary, secondary);
    config.Updates.Watch = false;
    auto configured = owner->Configure(config);
    auto loaded = owner->LoadManaged<Mesh>("final.fbx#Body");
    auto identity = owner->Allocate<ReloadResourceProbe>({{749, 1}, 1});
    struct LayoutObservation { tye::ResourceManager* Manager; unsigned Drops = 0; bool Unlocked = false; } layout{owner.get()};
    struct LayoutExit {
        LayoutObservation* State;
        ~LayoutExit() {
            ++State->Drops;
            try {
                std::thread probe([&] {
                    State->Unlocked = tye::resource_manager_test::TryWithCodecPublicationMutex(
                        *State->Manager, tye::resource_manager_test::CodecPublicationMutex::Resource,
                        +[](void*) noexcept {}, nullptr);
                });
                probe.join();
            } catch (...) {}
        }
    };
    auto observer = std::make_shared<LayoutExit>(); observer->State = &layout;
    const bool attached = identity && tye::resource_manager_test::ObserveResourceRetirement(*owner,
        {identity.Value().Index, identity.Value().Generation}, observer);
    observer.reset();
    test.Check(configured && loaded && attached, "final destruction has payload and exact original proof owners");
    const auto prepared = owner->PrepareHostShutdown(std::chrono::steady_clock::now() + std::chrono::seconds(2));
    test.Check(prepared && data.Destroys == 0 && layout.Drops == 0,
               "bounded Host preparation is a safe point, not final object destruction");
    data.Observe = true;
    owner.reset();
    std::cout << "final manager Destroy: payloads=" << data.Destroys
              << " resource_locked=" << data.ResourceLockedDestroys
              << " layout_drops=" << layout.Drops << " layout_unlocked=" << layout.Unlocked << '\n';
    test.Check(data.Destroys == 1 && data.ResourceLockedDestroys == 0 && layout.Drops == 1 && layout.Unlocked,
               "final payload and proof destruction must return outside the Resource registry mutex");
    test.Check(data.ChargeDuringDestroy > 0 &&
                   budget.Value()->Snapshot().Subsystems[tye::BudgetSubsystemIndex(tye::BudgetSubsystem::Resource)].ChargedBytes == 0,
               "final payload charge survives Destroy and returns after complete Manager teardown");
}

struct WatcherPreparationBarrier final {
    std::counting_semaphore<16> Returned{0};
    std::counting_semaphore<16> Continue{0};
    std::atomic<bool> Enabled{true};
    std::atomic<bool> TimedOut{false};
    void Release() noexcept { Enabled.store(false); Continue.release(); }
};
WatcherPreparationBarrier* ActiveWatcherPreparationBarrier = nullptr;
std::atomic<unsigned> SourceScanReads{0};
std::atomic<unsigned> SourceScanBuffers{0};
void ObserveSourceScanRead(const char* key, std::size_t residentBytes) noexcept {
    if (std::string_view(key) == "watcher-hint.fbx") {
        ++SourceScanReads;
        if (residentBytes) ++SourceScanBuffers;
    }
}
void ObserveWatcherPreparationReturn(tye::resource_manager_test::PipelineLifecyclePhase phase) noexcept {
    if (phase != tye::resource_manager_test::PipelineLifecyclePhase::WatcherPreparationReturned) return;
    auto* barrier = ActiveWatcherPreparationBarrier;
    if (!barrier || !barrier->Enabled.load()) return;
    barrier->Returned.release();
    if (!barrier->Continue.try_acquire_for(std::chrono::seconds(5))) barrier->TimedOut.store(true);
}

void TestResourceAddressNulRejection(TestContext& test) {
    ScopedDirectory directory(UniqueTestRoot());
    const auto source = directory.Path / "Assets/asset.png";
    WriteText(source, "source bytes");
    tye::EventLog events;
    tye::ResourceManager resources(events, tye::test::ExplicitResourceBudget());
    tye::ResourceManagerConfig config;
    config.AssetRoot = source.parent_path(); config.CacheRoot = directory.Path / "Cache";
    config.Updates.Watch = false;
    test.Check(resources.Configure(config).IsSuccess(), "configure address validation fixture");
    const auto original = resources.InspectAsset("asset.png");
    for (const auto suffix : {".different.png", "#Image"}) {
        std::string malformed = "asset.png"; malformed.push_back(0); malformed += suffix;
        const auto result = resources.InspectAsset(std::filesystem::path(malformed));
        test.Check(!result && result.GetError().Code() == "resource.address_nul",
            "NUL in a source address must be refused before filesystem and cache access");
    }
    std::string malformed = "asset.png#Im"; malformed.push_back(0); malformed += "age";
    const auto result = resources.InspectAsset(std::filesystem::path(malformed));
    test.Check(!result && result.GetError().Code() == "resource.address_nul", "NUL subresource must be refused");
    const auto recovered = resources.InspectAsset("asset.png");
    test.Check(original && recovered && original.Value().SourceHash == recovered.Value().SourceHash,
        "invalid address must not poison a subsequent valid inspection");
}

void TestSourceAndCachePathBoundaries(TestContext& test,const std::filesystem::path& importer,
    const std::filesystem::path& primary,const std::filesystem::path& secondary) {
    namespace fs=std::filesystem;
    ScopedDirectory directory(UniqueTestRoot());
    auto config=MakeConfig(directory,importer,primary,secondary);
    config.AssetRoot=directory.Path/"Project/Assets";config.CacheRoot=directory.Path/"Project/Cache";
    WriteText(config.AssetRoot/"live.fbx","5\n");
    const auto outside=directory.Path/"Outside";
    WriteText(outside/"external.fbx","4\n");
    fs::create_symlink(outside/"external.fbx",config.AssetRoot/"external-alias.fbx");
    fs::create_directory_symlink(outside,config.AssetRoot/"external-directory");
    tye::EventLog events;
    tye::ResourceManager resources(events,config,tye::test::ExplicitResourceBudget(),tye::test::LocalResourceCodecs());
    const auto scanned=resources.PrepareResourceUpdates();
    const auto hasIssue=[](const auto& report,std::string_view code) {
        return report && std::any_of(report.Value().Issues.begin(),report.Value().Issues.end(),
            [&](const auto& issue){return issue.Code==code;});
    };
    test.Check(scanned && scanned.Value().Prepared==1 && scanned.Value().Failed==1 &&
        hasIssue(scanned,"resource.source_outside_asset_root"),"watcher accepted a file symlink outside AssetRoot");
    test.Check(resources.TryCommitResourceUpdatesAtEpochBoundary().CommittedSources==1,
        "rejected external source prevented a valid sibling from publishing");
    resources.RetireCommittedResourceUpdates();
    for(const auto* address:{"external-alias.fbx#Body","external-directory/external.fbx#Body"}) {
        const auto loaded=LoadLocalCopy<Mesh>(resources,address);
        test.Check(!loaded && loaded.GetError().Code()=="resource.source_outside_asset_root",
            "direct acquisition bypassed the source root check");
    }
    const auto inspected=resources.InspectAsset("external-alias.fbx");
    test.Check(!inspected && inspected.GetError().Code()=="resource.source_outside_asset_root" &&
        !fs::exists(directory.Path/"Project/Outside"),"inspection or scanning accessed an escaped cache location");
    fs::remove(config.AssetRoot/"external-alias.fbx");fs::remove(config.AssetRoot/"external-directory");
    fs::create_symlink(config.AssetRoot/"live.fbx",config.AssetRoot/"inside-alias.fbx");
    const auto inside=LoadLocalCopy<Mesh>(resources,"inside-alias.fbx#Body");
    const auto aliasSnapshot=resources.InspectAsset("inside-alias.fbx");
    test.Check(inside && inside.Value().Vertices.size()==5 && aliasSnapshot &&
        aliasSnapshot.Value().CachePath==fs::weakly_canonical(config.CacheRoot)/"Imported/inside-alias.fbx.tyeasset",
        "approved in-root alias lost its stable logical cache key");

    const auto imported=config.CacheRoot/"Imported",saved=config.CacheRoot/"KeptImported";
    fs::rename(imported,saved);fs::create_directory_symlink(outside,imported);
    WriteText(outside/"fresh.fbx.tyeasset","external sentinel");WriteText(config.AssetRoot/"fresh.fbx","7\n");
    const auto rejected=resources.PrepareResourceUpdates();
    const auto fresh=LoadLocalCopy<Mesh>(resources,"fresh.fbx#Body");
    test.Check(hasIssue(rejected,"resource.cache_path_invalid") && !fresh &&
        fresh.GetError().Code()=="resource.cache_path_invalid","cache parent redirection was accepted");
    std::ifstream sentinel(outside/"fresh.fbx.tyeasset");std::string retained;
    std::getline(sentinel,retained);
    unsigned outsideFiles=0;for(const auto& entry:fs::directory_iterator(outside)){(void)entry;++outsideFiles;}
    test.Check(retained=="external sentinel" && outsideFiles==2,
        "cache escape overwrote an external file or created a candidate outside CacheRoot");
    fs::remove(imported);fs::rename(saved,imported);
    const auto retry=resources.PrepareResourceUpdates();
    test.Check(retry && retry.Value().Failed==0,"repaired cache path could not prepare after rejection");
    resources.TryCommitResourceUpdatesAtEpochBoundary();resources.RetireCommittedResourceUpdates();
    const auto recovered=LoadLocalCopy<Mesh>(resources,"fresh.fbx#Body");
    test.Check(recovered && recovered.Value().Vertices.size()==7,"cache path refusal poisoned the source after repair");
}

std::atomic<bool> RejectNextImportedOutput{false};
bool RejectImportedOutputOnce() noexcept { return RejectNextImportedOutput.exchange(false); }

void TestSourceFailureRetryPolicy(TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    ScopedDirectory directory(UniqueTestRoot());
    auto config = MakeConfig(directory, importer, primary, secondary);
    config.Updates.MaxConcurrentPrepares = 1;
    auto ledger = tye::BudgetLedger::Create(tye::BudgetLedgerConfig::Defaults());
    test.Check(ledger.IsSuccess(), "create source failure policy ledger");
    if (!ledger) return;
    auto events = std::make_unique<tye::EventLog>();
    {
        tye::ResourceManager resources(*events, config, ledger.Value().get(), tye::test::LocalResourceCodecs());
        WriteText(config.AssetRoot / "allocation.fbx", "5\n");
        const auto before = events->Count("resource.importer_loaded");
        RejectNextImportedOutput = true;
        tye::resource_manager_test::SetImportOutputAllocationFailureHook(RejectImportedOutputOnce);
        auto refused = LoadLocalCopy<Mesh>(resources, "allocation.fbx#Body");
        tye::resource_manager_test::SetImportOutputAllocationFailureHook(nullptr);
        auto recovered = LoadLocalCopy<Mesh>(resources, "allocation.fbx#Body");
        test.Check(!refused && refused.GetError().Code() == "resource.import_output_allocation_failed" &&
            recovered && recovered.Value().Vertices.size() == 5 &&
            events->Count("resource.importer_loaded") == before + 2,
            "a Host output OOM must return its preparation permit and allow unchanged-source direct retry");
        WriteText(config.AssetRoot / "dependency.fbx", "RETRY_IO\n");
        const auto temporary = LoadLocalCopy<Mesh>(resources, "dependency.fbx#Body");
        const auto retried = LoadLocalCopy<Mesh>(resources, "dependency.fbx#Body");
        test.Check(!temporary && temporary.GetError().Code() == "fake_fbx.temporary_io" && retried,
            "an unclassified temporary importer failure must retry without editing source or refreshing");
        WriteText(config.AssetRoot / "unknown.fbx", "FAIL\n");
        const auto unknownBefore = events->Count("resource.importer_loaded");
        auto unknownFirst = LoadLocalCopy<Mesh>(resources, "unknown.fbx#Body");
        auto unknownSecond = LoadLocalCopy<Mesh>(resources, "unknown.fbx#Body");
        const auto diagnostic = resources.InspectAsset("unknown.fbx");
        test.Check(!unknownFirst && !unknownSecond && diagnostic &&
            diagnostic.Value().LastErrorCode == "fake_fbx.intentional_failure" &&
            events->Count("resource.importer_loaded") == unknownBefore + 2,
            "unknown module errors retain diagnostics but do not become permanent content failures");
        WriteText(config.AssetRoot / "schema.fbx", "SCHEMAFAIL\n");
        const auto schemaBefore = events->Count("resource.importer_loaded");
        auto schemaFirst = LoadLocalCopy<Mesh>(resources, "schema.fbx#Body");
        auto schemaSecond = LoadLocalCopy<Mesh>(resources, "schema.fbx#Body");
        test.Check(!schemaFirst && !schemaSecond && schemaFirst.GetError().Code() == "resource.import_schema_mismatch" &&
            events->Count("resource.importer_loaded") == schemaBefore + 1,
            "Host-verified schema failures may be cached for an unchanged source and interpretation");
        test.Check(resources.Configure(config).IsSuccess(), "replace the interpretation domain after a deterministic failure");
        const auto interpretationBefore = events->Count("resource.importer_loaded");
        auto changedInterpretation = LoadLocalCopy<Mesh>(resources, "schema.fbx#Body");
        test.Check(!changedInterpretation && events->Count("resource.importer_loaded") == interpretationBefore + 1,
            "a new configuration/interpretation must not inherit an old deterministic failure cache");
        WriteText(config.AssetRoot / "schema.fbx", "6\n");
        auto corrected = LoadLocalCopy<Mesh>(resources, "schema.fbx#Body");
        test.Check(corrected && corrected.Value().Vertices.size() == 6,
            "new source content invalidates the prior schema failure");
    }
    const auto usage = ledger.Value()->Snapshot().Subsystems[tye::BudgetSubsystemIndex(tye::BudgetSubsystem::Resource)];
    test.Check(usage.ChargedBytes == 0 && usage.ReservedBytes == 0,
        "source failure classification and retry must return every Resource charge");
}

struct SourcePreparationQuotaProbe final {
    tye::resource_manager_test::PipelineLifecyclePhase Phase;
    std::binary_semaphore Entered{0}, Continue{0}, WatchReturned{0}, WatchContinue{0};
    std::atomic<bool> Armed{true}, PauseWatch{false}, TimedOut{false};
};
SourcePreparationQuotaProbe* ActiveSourceQuotaProbe = nullptr;
void HoldSourcePreparationQuota(tye::resource_manager_test::PipelineLifecyclePhase phase) noexcept {
    auto* probe = ActiveSourceQuotaProbe;
    if (!probe) return;
    if (phase == probe->Phase && probe->Armed.exchange(false)) {
        probe->Entered.release();
        if (!probe->Continue.try_acquire_for(std::chrono::seconds(3))) probe->TimedOut = true;
    }
    if (phase == tye::resource_manager_test::PipelineLifecyclePhase::WatcherPreparationReturned &&
        probe->PauseWatch.exchange(false)) {
        probe->WatchReturned.release();
        if (!probe->WatchContinue.try_acquire_for(std::chrono::seconds(3))) probe->TimedOut = true;
    }
}

void TestSharedSourcePreparationQuota(TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    using Phase = tye::resource_manager_test::PipelineLifecyclePhase;
    for (const auto phase : {Phase::SourceHashRead, Phase::ImporterOwnerReleasing, Phase::SourceInstancePrepared, Phase::SourceInputRead}) {
        const bool watcher = phase == Phase::SourceInputRead;
        ScopedDirectory directory(UniqueTestRoot());
        WriteText(directory.Path / "Assets/quota-a.fbx", "4\n");
        WriteText(directory.Path / "Assets/quota-b.fbx", "6\n");
        auto config = MakeConfig(directory, importer, primary, secondary);
        config.Updates.MaxConcurrentPrepares = 1;
        config.Updates.Watch = watcher; config.Updates.PollMilliseconds = 5;
        config.Representations.push_back({MeshStableTypeId,
            tye::MakeTypeId("test.quota.representation"), tye::MakeTypeId("test.quota.recipe"), "tye.fake.primary_data"});
        SourcePreparationQuotaProbe probe{phase}; probe.PauseWatch = watcher;
        auto events = std::make_unique<tye::EventLog>();
        {
            tye::ResourceManager resources(*events, tye::test::ExplicitResourceBudget());
            test.Check(tye::test::RegisterLocalResourceCodecs(resources).IsSuccess(), "register quota fixture native owners");
            std::optional<tye::Handle<Mesh>> old;
            if (!watcher) {
                test.Check(resources.Configure(config).IsSuccess(), "configure direct source quota");
                auto loaded = resources.LoadManaged<Mesh>("quota-a.fbx#Body");
                test.Check(loaded.IsSuccess(), "seed source quota published view");
                if (loaded) old = loaded.Value();
                WriteText(config.AssetRoot / "quota-a.fbx", "5\n");
            }
            ActiveSourceQuotaProbe = &probe;
            tye::resource_manager_test::SetPipelineLifecycleHook(HoldSourcePreparationQuota);
            if (watcher) test.Check(resources.Configure(config).IsSuccess(), "configure actual quota watcher");
            std::optional<tye::Result<tye::Handle<Mesh>>> first;
            std::thread loader;
            if (!watcher) loader = std::thread([&] { first.emplace(resources.Load<Mesh>("quota-a.fbx#Body")); });
            const bool entered = probe.Entered.try_acquire_for(std::chrono::seconds(2));
            const auto beforePending = resources.PendingResourceUpdateCount();
            auto refused = resources.Load<Mesh>("quota-b.fbx#Body");
            auto refusedManaged = resources.LoadManaged<Mesh>("quota-b.fbx#Body");
            const auto scan = resources.PrepareResourceUpdates();
            const std::string_view address = "quota-b.fbx#Body";
            TyeAbiResourceLoadRequestV1 input{}; input.StructSize = sizeof(input);
            input.Policy = TYE_ABI_RESOURCE_LOAD_INDEPENDENT; input.StableType = MeshStableTypeId;
            input.Address = {address.data(), address.size()};
            auto request = resources.DeclareScopedLoad(input);
            auto refusedScoped = request ? resources.PrepareScopedLoad(request.Value()) :
                tye::Result<void>::Failure("test.no_scope", "scope declaration failed");
            test.Check(entered && !refused && refused.GetError().Code() == "resource.prepare_busy" &&
                !refusedManaged && refusedManaged.GetError().Code() == "resource.prepare_busy" &&
                !scan && scan.GetError().Code() == "resource.prepare_busy" &&
                request && !refusedScoped && refusedScoped.GetError().Code() == "resource.prepare_busy" &&
                resources.PendingResourceUpdateCount() == beforePending,
                "watcher/direct/scoped source preparations must share one limit before I/O and preserve pending state on busy");
            if (old) {
                auto read = resources.Read(*old);
                test.Check(read && read.Value()->Vertices.size() == 4, "prepare saturation preserves the published payload");
            }
            probe.Continue.release();
            if (loader.joinable()) loader.join();
            if (watcher) test.Check(probe.WatchReturned.try_acquire_for(std::chrono::seconds(2)), "watcher completes its original batch");
            auto retry = resources.Load<Mesh>("quota-b.fbx#Body");
            const auto retryScoped = request ? resources.PrepareScopedLoad(request.Value()) :
                tye::Result<void>::Failure("test.no_scope", "scope declaration failed");
            if (probe.TimedOut || (!watcher && (!first || !*first)) || !retry || !retryScoped) {
                std::cerr << "quota phase=" << static_cast<unsigned>(phase) << " timeout=" << probe.TimedOut
                    << " first=" << (first && !*first ? first->GetError().Code() : std::string_view("ready"))
                    << " retry=" << (retry ? std::string_view("ready") : retry.GetError().Code())
                    << " scoped=" << (retryScoped ? std::string_view("ready") : retryScoped.GetError().Code()) << '\n';
            }
            test.Check(!probe.TimedOut && (watcher || (first && first->IsSuccess())) && retry && retryScoped,
                "real source return must release its permit, including importer/decode tails; pending candidates do not retain it");
            if (retry) static_cast<void>(resources.Release(retry.Value()));
            if (request) static_cast<void>(resources.ReleaseScopedLoad(request.Value()));
            resources.PumpScopedLoads();
            if (first && *first) static_cast<void>(resources.Release(first->Value()));
            if (old) static_cast<void>(resources.Release(*old));
            probe.WatchContinue.release();
            tye::resource_manager_test::SetPipelineLifecycleHook(nullptr);
        }
        ActiveSourceQuotaProbe = nullptr;
    }
}

void TestDeletionUsesReservedPreparation(TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    for (const bool unsupportedFile : {false, true}) {
        ScopedDirectory directory(UniqueTestRoot());
        auto config = MakeConfig(directory, importer, primary, secondary);
        config.Updates.MaxConcurrentPrepares = 1;
        WriteText(config.AssetRoot / "deleted-a.fbx", "4\n");
        WriteText(config.AssetRoot / "deleted-b.fbx", "6\n");
        auto ledger = tye::BudgetLedger::Create(tye::BudgetLedgerConfig::Defaults());
        test.Check(ledger.IsSuccess(), "create single-permit deletion budget");
        if (!ledger) continue;
        auto events = std::make_unique<tye::EventLog>();
        {
            tye::ResourceManager resources(*events, config, ledger.Value().get(), tye::test::LocalResourceCodecs());
            auto a = resources.LoadManaged<Mesh>("deleted-a.fbx#Body");
            auto b = resources.LoadManaged<Mesh>("deleted-b.fbx#Body");
            test.Check(a && b, "seed both observed managed sources before deletion");
            if (!a || !b) continue;
            std::filesystem::remove(config.AssetRoot / "deleted-a.fbx");
            std::filesystem::remove(config.AssetRoot / "deleted-b.fbx");
            if (unsupportedFile) WriteText(config.AssetRoot / "remaining.txt", "unsupported source\n");
            const auto prepared = resources.PrepareResourceUpdates();
            if (!prepared || prepared.Value().Failed || resources.PendingResourceUpdateCount() != 2) {
                std::cerr << "single-permit deletion: unsupported=" << unsupportedFile
                    << " pending=" << resources.PendingResourceUpdateCount();
                if (!prepared) std::cerr << ' ' << prepared.GetError().Code();
                else for (const auto& issue : prepared.Value().Issues) std::cerr << ' ' << issue.Code;
                std::cerr << '\n';
            }
            test.Check(prepared && prepared.Value().Failed == 0 && resources.PendingResourceUpdateCount() == 2,
                "an unused first preparation permit must admit deleted sources when no importable file remains");
            {
                const auto oldA = resources.Read(a.Value());
                const auto oldB = resources.Read(b.Value());
                test.Check(oldA && oldB && oldA.Value()->Vertices.size() == 4 && oldB.Value()->Vertices.size() == 6,
                    "deletion preparation must preserve the old published payloads");
            }
            std::size_t removed = 0;
            const auto commitDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            do {
                removed += resources.TryCommitResourceUpdatesAtEpochBoundary().RemovedSources;
                if (resources.PendingResourceUpdateCount() == 0) break;
                std::this_thread::yield();
            } while (std::chrono::steady_clock::now() < commitDeadline);
            test.Check(removed == 2 && resources.PendingResourceUpdateCount() == 0,
                "both deleted sources must publish with one shared preparation permit");
            resources.RetireCommittedResourceUpdates();
            static_cast<void>(resources.Release(a.Value()));
            static_cast<void>(resources.Release(b.Value()));
            const auto repeated = resources.PrepareResourceUpdates();
            test.Check(repeated && repeated.Value().Failed == 0 && resources.PendingResourceUpdateCount() == 0,
                "repeated deletion scan must return its original preparation permit");
        }
        const auto usage = ledger.Value()->Snapshot().Subsystems[tye::BudgetSubsystemIndex(tye::BudgetSubsystem::Resource)];
        test.Check(usage.ChargedBytes == 0 && usage.ReservedBytes == 0,
            "single-permit deletion and retirement return every original Resource charge");
    }
}

void TestPipelineIdentityExhaustion(TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    using tye::resource_manager_test::PipelineIdentity;
    constexpr auto maximum = std::numeric_limits<std::uint64_t>::max();
    for (unsigned scenario = 0; scenario != 3; ++scenario) {
        const bool deletion = scenario == 1;
        const auto kind = scenario == 2 ? PipelineIdentity::CandidateFile : PipelineIdentity::SourceObservation;
        ScopedDirectory directory(UniqueTestRoot());
        auto config = MakeConfig(directory, importer, primary, secondary);
        const std::array<const char*, 3> names{"identity.fbx", "second.fbx", "third.fbx"};
        for (unsigned index = 0; index < (deletion ? 3u : 1u); ++index)
            WriteText(config.AssetRoot / names[index], "4\n");
        auto made = tye::BudgetLedger::Create(tye::BudgetLedgerConfig::Defaults());
        test.Check(made.IsSuccess(), "create original pipeline identity budget");
        if (!made) continue;
        tye::EventLog events;
        {
            tye::ResourceManager resources(events, config, made.Value().get(), tye::test::LocalResourceCodecs());
            std::vector<tye::Handle<Mesh>> handles;
            std::vector<std::filesystem::path> cachePaths;
            for (unsigned index = 0; index < (deletion ? 3u : 1u); ++index) {
                auto loaded = resources.LoadManaged<Mesh>(std::string(names[index]) + "#Body");
                test.Check(loaded.IsSuccess(), "load original managed source before final identity injection");
                if (loaded) handles.push_back(loaded.Value());
                auto inspected = resources.InspectAsset(names[index]);
                if (inspected) cachePaths.push_back(inspected.Value().CachePath);
            }
            if (handles.size() != (deletion ? 3u : 1u) || cachePaths.size() != handles.size()) {
                test.Check(false, "pipeline identity fixture requires original handles and cache paths");
                continue;
            }
            auto baseline = resources.InspectAsset(names[0]);
            test.Check(baseline.IsSuccess(), "inspect original cache ownership path");
            if (!baseline) continue;
            auto previousFile = baseline.Value().CachePath;
            previousFile += ".candidate." + std::to_string(maximum - 1);
            auto finalFile = baseline.Value().CachePath;
            finalFile += ".candidate." + std::to_string(maximum);
            test.Check(tye::resource_manager_test::SeedNextPipelineIdentityForTesting(resources, kind, maximum - 1) &&
                !tye::resource_manager_test::SeedNextPipelineIdentityForTesting(resources, kind, 0) &&
                !tye::resource_manager_test::SeedNextPipelineIdentityForTesting(resources, kind, maximum - 2),
                "pipeline identity injection must only advance the original live counter");
            const auto commit = [&] {
                std::size_t changed = 0;
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
                do {
                    const auto report = resources.TryCommitResourceUpdatesAtEpochBoundary();
                    changed += report.CommittedSources + report.RemovedSources;
                    resources.RetireCommittedResourceUpdates();
                    if (resources.PendingResourceUpdateCount() == 0) break;
                    std::this_thread::yield();
                } while (std::chrono::steady_clock::now() < deadline);
                return changed;
            };
            for (unsigned round = 0; round != 2; ++round) {
                if (deletion) std::filesystem::remove(config.AssetRoot / names[round]);
                else WriteText(config.AssetRoot / names[0], round == 0 ? "5\n" : "6\n");
                const auto prepared = resources.PrepareResourceUpdates();
                if (!prepared || prepared.Value().Failed != 0) {
                    std::cerr << "pipeline final identity: scenario=" << scenario << " round=" << round;
                    if (!prepared) std::cerr << ' ' << prepared.GetError().Code();
                    else for (const auto& issue : prepared.Value().Issues) std::cerr << ' ' << issue.Code;
                    std::cerr << '\n';
                }
                test.Check(prepared && prepared.Value().Failed == 0 && resources.PendingResourceUpdateCount() == 1,
                    "pipeline must prepare each final representable identity once");
                if (!prepared || prepared.Value().Failed != 0) break;
                if (scenario == 2)
                    test.Check(std::filesystem::exists(round == 0 ? previousFile : finalFile),
                        "candidate ownership must use the original MAX-1/MAX file path");
                if (deletion) {
                    test.Check(commit() == 1 && !resources.Read(handles[round]),
                        "final deletion identity must publish before retiring its original payload");
                    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
                    while (std::filesystem::exists(cachePaths[round]) && std::chrono::steady_clock::now() < deadline) {
                        resources.RetireCommittedResourceUpdates();
                        std::this_thread::yield();
                    }
                    test.Check(!std::filesystem::exists(cachePaths[round]),
                        "the original MAX deletion tombstone must remove its own cache file");
                } else {
                    const auto original = resources.Read(handles[0]);
                    test.Check(original && original.Value()->Vertices.size() == 4,
                        "preparing or superseding final identities changed the active payload early");
                }
            }
            if (!deletion) {
                test.Check(commit() == 1, "the final prepared source must remain publishable after issuance exhaustion");
                const auto finalValue = resources.Read(handles[0]);
                test.Check(finalValue && finalValue.Value()->Vertices.size() == 6,
                    "final source publication adopted a superseded candidate");
                // Wait for the actual original maintenance operation before
                // observing a newer source, which may correctly stale a Promote.
                const std::string bytes = "6\n";
                const auto expectedHash = tye::service::Sha256(std::as_bytes(std::span(bytes)));
                bool promoted = false;
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
                do {
                    resources.RetireCommittedResourceUpdates();
                    const auto package = tye::service::ReadResourcePackage(cachePaths[0]);
                    promoted = package && package.Value().SourceHash == expectedHash;
                    if (promoted) break;
                    std::this_thread::yield();
                } while (std::chrono::steady_clock::now() < deadline);
                test.Check(promoted, "MAX source/candidate identity must reach its actual published cache bytes");
            }
            test.Check(!tye::resource_manager_test::SeedNextPipelineIdentityForTesting(resources, kind, maximum) &&
                !tye::resource_manager_test::SeedNextPipelineIdentityForTesting(resources, kind, 1),
                "pipeline injection reopened an exhausted identity namespace");
            if (deletion) std::filesystem::remove(config.AssetRoot / names[2]);
            else WriteText(config.AssetRoot / names[0], "7\n");
            for (unsigned repeat = 0; repeat != 2; ++repeat) {
                const auto rejected = resources.PrepareResourceUpdates();
                const std::string_view expected = scenario == 2 ? "resource.candidate_file_id_exhausted" :
                    "resource.source_generation_exhausted";
                test.Check(rejected && std::any_of(rejected.Value().Issues.begin(), rejected.Value().Issues.end(),
                    [&](const auto& issue) { return issue.Code == expected; }) &&
                    resources.PendingResourceUpdateCount() == 0,
                    "repeated pipeline identity exhaustion must fail closed without reviving a pending candidate");
                const auto retained = resources.Read(handles[deletion ? 2 : 0]);
                test.Check(retained && retained.Value()->Vertices.size() == (deletion ? 4u : 6u),
                    "identity exhaustion changed a still-published original payload");
            }
            if (!deletion) {
                WriteText(config.AssetRoot / names[0], "6\n");
                auto unchanged = LoadLocalCopy<Mesh>(resources, "identity.fbx#Body");
                test.Check(unchanged && unchanged.Value().Vertices.size() == 6,
                    "identity exhaustion rejected an unchanged admitted artifact");
            }
            for (const auto handle : handles) static_cast<void>(resources.Release(handle));
            const auto cleanupDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while ((std::filesystem::exists(previousFile) || std::filesystem::exists(finalFile)) &&
                   std::chrono::steady_clock::now() < cleanupDeadline) {
                resources.RetireCommittedResourceUpdates();
                std::this_thread::yield();
            }
            test.Check(!std::filesystem::exists(previousFile) && !std::filesystem::exists(finalFile),
                "superseded/final candidate files outlived their original cleanup owners");
            test.Check(resources.PrepareHostShutdown(cleanupDeadline).IsSuccess(),
                "pipeline identity exhaustion blocked the original physical shutdown");
        }
        const auto settled = made.Value()->Snapshot();
        test.Check(settled.Global.ReservedBytes == 0 && settled.Global.ChargedBytes == 0,
            "pipeline identity retirement did not return the original shared budget");
        std::cout << "pipeline_identity_scenario=" << scenario << " settled_bytes="
            << settled.Global.ChargedBytes + settled.Global.ReservedBytes << '\n';
    }
}

void TestConfigurationPathBytes(TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    for (unsigned field = 0; field != 4; ++field) for (const bool suffix : {false, true}) {
        ScopedDirectory directory(UniqueTestRoot());
        auto valid = MakeConfig(directory, importer, primary, secondary);
        WriteText(valid.AssetRoot / "path-bytes.fbx", "5\n");
        auto malformed = valid;
        auto& path = field == 0 ? malformed.AssetRoot : field == 1 ? malformed.CacheRoot :
            field == 2 ? malformed.Importers.front().LibraryPath : malformed.DataCatalogs.front().LibraryPath;
        auto bytes = path.native();
        bytes.push_back(std::filesystem::path::value_type{});
        if (suffix) bytes += std::filesystem::path("ignored-suffix").native();
        path = std::filesystem::path(bytes);
        auto made = tye::BudgetLedger::Create(tye::BudgetLedgerConfig::Defaults());
        test.Check(made.IsSuccess(), "create configuration path byte budget");
        if (!made) continue;
        tye::EventLog events;
        {
            tye::ResourceManager resources(events, made.Value().get());
            test.Check(tye::test::RegisterLocalResourceCodecs(resources).IsSuccess(), "register path byte codecs");
            auto prepared = resources.PrepareStartupConfiguration(malformed);
            const auto expected = field == 0 ? "resource.asset_root_invalid" : field == 1 ? "resource.engine_root_invalid" :
                field == 2 ? "resource.importer_path_invalid" : "resource.catalog_path_invalid";
            if (prepared || prepared.GetError().Code() != expected)
                std::cerr << "configuration NUL path: field=" << field << " suffix=" << suffix
                    << " accepted=" << bool(prepared) << " code="
                    << (prepared ? std::string_view("accepted") : prepared.GetError().Code()) << '\n';
            test.Check(!prepared && prepared.GetError().Code() == expected,
                "configuration must reject complete native NUL path bytes before normalization or module entry");
            if (prepared) {
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
                auto aborted = prepared.Value().TryAbort(deadline);
                while (aborted && aborted.Value().RetirementPending && std::chrono::steady_clock::now() < deadline) {
                    std::this_thread::yield();
                    aborted = prepared.Value().TryAbort(deadline);
                }
                test.Check(aborted && !aborted.Value().RetirementPending, "invalid path probe returns its original configuration owners");
            }
            auto configured = resources.Configure(valid);
            auto value = configured ? resources.Load<Mesh>("path-bytes.fbx#Body") :
                tye::Result<tye::Handle<Mesh>>::Failure(configured.GetError());
            auto read = value ? resources.Read(value.Value()) :
                tye::Result<tye::LockedResourceRead<Mesh>>::Failure(value.GetError());
            test.Check(configured && read && read.Value()->Vertices.size() == 5,
                "valid configuration and source load recover after the same input's NUL rejection");
            if (value) static_cast<void>(resources.Release(value.Value()));
        }
        const auto usage = made.Value()->Snapshot().Subsystems[tye::BudgetSubsystemIndex(tye::BudgetSubsystem::Resource)];
        test.Check(usage.ChargedBytes == 0 && usage.ReservedBytes == 0, "configuration byte rejection returns its original Resource charges");
    }
}

void TestImportOutputBudgetAdmission(TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    ScopedDirectory directory(UniqueTestRoot());
    WriteText(directory.Path / "Assets/large-output.fbx", "65536\n");
    struct RestoreFixtureLimit final {
        std::optional<std::string> Original;
        static void Set(const char* value) {
#if defined(_WIN32)
            ::_putenv_s("TYE_TEST_VIEW_BENCHMARK", value ? value : "");
#else
            if (value) ::setenv("TYE_TEST_VIEW_BENCHMARK", value, 1);
            else ::unsetenv("TYE_TEST_VIEW_BENCHMARK");
#endif
        }
        RestoreFixtureLimit() {
            if (const auto* value = std::getenv("TYE_TEST_VIEW_BENCHMARK")) Original = value;
            Set("1");
        }
        ~RestoreFixtureLimit() {
            Set(Original ? Original->c_str() : nullptr);
        }
    } restoreFixtureLimit;
    auto made = tye::BudgetLedger::Create(tye::BudgetLedgerConfig::Defaults());
    test.Check(made.IsSuccess(), "create import-output ledger");
    if (!made) return;
    auto events = std::make_unique<tye::EventLog>();
    const auto resourceIndex = tye::BudgetSubsystemIndex(tye::BudgetSubsystem::Resource);
    {
        auto config = MakeConfig(directory, importer, primary, secondary);
        tye::ResourceManager resources(*events, config, made.Value().get(), tye::test::LocalResourceCodecs());
        const auto baseline = made.Value()->Snapshot().Subsystems[resourceIndex];
        const auto available = baseline.Limits.AdmissionLimit - baseline.ChargedBytes - baseline.ReservedBytes;
        auto pressure = made.Value()->Reserve({tye::BudgetSubsystem::Resource,
            tye::BudgetAdmissionCategory::Ordinary, tye::BudgetValueKind::Known, available - 128 * 1024});
        test.Check(pressure.IsSuccess(), "reserve import-output pressure");
        if (!pressure) return;
        auto refused = LoadLocalCopy<Mesh>(resources, "large-output.fbx#Body");
        const auto cache = tye::service::ResourceCachePath(config.CacheRoot, "large-output.fbx");
        test.Check(!refused && refused.GetError().Code() == "budget.admission_limit_exceeded" &&
            !std::filesystem::exists(cache) && resources.CountActive() == 0 &&
            resources.PendingResourceUpdateCount() == 0,
            "import output admission must reject before writing a cache or publishing an instance");
        pressure.Value() = {};
        auto recovered = LoadLocalCopy<Mesh>(resources, "large-output.fbx#Body");
        test.Check(recovered && recovered.Value().Vertices.size() == 65536,
            "output budget rejection must not become a cached bad-source error");
        // The same byte reservation must cover the import-to-artifact handoff.
        test.Check(made.Value()->Snapshot().Subsystems[resourceIndex].ChargedBytes > 0,
            "published import output must retain its original Resource charge");
    }
    const auto final = made.Value()->Snapshot().Subsystems[resourceIndex];
    test.Check(final.ChargedBytes == 0 && final.ReservedBytes == 0,
        "import-output bytes and handoff metadata must refund exactly after their owners retire");
}

void TestRejectedCacheLayoutReimports(TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    for (const bool budgetPressure : {false, true}) {
        ScopedDirectory directory(UniqueTestRoot());
        WriteText(directory.Path / "Assets/layout.fbx", "5\n");
        auto config = MakeConfig(directory, importer, primary, secondary);
        auto made = tye::BudgetLedger::Create(tye::BudgetLedgerConfig::Defaults());
        if (!made) { test.Check(false, "create cache-layout ledger"); return; }
        auto events = std::make_unique<tye::EventLog>();
        const auto cache = tye::service::ResourceCachePath(config.CacheRoot, "layout.fbx");
        {
            tye::ResourceManager resources(*events, config, made.Value().get(), tye::test::LocalResourceCodecs());
            const auto absent = resources.InspectAsset("layout.fbx");
            test.Check(absent && absent.Value().State == tye::AssetState::Stale &&
                !std::filesystem::exists(cache) && events->Count("resource.importer_loaded") == 0,
                "inspection before the first import must retain the normal missing-cache state without importing");
            auto first = LoadLocalCopy<Mesh>(resources, "layout.fbx#Body");
            test.Check(first && first.Value().Vertices.size() == 5, "prepare real source and cache for layout recovery");
        }
        auto cached = tye::service::ReadResourcePackage(cache);
        if (!cached || cached.Value().Entries.empty()) { test.Check(false, "read real cache fixture"); return; }
        Mesh poisoned;
        poisoned.Vertices.resize(99);
        poisoned.Label = "overlapping-cache-only";
        tye::resource_author::EncodedWriter encoded;
        TyeResourceError error{};
        test.Check(tye::test::LocalResourceCodecs()[0].Data->Serialize(&poisoned, encoded, &error) != 0,
            "encode checksum-valid poison for rejected cache fixture");
        auto& package = cached.Value();
        const auto body = std::find_if(package.Entries.begin(), package.Entries.end(),
            [](const auto& entry) { return entry.Name == "Body"; });
        if (body == package.Entries.end()) { test.Check(false, "find real Body metadata"); return; }
        auto entry = *body;
        entry.Payload = encoded.Bytes;
        package.Entries = {entry, entry};
        package.Entries[1].Name = "Alias";
        test.Check(tye::service::WriteResourcePackageAtomically(cache, package).IsSuccess(), "write valid catalog/cache metadata");
        auto raw = tye::service::ReadBinaryFile(cache);
        if (!raw) { test.Check(false, "read encoded alias cache"); return; }
        auto bytes = std::move(raw).Value();
        const auto tableEnd = bytes.size() - 2 * entry.Payload.size();
        const auto lastOffset = tableEnd - 2 * sizeof(std::uint64_t) - tye::service::ResourceDigest{}.size();
        for (std::size_t i = 0; i < sizeof(std::uint64_t); ++i)
            bytes[lastOffset + i] = static_cast<std::byte>((static_cast<std::uint64_t>(tableEnd) >> (8 * i)) & 0xffu);
        bytes.resize(tableEnd + entry.Payload.size());
        {
            std::ofstream output(cache, std::ios::binary | std::ios::trunc);
            output.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
            test.Check(bool(output), "install only the malformed on-disk extent layout");
        }
        const auto rejected = tye::service::ReadResourcePackage(cache);
        test.Check(!rejected && rejected.GetError().Code() == "resource.cache_payload_overlap",
            "cache-layout policy must reject valid checksums/schema with shared payload regions");
        const auto resourceIndex = tye::BudgetSubsystemIndex(tye::BudgetSubsystem::Resource);
        {
            tye::ResourceManager resources(*events, config, made.Value().get(), tye::test::LocalResourceCodecs());
            const auto cacheBefore = tye::service::Sha256File(cache);
            const auto importsBefore = events->Count("resource.importer_loaded");
            const auto inspection = resources.InspectAsset("layout.fbx");
            const auto cacheAfter = tye::service::Sha256File(cache);
            test.Check(!inspection && inspection.GetError().Code() == rejected.GetError().Code() &&
                inspection.GetError().Message() == rejected.GetError().Message() &&
                cacheBefore && cacheAfter && cacheBefore.Value() == cacheAfter.Value() &&
                events->Count("resource.importer_loaded") == importsBefore &&
                resources.CountActive() == 0 && resources.PendingResourceUpdateCount() == 0,
                "disk-only inspection must return the original cache layout error without importing or repairing the cache");
            if (!budgetPressure) {
                const auto source = config.AssetRoot / "layout.fbx";
                const auto backup = config.AssetRoot / "layout-source.backup";
                std::filesystem::rename(source, backup);
                const auto unavailable = LoadLocalCopy<Mesh>(resources, "layout.fbx#Body");
                std::filesystem::rename(backup, source);
                test.Check(!unavailable && unavailable.GetError().Code() == "resource.file_open_failed" &&
                    resources.CountActive() == 0 && resources.PendingResourceUpdateCount() == 0,
                    "missing source must preserve its structured error without adopting malformed cached data");
            }
            if (budgetPressure) {
                const auto usage = made.Value()->Snapshot().Subsystems[resourceIndex];
                const auto available = usage.Limits.AdmissionLimit - usage.ChargedBytes - usage.ReservedBytes;
                auto pressure = made.Value()->Reserve({tye::BudgetSubsystem::Resource, tye::BudgetAdmissionCategory::Ordinary,
                    tye::BudgetValueKind::Known, available});
                test.Check(pressure.IsSuccess(), "hold remaining resource capacity during invalid-cache fallback");
                if (!pressure) return;
                auto refused = LoadLocalCopy<Mesh>(resources, "layout.fbx#Body");
                test.Check(!refused && resources.CountActive() == 0 && resources.PendingResourceUpdateCount() == 0,
                    "rejected cache must not publish poisoned payloads while reimport is budget-blocked");
                pressure.Value() = {};
            }
            auto recovered = LoadLocalCopy<Mesh>(resources, "layout.fbx#Body");
            const auto repaired = tye::service::ReadResourcePackage(cache);
            test.Check(recovered && recovered.Value().Vertices.size() == 5 && repaired &&
                std::none_of(repaired.Value().Entries.begin(), repaired.Value().Entries.end(),
                    [](const auto& value) { return value.Name == "Alias"; }),
                "invalid layout must reimport the real source and rewrite canonical cache, including after budget retry");
            if (repaired) {
                {
                    std::ofstream output(cache, std::ios::binary | std::ios::trunc);
                    output.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
                    test.Check(bool(output), "replace only the disk copy after publishing a valid Artifact");
                }
                const auto imports = events->Count("resource.importer_loaded");
                const auto memoryInspection = resources.InspectAsset("layout.fbx");
                test.Check(memoryInspection && memoryInspection.Value().State == tye::AssetState::Current &&
                    events->Count("resource.importer_loaded") == imports,
                    "inspection must keep using the current immutable Artifact when its disk copy is corrupt");
                test.Check(tye::service::WriteResourcePackageAtomically(cache, repaired.Value()).IsSuccess(),
                    "restore the canonical cache for disk-only inspection recovery");
            }
        }
        {
            tye::ResourceManager resources(*events, config, made.Value().get(), tye::test::LocalResourceCodecs());
            const auto imports = events->Count("resource.importer_loaded");
            const auto inspection = resources.InspectAsset("layout.fbx");
            test.Check(inspection && inspection.Value().State == tye::AssetState::Current &&
                !inspection.Value().Subresources.empty() && events->Count("resource.importer_loaded") == imports &&
                resources.CountActive() == 0 && resources.PendingResourceUpdateCount() == 0,
                "repaired disk cache must be inspectable without importing or publishing an instance");
        }
        const auto usage = made.Value()->Snapshot().Subsystems[resourceIndex];
        test.Check(usage.ChargedBytes == 0 && usage.ReservedBytes == 0,
            "cache-layout failure, pressure and recovery must return all original reservations");
    }
}

void TestSupersededCandidateCleanupBackpressure(TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    ScopedDirectory directory(UniqueTestRoot());
    WriteText(directory.Path / "Assets/cleanup-a.fbx", "4\n");
    WriteText(directory.Path / "Assets/cleanup-b.fbx", "4\n");
    auto config = MakeConfig(directory, importer, primary, secondary);
    config.Updates.MaxCacheMaintenanceOperations = 1;
    auto events = std::make_unique<tye::EventLog>();
    RegistryBarrier barrier;
    ActivePipelineBarrier = &barrier;
    tye::resource_manager_test::SetPipelineServiceHook(BlockPipelineService);
    std::filesystem::path previousCandidate;
    struct ResetHook final {
        ~ResetHook() {
            tye::resource_manager_test::SetPipelineServiceHook(nullptr);
            ActivePipelineBarrier = nullptr;
        }
    } resetHook;
    {
        tye::ResourceManager resources(*events, config, tye::test::ExplicitResourceBudget(), tye::test::LocalResourceCodecs());
        struct ReleaseWorker final {
            RegistryBarrier& Barrier;
            bool Released = false;
            void Release() {
                if (!Released) { Barrier.Release.count_down(); Released = true; }
                tye::resource_manager_test::SetPipelineServiceHook(nullptr);
            }
            ~ReleaseWorker() { Release(); }
        } worker{barrier};
        barrier.Locked.wait();
        auto first = resources.LoadManaged<Mesh>("cleanup-a.fbx#Body");
        auto second = resources.LoadManaged<Mesh>("cleanup-b.fbx#Body");
        test.Check(first && second, "seed cleanup backpressure sources");
        if (!first || !second) return;
        WriteText(directory.Path / "Assets/cleanup-b.fbx", "5\n");
        const auto queued = resources.PrepareResourceUpdates();
        const auto committed = resources.TryCommitResourceUpdatesAtEpochBoundary();
        test.Check(queued && committed.CommittedSources == 1, "fill the original maintenance ring");
        resources.RetireCommittedResourceUpdates();
        WriteText(directory.Path / "Assets/cleanup-a.fbx", "5\n");
        const auto old = resources.PrepareResourceUpdates();
        const auto prefix = tye::service::ResourceCachePath(config.CacheRoot, "cleanup-a.fbx").string() + ".candidate.";
        for (const auto& entry : std::filesystem::recursive_directory_iterator(config.CacheRoot))
            if (entry.path().string().starts_with(prefix)) previousCandidate = entry.path();
        test.Check(old && !previousCandidate.empty(), "retain the unpublished source candidate");
        WriteText(directory.Path / "Assets/cleanup-a.fbx", "6\n");
        const auto newer = resources.PrepareResourceUpdates();
        test.Check(newer && newer.Value().Superseded == 1 &&
            !previousCandidate.empty() && !std::filesystem::exists(previousCandidate),
            "full maintenance ring must retain and reclaim the superseded candidate at its original off-lock retirement");
        worker.Release();
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (resources.PendingResourceUpdateCount() && std::chrono::steady_clock::now() < until) {
            static_cast<void>(resources.TryCommitResourceUpdatesAtEpochBoundary());
            resources.RetireCommittedResourceUpdates();
            std::this_thread::yield();
        }
        {
            auto current = resources.Read(first.Value());
            test.Check(current && current.Value()->Vertices.size() == 6 && resources.PendingResourceUpdateCount() == 0,
                "cleanup backpressure must preserve the new source publication");
        }
        static_cast<void>(resources.Release(first.Value()));
        static_cast<void>(resources.Release(second.Value()));
    }
    ActivePipelineBarrier = nullptr;
    test.Check(!previousCandidate.empty() && !std::filesystem::exists(previousCandidate),
        "Host shutdown must not leave the superseded candidate silently orphaned");
}

void TestSourceInputBudget(TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    ScopedDirectory directory(UniqueTestRoot());
    constexpr std::size_t sourceBytes=256*1024;
    std::string source(sourceBytes,' ');source[0]='4';source[1]='\n';
    for(unsigned i=0;i<12;++i)
        WriteText(directory.Path/"Assets"/("input-"+std::to_string(i)+".fbx"),source);
    auto config=MakeConfig(directory,importer,primary,secondary);
    config.Updates.MaxPendingObjectBytes = 1;
    config.Updates.MaxPendingObjectBytesPerSource = 1;
    auto limits=tye::BudgetLedgerConfig::Defaults();
    constexpr auto resourceIndex=tye::BudgetSubsystemIndex(tye::BudgetSubsystem::Resource);
    limits.Subsystems[resourceIndex]={1024*1024,2*1024*1024,3*1024*1024};
    auto budget=tye::BudgetLedger::Create(limits);
    if(!budget){test.Check(false,"source input budget fixture");return;}
    tye::EventLog events;
    {
        tye::ResourceManager resources(events,config,budget.Value().get(),tye::test::LocalResourceCodecs());
        const auto baseline=budget.Value()->Snapshot().Subsystems[resourceIndex].ChargedBytes;
        auto rejected=resources.PrepareResourceUpdates();
        const auto after=budget.Value()->Snapshot().Subsystems[resourceIndex];
        test.Check(rejected && rejected.Value().Failed==12 && rejected.Value().ModulesLoaded==1 &&
            after.ChargedBytes==baseline && after.HighWaterBytes>=baseline+sourceBytes &&
            after.HighWaterBytes<baseline+2*sourceBytes,
            "scan inputs must be charged before allocation, processed one at a time, and refunded on rejection");
        // A source larger than the Resource account must be refused before
        // allocating its bytes; the old published state and retry remain usable.
        const auto oversized=directory.Path/"Assets/oversized.fbx";
        WriteText(oversized,"4\n");std::filesystem::resize_file(oversized,3*1024*1024);
        const auto failures=after.AdmissionRejections+after.HardLimitRejections;
        rejected=resources.PrepareResourceUpdates();
        const auto limited=budget.Value()->Snapshot().Subsystems[resourceIndex];
        test.Check(rejected && rejected.Value().Failed==13 && limited.ChargedBytes==baseline &&
            limited.AdmissionRejections+limited.HardLimitRejections>failures,
            "oversized source input bypassed budget admission or leaked a reservation");
        std::filesystem::remove(oversized);
        auto recovered=LoadLocalCopy<Mesh>(resources,"input-0.fbx#Body");
        test.Check(recovered && recovered.Value().Vertices.size()==4,
            "budget rejection poisoned a later direct source load");
    }
    test.Check(budget.Value()->Snapshot().Subsystems[resourceIndex].ChargedBytes==0,
        "source input and artifact charges must return at manager shutdown");
}

void TestUnchangedAuditUnderPressure(TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    ScopedDirectory directory(UniqueTestRoot());
    std::string source(512 * 1024, ' '); source[0] = '5'; source[1] = '\n';
    const auto path = directory.Path / "Assets/audit.fbx";
    WriteText(path, source);
    auto config = MakeConfig(directory, importer, primary, secondary);
    config.Updates.Watch = false;
    auto budget = tye::BudgetLedger::Create(tye::BudgetLedgerConfig::Defaults());
    if (!budget) { test.Check(false, "create streaming audit budget"); return; }
    tye::EventLog events;
    tye::ResourceManager resources(events, config, budget.Value().get(), tye::test::LocalResourceCodecs());
    auto original = LoadLocalCopy<Mesh>(resources, "audit.fbx#Body");
    const auto index = tye::BudgetSubsystemIndex(tye::BudgetSubsystem::Resource);
    const auto usage = budget.Value()->Snapshot().Subsystems[index];
    const auto available = usage.Limits.AdmissionLimit - usage.ChargedBytes - usage.ReservedBytes;
    auto pressure = budget.Value()->Reserve({tye::BudgetSubsystem::Resource, tye::BudgetAdmissionCategory::Ordinary,
        tye::BudgetValueKind::Known, available - 128 * 1024});
    if (!pressure) { test.Check(false, "admit streaming audit pressure"); return; }
    auto audit = resources.PrepareResourceUpdates();
    test.Check(original && original.Value().Vertices.size() == 5 && audit && audit.Value().Failed == 0 &&
        audit.Value().Prepared == 0 && resources.PendingResourceUpdateCount() == 0,
        "unchanged source audit allocated a full input buffer under pressure");
    source[0] = '6'; WriteText(path, source);
    auto refused = resources.PrepareResourceUpdates();
    test.Check(refused && refused.Value().Failed == 1 && resources.PendingResourceUpdateCount() == 0,
        "changed source bypassed its full-buffer admission after streaming audit");
    pressure.Value() = {};
    auto retry = LoadLocalCopy<Mesh>(resources, "audit.fbx#Body");
    test.Check(retry && retry.Value().Vertices.size() == 6,
        "source buffer rejection poisoned retry after pressure was removed");
}

PreparationExitBarrier* ActiveSourceHashBarrier = nullptr;
void HoldSourceHash(tye::resource_manager_test::PipelineLifecyclePhase phase) noexcept {
    if (phase != tye::resource_manager_test::PipelineLifecyclePhase::SourceHashRead) return;
    auto* barrier = ActiveSourceHashBarrier;
    if (barrier && barrier->Armed.exchange(false)) {
        barrier->Entered.release();
        if (!barrier->Continue.try_acquire_for(std::chrono::seconds(5))) barrier->TimedOut = true;
    }
}

void TestDirectSourceHashInterleaving(TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    for (bool changed : {false, true}) {
        ScopedDirectory directory(UniqueTestRoot());
        const auto source = directory.Path / "Assets/hash-race.fbx";
        WriteText(source, "5\n");
        auto config = MakeConfig(directory, importer, primary, secondary);
        config.Updates.Watch = false;
        tye::EventLog events;
        tye::ResourceManager resources(events, config, tye::test::ExplicitResourceBudget(), tye::test::LocalResourceCodecs());
        auto original = LoadLocalCopy<Mesh>(resources, "hash-race.fbx#Body");
        test.Check(original.IsSuccess(), "initialize hash interleaving artifact");
        PreparationExitBarrier barrier;
        ActiveSourceHashBarrier = &barrier;
        tye::resource_manager_test::SetPipelineLifecycleHook(&HoldSourceHash);
        std::optional<tye::Result<Mesh>> late;
        std::thread reader([&] { late.emplace(LoadLocalCopy<Mesh>(resources, "hash-race.fbx#Body")); });
        const bool entered = barrier.Entered.try_acquire_for(std::chrono::seconds(2));
        const bool unlocked = entered && tye::resource_manager_test::TryWithCodecPublicationMutex(resources,
            tye::resource_manager_test::CodecPublicationMutex::Pipeline, +[](void*) noexcept {}, nullptr);
        std::optional<tye::Result<Mesh>> peer;
        if (unlocked) {
            if (changed) WriteText(source, "6\n");
            peer.emplace(LoadLocalCopy<Mesh>(resources, "hash-race.fbx#Body"));
        }
        barrier.Continue.release(); reader.join();
        tye::resource_manager_test::SetPipelineLifecycleHook(nullptr);
        ActiveSourceHashBarrier = nullptr;
        test.Check(entered && unlocked && !barrier.TimedOut && peer && *peer &&
            peer->Value().Vertices.size() == (changed ? 6u : 5u),
            "direct source hashing held PipelineMutex or blocked an independent acquisition");
        test.Check(late && (changed ? (!*late && late->GetError().Code() == "resource.prepare_superseded") :
            (late->IsSuccess() && late->Value().Vertices.size() == 5)),
            "late source hash overwrote a newer observation or rejected an unchanged peer");
        auto current = LoadLocalCopy<Mesh>(resources, "hash-race.fbx#Body");
        test.Check(current && current.Value().Vertices.size() == (changed ? 6u : 5u) &&
            resources.PendingResourceUpdateCount() == 0, "hash interleaving poisoned the current artifact or retry");
    }
}

PreparationExitBarrier* ActiveImportHashBarrier = nullptr;
tye::resource_manager_test::PipelineLifecyclePhase ImportHashBarrierPhase;
void HoldFinalImportHash(tye::resource_manager_test::PipelineLifecyclePhase phase) noexcept {
    if (phase != ImportHashBarrierPhase) return;
    auto* barrier = ActiveImportHashBarrier;
    if (barrier && barrier->Armed.exchange(false)) {
        barrier->Entered.release();
        if (!barrier->Continue.try_acquire_for(std::chrono::seconds(5))) barrier->TimedOut = true;
    }
}

void TestFinalImportHashInterleaving(TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    for (const unsigned mode : {0u, 1u, 2u}) {
        ScopedDirectory directory(UniqueTestRoot());
        const auto source = directory.Path / "Assets/final-hash.fbx";
        WriteText(source, "5\n");
        auto config = MakeConfig(directory, importer, primary, secondary);
        config.Updates.Watch = false;
        auto ledger = tye::BudgetLedger::Create(tye::BudgetLedgerConfig::Defaults());
        if (!ledger) { test.Check(false, "create final import hash budget"); return; }
        {
            tye::EventLog events;
            tye::ResourceManager resources(events, config, ledger.Value().get(), tye::test::LocalResourceCodecs());
            PreparationExitBarrier barrier;
            ActiveImportHashBarrier = &barrier;
            ImportHashBarrierPhase = mode == 2 ?
                tye::resource_manager_test::PipelineLifecyclePhase::SourceImportHashStarted :
                tye::resource_manager_test::PipelineLifecyclePhase::SourceImportHashRead;
            tye::resource_manager_test::SetPipelineLifecycleHook(&HoldFinalImportHash);
            std::optional<tye::Result<Mesh>> late;
            std::jthread reader([&] { late.emplace(LoadLocalCopy<Mesh>(resources, "final-hash.fbx#Body")); });
            const bool entered = barrier.Entered.try_acquire_for(std::chrono::seconds(2));
            const bool unlocked = entered && tye::resource_manager_test::TryWithCodecPublicationMutex(resources,
                tye::resource_manager_test::CodecPublicationMutex::Pipeline, +[](void*) noexcept {}, nullptr);
            std::optional<tye::Result<Mesh>> peer;
            bool configurationRejected = false;
            if (unlocked) {
                if (mode == 2) {
                    const auto generation = tye::resource_manager_test::ConfigurationGeneration(resources);
                    const auto configured = resources.Configure(config);
                    configurationRejected = !configured && configured.GetError().Code() == "resource.configuration_busy" &&
                        tye::resource_manager_test::ConfigurationGeneration(resources) == generation;
                } else {
                    if (mode == 1) WriteText(source, "6\n");
                    peer.emplace(LoadLocalCopy<Mesh>(resources, "final-hash.fbx#Body"));
                }
            }
            barrier.Continue.release();
            reader.join();
            tye::resource_manager_test::SetPipelineLifecycleHook(nullptr);
            ActiveImportHashBarrier = nullptr;
            test.Check(entered && unlocked && !barrier.TimedOut,
                "final import hashing must release PipelineMutex before real I/O and through validation return");
            test.Check(mode == 2 ? configurationRejected : peer && *peer &&
                peer->Value().Vertices.size() == (mode == 1 ? 6u : 5u),
                "final hash permits peers while original configuration-operation admission still rejects a configuration swap");
            test.Check(late && (mode != 1 ? late->IsSuccess() && late->Value().Vertices.size() == 5 :
                !*late && late->GetError().Code() == "resource.prepare_superseded"),
                "unchanged final hash joins its peer or keeps configuration admission; late source evidence cannot publish");
            const auto current = LoadLocalCopy<Mesh>(resources, "final-hash.fbx#Body");
            test.Check(current && current.Value().Vertices.size() == (mode == 1 ? 6u : 5u) &&
                resources.PendingResourceUpdateCount() == 0,
                "final import validation must not stage a redundant update or poison a later retry");
            test.Check(resources.PrepareHostShutdown(std::chrono::steady_clock::now() + std::chrono::seconds(2)).IsSuccess(),
                "final import validation must return importer uses and physical cleanup");
        }
        test.Check(ledger.Value()->Snapshot().Subsystems[
            tye::BudgetSubsystemIndex(tye::BudgetSubsystem::Resource)].ChargedBytes == 0,
            "final hash rejection and peer reuse return original output/source reservations");
    }
}

void TestWatcherScanHints(TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    ScopedDirectory directory(UniqueTestRoot());
    const auto source = directory.Path / "Assets/watcher-hint.fbx";
    WriteText(source, "5\nwatcher-0\n");
    auto config = MakeConfig(directory, importer, primary, secondary);
    config.Updates.Watch = true; config.Updates.PollMilliseconds = 5;
    WatcherPreparationBarrier barrier;
    struct Hooks {
        explicit Hooks(WatcherPreparationBarrier& value) {
            SourceScanReads = 0; SourceScanBuffers = 0; ActiveWatcherPreparationBarrier = &value;
            tye::resource_manager_test::SetSourceScanReadHook(&ObserveSourceScanRead);
            tye::resource_manager_test::SetPipelineLifecycleHook(&ObserveWatcherPreparationReturn);
        }
        ~Hooks() {
            tye::resource_manager_test::SetSourceScanReadHook(nullptr);
            tye::resource_manager_test::SetPipelineLifecycleHook(nullptr);
            ActiveWatcherPreparationBarrier = nullptr;
        }
    } hooks(barrier);
    tye::EventLog events;
    tye::ResourceManager resources(events, config, tye::test::ExplicitResourceBudget(), tye::test::LocalResourceCodecs());
    struct Release { WatcherPreparationBarrier& Barrier; ~Release() { Barrier.Release(); } } release{barrier};
    const auto returned = [&] {
        return barrier.Returned.try_acquire_for(std::chrono::seconds(2)) && !barrier.TimedOut.load();
    };
    if (!returned()) { test.Check(false, "watcher hint startup returns"); return; }
    const auto commit = [&] {
        static_cast<void>(resources.TryCommitResourceUpdatesAtEpochBoundary()); resources.RetireCommittedResourceUpdates();
    };
    commit();
    const auto scan = [&] { barrier.Continue.release(); return returned(); };
    auto reads = SourceScanReads.load();
#if defined(__APPLE__) || defined(__linux__)
    test.Check(scan() && SourceScanReads == reads && scan() && SourceScanReads == reads,
        "unchanged watcher sources must reuse a checked content hash instead of reading full files");
#else
    test.Check(scan() && SourceScanReads > reads, "unsupported metadata hints must fall back to content reads");
#endif
    const auto modified = std::filesystem::last_write_time(source);
    WriteText(source, "6\nwatcher-1\n");
    std::filesystem::last_write_time(source, modified);
    test.Check(scan() && SourceScanReads > reads, "same-size rewrite with restored mtime must invalidate the hint");
    commit(); reads = SourceScanReads.load();
    const auto temporary = directory.Path / "Assets/replacement.tmp";
    WriteText(temporary, "7\nwatcher-2\n");
    std::filesystem::last_write_time(temporary, modified);
    std::filesystem::rename(temporary, source);
    test.Check(scan() && SourceScanReads > reads, "same-size atomic replacement must invalidate the hint");
    commit(); reads = SourceScanReads.load();
    const auto buffers = SourceScanBuffers.load();
    resources.RequestResourceRefresh();
    test.Check(scan() && SourceScanReads > reads && SourceScanBuffers == buffers,
        "explicit unchanged refresh must stream content without a full source buffer");
    reads = SourceScanReads.load();
    std::this_thread::sleep_for(std::chrono::milliseconds(2050));
    test.Check(scan() && SourceScanReads > reads && SourceScanBuffers == buffers,
        "periodic content audit must stream unchanged source contents");
}

void TestWatcherReturnsSupersededPreparationOwners(
    TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    ScopedDirectory directory(UniqueTestRoot());
    const auto source = directory.Path / "Assets/watcher-return.fbx";
    WriteText(source, "5\nwatcher-0\n");
    auto config = MakeConfig(directory, importer, primary, secondary);
    config.Updates.Watch = true;
    config.Updates.PollMilliseconds = 1; // Startup may defer while Configure returns; subsequent scans use the barrier.
    auto budget = tye::BudgetLedger::Create(tye::BudgetLedgerConfig::Defaults());
    if (!budget) { test.Check(false, "watcher return budget"); return; }
    tye::EventLog events;
    PreparationExitObservation destruction;
    const auto native = tye::test::LocalResourceCodecs();
    const std::array codecs{
        tye::ResourceManager::LocalCodecSelection::For<Mesh>(
            std::make_shared<PreparationExitData>(native[0].Data, destruction)), native[1]};
    WatcherPreparationBarrier barrier;
    struct HookWindow final {
        explicit HookWindow(WatcherPreparationBarrier& value) {
            ActiveWatcherPreparationBarrier = &value;
            tye::resource_manager_test::SetPipelineLifecycleHook(&ObserveWatcherPreparationReturn);
        }
        ~HookWindow() {
            tye::resource_manager_test::SetPipelineLifecycleHook(nullptr);
            ActiveWatcherPreparationBarrier = nullptr;
        }
    } hookWindow(barrier);
    const auto charge = [&] { return budget.Value()->Snapshot().Subsystems[
        tye::BudgetSubsystemIndex(tye::BudgetSubsystem::Resource)].ChargedBytes; };
    {
        tye::ResourceManager resources(events, config, budget.Value().get(), codecs);
        destruction.Resources = &resources;
        destruction.Budget = budget.Value().get();
        struct ReleaseBeforeManager final {
            WatcherPreparationBarrier& Barrier;
            ~ReleaseBeforeManager() { Barrier.Release(); }
        } releaseBeforeManager{barrier};
        const bool started = barrier.Returned.try_acquire_for(std::chrono::seconds(2));
        test.Check(started, "watcher startup preparation returns before the controlled refresh sequence");
        if (!started) return;
        const auto initialDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (resources.PendingResourceUpdateCount() && std::chrono::steady_clock::now() < initialDeadline) {
            static_cast<void>(resources.TryCommitResourceUpdatesAtEpochBoundary());
            resources.RetireCommittedResourceUpdates();
            std::this_thread::yield();
        }
        test.Check(resources.PendingResourceUpdateCount() == 0,
            "cold watcher package must publish before the source-following fixture loads");
        auto handle = resources.LoadManaged<Mesh>("watcher-return.fbx#Body");
        if (!handle) std::cerr << "watcher return fixture load: " << handle.GetError().Code() << '\n';
        test.Check(handle.IsSuccess(), "watcher return fixture loads one original source follower");
        if (!handle) return;
        const auto originalCharge = charge();
        const auto scan = [&](std::string_view contents) {
            WriteText(source, std::string(contents));
            resources.RequestResourceRefresh();
            barrier.Continue.release();
            return barrier.Returned.try_acquire_for(std::chrono::seconds(2)) && !barrier.TimedOut.load();
        };
        const bool first = scan("5\nwatcher-1\n");
        const auto candidateCharge = charge();
        test.Check(first && resources.PendingResourceUpdateCount() == 1 && candidateCharge > originalCharge,
            "watcher retains the current unpublished candidate and its original budget");
        const bool replaced = scan("5\nwatcher-2\n");
        const auto replacementCharge = charge();
        if (replacementCharge != candidateCharge)
            std::cerr << "watcher superseded charges: initial=" << originalCharge << " candidate=" << candidateCharge
                << " replacement=" << replacementCharge << '\n';
        test.Check(replaced && resources.PendingResourceUpdateCount() == 1 && replacementCharge == candidateCharge,
            "watcher return must refund superseded preparation without a separate load or epoch pump");
        // The prior completed scan drained this candidate's old duplicate.
        // FAIL produces no new candidate/token to mask the old owner's charge.
        destruction.Observe = true;
        const bool failed = scan("FAIL\n");
        destruction.Observe = false;
        test.Check(failed, "ordinary failed watcher scan returns before Destroy evidence is inspected");
        if (!failed) return;
        std::cout << "watcher candidate Destroy: before=" << replacementCharge
            << " during=" << destruction.ChargeDuringDestroy << " destroys=" << destruction.Destroys
            << " pipeline_locked=" << destruction.LockedDestroys
            << " resource_locked=" << destruction.ResourceLockedDestroys << '\n';
        test.Check(destruction.Destroys == 1 && destruction.LockedDestroys == 0 &&
            destruction.ResourceLockedDestroys == 0,
            "ordinary obsolete candidate Destroy must run outside both original Manager mutexes");
        test.Check(destruction.Destroys == 1 && destruction.ChargeDuringDestroy >= replacementCharge,
            "candidate reservation must cover actual obsolete-payload Destroy after its duplicate was drained");
        const auto rejectedCharge = charge();
        auto snapshot = resources.InspectAsset("watcher-return.fbx");
        if (rejectedCharge != originalCharge)
            std::cerr << "watcher rejected charges: initial=" << originalCharge << " rejected=" << rejectedCharge << '\n';
        test.Check(failed && resources.PendingResourceUpdateCount() == 0 && snapshot &&
            snapshot.Value().LastErrorCode == "fake_fbx.intentional_failure" && rejectedCharge == originalCharge,
            "watcher rejected-source return must refund the obsolete candidate and preserve the actual import error");
        const bool retried = scan("5\nwatcher-3\n");
        const auto imports = events.Count("resource.importer_loaded");
        const bool reused = scan("5\nwatcher-3\n");
        test.Check(retried && reused && events.Count("resource.importer_loaded") == imports &&
            resources.PendingResourceUpdateCount() == 1 && charge() == candidateCharge,
            "source change retries once and repeated watcher refresh reuses its current candidate without budget accumulation");
        {
            auto read = resources.Read(handle.Value());
            test.Check(read && read.Value()->Vertices.size() == 5 && read.Value().RevisionValue() == 1,
                "watcher preparation and refusals never publish over the original live payload");
        }
        const auto publishDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (resources.PendingResourceUpdateCount() && std::chrono::steady_clock::now() < publishDeadline) {
            static_cast<void>(resources.TryCommitResourceUpdatesAtEpochBoundary());
            std::this_thread::yield();
        }
        test.Check(resources.PendingResourceUpdateCount() == 0,
            "the final controlled watcher candidate publishes before retired-owner budget observation");
        const auto beforeRetirement = charge();
        destruction.Destroys = destruction.LockedDestroys = destruction.ResourceLockedDestroys = 0;
        destruction.ChargeDuringDestroy = 0;
        destruction.Observe = true;
        resources.RetireCommittedResourceUpdates();
        destruction.Observe = false;
        std::cout << "watcher retired Destroy: before=" << beforeRetirement
            << " during=" << destruction.ChargeDuringDestroy << " destroys=" << destruction.Destroys
            << " pipeline_locked=" << destruction.LockedDestroys
            << " resource_locked=" << destruction.ResourceLockedDestroys << '\n';
        test.Check(destruction.Destroys == 1 && destruction.ChargeDuringDestroy >= beforeRetirement &&
            destruction.LockedDestroys == 0 && destruction.ResourceLockedDestroys == 0,
            "retired candidate reservations must remain charged through actual old-payload Destroy outside Manager locks");
        auto currentRevision = resources.GetRevision(handle.Value());
        test.Check(currentRevision && currentRevision.Value() == 2 && charge() < beforeRetirement,
            "only after retired owner returns may metadata charges shrink while the published version stays live");
        barrier.Release();
        auto shutdown = resources.PrepareHostShutdown(std::chrono::steady_clock::now() + std::chrono::seconds(2));
        test.Check(shutdown && !barrier.TimedOut.load(), "watcher returns its original service execution after the controlled sequence");
    }
    test.Check(charge() == 0, "watcher shutdown releases all actual resource preparation owners and budget tokens");
}

void TestSchemaMigrationReleasesOutsidePipeline(
    TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    for (const bool rejectSerialize : {false, true}) {
        ScopedDirectory directory(UniqueTestRoot());
        WriteText(directory.Path / "Assets/schema.fbx", "4\n");
        auto config = MakeConfig(directory, importer, primary, secondary);
        {
            auto seedEvents = std::make_unique<tye::EventLog>();
            tye::ResourceManager seed(*seedEvents, config, tye::test::ExplicitResourceBudget(),
                                      tye::test::LocalResourceCodecs());
            test.Check(seed.LoadManaged<Mesh>("schema.fbx#Body").IsSuccess(),
                       "schema fixture must prepare a valid native cache before migration");
        }
        const auto cache = tye::service::ResourceCachePath(directory.Path / "Engine", "schema.fbx");
        auto package = tye::service::ReadResourcePackage(cache);
        if (!package) { test.Check(false, "schema fixture cache must exist"); continue; }
        bool legacy = false;
        for (auto& entry : package.Value().Entries) {
            if (entry.Type == tye::StableTypeIdOf<Mesh>()) {
                legacy = entry.SchemaVersion > 0;
                entry.SchemaVersion = 0; // Supported by the generated native codec.
            }
        }
        auto written = tye::service::WriteResourcePackageAtomically(cache, package.Value());
        test.Check(legacy && written, "schema fixture must retain a compatible older package");
        if (!legacy || !written) continue;
        const auto oldCacheHash = tye::service::Sha256File(cache);
        auto budget = tye::BudgetLedger::Create(tye::BudgetLedgerConfig::Defaults());
        if (!budget) { test.Check(false, "schema migration budget"); return; }
        PreparationExitObservation observation;
        const auto native = tye::test::LocalResourceCodecs();
        const std::array codecs{
            tye::ResourceManager::LocalCodecSelection::For<Mesh>(
                std::make_shared<PreparationExitData>(native[0].Data, observation)),
            tye::ResourceManager::LocalCodecSelection::For<Animation>(
                std::make_shared<PreparationExitData>(native[1].Data, observation))};
        auto eventStorage = std::make_unique<tye::EventLog>();
        auto& events = *eventStorage;
        {
            // A fresh Manager ensures the rewritten disk cache is read rather
            // than the seeding Manager's already-current in-memory Artifact.
            tye::ResourceManager resources(events, config, budget.Value().get(), codecs);
            observation.Resources = &resources;
            observation.RejectSerialize = rejectSerialize;
            observation.Observe = true;
            auto loaded = resources.LoadManaged<Mesh>("schema.fbx#Body");
            observation.Observe = false;
            observation.RejectSerialize = false;
            test.Check(observation.Destroys == 1 && observation.LockedDestroys == 0,
                       "schema migration must destroy its complete temporary outside PipelineMutex");
            if (rejectSerialize) {
                const auto unchanged = tye::service::Sha256File(cache);
                test.Check(!loaded && loaded.GetError().Code() == "test.schema_encode_rejected" &&
                           resources.CountActive() == 0 && oldCacheHash && unchanged &&
                           oldCacheHash.Value() == unchanged.Value() &&
                           events.Count("resource.cache_schema_migrated") == 0,
                           "failed schema encoding must publish no instance or converted cache");
                loaded = resources.LoadManaged<Mesh>("schema.fbx#Body");
            }
            auto read = loaded ? resources.Read(loaded.Value())
                : tye::Result<tye::LockedResourceRead<Mesh>>::Failure("test", "load failed");
            test.Check(read && read.Value()->Vertices.size() == 4 &&
                       events.Count("resource.cache_schema_migrated") == 1 &&
                       events.Count("resource.importer_loaded") == 0,
                       "compatible migration or retry must retain data and avoid reopening the importer");
        }
        test.Check(budget.Value()->Snapshot().Subsystems[
                       tye::BudgetSubsystemIndex(tye::BudgetSubsystem::Resource)].ChargedBytes == 0,
                   "schema migration must return all Resource charges at Manager shutdown");
    }
}

void TestPreparationFailureReleasesOutsidePipeline(
    TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    for (const bool rejectDecode : {false, true}) {
        ScopedDirectory directory(UniqueTestRoot());
        WriteText(directory.Path / "Assets" / "exit.fbx", "4\n");
        auto config = MakeConfig(directory, importer, primary, secondary);
        if (!rejectDecode) {
            config.Updates.MaxPendingObjectBytes = 1;
            config.Updates.MaxPendingObjectBytesPerSource = 1;
        }
        auto budget = tye::BudgetLedger::Create(tye::BudgetLedgerConfig::Defaults());
        if (!budget) { test.Check(false, "preparation exit budget"); return; }
        PreparationExitObservation observation;
        const auto native = tye::test::LocalResourceCodecs();
        const std::array codecs{
            tye::ResourceManager::LocalCodecSelection::For<Mesh>(
                std::make_shared<PreparationExitData>(native[0].Data, observation)),
            tye::ResourceManager::LocalCodecSelection::For<Animation>(
                std::make_shared<PreparationExitData>(native[1].Data, observation))};
        const auto charged = [&] {
            return budget.Value()->Snapshot().Subsystems[
                tye::BudgetSubsystemIndex(tye::BudgetSubsystem::Resource)].ChargedBytes;
        };
        tye::EventLog events;
        {
            tye::ResourceManager resources(events, config, budget.Value().get(), codecs);
            observation.Resources = &resources;
            auto mesh = resources.LoadManaged<Mesh>("exit.fbx#Body");
            auto animation = resources.LoadManaged<Animation>("exit.fbx#Idle");
            if (!mesh || !animation) { test.Check(false, "preparation exit native followers"); return; }
            const auto revision = resources.GetRevision(mesh.Value()).Value();
            const auto oldCharge = charged();
            WriteText(directory.Path / "Assets" / "exit.fbx", "8\n");
            observation.Observe = true;
            observation.RejectSecondDecode = rejectDecode;
            auto failed = resources.PrepareResourceUpdates();
            observation.Observe = false;
            test.Check(failed && failed.Value().Failed == 1 && !failed.Value().Issues.empty() &&
                       failed.Value().Issues.front().Code == (rejectDecode
                           ? "test.second_decode_failed" : "resource.pending_object_budget_exhausted"),
                       "preparation exit must reach the selected ordinary failure path");
            test.Check(observation.Decodes == 2 && observation.Destroys == (rejectDecode ? 1u : 2u) &&
                       observation.LockedDestroys == 0,
                       "failed preparation must destroy every decoded candidate outside PipelineMutex");
            const auto commit = resources.TryCommitResourceUpdatesAtEpochBoundary();
            {
                auto old = resources.Read(mesh.Value());
                test.Check(old && old.Value()->Vertices.size() == 4 &&
                           resources.GetRevision(mesh.Value()).Value() == revision &&
                           charged() == oldCharge && resources.PendingResourceUpdateCount() == 0 &&
                           commit.CommittedSources == 0,
                           "failed preparation must preserve old data/revision and refund complete candidate ownership");
            }
            if (rejectDecode) {
                auto retry = resources.PrepareResourceUpdates();
                const auto published = resources.TryCommitResourceUpdatesAtEpochBoundary();
                resources.RetireCommittedResourceUpdates();
                auto updated = resources.Read(mesh.Value());
                test.Check(retry && published.CommittedSources == 1 && updated &&
                           updated.Value()->Vertices.size() == 8,
                           "ordinary decode rejection must allow a later complete source retry");
            }
        }
        test.Check(charged() == 0, "preparation exit must return all object and budget owners at shutdown");
    }
}

void TestSupersededPreparationKeepsCurrentDiagnostic(
    TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    enum class NewerOutcome { Current, ImportFailed, ReturnedContent };
    for (const auto outcome : {NewerOutcome::Current, NewerOutcome::ImportFailed, NewerOutcome::ReturnedContent}) {
        const bool newerImportFails = outcome == NewerOutcome::ImportFailed;
        ScopedDirectory directory(UniqueTestRoot());
        const auto source = directory.Path / "Assets/diagnostic.fbx";
        WriteText(source, "4\n");
        auto config = MakeConfig(directory, importer, primary, secondary);
        config.Updates.MaxPendingObjectBytes = 1;
        config.Updates.MaxPendingObjectBytesPerSource = 1;
        auto budget = tye::BudgetLedger::Create(tye::BudgetLedgerConfig::Defaults());
        if (!budget) { test.Check(false, "superseded diagnostic budget"); return; }
        PreparationExitBarrier barrier;
        PreparationExitObservation observation;
        observation.Barrier = &barrier;
        const auto native = tye::test::LocalResourceCodecs();
        const std::array codecs{
            tye::ResourceManager::LocalCodecSelection::For<Mesh>(
                std::make_shared<PreparationExitData>(native[0].Data, observation)),
            native[1]};
        auto eventOwner = std::make_unique<tye::EventLog>();
        auto& events = *eventOwner;
        {
            tye::ResourceManager resources(events, config, budget.Value().get(), codecs);
            observation.Resources = &resources;
            auto old = resources.LoadManaged<Mesh>("diagnostic.fbx#Body");
            if (!old) { test.Check(false, "superseded diagnostic old source follower"); return; }
            const auto revision = resources.GetRevision(old.Value());
            WriteText(source, "8\n");
            const auto candidateHash = tye::service::Sha256File(source);
            observation.Observe = true;
            std::optional<tye::Result<tye::ResourcePrepareReport>> first;
            std::thread prepare([&] { first.emplace(resources.PrepareResourceUpdates()); });
            const bool entered = barrier.Entered.try_acquire_for(std::chrono::seconds(2));
            if (!entered) {
                barrier.Continue.release();
                prepare.join();
                test.Check(false, "old candidate must reach bounded lock-external cleanup");
                continue;
            }
            // The callback has finished all observer reads/counters before
            // signalling Entered; Continue synchronizes its remaining cleanup.
            observation.Observe = false;
            const auto unchanged = resources.Read(old.Value());
            test.Check(unchanged && unchanged.Value()->Vertices.size() == 4 && revision &&
                resources.GetRevision(old.Value()).Value() == revision.Value(),
                "old candidate cleanup must not publish its rejected replacement");
            static_cast<void>(resources.Release(old.Value()));
            WriteText(source, newerImportFails ? "SCHEMAFAIL\n" : "9\n");
            if (newerImportFails) {
                const auto newer = resources.PrepareResourceUpdates();
                test.Check(newer && newer.Value().Failed == 1 && newer.Value().Issues.size() == 1 &&
                    newer.Value().Issues.front().Code == "resource.import_schema_mismatch",
                    "the newer source must establish its own actual importer diagnostic");
            } else {
                auto newer = resources.Load<Mesh>("diagnostic.fbx#Body");
                test.Check(newer.IsSuccess(), "newer source must load during old candidate cleanup");
                if (newer) {
                    {
                        auto read = resources.Read(newer.Value());
                        test.Check(read && read.Value()->Vertices.size() == 9,
                            "newer source must publish its own current data");
                    }
                    static_cast<void>(resources.Release(newer.Value()));
                }
            }
            if (outcome == NewerOutcome::ReturnedContent) {
                WriteText(source, "8\n");
                auto returned = resources.Load<Mesh>("diagnostic.fbx#Body");
                test.Check(returned.IsSuccess(), "a later observation may return to the old candidate's exact source bytes");
                if (returned) {
                    {
                        auto read = resources.Read(returned.Value());
                        test.Check(read && read.Value()->Vertices.size() == 8,
                            "returned source content must load with its newer observation ownership");
                    }
                    static_cast<void>(resources.Release(returned.Value()));
                }
            }
            const auto beforeResume = resources.InspectAsset("diagnostic.fbx");
            test.Check(outcome != NewerOutcome::ReturnedContent || (beforeResume && candidateHash &&
                beforeResume.Value().SourceHash == candidateHash.Value()),
                "source ABA coverage must use identical content hashes with different observations");
            barrier.Continue.release();
            prepare.join();
            const auto afterResume = resources.InspectAsset("diagnostic.fbx");
            test.Check(first && *first && first->Value().Failed == 1 && first->Value().Issues.size() == 1 &&
                first->Value().Issues.front().Code == "resource.pending_object_budget_exhausted" &&
                !barrier.TimedOut.load() && observation.LockedDestroys == 0,
                "the superseded caller must keep its original single failure and complete physical cleanup");
            test.Check(beforeResume && afterResume &&
                beforeResume.Value().State == (newerImportFails ? tye::AssetState::ImportFailed : tye::AssetState::Current) &&
                beforeResume.Value().LastErrorCode == (newerImportFails
                    ? std::optional<std::string>("resource.import_schema_mismatch") : std::nullopt) &&
                afterResume.Value().State == beforeResume.Value().State &&
                afterResume.Value().LastErrorCode == beforeResume.Value().LastErrorCode &&
                afterResume.Value().SourceHash == beforeResume.Value().SourceHash &&
                resources.PendingResourceUpdateCount() == 0 && resources.CountActive() == 0,
                "late failure cleanup must not overwrite a newer source's successful state or real import diagnostic");
            if (newerImportFails) {
                const auto count = events.Count("resource.importer_loaded");
                auto failed = resources.Load<Mesh>("diagnostic.fbx#Body");
                test.Check(!failed && failed.GetError().Code() == "resource.import_schema_mismatch" &&
                    events.Count("resource.importer_loaded") == count,
                    "the newer true import failure must remain negatively cached after old cleanup");
            }
        }
        test.Check(budget.Value()->Snapshot().Subsystems[
            tye::BudgetSubsystemIndex(tye::BudgetSubsystem::Resource)].ChargedBytes == 0,
            "superseded diagnostic fixture must return all Resource budget on actual shutdown");
    }
}

void TestReloadPreparationAndTerminalClaims(TestContext& test) {
    using namespace tye;
    using Phase = resource_manager_test::ReloadLifecyclePhase;
    EventLog events;
    ResourceManager resources(events, test::ExplicitResourceBudget());
    const ModuleGenerationOwner previous{{741, 1}, 1}, candidate{{741, 1}, 2};
    auto admission = std::make_shared<int>(1);
    ResourceCodeOwnerTicket ticket{.Owner = candidate, .CandidateAdmission = admission};
    for (bool preflight : {false, true}) {
        auto begun = resources.BeginReload(previous, candidate);
        test.Check(bool(begun), "preparation interleave transaction");
        if (!begun) return;
        auto transaction = std::move(begun).Value();
        test::ReloadPhaseBarrier barrier(Phase::CodecPreparedBeforeSeal, candidate);
        std::atomic<bool> rejected{false};
        std::thread worker([&] {
            auto result = transaction->PrepareCodecs(ticket);
            rejected = !result && result.GetError().Code() == "resource.codec_candidate_invalid";
        });
        const bool entered = barrier.Wait();
        const bool changed = preflight ? bool(transaction->Preflight()) : transaction->DiscardPreparedCodecs();
        barrier.Release();
        worker.join();
        test.Check(entered && changed && rejected && !barrier.TimedOut(),
            "late codec assignment must reject preflight or invalidated preparation serial");
        if (!preflight) test.Check(bool(transaction->PrepareCodecs(ticket)),
            "failed preparation must return its in-flight admission");
        test.Check(transaction->Rollback().Complete(), "preparation interleave cleanup");
    }
    auto begun = resources.BeginReload(previous, candidate);
    if (!begun) { test.Check(false, "terminal transaction"); return; }
    auto transaction = std::move(begun).Value();
    test::ReloadPhaseBarrier barrier(Phase::TerminalClaimed, candidate);
    std::atomic<bool> complete{false};
    std::thread worker([&] { complete = transaction->Rollback().Complete(); });
    const bool entered = barrier.Wait();
    const auto competing = transaction->Rollback();
    test.Check(entered && transaction->CommitAtEpochBoundary() == ResourceReloadCommitStatus::Busy &&
        !transaction->DiscardPreparedCodecs() && !transaction->RetireCodecVersions() &&
        !competing.Complete() && competing.Blocker == ResourceOwnerCleanupBlocker::ActiveHostCalls,
        "only the terminal claimant may observe or finish partial cleanup");
    barrier.Release();
    worker.join();
    test.Check(complete && !barrier.TimedOut() && transaction->Rollback().Complete() &&
        transaction->CommitAtEpochBoundary() == ResourceReloadCommitStatus::Invalid,
        "terminal claim returns on cleanup and repeated commit remains invalid");
}

void TestReloadDestructionReentry(TestContext& test) {
    using namespace tye;
    EventLog events;
    ResourceManager resources(events, test::ExplicitResourceBudget());
    auto begun = resources.BeginReload({{742, 1}, 1}, {{742, 1}, 2});
    if (!begun) { test.Check(false, "destructor reentry transaction"); return; }
    auto transaction = std::move(begun).Value();
    auto slot = transaction->AllocateUntyped(StableTypeIdOf<ReloadResourceProbe>());
    if (!slot) { test.Check(false, "destructor reentry slot"); return; }
    struct State {
        std::binary_semaphore Entered{0}, Continue{0};
        std::atomic<bool> ReentryRejected{false}, TimedOut{false};
    } state;
    struct Destructor {
        ResourceReloadHostTransaction* Transaction;
        State* Shared;
        ~Destructor() {
            auto rollback = Transaction->Rollback();
            Shared->ReentryRejected = Transaction->CommitAtEpochBoundary() == ResourceReloadCommitStatus::Busy &&
                !Transaction->DiscardPreparedCodecs() && !rollback.Complete();
            Shared->Entered.release();
            if (!Shared->Continue.try_acquire_for(std::chrono::seconds(3))) Shared->TimedOut = true;
        }
    };
    auto destructor = std::make_shared<Destructor>();
    destructor->Transaction = transaction.get(); destructor->Shared = &state;
    const bool attached = resource_manager_test::ObserveResourceRetirement(resources, slot.Value(), destructor);
    if (!attached) { state.Continue.release(); test.Check(false, "destructor observer attachment"); return; }
    destructor.reset();
    std::atomic<bool> completed{false};
    std::thread cleanup([&] { completed = transaction->Rollback().Complete(); });
    const bool entered = state.Entered.try_acquire_for(std::chrono::seconds(3));
    const auto competing = transaction->CommitAtEpochBoundary();
    // A separate registry query completes while the actual proof owner is being
    // destroyed. The logical terminal claim is not a physical Manager mutex.
    const auto remaining = resources.CountActive();
    state.Continue.release();
    cleanup.join();
    test.Check(entered && state.ReentryRejected && competing == ResourceReloadCommitStatus::Busy &&
        remaining == 0 && completed && !state.TimedOut && transaction->Rollback().Complete(),
        "lock-free destructor reentry/other-thread competition cannot enter partial cleanup");
}

void TestNoActionPublication(TestContext& test) {
    using namespace tye;
    using Mutex = resource_manager_test::CodecPublicationMutex;
    using State = resource_manager_test::ReloadNoActionState;
    using Reason = resource_manager_test::ReloadDisableReason;
    using Phase = resource_manager_test::ReloadPublicationPhase;
    test::ReloadObservations observations;
    EventLog events;
    ResourceManager resources(events, test::ExplicitResourceBudget());
    const ModuleGenerationOwner previous{{743, 1}, 1}, candidate{{743, 1}, 2};
    auto admission = std::make_shared<int>(1);
    ResourceCodeOwnerTicket ticket{.Owner = candidate, .CandidateAdmission = admission};
    constexpr auto type = StableTypeIdOf<ReloadResourceProbe>();
    for (auto mutex : {Mutex::Pipeline, Mutex::Loads, Mutex::Resource}) for (bool owned : {false, true}) {
        auto begun = resources.BeginReload(previous, candidate);
        if (!begun) { test.Check(false, "no-action transaction"); return; }
        auto transaction = std::move(begun).Value();
        std::optional<Handle<ReloadResourceProbe>> old;
        if (owned) {
            auto value = resources.Allocate<ReloadResourceProbe>(previous);
            if (!value) { test.Check(false, "old no-action resource"); return; }
            old = value.Value();
        }
        test.Check(transaction->PrepareCodecs(ticket) && transaction->Preflight(), "seal real empty codec transaction");
        {
            test::ReloadMutexBarrier barrier(resources, mutex);
            const bool held = barrier.Wait();
            const auto status = transaction->CommitAtEpochBoundary();
            test.Check(held && status == ResourceReloadCommitStatus::Committed && !barrier.TimedOut(),
                "empty Resource commit must finish while actual unrelated mutex remains held");
            test.Check(transaction->CommitAtEpochBoundary() == ResourceReloadCommitStatus::Invalid,
                "no-action commit must not publish twice even while global mutex is held");
        }
        if (old) {
            auto owner = resources.GetOwner(*old);
            test.Check(owner && owner.Value() == previous && resources.Release(*old), "unrelated old ownership is unchanged");
        }
        auto host = transaction->HostApi();
        abi::ResourceIdentity allocated{};
        test.Check(host.Api.Allocate(host.Api.Context, type, &allocated, nullptr) &&
            host.Api.Release(host.Api.Context, type, allocated, nullptr), "promotion enables ordinary HostApi allocation");
        test.Check(transaction->RetireCodecVersions() && transaction->Rollback().Complete(), "empty codec retirement remains valid");
    }
    for (bool blockedDiscard : {false, true}) {
        auto begun = resources.BeginReload(previous, candidate);
        if (!begun) { test.Check(false, "discard qualification transaction"); return; }
        auto transaction = std::move(begun).Value();
        test.Check(transaction->PrepareCodecs(ticket) && transaction->Preflight(), "arm before discard attempt");
        if (blockedDiscard) {
            test::ReloadMutexBarrier held(resources, Mutex::Loads);
            const bool locked = held.Wait();
            test.Check(locked && !transaction->DiscardPreparedCodecs() && !held.TimedOut(),
                "contended discard retains cleanup work");
        } else test.Check(transaction->DiscardPreparedCodecs(), "discard empty codec");
        test.Check(bool(transaction->Preflight()), "repeated preflight keeps original result");
        {
            test::ReloadMutexBarrier held(resources, Mutex::Pipeline);
            const bool locked = held.Wait();
            test.Check(locked && transaction->CommitAtEpochBoundary() == ResourceReloadCommitStatus::Busy && !held.TimedOut(),
                "successful or failed discard permanently removes no-action eligibility");
        }
        test.Check(transaction->Rollback().Complete(), "discard qualification cleanup");
    }
    // Commit owns termination throughout promotion; competing cleanup cannot
    // release the empty codec or redirect the already-captured candidate host.
    auto begun = resources.BeginReload(previous, candidate);
    if (!begun) { test.Check(false, "promotion race transaction"); return; }
    auto transaction = std::move(begun).Value();
    auto* concrete = static_cast<ResourceReloadTransaction*>(transaction.get());
    test.Check(transaction->PrepareCodecs(ticket) && transaction->Preflight(), "promotion race preflight");
    test::ReloadPhaseBarrier barrier(resource_manager_test::ReloadLifecyclePhase::BeforeHostPromotion, candidate);
    std::atomic<bool> committed{false};
    std::thread worker([&] { committed = transaction->CommitAtEpochBoundary() == ResourceReloadCommitStatus::Committed; });
    const bool entered = barrier.Wait();
    auto load = concrete->PrepareCandidateLoad({}, std::chrono::steady_clock::now() + std::chrono::seconds(1));
    auto access = concrete->PrepareCandidateAccess({}, {}, CommandAccessMode::Read);
    abi::ResourceIdentity rejected{};
    auto host = transaction->HostApi();
    test.Check(entered && !load && load.GetError().Code() == "resource.codec_candidate_expired" &&
        !access && access.GetError().Code() == "resource.codec_candidate_expired" &&
        !host.Api.Allocate(host.Api.Context, type, &rejected, nullptr) &&
        !transaction->Rollback().Complete() && !transaction->DiscardPreparedCodecs() && !transaction->RetireCodecVersions(),
        "claimed publication rejects late candidate admission and keeps cleanup out before promotion");
    barrier.Release(); worker.join();
    test.Check(committed && !barrier.TimedOut() && host.Api.Allocate(host.Api.Context, type, &rejected, nullptr) &&
        host.Api.Release(host.Api.Context, type, rejected, nullptr), "same HostApi works normally after promotion");
    unsigned classified = 0, finished = 0, discardedBusy = 0;
    observations.Visit([&](const auto& value) {
        if (value.Phase == Phase::Preflighted) {
            ++classified;
            test.Check(value.HasPreflightCounts && value.ClassificationBefore == State::Unclassified &&
                value.ClassificationAfter == State::Armed && value.NoActionPredicate &&
                value.CodecPreparationsInFlight == 0 && !value.OwnCodecReservation &&
                value.HasCodecUpgrade && value.CodecAuthority,
                "preflight diagnostic preserves original empty classification and predicate inputs");
        }
        if (value.Phase == Phase::Committed) {
            ++finished;
            test.Check(value.CurrentNoAction == State::Finished && value.FirstDisableReason == Reason::None,
                "committed no-action observation samples current atomic separately from preflight");
        }
        if (value.Phase == Phase::Busy) {
            ++discardedBusy;
            test.Check(value.CurrentNoAction == State::Disabled && value.ClassificationAfter == State::Armed &&
                value.FirstDisableReason == Reason::DiscardPreparedCodecs && value.FirstDisableFrom == State::Armed,
                "first successful discard cause survives nested disable and repeated preflight");
        }
    });
    test.Check(observations.Complete() && classified == 9 && finished == 7 && discardedBusy == 2,
        "bounded observations cover all controlled no-action and discard transactions");
}

void TestReloadTransactionAtomicPublication(TestContext& test) {
    tye::EventLog events;
    tye::ResourceManager resources(events, tye::test::ExplicitResourceBudget());
    const tye::ModuleHandle module{41, 1};
    const tye::ModuleGenerationOwner previous{module, 1};
    const tye::ModuleGenerationOwner candidate{module, 2};
    constexpr auto type = tye::StableTypeIdOf<ReloadResourceProbe>();
    const auto toSlot = [](tye::Handle<ReloadResourceProbe> handle) {
        return tye::ResourceSlotHandle{handle.Index, handle.Generation};
    };

    auto first = resources.Allocate<ReloadResourceProbe>(previous);
    auto second = resources.Allocate<ReloadResourceProbe>(previous);
    test.Check(first && second,
               "reload transaction fixtures should allocate two resources");
    if (!first || !second) return;
    test.Check(
        resources.PrepareBinding(
            first.Value(), tye::ResourceBinding{11, previous}) &&
            resources.CommitBindingAtEpochBoundary(first.Value()) &&
            resources.PrepareBinding(
                second.Value(), tye::ResourceBinding{12, previous}) &&
            resources.CommitBindingAtEpochBoundary(second.Value()),
        "reload transaction fixtures should publish initial bindings");

    auto begun = resources.BeginReload(previous, candidate);
    test.Check(static_cast<bool>(begun),
               "resource reload transaction should begin");
    if (!begun) return;
    auto transaction = std::move(begun).Value();
    test.Check(
        transaction->RetainUntyped(type, toSlot(first.Value())) &&
            transaction->RetainUntyped(type, toSlot(second.Value())) &&
            transaction->StageBindingUntyped(
                type, toSlot(first.Value()), 21) &&
            transaction->StageBindingUntyped(
                type, toSlot(second.Value()), 22) &&
            transaction->Preflight(),
        "resource reload transaction should freeze its complete transfer set");

    const auto blockedRelease = resources.Release(first.Value());
    test.Check(
        !blockedRelease &&
            blockedRelease.GetError().Code() ==
                "resource.reload_publication_locked" &&
            resources.IsActive(first.Value()) &&
            resources.IsActive(second.Value()),
        "preflight reservation should reject release without losing handles");

    auto unrelated = resources.Allocate<ReloadResourceProbe>(previous);
    test.Check(static_cast<bool>(unrelated),
               "reload contention fixture should allocate an unrelated resource");
    if (!unrelated) return;
    tye::Result<void> unrelatedRelease = tye::Result<void>::Failure(
        "test.not_started", "release did not start");
    {
        ScopedRegistryBarrier barrier;
        std::thread blocker([&]() {
            unrelatedRelease = resources.Release(unrelated.Value());
        });
        barrier.WaitUntilLocked();
        const auto busy = transaction->CommitAtEpochBoundary();
        barrier.Release();
        blocker.join();
        const auto firstOwner = resources.GetOwner(first.Value());
        const auto secondOwner = resources.GetOwner(second.Value());
        test.Check(
            busy == tye::ResourceReloadCommitStatus::Busy &&
                firstOwner && firstOwner.Value() == previous &&
                secondOwner && secondOwner.Value() == previous,
            "busy boundary commit should return immediately without partial migration");
    }
    test.Check(static_cast<bool>(unrelatedRelease),
               "unrelated release should complete after boundary contention");

    for (auto mutex : {tye::resource_manager_test::CodecPublicationMutex::Pipeline,
                       tye::resource_manager_test::CodecPublicationMutex::Loads,
                       tye::resource_manager_test::CodecPublicationMutex::Resource}) {
        tye::test::ReloadMutexBarrier barrier(resources, mutex);
        const bool held = barrier.Wait();
        const auto status = transaction->CommitAtEpochBoundary();
        barrier.Release();
        test.Check(held && !barrier.TimedOut() && status == tye::ResourceReloadCommitStatus::Busy &&
            resources.GetOwner(first.Value()).Value() == previous &&
            resources.ReadBinding(first.Value()).Value()->Token == 11,
            "nonempty transfer/staged binding still requires each actual publication mutex");
    }

    const auto committed = transaction->CommitAtEpochBoundary();
    const auto firstOwner = resources.GetOwner(first.Value());
    const auto secondOwner = resources.GetOwner(second.Value());
    const auto firstBinding = resources.ReadBinding(first.Value());
    const auto secondBinding = resources.ReadBinding(second.Value());
    test.Check(
        committed == tye::ResourceReloadCommitStatus::Committed &&
            firstOwner && firstOwner.Value() == candidate &&
            secondOwner && secondOwner.Value() == candidate &&
            firstBinding && firstBinding.Value() ==
                std::optional<tye::ResourceBinding>(
                    tye::ResourceBinding{21, candidate}) &&
            secondBinding && secondBinding.Value() ==
                std::optional<tye::ResourceBinding>(
                    tye::ResourceBinding{22, candidate}),
        "resource reload commit should migrate every handle and binding atomically");

    auto rollbackHandle = resources.Allocate<ReloadResourceProbe>(candidate);
    auto rollbackTransaction = resources.BeginReload(
        candidate, tye::ModuleGenerationOwner{module, 3});
    test.Check(rollbackHandle && rollbackTransaction,
               "rollback reservation fixtures should be available");
    if (rollbackHandle && rollbackTransaction) {
        auto rollback = std::move(rollbackTransaction).Value();
        test.Check(
            rollback->RetainUntyped(type, toSlot(rollbackHandle.Value())) &&
                rollback->Preflight() &&
                !resources.Release(rollbackHandle.Value()),
            "preflight reservation should remain active until rollback");
        static_cast<void>(rollback->Rollback());
        test.Check(
            static_cast<bool>(resources.Release(rollbackHandle.Value())),
            "rollback should release the resource reservation");
    }
}

void TestResourceHostCleanupOnlyLifecycle(TestContext& test) {
    tye::EventLog events;
    tye::ResourceManager resources(events, tye::test::ExplicitResourceBudget());
    const tye::ModuleGenerationOwner owner{{47, 1}, 9};
    constexpr auto type = tye::StableTypeIdOf<ReloadResourceProbe>();
    auto created = resources.CreateResourceHostApi(owner);
    test.Check(static_cast<bool>(created),
               "resource cleanup fixture should create a Host binding");
    if (!created) return;
    auto binding = std::move(created).Value();
    auto& api = binding.Api;
    tye::abi::ResourceIdentity first{};
    tye::abi::ResourceIdentity second{};
    tye::abi::ModuleError error{};
    test.Check(
        api.Allocate(api.Context, type, &first, &error) != 0 &&
            api.Allocate(api.Context, type, &second, &error) != 0 &&
            api.PrepareBinding(api.Context, type, first, 77, &error) != 0 &&
            api.CommitBinding(api.Context, type, first, &error) != 0,
        "active Resource Host should create and bind owner resources");

    binding.BeginOwnerCleanup();
    const auto rejected = [&](auto invoke) {
        error = {};
        const auto accepted = invoke(&error);
        return accepted == 0 &&
               std::string_view(error.Code) == "resource.host_cleanup_only";
    };
    tye::abi::ResourceIdentity unexpected{};
    std::uint64_t revision = 0;
    tye::abi::ResourceBindingView view{};
    test.Check(
        api.IsActive(api.Context, type, first) != 0 &&
            api.GetRevision(
                api.Context, type, first, &revision, &error) != 0 &&
            api.ReadBinding(api.Context, type, first, &view, &error) != 0 &&
            rejected([&](auto* output) {
                return api.Allocate(
                    api.Context, type, &unexpected, output);
            }) &&
            rejected([&](auto* output) {
                return api.RetainForReload(
                    api.Context, type, first, output);
            }) &&
            rejected([&](auto* output) {
                return api.PrepareBinding(
                    api.Context, type, first, 88, output);
            }) &&
            rejected([&](auto* output) {
                return api.CommitBinding(api.Context, type, first, output);
            }) &&
            rejected([&](auto* output) {
                return api.RollbackBinding(
                    api.Context, type, first, output);
            }) &&
            api.Release(api.Context, type, first, &error) != 0,
        "cleanup-only Resource Host did not preserve query/release while rejecting ownership changes");

    test.Check(
        binding.TrySealOwnerCleanup() &&
            binding.ReleaseOwnerResources(owner).Complete(),
        "the cleanup-only Resource Host should release its exact owner state");
    binding.CloseOwnerHost();
    error = {};
    test.Check(
        resources.DiagnosticSnapshot().Resources.empty() &&
            api.IsActive(api.Context, type, second) == 0 &&
            api.GetRevision(
                api.Context, type, second, &revision, &error) == 0 &&
            std::string_view(error.Code) == "resource.host_closed",
        "closed Resource Host accepted an operation or retained owner resources");
}

void TestResourceProviderShutdownIsBounded(TestContext& test) {
    tye::EventLog events;
    auto resources = std::make_unique<tye::ResourceManager>(events, tye::test::ExplicitResourceBudget());
    const tye::ModuleGenerationOwner owner{{48, 1}, 10};
    constexpr auto type = tye::StableTypeIdOf<ReloadResourceProbe>();
    auto created = resources->CreateResourceHostApi(owner);
    test.Check(static_cast<bool>(created),
               "provider lifetime fixture should create a Resource Host binding");
    if (!created) return;
    auto binding = std::move(created).Value();
    auto& api = binding.Api;
    tye::abi::ResourceIdentity resource{};
    tye::abi::ModuleError error{};
    test.Check(
        api.Allocate(api.Context, type, &resource, &error) != 0,
        "provider lifetime fixture should allocate one Resource");

    std::uint32_t queryResult = 0;
    std::uint64_t revision = 0;
    tye::Result<void> blocked = tye::Result<void>::Success();
    auto blockedElapsed = std::chrono::steady_clock::duration::zero();
    {
        ScopedResourceHostCallBarrier barrier;
        std::thread query([&] {
            queryResult = api.GetRevision(
                api.Context, type, resource, &revision, nullptr);
        });
        barrier.WaitUntilClaimed();
        const auto started = std::chrono::steady_clock::now();
        blocked = resources->PrepareHostShutdown(
            started + std::chrono::milliseconds(20));
        blockedElapsed = std::chrono::steady_clock::now() - started;
        barrier.Release();
        query.join();
    }

    const auto retired = resources->PrepareHostShutdown(
        std::chrono::steady_clock::now() + std::chrono::milliseconds(100));
    resources.reset();
    error = {};
    test.Check(
        !blocked && blocked.GetError().Code() ==
                        "resource.host_shutdown_blocked" &&
            blockedElapsed < std::chrono::milliseconds(200) && retired &&
            queryResult != 0 &&
            api.GetRevision(
                api.Context, type, resource, &revision, &error) == 0 &&
            std::string_view(error.Code) == "resource.host_closed",
        "Resource Host shutdown did not return a bounded blocker or retire safely after the claim drained");
}

void TestLastReloadReferenceKeepsProviderClaim(TestContext& test) {
    tye::EventLog events;
    auto resources = std::make_unique<tye::ResourceManager>(events, tye::test::ExplicitResourceBudget());
    auto providerBinding = resources->BindProvider();
    auto provider = std::static_pointer_cast<tye::detail::ResourceHostProviderState>(
        providerBinding.ContextLifetime);
    auto begun = resources->BeginReload({{49, 1}, 1}, {{49, 1}, 2});
    test.Check(static_cast<bool>(begun), "last reload reference fixture should begin");
    if (!begun) return;
    auto transaction = std::move(begun).Value();
    auto host = transaction->HostApi();
    constexpr auto type = tye::StableTypeIdOf<ReloadResourceProbe>();
    std::atomic<bool> destroyed{false};
    bool protectedTail = false;
    {
        ScopedResourceHostCallBarrier barrier(
            tye::resource_manager_test::RegistryPhase::ResourceHostReleasing);
        std::thread query([&] {
            std::uint64_t revision = 0;
            host.Api.GetRevision(host.Api.Context, type, {9999, 1}, &revision, nullptr);
        });
        barrier.WaitUntilClaimed();
        transaction.reset();
        std::thread destroy([&] {
            resources.reset();
            destroyed.store(true, std::memory_order_release);
        });
        {
            std::unique_lock lock(provider->Mutex);
            const bool entered = provider->Wake.wait_for(lock, std::chrono::seconds(1), [&] {
                return provider->Lifecycle != tye::detail::ResourceHostProviderLifecycle::Active;
            });
            protectedTail = entered && provider->ActiveCalls == 1 &&
                provider->Resources != nullptr && !destroyed.load(std::memory_order_acquire);
        }
        barrier.Release();
        query.join();
        destroy.join();
    }
    test.Check(protectedTail && destroyed.load(std::memory_order_acquire) &&
                   provider->Lifecycle == tye::detail::ResourceHostProviderLifecycle::Retired &&
                   provider->OwnerLostTransactions == 0,
               "direct provider destruction overtook the last reload reference rollback");
}

void TestPayloadLeaseAndReloadTransactionUseProviderClaims(TestContext& test) {
    tye::EventLog events;
    tye::ResourceManager resources(events, tye::test::ExplicitResourceBudget());
    const tye::ModuleGenerationOwner previous{{49, 1}, 1};
    const tye::ModuleGenerationOwner candidate{{49, 1}, 2};
    auto created = resources.CreateResourceHostApi(previous);
    auto begun = resources.BeginReload(previous, candidate);
    test.Check(created && begun,
               "provider claim matrix fixtures should be available");
    if (!created || !begun) return;

    std::atomic<std::size_t> claims{0};
    ActiveProviderClaimCount = &claims;
    tye::resource_manager_test::SetRegistryHook(&CountProviderClaims);
    auto& leases = created.Value().Api.Leases;
    tye::abi::ResourceLeaseRequest request{};
    tye::abi::ResourceAccessBindingView binding{
        .StructSize = static_cast<std::uint32_t>(sizeof(binding))};
    tye::abi::ResourcePayloadView payload{
        .StructSize = static_cast<std::uint32_t>(sizeof(payload))};
    tye::abi::ModuleError error{};
    static_cast<void>(leases.Declare(
        leases.Context, &request, &binding, &error));
    static_cast<void>(leases.Borrow(
        leases.Context, {}, &request, &payload, &error));
    static_cast<void>(leases.Release(leases.Context, {}, &error));
    static_cast<void>(leases.Query(
        leases.Context, {}, &payload, &error));
    const tye::abi::ExecutionContextIdentity execution{
        .ExecutionSet = 1,
        .Epoch = 1,
        .CommandHost = 1,
        .CommandSlot = 1,
        .CommandGeneration = 1,
    };
    leases.EndExecution(leases.Context, &execution);

    auto transaction = std::move(begun).Value();
    constexpr auto type = tye::StableTypeIdOf<ReloadResourceProbe>();
    const tye::ResourceSlotHandle invalid{9999, 1};
    auto allocated = transaction->AllocateUntyped(type);
    if (allocated) {
        static_cast<void>(transaction->ReleaseUntyped(
            type, allocated.Value()));
    }
    static_cast<void>(transaction->RetainUntyped(type, invalid));
    static_cast<void>(transaction->StageBindingUntyped(type, invalid, 1));
    static_cast<void>(
        transaction->RollbackStagedBindingUntyped(type, invalid));
    static_cast<void>(transaction->IsActiveUntyped(type, invalid));
    static_cast<void>(transaction->GetRevisionUntyped(type, invalid));
    static_cast<void>(transaction->ReadBindingUntyped(type, invalid));
    static_cast<void>(transaction->Preflight());
    static_cast<void>(transaction->CommitAtEpochBoundary());
    tye::resource_manager_test::SetRegistryHook(nullptr);
    ActiveProviderClaimCount = nullptr;

    test.Check(
        claims.load(std::memory_order_acquire) == 15,
        "the five payload lease and ten reload transaction entries did not share the provider claim path");
}

void TestLeaseAndReloadClaimsBlockHostShutdown(TestContext& test) {
    {
        tye::EventLog events;
        tye::ResourceManager resources(events, tye::test::ExplicitResourceBudget());
        const tye::ModuleGenerationOwner owner{{51, 1}, 1};
        auto created = resources.CreateResourceHostApi(owner);
        test.Check(static_cast<bool>(created),
                   "lease shutdown race fixture should create a Host API");
        if (!created) return;
        auto binding = std::move(created).Value();
        const tye::abi::ExecutionContextIdentity execution{
            .ExecutionSet = 1,
            .Epoch = 1,
            .CommandHost = 1,
            .CommandSlot = 1,
            .CommandGeneration = 1,
        };
        tye::Result<void> blocked = tye::Result<void>::Success();
        {
            ScopedResourceHostCallBarrier barrier(
                tye::resource_manager_test::RegistryPhase::ProviderClaimed);
            std::thread lease([&] {
                binding.Api.Leases.EndExecution(
                    binding.Api.Leases.Context, &execution);
            });
            barrier.WaitUntilClaimed();
            blocked = resources.PrepareHostShutdown(
                std::chrono::steady_clock::now() +
                std::chrono::milliseconds(20));
            barrier.Release();
            lease.join();
        }
        const auto retired = resources.PrepareHostShutdown(
            std::chrono::steady_clock::now() +
            std::chrono::milliseconds(100));
        test.Check(
            !blocked && blocked.GetError().Code() ==
                            "resource.host_shutdown_blocked" &&
                retired,
            "an in-flight payload lease call did not retain the Resource Host until its bounded shutdown retry");
    }

    {
        tye::EventLog events;
        tye::ResourceManager resources(events, tye::test::ExplicitResourceBudget());
        const tye::ModuleGenerationOwner previous{{52, 1}, 1};
        const tye::ModuleGenerationOwner candidate{{52, 1}, 2};
        auto begun = resources.BeginReload(previous, candidate);
        test.Check(static_cast<bool>(begun),
                   "reload shutdown race fixture should begin");
        if (!begun) return;
        auto transaction = std::move(begun).Value();
        constexpr auto type = tye::StableTypeIdOf<ReloadResourceProbe>();
        tye::Result<tye::Revision> query =
            tye::Result<tye::Revision>::Failure("not_started", "not started");
        tye::Result<void> blocked = tye::Result<void>::Success();
        {
            ScopedResourceHostCallBarrier barrier(
                tye::resource_manager_test::RegistryPhase::ProviderClaimed);
            std::thread reader([&] {
                query = transaction->GetRevisionUntyped(type, {9999, 1});
            });
            barrier.WaitUntilClaimed();
            blocked = resources.PrepareHostShutdown(
                std::chrono::steady_clock::now() +
                std::chrono::milliseconds(20));
            barrier.Release();
            reader.join();
        }
        transaction.reset();
        const auto retired = resources.PrepareHostShutdown(
            std::chrono::steady_clock::now() +
            std::chrono::milliseconds(100));
        test.Check(
            !blocked && blocked.GetError().Code() ==
                            "resource.host_shutdown_blocked" &&
                !query && retired,
            "an in-flight reload transaction did not retain the Resource Host until its bounded shutdown retry");
    }

    {
        tye::EventLog events;
        tye::ResourceManager resources(events, tye::test::ExplicitResourceBudget());
        const tye::ModuleGenerationOwner previous{{53, 1}, 1};
        const tye::ModuleGenerationOwner candidate{{53, 1}, 2};
        auto begun = resources.BeginReload(previous, candidate);
        test.Check(static_cast<bool>(begun),
                   "callback-owned reload fixture should begin");
        if (!begun) return;
        auto transaction = std::move(begun).Value();
        const auto api = transaction->HostApi().Api;
        constexpr auto type = tye::StableTypeIdOf<ReloadResourceProbe>();
        std::uint32_t active = 1;
        {
            ScopedResourceHostCallBarrier barrier;
            std::thread callback([&] {
                active = api.IsActive(api.Context, type, {9999, 1});
            });
            barrier.WaitUntilClaimed();
            transaction.reset();
            barrier.Release();
            callback.join();
        }
        const auto retired = resources.PrepareHostShutdown(
            std::chrono::steady_clock::now() +
            std::chrono::milliseconds(100));
        test.Check(
            active == 0 && retired,
            "the callback-scoped final reload reference self-deadlocked or escaped the provider cleanup ledger");
    }
}

void TestGlobalMetadataBudget(TestContext& test) {
    constexpr auto subsystem = tye::BudgetSubsystemIndex(tye::BudgetSubsystem::Resource);
    constexpr auto type = tye::StableTypeIdOf<ReloadResourceProbe>();
    const tye::ModuleGenerationOwner owner{{62, 1}, 1};
    {
        auto created = tye::BudgetLedger::Create(tye::BudgetLedgerConfig::Defaults());
        if (!created) { test.Check(false, "close-admission ledger failed"); return; }
        auto budget = std::move(created).Value();
        tye::EventLog events;
        tye::ResourceManager warm(events, budget.get()), fresh(events, budget.get());
        auto existing = warm.AllocateUntyped(type, owner);
        const auto before = warm.DiagnosticSnapshot();
        budget->CloseOrdinaryAdmission();
        auto deniedWarm = warm.AllocateUntyped(type, owner);
        auto deniedFresh = fresh.AllocateUntyped(type, owner);
        test.Check(existing && !deniedWarm && !deniedFresh &&
                       warm.DiagnosticSnapshot().GlobalMetadataAllocatorBytes == before.GlobalMetadataAllocatorBytes &&
                       warm.DiagnosticSnapshot().Resources.size() == 1 &&
                       fresh.DiagnosticSnapshot().Resources.empty(),
                   "warm aggregate reservation bypassed closed ordinary admission");
        if (existing) test.Check(static_cast<bool>(warm.ReleaseUntyped(type, existing.Value(), owner)),
                                "close blocked Resource release/refund");
        budget->OpenOrdinaryAdmission();
        test.Check(static_cast<bool>(fresh.AllocateUntyped(type, owner)),
                   "ordinary Resource admission did not reopen");
    }
    const auto ledger = [](std::uint64_t limit) {
        auto config = tye::BudgetLedgerConfig::Defaults();
        config.Subsystems[subsystem] = {limit - 1, limit, limit + 1};
        auto created = tye::BudgetLedger::Create(config);
        if (!created) throw std::runtime_error(std::string(created.GetError().Message()));
        return std::move(created).Value();
    };
    std::uint64_t oneHandleBytes = 0;
    {
        struct FailingMemory final : std::pmr::memory_resource {
            void* do_allocate(std::size_t, std::size_t) override { throw std::bad_alloc(); }
            void do_deallocate(void*, std::size_t, std::size_t) override {}
            bool do_is_equal(const std::pmr::memory_resource& other) const noexcept override {
                return this == &other;
            }
        } upstream;
        auto budget = ledger(1024 * 1024);
        tye::detail::ResourceMetadataMemory memory(budget.get(), &upstream);
        bool rejected = false;
        try { static_cast<void>(memory.allocate(64, 64)); }
        catch (const std::bad_alloc&) { rejected = true; }
        test.Check(rejected && memory.Bytes() == 0 &&
                       budget->Snapshot().Subsystems[subsystem].ChargedBytes == 0 &&
                       budget->Snapshot().Subsystems[subsystem].Values[tye::BudgetValueKindIndex(tye::BudgetValueKind::Known)].Sources == 0,
                   "upstream allocation failure leaked aggregate reservation/bytes");
        tye::detail::ResourceMetadataMemory live(budget.get());
        auto* allocation = live.allocate(64, 64);
        rejected = false;
        try { static_cast<void>(live.allocate(std::numeric_limits<std::size_t>::max(), 8)); }
        catch (const std::bad_alloc&) { rejected = true; }
        test.Check(rejected && live.Bytes() == 64 &&
                       budget->Snapshot().Subsystems[subsystem].ChargedBytes == 64,
                   "aggregate checked-add overflow changed live charge");
        live.deallocate(allocation, 64, 64);
    }
    {
        auto budget = ledger(1024 * 1024);
        tye::EventLog events;
        std::shared_ptr<const tye::detail::ResourceLayoutProofState> proof;
        std::weak_ptr<const tye::detail::ResourceLayoutProofState> weak;
        {
            tye::ResourceManager resources(events, budget.get());
            auto allocated = resources.AllocateUntyped(type, owner);
            if (!allocated) { test.Check(false, "global metadata probe failed"); return; }
            auto captured = resources.CaptureLayoutProofUntyped(type, allocated.Value());
            if (!captured) { test.Check(false, "global metadata proof missing"); return; }
            proof = std::move(captured).Value().Lifetime;
            weak = proof;
            oneHandleBytes = resources.DiagnosticSnapshot().GlobalMetadataAllocatorBytes;
            test.Check(oneHandleBytes > 0 && budget->Snapshot().Subsystems[subsystem].ChargedBytes == oneHandleBytes,
                       "global storage/proof allocations did not match aggregate ledger");
            test.Check(static_cast<bool>(resources.ReleaseUntyped(type, allocated.Value(), owner)),
                       "global resource release failed");
            test.Check(resources.DiagnosticSnapshot().Resources.empty() &&
                           resources.DiagnosticSnapshot().GlobalMetadataAllocatorBytes == oneHandleBytes,
                       "erase refunded retained vector capacity or external proof");
        }
        const auto controlBytes = budget->Snapshot().Subsystems[subsystem].ChargedBytes;
        test.Check(controlBytes > 0 && controlBytes < oneHandleBytes,
                   "Manager destruction failed to separate vectors from retained proof");
        proof.reset();
        test.Check(weak.expired() && budget->Snapshot().Subsystems[subsystem].ChargedBytes == controlBytes,
                   "last strong reference refunded still-live weak control block");
        weak.reset();
        test.Check(budget->Snapshot().Subsystems[subsystem].ChargedBytes == 0,
                   "last weak reference did not autonomously refund allocator owner");
    }
    std::uint64_t growthPeak = 0;
    for (int pass = 0; pass != 2; ++pass) {
        auto budget = ledger(pass == 0 ? 1024 * 1024 : growthPeak - 1);
        tye::EventLog events;
        tye::ResourceManager resources(events, budget.get());
        auto first = resources.AllocateUntyped(type, owner);
        auto second = resources.AllocateUntyped(type, owner);
        auto snapshot = resources.DiagnosticSnapshot();
        if (pass == 0) {
            growthPeak = budget->Snapshot().Subsystems[subsystem].HighWaterBytes;
            test.Check(first && second && growthPeak > snapshot.GlobalMetadataAllocatorBytes,
                       "global vector growth omitted simultaneously live old buffers");
            if (!first || !second || growthPeak <= snapshot.GlobalMetadataAllocatorBytes) return;
        } else {
            test.Check(first && !second && snapshot.Resources.size() == 1 &&
                           snapshot.GlobalMetadataAllocatorBytes == oneHandleBytes &&
                           budget->Snapshot().Subsystems[subsystem].ChargedBytes == oneHandleBytes,
                       "growth peak rejection leaked temporary buffer/proof or published a Handle");
        }
    }
    for (auto limit : {std::uint64_t{1}, oneHandleBytes - 1, oneHandleBytes}) {
        auto budget = ledger(limit);
        tye::EventLog events;
        tye::ResourceManager resources(events, budget.get());
        auto binding = resources.CreateResourceHostApi(owner);
        if (!binding) { test.Check(false, "ordinary C resource host missing"); return; }
        const auto api = binding.Value().Api;
        tye::abi::ResourceIdentity output{};
        tye::abi::ModuleError error{};
        auto admitted = api.Allocate(api.Context, type, &output, &error);
        if (limit < oneHandleBytes) {
            test.Check(admitted == 0 && resources.DiagnosticSnapshot().Resources.empty() &&
                           budget->Snapshot().Subsystems[subsystem].ChargedBytes == 0 &&
                           resources.DiagnosticSnapshot().GlobalMetadataAllocatorBytes == 0,
                       "ordinary C allocation budget failure published state or leaked reservation");
        } else {
            auto before = resources.DiagnosticSnapshot();
            auto failed = resources.AllocateUntyped(type, owner);
            auto after = resources.DiagnosticSnapshot();
            test.Check(admitted != 0 && !failed && failed.GetError().Code() == "resource.metadata_budget_exhausted" &&
                           after.Resources.size() == 1 && after.Resources.front().Owner == owner &&
                           after.GlobalMetadataAllocatorBytes == before.GlobalMetadataAllocatorBytes,
                       "global growth failure changed owner/handles/live capacity");
            tye::ResourceManager second(events, budget.get());
            test.Check(!second.AllocateUntyped(type, owner) &&
                           second.DiagnosticSnapshot().GlobalMetadataAllocatorBytes == 0,
                       "another Manager bypassed the shared aggregate budget");
        }
    }
    {
        auto budget = ledger(16 * 1024 * 1024);
        tye::EventLog events;
        {
            tye::ResourceManager resources(events, budget.get());
            for (int index = 0; index != 2048; ++index) {
                if (!resources.AllocateUntyped(type, owner)) {
                    test.Check(false, "per-Handle reservation slots limited ordinary resources");
                    break;
                }
            }
            auto snapshot = resources.DiagnosticSnapshot();
            test.Check(snapshot.Resources.size() == 2048 && snapshot.GlobalMetadataBudgetCovered &&
                           budget->Snapshot().Subsystems[subsystem].Values[tye::BudgetValueKindIndex(tye::BudgetValueKind::Known)].Sources == 1,
                       "global metadata did not use one aggregate reservation");
            auto begun = resources.BeginReload(owner, {{62, 1}, 2});
            if (!begun) { test.Check(false, "global plus reload budget fixture failed"); return; }
            auto transaction = std::move(begun).Value();
            test.Check(static_cast<bool>(transaction->AllocateUntyped(type)), "reload global allocation failed");
            snapshot = resources.DiagnosticSnapshot();
            test.Check(budget->Snapshot().Subsystems[subsystem].ChargedBytes ==
                           snapshot.GlobalMetadataAllocatorBytes + snapshot.CleanupMetadataBudgetBytes,
                       "reload tracking/global storage were omitted or counted twice");
        }
        test.Check(budget->Snapshot().Subsystems[subsystem].ChargedBytes == 0,
                   "aggregate metadata leaked after Manager destruction");
        tye::ResourceManager uncovered(events, nullptr);
        test.Check(uncovered.AllocateUntyped(type, owner) &&
                       !uncovered.DiagnosticSnapshot().GlobalMetadataBudgetCovered &&
                       uncovered.DiagnosticSnapshot().GlobalMetadataAllocatorBytes > 0,
                   "standalone mode lost explicit uncovered diagnostics");
    }
}

void TestReloadBudgetRequirement(TestContext& test) {
    tye::EventLog events;
    const tye::ModuleGenerationOwner previous{{60, 1}, 1};
    const tye::ModuleGenerationOwner candidate{{60, 1}, 2};
    {
        tye::ResourceManager resources(events, nullptr);
        auto ordinary = resources.Allocate<ReloadResourceProbe>(previous);
        const auto before = resources.DiagnosticSnapshot();
        auto rejected = resources.BeginReload(previous, candidate);
        const auto after = resources.DiagnosticSnapshot();
        test.Check(ordinary && !rejected && rejected.GetError().Code() == "resource.reload_budget_required" &&
                       after.CleanupTransactions.empty() && after.Resources.size() == before.Resources.size(),
                   "reload without an explicit ledger created state instead of failing closed");
    }
    {
        auto created = tye::BudgetLedger::Create(tye::BudgetLedgerConfig::Defaults());
        test.Check(static_cast<bool>(created), "could not create explicit reload ledger");
        if (!created) return;
        auto budget = std::move(created).Value();
        tye::ResourceManager resources(events, budget.get());
        auto begun = resources.BeginReload(previous, candidate);
        test.Check(begun && budget->Snapshot().Subsystems[tye::BudgetSubsystemIndex(tye::BudgetSubsystem::Resource)].ChargedBytes > 0,
                   "a live Resource reload transaction did not consume its explicit ledger");
        if (begun) {
            auto transaction = std::move(begun).Value();
            transaction.reset();
        }
        test.Check(budget->Snapshot().Subsystems[tye::BudgetSubsystemIndex(tye::BudgetSubsystem::Resource)].ChargedBytes == 0,
                   "reload destruction did not return its ledger reservation");
    }
}

void TestReloadMetadataBudget(TestContext& test) {
    constexpr auto base = tye::detail::ReloadMetadataBaseCharge;
    constexpr auto subsystem = tye::BudgetSubsystemIndex(tye::BudgetSubsystem::Resource);
    constexpr auto type = tye::StableTypeIdOf<ReloadResourceProbe>();
    const tye::ModuleGenerationOwner previous{{61, 1}, 1};
    const tye::ModuleGenerationOwner candidate{{61, 1}, 2};
    std::uint64_t globalSingle = 0;
    {
        tye::EventLog events;
        tye::ResourceManager probe(events);
        auto allocated = probe.AllocateUntyped(type, previous);
        if (!allocated) { test.Check(false, "global capacity probe failed"); return; }
        globalSingle = probe.DiagnosticSnapshot().GlobalMetadataAllocatorBytes;
    }
    const auto ledger = [](std::uint64_t limit) {
        auto config = tye::BudgetLedgerConfig::Defaults();
        config.Subsystems[subsystem] = {limit - 1, limit, limit + 1};
        auto created = tye::BudgetLedger::Create(config);
        if (!created) throw std::runtime_error(std::string(created.GetError().Message()));
        return std::move(created).Value();
    };
    {
        auto budget = ledger(base - 1);
        tye::EventLog events;
        auto resourceOwner = std::make_unique<tye::ResourceManager>(events, budget.get());
        auto& resources = *resourceOwner;
        auto rejected = resources.BeginReload(previous, candidate);
        test.Check(!rejected && resources.DiagnosticSnapshot().CleanupTransactions.empty() &&
                       budget->Snapshot().Subsystems[subsystem].ChargedBytes == 0,
                   "base admission failure left a cleanup slot or budget charge");
    }
    {
        // Two tracking handles need 16 bytes finally, but 8+16 while growing.
        constexpr auto handleBytes = sizeof(tye::ResourceSlotHandle);
        auto budget = ledger(globalSingle + base + 3 * handleBytes - 1);
        tye::EventLog events;
        auto resourceOwner = std::make_unique<tye::ResourceManager>(events, budget.get());
        auto& resources = *resourceOwner;
        auto begun = resources.BeginReload(previous, candidate);
        test.Check(static_cast<bool>(begun), "peak budget fixture could not begin");
        if (!begun) return;
        auto transaction = std::move(begun).Value();
        auto first = transaction->AllocateUntyped(type);
        const auto before = budget->Snapshot().Subsystems[subsystem].ChargedBytes;
        auto rejected = transaction->AllocateUntyped(type);
        test.Check(first && !rejected && before == globalSingle + base + handleBytes &&
                       budget->Snapshot().Subsystems[subsystem].ChargedBytes == before &&
                       resources.DiagnosticSnapshot().Resources.size() == 1,
                   "vector growth ignored simultaneous old/new storage or leaked failed admission");
        test.Check(transaction->Rollback().Complete(), "peak budget rollback failed");
        test.Check(resources.DiagnosticSnapshot().CleanupMetadataBudgetBytes == base + handleBytes &&
                       budget->Snapshot().Subsystems[subsystem].ChargedBytes ==
                           resources.DiagnosticSnapshot().GlobalMetadataAllocatorBytes + base + handleBytes,
                   "clear refunded vector capacity before its actual deallocation");
        transaction.reset();
        test.Check(budget->Snapshot().Subsystems[subsystem].ChargedBytes ==
                       resources.DiagnosticSnapshot().GlobalMetadataAllocatorBytes,
                   "transaction destruction did not refund tracking capacity");
    }
    {
        auto budget = ledger(1024 * 1024);
        tye::EventLog events;
        auto resourceOwner = std::make_unique<tye::ResourceManager>(events, budget.get());
        auto& resources = *resourceOwner;
        auto begun = resources.BeginReload(previous, candidate);
        if (!begun) { test.Check(false, "allocator fixture could not begin"); return; }
        auto transaction = std::move(begun).Value();
        using tye::resource_manager_test::ProbeReloadMetadataAllocation;
        auto invalidHandle = transaction->AllocateUntyped(0);
        test.Check(!invalidHandle && resources.DiagnosticSnapshot().Resources.empty() &&
                       budget->Snapshot().Subsystems[subsystem].ChargedBytes == base,
                   "local Handle rejection retained provisional tracking capacity");
        test.Check(ProbeReloadMetadataAllocation(*transaction, 7, 64) &&
                       !ProbeReloadMetadataAllocation(*transaction, std::numeric_limits<std::size_t>::max(), 8) &&
                       !ProbeReloadMetadataAllocation(*transaction, 8, 3) &&
                       !ProbeReloadMetadataAllocation(*transaction, 8, 0) &&
                       budget->Snapshot().Subsystems[subsystem].ChargedBytes == base,
                   "alignment/overflow probes changed live allocator charge");
        tye::resource_manager_test::FailNextReloadCleanup(
            tye::resource_manager_test::ReloadCleanupFailure::MetadataAllocator);
        auto failed = transaction->AllocateUntyped(type);
        test.Check(!failed && resources.DiagnosticSnapshot().Resources.empty() &&
                       budget->Snapshot().Subsystems[subsystem].ChargedBytes == base,
                   "allocation exception after reservation leaked budget or candidate Handle");
        auto allocated = transaction->AllocateUntyped(type);
        auto second = transaction->AllocateUntyped(type);
        auto evidence = resources.DiagnosticSnapshot();
        test.Check(allocated && second && evidence.CleanupTransactions.size() == 1 &&
                       evidence.CleanupTransactions.front().PeakAllocatorBytes >= 3 * sizeof(tye::ResourceSlotHandle) &&
                       !evidence.CleanupTransactions.front().AccountingFailed,
                   "successful growth omitted peak allocator evidence or failed recovery");
        if (!allocated) return;
        auto proof = resources.CaptureLayoutProofUntyped(type, allocated.Value());
        if (!proof) { test.Check(false, "budget retention proof missing"); return; }
        auto lifetime = std::move(proof).Value().Lifetime;
        auto* state = const_cast<tye::detail::ResourceLayoutProofState*>(lifetime.get());
        const bool claimed = state->TryClaim(state->Revision.load(std::memory_order_acquire));
        test.Check(claimed, "budget retention claim failed");
        if (!claimed) return;
        const auto retainedCharge = resources.DiagnosticSnapshot().CleanupMetadataBudgetBytes;
        transaction.reset();
        test.Check(resources.DiagnosticSnapshot().CleanupTransactions.front().Retained &&
                       resources.DiagnosticSnapshot().CleanupMetadataBudgetBytes == retainedCharge &&
                       budget->Snapshot().Subsystems[subsystem].ChargedBytes == retainedCharge +
                           resources.DiagnosticSnapshot().GlobalMetadataAllocatorBytes,
                   "retained cleanup refunded still-owned metadata");
        state->ReleaseClaim();
        lifetime.reset();
        auto retired = resources.PrepareHostShutdown(std::chrono::steady_clock::now() + std::chrono::milliseconds(100));
        test.Check(retired && resources.DiagnosticSnapshot().CleanupTransactions.empty() &&
                       budget->Snapshot().Subsystems[subsystem].ChargedBytes ==
                           resources.DiagnosticSnapshot().GlobalMetadataAllocatorBytes,
                   "Host retirement did not deallocate and refund retained metadata");
    }
    std::uint64_t stagedBytes = 0;
    for (int pass = 0; pass != 3; ++pass) {
        auto budget = ledger(pass == 0 ? 1024 * 1024 :
            globalSingle + base + stagedBytes - 1 + (pass == 2 ? sizeof(tye::ResourceSlotHandle) : 0));
        tye::EventLog events;
        auto resourceOwner = std::make_unique<tye::ResourceManager>(events, budget.get());
        auto& resources = *resourceOwner;
        auto existing = resources.Allocate<ReloadResourceProbe>(previous);
        auto begun = resources.BeginReload(previous, candidate);
        if (!existing || !begun) { test.Check(false, "stage budget fixture failed"); return; }
        auto transaction = std::move(begun).Value();
        auto staged = transaction->StageBindingUntyped(type,
            {existing.Value().Index, existing.Value().Generation}, 9);
        const auto evidence = resources.DiagnosticSnapshot();
        if (pass == 0) {
            stagedBytes = evidence.CleanupAllocatorBytes;
            test.Check(staged && stagedBytes > 1, "stage fixture did not measure allocator bytes");
            if (!staged || stagedBytes <= 1) return;
        } else if (pass == 1) {
            test.Check(!staged && evidence.CleanupAllocatorBytes == 0 &&
                           budget->Snapshot().Subsystems[subsystem].ChargedBytes == globalSingle + base,
                       "second staged container budget failure retained first container storage");
            auto prepared = transaction->Preflight();
            auto committed = transaction->CommitAtEpochBoundary();
            test.Check(prepared && committed == tye::ResourceReloadCommitStatus::Committed &&
                           resources.DiagnosticSnapshot().Resources.front().Owner == previous,
                       "failed Stage admission unexpectedly transferred the previous owner");
        } else {
            const auto before = budget->Snapshot().Subsystems[subsystem].ChargedBytes;
            auto prepared = transaction->Preflight();
            const auto after = resources.DiagnosticSnapshot();
            test.Check(staged && !prepared && after.CleanupAllocatorBytes == stagedBytes &&
                           budget->Snapshot().Subsystems[subsystem].ChargedBytes == before &&
                           after.Resources.front().Owner == previous &&
                           !after.Resources.front().ActiveBinding.has_value(),
                       "transfer-plan budget rejection published state or leaked its temporary allocation");
        }
        transaction.reset();
        test.Check(budget->Snapshot().Subsystems[subsystem].ChargedBytes == globalSingle,
                   "staged transaction did not refund all metadata");
    }
    {
        auto budget = ledger(1024 * 1024);
        tye::EventLog events;
        auto resourceOwner = std::make_unique<tye::ResourceManager>(events, budget.get());
        auto& resources = *resourceOwner;
        std::vector<std::shared_ptr<tye::ResourceReloadHostTransaction>> transactions;
        for (int i = 0; i != 64; ++i) {
            auto begun = resources.BeginReload(previous, candidate);
            if (!begun) { test.Check(false, "cleanup capacity fixture failed early"); return; }
            transactions.push_back(std::move(begun).Value());
        }
        auto rejected = resources.BeginReload(previous, candidate);
        test.Check(!rejected && resources.DiagnosticSnapshot().CleanupTransactions.size() == 64 &&
                       budget->Snapshot().Subsystems[subsystem].ChargedBytes == 64 * base,
                   "cleanup slot rejection leaked its provisional budget reservation");
        transactions.clear();
        test.Check(budget->Snapshot().Subsystems[subsystem].ChargedBytes == 0,
                   "cleanup capacity fixture retained released reservations");
    }
    {
        auto budget = ledger(base);
        tye::EventLog events;
        auto firstOwner = std::make_unique<tye::ResourceManager>(events, budget.get());
        auto secondOwner = std::make_unique<tye::ResourceManager>(events, budget.get());
        auto& first = *firstOwner;
        auto& second = *secondOwner;
        auto admitted = first.BeginReload(previous, candidate);
        auto rejected = second.BeginReload(previous, candidate);
        test.Check(admitted && !rejected && second.DiagnosticSnapshot().CleanupTransactions.empty(),
                   "separate ResourceManagers bypassed the shared Resource budget");
        if (admitted) { auto transaction = std::move(admitted).Value(); transaction.reset(); }
        test.Check(static_cast<bool>(second.BeginReload(previous, candidate)),
                   "shared Resource budget did not recover after actual release");
    }
}

void TestReloadAdmissionExceptionSafety(TestContext& test) {
    using Failure = tye::resource_manager_test::ReloadCleanupFailure;
    for (const auto failure : {Failure::CandidateTrackingAllocation, Failure::StagedBindingAllocation}) {
        tye::EventLog events;
        tye::ResourceManager resources(events, tye::test::ExplicitResourceBudget());
        const tye::ModuleGenerationOwner previous{{59, 1}, 1};
        const tye::ModuleGenerationOwner candidate{{59, 1}, 2};
        constexpr auto type = tye::StableTypeIdOf<ReloadResourceProbe>();
        auto existing = resources.Allocate<ReloadResourceProbe>(previous);
        auto begun = resources.BeginReload(previous, candidate);
        test.Check(existing && begun, "exception admission fixture could not begin");
        if (!existing || !begun) return;
        auto transaction = std::move(begun).Value();
        const tye::ResourceSlotHandle handle{existing.Value().Index, existing.Value().Generation};
        bool escaped = false;
        bool rejected = false;
        tye::resource_manager_test::FailNextReloadCleanup(failure);
        try {
            if (failure == Failure::CandidateTrackingAllocation) {
                rejected = !transaction->AllocateUntyped(type);
            } else {
                rejected = !transaction->StageBindingUntyped(type, handle, 9);
            }
        } catch (...) { escaped = true; }
        const auto snapshot = resources.DiagnosticSnapshot();
        test.Check(!escaped && rejected && snapshot.Resources.size() == 1 &&
                       snapshot.Resources.front().Owner == previous,
                   "failed reload metadata admission escaped or published an untracked candidate Handle");
        const auto prepared = transaction->Preflight();
        const auto committed = transaction->CommitAtEpochBoundary();
        const auto finalSnapshot = resources.DiagnosticSnapshot();
        test.Check(prepared && committed == tye::ResourceReloadCommitStatus::Committed &&
                       finalSnapshot.Resources.size() == 1 && finalSnapshot.Resources.front().Owner == previous &&
                       !finalSnapshot.Resources.front().ActiveBinding.has_value(),
                   "failed staged binding admission silently retained and transferred the previous owner");
    }
}

void TestLastReloadReferenceRetainsBlockedCleanup(TestContext& test) {
    tye::EventLog events;
    tye::ResourceManager resources(events, tye::test::ExplicitResourceBudget());
    const tye::ModuleGenerationOwner previous{{50, 1}, 1};
    const tye::ModuleGenerationOwner candidate{{50, 1}, 2};
    constexpr auto type = tye::StableTypeIdOf<ReloadResourceProbe>();
    auto begun = resources.BeginReload(previous, candidate);
    test.Check(static_cast<bool>(begun),
               "retained reload cleanup fixture should begin");
    if (!begun) return;
    auto transaction = std::move(begun).Value();
    auto allocated = transaction->AllocateUntyped(type);
    test.Check(static_cast<bool>(allocated),
               "retained reload cleanup fixture should allocate a candidate resource");
    if (!allocated) return;
    auto proof = resources.CaptureLayoutProofUntyped(type, allocated.Value());
    test.Check(static_cast<bool>(proof),
               "retained reload cleanup fixture should capture a layout proof");
    if (!proof) return;
    auto proofLifetime = std::move(proof).Value().Lifetime;
    auto* proofState = const_cast<tye::detail::ResourceLayoutProofState*>(
        proofLifetime.get());
    const bool claimed = proofState != nullptr && proofState->TryClaim(
        proofState->Revision.load(std::memory_order_acquire));
    test.Check(claimed,
               "retained reload cleanup fixture should claim its layout proof");
    if (!claimed) return;

    transaction.reset();
    const auto blocked = resources.PrepareHostShutdown(
        std::chrono::steady_clock::now());
    const auto evidence = resources.DiagnosticSnapshot();
    test.Check(evidence.CleanupTransactions.size() == 1 &&
                   evidence.CleanupTransactions.front().PreviousOwner == previous &&
                   evidence.CleanupTransactions.front().CandidateOwner == candidate &&
                   evidence.CleanupTransactions.front().Retained &&
                   !evidence.CleanupTransactions.front().Claimed &&
                   evidence.CleanupTransactions.front().LastBlocker != 0 &&
                   evidence.CleanupTransactions.front().RemainingResources == 1 &&
                   evidence.CleanupMetadataBytesCovered && !evidence.CleanupDynamicBytesUnknown &&
                   evidence.CleanupMetadataUncoveredEstimateBytes == 0 &&
                   evidence.CleanupMetadataBudgetBytes > 0,
               "production diagnostics lost retained Resource owner/blocker or its live metadata reservation");
    proofState->ReleaseClaim();
    proofLifetime.reset();
    const auto retired = resources.PrepareHostShutdown(
        std::chrono::steady_clock::now() + std::chrono::milliseconds(100));
    test.Check(
        !blocked && blocked.GetError().Code() ==
                        "resource.host_shutdown_blocked" &&
            retired && !resources.IsActiveUntyped(type, allocated.Value()),
        "the final reload reference dropped blocked candidate cleanup instead of transferring it to the Host ledger");
    test.Check(resources.DiagnosticSnapshot().CleanupTransactions.empty(),
               "reaped Resource transactions remained in production diagnostics");
}

struct LateQuarantineBarrier final {
    std::binary_semaphore Observed{0}, Continue{0};
    std::atomic<bool> TimedOut{false};
};
LateQuarantineBarrier* ActiveLateQuarantineBarrier = nullptr;
void HoldShutdownBeforeLateQuarantine(tye::resource_manager_test::PipelineLifecyclePhase phase) noexcept {
    if (phase != tye::resource_manager_test::PipelineLifecyclePhase::ShutdownObserve ||
        ActiveLateQuarantineBarrier == nullptr) return;
    ActiveLateQuarantineBarrier->Observed.release();
    if (!ActiveLateQuarantineBarrier->Continue.try_acquire_for(std::chrono::seconds(5)))
        ActiveLateQuarantineBarrier->TimedOut = true;
}

void TestLateQuarantineBlocksShutdownSuccess(TestContext& test) {
    tye::EventLog events;
    tye::ResourceManager resources(events, tye::test::ExplicitResourceBudget());
    tye::resource_manager_test::FailNextReloadCleanup(
        tye::resource_manager_test::ReloadCleanupFailure::CorruptReservationToken);
    auto begun = resources.BeginReload({{750, 1}, 1}, {{750, 1}, 2});
    if (!begun) { test.Check(false, "late quarantine transaction"); return; }
    auto transaction = std::move(begun).Value();
    auto handle = transaction->AllocateUntyped(tye::StableTypeIdOf<ReloadResourceProbe>());
    if (!handle) { test.Check(false, "late quarantine identity"); return; }
    auto proof = resources.CaptureLayoutProofUntyped(tye::StableTypeIdOf<ReloadResourceProbe>(), handle.Value());
    if (!proof) { test.Check(false, "late quarantine proof"); return; }
    auto* state = const_cast<tye::detail::ResourceLayoutProofState*>(proof.Value().Lifetime.get());
    const bool claimed = state->TryClaim(state->Revision.load());
    if (!claimed) { test.Check(false, "late quarantine layout claim"); return; }
    LateQuarantineBarrier barrier;
    ActiveLateQuarantineBarrier = &barrier;
    tye::resource_manager_test::SetPipelineLifecycleHook(&HoldShutdownBeforeLateQuarantine);
    auto stopped = tye::Result<void>::Failure("pending", "pending");
    std::thread shutdown([&] {
        stopped = resources.PrepareHostShutdown(std::chrono::steady_clock::now() + std::chrono::seconds(3));
    });
    const bool entered = barrier.Observed.try_acquire_for(std::chrono::seconds(2));
    transaction.reset(); // Original reserved slot retains the blocked, corrupt-token transaction.
    const auto retained = resources.DiagnosticSnapshot();
    state->ReleaseClaim();
    proof.Value().Lifetime.reset();
    barrier.Continue.release();
    shutdown.join();
    tye::resource_manager_test::SetPipelineLifecycleHook(nullptr);
    ActiveLateQuarantineBarrier = nullptr;
    const auto drained = resources.DiagnosticSnapshot();
    test.Check(entered && !barrier.TimedOut && retained.ProcessQuarantined &&
                   retained.CleanupTransactions.size() == 1 && drained.ProcessQuarantined &&
                   drained.CleanupTransactions.empty(),
               "quarantine must arise after entry check while the original slot can still drain");
    std::cout << "late quarantine shutdown: success=" << stopped.IsSuccess()
              << " quarantined=" << drained.ProcessQuarantined
              << " slots=" << drained.CleanupTransactions.size() << '\n';
    test.Check(!stopped && stopped.GetError().Code() == "resource.host_process_quarantined",
               "late sticky quarantine must block the final shutdown success even after slots drain");
}

void TestInvalidReloadCleanupTokenQuarantinesProvider(TestContext& test) {
    tye::EventLog events;
    auto resources = std::make_unique<tye::ResourceManager>(events, tye::test::ExplicitResourceBudget());
    const tye::ModuleGenerationOwner previous{{54, 1}, 1};
    const tye::ModuleGenerationOwner candidate{{54, 1}, 2};
    constexpr auto type = tye::StableTypeIdOf<ReloadResourceProbe>();
    tye::resource_manager_test::FailNextReloadCleanup(
        tye::resource_manager_test::ReloadCleanupFailure::
            CorruptReservationToken);
    auto begun = resources->BeginReload(previous, candidate);
    test.Check(static_cast<bool>(begun),
               "owner-lost cleanup fixture should begin one reload");
    if (!begun) return;
    auto transaction = std::move(begun).Value();
    auto allocated = transaction->AllocateUntyped(type);
    test.Check(static_cast<bool>(allocated),
               "owner-lost cleanup fixture should allocate one Resource");
    if (!allocated) return;
    auto proof = resources->CaptureLayoutProofUntyped(type, allocated.Value());
    test.Check(static_cast<bool>(proof),
               "owner-lost cleanup fixture should capture a layout proof");
    if (!proof) return;
    auto proofLifetime = std::move(proof).Value().Lifetime;
    auto* proofState = const_cast<tye::detail::ResourceLayoutProofState*>(
        proofLifetime.get());
    const bool claimed = proofState != nullptr && proofState->TryClaim(
        proofState->Revision.load(std::memory_order_acquire));
    test.Check(claimed,
               "owner-lost cleanup fixture should claim its layout proof");
    if (!claimed) return;

    transaction.reset();
    const auto quarantined = resources->PrepareHostShutdown(
        std::chrono::steady_clock::now() + std::chrono::milliseconds(20));
    const auto evidence = resources->DiagnosticSnapshot();
    test.Check(evidence.ProcessQuarantined && evidence.OwnerLostTransactions == 1 &&
                   evidence.CleanupTransactions.size() == 1 &&
                   evidence.CleanupTransactions.front().CandidateOwner == candidate,
               "production diagnostics hid provider quarantine or lost its reserved owner");
    proofState->ReleaseClaim();
    proofLifetime.reset();
    test.Check(
        !quarantined && quarantined.GetError().Code() ==
                            "resource.host_process_quarantined",
        "an invalid reload cleanup token was not retained as a structured process quarantine");
    resources.reset();
}

void TestConfigurationAndInitialImport(
    TestContext& test,
    const std::filesystem::path& importer,
    const std::filesystem::path& primaryCatalog,
    const std::filesystem::path& secondaryCatalog,
    ScopedDirectory& directory,
    tye::EventLog& events,
    tye::ResourceManager& resources) {
    auto duplicateConfig = MakeConfig(
        directory, importer, primaryCatalog, secondaryCatalog);
    duplicateConfig.Importers.push_back(FakeImporter(importer));
    tye::ResourceManager duplicate(events, tye::test::ExplicitResourceBudget());
    const auto rejected = duplicate.Configure(std::move(duplicateConfig));
    test.Check(
        !rejected &&
            rejected.GetError().Code() ==
                "resource.importer_extension_duplicate",
        "duplicate extension claims must be rejected during configuration");

    test.Check(
        events.Count("resource.importer_loaded") == 0,
        "configuration must not load the FakeFBX importer");
    test.Check(tye::test::RegisterLocalResourceCodecs(resources).IsSuccess(), "native codecs must precede configuration");
    const auto configured = resources.Configure(MakeConfig(
        directory, importer, primaryCatalog, secondaryCatalog));
    test.Check(configured.IsSuccess(), "both Data Catalogs should configure");
    const auto lateOwner = tye::test::RegisterLocalResourceCodecs(resources);
    test.Check(!lateOwner && lateOwner.GetError().Code() == "resource.native_codec_registration_conflict",
               "native owner cannot be replaced after catalog configuration");
    test.Check(
        events.Count("resource.importer_loaded") == 0,
        "building the importer index must keep the importer unloaded");

    auto changedCatalogs = MakeConfig(
        directory, importer, primaryCatalog, secondaryCatalog);
    changedCatalogs.DataCatalogs.pop_back();
    const auto fixed = resources.Configure(std::move(changedCatalogs));
    test.Check(
        !fixed &&
            fixed.GetError().Code() ==
                "resource.catalog_reconfiguration_unsupported",
        "an installed Catalog set must remain fixed");

    WriteText(directory.Path / "Assets/Models/hero.fbx", "4\n");
    WriteText(directory.Path / "Assets/Models/batch.fbx", "3\n");
    const auto updated = resources.PrepareResourceUpdates();
    auto committed = resources.TryCommitResourceUpdatesAtEpochBoundary();
    std::size_t committedSources = committed.CommittedSources;
    // Cache promotion is enqueued with try_lock.  A maintenance worker may
    // briefly own that mutex, so a boundary is allowed to defer and retry on
    // the next boundary without blocking the execution thread.
    for (std::size_t attempt = 0;
         committedSources != 2 && attempt != 500;
         ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        committed = resources.TryCommitResourceUpdatesAtEpochBoundary();
        committedSources += committed.CommittedSources;
    }
    resources.RetireCommittedResourceUpdates();
    test.Check(updated.IsSuccess(), "initial resource prepare should succeed");
    if (updated) {
        test.Check(updated.Value().Observed == 2, "both sources should be observed");
        test.Check(updated.Value().Prepared == 2, "both sources should be prepared");
        test.Check(updated.Value().ModulesLoaded == 1, "one importer should serve the batch");
        test.Check(committedSources == 2,
                   "both prepared sources should publish");
    }
    test.Check(
        events.Count("resource.importer_loaded") == 1 &&
            events.Count("resource.importer_unloaded") == 1,
        "FakeFBX should be loaded and unloaded around conversion");

    const auto snapshot = resources.InspectAsset("Models/hero.fbx");
    test.Check(snapshot.IsSuccess(), "the imported asset should be inspectable");
    if (snapshot) {
        test.Check(snapshot.Value().State == tye::AssetState::Current, "the asset should be current");
        test.Check(snapshot.Value().Subresources.size() == 2, "one package should contain outputs from two Catalogs");
        // Cache promotion is intentionally performed by the maintenance
        // worker after the no-I/O epoch boundary. The active immutable
        // Artifact is the publication contract; disk promotion is eventual.
        bool cachePromoted = false;
        for (int attempt = 0; attempt != 40; ++attempt) {
            std::error_code error;
            cachePromoted = std::filesystem::is_regular_file(
                snapshot.Value().CachePath, error);
            if (cachePromoted) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        test.Check(cachePromoted, "the .tyeasset package should eventually be promoted");
    }
    const auto batchSnapshot = resources.InspectAsset("Models/batch.fbx");
    test.Check(
        batchSnapshot && batchSnapshot.Value().State == tye::AssetState::Current,
        "the second prepared source should reach the active Artifact view");
}

void TestCachedLoadsAndSchemas(
    TestContext& test,
    tye::EventLog& events,
    tye::ResourceManager& resources,
    const ScopedDirectory& directory) {
    const auto loadCount = events.Count("resource.importer_loaded");
    auto mesh = LoadLocalCopy<Mesh>(resources, "Models/hero.fbx#Body");
    test.Check(mesh.IsSuccess(), "Load<Mesh> should use the generated Catalog adapter");
    if (mesh) {
        test.Check(mesh.Value().Vertices.size() == 4, "FakeFBX source data should reach Mesh");
        test.Check(mesh.Value().UploadState.Token == 0, "JSON transient state must not be deserialized");
    }
    auto defaultMesh = LoadLocalCopy<Mesh>(resources, "Models/hero.fbx");
    test.Check(defaultMesh.IsSuccess(), "a unique output type should work without #name");
    auto animation = LoadLocalCopy<Animation>(resources, "Models/hero.fbx#Idle");
    test.Check(
        animation && animation.Value().Keyframes.size() == 3,
        "Load<Animation> should use the handwritten adapter from a second Catalog");
    test.Check(
        events.Count("resource.importer_loaded") == loadCount,
        "cache hits must not load FakeFBX");

    const auto cache = tye::service::ResourceCachePath(
        directory.Path / "Engine", "Models/hero.fbx");
    auto package = tye::service::ReadResourcePackage(cache);
    test.Check(package.IsSuccess(), "the generated package should be readable");
    if (package) {
        test.Check(
            package.Value().CatalogSetFingerprint != 0 &&
                package.Value().TargetAbiFingerprint != 0,
            "ResourcePackage V2 must persist catalog and target ABI identity");
        test.Check(
            std::all_of(
                package.Value().Entries.begin(),
                package.Value().Entries.end(),
                [](const auto& entry) {
                    return !entry.CatalogId.empty() &&
                           !entry.CatalogBuildId.empty() &&
                           entry.SerializationFormatVersion != 0;
                }),
            "ResourcePackage V2 entries must persist schema and serialization identity");
        for (auto& entry : package.Value().Entries) {
            if (entry.Type == tye::MakeTypeId("tye.fake.mesh")) {
                entry.SchemaVersion = 0;
            }
        }
        const auto rewritten =
            tye::service::WriteResourcePackageAtomically(cache, package.Value());
        test.Check(rewritten.IsSuccess(), "an old-schema package should be writable");
        const auto loadedBefore = events.Count("resource.importer_loaded");
        auto legacy = LoadLocalCopy<Mesh>(resources, "Models/hero.fbx#Body");
        test.Check(legacy.IsSuccess(), "generated Data should accept a compatible older schema");
        test.Check(
            events.Count("resource.importer_loaded") == loadedBefore,
            "compatible schema conversion should not reopen FakeFBX");
    }
}

void TestManagedPayloads(
    TestContext& test,
    tye::EventLog& events,
    tye::ResourceManager& resources,
    const ScopedDirectory& directory) {
    auto loaded = resources.LoadManaged<Mesh>("Models/hero.fbx#Body");
    test.Check(loaded.IsSuccess(), "LoadManaged<Mesh> should create a stable Handle");
    if (!loaded) {
        return;
    }
    const auto capturedLayout = resources.CaptureLayout(loaded.Value());
    const auto capturedLayoutRevision = capturedLayout
                                            ? tye::MakeResourceLayoutRevision(
                                                  capturedLayout.Value())
                                            : 0;
    test.Check(
        capturedLayout &&
            capturedLayout.Value().StableType != 0 &&
            capturedLayout.Value().Handle.Index == loaded.Value().Index &&
            capturedLayout.Value().Handle.Generation ==
                loaded.Value().Generation &&
            capturedLayout.Value().SchemaLayoutHash != 0 &&
            capturedLayout.Value().InterfaceLayoutHash != 0 &&
            capturedLayoutRevision != 0 &&
            resources.ValidateLayoutUntyped(
                capturedLayout.Value().StableType,
                capturedLayout.Value().Handle,
                capturedLayoutRevision) &&
            !resources.ValidateLayoutUntyped(
                capturedLayout.Value().StableType,
                tye::ResourceSlotHandle{
                    loaded.Value().Index,
                    static_cast<std::uint32_t>(loaded.Value().Generation + 1)},
                capturedLayoutRevision),
        "a managed Resource should expose a typed Handle-generation and schema layout proof");
    const auto handle = loaded.Value();
    auto animation =
        resources.LoadManaged<Animation>("Models/hero.fbx#Idle");
    test.Check(
        animation.IsSuccess(),
        "the second output from one source should have a managed Handle");
    auto repeated = resources.LoadManaged<Mesh>("Models/hero.fbx#Body");
    test.Check(repeated && repeated.Value() == handle, "the same typed address should reuse its Handle");
    auto revision = resources.GetRevision(handle);
    test.Check(revision && revision.Value() == 1, "a managed payload should start at revision one");
    const auto initialMemory = CompleteMemorySnapshot(test, resources);
    test.Check(
        initialMemory.ManagedObjectStorageBytes >= sizeof(Mesh),
        "ResourceManager memory snapshots should include active object storage");
    test.Check(
        initialMemory.ManagedKeyStorageBytes != 0,
        "ResourceManager memory snapshots should include managed key storage");
    test.Check(
        initialMemory.ActiveArtifactPackageBytes != 0 &&
            initialMemory.ActiveArtifactSerializedBytes != 0,
        "ResourceManager memory snapshots should include active Artifact package and serialized storage");

    const Mesh* previousObject = nullptr;
    const tye::fake_data::Vertex* previousBuffer = nullptr;
    {
        auto previous = resources.Read(handle);
        if (previous) {
            previousObject = &previous.Value().Get();
            previousBuffer = previous.Value()->Vertices.data();
        }
    }
    WriteText(directory.Path / "Assets/Models/hero.fbx", "5\n");
    std::optional<tye::LockedResourceRead<Animation>> heldAnimation;
    if (animation) {
        auto held = resources.Read(animation.Value());
        if (held) heldAnimation.emplace(std::move(held).Value());
    }
    const auto updated = resources.PrepareResourceUpdates();
    const auto busyPackage =
        resources.TryCommitResourceUpdatesAtEpochBoundary();
    test.Check(
        busyPackage.BusySources == 1 &&
            busyPackage.ErrorCode ==
                tye::MakeTypeId("resource.payload_busy"),
        "one locked payload must defer the entire source package");
    {
        auto unchanged = resources.Read(handle);
        test.Check(
            unchanged && unchanged.Value()->Vertices.size() == 4,
            "a Busy package must not partially publish another payload");
    }
    heldAnimation.reset();
    const auto published =
        resources.TryCommitResourceUpdatesAtEpochBoundary();
    const auto retiredMemory = CompleteMemorySnapshot(test, resources);
    {
        auto current = resources.Read(handle);
        test.Check(
            current && previousObject != nullptr &&
                &current.Value().Get() != previousObject &&
                previousObject->Vertices.data() == previousBuffer &&
                previousObject->Vertices.size() == 4 &&
                current.Value()->Vertices.size() == 5,
            "publication must retain the old object and actual vector buffer until retirement");
    }
    resources.RetireCommittedResourceUpdates();
    test.Check(updated && updated.Value().Prepared == 1,
               "source changes should prepare a replacement");
    test.Check(published.CommittedSources == 1,
               "a prepared source should publish at EpochBoundary");
    test.Check(
        retiredMemory.RetiredArtifactPackageBytes != 0 &&
            retiredMemory.RetiredArtifactSerializedBytes != 0 &&
            retiredMemory.RetiredObjectStorageBytes != 0,
        "retired Artifact and candidate object memory should remain visible until retirement completes");
    test.Check(resources.IsActive(handle), "reimport must preserve the stable Handle");
    {
        auto refreshed = resources.Read(handle);
        test.Check(refreshed && refreshed.Value()->Vertices.size() == 5, "reimport should replace active data");
    }
    if (animation) {
        auto refreshed = resources.Read(animation.Value());
        const auto animationRevision =
            resources.GetRevision(animation.Value());
        test.Check(
            refreshed && refreshed.Value()->Keyframes.size() == 3 &&
                animationRevision && animationRevision.Value() == 2,
            "all managed outputs from one source must publish together");
    }

    WriteText(directory.Path / "Assets/Models/hero.fbx", "6\n");
    const auto importCount = events.Count("resource.importer_loaded");
    auto independent = LoadLocalCopy<Mesh>(resources, "Models/hero.fbx#Body");
    test.Check(
        independent && independent.Value().Vertices.size() == 6,
        "ordinary Load should return the latest prepared value");
    test.Check(
        resources.PendingResourceUpdateCount() == 1,
        "ordinary Load must retain a managed replacement as Pending");
    const auto pendingMemory = CompleteMemorySnapshot(test, resources);
    test.Check(
        pendingMemory.PreparedSerializedBytes != 0 &&
            pendingMemory.PreparedObjectStorageBytes != 0,
        "prepared resource candidates should expose known memory usage");
    {
        auto unchanged = resources.Read(handle);
        test.Check(
            unchanged && unchanged.Value()->Vertices.size() == 5,
            "ordinary Load must not publish into an existing managed Handle");
    }
    auto independentAgain = LoadLocalCopy<Mesh>(resources, "Models/hero.fbx#Body");
    test.Check(
        independentAgain && independentAgain.Value().Vertices.size() == 6 &&
            events.Count("resource.importer_loaded") == importCount + 1,
        "a matching Pending package must avoid repeated importer loading");
    const auto loadPublished =
        resources.TryCommitResourceUpdatesAtEpochBoundary();
    resources.RetireCommittedResourceUpdates();
    test.Check(
        loadPublished.CommittedSources == 1,
        "the ordinary Load candidate should publish only at EpochBoundary");
    {
        auto refreshed = resources.Read(handle);
        test.Check(
            refreshed && refreshed.Value()->Vertices.size() == 6,
            "EpochBoundary should publish the value prepared by ordinary Load");
    }

    {
        auto write = resources.Write(handle);
        test.Check(write.IsSuccess(), "Write should acquire an exclusive lock");
        if (write) {
            const auto started = std::chrono::steady_clock::now();
            const auto snapshot = resources.MemorySnapshot();
            const auto elapsed = std::chrono::steady_clock::now() - started;
            test.Check(
                snapshot.BusyPayloads != 0 &&
                    elapsed < std::chrono::milliseconds(100),
                "MemorySnapshot should not wait for an active Write guard");
            write.Value()->Label = "Edited";
        }
    }
    revision = resources.GetRevision(handle);
    test.Check(revision && revision.Value() == 4,
               "a completed write should increment revision");
    const auto detached = resources.InspectInstance(handle);
    test.Check(
        detached && detached.Value().SourceDetached &&
            detached.Value().Origin ==
                tye::ResourceInstanceOrigin::DetachedRuntimeCopy,
        "a written source instance should become a detached runtime copy");
    auto sourceHandle = resources.LoadManaged<Mesh>(
        "Models/hero.fbx#Body");
    test.Check(
        sourceHandle && sourceHandle.Value() != handle,
        "a detached Handle must not be reused for the source instance");
    auto copy = resources.Copy(handle);
    test.Check(copy.IsSuccess(), "Copy should use the Catalog copy constructor");
    if (copy) copy.Value().Label = "Independent";

    WriteText(directory.Path / "Assets/Models/hero.fbx", "7\n");
    const auto dirtyPrepared = resources.PrepareResourceUpdates();
    const auto dirtyCommit =
        resources.TryCommitResourceUpdatesAtEpochBoundary();
    test.Check(dirtyPrepared && dirtyPrepared.Value().Prepared == 1 &&
                   dirtyCommit.DirtyConflicts == 0 &&
                   dirtyCommit.CommittedSources == 1,
               "a source update should publish into a new clean instance");
    {
        auto retained = resources.Read(handle);
        test.Check(retained && retained.Value()->Label == "Edited",
                   "a detached runtime instance must retain its user data");
    }
    if (sourceHandle) {
        auto refreshed = resources.Read(sourceHandle.Value());
        test.Check(
            refreshed && refreshed.Value()->Vertices.size() == 7,
            "the source update should refresh the new source Handle");
    }
    // Retire the unrelated hero candidate before testing deletion accounting;
    // otherwise its retired bytes could satisfy the batch deletion assertion.
    resources.RetireCommittedResourceUpdates();

    WriteText(directory.Path / "Assets/Models/hero.fbx", "FAIL\n");
    const auto failedLoadCount = events.Count("resource.importer_loaded");
    const auto failed = resources.PrepareResourceUpdates();
    test.Check(
        failed && failed.Value().Failed == 1 &&
            failed.Value().Superseded == 0 &&
            resources.PendingResourceUpdateCount() == 0,
        "a failed source observation must not retain a stale successful Pending");
    const auto retried = resources.PrepareResourceUpdates();
    test.Check(
        retried && retried.Value().Failed == 1 &&
            events.Count("resource.importer_loaded") == failedLoadCount + 2,
        "an unchanged failed source should be retryable without restoring an old candidate");
    {
        auto retained = resources.Read(handle);
        test.Check(retained && retained.Value()->Vertices.size() == 6,
                   "failed reimport must retain old data");
    }

    auto removable = resources.LoadManaged<Mesh>("Models/batch.fbx#Body");
    test.Check(removable.IsSuccess(), "a clean managed source should load");
    std::optional<tye::LockedResourceRead<Mesh>> locked;
    auto acquired = resources.Read(removable.Value());
    if (acquired) {
        locked.emplace(std::move(acquired.Value()));
    }
    std::filesystem::remove(directory.Path / "Assets/Models/batch.fbx");
    const auto deletePrepared = resources.PrepareResourceUpdates();
    const auto busy = resources.TryCommitResourceUpdatesAtEpochBoundary();
    test.Check(deletePrepared && busy.BusySources == 1 &&
                   busy.ErrorCode ==
                       tye::MakeTypeId("resource.payload_busy"),
               "a read lock should defer deletion");
    locked.reset();
    const auto removed = resources.TryCommitResourceUpdatesAtEpochBoundary();
    const auto retiredDeletionMemory = CompleteMemorySnapshot(test, resources);
    test.Check(
        deletePrepared &&
            retiredDeletionMemory.RetiredObjectStorageBytes >=
                deletePrepared.Value().PendingObjectBytes +
                    sizeof(tye::detail::ManagedResourcePayload),
        "retired deletion payloads must include their fixed ManagedResourcePayload storage");
    resources.RetireCommittedResourceUpdates();
    test.Check(removed.RemovedSources == 1,
               "the next EpochBoundary should remove the source");
    test.Check(!resources.IsActive(removable.Value()),
               "source deletion should invalidate Handles");
    const auto stale = resources.Read(removable.Value());
    test.Check(!stale && stale.GetError().Code() == "resource.invalid_handle", "stale Handles should fail");
}

void TestRuntimeBoundarySourcePublication(
    TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    ScopedDirectory directory(UniqueTestRoot());
    WriteText(directory.Path / "Assets/a.fbx", "4\n");
    WriteText(directory.Path / "Assets/b.fbx", "4\n");
    auto made = tye::BudgetLedger::Create(tye::BudgetLedgerConfig::Defaults());
    test.Check(bool(made), "runtime publication creates the original shared budget");
    if (!made) return;
    auto budget = std::move(made).Value();
    bool partial = false, newerPublished = false, removed = false, stopped = false;
    {
        tye::EventLog events;
        tye::ResourceManager resources(events, MakeConfig(directory, importer, primary, secondary),
            budget.get(), tye::test::LocalResourceCodecs());
        tye::ModuleManager modules(events, budget.get()); modules.BindResourceManager(resources);
        tye::WorldManager worlds(events);
        tye::Executor executor; tye::Scheduler scheduler(executor, events);
        tye::RuntimeControl runtime(resources, modules, worlds, scheduler, events, {}, budget.get());
        test.Check(scheduler.RegisterRootSystemHost(worlds.GetStaticSystemHost()) &&
            scheduler.RegisterScopeProvider(worlds.ScopeProvider()) &&
            worlds.BindSchedulerTopology(scheduler.TopologyCallbacks()), "runtime publication binds original owners");
        tye::RuntimeAssemblyPlan plan;
        tye::RuntimeWorldPlan world; world.Key = "publication"; world.Name = "Publication";
        world.StartActive = true; world.Validation = tye::ValidationMode::Debug;
        plan.Worlds.push_back(std::move(world));
        auto started = runtime.Start(plan);
        test.Check(bool(started), "runtime publication starts an actual active World");
        if (!started) return;
        struct Boundary final {
            tye::RuntimeControl* Runtime;
            bool Ready = false, Partial = false;
            std::size_t Committed = 0, Removed = 0, Failed = 0;
        } boundary{&runtime};
        test.Check(bool(scheduler.SetEpochBoundaryHandler({&boundary,
            [](void* context) noexcept {
                auto& state = *static_cast<Boundary*>(context);
                state.Ready = state.Runtime->CommitReadyAtEpochBoundary().Ready;
            }, [](void* context) noexcept {
                auto& state = *static_cast<Boundary*>(context);
                const auto report = state.Runtime->CompleteAtEpochBoundary();
                state.Committed += report.Resources.CommittedSources;
                state.Removed += report.Resources.RemovedSources;
                state.Failed += report.Resources.FailedSources;
                state.Partial = state.Partial || (report.Resources.CommittedSources == 1 &&
                    report.Resources.BusySources == 1 && report.Resources.ErrorCode == tye::MakeTypeId("resource.payload_busy"));
            }, {}, [](void* context) noexcept { return static_cast<Boundary*>(context)->Ready; }})),
            "runtime publication uses real CommitReady/Complete boundary callbacks");
        const auto target = runtime.FindWorldByKey("publication");
        auto a = resources.LoadManaged<Mesh>("a.fbx#Body");
        auto b = resources.LoadManaged<Mesh>("b.fbx#Body");
        test.Check(a && b, "runtime publication seeds two actual managed sources");
        if (!a || !b) return;
        const auto originalRevision = resources.GetRevision(a.Value());
        WriteText(directory.Path / "Assets/a.fbx", "5\n");
        WriteText(directory.Path / "Assets/b.fbx", "5\n");
        auto prepared = resources.PrepareResourceUpdates();
        auto change = runtime.SetValidationMode(target, tye::ValidationMode::Safe);
        const auto queueDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (change && runtime.Query(change.Value()).State != tye::RuntimeChangeState::Queued &&
               std::chrono::steady_clock::now() < queueDeadline) {
            test.Check(runtime.PrepareForEpoch().ErrorCode == 0, "runtime publication prepares its World request");
            std::this_thread::yield();
        }
        test.Check(prepared && prepared.Value().Prepared == 2 && change &&
            runtime.Query(change.Value()).State == tye::RuntimeChangeState::Queued &&
            worlds.GetValidationMode(target) == tye::ValidationMode::Debug,
            "preparation retains the original World and two pending sources");
        std::optional<tye::LockedResourceRead<Mesh>> held;
        auto old = resources.Read(a.Value());
        if (old) held.emplace(std::move(old).Value());
        test.Check(held && (*held)->Vertices.size() == 4, "runtime publication retains a real old payload reader");
        const auto driveUntil = [&](const auto& complete) {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            while (!complete() && std::chrono::steady_clock::now() < deadline) {
                test.Check(runtime.PrepareForEpoch().ErrorCode == 0 && bool(scheduler.Run(1)),
                    "runtime publication advances only through the real control/epoch chain");
                std::this_thread::yield();
            }
            return complete();
        };
        const bool peerPublished = driveUntil([&] { return boundary.Committed == 1; });
        {
            auto peer = resources.Read(b.Value());
            partial = peerPublished && boundary.Partial && held && (*held)->Vertices.size() == 4 &&
                peer && peer.Value()->Vertices.size() == 5 && change &&
                runtime.Query(change.Value()).State == tye::RuntimeChangeState::Published &&
                worlds.GetValidationMode(target) == tye::ValidationMode::Safe && resources.PendingResourceUpdateCount() == 1;
        }
        test.Check(partial, "a borrowed source defers while its independent peer and World request publish with precise boundary evidence");
        WriteText(directory.Path / "Assets/a.fbx", "6\n");
        auto newer = resources.PrepareResourceUpdates();
        test.Check(newer && newer.Value().Prepared == 1 && newer.Value().Superseded == 1 &&
            held && (*held)->Vertices.size() == 4, "a newer source supersedes the old pending attempt without changing the retained value");
        held.reset();
        const bool completed = driveUntil([&] { return boundary.Committed == 2; });
        {
            auto current = resources.Read(a.Value()); const auto revision = resources.GetRevision(a.Value());
            newerPublished = completed && current && current.Value()->Vertices.size() == 6 &&
                originalRevision && revision && revision.Value() > originalRevision.Value() &&
                resources.PendingResourceUpdateCount() == 0;
        }
        test.Check(newerPublished, "the original boundary publishes only the newer source after the last reader exits");
        std::filesystem::remove(directory.Path / "Assets/a.fbx");
        auto deletion = resources.PrepareResourceUpdates();
        removed = deletion && driveUntil([&] { return boundary.Removed == 1; }) &&
            !resources.Read(a.Value()) && boundary.Failed == 0;
        test.Check(removed, "source removal uses the same boundary and invalidates the original handle");
        test.Check(bool(resources.Release(b.Value())), "runtime publication releases its remaining real managed handle");
        auto stop = runtime.Stop(); const auto stopDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (!stop && std::chrono::steady_clock::now() < stopDeadline) { std::this_thread::yield(); stop = runtime.Stop(); }
        stopped = bool(stop);
        test.Check(stopped, "runtime publication drains its original owners through Stop");
    }
    const auto final = budget->Snapshot().Global;
    test.Check(final.ChargedBytes == 0 && final.ReservedBytes == 0, "runtime publication refunds the original shared budget after physical owner destruction");
    std::cout << "runtime_resource_publication partial=" << partial << " newer=" << newerPublished
        << " removed=" << removed << " stopped=" << stopped << " final_bytes=" << final.ChargedBytes << '\n';
}

void TestPendingHandleStateMachine(
    TestContext& test,
    const std::filesystem::path& importer,
    const std::filesystem::path& primaryCatalog,
    const std::filesystem::path& secondaryCatalog,
    ScopedDirectory& directory) {
    WriteText(directory.Path / "Assets/State/source.fbx", "1\n");
    tye::EventLog events;
    tye::ResourceManager resources(
        events,
        MakeConfig(directory, importer, primaryCatalog, secondaryCatalog), nullptr, tye::test::LocalResourceCodecs());

    auto mesh = resources.LoadManaged<Mesh>("State/source.fbx#Body");
    test.Check(mesh.IsSuccess(), "state machine fixture should load a managed mesh");

    WriteText(directory.Path / "Assets/State/source.fbx", "2\n");
    const auto prepared = resources.PrepareResourceUpdates();
    test.Check(
        prepared && prepared.Value().Prepared == 1,
        "a changed source should create a pending candidate");

    auto newSubresource = resources.LoadManaged<Animation>(
        "State/source.fbx#Idle");
    test.Check(
        !newSubresource &&
            newSubresource.GetError().Code() ==
                "resource.source_update_pending",
        "a pending source must reject a new managed subresource Handle");

    if (mesh) {
        auto detached = resources.Write(
            mesh.Value(), tye::ResourceWriteIntent::RuntimeOnly);
        test.Check(
            detached.IsSuccess(),
            "RuntimeOnly should detach the existing source payload");
    }
    const auto staleCommit =
        resources.TryCommitResourceUpdatesAtEpochBoundary();
    test.Check(
        staleCommit.CommittedSources == 0 &&
            staleCommit.RetryableSources == 1 &&
            staleCommit.ErrorCode ==
                tye::MakeTypeId("resource.pending_handle_set_changed"),
        "a membership change must invalidate the captured candidate without spinning");

    const auto rebuilt = resources.PrepareResourceUpdates();
    test.Check(
        rebuilt && rebuilt.Value().Prepared == 1,
        "an invalidated candidate should be rebuilt from the current Handle set");
    const auto published = resources.TryCommitResourceUpdatesAtEpochBoundary();
    test.Check(
        published.CommittedSources == 1,
        "a rebuilt candidate should publish once its capture is current");

    WriteText(directory.Path / "Assets/State/aggregate-a.fbx", "1\n");
    WriteText(directory.Path / "Assets/State/aggregate-b.fbx", "1\n");
    auto aggregateA = resources.LoadManaged<Mesh>(
        "State/aggregate-a.fbx#Body");
    auto aggregateB = resources.LoadManaged<Mesh>(
        "State/aggregate-b.fbx#Body");
    test.Check(aggregateA && aggregateB,
               "aggregate diagnostics fixtures should load managed meshes");
    WriteText(directory.Path / "Assets/State/aggregate-a.fbx", "2\n");
    WriteText(directory.Path / "Assets/State/aggregate-b.fbx", "2\n");
    const auto aggregatePrepared = resources.PrepareResourceUpdates();
    std::optional<tye::LockedResourceRead<Mesh>> aggregateLock;
    if (aggregateA) {
        auto held = resources.Read(aggregateA.Value());
        if (held) aggregateLock.emplace(std::move(held).Value());
    }
    if (aggregateB) {
        auto detached = resources.Write(
            aggregateB.Value(), tye::ResourceWriteIntent::RuntimeOnly);
        test.Check(detached.IsSuccess(),
                   "aggregate retry fixture should invalidate one capture");
    }
    const auto aggregateCommit =
        resources.TryCommitResourceUpdatesAtEpochBoundary();
    test.Check(
        aggregatePrepared && aggregatePrepared.Value().Prepared == 2 &&
            aggregateCommit.BusySources == 1 &&
            aggregateCommit.RetryableSources == 1 &&
            aggregateCommit.ErrorCode ==
                tye::MakeTypeId("resource.payload_busy"),
        "ResourceCommitReport did not preserve the first deterministic issue when a later source also failed");
    aggregateLock.reset();
    static_cast<void>(resources.TryCommitResourceUpdatesAtEpochBoundary());
    static_cast<void>(resources.PrepareResourceUpdates());
    static_cast<void>(resources.TryCommitResourceUpdatesAtEpochBoundary());
    resources.RetireCommittedResourceUpdates();

    // Epoch publication may legitimately defer when cache maintenance owns its
    // queue. Finish the aggregate-source fixture before asserting global
    // counters for the following single batch source.
    const auto aggregateDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (resources.PendingResourceUpdateCount() != 0 && std::chrono::steady_clock::now() < aggregateDeadline) {
        static_cast<void>(resources.PrepareResourceUpdates());
        static_cast<void>(resources.TryCommitResourceUpdatesAtEpochBoundary());
        resources.RetireCommittedResourceUpdates();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    test.Check(resources.PendingResourceUpdateCount() == 0,
        "aggregate sources must finish publication before the single-source batch assertion");

    // Two payloads in one source exercise a partial publication admission:
    // the lower slot is admitted before a reader blocks the second slot.
    WriteText(directory.Path / "Assets/State/batch.fbx", "1\n");
    auto batchMesh = resources.LoadManaged<Mesh>("State/batch.fbx#Body");
    auto batchAnimation = resources.LoadManaged<Animation>("State/batch.fbx#Idle");
    test.Check(batchMesh && batchAnimation, "batch rollback fixtures load");
    if (batchMesh && batchAnimation) {
        WriteText(directory.Path / "Assets/State/batch.fbx", "2\n");
        auto batchPrepared = resources.PrepareResourceUpdates();
        auto held = resources.Read(batchAnimation.Value());
        auto blocked = resources.TryCommitResourceUpdatesAtEpochBoundary();
        if (!(batchPrepared && held && blocked.BusySources == 1 && blocked.CommittedSources == 0)) {
            std::cerr << "batch publication first observation: prepare=" << (batchPrepared ? "success" : batchPrepared.GetError().Code())
                << " prepared=" << (batchPrepared ? batchPrepared.Value().Prepared : 0)
                << " held=" << (held ? "success" : held.GetError().Code())
                << " busy=" << blocked.BusySources << " committed=" << blocked.CommittedSources
                << " retryable=" << blocked.RetryableSources << " failed=" << blocked.FailedSources
                << " error=" << blocked.ErrorCode << '\n';
        }
        test.Check(batchPrepared && held && blocked.BusySources == 1 && blocked.CommittedSources == 0,
            "one blocked member rolls back partial payload publication admission");
        // A writer on the first payload would block if partial admission leaked.
        // Use the nonblocking C lease route instead of a synchronous Write.
        auto api = resources.PayloadLeaseHostApi();
        tye::abi::ResourceLeaseRequest request{};
        request.StructSize = sizeof(request); request.Access = tye::abi::AccessMode::Write;
        request.Type = MeshStableTypeId;
        request.Resource = {batchMesh.Value().Index, batchMesh.Value().Generation};
        request.PayloadSize = sizeof(Mesh); request.PayloadAlignment = alignof(Mesh);
        request.ExpectedPayloadRevision = resources.GetRevision(batchMesh.Value()).Value();
        request.Execution.CommandHost = 981; request.Execution.CommandSlot = 1; request.Execution.CommandGeneration = 1;
        tye::abi::ResourceAccessBindingView binding{.StructSize = sizeof(binding)};
        tye::abi::ModuleError error{};
        const auto declared = api.Declare(api.Context, &request, &binding, &error);
        request.Execution.ExecutionSet = 981; request.Execution.Epoch = 1;
        tye::abi::ResourcePayloadView writer{.StructSize = sizeof(writer)};
        const auto admitted = declared && api.Borrow(api.Context, binding.Token, &request, &writer, &error);
        test.Check(admitted, "partial publication releases first payload admission before returning busy");
        if (admitted) api.Release(api.Context, writer.Token, &error);
        if (declared) api.Release(api.Context, binding.Token, &error);
    }

    // A transiently unavailable AssetRoot is an incomplete observation.  The
    // already-published Artifact remains the read source until a healthy scan
    // confirms a real deletion.
    const auto assetRoot = directory.Path / "Assets";
    const auto hiddenRoot = directory.Path / "Assets.temporarily-unmounted";
    std::error_code moveError;
    std::filesystem::rename(assetRoot, hiddenRoot, moveError);
    test.Check(!moveError, "the AssetRoot health fixture could not be moved");
    if (!moveError) {
        auto retained = LoadLocalCopy<Mesh>(resources, "State/source.fbx#Body");
        test.Check(
            retained && retained.Value().Vertices.size() == 3,
            "an unavailable AssetRoot must not invalidate the active Artifact");
        const auto incomplete = resources.PrepareResourceUpdates();
        const auto noDeletion = resources.TryCommitResourceUpdatesAtEpochBoundary();
        test.Check(
            incomplete && noDeletion.RemovedSources == 0,
            "an unavailable AssetRoot must not produce deletion candidates");
        std::filesystem::rename(hiddenRoot, assetRoot, moveError);
        test.Check(!moveError, "the AssetRoot health fixture could not be restored");
    }
}

void TestConfigurationFailures(
    TestContext& test,
    const std::filesystem::path& importer,
    const std::filesystem::path& primaryCatalog,
    const std::filesystem::path& secondaryCatalog,
    const std::filesystem::path& runtimeCollisionCatalog,
    const std::filesystem::path& stableCollisionCatalog,
    ScopedDirectory& directory) {
    tye::EventLog events;
    auto missingCatalog = MakeConfig(
        directory, importer, directory.Path / "missing-catalog.dylib", secondaryCatalog);
    tye::ResourceManager catalogResources(events, tye::test::ExplicitResourceBudget());
    const auto catalogFailure = catalogResources.Configure(std::move(missingCatalog));
    test.Check(
        !catalogFailure &&
            catalogFailure.GetError().Code() == "resource.catalog_open_failed",
        "missing Catalogs should return a stable configuration error");

    auto invalidUpdates = MakeConfig(
        directory, importer, primaryCatalog, secondaryCatalog);
    invalidUpdates.Updates.MaxPendingBytes = 0;
    tye::ResourceManager invalidUpdateResources(events, tye::test::ExplicitResourceBudget());
    const auto invalidUpdateResult =
        invalidUpdateResources.Configure(std::move(invalidUpdates));
    test.Check(
        !invalidUpdateResult &&
            invalidUpdateResult.GetError().Code() ==
                "resource.update_config_invalid",
        "invalid resource update budgets must be rejected during configuration");

    auto runtimeCollision = MakeConfig(
        directory, importer, primaryCatalog, secondaryCatalog);
    runtimeCollision.DataCatalogs = {
        runtimeCollision.DataCatalogs.front(),
        tye::ResourceDataCatalogManifest{
            "tye.fixture.runtime_collision",
            "runtime-collision-build",
            runtimeCollisionCatalog,
        },
    };
    tye::ResourceManager runtimeCollisionResources(events, tye::test::ExplicitResourceBudget());
    const auto runtimeCollisionResult =
        runtimeCollisionResources.Configure(std::move(runtimeCollision));
    test.Check(
        !runtimeCollisionResult &&
            runtimeCollisionResult.GetError().Code() ==
                "resource.catalog_runtime_type_collision",
        "cross-Catalog runtime type collisions must fail deterministically");

    auto stableCollision = MakeConfig(
        directory, importer, primaryCatalog, secondaryCatalog);
    stableCollision.DataCatalogs = {
        stableCollision.DataCatalogs.front(),
        tye::ResourceDataCatalogManifest{
            "tye.fixture.stable_collision",
            "stable-collision-build",
            stableCollisionCatalog,
        },
    };
    tye::ResourceManager stableCollisionResources(events, tye::test::ExplicitResourceBudget());
    const auto stableCollisionResult =
        stableCollisionResources.Configure(std::move(stableCollision));
    test.Check(
        !stableCollisionResult &&
            stableCollisionResult.GetError().Code() ==
                "resource.catalog_stable_type_collision",
        "cross-Catalog stable TypeId collisions must fail deterministically");

    WriteText(directory.Path / "Assets/Missing/source.fbx", "3\n");
    auto missingImporter = MakeConfig(
        directory, directory.Path / "missing-importer.dylib",
        primaryCatalog, secondaryCatalog);
    tye::ResourceManager importerResources(events, std::move(missingImporter));
    const auto report = importerResources.PrepareResourceUpdates();
    test.Check(report && report.Value().Failed == 1, "missing importer should be an update failure");

    struct Unregistered final { int Value = 0; };
    const auto unknown = importerResources.Load<Unregistered>("Missing/source.fbx");
    test.Check(
        !unknown && unknown.GetError().Code() == "resource.data_type_not_registered",
        "a type absent from all Catalogs should fail before importer loading");

    const auto budgetRoot = directory.Path / "BudgetAssets";
    WriteText(budgetRoot / "large.fbx", "8\n");
    auto budgetConfig = MakeConfig(
        directory, importer, primaryCatalog, secondaryCatalog);
    budgetConfig.AssetRoot = budgetRoot;
    budgetConfig.CacheRoot = directory.Path / "BudgetCache";
    budgetConfig.Updates.MaxPendingBytes = 1;
    budgetConfig.Updates.MaxPendingBytesPerSource = 1;
    tye::ResourceManager budgetResources(events, std::move(budgetConfig));
    const auto budget = budgetResources.PrepareResourceUpdates();
    test.Check(
        budget && budget.Value().Failed == 0 && budget.Value().Prepared == 1 &&
            budgetResources.PendingResourceUpdateCount() == 1 &&
            events.Count("resource.pending_package_threshold_exceeded") == 1,
        "an admitted package should cross the project threshold with a single warning");
    const auto rescanned = budgetResources.PrepareResourceUpdates();
    test.Check(rescanned && rescanned.Value().Failed == 0 &&
        events.Count("resource.pending_package_threshold_exceeded") == 1,
        "rescanning an unchanged candidate must not repeat its warning");

    const auto unifiedRoot = directory.Path / "UnifiedBudgetAssets";
    WriteText(unifiedRoot / "limited.fbx", "8\n");
    std::uint64_t initialUnifiedResourceCharge = 0;
    auto probeBudget = tye::BudgetLedger::Create(
        tye::BudgetLedgerConfig::Defaults());
    test.Check(
        probeBudget.IsSuccess(),
        "the resource admission probe should create its budget ledger");
    if (probeBudget) {
        auto probeResourceConfig = MakeConfig(
            directory, importer, primaryCatalog, secondaryCatalog);
        probeResourceConfig.AssetRoot = unifiedRoot;
        probeResourceConfig.CacheRoot =
            directory.Path / "UnifiedBudgetProbeCache";
        {
            tye::ResourceManager probeResources(
                events,
                std::move(probeResourceConfig),
                probeBudget.Value().get(), tye::test::LocalResourceCodecs());
            const auto probeHandle = probeResources.LoadManaged<Mesh>(
                "limited.fbx#Body");
            initialUnifiedResourceCharge =
                probeBudget.Value()->Snapshot()
                    .Subsystems[tye::BudgetSubsystemIndex(
                        tye::BudgetSubsystem::Resource)]
                    .ChargedBytes;
            test.Check(
                probeHandle && initialUnifiedResourceCharge > 1,
                "the resource admission probe should measure the complete initial active charge");
        }
        test.Check(
            probeBudget.Value()->Snapshot()
                    .Subsystems[tye::BudgetSubsystemIndex(
                        tye::BudgetSubsystem::Resource)]
                    .ChargedBytes == 0,
            "the resource admission probe must release its complete active charge");
    }

    auto unifiedBudgetConfig = tye::BudgetLedgerConfig::Defaults();
    auto unifiedBudget = tye::BudgetLedger::Create(unifiedBudgetConfig);
    test.Check(
        unifiedBudget.IsSuccess(),
        "the resource admission fixture should create its budget ledger");
    auto unifiedResourceConfig = MakeConfig(
        directory, importer, primaryCatalog, secondaryCatalog);
    unifiedResourceConfig.AssetRoot = unifiedRoot;
    unifiedResourceConfig.CacheRoot = directory.Path / "UnifiedBudgetCache";
    tye::ResourceManager unifiedResources(
        events,
        std::move(unifiedResourceConfig),
        unifiedBudget ? unifiedBudget.Value().get() : nullptr, tye::test::LocalResourceCodecs());
    auto unifiedHandle = unifiedResources.LoadManaged<Mesh>(
        "limited.fbx#Body");
    // Initialization has transient metadata peaks above its final active
    // charge. Exhaust the real remaining ordinary budget after the Handle
    // exists, so this case tests update rejection rather than failed Configure.
    tye::BudgetReservation pressure;
    if (unifiedBudget && unifiedHandle) {
        const auto resourceIndex = tye::BudgetSubsystemIndex(tye::BudgetSubsystem::Resource);
        const auto usage = unifiedBudget.Value()->Snapshot().Subsystems[resourceIndex];
        const auto available = unifiedBudgetConfig.Subsystems[resourceIndex].AdmissionLimit -
            usage.ChargedBytes - usage.ReservedBytes;
        auto reserved = unifiedBudget.Value()->Reserve({tye::BudgetSubsystem::Resource,
            tye::BudgetAdmissionCategory::Ordinary, tye::BudgetValueKind::Known, available});
        test.Check(reserved.IsSuccess(), "ordinary Resource pressure must be admitted before the update");
        if (reserved) pressure = std::move(reserved).Value();
    }
    WriteText(unifiedRoot / "limited.fbx", "9\n");
    const auto unifiedRejected = unifiedResources.PrepareResourceUpdates();
    if (!unifiedHandle || !unifiedRejected || unifiedRejected.Value().Failed != 1 ||
        unifiedRejected.Value().Issues.empty() || unifiedRejected.Value().Issues.front().Code != "budget.admission_limit_exceeded") {
        std::cerr << "unified budget diagnostic: baseline=" << initialUnifiedResourceCharge
                  << " loaded=" << bool(unifiedHandle) << " load_error="
                  << (unifiedHandle ? std::string_view{} : unifiedHandle.GetError().Code())
                  << " prepared=" << bool(unifiedRejected);
        if (unifiedRejected) std::cerr << " failed=" << unifiedRejected.Value().Failed << " issue="
            << (unifiedRejected.Value().Issues.empty() ? std::string_view{} : std::string_view(unifiedRejected.Value().Issues.front().Code));
        std::cerr << '\n';
    }
    test.Check(
        unifiedHandle && unifiedRejected &&
            unifiedRejected.Value().Failed == 1 &&
            !unifiedRejected.Value().Issues.empty() &&
            unifiedRejected.Value().Issues.front().Code ==
                "budget.admission_limit_exceeded" &&
            unifiedResources.PendingResourceUpdateCount() == 0 &&
            unifiedResources.IsActive(unifiedHandle.Value()),
        "unified Resource admission rejection must preserve the old Handle and retain no candidate");

    auto retainedBudgetConfig = tye::BudgetLedgerConfig::Defaults();
    auto retainedBudget = tye::BudgetLedger::Create(retainedBudgetConfig);
    test.Check(
        retainedBudget.IsSuccess(),
        "the active Resource charge fixture should create its budget ledger");
    if (retainedBudget) {
        const auto retainedRoot = directory.Path / "RetainedBudgetAssets";
        WriteText(retainedRoot / "retained.fbx", "8\n");
        auto retainedResourceConfig = MakeConfig(
            directory, importer, primaryCatalog, secondaryCatalog);
        retainedResourceConfig.AssetRoot = retainedRoot;
        retainedResourceConfig.CacheRoot =
            directory.Path / "RetainedBudgetCache";
        std::optional<tye::LockedResourceRead<Mesh>> retainedReader;
        std::uint64_t initialActiveCharge = 0;
        {
            tye::ResourceManager retainedResources(
                events,
                std::move(retainedResourceConfig),
                retainedBudget.Value().get(), tye::test::LocalResourceCodecs());
            auto retainedHandle = retainedResources.LoadManaged<Mesh>(
                "retained.fbx#Body");
            initialActiveCharge =
                retainedBudget.Value()->Snapshot()
                    .Subsystems[tye::BudgetSubsystemIndex(
                        tye::BudgetSubsystem::Resource)]
                    .ChargedBytes;
            const auto initialArtifactBytes = CompleteMemorySnapshot(test, retainedResources).ActiveArtifactPackageBytes;
            WriteText(retainedRoot / "retained.fbx", "10\n");
            const auto prepared = retainedResources.PrepareResourceUpdates();
            const auto preparedSnapshot = retainedBudget.Value()->Snapshot();
            const auto resourceIndex = tye::BudgetSubsystemIndex(
                tye::BudgetSubsystem::Resource);
            const auto chargedBefore =
                preparedSnapshot.Subsystems[resourceIndex].ChargedBytes;
            const auto committed =
                retainedResources.TryCommitResourceUpdatesAtEpochBoundary();
            const auto publishedSnapshot = retainedBudget.Value()->Snapshot();
            retainedResources.RetireCommittedResourceUpdates();
            const auto activeSnapshot = retainedBudget.Value()->Snapshot();
            const auto activeArtifactBytes = CompleteMemorySnapshot(test, retainedResources).ActiveArtifactPackageBytes;
            test.Check(
                retainedHandle && prepared && prepared.Value().Prepared == 1 &&
                    committed.CommittedSources == 1 &&
                    initialActiveCharge != 0 &&
                    chargedBefore > initialActiveCharge &&
                    publishedSnapshot.Subsystems[resourceIndex].ChargedBytes ==
                        chargedBefore &&
                    activeSnapshot.Subsystems[resourceIndex].ChargedBytes ==
                        initialActiveCharge + activeArtifactBytes - initialArtifactBytes,
                "Resource publication must retain the complete peak through the boundary and only the new active charge after retirement");
            if (retainedHandle) {
                auto read = retainedResources.Read(retainedHandle.Value());
                if (read) {
                    retainedReader.emplace(std::move(read).Value());
                }
            }
        }
        const auto readerHeldSnapshot = retainedBudget.Value()->Snapshot();
        test.Check(
            retainedReader.has_value() &&
                readerHeldSnapshot.Subsystems[tye::BudgetSubsystemIndex(
                    tye::BudgetSubsystem::Resource)].ChargedBytes != 0,
            "an external Resource reader must retain the active payload charge after ResourceManager destruction");
        retainedReader.reset();
        const auto releasedSnapshot = retainedBudget.Value()->Snapshot();
        test.Check(
            releasedSnapshot.Subsystems[tye::BudgetSubsystemIndex(
                tye::BudgetSubsystem::Resource)].ChargedBytes == 0,
            "ResourceManager destruction must release its final active budget charge");

        auto cacheBudget = tye::BudgetLedger::Create(
            tye::BudgetLedgerConfig::Defaults());
        test.Check(
            cacheBudget.IsSuccess(),
            "the cache-hit Resource charge fixture should create its budget ledger");
        if (cacheBudget) {
            auto cachedResourceConfig = MakeConfig(
                directory, importer, primaryCatalog, secondaryCatalog);
            cachedResourceConfig.AssetRoot = retainedRoot;
            cachedResourceConfig.CacheRoot =
                directory.Path / "RetainedBudgetCache";
            {
                tye::ResourceManager cachedResources(
                    events,
                    std::move(cachedResourceConfig),
                    cacheBudget.Value().get(), tye::test::LocalResourceCodecs());
                const auto cachedHandle = cachedResources.LoadManaged<Mesh>(
                    "retained.fbx#Body");
                test.Check(
                    cachedHandle &&
                        cacheBudget.Value()->Snapshot()
                                .Subsystems[tye::BudgetSubsystemIndex(
                                    tye::BudgetSubsystem::Resource)]
                                .ChargedBytes != 0,
                    "a cache-hit active Artifact and managed payload must both enter the unified Resource ledger");
            }
            test.Check(
                cacheBudget.Value()->Snapshot()
                        .Subsystems[tye::BudgetSubsystemIndex(
                            tye::BudgetSubsystem::Resource)]
                        .ChargedBytes == 0,
                "cache-hit Resource charges must be released with their final owners");
        }
    }

    auto objectBudgetConfig = MakeConfig(
        directory, importer, primaryCatalog, secondaryCatalog);
    objectBudgetConfig.AssetRoot = budgetRoot;
    objectBudgetConfig.CacheRoot = directory.Path / "ObjectBudgetCache";
    objectBudgetConfig.Updates.MaxPendingBytes = 64u * 1024u * 1024u;
    objectBudgetConfig.Updates.MaxPendingBytesPerSource =
        64u * 1024u * 1024u;
    objectBudgetConfig.Updates.MaxPendingObjectBytes = 1;
    objectBudgetConfig.Updates.MaxPendingObjectBytesPerSource = 1;
    auto versionRollbackBudget = tye::BudgetLedger::Create(
        tye::BudgetLedgerConfig::Defaults());
    test.Check(versionRollbackBudget.IsSuccess(),
               "version rollback fixture must create its own ledger");
    tye::ResourceManager objectBudgetResources(
        events, std::move(objectBudgetConfig),
        versionRollbackBudget ? versionRollbackBudget.Value().get() : nullptr);
    const auto rollbackHandle = objectBudgetResources.LoadManaged<Mesh>(
        "large.fbx#Body");
    const auto rollbackRevision = rollbackHandle
        ? objectBudgetResources.GetRevision(rollbackHandle.Value()).Value() : 0;
    const auto rollbackCharge = versionRollbackBudget
        ? versionRollbackBudget.Value()->Snapshot().Subsystems[
              tye::BudgetSubsystemIndex(tye::BudgetSubsystem::Resource)].ChargedBytes : 0;
    WriteText(budgetRoot / "large.fbx", "9\n");
    const auto objectBudget = objectBudgetResources.PrepareResourceUpdates();
    test.Check(
        objectBudget && objectBudget.Value().Failed == 1 &&
            !objectBudget.Value().Issues.empty() &&
            objectBudget.Value().Issues.front().Code ==
                "resource.pending_object_budget_exhausted" &&
            objectBudgetResources.PendingResourceUpdateCount() == 0,
        "decoded object size must be bounded independently of package bytes");
    test.Check(
        rollbackHandle && versionRollbackBudget &&
            objectBudgetResources.GetRevision(rollbackHandle.Value()).Value() == rollbackRevision &&
            versionRollbackBudget.Value()->Snapshot().Subsystems[
                tye::BudgetSubsystemIndex(tye::BudgetSubsystem::Resource)].ChargedBytes == rollbackCharge,
        "failure after replacement construction must preserve the old revision and refund the complete candidate");

    const auto deletionBudgetRoot = directory.Path / "DeletionBudgetAssets";
    WriteText(deletionBudgetRoot / "delete.fbx", "5\n");
    auto deletionBudgetConfig = MakeConfig(
        directory, importer, primaryCatalog, secondaryCatalog);
    deletionBudgetConfig.AssetRoot = deletionBudgetRoot;
    deletionBudgetConfig.CacheRoot = directory.Path / "DeletionBudgetCache";
    deletionBudgetConfig.Updates.MaxPendingObjectBytes = 1;
    deletionBudgetConfig.Updates.MaxPendingObjectBytesPerSource = 1;
    tye::ResourceManager deletionBudgetResources(
        events, std::move(deletionBudgetConfig));
    auto deletionHandle = deletionBudgetResources.LoadManaged<Mesh>(
        "delete.fbx#Body");
    test.Check(
        deletionHandle.IsSuccess(),
        "the deletion budget fixture should create an active managed Handle");
    std::filesystem::remove(deletionBudgetRoot / "delete.fbx");
    const auto deletionBudget =
        deletionBudgetResources.PrepareResourceUpdates();
    test.Check(
        deletionBudget && deletionBudget.Value().Failed == 1 &&
            !deletionBudget.Value().Issues.empty() &&
            deletionBudget.Value().Issues.front().Code ==
                "resource.pending_object_budget_exhausted" &&
            deletionBudgetResources.PendingResourceUpdateCount() == 0 &&
            deletionHandle &&
            deletionBudgetResources.IsActive(deletionHandle.Value()),
        "source deletion metadata must respect the pending object budget without retiring the old Handle");

    const auto aggregateDeletionRoot =
        directory.Path / "AggregateDeletionAssets";
    auto aggregateDeletionConfig = MakeConfig(
        directory, importer, primaryCatalog, secondaryCatalog);
    aggregateDeletionConfig.AssetRoot = aggregateDeletionRoot;
    aggregateDeletionConfig.CacheRoot =
        directory.Path / "AggregateDeletionCache";
    aggregateDeletionConfig.Updates.MaxPendingObjectBytes = 4096;
    aggregateDeletionConfig.Updates.MaxPendingObjectBytesPerSource = 4096;
    tye::ResourceManager aggregateDeletionResources(
        events, std::move(aggregateDeletionConfig));
    constexpr std::size_t AggregateSourceCount = 16;
    std::vector<tye::Handle<Mesh>> aggregateHandles;
    aggregateHandles.reserve(AggregateSourceCount);
    for (std::size_t index = 0; index != AggregateSourceCount; ++index) {
        const auto relative = std::filesystem::path(
            "delete-" + std::to_string(index) + ".fbx");
        WriteText(aggregateDeletionRoot / relative, "5\n");
        auto loaded = aggregateDeletionResources.LoadManaged<Mesh>(
            relative.generic_string() + "#Body");
        test.Check(
            loaded.IsSuccess(),
            "the aggregate deletion fixture should create every managed Handle");
        if (loaded) aggregateHandles.push_back(loaded.Value());
    }
    for (std::size_t index = 0; index != AggregateSourceCount; ++index) {
        const auto relative = std::filesystem::path(
            "delete-" + std::to_string(index) + ".fbx");
        std::filesystem::remove(aggregateDeletionRoot / relative);
    }
    const auto aggregateDeletion =
        aggregateDeletionResources.PrepareResourceUpdates();
    test.Check(
        aggregateDeletion && aggregateDeletion.Value().Failed != 0 &&
            aggregateDeletion.Value().PendingSources != 0 &&
            aggregateDeletion.Value().PendingSources < AggregateSourceCount &&
            aggregateDeletion.Value().PendingObjectBytes <= 4096 &&
            aggregateDeletionResources.PendingResourceUpdateCount() ==
            aggregateDeletion.Value().PendingSources,
        "batch deletion candidates must share the aggregate pending object budget");

    const auto firstReconfigureRoot = directory.Path / "ReconfigureA";
    const auto secondReconfigureRoot = directory.Path / "ReconfigureB";
    WriteText(firstReconfigureRoot / "source.fbx", "3\n");
    WriteText(secondReconfigureRoot / "source.fbx", "7\n");
    auto firstReconfigureConfig = MakeConfig(
        directory, importer, primaryCatalog, secondaryCatalog);
    firstReconfigureConfig.AssetRoot = firstReconfigureRoot;
    firstReconfigureConfig.CacheRoot = directory.Path / "ReconfigureCacheA";
    firstReconfigureConfig.Updates.Watch = true;
    firstReconfigureConfig.Updates.PollMilliseconds = 10;
    tye::ResourceManager reconfiguredResources(
        events, std::move(firstReconfigureConfig), nullptr, tye::test::LocalResourceCodecs());
    // The live watcher owns ordinary configuration operations too. Busy is
    // expected backpressure, not a failed adoption; drive only that retryable
    // result to idle before asserting the unchanged configuration semantics.
    const auto configureWhenIdle = [&](const tye::ResourceManagerConfig& config) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(1);
        for (;;) {
            auto result = reconfiguredResources.Configure(config);
            if (result || result.GetError().Code() != "resource.configuration_busy" ||
                std::chrono::steady_clock::now() >= until) return result;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    };
    const auto firstView = LoadLocalCopy<Mesh>(reconfiguredResources,
        "source.fbx#Body");
    auto secondReconfigureConfig = MakeConfig(
        directory, importer, primaryCatalog, secondaryCatalog);
    secondReconfigureConfig.AssetRoot = secondReconfigureRoot;
    secondReconfigureConfig.CacheRoot = directory.Path / "ReconfigureCacheB";
    secondReconfigureConfig.Updates.Watch = true;
    secondReconfigureConfig.Updates.PollMilliseconds = 10;
    const auto staleCandidate = secondReconfigureConfig.CacheRoot /
        "Imported/source.fbx.tyeasset.candidate.42";
    const auto lookalikeCache = secondReconfigureConfig.CacheRoot /
        "Imported/hero.candidate.preview.fbx.tyeasset";
    WriteText(staleCandidate, "stale");
    WriteText(lookalikeCache, "valid-cache-name");
    const auto reconfigured = configureWhenIdle(secondReconfigureConfig);
    const auto secondView = LoadLocalCopy<Mesh>(reconfiguredResources,
        "source.fbx#Body");
    auto rejectedReconfigure = MakeConfig(
        directory, importer, primaryCatalog, secondaryCatalog);
    rejectedReconfigure.AssetRoot = firstReconfigureRoot;
    rejectedReconfigure.CacheRoot = directory.Path / "ReconfigureCacheC";
    rejectedReconfigure.Importers.push_back(FakeImporter(importer));
    const auto rejectedReconfiguration = configureWhenIdle(rejectedReconfigure);
    const auto retainedSecondView = LoadLocalCopy<Mesh>(reconfiguredResources,
        "source.fbx#Body");
    if (!firstView || !reconfigured || !secondView || rejectedReconfiguration || !retainedSecondView ||
        (firstView && firstView.Value().Vertices.size() != 3) ||
        (secondView && secondView.Value().Vertices.size() != 7) ||
        (retainedSecondView && retainedSecondView.Value().Vertices.size() != 7) ||
        (!rejectedReconfiguration && rejectedReconfiguration.GetError().Code() != "resource.importer_extension_duplicate") ||
        std::filesystem::exists(staleCandidate) || !std::filesystem::exists(lookalikeCache)) {
        std::cerr << "configuration root evidence: first=" << (firstView ? "ok" : firstView.GetError().Code())
            << " first_size=" << (firstView ? firstView.Value().Vertices.size() : 0)
            << " configured=" << (reconfigured ? "ok" : reconfigured.GetError().Code())
            << " second=" << (secondView ? "ok" : secondView.GetError().Code())
            << " second_size=" << (secondView ? secondView.Value().Vertices.size() : 0)
            << " rejected=" << (rejectedReconfiguration ? "accepted" : rejectedReconfiguration.GetError().Code())
            << " retained=" << (retainedSecondView ? "ok" : retainedSecondView.GetError().Code())
            << " retained_size=" << (retainedSecondView ? retainedSecondView.Value().Vertices.size() : 0)
            << " candidate=" << std::filesystem::exists(staleCandidate)
            << " lookalike=" << std::filesystem::exists(lookalikeCache) << '\n';
    }
    test.Check(
        firstView && firstView.Value().Vertices.size() == 3 &&
            reconfigured && secondView &&
            secondView.Value().Vertices.size() == 7 &&
            !rejectedReconfiguration &&
            rejectedReconfiguration.GetError().Code() ==
                "resource.importer_extension_duplicate" &&
            retainedSecondView &&
            retainedSecondView.Value().Vertices.size() == 7 &&
            !std::filesystem::exists(staleCandidate) &&
            std::filesystem::exists(lookalikeCache),
        "root/importer reconfiguration must publish atomically and preserve the active configuration on failure");

    {
        auto emptyCacheConfig = MakeConfig(
            directory, importer, primaryCatalog, secondaryCatalog);
        emptyCacheConfig.AssetRoot = secondReconfigureRoot;
        emptyCacheConfig.CacheRoot = directory.Path / "AbsentCandidateCache" / "Resources";
        const auto failuresBefore = reconfiguredResources.MemorySnapshot().CandidateCleanupFailureCount;
        const auto eventsBefore = events.Count("resource.candidate_cleanup_failed");
        test.Check(!std::filesystem::exists(emptyCacheConfig.CacheRoot),
            "fresh project cleanup fixture must begin without a cache directory");
        const auto configured = configureWhenIdle(emptyCacheConfig);
        test.Check(configured &&
                reconfiguredResources.MemorySnapshot().CandidateCleanupFailureCount == failuresBefore &&
                events.Count("resource.candidate_cleanup_failed") == eventsBefore,
            "absent cache directories must not produce a candidate cleanup failure");
        const auto loaded = LoadLocalCopy<Mesh>(reconfiguredResources, "source.fbx#Body");
        test.Check(loaded && loaded.Value().Vertices.size() == 7 &&
                std::filesystem::is_directory(emptyCacheConfig.CacheRoot),
            "first resource import must still create and use the absent cache");
    }

    for (const auto stage : {"iterator", "path", "remove"}) {
        const auto cleanupRoot = directory.Path /
            (std::string("CandidateCleanup-") + stage);
        const auto cleanupCache = directory.Path /
            (std::string("CandidateCleanupCache-") + stage);
        const auto candidate = cleanupCache /
            "Imported/source.fbx.tyeasset.candidate.99";
        WriteText(cleanupRoot / "source.fbx", "8\n");
        WriteText(candidate, "stale");

        auto cleanupConfig = MakeConfig(
            directory, importer, primaryCatalog, secondaryCatalog);
        cleanupConfig.AssetRoot = cleanupRoot;
        cleanupConfig.CacheRoot = cleanupCache;
        cleanupConfig.Updates.Watch = true;
        cleanupConfig.Updates.PollMilliseconds = 10;
        const auto eventsBefore = events.Count(
            "resource.candidate_cleanup_failed");
        static_cast<void>(::setenv(
            "TYE_TEST_RESOURCE_CANDIDATE_CLEANUP_FAILURE", stage, 1));
        const auto failedCleanup = reconfiguredResources.Configure(
            cleanupConfig);
        static_cast<void>(::unsetenv(
            "TYE_TEST_RESOURCE_CANDIDATE_CLEANUP_FAILURE"));
        const auto failedSnapshot = reconfiguredResources.MemorySnapshot();
        test.Check(
            failedCleanup &&
                std::filesystem::exists(candidate) &&
                failedSnapshot.CandidateCleanupFailureCount != 0 &&
                failedSnapshot.CandidateCleanupLastError ==
                    tye::MakeTypeId("resource.candidate_cleanup_failed") &&
                events.Count("resource.candidate_cleanup_failed") >
                    eventsBefore &&
                LoadLocalCopy<Mesh>(reconfiguredResources, "source.fbx#Body"),
            "candidate cleanup failures must be observable without invalidating the new configuration");

        const auto retriedCleanup = reconfiguredResources.Configure(
            cleanupConfig);
        test.Check(
            retriedCleanup && !std::filesystem::exists(candidate),
            "candidate cleanup must retry unresolved files on a later configuration");
    }

    auto restoreSecondConfig = MakeConfig(
        directory, importer, primaryCatalog, secondaryCatalog);
    restoreSecondConfig.AssetRoot = secondReconfigureRoot;
    restoreSecondConfig.CacheRoot = directory.Path / "ReconfigureCacheB";
    restoreSecondConfig.Updates.Watch = true;
    restoreSecondConfig.Updates.PollMilliseconds = 10;
    test.Check(
        static_cast<bool>(reconfiguredResources.Configure(
            std::move(restoreSecondConfig))),
        "cleanup diagnostics should not prevent restoring the active configuration for later tests");

    for (const auto& [stage, expectedCode] :
         std::array<std::pair<const char*, const char*>, 3>{
             std::pair{"maintenance-ring",
                       "resource.maintenance_allocation_failed"},
             std::pair{"maintenance-thread",
                       "resource.maintenance_start_failed"},
             std::pair{"watcher-thread",
                       "resource.watcher_start_failed"},
         }) {
        auto failedCandidate = MakeConfig(
            directory, importer, primaryCatalog, secondaryCatalog);
        failedCandidate.AssetRoot = firstReconfigureRoot;
        failedCandidate.CacheRoot = directory.Path /
            (std::string("ReconfigureFailure-") + stage);
        failedCandidate.Updates.Watch = true;
        failedCandidate.Updates.PollMilliseconds = 10;
        static_cast<void>(::setenv(
            "TYE_TEST_RESOURCE_CONFIGURE_FAILURE", stage, 1));
        const auto injectedFailure = configureWhenIdle(failedCandidate);
        static_cast<void>(::unsetenv(
            "TYE_TEST_RESOURCE_CONFIGURE_FAILURE"));
        const auto activeAfterFailure = LoadLocalCopy<Mesh>(reconfiguredResources,
            "source.fbx#Body");
        test.Check(
            !injectedFailure &&
                injectedFailure.GetError().Code() == expectedCode &&
                activeAfterFailure &&
                activeAfterFailure.Value().Vertices.size() == 7,
            "candidate service creation failure must preserve the active ResourceManager configuration");
    }
}

void TestLocalCodecOwnerOutlivesManager(
    TestContext& test,
    const std::filesystem::path& importer,
    const std::filesystem::path& primaryCatalog,
    const std::filesystem::path& secondaryCatalog,
    ScopedDirectory& directory) {
    WriteText(directory.Path / "Assets/Lifetime/source.fbx", "3\n");
    std::optional<tye::LockedResourceRead<Animation>> retained;
    {
        tye::EventLog events;
        tye::ResourceManager resources(
            events,
            MakeConfig(
                directory, importer, primaryCatalog, secondaryCatalog), nullptr, tye::test::LocalResourceCodecs());
        auto handle = resources.LoadManaged<Animation>(
            "Lifetime/source.fbx#Idle");
        test.Check(handle.IsSuccess(), "lifetime test should load handwritten Data");
        if (handle) {
            auto read = resources.Read(handle.Value());
            if (read) {
                retained.emplace(std::move(read.Value()));
            }
        }
    }
    test.Check(
        retained && retained->Get().Label == "Idle",
        "a locked payload must retain its local native codec owner after ResourceManager destruction");
    retained.reset();
}

struct PackageAdmissionBarrier final {
    tye::resource_manager_test::PipelineLifecyclePhase Phase;
    std::atomic<unsigned> Arrivals{0};
    std::binary_semaphore Entered{0};
    std::binary_semaphore Proceed{0};
};
PackageAdmissionBarrier* ActivePackageAdmissionBarrier = nullptr;
void ObservePackageAdmission(tye::resource_manager_test::PipelineLifecyclePhase phase) noexcept {
    auto* barrier = ActivePackageAdmissionBarrier;
    if (barrier == nullptr || phase != barrier->Phase || barrier->Arrivals.fetch_add(1) != 0) return;
    barrier->Entered.release();
    barrier->Proceed.acquire();
}

void TestScopedReadOnlyLoadIdentity(
    TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary,
    bool removeSubresource = false) {
    ScopedDirectory directory(UniqueTestRoot());
    WriteText(directory.Path / "Assets/scoped.fbx", "5\n");
    auto config = MakeConfig(directory, importer, primary, secondary);
    config.Representations.push_back({tye::StableTypeIdOf<Mesh>(),
        tye::MakeTypeId("test.mesh.representation"), tye::MakeTypeId("test.mesh.recipe"),
        "tye.fake.primary_data"});
    tye::EventLog events;
    tye::ResourceManager resources(events, config, tye::test::ExplicitResourceBudget(), tye::test::LocalResourceCodecs());
    const auto declare = [&](std::string_view address) {
        TyeAbiResourceLoadRequestV1 request{};
        request.StructSize = sizeof(request);
        request.Policy = TYE_ABI_RESOURCE_LOAD_SHARED_READ_ONLY;
        request.StableType = tye::StableTypeIdOf<Mesh>();
        request.Address = {address.data(), address.size()};
        return resources.DeclareScopedLoad(request);
    };
    auto first = declare("scoped.fbx");
    auto second = declare("./scoped.fbx#Body");
    test.Check(first && second, "scoped declarations are admitted without loading");
    test.Check(resources.CountActive() == 0, "declaration must not publish a resource identity");
    if (!first || !second) return;
    auto expired = resources.PrepareScopedLoad(first.Value(), std::chrono::steady_clock::now());
    test.Check(!expired && expired.GetError().Code() == "resource.load_prepare_timeout" && resources.CountActive() == 0,
        "an expired Host deadline rejects before creating a resource and permits retry");
    test.Check(resources.PrepareScopedLoad(first.Value()).IsSuccess(), "prepare first readonly acquisition");
    test.Check(resources.PrepareScopedLoad(second.Value()).IsSuccess(), "default and explicit subresource share a prepared identity");
    auto a = resources.ResolveScopedLoad(first.Value());
    auto b = resources.ResolveScopedLoad(second.Value());
    test.Check(a && b && a.Value().Resource.Index == b.Value().Resource.Index &&
        a.Value().Resource.Generation == b.Value().Resource.Generation && resources.CountActive() == 1,
        "final readonly key merges aliases into exactly one resource");
    if (!a || !b) return;
    const tye::ReadOnlyHandle<Mesh> identity{a.Value().Resource.Index, a.Value().Resource.Generation};
    const tye::Handle<Mesh> forgedMutable{identity.Index, identity.Generation};
    auto denied = resources.Write(forgedMutable);
    test.Check(!denied && denied.GetError().Code() == "resource.read_only", "Host rejects a mutable handle value naming readonly storage");
    test.Check(!resources.Release(forgedMutable), "Handle alone cannot erase other acquisition holdings");
    {
        const tye::LogicalCommandId command{123, 1, 1};
        auto proof = resources.PrepareScopedLoadAccess(first.Value(), command, tye::CommandAccessMode::Read);
        auto binding = std::make_shared<tye::CommandBindingState>();
        tye::CommandBindContext context(command, {}, binding);
        auto native = context.Read(resources, forgedMutable);
        test.Check(proof && native && binding->Accesses.size() == 1 &&
            binding->Accesses[0].Key == proof.Value().Key,
            "Host-native and scoped C declarations use the same final graph access identity");
        if (proof) {
            auto other = proof.Value().Key;
            ++other.Provider;
            test.Check(!proof.Value().Layout.Validate(proof.Value().Layout.Context, other, proof.Value().Layout.Revision),
                "resource layout proof cannot validate another resource domain");
        }
        test.Check(resources.ReleaseScopedLoad(first.Value()).IsSuccess() && resources.ResolveScopedLoad(second.Value()),
            "releasing one acquisition preserves the other");
        test.Check(proof && proof.Value().Layout.Validate(proof.Value().Layout.Context, proof.Value().Key, proof.Value().Layout.Revision),
            "graph binding proof survives the first acquisition release");
    }
    test.Check(!resources.ReleaseScopedLoad(first.Value()) && !resources.ResolveScopedLoad(first.Value()),
        "released acquisition cannot double refund or resolve again");
    std::optional<tye::LockedResourceRead<Mesh>> borrow;
    auto read = resources.Read(identity);
    if (read) borrow.emplace(std::move(read).Value());
    test.Check(borrow && borrow->Get().Vertices.size() == 5, "local owner reads the prepared readonly value");
    auto independent = resources.Load<Mesh>("scoped.fbx#Body");
    const auto* oldBuffer = borrow ? borrow->Get().Vertices.data() : nullptr;
    WriteText(directory.Path / "Assets/scoped.fbx", "8\n");
    auto prepared = resources.PrepareResourceUpdates();
    auto published = resources.TryCommitResourceUpdatesAtEpochBoundary();
    test.Check(prepared && published.CommittedSources == 1 && published.BusySources == 0,
        "an immutable replacement publishes while an old readonly borrow remains live");
    resources.RetireCommittedResourceUpdates();
    auto same = resources.ResolveScopedLoad(second.Value());
    test.Check(same && same.Value().Resource.Index == identity.Index &&
        same.Value().Resource.Generation == identity.Generation &&
        same.Value().PayloadRevision == b.Value().PayloadRevision + 1,
        "readonly source publication preserves the shared identity");
    {
        auto current = resources.Read(identity);
        test.Check(current && current.Value()->Vertices.size() == 8 &&
            current.Value()->Vertices.data() != oldBuffer,
            "new borrow observes the separately allocated replacement");
        test.Check(borrow && borrow->Get().Vertices.size() == 5 &&
            borrow->Get().Vertices.data() == oldBuffer,
            "retirement preserves the old borrowed object and buffer");
    }
    if (independent) {
        {
            auto unchanged = resources.Read(independent.Value());
            test.Check(unchanged && unchanged.Value()->Vertices.size() == 5,
                "independent Load does not follow the shared source update");
        }
        static_cast<void>(resources.Release(independent.Value()));
    }
    test.Check(independent.IsSuccess(), "prepare independent instance before shared update");
    test.Check(resources.ReleaseScopedLoad(second.Value()).IsSuccess(), "last acquisition enters retirement");
    auto third = declare("scoped.fbx#Body");
    if (!third) return;
    auto blocked = resources.PrepareScopedLoad(third.Value());
    test.Check(!blocked && blocked.GetError().Code() == "resource.load_retiring",
        "the readonly key remains occupied until the actual last payload borrow is gone");
    borrow.reset();
    resources.PumpScopedLoads();
    test.Check(resources.PrepareScopedLoad(third.Value()).IsSuccess(), "a drained key permits a new generation");
    auto c = resources.ResolveScopedLoad(third.Value());
    test.Check(c && (c.Value().Resource.Index != identity.Index || c.Value().Resource.Generation != identity.Generation),
        "new acquisition never resurrects the retired identity");
    if (c) {
        const tye::ReadOnlyHandle<Mesh> beforeDelete{c.Value().Resource.Index, c.Value().Resource.Generation};
        std::optional<tye::LockedResourceRead<Mesh>> held;
        auto acquired = resources.Read(beforeDelete);
        if (acquired) held.emplace(std::move(acquired).Value());
        if (removeSubresource) WriteText(directory.Path / "Assets/scoped.fbx", "8\nOMIT_BODY\n");
        else std::filesystem::remove(directory.Path / "Assets/scoped.fbx");
        auto deletion = resources.PrepareResourceUpdates();
        auto blockedDeletion = resources.TryCommitResourceUpdatesAtEpochBoundary();
        test.Check(deletion && held && blockedDeletion.BusySources == 1,
            "source deletion waits for its outstanding readonly borrow");
        held.reset();
        auto removed = resources.TryCommitResourceUpdatesAtEpochBoundary();
        resources.RetireCommittedResourceUpdates();
        test.Check((removeSubresource ? removed.CommittedSources : removed.RemovedSources) == 1 && resources.CountActive() == 0,
            "source deletion removes the slot after borrows drain");
        WriteText(directory.Path / "Assets/other.fbx", "6\n");
        auto reused = resources.Load<Mesh>("other.fbx#Body");
        test.Check(reused && reused.Value().Index == beforeDelete.Index &&
            reused.Value().Generation != beforeDelete.Generation,
            "deleted slot is reused only with a new generation");
        test.Check(resources.ReleaseScopedLoad(third.Value()).IsSuccess(),
            "a deleted resource still returns its acquisition exactly once");
        resources.PumpScopedLoads();
        if (reused) {
            auto unaffected = resources.Read(reused.Value());
            test.Check(unaffected && unaffected.Value()->Vertices.size() == 6,
                "old scoped retirement cannot remove the reused slot generation");
        }
        WriteText(directory.Path / "Assets/scoped.fbx", "9\n");
        auto restored = declare("scoped.fbx#Body");
        auto ready = restored ? resources.PrepareScopedLoad(restored.Value())
            : tye::Result<void>::Failure("test.declaration_failed", "Restored declaration failed.");
        test.Check(ready.IsSuccess(),
            "deletion must retire the shared key so the restored source can load again");
        if (restored) static_cast<void>(resources.ReleaseScopedLoad(restored.Value()));
        if (reused) static_cast<void>(resources.Release(reused.Value()));
    }
    static_cast<void>(resources.ReleaseScopedLoad(third.Value()));
}

struct SharedLoadBarrier final {
    std::binary_semaphore Prepared{0};
    std::binary_semaphore Joined{0};
    std::binary_semaphore Continue{0};
    std::atomic<unsigned> PreparedCount{0};
};
SharedLoadBarrier* ActiveSharedLoadBarrier = nullptr;
void ObserveSharedLoad(tye::resource_manager_test::PipelineLifecyclePhase phase) noexcept {
    auto* barrier = ActiveSharedLoadBarrier;
    if (!barrier) return;
    using Phase = tye::resource_manager_test::PipelineLifecyclePhase;
    if (phase == Phase::ScopedLoadJoined) barrier->Joined.release();
    if (phase == Phase::SourceFollowerPrepared && barrier->PreparedCount.fetch_add(1) == 0) {
        barrier->Prepared.release();
        barrier->Continue.acquire();
    }
}

void TestImporterAvailabilityFailureDoesNotPoisonSource(
    TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    for (const bool scanned : {false, true})
    for (const bool independent : {false, true}) {
        ScopedDirectory directory(UniqueTestRoot());
        const auto source = directory.Path / "Assets/recovery.fbx";
        WriteText(source, "4\n");
        const auto sourceHash = tye::service::Sha256File(source);
        // Configure a valid importer manifest before its existing, valid local
        // library becomes available at the selected path. Never alter the
        // shared fixture or require a new module/callback contract.
        const auto available = directory.Path / ("recoverable" + importer.extension().string());
        auto config = MakeConfig(directory, available, primary, secondary);
        auto budget = tye::BudgetLedger::Create(tye::BudgetLedgerConfig::Defaults());
        if (!budget) { test.Check(false, "importer recovery budget"); return; }
        auto eventOwner = std::make_unique<tye::EventLog>();
        auto& events = *eventOwner;
        {
            tye::ResourceManager resources(events, config, budget.Value().get(), tye::test::LocalResourceCodecs());
            if (scanned) {
                const auto failed = resources.PrepareResourceUpdates();
                test.Check(failed && failed.Value().Failed == 1 && failed.Value().Prepared == 0 &&
                    failed.Value().Issues.size() == 1 &&
                    failed.Value().Issues.front().Code == "resource.importer_open_failed",
                    "unavailable importer must preserve its single scanner failure diagnostic");
            } else {
                const auto failed = independent ? resources.Load<Mesh>("recovery.fbx#Body")
                                                : resources.LoadManaged<Mesh>("recovery.fbx#Body");
                test.Check(!failed && failed.GetError().Code() == "resource.importer_open_failed",
                    "unavailable importer must fail the original direct request");
            }
            const auto diagnostic = resources.InspectAsset("recovery.fbx");
            test.Check(diagnostic && diagnostic.Value().State == tye::AssetState::ImportFailed &&
                diagnostic.Value().LastErrorCode == "resource.importer_open_failed" &&
                resources.CountActive() == 0 && resources.PendingResourceUpdateCount() == 0 &&
                events.Count("resource.importer_loaded") == 0 &&
                events.Count("resource.importer_unloaded") == 0 &&
                !std::filesystem::exists(tye::service::ResourceCachePath(config.CacheRoot, "recovery.fbx")),
                "importer admission failure must remain inspectable without publishing cache, instance or candidate");
            std::error_code copyError;
            const bool copied = std::filesystem::copy_file(importer, available, copyError);
            test.Check(copied && !copyError, "restore the existing valid local importer at its configured path");
            if (!copied || copyError) continue;
            auto retry = independent ? resources.Load<Mesh>("recovery.fbx#Body")
                                     : resources.LoadManaged<Mesh>("recovery.fbx#Body");
            test.Check(retry.IsSuccess(), "restored importer must permit direct retry of identical source content");
            if (retry) {
                {
                    auto read = resources.Read(retry.Value());
                    test.Check(read && read.Value()->Vertices.size() == 4,
                        "restored importer must decode the original source without an explicit rescan");
                }
                test.Check(resources.Release(retry.Value()).IsSuccess(), "release recovered importer instance");
            }
            const auto afterHash = tye::service::Sha256File(source);
            const auto recovered = resources.InspectAsset("recovery.fbx");
            test.Check(sourceHash && afterHash && sourceHash.Value() == afterHash.Value() &&
                events.Count("resource.importer_loaded") == 1 && events.Count("resource.importer_unloaded") == 1 &&
                recovered && recovered.Value().State == tye::AssetState::Current &&
                !recovered.Value().LastErrorCode && resources.CountActive() == 0 &&
                resources.PendingResourceUpdateCount() == 0,
                "same-source recovery must actually load and release the importer and clear the stale diagnostic");
        }
        test.Check(budget.Value()->Snapshot().Subsystems[
                       tye::BudgetSubsystemIndex(tye::BudgetSubsystem::Resource)].ChargedBytes == 0,
                   "importer recovery must return every Resource charge at Manager shutdown");
    }
}

void TestAdmissionFailureDoesNotPoisonSource(
    TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    for (bool retainOld : {false, true})
    for (bool independent : {false, true}) {
        ScopedDirectory directory(UniqueTestRoot());
        const auto source = directory.Path / "Assets/admission.fbx";
        WriteText(source, "4\n");
        auto config = MakeConfig(directory, importer, primary, secondary);
        config.Updates.MaxPendingObjectBytes = 1;
        config.Updates.MaxPendingObjectBytesPerSource = 1;
        auto budget = tye::BudgetLedger::Create(tye::BudgetLedgerConfig::Defaults());
        if (!budget) { test.Check(false, "admission error fixture budget"); return; }
        auto eventOwner = std::make_unique<tye::EventLog>();
        auto& events = *eventOwner;
        const auto charged = [&] {
            return budget.Value()->Snapshot().Subsystems[
                tye::BudgetSubsystemIndex(tye::BudgetSubsystem::Resource)].ChargedBytes;
        };
        {
            tye::ResourceManager resources(events, config, budget.Value().get(), tye::test::LocalResourceCodecs());
            std::optional<tye::Handle<Mesh>> old;
            tye::Revision revision = 0;
            if (retainOld) {
                auto loaded = resources.LoadManaged<Mesh>("admission.fbx#Body");
                if (!loaded) { test.Check(false, "admission error old managed value"); return; }
                old = loaded.Value();
                revision = resources.GetRevision(*old).Value();
                WriteText(source, "7\n");
            }
            const auto beforeCharge = charged();
            const auto sourceHash = tye::service::Sha256File(source);
            const auto cache = tye::service::ResourceCachePath(config.CacheRoot, "admission.fbx");
            const auto beforeCache = tye::service::Sha256File(cache);
            const auto failed = resources.PrepareResourceUpdates();
            constexpr auto code = "resource.pending_object_budget_exhausted";
            test.Check(failed && failed.Value().Failed == 1 && failed.Value().Prepared == 0 &&
                failed.Value().Issues.size() == 1 && failed.Value().Issues.front().Code == code &&
                resources.PendingResourceUpdateCount() == 0 && charged() == beforeCharge,
                "candidate admission refusal must preserve its report and refund complete preparation ownership");
            const auto snapshot = resources.InspectAsset("admission.fbx");
            test.Check(snapshot && snapshot.Value().State == tye::AssetState::ImportFailed &&
                snapshot.Value().LastErrorCode == code,
                "candidate admission diagnostics must remain visible until retry");
            const auto afterCache = tye::service::Sha256File(cache);
            test.Check(retainOld ? beforeCache && afterCache && beforeCache.Value() == afterCache.Value()
                                : !std::filesystem::exists(cache),
                "rejected admission must not overwrite the published cache");
            if (old) {
                const auto importsBeforeRefusal = events.Count("resource.importer_loaded");
                auto refused = independent ? resources.Load<Mesh>("admission.fbx#Body")
                                           : resources.LoadManaged<Mesh>("admission.fbx#Body");
                const auto stillFailed = resources.InspectAsset("admission.fbx");
                if (independent) {
                    test.Check(!refused && refused.GetError().Code() == code &&
                        events.Count("resource.importer_loaded") == importsBeforeRefusal + 1,
                        "independent retry with a live source follower must recheck candidate admission");
                } else {
                    test.Check(refused && refused.Value() == *old &&
                        events.Count("resource.importer_loaded") == importsBeforeRefusal,
                        "a repeated managed lookup must preserve the existing published Handle without importing");
                }
                test.Check(stillFailed && stillFailed.Value().State == tye::AssetState::ImportFailed &&
                    stillFailed.Value().LastErrorCode == code &&
                    resources.PendingResourceUpdateCount() == 0 && charged() == beforeCharge,
                    "refusal or reuse of the old Handle must preserve the unresolved admission diagnostic and budget");
                {
                    auto read = resources.Read(*old);
                    test.Check(read && read.Value()->Vertices.size() == 4 &&
                        resources.GetRevision(*old).Value() == revision,
                        "rejected candidate must preserve the old managed value and revision");
                }
                test.Check(resources.Release(*old).IsSuccess(), "return the old source follower before retry");
            }
            const auto imports = events.Count("resource.importer_loaded");
            auto retry = independent ? resources.Load<Mesh>("admission.fbx#Body")
                                     : resources.LoadManaged<Mesh>("admission.fbx#Body");
            test.Check(retry.IsSuccess(), "candidate admission failure must not block a later direct load of identical source content");
            if (retry) {
                {
                    auto read = resources.Read(retry.Value());
                    test.Check(read && read.Value()->Vertices.size() == (retainOld ? 7u : 4u),
                        "retry must load the current source rather than the old artifact");
                }
                test.Check(resources.Release(retry.Value()).IsSuccess(), "return retried direct instance");
            }
            const auto afterSource = tye::service::Sha256File(source);
            const auto recovered = resources.InspectAsset("admission.fbx");
            test.Check(events.Count("resource.importer_loaded") == imports + 1 && sourceHash && afterSource &&
                sourceHash.Value() == afterSource.Value() && recovered && !recovered.Value().LastErrorCode &&
                recovered.Value().State == tye::AssetState::Current && resources.CountActive() == 0,
                "direct retry must actually import unchanged content and clear the recovered diagnostic");
            if (!retainOld && !independent) {
                WriteText(directory.Path / "Assets/failure.fbx", "SCHEMAFAIL\n");
                const auto bad = resources.PrepareResourceUpdates();
                const auto count = events.Count("resource.importer_loaded");
                const auto blocked = resources.Load<Mesh>("failure.fbx#Body");
                const auto diagnostic = resources.InspectAsset("failure.fbx");
                test.Check(bad && bad.Value().Failed == 1 && bad.Value().Issues.size() == 1 &&
                    bad.Value().Issues.front().Code == "resource.import_schema_mismatch" && !blocked &&
                    blocked.GetError().Code() == "resource.import_schema_mismatch" &&
                    events.Count("resource.importer_loaded") == count && diagnostic &&
                    diagnostic.Value().LastErrorCode == "resource.import_schema_mismatch",
                    "a genuine scanner import failure must still cache its error and report exactly once");
                WriteText(directory.Path / "Assets/failure.fbx", "6\n");
                test.Check(LoadLocalCopy<Mesh>(resources, "failure.fbx#Body").IsSuccess(),
                    "a changed source must invalidate a genuine cached import failure");
            }
        }
        test.Check(charged() == 0, "admission failure and direct retry must return every Resource charge at Manager shutdown");
    }
}

void TestCancelledImportDoesNotPoisonSource(
    TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    for (bool schemaFallback : {false, true})
    for (auto policy : {TYE_ABI_RESOURCE_LOAD_INDEPENDENT, TYE_ABI_RESOURCE_LOAD_SHARED_READ_ONLY})
    for (bool expire : {false, true}) {
        ScopedDirectory directory(UniqueTestRoot());
        const auto source = directory.Path / "Assets/retry.fbx";
        WriteText(source, "BLOCK\n");
        const auto sourceHash = tye::service::Sha256File(source);
        auto config = MakeConfig(directory, importer, primary, secondary);
        config.Representations.push_back({MeshStableTypeId, tye::MakeTypeId("test.mesh.representation"),
            tye::MakeTypeId("test.mesh.recipe"), "tye.fake.primary_data"});
        auto budget = tye::BudgetLedger::Create(tye::BudgetLedgerConfig::Defaults());
        if (!budget) { test.Check(false, "cancelled import budget"); return; }
        auto eventOwner = std::make_unique<tye::EventLog>();
        auto& events = *eventOwner;
        const auto cache = tye::service::ResourceCachePath(config.CacheRoot, "retry.fbx");
        std::optional<tye::service::ResourceDigest> cacheHash;
        if (schemaFallback) {
            WriteText(source.string() + ".release", "1");
            {
                tye::ResourceManager seed(events, config, budget.Value().get(), tye::test::LocalResourceCodecs());
                test.Check(LoadLocalCopy<Mesh>(seed, "retry.fbx#Body").IsSuccess(), "seed schema fallback cache");
            }
            auto package = tye::service::ReadResourcePackage(cache);
            if (!package) { test.Check(false, "read schema fallback cache"); return; }
            for (auto& entry : package.Value().Entries)
                if (entry.Type == MeshStableTypeId) ++entry.SchemaVersion;
            test.Check(tye::service::WriteResourcePackageAtomically(cache, package.Value()).IsSuccess(),
                "write valid package with unsupported schema version");
            auto hash = tye::service::Sha256File(cache);
            if (hash) cacheHash = hash.Value();
            std::filesystem::remove(source.string() + ".release");
            std::filesystem::remove(source.string() + ".entered");
        }
        {
            tye::ResourceManager resources(events, config, budget.Value().get(), tye::test::LocalResourceCodecs());
            const auto importCount = events.Count("resource.importer_loaded");
            constexpr std::string_view address = "retry.fbx#Body";
            TyeAbiResourceLoadRequestV1 request{};
            request.StructSize = sizeof(request); request.Policy = policy;
            request.StableType = MeshStableTypeId; request.Address = {address.data(), address.size()};
            auto first = resources.DeclareScopedLoad(request);
            if (!first) { test.Check(false, "declare cancellable import"); return; }
            std::optional<tye::Result<void>> prepared;
            std::atomic<bool> returned{false};
            const auto deadline = std::chrono::steady_clock::now() +
                (expire ? std::chrono::seconds(1) : std::chrono::seconds(4));
            std::thread worker([&] {
                prepared.emplace(resources.PrepareScopedLoad(first.Value(), deadline));
                returned.store(true, std::memory_order_release);
            });
            bool entered = false;
            const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (std::chrono::steady_clock::now() < until) {
                entered = std::filesystem::exists(source.string() + ".entered");
                if (entered || returned.load(std::memory_order_acquire)) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            if (!expire) static_cast<void>(resources.CancelScopedLoad(first.Value()));
            worker.join(); // The cooperative importer observes the fixed finite deadline even on a failed handshake.
            test.Check(entered && prepared && !*prepared && prepared->GetError().Code() == "resource.import_cancelled" &&
                resources.CountActive() == 0 && !resources.ResolveScopedLoad(first.Value()),
                "cancelled or expired cold/schema fallback import must return without publishing an instance");
            const auto afterCache = tye::service::Sha256File(cache);
            test.Check(schemaFallback ? cacheHash && afterCache && *cacheHash == afterCache.Value() : !afterCache,
                "cancelled import must preserve an existing cache or leave a cold cache absent");
            static_cast<void>(resources.CancelScopedLoad(first.Value()));
            resources.PumpScopedLoads();
            WriteText(source.string() + ".release", "1");
            auto retry = resources.DeclareScopedLoad(request);
            const auto retried = retry ? resources.PrepareScopedLoad(retry.Value())
                : tye::Result<void>::Failure("test", "retry declaration failed");
            test.Check(retried.IsSuccess(), "a fresh acquisition must retry the identical source after import cancellation");
            if (retried) {
                auto resolved = resources.ResolveScopedLoad(retry.Value());
                test.Check(resolved.IsSuccess(), "retried acquisition must resolve");
                if (resolved) {
                    const auto handle = resolved.Value().Resource;
                    auto read = resources.Read(tye::ReadOnlyHandle<Mesh>{handle.Index, handle.Generation});
                    test.Check(read && read.Value()->Vertices.size() == 3, "retried import must retain the original source data");
                }
            }
            test.Check(events.Count("resource.importer_loaded") == importCount + 2 &&
                events.Count("resource.importer_unloaded") == importCount + 2 &&
                events.Count("resource.cache_schema_migrated") == 0,
                "retry must actually reopen and finish the importer after cold or incompatible-schema cancellation");
            if (retry) static_cast<void>(resources.ReleaseScopedLoad(retry.Value()));
            resources.PumpScopedLoads();
            test.Check(resources.CountActive() == 0, "retry acquisition must return its final slot");
            const auto afterSource = tye::service::Sha256File(source);
            test.Check(sourceHash && afterSource && sourceHash.Value() == afterSource.Value(),
                "retry must not require changing the source bytes");
            if (!schemaFallback && !expire && policy == TYE_ABI_RESOURCE_LOAD_INDEPENDENT) {
                WriteText(directory.Path / "Assets/failure.fbx", "SCHEMAFAIL\n");
                const auto beforeFailure = events.Count("resource.importer_loaded");
                auto a = resources.Load<Mesh>("failure.fbx#Body");
                auto b = resources.Load<Mesh>("failure.fbx#Body");
                test.Check(!a && !b && a.GetError().Code() == "resource.import_schema_mismatch" &&
                    b.GetError().Code() == a.GetError().Code() &&
                    events.Count("resource.importer_loaded") == beforeFailure + 1,
                    "ordinary source failures must still be cached for the same content");
                WriteText(directory.Path / "Assets/failure.fbx", "6\n");
                test.Check(LoadLocalCopy<Mesh>(resources, "failure.fbx#Body").IsSuccess(),
                    "source changes must still invalidate ordinary cached failures");
            }
        }
        test.Check(budget.Value()->Snapshot().Subsystems[
            tye::BudgetSubsystemIndex(tye::BudgetSubsystem::Resource)].ChargedBytes == 0,
            "cancelled import and retry must return all Resource charges at Manager shutdown");
    }
}

void TestSharedLoadCancellation(
    TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    enum class Scenario { CancelFollower, CancelLeader, ExpireLeader, ExpireFollower, CancelAll, ExpireOperation };
    for (bool signalOnly : {false, true}) for (const auto scenario : {Scenario::CancelFollower, Scenario::CancelLeader,
            Scenario::ExpireLeader, Scenario::ExpireFollower, Scenario::CancelAll, Scenario::ExpireOperation}) {
        const bool cancelLeader = scenario == Scenario::CancelLeader || scenario == Scenario::ExpireLeader;
        const bool expires = scenario == Scenario::ExpireLeader || scenario == Scenario::ExpireFollower;
        if (signalOnly && (expires || scenario == Scenario::ExpireOperation)) continue;
        ScopedDirectory directory(UniqueTestRoot());
        WriteText(directory.Path / "Assets/shared.fbx", "5\n");
        WriteText(directory.Path / "Assets/followup.fbx", "7\n");
        auto config = MakeConfig(directory, importer, primary, secondary);
        config.Representations.push_back({MeshStableTypeId, tye::MakeTypeId("test.mesh.representation"),
            tye::MakeTypeId("test.mesh.recipe"), "tye.fake.primary_data"});
        tye::EventLog events;
        tye::ResourceLoadPreparationPolicy preparation;
        if (scenario == Scenario::ExpireOperation) preparation.Budget = std::chrono::milliseconds(500);
        tye::ResourceManager resources(events, config, tye::test::ExplicitResourceBudget(), tye::test::LocalResourceCodecs(), preparation);
        constexpr std::string_view address = "shared.fbx";
        TyeAbiResourceLoadRequestV1 request{};
        request.StructSize = sizeof(request); request.Policy = TYE_ABI_RESOURCE_LOAD_SHARED_READ_ONLY;
        request.StableType = MeshStableTypeId; request.Address = {address.data(), address.size()};
        auto first = resources.DeclareScopedLoad(request);
        auto second = resources.DeclareScopedLoad(request);
        test.Check(first && second, "declare two concurrent shared acquisitions");
        if (!first || !second) continue;
        SharedLoadBarrier barrier;
        ActiveSharedLoadBarrier = &barrier;
        tye::resource_manager_test::SetPipelineLifecycleHook(&ObserveSharedLoad);
        std::optional<tye::Result<void>> a, b;
        bool restoredTls = false;
        const auto shortDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
        const auto longDeadline = shortDeadline + std::chrono::seconds(9);
        std::thread leader([&] {
            a.emplace(resources.PrepareScopedLoad(first.Value(),
                scenario == Scenario::ExpireLeader ? shortDeadline : longDeadline));
            if (!*a) static_cast<void>(resources.ReleaseScopedLoad(first.Value()));
            auto followup = resources.Load<Mesh>("followup.fbx#Body");
            restoredTls = followup.IsSuccess();
            if (followup) static_cast<void>(resources.Release(followup.Value()));
        });
        const bool prepared = barrier.Prepared.try_acquire_for(std::chrono::seconds(2));
        test.Check(prepared, "shared leader reaches bounded preparation barrier");
        std::thread follower([&] {
            b.emplace(resources.PrepareScopedLoad(second.Value(),
                scenario == Scenario::ExpireFollower ? shortDeadline : longDeadline));
            if (!*b) static_cast<void>(resources.ReleaseScopedLoad(second.Value()));
        });
        const bool joined = prepared && barrier.Joined.try_acquire_for(std::chrono::seconds(2));
        test.Check(joined, "shared follower joins the in-progress identity");
        if (joined && expires) std::this_thread::sleep_until(shortDeadline);
        if (joined && scenario == Scenario::ExpireOperation)
            std::this_thread::sleep_until(first.Value()->Entry->OperationDeadline);
        if (joined && !expires && scenario != Scenario::ExpireOperation) {
            test.Check(signalOnly ? resources.CancelScopedLoad(cancelLeader ? first.Value() : second.Value()) :
                resources.ReleaseScopedLoad(cancelLeader ? first.Value() : second.Value()).IsSuccess(),
                "a preparing acquisition can be cancelled independently");
            if (scenario == Scenario::CancelAll)
                if (signalOnly) static_cast<void>(resources.CancelScopedLoad(first.Value()));
                else static_cast<void>(resources.ReleaseScopedLoad(first.Value()));
        }
        barrier.Continue.release();
        leader.join(); follower.join();
        test.Check(restoredTls, "scope/operation deadline and cancellation TLS restore before unrelated work on the same thread");
        tye::resource_manager_test::SetPipelineLifecycleHook(nullptr);
        ActiveSharedLoadBarrier = nullptr;
        if (joined && (scenario == Scenario::CancelAll || scenario == Scenario::ExpireOperation)) {
            test.Check(a && b && !*a && !*b && resources.CountActive() == 0,
                "no holders or the fixed operation deadline prevents shared instance admission");
        } else if (joined) {
            test.Check(a && b && (cancelLeader ? !*a && bool(*b) : bool(*a) && !*b),
                "only the cancelled acquisition fails; its shared preparation remains usable");
            test.Check(barrier.PreparedCount == 1 && resources.CountActive() == 1,
                "concurrent first load constructs exactly one shared payload");
            test.Check(resources.ResolveScopedLoad(cancelLeader ? second.Value() : first.Value()).IsSuccess(),
                "surviving acquisition resolves the shared identity");
            if (expires) {
                const auto& failed = cancelLeader ? a : b;
                test.Check(failed && !*failed && failed->GetError().Code() == "resource.load_prepare_timeout",
                    "only the expired scope reports its own deadline failure");
            }
        }
        static_cast<void>(resources.ReleaseScopedLoad(first.Value()));
        static_cast<void>(resources.ReleaseScopedLoad(second.Value()));
        resources.PumpScopedLoads();
        test.Check(resources.CountActive() == 0, "both return paths drain the shared instance");
    }
}

void TestPackageAdmissionInterleavings(
    TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    using Phase = tye::resource_manager_test::PipelineLifecyclePhase;
    for (bool changeSource : {false, true}) {
        ScopedDirectory directory(UniqueTestRoot());
        WriteText(directory.Path / "Assets/race.fbx", "5\n");
        auto config = MakeConfig(directory, importer, primary, secondary);
        config.Updates.Watch = false;
        tye::EventLog events;
        tye::ResourceManager resources(events, config, tye::test::ExplicitResourceBudget(),
                                       tye::test::LocalResourceCodecs());
        PackageAdmissionBarrier barrier{changeSource ? Phase::SourceFollowerPrepared : Phase::ActivePackagePrepared};
        ActivePackageAdmissionBarrier = &barrier;
        tye::resource_manager_test::SetPipelineLifecycleHook(&ObservePackageAdmission);
        std::optional<tye::Result<tye::Handle<Mesh>>> first;
        std::thread delayed([&] { first.emplace(resources.LoadManaged<Mesh>("race.fbx#Body")); });
        const bool entered = barrier.Entered.try_acquire_for(std::chrono::seconds(2));
        test.Check(entered, "source admission barrier must be reached within its bound");
        std::optional<tye::Result<tye::Handle<Mesh>>> second;
        if (entered) {
            if (changeSource) WriteText(directory.Path / "Assets/race.fbx", "7\n");
            second.emplace(changeSource ? resources.Load<Mesh>("race.fbx#Body") :
                                          resources.LoadManaged<Mesh>("race.fbx#Body"));
        }
        barrier.Proceed.release();
        delayed.join();
        tye::resource_manager_test::SetPipelineLifecycleHook(nullptr);
        ActivePackageAdmissionBarrier = nullptr;
        if (!entered || !first || !second) continue;
        if (!changeSource) {
            test.Check(*first && *second && first->Value() == second->Value(),
                       "concurrent identical package admission must reuse one published artifact and Handle");
        } else {
            test.Check(!*first && first->GetError().Code() == "resource.prepare_superseded" && *second,
                       "a late h1 source follower must not join after the domain has published h2");
            if (*first) static_cast<void>(resources.Release(first->Value()));
            auto retried = resources.LoadManaged<Mesh>("race.fbx#Body");
            {
                auto read = retried ? resources.Read(retried.Value()) : tye::Result<tye::LockedResourceRead<Mesh>>::Failure("test", "retry failed");
                test.Check(read && read.Value()->Vertices.size() == 7,
                           "controlled retry joins the current source version");
            }
            WriteText(directory.Path / "Assets/race.fbx", "9\n");
            const auto prepared = resources.PrepareResourceUpdates();
            const auto committed = resources.TryCommitResourceUpdatesAtEpochBoundary();
            resources.RetireCommittedResourceUpdates();
            if (retried) {
                auto updated = resources.Read(retried.Value());
                test.Check(prepared && committed.CommittedSources == 1 && updated && updated.Value()->Vertices.size() == 9,
                           "retried follower remains enrolled in subsequent source updates");
            }
        }
    }
}

void TestSourceFollowerAdmissionReleasesOutsidePipeline(
    TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    using Phase = tye::resource_manager_test::PipelineLifecyclePhase;
    for (const bool pendingUpdate : {false, true}) {
        ScopedDirectory directory(UniqueTestRoot());
        WriteText(directory.Path / "Assets/admission.fbx", "4\n");
        auto budget = tye::BudgetLedger::Create(tye::BudgetLedgerConfig::Defaults());
        if (!budget) { test.Check(false, "follower exit budget"); return; }
        PreparationExitObservation observation;
        const auto native = tye::test::LocalResourceCodecs();
        const std::array codecs{
            tye::ResourceManager::LocalCodecSelection::For<Mesh>(
                std::make_shared<PreparationExitData>(native[0].Data, observation)),
            tye::ResourceManager::LocalCodecSelection::For<Animation>(
                std::make_shared<PreparationExitData>(native[1].Data, observation))};
        tye::EventLog events;
        {
            tye::ResourceManager resources(events, MakeConfig(directory, importer, primary, secondary),
                                           budget.Value().get(), codecs);
            observation.Resources = &resources;
            PackageAdmissionBarrier barrier{Phase::SourceFollowerPrepared};
            ActivePackageAdmissionBarrier = &barrier;
            tye::resource_manager_test::SetPipelineLifecycleHook(&ObservePackageAdmission);
            std::optional<tye::Result<tye::Handle<Mesh>>> first, second;
            std::thread delayed([&] { first.emplace(resources.LoadManaged<Mesh>("admission.fbx#Body")); });
            const bool entered = barrier.Entered.try_acquire_for(std::chrono::seconds(2));
            test.Check(entered, "follower must finish decoding before the bounded admission interleave");
            if (entered) {
                if (pendingUpdate) {
                    WriteText(directory.Path / "Assets/admission.fbx", "8\n");
                    auto prepared = resources.PrepareResourceUpdates();
                    test.Check(prepared && resources.PendingResourceUpdateCount() == 1,
                               "interleave must prepare a new source version before follower admission");
                } else {
                    second.emplace(resources.LoadManaged<Mesh>("admission.fbx#Body"));
                }
                // Decode and all main-thread codec work have returned. Only
                // publish the observation while the delayed thread is paused.
                observation.Observe = true;
            }
            barrier.Proceed.release();
            delayed.join();
            observation.Observe = false;
            tye::resource_manager_test::SetPipelineLifecycleHook(nullptr);
            ActivePackageAdmissionBarrier = nullptr;
            test.Check(entered && observation.Destroys == 1 && observation.LockedDestroys == 0,
                       "follower admission must destroy its uninstalled payload outside PipelineMutex");
            if (pendingUpdate) {
                test.Check(first && !*first && first->GetError().Code() == "resource.source_update_pending" &&
                           resources.CountActive() == 0,
                           "a late follower must reject the pending source without registering a slot");
                const auto committed = resources.TryCommitResourceUpdatesAtEpochBoundary();
                resources.RetireCommittedResourceUpdates();
                auto retry = resources.LoadManaged<Mesh>("admission.fbx#Body");
                auto read = retry ? resources.Read(retry.Value())
                    : tye::Result<tye::LockedResourceRead<Mesh>>::Failure("test", "retry failed");
                test.Check(committed.CommittedSources == 1 && read && read.Value()->Vertices.size() == 8,
                           "a rejected follower can retry after the current source is published");
            } else {
                test.Check(first && *first && second && *second && first->Value() == second->Value() &&
                           resources.CountActive() == 1,
                           "duplicate follower admission must keep exactly the already registered identity");
            }
        }
        test.Check(budget.Value()->Snapshot().Subsystems[
                       tye::BudgetSubsystemIndex(tye::BudgetSubsystem::Resource)].ChargedBytes == 0,
                   "follower admission must release all payload, metadata and budget owners at shutdown");
    }
}

void CheckHubAssetState(TestContext& test, tye::ResourceManager& manager,
                        const std::filesystem::path& address, bool current) {
    auto snapshot = manager.InspectAsset(address);
    test.Check(snapshot && snapshot.Value().State ==
                   (current ? tye::AssetState::Current : tye::AssetState::Stale),
               "Hub inspection must agree with loading even if the consumer reordered its catalogs");
}

void TestHubPreimportedAsset(
    TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    ScopedDirectory hub(UniqueTestRoot());
    const auto address = std::filesystem::path("Shared") / "Models" / "box.fbx";
    const auto folder = hub.Path / "Assets/Shared/Models";
    const auto original = folder / address.filename();
    WriteText(original, "7\n");
    auto prep = MakeConfig(hub, importer, primary, secondary);
    prep.Updates.Watch = false;
    {
        tye::EventLog events;
        auto manager = std::make_unique<tye::ResourceManager>(events, prep, tye::test::ExplicitResourceBudget(),
                                                             tye::test::LocalResourceCodecs());
        test.Check(bool(manager->Load<Mesh>(address.generic_string() + "#Body")),
                   "the Hub importer prepares a source package");
    }
    const auto prepared = tye::service::ResourceCachePath(prep.CacheRoot, address);
    if (!std::filesystem::is_regular_file(prepared)) {
        test.Check(false, "the Hub must publish the test package");
        return;
    }
    auto sharedCache = original;
    sharedCache += ".tyeasset";
    std::filesystem::rename(prepared, sharedCache);
    for (bool current : {true, false}) {
        ScopedDirectory consumer(UniqueTestRoot());
        std::filesystem::create_directories(consumer.Path / "Assets");
        auto config = MakeConfig(consumer, importer, primary, secondary);
        config.Updates.Watch = false;
        config.SharedAssetFolders.emplace("Models", folder);
        std::reverse(config.DataCatalogs.begin(), config.DataCatalogs.end());
        if (!current) WriteText(original, "8\n");
        tye::EventLog events;
        auto manager = std::make_unique<tye::ResourceManager>(events, config, tye::test::ExplicitResourceBudget(),
                                                             tye::test::LocalResourceCodecs());
        CheckHubAssetState(test, *manager, address, current);
        const auto loaded = manager->Load<Mesh>(address.generic_string() + "#Body");
        CheckHubAssetState(test, *manager, address, current);
        if (!loaded) std::cerr << "shared resource: " << loaded.GetError().Code()
                               << " " << loaded.GetError().Message() << '\n';
        if (current) {
            test.Check(bool(loaded), "the consumer loads a prepared Hub resource");
            if (loaded) {
                const auto read = manager->Read(loaded.Value());
                test.Check(read && read.Value()->Vertices.size() == 7,
                           "the consumer sees the Hub-prepared mesh");
            }
            const auto update = manager->PrepareResourceUpdates();
            test.Check(update && update.Value().PendingSources == 0,
                       "the project scanner leaves immutable mounted files to Hub");
        } else {
            test.Check(!loaded && loaded.GetError().Code() == "resource.shared_asset_unprepared",
                       "a stale prepared resource requires a new Hub publication");
        }
        test.Check(events.Count("resource.importer_loaded") == 0 &&
                   !std::filesystem::exists(tye::service::ResourceCachePath(config.CacheRoot, address)),
                   "the consumer neither imports nor writes a cache for the shared source");
    }
}

void TestDirectLoadSourceObservation(
    TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    for (bool cachedByAnotherHost : {false, true}) {
        for (bool sourceFollower : {false, true}) {
            ScopedDirectory directory(UniqueTestRoot());
            WriteText(directory.Path / "Assets/direct.fbx", "5\n");
            auto config = MakeConfig(directory, importer, primary, secondary);
            config.Updates.Watch = false;
            tye::EventLog events;
            tye::ResourceManager resources(events, config, tye::test::ExplicitResourceBudget(),
                                           tye::test::LocalResourceCodecs());
            auto old = resources.Load<Mesh>("direct.fbx#Body");
            tye::Handle<Mesh> follower;
            if (sourceFollower) {
                auto loaded = resources.LoadManaged<Mesh>("direct.fbx#Body");
                test.Check(loaded.IsSuccess(), "direct-load follower fixture");
                if (loaded) follower = loaded.Value();
            }
            WriteText(directory.Path / "Assets/direct.fbx", "7\n");
            if (cachedByAnotherHost) {
                tye::EventLog otherEvents;
                tye::ResourceManager cacheBuilder(otherEvents, config, tye::test::ExplicitResourceBudget(),
                                                  tye::test::LocalResourceCodecs());
                test.Check(cacheBuilder.Load<Mesh>("direct.fbx#Body").IsSuccess(),
                           "another Host prepares a matching new cache");
            }
            const auto importsBefore = events.Count("resource.importer_loaded");
            auto latest = resources.Load<Mesh>("direct.fbx#Body");
            if (!latest) std::cerr << "direct source observation failure: " << latest.GetError().Code() << '\n';
            auto repeated = resources.Load<Mesh>("direct.fbx#Body");
            test.Check(latest && repeated && latest.Value() != repeated.Value(),
                       "watcher-free Load and repeated cache access must observe the changed source");
            if (old && latest && repeated) {
                auto a = resources.Read(old.Value());
                auto b = resources.Read(latest.Value());
                auto c = resources.Read(repeated.Value());
                test.Check(a && b && c && a.Value()->Vertices.size() == 5 &&
                           a.Value().RevisionValue() == 1 && b.Value()->Vertices.size() == 7 &&
                           c.Value()->Vertices.size() == 7,
                           "advancing source observation preserves the old independent instance and revision");
            }
            test.Check(events.Count("resource.importer_loaded") == importsBefore + (cachedByAnotherHost ? 0 : 1),
                       "new source imports once; valid cache and repeated loads do not reimport");
            if (sourceFollower && follower.IsValid()) {
                {
                    auto prior = resources.Read(follower);
                    test.Check(prior && prior.Value()->Vertices.size() == 5 &&
                               resources.PendingResourceUpdateCount() == 1,
                               "cache and importer paths both stage a source-following update without early publication");
                }
                const auto committed = resources.TryCommitResourceUpdatesAtEpochBoundary();
                resources.RetireCommittedResourceUpdates();
                auto updated = resources.Read(follower);
                test.Check(committed.CommittedSources == 1 && updated && updated.Value()->Vertices.size() == 7,
                           "the source-following candidate publishes at the existing safe point");
            }
        }
    }
}

void TestIndependentLoadIdentity(
    TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    ScopedDirectory directory(UniqueTestRoot());
    WriteText(directory.Path / "Assets/independent.fbx", "5\n");
    tye::EventLog events;
    auto config = MakeConfig(directory, importer, primary, secondary);
    tye::ResourceManager resources(events, config, tye::test::ExplicitResourceBudget(),
                                   tye::test::LocalResourceCodecs());
    auto first = resources.Load<Mesh>("independent.fbx#Body");
    auto second = resources.Load<Mesh>("independent.fbx");
    test.Check(first && second && first.Value() != second.Value(),
               "each Load must allocate an independent identity, including the equivalent default subresource");
    if (!first || !second) return;
    {
        auto write = resources.Write(first.Value());
        test.Check(write.IsSuccess(), "independent instance is mutable");
        if (write) write.Value()->Vertices.resize(17);
    }
    CandidateAttemptBarrier maintenance;
    ActiveCandidateAttemptBarrier = &maintenance;
    tye::resource_manager_test::SetPipelineLifecycleHook(&ObserveCandidateAttemptCleanup);
    WriteText(directory.Path / "Assets/independent.fbx", "9\n");
    auto prepared = resources.PrepareResourceUpdates();
    auto committed = resources.TryCommitResourceUpdatesAtEpochBoundary();
    resources.RetireCommittedResourceUpdates();
    test.Check(prepared && committed.CommittedSources == 1,
               "source refresh should still publish its artifact");
    const bool maintenanceReturned = maintenance.Cleaned.try_acquire_for(std::chrono::seconds(2));
    tye::resource_manager_test::SetPipelineLifecycleHook(nullptr);
    ActiveCandidateAttemptBarrier = nullptr;
    test.Check(maintenanceReturned && maintenance.MaintenanceCount == 1,
               "independent identity fixture must await its actual cache operation before precise reconfiguration assertions");
    {
        auto a = resources.Read(first.Value());
        auto b = resources.Read(second.Value());
        test.Check(a && b && a.Value()->Vertices.size() == 17 && b.Value()->Vertices.size() == 5,
                   "source publication must not overwrite independent instances or propagate another instance's writes");
    }
    auto later = resources.Load<Mesh>("independent.fbx#Body");
    {
        auto read = later ? resources.Read(later.Value()) : tye::Result<tye::LockedResourceRead<Mesh>>::Failure("test", "load failed");
        test.Check(read && read.Value()->Vertices.size() == 9,
                   "a new independent load observes the latest source without changing previous identities");
    }
    auto changed = resources.Configure(config);
    if (changed || changed.GetError().Code() != "resource.configure_managed_payloads_active") {
        std::cerr << "independent live Configure: "
                  << (changed ? "accepted" : std::string(changed.GetError().Code()) + ": " + std::string(changed.GetError().Message()))
                  << '\n';
    }
    test.Check(!changed && changed.GetError().Code() == "resource.configure_managed_payloads_active",
               "non-indexed independent instances still prevent domain reconfiguration");
    test.Check(resources.Release(first.Value()) && resources.IsActive(second.Value()),
               "releasing one independent instance cannot invalidate another");
    test.Check(resources.Release(second.Value()).IsSuccess(), "second independent instance releases");
    if (later) test.Check(resources.Release(later.Value()).IsSuccess(), "latest independent instance releases");
    test.Check(resources.CountActive() == 0 && [&] {
                   auto configured = resources.Configure(config);
                   if (!configured) std::cerr << "independent empty Configure: "
                       << configured.GetError().Code() << ": " << configured.GetError().Message() << '\n';
                   return bool(configured);
               }(),
               "independent retirement leaves no shared index or domain blocker");
}

void TestConcurrentManagedAccess(
    TestContext& test,
    const tye::ResourceManagerConfig& config,
    ScopedDirectory& directory) {
    WriteText(directory.Path / "Assets/Concurrent/source.fbx", "3\n");
    tye::EventLog events;
    tye::ResourceManager resources(events, config, nullptr, tye::test::LocalResourceCodecs());
    constexpr std::size_t ThreadCount = 8;
    std::array<tye::Handle<Mesh>, ThreadCount> handles{};
    std::array<tye::Error, ThreadCount> loadErrors{};
    std::atomic<int> failures = 0;
    std::array<std::thread, ThreadCount> loaders;
    for (std::size_t index = 0; index < ThreadCount; ++index) {
        loaders[index] = std::thread([&, index]() {
            auto loaded = resources.LoadManaged<Mesh>("Concurrent/source.fbx#Body");
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (!loaded && loaded.GetError().Code() == "resource.prepare_busy" &&
                std::chrono::steady_clock::now() < deadline) {
                std::this_thread::yield();
                loaded = resources.LoadManaged<Mesh>("Concurrent/source.fbx#Body");
            }
            if (!loaded) {
                loadErrors[index] = loaded.GetError();
                failures.fetch_add(1, std::memory_order_relaxed);
            } else {
                handles[index] = loaded.Value();
            }
        });
    }
    for (auto& loader : loaders) {
        loader.join();
    }
    for (const auto& error : loadErrors)
        if (!error.Code().empty()) std::cerr << "concurrent load: " << error.Code() << ": " << error.Message() << '\n';
    test.Check(failures.load() == 0, "concurrent loads should succeed after bounded prepare backpressure retries");
    for (std::size_t index = 1; index < handles.size(); ++index) {
        test.Check(handles[index] == handles[0], "concurrent loads should converge on one Handle");
    }

    constexpr std::size_t WritesPerThread = 40;
    std::array<std::thread, ThreadCount> writers;
    for (auto& writer : writers) {
        writer = std::thread([&]() {
            for (std::size_t iteration = 0; iteration < WritesPerThread; ++iteration) {
                auto locked = resources.Write(handles[0]);
                if (!locked) {
                    failures.fetch_add(1, std::memory_order_relaxed);
                } else {
                    ++locked.Value()->UploadState.Token;
                }
            }
        });
    }
    for (auto& writer : writers) {
        writer.join();
    }
    auto read = resources.Read(handles[0]);
    test.Check(
        failures.load() == 0 && read &&
            read.Value()->UploadState.Token == ThreadCount * WritesPerThread,
        "exclusive writes should serialize all mutations");
}

void TestResourcePayloadLease(
    TestContext& test,
    tye::ResourceManager& resources,
    const ScopedDirectory& directory) {
    WriteText(directory.Path / "Assets/Lease/direct.fbx", "4\n");
    auto handle = resources.LoadManaged<Mesh>("Lease/direct.fbx#Body");
    test.Check(handle.IsSuccess(),
               "the ABI Resource lease fixture should load a managed Mesh");
    if (!handle) return;

    ResourceLeaseApiBridge bridge{&resources};
    auto api = MakeResourceLeaseApi(bridge);
    const auto initialRevision = resources.GetRevision(handle.Value());
    test.Check(initialRevision.IsSuccess(),
               "the ABI Resource lease fixture should expose a revision");
    if (!initialRevision) return;

    tye::abi::ResourceLeaseRequest declaration{
        .StructSize = static_cast<std::uint32_t>(
            sizeof(tye::abi::ResourceLeaseRequest)),
        .Access = tye::abi::AccessMode::Read,
        .Type = MeshStableTypeId,
        .Resource = tye::abi::ToResourceIdentity(handle.Value()),
        .ExpectedPayloadRevision = initialRevision.Value(),
        .PayloadSize = static_cast<std::uint32_t>(sizeof(Mesh)),
        .PayloadAlignment = static_cast<std::uint32_t>(alignof(Mesh)),
        .Execution = tye::abi::ExecutionContextIdentity{
            .CommandHost = 7001,
            .CommandSlot = 1,
            .CommandGeneration = 1,
        },
    };
    tye::abi::ResourceAccessBindingView binding{
        .StructSize = static_cast<std::uint32_t>(
            sizeof(tye::abi::ResourceAccessBindingView))};
    tye::abi::ModuleError error{};
    tye::resource_manager_test::FailNextPayloadLeaseAllocation(
        tye::resource_manager_test::PayloadLeaseAllocationFailure::
            BindingToken);
    test.Check(
        api.Leases.Declare(
            api.Leases.Context, &declaration, &binding, &error) == 0 &&
            std::string(error.Code) ==
                "resource.lease_token_allocation_failed" &&
            resources.DiagnosticSnapshot().ActivePayloadBindings == 0,
        "a binding-token allocation failure should retain no partial Resource lease state");
    binding.StructSize = sizeof(binding);
    test.Check(
        api.Leases.Declare(
            api.Leases.Context, &declaration, &binding, &error) != 0 &&
            binding.Token.IsValid() && binding.LayoutRevision != 0 &&
            binding.ValidateLayout(
                binding.LayoutContext, binding.LayoutRevision) != 0,
        "a valid Resource declaration should freeze its Handle and layout proof");

    auto invalidDeclaration = declaration;
    invalidDeclaration.Reserved0 = 1;
    tye::abi::ResourceAccessBindingView rejectedBinding{
        .StructSize = static_cast<std::uint32_t>(
            sizeof(tye::abi::ResourceAccessBindingView))};
    test.Check(
        api.Leases.Declare(
            api.Leases.Context,
            &invalidDeclaration,
            &rejectedBinding,
            &error) == 0 &&
            std::string(error.Code) == "resource.lease_request_invalid",
        "a Resource declaration with nonzero Reserved fields should fail closed");
    invalidDeclaration = declaration;
    invalidDeclaration.Type = tye::MakeTypeId("test.resource.WrongMesh");
    rejectedBinding.StructSize = sizeof(rejectedBinding);
    test.Check(
        api.Leases.Declare(
            api.Leases.Context,
            &invalidDeclaration,
            &rejectedBinding,
            &error) == 0 &&
            std::string(error.Code) == "resource.lease_stale",
        "a Resource declaration with a mismatched TypeId should be rejected");
    invalidDeclaration = declaration;
    ++invalidDeclaration.Resource.Generation;
    rejectedBinding.StructSize = sizeof(rejectedBinding);
    test.Check(
        api.Leases.Declare(
            api.Leases.Context,
            &invalidDeclaration,
            &rejectedBinding,
            &error) == 0 &&
            std::string(error.Code) == "resource.lease_stale",
        "a Resource declaration with a stale Handle generation should be rejected");
    invalidDeclaration = declaration;
    ++invalidDeclaration.PayloadSize;
    rejectedBinding.StructSize = sizeof(rejectedBinding);
    test.Check(
        api.Leases.Declare(
            api.Leases.Context,
            &invalidDeclaration,
            &rejectedBinding,
            &error) == 0 &&
            std::string(error.Code) == "resource.lease_contract_mismatch",
        "a Resource declaration with a mismatched payload layout should be rejected");

    invalidDeclaration = declaration;
    rejectedBinding.StructSize =
        sizeof(tye::abi::ResourceAccessBindingView) - 1;
    test.Check(
        api.Leases.Declare(
            api.Leases.Context,
            &invalidDeclaration,
            &rejectedBinding,
            &error) == 0 &&
            std::string(error.Code) == "resource.lease_context_invalid" &&
            !rejectedBinding.Token.IsValid(),
        "an undersized Resource binding output should fail without creating a token");

    auto borrowRequest = declaration;
    borrowRequest.Execution.ExecutionSet = 8001;
    borrowRequest.Execution.Epoch = 1;
    tye::abi::ResourcePayloadView payload{
        .StructSize = static_cast<std::uint32_t>(
            sizeof(tye::abi::ResourcePayloadView))};
    tye::abi::ResourcePayloadView rejectedPayload{
        .StructSize = static_cast<std::uint32_t>(
            sizeof(tye::abi::ResourcePayloadView))};
    tye::resource_manager_test::FailNextPayloadLeaseAllocation(
        tye::resource_manager_test::PayloadLeaseAllocationFailure::
            LeaseToken);
    test.Check(
        api.Leases.Borrow(
            api.Leases.Context,
            binding.Token,
            &borrowRequest,
            &payload,
            &error) == 0 &&
            std::string(error.Code) ==
                "resource.lease_token_allocation_failed" &&
            resources.DiagnosticSnapshot().ActivePayloadLeases == 0 &&
            resources.GetRevision(handle.Value()).Value() ==
                initialRevision.Value(),
        "a payload-token allocation failure should retain no lease or revision change");

    auto invalidExecutionBorrow = borrowRequest;
    invalidExecutionBorrow.Execution.ExecutionSet = 0;
    rejectedPayload.StructSize = sizeof(rejectedPayload);
    test.Check(
        api.Leases.Borrow(
            api.Leases.Context,
            binding.Token,
            &invalidExecutionBorrow,
            &rejectedPayload,
            &error) == 0 &&
            std::string(error.Code) == "resource.lease_request_invalid",
        "a Resource borrow without an ExecutionSet should fail closed");

    auto wrongTypeBorrow = borrowRequest;
    wrongTypeBorrow.Type = tye::MakeTypeId("test.resource.WrongMesh");
    rejectedPayload.StructSize = sizeof(rejectedPayload);
    test.Check(
        api.Leases.Borrow(
            api.Leases.Context,
            binding.Token,
            &wrongTypeBorrow,
            &rejectedPayload,
            &error) == 0 &&
            std::string(error.Code) == "resource.lease_context_mismatch",
        "a Resource binding cannot be borrowed through another TypeId");

    rejectedPayload.StructSize = sizeof(tye::abi::ResourcePayloadView) - 1;
    test.Check(
        api.Leases.Borrow(
            api.Leases.Context,
            binding.Token,
            &borrowRequest,
            &rejectedPayload,
            &error) == 0 &&
            std::string(error.Code) == "resource.lease_context_invalid" &&
            !rejectedPayload.Token.IsValid(),
        "an undersized Resource payload output should fail without creating a lease");
    payload.StructSize = sizeof(payload);
    test.Check(
        api.Leases.Borrow(
            api.Leases.Context,
            binding.Token,
            &borrowRequest,
            &payload,
            &error) != 0 &&
            payload.Token.IsValid() && payload.Payload != nullptr &&
            payload.PayloadRevision == initialRevision.Value() &&
            static_cast<const Mesh*>(payload.Payload)->Vertices.size() == 4,
        "a declared Resource read should borrow the exact payload revision");
    tye::abi::ResourcePayloadView queried{
        .StructSize = static_cast<std::uint32_t>(
            sizeof(tye::abi::ResourcePayloadView))};
    test.Check(
        api.Leases.Query(
            api.Leases.Context, payload.Token, &queried, &error) != 0 &&
            queried.Token == payload.Token &&
            queried.Payload == payload.Payload,
        "an active Resource lease should be queryable without rebinding");

    tye::EventLog foreignEvents;
    tye::ResourceManager foreignResources(foreignEvents);
    auto foreignApi = foreignResources.PayloadLeaseHostApi();
    test.Check(
        foreignApi.Release(
            foreignApi.Context, payload.Token, &error) == 0 &&
            std::string(error.Code) == "resource.lease_invalid" &&
            api.Leases.Query(
                api.Leases.Context, payload.Token, &queried, &error) != 0,
        "a Resource lease token must not cross its Host provider identity");

    auto wrongCommand = borrowRequest;
    ++wrongCommand.Execution.CommandSlot;
    rejectedPayload.StructSize = sizeof(rejectedPayload);
    test.Check(
        api.Leases.Borrow(
            api.Leases.Context,
            binding.Token,
            &wrongCommand,
            &rejectedPayload,
            &error) == 0 &&
            std::string(error.Code) == "resource.lease_context_mismatch",
        "a Resource binding must not be borrowed by another Command");

    WriteText(directory.Path / "Assets/Lease/direct.fbx", "5\n");
    const auto preparedWhileBorrowed = resources.PrepareResourceUpdates();
    const auto busyWhileBorrowed =
        resources.TryCommitResourceUpdatesAtEpochBoundary();
    test.Check(
        preparedWhileBorrowed &&
            preparedWhileBorrowed.Value().Prepared == 1 &&
            busyWhileBorrowed.BusySources == 1,
        "an active Resource lease should prevent payload replacement at the boundary");
    test.Check(
        api.Leases.Release(
            api.Leases.Context, payload.Token, &error) != 0 &&
            api.Leases.Release(
                api.Leases.Context, payload.Token, &error) == 0 &&
            std::string(error.Code) == "resource.lease_already_released",
        "explicit Resource lease release should be exactly once");
    const auto publishedAfterRelease =
        resources.TryCommitResourceUpdatesAtEpochBoundary();
    resources.RetireCommittedResourceUpdates();
    const auto updatedRevision = resources.GetRevision(handle.Value());
    test.Check(
        publishedAfterRelease.CommittedSources == 1 && updatedRevision &&
            updatedRevision.Value() > initialRevision.Value() &&
            resources.IsActive(handle.Value()),
        "releasing a lease should allow same-layout source publication on the same Handle");

    if (updatedRevision) {
        auto refreshedBorrow = borrowRequest;
        refreshedBorrow.ExpectedPayloadRevision = updatedRevision.Value();
        refreshedBorrow.Execution.ExecutionSet = 8002;
        refreshedBorrow.Execution.Epoch = 2;
        tye::abi::ResourcePayloadView refreshed{
            .StructSize = static_cast<std::uint32_t>(
                sizeof(tye::abi::ResourcePayloadView))};
        test.Check(
            api.Leases.Borrow(
                api.Leases.Context,
                binding.Token,
                &refreshedBorrow,
                &refreshed,
                &error) != 0 &&
                static_cast<const Mesh*>(refreshed.Payload)
                        ->Vertices.size() == 5,
            "a persistent layout binding should resolve the current payload after a same-layout publication");
        api.Leases.EndExecution(
            api.Leases.Context, &refreshedBorrow.Execution);
        queried.StructSize = sizeof(queried);
        test.Check(
            api.Leases.Query(
                api.Leases.Context, refreshed.Token, &queried, &error) == 0 &&
                std::string(error.Code) == "resource.lease_stale",
            "callback completion should revoke every unreleased Resource lease");

        auto racedBorrow = refreshedBorrow;
        racedBorrow.Execution.ExecutionSet = 8010;
        racedBorrow.Execution.Epoch = 10;
        tye::abi::ResourcePayloadView racedView{
            .StructSize = static_cast<std::uint32_t>(
                sizeof(tye::abi::ResourcePayloadView))};
        std::atomic<bool> borrowReturned{false};
        std::atomic<bool> endReturned{false};
        std::uint32_t raceBorrowed = 0;
        {
            ScopedPayloadLeaseBarrier barrier;
            std::thread borrower([&]() {
                raceBorrowed = api.Leases.Borrow(
                    api.Leases.Context,
                    binding.Token,
                    &racedBorrow,
                    &racedView,
                    &error);
                borrowReturned.store(true, std::memory_order_release);
            });
            barrier.WaitUntilInserted();
            std::thread ender([&]() {
                api.Leases.EndExecution(
                    api.Leases.Context, &racedBorrow.Execution);
                endReturned.store(true, std::memory_order_release);
            });
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            test.Check(
                !endReturned.load(std::memory_order_acquire),
                "EndExecution must not consume a Resource lease before its token is armed");
            barrier.Release();
            borrower.join();
            ender.join();
        }
        queried.StructSize = sizeof(queried);
        const auto raceSnapshot = resources.DiagnosticSnapshot();
        test.Check(
            raceBorrowed != 0 &&
                borrowReturned.load(std::memory_order_acquire) &&
                endReturned.load(std::memory_order_acquire) &&
                api.Leases.Query(
                    api.Leases.Context,
                    racedView.Token,
                    &queried,
                    &error) == 0 &&
                std::string(error.Code) == "resource.lease_stale" &&
                raceSnapshot.ActivePayloadLeases == 0,
            "Borrow and EndExecution should linearize without an untracked payload lease");

        auto staleRevisionBorrow = refreshedBorrow;
        staleRevisionBorrow.ExpectedPayloadRevision = initialRevision.Value();
        staleRevisionBorrow.Execution.ExecutionSet = 8003;
        staleRevisionBorrow.Execution.Epoch = 3;
        rejectedPayload.StructSize = sizeof(rejectedPayload);
        test.Check(
            api.Leases.Borrow(
                api.Leases.Context,
                binding.Token,
                &staleRevisionBorrow,
                &rejectedPayload,
                &error) == 0 &&
                std::string(error.Code) == "resource.lease_stale",
            "a Resource binding must reject a stale requested payload revision");

        auto writeDeclaration = declaration;
        writeDeclaration.Access = tye::abi::AccessMode::Write;
        writeDeclaration.ExpectedPayloadRevision = updatedRevision.Value();
        writeDeclaration.Execution.CommandSlot = 2;
        tye::abi::ResourceAccessBindingView writeBinding{
            .StructSize = static_cast<std::uint32_t>(
                sizeof(tye::abi::ResourceAccessBindingView))};
        const auto declaredWrite = api.Leases.Declare(
            api.Leases.Context,
            &writeDeclaration,
            &writeBinding,
            &error) != 0;
        auto writeBorrow = writeDeclaration;
        writeBorrow.Execution.ExecutionSet = 8004;
        writeBorrow.Execution.Epoch = 4;
        tye::abi::ResourcePayloadView writable{
            .StructSize = static_cast<std::uint32_t>(
                sizeof(tye::abi::ResourcePayloadView))};
        tye::resource_manager_test::FailNextPayloadLeaseAllocation(
            tye::resource_manager_test::PayloadLeaseAllocationFailure::
                LeaseToken);
        const auto rejectedWriteAllocation = declaredWrite &&
                                             api.Leases.Borrow(
                                                 api.Leases.Context,
                                                 writeBinding.Token,
                                                 &writeBorrow,
                                                 &writable,
                                                 &error) == 0;
        const auto unchangedAfterRejectedWrite =
            resources.InspectInstance(handle.Value());
        test.Check(
            rejectedWriteAllocation &&
                std::string(error.Code) ==
                    "resource.lease_token_allocation_failed" &&
                unchangedAfterRejectedWrite &&
                !unchangedAfterRejectedWrite.Value().SourceDetached &&
                unchangedAfterRejectedWrite.Value().ContentRevision ==
                    updatedRevision.Value(),
            "a rejected write lease must not detach its source or advance revision");
        writable.StructSize = sizeof(writable);
        const auto borrowedWrite = declaredWrite &&
                                   api.Leases.Borrow(
                                       api.Leases.Context,
                                       writeBinding.Token,
                                       &writeBorrow,
                                       &writable,
                                       &error) != 0;
        if (borrowedWrite) {
            ++static_cast<Mesh*>(const_cast<void*>(writable.Payload))
                  ->UploadState.Token;
        }
        const auto releasedWrite = borrowedWrite &&
                                   api.Leases.Release(
                                       api.Leases.Context,
                                       writable.Token,
                                       &error) != 0;
        const auto writtenRevision = resources.GetRevision(handle.Value());
        queried.StructSize = sizeof(queried);
        test.Check(
            declaredWrite && borrowedWrite && releasedWrite &&
                writtenRevision &&
                writtenRevision.Value() == updatedRevision.Value() + 1 &&
                api.Leases.Query(
                    api.Leases.Context,
                    writable.Token,
                    &queried,
                    &error) == 0 &&
                std::string(error.Code) == "resource.lease_stale",
            "a write Resource lease should publish one content revision and become stale after release");
        if (writeBinding.Token.IsValid()) {
            test.Check(
                api.Leases.Release(
                    api.Leases.Context,
                    writeBinding.Token,
                    &error) != 0,
                "the write Resource layout binding should release exactly once");
        }
    }

    test.Check(
        api.Leases.Release(
            api.Leases.Context, binding.Token, &error) != 0,
        "a Resource layout binding should release after all payload leases settle");

    WriteText(directory.Path / "Assets/Lease/retired.fbx", "8\n");
    auto retiredHandle = resources.LoadManaged<Mesh>(
        "Lease/retired.fbx#Body");
    const auto retiredRevision = retiredHandle
                                     ? resources.GetRevision(retiredHandle.Value())
                                     : tye::Result<tye::Revision>::Failure(
                                           "test.resource_not_loaded",
                                           "The retirement fixture did not load.");
    auto retiredDeclaration = declaration;
    if (retiredHandle && retiredRevision) {
        retiredDeclaration.Resource =
            tye::abi::ToResourceIdentity(retiredHandle.Value());
        retiredDeclaration.ExpectedPayloadRevision = retiredRevision.Value();
        retiredDeclaration.Execution.CommandSlot = 3;
    }
    tye::abi::ResourceAccessBindingView retiredBinding{
        .StructSize = static_cast<std::uint32_t>(
            sizeof(tye::abi::ResourceAccessBindingView))};
    const auto declaredRetired = retiredHandle && retiredRevision &&
                                 api.Leases.Declare(
                                     api.Leases.Context,
                                     &retiredDeclaration,
                                     &retiredBinding,
                                     &error) != 0;
    const auto releasedHandle =
        retiredHandle ? resources.Release(retiredHandle.Value())
                      : tye::Result<void>::Failure(
                            "test.resource_not_loaded",
                            "The retirement fixture did not load.");
    auto retiredBorrow = retiredDeclaration;
    retiredBorrow.Execution.ExecutionSet = 8011;
    retiredBorrow.Execution.Epoch = 11;
    rejectedPayload.StructSize = sizeof(rejectedPayload);
    test.Check(
        declaredRetired && releasedHandle &&
            retiredBinding.ValidateLayout(
                retiredBinding.LayoutContext,
                retiredBinding.LayoutRevision) == 0 &&
            api.Leases.Borrow(
                api.Leases.Context,
                retiredBinding.Token,
                &retiredBorrow,
                &rejectedPayload,
                &error) == 0 &&
            std::string(error.Code) == "resource.lease_stale",
        "retiring a Handle should invalidate its layout proof and reject the old binding");
    if (retiredBinding.Token.IsValid()) {
        test.Check(
            api.Leases.Release(
                api.Leases.Context, retiredBinding.Token, &error) != 0 &&
                api.Leases.Release(
                    api.Leases.Context,
                    retiredBinding.Token,
                    &error) == 0 &&
                std::string(error.Code) ==
                    "resource.lease_already_released",
            "a binding whose Handle retired should still release exactly once");
    }

    WriteText(directory.Path / "Assets/Lease/command.fbx", "6\n");
    auto commandHandle = resources.LoadManaged<Mesh>(
        "Lease/command.fbx#Body");
    test.Check(commandHandle.IsSuccess(),
               "the Command Resource lease fixture should load");
    if (!commandHandle) return;
    tye::CommandBindContext noRepresentation({1, 1, 1}, {});
    const auto directRead = noRepresentation.Read<Mesh>(api, commandHandle.Value());
    const auto directWrite = noRepresentation.Write<Mesh>(api, commandHandle.Value());
    test.Check(!directRead && !directWrite &&
        directRead.GetError().Code() == "resource.access_contract_invalid" &&
        directWrite.GetError().Code() == "resource.access_contract_invalid",
        "missing public Binding query must refuse both modes before any payload admission");

    tye::EventLog schedulerEvents;
    tye::WorldManager worlds(schedulerEvents);
    tye::Executor executor;
    tye::Scheduler scheduler(executor, schedulerEvents);
    const auto root = scheduler.RegisterRootSystemHost(
        worlds.GetStaticSystemHost());
    const auto scopes = scheduler.RegisterScopeProvider(worlds.ScopeProvider());
    const auto topology = worlds.BindSchedulerTopology(
        scheduler.TopologyCallbacks());
    const auto boundary = scheduler.SetEpochBoundaryHandler(
        tye::SchedulerEpochBoundaryHandler{
            &worlds,
            [](void*) noexcept {},
            [](void*) noexcept {},
            {},
            [](void*) noexcept { return true; },
        });
    const auto world = worlds.CreateWorld(
        "ResourcePayloadLease",
        tye::ValidationMode::Safe,
        tye::WorldModuleMode::Manual);
    test.Check(root && scopes && topology && boundary && world,
               "the Command Resource lease runtime should initialize");
    if (!world) return;
    auto* host = worlds.GetWorldSystemHost(world.Value());
    if (host == nullptr) {
        test.Check(false, "the Command Resource lease World should own a Host");
        return;
    }
    std::atomic<std::size_t> runs{0};
    std::size_t vertices = 0;
    std::optional<tye::ResourceLease<const Mesh>> escaped;
    auto update = host->BeginUpdate();
    const auto command = update.Bind<ResourcePayloadReadCommand>(
        {.Name = "Resource.Payload.Read"},
        api,
        commandHandle.Value(),
        &runs,
        &vertices,
        &escaped);
    test.Check(command && update.Commit(), "stage the no-representation Read command");
    const auto readPlan = worlds.BuildWorldPlanUnit(world.Value());
    test.Check(!readPlan && readPlan.GetError().Code() == "system_host.command_bind_failed",
               "typed Read without the public representation Binding context must fail closed");
    auto writeUpdate = host->BeginUpdate();
    test.Check(command && writeUpdate.Remove(command.Value()), "remove the refused Read command");
    const auto writeCommand = writeUpdate.Bind<ResourcePayloadWriteCommand>(
        {.Name = "Resource.Payload.Write"}, api, commandHandle.Value(), &runs);
    test.Check(writeCommand && writeUpdate.Commit(), "stage the no-representation Write command");
    const auto writePlan = worlds.BuildWorldPlanUnit(world.Value());
    test.Check(!writePlan && writePlan.GetError().Code() == "system_host.command_bind_failed",
               "typed Write must not fall back to the old no-representation lease API");
    test.Check(runs == 0 && !escaped && resources.DiagnosticSnapshot().ActivePayloadLeases == 0,
               "rejected public bindings must not run or mint a payload lease");
    // Positive typed Scheduler/Task coverage lives in the installed SDK fixture;
    // this internal Host has no public Grant registry and must remain rejected.
}

struct LayeredResourceBridge final {
    tye::world_test::CAbiResourceBridgeProbe World;
    std::unique_ptr<tye::abi::CAbiCppObjectHostBridge> Sdk;
};

LayeredResourceBridge MakeLayeredResourceBridge(
    tye::abi::ResourceHostApi resources,
    std::uint32_t ownerIndex) {
    auto world = tye::world_test::MakeCAbiResourceBridgeProbe(
        tye::ModuleGenerationOwner{
            tye::ModuleHandle{ownerIndex, 1}, 1},
        tye::WorldHandle{ownerIndex, 1},
        resources);
    if (world.Lifetime == nullptr || world.Host == nullptr) {
        throw std::runtime_error(
            "Could not construct the layered C ABI Resource bridge fixture.");
    }
    auto sdk =
        std::make_unique<tye::abi::CAbiCppObjectHostBridge>(*world.Host);
    return LayeredResourceBridge{std::move(world), std::move(sdk)};
}

tye::abi::ResourceLeaseRequest MakeBridgeLeaseRequest(
    tye::Handle<Mesh> handle,
    std::uint64_t revision,
    std::uint64_t commandHost) {
    return tye::abi::ResourceLeaseRequest{
        .StructSize = static_cast<std::uint32_t>(
            sizeof(tye::abi::ResourceLeaseRequest)),
        .Access = tye::abi::AccessMode::Read,
        .Type = MeshStableTypeId,
        .Resource = tye::abi::ToResourceIdentity(handle),
        .ExpectedPayloadRevision = revision,
        .PayloadSize = static_cast<std::uint32_t>(sizeof(Mesh)),
        .PayloadAlignment = static_cast<std::uint32_t>(alignof(Mesh)),
        .Execution = tye::abi::ExecutionContextIdentity{
            .CommandHost = commandHost,
            .CommandSlot = 1,
            .CommandGeneration = 1,
        },
    };
}

tye::abi::ResourceAccessBindingView DeclareBridgeBinding(
    LayeredResourceBridge& bridge,
    const tye::abi::ResourceLeaseRequest& request) {
    tye::abi::ResourceAccessBindingView binding{
        .StructSize = static_cast<std::uint32_t>(
            sizeof(tye::abi::ResourceAccessBindingView))};
    tye::abi::ModuleError error{};
    if (bridge.Sdk->Context().Resources.Leases.Declare(
            bridge.Sdk->Context().Resources.Leases.Context,
            &request,
            &binding,
            &error) == 0) {
        throw std::runtime_error(
            std::string("Could not declare a layered Resource binding: ") +
            error.Code);
    }
    return binding;
}

void CheckBareBorrowRejected(TestContext& test, LayeredResourceBridge& bridge,
    tye::abi::ResourceLeaseToken binding, tye::abi::ResourceLeaseRequest request) {
    request.Execution.ExecutionSet = 9202; request.Execution.Epoch = 1;
    auto& leases = bridge.Sdk->Context().Resources.Leases;
    tye::abi::ResourcePayloadView payload{};
    payload.StructSize = sizeof(payload); payload.PayloadRevision = 789;
    const auto before = payload;
    tye::abi::ModuleError error{};
    test.Check(!leases.Borrow(leases.Context, binding, &request, &payload, &error) &&
        std::string(error.Code) == "resource.representation_required" &&
        std::memcmp(&before, &payload, sizeof(payload)) == 0,
        "SDK raw Borrow must refuse without changing the output");
    auto& api = bridge.World.Host->Resources;
    TyeAbiResourceRequest raw{};
    raw.StructSize = sizeof(raw);
    TyeAbiResourceView view{}; view.StructSize = sizeof(view); view.PayloadRevision = 456;
    const auto saved = view;
    TyeAbiModuleError cError{};
    test.Check(!api.Borrow(api.Context, {}, &raw, &view, &cError) &&
        std::string(cError.Code) == "resource.representation_required" &&
        std::memcmp(&saved, &view, sizeof(view)) == 0,
        "direct C raw Borrow must refuse without changing the output");
}

void TestLayeredCAbiResourceMintOwnership(
    TestContext& test,
    tye::ResourceManager& resources) {
    auto handle = resources.LoadManaged<Mesh>("Lease/direct.fbx#Body");
    const auto revision =
        handle ? resources.GetRevision(handle.Value())
               : tye::Result<tye::Revision>::Failure(
                     "test.resource_not_loaded",
                     "The layered C ABI Resource fixture did not load.");
    test.Check(
        handle && revision,
        "the layered C ABI Resource fixture should resolve its payload");
    if (!handle || !revision) return;

    ResourceLeaseApiBridge source{&resources};
    const auto sourceApi = MakeResourceLeaseApi(source);

    {
        auto bridge = MakeLayeredResourceBridge(sourceApi, 91);
        const auto request =
            MakeBridgeLeaseRequest(handle.Value(), revision.Value(), 9101);
        const auto first = DeclareBridgeBinding(bridge, request);
        const auto second = DeclareBridgeBinding(bridge, request);
        auto& leases = bridge.Sdk->Context().Resources.Leases;
        tye::abi::ModuleError error{};
        const auto released = leases.Release(
            leases.Context, first.Token, &error);
        const auto duplicate = leases.Release(
            leases.Context, first.Token, &error);
        bridge.Sdk->DetachForRetirement();
        test.Check(
            released != 0 && duplicate == 0 &&
                !bridge.Sdk->CanReap() &&
                tye::world_test::CAbiResourceBridgeMintCount(
                    bridge.World.Lifetime) == 1,
            "double/stale release must not consume another layered Resource mint");

        tye::world_test::BeginCAbiResourceBridgeRetirement(
            bridge.World.Lifetime);
        std::weak_ptr<void> retained = bridge.World.Lifetime;
        bridge.World.Lifetime.reset();
        auto retirementOwner = retained.lock();
        test.Check(
            retirementOwner != nullptr,
            "an unreleased Resource mint must retain the retiring C ABI Host bridge");
        if (retirementOwner != nullptr) {
            test.Check(
                leases.Release(leases.Context, second.Token, &error) != 0 &&
                    bridge.Sdk->CanReap(),
                "the last exact Resource release should make the SDK bridge reapable");
            retirementOwner.reset();
            test.Check(
                retained.expired(),
                "the World Resource bridge should release its retirement hold after the last exact mint");
        } else {
            auto lower = resources.PayloadLeaseHostApi();
            static_cast<void>(lower.Release(
                lower.Context, second.Token, &error));
        }
    }

    {
        auto first = MakeLayeredResourceBridge(sourceApi, 92);
        auto second = MakeLayeredResourceBridge(sourceApi, 93);
        auto firstRequest = MakeBridgeLeaseRequest(handle.Value(), revision.Value(), 9201);
        auto secondRequest = MakeBridgeLeaseRequest(handle.Value(), revision.Value(), 9301);
        auto a = DeclareBridgeBinding(first, firstRequest);
        auto b = DeclareBridgeBinding(second, secondRequest);
        CheckBareBorrowRejected(test, first, a.Token, firstRequest);
        CheckBareBorrowRejected(test, second, b.Token, secondRequest);
        auto& firstLeases = first.Sdk->Context().Resources.Leases;
        auto& secondLeases = second.Sdk->Context().Resources.Leases;
        tye::abi::ModuleError error{};
        test.Check(!secondLeases.Release(secondLeases.Context, a.Token, &error) &&
            tye::world_test::CAbiResourceBridgeMintCount(first.World.Lifetime) == 1 &&
            tye::world_test::CAbiResourceBridgeMintCount(second.World.Lifetime) == 1 &&
            resources.DiagnosticSnapshot().ActivePayloadLeases == 0,
            "refused raw borrowing and foreign binding release must not debit either mint ledger");
        auto execution = firstRequest.Execution;
        execution.ExecutionSet = 9202; execution.Epoch = 1;
        firstLeases.EndExecution(firstLeases.Context, &execution);
        test.Check(tye::world_test::CAbiResourceBridgeMintCount(first.World.Lifetime) == 1 &&
            tye::world_test::CAbiResourceBridgeMintCount(second.World.Lifetime) == 1,
            "EndExecution after refused raw borrowing must preserve bindings and other bridge scopes");
        test.Check(firstLeases.Release(firstLeases.Context, a.Token, &error) &&
            secondLeases.Release(secondLeases.Context, b.Token, &error),
            "each declared binding must still release through its original bridge");
        first.Sdk->DetachForRetirement(); second.Sdk->DetachForRetirement();
        test.Check(first.Sdk->CanReap() && second.Sdk->CanReap(),
            "refused raw borrowing must not retain an SDK bridge");
    }

    for (std::uint64_t iteration = 0; iteration < 32; ++iteration) {
        auto bridge = MakeLayeredResourceBridge(sourceApi, static_cast<std::uint32_t>(100 + iteration));
        auto request = MakeBridgeLeaseRequest(handle.Value(), revision.Value(), 10001 + iteration);
        auto binding = DeclareBridgeBinding(bridge, request);
        CheckBareBorrowRejected(test, bridge, binding.Token, request);
        auto execution = request.Execution;
        execution.ExecutionSet = 11000 + iteration; execution.Epoch = iteration + 1;
        auto& leases = bridge.Sdk->Context().Resources.Leases;
        std::thread releaser([&]() {
            tye::abi::ModuleError error{};
            static_cast<void>(leases.Release(leases.Context, binding.Token, &error));
        });
        std::thread ender([&]() { leases.EndExecution(leases.Context, &execution); });
        releaser.join(); ender.join();
        bridge.Sdk->DetachForRetirement();
        tye::world_test::BeginCAbiResourceBridgeRetirement(bridge.World.Lifetime);
        std::weak_ptr<void> retained = bridge.World.Lifetime;
        bridge.World.Lifetime.reset();
        test.Check(bridge.Sdk->CanReap() && retained.expired() &&
            resources.DiagnosticSnapshot().ActivePayloadLeases == 0,
            "binding Release/EndExecution after refused borrowing must retire both bridges without extra mint");
    }
}

struct ObservedResourceRequestApi {
    tye::abi::ResourceHostApi Source;
    unsigned Revisions = 0, Declarations = 0;
    tye::abi::ResourceHostApi Api() {
        auto api = Source;
        api.Context = this;
        api.GetRevision = [](void* p, tye::TypeId type, tye::abi::ResourceIdentity resource,
            std::uint64_t* revision, tye::abi::ModuleError* error) noexcept {
            auto& self = *static_cast<ObservedResourceRequestApi*>(p); ++self.Revisions;
            return self.Source.GetRevision(self.Source.Context, type, resource, revision, error);
        };
        api.Leases.Context = this;
        api.Leases.Declare = [](void* p, const tye::abi::ResourceLeaseRequest* request,
            tye::abi::ResourceAccessBindingView* out, tye::abi::ModuleError* error) noexcept {
            auto& self = *static_cast<ObservedResourceRequestApi*>(p); ++self.Declarations;
            return self.Source.Leases.Declare(self.Source.Leases.Context, request, out, error);
        };
        api.Leases.Borrow = [](void* p, tye::abi::ResourceLeaseToken token,
            const tye::abi::ResourceLeaseRequest* request, tye::abi::ResourcePayloadView* out,
            tye::abi::ModuleError* error) noexcept {
            auto& self = *static_cast<ObservedResourceRequestApi*>(p);
            return self.Source.Leases.Borrow(self.Source.Leases.Context, token, request, out, error);
        };
        api.Leases.Release = [](void* p, tye::abi::ResourceLeaseToken token, tye::abi::ModuleError* error) noexcept {
            auto& self = *static_cast<ObservedResourceRequestApi*>(p);
            return self.Source.Leases.Release(self.Source.Leases.Context, token, error);
        };
        api.Leases.Query = [](void* p, tye::abi::ResourceLeaseToken token,
            tye::abi::ResourcePayloadView* out, tye::abi::ModuleError* error) noexcept {
            auto& self = *static_cast<ObservedResourceRequestApi*>(p);
            return self.Source.Leases.Query(self.Source.Leases.Context, token, out, error);
        };
        api.Leases.EndExecution = [](void* p, const tye::abi::ExecutionContextIdentity* execution) noexcept {
            auto& self = *static_cast<ObservedResourceRequestApi*>(p);
            self.Source.Leases.EndExecution(self.Source.Leases.Context, execution);
        };
        return api;
    }
};

void TestResourceRequestHeader(TestContext& test, bool sdk, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    ScopedDirectory directory(UniqueTestRoot());
    WriteText(directory.Path / "Assets/Lease/header.fbx", "5\n");
    auto made = tye::BudgetLedger::Create(tye::BudgetLedgerConfig::Defaults());
    test.Check(bool(made), "request header ledger"); if (!made) return;
    tye::EventLog events;
    {
        tye::ResourceManager resources(events, MakeConfig(directory, importer, primary, secondary),
            made.Value().get(), tye::test::LocalResourceCodecs());
        auto handle = resources.LoadManaged<Mesh>("Lease/header.fbx#Body");
        test.Check(bool(handle), "request header real source"); if (!handle) return;
        ResourceLeaseApiBridge source{&resources};
        ObservedResourceRequestApi observed{MakeResourceLeaseApi(source)};
        auto bridge = MakeLayeredResourceBridge(observed.Api(), 811);
        const auto revision = resources.GetRevision(handle.Value()).Value();
        const auto native = MakeBridgeLeaseRequest(handle.Value(), revision, 8111);
        TyeAbiResourceRequest wire{}; wire.StructSize = sizeof(wire);
        wire.Access = TYE_ABI_ACCESS_READ; wire.Type = MeshStableTypeId;
        wire.Resource = {handle.Value().Index, handle.Value().Generation};
        wire.ExpectedPayloadRevision = revision; wire.PayloadSize = sizeof(Mesh); wire.PayloadAlignment = alignof(Mesh);
        wire.Execution.CommandHost = 8111; wire.Execution.CommandSlot = 1; wire.Execution.CommandGeneration = 1;
        const auto noMints = [&] {
            return !resources.DiagnosticSnapshot().ActivePayloadBindings &&
                !resources.DiagnosticSnapshot().ActivePayloadLeases &&
                !tye::world_test::CAbiResourceBridgeMintCount(bridge.World.Lifetime);
        };
        const auto reject = [&](const void* input, bool query = false) {
            const auto revisions = observed.Revisions, declarations = observed.Declarations;
            bool accepted = false, empty = false; std::string code;
            if (sdk) {
                auto& api = bridge.Sdk->Context().Resources.Leases;
                tye::abi::ResourceAccessBindingView out{.StructSize = sizeof(out), .Token = {991, 992}};
                tye::abi::ModuleError error{};
                accepted = api.Declare(api.Context, static_cast<const tye::abi::ResourceLeaseRequest*>(input), &out, &error) != 0;
                code = error.Code; empty = !out.StructSize && !out.Token.Id && !out.Token.Generation && !out.LayoutContext;
                if (accepted) test.Check(api.Release(api.Context, out.Token, &error) != 0, "reclaim the original regression mint");
            } else {
                const auto& api = bridge.World.Host->Resources;
                TyeAbiOpaqueHandle out{991, 992, 993}; TyeAbiModuleError error{};
                accepted = api.Declare(api.Context, static_cast<const TyeAbiResourceRequest*>(input), &out, &error) != 0;
                code = error.Code; empty = !out.Index && !out.Generation && !out.Provider;
                if (accepted && !query) test.Check(api.ReleaseBorrow(api.Context, out, &error) != 0,
                    "reclaim the original C regression mint");
            }
            const bool refused = !accepted && empty && code == "resource.lease_request_invalid" &&
                observed.Revisions == revisions && observed.Declarations == declarations && noMints();
            test.Check(refused, "request header must reject before conversion/provider/mint and preserve the live source");
            return refused;
        };
        bool boundedRejected = true;
        const auto size = static_cast<std::uint32_t>(sdk ? sizeof(native) : sizeof(wire));
        for (const auto declared : {0u, 4u, 8u, 16u, size - 1}) {
            auto n = native; n.StructSize = declared;
            auto c = wire; c.StructSize = declared;
            boundedRejected &= reject(sdk ? static_cast<const void*>(&n) : static_cast<const void*>(&c));
            if (!sdk) { c.ExpectedPayloadRevision = 0; boundedRejected &= reject(&c, true); }
        }
        for (unsigned field = 0; field != (sdk ? 3u : 5u); ++field) {
            auto n = native; auto c = wire;
            if (field == 0) { n.Reserved0 = 1; c.Reserved0 = 1; }
            if (field == 1) { n.Reserved1 = 1; c.Reserved1 = 1; }
            if (field == 2) { n.Access = static_cast<tye::abi::AccessMode>(255); c.Access = 255; }
            if (field >= 3) c.Reserved[field - 3] = 1;
            boundedRejected &= reject(sdk ? static_cast<const void*>(&n) : static_cast<const void*>(&c));
            if (!sdk) { c.ExpectedPayloadRevision = 0; boundedRejected &= reject(&c, true); }
        }
#if defined(__unix__) || defined(__APPLE__)
        // The bounded negative cases clean up even on the old implementation.
        // Only after they refuse correctly do we expose an actual short buffer.
        if (boundedRejected) {
            const auto page = ::sysconf(_SC_PAGESIZE); test.Check(page > 0, "request header page size");
            struct Mapping {
                void* Address; std::size_t Size;
                ~Mapping() { if (Address != MAP_FAILED) ::munmap(Address, Size); }
            } mapping{::mmap(nullptr, 2 * static_cast<std::size_t>(page), PROT_READ | PROT_WRITE,
                MAP_PRIVATE | MAP_ANON, -1, 0), 2 * static_cast<std::size_t>(page)};
            test.Check(mapping.Address != MAP_FAILED, "request header guard mapping");
            if (mapping.Address != MAP_FAILED) {
                auto* end = static_cast<std::byte*>(mapping.Address) + page;
                test.Check(::mprotect(end, page, PROT_NONE) == 0, "request header guard protection");
                for (const auto declared : {0u, 4u, 8u, 16u, 32u, size - 1}) {
                    const auto accessible = std::max(8u, (declared + 7u) & ~7u);
                    auto* prefix = end - accessible;
                    std::memset(prefix, 0, accessible); std::memcpy(prefix, &declared, sizeof(declared));
                    reject(prefix);
                }
            }
        }
#endif
        const auto valid = [&](const void* input) {
            if (sdk) {
                auto& api = bridge.Sdk->Context().Resources.Leases;
                tye::abi::ResourceAccessBindingView out{.StructSize = sizeof(out)}; tye::abi::ModuleError error{};
                const bool accepted = api.Declare(api.Context, static_cast<const tye::abi::ResourceLeaseRequest*>(input), &out, &error) != 0;
                test.Check(accepted, "complete SDK request remains usable");
                if (accepted) test.Check(api.Release(api.Context, out.Token, &error) != 0, "complete SDK request exact release");
            } else {
                const auto& api = bridge.World.Host->Resources;
                TyeAbiOpaqueHandle out{}; TyeAbiModuleError error{};
                const bool accepted = api.Declare(api.Context, static_cast<const TyeAbiResourceRequest*>(input), &out, &error) != 0;
                test.Check(accepted, "complete C request remains usable");
                if (accepted) test.Check(api.ReleaseBorrow(api.Context, out, &error) != 0, "complete C request exact release");
            }
        };
        valid(sdk ? static_cast<const void*>(&native) : static_cast<const void*>(&wire));
        if (sdk) {
            struct Extended { tye::abi::ResourceLeaseRequest Request; std::byte Tail[8]{}; } extended{native};
            extended.Request.StructSize = sizeof(extended); valid(&extended.Request);
        } else {
            struct Extended { TyeAbiResourceRequest Request; std::byte Tail[8]{}; } extended{wire};
            extended.Request.StructSize = sizeof(extended); valid(&extended.Request);
            auto query = wire; query.ExpectedPayloadRevision = 0;
            TyeAbiOpaqueHandle out{}; TyeAbiModuleError error{};
            test.Check(bridge.World.Host->Resources.Declare(bridge.World.Host->Resources.Context, &query, &out, &error) &&
                !out.Index && out.Provider == revision, "original zero-revision metadata query remains usable");
        }
        test.Check(noMints(), "header validation leaves no original binding or borrow");
        bridge.Sdk->DetachForRetirement();
        tye::world_test::BeginCAbiResourceBridgeRetirement(bridge.World.Lifetime);
        test.Check(bridge.Sdk->CanReap(), "header SDK bridge retirement");
        bridge.Sdk.reset(); bridge.World.Lifetime.reset();
        test.Check(resources.Release(handle.Value()).IsSuccess(), "header source exact release");
    }
    test.Check(!made.Value()->Snapshot().Global.ChargedBytes && !made.Value()->Snapshot().Global.ReservedBytes,
        "header source final refund");
}

void TestLayeredResourceTokenWidth(TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    ScopedDirectory directory(UniqueTestRoot());
    WriteText(directory.Path / "Assets/Lease/direct.fbx", "5\n");
    auto made = tye::BudgetLedger::Create(tye::BudgetLedgerConfig::Defaults());
    test.Check(bool(made), "layered token width ledger");
    if (!made) return;
    tye::EventLog events;
    const auto config = MakeConfig(directory, importer, primary, secondary);
    const auto maximum = std::numeric_limits<std::uint64_t>::max();
    // This dedicated process consumes the last two original providers too.
    test.Check(tye::resource_manager_test::SeedNextPayloadLeaseProviderIdentityForTesting(maximum - 1),
        "forward original layered provider owner");
    for (const auto start : {std::uint64_t{UINT32_MAX}, maximum - 1}) {
        tye::ResourceManager resources(events, config, made.Value().get(), tye::test::LocalResourceCodecs());
        auto handle = resources.LoadManaged<Mesh>("Lease/direct.fbx#Body");
        test.Check(bool(handle), "layered token width source");
        if (!handle) continue;
        ResourceLeaseApiBridge source{&resources};
        auto bridge = MakeLayeredResourceBridge(MakeResourceLeaseApi(source), 801);
        const auto request = MakeBridgeLeaseRequest(handle.Value(), resources.GetRevision(handle.Value()).Value(), 8001);
        const auto low = DeclareBridgeBinding(bridge, request);
        test.Check(tye::resource_manager_test::SeedNextPayloadTokenIdentityForTesting(resources, start),
            "forward original layered token owner");
        auto& api = bridge.Sdk->Context().Resources.Leases;
        std::array<std::uint64_t, 3> issued{};
        const unsigned count = start == maximum - 1 ? 2 : 3;
        bool exact = true;
        for (unsigned i = 0; i < count; ++i) {
            issued[i] = start + i;
            tye::abi::ResourceAccessBindingView binding{.StructSize = sizeof(binding)};
            tye::abi::ModuleError error{};
            const bool accepted = api.Declare(api.Context, &request, &binding, &error) != 0;
            const bool matches = accepted && binding.Token.Id == issued[i] &&
                binding.Token.Generation == low.Token.Generation;
            if (!matches)
                std::cerr << "layered token expected=" << issued[i] << " accepted=" << accepted
                          << " returned=" << binding.Token.Id << " code=" << error.Code << '\n';
            exact &= matches;
            if (matches) {
                const bool released = api.Release(api.Context, binding.Token, &error) != 0;
                const bool repeated = api.Release(api.Context, binding.Token, &error) != 0;
                exact &= released && !repeated &&
                    tye::world_test::CAbiResourceBridgeMintCount(bridge.World.Lifetime) == 1;
            }
        }
        tye::abi::ModuleError error{};
        if (start == maximum - 1) {
            tye::abi::ResourceAccessBindingView refused{.StructSize = sizeof(refused)};
            test.Check(!api.Declare(api.Context, &request, &refused, &error) &&
                std::string_view(error.Code) == "resource.lease_token_exhausted",
                "original exhaustion still rejects before either bridge records a mint");
        }
        exact &= api.Release(api.Context, low.Token, &error) != 0;
        if (exact) {
            bridge.Sdk->DetachForRetirement();
            tye::world_test::BeginCAbiResourceBridgeRetirement(bridge.World.Lifetime);
            std::weak_ptr<void> weak = bridge.World.Lifetime;
            bridge.World.Lifetime.reset();
            test.Check(bridge.Sdk->CanReap() && weak.expired(),
                "full-width exact releases retire both real bridges");
        } else {
            // Before the repair, truncated mints cannot be named through the
            // bridge. Drop the still-active wrappers, then let the original
            // native owner clean the actual identities for a bounded failure.
            bridge.Sdk.reset(); bridge.World.Lifetime.reset();
            auto native = resources.PayloadLeaseHostApi();
            for (unsigned i = 0; i < count; ++i)
                static_cast<void>(native.Release(native.Context, {issued[i], low.Token.Generation}, &error));
            static_cast<void>(native.Release(native.Context, low.Token, &error));
        }
        test.Check(exact, "Resource bridges must preserve every original 64-bit token without aliasing the low token");
        test.Check(resources.DiagnosticSnapshot().ActivePayloadBindings == 0 &&
            resources.DiagnosticSnapshot().ActivePayloadLeases == 0, "layered token width cleanup");
        test.Check(resources.Release(handle.Value()).IsSuccess(), "layered token width handle release");
    }
    test.Check(made.Value()->Snapshot().Global.ChargedBytes == 0 &&
        made.Value()->Snapshot().Global.ReservedBytes == 0, "layered token width final refund");
}

void TestCommandResourceAccess(
    TestContext& test,
    tye::ResourceManager& resources,
    const ScopedDirectory& directory) {
    WriteText(directory.Path / "Assets/Scheduling/access.fbx", "3\n");
    auto loaded = resources.LoadManaged<Mesh>(
        "Scheduling/access.fbx#Body");
    test.Check(
        loaded.IsSuccess(),
        "the scheduler access probe should load a managed Mesh");
    if (!loaded) {
        return;
    }
    const auto capturedLayout = resources.CaptureLayout(loaded.Value());
    const auto capturedLayoutRevision = capturedLayout
                                            ? tye::MakeResourceLayoutRevision(
                                                  capturedLayout.Value())
                                            : 0;
    test.Check(
        capturedLayout && capturedLayout.Value().StableType != 0 &&
            capturedLayout.Value().SchemaLayoutHash != 0 &&
            capturedLayout.Value().InterfaceLayoutHash != 0 &&
            capturedLayoutRevision != 0,
        "the scheduler Resource fixture should expose real layout identity");

    tye::EventLog events;
    tye::WorldManager worlds(events);
    tye::Executor executor;
    tye::Scheduler scheduler(
        executor,
        events,
        tye::SchedulerConfig{tye::AmbiguousAccessPolicy::Reject});
    auto schedulerRoot = scheduler.RegisterRootSystemHost(
        worlds.GetStaticSystemHost());
    auto schedulerScopes = scheduler.RegisterScopeProvider(
        worlds.ScopeProvider());
    auto schedulerTopology = worlds.BindSchedulerTopology(
        scheduler.TopologyCallbacks());
    auto schedulerBoundary = scheduler.SetEpochBoundaryHandler(
        tye::SchedulerEpochBoundaryHandler{
            &worlds,
            [](void* context) noexcept {
                static_cast<void>(context);
            },
            [](void*) noexcept {},
            {},
            [](void*) noexcept { return true; },
        });
    test.Check(
        schedulerRoot && schedulerScopes && schedulerTopology &&
            schedulerBoundary,
        "the resource access runtime should connect Scheduler services");
    auto world = worlds.CreateWorld(
        "ResourceAccess",
        tye::ValidationMode::Safe,
        tye::WorldModuleMode::Manual);
    test.Check(
        world.IsSuccess(),
        "the resource access probe should create a WorldSystemHost");
    if (!world) {
        return;
    }
    auto* accessHost = worlds.GetWorldSystemHost(world.Value());
    test.Check(
        accessHost != nullptr,
        "the resource access World should own a WorldSystemHost");
    if (accessHost == nullptr) {
        return;
    }

    std::atomic<std::size_t> writeRuns{0};
    auto writes = accessHost->BeginUpdate();
    auto firstWrite = writes.Bind<ResourceAccessCommand>(
        {.Name = "Resource.Write.First"},
        &resources,
        loaded.Value(),
        true,
        &writeRuns,
        nullptr,
        nullptr);
    auto secondWrite = writes.Bind<ResourceAccessCommand>(
        {.Name = "Resource.Write.Second"},
        &resources,
        loaded.Value(),
        true,
        &writeRuns,
        nullptr,
        nullptr);
    test.Check(
        firstWrite && secondWrite && writes.Commit(),
        "two resource write commands should bind into a HostPlan");
    auto resourcePlanUnit = worlds.BuildWorldPlanUnit(world.Value());
    test.Check(
        resourcePlanUnit &&
            resourcePlanUnit.Value()->Commands().Accesses.size() == 2 &&
            resourcePlanUnit.Value()->Publication().ResourceLayouts.size() == 1,
        "resource command binding should retain one host-verified layout identity");
    if (resourcePlanUnit &&
        resourcePlanUnit.Value()->Publication().ResourceLayouts.size() == 1) {
        const auto& access = resourcePlanUnit.Value()->Commands().Accesses.front();
        const auto& layout =
            resourcePlanUnit.Value()->Publication().ResourceLayouts.front();
        const auto expectedObject =
            (static_cast<std::uint64_t>(loaded.Value().Index) << 32u) |
            static_cast<std::uint64_t>(loaded.Value().Generation);
        auto changedPublication = resourcePlanUnit.Value()->Publication();
        ++changedPublication.ResourceLayouts.front().LayoutRevision;
        const auto changedFingerprint = tye::MakePlanUnitFingerprint(
            resourcePlanUnit.Value()->Id(),
            resourcePlanUnit.Value()->Revision(),
            resourcePlanUnit.Value()->Version(),
            resourcePlanUnit.Value()->Commands(),
            resourcePlanUnit.Value()->Validation(),
            changedPublication);
        test.Check(
            access.Key.Domain == tye::ResourceCommandAccessDomain &&
                access.Key.Object == expectedObject &&
                capturedLayout &&
                access.Key.Type == capturedLayout.Value().StableType &&
                access.Layout.IsValid() &&
                access.Layout.Revision == capturedLayoutRevision &&
                layout.LayoutRevision == capturedLayoutRevision &&
                layout.Validate(
                    layout.ValidationContext,
                    layout.Owner,
                    layout.LayoutRevision) &&
                changedFingerprint != resourcePlanUnit.Value()->Fingerprint(),
            "Handle generation and schema layout revision should participate in plan metadata and fingerprinting");
    }
    const auto ambiguous = scheduler.Prepare();
    test.Check(
        !ambiguous &&
            ambiguous.GetError().Code() ==
                "scheduler.ambiguous_access_order",
        "unordered writes to one resource must be rejected in Safe mode");

    auto ordered = accessHost->BeginUpdate();
    test.Check(
        ordered.DependsOn(secondWrite.Value(), firstWrite.Value()) &&
            ordered.Commit(),
        "an explicit dependency should order conflicting resource writes");
    const auto orderedRun = scheduler.Run(1);
    test.Check(
        orderedRun && !orderedRun.Value().CoreFatal && writeRuns == 2,
        "ordered resource writes should both execute");

    std::atomic<std::size_t> readRuns{0};
    std::atomic<std::size_t> concurrent{0};
    std::atomic<std::size_t> maxConcurrent{0};
    auto reads = accessHost->BeginUpdate();
    test.Check(
        reads.Remove(firstWrite.Value()) &&
            reads.Remove(secondWrite.Value()),
        "the write probes should be removable without rebuilding the Host");
    auto firstRead = reads.Bind<ResourceAccessCommand>(
        {.Name = "Resource.Read.First"},
        &resources,
        loaded.Value(),
        false,
        &readRuns,
        &concurrent,
        &maxConcurrent);
    auto secondRead = reads.Bind<ResourceAccessCommand>(
        {.Name = "Resource.Read.Second"},
        &resources,
        loaded.Value(),
        false,
        &readRuns,
        &concurrent,
        &maxConcurrent);
    test.Check(
        firstRead && secondRead && reads.Commit(),
        "two resource read commands should bind without an ordering edge");
    const auto readRun = scheduler.Run(1);
    test.Check(
        readRun && !readRun.Value().CoreFatal && readRuns == 2,
        "read/read resource access should execute successfully");
    test.Check(
        maxConcurrent.load(std::memory_order_relaxed) >= 2,
        "read/read resource access should remain parallel");

    tye::ResourceRead<Mesh> sharedToken;
    std::atomic<std::size_t> tokenRejections{0};
    auto mismatch = accessHost->BeginUpdate();
    test.Check(
        mismatch.Remove(firstRead.Value()) &&
            mismatch.Remove(secondRead.Value()),
        "the read concurrency probes should be removable");
    auto owner = mismatch.Bind<ResourceTokenOwnerCommand>(
        {.Name = "Resource.Token.Owner"},
        &resources,
        loaded.Value(),
        &sharedToken);
    auto foreign = mismatch.Bind<ForeignResourceTokenCommand>(
        {.Name = "Resource.Token.Foreign"},
        &sharedToken,
        &tokenRejections);
    test.Check(
        owner && foreign && mismatch.Commit(),
        "the cross-command token probe should bind");
    const auto mismatchRun = scheduler.Run(1);
    test.Check(
        mismatchRun && !mismatchRun.Value().CoreFatal &&
            tokenRejections == 1,
        "a Resource token must be usable only by its owning LogicalCommand");

    tye::EventLog stableEvents;
    tye::WorldManager stableWorlds(stableEvents);
    tye::Executor stableExecutor;
    tye::Scheduler stableScheduler(
        stableExecutor,
        stableEvents,
        tye::SchedulerConfig{
            tye::AmbiguousAccessPolicy::StableSerialize});
    auto stableRoot = stableScheduler.RegisterRootSystemHost(
        stableWorlds.GetStaticSystemHost());
    auto stableScopes = stableScheduler.RegisterScopeProvider(
        stableWorlds.ScopeProvider());
    auto stableTopology = stableWorlds.BindSchedulerTopology(
        stableScheduler.TopologyCallbacks());
    auto stableBoundary = stableScheduler.SetEpochBoundaryHandler(
        tye::SchedulerEpochBoundaryHandler{
            &stableWorlds,
            [](void* context) noexcept {
                static_cast<void>(context);
            },
            [](void*) noexcept {},
            {},
            [](void*) noexcept { return true; },
        });
    test.Check(
        stableRoot && stableScopes && stableTopology && stableBoundary,
        "the stable resource runtime should connect Scheduler services");
    std::atomic<std::size_t> stableRuns{0};
    auto stableHandle = resources.LoadManaged<Mesh>(
        "Scheduling/access.fbx#Body");
    test.Check(
        static_cast<bool>(stableHandle),
        "the stable access probe should resolve its source Handle");
    auto stable = stableWorlds.GetStaticSystemHost().BeginUpdate();
    auto addressRead = stable.Bind<ResourceAddressReadCommand>(
        {.Name = "Resource.Address.Read"},
        &resources,
        &stableRuns);
    auto stableWrite = stable.Bind<ResourceAccessCommand>(
        {.Name = "Resource.Stable.Write"},
        &resources,
        stableHandle ? stableHandle.Value() : loaded.Value(),
        true,
        &stableRuns,
        nullptr,
        nullptr);
    test.Check(
        addressRead && stableWrite && stable.Commit(),
        "address and Handle resource accesses should bind together");
    const auto stableRun = stableScheduler.Run(1);
    test.Check(
        stableRun && !stableRun.Value().CoreFatal && stableRuns == 2,
        "StableSerialize should execute ambiguous resource accesses");
    test.Check(
        stableEvents.Count("scheduler.access_stably_serialized") == 1,
        "StableSerialize should emit one ambiguity diagnostic");
}

void TestPayloadIdentityExhaustion(TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    ScopedDirectory directory(UniqueTestRoot());
    WriteText(directory.Path / "Assets/identity.fbx", "5\n");
    auto made = tye::BudgetLedger::Create(tye::BudgetLedgerConfig::Defaults());
    test.Check(made.IsSuccess(), "identity ledger");
    if (!made) return;
    auto events = std::make_unique<tye::EventLog>();
    const auto config = MakeConfig(directory, importer, primary, secondary);
    const auto maximum = std::numeric_limits<std::uint64_t>::max();
    const tye::ModuleGenerationOwner owner{{91, 1}, 1};
    const auto load = [&](tye::ResourceManager& resources) {
        auto value = resources.LoadManaged<Mesh>("identity.fbx#Body");
        if (!value) throw std::runtime_error("identity source load failed");
        return value.Value();
    };
    const auto request = [&](tye::ResourceManager& resources, tye::Handle<Mesh> value) {
        tye::abi::ResourceLeaseRequest result{};
        result.StructSize = sizeof(result); result.Access = tye::abi::AccessMode::Read;
        result.Type = MeshStableTypeId; result.Resource = tye::abi::ToResourceIdentity(value);
        result.ExpectedPayloadRevision = resources.GetRevision(value).Value();
        result.PayloadSize = sizeof(Mesh); result.PayloadAlignment = alignof(Mesh);
        result.Execution.CommandHost = 7001; result.Execution.CommandSlot = result.Execution.CommandGeneration = 1;
        return result;
    };
    {
        tye::ResourceManager original(*events, config, made.Value().get(), tye::test::LocalResourceCodecs());
        const auto oldHandle = load(original);
        const auto oldApi = original.PayloadLeaseHostApi();
        auto oldRequest = request(original, oldHandle);
        tye::abi::ResourceAccessBindingView oldBinding{.StructSize = sizeof(oldBinding)};
        tye::abi::ModuleError error{};
        test.Check(oldApi.Declare(oldApi.Context, &oldRequest, &oldBinding, &error) != 0,
            "retain an actual original Host binding before global exhaustion");
        for (unsigned kind = 0; kind < 4; ++kind) {
            tye::ResourceManager resources(*events, config, made.Value().get(), tye::test::LocalResourceCodecs());
            const auto handle = load(resources);
            auto declaration = request(resources, handle);
            auto api = resources.PayloadLeaseHostApi();
            tye::abi::ResourceAccessBindingView binding{.StructSize = sizeof(binding)};
            if (kind == 1 || kind == 3) test.Check(api.Declare(api.Context, &declaration, &binding, &error) != 0, "prepare borrow boundary binding");
            test.Check(tye::resource_manager_test::SeedNextPayloadTokenIdentityForTesting(resources,
                kind == 0 ? maximum - 1 : maximum), "advance original token owner");
            if (kind == 0) {
                test.Check(api.Declare(api.Context, &declaration, &binding, &error) && binding.Token.Id == maximum - 1,
                    "payload binding must issue MAX-1");
                test.Check(api.Release(api.Context, binding.Token, &error) != 0, "release MAX-1 binding");
                binding.StructSize = sizeof(binding);
                const bool issued = api.Declare(api.Context, &declaration, &binding, &error) != 0;
                test.Check(issued && binding.Token.Id == maximum, "payload binding must issue MAX exactly once");
                if (issued) test.Check(api.Release(api.Context, binding.Token, &error) != 0, "release MAX binding");
            } else if (kind == 1) {
                declaration.Execution.ExecutionSet = 9101; declaration.Execution.Epoch = 1;
                tye::abi::ResourcePayloadView payload{.StructSize = sizeof(payload)};
                const bool issued = api.Borrow(api.Context, binding.Token, &declaration, &payload, &error) != 0;
                test.Check(issued && payload.Token.Id == maximum, "payload borrow must issue MAX exactly once");
                if (issued) test.Check(api.Release(api.Context, payload.Token, &error) != 0, "release MAX payload borrow");
                test.Check(api.Release(api.Context, binding.Token, &error) != 0, "old binding remains releasable after token exhaustion");
                declaration.Execution.ExecutionSet = declaration.Execution.Epoch = 0;
            } else if (kind == 2) {
                tye::resource_manager_test::FailNextPayloadLeaseAllocation(
                    tye::resource_manager_test::PayloadLeaseAllocationFailure::BindingToken);
                test.Check(!api.Declare(api.Context, &declaration, &binding, &error) &&
                    std::string_view(error.Code) == "resource.lease_token_allocation_failed",
                    "failure after taking MAX must preserve allocation failure and consume the identity");
                tye::resource_manager_test::FailNextPayloadLeaseAllocation(tye::resource_manager_test::PayloadLeaseAllocationFailure::None);
            } else {
                declaration.Execution.ExecutionSet = 9101; declaration.Execution.Epoch = 1;
                tye::abi::ResourcePayloadView payload{.StructSize = sizeof(payload)};
                tye::resource_manager_test::FailNextPayloadLeaseAllocation(
                    tye::resource_manager_test::PayloadLeaseAllocationFailure::LeaseToken);
                test.Check(!api.Borrow(api.Context, binding.Token, &declaration, &payload, &error) &&
                    std::string_view(error.Code) == "resource.lease_token_allocation_failed",
                    "failed borrow after taking MAX must consume the identity and return its physical admission");
                tye::resource_manager_test::FailNextPayloadLeaseAllocation(tye::resource_manager_test::PayloadLeaseAllocationFailure::None);
                test.Check(api.Release(api.Context, binding.Token, &error) != 0, "release binding after failed MAX borrow");
                declaration.Execution.ExecutionSet = declaration.Execution.Epoch = 0;
            }
            for (unsigned attempt = 0; attempt < 2; ++attempt) {
                binding.StructSize = sizeof(binding);
                test.Check(!api.Declare(api.Context, &declaration, &binding, &error) &&
                    std::string_view(error.Code) == "resource.lease_token_exhausted" &&
                    resources.DiagnosticSnapshot().ActivePayloadBindings == 0 &&
                    resources.DiagnosticSnapshot().ActivePayloadLeases == 0,
                    "exhausted payload identities stay closed without publishing tokens");
            }
            test.Check(!tye::resource_manager_test::SeedNextPayloadTokenIdentityForTesting(resources, maximum),
                "test seam must not reopen an exhausted token owner");
            test.Check(resources.Release(handle).IsSuccess(), "release boundary resource");
        }
        test.Check(tye::resource_manager_test::SeedNextPayloadLeaseProviderIdentityForTesting(maximum - 1),
            "advance original Host provider namespace");
        tye::ResourceManager near(*events, made.Value().get()), last(*events, made.Value().get());
        test.Check(near.PayloadLeaseHostApi().ProviderIdentity == maximum - 1 &&
            last.PayloadLeaseHostApi().ProviderIdentity == maximum && last.CreateResourceHostApi(owner),
            "last Host provider identities remain usable");
        tye::ResourceManager exhausted(*events, config, made.Value().get(), tye::test::LocalResourceCodecs());
        const auto exhaustedHandle = load(exhausted);
        auto exhaustedRequest = request(exhausted, exhaustedHandle);
        const auto closedApi = exhausted.PayloadLeaseHostApi();
        tye::abi::ResourceAccessBindingView newBinding{.StructSize = sizeof(newBinding)};
        const bool declared = closedApi.Declare(closedApi.Context, &exhaustedRequest, &newBinding, &error) != 0;
        const bool oldReleased = closedApi.Release(closedApi.Context, oldBinding.Token, &error) != 0;
        auto deniedHost = exhausted.CreateResourceHostApi(owner);
        auto deniedReload = exhausted.BeginReload(owner, {{91, 1}, 2});
        const std::string address = "identity.fbx#Body";
        TyeAbiResourceLoadRequestV1 scopedRequest{};
        scopedRequest.StructSize = sizeof(scopedRequest); scopedRequest.StableType = MeshStableTypeId;
        scopedRequest.Policy = TYE_ABI_RESOURCE_LOAD_INDEPENDENT;
        scopedRequest.Address = {address.data(), static_cast<std::uint32_t>(address.size())};
        auto deniedScoped = exhausted.DeclareScopedLoad(scopedRequest);
        std::cout << "old_provider=" << oldApi.ProviderIdentity << " exhausted_provider=" << closedApi.ProviderIdentity
            << " old_token_accepted=" << oldReleased << '\n';
        test.Check(!closedApi.ProviderIdentity && !declared && !oldReleased && !deniedHost && !deniedReload && !deniedScoped &&
            deniedHost.GetError().Code() == "resource.lease_provider_exhausted" &&
            deniedReload.GetError().Code() == "resource.lease_provider_exhausted" &&
            deniedScoped.GetError().Code() == "resource.lease_provider_exhausted" &&
            exhausted.DiagnosticSnapshot().ActivePayloadBindings == 0,
            "provider exhaustion must never revive an old Host token namespace");
        tye::ResourceManager stillClosed(*events, made.Value().get());
        test.Check(!stillClosed.PayloadLeaseHostApi().ProviderIdentity &&
            !tye::resource_manager_test::SeedNextPayloadLeaseProviderIdentityForTesting(maximum),
            "provider exhaustion stays at zero and cannot be reset by the seam");
        oldBinding.StructSize = sizeof(oldBinding);
        tye::abi::ResourceAccessBindingView second{.StructSize = sizeof(second)};
        test.Check(oldApi.Declare(oldApi.Context, &oldRequest, &second, &error) &&
            oldApi.Release(oldApi.Context, second.Token, &error) && oldApi.Release(oldApi.Context, oldBinding.Token, &error),
            "global exhaustion must preserve original Host admission and exact cleanup");
        if (declared && !oldReleased) static_cast<void>(closedApi.Release(closedApi.Context, newBinding.Token, &error));
        test.Check(exhausted.Release(exhaustedHandle) && original.Release(oldHandle), "release provider boundary resources");
    }
    const auto usage = made.Value()->Snapshot().Subsystems[tye::BudgetSubsystemIndex(tye::BudgetSubsystem::Resource)];
    test.Check(!usage.ChargedBytes && !usage.ReservedBytes, "identity boundary paths must refund original Resource charges");
}

void TestLoadScopeIdentityExhaustion(TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary, bool failLastAllocation = false) {
    ScopedDirectory directory(UniqueTestRoot());
    WriteText(directory.Path / "Assets/scope.fbx", "5\n");
    auto made = tye::BudgetLedger::Create(tye::BudgetLedgerConfig::Defaults());
    test.Check(made.IsSuccess(), "scope identity ledger");
    if (!made) return;
    auto events = std::make_unique<tye::EventLog>();
    const auto maximum = std::numeric_limits<std::uint64_t>::max();
    {
        auto config = MakeConfig(directory, importer, primary, secondary);
        config.Representations.push_back({MeshStableTypeId, tye::MakeTypeId("test.scope.representation"),
            tye::MakeTypeId("test.scope.recipe"), "tye.fake.primary_data", {}, 0});
        tye::ResourceManager resources(*events, std::move(config),
            made.Value().get(), tye::test::LocalResourceCodecs());
        const tye::ModuleGenerationOwner owner{{92, 1}, 1};
        auto host = resources.CreateResourceHostApi(owner);
        test.Check(host.IsSuccess(), "scope identity original Host route");
        if (!host) return;
        auto pin = std::make_shared<int>(1);
        std::weak_ptr<int> weak = pin;
        const tye::LogicalCommandId command{9201, 1, 1};
        auto original = tye::CreateResourceLoadScope(host.Value().Api, owner, command, pin);
        test.Check(original.IsSuccess(), "original scope before identity boundary");
        if (!original) return;
        TyeAbiResourceLoadRequestV1 request{};
        request.StructSize = sizeof(request); request.StableType = MeshStableTypeId;
        request.Policy = TYE_ABI_RESOURCE_LOAD_SHARED_READ_ONLY;
        request.Address = {"scope.fbx#Body", sizeof("scope.fbx#Body") - 1};
        auto old = original.Value()->Declare(request);
        test.Check(old.IsSuccess(), "original scope request");
        test.Check(tye::resource_manager_test::SeedNextResourceLoadScopeIdentityForTesting(maximum - 1),
            "advance original scope identity owner");
        auto near = tye::CreateResourceLoadScope(host.Value().Api, owner, command, pin);
        test.Check(near.IsSuccess(), "scope MAX-1 must create");
        if (near) {
            auto token = near.Value()->Declare(request);
            test.Check(token && token.Value().Provider == maximum - 1, "scope must issue MAX-1 exactly");
            if (token) test.Check(!original.Value()->Release(token.Value()) && near.Value()->Release(token.Value()),
                "foreign scope identity cannot return another acquisition");
            near.Value()->Cancel(); near.Value()->Cancel();
            near.Value().reset();
        }
        if (failLastAllocation) made.Value()->CloseOrdinaryAdmission();
        auto last = tye::CreateResourceLoadScope(host.Value().Api, owner, command, pin);
        if (failLastAllocation) made.Value()->OpenOrdinaryAdmission();
        test.Check(failLastAllocation ? !last && last.GetError().Code() == "resource.load_scope_allocation_failed" :
            last.IsSuccess(), "scope must take MAX once even when the actual allocation is refused");
        if (last) {
            auto token = last.Value()->Declare(request);
            test.Check(token && token.Value().Provider == maximum, "MAX scope must expose the real final identity");
            if (old && token) test.Check(!last.Value()->Release(old.Value()) &&
                !original.Value()->Release(token.Value()), "MAX scope must reject old/foreign acquisitions");
            last.Value()->RequestCancellation(); last.Value()->RequestCancellation();
            test.Check(!last.Value()->Declare(request) && !last.Value()->Prepare(), "MAX scope cancellation closes new preparation");
            last.Value()->Cancel(); last.Value().reset();
        }
        for (unsigned attempt = 0; attempt < 2; ++attempt) {
            const auto before = made.Value()->Snapshot().Subsystems[tye::BudgetSubsystemIndex(tye::BudgetSubsystem::Resource)];
            auto denied = tye::CreateResourceLoadScope(host.Value().Api, owner, command, pin);
            const auto after = made.Value()->Snapshot().Subsystems[tye::BudgetSubsystemIndex(tye::BudgetSubsystem::Resource)];
            test.Check(!denied && denied.GetError().Code() == "resource.load_scope_exhausted" &&
                after.ChargedBytes == before.ChargedBytes && after.ReservedBytes == before.ReservedBytes,
                "exhausted scope namespace rejects before allocation without leaking charge");
        }
        test.Check(!tye::resource_manager_test::SeedNextResourceLoadScopeIdentityForTesting(maximum) &&
            !tye::resource_manager_test::SeedNextResourceLoadScopeIdentityForTesting(1) &&
            !tye::resource_manager_test::SeedNextResourceLoadScopeIdentityForTesting(0),
            "scope test seam must never reset exhaustion or rewind identity");
        // Global exhaustion does not revoke a previously issued scope.
        auto later = original.Value()->Declare(request);
        auto prepared = original.Value()->Prepare();
        if (!prepared) std::cerr << "scope identity original Prepare: " << prepared.GetError().Code()
            << ": " << prepared.GetError().Message() << '\n';
        test.Check(later && prepared && original.Value()->Prepare(),
            "original scope must still prepare shared acquisitions after global exhaustion");
        if (old && later) {
            auto first = original.Value()->Resolve(old.Value());
            auto second = original.Value()->Resolve(later.Value());
            test.Check(first && second && first.Value().Resource.Index == second.Value().Resource.Index &&
                first.Value().Resource.Generation == second.Value().Resource.Generation,
                "original shared acquisitions retain the same prepared resource");
        }
        original.Value()->Cancel(); original.Value()->Cancel();
        test.Check(old && !original.Value()->Resolve(old.Value()) &&
            resources.DiagnosticSnapshot().ActivePayloadBindings == 0 && resources.CountActive() == 0,
            "scope final cancellation returns original acquisitions exactly");
        pin.reset();
        test.Check(!weak.expired(), "original scope retains its code pin through cancellation cleanup");
        original.Value().reset();
        test.Check(weak.expired(), "scope destruction releases the last code pin");
    }
    const auto final = made.Value()->Snapshot().Subsystems[tye::BudgetSubsystemIndex(tye::BudgetSubsystem::Resource)];
    test.Check(final.ChargedBytes == 0 && final.ReservedBytes == 0, "scope boundary cleanup returns Resource charges");
}

void TestPayloadContentAdmission(TestContext& test) {
    using Access = tye::detail::ResourcePayloadAccess;
    Access payload, other;
    std::shared_lock first(payload);
    std::shared_lock second(payload);
    std::unique_lock conflicting(payload, std::try_to_lock);
    test.Check(!conflicting.owns_lock(), "two same-thread readers exclude a writer");
    std::shared_lock replaced(other);
    replaced = std::move(second);
    std::unique_lock returnedOther(other, std::try_to_lock);
    test.Check(returnedOther.owns_lock() && !second.owns_lock(),
        "move assignment returns its previous admission exactly once");
    first.unlock();
    test.Check(!conflicting.try_lock(), "returning one reader must not release another reader");
    std::binary_semaphore transferred(0), returnPermit(0), returned(0);
    std::thread cleanup([lease = std::move(replaced), &transferred, &returnPermit, &returned]() mutable {
        transferred.release();
        returnPermit.acquire();
        lease.unlock();
        returned.release();
    });
    transferred.acquire();
    test.Check(!conflicting.try_lock(), "transferred live reader still protects content");
    returnPermit.release();
    test.Check(returned.try_acquire_for(std::chrono::seconds(2)), "valid transferred admission can return on cleanup thread");
    cleanup.join();
    test.Check(conflicting.try_lock(), "last returned reader enables writer");
    std::shared_lock denied(payload, std::try_to_lock);
    test.Check(!denied.owns_lock(), "active writer excludes a new reader");
    conflicting.unlock();

    std::shared_lock held(payload);
    std::binary_semaphore entering(0), acquired(0);
    std::thread waiter([&] {
        entering.release();
        std::unique_lock write(payload);
        acquired.release();
    });
    entering.acquire();
    // Waiting writers cannot prevent an existing reader from taking another
    // synchronous read. No sleep or assumed scheduling order is needed.
    std::shared_lock nested(payload);
    held.unlock();
    nested.unlock();
    test.Check(acquired.try_acquire_for(std::chrono::seconds(2)), "writer wakes after all readers return and no new reader arrives");
    waiter.join();
    std::shared_lock recovered(payload, std::try_to_lock);
    test.Check(recovered.owns_lock(), "writer return makes the same payload readable again");
}

}  // namespace

void ObservePayloadRefund(const tye::BudgetLedger* ledger, std::uint64_t id, tye::BudgetReservationState) noexcept {
    if (ledger == PayloadStorageLedger && id == PayloadStorageReservation) {
        ++PayloadRefunds; PayloadRefundAfterFree = PayloadStorageFreed;
    }
}
void ArmPayloadStorageFailure() noexcept { PayloadRejectAfter = PayloadFailureIndex; }
void TestPayloadStorageBudget(TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    unsigned observations = 0, early = 0, weakDelays = 0, ownerAtFree = 0, allocationFailures = 0;
    for (bool replacement : {false, true}) for (bool weak : {false, true}) {
        ScopedDirectory directory(UniqueTestRoot());
        WriteText(directory.Path / "Assets/Models/storage.fbx", "4\n");
        auto made = tye::BudgetLedger::Create(tye::BudgetLedgerConfig::Defaults());
        test.Check(bool(made), "payload storage ledger"); if (!made) return;
        std::shared_ptr<tye::BudgetLedger> ledger = std::move(made).Value();
        tye::EventLog events;
        auto resources = std::make_unique<tye::ResourceManager>(events, ledger.get());
        auto registered = tye::test::RegisterLocalResourceCodecs(*resources);
        test.Check(bool(registered), "payload storage original local codecs"); if (!registered) return;
        auto configured = resources->Configure(MakeConfig(directory, importer, primary, secondary));
        test.Check(bool(configured), "payload storage original configure"); if (!configured) return;
        PayloadAllocations.fill({}); PayloadTraceOverflow = false; TracePayloadStorage = true;
        auto loaded = resources->LoadManaged<Mesh>("Models/storage.fbx#Body");
        TracePayloadStorage = false;
        test.Check(bool(loaded), "payload storage original managed load"); if (!loaded) return;
        if (replacement) {
            WriteText(directory.Path / "Assets/Models/storage.fbx", "5\n");
            for (std::ptrdiff_t index : {0, 1}) {
                PayloadFailureIndex = index; PayloadAllocationFailures = 0;
                tye::resource_manager_test::SetReplacementVersionHook(&ArmPayloadStorageFailure);
                auto rejected = resources->PrepareResourceUpdates();
                PayloadRejectAfter = -1;
                tye::resource_manager_test::SetReplacementVersionHook(nullptr);
                allocationFailures += PayloadAllocationFailures;
                test.Check(PayloadAllocationFailures == 1 && (!rejected || !rejected.Value().Prepared) &&
                    resources->GetRevision(loaded.Value()).Value() == 1 && resources->PendingResourceUpdateCount() == 0,
                    "payload allocation failure must preserve the original version with no partial publication");
                auto original = resources->Read(loaded.Value());
                test.Check(original && original.Value()->Vertices.size() == 4,
                    "payload allocation failure must retain original data and allow subsequent retry");
            }
            PayloadAllocations.fill({}); PayloadTraceOverflow = false; TracePayloadStorage = true;
            auto prepared = resources->PrepareResourceUpdates();
            TracePayloadStorage = false;
            test.Check(prepared && prepared.Value().Prepared == 1, "payload storage original replacement prepare");
            if (!prepared) return;
            auto published = resources->TryCommitResourceUpdatesAtEpochBoundary();
            test.Check(published.CommittedSources == 1, "payload storage original replacement publication");
            resources->RetireCommittedResourceUpdates();
        }
        test.Check(!PayloadTraceOverflow, "payload storage bounded allocation trace");
        auto storage = tye::resource_manager_test::PayloadStorageAccess::Capture(*resources,
            {loaded.Value().Index, loaded.Value().Generation});
        test.Check(storage.Storage && storage.Reservation && !storage.Owner.expired() && !storage.ValueOwner.expired(),
            "payload storage original object/reservation/value owner");
        const auto address = reinterpret_cast<std::uintptr_t>(storage.Storage);
        const void* allocation = nullptr;
        for (const auto& entry : PayloadAllocations) {
            const auto start = reinterpret_cast<std::uintptr_t>(entry.Address);
            if (entry.Address && address >= start && address-start < entry.Bytes) {
                test.Check(!allocation, "payload storage nonoverlapping allocation"); allocation = entry.Address;
            }
        }
        test.Check(allocation, "payload storage actual original allocation");
        if (!allocation || !storage.Reservation) return;
        PayloadValueOwner = storage.ValueOwner; storage.ValueOwner.reset();
        if (!weak) storage.Owner.reset();
        WatchedPayloadStorage = allocation; PayloadStorageLedger = ledger.get(); PayloadStorageReservation = storage.Reservation;
        PayloadStorageFreed = false; PayloadRefundAfterFree = false; PayloadOwnerAtFree = false; PayloadRefunds = 0;
        tye::budget_ledger_test::SetRetirementHook(&ObservePayloadRefund);
        test.Check(bool(resources->Release(loaded.Value())), "payload storage original release");
        resources.reset();
        tye::budget_ledger_test::SetRetirementHook(nullptr);
        test.Check(PayloadRefunds == 1 && storage.Owner.expired(), "payload storage exact original reservation retirement");
        ++observations; early += !PayloadRefundAfterFree; weakDelays += !PayloadStorageFreed;
        storage.Owner.reset();
        test.Check(PayloadStorageFreed && !WatchedPayloadStorage, "payload storage actual final allocation free");
        ownerAtFree += PayloadOwnerAtFree;
        test.Check(PayloadValueOwner.expired(), "payload storage original value owner final release");
        PayloadValueOwner.reset(); PayloadStorageLedger = nullptr; PayloadStorageReservation = 0;
        test.Check(!ledger->Snapshot().Global.ChargedBytes && !ledger->Snapshot().Global.ReservedBytes,
            "payload storage final original budget zero");
    }
    std::cout << "resource_payload_storage observations=" << observations << " early_refunds=" << early
        << " weak_delays=" << weakDelays << " owner_at_free=" << ownerAtFree << "/4 failures=" << allocationFailures << '\n';
    test.Check(observations == 4 && !early && !weakDelays && ownerAtFree == 4 && allocationFailures == 4,
        "payload storage refunded/delayed or lost original value owner before actual free");
}

struct CodecStorageObservation {
    bool Candidate = false;
    const void* State = nullptr;
    const void* Codec = nullptr;
    std::uint64_t Reservation = 0;
    std::weak_ptr<const void> StateOwner, CodecOwner;
};
static thread_local CodecStorageObservation PreparedCodecStorage;
void ObserveCodecStorage(bool candidate, const void* state, const void* codec, std::uint64_t reservation,
    std::weak_ptr<const void> stateOwner, std::weak_ptr<const void> codecOwner) noexcept {
    PreparedCodecStorage = {candidate, state, codec, reservation, std::move(stateOwner), std::move(codecOwner)};
}
void TestCodecStorageBudget(TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    unsigned observations = 0, early = 0, weakDelays = 0, failures = 0;
    const tye::ModuleGenerationOwner previous{{87,1},1}, candidate{{87,1},2};
    const std::string moduleId(200,'m');
    const auto data = tye::test::LocalResourceCodecs()[0].Data;
    tye::resource_author::CatalogCodec author(*data, tye::RuntimeTypeRequestOf<Mesh>(), data->Schema().Name);
    TyeAbiResourceCodecRegistrationV1 registration{};
    registration.StructSize = sizeof(registration);
    registration.CodecId = tye::MakeTypeId("test.metadata.codec");
    registration.Representation = tye::MakeTypeId("test.metadata.representation");
    registration.Recipe = tye::MakeTypeId("test.metadata.recipe");
    registration.NativeType = tye::resource_detail::NativeTypeToken<Mesh>();
    registration.Codec = author.Api();
    auto gate = std::make_shared<int>(31);
    auto admission = std::make_shared<int>(32);
    auto ticket = [&](tye::ModuleGenerationOwner owner) {
        return tye::ResourceCodeOwnerTicket{gate, owner,
            [](const std::shared_ptr<void>& original, tye::ModuleGenerationOwner, tye::ResourceCodeUse,
                const std::weak_ptr<void>&) -> tye::Result<std::shared_ptr<const void>> {
                return tye::Result<std::shared_ptr<const void>>::Success(original);
            }, admission};
    };
    for (bool copy : {false,true}) for (bool dispatch : {false,true}) for (bool weak : {false,true}) {
        ScopedDirectory directory(UniqueTestRoot());
        auto made = tye::BudgetLedger::Create(tye::BudgetLedgerConfig::Defaults());
        test.Check(bool(made), "codec storage ledger"); if (!made) return;
        std::shared_ptr<tye::BudgetLedger> ledger = std::move(made).Value();
        tye::EventLog events;
        auto resources = std::make_unique<tye::ResourceManager>(events, ledger.get());
        PreparedCodecStorage = {};
        if (!copy) tye::resource_manager_test::SetCodecStoragePreparedHook(&ObserveCodecStorage);
        PayloadAllocations.fill({}); PayloadTraceOverflow = false; TracePayloadStorage = !copy;
        auto registered = resources->RegisterModuleCodec(ticket(previous), moduleId, registration);
        TracePayloadStorage = false;
        tye::resource_manager_test::SetCodecStoragePreparedHook(nullptr);
        test.Check(bool(registered), "codec storage original registration"); if (!registered) return;
        std::shared_ptr<tye::ResourceReloadHostTransaction> transaction;
        if (copy) {
            auto config = MakeConfig(directory, importer, primary, secondary);
            config.Representations.push_back({MeshStableTypeId, registration.Representation, registration.Recipe,
                "tye.fake.primary_data", moduleId, registration.CodecId});
            auto configured = resources->Configure(config);
            test.Check(bool(configured), "codec storage original configured provider"); if (!configured) return;
            auto next = resources->RegisterModuleCodec(ticket(candidate), moduleId, registration);
            auto begun = resources->BeginReload(previous,candidate);
            test.Check(next && begun, "codec storage original candidate registration/transaction"); if (!next || !begun) return;
            transaction = std::move(begun).Value();
            PayloadAllocations.fill({}); PayloadTraceOverflow = false; TracePayloadStorage = true;
            tye::resource_manager_test::SetCodecStoragePreparedHook(&ObserveCodecStorage);
            auto prepared = transaction->PrepareCodecs(ticket(candidate));
            tye::resource_manager_test::SetCodecStoragePreparedHook(nullptr);
            TracePayloadStorage = false;
            test.Check(bool(prepared), "codec storage original candidate metadata"); if (!prepared) return;
        }
        auto prepared = std::move(PreparedCodecStorage);
        PreparedCodecStorage = {};
        const auto reservation = prepared.Reservation;
        const bool matchedCandidate = prepared.Candidate == copy;
        auto storage = dispatch ? prepared.Codec : prepared.State;
        auto observedOwner = dispatch ? std::move(prepared.CodecOwner) : std::move(prepared.StateOwner);
        prepared = {};
        test.Check(!PayloadTraceOverflow && storage && reservation && !observedOwner.expired() && matchedCandidate,
            "codec storage original bounded trace and weak owner");
        // The same original charge owns both state and dispatch metadata.
        const auto address = reinterpret_cast<std::uintptr_t>(storage);
        const void* allocation = nullptr;
        for (const auto& entry : PayloadAllocations) {
            const auto start = reinterpret_cast<std::uintptr_t>(entry.Address);
            if (entry.Address && address >= start && address-start < entry.Bytes) {
                test.Check(!allocation, "codec storage allocation overlap"); allocation = entry.Address;
            }
        }
        test.Check(allocation, "codec storage actual original allocation"); if (!allocation) return;
        PayloadStorageReservation = reservation;
        PayloadStorageLedger = ledger.get(); WatchedPayloadStorage = allocation;
        PayloadStorageFreed = false; PayloadRefundAfterFree = false; PayloadRefunds = 0;
        if (!weak) observedOwner.reset();
        tye::budget_ledger_test::SetRetirementHook(&ObservePayloadRefund);
        if (copy) {
            test.Check(transaction->DiscardPreparedCodecs(), "codec storage original candidate discard");
            test.Check(transaction->Rollback().Complete(), "codec storage original transaction rollback");
            transaction.reset();
        } else test.Check(resources->ReleaseOwnerResources(previous).Complete(), "codec storage original registry release");
        resources.reset();
        tye::budget_ledger_test::SetRetirementHook(nullptr);
        test.Check(PayloadRefunds == 1 && observedOwner.expired(), "codec storage original exact reservation retirement");
        ++observations; early += !PayloadRefundAfterFree; weakDelays += !PayloadStorageFreed;
        observedOwner.reset();
        test.Check(PayloadStorageFreed && !WatchedPayloadStorage, "codec storage actual final free");
        PayloadStorageLedger = nullptr; PayloadStorageReservation = 0;
        test.Check(!ledger->Snapshot().Global.ChargedBytes && !ledger->Snapshot().Global.ReservedBytes,
            "codec storage original final exact refund");
    }
    {
        auto made = tye::BudgetLedger::Create(tye::BudgetLedgerConfig::Defaults());
        test.Check(bool(made), "codec failure ledger"); if (!made) return;
        auto ledger = std::move(made).Value();
        tye::EventLog events;
        {
            tye::ResourceManager resources(events, ledger.get());
            const auto before = ledger->Snapshot().Global;
            bool registered = false;
            for (std::ptrdiff_t index = 0; index != 32 && !registered; ++index) {
                PayloadRejectAfter = index;
                auto result = resources.RegisterModuleCodec(ticket(previous), moduleId, registration);
                PayloadRejectAfter = -1;
                if (!result) ++failures;
                else {
                    registered = true;
                    test.Check(resources.ReleaseOwnerResources(previous).Complete(), "codec failure successful retry release");
                }
                const auto after = ledger->Snapshot().Global;
                test.Check(before.ChargedBytes == after.ChargedBytes && before.ReservedBytes == after.ReservedBytes,
                    "codec allocation failure must preserve original fees and allow retry");
            }
            test.Check(registered && failures, "codec actual allocation failures and retry");
        }
        test.Check(!ledger->Snapshot().Global.ChargedBytes && !ledger->Snapshot().Global.ReservedBytes,
            "codec failure original final refund");
    }
    std::cout << "resource_codec_storage observations=" << observations << " early_refunds=" << early
        << " weak_delays=" << weakDelays << " failures=" << failures << '\n';
    test.Check(observations == 8 && !early && !weakDelays, "codec metadata storage refunded/delayed before actual free");
}

struct LeaseMetadataObservation {
    unsigned Calls = 0;
    std::uint64_t Before = 0, After = 0;
    std::size_t Required = 0;
};
static thread_local LeaseMetadataObservation LeaseMetadataObserved;
void ObserveLeaseMetadata(std::uint64_t before, std::uint64_t after, std::size_t required) noexcept {
    ++LeaseMetadataObserved.Calls;
    LeaseMetadataObserved.Before = before; LeaseMetadataObserved.After = after; LeaseMetadataObserved.Required = required;
}
void TestLeaseMetadataBudget(TestContext& test, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    ScopedDirectory directory(UniqueTestRoot());
    WriteText(directory.Path / "Assets/lease.fbx", "4\n");
    auto made = tye::BudgetLedger::Create(tye::BudgetLedgerConfig::Defaults());
    test.Check(bool(made), "lease metadata ledger"); if (!made) return;
    auto ledger = std::move(made).Value();
    unsigned closedCalls = 0, acceptedCalls = 0;
    std::uint64_t growth = 0; std::size_t required = 0;
    {
        tye::EventLog events;
        tye::ResourceManager resources(events, ledger.get());
        auto registered = tye::test::RegisterLocalResourceCodecs(resources);
        auto configured = resources.Configure(MakeConfig(directory, importer, primary, secondary));
        auto loaded = resources.LoadManaged<Mesh>("lease.fbx#Body");
        test.Check(registered && configured && loaded, "lease metadata original configured load");
        if (!registered || !configured || !loaded) return;
        const auto revision = resources.GetRevision(loaded.Value());
        test.Check(bool(revision), "lease metadata original revision"); if (!revision) return;
        auto api = resources.PayloadLeaseHostApi();
        tye::abi::ResourceLeaseRequest declaration{
            .StructSize=sizeof(tye::abi::ResourceLeaseRequest), .Access=tye::abi::AccessMode::Read,
            .Type=MeshStableTypeId, .Resource=tye::abi::ToResourceIdentity(loaded.Value()),
            .ExpectedPayloadRevision=revision.Value(), .PayloadSize=sizeof(Mesh), .PayloadAlignment=alignof(Mesh),
            .Execution={.CommandHost=9811,.CommandSlot=1,.CommandGeneration=1}};
        tye::abi::ResourceAccessBindingView binding{.StructSize=sizeof(binding)};
        tye::abi::ModuleError error{};
        const bool declared = api.Declare(api.Context,&declaration,&binding,&error) != 0;
        test.Check(declared, "lease metadata original C declaration"); if (!declared) return;
        auto request = declaration; request.Execution.ExecutionSet=9812; request.Execution.Epoch=1;
        const auto before = resources.DiagnosticSnapshot().GlobalMetadataAllocatorBytes;
        const auto fees = ledger->Snapshot().Global;
        tye::abi::ResourcePayloadView view{.StructSize=sizeof(view)};
        LeaseMetadataObserved = {};
        tye::resource_manager_test::SetPayloadLeaseMetadataHook(&ObserveLeaseMetadata);
        ledger->CloseOrdinaryAdmission();
        const bool denied = api.Borrow(api.Context,binding.Token,&request,&view,&error) == 0;
        ledger->OpenOrdinaryAdmission();
        tye::resource_manager_test::SetPayloadLeaseMetadataHook(nullptr);
        closedCalls = LeaseMetadataObserved.Calls;
        const auto afterDenied = ledger->Snapshot().Global;
        test.Check(denied && std::string_view(error.Code)=="resource.lease_allocation_failed" && !closedCalls,
            "closed metadata admission must reject before constructing an uncharged lease");
        test.Check(afterDenied.ChargedBytes==fees.ChargedBytes && afterDenied.ReservedBytes==fees.ReservedBytes &&
            resources.DiagnosticSnapshot().GlobalMetadataAllocatorBytes==before,
            "rejected lease must preserve original metadata bytes and fees");
        view.StructSize=sizeof(view); LeaseMetadataObserved={};
        tye::resource_manager_test::SetPayloadLeaseMetadataHook(&ObserveLeaseMetadata);
        const bool borrowed = api.Borrow(api.Context,binding.Token,&request,&view,&error) != 0;
        tye::resource_manager_test::SetPayloadLeaseMetadataHook(nullptr);
        acceptedCalls=LeaseMetadataObserved.Calls; required=LeaseMetadataObserved.Required;
        growth=LeaseMetadataObserved.After-LeaseMetadataObserved.Before;
        test.Check(borrowed && acceptedCalls==1 && required && growth>=required && view.Payload,
            "successful original lease storage must be included in the same metadata allocator charge");
        if (borrowed) test.Check(api.Release(api.Context,view.Token,&error)!=0, "lease metadata original physical return");
        test.Check(resources.DiagnosticSnapshot().GlobalMetadataAllocatorBytes==before,
            "lease return must restore original metadata allocation bytes");
        test.Check(api.Release(api.Context,binding.Token,&error)!=0 && resources.Release(loaded.Value()),
            "lease metadata original binding/handle release");
    }
    test.Check(!ledger->Snapshot().Global.ChargedBytes && !ledger->Snapshot().Global.ReservedBytes,
        "lease metadata final exact refund");
    std::cout << "resource_lease_metadata closed_constructed=" << closedCalls << " accepted_constructed=" << acceptedCalls
        << " charged_growth=" << growth << " value_bytes=" << required << '\n';
}

static thread_local bool FaultPayloadMutex = false, FaultPayloadWait = false, FaultPayloadTry = false;
static thread_local unsigned PayloadMutexCalls = 0, PayloadWaitCalls = 0;
void InjectPayloadMutex(tye::resource_manager_test::ResourceMutex kind, const void*, bool tryOnly) {
    if (FaultPayloadMutex && kind == tye::resource_manager_test::ResourceMutex::PayloadAccess && tryOnly == FaultPayloadTry) {
        ++PayloadMutexCalls;
        throw std::system_error(std::make_error_code(std::errc::io_error), "test original payload mutex failure");
    }
}
void InjectPayloadWait(const void*) {
    if (FaultPayloadWait) {
        ++PayloadWaitCalls;
        throw std::system_error(std::make_error_code(std::errc::io_error), "test original payload wait failure");
    }
}
int ExercisePayloadFacility(std::string_view route, const std::filesystem::path& importer,
    const std::filesystem::path& primary, const std::filesystem::path& secondary) {
    const bool borrow = route == "borrow-read" || route == "borrow-write";
    const bool waitRead = route == "wait-read", waitWrite = route == "wait-write";
    if (!borrow && !waitRead && !waitWrite) return 2;
    ScopedDirectory directory(UniqueTestRoot());
    WriteText(directory.Path / "Assets/facility.fbx", "4\n");
    auto made = tye::BudgetLedger::Create(tye::BudgetLedgerConfig::Defaults());
    if (!made) return 2;
    auto ledger = std::move(made).Value();
    {
        tye::EventLog events;
        tye::ResourceManager resources(events, ledger.get());
        auto registered = tye::test::RegisterLocalResourceCodecs(resources);
        auto configured = resources.Configure(MakeConfig(directory, importer, primary, secondary));
        auto loaded = resources.Load<Mesh>("facility.fbx#Body");
        if (!registered || !configured || !loaded) return 2;
        auto revision = resources.GetRevision(loaded.Value());
        if (!revision) return 2;
        auto api = resources.PayloadLeaseHostApi();
        tye::abi::ResourceLeaseRequest declaration{
            .StructSize=sizeof(tye::abi::ResourceLeaseRequest),
            .Access=route == "borrow-write" ? tye::abi::AccessMode::Write : tye::abi::AccessMode::Read,
            .Type=MeshStableTypeId, .Resource=tye::abi::ToResourceIdentity(loaded.Value()),
            .ExpectedPayloadRevision=revision.Value(), .PayloadSize=sizeof(Mesh), .PayloadAlignment=alignof(Mesh),
            .Execution={.CommandHost=9821,.CommandSlot=1,.CommandGeneration=1}};
        tye::abi::ResourceAccessBindingView binding{.StructSize=sizeof(binding)};
        tye::abi::ModuleError error{};
        if (borrow && !api.Declare(api.Context,&declaration,&binding,&error)) return 2;
        {
            std::binary_semaphore holding(0), returnContent(0);
            std::atomic<bool> contentReady{false};
            std::thread contentOwner;
            if (!borrow) {
                contentOwner=std::thread([&] {
                    if (waitRead) {
                        auto held=resources.Write(loaded.Value());
                        contentReady.store(bool(held),std::memory_order_release); holding.release();
                        returnContent.acquire();
                    } else {
                        auto held=resources.Read(loaded.Value());
                        contentReady.store(bool(held),std::memory_order_release); holding.release();
                        returnContent.acquire();
                    }
                });
                holding.acquire();
                if (!contentReady.load(std::memory_order_acquire)) {
                    returnContent.release(); contentOwner.join(); return 2;
                }
            }
            struct Restore {
                ~Restore() {
                    tye::resource_manager_test::SetResourceMutexHook(nullptr);
                    tye::resource_manager_test::SetResourcePayloadWaitHook(nullptr);
                    FaultPayloadMutex = false; FaultPayloadWait = false;
                }
            } restore;
            FaultPayloadMutex=borrow; FaultPayloadWait=!borrow; FaultPayloadTry=route=="borrow-write";
            PayloadMutexCalls=0; PayloadWaitCalls=0;
            tye::resource_manager_test::SetResourceMutexHook(&InjectPayloadMutex);
            tye::resource_manager_test::SetResourcePayloadWaitHook(&InjectPayloadWait);
            try {
                if (borrow) {
                    auto request=declaration; request.Execution.ExecutionSet=9822; request.Execution.Epoch=1;
                    tye::abi::ResourcePayloadView view{.StructSize=sizeof(view)};
                    const bool accepted=api.Borrow(api.Context,binding.Token,&request,&view,&error)!=0;
                    FaultPayloadMutex=false;
                    std::cout << route << " accepted=" << accepted << " code=" << error.Code
                        << " mutex_calls=" << PayloadMutexCalls << '\n';
                    if (accepted) static_cast<void>(api.Release(api.Context,view.Token,&error));
                } else if (waitRead) {
                    auto unexpected=resources.Read(loaded.Value());
                    std::cout << route << " returned=" << bool(unexpected) << '\n';
                } else {
                    auto unexpected=resources.Write(loaded.Value());
                    std::cout << route << " returned=" << bool(unexpected) << '\n';
                }
            } catch (const std::system_error&) {
                std::cout << route << " caught=system_error wait_calls=" << PayloadWaitCalls << '\n';
            }
            tye::resource_manager_test::SetResourceMutexHook(nullptr);
            tye::resource_manager_test::SetResourcePayloadWaitHook(nullptr);
            FaultPayloadMutex=false; FaultPayloadWait=false;
            if (contentOwner.joinable()) { returnContent.release(); contentOwner.join(); }
        }
        if (borrow) static_cast<void>(api.Release(api.Context,binding.Token,&error));
        if (!resources.Release(loaded.Value())) return 2;
    }
    std::cout << "payload facility ordinary_return final_bytes=" << ledger->Snapshot().Global.ChargedBytes << '\n';
    return 42;
}

void ObserveReloadBaseRefund(const tye::BudgetLedger* ledger,std::uint64_t id,tye::BudgetReservationState) noexcept {
    if (ledger==ReloadBaseLedger && id==ReloadBaseReservation) {
        ++ReloadBaseRefunds; ReloadBaseRefundAfterFree=true;
        for (const auto& value : ReloadBaseAllocations)
            if (value.Address && !value.Freed) ReloadBaseRefundAfterFree=false;
    }
}
void TestReloadBaseStorage(TestContext& test) {
    unsigned cases=0, allocations=0, early=0, failures=0;
    const tye::ModuleGenerationOwner previous{{88,1},1}, candidate{{88,1},2};
    for (unsigned route=0;route!=7;++route) {
        auto made=tye::BudgetLedger::Create(tye::BudgetLedgerConfig::Defaults());
        test.Check(bool(made),"reload base ledger");if (!made)return;
        auto ledger=std::move(made).Value();
        tye::EventLog events;
        auto resources=std::make_unique<tye::ResourceManager>(events,ledger.get());
        PayloadAllocations.fill({});PayloadTraceOverflow=false;TracePayloadStorage=true;
        auto begun=resources->BeginReload(previous,candidate);
        TracePayloadStorage=false;
        test.Check(bool(begun),"reload base original BeginReload");if (!begun)return;
        auto transaction=std::move(begun).Value();
        auto observed=tye::resource_manager_test::ReloadBaseStorageAccess::Capture(transaction);
        test.Check(observed.Transaction && observed.Metadata && observed.Bridge && observed.Reservation && !PayloadTraceOverflow,
            "reload base original owner addresses/reservation");
        std::size_t count=0;
        ReloadBaseAllocations.fill({});
        for (const auto& allocation : PayloadAllocations) if (allocation.Address) {
            test.Check(count<ReloadBaseAllocations.size(),"reload base bounded allocation trace");
            if (count>=ReloadBaseAllocations.size())return;
            ReloadBaseAllocations[count++]={allocation.Address,false};
        }
        for (const auto* pointer : {observed.Transaction,observed.Metadata,observed.Bridge}) {
            const auto address=reinterpret_cast<std::uintptr_t>(pointer);
            unsigned matches=0;
            for (const auto& allocation : PayloadAllocations) {
                const auto start=reinterpret_cast<std::uintptr_t>(allocation.Address);
                matches+=allocation.Address && address>=start && address-start<allocation.Bytes;
            }
            test.Check(matches==1,"reload base original value lies in one actual allocation");
        }
        test.Check(count>=4,"reload base trace includes wrapper/control-block storage");
        std::weak_ptr<tye::ResourceReloadHostTransaction> weakTransaction;
        std::weak_ptr<const void> weakBridge;
        tye::ResourceHostApiBinding bridge;
        if (route==1)weakTransaction=transaction;
        if (route==2){bridge=transaction->HostApi();weakBridge=bridge.ContextLifetime;}
        if (route!=3)observed.MetadataOwner.reset();
        ReloadBaseLedger=ledger.get();ReloadBaseReservation=observed.Reservation;
        ReloadBaseRefunds=0;ReloadBaseRefundAfterFree=false;WatchReloadBase=true;
        tye::budget_ledger_test::SetRetirementHook(&ObserveReloadBaseRefund);
        if (route>=5) {
            struct Held {
                std::binary_semaphore Ready{0},Return{0};
                std::atomic<bool> Acquired{false};
            } held;
            std::thread blocker([&] {
                const bool locked=tye::resource_manager_test::TryWithCodecPublicationMutex(*resources,
                    tye::resource_manager_test::CodecPublicationMutex::Loads,
                    [](void* context) noexcept {
                        auto& value=*static_cast<Held*>(context);
                        value.Acquired.store(true,std::memory_order_release);value.Ready.release();value.Return.acquire();
                    },&held);
                if (!locked)held.Ready.release();
            });
            held.Ready.acquire();
            test.Check(held.Acquired.load(std::memory_order_acquire),"reload base original load mutex held");
            transaction.reset();
            test.Check(!ReloadBaseRefunds,"retained original transaction must preserve base charge");
            held.Return.release();blocker.join();
            if (route==6)resources.reset();
            else test.Check(resources->ReleaseOwnerResources(previous).Complete(),"reload base original retained pump");
        } else {
            if (route==4)resources.reset();
            transaction.reset();
        }
        bridge={}; weakBridge.reset();weakTransaction.reset();observed.MetadataOwner.reset();
        tye::budget_ledger_test::SetRetirementHook(nullptr);
        ++cases;allocations+=static_cast<unsigned>(count);early+=!ReloadBaseRefundAfterFree;
        test.Check(ReloadBaseRefunds==1,"reload base same original reservation retires once");
        for (const auto& allocation : ReloadBaseAllocations)
            test.Check(!allocation.Address || allocation.Freed,"reload base all original allocation storage released");
        WatchReloadBase=false;ReloadBaseLedger=nullptr;ReloadBaseReservation=0;
        resources.reset();
        test.Check(!ledger->Snapshot().Global.ChargedBytes && !ledger->Snapshot().Global.ReservedBytes,
            "reload base final exact original refund");
    }
    {
        auto made=tye::BudgetLedger::Create(tye::BudgetLedgerConfig::Defaults());
        test.Check(bool(made),"reload base failure ledger");if (!made)return;
        auto ledger=std::move(made).Value();tye::EventLog events;
        {
            tye::ResourceManager resources(events,ledger.get());
            bool accepted=false;
            for (std::ptrdiff_t index=0;index!=32 && !accepted;++index) {
                PayloadRejectAfter=index;
                auto result=resources.BeginReload(previous,candidate);
                PayloadRejectAfter=-1;
                if (!result)++failures;
                else {accepted=true;result.Value().reset();}
                test.Check(resources.DiagnosticSnapshot().CleanupTransactions.empty() &&
                    !ledger->Snapshot().Global.ChargedBytes && !ledger->Snapshot().Global.ReservedBytes,
                    "reload base failed preparation restores slots/fees before retry");
            }
            test.Check(accepted && failures,"reload base actual preparation allocation failures/retry");
        }
    }
    std::cout<<"resource_reload_base cases="<<cases<<" allocations="<<allocations<<" early_refunds="<<early
        <<" failures="<<failures<<'\n';
    test.Check(cases==7 && !early,"reload base refunded before original wrapper/control-block storage free");
}

int main(int argumentCount, char* arguments[]) {
    if (argumentCount==2 && std::string_view(arguments[1])=="--reload-base-storage") {
        TestContext test;TestReloadBaseStorage(test);return test.Failures==0?0:1;
    }
    if (argumentCount == 6 && std::string_view(arguments[1]) == "--payload-facility") {
        return ExercisePayloadFacility(arguments[2],arguments[3],arguments[4],arguments[5]);
    }
    if (argumentCount == 5 && std::string_view(arguments[1]) == "--lease-metadata-budget") {
        TestContext test;
        TestLeaseMetadataBudget(test, arguments[2], arguments[3], arguments[4]);
        return test.Failures == 0 ? 0 : 1;
    }
    if (argumentCount == 5 && std::string_view(arguments[1]) == "--codec-storage-budget") {
        TestContext test;
        TestCodecStorageBudget(test, arguments[2], arguments[3], arguments[4]);
        return test.Failures == 0 ? 0 : 1;
    }
    if (argumentCount == 5 && std::string_view(arguments[1]) == "--payload-storage-budget") {
        TestContext test;
        TestPayloadStorageBudget(test, arguments[2], arguments[3], arguments[4]);
        return test.Failures == 0 ? 0 : 1;
    }
    if (argumentCount == 6 && std::string_view(arguments[1]) == "--request-header") {
        TestContext test;
        TestResourceRequestHeader(test, std::string_view(arguments[2]) == "sdk", arguments[3], arguments[4], arguments[5]);
        return test.Failures == 0 ? 0 : 1;
    }
    if (argumentCount == 5 && std::string_view(arguments[1]) == "--layered-token-width") {
        TestContext test;
        TestLayeredResourceTokenWidth(test, arguments[2], arguments[3], arguments[4]);
        return test.Failures == 0 ? 0 : 1;
    }
    if (argumentCount == 5 && std::string_view(arguments[1]) == "--pipeline-identities") {
        TestContext test;
        TestPipelineIdentityExhaustion(test, arguments[2], arguments[3], arguments[4]);
        return test.Failures == 0 ? 0 : 1;
    }
    if (argumentCount == 5 && std::string_view(arguments[1]) == "--runtime-publication") {
        TestContext test;
        TestRuntimeBoundarySourcePublication(test, arguments[2], arguments[3], arguments[4]);
        return test.Failures == 0 ? 0 : 1;
    }
    if (argumentCount == 5 && (std::string_view(arguments[1]) == "--scope-identities" ||
        std::string_view(arguments[1]) == "--scope-identity-allocation")) {
        TestContext test;
        TestLoadScopeIdentityExhaustion(test, arguments[2], arguments[3], arguments[4],
            std::string_view(arguments[1]) == "--scope-identity-allocation");
        return test.Failures == 0 ? 0 : 1;
    }
    if (argumentCount == 5 && std::string_view(arguments[1]) == "--payload-identities") {
        TestContext test;
        TestPayloadIdentityExhaustion(test, arguments[2], arguments[3], arguments[4]);
        return test.Failures == 0 ? 0 : 1;
    }
    if (argumentCount == 2 && std::string_view(arguments[1]) == "--import-sink-outputs") {
        TestContext test;
        TestImportSinkInvocationIdentity(test);
        TestImportSinkManyOutputs(test);
        return test.Failures == 0 ? 0 : 1;
    }
    if (argumentCount == 5 &&
        (std::string_view(arguments[1]) == "--import-output-budget" ||
         std::string_view(arguments[1]) == "--candidate-cleanup-backpressure" ||
         std::string_view(arguments[1]) == "--source-failure-policy" ||
         std::string_view(arguments[1]) == "--configuration-paths" ||
         std::string_view(arguments[1]) == "--source-preparation-quota" ||
         std::string_view(arguments[1]) == "--import-final-hash" ||
         std::string_view(arguments[1]) == "--cache-layout-recovery" ||
         std::string_view(arguments[1]) == "--hub-preimported-asset")) {
        TestContext test;
        if (std::string_view(arguments[1]) == "--import-output-budget")
            TestImportOutputBudgetAdmission(test, arguments[2], arguments[3], arguments[4]);
        else if (std::string_view(arguments[1]) == "--candidate-cleanup-backpressure")
            TestSupersededCandidateCleanupBackpressure(test, arguments[2], arguments[3], arguments[4]);
        else if (std::string_view(arguments[1]) == "--source-failure-policy")
            TestSourceFailureRetryPolicy(test, arguments[2], arguments[3], arguments[4]);
        else if (std::string_view(arguments[1]) == "--configuration-paths")
            TestConfigurationPathBytes(test, arguments[2], arguments[3], arguments[4]);
        else if (std::string_view(arguments[1]) == "--import-final-hash")
            TestFinalImportHashInterleaving(test, arguments[2], arguments[3], arguments[4]);
        else if (std::string_view(arguments[1]) == "--cache-layout-recovery")
            TestRejectedCacheLayoutReimports(test, arguments[2], arguments[3], arguments[4]);
        else if (std::string_view(arguments[1]) == "--hub-preimported-asset")
            TestHubPreimportedAsset(test, arguments[2], arguments[3], arguments[4]);
        else {
            TestSharedSourcePreparationQuota(test, arguments[2], arguments[3], arguments[4]);
            TestDeletionUsesReservedPreparation(test, arguments[2], arguments[3], arguments[4]);
        }
        return test.Failures == 0 ? 0 : 1;
    }
    if (argumentCount == 2 && std::string_view(arguments[1]) == "--admission-microbench") {
        // Finite primitive-only sample. Includes clock instrumentation and
        // release cost; no claim about whole-engine throughput or tail bounds.
        constexpr std::size_t attempts = 20000;
        for (const unsigned workers : {1u, 4u}) {
            tye::detail::ResourcePayloadAccess access;
            std::latch ready(workers), start(1);
            std::vector<std::thread> threads;
            std::vector<std::vector<std::uint64_t>> latency(workers, std::vector<std::uint64_t>(attempts));
            std::vector<std::size_t> successes(workers);
            for (unsigned worker = 0; worker != workers; ++worker) threads.emplace_back([&, worker] {
                ready.count_down(); start.wait();
                for (std::size_t i = 0; i != attempts; ++i) {
                    const auto begin = std::chrono::steady_clock::now();
                    if (access.try_lock_shared()) { ++successes[worker]; access.unlock_shared(); }
                    latency[worker][i] = std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now() - begin).count();
                }
            });
            ready.wait(); const auto begin = std::chrono::steady_clock::now(); start.count_down();
            for (auto& thread : threads) thread.join();
            const auto seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();
            std::vector<std::uint64_t> samples; samples.reserve(workers * attempts);
            std::size_t success = 0;
            for (unsigned worker = 0; worker != workers; ++worker) {
                success += successes[worker]; samples.insert(samples.end(), latency[worker].begin(), latency[worker].end());
            }
            std::sort(samples.begin(), samples.end());
            std::cout << "admission_microbench workers=" << workers << " attempts=" << samples.size()
                << " success=" << success << " seconds=" << seconds << " success_per_second=" << success / seconds
                << " p50_ns=" << samples[samples.size() / 2] << " p99_ns=" << samples[samples.size() * 99 / 100]
                << " max_ns=" << samples.back() << '\n';
        }
        return 0;
    }
    if (argumentCount != 6) {
        std::cerr << "usage: resource_manager_tests <importer> <primary-catalog> <secondary-catalog> <runtime-collision-catalog> <stable-collision-catalog>\n";
        return 2;
    }
    const std::filesystem::path importer(arguments[1]);
    const std::filesystem::path primaryCatalog(arguments[2]);
    const std::filesystem::path secondaryCatalog(arguments[3]);
    const std::filesystem::path runtimeCollisionCatalog(arguments[4]);
    const std::filesystem::path stableCollisionCatalog(arguments[5]);
    TestContext test;
    ScopedDirectory hashDirectory(UniqueTestRoot());
    for (const auto& [text, expected] : std::array<std::pair<std::string_view, std::string_view>, 3>{{
        {"", "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"},
        {"abc", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"},
        {"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
         "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"}
    }}) {
        test.Check(tye::service::DigestHex(tye::service::Sha256(
            std::as_bytes(std::span(text.data(), text.size())))) == expected,
            "resource SHA256 must match standard vectors including a two-block tail");
        WriteText(hashDirectory.Path / "hash.bin", std::string(text));
        const auto fileHash = tye::service::Sha256File(hashDirectory.Path / "hash.bin");
        test.Check(fileHash && tye::service::DigestHex(fileHash.Value()) == expected,
                   "streaming file SHA256 must match standard vectors");
    }
    for (const auto size : {65535u, 65536u, 65537u, 1024u * 1024u + 17u}) {
        std::string bytes(size, '\0');
        for (std::size_t i = 0; i != bytes.size(); ++i) bytes[i] = static_cast<char>((i * 37u) & 255u);
        WriteText(hashDirectory.Path / "hash.bin", bytes);
        const auto fileHash = tye::service::Sha256File(hashDirectory.Path / "hash.bin");
        test.Check(fileHash && fileHash.Value() == tye::service::Sha256(std::as_bytes(std::span(bytes))),
                   "streaming hash must preserve binary data across chunk boundaries");
    }
    const auto missingHash = tye::service::Sha256File(hashDirectory.Path / "absent.bin");
    test.Check(!missingHash && missingHash.GetError().Code() == "resource.file_open_failed",
               "streaming hash must reject missing sources without a digest");
    TestPayloadContentAdmission(test);
    TestEpochReturnDoesNotWaitForShutdownObserver(test);
    TestMaintenanceShutdownRegistration(test, importer, primaryCatalog, secondaryCatalog);
    TestBlockedPublicationKeepsMaintenanceOwned(test, importer, primaryCatalog, secondaryCatalog);
    TestCacheRetryCannotOverwriteNewerSource(test, importer, primaryCatalog, secondaryCatalog);
    TestDroppedMaintenanceRetryReportsActualRecovery(test, importer, primaryCatalog, secondaryCatalog);
    TestOverlappingCandidateFileOwnership(test, importer, primaryCatalog, secondaryCatalog);
    TestGroupedImporterUseInterleaving(test, importer, primaryCatalog, secondaryCatalog);
    TestOldDeletionRetirementKeepsNewPreparationReservation(test, importer, primaryCatalog, secondaryCatalog);
    TestConfigurationServiceStorage(test, importer, primaryCatalog, secondaryCatalog);
    TestMaintenanceConfigurationPause(test, importer, primaryCatalog, secondaryCatalog);
    TestConfigurationPumpContention(test, importer, primaryCatalog, secondaryCatalog);
    TestConfigurationAbortPumpContention(test, importer, primaryCatalog, secondaryCatalog);
    TestFailedCatalogOwnerReturnsOutsideManagerLocks(test, importer, primaryCatalog, secondaryCatalog);
    TestImporterOwnerReturnsOutsidePipeline(test, importer, primaryCatalog, secondaryCatalog);
    TestImportSinkInvocationIdentity(test);
    TestImportSinkManyOutputs(test);
    TestFinalImportHashInterleaving(test, importer, primaryCatalog, secondaryCatalog);
    TestCandidateCleanupBoundedControl(test, importer, primaryCatalog, secondaryCatalog);
    TestRetainedConfigurationState(test, importer, primaryCatalog, secondaryCatalog);
    TestPipelineShutdownKeepsSlowImporter(test, importer, primaryCatalog, secondaryCatalog);
    TestReplacementPreparationDetachesConcurrently(test, importer, primaryCatalog, secondaryCatalog);
    TestPreparationFailureReleasesOutsidePipeline(test, importer, primaryCatalog, secondaryCatalog);
    TestResourceAddressNulRejection(test);
    TestSourceAndCachePathBoundaries(test,importer,primaryCatalog,secondaryCatalog);
    TestSourceInputBudget(test, importer, primaryCatalog, secondaryCatalog);
    TestImportOutputBudgetAdmission(test, importer, primaryCatalog, secondaryCatalog);
    TestRejectedCacheLayoutReimports(test, importer, primaryCatalog, secondaryCatalog);
    TestSupersededCandidateCleanupBackpressure(test, importer, primaryCatalog, secondaryCatalog);
    TestSourceFailureRetryPolicy(test, importer, primaryCatalog, secondaryCatalog);
    TestSharedSourcePreparationQuota(test, importer, primaryCatalog, secondaryCatalog);
    TestDeletionUsesReservedPreparation(test, importer, primaryCatalog, secondaryCatalog);
    TestPipelineIdentityExhaustion(test, importer, primaryCatalog, secondaryCatalog);
    TestConfigurationPathBytes(test, importer, primaryCatalog, secondaryCatalog);
    TestUnchangedAuditUnderPressure(test, importer, primaryCatalog, secondaryCatalog);
    TestDirectSourceHashInterleaving(test, importer, primaryCatalog, secondaryCatalog);
    TestWatcherScanHints(test, importer, primaryCatalog, secondaryCatalog);
    TestWatcherReturnsSupersededPreparationOwners(test, importer, primaryCatalog, secondaryCatalog);
    TestReloadPreparationAndTerminalClaims(test);
    TestReloadDestructionReentry(test);
    TestFinalManagerDestructionReturnsOutsideRegistry(test, importer, primaryCatalog, secondaryCatalog);
    TestNoActionPublication(test);
    TestReloadTransactionAtomicPublication(test);
    TestResourceHostCleanupOnlyLifecycle(test);
    TestResourceProviderShutdownIsBounded(test);
    TestLastReloadReferenceKeepsProviderClaim(test);
    TestPayloadLeaseAndReloadTransactionUseProviderClaims(test);
    TestLeaseAndReloadClaimsBlockHostShutdown(test);
    TestLastReloadReferenceRetainsBlockedCleanup(test);
    TestReloadAdmissionExceptionSafety(test);
    TestReloadBudgetRequirement(test);
    TestGlobalMetadataBudget(test);
    TestReloadMetadataBudget(test);
    TestInvalidReloadCleanupTokenQuarantinesProvider(test);
    TestLateQuarantineBlocksShutdownSuccess(test);
    ScopedDirectory directory(UniqueTestRoot());
    tye::EventLog events;
    tye::ResourceManager resources(events, tye::test::ExplicitResourceBudget());

    TestConfigurationAndInitialImport(
        test, importer, primaryCatalog, secondaryCatalog,
        directory, events, resources);
    TestCachedLoadsAndSchemas(test, events, resources, directory);
    TestResourcePayloadLease(test, resources, directory);
    TestLayeredCAbiResourceMintOwnership(test, resources);
    TestCommandResourceAccess(test, resources, directory);
    TestManagedPayloads(test, events, resources, directory);

    ScopedDirectory pendingDirectory(
        directory.Path.parent_path() /
        (directory.Path.filename().string() + "_pending_state"));
    TestPendingHandleStateMachine(
        test,
        importer,
        primaryCatalog,
        secondaryCatalog,
        pendingDirectory);

    ScopedDirectory failureDirectory(
        directory.Path.parent_path() /
        (directory.Path.filename().string() + "_failures"));
    TestConfigurationFailures(
        test, importer, primaryCatalog, secondaryCatalog,
        runtimeCollisionCatalog, stableCollisionCatalog, failureDirectory);

    ScopedDirectory lifetimeDirectory(
        directory.Path.parent_path() /
        (directory.Path.filename().string() + "_lifetime"));
    TestLocalCodecOwnerOutlivesManager(
        test, importer, primaryCatalog, secondaryCatalog,
        lifetimeDirectory);

    TestIndependentLoadIdentity(test, importer, primaryCatalog, secondaryCatalog);
    TestDirectLoadSourceObservation(test, importer, primaryCatalog, secondaryCatalog);
    TestPackageAdmissionInterleavings(test, importer, primaryCatalog, secondaryCatalog);
    TestSourceFollowerAdmissionReleasesOutsidePipeline(test, importer, primaryCatalog, secondaryCatalog);
    TestSchemaMigrationReleasesOutsidePipeline(test, importer, primaryCatalog, secondaryCatalog);
    TestScopedReadOnlyLoadIdentity(test, importer, primaryCatalog, secondaryCatalog);
    TestScopedReadOnlyLoadIdentity(test, importer, primaryCatalog, secondaryCatalog, true);
    TestSharedLoadCancellation(test, importer, primaryCatalog, secondaryCatalog);
    TestCancelledImportDoesNotPoisonSource(test, importer, primaryCatalog, secondaryCatalog);
    TestImporterAvailabilityFailureDoesNotPoisonSource(test, importer, primaryCatalog, secondaryCatalog);
    TestAdmissionFailureDoesNotPoisonSource(test, importer, primaryCatalog, secondaryCatalog);
    TestSupersededPreparationKeepsCurrentDiagnostic(test, importer, primaryCatalog, secondaryCatalog);

    ScopedDirectory concurrentDirectory(
        directory.Path.parent_path() /
        (directory.Path.filename().string() + "_concurrent"));
    TestConcurrentManagedAccess(
        test,
        MakeConfig(
            concurrentDirectory, importer, primaryCatalog, secondaryCatalog),
        concurrentDirectory);

    if (test.Failures != 0) {
        std::cerr << test.Failures << " ResourceManager checks failed\n";
        return 1;
    }
    std::cout << "ResourceManager multi-Catalog validation passed\n";
    return 0;
}
